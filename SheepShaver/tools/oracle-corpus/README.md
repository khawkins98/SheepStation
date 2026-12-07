# oracle-corpus — real-machine + oracle reference data

Reference captures used as **observation oracles** for Operation NewSheep: OF-CI fidelity
(`make of-audit`, issue [#212](https://github.com/khawkins98/NewSheep/issues/212)), the OF-diff harness, the machine-description producer ([#281](https://github.com/khawkins98/NewSheep/issues/281)), and the
HEAVY<->QEMU heap/bootstate differentials. Everything here is **factual device data used read-only**
(no code ported); cite the provenance in each file's `_meta` / header if quoted.

**Naming:** `of-devicetree-<machine>-<source>` for OF device trees; `heavy-*` = captures from OUR
emulator (the diff "supply side"); `*-901` = tied to the Mac OS ROM 9.0.1 boot.

## Real-machine OF references (identity + fidelity oracles) — tiered

| File | Machine | Tier / authority | What it's for |
|------|---------|------------------|---------------|
| `of-devicetree-powermac31-ofctl.json` | **PowerMac3,1 / Sawtooth** (our exact target) | **TIER-0** — raw Apple OF3 property cache (`ofctl -p`, NetBSD, D. Lee 2010), 89 nodes / 709 props. Most authoritative in the corpus. | Exact-match identity strings (`model`/`compatible`/gestalt), mac-io/PCI/chosen/rom subtrees. [#281](https://github.com/khawkins98/NewSheep/issues/281) identity, [#213](https://github.com/khawkins98/NewSheep/issues/213). |
| `of-devicetree-powermac31-sysinfo.json` | PowerMac3,1 / Sawtooth | Secondary — IOKit/SysInfo-derived (one step removed). **Superseded by `-ofctl`** for raw-OF questions. | Cross-check for the ofctl tree. |
| `of-devicetree-realmac.json` | **PowerBook5,6** | GOLD ref — real Apple OF dump. MacRISC3 *sibling*, not an exact match to Sawtooth. | OF-diff harness gold reference; generic-field baseline. |
| `of-devicetree-powerbook6-4-ioreg.txt` | **PowerBook6,4** (12" G4, 2004) | Real `ioreg -lw0 -p IODeviceTree`, Tiger 10.4.11. MacRISC3 sibling — **too new to be HEAVY's identity**; reference only. The `NVDA,BMP` and `post` property values were elided before publication; full capture in khawkins98/NewSheep history at 3e80ea4b12900260ae8c0400286cb925892d4baa (private archive; access on request). | Real ADB-keyboard subtree; generic-field diff. |
| `of-devicetree-powerbook6-4-12in.txt` | PowerBook6,4 (12" G4) | Real-Apple OF field capture (variant of the above). | Same as above. |

> **Identity note (from [#281](https://github.com/khawkins98/NewSheep/issues/281) Task-0):** the 9.0.1 ROM's own native machine identity is **machine-key
> `0x3035` / gestalt `400` (0x190)**, and the working QEMU mac99 boot resolves this ROM to the *same*
> key/gestalt. So the faithful identity is the ROM-native `0x3035`/400 record — we do **not** fabricate
> a PowerMac3,1 `UniversalInfo`. The OF trees above feed HardwareInit's *derivation*; they do **not**
> contain the `UniversalInfo.ExtValid1` word (that is derived at boot, not an OF property).

## Emulator / OpenBIOS references (shape only — OF-infidel for `AAPL,*`)

| File | What |
|------|------|
| `of-devicetree-901.json` | QEMU/OpenBIOS OF device tree. Structural shape reference; unreliable for `AAPL,*` (flag per audit). |
| `openbios-memmap-901.json` | Measured OpenBIOS (mac99) physical memory map + `/memory` free ranges at 3 RAM sizes — the pre-client memory map the Trampoline starts from. |

## HEAVY captures (our emulator — the diff "supply side")

| File | What |
|------|------|
| `heavy-of-dt-901.sample.txt` | Our served OF device tree (`[OFCI-DT]` dump) — faithfulness supply side of `make of-audit`. |
| `heavy-of-demand-901.sample.txt` | Our OF-CI `finddevice`/`getprop` demand trace. |
| `heavy-bootstate-901.sample.json` | HEAVY boot-state vector (3 milestones), `NS_M18_BOOTSTATE`. |
| `nr-demand-901.sample.log` | Read-only `$abe9` NameRegistry demand audit; input to `make env-audit`. |
| `arena-backing-901/` | Live-arena memory dumps (incl. `hnfo-dump-901.sample.txt` = NKHWInfo/Hnfo backing). |

## Differential / analysis artifacts

| File | What |
|------|------|
| `heap-diff-901.json` | HEAVY<->QEMU heap differential oracle (zone-header offsets, landmarks, first divergence). |
| `qemu-chrp-entry-901.json` | [#1078](https://github.com/khawkins98/NewSheep/issues/1078): halted-vCPU QEMU/OpenBIOS translation snapshot at the admitted v02.27 CHRP client entry `0x0020f078` — MSR, SDR1, all-8 IBAT/DBAT, the resolving hash PTE (route=hash_pte, not BAT), and the still-unmapped `0x400` ISI vector. Schema-tested by `test_oracle_tools.py:QemuChrpEntryOracleSchema`; includes an exact `reproduction` recipe. |

## Regenerating the key references

- **Pre-patch (authentic) ROM** — the authentic `UniversalInfo` (record @ guest `0x5000e184`) is
  overwritten by our fake-9500 patch. To recover it: dump `ROMBaseHost` **before** `patch_68k()`
  (`SheepShaver/src/rom_patches.cpp:718`), decompressed + un-rebased. See [#281](https://github.com/khawkins98/NewSheep/issues/281) Task-0.
- **PowerMac3,1 `ofctl`** — NetBSD `ofctl -p` transcript; provenance in the file's `_meta`.
- **HEAVY captures** — the `NS_M18_*` gate named in each file's header, via
  `ss-slot-boot.sh --profile heavy-baseline` (the profile was named `heavy-40-baseline` when
  these were captured; it was deleted in 2026-07).

See `docs/newworld-boot/OF-CI-FIDELITY.md` (fidelity status + `make of-audit`) and [#281](https://github.com/khawkins98/NewSheep/issues/281) (machine-description producer).
