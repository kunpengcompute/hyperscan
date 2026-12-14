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
#include "rose_build_matchers.h"
#include "rose_internal.h"
#include "nfa/castlecompile.h"
#include "nfa/nfa_build_util.h"
#include "nfa/nfa_internal.h"
#include "nfa/tamaramacompile.h"
#include "nfagraph/ng_reports.h"
#include "util/boundary_reports.h"
#include "util/graph_range.h"
#include "util/report_manager.h"
#include "util/ue2string.h"

#include <deque>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace std;

namespace ue2 {
namespace {

set<ReportID> dumpSuffixReports(const RoseSuffixInfo &suffix) {
    if (suffix.tamarama) {
        return suffix.tamarama->reports;
    }
    if (suffix.haig) {
        set<ReportID> reports = all_reports(*suffix.haig);
        for (const auto &state : suffix.haig->state_som) {
            for (const auto &report : state.reports) {
                reports.insert(report.report);
            }
            for (const auto &report : state.reports_eod) {
                reports.insert(report.report);
            }
        }
        return reports;
    }
    if (suffix.graph) {
        return all_reports(*suffix.graph);
    }
    if (suffix.castle) {
        return all_reports(*suffix.castle);
    }
    if (suffix.rdfa) {
        return all_reports(*suffix.rdfa);
    }
    return {};
}

string dumpCsvText(const string &text) {
    string result = "\"";
    for (char c : escapeString(text)) {
        if (c == '"') {
            result += '"';
        }
        result += c;
    }
    return result + '"';
}

using ReportsByRole = map<RoseVertex, set<ReportID>>;

void propagateReachableReports(const RoseGraph &g, ReportsByRole &reachable) {
    // Reverse propagation reaches a fixed point even when the graph has cycles.
    // Sets preserve shared reports and do not assume one rule per role/engine.
    deque<RoseVertex> pending;
    set<RoseVertex> queued;
    for (RoseVertex vertex : vertices_range(g)) {
        pending.push_back(vertex);
        queued.insert(vertex);
    }
    while (!pending.empty()) {
        const RoseVertex vertex = pending.front();
        pending.pop_front();
        queued.erase(vertex);
        for (const auto &edge : in_edges_range(vertex, g)) {
            const RoseVertex predecessor = source(edge, g);
            auto &dest = reachable[predecessor];
            const size_t previous = dest.size();
            dest.insert(reachable[vertex].begin(), reachable[vertex].end());
            if (dest.size() != previous && queued.insert(predecessor).second) {
                pending.push_back(predecessor);
            }
        }
    }
}

} // namespace

bool dumpRuleDependencies(const RoseBuildImpl &build,
                          const vector<LitFragment> &fragments,
                          const map<left_id, u32> &leftfix_queue_map,
                          const map<suffix_id, u32> &suffix_queue_map,
                          const vector<LilyDumpEntry> &teddy_slots,
                          const RoseEngine *t, size_t bytecode_size, FILE *f) {
    if (!f) {
        return false;
    }
    RoseEngine header;
    if (!rose_dump::readRoseDumpHeader(t, bytecode_size, header, f)) {
        return false;
    }
    vector<rose_dump::DumpNfaEntry> entries;
    const DumpBuffer data(t, header.size);
    bool ok = rose_dump::readDumpNfas(data, header, entries, f);
    map<u32, string> engine_names;
    for (const auto &entry : entries) {
        engine_names[entry.queue] = nfa_type_name(static_cast<NFAEngineType>(entry.nfa.type));
    }
    map<u32, set<u32>> fragment_ids;
    for (const auto &fragment : fragments) {
        for (u32 literal : fragment.lit_ids) {
            fragment_ids[literal].insert(fragment.fragment_id);
        }
    }
    const RoseGraph &g = build.g;
    const auto &reports = build.rm.reports();
    fprintf(f, "External ID,Internal Report,Report Type,Internal Target,Relation,"
               "Role,Literal ID,Literal Text,Fragment,Queue,Engine,Matcher Slot\n");
    // Use strings for missing columns, so ID zero is never mistaken for absent.
    const auto emit = [&](ReportID report, const string &relation,
                          const string &role, const string &literal,
                          const string &fragment, const string &queue,
                          const string &engine, const string &text,
                          const string &slot) {
        if (report >= reports.size()) {
            fprintf(f, "ERROR: invalid internal report %u\n", report);
            ok = false;
            return;
        }
        const Report &r = reports[report];
        if (isExternalReport(r)) {
            fprintf(f, "%u,%u,%u,,", r.onmatch, report, unsigned(r.type));
        } else {
            // Internal onmatch values are SOM locations/top events, not rule IDs.
            fprintf(f, ",%u,%u,%u,", report, unsigned(r.type), r.onmatch);
        }
        fprintf(f, "%s,%s,%s,%s,%s,%s,%s,%s\n", relation.c_str(), role.c_str(),
                literal.c_str(), dumpCsvText(text).c_str(), fragment.c_str(),
                queue.c_str(), engine.c_str(), slot.c_str());
    };
    const auto emit_role = [&](ReportID report, const string &relation,
                               RoseVertex vertex, u32 queue) {
        const string queue_id = queue == MO_INVALID_IDX ? "" : std::to_string(queue);
        string engine = "Rose";
        if (queue != MO_INVALID_IDX) {
            const auto it = engine_names.find(queue);
            if (it == engine_names.end()) {
                fprintf(f, "ERROR: unresolved queue %u\n", queue);
                ok = false;
                engine = "unresolved";
            } else {
                engine = it->second;
            }
        }
        const string role = std::to_string(g[vertex].index);
        if (g[vertex].literals.empty()) {
            emit(report, relation, role, "", "", queue_id, engine, "", "");
        }
        for (u32 literal : g[vertex].literals) {
            string text;
            if (literal < build.literals.size()) {
                text = build.literals.at(literal).s.get_string();
            } else {
                fprintf(f, "ERROR: invalid literal %u\n", literal);
                ok = false;
            }
            const auto it = fragment_ids.find(literal);
            if (it == fragment_ids.end()) {
                emit(report, relation, role, std::to_string(literal), "", queue_id,
                     engine, text, "");
            } else {
                for (u32 fragment : it->second) {
                    emit(report, relation, role, std::to_string(literal),
                         std::to_string(fragment), queue_id, engine, text, "");
                }
            }
        }
    };
    ReportsByRole reachable;
    for (RoseVertex vertex : vertices_range(g)) {
        auto &terminal = reachable[vertex];
        terminal.insert(g[vertex].reports.begin(), g[vertex].reports.end());
        for (ReportID report : g[vertex].reports) {
            emit_role(report, "direct", vertex, MO_INVALID_IDX);
        }
        if (g[vertex].suffix) {
            const suffix_id suffix(g[vertex].suffix);
            const auto suffix_reports = dumpSuffixReports(g[vertex].suffix);
            terminal.insert(suffix_reports.begin(), suffix_reports.end());
            const auto it = suffix_queue_map.find(suffix);
            if (it == suffix_queue_map.end()) {
                fprintf(f, "ERROR: missing suffix queue for role %zu\n", g[vertex].index);
                ok = false;
            }
            for (ReportID report : suffix_reports) {
                emit_role(report, "suffix", vertex,
                          it == suffix_queue_map.end() ? MO_INVALID_IDX : it->second);
            }
        }
    }

    propagateReachableReports(g, reachable);
    for (RoseVertex vertex : vertices_range(g)) {
        if (vertex == build.root || vertex == build.anchored_root) {
            continue;
        }
        u32 queue = MO_INVALID_IDX;
        if (g[vertex].left) {
            const auto it = leftfix_queue_map.find(left_id(g[vertex].left));
            if (it == leftfix_queue_map.end()) {
                fprintf(f, "ERROR: missing leftfix queue for role %zu\n", g[vertex].index);
                ok = false;
            } else {
                queue = it->second;
            }
        }
        for (ReportID report : reachable[vertex]) {
            emit_role(report, g[vertex].left ? "leftfix-dependency" : "reachable",
                      vertex, queue);
        }
    }
    for (const auto &outfix : build.outfixes) {
        if (outfix.is_dead()) {
            continue;
        }
        const u32 queue = outfix.get_queue();
        const auto name = engine_names.find(queue);
        if (name == engine_names.end()) {
            fprintf(f, "ERROR: unresolved outfix queue %u\n", queue);
            ok = false;
        }
        for (ReportID report : all_reports(outfix)) {
            emit(report, "outfix", "", "", "", std::to_string(queue),
                 name == engine_names.end() ? "unresolved" : name->second, "", "");
        }
    }
    const pair<const char *, const set<ReportID> *> boundaries[] = {
        {"boundary-zero", &build.boundary.report_at_0},
        {"boundary-zero-eod", &build.boundary.report_at_0_eod},
        {"boundary-eod", &build.boundary.report_at_eod}};
    for (const auto &boundary : boundaries) {
        for (ReportID report : *boundary.second) {
            emit(report, boundary.first, "", "", "", "", "Rose", "", "");
        }
    }
    for (const auto &entry : build.lily) {
        emit(entry.second.internal_id, "lily-slot", "", "", "", "", "Lily",
             string(1, entry.first), "");
    }
    for (size_t i = 0; i < teddy_slots.size(); i++) {
        const auto &entry = teddy_slots[i];
        emit(entry.internal_report, "lily-teddy-slot", "", "", "", "", "LilyForTeddy",
             entry.literal, std::to_string(i));
    }
    return ok && !ferror(f);
}

} // namespace ue2
