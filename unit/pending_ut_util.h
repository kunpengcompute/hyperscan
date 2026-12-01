// Shared helpers for pending UT sources. No existing target includes this file.
#ifndef PENDING_UT_UTIL_H
#define PENDING_UT_UTIL_H
#if defined(HS_ENABLE_PENDING_UT) && HS_ENABLE_PENDING_UT

#include "config.h"
#include "hs.h"
#include "hs_internal.h"
#include "database.h"
#include "grey.h"
#include "rose/rose_internal.h"
#include "gtest/gtest.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <ostream>
#include <string>
#include <tuple>
#include <vector>

namespace pending_ut {

struct Match {
    unsigned id;
    unsigned long long end;
    bool operator==(const Match &other) const {
        return id == other.id && end == other.end;
    }
    bool operator<(const Match &other) const {
        return std::tie(id, end) < std::tie(other.id, other.end);
    }
};

inline void PrintTo(const Match &match, std::ostream *out) {
    *out << "{id=" << match.id << ", end=" << match.end << '}';
}

inline std::vector<Match> ordered(std::vector<Match> matches) {
    std::sort(matches.begin(), matches.end());
    return matches;
}

struct Capture {
    std::vector<Match> matches;
    size_t stop_after = 0;
    static int HS_CDECL callback(unsigned id, unsigned long long,
                                unsigned long long end, unsigned, void *ctx) {
        auto &capture = *static_cast<Capture *>(ctx);
        capture.matches.push_back({id, end});
        return capture.stop_after && capture.matches.size() >= capture.stop_after;
    }
};

struct Pattern {
    std::string expression;
    unsigned flags;
    unsigned id;
};

inline std::string quotedLiteral(const std::string &value) {
    static const char hex[] = "0123456789abcdef";
    std::string expression;
    for (unsigned char c : value) {
        expression += "\\x";
        expression += hex[c >> 4];
        expression += hex[c & 15];
    }
    return expression;
}

inline Pattern literal(const std::string &value, unsigned id,
                       unsigned flags = 0) {
    return {quotedLiteral(value), flags, id};
}

inline ue2::Grey lilyGrey() {
    ue2::Grey grey(false); // Ignore config.txt and environment overrides.
    grey.allowLily = true;
    grey.allowSmallWrite = false;
    grey.dumpFlags = 0;
    return grey;
}

class Engine {
public:
    hs_database_t *db = nullptr;
    hs_scratch_t *scratch = nullptr;
    hs_compile_error_t *error = nullptr;
    Engine() = default;
    Engine(const Engine &) = delete;
    Engine &operator=(const Engine &) = delete;
    ~Engine() { clear(); }

    void clear() {
        hs_free_scratch(scratch);
        hs_free_database(db);
        hs_free_compile_error(error);
        scratch = nullptr;
        db = nullptr;
        error = nullptr;
    }

    hs_error_t compile(const std::vector<Pattern> &patterns,
                       unsigned mode = HS_MODE_BLOCK,
                       const ue2::Grey &grey = lilyGrey()) {
        clear();
        std::vector<const char *> expressions;
        std::vector<unsigned> flags, ids;
        for (const auto &pattern : patterns) {
            expressions.push_back(pattern.expression.c_str());
            flags.push_back(pattern.flags);
            ids.push_back(pattern.id);
        }
        const hs_error_t result = ue2::hs_compile_multi_int(expressions.data(),
            flags.data(), ids.data(), nullptr, patterns.size(), mode, nullptr,
            &db, &error, grey);
        return result == HS_SUCCESS ? hs_alloc_scratch(db, &scratch) : result;
    }

    hs_error_t scan(const std::string &buffer, Capture &capture) const {
        return hs_scan(db, buffer.data(), buffer.size(), 0, scratch,
                       Capture::callback, &capture);
    }

    const RoseEngine *rose() const {
        return db ? static_cast<const RoseEngine *>(hs_get_bytecode(db)) : nullptr;
    }

    const char *message() const {
        return error && error->message ? error->message : "no compile error";
    }
};

class Stream {
public:
    hs_stream_t *id = nullptr;
    Stream() = default;
    Stream(const Stream &) = delete;
    Stream &operator=(const Stream &) = delete;
    ~Stream() {
        if (id) {
            hs_close_stream(id, nullptr, nullptr, nullptr);
        }
    }
    hs_error_t close(hs_scratch_t *scratch, Capture &capture) {
        hs_stream_t *closing = id;
        id = nullptr;
        return hs_close_stream(closing, scratch, Capture::callback, &capture);
    }
};

class OutputFile {
    std::unique_ptr<FILE, int (*)(FILE *)> file;
public:
    OutputFile() : file(std::tmpfile(), &std::fclose) {}
    FILE *get() const { return file.get(); }
    std::string text() const {
        if (!file || std::fflush(file.get())) {
            return {};
        }
        std::rewind(file.get());
        std::string result;
        char buffer[512];
        size_t count;
        while ((count = std::fread(buffer, 1, sizeof(buffer), file.get()))) {
            result.append(buffer, count);
        }
        return result;
    }
};

template<class T> inline T readAt(const void *base, size_t offset) {
    T value;
    std::memcpy(&value, static_cast<const unsigned char *>(base) + offset,
                sizeof(value));
    return value;
}

} // namespace pending_ut
#endif // HS_ENABLE_PENDING_UT
#endif // PENDING_UT_UTIL_H
