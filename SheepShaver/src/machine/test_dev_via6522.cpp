#include "adb_hle_callback_bytes.hpp"
/* Drives the 68k STM timeout-helper sequence (SPIKE-S3 §1.5) under a fake clock,
 * plus the M2 additions: N+1 expiry (N7), T2CL-read IFR acknowledge (N6), IFR
 * write-1-clear without timer disarm (N8), T1CL-read ack (S9), and eager IFR
 * latch via a bound EventScheduler with a fake time source. */
#include "dev_via6522.h"
#include "dev_cuda.h"
#include "event_sched.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <vector>

static int n_pass = 0;
#define CHECK(cond) do { assert(cond); n_pass++; } while (0)

static uint64_t fake_ticks = 0;                       // VIA ticks (783360 Hz)
static uint64_t fake_clock(void *) { return fake_ticks; }
static uint64_t stepping_clock(void *) { return fake_ticks++; }  // +1 tick per read (TOCTOU probe)
static uint64_t fake_sched_ns() {                     // scheduler sees the same instant in ns
	return (uint64_t)((unsigned __int128)fake_ticks * 1000000000u / VIA_CLOCK_HZ);
}
static bool direct_call(uint32_t, void (*fn)(void *), void *op) { fn(op); return true; }

static VIA6522 via;
#define BASE 0xF3016000u
static uint8_t rd(uint32_t off)            { return (uint8_t)VIARead(&via, BASE + off, 1); }
static void    wr(uint32_t off, uint8_t v) { VIAWrite(&via, BASE + off, 1, v); }

// Actual VIA/CUDA seams, paced by a deterministic completion scheduler. This
// scripts v02.28 ROM91f4..92cc, not a fabricated fourth packet byte.
struct RXTimer {
    void (*cb)(void *) = 0;
    void *opaque = 0;
    static void schedule(void *o, uint64_t delay, void (*cb)(void *), void *op) {
        CHECK(delay == CUDA_SR_DELAY_NS);
        RXTimer *t = (RXTimer *)o; t->cb = cb; t->opaque = op;
    }
    void fire() {
        CHECK(cb != 0);
        auto f = cb; void *o = opaque; cb = 0; f(o);
    }
};
static void rx_latch(void *v, uint8_t bits) { VIALatchIFRBits((VIA6522 *)v, bits); }
static int rx_ready(void *v) { return VIAIERHasSR((VIA6522 *)v); }
static bool rx_adb_pending = false;
static bool rx_power_pending = false;
static uint8_t rx_power_code = 0x7f;
static int rx_adb(void *, uint8_t cmd, const uint8_t *, int, uint8_t *reply, int max) {
    if (cmd == 0) return 0;
    if (cmd == 0x2c && rx_power_pending) {
        CHECK(max >= 2); reply[0]=rx_power_code;reply[1]=rx_power_code==0x7f?0x7f:0xff;
        rx_power_pending=false;return 2;
    }
    if (cmd == 0x3c && rx_adb_pending) {
        CHECK(max >= 2); reply[0] = 0x3a; reply[1] = 0xff;
        rx_adb_pending = false; return 2;
    }
    return 0;
}
static uint32_t rx_time(void *) { return 0x12345678; }
static unsigned rx_controls = 0;
static void rx_control(void *, uint8_t cmd) {
    CHECK(cmd == CUDA_CMD_POWERDOWN || cmd == CUDA_CMD_RESET_SYSTEM);
    ++rx_controls;
}
static void rom_drain(CudaDevice &c, RXTimer &timer,
                      const std::vector<uint8_t> &expect, uint64_t bytes_before,
                      bool readiness_already_latched = false,
                      std::vector<uint8_t> *counted = nullptr)
{
    std::vector<uint8_t> header;
    for (unsigned guard = 0; guard < CUDA_OUT_BUF_SIZE + 2; ++guard) {
        if (!readiness_already_latched) timer.fire();
        readiness_already_latched = false;
        CHECK(via.ifr_latched & 4);
        CHECK(via.irq_out == 1); // real VIA IER/IFR summary
        header.push_back(rd(0x1400)); //920a/921e/9222 counted SR latch
        CHECK(via.irq_out == 0);
        const int pos = c.out_pos;
        CHECK(rd(0x1400) == header.back()); // extra reads cannot eat next byte
        CHECK(c.out_pos == pos);
        uint8_t b = rd(0) & 0x38; //9280
        if (b == 0x38 || (b & 0x28) == 8) break;
        const uint64_t busy = c.autopoll_skip_busy;
        if (c.autopoll_on) {
            CudaAutopollTick(&c);
            CHECK(c.autopoll_skip_busy == busy + 1); // no overwrite during RX
        }
        if (b == 0x30) wr(0, rd(0) & ~0x20); //92a8 first TIP fall
        else wr(0, rd(0) ^ 0x10);           //929e byte acknowledge
        const int edge_pos = c.out_pos;
        wr(0, rd(0));                       // unchanged ORB isn't another byte
        CHECK(c.out_pos == edge_pos);
    }
    wr(0, rd(0) | 0x30);          //92b2 end handshake
    timer.fire();                //92b8 completion wait, separate from last byte
    CHECK(via.ifr_latched & 4);
    (void)rd(0x1400);             //92c6 tail read
    fprintf(stderr, "ROM receive: counted=%zu wire=%llu frame=%d\n",
            header.size(), (unsigned long long)(c.bytes_out - bytes_before), c.out_size);
    if(counted) *counted=header;
    CHECK(header.size() == expect.size() + 1);
    CHECK(memcmp(header.data() + 1, expect.data(), expect.size()) == 0);
    CHECK(c.bytes_out - bytes_before == expect.size());
    CHECK(c.out_size == (int)expect.size()); // no packet padding
    CHECK((rd(0) & 0x38) == 0x38);
    CHECK(c.sr_xfer_state == CUDA_SR_IDLE && c.rx_tail_open == 0);
    CHECK(via.irq_out == 0);
    const uint64_t arms = c.sr_timer_arms;
    const uint64_t bytes = c.bytes_out;
    CHECK(rd(0x1400) == expect.back()); // last latch survives end/tail/extra reads
    CHECK(c.bytes_out == bytes && c.sr_timer_arms == arms);
}
static void rom_transfer(CudaDevice &c, RXTimer &timer,
                         const std::vector<uint8_t> &command,
                         const std::vector<uint8_t> &expect, bool ier_control = false)
{
    CHECK(rd(0) & CUDA_TREQ); // real send-acquire must see an idle bus
    wr(0x1600, 0x10);
    for (size_t i = 0; i < command.size(); ++i) {
        wr(0x1400, command[i]);
        if (!i) { //9090/9096/909c first SR write, TACK high, TIP fall
            wr(0, rd(0) | 0x10); wr(0, rd(0) & ~0x20);
        } else wr(0, rd(0) ^ 0x10); //9168/916e later TX byte/TACK
        timer.fire();
    }
    const uint64_t bytes = c.bytes_out;
    if (ier_control) wr(0x1c00, 4); // disable SR before turnaround readiness
    wr(0x1600, 0);                 //91f4 turnaround
    CHECK(rd(0x1400) == command.back()); //91fc discard must see old SR
    CHECK(!(via.ifr_latched & 4));
    CHECK(c.out_pos == 0 && c.bytes_out == bytes);
    wr(0, rd(0) | 0x30);           //9200 TIP remains high
    if (ier_control) {
        timer.fire();             // IER-disabled completion reschedules
        CHECK(!(via.ifr_latched & 4) && !via.irq_out);
        CHECK(c.sr_int_pending && c.sr_timer_reschedules > 0);
        wr(0x1c00, 0x84);
    }
    rom_drain(c, timer, expect, bytes);
}
// READ_PRAM's02ff table entry selects caller PB+6/+8 payload bounds.
// Unlike rom_drain's frame-order control, switch from header quota4 to the
// real924c destination/count/flag1 branch and end before the full reply drains.
static void rom_partial_pram(CudaDevice &c, RXTimer &timer)
{
    const uint8_t command[4] = {1, CUDA_CMD_READ_PRAM, 0, 0xa1};
    CHECK(rd(0) & CUDA_TREQ);
    wr(0x1600, 0x10);
    for (unsigned i = 0; i < 4; ++i) {
        wr(0x1400, command[i]);
        if (!i) { wr(0, rd(0) | 0x10); wr(0, rd(0) & ~0x20); }
        else wr(0, rd(0) ^ 0x10);
        timer.fire();
    }
    const uint64_t before = c.bytes_out;
    wr(0x1600, 0); (void)rd(0x1400); //91f4/91fc
    wr(0, rd(0) | 0x30);           //9200, must preserve untouched queue
    CHECK(c.out_pos == 0 && c.out_size == 98);
    uint8_t header[4];
    unsigned header_quota = 4;
    while (header_quota) {
        timer.fire(); CHECK(via.irq_out);
        const unsigned at = 4 - header_quota;
        header[at] = rd(0x1400);   //920a/921e store/count header only
        --header_quota;
        uint8_t b = rd(0) & 0x38;
        CHECK(!(b & CUDA_TREQ)); // all header plus payload remain available
        if (b == 0x30) wr(0, rd(0) & ~CUDA_TIP);
        else wr(0, rd(0) ^ CUDA_TACK);
    }
    CHECK(header[0] == 0xa1 && header[1] == 1 && header[2] == 0 && header[3] == CUDA_CMD_READ_PRAM);
    uint8_t destination[3] = {0xcc, 0xcc, 0xcc};
    unsigned remaining = 1;       // declared caller PB+6, not a live guest claim
    timer.fire(); CHECK(via.irq_out);
    const uint8_t byte = rd(0x1400); //920a, service+e quota now0
    CHECK(!(rd(0) & CUDA_TIP));    //924c payload route
    if (remaining) destination[1] = byte; //9254/9258/925e
    CHECK(!(rd(0) & CUDA_TREQ));   //9260, device still has more than requested
    --remaining;                 //926c; flag1 set, zero ->9276/92b2
    CHECK(remaining == 0 && destination[0] == 0xcc && destination[2] == 0xcc);
    CHECK(destination[1] == c.pram[0xa1]);
    CHECK(c.bytes_out - before == 4); // three frame bytes plus ONE payload
    wr(0, rd(0) | 0x30); timer.fire(); // bounded host receive-end + completion
    (void)rd(0x1400);             //92c6 tail; no further wire byte requested
    fprintf(stderr, "ROM partial PRAM: payload=1 latched=%llu out=%d/%d treq=%d state=%d\n",
            (unsigned long long)(c.bytes_out - before), c.out_pos, c.out_size,
            c.treq_asserted, c.sr_xfer_state);
    CHECK(rd(0) & CUDA_TREQ);     // must release bus despite unread PRAM tail
    CHECK(c.sr_xfer_state == CUDA_SR_IDLE);
    rom_transfer(c, timer, {1, CUDA_CMD_GET_TIME}, {1,0,CUDA_CMD_GET_TIME,0x12,0x34,0x56,0x78});
}
static void test_rom_receive()
{
    CudaDevice c; RXTimer timer;
    VIAReset(&via, BASE, fake_clock, 0);
    CudaReset(&c, rx_time, 0); VIABindCuda(&via, &c);
    CudaBindADB(&c, rx_adb, 0);
    CudaBindSystemControl(&c, rx_control, 0);
    CudaBindTimerDelivery(&c, RXTimer::schedule, &timer, rx_latch, &via);
    CudaBindIERReady(&c, rx_ready);
    wr(0x0400, 0x30); wr(0, 0x38); wr(0x1c00, 0x84);
    rom_transfer(c, timer, {0, 0}, {0, 0, 0}, true);
    rom_partial_pram(c, timer);
    rom_transfer(c, timer, {1, CUDA_CMD_GET_TIME}, {1, 0, CUDA_CMD_GET_TIME, 0x12,0x34,0x56,0x78});
    rom_transfer(c, timer, {1, CUDA_CMD_WRITE_PRAM,0,0xfe,0xab,0xcd}, {1,0,CUDA_CMD_WRITE_PRAM});
    CHECK(c.pram[0xfe] == 0xab && c.pram[0xff] == 0xcd);
    rom_transfer(c, timer, {1, CUDA_CMD_READ_PRAM,0,0xfe}, {1,0,CUDA_CMD_READ_PRAM,0xab,0xcd});
    rom_transfer(c, timer, {1, CUDA_CMD_RESET_SYSTEM}, {1,0,CUDA_CMD_RESET_SYSTEM});
    rom_transfer(c, timer, {1, CUDA_CMD_POWERDOWN}, {1,0,CUDA_CMD_POWERDOWN});
    CHECK(rx_controls == 2 && c.resets_latched == 1 && c.powerdowns_latched == 1);
    rom_transfer(c, timer, {1, CUDA_CMD_POWERDOWN,0}, {2,CUDA_ERR_BAD_ARGS,1,CUDA_CMD_POWERDOWN});
    CHECK(rx_controls == 2); // malformed request cannot notify host
    rom_transfer(c, timer, {1, CUDA_CMD_AUTOPOLL,1}, {1,0,CUDA_CMD_AUTOPOLL});
    rx_adb_pending = true;
    const uint64_t bytes = c.bytes_out;
    CudaAutopollTick(&c);       // real unsolicited producer, no forged RX buffer
    CHECK(!rx_adb_pending && c.autopoll_pkts == 1);
    CHECK(c.out_pos == 0);
    rom_drain(c, timer, {0,0x40,0x3c,0x3a,0xff}, bytes, true);
    // Device-derived bytes versus the exact published callback's operand
    // contract. This does NOT execute the 68k ISR/stub or prove live callback A0.
    CudaSyncADBFromHLE(&c,1,1u<<2);
    for(uint8_t edge: {uint8_t(0x7f),uint8_t(0xff)}) {
        rx_power_code=edge;rx_power_pending=true;
        const uint64_t power_before=c.bytes_out;CudaAutopollTick(&c);
        CHECK(!rx_power_pending && c.autopoll_pkts==(edge==0x7f?2u:3u));
        std::vector<uint8_t> counted;
        rom_drain(c,timer,{0,0x40,0x2c,edge,edge==0x7f?uint8_t(0x7f):uint8_t(0xff)},power_before,true,&counted);
        CHECK(counted.size()==6);
        // Canaries cover only copying the captured bytes; the stub is not executed.
        uint8_t guarded[10];memset(guarded,0xa6,sizeof guarded);
        memcpy(guarded+2,counted.data(),counted.size());
        const auto code=AdbHleCallbackBytes(true);
        // Inspect fixed code-data operands only, NOT a 68k instruction engine.
        CHECK(code.size()==46 && code[0]==0x70 && code[1]==0 &&
              code[2]==0x10 && code[3]==0x28);
        const unsigned command_index=(unsigned(code[4])<<8)|code[5];
        CHECK(command_index+2<counted.size());
        fprintf(stderr,"HLE-BYTE-CONTRACT active power=%02x command_index=%u observed=%02x required=2c scope=device-and-code-data-not-68k-execution\n",edge,command_index,counted[command_index]);
        CHECK(counted[command_index]==0x2c);
        CHECK(counted[command_index+1]==edge && counted[command_index+2]==(edge==0x7f?0x7f:0xff));
        CHECK(code[34]==0x11 && code[35]==0x7c && code[36]==0 && code[37]==2);
        CHECK(((unsigned(code[38])<<8)|code[39])==command_index);
        CHECK(((unsigned(code[40])<<8)|code[41])==(0x5088u|(command_index<<9)));
        const auto passive=AdbHleCallbackBytes(false);
        CHECK(passive.size()==46 && passive[5]==2 && passive[39]==2 && passive[40]==0x54);
        for(unsigned i=0;i<code.size();++i)
            if(i!=5 && i!=39 && i!=40) CHECK(code[i]==passive[i]);

        CHECK(guarded[0]==0xa6 && guarded[1]==0xa6 && guarded[8]==0xa6 && guarded[9]==0xa6);
    }
    VIABindCuda(&via, 0);
}

// #2959: the first ADB packet pair of a session, with the second packet posted
// inside the first one's receive tail. Scripted from the v02.28 ROM ISR at
// 0x5000918a: per SR int it reads SR (0x5000920a) and classifies ORB&0x38
// (0x50009280); on the last byte it negates TIP/TACK (0x500092b2), polls IFR.SR
// with no timeout (0x500092b8..0x500092c4), makes one more SR read (0x500092c6, the
// "tail read") and retires the request (0x500092cc). Real VIA6522: an SR read
// clears IFR.SR. The autopoll tick runs on the host tick thread, so it can land
// anywhere in this sequence; this script puts it between 0x500092b2 and the tail
// read, the window the 2026-11-12 stalled shutdown recorded (in_tail_pkts=2).
// No retire gate is involved: on the first pair it is unarmed by design (#2565).
struct FirstPairRig {
    CudaDevice c;
    RXTimer timer;
};
static void first_pair_drain_to_tail(FirstPairRig &r);
static void first_pair_setup(FirstPairRig &r)
{
    VIAReset(&via, BASE, fake_clock, 0);
    CudaReset(&r.c, rx_time, 0); VIABindCuda(&via, &r.c);
    CudaBindADB(&r.c, rx_adb, 0);
    CudaBindTimerDelivery(&r.c, RXTimer::schedule, &r.timer, rx_latch, &via);
    CudaBindIERReady(&r.c, rx_ready);
    wr(0x0400, 0x30); wr(0, 0x38); wr(0x1c00, 0x84);
    rom_transfer(r.c, r.timer, {1, CUDA_CMD_AUTOPOLL, 1}, {1, 0, CUDA_CMD_AUTOPOLL});
    CudaSyncADBFromHLE(&r.c, 1, 1u << 2);   // keyboard at 2 (Power key = 0x7f)
    rx_power_code = 0x7f; rx_power_pending = true;
    CudaAutopollTick(&r.c);                  // packet 1: the press, first of the session
    CHECK(r.c.autopoll_pkts == 1 && (via.ifr_latched & 4));
    first_pair_drain_to_tail(r);
}
// ISR byte loop for the posted packet, then the 92b2 end handshake: the tail opens.
static void first_pair_drain_to_tail(FirstPairRig &r)
{
    bool first = true;
    for (unsigned guard = 0; guard < 16; ++guard) {
        if (!first) r.timer.fire();
        first = false;
        CHECK(via.ifr_latched & 4);
        (void)rd(0x1400);                    // 920a
        const uint8_t b = rd(0) & 0x38;      // 9280
        if (b == 0x38 || (b & 0x28) == 8) break;
        if (b == 0x30) wr(0, rd(0) & ~0x20); // 92a8 first TIP fall
        else wr(0, rd(0) ^ 0x10);            // 929e byte acknowledge
    }
    CHECK(r.c.out_pos == 5 && !r.c.treq_asserted);
    wr(0, rd(0) | 0x30);                     // 92b2 end handshake: the tail opens
    CHECK(r.c.rx_tail_open == 1 && r.c.sr_xfer_state == CUDA_SR_IDLE);
}
// The tick that lands inside the tail: the release is already in the ring.
static void first_pair_post_release_in_tail(FirstPairRig &r)
{
    rx_power_code = 0xff; rx_power_pending = true;
    CudaAutopollTick(&r.c);
    CHECK(!rx_power_pending && r.c.autopoll_pkts == 2);
    CHECK(r.c.apoll_dequeue_in_tail == 1);   // the [CUDA-TAIL] in_tail=1 of the stall
}
// 92b8..92c6: IFR poll, then the tail read; 92cc retires and the ISR returns.
static void first_pair_rom_tail(FirstPairRig &r)
{
    CHECK(rd(0x1a00) & 4);                   // 92be: the end-of-transfer completion
    (void)rd(0x1400);                        // 92c6 tail read: clears IFR.SR
    CHECK(r.c.rx_tail_open == 0);
}
static void test_first_pair_tail()
{
    // (1) Reproduction. The release must still be announced after the tail read:
    // the guest's next wait is a polled IFR.SR loop with no timeout.
    {
        FirstPairRig r; first_pair_setup(r);
        first_pair_post_release_in_tail(r);
        first_pair_rom_tail(r);
        if (r.timer.cb) r.timer.fire();      // time passes; any armed completion lands
        const bool announced = (via.ifr_latched & 4) != 0;
        fprintf(stderr, "FIRST-PAIR-TAIL: after tail read ifr_sr=%d irq=%d treq=%d "
                "state=%d out=%d/%d pending=%d\n", announced ? 1 : 0, via.irq_out,
                r.c.treq_asserted, r.c.sr_xfer_state, r.c.out_pos, r.c.out_size,
                r.c.sr_int_pending);
        CHECK(r.c.treq_asserted && r.c.out_pos == 0 && r.c.out_size == 5);
        CHECK(announced);                    // FAILS on the unfixed model: flag lost
        CHECK(via.irq_out == 1);
        // The ISR now takes the release exactly like any first packet.
        rom_drain(r.c, r.timer, {0, 0x40, 0x2c, 0xff, 0xff}, r.c.bytes_out, true);
        CHECK(r.c.rx_byte0_stolen == 0 && !r.c.treq_asserted);
        for (int i = 0; i < 70; ++i) CudaAutopollTick(&r.c);
        CHECK(r.c.stall_reported == 0);
        CHECK(r.c.rx_attn_deferrals == 1 && r.c.rx_attn_raised_at_read == 1);
        CHECK(r.c.rx_attn_timeouts == 0 && r.c.rx_attn_superseded == 0);
        // Later in the session, a pair whose second packet arrives after the tail
        // read is announced immediately, exactly as before #2959.
        rx_power_code = 0x7f; rx_power_pending = true;
        CudaAutopollTick(&r.c);
        CHECK(r.c.autopoll_pkts == 3 && (via.ifr_latched & 4));
        rom_drain(r.c, r.timer, {0, 0x40, 0x2c, 0x7f, 0x7f}, r.c.bytes_out, true);
        rx_power_code = 0xff; rx_power_pending = true;
        CudaAutopollTick(&r.c);
        CHECK(r.c.autopoll_pkts == 4 && (via.ifr_latched & 4));
        rom_drain(r.c, r.timer, {0, 0x40, 0x2c, 0xff, 0xff}, r.c.bytes_out, true);
        CHECK(r.c.rx_attn_deferrals == 1 && r.c.apoll_dequeue_in_tail == 1);
        VIABindCuda(&via, 0);
    }
    // (2) Negative control / A-B switch: the pre-#2959 immediate latch reproduces
    // the live wedge exactly, and the [CUDA-STALL] detector names it.
    {
        FirstPairRig r; first_pair_setup(r);
        r.c.tail_attn_immediate = 1;
        first_pair_post_release_in_tail(r);
        first_pair_rom_tail(r);
        if (r.timer.cb) r.timer.fire();
        CHECK(!(via.ifr_latched & 4) && via.irq_out == 0);   // ifr=60 irq=0
        CHECK(r.c.treq_asserted && r.c.out_pos == 0 && r.c.out_size == 5 &&
              r.c.sr_xfer_state == CUDA_SR_RX);              // state=2 out=0/5 treq=1
        for (int i = 0; i < 200; ++i) CHECK(!(rd(0x1a00) & 4)); // the polled wait
        for (int i = 0; i < 64; ++i) CudaAutopollTick(&r.c);
        CHECK(r.c.stall_reported == 1 && r.c.rx_attn_deferrals == 0);
        char line[512];
        CHECK(CudaFormatTailWitness(&r.c, line, sizeof(line)) > 0);
        CHECK(strstr(line, "attn_mode=immediate") != NULL);
        VIABindCuda(&via, 0);
    }
    // (3) A guest that never makes the tail read: the deferred announcement must
    // not hold the packet forever. It is raised after CUDA_TAIL_ATTN_BOUND busy
    // ticks (and not before), counted as a timeout.
    {
        FirstPairRig r; first_pair_setup(r);
        first_pair_post_release_in_tail(r);
        if (r.timer.cb) r.timer.fire();      // end-of-transfer completion lands
        CHECK(via.ifr_latched & 4);
        wr(0x1a00, 4);                       // acknowledged by an IFR write-1-clear, no SR read
        CHECK(!(via.ifr_latched & 4) && r.c.rx_tail_open == 1);
        for (unsigned i = 1; i < CUDA_TAIL_ATTN_BOUND; ++i) {
            CudaAutopollTick(&r.c);
            CHECK(!(via.ifr_latched & 4) && r.c.rx_attn_deferred == 1);
        }
        CudaAutopollTick(&r.c);              // the bound-th busy tick
        CHECK((via.ifr_latched & 4) && r.c.rx_attn_deferred == 0);
        CHECK(r.c.rx_attn_timeouts == 1 && r.c.stall_reported == 0);
        // The packet is then received normally (its first read also closes the tail).
        rom_drain(r.c, r.timer, {0, 0x40, 0x2c, 0xff, 0xff}, r.c.bytes_out, true);
        CHECK(!r.c.treq_asserted && r.c.rx_attn_raised_at_read == 0);
        VIABindCuda(&via, 0);
    }
    // (5) A guest command send starts while an announcement is held (ACR.4 set, SR
    // written): the send discards the queued packet, so the held flag must go with it.
    // Otherwise a later tail read (or the backstop) raises IFR.SR with no packet behind
    // it, and the v02.28 ISR has no spurious-SR branch (it runs the dead-bus end
    // handshake at 0x500092b2 and dispatches through a stale [G+0x34] at 0x500092cc).
    {
        FirstPairRig r; first_pair_setup(r);
        first_pair_post_release_in_tail(r);
        if (r.timer.cb) r.timer.fire();
        wr(0x1a00, 4);                       // completion acknowledged without an SR read
        CHECK(r.c.rx_attn_deferred == 1);
        const uint8_t cmd[2] = {1, CUDA_CMD_GET_TIME};
        wr(0x1600, 0x10);                    // ACR shift-out: the guest sends
        for (unsigned i = 0; i < 2; ++i) {
            wr(0x1400, cmd[i]);
            if (!i) { wr(0, rd(0) | 0x10); wr(0, rd(0) & ~0x20); }
            else wr(0, rd(0) ^ 0x10);
            if (!i) CHECK(r.c.rx_attn_deferred == 0 && r.c.rx_tail_closed_by_tx == 1);
            r.timer.fire();
        }
        wr(0x1600, 0); (void)rd(0x1400);     // 91f4/91fc turnaround
        wr(0, rd(0) | 0x30);
        rom_drain(r.c, r.timer, {1, 0, CUDA_CMD_GET_TIME, 0x12, 0x34, 0x56, 0x78}, r.c.bytes_out);
        // The response's tail read must not raise the discarded packet's announcement.
        CHECK(r.c.rx_attn_deferred == 0 && r.c.rx_attn_raised_at_read == 0);
        CHECK(r.timer.cb == 0 && !r.c.sr_int_pending);
        CHECK(!(via.ifr_latched & 4) && via.irq_out == 0);
        for (unsigned i = 0; i < CUDA_TAIL_ATTN_BOUND + 2; ++i) CudaAutopollTick(&r.c);
        CHECK(!(via.ifr_latched & 4) && r.c.rx_attn_timeouts == 0);
        VIABindCuda(&via, 0);
    }
    // (6) Two deferrals in one rig: the backstop count starts afresh for each. The
    // first waits 10 busy ticks and is raised at its tail read; the second is never
    // read and must still take the full CUDA_TAIL_ATTN_BOUND ticks.
    {
        FirstPairRig r; first_pair_setup(r);
        first_pair_post_release_in_tail(r);
        for (int i = 0; i < 10; ++i) CudaAutopollTick(&r.c);   // busy: packet queued
        CHECK(r.c.rx_attn_deferred == 1 && r.c.rx_attn_wait == 10);
        first_pair_rom_tail(r);
        rom_drain(r.c, r.timer, {0, 0x40, 0x2c, 0xff, 0xff}, r.c.bytes_out, false);
        CHECK(r.c.rx_attn_raised_at_read == 1);
        rx_power_code = 0x7f; rx_power_pending = true;
        CudaAutopollTick(&r.c);              // next press, announced normally
        CHECK(r.c.autopoll_pkts == 3 && (via.ifr_latched & 4));
        first_pair_drain_to_tail(r);
        rx_power_code = 0xff; rx_power_pending = true;
        CudaAutopollTick(&r.c);              // second deferral
        CHECK(r.c.autopoll_pkts == 4 && r.c.rx_attn_deferrals == 2);
        if (r.timer.cb) r.timer.fire();
        wr(0x1a00, 4);
        for (unsigned i = 1; i < CUDA_TAIL_ATTN_BOUND; ++i) {
            CudaAutopollTick(&r.c);
            CHECK(!(via.ifr_latched & 4) && r.c.rx_attn_deferred == 1);
        }
        CudaAutopollTick(&r.c);
        CHECK((via.ifr_latched & 4) && r.c.rx_attn_timeouts == 1);
        VIABindCuda(&via, 0);
    }
    // (4) The guest starts the queued packet on its own (TREQ seen, TIP fall) before
    // any SR read: the deferred announcement is dropped, never a phantom completion.
    {
        FirstPairRig r; first_pair_setup(r);
        first_pair_post_release_in_tail(r);
        if (r.timer.cb) r.timer.fire();
        wr(0x1a00, 4);
        CHECK(!(rd(0) & CUDA_TREQ));         // TREQ asserted (active low)
        wr(0, rd(0) & ~0x20);                // TIP fall: byte 0 latched by the edge
        CHECK(r.c.rx_attn_deferred == 0 && r.c.rx_attn_superseded == 1);
        CHECK(r.c.out_pos == 1);
        VIABindCuda(&via, 0);
    }
}

int main()
{
	test_rom_receive();
	test_first_pair_tail();
	VIAReset(&via, BASE, fake_clock, 0);

	// --- STM timeout helper sequence (S3 §1.5), lazy mode (no scheduler bound) ---
	wr(0x0600, rd(0x0600) | 0x08);   // DDRA: PA3 output
	wr(0x1e00, rd(0x1e00) & ~0x08);  // ORA no-handshake: PA3 low
	wr(0x1600, 0x00);                // ACR = 0: one-shot T2, SR off
	wr(0x1c00, 0x20);                // IER <- 0x20: bit7 clear => DISABLE T2 interrupt
	CHECK((rd(0x1c00) & 0x20) == 0);
	wr(0x1000, 0xFF);                // T2C-L latch
	wr(0x1200, 0xFF);                // T2C-H: load 0xFFFF, clear IFR.5, start
	CHECK((rd(0x1a00) & 0x20) == 0); // armed, not expired
	// N7: expiry at N+1 ticks — at dt == N it has NOT fired yet:
	fake_ticks += 0xFFFF;
	CHECK((rd(0x1a00) & 0x20) == 0);
	fake_ticks += 1;                 // dt == N+1
	CHECK((rd(0x1a00) & 0x20) == 0x20);
	CHECK(via.t2_state == VIA_TIMER_FIRED);
	// N8: IFR write-1-clear clears the flag; FIRED is consumed, no re-assert:
	wr(0x1a00, 0x20);
	CHECK((rd(0x1a00) & 0x20) == 0);
	fake_ticks += 0x100;
	CHECK((rd(0x1a00) & 0x20) == 0);

	// IFR bit 7 master: set only when (IFR & IER & 0x7F) != 0.
	wr(0x1c00, 0xA0);                // IER: enable T2
	wr(0x1000, 0x10); wr(0x1200, 0x00);  // T2 = 0x0010
	fake_ticks += 0x20;
	uint8_t ifr = rd(0x1a00);
	CHECK((ifr & 0x20) && (ifr & 0x80));
	// N6: T2C-L read acknowledges (clears) IFR.T2:
	(void)rd(0x1000);
	CHECK((rd(0x1a00) & 0x20) == 0);

	// T2C reads return the live decrementing count while RUNNING.
	wr(0x1000, 0x00); wr(0x1200, 0x01);  // T2 = 0x0100
	fake_ticks += 0x40;
	CHECK(rd(0x1200) == 0x00);            // high byte first: no acknowledge side effect
	CHECK(rd(0x1000) == 0xC0);            // 0x0100 - 0x40 (this read also acks — flag was clear)
	wr(0x1a00, 0x20);                     // clean up (timer still RUNNING; N8: stays running)
	fake_ticks += 0x200;                  // let it fire
	CHECK((rd(0x1a00) & 0x20) == 0x20);   // RUNNING -> FIRED still happens after an IFR clear
	wr(0x1a00, 0x20);

	// Stored-state registers round-trip + Cuda loud stub telemetry.
	wr(0x0000, 0x18); CHECK((rd(0x0000) & 0x18) == 0x18);
	CHECK(via.cuda_touches > 0);
	wr(0x1400, 0x55); CHECK(rd(0x1400) == 0x55);
	CHECK(via.cuda_touches >= 3);
	CHECK(VIATakePendingWarning(&via) != 0 && VIATakePendingWarning(&via) == 0);

	// T1 minimal: load via T1C-H, IFR bit 6 after expiry (N+1 rule applies).
	wr(0x0800, 0x10); wr(0x0a00, 0x00);
	fake_ticks += 0x11;
	CHECK((rd(0x1a00) & 0x40) == 0x40);
	(void)rd(0x0800);                     // (rev 2 S9) T1CL read acknowledges T1
	CHECK((rd(0x1a00) & 0x40) == 0);

	// --- Eager path: bound scheduler latches IFR with NO intervening register read ---
	EventScheduler es;
	es.set_clock_source(fake_sched_ns);
	es.set_queue_changed_hook([]() {});
	VIAReset(&via, BASE, fake_clock, 0);
	VIABindScheduler(&via, &es, direct_call);
	wr(0x1000, 0x40); wr(0x1200, 0x00);   // T2 = 0x0040: arms a one-shot at (0x41 ticks) in ns
	fake_ticks += 0x41;
	es.run_due_events();                   // pump: expiry event fires under locked_call
	CHECK(via.t2_state == VIA_TIMER_FIRED);
	CHECK((via.ifr_latched & 0x20) == 0x20);   // latched WITHOUT any VIARead
	// Re-arm before expiry: stale event must no-op (generation guard).
	wr(0x1000, 0x10); wr(0x1200, 0x00);   // gen G: T2 = 0x10
	wr(0x1000, 0xF0); wr(0x1200, 0x00);   // gen G+1: T2 = 0xF0 (re-write while running)
	fake_ticks += 0x20;                    // past gen-G deadline, before gen-G+1's
	es.run_due_events();                   // gen-G event fires -> must be ignored
	CHECK(via.t2_state == VIA_TIMER_RUNNING);
	CHECK((rd(0x1a00) & 0x20) == 0);

	// --- Fix-1 boundary: T2CL read at exactly dt == N returns 0x00, not 0xFFxx ---
	// (lazy/unbound config so the pump can't interfere; drain the eager section's
	// queued one-shot first - its lambda holds &via, whose binding the reset nulls)
	es.cancel_all_events();
	VIAReset(&via, BASE, fake_clock, 0);
	wr(0x1000, 0x30); wr(0x1200, 0x00);   // T2 = 0x0030
	fake_ticks += 0x30;                    // dt == N exactly: counter at 0, not fired (N7)
	CHECK(rd(0x1000) == 0x00);
	CHECK(via.t2_state == VIA_TIMER_RUNNING);

	// --- Fix-1 TOCTOU discriminator: clock that ADVANCES BETWEEN READS (rev 3 Q1).
	// The frozen-clock boundary check above passes even against the pre-fix
	// two-read code; this one fails pre-fix (returns 0xFF) and passes fixed. ---
	VIAReset(&via, BASE, stepping_clock, 0);
	wr(0x1000, 0x30); wr(0x1200, 0x00);   // arm consumes one read for load_time
	fake_ticks += 0x2F;                    // the count-read itself lands at dt == 0x30
	CHECK(rd(0x1000) == 0x00);             // pre-fix: 0xFF (second read pushed dt past cnt)
	CHECK(via.t2_state == VIA_TIMER_RUNNING);
	VIAReset(&via, BASE, fake_clock, 0);   // restore the frozen clock for what follows

	// --- Fix-2: blind IFR clear across an un-polled deadline stays clear ---
	wr(0x1000, 0x10); wr(0x1200, 0x00);   // T2 = 0x0010
	fake_ticks += 0x20;                    // deadline passed, NO intervening read
	wr(0x1a00, 0x20);                      // blind write-1-clear: settles then clears
	CHECK((rd(0x1a00) & 0x20) == 0);       // flag must NOT be resurrected by the poll

	// --- M6a Wave 2 #4: per-register read histogram ---
	VIAReset(&via, BASE, fake_clock, 0);   // reset clears reg_reads
	CHECK(via.reg_reads[13] == 0);
	(void)rd(0x1a00); (void)rd(0x1a00); (void)rd(0x1a00);   // IFR (reg 13) x3
	(void)rd(0x1000);                                       // T2CL (reg 8) x1
	CHECK(via.reg_reads[13] == 3);
	CHECK(via.reg_reads[8] == 1);
	char hist[256];
	CHECK(VIAFormatReadHistogram(&via, hist, sizeof(hist)) > 0);
	CHECK(strcmp(hist, "T2CL=1 IFR=3") == 0);   // nonzero entries, register order
	char top[64];
	CHECK(VIAFormatTopReads(top, sizeof(top)) == 0);  // not registered yet
	VIARegisterDiagInstance(&via);
	CHECK(VIAFormatTopReads(top, sizeof(top)) > 0);
	CHECK(strcmp(top, "(IFR=3,T2CL=1)") == 0);        // top-2, descending
	char state[192];
	CHECK(VIAFormatState(&via, state, sizeof(state)) > 0);
	CHECK(strstr(state, "ifr=00 ier=00 irq=0") != 0);
	CHECK(VIAFormatState(&via, state, 0) == 0);
	CHECK(VIAFormatSROrderTrace(&via, state, sizeof(state)) == 0);

	// --- M3b Task 3: Cuda attachment seam (bind a REAL CudaDevice) -------------
	// All checks above ran UNBOUND (M1 loud-stub behavior verified intact).
	// Now script CV-0 + a full GET_TIME through the VIA register surface.
	static CudaDevice cu;
	VIAReset(&via, BASE, fake_clock, 0);
	CudaReset(&cu, 0, 0);                  // no time source: GET_TIME returns 0
	VIABindCuda(&via, &cu);
	VIAEnableSROrderTrace(&via, true);
	VIALatchIFRBits(&via, 0x04);
	(void)rd(0x1400);                      // SR read clears the latched IFR.SR
	(void)rd(0x1a00);                      // retain the value seen after that clear
	{
		char order[1024];
		CHECK(VIAFormatSROrderTrace(&via, order, sizeof(order)) > 0);
		CHECK(strstr(order, "events=3 retained=3 overwritten=0") != 0);
		CHECK(strstr(order, "#0 latch    before=00 after=04 value=04") != 0);
		CHECK(strstr(order, "#1 read-sr  before=04 after=00") != 0);
		CHECK(strstr(order, "#2 read-ifr before=00 after=00 value=00") != 0);
	}
	VIAEnableSROrderTrace(&via, false);
	wr(0x0400, 0x30);                      // DDRB = 0x30 (bits 4/5 out, bit 3 in)
	wr(0x0000, 0x38);                      // ORB idle (TACK+TIP negated)
	CHECK((rd(0x0000) & 0x08) == 0x08);    // CV-1: derived bit 3 high (idle)
	CHECK(via.cuda_touches == 0);          // loud stub replaced when bound
	// CV-0 sync/attention: ORB 0x28 (TACK asserted-low, TIP negated)
	wr(0x0000, 0x28);
	CHECK((rd(0x0000) & 0x08) == 0);       // TREQ asserted: the 18338 poll terminates
	CHECK((rd(0x1a00) & 0x04) == 0x04);    // IFR bit 2 raised (seen via R_IFR read)
	(void)rd(0x1400);                      // SR read clears IFR.2 (M4)
	CHECK((rd(0x1a00) & 0x04) == 0);
	wr(0x0000, 0x38);                      // host negates TACK: sync done
	CHECK((rd(0x0000) & 0x08) == 0x08);    // back to idle
	CHECK((rd(0x1a00) & 0x04) == 0x04);    // raise from the sync-end edge
	wr(0x1a00, 0x04);                      // IFR write-1-clear works on bit 2 too
	CHECK((rd(0x1a00) & 0x04) == 0);
	CHECK(cu.syncs == 1);
	// Full GET_TIME via the register surface (proves ORB writes forward the
	// live ACR and the Cuda SR byte replaces the VIA's stored sr both ways).
	wr(0x1600, 0x10);                      // ACR bit 4: shift out (host->Cuda)
	wr(0x1400, 0x01);                      // SR = PSEUDO packet type
	wr(0x0000, 0x18);                      // assert TIP: byte 0 captured
	CHECK((rd(0x1a00) & 0x04) == 0x04);    // capture raises IFR.2
	wr(0x1400, 0x03);                      // SR = GET_TIME
	wr(0x0000, 0x08);                      // TACK toggle: byte 1 captured
	wr(0x0000, 0x38);                      // negate TIP: commit (C2, synchronous)
	CHECK((rd(0x0000) & 0x08) == 0);       // response queued: TREQ low at commit
	wr(0x1600, 0x00);                      // ACR: shift in (Cuda->host)
	wr(0x0000, 0x18);                      // assert TIP: byte 0 -> SR
	{
		static const uint8_t expect[7] = { 0x01, 0x00, 0x03, 0, 0, 0, 0 };
		uint8_t tack = 0x10;
		for (int i = 0; i < 7; i++) {
			CHECK(rd(0x1400) == expect[i]);
			if (i < 6) {
				CHECK((rd(0x0000) & 0x08) == 0);   // more bytes: TREQ stays low
				tack ^= 0x10;
				wr(0x0000, (uint8_t)(0x08 | tack));
			}
		}
	}
	CHECK((rd(0x0000) & 0x08) == 0x08);    // TREQ negated after the last byte
	wr(0x0000, 0x38);                      // end transaction
	CHECK(cu.cmd_get_time == 1);
	CHECK(via.cuda_touches == 0);          // never touched the loud stub while bound
	CHECK(VIATakePendingWarning(&via) == 0);
	// orb_wtrace keeps working in bound mode (CV-0 + GET_TIME wrote ORB above).
	CHECK(via.orb_write_count > 0);
	{
		char trace[256];
		CHECK(VIAFormatOrbTrace(&via, trace, sizeof(trace)) > 0);
		CHECK(strstr(trace, "ddrb=30") != 0);
	}
	// Unbound again (fresh reset zeroes the binding): loud-stub behavior returns.
	VIAReset(&via, BASE, fake_clock, 0);
	CHECK(via.cuda == 0);
	wr(0x1400, 0x55); CHECK(rd(0x1400) == 0x55);   // stored sr echo
	CHECK(via.cuda_touches == 2);                  // SR write + SR read touched

	// --- Wave-2 W2-3: summary interrupt output (ifr & ier & 0x7F seam) --------
	{
		static int edges_n = 0;
		static bool edge_lvl[16];
		struct Seam {
			static void fn(void *, bool asserted) {
				if (edges_n < 16) edge_lvl[edges_n] = asserted;
				edges_n++;
			}
		};

		fake_ticks = 0;
		VIAReset(&via, BASE, fake_clock, 0);
		VIABindIRQOutput(&via, Seam::fn, 0);

		// IFR flag with IER disabled: NO output (the summary gate).
		wr(0x1c00, 0x00);                  // IER: nothing enabled (bit7=0 noop form)
		wr(0x1000, 0x10); wr(0x1200, 0x00);   // T2 = 0x0010, start
		fake_ticks += 0x20;
		CHECK((rd(0x1a00) & 0x20) == 0x20);   // T2 flag latched (lazy poll)
		CHECK(via.irq_out == 0 && edges_n == 0);

		// Enable T2 in IER -> assert edge at the IER write itself.
		wr(0x1c00, 0xA0);
		CHECK(via.irq_out == 1);
		CHECK(edges_n == 1 && edge_lvl[0]);
		CHECK(via.irq_raises == 1);

		// W1C of the T2 flag -> deassert edge.
		wr(0x1a00, 0x20);
		CHECK(via.irq_out == 0);
		CHECK(edges_n == 2 && !edge_lvl[1]);
		CHECK(via.irq_lowers == 1);

		// Lazy expiry observed through a read recomputes the output too:
		wr(0x1000, 0x08); wr(0x1200, 0x00);   // T2 = 8, IER.T2 still on
		fake_ticks += 0x10;
		(void)rd(0x1a00);                     // poll latches + raises
		CHECK(via.irq_out == 1 && edges_n == 3 && edge_lvl[2]);
		// T2CL read acks (N6) -> deassert through the read path.
		(void)rd(0x1000);
		CHECK(via.irq_out == 0 && edges_n == 4 && !edge_lvl[3]);

		// Eager scheduler expiry fires the seam OUTSIDE any read/write:
		{
			EventScheduler sched;
			sched.set_clock_source(fake_sched_ns);
			sched.set_queue_changed_hook([]() {});
			VIABindScheduler(&via, &sched, direct_call);
			wr(0x1000, 0x04); wr(0x1200, 0x00);   // T2 = 4
			fake_ticks += 0x10;                   // pass the deadline
			sched.run_due_events();               // eager latch -> assert edge
			CHECK(via.irq_out == 1);
			CHECK(edges_n == 5 && edge_lvl[4]);
			sched.cancel_all_events();            // drain before the lambda's &via dies
			VIABindScheduler(&via, 0, 0);
		}

		// VIAReset clears the binding + level (Reset-then-Bind contract).
		VIAReset(&via, BASE, fake_clock, 0);
		CHECK(via.irq_fn == 0 && via.irq_out == 0);
	}

	// --- S4: VIALatchIFRBits — out-of-band IFR latch (timer-delayed Cuda SR int).
	// Sets IFR bits + recomputes the summary WITHOUT a VIARead/VIAWrite register
	// access, so the int reaches the CPU even though the NewWorld NK never polls
	// IFR.  The IFR&IER summary gate still decides whether the CPU IRQ asserts.
	{
		static int edges_n = 0;
		static bool edge_lvl[8];
		struct Seam {
			static void fn(void *, bool asserted) {
				if (edges_n < 8) edge_lvl[edges_n] = asserted;
				edges_n++;
			}
		};
		VIAReset(&via, BASE, fake_clock, 0);
		VIABindIRQOutput(&via, Seam::fn, 0);

		// IER.SR (bit 2) disabled: latching IFR.SR sets the flag but the summary
		// gate keeps the CPU IRQ LOW (the M14 ordering the lazy path could honor).
		VIALatchIFRBits(&via, 0x04);
		CHECK((via.ifr_latched & 0x04) == 0x04);   // flag set out-of-band
		CHECK(via.irq_out == 0 && edges_n == 0);   // masked: no CPU IRQ

		// Enable IER.SR -> the already-latched flag now asserts the summary edge.
		wr(0x1c00, 0x84);                          // IER: set bit 2 (bit7=1 = set form)
		CHECK(via.irq_out == 1 && edges_n == 1 && edge_lvl[0]);

		// W1C the SR flag through the register path -> deassert.
		wr(0x1a00, 0x04);
		CHECK(via.irq_out == 0 && edges_n == 2 && !edge_lvl[1]);

		// With IER.SR enabled, a fresh out-of-band latch asserts immediately.
		VIALatchIFRBits(&via, 0x04);
		CHECK(via.irq_out == 1 && edges_n == 3 && edge_lvl[2]);

		// bits are masked to 0x7F (the composite bit 7 is never latched directly).
		wr(0x1a00, 0x04);                          // clear SR flag again
		(void)edge_lvl;
		VIALatchIFRBits(&via, 0x80);
		CHECK((via.ifr_latched & 0x80) == 0);      // bit 7 masked out

		VIAReset(&via, BASE, fake_clock, 0);
	}

		/* #284: THE FAITHFUL 60Hz PRODUCER CONTRACT.
	 * Per docs/planning/newsheep/reference-study/QEMU-INTERRUPT-MAP.md the real
	 * PowerMac3,1 60Hz tick is the Cuda's internal mos6522 T1 (free-run) -> Cuda IRQ
	 * -> OpenPIC source 0x19 -> EXT. This pins the contract our model must satisfy so
	 * that WHEN THE GUEST ENABLES IT the tick is real: no host thread writing Ticks
	 * (POKE #19), no synthetic PIC source (0x3f).
	 * Register offsets are reg<<9: T1CH=0x0a00 T1LL=0x0c00 ACR=0x1600 IFR=0x1a00
	 * IER=0x1c00. */
	{
		static int irq_edges;  irq_edges = 0;
		struct H { static void fn(void *o, bool on) { if (on) (*(int *)o)++; } };
		VIAReset(&via, BASE, fake_clock, 0);
		VIABindIRQOutput(&via, H::fn, &irq_edges);

		/* 60Hz reload at the 6522's 783360Hz clock: 783360/60 = 13056 = 0x3300. */
		const uint16_t R60 = 13056;
		CHECK(R60 == 0x3300);

		wr(0x1600, 0x40);              /* ACR bit6: T1 CONTINUOUS (free-run)      */
		wr(0x1c00, 0x80 | 0x40);       /* IER: set-bit | T1  -> guest ASKS for it */
		wr(0x0c00, R60 & 0xff);        /* T1LL = low latch                        */
		CHECK(irq_edges == 0);         /* not started yet                         */
		fake_ticks = 0;
		wr(0x0a00, R60 >> 8);          /* T1CH: writing the high byte STARTS T1   */

		(void)rd(0x1a00);              /* before expiry: nothing                  */
		CHECK(irq_edges == 0);

		fake_ticks = R60 + 1;          /* one 60Hz period later                   */
		CHECK((rd(0x1a00) & 0x40) != 0);   /* IFR.T1 SET  -> the timer fired      */
		CHECK(irq_edges >= 1);             /* and the Cuda IRQ line ASSERTED      */

		/* THE POINT, and why "just make the timer fire" (POKE #14) is the WRONG fix:
		 * with IER.T1 DISABLED the timer STILL runs and STILL sets IFR -- but the IRQ
		 * line does NOT assert. That is faithful 6522 semantics. The guest must ENABLE
		 * the interrupt; we must never force it on its behalf. */
		irq_edges = 0;
		VIAReset(&via, BASE, fake_clock, 0);
		VIABindIRQOutput(&via, H::fn, &irq_edges);
		wr(0x1600, 0x40);              /* free-run T1 ...                          */
		wr(0x1c00, 0x40);              /* IER: bit7 CLEAR => T1 interrupt DISABLED */
		wr(0x0c00, R60 & 0xff);
		fake_ticks = 0;
		wr(0x0a00, R60 >> 8);
		fake_ticks = R60 + 1;
		CHECK((rd(0x1a00) & 0x40) != 0);   /* the TIMER fired (IFR set) ...        */
		CHECK(irq_edges == 0);             /* ... but NO interrupt was raised      */
	}

	/* #1953: the NS_DETLOG VIA_TIME_READ source.  Reported: T1C/T2C bytes and IFR, the reads
	 * whose value is a now_ticks() sample, with the byte the guest got.  Not reported: any
	 * other register (ACR here).  The observer must not change the value returned. */
	{
		static unsigned obs_reg[8];
		static uint8_t obs_val[8];
		static unsigned obs_n = 0;
		VIAReset(&via, BASE, fake_clock, 0);
		fake_ticks = 1000;
		wr(0x0800, 0x40); wr(0x0a00, 0x00);    /* T1 = 0x0040, started at tick 1000 */
		fake_ticks = 1010;
		const uint8_t unobserved = rd(0x0a00);  /* T1CH with no observer installed */
		g_via_time_read_observer = [](unsigned reg, uint8_t value) {
			if (obs_n < 8) { obs_reg[obs_n] = reg; obs_val[obs_n] = value; }
			obs_n++;
		};
		const uint8_t t1ch = rd(0x0a00);
		const uint8_t t1cl = rd(0x0800);
		const uint8_t ifr = rd(0x1a00);
		(void)rd(0x1600);                       /* ACR: not a time register */
		g_via_time_read_observer = NULL;
		(void)rd(0x1a00);                       /* cleared: silent again */
		CHECK(t1ch == unobserved);
		CHECK(obs_n == 3);
		CHECK(obs_reg[0] == 5 && obs_val[0] == t1ch);    /* R_T1CH */
		CHECK(obs_reg[1] == 4 && obs_val[1] == t1cl);    /* R_T1CL: 0x40 - 10 = 0x36 */
		CHECK(t1cl == 0x36);
		CHECK(obs_reg[2] == 13 && obs_val[2] == ifr);    /* R_IFR */
	}

	/* #1998 VIASetExactEagerExpiry: in prod the VIA tick is floor(ns x f / 1e9) of the SAME ns
	 * the scheduler reads.  The legacy relative arm can come due up to a tick before the lazy
	 * predicate (dt > count) holds; the exact arm must never.  Clock here is ns-primary. */
	{
		static uint64_t ns_now = 0;
		struct NsClock {
			static uint64_t ticks(void *) {
				return (uint64_t)((unsigned __int128)ns_now * VIA_CLOCK_HZ / 1000000000u);
			}
			static uint64_t ns() { return ns_now; }
		};
		/* Find a load instant whose relative deadline lands inside the early window. */
		const uint16_t cnt = 0x40;
		const uint64_t rel = (uint64_t)((unsigned __int128)(cnt + 1u) * 1000000000u / VIA_CLOCK_HZ);
		uint64_t early_load = 0;
		for (uint64_t L = 1000000; L < 1000000 + 2000; L++) {
			ns_now = L;
			const uint64_t load_t = NsClock::ticks(0);
			ns_now = L + rel;
			if (NsClock::ticks(0) - load_t <= cnt) { early_load = L; break; }
		}
		CHECK(early_load != 0);   /* the window exists, so the legacy check below is meaningful */

		for (int exact = 0; exact <= 1; exact++) {
			EventScheduler es2;
			es2.set_clock_source(NsClock::ns);
			es2.set_queue_changed_hook([]() {});
			VIASetExactEagerExpiry(exact != 0);
			ns_now = early_load;
			VIAReset(&via, BASE, NsClock::ticks, 0);
			VIABindScheduler(&via, &es2, direct_call);
			wr(0x1000, (uint8_t)cnt); wr(0x1200, 0x00);   /* T2 = cnt, loaded at early_load */
			ns_now = early_load + rel;                     /* legacy deadline, lazy says not yet */
			CHECK(NsClock::ticks(0) - via.t2_load_time <= cnt);
			es2.run_due_events();
			if (!exact)
				CHECK(via.t2_state == VIA_TIMER_FIRED);    /* the host-timing-dependent early latch */
			else
				CHECK(via.t2_state == VIA_TIMER_RUNNING);  /* exact: waits for the lazy predicate */
			es2.cancel_all_events();
		}

		/* Sweep: at every probed instant, eager FIRED must imply the lazy predicate (exact). */
		VIASetExactEagerExpiry(true);
		unsigned mismatches = 0, fired_seen = 0;
		for (uint64_t L = 5000000; L < 5000000 + 1300 * 7; L += 7) {
			for (uint16_t c = 0; c < 6; c++) {
				EventScheduler es3;
				es3.set_clock_source(NsClock::ns);
				es3.set_queue_changed_hook([]() {});
				ns_now = L;
				VIAReset(&via, BASE, NsClock::ticks, 0);
				VIABindScheduler(&via, &es3, direct_call);
				wr(0x1000, (uint8_t)c); wr(0x1200, 0x00);
				for (uint64_t step = 0; step < 12000; step += 166) {   /* ~one work unit */
					ns_now = L + step;
					es3.run_due_events();
					const bool lazy = NsClock::ticks(0) - via.t2_load_time > c;
					const bool eager = via.t2_state == VIA_TIMER_FIRED;
					if (eager && !lazy) mismatches++;
					if (eager) fired_seen++;
				}
				es3.cancel_all_events();
			}
		}
		CHECK(mismatches == 0);
		CHECK(fired_seen > 0);    /* the eager path really fired: not a vacuous zero */
		VIASetExactEagerExpiry(false);
	}

	/* #1938 VIASetPostExpiryCount (NS_VIA_TIMER_POSTEXPIRY): a one-shot timer keeps counting
	 * down through 0xFFFF after time-out (MAME 6522via.cpp get_counter1_value / T2C reads).
	 * Lazy config (no scheduler) so every transition is driven by the fake clock alone. */
	{
		/* Read T1 as the Trampoline's 0x20fea0 does: T1CH, T1CL, T1CH (retry until the two
		 * high bytes agree), composed hi:lo.  T1CL also acks IFR.T1, so IFR is sampled
		 * BEFORE the probe by the callers that care about it. */
		auto t1_read = []() -> uint16_t {
			for (;;) {
				const uint8_t h1 = rd(0x0a00), l = rd(0x0800), h2 = rd(0x0a00);
				if (h1 == h2) return (uint16_t)((h1 << 8) | l);
			}
		};
		auto t2_read = []() -> uint16_t {
			const uint8_t h = rd(0x1200), l = rd(0x1000);   /* T2CL read acks IFR.T2 */
			return (uint16_t)((h << 8) | l);
		};

		/* (a) Gate OFF: the old model, read 0 for ever after expiry; IFR once. */
		VIASetPostExpiryCount(false);
		fake_ticks = 1000;
		VIAReset(&via, BASE, fake_clock, 0);
		wr(0x1600, 0x00);                          /* ACR: one-shot T1, timed T2 */
		wr(0x0c00, 0x40); wr(0x0a00, 0x00);        /* T1LL=0x40, T1CH=0x00: T1 = 0x0040 */
		wr(0x1000, 0x40); wr(0x1200, 0x00);        /* T2 = 0x0040 */
		uint16_t off_t1[4], off_t2[4]; uint8_t off_ifr[4];
		const uint64_t probe_dt[4] = { 0x41, 0x42, 0x141, 0x10041 };
		const uint64_t base_off = fake_ticks;
		for (int i = 0; i < 4; i++) {
			fake_ticks = base_off + probe_dt[i];
			off_ifr[i] = rd(0x1a00) & 0x60;
			off_t1[i] = t1_read();
			off_t2[i] = t2_read();
		}
		for (int i = 0; i < 4; i++) {
			CHECK(off_t1[i] == 0 && off_t2[i] == 0);    /* stuck at 0: the #1938 fence */
		}
		CHECK(off_ifr[0] == 0x60);                      /* both fired at N+1 */
		CHECK(off_ifr[1] == 0 && off_ifr[2] == 0 && off_ifr[3] == 0);   /* acked, never re-fire */

		/* (b) Gate ON, same script: count continues past expiry; IFR identical. */
		VIASetPostExpiryCount(true);
		fake_ticks = 1000;
		VIAReset(&via, BASE, fake_clock, 0);
		wr(0x1600, 0x00);
		wr(0x0c00, 0x40); wr(0x0a00, 0x00);
		wr(0x1000, 0x40); wr(0x1200, 0x00);
		uint16_t on_t1[4], on_t2[4]; uint8_t on_ifr[4];
		const uint64_t base_on = fake_ticks;
		/* Before expiry nothing changes: dt == N reads 0 and has not fired (N7). */
		fake_ticks = base_on + 0x40;
		CHECK((rd(0x1a00) & 0x60) == 0);
		CHECK(rd(0x0a00) == 0x00 && via.t1_state == VIA_TIMER_RUNNING);
		for (int i = 0; i < 4; i++) {
			fake_ticks = base_on + probe_dt[i];
			on_ifr[i] = rd(0x1a00) & 0x60;
			on_t1[i] = t1_read();
			on_t2[i] = t2_read();
		}
		CHECK(on_t1[0] == 0xFFFF && on_t2[0] == 0xFFFF);   /* first tick past 0 wraps (N+1) */
		CHECK(on_t1[1] == 0xFFFE && on_t2[1] == 0xFFFE);   /* ... and keeps decrementing */
		CHECK(on_t1[2] == 0xFEFF && on_t2[2] == 0xFEFF);   /* 0x100 ticks further down */
		CHECK(on_t1[3] == 0xFFFF && on_t2[3] == 0xFFFF);   /* period 2^16: wrapped again */
		for (int i = 0; i < 4; i++)
			CHECK(on_ifr[i] == off_ifr[i]);                 /* IFR: once, same as gate off */
		CHECK(via.t1_state == VIA_TIMER_FIRED && via.t2_state == VIA_TIMER_FIRED);
		CHECK((via.ifr_latched & 0x60) == 0);               /* no re-fire on either wrap */

		/* (c) Consecutive post-expiry reads differ whenever time advances (the 0x20fea0
		 * loop's exit test compares successive readings; a frozen 0 always matches). */
		uint16_t prev = t1_read(), changes = 0;
		for (int i = 0; i < 16; i++) {
			fake_ticks += 3;
			const uint16_t cur = t1_read();
			if (cur != prev) changes++;
			CHECK((uint16_t)(prev - cur) == 3);             /* decrementing, 1 per tick */
			prev = cur;
		}
		CHECK(changes == 16);
		/* ... and equal when it does not (read has no side effect on the count). */
		CHECK(t1_read() == t1_read());

		/* (d) The calibration shape: latch 0xFFFF, overshoot T1 by 0x2000 ticks.  Gate on
		 * gives v = -T1 = 0x2001 (non-zero, moving); gate off gives v = 0 == initial r7. */
		fake_ticks = 50000;
		VIAReset(&via, BASE, fake_clock, 0);
		wr(0x0c00, 0xFF); wr(0x0a00, 0xFF);                 /* as MacOS.elf 0x20febc/0x20fec4 */
		fake_ticks += 0xFFFFu + 1u + 0x2000u;
		CHECK((uint16_t)(-(int)t1_read()) == 0x2001);
		VIASetPostExpiryCount(false);
		CHECK((uint16_t)(-(int)t1_read()) == 0);
		VIASetPostExpiryCount(true);

		/* (e) Re-arm after expiry: T1CH write reloads, count runs from the new value. */
		wr(0x0c00, 0x10); wr(0x0a00, 0x00);
		CHECK(via.t1_state == VIA_TIMER_RUNNING);
		fake_ticks += 4;
		CHECK(t1_read() == 0x000C);

		/* (f) Free-run T1 (ACR6) and pulse-count T2 (ACR5): unchanged, still 0 after expiry. */
		fake_ticks = 90000;
		VIAReset(&via, BASE, fake_clock, 0);
		wr(0x1600, 0x60);                                   /* ACR: T1 free-run, T2 count PB6 */
		wr(0x0c00, 0x20); wr(0x0a00, 0x00);
		wr(0x1000, 0x20); wr(0x1200, 0x00);
		fake_ticks += 0x30;
		CHECK((rd(0x1a00) & 0x60) == 0x60);
		CHECK(t1_read() == 0 && t2_read() == 0);
		fake_ticks += 0x100;
		CHECK(t1_read() == 0 && t2_read() == 0);

		/* (g) Never-armed timers read 0 in both modes. */
		VIAReset(&via, BASE, fake_clock, 0);
		fake_ticks += 0x1234;
		CHECK(t1_read() == 0 && t2_read() == 0);

		/* (h) Early eager fire (relative arm, dt <= N with state FIRED): plain down-count,
		 * never a jump up to 0xFFFF before the counter has reached 0. */
		VIAReset(&via, BASE, fake_clock, 0);
		wr(0x1000, 0x40); wr(0x1200, 0x00);
		fake_ticks += 0x3F;
		via.t2_state = VIA_TIMER_FIRED;                     /* as via_expiry_locked would */
		CHECK(t2_read() == 0x0001);
		fake_ticks += 1;
		CHECK(t2_read() == 0x0000);
		fake_ticks += 1;
		CHECK(t2_read() == 0xFFFF);

		VIASetPostExpiryCount(false);
	}

	printf("RESULT: ALL PASS (%d checks)\n", n_pass);
	return 0;
}
