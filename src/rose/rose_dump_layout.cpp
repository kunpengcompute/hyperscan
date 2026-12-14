/*
 * Copyright (c) 2015-2020, Intel Corporation
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 *  * Redistributions of source code must retain the above copyright notice,
 *    this list of conditions and the following disclaimer.
 *  * Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *  * Neither the name of Intel Corporation nor the names of its contributors
 *    may be used to endorse or promote products derived from this software
 *    without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE
 * LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"

#include "rose_build_dump.h"
#include "rose_dump_internal.h"

#include "rose_build_impl.h"
#include "rose_internal.h"
#include "fdr/teddy_internal.h"
#include "nfa/nfa_build_util.h"
#include "nfa/nfa_internal.h"
#include "smallwrite/smallwrite_internal.h"
#include "util/exhaust.h"

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <utility>

using namespace std;

namespace ue2 {
namespace {

struct DumpRegion {
    string name;
    size_t offset;
    size_t bytes;
    size_t alignment;
};

bool printDumpRegions(vector<DumpRegion> regions, size_t total, FILE *f,
                       const char *gap_name) {
    sort(regions.begin(), regions.end(),
         [](const DumpRegion &a, const DumpRegion &b) {
             return tie(a.offset, a.bytes, a.name) < tie(b.offset, b.bytes, b.name);
         });
    bool ok = true;
    size_t end_offset = 0;
    fprintf(f, "Region | Offset | Size | Alignment\n");
    for (const auto &r : regions) {
        if (r.offset > total || r.bytes > total - r.offset
            || !r.alignment || r.offset % r.alignment) {
            fprintf(f, "ERROR: invalid range/alignment for %s (%zu + %zu)\n",
                    r.name.c_str(), r.offset, r.bytes);
            ok = false;
            continue;
        }
        if (r.offset > end_offset) {
            fprintf(f, "%s | %zu | %zu | -\n", gap_name, end_offset,
                    r.offset - end_offset);
        } else if (r.offset < end_offset && r.bytes) {
            fprintf(f, "ERROR: overlapping region %s\n", r.name.c_str());
            ok = false;
        }
        fprintf(f, "%s | %zu | %zu | %zu\n", r.name.c_str(), r.offset,
                r.bytes, r.alignment);
        end_offset = max(end_offset, r.offset + r.bytes);
    }
    if (end_offset < total) {
        fprintf(f, "%s | %zu | %zu | -\n", gap_name, end_offset,
                total - end_offset);
    }
    return ok;
}

vector<DumpRegion> lilyTeddyRegions(const lilyTeddy &header) {
    return {{"header", 0, sizeof(header), alignof(lilyTeddy)},
            {"nibble masks", ROUNDUP_CL(sizeof(header)),
             size_t(header.maxStringLen) * 32, 64},
            {"report[8]", header.lilyReportOffset, LILY_VEC_LEN * sizeof(u32), 64},
            {"ekey[8]", header.lilyEkeyOffset, LILY_VEC_LEN * sizeof(u32), 64},
            {"length[8]", header.lilyLenOffset, LILY_VEC_LEN * sizeof(u32), 64},
            {"quiet bits", header.lilyQuietOffset, sizeof(u8), 64}};
}

} // namespace

namespace rose_dump {

bool readRoseDumpHeader(const RoseEngine *t, size_t bytes, RoseEngine &header,
                        FILE *f) {
    if (!DumpBuffer(t, bytes).read(0, header)
        || header.size < sizeof(header) || header.size > bytes) {
        fprintf(f, "ERROR: invalid Rose header or allocation size\n");
        return false;
    }
    return true;
}

bool readDumpNfas(const DumpBuffer &data, const RoseEngine &header,
                  vector<DumpNfaEntry> &entries, FILE *f) {
    if (header.queueCount
        && (header.nfaInfoOffset < sizeof(RoseEngine)
            || header.nfaInfoOffset % alignof(NfaInfo)
            || !data.containsArray(header.nfaInfoOffset, header.queueCount,
                                    sizeof(NfaInfo)))) {
        fprintf(f, "ERROR: invalid NFA info table\n");
        return false;
    }
    bool ok = true;
    for (u32 queue = 0; queue < header.queueCount; queue++) {
        NfaInfo info;
        NFA nfa;
        DumpNfaEntry entry;
        data.read(header.nfaInfoOffset + size_t(queue) * sizeof(info), info);
        entry.queue = queue;
        entry.offset = info.nfaOffset;
        if (entry.offset < sizeof(RoseEngine)
            || entry.offset % alignof(NFA)
            || !data.read(entry.offset, nfa)
            || nfa.length < sizeof(NFA)
            || !data.contains(entry.offset, nfa.length)
            || nfa.type >= INVALID_NFA) {
            fprintf(f, "ERROR: queue %u has invalid NFA at %u\n", queue,
                    entry.offset);
            ok = false;
            continue;
        }
        entry.nfa.type = nfa.type;
        entry.nfa.length = nfa.length;
        entry.nfa.streamStateSize = nfa.streamStateSize;
        entries.push_back(entry);
    }
    return ok;
}

bool readLilyTeddy(const DumpBuffer &data, size_t offset, lilyTeddy &header,
                   FILE *f) {
    if (offset < sizeof(RoseEngine) || offset % 64
        || !data.read(offset, header) || header.size < sizeof(header)
        || !data.contains(offset, header.size) || !header.numStrings
        || header.numStrings > LILY_VEC_LEN || !header.maxStringLen) {
        fprintf(f, "ERROR: invalid LilyForTeddy header at %zu\n", offset);
        return false;
    }
    const DumpBuffer payload = data.slice(offset, header.size);
    // Check multiplication before constructing the mask region (also on 32 bit).
    if (!payload.containsArray(ROUNDUP_CL(sizeof(header)), header.maxStringLen, 32)) {
        fprintf(f, "ERROR: truncated LilyForTeddy mask table\n");
        return false;
    }
    const auto regions = lilyTeddyRegions(header);
    size_t end_offset = 0;
    for (const auto &r : regions) {
        if (r.offset < end_offset || r.offset % r.alignment
            || !payload.contains(r.offset, r.bytes)) {
            fprintf(f, "ERROR: invalid LilyForTeddy region %s\n", r.name.c_str());
            return false;
        }
        end_offset = r.offset + r.bytes;
    }
    return true;
}

} // namespace rose_dump

using rose_dump::DumpNfaEntry;
using rose_dump::readDumpNfas;
using rose_dump::readLilyTeddy;
using rose_dump::readRoseDumpHeader;

bool dumpComponentSummary(const RoseEngine *t, size_t bytecode_size, FILE *f,
                          size_t top_n) {
    if (!f) {
        return false;
    }
    RoseEngine header;
    if (!readRoseDumpHeader(t, bytecode_size, header, f)) {
        return false;
    }
    vector<DumpNfaEntry> entries;
    const bool ok = readDumpNfas(DumpBuffer(t, header.size), header, entries, f);
    struct Totals {
        size_t queues = 0;
        size_t components = 0;
        u64a bytes = 0;
    };
    map<unsigned, Totals> totals;
    set<u32> seen;
    vector<DumpNfaEntry> unique;
    for (const auto &entry : entries) {
        auto &total = totals[entry.nfa.type];
        total.queues++;
        if (seen.insert(entry.offset).second) {
            total.components++;
            total.bytes += entry.nfa.length;
            unique.push_back(entry);
        }
    }
    fprintf(f, "Queued NFA summary (shared bytecode offsets counted once):\n");
    fprintf(f, "Engine Type | Queues | Unique Components | Bytecode Bytes\n");
    for (const auto &entry : totals) {
        fprintf(f, "%s | %zu | %zu | %llu\n",
                nfa_type_name(static_cast<NFAEngineType>(entry.first)),
                entry.second.queues, entry.second.components, entry.second.bytes);
    }
    for (bool by_stream : {false, true}) {
        sort(unique.begin(), unique.end(), [by_stream](const DumpNfaEntry &a,
                                                       const DumpNfaEntry &b) {
            const u32 av = by_stream ? a.nfa.streamStateSize : a.nfa.length;
            const u32 bv = by_stream ? b.nfa.streamStateSize : b.nfa.length;
            return av != bv ? av > bv : a.queue < b.queue;
        });
        fprintf(f, "Top %zu by %s:\n", min(top_n, unique.size()),
                by_stream ? "stream state bytes" : "bytecode bytes");
        fprintf(f, "Queue | Offset | Engine Type | Bytecode Bytes | Stream State Bytes\n");
        for (size_t i = 0; i < min(top_n, unique.size()); i++) {
            const auto &entry = unique[i];
            fprintf(f, "%u | %u | %s | %u | %u\n", entry.queue, entry.offset,
                    nfa_type_name(static_cast<NFAEngineType>(entry.nfa.type)),
                    entry.nfa.length, entry.nfa.streamStateSize);
        }
    }
    fprintf(f, "Scope: queued NFAs; anchored, SOM reverse and literal matchers "
               "are separate. Stream state sizes are per component, not summed.\n");
    return ok && !ferror(f);
}

bool dumpBytecodeLayout(const RoseEngine *t, size_t bytecode_size, FILE *f) {
    if (!f) {
        return false;
    }
    RoseEngine header;
    if (!readRoseDumpHeader(t, bytecode_size, header, f)) {
        return false;
    }
    const DumpBuffer data(t, header.size);
    bool ok = true;
    vector<DumpRegion> regions{{"Rose header", 0, sizeof(header), alignof(RoseEngine)}};
    const auto array = [&](const char *name, u32 offset, size_t count,
                           size_t width, size_t alignment) {
        if (!count) {
            return;
        }
        if (offset < sizeof(header) || !data.containsArray(offset, count, width)) {
            fprintf(f, "ERROR: invalid %s range/count\n", name);
            ok = false;
            return;
        }
        regions.push_back({name, offset, count * width, alignment});
    };
    array("NFA info", header.nfaInfoOffset, header.queueCount, sizeof(NfaInfo),
          alignof(NfaInfo));
    array("left NFA info", header.leftOffset, header.roseCount, sizeof(LeftNfaInfo),
          alignof(LeftNfaInfo));
    array("report program offsets", header.reportProgramOffset,
          header.reportProgramCount, sizeof(u32), alignof(u32));
    array("delay program offsets", header.delayProgramOffset,
          header.delay_count, sizeof(u32), alignof(u32));
    array("anchored program offsets", header.anchoredProgramOffset,
          header.anchored_count, sizeof(u32), alignof(u32));
    array("inverse dedupe keys", header.invDkeyOffset, header.dkeyCount,
          sizeof(u32), alignof(u32));
    array("SOM reverse offsets", header.somRevOffsetOffset, header.somRevCount,
          sizeof(u32), alignof(u32));
    array("anchored matcher", header.amatcherOffset, header.asize, 1, 64);

    if (header.outfixBeginQueue > header.outfixEndQueue
        || header.outfixEndQueue > header.leftfixBeginQueue
        || header.leftfixBeginQueue > header.queueCount
        || header.roseCount != header.queueCount - header.leftfixBeginQueue) {
        fprintf(f, "ERROR: inconsistent queue boundaries/left NFA count\n");
        ok = false;
    }
    vector<DumpNfaEntry> entries;
    ok &= readDumpNfas(data, header, entries, f);
    set<u32> seen_nfas;
    const auto nfa_region = [&](u32 offset, const string &name) {
        if (!seen_nfas.insert(offset).second) {
            fprintf(f, "%s aliases NFA at %u\n", name.c_str(), offset);
            return;
        }
        NFA nfa;
        if (!data.read(offset, nfa) || nfa.length < sizeof(nfa)
            || nfa.type >= INVALID_NFA) {
            fprintf(f, "ERROR: invalid NFA header for %s\n", name.c_str());
            ok = false;
            return;
        }
        regions.push_back({name, offset, nfa.length, alignof(NFA)});
    };
    for (const auto &entry : entries) {
        nfa_region(entry.offset, "NFA queue " + std::to_string(entry.queue));
    }
    if (header.somRevCount
        && data.containsArray(header.somRevOffsetOffset, header.somRevCount, sizeof(u32))) {
        for (u32 i = 0; i < header.somRevCount; i++) {
            u32 offset = 0;
            data.read(header.somRevOffsetOffset + size_t(i) * sizeof(u32), offset);
            nfa_region(offset, "SOM reverse NFA " + std::to_string(i));
        }
    }
    if (header.longLitTableOffset) {
        RoseLongLitTable table;
        if (!data.read(header.longLitTableOffset, table) || table.size < sizeof(table)) {
            fprintf(f, "ERROR: invalid long literal table\n");
            ok = false;
        } else {
            regions.push_back({"long literal table", header.longLitTableOffset,
                               table.size, alignof(RoseLongLitTable)});
        }
    }
    if (header.smallWriteOffset) {
        SmallWriteEngine engine;
        if (!data.read(header.smallWriteOffset, engine) || engine.size < sizeof(engine)) {
            fprintf(f, "ERROR: invalid small write engine\n");
            ok = false;
        } else {
            regions.push_back({"small write engine", header.smallWriteOffset,
                               engine.size, alignof(SmallWriteEngine)});
        }
    }
    if (header.lilyOffset) {
        const size_t lily_bytes = 32 + 2 * LILY_VEC_LEN * sizeof(u32) + sizeof(u8);
        regions.push_back({"Lily payload", header.lilyOffset,
                           lily_bytes, 64});
        fprintf(f, "Lily relative layout:\n");
        ok &= printDumpRegions({{"nibble masks", 0, 32, 1},
                                {"report[8]", 32, 32, alignof(u32)},
                                {"ekey[8]", 64, 32, alignof(u32)},
                                {"quiet bits", 96, 1, 1}}, 97, f, "padding");
        if (data.contains(header.lilyOffset, lily_bytes)) {
            const DumpBuffer payload = data.slice(header.lilyOffset, lily_bytes);
            u8 lo_bits = 0, hi_bits = 0, quiet = 0;
            for (size_t i = 0; i < 16; i++) {
                u8 lo = 0, hi = 0;
                payload.read(i, lo);
                payload.read(16 + i, hi);
                lo_bits |= lo;
                hi_bits |= hi;
            }
            const u8 active = lo_bits & hi_bits;
            payload.read(96, quiet);
            if (quiet & ~active) {
                fprintf(f, "ERROR: Lily quiet flags refer to unused slots\n");
                ok = false;
            }
            for (unsigned i = 0; i < LILY_VEC_LEN; i++) {
                u32 ekey = 0;
                payload.read(64 + i * sizeof(u32), ekey);
                if ((active & (1U << i)) && ekey != INVALID_EKEY
                    && ekey >= header.ekeyCount) {
                    fprintf(f, "ERROR: invalid Lily slot %u ekey\n", i);
                    ok = false;
                }
            }
        }
    }
    if (header.lilyForTeddyOffset) {
        lilyTeddy teddy;
        if (readLilyTeddy(data, header.lilyForTeddyOffset, teddy, f)) {
            regions.push_back({"LilyForTeddy payload", header.lilyForTeddyOffset,
                               teddy.size, 64});
            fprintf(f, "LilyForTeddy relative layout:\n");
            ok &= printDumpRegions(lilyTeddyRegions(teddy), teddy.size, f, "padding");
            const DumpBuffer payload = data.slice(header.lilyForTeddyOffset, teddy.size);
            u8 quiet = 0;
            payload.read(teddy.lilyQuietOffset, quiet);
            if (quiet & ~((1U << teddy.numStrings) - 1)) {
                fprintf(f, "ERROR: LilyForTeddy quiet flags refer to unused slots\n");
                ok = false;
            }
            for (u32 i = 0; i < teddy.numStrings; i++) {
                u32 length = 0, ekey = 0;
                payload.read(teddy.lilyLenOffset + i * sizeof(u32), length);
                payload.read(teddy.lilyEkeyOffset + i * sizeof(u32), ekey);
                if (!length || length > teddy.maxStringLen
                    || (ekey != INVALID_EKEY && ekey >= header.ekeyCount)) {
                    fprintf(f, "ERROR: invalid LilyForTeddy slot %u length/ekey\n", i);
                    ok = false;
                }
            }
        } else {
            ok = false;
        }
    }
    // Variable-length programs and matcher implementations do not all carry a
    // length here. Show their starts without claiming that gaps are padding.
    const pair<const char *, u32> markers[] = {
        {"floating matcher", header.fmatcherOffset},
        {"delayed rebuild matcher", header.drmatcherOffset},
        {"EOD matcher", header.ematcherOffset},
        {"small block matcher", header.sbmatcherOffset},
        {"EOD program", header.eodProgramOffset},
        {"flush combination program", header.flushCombProgramOffset},
        {"last flush combination program", header.lastFlushCombProgramOffset},
        {"boundary EOD program", header.boundary.reportEodOffset},
        {"boundary zero program", header.boundary.reportZeroOffset},
        {"boundary zero EOD program", header.boundary.reportZeroEodOffset}};
    for (const auto &marker : markers) {
        if (!marker.second) {
            continue;
        }
        const bool valid = marker.second >= sizeof(header) && data.contains(marker.second, 1);
        fprintf(f, "%s | offset-only=%u | %s\n", marker.first, marker.second,
                valid ? "OK" : "OUT OF RANGE");
        ok &= valid;
    }
    fprintf(f, "Rose bytecode layout (offsets relative to Rose base):\n");
    ok &= printDumpRegions(regions, data.size(), f, "unclassified");
    fprintf(f, "Structural checks: %s (engine instruction bodies not validated)\n",
            ok ? "OK" : "FAILED");
    return ok && !ferror(f);
}

} // namespace ue2
