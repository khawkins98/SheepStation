# Producer-side defects

**A recurring costly bug class:** the guest and ROM are correct; something *we* publish is not.
This document gives its verified cases, signature, and method. The search costs more than the fix.

> **The one-line rule.** When a guest subsystem is *partially* alive and varies by ROM family or
> System version with no error reported, **diff what we publish to the failing arm against what we
> publish to a working one, before probing any guest state.**

## What the class is

We publish the machine description: OF device tree and OF-CI, NameRegistry, MotherBoardHAL
interrupt tree, and ROM-read config words. When it is incomplete, faithful consumers act on bad
input silently. The subsystem misses what it needs and every downstream flag can still look healthy.

## Verified members

Each of these was diagnosed at length before the producer turned out to be at fault.

| Case | What we under-published | What the guest did | Symptom |
|---|---|---|---|
| **[#281](https://github.com/khawkins98/NewSheep/issues/281)** / PR [#282](https://github.com/khawkins98/NewSheep/issues/282) | OF device tree described no USB and no ADB bus, starving the ROM's own faithful `ProductInfo`/`ExtValid1` emitter | derived a machine description for hardware we do not model | `0x500047ae` `dsChkErr` park |
| **[#304](https://github.com/khawkins98/NewSheep/issues/304)** (s399/s400) | same missing ADB bus, second consumer: the `$dd4` board-config byte came out `0x0a` (the "no ADB bus" merge default) instead of `0x06` (= Cuda) | `StartBoot` gated Cuda driver init on `($dd4 & 0x0e) == 6`, so it **skipped the init entirely** | the whole "Cuda transaction wedges" wall |
| **[#480](https://github.com/khawkins98/NewSheep/issues/480)** | NameRegistry node lacking what `GetDriverForDevice` needs | returned `-43 fnfErr` and bound no driver | USB driver never binds; nine mechanisms refuted first |
| **[#988](https://github.com/khawkins98/NewSheep/issues/988)** / PR [#991](https://github.com/khawkins98/NewSheep/issues/991) | display node had no `driver-ist` in the v02.13/v02.21 MotherBoardHAL reconstruction | NDRV truthfully opened its `complete-no-interrupts` fallback, so `VSLDoInterruptService` had no producer and `JCrsrTask` was never serviced | mouse pointer frozen at `(15,15)`; every cursor flag healthy |

**Every consumer was blameless.** In [#988](https://github.com/khawkins98/NewSheep/issues/988), the CDM/JCrsrTask/stager block is byte-identical across
v02.13, v02.21, and v02.27 apart from link base. The fix refuted “period ROM versus modern host.”

## Not every wall is this class

**[#311](https://github.com/khawkins98/NewSheep/issues/311) is not a member.** The ROM's 68k native-driver loader at `0x50001980` skips device nodes
bearing `driver,AAPL,MacOS,PowerPC` — including our authored `ata-3` parcel — **by design**: it is
the legacy ndrv-*resource* loader, not the property/CFM loader. Measurement showed our parcel was
visible and correctly skipped. That finding **refuted** a producer-side theory rather than
confirming one. A node we publish being ignored is not evidence that we published it wrongly.

## The signature

Suspect this class early when **several** of these hold:

- A subsystem is **partially** alive — buttons arrive but motion does not; the controller
  initialises but never configures; the volume mounts but nothing loads.
- Behaviour **varies by ROM family or System version**, while the relevant guest code is identical.
- The guest reports **no error at all** — no fatal, no refusal, no non-zero status.
- Every flag on the consumer side **reads healthy**, because they all sit below the quiet point.
- A strong correlate exists that is really a **cache of the failure** rather than its cause.

That last one is the trap. In [#988](https://github.com/khawkins98/NewSheep/issues/988) the clamp rect at `a2+0x10` was degenerate on both failing arms
and correct on the working one — the strongest correlation available, and still only a record that
a lookup had never succeeded. Writing it, verified by readback, changed nothing.

## Why it costs so much: instrument debt

The defect usually sits one layer above the instruments, which watch the symptomatic consumer.

The [#988](https://github.com/khawkins98/NewSheep/issues/988) trail cost, in order: a USB-vs-ADB transport confound in the first control; a VNC-less
profile that printed `FROZEN` having injected nothing, so the instrument reported a failure it had
never measured; a `JCrsrTask` checker hardcoding one ROM's address, which printed "the
identification is void" on every older-family run regardless of guest health; a mis-chosen positive
control; and a diagnostic that crashed its own shutdown. [#281](https://github.com/khawkins98/NewSheep/issues/281) has the same shape — its demand log
traced `getprop` but not `getproplen`, and the builder probes several properties with `getproplen`
only, so **fixing the instrument was a one-line change that unblocked the diagnosis.**

Read [`HOW-WE-WORK.md`](HOW-WE-WORK.md): a frozen reading without delivery proof is
`INCONCLUSIVE`, not a negative result.

## The method

**1. Ask a supply-side question first.** Ask what we publish to the working baseline (for example,
the working 9.2.1 arm in the `#988` case study or today's supported 9.2.2 / `v02.28` baseline) but
not the failing arm (e.g. 9.0.4); it needs no guest instrumentation.

**2. Get a working arm on the same binary.** Today that working baseline is normally universal 9.2.2
/`v02.28` (in the historical `#988` study below, 9.2.1). Without a working control, no reading means
anything. It must exercise the *same transport and path* as the failing arm: [#988](https://github.com/khawkins98/NewSheep/issues/988)'s first control
delivered motion over USB while the failing arm ran ADB, which made version-dependence
indistinguishable from transport-dependence until 9.2.1 was forced onto ADB.

**3. Move from state to cadence.** Ask who should call the producer and whether it did. In [#988](https://github.com/khawkins98/NewSheep/issues/988),
`JCrsrTask` fired 12 times early, then never again.

**4. Prove delivery in the same run as the reading.** An instrument that reports the same value for
"broken" and "nothing arrived" has no verdict to give.

**5. Use two instruments with disjoint failure modes** before believing a negative. `NS_M18_REACH`
lives in the DR dispatch hook and is nested-execute-blind; a host-side low-memory poll has no hook
at all. [#988](https://github.com/khawkins98/NewSheep/issues/988) was settled when both agreed.

**6. Fix the producer, never the record.** Supply the missing input so the guest's own faithful
emitter derives the right value. Writing the consumed value is a poke, and the
[`FALSIFICATION-LEDGER.md`](FALSIFICATION-LEDGER.md) / POKE-LEDGER rules apply.

## The config-path corollary

**A merged producer fix can be reinstated as a bug by a configuration path that bypasses it.**

Measured 2026-08-23: the committed `newworld-e2e-v0221` profile carried **no `ENV` line at all**,
so it ran the v02.21 ROM without the exact-family interrupt reconstruction that both of its
siblings enable. Since PR [#991](https://github.com/khawkins98/NewSheep/issues/991) that reconstruction is what carries the display `driver-ist`. The
profile would therefore have reproduced [#988](https://github.com/khawkins98/NewSheep/issues/988)'s frozen pointer on a run that reached Finder —
through config, months after the code fix was correct and merged.

When a producer fix is gated, check every profile that should carry it and record why. The gate list
is part of the fix.

## Tooling: what covers this, and what does not

| Layer | Covered by | Gap |
|---|---|---|
| OF-CI and the device tree | `make of-audit` — diffs our supply against a real-Apple `ofctl` dump, demand-measured. See [`newworld-boot/OF-CI-FIDELITY.md`](../newworld-boot/OF-CI-FIDELITY.md) | refresh the demand captures per ROM family, not once |
| post-OF MotherBoardHAL / interrupt-tree reconstruction | **nothing** | **this is where [#988](https://github.com/khawkins98/NewSheep/issues/988) lived.** `of-audit` would not have caught it |
| gate parity across profiles | nothing | the config-path corollary above |

The highest-value missing tool is a **per-family reconstruction diff**: compare v02.13/v02.21
interrupt-tree output with v02.27. It would have exposed [#988](https://github.com/khawkins98/NewSheep/issues/988) in one line.

## Checklist

Before opening a deep investigation into a guest-side wall:

- [ ] Is the subsystem *partially* alive, with no guest error?
- [ ] Does it vary by ROM family or System version?
- [ ] Have I diffed **our output** for the failing arm against a working arm?
- [ ] Do I have a working control on the same binary, same transport?
- [ ] Does my instrument distinguish "broken" from "nothing arrived", in this run?
- [ ] Am I about to act on a correlate that could be a cache of the failure?
- [ ] If a fix lands behind gates, which profiles must carry them?

## Related

- [`HOW-WE-WORK.md`](HOW-WE-WORK.md) — measurement, `INCONCLUSIVE` verdicts, and instrument selection (consolidated the archived `TRUTH-PROTOCOL.md` and `DEBUG-TOOLING-LEVELS.md` process docs).
- [`FALSIFICATION-LEDGER.md`](FALSIFICATION-LEDGER.md) — closing hypotheses so the search converges.
- [`../SheepShaver/docs/DIAGNOSTICS.md`](../../SheepShaver/docs/DIAGNOSTICS.md) — active diagnostic instruments and switches.
- [`newworld-boot/OF-CI-FIDELITY.md`](../newworld-boot/OF-CI-FIDELITY.md) — the audited layer, and [#281](https://github.com/khawkins98/NewSheep/issues/281) written up at length.
