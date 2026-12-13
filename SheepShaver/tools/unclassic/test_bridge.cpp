#ifdef NDEBUG
#error "The bridge fixture requires active assertions"
#endif
#include <initializer_list>
#include "../../src/include/unclassic_bridge.h"
#include "../../src/include/testbench_bridge.h"
#include <cassert>
#include <cstdio>

int main() {
    alarm(10);
    uint32_t regs[4] = {23, 24, 25, 26};
    UnclassicBridge b;
    auto read = [&]() {
        assert(b.dispatch("[UNCLASSIC1]R", 13, regs));
        return regs[0];
    };
    unsetenv("NS_UNCLASSIC_SOCKET");
    assert(!b.dispatch("[SHEEPSTATION-SETTINGS]", 23, regs) && regs[0] == 23);
    // A verdict on shared FE67 may quit the emulator. Only a genuine
    // testbench message may reach that branch, even with both modes armed.
    const char verdict[] = "[SHEEPSTATION-TESTBENCH]rc=1 nonce=fixture";
    assert(!b.dispatch(verdict, sizeof verdict - 1, regs) && regs[0] == 23);
    assert(ns_testbench_parse_and_decide(verdict, sizeof verdict - 1, "1",
                                         "fixture").kind == NS_TB_REPORT);
    const char nested[] = "[UNCLASSIC1]W[SHEEPSTATION-TESTBENCH]rc=1 nonce=fixture";
    assert(b.dispatch(nested, sizeof nested - 1, regs) && !regs[0]);
    assert(ns_testbench_parse_and_decide(nested, sizeof nested - 1, "1",
                                         "fixture").kind == NS_TB_NOT_OURS);
    assert(!read() && !regs[1] && !regs[2] && !regs[3]);
    char dir[] = "/tmp/uc-test-XXXXXX";
    assert(mkdtemp(dir));
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    snprintf(a.sun_path, sizeof a.sun_path, "%s/s", dir);
    int listener = socket(AF_UNIX, SOCK_STREAM, 0);
    assert(listener >= 0);
    assert(!bind(listener, (const sockaddr*)&a, sizeof a));
    assert(!listen(listener, 1));
    setenv("NS_UNCLASSIC_SOCKET", a.sun_path, 1);
    char packet[256] = "[UNCLASSIC1]W";
    for (int i = 13; i < 256; ++i) packet[i] = char(i - 13);
    for (size_t n : {12u, 13u, 142u, 255u}) {
        assert(b.dispatch(packet, n, regs) && !regs[0]);
    }
    b.reset();
    assert(read() == 0x55430000);
    int peer = accept(listener, nullptr, nullptr);
    assert(peer >= 0);
    assert(b.dispatch(packet, 141, regs) && regs[0] == 0x55430080);
    char payload[128];
    assert(recv(peer, payload, 128, MSG_WAITALL) == 128);
    assert(memcmp(payload, packet + 13, 128) == 0);
    constexpr size_t verdictBytes = sizeof verdict - 1;
    assert(b.dispatch(nested, sizeof nested - 1, regs));
    assert(regs[0] == 0x55430000u + verdictBytes);
    assert(recv(peer, payload, verdictBytes, MSG_WAITALL) == verdictBytes);
    assert(memcmp(payload, verdict, verdictBytes) == 0);
    assert(send(peer, "\0\1\2\3\4\5\6\7\10\11\12\13\377", 13, 0) == 13);
    assert(read() == 0x5543000c && regs[1] == 0x00010203 &&
           regs[2] == 0x04050607 && regs[3] == 0x08090a0b);
    assert(read() == 0x55430001 && regs[1] == 0xff000000 && !regs[2] && !regs[3]);
    for (int i = 0; i < 100000; ++i) {
        assert(b.dispatch(packet, 141, regs));
        if (regs[0] == 0x55430000) break;
    }
    assert(regs[0] == 0x55430000);
    close(peer);
    assert(b.dispatch(packet, 141, regs) && !regs[0]);
    assert(!read());
    UnclassicBridge next;
    assert(next.dispatch("[UNCLASSIC1]R", 13, regs) && regs[0] == 0x55430000);
    peer = accept(listener, nullptr, nullptr);
    assert(peer >= 0);
    next.reset();
    assert(next.dispatch("[UNCLASSIC1]R", 13, regs) && !regs[0]);
    assert(!recv(peer, payload, 1, 0));
    close(peer);
    UnclassicBridge tty;
    assert(tty.dispatch("[UNCLASSIC1]T", 13, regs) && regs[0] == 0x55430000);
    peer = accept(listener, nullptr, nullptr);
    assert(peer >= 0);
    assert(tty.dispatch("[UNCLASSIC1]T", 13, regs) && !regs[0]);
    assert(tty.dispatch("[UNCLASSIC1]X", 13, regs) && !regs[0]);
    assert(!recv(peer, payload, 1, 0));
    assert(tty.dispatch("[UNCLASSIC1]T", 13, regs) && !regs[0]);
    close(peer);
    close(listener);
    unlink(a.sun_path);
    rmdir(dir);
}
