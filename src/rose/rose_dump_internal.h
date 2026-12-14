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

#ifndef ROSE_DUMP_INTERNAL_H
#define ROSE_DUMP_INTERNAL_H

#include "ue2common.h"
#include "util/dump_util.h"

#include <cstddef>
#include <cstdio>
#include <vector>

struct RoseEngine;
struct lilyTeddy;

namespace ue2 {
namespace rose_dump {

struct DumpNfaEntry {
    u32 queue;
    u32 offset;
    // Do not put the cacheline-aligned NFA type into a C++11 std::vector:
    // std::allocator need not support over-aligned elements before C++17.
    struct {
        u8 type;
        u32 length;
        u32 streamStateSize;
    } nfa;
};

// Only the header read uses the caller's allocation size. Subsequent reads
// are bounded by the validated Rose bytecode size.
bool readRoseDumpHeader(const RoseEngine *t, size_t bytes, RoseEngine &header,
                        FILE *f);

// Keep valid queues for partial diagnostics even if another queue is invalid.
bool readDumpNfas(const DumpBuffer &data, const RoseEngine &header,
                  std::vector<DumpNfaEntry> &entries, FILE *f);

bool readLilyTeddy(const DumpBuffer &data, size_t offset, lilyTeddy &header,
                   FILE *f);

} // namespace rose_dump
} // namespace ue2

#endif // ROSE_DUMP_INTERNAL_H
