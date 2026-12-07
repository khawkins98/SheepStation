# Packed DeviceTree ("PMR&" / BootGlobs flattened device-tree) format

> **What this is:** the on-disk/in-memory layout of the **packed Open Firmware device tree** that a real
> NewWorld boot hands to Mac OS via `Hnfo+0x04` (DeviceTreeBase). The System's OF→NameRegistry importer walks
> this blob and authors the `Devices:device-tree:*` registry nodes. Decoded by live QEMU mac99 observation
> (2026-06-27). This spec is the 1:1 reference for the eventual **blob producer** (serialize
> `SheepShaver/src/machine/openfirmware_ci.cpp` → this format) tracked under issue **[#112](https://github.com/khawkins98/NewSheep/issues/112)**.
>
> **Why it matters:** on HEAVY `[Hnfo+0x04]` is **NIL** (the Trampoline/BootX OF-flatten never runs), so there
> is no tree for the importer to walk. See `docs/archive/2026-07/SCOUT-producer-chain-2026-06-27.md`
> ★ STRATEGIC PIVOT for the full context (the importer phase is absent on HEAVY; this format is one sub-stage
> of making it run faithfully).

## Locating the blob (MEASURED, real QEMU boot)

| Cell | Value (QEMU) | Meaning |
|---|---|---|
| `[KDP+0xfd0]` (`0x68ffefd0` on HEAVY; `0x5fffef00`-region on QEMU) | Hnfo base | NKHWInfo record base |
| `Hnfo+0x04` | **DeviceTreeBase** = `0x6400000c` | points just past the 12-byte magic |
| `Hnfo+0x08` | **DeviceTreeEnd** = `0x6404e32c` | blob length ≈ `0x4e320` ≈ **320 KB** |
| `0x64000000` | ASCII `"PMR&BGsTree\0"` (12 bytes) | blob magic; DeviceTreeBase = base+0x0c |

The magic `"PMR&"` (`50 4D 52 26`) marks this as the **NameRegistry packed variant** — distinct from the vanilla
xnu flattened device tree (xnu's `device_tree.c` uses `kPropNameLength=32` records with **no** length prefix).

## Per-property record (MEASURED — proven byte-exact)

```
property record (4-byte aligned):
  u32   recordLength    // total bytes of THIS record incl. this field, padded to a 4-byte boundary
  char  name[32]        // null-padded property name
  u32   valueLength     // number of bytes of value (unpadded)
  byte  value[]         // valueLength bytes, then pad so recordLength stays 4-aligned
```

Worked examples (exact, from the live blob):

| Property | recordLength | name[32] | valueLength | value | check |
|---|---|---|---|---|---|
| `model` | `0x34` (52) | `"model"` | `0x0c` (12) | `"PowerMac3,1\0"` | 4+32+4+12 = **52** |
| `compatible` | `0x58` (88) | `"compatible"` | `0x2d` (45) | `"PowerMac3,1\0MacRISC2\0MacRISC\0Power Macintosh\0"` | 4+32+4+45 = 85 → pad → **88** |

The root `device-tree` node carries at least: `name`="device-tree", `#address-cells`=`1`, `#size-cells`=`1`,
`clock-frequency`=`0x05f5e100` (100 MHz), `model`="PowerMac3,1", `compatible`=<the list above>. Values are
big-endian; string values are null-terminated and the terminator is counted in `valueLength`.

> **`compatible` token order corrected 2026-07-11 ([#213](https://github.com/khawkins98/NewSheep/issues/213)):** this table's example was originally decoded from
> a QEMU/OpenBIOS mac99 capture (`MacRISC` before `MacRISC2`) — QEMU's OpenBIOS is a known-OF-infidel source
> for Apple-specific string bindings (see the `[OPENBIOS?]` caveat in `docs/newworld-boot/OF-CI-FIDELITY.md`).
> A genuine PowerMac3,1 (Magnicomp SysInfo report, `oracle-corpus/of-devicetree-powermac31-sysinfo.json`)
> reports `MacRISC2` before `MacRISC`; the table now shows the real-hardware order. The FRAMING (record
> length / name[32] / valueLength) is unaffected — only the illustrative VALUE content changed.

## Node structure (✅ RESOLVED — PROVEN by disasm of the in-ROM 68k accessors, 2026-06-27)

The node header is **12 bytes: three `u32` SELF-RELATIVE offsets** (each offset is added to the node's own base
address; `0` = none). Self-relative links make the whole blob position-independent.

```
node+0x00  u32 peerOffset    // next sibling = node + [node+0x00]   (0 => no more siblings)
node+0x04  u32 childOffset   // first child  = node + [node+0x04]   (0 => no children)
node+0x08  u32 propOffset    // first prop   = node + [node+0x08]   (0 => no properties)
```

Proof (decompressed 9.0.1 ROM, ROMBase `0x50000000`): GetPeer `0x50044660` (`peer = node + [node+0]`),
GetChild `0x50044690` (`child = node + [node+4]`), GetProp `0x500444f0` (`firstProp = node + [node+8]`).
The property record chains via its own `recordLength` (`next = rec + [rec+0]`; `0` ends the list — emit a
`u32 0` terminator after the last record). **The node NAME is not in the header** — it is the `"name"`
property (OF convention; name-string constant `0x500449bc`).

**Front-region index table — REFUTED.** `DeviceTreeBase = blobBase + 0x0C` points **directly at the root node**
(immediately past the 12-byte `"PMR&BGsTree\0"` magic). There is no separate offset/index table; the QEMU-observed
`{0x0000000c, dataOffset}` words were node headers whose self-relative links reach into the data heap.

**Two Hnfo cells to author (both, the gate):** `[Hnfo+0x04] = blobBase + 0x0C` (DeviceTreeBase) and
`[Hnfo+0x08] = blobBase + blobLen` (DeviceTreeEnd). Hnfo base = `[0x68ffefd0]` = `0x68ff4f00` on HEAVY
(measured NIL `[Hnfo+0x04]=0` / forged-scratch `[Hnfo+0x08]=0x68ff5000`). The in-ROM 68k accessor family the
producer feeds: GetProp `0x500444f0`, GetPropLen `0x50044578`, NextProp `0x500445d0`, GetChild `0x50044690`,
GetPeer `0x50044660`, root-getprop/DeviceTreeBase-reader `0x500444b0`/`0x500444d6`. Full RE:
agent-memory `d2_packed_dt_node_header_resolved.md`.

**MUST-HAVE nodes** for the loader `0x50001980` to advance past `0x34101000` (vs fidelity): root `device-tree`
(`name`/`#address-cells`/`#size-cells`/`model`/`compatible`), `memory` (`device_type`=memory,`reg`), `mac-io`
(`device_type`=mac-io,`compatible`=keylargo,`reg`), and the storage `ata-3`/`disk` (`device_type`=ata/block).
The rest of `openfirmware_ci.cpp` (cpus, chosen, pci, escc, via-cuda, nvram, display, ethernet, mmu, l2-cache)
is fidelity — emit but not the advance-gate.

## Provenance

Live QEMU mac99 monitor block-reads (`qemu-mon.py`, ~35 s free-run boot), 2026-06-27. Full capture +
the index-table observation: agent-memory `s40_packed_dt_format_measured.md`. Investigation trail: PR [#113](https://github.com/khawkins98/NewSheep/issues/113),
issue [#112](https://github.com/khawkins98/NewSheep/issues/112), `docs/archive/2026-07/SCOUT-producer-chain-2026-06-27.md`. QEMU is a **behavioural oracle only** (9.2.1, version-skewed
from our 9.0.1) — the record/field layout is portable, but never cite QEMU MMIO addresses for our machine.
