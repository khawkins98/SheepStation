# Oracle strategy — which oracle for which boot altitude (and when to stop trusting QEMU)

**Durable methodology note (2026-07-05).** Recorded because a [#101](https://github.com/khawkins98/NewSheep/issues/101) experiment arc made the
inflection point concrete: **the QEMU oracle's usefulness DECAYS as the boot climbs**, and above a
specific altitude we must shift from static oracle-inference to **practical build-and-gate testing**
(+ a faithful oracle for the residual). This was foreshadowed — the QEMU rig was always documented
as "behavioral only, never an address oracle; OF-infidel" (CLAUDE.md and the archived
[`2026-06-12 journal`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-06/LEARNINGS-2026-06.md#2026-06-12--qemu-rig-experiment-what-the-rig-is-actually-for-and-a-sixth-pitfall)) — but
we had not named *where the line bites* or planned the hand-off. Now we have.

## The altitude ladder (which oracle is trustworthy where)

| Boot altitude | QEMU (mac99 / OpenBIOS) as oracle | Preferred instrument |
|---|---|---|
| PPC opcode / JIT codegen | N/A (use `make test-jit`, interp-vs-JIT) | HEAVY harness |
| NanoKernel / Trampoline / early PPC sequence | **Good** — the PPC instruction sequence is faithful | QEMU behavioral + HEAVY DECODE_TRACE |
| 68k world start, MixedMode, early ToolBox | **Fading** — sequence still roughly tracks, but MMIO/OF details diverge | QEMU for *sequence* only; corroborate in HEAVY |
| CFM / NameRegistry / driver-load / **mount / System-load** | **UNRELIABLE** — QEMU's OpenBIOS loads the boot file autonomously, bypassing the real-Apple 68k-ToolBox bootpath (TN1167). Ordering claims (mount-vs-publish) are QEMU artifacts, not real-HW truth. | **Practical: build-and-gate in HEAVY**; **faithful oracle: DingusPPC (real Apple OF)** for the residual |

## Why the decay is structural (not a tooling gap we can patch)

QEMU mac99 boots via OpenBIOS, which is **not** Apple Open Firmware. Low in the stack this doesn't
matter (a PPC add is a PPC add). But the higher Mac OS boot logic is *driven by* the firmware's
device tree, boot-file-load mechanism, and DCE/Drive-Queue handoff — and OpenBIOS does those
**differently** from real Apple HW. So the further up we go, the more of the behavior we observe on
QEMU is OpenBIOS's behavior, not Mac OS's. Concretely (the [#101](https://github.com/khawkins98/NewSheep/issues/101) proof, `oracle-corpus/L3-mount-seam-
recon.log`): QEMU's pre-publish disk reads are OpenBIOS autonomously loading the boot file (no
Drive-Queue Entry exists until *after* the publish) — so a "post-mount" reading of that timing is a
QEMU artifact. QEMU literally **cannot** show whether real Apple HW supplies the same state via a
genuine System-file mount.

## The consequent method shift (adopted for [#101](https://github.com/khawkins98/NewSheep/issues/101) upper-boot work)

1. **Prefer practical build-and-gate over oracle-inference above the ToolBox line.** Build the
   candidate fix on a worktree; judge it by ONE poke-immune gate (park clears / `[0x1da4]` real
   without host-writing NR/CFM/store/DCE). The gate is ground truth; it doesn't care which oracle
   was right. (This is the Layer-1..5 experiment ladder — `2026-07-05-parallel-experiments-layer1.md`.)
2. **Use QEMU only for what it's still faithful at** — the PPC/NanoKernel sequence and *behavioral*
   hints — and stop citing it for mount/CFM/OF ordering. When a QEMU reading and a HEAVY gate
   disagree at this altitude, **the gate wins.**
3. **Stand up a faithful oracle (DingusPPC, real Apple OF) only for residuals the gate can't settle**
   — e.g. "does real HW need a System mount to publish NRLib (H-realdisk) or is it an in-ROM parcel
   step (H-parcel)?" That is a genuine infra investment (real Apple bootrom + DingusPPC build); make
   it a deliberate, reviewer-level decision, taken only after the cheaper HEAVY gate has been tried.

## Which media the rig should boot (2026-08-13, [#974](https://github.com/khawkins98/NewSheep/issues/974))

The altitude ladder above is about *how high* QEMU stays faithful. A separate, orthogonal fact:
**how you supply the ROM decides whether QEMU boots at all.**

- The rig's default **ROM-swap** path (a `.rom` grafted into the 9.2.1 installer CD) does not boot
  every family — a bare **v02.13** `.rom` swapped that way stops in OpenBIOS. Prior notes recorded
  that as "QEMU is `UNDETERMINED` for the v02.13 family". **That generalisation was wrong**: it was
  a property of the swapped artifact.
- **Booting retail media directly** — `CD_IMAGE=<toast/iso> qemu-rig.sh`, no swap — reaches a **live
  Finder desktop** for both **9.0.4 / v02.13** and **9.1 / v02.21** (VERIFIED, reproduced by two
  authors). The 9.0.4 medium's System Folder ROM decodes to `6aaa3be0…fcbb`, i.e. the registered
  `rom-newworld-904-v0213`. So a working-boot **sequence** oracle exists for both families.
- Nothing above is relaxed by this. It remains a **behavioural/sequence oracle only, never an
  address oracle** (QEMU MacIO `0x80000000` vs our `0xF3000000`), QEMU's Cuda model handles ticks
  internally without exposing VIA IFR bits, and the decay in the altitude table still applies —
  reaching Finder does not make QEMU faithful about mount/CFM/OF ordering.
- The rig cannot identify a caller-supplied medium's ROM; it stamps
  `ROM=from-cd … ss_delta=unverified`. Identify it with `rom_variant_classifier.py` before citing
  any cross-rig claim.

**Sampling pitfall (measured).** The QEMU monitor reads the address space of whatever context the
CPU occupies at that instant. Samples taken while the NanoKernel runs with the MMU off
(`MSR & 0x30 == 0`) return zeros/garbage for 68k low memory — on a live 9.1 Finder, 2 of 5 samples
read `DefVCBPtr=0`/`CurApName=n/a`; on a 121-sample 9.0.4 run, 4 samples were MMU-off and a further
4.3% of MMU-on samples read a different mapping. **A single sample is not a measurement: require two
consecutive agreeing samples**, and never treat such a zero as a measured zero.
`SheepShaver/tools/qemu_oracle/qemu-boot-ladder.py` filters MMU-off samples for you; it does not remove the
MMU-on divergence.

Full ladder and evidence: [`2026-08-13-974-qemu-oracle.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/planning/newsheep/2026-08-13-974-qemu-oracle.md);
the `[0x64]` producer named instruction-by-instruction (and why the gdb stub is the WRONG
instrument for this):
[`2026-08-13-974-64-install-producer.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/planning/newsheep/2026-08-13-974-64-install-producer.md).

## Cross-refs
- `2026-08-13-974-qemu-oracle.md` — the working-boot landmark ladder for v02.13 / v02.21.
- `WHY-DISK-MOUNT.md` "⚠ CONTESTED" — the live [#101](https://github.com/khawkins98/NewSheep/issues/101) instance (L2 vs L3, QEMU exhausted).
- `2026-07-05-parallel-experiments-layer1.md` — the build-and-gate experiment ladder.
- `DONOR-NOTES.md` — DingusPPC as the real-Apple-OF oracle (already the disk/VIA donor).
- CLAUDE.md "QEMU Differential Rig" plus the archived
  [`2026-06-12 journal`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-06/LEARNINGS-2026-06.md#2026-06-12--qemu-rig-experiment-what-the-rig-is-actually-for-and-a-sixth-pitfall) — the original behavioral-only caveats.
