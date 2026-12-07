/*
 *  ns_ata_hb.h -- the ATA heartbeat suffix: did the disk get commands, and were its
 *  interrupts taken?  (#2604)
 *
 *  WHY THIS EXISTS.  A 2026-10-22 golden boot from an installed ATA disk image sat in the ROM
 *  boot-volume search retry loop (0x50003690) until the harness killed it.  The only ATA
 *  record is the exit-time [ATA] summary, which a killed run never prints, so the retained log
 *  could not say whether the ROM's ATA driver never issued I/O or issued I/O whose interrupt
 *  was never taken.  This suffix rides the CPU-thread [HB] line and answers that while the run
 *  is live.
 *
 *  FIELDS (cumulative since process start; all plain reads of capture-only counters):
 *    id   IDENTIFY DEVICE commands the ATA model accepted (identify_cmds)
 *    rd   READ commands accepted (read_cmds), and sectors delivered (sec)
 *    pkt  ATAPI PACKET commands accepted through the same taskfile (packet_cmds)
 *    irq  INTRQ assert edges the device drove (irq_raises), plus the live pending/asserted
 *         bits: pending without asserted means nIEN is masking the line
 *    clr  Status reads that cleared an asserted INTRQ before the OpenPIC IACKed it
 *         ([ATA-ERR] irq-cleared-before-iack, #2604/#2524; process-wide).  Nonzero in a
 *         parked boot means a completion interrupt was swallowed by the clear; 0 with no
 *         registered PIC is UNMEASURED (the 0d= field is then absent too)
 *    nien devctrl bit 1 as last written: 1 means the device holds INTRQ masked
 *         ([ATA-ERR] irq-lowered-by-nien records a mask that dropped a live INTRQ)
 *    0d   OpenPIC source 0x0d (IDE0): raises / IACKs / EOIs.  ATA INTRQ is wired to it
 *         (nw_ata_irq_edge), but other drivers of 0x0d (the standalone ATAPI model) also
 *         count, so `irq` and `0d r` need not be equal.
 *  READING IT.  id/rd flat at 0 while the guest runs: no I/O was issued.  irq rising while
 *  0d i stays flat: interrupts were raised but never acknowledged by the guest.
 *
 *  WHAT IT DOES NOT SAY.  Whether a command succeeded (aborts and backend errors live in the
 *  exit summary and [ATA-ERR]), or which driver issued it.  Counters are unlocked loads from
 *  another thread's writes, so a sample can be one event stale; nothing here writes device
 *  or guest state.
 *
 *  Header-only, no emulator dependencies (test: SheepShaver/src/machine/test_ns_ata_hb.cpp).
 */

#ifndef NS_ATA_HB_H
#define NS_ATA_HB_H

#include <stdint.h>
#include <stdio.h>
#include <stddef.h>

namespace ns_ata_hb {

struct Counts {
    uint64_t identify, reads, sectors, packets, irq_raises;
    bool     irq_pending, irq_asserted;
    uint64_t irq_cleared_before_iack;
    bool     nien;                     /* devctrl bit 1 (nIEN) as last written */
    bool     have_pic;                 /* false: no registered PIC, the 0d= field is omitted */
    uint64_t pic_raises, pic_iacks, pic_eois;
};

/* Appends " ata=id:N rd:N/Nsec pkt:N irq:N(pA) clr:N nien:0|1 0d=r:N/i:N/e:N" to buf (after any existing
 * text; NUL-terminated; never overruns).  Returns the number of characters appended. */
inline size_t format(const Counts &c, char *buf, size_t buflen)
{
    size_t n = 0;
    while (n < buflen && buf[n]) n++;
    if (n + 1 >= buflen)
        return 0;
    int w = snprintf(buf + n, buflen - n, " ata=id:%llu rd:%llu/%llusec pkt:%llu irq:%llu(p%ua%u) clr:%llu nien:%u",
                     (unsigned long long)c.identify, (unsigned long long)c.reads,
                     (unsigned long long)c.sectors, (unsigned long long)c.packets,
                     (unsigned long long)c.irq_raises,
                     (unsigned)c.irq_pending, (unsigned)c.irq_asserted,
                     (unsigned long long)c.irq_cleared_before_iack, (unsigned)c.nien);
    if (w < 0)
        return 0;
    size_t added = (size_t)w < buflen - n ? (size_t)w : buflen - n - 1;
    if (c.have_pic && n + added + 1 < buflen) {
        int w2 = snprintf(buf + n + added, buflen - n - added, " 0d=r:%llu/i:%llu/e:%llu",
                          (unsigned long long)c.pic_raises, (unsigned long long)c.pic_iacks,
                          (unsigned long long)c.pic_eois);
        if (w2 > 0)
            added += (size_t)w2 < buflen - n - added ? (size_t)w2 : buflen - n - added - 1;
    }
    return added;
}

/* #2604 follow-up: the PIC and IPL-cell state a hang leaves behind.
 *
 * WHY.  A SIGTERM'd run prints no exit [PIC]/[ATA] summary (measured 2026-10-22, i2604-repro
 * A1), so the heartbeat is the only record of a parked boot.  The counters above say whether an
 * ATA interrupt was raised, IACKed and EOIed; they cannot say WHY a later one never came.  Two
 * readings decide that:
 *   - picst: the OpenPIC CTPR, the raised (pending) and in-service source bitmaps, and whether
 *     source 0x0d's IVPR mask bit is set.  An IACK with no EOI leaves its bit in svc and blocks
 *     every source of equal or lower priority (out stays 0); a mask or CTPR gate leaves the
 *     source in rsd (or with its input high) but never IACKed.
 *   - ipl: the 68k interrupt-level halfword at the live NanoKernel EDP+0x70 and at the forge
 *     EDP+0x70 the arena-relocated 68k emulator reads (NS_M18_IPL_MIRROR bridges the two).  A
 *     post the emulator never saw shows as live != forge; a retirement the NK never saw shows
 *     the reverse.
 * WHAT IT DOES NOT SAY.  Unlocked loads from other threads' state, so a sample can be one event
 * stale; one sample cannot prove a state is permanent, two identical heartbeats in a parked loop
 * can.  Nothing here writes device or guest state. */
struct PicState {
    bool     have_pic;
    uint32_t ctpr;
    uint64_t raised_bits, servicing_bits;
    bool     src0d_masked;
    bool     have_ipl;                 /* false until the NanoKernel publishes its live KDP */
    uint16_t ipl_live, ipl_forge;
};

/* Appends " picst=ctpr:C rsd:R svc:S 0d:M|E" and/or " ipl=LLLL/FFFF" (bitmaps in hex; M = the
 * IVPR mask bit is set, E = clear).  Same bounded-append contract as format(). */
inline size_t format_pic(const PicState &s, char *buf, size_t buflen)
{
    size_t n = 0;
    while (n < buflen && buf[n]) n++;
    if (n + 1 >= buflen)
        return 0;
    size_t added = 0;
    if (s.have_pic) {
        int w = snprintf(buf + n, buflen - n, " picst=ctpr:%u rsd:%llx svc:%llx 0d:%c",
                         (unsigned)s.ctpr, (unsigned long long)s.raised_bits,
                         (unsigned long long)s.servicing_bits, s.src0d_masked ? 'M' : 'E');
        if (w < 0)
            return 0;
        added = (size_t)w < buflen - n ? (size_t)w : buflen - n - 1;
    }
    if (s.have_ipl && n + added + 1 < buflen) {
        int w2 = snprintf(buf + n + added, buflen - n - added, " ipl=%04x/%04x",
                          (unsigned)s.ipl_live, (unsigned)s.ipl_forge);
        if (w2 > 0)
            added += (size_t)w2 < buflen - n - added ? (size_t)w2 : buflen - n - added - 1;
    }
    return added;
}

} /* namespace ns_ata_hb */

#endif /* NS_ATA_HB_H */
