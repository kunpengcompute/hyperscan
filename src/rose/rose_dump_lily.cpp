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
#include "hs_compile.h"
#include "util/ue2string.h"

#include <algorithm>
#include <string>
#include <vector>

using namespace std;

namespace ue2 {
namespace {

void printLilyMaskBytes(const DumpBuffer &masks, size_t position, unsigned slot,
                        bool inverted, FILE *f) {
    fprintf(f, "    position -%zu allowed-by-nibble:", position + 1);
    for (unsigned c = 0; c < 256; c++) {
        u8 lo = 0, hi = 0;
        masks.read(position * 32 + (c & 15), lo);
        masks.read(position * 32 + 16 + (c >> 4), hi);
        const unsigned bit = 1U << slot;
        const bool accepts = inverted ? !((lo | hi) & bit) : ((lo & hi) & bit);
        if (accepts) {
            fprintf(f, " \\x%02x", c);
        }
    }
    fprintf(f, "\n");
}

bool checkLilySlot(const DumpBuffer &masks, size_t positions, unsigned slot,
                   bool inverted, u32 report, u32 ekey, u32 length, bool quiet,
                   const LilyDumpEntry &source, FILE *f) {
    bool ok = report == source.external_report && ekey == source.ekey
           && length == source.literal.size()
           && quiet == bool(source.flags & HS_FLAG_QUIET);
    fprintf(f, "    source=\"%s\" internal_report=%u\n",
            escapeString(source.literal).c_str(), source.internal_report);
    for (size_t pos = 0; pos < min(positions, source.literal.size()); pos++) {
        const u8 c = source.literal[source.literal.size() - 1 - pos];
        const auto accepts = [&](u8 value) {
            u8 lo = 0, hi = 0;
            masks.read(pos * 32 + (value & 15), lo);
            masks.read(pos * 32 + 16 + (value >> 4), hi);
            const unsigned bit = 1U << slot;
            return inverted ? !((lo | hi) & bit) : bool((lo & hi) & bit);
        };
        ok &= accepts(c);
        if ((source.flags & HS_FLAG_CASELESS)
            && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))) {
            ok &= accepts(c ^ 0x20);
        }
    }
    fprintf(f, "    source-check=%s\n", ok ? "OK" : "MISMATCH");
    return ok;
}

} // namespace

vector<LilyDumpEntry> collectLilyDumpSlots(const RoseBuildImpl &build,
                                          bool for_teddy) {
    vector<LilyDumpEntry> slots;
    const auto append = [&slots](const string &literal, const lilyReport &r) {
        slots.push_back({literal, r.internal_id, r.external_report, r.ekey, r.flags});
    };
    if (for_teddy) {
        auto pending = build.lilyForTeddyPQ;
        while (!pending.empty() && slots.size() < LILY_VEC_LEN) {
            const auto &entry = pending.top();
            append(entry.first, entry.second);
            pending.pop();
        }
    } else {
        for (const auto &entry : build.lily) {
            append(string(1, entry.first), entry.second);
        }
    }
    return slots;
}

bool dumpLilySlots(const RoseEngine *t, size_t bytecode_size,
                   const vector<LilyDumpEntry> &lily_slots,
                   const vector<LilyDumpEntry> &teddy_slots, FILE *f) {
    if (!f) {
        return false;
    }
    RoseEngine header;
    if (!rose_dump::readRoseDumpHeader(t, bytecode_size, header, f)) {
        return false;
    }
    const DumpBuffer data(t, header.size);
    bool ok = true;
    if (lily_slots.size() > LILY_VEC_LEN || teddy_slots.size() > LILY_VEC_LEN) {
        fprintf(f, "ERROR: slot metadata exceeds Lily capacity\n");
        return false;
    }
    if (header.lilyOffset) {
        const size_t mask_bytes = 32;
        const size_t report_offset = mask_bytes;
        const size_t ekey_offset = report_offset + LILY_VEC_LEN * sizeof(u32);
        const size_t quiet_offset = ekey_offset + LILY_VEC_LEN * sizeof(u32);
        if (header.lilyOffset < sizeof(header) || header.lilyOffset % 64
            || !data.contains(header.lilyOffset, quiet_offset + sizeof(u8))) {
            fprintf(f, "ERROR: invalid Lily payload\n");
            ok = false;
        } else {
            const DumpBuffer payload = data.slice(header.lilyOffset,
                                                  quiet_offset + sizeof(u8));
            const DumpBuffer masks = payload.slice(0, mask_bytes);
            u8 quiet = 0;
            payload.read(quiet_offset, quiet);
            fprintf(f, "Lily slots (occupancy requires build-time metadata):\n");
            for (unsigned i = 0; i < LILY_VEC_LEN; i++) {
                u32 report = 0, ekey = 0;
                payload.read(report_offset + i * sizeof(u32), report);
                payload.read(ekey_offset + i * sizeof(u32), ekey);
                fprintf(f, "  slot=%u bit=0x%02x report=%u ekey=%u length=1 "
                           "quiet=%u occupancy=%s\n", i, 1U << i, report, ekey,
                        unsigned(bool(quiet & (1U << i))), lily_slots.empty()
                            ? "unknown" : (i < lily_slots.size() ? "active" : "unused"));
                printLilyMaskBytes(masks, 0, i, false, f);
                if (i < lily_slots.size()) {
                    ok &= checkLilySlot(masks, 1, i, false, report, ekey, 1,
                                        quiet & (1U << i), lily_slots[i], f);
                }
            }
        }
    } else {
        fprintf(f, "Lily: absent\n");
        ok &= lily_slots.empty();
    }
    if (header.lilyForTeddyOffset) {
        lilyTeddy teddy;
        if (!rose_dump::readLilyTeddy(data, header.lilyForTeddyOffset, teddy, f)) {
            return false;
        }
        const DumpBuffer payload = data.slice(header.lilyForTeddyOffset, teddy.size);
        const DumpBuffer masks = payload.slice(ROUNDUP_CL(sizeof(teddy)),
                                               size_t(teddy.maxStringLen) * 32);
        u8 quiet = 0;
        payload.read(teddy.lilyQuietOffset, quiet);
        fprintf(f, "LilyForTeddy slots: masks use zero bits for candidates\n");
        if (!teddy_slots.empty() && teddy_slots.size() != teddy.numStrings) {
            fprintf(f, "ERROR: slot metadata count differs from numStrings\n");
            ok = false;
        }
        for (unsigned i = 0; i < teddy.numStrings; i++) {
            u32 report = 0, ekey = 0, length = 0;
            payload.read(teddy.lilyReportOffset + i * sizeof(u32), report);
            payload.read(teddy.lilyEkeyOffset + i * sizeof(u32), ekey);
            payload.read(teddy.lilyLenOffset + i * sizeof(u32), length);
            fprintf(f, "  slot=%u bit=0x%02x report=%u ekey=%u length=%u quiet=%u\n",
                    i, 1U << i, report, ekey, length,
                    unsigned(bool(quiet & (1U << i))));
            if (!length || length > teddy.maxStringLen) {
                fprintf(f, "ERROR: invalid literal length for slot %u\n", i);
                ok = false;
            }
            for (size_t pos = 0; pos < teddy.maxStringLen; pos++) {
                printLilyMaskBytes(masks, pos, i, true, f);
            }
            if (i < teddy_slots.size()) {
                ok &= checkLilySlot(masks, teddy.maxStringLen, i, true, report,
                                    ekey, length, quiet & (1U << i), teddy_slots[i], f);
            }
        }
    } else {
        fprintf(f, "LilyForTeddy: absent\n");
        ok &= teddy_slots.empty();
    }
    return ok && !ferror(f);
}

} // namespace ue2
