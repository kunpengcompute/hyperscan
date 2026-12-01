// Pending UT: intentionally not part of unit-hyperscan's source list.
#if defined(HS_ENABLE_PENDING_UT) && HS_ENABLE_PENDING_UT
#include "unit/pending_ut_util.h"
#include "rose/rose_common.h"

namespace {
using namespace pending_ut;

TEST(PendingBlockRegression, SeparateScansDoNotJoinMatches) {
    Engine engine;
    ASSERT_EQ(HS_SUCCESS, engine.compile({literal("ABCD", 1)}));
    Capture first, second, reassembled;
    ASSERT_EQ(HS_SUCCESS, engine.scan("xxAB", first));
    ASSERT_EQ(HS_SUCCESS, engine.scan("CDyy", second));
    EXPECT_TRUE(first.matches.empty());
    EXPECT_TRUE(second.matches.empty());
    ASSERT_EQ(HS_SUCCESS, engine.scan("xxABCDyy", reassembled));
    EXPECT_EQ(ordered(std::vector<Match>{{1, 6}}), ordered(reassembled.matches));
}

TEST(PendingBlockRegression, StreamingJoinsEveryPossibleSplit) {
    Engine engine;
    ASSERT_EQ(HS_SUCCESS, engine.compile({literal("ABCD", 1)}, HS_MODE_STREAM));
    const std::string data = "xxABCDyy";
    for (size_t split = 0; split <= data.size(); split++) {
        SCOPED_TRACE(split);
        Stream stream;
        Capture capture;
        ASSERT_EQ(HS_SUCCESS, hs_open_stream(engine.db, 0, &stream.id));
        ASSERT_EQ(HS_SUCCESS, hs_scan_stream(stream.id, data.data(), split, 0,
            engine.scratch, Capture::callback, &capture));
        ASSERT_EQ(HS_SUCCESS, hs_scan_stream(stream.id, data.data() + split,
            data.size() - split, 0, engine.scratch, Capture::callback, &capture));
        ASSERT_EQ(HS_SUCCESS, stream.close(engine.scratch, capture));
        EXPECT_EQ(ordered(std::vector<Match>{{1, 6}}), ordered(capture.matches));
    }
}

TEST(PendingBlockRegression, VectoredJoinsBuffersIncludingEmptyElements) {
    Engine engine;
    ASSERT_EQ(HS_SUCCESS, engine.compile({literal("ABCD", 1)}, HS_MODE_VECTORED));
    const char *buffers[] = {"xxA", "", "B", "", "CDyy"};
    const unsigned sizes[] = {3, 0, 1, 0, 4};
    Capture capture;
    ASSERT_EQ(HS_SUCCESS, hs_scan_vector(engine.db, buffers, sizes, 5, 0,
        engine.scratch, Capture::callback, &capture));
    EXPECT_EQ(ordered(std::vector<Match>{{1, 6}}), ordered(capture.matches));
}

TEST(PendingBlockRegression, VectoredCallsDoNotShareMatchingState) {
    Engine engine;
    ASSERT_EQ(HS_SUCCESS, engine.compile({literal("ABCD", 1)}, HS_MODE_VECTORED));
    const char *first[] = {"AB"};
    const char *second[] = {"CD"};
    const unsigned sizes[] = {2};
    Capture a, b;
    ASSERT_EQ(HS_SUCCESS, hs_scan_vector(engine.db, first, sizes, 1, 0,
        engine.scratch, Capture::callback, &a));
    ASSERT_EQ(HS_SUCCESS, hs_scan_vector(engine.db, second, sizes, 1, 0,
        engine.scratch, Capture::callback, &b));
    EXPECT_TRUE(a.matches.empty());
    EXPECT_TRUE(b.matches.empty());
}

TEST(PendingBlockRegression, SmallBlockBoundaryKeepsExactOffsets) {
    Engine engine;
    const std::vector<Pattern> patterns{literal("a", 1), literal("bc", 2),
        {"x[0-9]{2}y", 0, 3}};
    ASSERT_EQ(HS_SUCCESS, engine.compile(patterns));
    ASSERT_EQ(ROSE_RUNTIME_FULL_ROSE, engine.rose()->runtimeImpl);
    for (unsigned size : {ROSE_SMALL_BLOCK_LEN - 1U, unsigned(ROSE_SMALL_BLOCK_LEN),
                           ROSE_SMALL_BLOCK_LEN + 1U, 63U, 64U, 65U}) {
        SCOPED_TRACE(size);
        std::string data(size, '#');
        data.replace(size - 7, 7, "abcx12y");
        Capture capture;
        ASSERT_EQ(HS_SUCCESS, engine.scan(data, capture));
        const std::vector<Match> expected{{1, size - 6U}, {2, size - 4U}, {3, size}};
        EXPECT_EQ(ordered(expected), ordered(capture.matches));
    }
}

TEST(PendingBlockRegression, BufferAlignmentDoesNotChangeResults) {
    Engine engine;
    ASSERT_EQ(HS_SUCCESS, engine.compile({literal("a", 1), literal("bc", 2),
        literal("defg", 3)}));
    const std::string data = "abcdefg";
    for (size_t prefix = 0; prefix < 32; prefix++) {
        SCOPED_TRACE(prefix);
        const std::string allocation = std::string(prefix, '#') + data + "####";
        Capture capture;
        ASSERT_EQ(HS_SUCCESS, hs_scan(engine.db, allocation.data() + prefix,
            data.size(), 0, engine.scratch, Capture::callback, &capture));
        const std::vector<Match> expected{{1, 1}, {2, 3}, {3, 7}};
        EXPECT_EQ(ordered(expected), ordered(capture.matches));
    }
}

TEST(PendingBlockRegression, EodAnchorSeesEachIndependentBlockEnd) {
    Engine engine;
    ASSERT_EQ(HS_SUCCESS, engine.compile({{"ab\\z", 0, 1}}));
    Capture matched, rejected;
    ASSERT_EQ(HS_SUCCESS, engine.scan("ab", matched));
    ASSERT_EQ(HS_SUCCESS, engine.scan("abc", rejected));
    EXPECT_EQ(ordered(std::vector<Match>{{1, 2}}), ordered(matched.matches));
    EXPECT_TRUE(rejected.matches.empty());
}

TEST(PendingBlockRegression, StreamingEodAnchorWaitsUntilClose) {
    Engine engine;
    ASSERT_EQ(HS_SUCCESS, engine.compile({{"ab\\z", 0, 1}}, HS_MODE_STREAM));
    Stream stream;
    Capture capture;
    ASSERT_EQ(HS_SUCCESS, hs_open_stream(engine.db, 0, &stream.id));
    ASSERT_EQ(HS_SUCCESS, hs_scan_stream(stream.id, "ab", 2, 0,
        engine.scratch, Capture::callback, &capture));
    EXPECT_TRUE(capture.matches.empty());
    ASSERT_EQ(HS_SUCCESS, stream.close(engine.scratch, capture));
    EXPECT_EQ(ordered(std::vector<Match>{{1, 2}}), ordered(capture.matches));
}

TEST(PendingBlockRegression, EmptyBlockDoesNotFlushOldLilyMatches) {
    Engine engine;
    ASSERT_EQ(HS_SUCCESS, engine.compile({literal("a", 1), literal("bc", 2)}));
    Capture first, empty, absent;
    ASSERT_EQ(HS_SUCCESS, engine.scan("abc", first));
    ASSERT_EQ(HS_SUCCESS, engine.scan("", empty));
    ASSERT_EQ(HS_SUCCESS, engine.scan("####", absent));
    EXPECT_EQ(2U, first.matches.size());
    EXPECT_TRUE(empty.matches.empty());
    EXPECT_TRUE(absent.matches.empty());
}

TEST(PendingBlockRegression, SingleMatchResetsBetweenVectorCalls) {
    Engine engine;
    ASSERT_EQ(HS_SUCCESS, engine.compile({literal("ab", 9, HS_FLAG_SINGLEMATCH)},
        HS_MODE_VECTORED));
    const char *buffers[] = {"a", "bab"};
    const unsigned sizes[] = {1, 3};
    for (unsigned repeat = 0; repeat < 3; repeat++) {
        Capture capture;
        ASSERT_EQ(HS_SUCCESS, hs_scan_vector(engine.db, buffers, sizes, 2, 0,
            engine.scratch, Capture::callback, &capture));
        EXPECT_EQ(ordered(std::vector<Match>{{9, 2}}), ordered(capture.matches));
    }
}

TEST(PendingBlockRegression, ModeMismatchDoesNotPoisonScratch) {
    Engine engine;
    ASSERT_EQ(HS_SUCCESS, engine.compile({literal("ab", 1)}));
    const char *buffers[] = {"ab"};
    const unsigned sizes[] = {2};
    Capture invalid, valid;
    EXPECT_EQ(HS_DB_MODE_ERROR, hs_scan_vector(engine.db, buffers, sizes, 1, 0,
        engine.scratch, Capture::callback, &invalid));
    EXPECT_TRUE(invalid.matches.empty());
    ASSERT_EQ(HS_SUCCESS, engine.scan("ab", valid));
    EXPECT_EQ(ordered(std::vector<Match>{{1, 2}}), ordered(valid.matches));
}

TEST(PendingBlockRegression, LiteralResultsAgreeAcrossAllThreeModes) {
    const std::vector<Pattern> patterns{literal("a", 1), literal("bc", 2),
        literal("Ab", 3, HS_FLAG_CASELESS)};
    const std::string data = "abcAb";
    const std::vector<Match> expected{{1, 1}, {2, 3}, {3, 2}, {3, 5}};
    for (unsigned mode : {HS_MODE_BLOCK, HS_MODE_STREAM, HS_MODE_VECTORED}) {
        SCOPED_TRACE(mode);
        Engine engine;
        Capture capture;
        ASSERT_EQ(HS_SUCCESS, engine.compile(patterns, mode));
        if (mode == HS_MODE_BLOCK) {
            ASSERT_EQ(HS_SUCCESS, engine.scan(data, capture));
        } else if (mode == HS_MODE_STREAM) {
            Stream stream;
            ASSERT_EQ(HS_SUCCESS, hs_open_stream(engine.db, 0, &stream.id));
            for (size_t pos = 0; pos < data.size(); pos++) {
                ASSERT_EQ(HS_SUCCESS, hs_scan_stream(stream.id, data.data() + pos,
                    1, 0, engine.scratch, Capture::callback, &capture));
            }
            ASSERT_EQ(HS_SUCCESS, stream.close(engine.scratch, capture));
        } else {
            const char *buffers[] = {data.data(), data.data() + 2};
            const unsigned sizes[] = {2, unsigned(data.size() - 2)};
            ASSERT_EQ(HS_SUCCESS, hs_scan_vector(engine.db, buffers, sizes, 2, 0,
                engine.scratch, Capture::callback, &capture));
        }
        EXPECT_EQ(ordered(expected), ordered(capture.matches));
    }
}

} // namespace
#endif // HS_ENABLE_PENDING_UT
