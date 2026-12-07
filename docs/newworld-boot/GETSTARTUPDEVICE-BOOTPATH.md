# GetStartupDevice & the `/chosen/bootpath` format (`ata-disk@0:6`)

**Scope:** how the NewWorld ROM selects the boot Drive-Queue entry (DQE) from
`/chosen/bootpath`, and *why* the path we publish must be exactly
`/pci/mac-io/ata-3/ata-disk@0:6`. Reverse-engineered 2026-07-22 ([#314](https://github.com/khawkins98/NewSheep/issues/314), milestone-5)
from `StartLib.pef` (`…/Mac OS ROM 9.0.1.rom.src/Parcels.src/StartLib.pef`) and the
decompressed 9.0.1 ROM. This is the mechanism that gated milestone-5's mount all
session; getting the bootpath right is what makes the ROM **accept** our disk.

The producer is `SheepShaver/src/machine/openfirmware_ci.cpp`, the `/chosen` `bootpath`
property. The compile-time default (`BOOTPATH_DISK`) is the canonical OF path
`…/disk@1` (used by the OF-CI `finddevice` / byte-stream disk-serve and asserted by the
disk-boot topology test); the HEAVY ATA-mount form `…/ata-disk@0:6` is supplied at
runtime via **`NS_M18_OFCI_BOOTPATH`** (set in the `heavy-ata-aim-addbus` profile), so
both consumers and the tests stay green. See the long comment there for the short version.

---

## The boot flow this sits in

The ROM's boot-device loop (`0x5000362c`, the 68k "wait for a bootable drive" loop)
walks the Drive Queue via the generic scanner `0x50003966`, whose per-DQE predicate
`0x50003a8e`:

```
0x50003a98  jsr  0x500041b0        ; GetStartupDevice(&startupDrive)  [68k wrapper]
0x50003aa2  bne  <reject>          ; nonzero (e.g. -56 nsvErr) -> reject
0x50003aa8  cmpw [a2+6], startDrv  ; else: DQE's dQDrive == the returned startup drive?
0x50003aac  beq  <accept 0x50003ada>
            bra  <reject 0x50003ad6>
```

`0x500041b0` is a thin 68k→PPC MixedMode shim: it `GetSharedLibrary("StartLib",'pwpc')`,
`FindSymbol("GetStartupDevice")`, builds a UPP, and calls the **PPC** `GetStartupDevice`
(StartLib.pef code `+0x2660`), relaying its `OSErr` and the drive number it writes.

`GetStartupDevice` loops the DrvQ; for each DQE it runs the **predicate `+0x5b90`** which
returns 1 (match) / 0. The first matching DQE's `dQDrive` is written to `*startupDrive`
with `noErr`; if none match it returns **-56 (nsvErr)** and the ROM loop rejects the drive
and spins — the milestone-5 park.

---

## The predicate's three gates (StartLib.pef `+0x5b90`)

Setup `+0x51d8` parses the bootpath string; resolver `+0x4bb0` walks it to a node; the
DQE materializer `+0x59e8` derives the DQE's identity. Then:

```
+0x5c04  lwz  r0, 0x148(r1)     ; P[0x148] = bootpath partition ("@…:N" -> N, else -1)
+0x5c08  cmpwi r0, -1
+0x5c0c  beq  0x5c1c            ; == -1  -> LENIENT branch  (gates 1+2 only)
+0x5c10  lwz  r3, 0x1e4(r1)     ; P[0x1e4] = DQE-materialized partition
+0x5c14  cmpwi r3, -1
+0x5c18  bne  0x5c5c            ; both != -1 -> STRICT branch (gates 1+2+3)
         ; (falls through to LENIENT if the DQE has no partition)
```

| Gate | What it compares | Pass condition |
|---|---|---|
| **1. Name walk** (`+0x4bb0`) | each `/`-component vs the live-NR node's `"name"` property (`strcmp`), + unit via `"reg"` | terminal name == the driver's node name |
| **2. Device address** (`+0x31e4`) | bootpath `@unit` `P[0x138]` vs DQE device-addr `P[0x1d4]` | equal (for `"ata "`, `P[0x1d4]` is hard-wired `{0,0}`) |
| **3. Partition** (`+0x5c90`, strict only) | bootpath `:N` `P[0x148]` vs DQE partition `P[0x1e4]` | equal |

### Gate 1 — the terminal must be `ata-disk`, not `disk@N`
The ROM ATA family expert `0x501cd6e0` **unconditionally creates** the disk driver's
NameRegistry node named **`ata-disk`** (device-type-selected: `1→"ata-disk"`,
`2→"atapi-disk"`); it never binds a pre-existing node. So the terminal component the
walk must match is `ata-disk`. `disk@1` (what a naïve OF path uses) `strcmp`s against
`"ata-disk"` → no match → the walk returns the nil RegEntryID sentinel `0xfffe0000`.

Ancestors are **name-only** (`/pci/mac-io/ata-3`) because our OF-CI ancestor nodes' `reg`
values don't decode to the canonical `@f2000000/@c/@20000` unit-addresses, so an @-addr
there fails the ancestor name+reg match. A bare name matches on `"name"` alone. *(Faithful
TODO: fix the ancestor regs, then the canonical `/pci@f2000000/mac-io@c/ata-3@20000/…`
path resolves too.)*

### Gate 2 — the `@0`, and why a `:` is mandatory
The device-address `P[0x138]` is filled by setup `+0x51d8`'s tail: `strrchr('@')` on the
bootpath then a hex-parse of the unit. For interface `"ata "` the DQE side `P[0x1d4]` is
hard-wired `{0,0}` regardless of physical unit, so the terminal must carry `@0`.

**The non-obvious part:** setup only *reaches* that `@`-parse if the bootpath contains a
**`:`** —

```
+0x5290  bl   0x67e0            ; strrchr(bootpath, ':')
+0x529c  mr   r27, r3
+0x52a4  beq  0x5398            ; NO ':'  -> skip the ENTIRE @-parse; P[0x138] stays {-1,-1}
… (handle :partition, null-terminate at ':') …
+0x5330  … strrchr('@') + hex-parse -> P[0x138]
```

So without any `:`, `P[0x138]` stays at its `{-1,-1}` init sentinel and gate 2 mismatches
**even though `@0` is present**. The `:` is required just to switch the parser on.

### Gate 3 — the partition must equal the DQE's (`:6`)
Once the bootpath has a numeric partition, `P[0x148] != -1`; if the DQE also has a
partition (`P[0x1e4] != -1`) the predicate takes the **strict** branch and additionally
requires `P[0x148] == P[0x1e4]`. The DQE materializer `+0x59e8` yields **6** for our disk
— the boot HFS volume's Apple-Partition-Map index (APM layout: partition #1 = the map,
#2..#5 = driver partitions, **#6 = first `Apple_HFS`**). So the bootpath partition must be
`:6` — the DQE's own value, a *faithful* match, not a magic constant.

*(Alternative: a special 6-char partition string makes the `:`-handler leave `P[0x148]=-1`,
taking the **lenient** branch that skips gate 3. The strict `:6` match is the faithful path.)*

---

## Why each variant of the terminal fails

| Terminal | Gate 1 (name) | Gate 2 (`@0`/`:`) | Gate 3 (partition) | Result |
|---|---|---|---|---|
| `disk@1` | ✗ (`disk` ≠ `ata-disk`) | — | — | walk → nil `0xfffe0000` → -56 |
| `ata-disk` | ✓ | ✗ (no `:` → `P[0x138]={-1,-1}`) | — | -56 |
| `ata-disk@0` | ✓ | ✗ (still no `:`) | — | -56 |
| `ata-disk@0:0` | ✓ | ✓ (`P[0x138]={0,0}`) | ✗ (`0 ≠ 6`) | -56 |
| **`ata-disk@0:6`** | ✓ | ✓ | ✓ (`6 == 6`) | **accept** |

Each row was historically verified live with a StartLib-PPC stack probe at then-loaded
`0x1006159c`, now correctly identified as StartLib PEF `+0x5bfc`, not a stable live address.
Use relocation-independent `NS_M18_STARTLIB_ELIGIBILITY=1` for a current run: the string StartLib **&#9888; CODE NOT ON THIS BRANCH** — documented from PR [#387](https://github.com/khawkins98/NewSheep/issues/387) (`perf/jit-cr-bit-branches`); its findings are retained here but the implementing code was not harvested, so the gate will not fire.
parses is at `P[0x38]`, the
device-addr at `P[0x138]`, the selector at `P[0x148]`, the DQE partition at `P[0x1e4]`,
and the two 16-byte RegEntryIDs at `P[0x1b4]`/`P[0x1c4]`. 68k-side REACH register reads at
the ROM predicate are UNRELIABLE (native/A-trap seam) — use the StartLib-PPC probe.

Current-profile correction (S17, 2026-07-27): the sole relocation-independent lifecycle did not
reproduce the historical successful materializer. Exact `+0x5bfc` executed 16 times with first and
last `r3=0xffffffc8` (`nsvErr`), so the ID/address comparison blocks were correctly not reached and
final `r31` was zero. The parent Finder/fallback-mount lifecycle passed. Treat the tables above as
the verified predicate contract and historical [#314](https://github.com/khawkins98/NewSheep/issues/314) crossing, not proof that today's DQE producer
still supplies the same materializable input.

S18 then localized that materializer failure one level earlier. In its sole controlled lifecycle,
all 15 complete correlated attempts returned false for `'nmrg'`, combined `'dvrf'`/`'intf'`, and
`'ofpt'`; the packed `'boot'` helper returned the `0x6666` no-result sentinel. The ATA-family
resolver and partition helper were never entered, and both the fallback decision and outer
materializer returned `-56`. Sequence and counter conservation, the ROM reject, and the later
fallback mount were live controls. Since the clean-room `.ATADisk` source implements `'dvrf'`,
`'intf'`, `'ofpt'`, and `'boot'`, S19 traced the exact failure before request delivery. Pinned
StartLib helper `+0x2a18` obtains the DCE, tests `dCtlFlags & 0x0004` at `+0x2a6c`, and reaches
`+0x2aa0` `statusErr` without issuing `csCode=43` when that bit is clear. The clean-room driver
installed `0x4f20`, so its implemented selectors were unreachable through this client contract.
Task-0 §47 licenses only composing the named Driver Gestalt enable mask into `0x4f24`, then proving
the natural request/response and outer materializer path. Packed layout, NameRegistry association,
the quarantined `ofpt` increment, and fallback remain unchanged.

---

## Status & what's next (S21: physical partition-map reads close the gate)

Historically, `ata-disk@0:6` made the ROM predicate `0x50003a8e` **ACCEPT** drive 8 and crossed the
three documented matcher gates. S19 now has a static, source-owned explanation for why the current
profile never reached them: `.ATADisk` omitted the DCE bit that lets StartLib send Driver Gestalt
Status requests. S19 repaired and verified that boundary. In the sole controlled lifecycle, all 65
natural calls saw `0x4f24`, capability reject was zero, the four implemented selectors returned
noErr, and all 13 outer materializers succeeded. RegEntryIDs matched and ID/address results passed.

The same conserved frames expose the next exact rejection: parsed bootpath partition 6 versus DQE
partition 7. The final predicate result site did not execute, ROM primary reject HIT/accept MISSed,
and fallback read/`'LK'`/mount stayed live. This is not a timing result or license to decrement a
value. Stop and statically attribute the partition producer/contract before changing `.ATADisk`
`'ofpt'`, StartLib, bootpath, matcher, or resolver. Task-0 §49 owns the result
(`ledger:STARTLIB-PARTITION-IDENTITY`).

S21 completed that attribution. **VERIFIED:** the clean-room driver's successful one-based `'ofpt'`
response is incremented again by StartLib, producing DQE partition 7. The Apple driver instead
returns `statusErr` for `'ofpt'`; StartLib then consumes packed `'boot'=0x00062000` and asks the
driver to expose physical-disk I/O with control code 17. Exact StartLib disassembly and live traces
show the complete synchronous contract: code 17 with `csParam=1`, Prime-read physical block 1 (the
APM), then code 17 with `csParam=0`. The clean-room driver formerly returned `controlErr` and always
added the HFS partition start to Prime positions, so the fallback materializer returned -17 before
it could derive partition 6.

The correction removes the non-Apple `'ofpt'`/`'ofbt'` responses and implements that measured
physical-read toggle. The canonical mechanism lifecycle has primary reject MISS and primary accept,
boot read, and mount HIT. An exact-media QEMU run with the same 9.0.1 ROM reproduces the same branch
presence (reject absent; accept/read/mount present). No partition number is forged or decremented;
StartLib derives it from the on-disk APM. A final-[#527](https://github.com/khawkins98/NewSheep/issues/527)-base same-binary media-only T-C-T schedule
passed all nine full lifecycles: old driver 35.554 s median (34.841--35.860), corrected driver
15.681 s (11.749--15.865) and 12.804 s (12.392--15.067). Conservatively using the slower corrected
set, the net result is **at least 19.873 s / 55.9% faster**, with non-overlapping ranges. Artifacts:
`e2e/artifacts/post-scsi-527-old-driver-control-20260730`, `post-scsi-527-treatment-20260730`, and
`post-scsi-527-treatment-confirm-20260730`. Earlier pre-S2b DEC ordering aborts under
concurrent-emulator load remain recorded as non-evidence; a same-host revision discriminator later
passed on both [#522](https://github.com/khawkins98/NewSheep/issues/522) and [#524](https://github.com/khawkins98/NewSheep/issues/524), refuting a base-revision regression.

**See also** [`BOOT-MEDIA-FORMATS.md`](BOOT-MEDIA-FORMATS.md) — which on-disk formats
(APM ATA / bare-HFS / ISO-CD) the HEAVY path can boot and why, and the bridges for
booting plain HFS volumes / auto-detecting + booting ISOs.
