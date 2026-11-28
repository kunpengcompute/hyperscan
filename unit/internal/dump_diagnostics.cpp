// Pending UT: excluded from CMake and disabled unless explicitly opted in.
#if defined(HS_ENABLE_PENDING_UT) && HS_ENABLE_PENDING_UT
#include "config.h"
#ifdef DUMP_SUPPORT
#include "unit/pending_ut_util.h"
#include "rose/rose_build_dump.h"
#include "rose/rose_build_impl.h"
#include "rose/rose_build_matchers.h"
#include "fdr/fdr_dump.h"
#include "fdr/fdr_confirm.h"
#include "fdr/fdr_internal.h"
#include "fdr/teddy_internal.h"
#include "nfa/nfa_internal.h"
#include "smallwrite/smallwrite_build.h"
#include "som/slot_manager.h"
#include "util/boundary_reports.h"
#include "util/compile_context.h"
#include "util/dump_util.h"
#include "util/exhaust.h"
#include "util/report_manager.h"
#include <limits>

namespace {
using namespace pending_ut;
using namespace ue2;

template<class T> void put(std::vector<u8> &bytes, size_t offset, const T &value) {
    ASSERT_LE(offset, bytes.size());
    ASSERT_LE(sizeof(value), bytes.size() - offset);
    std::memcpy(bytes.data() + offset, &value, sizeof(value));
}

const RoseEngine *asRose(const std::vector<u8> &bytes) {
    // Dump readers copy headers, so synthetic input need not be SIMD aligned.
    return reinterpret_cast<const RoseEngine *>(bytes.data());
}

std::vector<u8> emptyRose() {
    RoseEngine header{};
    header.size = sizeof(header);
    std::vector<u8> bytes(header.size);
    put(bytes, 0, header);
    return bytes;
}

TEST(PendingDumpDiagnostics, BoundedReadsPreserveDestinationOnFailure) {
    const u8 bytes[] = {0, 1, 2, 3, 4, 5, 6, 7};
    DumpBuffer reader(bytes, sizeof(bytes));
    u32 expected;
    std::memcpy(&expected, bytes + 1, sizeof(expected));
    u32 value = 0;
    ASSERT_TRUE(reader.read(1, value));
    EXPECT_EQ(expected, value);
    value = 0x12345678;
    EXPECT_FALSE(reader.read(6, value));
    EXPECT_EQ(0x12345678U, value);
    EXPECT_TRUE(reader.contains(sizeof(bytes), 0));
    EXPECT_FALSE(reader.contains(sizeof(bytes), 1));
    EXPECT_FALSE(reader.containsArray(1, std::numeric_limits<size_t>::max(), 4));
    EXPECT_FALSE(reader.containsArray(0, 1, 0));
    EXPECT_FALSE(reader.slice(9, 1).read(0, value));
    EXPECT_FALSE(DumpBuffer(nullptr, 100).read(0, value));
    EXPECT_TRUE(reader.slice(1, 4).read(0, value));
    EXPECT_EQ(expected, value);
}

TEST(PendingDumpDiagnostics, EmptyLayoutAndNullInputsAreHandled) {
    OutputFile output;
    ASSERT_NE(nullptr, output.get());
    const auto bytes = emptyRose();
    EXPECT_TRUE(dumpBytecodeLayout(asRose(bytes), bytes.size(), output.get()));
    EXPECT_TRUE(dumpComponentSummary(asRose(bytes), bytes.size(), output.get(), 0));
    EXPECT_FALSE(dumpBytecodeLayout(nullptr, 0, output.get()));
    EXPECT_FALSE(dumpComponentSummary(nullptr, 0, output.get()));
    EXPECT_FALSE(dumpLilySlots(nullptr, 0, {}, {}, output.get()));
    EXPECT_FALSE(dumpConfirmChains(nullptr, 0, output.get()));
    EXPECT_FALSE(dumpBytecodeLayout(asRose(bytes), bytes.size(), nullptr));
    EXPECT_FALSE(dumpConfirmChains(nullptr, 0, nullptr));
}

TEST(PendingDumpDiagnostics, SingleLilyChecksIdZeroNulAndQuietMetadata) {
    const size_t base = ROUNDUP_CL(sizeof(RoseEngine));
    RoseEngine header{};
    header.lilyOffset = base;
    header.size = base + 97;
    std::vector<u8> bytes(header.size);
    put(bytes, 0, header);
    bytes[base] = bytes[base + 16] = bytes[base + 96] = 1;
    put(bytes, base + 32, u32(0));
    put(bytes, base + 64, u32(INVALID_EKEY));
    std::vector<LilyDumpEntry> slots{
        {std::string(1, '\0'), 0, 0, INVALID_EKEY, HS_FLAG_QUIET}};
    OutputFile output;
    ASSERT_NE(nullptr, output.get());
    EXPECT_TRUE(dumpLilySlots(asRose(bytes), bytes.size(), slots, {}, output.get()));
    EXPECT_NE(std::string::npos, output.text().find("source-check=OK"));
    slots[0].external_report = 1;
    EXPECT_FALSE(dumpLilySlots(asRose(bytes), bytes.size(), slots, {}, output.get()));
    EXPECT_FALSE(dumpLilySlots(asRose(bytes), bytes.size() - 1, {}, {}, output.get()));
}

TEST(PendingDumpDiagnostics, TeddyUsesBucketOrderAndRejectsInvalidLengths) {
    const size_t base = ROUNDUP_CL(sizeof(RoseEngine));
    lilyTeddy teddy{};
    teddy.engineID = 19;
    teddy.size = 448;
    teddy.numStrings = 2;
    teddy.maxStringLen = 4;
    teddy.lilyReportOffset = 192;
    teddy.lilyEkeyOffset = 256;
    teddy.lilyLenOffset = 320;
    teddy.lilyQuietOffset = 384;
    RoseEngine header{};
    header.lilyForTeddyOffset = base;
    header.ekeyCount = 2;
    header.size = base + teddy.size;
    std::vector<u8> bytes(header.size);
    put(bytes, 0, header);
    put(bytes, base, teddy);
    std::memset(bytes.data() + base + 64, 0xff, 128);
    std::vector<LilyDumpEntry> slots{
        {"zz", 1, 200, 0, 0}, {"aaaa", 2, 100, 1, HS_FLAG_QUIET}};
    for (size_t i = 0; i < slots.size(); i++) {
        const std::string &s = slots[i].literal;
        put(bytes, base + teddy.lilyReportOffset + i * 4, slots[i].external_report);
        put(bytes, base + teddy.lilyEkeyOffset + i * 4, slots[i].ekey);
        put(bytes, base + teddy.lilyLenOffset + i * 4, u32(s.size()));
        for (size_t pos = 0; pos < 4; pos++) {
            if (pos >= s.size()) {
                for (size_t nibble = 0; nibble < 32; nibble++) {
                    bytes[base + 64 + pos * 32 + nibble] &= ~(1U << i);
                }
            } else {
                const u8 c = s[s.size() - 1 - pos];
                bytes[base + 64 + pos * 32 + (c & 15)] &= ~(1U << i);
                bytes[base + 64 + pos * 32 + 16 + (c >> 4)] &= ~(1U << i);
            }
        }
    }
    bytes[base + teddy.lilyQuietOffset] = 2;
    OutputFile output;
    ASSERT_NE(nullptr, output.get());
    ASSERT_TRUE(dumpLilySlots(asRose(bytes), bytes.size(), {}, slots, output.get()));
    EXPECT_NE(std::string::npos, output.text().find("slot=0 bit=0x01 report=200"));
    std::swap(slots[0], slots[1]);
    EXPECT_FALSE(dumpLilySlots(asRose(bytes), bytes.size(), {}, slots, output.get()));
    EXPECT_TRUE(dumpBytecodeLayout(asRose(bytes), bytes.size(), output.get()));
    put(bytes, base + teddy.lilyLenOffset, u32(8));
    EXPECT_FALSE(dumpBytecodeLayout(asRose(bytes), bytes.size(), output.get()));
}

TEST(PendingDumpDiagnostics, ComponentsDeduplicateAliasesAndDetectOverlap) {
    const size_t info_offset = ROUNDUP_CL(sizeof(RoseEngine));
    const size_t first = ROUNDUP_CL(info_offset + 3 * sizeof(NfaInfo));
    const size_t second = first + sizeof(NFA) + 64;
    RoseEngine header{};
    header.size = second + sizeof(NFA) + 128;
    header.queueCount = 3;
    header.nfaInfoOffset = info_offset;
    header.outfixEndQueue = header.leftfixBeginQueue = 3;
    std::vector<u8> bytes(header.size);
    put(bytes, 0, header);
    NfaInfo info{};
    info.nfaOffset = first;
    put(bytes, info_offset, info);
    put(bytes, info_offset + 2 * sizeof(info), info);
    info.nfaOffset = second;
    put(bytes, info_offset + sizeof(info), info);
    NFA nfa{};
    nfa.type = LIMEX_NFA_32;
    nfa.length = sizeof(nfa) + 64;
    nfa.streamStateSize = 64;
    put(bytes, first, nfa);
    nfa.type = SHENG_NFA;
    nfa.length = sizeof(nfa) + 128;
    nfa.streamStateSize = 8;
    put(bytes, second, nfa);
    OutputFile output;
    ASSERT_NE(nullptr, output.get());
    EXPECT_TRUE(dumpComponentSummary(asRose(bytes), bytes.size(), output.get(), 1));
    EXPECT_NE(std::string::npos, output.text().find(" | 2 | 1 | "));
    EXPECT_TRUE(dumpBytecodeLayout(asRose(bytes), bytes.size(), output.get()));
    header.outfixEndQueue = header.leftfixBeginQueue = 2;
    header.roseCount = 1;
    header.leftOffset = info_offset; // Deliberately aliases the NfaInfo array.
    put(bytes, 0, header);
    EXPECT_FALSE(dumpBytecodeLayout(asRose(bytes), bytes.size(), output.get()));
}

TEST(PendingDumpDiagnostics, ConfirmationCollisionsAndMalformedHashWidth) {
    Teddy header{}; // Common FDR/Teddy header fields consumed by the dumper.
    header.engineID = 0;
    header.numStrings = 3;
    header.confOffset = ROUNDUP_CL(sizeof(FDR));
    const size_t base = header.confOffset + 64;
    const size_t index = ROUNDUP_N(sizeof(FDRConfirm), alignof(u32));
    const size_t entries = ROUNDUP_N(index + 4 * sizeof(u32), alignof(LitInfo));
    header.floodOffset = ROUNDUP_CL(base + entries + 3 * sizeof(LitInfo));
    header.size = header.floodOffset + 64;
    std::vector<u8> bytes(header.size);
    put(bytes, 0, header);
    put(bytes, header.confOffset, u32(64));
    FDRConfirm confirm{};
    confirm.nBits = 2;
    confirm.groups = 1;
    put(bytes, base, confirm);
    put(bytes, base + index + sizeof(u32), u32(entries));
    put(bytes, base + index + 2 * sizeof(u32), u32(entries + 2 * sizeof(LitInfo)));
    LitInfo entry{};
    entry.size = 1;
    entry.msk = 0xff;
    entry.v = 'a';
    entry.groups = 1;
    for (unsigned i = 0; i < 3; i++) {
        entry.id = i;
        entry.next = i == 0;
        put(bytes, base + entries + i * sizeof(entry), entry);
    }
    const auto *engine = reinterpret_cast<const FDR *>(bytes.data());
    OutputFile output;
    ASSERT_NE(nullptr, output.get());
    EXPECT_TRUE(dumpConfirmChains(engine, bytes.size(), output.get()));
    EXPECT_NE(std::string::npos,
        output.text().find("average_nonempty_chain=1.50 longest_chain=2"));
    confirm.nBits = 32;
    put(bytes, base, confirm);
    EXPECT_FALSE(dumpConfirmChains(engine, bytes.size(), output.get()));
    EXPECT_FALSE(dumpConfirmChains(engine, sizeof(Teddy) - 1, output.get()));
}

TEST(PendingDumpDiagnostics, RuleDependenciesPreserveIdsFragmentsAndCycles) {
    ue2::Grey grey(false);
    CompileContext cc(false, false, get_current_target(), grey);
    ReportManager reports(grey);
    SomSlotManager som(8);
    auto small = makeSmallWriteBuilder(2, reports, cc);
    BoundaryReports boundary;
    auto owner = makeRoseBuilder(reports, som, *small, cc, boundary);
    ASSERT_NE(nullptr, owner.get());
    auto &build = static_cast<RoseBuildImpl &>(*owner);
    const u32 id = reports.getInternalId(makeCallback(0, 0));
    const u32 literal_id = build.getLiteralId(ue2_literal("ab", false), 0,
                                              ROSE_FLOATING);
    const RoseVertex first = add_vertex(build.g);
    const RoseVertex second = add_vertex(build.g);
    build.g[first].index = 2;
    build.g[second].index = 3;
    build.g[first].literals.insert(literal_id);
    build.g[second].reports.insert(id);
    add_edge(build.root, first, build.g);
    add_edge(first, second, build.g);
    add_edge(second, first, build.g); // Reachability must reach a fixed point.
    const std::vector<LitFragment> fragments{
        {9, ue2_literal("ab", false), 1, literal_id}};
    const auto bytes = emptyRose();
    OutputFile output;
    ASSERT_NE(nullptr, output.get());
    EXPECT_TRUE(dumpRuleDependencies(build, fragments, {}, {}, {},
        asRose(bytes), bytes.size(), output.get()));
    const std::string text = output.text();
    EXPECT_NE(std::string::npos, text.find("External ID,Internal Report"));
    EXPECT_NE(std::string::npos, text.find("0,0,"));
    EXPECT_NE(std::string::npos, text.find(",direct,3,"));
    EXPECT_NE(std::string::npos, text.find(",reachable,2,"));
    EXPECT_NE(std::string::npos, text.find("\"ab\",9,"));
    build.g[second].reports.insert(999999);
    EXPECT_FALSE(dumpRuleDependencies(build, fragments, {}, {}, {},
        asRose(bytes), bytes.size(), output.get()));
}

TEST(PendingDumpDiagnostics, SnapshotDoesNotConsumeTeddyPriorityQueue) {
    ue2::Grey grey(false);
    CompileContext cc(false, false, get_current_target(), grey);
    ReportManager reports(grey);
    SomSlotManager som(8);
    auto small = makeSmallWriteBuilder(2, reports, cc);
    BoundaryReports boundary;
    auto owner = makeRoseBuilder(reports, som, *small, cc, boundary);
    ASSERT_NE(nullptr, owner.get());
    auto &build = static_cast<RoseBuildImpl &>(*owner);
    build.lilyForTeddyPQ.push({"aaaa", {1, 100, INVALID_EKEY, 0}});
    build.lilyForTeddyPQ.push({"zz", {2, 200, INVALID_EKEY, HS_FLAG_QUIET}});
    const auto slots = collectLilyDumpSlots(build, true);
    ASSERT_EQ(2U, slots.size());
    EXPECT_EQ(2U, build.lilyForTeddyPQ.size());
    EXPECT_EQ("zz", build.lilyForTeddyPQ.top().first);
    EXPECT_EQ("zz", slots[0].literal);
    EXPECT_EQ(200U, slots[0].external_report);
    EXPECT_EQ(unsigned(HS_FLAG_QUIET), slots[0].flags);
    EXPECT_EQ("aaaa", slots[1].literal);
    EXPECT_EQ(100U, slots[1].external_report);
}

} // namespace
#endif // DUMP_SUPPORT
#endif // HS_ENABLE_PENDING_UT
