// Pending UT: excluded from CMake and disabled unless explicitly opted in.
#if defined(HS_ENABLE_PENDING_UT) && HS_ENABLE_PENDING_UT
#include "unit/pending_ut_util.h"
#include "fdr/fdr.h"
#include "fdr/fdr_compile.h"
#include "fdr/fdr_compile_internal.h"
#include "fdr/fdr_engine_description.h"
#include "fdr/fdr_internal.h"
#include "fdr/teddy_engine_description.h"
#include "hwlm/hwlm_internal.h"
#include "scratch.h"
#include "util/target_info.h"
#include <random>

namespace {
using namespace pending_ut;
using namespace ue2;

unsigned char foldAscii(unsigned char c) {
    return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
}

// Independent byte-by-byte oracle; do not reuse FDR masks or confirmation code.
std::vector<Match> reference(const std::vector<hwlmLiteral> &literals,
                             const std::string &data,
                             hwlm_group_t groups = HWLM_ALL_GROUPS) {
    std::vector<Match> matches;
    for (const auto &literal : literals) {
        if (!(literal.groups & groups)) {
            continue;
        }
        for (size_t pos = 0; pos + literal.s.size() <= data.size(); pos++) {
            bool equal = true;
            for (size_t i = 0; i < literal.s.size(); i++) {
                unsigned char actual = data[pos + i], wanted = literal.s[i];
                if (literal.nocase) {
                    actual = foldAscii(actual);
                    wanted = foldAscii(wanted);
                }
                equal &= actual == wanted;
            }
            const size_t end = pos + literal.s.size();
            if (end < literal.msk.size()) {
                continue;
            }
            for (size_t i = 0; i < literal.msk.size(); i++) {
                const u8 c = data[end - literal.msk.size() + i];
                equal &= (c & literal.msk[i]) == literal.cmp[i];
            }
            if (equal) {
                matches.push_back({literal.id, end});
            }
        }
    }
    return ordered(matches);
}

bytecode_ptr<FDR> build(const std::vector<hwlmLiteral> &literals, bool neo,
                        unsigned stride = 0, unsigned domain = 0,
                        bool flood = true) {
    Grey grey(false);
    grey.allowNeoFdr = neo;
    grey.fdrAllowTeddy = false;
    grey.fdrAllowFlood = flood;
    auto proto = fdrBuildProto(HWLM_ENGINE_FDR, literals, false,
                              get_current_target(), grey);
    if (!proto || !proto->fdrEng || proto->teddyEng) {
        ADD_FAILURE() << "Expected an FDR prototype";
        return nullptr;
    }
    EXPECT_EQ(neo ? 1U : 0U, proto->fdrEng->getID());
    // The explicit matrix below only supplies literals at least stride bytes
    // long, with domains 9..13. Bucket assignment is independent of stride.
    if (stride) {
        proto->fdrEng->stride = stride;
    }
    if (domain) {
        proto->fdrEng->bits = domain;
    }
    return fdrBuildTable(*proto, grey);
}

struct FdrCapture {
    std::vector<Match> matches;
    hwlm_group_t groups = HWLM_ALL_GROUPS;
    size_t stop_after = 0;
    size_t base = 0;
    hs_scratch scratch{};
    FdrCapture() { scratch.core_info.userContext = this; }
    FdrCapture(const FdrCapture &) = delete;
    FdrCapture &operator=(const FdrCapture &) = delete;
    static hwlmcb_rv_t callback(size_t end, u32 id, hs_scratch *scratch) {
        auto &capture = *static_cast<FdrCapture *>(scratch->core_info.userContext);
        capture.matches.push_back({id, capture.base + end + 1});
        return capture.stop_after && capture.matches.size() >= capture.stop_after
            ? HWLM_TERMINATE_MATCHING : capture.groups;
    }
    hwlm_error_t scan(const FDR *engine, const std::string &data,
                      size_t alignment = 0) {
        const std::string padded = std::string(alignment, '#') + data;
        return fdrExec(engine, reinterpret_cast<const u8 *>(padded.data())
            + alignment, data.size(), 0, callback, &scratch, groups);
    }
    hwlm_error_t stream(const FDR *engine, const std::string &history,
                        const std::string &data, size_t offset) {
        // fdrExecStreaming requires 16 initialized bytes before history end,
        // including when fewer than 16 bytes of real history are available.
        const std::string padded = std::string(16, '\0') + history;
        base = offset;
        return fdrExecStreaming(engine,
            reinterpret_cast<const u8 *>(padded.data()) + 16, history.size(),
            reinterpret_cast<const u8 *>(data.data()), data.size(), 0,
            callback, &scratch, groups);
    }
};

void checkBoth(const std::vector<hwlmLiteral> &literals, const std::string &data,
               hwlm_group_t groups = HWLM_ALL_GROUPS) {
    const auto expected = reference(literals, data, groups);
    for (bool neo : {false, true}) {
        SCOPED_TRACE(neo);
        auto engine = build(literals, neo);
        ASSERT_NE(nullptr, engine.get());
        EXPECT_EQ(neo ? 1U : 0U, engine->engineID);
        FdrCapture capture;
        capture.groups = groups;
        ASSERT_EQ(HWLM_SUCCESS, capture.scan(engine.get(), data));
        EXPECT_EQ(expected, ordered(capture.matches));
        EXPECT_EQ(nullptr, capture.scratch.fdr_conf);
    }
}

TEST(PendingFdrDifferential, AllLiteralLengthsAndOverlappingSuffixes) {
    std::vector<hwlmLiteral> literals;
    for (unsigned length = 1; length <= 8; length++) {
        literals.emplace_back(std::string(length, 'a'), false, length);
    }
    checkBoth(literals, "#aaaaaaaaa#aaaa#");
}

TEST(PendingFdrDifferential, BinaryInputDoesNotStopAtNul) {
    const std::string binary("\0\x80\xff\x01", 4);
    const std::vector<hwlmLiteral> literals{
        {binary, false, 0}, {std::string(1, '\xff'), false, 4000000000U},
        {std::string("\x80\xff", 2), false, 12}};
    checkBoth(literals, binary + "#" + binary);
}

TEST(PendingFdrDifferential, CaselessFoldingDoesNotAlterHighBytes) {
    const std::string high(1, '\xc1');
    const std::vector<hwlmLiteral> literals{{"Ab", true, 1}, {"Ab", false, 2},
        {high + "Z", true, 3}, {std::string(1, '\xe1') + "Z", true, 4}};
    checkBoth(literals, "AB#ab#Ab#aB#" + high + "z");
}

TEST(PendingFdrDifferential, IdenticalBytesPreserveDistinctReportIds) {
    checkBoth({{"same", false, 0}, {"same", false, 100},
               {"same", true, 200}}, "same#SAME#same");
}

TEST(PendingFdrDifferential, GroupBitsIncludeTheHighestBit) {
    const std::vector<hwlmLiteral> literals{
        {"ab", false, false, 1, 1, {}, {}},
        {"bc", false, false, 2, 2, {}, {}},
        {"cd", false, false, 3, 1ULL << 63, {}, {}},
        {"de", false, false, 4, 3, {}, {}}};
    for (hwlm_group_t groups : {1ULL, 2ULL, 3ULL, 1ULL << 63}) {
        SCOPED_TRACE(groups);
        checkBoth(literals, "abcde#abcde", groups);
    }
}

TEST(PendingFdrDifferential, SupplementaryMaskRestrictsCaselessLiteral) {
    const std::vector<hwlmLiteral> literals{
        {"Ab", true, false, 1, HWLM_ALL_GROUPS, {0xff, 0}, {'A', 0}},
        {"Ab", true, false, 2, HWLM_ALL_GROUPS, {0, 0xff}, {0, 'b'}}};
    checkBoth(literals, "ab#Ab#AB#aB");
}

TEST(PendingFdrDifferential, FixedSeedCorporaAgreeWithScalarOracle) {
    const unsigned char alphabet[] = {'a', 'b', 'C', 'D', 0, 0x80, 0xff};
    std::mt19937 random(0x4f445231U);
    for (unsigned trial = 0; trial < 12; trial++) {
        SCOPED_TRACE(trial);
        std::vector<hwlmLiteral> literals;
        std::string data(257, '\0');
        for (char &c : data) {
            c = alphabet[random() % sizeof(alphabet)];
        }
        for (unsigned id = 0; id < 24; id++) {
            std::string value(1 + random() % 8, '\0');
            for (char &c : value) {
                c = alphabet[random() % sizeof(alphabet)];
            }
            literals.emplace_back(value, (id % 3) == 0, id);
            const size_t offset = random() % (data.size() - value.size() + 1);
            data.replace(offset, value.size(), value);
        }
        checkBoth(literals, data);
    }
}

TEST(PendingFdrDifferential, ExplicitStrideAndDomainMatrix) {
    const std::vector<hwlmLiteral> literals{
        {"abcd", false, 1}, {"bcdef", false, 2}, {"defghi", true, 3},
        {"xyzw1234", false, 4}};
    const std::string data = "#abcd#bcdef#DEFGHI#xyzw1234#";
    const auto expected = reference(literals, data);
    for (bool neo : {false, true}) {
        for (unsigned stride : {1U, 2U, 4U}) {
            for (unsigned domain : {9U, 12U, 13U}) {
                SCOPED_TRACE(::testing::Message() << neo << '/' << stride
                             << '/' << domain);
                auto engine = build(literals, neo, stride, domain);
                ASSERT_NE(nullptr, engine.get());
                EXPECT_EQ(stride, engine->stride);
                EXPECT_EQ(domain, engine->domain);
                FdrCapture capture;
                ASSERT_EQ(HWLM_SUCCESS, capture.scan(engine.get(), data));
                EXPECT_EQ(expected, ordered(capture.matches));
            }
        }
    }
}

TEST(PendingFdrDifferential, EveryAlignmentAndShortBufferBoundary) {
    const std::vector<hwlmLiteral> literals{{"ab", false, 1},
        {"bcdefghi", false, 2}, {"hi", false, 3}};
    for (bool neo : {false, true}) {
        auto engine = build(literals, neo);
        ASSERT_NE(nullptr, engine.get());
        for (size_t length : {0U, 1U, 7U, 8U, 15U, 16U, 17U, 31U, 32U, 33U}) {
            const std::string data = std::string("abcdefghiabcdefghi")
                .substr(0, std::min(length, size_t(18)));
            const std::string input = data + std::string(length - data.size(), '#');
            const auto expected = reference(literals, input);
            for (size_t alignment = 0; alignment < 32; alignment++) {
                SCOPED_TRACE(::testing::Message() << neo << '/' << length
                             << '/' << alignment);
                FdrCapture capture;
                ASSERT_EQ(HWLM_SUCCESS, capture.scan(engine.get(), input, alignment));
                EXPECT_EQ(expected, ordered(capture.matches));
            }
        }
    }
}

TEST(PendingFdrDifferential, StreamingHistoryDoesNotDuplicateOldMatches) {
    const std::vector<hwlmLiteral> literals{{"abc", false, 1},
        {"bcdefghi", false, 2}, {"hi", false, 3}};
    const std::string data = "#abcdefghi#abc#";
    for (bool neo : {false, true}) {
        auto engine = build(literals, neo);
        ASSERT_NE(nullptr, engine.get());
        for (size_t split = 0; split <= data.size(); split++) {
            SCOPED_TRACE(::testing::Message() << neo << '/' << split);
            FdrCapture capture;
            ASSERT_EQ(HWLM_SUCCESS, capture.scan(engine.get(), data.substr(0, split)));
            const size_t begin = split > 8 ? split - 8 : 0;
            ASSERT_EQ(HWLM_SUCCESS, capture.stream(engine.get(),
                data.substr(begin, split - begin), data.substr(split), split));
            EXPECT_EQ(reference(literals, data), ordered(capture.matches));
        }
    }
}

TEST(PendingFdrDifferential, FloodOptimizationPreservesAllOverlappingReports) {
    const std::vector<hwlmLiteral> literals{{"a", false, 1},
        {"aa", false, 2}, {"aaa", false, 3}, {"baaa", false, 4}};
    const std::string data = "b" + std::string(2048, 'a') + "#baaa";
    const auto expected = reference(literals, data);
    for (bool neo : {false, true}) {
        for (bool flood : {false, true}) {
            auto engine = build(literals, neo, 0, 0, flood);
            ASSERT_NE(nullptr, engine.get());
            FdrCapture capture;
            ASSERT_EQ(HWLM_SUCCESS, capture.scan(engine.get(), data));
            EXPECT_EQ(expected, ordered(capture.matches));
        }
    }
}

TEST(PendingFdrDifferential, TerminationClearsConfirmationScratch) {
    const std::vector<hwlmLiteral> literals{{"abc", false, 1},
        {"bc", false, 2}, {"c", false, 3}};
    for (bool neo : {false, true}) {
        auto engine = build(literals, neo);
        ASSERT_NE(nullptr, engine.get());
        FdrCapture capture;
        capture.stop_after = 1;
        ASSERT_EQ(HWLM_TERMINATED, capture.scan(engine.get(), "abcabc"));
        EXPECT_EQ(1U, capture.matches.size());
        EXPECT_EQ(nullptr, capture.scratch.fdr_conf);
        capture.matches.clear();
        capture.stop_after = 0;
        ASSERT_EQ(HWLM_SUCCESS, capture.scan(engine.get(), "abcabc"));
        EXPECT_EQ(reference(literals, "abcabc"), ordered(capture.matches));
    }
}

} // namespace
#endif // HS_ENABLE_PENDING_UT
