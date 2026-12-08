// SPDX-License-Identifier: GPL-2.0-or-later
// Bounded host-only observer. No guest addresses or document data are read here.
#ifndef NS_EXTFS_SAVE_TRACE_H
#define NS_EXTFS_SAVE_TRACE_H
#include <chrono>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <mutex>

namespace ns_extfs_save_trace {
struct ErrnoGuard { int value; ErrnoGuard(): value(errno) {} ~ErrnoGuard() { errno = value; } };
struct Call { uint32_t id = 0, previous = 0; };
// One arm per process deliberately prevents a late retry from overwriting an
// earlier ambiguous save. The owner must use a separate run for each control.
class Recorder {
    struct Record { uint32_t id = 0; bool ended = false; };
    std::mutex mutex;
    Record records[152];
    uint16_t unknown_selectors[8] = {};
    unsigned unknown = 0;
    uint64_t unknown_repeated = 0, unknown_overflow = 0;
    unsigned used = 0, history = 0, mutations = 0;
    uint32_t nonce = 0;
    bool ever = false, live = false, expired = false;
    uint64_t arrivals = 0, overflow = 0, unmatched = 0;
    char leaf[32] = {};
    using Clock = std::chrono::steady_clock;
    Clock::time_point deadline;
    void expire(Clock::time_point now) { if (live && now >= deadline) { live = false; expired = true; } }
    void summary_locked(const char *reason) {
        unsigned pending = 0;
        for (unsigned i = 0; i < used; ++i) if (!records[i].ended) ++pending;
        fprintf(stderr, "[EXTFS-SAVE] summary token=%u reason=%s arrivals=%llu history=%u mutations=%u overflow=%llu unmatched=%llu pending=%u expired=%d unknown=%u unknown_repeated=%llu unknown_overflow=%llu\n",
            nonce, reason, (unsigned long long)arrivals, history, mutations,
            (unsigned long long)overflow, (unsigned long long)unmatched, pending, expired, unknown,
            (unsigned long long)unknown_repeated, (unsigned long long)unknown_overflow);
    }
public:
    // Injectable monotonic time only for the actual recorder's offline fixture.
    bool control(bool enabled, int action, uint32_t token, const char *expected,
                 char *reply, size_t size) {
        ErrnoGuard saved;
        return control(enabled, action, token, expected, reply, size, Clock::now());
    }
    bool control(bool enabled, int action, uint32_t token, const char *expected,
                 char *reply, size_t size, Clock::time_point now) {
        ErrnoGuard saved;
        std::lock_guard<std::mutex> lock(mutex);
        const char *status = "refused";
        if (!enabled) status = "disabled";
        else if (action == 1) {
            size_t n = expected ? strnlen(expected, sizeof(leaf)) : 0;
            bool valid = token && n && n < sizeof(leaf);
            for (size_t i = 0; valid && i < n; ++i)
                valid = expected[i] >= 32 && expected[i] <= 126 && expected[i] != ':' && expected[i] != '/' && expected[i] != '\\';
            if (!valid) status = "invalid";
            else if (ever) status = "already-used";
            else {
                ever = live = true; nonce = token; strcpy(leaf, expected);
                deadline = now + std::chrono::seconds(120); status = "armed";
                fprintf(stderr, "[EXTFS-SAVE] armed token=%u window_s=120 history_cap=16 mutation_cap=128 unknown_cap=8 scope=ExtFS-arrival-only\n", nonce);
            }
        } else if ((action == 2 || action == 3) && ever && token == nonce) {
            expire(now);
            if (action == 3) live = false;
            status = live ? "armed" : expired ? "expired" : "stopped";
            summary_locked(action == 3 ? "stop" : "status");
        }
        if (strcmp(status, "armed") && strcmp(status, "expired") && strcmp(status, "stopped")) {
            snprintf(reply, size, "{\"status\":\"%s\",\"token\":%u}", status, token);
            return false;
        }
        unsigned pending = 0;
        for (unsigned i = 0; i < used; ++i) if (!records[i].ended) ++pending;
        snprintf(reply, size, "{\"status\":\"%s\",\"token\":%u,\"arrivals\":%llu,\"history\":%u,\"mutations\":%u,\"overflow\":%llu,\"unmatched\":%llu,\"pending\":%u,\"expired\":%s,\"unknown\":%u,\"unknown_repeated\":%llu,\"unknown_overflow\":%llu}",
            status, token, (unsigned long long)arrivals, history, mutations,
            (unsigned long long)overflow, (unsigned long long)unmatched, pending, expired ? "true" : "false", unknown,
            (unsigned long long)unknown_repeated, (unsigned long long)unknown_overflow);
        return strcmp(status, "armed") == 0;
    }
    uint32_t begin(int category, uint16_t selector, uint32_t parent) {
        ErrnoGuard saved;
        return begin(category, selector, parent, Clock::now());
    }
    uint32_t begin(int category, uint16_t selector, uint32_t parent,
                   Clock::time_point now) {
        ErrnoGuard saved;
        std::lock_guard<std::mutex> lock(mutex);
        bool was_live = live; expire(now);
        if (was_live && !live) summary_locked("expiry");
        if (!live) return 0;
        if (++arrivals == 1) fprintf(stderr, "[EXTFS-SAVE] first-arrival token=%u selector=%04x\n", nonce, selector);
        if (category < 1 || category > 3) return 0;
        if (category == 3) {
            for (unsigned i = 0; i < unknown; ++i)
                if (unknown_selectors[i] == selector) { ++unknown_repeated; return 0; }
            if (unknown == 8) { ++unknown_overflow; return 0; }
            unknown_selectors[unknown++] = selector;
        }
        if ((category == 1 && history == 16) || (category == 2 && mutations == 128)) { ++overflow; return 0; }
        if (category == 1) ++history; else if (category == 2) ++mutations;
        uint32_t id = ++used; records[id - 1].id = id;
        fprintf(stderr, "[EXTFS-SAVE] entry token=%u id=%u parent=%u selector=%04x category=%s\n",
            nonce, id, parent, selector, category == 1 ? "wd-volume" : category == 2 ? "mutation" : "unclassified");
        return id;
    }
    // All production callers use fixed labels and numeric fields only. Guest
    // strings and host paths must never be supplied as field labels.
    void field(uint32_t id, const char *label, int64_t a, int64_t b = 0, int64_t c = 0, int64_t d = 0) {
        if (!id) return;
        ErrnoGuard saved;
        std::lock_guard<std::mutex> lock(mutex);
        if (id > used || records[id - 1].ended) { ++unmatched; return; }
        fprintf(stderr, "[EXTFS-SAVE] field token=%u id=%u kind=%s a=%lld b=%lld c=%lld d=%lld\n",
            nonce, id, label, (long long)a, (long long)b, (long long)c, (long long)d);
    }
    bool may_sample(uint32_t id) {
        ErrnoGuard saved;
        std::lock_guard<std::mutex> lock(mutex);
        expire(Clock::now());
        return live && id && id <= used && !records[id - 1].ended;
    }
    int classify(const unsigned char *name, unsigned length) {
        ErrnoGuard saved;
        std::lock_guard<std::mutex> lock(mutex);
        unsigned start = 0;
        for (unsigned i = 0; i < length; ++i) if (name[i] == ':') start = i + 1;
        return strlen(leaf) == length - start && !memcmp(name + start, leaf, length - start) ? 1 : 2;
    }
    int host_path_class(const char *root, const char *path) {
        ErrnoGuard saved;
        std::lock_guard<std::mutex> lock(mutex);
        size_t n = strlen(root);
        while (n > 1 && root[n - 1] == '/') --n;
        if (!n || strncmp(path, root, n) || (n > 1 && path[n] != '/' && path[n])) return 3;
        const char *base = strrchr(path, '/');
        base = base ? base + 1 : path;
        const char *relative = path + n;
        if (*relative == '/') ++relative;
        if (!strcmp(relative, leaf)) return 1;
        return strcmp(base, leaf) == 0 ? 4 : 2;
    }
    void end(uint32_t id, int16_t result, bool written) {
        if (!id) return;
        ErrnoGuard saved;
        std::lock_guard<std::mutex> lock(mutex);
        if (id > used || records[id - 1].ended) { ++unmatched; return; }
        records[id - 1].ended = true;
        fprintf(stderr, "[EXTFS-SAVE] result token=%u id=%u result=%d writeback=%d\n", nonce, id, result, written);
    }
    void stop(const char *reason) {
        ErrnoGuard saved;
        std::lock_guard<std::mutex> lock(mutex);
        if (ever) { expire(Clock::now()); live = false; summary_locked(reason); }
    }
};
}
#endif
