#!/usr/bin/env python3
# qemu-rsp-ppc.py -- minimal GDB Remote Serial Protocol client for QEMU's PPC gdbstub.
#
# WHY: Apple Silicon has NO off-the-shelf PowerPC gdb (Homebrew ships no
# gdb-multiarch / powerpc-*-gdb; the `gdb` formula is host-only), so lldb/gdb cannot
# read PPC register state through QEMU's gdbstub. But the gdbstub speaks the GDB RSP,
# and that protocol is simple: this ~50-line client connects, sets breakpoints, reads
# registers/memory, and single-steps -- with our OWN PowerPC register decode. That IS
# a PowerPC debugger against QEMU's PPC stub. Born in the S40 "wallbreaker" recon
# (2026-07-06, docs/planning/newsheep/oracle-corpus/S40-wallbreaker.log): it read the
# CFM connect worker's live registers + walked the PowerOpen stack + forward-stepped to
# read the live 68k PC (r24) at the DR emulator's store handlers -- crossing the
# MixedMode boundary the memwatch back-chain cannot. Reusable MixedMode/CFM RE tooling.
#
# LAUNCH QEMU with a halted gdbstub (direct, for lifecycle control -- NOT qemu-rig.sh):
#   qemu-system-ppc -M mac99 -m 512 \
#     -drive file=/tmp/qemu-rig-cd_test_901.iso,format=raw,media=cdrom -boot d \
#     -display none -monitor none -serial none -s -S
#   (-s = gdbstub on :1234, -S = CPU halted at reset. On client disconnect QEMU
#    RESUMES -- relaunch per session; do the whole capture in one connection.)
#
# RSP PACKETS used below: g (all regs) / p<hex> (one reg) / m<addr>,<len> (read mem) /
#   Z1,<addr>,4 & z1,... (hw breakpoint set/clear) / c (continue) / s (single step).
# PPC 'g' packet layout (confirmed vs target.xml power-core.xml): 32 GPRs first, each
#   4 bytes big-endian (r0..r31 = g[0:128]); then p64=pc p65=msr p66=cr p67=lr
#   p68=ctr p69=xer. For SheepShaver Rule 0: SS_addr = QEMU_virt - 0xafc00000 for ROM
#   PCs (0xffcXXXXX <-> 0x50XXXXXX). r24 at DR store handlers (pc=0x6806xxxx) = live
#   68k PC (prefetch+2; disasm r24-2).
# #1170 correction (2026-09-06): the -0xafc00000 rule above is for the RAW, un-shadowed
#   firmware ROM mapping (top-of-space, 0xFFF00000-range) -- it does NOT apply to
#   RAM-shadowed NanoKernel code (e.g. the DSI system handler and the 57 admitted NK
#   copy-family sites), which QEMU runs from a plain guest-physical address instead.
#   For THAT code, use: QEMU_guest_phys = SS_addr - 0x4F400000 (equivalently
#   decoded_ROM_offset = SS_addr - 0x50000000; QEMU_guest_phys = decoded_ROM_offset +
#   0x00c00000). Verified empirically: a breakpoint at SS 0x503132c0 fires correctly
#   at QEMU guest-phys 0x00f132c0, not at 0xfff132c0 (the old formula never fired
#   there in 300s of continuous execution). Full detail:
#   docs/planning/newsheep/2026-09-06-1170-fault-chain-design.md's Task-1.0-replacement
#   section and docs/newworld-boot/evidence/1170-qemu-dsisr-census/manifest.json.
# #1983 correction (2026-09-24): the choice is set by MSR[IR], not by "shadowed or
#   not". The two formulas are two effective-address aliases of one image: logical
#   ROMBase 0xffc00000 maps to physical 0x00c00000. The DSI handler runs with IR=0,
#   so it appears at the physical alias (0x00f132c0). Code that runs with IR=1 appears
#   at 0xffcXXXXX, and the NK copy sites run translated on our side (MSR 0200d032,
#   #1970). The "57 sites" clause above was never measured and made the census key
#   them physical-only; qemu-nk-dsi-census-plugin.c now matches both aliases.
#
# EXAMPLE (halt at the CFM connect worker, read the by-name request registers):
#   from qemu_rsp_ppc import RSP, hexbytes, be32   # or exec/import this file
#   r = RSP(); r.cmd("Z1,ffce2544,4"); r.s.settimeout(180); r.cmd("c")
#   g = hexbytes(r.cmd("g")); gprs = [be32(g, i*4) for i in range(32)]
#   print("r3=%08x r5=%08x r30=%08x" % (gprs[3], gprs[5], gprs[30]))
#   lr = int(r.cmd("p43", 16) if False else r.cmd("p%x" % 67), 16)
#
# Standalone: `python3 qemu-rsp-ppc.py [PC_hex]` halts at PC (default worker) and
# dumps GPRs + pc/lr/ctr. Import the module for scripted stack-walks / forward-steps.

import socket, sys


class RSP:
    def __init__(self, host='127.0.0.1', port=1234):
        self.s = socket.create_connection((host, port), timeout=30)
        self.s.settimeout(30)

    def _cksum(self, data):
        return sum(data.encode()) & 0xff

    def send(self, cmd):
        pkt = '$%s#%02x' % (cmd, self._cksum(cmd))
        self.s.sendall(pkt.encode())
        while True:                       # read ack
            c = self.s.recv(1)
            if c == b'+':
                break
            if c == b'-':
                self.s.sendall(pkt.encode())
            if c == b'':
                raise EOFError('closed')

    def recv(self):
        buf = b''                         # read until a full $...# packet
        while True:
            c = self.s.recv(4096)
            if c == b'':
                raise EOFError('closed')
            buf += c
            if b'#' in buf and len(buf) >= buf.index(b'#') + 3:
                break
        self.s.sendall(b'+')              # ack
        start = buf.index(b'$')
        end = buf.index(b'#', start)
        return buf[start + 1:end].decode(errors='replace')

    def cmd(self, c):
        self.send(c)
        return self.recv()

    def cmd_noreply(self, c):
        self.send(c)


def hexbytes(s):
    return bytes.fromhex(s)


def be32(b, off):
    return int.from_bytes(b[off:off + 4], 'big')


if __name__ == '__main__':
    pc = sys.argv[1] if len(sys.argv) > 1 else 'ffce2544'
    r = RSP()
    r.cmd("qSupported:multiprocess+")
    print("bp %s ->" % pc, r.cmd("Z1,%s,4" % pc))
    r.s.settimeout(180)
    print("STOP:", r.cmd("c")[:60])
    g = hexbytes(r.cmd("g"))
    gprs = [be32(g, i * 4) for i in range(32)]
    for i in range(0, 32, 4):
        print("r%-2d=%08x r%-2d=%08x r%-2d=%08x r%-2d=%08x" %
              (i, gprs[i], i + 1, gprs[i + 1], i + 2, gprs[i + 2], i + 3, gprs[i + 3]))
    for name, num in [("pc", 64), ("lr", 67), ("ctr", 68)]:
        print("%s = %s" % (name, r.cmd("p%x" % num)))
