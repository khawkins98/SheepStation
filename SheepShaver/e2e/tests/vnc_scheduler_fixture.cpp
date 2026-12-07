// Host-only LibVNCServer fixture. No emulator, guest, SDL or external listener.
#include "../../../shared/SDL/vnc_event_scheduler.h"
#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <dlfcn.h>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include <algorithm>
#include <thread>

#define REQUIRE(x) do { if (!(x)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
using RealClock = std::chrono::steady_clock;
struct TestClock {
    using time_point = RealClock::time_point;
    static int ticks;
    static time_point now() { return time_point(std::chrono::milliseconds(ticks)); }
};
int TestClock::ticks = 0;
struct Event { int type, value; };
struct Client {
    rfbClientPtr lib = nullptr;
    int peer = -1;
    std::vector<Event> events;
    std::atomic<bool>* quit = nullptr;
    bool replenish = false, slow = false;
    unsigned sequence = 0;
};
static void put(int fd, const unsigned char* p, size_t n) {
    while (n) { auto k = send(fd, p, n, 0); REQUIRE(k > 0); p += k; n -= k; }
}
static void key_message(Client& c, unsigned seq) {
    unsigned char m[8] = {4, (unsigned char)(seq % 2 == 0), 0, 0,
        (unsigned char)(seq >> 24), (unsigned char)(seq >> 16),
        (unsigned char)(seq >> 8), (unsigned char)seq};
    put(c.peer, m, sizeof(m));
}
static void pointer_message(Client& c, int mask) {
    unsigned char m[6] = {5, (unsigned char)mask, 0, 100, 0, 10};
    put(c.peer, m, sizeof(m));
}
static void queued_bytes(Client& c, int minimum) {
    // send() completion does not prove TCP bytes reached the receiving socket.
    // Synchronize only prequeued controls, never the asynchronous paced arms.
    const auto deadline = RealClock::now() + std::chrono::seconds(2);
    int bytes = 0;
    do {
        REQUIRE(ioctl(c.lib->sock, FIONREAD, &bytes) == 0);
        if (bytes >= minimum) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (RealClock::now() < deadline);
    fprintf(stderr, "receive-byte witness missing: observed=%d required=%d\n", bytes, minimum);
    REQUIRE(bytes >= minimum);
}
static bool delayed_ready(rfbScreenInfoPtr screen) {
    bool ready = ns_m18_vnc_socket_ready(screen);
    TestClock::ticks += ns_m18_vnc_event_budget_ms;
    return ready;
}
static std::atomic<bool>* readiness_quit;
static bool quitting_ready(rfbScreenInfoPtr screen) {
    bool ready = ns_m18_vnc_socket_ready(screen);
    readiness_quit->store(true);
    return ready;
}
static void key_callback(rfbBool down, rfbKeySym value, rfbClientPtr cl) {
    auto& c = *static_cast<Client*>(cl->clientData);
    REQUIRE(down == (value % 2 == 0));
    c.events.push_back({4, (int)value});
    if (c.slow) ++TestClock::ticks;
    if (c.quit) c.quit->store(true);
    if (c.replenish) key_message(c, c.sequence++);
}
static void pointer_callback(int mask, int, int, rfbClientPtr cl) {
    static_cast<Client*>(cl->clientData)->events.push_back({5, mask});
}
struct Fixture {
    rfbScreenInfoPtr screen;
    char pixels[64*64*4] = {};
    std::vector<Client*> clients;
    std::atomic<bool> quit{false};
    Fixture() {
        TestClock::ticks = 0;
        int argc = 1; char a[] = "fixture"; char* argv[] = {a, nullptr};
        screen = rfbGetScreen(&argc, argv, 64, 64, 8, 3, 4);
        REQUIRE(screen && !screen->handleEventsEagerly);
        screen->frameBuffer = pixels;
        screen->alwaysShared = TRUE;
        screen->kbdAddEvent = key_callback;
        screen->ptrAddEvent = pointer_callback;
    }
    void add(Client& c) {
        // Private loopback TCP endpoints; ephemeral port, no RFB listening socket.
        int listener = socket(AF_INET, SOCK_STREAM, 0); REQUIRE(listener >= 0);
        sockaddr_in addr{}; addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        REQUIRE(bind(listener, (sockaddr*)&addr, sizeof(addr)) == 0);
        REQUIRE(listen(listener, 1) == 0);
        socklen_t len = sizeof(addr);
        REQUIRE(getsockname(listener, (sockaddr*)&addr, &len) == 0);
        c.peer = socket(AF_INET, SOCK_STREAM, 0); REQUIRE(c.peer >= 0);
        REQUIRE(connect(c.peer, (sockaddr*)&addr, len) == 0);
        int server = accept(listener, nullptr, nullptr); REQUIRE(server >= 0);
        close(listener);
        int one = 1;
        REQUIRE(setsockopt(c.peer, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one)) == 0);
        c.lib = rfbNewClient(screen, server); REQUIRE(c.lib);
        // Scheduling-only fixture: NORMAL bypasses authentication/negotiation.
        c.lib->state = rfbClientRec::RFB_NORMAL;
        c.lib->clientData = &c;
        clients.push_back(&c);
    }
    ~Fixture() {
        for (auto c : clients) {
            rfbCloseClient(c->lib); rfbClientConnectionGone(c->lib); close(c->peer);
        }
        rfbScreenCleanup(screen);
    }
    unsigned batch() { return ns_m18_vnc_process_event_batch<TestClock>(screen, quit); }
};
static void fifo(const Client& c, int n) {
    REQUIRE((int)c.events.size() >= n);
    for (int i = 0; i < n; ++i) REQUIRE(c.events[i].type == 4 && c.events[i].value == i);
}
static void basic() {
    Client a, b; Fixture f; f.add(a); f.add(b);
    REQUIRE(f.batch() == 1 && a.events.empty() && b.events.empty());
    for (int i = 0; i < 8; ++i) key_message(a, i);
    queued_bytes(a, 8*8);
    // API negative control: FALSE while an ordinary key was in fact consumed.
    REQUIRE(rfbProcessEvents(f.screen, 0) == FALSE);
    REQUIRE(a.events.size() == 1);
    REQUIRE(f.batch() == 7); fifo(a, 8);
    REQUIRE(f.batch() == 1); // drained input does not run 32 idle passes
    for (int i = 0; i < 80; ++i) { key_message(a, i + 8); key_message(b, i); }
    queued_bytes(a, 80*8); queued_bytes(b, 80*8);
    REQUIRE(f.batch() == 32);
    REQUIRE(a.events.size() == 40 && b.events.size() == 32);
    REQUIRE(f.batch() == 32 && f.batch() == 16);
    fifo(a, 88); fifo(b, 80);
    puts("PASS empty/burst: old pass=1, bounded batch=7; FIFO, cap=32, multi-client conserved");
}
static void bounds() {
    Client a, held; Fixture f; f.add(a); f.add(held);
    held.lib->onHold = TRUE;
    key_message(held, 0);
    queued_bytes(held, 8);
    REQUIRE(f.batch() == 1 && held.events.empty());
    held.lib->onHold = FALSE;
    REQUIRE(f.batch() == 1 && held.events.size() == 1);
    for (int i = 0; i < 100; ++i) key_message(a, i);
    queued_bytes(a, 100*8);
    a.slow = true;
    REQUIRE(f.batch() == 4 && a.events.size() == 4); // injected clock, actual library
    a.slow = false;
    f.quit.store(true);
    REQUIRE(f.batch() == 0 && a.events.size() == 4); // preexisting quit
    f.quit.store(false); a.quit = &f.quit;
    REQUIRE(f.batch() == 1 && a.events.size() == 5); // callback-triggered quit
    REQUIRE(ns_m18_vnc_socket_ready(f.screen)); // quit with backlog retained
    puts("PASS budget/held/shutdown: 4 admissions; quit before=0, during=1, backlog remains");
}
static void readiness_bounds() {
    Client a; Fixture f; f.add(a);
    for (int i = 0; i < 8; ++i) key_message(a, i);
    queued_bytes(a, 8*8);
    REQUIRE((ns_m18_vnc_process_event_batch<TestClock, delayed_ready>(f.screen, f.quit) == 1));
    REQUIRE(a.events.size() == 1 && ns_m18_vnc_socket_ready(f.screen));
    readiness_quit = &f.quit;
    REQUIRE((ns_m18_vnc_process_event_batch<TestClock, quitting_ready>(f.screen, f.quit) == 1));
    REQUIRE(a.events.size() == 2 && f.quit.load());
    f.quit.store(false);
    REQUIRE(f.batch() == 6); fifo(a, 8);
    puts("PASS readiness seam: deadline/quit during readiness admit no extra call; FIFO retained");
}
static void continuous() {
    Client a, b; Fixture f; f.add(a); f.add(b);
    a.replenish = b.replenish = true;
    a.sequence = b.sequence = 512;
    // Seed a backlog so TCP packet arrival cannot empty one client transiently.
    for (int i = 0; i < 512; ++i) { key_message(a, i); key_message(b, i); }
    queued_bytes(a, 512*8); queued_bytes(b, 512*8);
    int frames = 0;
    for (int turn = 0; turn < 5; ++turn) {
        // Same outer order as production: publish a frame then run bounded input.
        ++frames;
        rfbMarkRectAsModified(f.screen, 0, 0, 64, 64);
        REQUIRE(f.batch() == 32);
        REQUIRE(ns_m18_vnc_socket_ready(f.screen));
        REQUIRE(a.events.size() == (size_t)(32 * (turn + 1)));
        REQUIRE(b.events.size() == a.events.size());
    }
    REQUIRE(frames == 5); fifo(a, 160); fifo(b, 160);
    f.quit.store(true); REQUIRE(f.batch() == 0);
    // Negative fairness control: eager handling exceeds the intended pass bound.
    a.replenish = b.replenish = false; f.quit.store(false);
    f.screen->handleEventsEagerly = TRUE;
    auto before = a.events.size(); rfbProcessEvents(f.screen, 0);
    REQUIRE(a.events.size() - before > 32);
    puts("PASS continuous: 5 frame turns, 160 inputs/client; eager negative >32 in one call");
}
static void paced(bool corrected, int repeat) {
    Client a; Fixture f; f.add(a);
    auto start = RealClock::now();
    std::atomic<int> mirror{0}, at_submit{-1};
    std::thread writer([&] {
        for (int i = 0; i < 440; ++i) {
            key_message(a, 2*i); key_message(a, 2*i+1);
            std::this_thread::sleep_until(start + std::chrono::milliseconds(10*(i+1)));
        }
        at_submit.store(mirror.load());
        pointer_message(a, 0); pointer_message(a, 1);
    });
    int turns = 0, max_passes = 0;
    while (a.events.size() < 882 && RealClock::now()-start < std::chrono::seconds(30)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
        unsigned passes;
        if (corrected) passes = ns_m18_vnc_process_event_batch(f.screen, f.quit);
        else { rfbProcessEvents(f.screen, 0); passes = 1; }
        REQUIRE(passes <= 32);
        max_passes = std::max(max_passes, (int)passes);
        mirror.store((int)a.events.size()); ++turns;
    }
    writer.join();
    REQUIRE(a.events.size() == 882); fifo(a, 880);
    REQUIRE(a.events[880].type == 5 && a.events[880].value == 0);
    REQUIRE(a.events[881].type == 5 && a.events[881].value == 1);
    if (corrected) REQUIRE(at_submit.load() >= 850 && turns < 350 && max_passes > 1);
    else REQUIRE(at_submit.load() < 440 && turns == 882);
    printf("PASS paced repeat=%d corrected=%d keys_at_submit=%d turns=%d max_passes=%d FIFO=880+2 elapsed_s=%.3f\n",
        repeat, corrected, at_submit.load(), turns, max_passes,
        std::chrono::duration<double>(RealClock::now()-start).count());
}
int main() {
    Dl_info info{}; REQUIRE(dladdr((void*)rfbProcessEvents, &info));
    printf("loaded_library=%s\n", info.dli_fname);
    basic(); bounds(); readiness_bounds(); continuous();
    for (int repeat = 1; repeat <= 2; ++repeat) { paced(false, repeat); paced(true, repeat); }
    puts("PASS VNC scheduler real-library regression; guest causality/lifecycle UNMEASURED");
}
