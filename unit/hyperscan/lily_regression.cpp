// Pending UT: no CMake registration and no execution in the normal UT suite.
#if defined(HS_ENABLE_PENDING_UT) && HS_ENABLE_PENDING_UT
#include "unit/pending_ut_util.h"
#include <cstdlib>

namespace {
using namespace pending_ut;

TEST(PendingLilyRegression, DuplicateLiteralDifferentReportIds) {
    Engine engine;
    ASSERT_EQ(HS_SUCCESS, engine.compile({literal("a", 0), literal("a", 9001)}))
        << engine.message();
    ASSERT_NE(0U, engine.rose()->lilyOffset);
    Capture capture;
    ASSERT_EQ(HS_SUCCESS, engine.scan("aa", capture));
    const std::vector<Match> expected{{0, 1}, {9001, 1}, {0, 2}, {9001, 2}};
    EXPECT_EQ(ordered(expected), ordered(capture.matches));
}

TEST(PendingLilyRegression, DuplicateShortLiteralDifferentReportIds) {
    Engine engine;
    ASSERT_EQ(HS_SUCCESS, engine.compile({literal("ab", 101), literal("ab", 202)}));
    ASSERT_NE(0U, engine.rose()->lilyForTeddyOffset);
    Capture capture;
    ASSERT_EQ(HS_SUCCESS, engine.scan("abxab", capture));
    const std::vector<Match> expected{{101, 2}, {202, 2}, {101, 5}, {202, 5}};
    EXPECT_EQ(ordered(expected), ordered(capture.matches));
}

TEST(PendingLilyRegression, QuietPatternTriggersCombination) {
    Engine engine;
    const std::vector<Pattern> patterns{literal("a", 10, HS_FLAG_QUIET),
        literal("bc", 20, HS_FLAG_QUIET),
        {"10 & 20", HS_FLAG_COMBINATION | HS_FLAG_SINGLEMATCH, 100}};
    ASSERT_EQ(HS_SUCCESS, engine.compile(patterns)) << engine.message();
    Capture capture;
    ASSERT_EQ(HS_SUCCESS, engine.scan("abc", capture));
    const std::vector<Match> expected{{100, 3}};
    EXPECT_EQ(expected, capture.matches);
}

TEST(PendingLilyRegression, QuietDuplicateDoesNotSuppressVisibleRule) {
    Engine engine;
    const std::vector<Pattern> patterns{literal("a", 10, HS_FLAG_QUIET),
        literal("a", 20), {"10", HS_FLAG_COMBINATION | HS_FLAG_SINGLEMATCH, 30}};
    ASSERT_EQ(HS_SUCCESS, engine.compile(patterns)) << engine.message();
    Capture capture;
    ASSERT_EQ(HS_SUCCESS, engine.scan("aa", capture));
    const std::vector<Match> expected{{20, 1}, {20, 2}, {30, 1}};
    EXPECT_EQ(ordered(expected), ordered(capture.matches));
}

TEST(PendingLilyRegression, SingleMatchAppliesPerBlockAndReportId) {
    Engine engine;
    ASSERT_EQ(HS_SUCCESS, engine.compile({literal("a", 10, HS_FLAG_SINGLEMATCH),
        literal("bc", 20, HS_FLAG_SINGLEMATCH)}));
    for (unsigned repeat = 0; repeat < 3; repeat++) {
        SCOPED_TRACE(repeat);
        Capture capture;
        ASSERT_EQ(HS_SUCCESS, engine.scan("abcabc", capture));
        const std::vector<Match> expected{{10, 1}, {20, 3}};
        EXPECT_EQ(ordered(expected), ordered(capture.matches));
    }
}

TEST(PendingLilyRegression, SameIdSingleMatchDoesNotReportEachPattern) {
    Engine engine;
    ASSERT_EQ(HS_SUCCESS, engine.compile({literal("a", 42, HS_FLAG_SINGLEMATCH),
        literal("bc", 42, HS_FLAG_SINGLEMATCH)}));
    Capture capture;
    ASSERT_EQ(HS_SUCCESS, engine.scan("abcabc", capture));
    ASSERT_EQ(1U, capture.matches.size());
    EXPECT_EQ(42U, capture.matches[0].id);
    EXPECT_EQ(1U, capture.matches[0].end);
}

TEST(PendingLilyRegression, MixedLilyAndRoseKeepAllMatches) {
    Engine engine;
    const std::vector<Pattern> patterns{literal("a", 10), literal("bc", 20),
        {"x[0-9]{2}y", 0, 30}};
    ASSERT_EQ(HS_SUCCESS, engine.compile(patterns)) << engine.message();
    ASSERT_NE(0U, engine.rose()->lilyOffset);
    ASSERT_NE(0U, engine.rose()->lilyForTeddyOffset);
    Capture capture;
    ASSERT_EQ(HS_SUCCESS, engine.scan("abcx12ya", capture));
    const std::vector<Match> expected{{10, 1}, {20, 3}, {30, 7}, {10, 8}};
    EXPECT_EQ(ordered(expected), ordered(capture.matches));
}

TEST(PendingLilyRegression, SameEndOffsetDifferentIds) {
    Engine engine;
    ASSERT_EQ(HS_SUCCESS, engine.compile({literal("a", 1), literal("ba", 2),
        literal("cba", 3), literal("dcba", 4)}));
    Capture capture;
    ASSERT_EQ(HS_SUCCESS, engine.scan("dcba", capture));
    const std::vector<Match> expected{{1, 4}, {2, 4}, {3, 4}, {4, 4}};
    // Different IDs at the same offset have no required ID ordering.
    EXPECT_EQ(ordered(expected), ordered(capture.matches));
}

TEST(PendingLilyRegression, CallbackStopThenReuseScratch) {
    Engine engine;
    ASSERT_EQ(HS_SUCCESS, engine.compile({literal("a", 10), literal("bc", 20)}));
    Capture stopped;
    stopped.stop_after = 1;
    EXPECT_EQ(HS_SCAN_TERMINATED, engine.scan("abcabc", stopped));
    ASSERT_EQ(1U, stopped.matches.size());
    Capture resumed;
    ASSERT_EQ(HS_SUCCESS, engine.scan("abcabc", resumed));
    const std::vector<Match> expected{{10, 1}, {20, 3}, {10, 4}, {20, 6}};
    EXPECT_EQ(ordered(expected), ordered(resumed.matches));
}

TEST(PendingLilyRegression, StopAtEachCallbackDoesNotLeakPendingReports) {
    Engine engine;
    ASSERT_EQ(HS_SUCCESS, engine.compile({literal("a", 1), literal("bc", 2),
        literal("def", 3)}));
    for (size_t limit = 1; limit < 6; limit++) {
        Capture stopped;
        stopped.stop_after = limit;
        ASSERT_EQ(HS_SCAN_TERMINATED, engine.scan("abcdefabcdef", stopped));
        EXPECT_EQ(limit, stopped.matches.size());
        Capture empty;
        ASSERT_EQ(HS_SUCCESS, engine.scan("zzzz", empty));
        EXPECT_TRUE(empty.matches.empty());
    }
}

TEST(PendingLilyRegression, EmbeddedNulAndHighBytesUseExplicitInputLength) {
    Engine engine;
    const std::string binary("\0\x80\xff", 3);
    ASSERT_EQ(HS_SUCCESS, engine.compile({literal(std::string(1, '\0'), 0),
        literal(binary, 4000000000U), literal(std::string(1, char(0xff)), 99)}));
    Capture capture;
    ASSERT_EQ(HS_SUCCESS, engine.scan(binary + binary, capture));
    const std::vector<Match> expected{{0, 1}, {0, 4}, {4000000000U, 3},
        {4000000000U, 6}, {99, 3}, {99, 6}};
    EXPECT_EQ(ordered(expected), ordered(capture.matches));
}

TEST(PendingLilyRegression, CaselessAndCasefulCopiesStayIndependent) {
    Engine engine;
    ASSERT_EQ(HS_SUCCESS, engine.compile({literal("Ab", 10),
        literal("Ab", 20, HS_FLAG_CASELESS), literal("a", 30)}));
    Capture capture;
    ASSERT_EQ(HS_SUCCESS, engine.scan("Ab-aB-ab", capture));
    const std::vector<Match> expected{{10, 2}, {20, 2}, {20, 5},
        {20, 8}, {30, 4}, {30, 7}};
    EXPECT_EQ(ordered(expected), ordered(capture.matches));
}

TEST(PendingLilyRegression, SingleByteCapacityOverflowFallsBackCorrectly) {
    Engine engine;
    std::vector<Pattern> patterns;
    std::vector<Match> expected;
    for (unsigned i = 0; i < 9; i++) {
        patterns.push_back(literal(std::string(1, char('a' + i)), 100 + i));
        expected.push_back({100 + i, i + 1});
    }
    ASSERT_EQ(HS_SUCCESS, engine.compile(patterns));
    ASSERT_NE(0U, engine.rose()->lilyOffset);
    Capture capture;
    ASSERT_EQ(HS_SUCCESS, engine.scan("abcdefghi", capture));
    EXPECT_EQ(ordered(expected), ordered(capture.matches));
}

TEST(PendingLilyRegression, NinthShortLiteralUsesFallbackAlongsideTeddy) {
    Engine engine;
    std::vector<Pattern> patterns;
    std::vector<Match> expected;
    std::string data;
    for (unsigned i = 0; i < 9; i++) {
        const std::string value(2, char('a' + i));
        patterns.push_back(literal(value, 100 + i));
        data += value + '#';
        expected.push_back({100 + i, i * 3 + 2});
    }
    ASSERT_EQ(HS_SUCCESS, engine.compile(patterns));
    // Eight slots remain in LilyForTeddy; the ninth literal uses the fallback.
    ASSERT_NE(0U, engine.rose()->lilyForTeddyOffset);
    Capture capture;
    ASSERT_EQ(HS_SUCCESS, engine.scan(data, capture));
    EXPECT_EQ(ordered(expected), ordered(capture.matches));
}

TEST(PendingLilyRegression, ClonedScratchHasIndependentPendingState) {
    Engine engine;
    ASSERT_EQ(HS_SUCCESS, engine.compile({literal("a", 1), literal("bc", 2)}));
    hs_scratch_t *raw_clone = nullptr;
    ASSERT_EQ(HS_SUCCESS, hs_clone_scratch(engine.scratch, &raw_clone));
    std::unique_ptr<hs_scratch_t, decltype(&hs_free_scratch)> clone(
        raw_clone, &hs_free_scratch);
    Capture stopped;
    stopped.stop_after = 1;
    ASSERT_EQ(HS_SCAN_TERMINATED, engine.scan("abc", stopped));
    Capture clean;
    ASSERT_EQ(HS_SUCCESS, hs_scan(engine.db, "abc", 3, 0, clone.get(),
        Capture::callback, &clean));
    const std::vector<Match> expected{{1, 1}, {2, 3}};
    EXPECT_EQ(ordered(expected), ordered(clean.matches));
}

TEST(PendingLilyRegression, ScratchCanAlternateBetweenDifferentDatabases) {
    Engine first, second;
    ASSERT_EQ(HS_SUCCESS, first.compile({literal("a", 1)}));
    ASSERT_EQ(HS_SUCCESS, second.compile({literal("bc", 2), literal("def", 3)}));
    ASSERT_EQ(HS_SUCCESS, hs_alloc_scratch(second.db, &first.scratch));
    for (unsigned i = 0; i < 3; i++) {
        Capture a, b;
        ASSERT_EQ(HS_SUCCESS, first.scan("abc", a));
        ASSERT_EQ(HS_SUCCESS, hs_scan(second.db, "abcdef", 6, 0, first.scratch,
            Capture::callback, &b));
        EXPECT_EQ(ordered(std::vector<Match>{{1, 1}}), ordered(a.matches));
        EXPECT_EQ(ordered(std::vector<Match>{{2, 3}, {3, 6}}), ordered(b.matches));
    }
}

TEST(PendingLilyRegression, SerializedDatabasePreservesShortLiteralResults) {
    Engine original, restored;
    ASSERT_EQ(HS_SUCCESS, original.compile({literal("a", 1), literal("bc", 2),
        literal("defg", 3, HS_FLAG_CASELESS)}));
    char *raw = nullptr;
    size_t size = 0;
    ASSERT_EQ(HS_SUCCESS, hs_serialize_database(original.db, &raw, &size));
    std::unique_ptr<char, decltype(&std::free)> bytes(raw, &std::free);
    ASSERT_EQ(HS_SUCCESS, hs_deserialize_database(bytes.get(), size, &restored.db));
    ASSERT_EQ(HS_SUCCESS, hs_alloc_scratch(restored.db, &restored.scratch));
    Capture before, after;
    ASSERT_EQ(HS_SUCCESS, original.scan("abcDEFG", before));
    ASSERT_EQ(HS_SUCCESS, restored.scan("abcDEFG", after));
    const std::vector<Match> expected{{1, 1}, {2, 3}, {3, 7}};
    EXPECT_EQ(ordered(expected), ordered(before.matches));
    EXPECT_EQ(ordered(expected), ordered(after.matches));
}

TEST(PendingLilyRegression, StartOfMatchRemainsCorrectWithMixedEngines) {
    Engine engine;
    const std::vector<Pattern> patterns{literal("a", 1, HS_FLAG_SOM_LEFTMOST),
        literal("bc", 2, HS_FLAG_SOM_LEFTMOST)};
    ASSERT_EQ(HS_SUCCESS, engine.compile(patterns));
    struct SomCapture {
        std::vector<std::tuple<unsigned, unsigned long long, unsigned long long>> matches;
        static int HS_CDECL callback(unsigned id, unsigned long long from,
                                    unsigned long long to, unsigned, void *ctx) {
            static_cast<SomCapture *>(ctx)->matches.emplace_back(id, from, to);
            return 0;
        }
    } capture;
    ASSERT_EQ(HS_SUCCESS, hs_scan(engine.db, "xabc", 4, 0, engine.scratch,
        SomCapture::callback, &capture));
    std::sort(capture.matches.begin(), capture.matches.end());
    const decltype(capture.matches) expected{{1, 1, 2}, {2, 2, 4}};
    EXPECT_EQ(expected, capture.matches);
}

} // namespace
#endif // HS_ENABLE_PENDING_UT
