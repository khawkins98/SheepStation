# `qemu-rsp-ppc.py` — a PowerPC debugger against QEMU's gdbstub

A minimal GDB Remote Serial Protocol client for QEMU's PPC gdbstub, with PowerPC register decoding.
Apple Silicon has no usable off-the-shelf PPC gdb, but QEMU's RSP supports this ~50-line client for
breakpoints, registers, memory, and single-stepping.

## Why it exists

It was built for [#101](https://github.com/khawkins98/NewSheep/issues/101)'s CFM connect-worker caller chain (`0x500e2544`), which crosses the 68k↔PPC
MixedMode switch and turns return addresses into synthetic `0xfe..` / `0xffXXXXXX` thunks. Instead
of LR back-chaining, it reads live registers, walks the PowerOpen stack, and steps into DR store
handlers for live 68k PC (`r24`). `qemu-mmtrack-plugin.c` is the sibling shadow-call-stack tool.

## Launch QEMU with a halted gdbstub

Launch QEMU directly, not through `qemu-rig.sh`, to control its lifecycle:

```bash
qemu-system-ppc -M mac99 -m 512 \
  -drive file=/tmp/qemu-rig-cd_test_901.iso,format=raw,media=cdrom -boot d \
  -display none -monitor none -serial none -s -S
# -s = gdbstub on :1234, -S = CPU halted at reset.
```

**QEMU resumes on client disconnect.** Relaunch for each session and capture in one connection.

## Usage

Standalone mode dumps GPRs and pc/lr/ctr at a halt PC (the connect worker by default):

```bash
python3 SheepShaver/tools/qemu_oracle/qemu-rsp-ppc.py [PC_hex]
```

Import it for scripted stack walks and forward steps:

```python
from qemu_rsp_ppc import RSP, hexbytes, be32
r = RSP(); r.cmd("Z1,ffce2544,4"); r.s.settimeout(180); r.cmd("c")
g = hexbytes(r.cmd("g")); gprs = [be32(g, i*4) for i in range(32)]
print("r3=%08x r5=%08x r30=%08x" % (gprs[3], gprs[5], gprs[30]))
lr = int(r.cmd("p%x" % 67), 16)
```

## RSP packets + `g`-layout

Packets: `g` (all regs), `p<hex>` (one), `m<addr>,<len>` (memory), `Z1,<addr>,4` / `z1,...`
(hardware breakpoint), `c` (continue), and `s` (step).

PPC `g` layout (confirmed against `target.xml` / `power-core.xml`): 32 big-endian four-byte GPRs
first (`r0..r31 = g[0:128]`), then `p64=pc p65=msr p66=cr p67=lr p68=ctr p69=xer`.

## Rule 0 (SheepShaver <-> QEMU rebase)

For ROM PCs, `SS_addr = QEMU_virt - 0xafc00000` (`0xffcXXXXX ↔ 0x50XXXXXX`): the worker is
SS `0x500e2544` / QEMU `0xffce2544`. At DR store handlers (`pc=0x6806xxxx`), `r24` is the live
68k PC plus prefetch (`disasm r24-2`).

> A blob-exit `r24` can be data, not code: validate by disassembling before citing it as a PC. See
> `README-mmtrack.md` for the matching caveat.
