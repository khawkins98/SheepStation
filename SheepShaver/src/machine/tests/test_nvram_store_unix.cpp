#include "nvram_store.h"
#include <cassert>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sys/wait.h>
#include <unistd.h>
using namespace ns_nvram;
struct Injection {
    const char *stage;
    unsigned skip;
    int error;
    bool crash;
};
static int inject(const char *stage, void *ptr) {
    auto &i = *static_cast<Injection *>(ptr);
    if (strcmp(stage, i.stage))
        return 0;
    if (i.skip) {
        --i.skip;
        return 0;
    }
    if (i.crash)
        _exit(77);
    int e = i.error;
    if (e != -1)
        i.error = 0;
    return e;
}
static std::string directory() {
    char name[] = "/tmp/ns-nvram-test-XXXXXX";
    char *p = mkdtemp(name);
    assert(p);
    return p;
}
static Bytes readfile(const std::string &path) {
    std::ifstream f(path, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(f), {});
}
static void child_status(pid_t p, int code) {
    int s;
    assert(waitpid(p, &s, 0) == p && WIFEXITED(s) && WEXITSTATUS(s) == code);
}
static void verified_reload() {
    const auto sentinel = std::make_shared<const Snapshot>(Snapshot{"untouched", 99, {7}});
    std::shared_ptr<const Snapshot> out = sentinel;
    Store store, competitor;
    assert(store.verify_current(out) == Error::invalid && out == sentinel);
    const auto path = directory();
    assert(store.open_owned(path, "verify") == Error::ok);
    assert(store.verify_current(out) == Error::missing && out == sentinel);
    assert(store.commit(0, {1, 2, 3}) == Error::ok);
    assert(store.verify_current(out) == Error::ok && out->identity == "verify" &&
           out->generation == 1 && out->payload == Bytes({1, 2, 3}));
    assert(out != store.snapshot()); // Actual decode, not a cached pointer.
    assert(competitor.open_owned(path, "verify") == Error::busy);
    auto first = out;
    assert(store.commit(1, {4}) == Error::ok);
    assert(store.verify_current(out) == Error::ok && out->generation == 2 &&
           first->payload == Bytes({1, 2, 3}));
    store.close();
    // Tamper with real files under held ownership to test the refusal boundary,
    // not a caller-supplied snapshot or mocked decoder result.
    for (unsigned kind = 0; kind < 7; ++kind) {
        const auto dir = directory();
        assert(store.open_owned(dir, "verify") == Error::ok);
        assert(store.commit(0, {1, 2, 3}) == Error::ok);
        out = sentinel;
        if (kind <= 3) {
            Bytes bytes;
            if (kind == 0) bytes = {'b', 'a', 'd'};
            if (kind == 1) assert(encode(Snapshot{"verify", 1, {9}}, bytes) == Error::ok);
            if (kind == 2) assert(encode(Snapshot{"verify", 2, {1, 2, 3}}, bytes) == Error::ok);
            if (kind == 3) assert(encode(Snapshot{"foreign", 1, {1, 2, 3}}, bytes) == Error::ok);
            std::ofstream f(dir + "/state.v1", std::ios::binary | std::ios::trunc);
            f.write(reinterpret_cast<const char *>(bytes.data()), bytes.size());
        } else if (kind == 4) {
            assert(unlink((dir + "/state.v1").c_str()) == 0);
        } else if (kind == 5) {
            assert(link((dir + "/state.v1").c_str(), (dir + "/extra").c_str()) == 0);
        } else {
            assert(rename((dir + "/owner.lock").c_str(), (dir + "/old-lock").c_str()) == 0);
            std::ofstream f(dir + "/owner.lock");
            f << "replacement";
        }
        const Bytes before = readfile(dir + "/state.v1");
        const Error result = store.verify_current(out);
        const Error expected = kind == 0 || kind == 5 ? Error::invalid :
                               kind == 3 ? Error::identity :
                               kind == 4 ? Error::missing : Error::conflict;
        assert(result == expected && out == sentinel);
        assert(!store.snapshot() && store.verify_current(out) == Error::indeterminate);
        assert(store.commit(1, {8}) == Error::indeterminate);
        assert(readfile(dir + "/state.v1") == before);
        store.close();
    }
    const auto dir = directory();
    Injection failure{"read", 0, 0, false};
    assert(store.open_owned(dir, "verify", inject, &failure) == Error::ok);
    assert(store.commit(0, {1}) == Error::ok);
    failure.error = EIO;
    out = sentinel;
    assert(store.verify_current(out) == Error::io && out == sentinel);
    assert(!store.snapshot());
    // The lock is retained on refusal; opening a second owner remains busy.
    assert(competitor.open_owned(dir, "verify") == Error::busy);
}
int main() {
    verified_reload();
    auto path = directory();
    Store a, b;
    assert(a.open_owned(path, "vm") == Error::ok);
    assert(b.open_owned(path + "/../" + path.substr(path.find_last_of('/') + 1), "vm") ==
           Error::busy);
    pid_t p = fork();
    assert(p >= 0);
    if (!p) {
        a.close();
        Store c;
        _exit(c.open_owned(path, "vm") == Error::busy ? 0 : 1);
    }
    child_status(p, 0);
    Bytes first{2, 0, 0x94, 0xff, 17}, second{9, 8, 7, 0, 5};
    assert(a.commit(0, first) == Error::ok);
    auto frozen = a.snapshot();
    assert(a.commit(0, second) == Error::conflict);
    assert(a.commit(1, second) == Error::ok && frozen->payload == first);
    Snapshot old;
    assert(decode(readfile(path + "/previous.v1"), "vm", old) == Error::ok && old.payload == first);
    a.close();
    assert(a.open_owned(path, "wrong") == Error::identity);
    assert(a.open_owned(path, "vm") == Error::ok && a.snapshot()->payload == second);
    a.close();
    // One EINTR is retried; a hard error before publication leaves current intact.
    Injection intr{"read", 0, EINTR, false};
    assert(a.open_owned(path, "vm", inject, &intr) == Error::ok);
    a.close();
    Injection shortread{"read", 0, -1, false};
    assert(a.open_owned(path, "vm", inject, &shortread) == Error::ok);
    a.close();
    auto shortpath = directory();
    Injection shortwrite{"write", 0, -1, false};
    assert(a.open_owned(shortpath, "vm", inject, &shortwrite) == Error::ok);
    assert(a.commit(0, first) == Error::ok);
    a.close();
    assert(a.open_owned(shortpath, "vm") == Error::ok && a.snapshot()->payload == first);
    a.close();
    Injection writeintr{"write", 0, EINTR, false};
    assert(a.open_owned(shortpath, "vm", inject, &writeintr) == Error::ok);
    assert(a.commit(1, second) == Error::ok);
    a.close();
    auto alias = shortpath + "-alias";
    assert(symlink(shortpath.c_str(), alias.c_str()) == 0);
    assert(a.open_owned(shortpath, "vm") == Error::ok);
    assert(b.open_owned(alias, "vm") == Error::busy);
    a.close();
    for (const char *stage : {"file-sync", "directory-sync"}) {
        Injection retry{stage, 0, EINTR, false};
        auto fresh = directory();
        assert(a.open_owned(fresh, "vm", inject, &retry) == Error::ok);
        assert(a.commit(0, first) == Error::ok);
        a.close();
        assert(a.open_owned(fresh, "vm") == Error::ok && a.snapshot()->payload == first);
        a.close();
    }
    Injection eof{"read", 0, -2, false};
    assert(a.open_owned(path, "vm", inject, &eof) == Error::io);
    Injection zero{"write", 0, -2, false};
    assert(a.open_owned(path, "vm", inject, &zero) == Error::ok);
    assert(a.commit(2, first) == Error::io);
    a.close();
    auto full = directory();
    Bytes maxgen;
    assert(encode(Snapshot{"vm", UINT64_MAX, first}, maxgen) == Error::ok);
    {
        std::ofstream f(full + "/state.v1", std::ios::binary);
        f.write(reinterpret_cast<const char *>(maxgen.data()), maxgen.size());
    }
    assert(a.open_owned(full, "vm") == Error::ok);
    assert(a.commit(UINT64_MAX, second) == Error::invalid);
    a.close();
    assert(readfile(full + "/state.v1") == maxgen);
    for (const char *stage : {"write", "file-sync", "rename", "directory-sync"}) {
        Injection fail{stage, 0, EIO, false};
        assert(a.open_owned(path, "vm", inject, &fail) == Error::ok);
        Error e = a.commit(2, first);
        assert(e != Error::ok);
        a.close();
        assert(a.open_owned(path, "vm") == Error::ok && a.snapshot()->payload == second);
        a.close();
    }
    // Fail after publishing current, rather than while retaining previous.
    Injection after{"directory-sync", 1, EIO, false};
    assert(a.open_owned(path, "vm", inject, &after) == Error::ok);
    assert(a.commit(2, first) == Error::indeterminate);
    assert(!a.snapshot());
    assert(a.commit(2, second) == Error::indeterminate);
    a.close();
    assert(a.open_owned(path, "vm") == Error::ok && a.snapshot()->generation == 3);
    a.close();
    for (const char *stage : {"write", "file-sync", "rename", "directory-sync"}) {
        auto before = readfile(path + "/state.v1");
        p = fork();
        assert(p >= 0);
        if (!p) {
            Store c;
            Injection crash{stage, 1, 0, true};
            assert(c.open_owned(path, "vm", inject, &crash) == Error::ok);
            c.commit(3, second);
            _exit(1);
        }
        child_status(p, 77);
        assert(readfile(path + "/previous.v1") == before);
        assert(a.open_owned(path, "vm") == Error::ok);
        auto s = a.snapshot();
        assert(s->generation == 3 || s->generation == 4);
        a.close();
        // Restore a fresh independently owned baseline for the next crash case.
        path = directory();
        assert(a.open_owned(path, "vm") == Error::ok);
        assert(a.commit(0, first) == Error::ok);
        assert(a.commit(1, second) == Error::ok);
        assert(a.commit(2, first) == Error::ok);
        a.close();
    }
    // No acknowledged generation exists before these first-creation crashes.
    for (const char *stage : {"write", "file-sync", "rename", "directory-sync"}) {
        auto fresh = directory();
        p = fork();
        assert(p >= 0);
        if (!p) {
            Store c;
            Injection crash{stage, 0, 0, true};
            assert(c.open_owned(fresh, "vm", inject, &crash) == Error::ok);
            c.commit(0, first);
            _exit(1);
        }
        child_status(p, 77);
        assert(a.open_owned(fresh, "vm") == Error::ok);
        assert(a.snapshot()->generation == (strcmp(stage, "directory-sync") ? 0 : 1));
        a.close();
    }
    auto raw = readfile(path + "/state.v1");
    auto hard = path + "/hard";
    assert(link((path + "/state.v1").c_str(), hard.c_str()) == 0);
    assert(a.open_owned(path, "vm") == Error::invalid);
    assert(unlink(hard.c_str()) == 0);
    assert(unlink((path + "/state.v1").c_str()) == 0);
    assert(a.open_owned(path, "vm") == Error::invalid); // previous is never promoted
    {
        std::ofstream f(path + "/state.v1", std::ios::binary);
        f.write(reinterpret_cast<const char *>(raw.data()), raw.size());
    }

    {
        std::ofstream f(path + "/state.v1", std::ios::binary | std::ios::trunc);
        f.put('x');
    }
    assert(a.open_owned(path, "vm") == Error::invalid);
    assert(readfile(path + "/state.v1") == Bytes{'x'});
    auto blank = directory();
    {
        std::ofstream f(blank + "/.pending-new");
        f << "not promoted";
    }
    assert(a.open_owned(blank, "vm") == Error::ok && a.snapshot()->generation == 0);
    a.close();
    puts("PASS nvram POSIX: ownership, immutable snapshots, failures and crash/reopen");
}
