#ifdef NDEBUG
#error "Session tests require assertions"
#endif
#include "../../src/include/unclassic_bridge.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>

int main() {
    alarm(10);
    char path[] = "/tmp/pair-XXXXXX";
    assert(mkdtemp(path));
    unsetenv("NS_UNCLASSIC_SOCKET");
    setenv("NS_UNCLASSIC_PAIR", path, 1);
    auto listener = [&](char slot) {
        sockaddr_un a{};
        a.sun_family = AF_UNIX;
        snprintf(a.sun_path, sizeof a.sun_path, "%s/%c", path, slot);
        int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        assert(fd >= 0 && !bind(fd, (const sockaddr *)&a, sizeof a) && !listen(fd, 2));
        return fd;
    };
    int web = listener('W'), calc = listener('C');
    UnclassicBridge b;
    uint32_t regs[4] = {};
    auto call = [&](char slot, char op, uint32_t gen = 0, uint32_t grant = 0,
                    const char *line = "") {
        char packet[256] = "[UNCLASSIC2]";
        packet[12] = slot;
        packet[13] = op;
        for (int i = 0; i < 4; ++i) {
            packet[14+i] = char(gen >> (24-8*i));
            packet[18+i] = char(grant >> (24-8*i));
        }
        memcpy(packet+22, line, strlen(line));
        assert(b.dispatch(packet, 22+strlen(line), regs));
        return regs[0];
    };
    b.reset();
    assert(b.dispatch("[UNCLASSIC2]", 12, regs) && !regs[0]);
    assert(b.dispatch("[UNCLASSIC1]T", 13, regs) && !regs[0]);
    assert(!call('Z','T') && !call('W','R') && !call('W','T', 1));
    assert(call('W','T')); auto w = regs[1];
    assert(call('C','T')); auto c = regs[1];
    assert(w && c && c != w);
    int wp = accept(web, nullptr, nullptr), cp = accept(calc, nullptr, nullptr);
    assert(wp >= 0 && cp >= 0);
    // A legacy register array must never negotiate or consume a wide reply.
    assert(!call('W','Q',w) && !call('W','B',w));
    assert(!call('C','X',w) && !call('C','R',w) && !call('W','A',w));
    const char ack[] = "UW ACK 1 0\n", key[] = "UW KEY 7 0\n";
    auto ready = [&](int peer, char slot, uint32_t gen) {
        assert(!call(slot,'W',gen,0,ack));
        assert(call(slot,'W',gen,0,"UW GET 0 0\n"));
        char get[11];
        assert(recv(peer,get,11,MSG_WAITALL)==11 && !memcmp(get,"UW GET 0 0\n",11));
        // A complete socket write may still span many 12-byte Mac reads.
        // Only bytes delivered to the guest count toward first-frame credit.
        unsigned char image[8+8*772] = {0,0,0,1,0,0,3,4};
        for (size_t i=8; i<sizeof image; ++i) image[i] = i % 251;
        auto deliver = [&](size_t begin, size_t end) {
            assert(send(peer,image+begin,end-begin,0)==ssize_t(end-begin));
            while (begin < end) {
                assert(!call(slot,'W',gen,0,ack));
                assert(!call(slot,'A',gen));
                uint32_t result = call(slot,'R',gen);
                size_t count = result & 255;
                assert((result & 0xffffff00u)==0x55430000u);
                assert(count && count<=12 && count<=end-begin);
                for (size_t j=0; j<count; ++j) {
                    unsigned shift = 24 - 8*(j%4);
                    assert(((regs[1+j/4] >> shift) & 255)==image[begin+j]);
                }
                begin += count;
            }
        };
        deliver(0,5); // Split the big-endian run count across reads.
        assert(call(slot,'R',gen)==0x55430000);
        deliver(5,sizeof image);
        assert(!call(slot,'A',gen));
        assert(!call(slot,'W',gen,0,"UW ACK x x\n"));
        assert(call(slot,'W',gen,0,ack));
    };
    ready(wp,'W',w);
    ready(cp,'C',c);
    assert(call('W','A',w)); auto first = regs[1];
    assert(!call('W','W',w,first,"UW KEY") && !call('W','W',w,first,"a\nb\n"));
    assert(!call('C','W',c,first,key) && call('W','W',w,first,key));
    assert(call('C','A',c)); auto second = regs[1];
    assert(call('W','D',w,first) && !call('W','W',w,first,key));
    assert(call('C','W',c,second,key));
    char buf[64] = {};
    assert(recv(wp, buf, 22, MSG_WAITALL) == 22 && !strcmp(buf,"UW ACK 1 0\nUW KEY 7 0\n"));
    assert(recv(cp, buf, 22, MSG_WAITALL) == 22 && !strcmp(buf,"UW ACK 1 0\nUW KEY 7 0\n"));
    assert(call('C','D',c,second) && !call('C','W',c,second,key));
    assert(call('C','A',c)); auto third = regs[1];
    assert(third != second && !call('C','W',c,second,key));
    // Replace a crashed caller without trusting it to send X.
    assert(call('W','T')); auto replacement = regs[1];
    assert(replacement != w && !call('W','X',w) && !call('W','A',w));
    assert(!recv(wp, buf, 1, 0));
    int fresh = accept(web, nullptr, nullptr);
    assert(fresh >= 0 && send(fresh, "RGB", 3, 0) == 3);
    assert(call('W','R',replacement) == 0x55430003 && regs[1] == 0x52474200);
    // Q must neither consume data nor carry capability across generations.
    uint32_t wide[8] = {};
    auto request = [&](char slot, char op, uint32_t gen, uint32_t token=0, size_t len=22) {
        char packet[23] = "[UNCLASSIC2]";
        packet[12] = slot;
        packet[13] = op;
        for (int i=0; i<4; ++i) {
            packet[14+i] = char(gen >> (24-8*i));
            packet[18+i] = char(token >> (24-8*i));
        }
        wide[7] = 12345;
        assert(b.dispatch(packet,len,wide) && wide[7]==12345);
        return wide[0];
    };
    assert(!request('W','Q',replacement)); // reading has already begun
    assert(!request('C','Q',c));
    assert(call('W','T'));
    uint32_t session = regs[1];
    close(fresh);
    fresh = accept(web,nullptr,nullptr);
    assert(fresh>=0);
    assert(!request('W','Q',replacement) && !request('W','Q',session,1));
    assert(!request('W','Q',session,0,23) && !request('W','B',session));
    unsigned char frame[8+8*772] = {0,0,0,1,0,0,3,4};
    for (size_t i=8; i<sizeof frame; ++i) frame[i]=i%251;
    assert(send(fresh,frame,sizeof frame,0)==sizeof frame);
    assert(request('W','Q',session)==0x55430000 && wide[1]==0x55435731);
    assert(!request('W','Q',session) && !request('W','B',session));
    assert(call('W','W',session,0,"UW GET 0 0\n"));
    assert(!call('W','B',session));
    size_t position = 0;
    while (position<sizeof frame) {
        assert(!call('W','W',session,0,ack) && !call('W','A',session));
        char op = position==24 ? 'R' : 'B';
        unsigned n = request('W',op,session) & 255;
        assert(n && n<=(op=='R'?12:24) && n<=sizeof frame-position);
        if (!position) assert(n==24);
        for (unsigned j=0; j<n; ++j)
            assert(((wide[1+j/4] >> (24-8*(j%4)))&255)==frame[position+j]);
        position+=n;
    }
    assert(request('W','B',session)==0x55430000);
    assert(call('W','W',session,0,ack));
    assert(shutdown(fresh,SHUT_WR)==0);
    assert(!request('W','B',session));
    assert(call('W','T'));
    replacement = regs[1];
    close(fresh);
    fresh = accept(web,nullptr,nullptr);
    assert(fresh>=0 && !request('W','B',replacement));
    assert(call('W','W',replacement,0,"UW GET 0 0\n"));
    assert(!request('W','Q',replacement));
    // A Notes connection has no console controls. Its EOF must not
    // revoke the calculator's foreground grant or seal the pair.
    int note = listener('N');
    assert(b.dispatch("[UNCLASSICN]T", 13, regs) && !regs[0]);
    setenv("NS_UNCLASSIC_SOCKET", path, 1);
    assert(b.dispatch("[UNCLASSICN]R", 13, regs) && !regs[0]);
    unsetenv("NS_UNCLASSIC_SOCKET");
    assert(b.dispatch("[UNCLASSICN]Wabc", 16, regs) && regs[0] == 0x55430003);
    int np = accept(note, nullptr, nullptr);
    assert(np >= 0 && recv(np, buf, 3, MSG_WAITALL) == 3 && !memcmp(buf,"abc",3));
    assert(b.dispatch("[UNCLASSICN]X", 13, regs) && !regs[0]);
    assert(send(np, "a", 1, 0) == 1);
    assert(b.dispatch("[UNCLASSICN]R", 13, regs) && regs[1] == 0x61000000);
    close(np);
    assert(b.dispatch("[UNCLASSICN]R", 13, regs) && !regs[0]);
    assert(b.dispatch("[UNCLASSICN]R", 13, regs) && !regs[0]);
    // Cold boot is repeatable. Warm reset closes even unused siblings.
    char launch[22] = "[UNCLASSIC2]WT";
    for (bool notesFirst : {true, false}) {
        UnclassicBridge other;
        other.reset();
        other.reset();
        if (notesFirst) assert(other.dispatch("[UNCLASSICN]R", 13, regs) && regs[0]);
        else assert(other.dispatch(launch, sizeof launch, regs) && regs[0]);
        int endpoint = accept(notesFirst ? note : web, nullptr, nullptr);
        assert(endpoint >= 0);
        other.reset();
        assert(!recv(endpoint, buf, 1, 0));
        close(endpoint);
        assert(other.dispatch(launch, sizeof launch, regs) && !regs[0]);
        assert(other.dispatch("[UNCLASSICN]R", 13, regs) && !regs[0]);
    }
    UnclassicBridge wrong;
    assert(wrong.dispatch("[UNCLASSICT]T", 13, regs) && !regs[0]);
    assert(wrong.dispatch("[UNCLASSICN]R", 13, regs) && regs[0]);
    int notesPeer = accept(note, nullptr, nullptr);
    assert(notesPeer >= 0);
    wrong.reset();
    close(notesPeer);
    int store = listener('S');
    UnclassicBridge onlyStore;
    auto query = [&](UnclassicBridge &client, const char *packet) {
        assert(client.dispatch(packet, strlen(packet), regs));
        return regs[0];
    };
    assert(!query(onlyStore, "[UNCLASSICS]W4"));
    assert(!query(onlyStore, "[UNCLASSICS]W12"));
    assert(!query(onlyStore, "[UNCLASSICS]R"));
    assert(query(onlyStore, "[UNCLASSICS]W?") == 0x55430001);
    int sc = accept(store, nullptr, nullptr);
    assert(sc >= 0 && recv(sc, buf, 1, 0) == 1 && buf[0] == '?');
    assert(query(onlyStore, "[UNCLASSICS]R") == 0x55430000);
    assert(query(onlyStore, "[UNCLASSICS]W<") == 0x55430001);
    int marker = accept(store, nullptr, nullptr);
    assert(marker >= 0 && recv(marker, buf, 1, 0) == 1 && buf[0] == '<');
    close(marker);
    for (char digit : {'3', '2'}) {
        assert(send(sc, &digit, 1, 0) == 1);
        assert(query(onlyStore, "[UNCLASSICS]R") == 0x55430001);
        assert(regs[1] == (uint32_t(digit) << 24));
    }
    assert(!recv(sc, buf, 1, 0));
    close(sc);
    assert(!query(onlyStore, "[UNCLASSICS]WH"));
    assert(!query(onlyStore, "[UNCLASSICS]WAA"));
    for (char op : {'A', 'B', 'C', 'D', 'E', 'F', 'G'}) {
        char packet[] = "[UNCLASSICS]WG";
        packet[13] = op;
        assert(query(onlyStore, packet) == 0x55430001);
        int trial = accept(store, nullptr, nullptr);
        assert(trial >= 0 && recv(trial, buf, 1, 0) == 1 && buf[0] == op);
        assert(send(trial, "FF", 2, 0) == 2);
        assert(query(onlyStore, "[UNCLASSICS]R") == 0x55430002 && regs[1] == 0x46460000);
        close(trial);
    }
    onlyStore.reset();
    assert(!query(onlyStore, "[UNCLASSICS]W?"));
    assert(onlyStore.dispatch(launch, sizeof launch, regs) && !regs[0]);
    int terminal = listener('T');
    int volume = listener('D');
    UnclassicBridge onlyDisk;
    assert(onlyDisk.dispatch("[UNCLASSICD]T", 13, regs) && regs[0]);
    int firstDisk = accept(volume, nullptr, nullptr);
    assert(firstDisk >= 0);
    onlyDisk.reset();
    assert(!recv(firstDisk, buf, 1, 0));
    close(firstDisk);
    assert(onlyDisk.dispatch("[UNCLASSICT]T", 13, regs) && !regs[0]);
    for (bool reset : {true, false}) {
        UnclassicBridge term;
        auto raw = [&](const char *packet) {
            assert(term.dispatch(packet, strlen(packet), regs));
            return regs[0];
        };
        assert(!raw("[UNCLASSICT]R") && !raw("[UNCLASSICT]Wno"));
        assert(raw("[UNCLASSICT]T") == 0x55430000);
        int conn = accept(terminal, nullptr, nullptr);
        assert(conn >= 0);
        assert(!raw("[UNCLASSICD]W+") && !raw("[UNCLASSICD]R"));
        assert(raw("[UNCLASSICD]T") == 0x55430000);
        int disk = accept(volume, nullptr, nullptr);
        assert(disk >= 0 && !raw("[UNCLASSICD]T"));
        assert(!raw("[UNCLASSICD]W12345678901234567890123456789012"));
        assert(raw("[UNCLASSICD]W+") == 0x55430001);
        assert(recv(disk, buf, 1, 0) == 1 && buf[0] == '+');
        assert(send(disk, "S", 1, 0) == 1);
        assert(raw("[UNCLASSICT]R") == 0x55430000);
        assert(raw("[UNCLASSICD]R") == 0x55430001 && regs[1] == 0x53000000);
        if (!reset) assert(raw("[UNCLASSICD]X") == 0x55430000);
        assert(raw("[UNCLASSICS]W0") == 0x55430001);
        int request = accept(store, nullptr, nullptr);
        assert(request >= 0 && recv(request, buf, 1, 0) == 1 && buf[0] == '0');
        assert(send(request, "30", 2, 0) == 2);
        assert(raw("[UNCLASSICS]R") == 0x55430002 && regs[1] == 0x33300000);
        close(request);
        assert(!raw("[UNCLASSICT]T") && !raw("[UNCLASSICN]Wno"));
        assert(!raw("[UNCLASSIC1]X") && !raw("[UNCLASSICN]R"));
        assert(raw("[UNCLASSICT]Wok") == 0x55430002);
        assert(recv(conn, buf, 2, MSG_WAITALL) == 2 && !memcmp(buf, "ok", 2));
        if (reset) term.reset();
        else assert(!raw("[UNCLASSICT]X"));
        assert(!recv(conn, buf, 1, 0));
        close(conn);
        assert(!recv(disk, buf, 1, 0));
        close(disk);
        assert(!raw("[UNCLASSICD]T") && !raw("[UNCLASSICD]R"));
        assert(!raw("[UNCLASSICT]T") && !raw("[UNCLASSICT]R"));
        if (reset) assert(term.dispatch(launch, sizeof launch, regs) && !regs[0]);
    }
    // Only the documents workspace binds U. Even a shell that has
    // already exited needs an explicit Quit before a new launch.
    int managed = listener('U');
    for (bool reset : {true, false}) {
        UnclassicBridge term;
        auto raw = [&](const char *packet) {
            assert(term.dispatch(packet, strlen(packet), regs));
            return regs[0];
        };
        assert(!raw("[UNCLASSICT]R") && !raw("[UNCLASSICT]Wno"));
        assert(raw("[UNCLASSICT]T") == 0x55430000);
        int conn = accept(managed, nullptr, nullptr);
        assert(conn >= 0);
        assert(!raw("[UNCLASSICT]T") && !raw("[UNCLASSICT]W\xfd"));
        assert(raw("[UNCLASSICT]Wok") == 0x55430002);
        assert(recv(conn, buf, 2, MSG_WAITALL) == 2 && !memcmp(buf, "ok", 2));
        if (reset) {
            term.reset();
            assert(!recv(conn, buf, 1, 0));
            close(conn);
            assert(!raw("[UNCLASSICT]T"));
            continue;
        }
        assert(!shutdown(conn, SHUT_WR));
        assert(!raw("[UNCLASSICT]R") && !raw("[UNCLASSICT]Wno"));
        assert(!raw("[UNCLASSICT]T"));
        assert(raw("[UNCLASSICT]X") == 0x55430000);
        assert(recv(conn, buf, 1, 0) == 1 && (unsigned char)buf[0] == 0xfd);
        assert(!recv(conn, buf, 1, 0));
        close(conn);
        assert(!raw("[UNCLASSICT]Wno") && !raw("[UNCLASSICN]R"));
        assert(raw("[UNCLASSICT]T") == 0x55430000);
        conn = accept(managed, nullptr, nullptr);
        assert(conn >= 0 && raw("[UNCLASSICT]R") == 0x55430000);
        assert(raw("[UNCLASSICT]X") == 0x55430000);
        assert(recv(conn, buf, 1, 0) == 1 && (unsigned char)buf[0] == 0xfd);
        close(conn);
        term.reset();
        assert(!raw("[UNCLASSICT]T") && !raw("[UNCLASSICD]T"));
    }
    close(managed);
    close(store);
    close(volume);
    close(terminal);
    close(note);
    assert(call('C','W',c,third,key));
    // Hold eight live sessions at once. The endpoint must select both the
    // right socket and the right generation, including after focus changes.
    struct Editor { char slot; int listener, peer; uint32_t generation; };
    Editor editors[6]{};
    char previous = 'C';
    uint32_t generation = c, token = third;
    for (unsigned i = 0; i < 6; ++i) {
        auto &e = editors[i];
        e.slot = "MAGRLP"[i];
        e.listener = listener(e.slot);
        assert(call(e.slot,'T'));
        e.generation = regs[1];
        assert(e.generation && e.generation != generation);
        e.peer = accept(e.listener, nullptr, nullptr);
        assert(e.peer >= 0);
        assert(!call(e.slot,'A',e.generation));
        ready(e.peer,e.slot,e.generation);
        assert(!call(e.slot,'W',e.generation,token,key));
        assert(call(e.slot,'A',e.generation));
        auto next = regs[1];
        assert(!call(previous,'W',generation,token,key));
        assert(call(e.slot,'W',e.generation,next,key));
        assert(recv(e.peer,buf,22,MSG_WAITALL) == 22 && !memcmp(buf,"UW ACK 1 0\nUW KEY 7 0\n",22));
        previous = e.slot;
        generation = e.generation;
        token = next;
    }
    for (auto &e : editors) {
        for (char other : "WCMAGRLP") {
            if (other != e.slot) assert(!call(other,'X',e.generation));
        }
        assert(call(e.slot,'R',e.generation) == 0x55430000);
    }
    for (char other : "NTSD/.") assert(!call(other,'T'));
    assert(call('C','X',c) && call('W','X',replacement));
    b.reset();
    assert(!call('W','T') && !call('C','T'));
    close(cp); close(wp); close(fresh); close(web); close(calc);
    for (auto &e : editors) {
        assert(!recv(e.peer,buf,1,0) && !call(e.slot,'T'));
        close(e.peer);
        close(e.listener);
    }
    for (char slot : "WCMAGRLPNTSDU") if (slot) {
        char file[128];
        snprintf(file, sizeof file, "%s/%c", path, slot);
        assert(!unlink(file));
    }
    assert(!rmdir(path));
}
