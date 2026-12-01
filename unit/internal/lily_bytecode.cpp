// Pending UT: excluded from CMake and disabled unless explicitly opted in.
#if defined(HS_ENABLE_PENDING_UT) && HS_ENABLE_PENDING_UT
#include "unit/pending_ut_util.h"
#include "rose/lily.h"
#include "fdr/teddy_internal.h"
#include "util/exhaust.h"
#include <map>
#include <queue>

namespace {
using namespace pending_ut;
using namespace ue2;

lilyReport report(unsigned id, unsigned flags = 0, u32 ekey = INVALID_EKEY) {
    return {id + 100, id, ekey, flags};
}

struct SingleTable {
    std::map<char, lilyReport> patterns;
    std::vector<u32> reports = std::vector<u32>(8, 0);
    std::vector<u32> ekeys = std::vector<u32>(8, INVALID_EKEY);
    std::vector<u8> masks;
    u8 quiet = 0;
    void build() { masks = KHSEL_BuildLily(patterns, reports, ekeys, quiet); }
    bool accepts(unsigned slot, unsigned char c) const {
        return (masks[c & 15] & masks[16 + (c >> 4)] & (1U << slot)) != 0;
    }
};

TEST(PendingLilyBytecode, EmptyMapProducesInactiveMasks) {
    SingleTable table;
    table.build();
    ASSERT_EQ(32U, table.masks.size());
    EXPECT_EQ(0U, table.quiet);
    for (u8 mask : table.masks) {
        EXPECT_EQ(0U, mask);
    }
}

TEST(PendingLilyBytecode, CapacityBoundaryKeepsEveryReport) {
    for (unsigned count : {1U, 7U, 8U}) {
        SCOPED_TRACE(count);
        SingleTable table;
        for (unsigned i = 0; i < count; i++) {
            table.patterns.emplace(char('a' + i), report(1000 + i, 0, i));
        }
        table.build();
        ASSERT_EQ(32U, table.masks.size());
        for (unsigned slot = 0; slot < count; slot++) {
            EXPECT_EQ(1000U + slot, table.reports[slot]);
            EXPECT_EQ(slot, table.ekeys[slot]);
            for (unsigned c = 0; c < 256; c++) {
                EXPECT_EQ(c == unsigned('a') + slot, table.accepts(slot, c));
            }
        }
    }
}

TEST(PendingLilyBytecode, SparseReportIdsAreNotSlotNumbers) {
    SingleTable table;
    table.patterns.emplace('q', report(4000000000U));
    table.patterns.emplace('a', report(0));
    table.build();
    ASSERT_EQ(2U, table.patterns.size());
    EXPECT_EQ(0U, table.reports[0]);
    EXPECT_EQ(4000000000U, table.reports[1]);
    EXPECT_TRUE(table.accepts(0, 'a'));
    EXPECT_TRUE(table.accepts(1, 'q'));
    EXPECT_FALSE(table.accepts(1, 'a'));
}

TEST(PendingLilyBytecode, QuietBitsFollowSlots) {
    SingleTable table;
    for (unsigned i = 0; i < 8; i++) {
        table.patterns.emplace(char('a' + i),
            report(i, i % 2 ? HS_FLAG_QUIET : 0, 7 - i));
    }
    table.build();
    EXPECT_EQ(0xaaU, table.quiet);
    for (unsigned i = 0; i < 8; i++) {
        EXPECT_EQ(7U - i, table.ekeys[i]);
    }
}

TEST(PendingLilyBytecode, CaselessOnlyFoldsAsciiLetters) {
    for (unsigned c : {unsigned('A'), unsigned('z'), 0U, 0x80U, 0xffU}) {
        SCOPED_TRACE(c);
        SingleTable table;
        table.patterns.emplace(char(c), report(8, HS_FLAG_CASELESS));
        table.build();
        for (unsigned candidate = 0; candidate < 256; candidate++) {
            const bool alpha = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
            const bool expected = candidate == c || (alpha && candidate == (c ^ 32));
            EXPECT_EQ(expected, table.accepts(0, candidate));
        }
    }
}

TEST(PendingLilyBytecode, NibbleCollisionDoesNotLeakBetweenSlots) {
    SingleTable table;
    table.patterns.emplace(char(0x12), report(10));
    table.patterns.emplace(char(0x34), report(20));
    table.build();
    EXPECT_TRUE(table.accepts(0, 0x12));
    EXPECT_TRUE(table.accepts(1, 0x34));
    EXPECT_FALSE(table.accepts(0, 0x14));
    EXPECT_FALSE(table.accepts(1, 0x32));
}

using PendingQueue = std::priority_queue<LilyForTeddyPair,
    std::vector<LilyForTeddyPair>, CompareStringLength>;

struct TeddyTable {
    std::map<std::string, lilyReport> patterns;
    PendingQueue pending;
    std::vector<u32> reports = std::vector<u32>(8, 0);
    std::vector<u32> ekeys = std::vector<u32>(8, INVALID_EKEY);
    std::vector<u32> lengths = std::vector<u32>(8, 0);
    bytecode_ptr<lilyTeddy> engine;
    std::vector<LilyForTeddyPair> order;
    void add(const std::string &s, unsigned id, unsigned flags = 0) {
        pending.push({s, report(id, flags, id + 10)});
    }
    void build() {
        auto copy = pending;
        while (!copy.empty() && order.size() < 8) {
            order.push_back(copy.top());
            copy.pop();
        }
        engine = KHSEL_BuildLilyForTeddy(patterns, pending, reports, ekeys, lengths);
    }
    bool accepts(unsigned slot, unsigned pos, unsigned char c) const {
        const size_t mask = ROUNDUP_CL(sizeof(lilyTeddy)) + pos * 32;
        const u8 lo = readAt<u8>(engine.get(), mask + (c & 15));
        const u8 hi = readAt<u8>(engine.get(), mask + 16 + (c >> 4));
        return ((lo | hi) & (1U << slot)) == 0;
    }
};

TEST(PendingLilyBytecode, TeddySlotsFollowPriorityQueueNotMapOrder) {
    TeddyTable table;
    table.add("aaaa", 100);
    table.add("zz", 200, HS_FLAG_QUIET);
    table.add("mmm", 300);
    table.build();
    ASSERT_NE(nullptr, table.engine.get());
    ASSERT_EQ(3U, table.engine->numStrings);
    ASSERT_EQ("zz", table.order[0].first);
    ASSERT_EQ("aaaa", table.patterns.begin()->first);
    for (unsigned i = 0; i < table.order.size(); i++) {
        EXPECT_EQ(table.order[i].second.external_report,
            readAt<u32>(table.engine.get(), table.engine->lilyReportOffset + i * 4));
        EXPECT_EQ(table.order[i].second.ekey,
            readAt<u32>(table.engine.get(), table.engine->lilyEkeyOffset + i * 4));
        EXPECT_EQ(table.order[i].first.size(),
            readAt<u32>(table.engine.get(), table.engine->lilyLenOffset + i * 4));
    }
    EXPECT_EQ(1U, readAt<u8>(table.engine.get(), table.engine->lilyQuietOffset));
}

TEST(PendingLilyBytecode, EqualLengthPatternsKeepTheirOwnMetadata) {
    TeddyTable table;
    table.add("zz", 17);
    table.add("aa", 91);
    table.add("mm", 4, HS_FLAG_QUIET);
    table.build();
    ASSERT_NE(nullptr, table.engine.get());
    const u8 quiet = readAt<u8>(table.engine.get(), table.engine->lilyQuietOffset);
    for (unsigned i = 0; i < table.order.size(); i++) {
        const auto &entry = table.order[i];
        EXPECT_EQ(entry.second.external_report, table.reports[i]);
        EXPECT_EQ(bool(entry.second.flags & HS_FLAG_QUIET), bool(quiet & (1U << i)));
        for (unsigned pos = 0; pos < entry.first.size(); pos++) {
            EXPECT_TRUE(table.accepts(i, pos, entry.first[entry.first.size() - 1 - pos]));
        }
    }
}

TEST(PendingLilyBytecode, TeddyPaddingPositionsAcceptAnyByte) {
    TeddyTable table;
    table.add("ab", 1);
    table.add("wxyz", 2);
    table.build();
    ASSERT_NE(nullptr, table.engine.get());
    ASSERT_EQ(4U, table.engine->maxStringLen);
    for (unsigned c = 0; c < 256; c++) {
        EXPECT_TRUE(table.accepts(0, 2, c));
        EXPECT_TRUE(table.accepts(0, 3, c));
    }
    EXPECT_FALSE(table.accepts(0, 0, 'q'));
    EXPECT_TRUE(table.accepts(0, 0, 'b'));
}

TEST(PendingLilyBytecode, TeddySupportsBinaryAndCaselessStrings) {
    TeddyTable table;
    table.add(std::string("\0\xff", 2), 1);
    table.add("AbCd", 2, HS_FLAG_CASELESS);
    table.build();
    ASSERT_NE(nullptr, table.engine.get());
    for (unsigned i = 0; i < table.order.size(); i++) {
        const auto &s = table.order[i].first;
        for (unsigned j = 0; j < s.size(); j++) {
            const unsigned char c = s[s.size() - 1 - j];
            EXPECT_TRUE(table.accepts(i, j, c));
            if (table.order[i].second.flags & HS_FLAG_CASELESS) {
                EXPECT_TRUE(table.accepts(i, j, c ^ 32));
            }
        }
    }
}

TEST(PendingLilyBytecode, TeddyTablesStayInsideAlignedAllocation) {
    TeddyTable table;
    for (unsigned i = 0; i < 8; i++) {
        table.add(std::string(2, char('a' + i)), 100 + i);
    }
    table.build();
    ASSERT_NE(nullptr, table.engine.get());
    EXPECT_EQ(8U, table.engine->numStrings);
    EXPECT_EQ(table.engine.size(), table.engine->size);
    for (u32 offset : {table.engine->lilyReportOffset, table.engine->lilyEkeyOffset,
                       table.engine->lilyLenOffset, table.engine->lilyQuietOffset}) {
        EXPECT_EQ(0U, offset % 64);
        EXPECT_LT(offset, table.engine.size());
    }
    EXPECT_LE(table.engine->lilyReportOffset + 8 * sizeof(u32), table.engine.size());
    EXPECT_LE(table.engine->lilyEkeyOffset + 8 * sizeof(u32), table.engine.size());
    EXPECT_LE(table.engine->lilyLenOffset + 8 * sizeof(u32), table.engine.size());
    EXPECT_TRUE(table.pending.empty());
}

} // namespace
#endif // HS_ENABLE_PENDING_UT
