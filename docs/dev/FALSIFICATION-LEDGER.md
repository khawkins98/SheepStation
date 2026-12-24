# Falsification Ledger — closing hypotheses so investigations converge

**Status:** BINDING process rule (adopted 2026-07-20). Referenced from
[`docs/dev/AGENT-CONTEXT.md`](AGENT-CONTEXT.md) (read once at task start), [`docs/dev/HOW-WE-WORK.md`](HOW-WE-WORK.md),
and [`CONTRIBUTING.md`](../../CONTRIBUTING.md) (superseding the archived
[`MILESTONE-WORKFLOW.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-09-freeze/docs/MILESTONE-WORKFLOW.md) §3).

## Why this exists

Boot-wall investigations in this repo have repeatedly **oscillated** between two
conclusions for the same park (e.g. [#311](https://github.com/khawkins98/NewSheep/issues/311)/[#201](https://github.com/khawkins98/NewSheep/issues/201)/[#194](https://github.com/khawkins98/NewSheep/issues/194) "disk substrate" vs. "bounded OF-CI
producer gap"), each swing presented as "confirmed by live measurement," each later
reversed. The `2026-07-20-194-forward-ordering-paradox.md` trail changed direction three
times in a single day (§8→§19→§21→§23); the same H1 and H3 hypotheses were independently
raised **and disassembly-refuted more than once** across sessions ("this is the SECOND
time this exact H3 has been raised and refuted" — forward §21).

The root of the oscillation is a structural asymmetry, not carelessness:

- **Refutation is rigorous** (disassembly, live records) — teardowns are almost always correct.
- **Positive re-assertion is under-supported** — each round advances a NEW proximate cause
  carrying the SAME evidentiary weakness the previous round had, because the true consumer
  is often native PPC/CFM/MixedMode code that 68k point-probes structurally cannot see.

So every round finds *a* real proximate mechanism and never *the* terminal cause, and a
fresh session re-derives a already-killed hypothesis because the refutation was not binding.
This ledger makes refutations binding and raises the bar for "CONFIRMED."

---

## Rule 1 — Refuted hypotheses are CLOSED

A hypothesis refuted with **disassembly or live-measurement evidence** is CLOSED. It is
recorded in the investigation doc's ledger (see the seed table below) and **may not be
re-derived, re-asserted, or acted on in a later session** — unless it is formally REOPENED.

### Reopening protocol (required teeth)

To reopen a CLOSED hypothesis you MUST, in the same commit that reopens it, cite a block of
this exact shape. Reopening without it is a process error; reviewers and coordinators should
reject it.

```
REOPEN <hypothesis-id / short name>
- Prior refutation:   <doc> §<section> — <what it measured and concluded>
- Not-ruled-out gap:  <the SPECIFIC thing the prior refutation did NOT observe>
- New instrument:     <method/tool that sees that gap and DIFFERS IN KIND from the
                       one that produced the refutation>
- Overturning datum:  <the new measurement result, quoted>
```

Two things that **do NOT qualify** as a reopen (they are the oscillation engine):

1. **Re-running the same class of probe and telling a new story.** If the refutation used a
   68k point-probe / r24 ring, another 68k point-probe producing a differently-worded
   conclusion is not new evidence — it is the same instrument with the same blind spot.
2. **A social pointer** ("PR #NNN already named this") absent a fresh overturning datum. A
   prior doc naming a hypothesis is not evidence the refutation was wrong; check whether that
   doc's version was itself later refuted before reviving it.

## Rule 2 — "CONFIRMED" requires seeing the actual consumer + a second method

Separate two claim classes and label them differently:

- **Proximate-mechanism claim** — "the CPU is spinning in routine X doing Y" (e.g. MemMgr
  alloc/free churn; `strlen` on the constant "root"; a RegistryPropertyGet walk). Provable by
  a 68k point-probe. May be written **CONFIRMED (mechanism)**. It does NOT license a root claim.

- **Terminal-cause claim** — "the boot fails to progress BECAUSE <root condition>, and
  changing <root> moves the park." This asserts causation to a root and is what milestones
  and fixes get built on. It may be written **CONFIRMED** only when ALL of the following hold:
  1. **The instrument can see the actual consumer.** If the consumer is native PPC/CFM/MixedMode
     (the common case for the loaded-System layer), a 68k point-probe is category-invalid for a
     terminal claim — it sees plumbing, not the decider. Use an instrument that reaches the
     consumer: `NS_PROBE_PC` on the relocated PPC library, or the QEMU **oracle differential**.
  2. **A second, unrelated method agrees in the SAME session** (not "reasoned from banked data"
     — a fresh measurement). Two runs of the same probe do not count.
  3. **Preferably an intervention:** make the suspected root condition true/false and show the
     park moves. An intervention that moves the park outranks any amount of static inference.

Until all three hold, the strongest allowed label is **SUSPECTED (terminal)** — never
"CONFIRMED," "root cause," or "the oscillation ends."

### Corollary — a live measurement is not a stopping rule by itself

"Measured live" confirms a proximate mechanism with high confidence while saying nothing
about whether it is terminal. Do not treat a live 68k-probe result as license to close an
investigation whose true consumer is out of that probe's field of view.

## Rule 3 — hold compatible explanations together

When two explanations are not mutually exclusive (e.g. "under-populated because of a
pre-System OF-CI deficit" AND "under-populated because the disk-loaded System hasn't run"),
refuting one does NOT confirm the other. State them as compatible partial causes and design a
test that distinguishes their *contributions*, rather than collapsing a two-variable problem
into a binary that guarantees oscillation.

## Rule 4 — check `docs/newworld-boot/ADDRESS-CODEX.md` BEFORE drilling

Added 2026-07-20 (s406 cont.) after this exact park's [#194](https://github.com/khawkins98/NewSheep/issues/194) conclusion (fwd §23) turned out to
duplicate a conclusion `ADDRESS-CODEX.md` row 382 had already banked a day earlier, including
an explicit "RULED OUT: [#194](https://github.com/khawkins98/NewSheep/issues/194)/mount" — a citation nobody checked before spending a further RE
round + a QEMU oracle differential to re-derive it. Before starting a fresh investigation of
any park/wall, grep `ADDRESS-CODEX.md` for the hot PC(s) involved. If a row already exists:
treat it as a CLOSED-hypothesis citation under Rule 1 (a prior refutation you must cite and
overturn to contradict, not silently re-derive) or as free corroboration if you reach the same
conclusion independently — either way, cite it. This is a specific instance of the standing
project rule "search the archive before the source" — it earns its own rule here because
skipping it cost real session time on this exact park, twice.

---

**This page is the ledger.** The JSONL record set and its schema/citation checkers were frozen in
the 2026-09 process cut -- `evidence_doc` was null in 98 of 137 records and `binary_md5` in 120, so
the structure was asserting a rigour the rows did not carry. The rows below are preserved as written
and remain binding; add a new refutation here, in prose, with its arm named.

Frozen inputs, kept for provenance: [`ledger.jsonl`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-09-freeze/docs/ledger.jsonl) and
the byte-preserved pre-migration tables in
[`FALSIFICATION-LEDGER-HISTORY.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-09-freeze/docs/FALSIFICATION-LEDGER-HISTORY.md).

<!-- LEDGER-RECORDS-BEGIN: generated by tools/ledger_view.py -->

## Compatibility claim index

| ID | claim | verdict | evidence |
|----|-------|---------|----------|
| `H1` | No NameRegistry entry findable as "root" (our OF root is "device-tree")<br><br>Refutation / closure evidence: Live EMDN dump + disasm: entries carry their name INLINE at EMDN+0x20; "root"/"Devices"/"device-tree" are populated. (fwd §21) | CLOSED | Structured record below. |
| `H3` | ROM `Devices:root` structural records have EMPTY names → search never matches<br><br>Refutation / closure evidence: Inline entry-name IS "root"; the `len=0` EMPN is a normal awaiting-value property slot; the hot `strlen` is entry CONSTRUCTION (memcpy to +0x20), not a search. (fwd §21 s405, §22) | CLOSED (2×) | Structured record below. |
| `WILD` | Park is wild-execution / null-dispatch (`0x1005b1d2` → addr 0)<br><br>Refutation / closure evidence: Stale-r24-during-native-excursion artifact (documented `NS_DR_R24_RING` caveat), not a real transfer to 0. (fwd §21 s405) | CLOSED | Structured record below. |
| `GROW` | SysZone capped too small / GrowZone can't expand<br><br>Refutation / closure evidence: Watchpoint on bkLim: it advances 57× (~6 KB→~1 MB) into the 256 MB bank. Zone grows fine. (fwd §17) | CLOSED | Structured record below. |
| `DF212` | A disk-free [#212](https://github.com/khawkins98/NewSheep/issues/212) connect-issuance producer would grow the closure/zone<br><br>Refutation / closure evidence: Candidate "builders" disassemble as CONSUMERS; max disk-free force leaves enroll=43=baseline, park unchanged. ("7th re-derivation" — fwd §8/§11/§12) | CLOSED/EXHAUSTED | Structured record below. |
| `$A092` | $A092 ADB neuter-patch is the root<br><br>Refutation / closure evidence: Direct intervention: removing it did not move the park. (trajdiff s404) | CLOSED | Structured record below. |
| `SCSI-VAR2-BOOT` | Retaining the pristine NewWorld `scsi_var2` routine is the slow-boot fix<br><br>Refutation / closure evidence: The original S15 intervention moved residency out of inner `0x5000394e/52` but was formally inconclusive. PR [#500](https://github.com/khawkins98/NewSheep/issues/500) reran retention through the sealed plan and qualified ISO-backed counterbalanced lifecycle. Host READY was 36.618s median OFF versus 36.339s ON (0.8%); guest READY 38.5s versus 38.7s. A same-ROM/same-ATA-disk QEMU differential proved the retention arm reaches early `GetDevConfig`, activation, loaded driver, primary accept, boot read, and mount like QEMU, but Sheep's retained routine traverses zeroed fake SCSI globals rather than QEMU's real structure. Retention is still not a boot-speed fix and remains default OFF. Artifact `e2e/artifacts/pr500-scsi-var2-ab-20260730/timing.json`; report `2026-07-30-newworld-pre-happymac-investigation.md`. | CLOSED; retention timing treatment REFUTED | Structured record below. |
| `ATA-POST-ADDBUS-NOTIFY` | Sheep's AIM fails to publish the ATA disk-online/`'load'` event after successful AddBus, causing the retained arm's long delay<br><br>Refutation / closure evidence: The first CD-backed QEMU comparison was topology-confounded. A disposable clone of Sheep's exact `q314` APM disk was given the byte-identical admitted 9.0.1 ROM, attached to QEMU with `snapshot=on`, and booted visually to Finder. Its T0 stream and retention-on Sheep both execute the first `'load'` slot, `GetDevConfig`, activation, loaded driver, scanner, primary accept, boot read, and mount. Missing AddBus notification is not the retained-arm delay. | CLOSED for the retention arm | Structured record below. |
| `SCSI-VAR2-STARTLIB-FALLBACK` | After retaining pristine `scsi_var2`, Sheep still loses StartLib eligibility because bootpath partition 6 mismatches DQE partition 7<br><br>Refutation / closure evidence: That 6-versus-7 mismatch remains VERIFIED for the earlier S19 clean-room-driver experiment, but it does not transfer to this arm. Same-ROM/same-disk r24 streams show both QEMU and retention-on Sheep hitting ROM primary accept `0x50003ada`, boot read `0x500039d6`, and mount continuation `0x50003b56`. The flat READY result must be explained downstream of mount. | CLOSED for the natural Apple-driver retention arm | Structured record below. |
| `MOUNT194` | Mounting a real boot volume ([#194](https://github.com/khawkins98/NewSheep/issues/194) disk substrate) is the fix for THIS park<br><br>Refutation / closure evidence: `NS_M18_REACH` latched on all 7 ROM `_MountVol` call sites + both drive-queue-enum sites: all MISS on HEAVY. Park is strictly upstream of `_MountVol` — mounting cannot fix a park that precedes the mount. (fwd §24; pre-registered build-test in §25 landed Outcome C without needing to run — see §25's RESOLVED banner). **Independently CORROBORATED by pre-existing prior art**: `docs/newworld-boot/ADDRESS-CODEX.md` row 382 (dated 2026-07-19, BEFORE this finding) already stated "RULED OUT (measured-dead, do NOT re-chase): ... [#194](https://github.com/khawkins98/NewSheep/issues/194)/mount ... LEVER = why the closure is ~1 vs 493 imports (connect-issuance, [#101](https://github.com/khawkins98/NewSheep/issues/101)/[#137](https://github.com/khawkins98/NewSheep/issues/137) family)" — this citation should have been checked before this session's §19-23 [#194](https://github.com/khawkins98/NewSheep/issues/194) detour (see fwd §26 and the new Rule 4 below). | CLOSED | docs/newworld-boot/ADDRESS-CODEX.md |
| `OFNR-DEAD` | ROM OF→NameRegistry importer `0x50044740` never runs; make it run instead of supplying ATA inputs<br><br>Refutation / closure evidence: The exact leader false-missed. `NS_M18_DECODE_TRACE` at leader+2 `0x50044742` fired 33 times; at the later power-ready seam `RegistryEntrySearch(name=ata-3)` returns the live node with the complete 23,764-byte PEF. Raw OF-tree import is active. The remaining PR [#314](https://github.com/khawkins98/NewSheep/issues/314) stand-ins concern derived DriverLoader/DriverServices representation and host scheduling, not reachability of this importer. (`ADDRESS-CODEX.md` row `0x50044740`, 2026-07-21/22.) | CLOSED | Structured record below. |
| `ATA-LOCK622` | `LockMemoryContiguous -622` is still the active AddBus wall and requires a new VM/DMA-pool implementation before ATA can proceed<br><br>Refutation / closure evidence: The exact-byte relocated FE0A V=P repair makes both real lock calls return 0 without changing their result. AddBus subsequently returns 0, manager inquiry is 1/1, and the guest reaches IDENTIFY. A future unrelated contiguous allocation may still expose a general VM gap, but -622 is not the current PR [#314](https://github.com/khawkins98/NewSheep/issues/314) wall. | CLOSED for this trajectory | Structured record below. |
| `ATA-CHS-ABORT` | The post-`0x91` failure is another missing OF/NameRegistry property, or CHS may be rejected because Sheep only needs LBA<br><br>Refutation / closure evidence: Same-ROM QEMU emits `af/3f -> 0x91`, then `a0/01/01/0000 -> 0x20`; Sheep formerly aborted that exact CHS taskfile. After strict CHS translation and the MacIO Data-port endian correction, the real AIM reads an `ER` Driver Descriptor Record and `PM` partition-map sectors without any new property. The next checkpoint exposed a repeated queued/main EOI deficit, subsequently cleared by exact `ExternalInt6` EDP publication. (`20260722-104921.57784` plus anchored `.ATALoad` stream.) | CLOSED | Structured record below. |
| `EXT-SYSTEM-ONLY` | External injection may always resolve the System table at KDP+0x374<br><br>Refutation / closure evidence: Static 0x500-stub semantics plus live trace show SPRG3 selects System KDP+0x360 or Alternate KDP+0x420. The unconditional resolver entered the wrong context at ATA's first edge. Current-table selection composes Alternate→System→NewWorldPIH→68k level 2 and reaches IDENTIFY. | CLOSED | Structured record below. |
| `IRP-ALIAS-STORM-ONLY` | Full live-IRP alias regresses only because POKE #14 directly raises source 0x19; disabling that drive should restore `.ATALoad` by itself<br><br>Refutation / closure evidence: Alias-on + `NS_M18_SYNTH_PIC_TICK=0` alone stopped in HardwareInit (`20260722-080254.35150`), so the single-cause claim is false. The later root composition adds the real ESCC producer topology and decouples faithful guest PIC-window replay from POKE #14; with both, the alias preserves `.ATALoad`/AddBus and completes two ATA IRQs. No Hnfo field mirror was needed. | CLOSED | Structured record below. |
| `ATA-IRQ-REENTRY-14` | The outstanding source-0x0d IRQ after the 14th sector is another lost fallback-IACK to queued/main-EOI re-entry<br><br>Refutation / closure evidence: Exact `ExternalInt6`-rfi EDP publication advances reproducibly to 14 sectors. The adjacency-faithful r24 stream records 14 `$AAF4` service entries and 14 completion-path visits, then returns to ATADisk and synchronously enters `_NewPtrSysClear`. The allocation was subsequently proven finite/successful; after the later r11 fix the authentic run retires all 129 source-0x0d cycles. The old pending IRQ was downstream state, not a missing re-entry. | CLOSED for the measured trajectory | Structured record below. |
| `ATA-ALLOC-2A00` | The current authentic path asks for a larger/wrong driver allocation or fails in SysZone pressure<br><br>Refutation / closure evidence: Same-anchor QEMU and Sheep both request `0x2a00`. Sheep `_NewPtrSysClear` returns real Ptr `0x10126420` after a finite 17-block walk; flat NATMEM, NATMEM_EMU, and paged/VM views agree. The authentic run later balances ATA raises/lowers 37/37. (`20260722-141126.60088`.) | CLOSED | Structured record below. |
| `ATA-JIT-PTE-CACHE` | The allocated driver bytes exist in another view, or generic PPC JIT/PTE/cache execution turns valid bytes into the zero walk<br><br>Refutation / closure evidence: The allocation is zero in all three views before `A098`; a narrow interpreter A/B moves execution to the interpreter trampoline but preserves the zero walk. QEMU executes valid driver bytes `base+0x0a -> base+0x22`; Sheep's missing bytes are upstream of handoff. | CLOSED for this failure | Structured record below. |
| `ATA-PAYLOAD-DROP` | The ATA backend drops or zeros the final LBA-64 payload despite reporting the requested byte count<br><br>Refutation / closure evidence: In the failing run the taskfile honestly requested LBA 53,298 because D3 had become SRR1 `0xd032`; the backend returned that real `PM` sector. After removal of the false interrupt r11 preload, the guest requests LBA 64 and the allocation contains and executes the real driver bytes. No payload fill or backend change was needed. (`20260722-141503.66940`, `20260722-145626.25588`.) | CLOSED | Structured record below. |
| `ATA-DDR-MISALIGNED-LOAD` | `0x5019d5fa move.l $12(a0,d0.l),d3` misloads the word-aligned-but-not-long-aligned DDR block number<br><br>Refutation / closure evidence: The enhanced snapshot records the exact before/mid/after memory operation and D3=64 immediately after the load. D3 remains 64 through raw r24 `0x5019d628`, then changes only across the `$AAF1` native excursion. No 68LC040 load-semantic change is warranted. (`20260722-143427.96593`, `20260722-144043.2948`.) | CLOSED | Structured record below. |
| `ATA-EXT-R11` | The D3 corruption across `$AAF1` is caused by Sheep's direct external-interrupt shim preloading PPC r11 with SRR1 even though the real 0x500 vector preserves interrupted r11<br><br>Refutation / closure evidence: Raw-ROM disassembly and live QEMU physical memory agree: vector 0x500 touches only r1/LR/SPRG1/SPRG2; the shared handler first saves interrupted r11, then reads SRR1 into r11. QEMU preserves r11/D3=64 across the same seam. Removing Sheep's false preload preserves D3=64, reads LBA 64, executes the driver, and advances to drive registration with balanced IRQs. This removes an invented input; it does not forge D3 or an output. (`20260722-145626.25588`, `/tmp/q314-qemu-d3-post3-20260722/qemu.log`.) | CLOSED / fix verified | Structured record below. |
| `CUDA-DEFAULT-60HZ` | A real Cuda emits a default 60Hz ADB autopoll packet/interrupt even when the guest has not enabled autopoll and no device has data<br><br>Refutation / closure evidence: Pinned QEMU source resets `autopoll_enabled=false` and `cuda_adb_poll` sends only when `adb_poll>0`; pinned DingusPPC likewise defaults OFF and sends only for a nonzero poll command. HEAVY sends no Cuda command (`packets=0`, `autopoll=0`). A fresh gate-ON idle-bus run reaches Finder with `apoll=0 apoll_pkts=0` and no source-0x19 row. PR [#343](https://github.com/khawkins98/NewSheep/issues/343) removes the periodic idle source. | CLOSED | Structured record below. |
| `CUDA-ZERO-DELTA-IDLE` | Talk-R0 returning zero bytes licenses a canned `[80 80]` mouse report, and repeatedly delivering that packet is a faithful idle control<br><br>Refutation / closure evidence: Neither primary oracle emits on a zero-length poll. After the SR timer fix made the intervention real, HEAVY drained `4934` bytes from `987` fabricated `[00 40 3c 80 80]` packets and then SIGSEGV'd ~15s after arming. This is a forged service-request stream, not idle behavior. The fallback, bare mode, re-signal pulse, and VIA edge-forcer were deleted in PR [#343](https://github.com/khawkins98/NewSheep/issues/343). | CLOSED / intervention-refuted | Structured record below. |
| `CUDA-RX-DRAIN-DEAD` | The queued Cuda autopoll packet is not consumed because the ROM SR path cannot reach the modeled MMIO/transport<br><br>Refutation / closure evidence: Direct counters plus reach anchors: with classic VIA patches suppressed and the rail clean, the ROM reaches `0x5000918c/0x5000920c`; before the scheduler fix it consumes byte 0 then stalls (`sr_rx=1`, `sr_fires=0`). Marking real Cuda SR completions `fire_while_yielded` yields `sr_reads=4937`, `sr_rx=4934`, `sr_fires=3141`. PR [#351](https://github.com/khawkins98/NewSheep/issues/351) later closes the production boundary too: a held-mouse run drains 15/15 real bytes and balances source `0x19` 15/15 IACK/EOI. | CLOSED | Structured record below. |
| `CUDA-LAST-RX-NO-COMPLETE` | The ROM's post-response `0x500092b8..0x500092c6` wait is an ADB-manager, OpenPIC, or trap-4 failure rather than a missing device completion<br><br>Refutation / closure evidence: The guest had already consumed all three response bytes (`sr_rx=3`) but Sheep scheduled no completion for the last byte (`sr_arms=8 sr_fires=5`). Pinned QEMU schedules after every data-in byte, including the last. Arming the completed final shift moves the identical controlled transaction out of the poll (`sr_arms=11 sr_fires=8`) and exposes the separate raw-ADB init wait. The raw `_ADBOp` and `[0x648]` controls were removed; default guest command production remains open. | CLOSED / fix verified | Structured record below. |
| `CUDA-HLE-SAFEPOINT` | After native Cuda drains a report, a host queue plus the next generic safe-point/idle hook is the necessary completion boundary<br><br>Refutation / closure evidence: It can deliver, but the next safe point took roughly 45 seconds for a Power release and a held-mouse path risked sync-tracking deadlock. The ROM already reaches its native 68k completion synchronously. PR [#351](https://github.com/khawkins98/NewSheep/issues/351) uses a 46-byte ROM-resident 68k adapter there; real Power and held-mouse events arrive without a post-drain host queue, new emul-op, or host callback. | CLOSED | Structured record below. |
| `CUDA-INLINE-EMULOP` | An F-line operation inserted at `0x500092e8`, `0x5000932e`, `0x50009346`, or the original completion can bridge the native interrupt frame back to the host<br><br>Refutation / closure evidence: F-lines at the later parser/completion sites were reached but not dispatched in this native interrupt context; the earlier `0x500092e8` placement caused source-`0x19` re-entry storms. The accepted callback is pure 68k and never re-enters the host. | CLOSED | Structured record below. |
| `CUDA-DUAL-ADB-MANAGER` | Run the original native completion and then the HLE callback so both managers observe each real report<br><br>Refutation / closure evidence: The original `0x500098a2` completion tail-dispatches into the native ADB manager that HLE `_ADBOp` displaced. Chaining it with the HLE path sent a real Power report into SysError. PR [#351](https://github.com/khawkins98/NewSheep/issues/351) chooses one callback owner: native ROM transport/parser/dequeue, HLE manager callback. | CLOSED | Structured record below. |
| `CUDA-CLASSIC-VIA-BENIGN` | The lenient fallback's Classic `via_int`/`via_int2`/`via_int3` patches are harmless on the NewWorld real-event path because their earlier synthetic-stream suppression A/B did not rescue boot<br><br>Refutation / closure evidence: The earlier t=0 fabricated-stream A/B had a floor effect and only showed the patches were not sufficient to explain that crash. A later production Power event measured at the actual consumer was decisive: patched `sr_rx=0`, source `0x19` IACK/EOI 1/0; pristine NewWorld dispatcher drained 10/10 bytes and balanced 10/10. NewWorld now suppresses the Classic patches by default; Classic is unchanged. | CLOSED / real-event fix verified | Structured record below. |
| `CUDA-RAW-ADBOP-SMALLER` | Restoring raw NewWorld `_ADBOp` is a smaller drop-in replacement for the HLE/native completion seam in PR [#351](https://github.com/khawkins98/NewSheep/issues/351)<br><br>Refutation / closure evidence: The controlled raw path still required the unfaithful `[0x648]=0x50009bfa` transport-vector write and then exposed a separate ADB-init wait. It is not a ready production replacement. A future complete solicited Cuda/ADB-manager startup producer may retire the HLE and adapter, but PR [#351](https://github.com/khawkins98/NewSheep/issues/351) does not claim or forge that missing producer. | CLOSED for this PR; future architecture remains open | Structured record below. |
| `ATA-MOUNT-TAIL` | Successful driver execution and drive registration imply the volume is already mounted, or a VCB/blue sink should be repaired directly<br><br>Refutation / closure evidence: S17 observed materializer `-56`; S18 localized failure before Driver Gestalt delivery. S19 proved and repaired the missing DCE `0x0004` advertisement (`0x4f20` -> `0x4f24`). Its sole controlled lifecycle conserved 65 natural calls and 13 successful materializers, then exposed bootpath partition 6 versus DQE partition 7; primary reject HIT, accept MISSed, and fallback read/`'LK'`/mount remained live. A VCB/mount sink edit is still downstream and forbidden. No forced response, fake DCE/DQE/ID/VCB, fallback, clock, matcher, resolver, or JIT intervention is licensed. | REFUTED as a sink fix; DCE capability defect repaired, partition identity is the next measured producer gate | Structured record below. |
| `STARTLIB-PACKED-BOOT-RESOLVER` | StartLib receives a usable packed `'boot'` response and fails while associating it with the ATA-family NameRegistry node<br><br>Refutation / closure evidence: After the DCE-bit repair, all 13 `'boot'` results were non-sentinel, all 13 family resolver calls returned zero, and resolved/DQE RegEntryIDs were nonnil and equal. Packing and NameRegistry association are not the current rejection owner. | REFUTED for the current profile | Structured record below. |
| `421-IDLE-R31-STRIDE` | The NanoKernel idle loop wake-path uses a 4-byte PPC register stride (`+0x180`) instead of an 8-byte stride (`+0x1fc`)<br><br>Refutation / closure evidence: Disassembly of Apple's ROM at `0x50319d70` (`stw r31, 0x1fc(r6)`) and `0x50319e44` (`lwz r31, 0x1fc(r6)`) shows symmetric 8-byte stride (`r7@0x13c`, `r14@0x174`, `r26@0x1d4`, `r31@0x1fc`). The `gpr(31)=0` code is a default-OFF intervention control (`NS_M18_IDLE_R31_RESTORE`), not a stride fix. | CLOSED | Structured record below. |
| `421-IDLE-SCHED-UNLINK` | Scheduler unlink at `0x50322f74` writes the idle task's r31 slot during nap<br><br>Refutation / closure evidence: Static disassembly shows `0x50322f74` is a load. QEMU executed the relevant unlink 3,740 times with zero idle-slot targets. Sheep's exact store trace names `0x50323910` (`stw r31,0x1fc(r6)`), the full-context save, as the writer. | CLOSED / REFUTED | Structured record below. |
| `1151-SITE1-BGT-PREDICATE` | Site 1's VM-on/VM-off discriminator is `001c6882 bgt.b`, with `$16(a4) > 0` in VM-off and `<= 0` in VM-on<br><br>Refutation / closure evidence: The wave's **own replicated set data**, independently by two lanes: `1c688e` and `1c6892` are present in **BOTH** arms at the same early first-visit index (**8978 / 8979**), proving both arms fall through `6882` **and** `6886` and take the `bgt` at `6890`. The real discriminating edge is **`001c6886 bne.b $1c688c`**, predicate `tst.w d5`; the typed difference is that VM-on **additionally** sees **`$16(a4) == 0`** (the default-volume `vRefNum`) — **not** a sign difference. | CLOSED / REFUTED | Structured record below. |
| `1151-SITE1-WDREFNUM-BIAS` | Site 1 is identified as the WDCB/`_GetVol` family by its `subi.w #$8001` WDRefNum-bias instruction<br><br>Refutation / closure evidence: That instruction is **DEAD IN BOTH ARMS** — it never executes. The site is **`GetVolInfo`** on an **HVolumeParam-family** parameter block in `a4`. `$16` = `ioVRefNum` is **VERIFIED** from repo disassembly at guest `0x1bff31ec` (`move.w $0016(a0),$0210`, `ioVRefNum` → `BootDrive`). ⚠ Field names beyond `$16` (`ioVolIndex`, `vcbVRefNum`, WDCB layout) are general classic-Mac knowledge = **SUSPECTED**, not measured. | CLOSED / REFUTED | Structured record below. |
| `1151-TEN-SITES` | The VM-on-only clusters are **ten** independent events<br><br>Refutation / closure evidence: Sites **8 and 9 are ONE code path** (site 9 is the tail site 8 branches to). **Nine** independent events. | CLOSED / CORRECTED | Structured record below. |
| `1151-SYSTRAJ-LAST-NEW-PC` | The last new PC in an `NS_M18_SYSTRAJ` sequence names where execution is stuck<br><br>Refutation / closure evidence: Source: `SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp:16834-16847` — `ns_systraj_record` appends a PC **once, ever**; a routine running for the rest of the boot contributes **zero** further entries. **"Last new PC" NEVER means "where it is stuck."** Related: the recorder's own header (`:16759-16764`) records that within-arm **ordering reproduces only to ~55 entries**, so any ordinal claim deeper than that is uncertified — one such claim this session rested on index **2,581 of 2,586** and was **withdrawn**. | CLOSED / REFUTED | Structured record below. |
| `1151-SYSTRAJ-FLAT-EDGES` | A flat `in-range-edges` count proves in-band execution stopped<br><br>Refutation / closure evidence: `s_systraj_prev` updates **only** for in-range `r24` (`ppc-cpu.cpp:16836-16837`), so a loop that leaves the band and re-enters at the **same** in-band PC records **ZERO edges forever**. A flat count is consistent with **both** "in-band execution stopped" and "the loop's in-band footprint collapsed to one PC"; it distinguishes nothing. | CLOSED / REFUTED | Structured record below. |
| `1151-68K-TERMINATES` | Loaded-System 68k execution **terminates** at the park<br><br>Refutation / closure evidence: Live measurement: the terminal 68k state is a **bounded ROM counting loop at `0x5000a69c`** — **outside both bands**; blue yields between polls (hence `PC-PROF=0`); ~**6.77M** dispatches; NK sites `f23308` / `f25708` reached **27,536** / **1,034** times in one **220 s** park. Defensible form: *"in-band first-visit and in-band edge accrual both cease well before the timeout; execution moved out of bands 1 and 2 into the ROM idle/counting loop."*<br><br>---<br><br>### 1151-68K-TERMINATES — RE-SCOPED, not reopened (2026-09-03)<br><br>The row stays CLOSED as written (*"do not write '68k execution terminates'"*). It is now replaceable<br>by something exact: **the VM-init routine's return to the boot code never executes.**<br><br>Last visible VM-init instruction is `0x002d1826 move.w d0,sr`; the pending vector-26 fires with<br>pushed PC `0x002d1828`, and **no `002dxxxx` token appears again** — 3/3 streams, identical index<br>2,015,138. Receipt-gated `NS_M18_REACH`: `0x002d1830`/`183e`/`1840` **MISS** with `0x002d1824`<br>**HIT x4** as the in-run positive control. The routine's tail (`002d182e..002d18e8 rts`) never runs,<br>so its `rts` to the ROM boot code never runs, which is why the engine-blind consequences<br>(`BootDrive=0008`, `CurApName` unset) hold on every run.<br><br>⛔ **THE TAIL CLAIM IN THE PARAGRAPH ABOVE IS FALSIFIED (2026-09-03) — see the correction under<br>`1151-NEVER-RESUMED`.** `002d182e..002d18e8` DOES run and the `rts` DOES execute (3/3 at `TOP=1024`);<br>the `REACH … MISS` controls were `block_observers`-blind and the band zero was a `TOP=64` threshold<br>artifact. `BootDrive=0008` therefore still needs an explanation.<br>Primary: `docs/archive/2026-11/newworld-boot/I1151-REGION-WALK-CLEARED.md`.<br><br>**And the frame above it is named:** `jsr ([ExpandMem+$26e])` at `0x5000ee8e` -> RD `0x00084b30` -><br>TVector `0x000845b0` -> **ROM PPC `0x5018792c`**, entered **once** and never returned (4/4 streams;<br>re-test/exit sites `5000eeba`/`eebc`/`eebe` = **0**). The native side is demonstrably alive<br>(`[[EM+$272]]` flips 0->1 near t=90 s), so this is a call that does not come back, not a dead<br>machine. `I1151-68K-TAIL-TERMINAL-STATE.md`.<br><br>⛔ **"The 4.4M transitions may be merely slow" is FALSIFIED for the terminal regime.** They are<br>2.0M deterministic loop iterations finishing in **4 s**, then ~230 68k instructions per 60 Hz tick<br>for 160 s. **Idle, not slow.** Lane demotion is real inside the loops and irrelevant after them —<br>which closes the door reopened earlier the same day. | CLOSED / CONTRADICTED | docs/archive/2026-11/newworld-boot/I1151-REGION-WALK-CLEARED.md |
| `1151-GETVOL-NEVER-RAN` | "`_GetVol` is never called" means no `_GetVol`/WDCB code ran anywhere in the boot<br><br>Refutation / closure evidence: The claim is bound to **ONE** authenticated 6-word signature `42a8 0012 a014 31e8 0016 0210` inside `MakeBootDriveWDRefNum` (`ppc-cpu.cpp:9093`). It means **THAT `$A014` never executed** — nothing more. Site 1 (`GetVolInfo`) executing is **fully CONSISTENT** with it; neither statement overturns the other. | CLOSED / SCOPED (claim narrowed, not overturned) | Structured record below. |
| `1151-SELECTOR0-BROKEN` | Selector 0 of the `ptch`-420 `$FE06` bridge is broken / never returns<br><br>Refutation / closure evidence: I1151 §Spike 16: an **earlier StartVM-time selector-0 `$FE06` DID return** (run `20260901-193216.29362`, `r3=0`). Only the **late** instance fails (I1151 §Spike 21 A). Do not generalize the non-return to the selector. Related: the prior *"resumed at SRR0 `0x6806e1a4`"* finding is the **slot-1** continuation, **NOT** the `0x6806da60` slot-3 return point. | CLOSED / REFUTED | Structured record below. |
| `1151-WRONG-DURATION` | The VM-on park is a blown guest DEADLINE: after the shadow publishes the guest runs ~41x slower on the canonical lane, so a driver timeout / retry budget / timebase deadline expires that would not expire at native speed ("wrong duration, not wrong value")<br><br>Refutation / closure evidence: **Leg 1 - scale invariance.** `NS_TIME_SCALE` (an EXISTING knob, 1..16, `main_unix.cpp:3143-3150`) makes the guest clock run fast relative to work, i.e. mimics a slower CPU. Scored with `NS_M18_BOOT_LADDER=1`: scale 1 / 4 / 16 burned **13,036 / 38,431 / 158,671** guest ticks in ~148 s and landed **bit-identical** - same shadow hash, `bootdrive=0008`, `defvcbptr=0017b1e0`, `vec64=5000ec50`, SYSV/READY 0/0 in every arm. **12.2x the guest time, identical work, identical state.** Landmarks arrive at the same WALL-CLOCK time, not the same tick count. (x16 is stochastic - 3 of 5 derail early - so the load-bearing comparison is scale 1 vs 4, where neither arm derails.) **Leg 2 - positive control proving the test had power.** VM-**off** at x16 often loses the boot volume outright (`bootdrive=ffff`, `vec64` still in ROM) - almost certainly the documented 1500-tick boot-volume deadline at `0x50003690` expiring in ~1.6 s wall. So the knob demonstrably CAN break a boot by timeout - and a genuinely time-governed failure lands in a **visibly different, EARLIER, divergent** state. The park does not move at all. **Under-powered-observation objection retired:** a **3,598 s** run (`[BOOT-LADDER] SUMMARY armed=1 elapsed=3598.934 samples=3561 unreadable=0 view=MEASURED ticks=0004bc26`) saw all four landmark changes in the first **7 seconds** and nothing for the remaining 59 minutes, while burning 310,310 guest ticks (~5,172 s of guest-perceived time) - so the guest was demonstrably alive and clocking throughout. At 41x that is ~88 s of pre-VM-equivalent work with zero progress, versus ~15 s for the prior 600 s runs. ⚠ **Epistemic limit, stated rather than papered over:** no finite run can *prove* "hang" over "slow". The weight rests on scale invariance plus the positive control, not on the long run. **Correction to the record made by this lane:** the canonical lane's justification is a **live-PTE-change invariant**, NOT WIMG cache-inhibit - no such test exists on that path. The invariant is real; never-cache / never-chain / full-page-walk-per-compile is a conservative **over-approximation** of it, and a translation-keyed cache invalidated on PTE generation would honour it without the 41x. That is **[#1164](https://github.com/khawkins98/NewSheep/issues/1164) (performance)**, explicitly **NOT the wall**.<br><br>⚠ **ANNOTATED 2026-09-16 — instrument caveat, NOT a reopen; verdict unchanged, impact UNMEASURED.** Leg 1's knob `NS_TIME_SCALE` does not dilate every guest clock together ([#1616](https://github.com/khawkins98/NewSheep/issues/1616)), and [#1608](https://github.com/khawkins98/NewSheep/issues/1608) reports a load/throttle-dependent guest outcome of the class this row closed. See the structured record below and row `1151-HOST-TICK-JITTER-IS-THE-COUPLING`. | CLOSED / REFUTED (measured, two independent legs) | Structured record below. |
| `1151-PTE-WRITES-DROPPED` | The guest issues `VMSetPTEntryGivenPage` 5,808 times on an arm that measures 0 valid PTEs, so our emulator DROPS or MISROUTES the guest's PTE stores<br><br>Refutation / closure evidence: `f226dc8e0` joined both measurements in ONE boot, one process, one exit: `valid_ptes=0 read_failures=0` alongside `[REACH] 0x002d21c4 HIT (in-arena hits=5808)` and control `0x5000a69e = 657`. Neither prior number was an artifact. **Selector 20 does NOT write a PPC PTE** — the NanoKernel's "PTEntry" is a **68040 PAGE DESCRIPTOR**. Register capture at the `$FE06` word (D0 reads exactly `0x14`): `A0=0x00068031 A1=0x64` and `A0=0x00478435 A1=0x474`, both with `0x800 M68pdInHTAB` **CLEAR**, so the kernel's own decode never touches HTABORG. Located by READ-BACK, not inference: `FPL+(0x64<<2)` went `0x00000000 -> 0x00068031` and `FPL+(0x474<<2)` went `0x00000000 -> 0x00478435` within one process, byte-identical to the captured args. Independently corroborated by primary RE source (`3e92badfd`): selectors 19/20 are pure 68k-descriptor bookkeeping; only `VMMarkResident`/`QuickCalcPTE`/`PutPTE` create PPC PTEs. | CLOSED / DISSOLVED (the premise was false) | Structured record below. |
| `1151-CENSUS-NONIDENTITY-HEADLINE` | "64,035 of 64,035 resident FlatPageList rows are NON-IDENTITY" is evidence that our memory model is wrong<br><br>Refutation / closure evidence: `870a7c154`: resolved by index range it is ONE monotone injective map (64,035 distinct frames) with four **SKIPPED RESERVED REGIONS** — the vector pages `0..0x3fff`, `0xc00000..0xe57fff` behind DBAT0 (ROM shadow), `0xeff000..0xffffff` behind DBAT1 (68k arena), and the NK/HTAB top. That is identity-plus-reserved-hole-skipping, an **authentic** structure, and **the healthy QEMU control shows the SAME `+0x4000` base for its own first 3,068 rows**. The census's decision rule was keyed on this row alone; it cannot carry it. ⚠ What SURVIVES is the quantity the census called vacuous: 0 valid PTEs vs 11,147, 0 InHTAB vs 10,575, 0 backing-marked vs 594. | CLOSED / REFUTED (true but licenses nothing) | Structured record below. |
| `1151-BOMB-STALE-CODE` | The 68k illegal-instruction System Error on the lane-latch suppressed arm is caused by executing STALE TRANSLATED CODE — code cached for an EA whose mapping has since changed<br><br>Refutation / closure evidence: `6f18676cc`: **0 byte mismatches across 198 distinct (pc,opcode) events in 19 runs**, each event re-reading its own PC through BOTH the flat NATMEM view AND the live architectural translation. `NS_M18_CODE_COHERENCY` compile-time block fingerprints: `flat_stale=220` **IDENTICALLY on both arms — including the LATCHED control, which caches nothing (`resident=0`)** — so it is ordinary pre-publication RAM reuse, not a suppression effect. `flat_stale_resident=0` at the bomb and at exit in every suppressed run; `arch_shear` never differed from `flat_stale`. Corroborated by `NS_JIT_NO_CHAIN=1` (n=2), which does not change the bomb. ⚠ ONE named mechanism ruled out, NOT the class. | CLOSED / REFUTED | Structured record below. |
| `1151-FPL-TWO-REGIMES` | `KDP+0x6b0` carries TWO REGIMES — pre-VM the NK's physical free list, post-VMInit a System-heap buffer indexed by logical page — so a census may have read the wrong array<br><br>Refutation / closure evidence: The claim is **re-cited from unvendored sources and was never measured**. `870a7c154` proved the array SELF-DESCRIBES: `prevm [KDP+0x6b0]=0x00376000`, `exit=0x0037a000` — the same 1 MB buffer in two coordinate systems (our EmulOp converts EA->PA); it lives at EA `0x376000` = logical pages 886..1141, and rows 886..1141 are exactly the 256 rows carrying attribute `0x435` with frames `0x37a000..0x479000`. **Index = EA page, origin = 0, proven by self-reference.** The archivist separately found `incomingFlatPageList` is byte-identical to the post-VMInit `pageArray` and that **no live pre-VM read of that array exists anywhere in the tree**. ⚠ The banked "5,885 InHTAB rows / 411 invalid PTEs" figure could not be reconciled with either stage — its source doc sits on an unmerged branch, so it is a DIFFERENT RUN, not a different regime. This claim was used as the primary reason to doubt the census; it was not a sound basis. | CLOSED / REFUTED (measured false twice; never measured true) | Structured record below. |
| `1151-V0224-TRAMPOLINE-BLOCKER` | Running the disk's own v02.24 ROM on our emulator is blocked because it needs a v02.24-derived `MacOS.elf` trampoline<br><br>Refutation / closure evidence: `md5` of `/tmp/newsheep/dump-9.0.1/MacOS.elf`, `…/2001-12-19 - Mac OS ROM 9.0.1.rom.src/MacOS.elf` and `…/2001-07-30-MacOS-921.rom.src/MacOS.elf` are **all `1300a95e1a243c582c6c7d619075075a`** — one binary across ROM variants. `rom_variant_classifier.py`: `2001-07-30 - Mac OS ROM 8.4.rom` = `0x0224000c` (v02.24, the family QEMU boots) vs 9.0.1 `0x0227000c` (v02.27); `assets.toml` registers `[assets.rom-newworld-921]`; `sheep doctor` reports `[ok] [boot] rom-newworld-921`. The stale claim lives at `I1151-VM-ON-FINDER-INVESTIGATION.md:46-47` (text kept, correction box added). ⚠ **A bringup experiment is IN FLIGHT — this closes the BLOCKER only; it does NOT claim a v02.24 arm boots.** | CLOSED / REFUTED (measured) | Structured record below. |
| `1165-V0224-ALLOWLIST-IS-THE-WALL` | Our ROM allowlist on the live guest-DSI route is what stands between v02.24 and whatever is past the [#1151](https://github.com/khawkins98/NewSheep/issues/1151) park — v02.24 was observed flipping BootDrive and inside live guest paging where v02.27 never flips it, so removing the refusal should let it go further<br><br>Refutation / closure evidence: `docs/newworld-boot/I1165-V0224-MMU-AUTHORIZATION.md` §4. The allowlist was protecting **two hard-coded handler physical addresses**, not a behaviour; v02.24's own addresses were measured by signature in its decoded image (DSI system `0x003132a0`, mem-retry `0x003135c0`, ISI `0x00313960` — deltas **−0x20 / +0x20 / +0x20**, opposite signs, so no uniform shift exists). With the measured row admitted behind default-off `NS_M18_V0224_MMU_AUTH`, the v02.24 VM-ON park arm **no longer aborts** (2/2, full 150 s, `TIMED_OUT=1`) — and lands on **the same park as its v02.27 control in the same batch** (`hwm` 18958/19229 vs 18949, no `[SYSV]`/`[READY]` in any arm). The gate-off arm on the same binary and medium reproduces `[GUEST-DATA-MMU] FATAL pc=000abcf8 op=b4df0020 ea=3f91c000 status=1 reject=1` verbatim, `EXIT=134`. ⇒ **"v02.24 gets strictly further" was about where each arm STOPPED, not how far it could go.** ⚠ Scope: this closes the *authorization* gap only. The `route=dsi` receipt is **absent** on the gate-on arms, i.e. the DSI preflight was never consulted there — the DSI row is installed and unit-tested but was **not** exercised by a live fault in these runs; the ISI row was. No default was flipped. | CLOSED / REFUTED (intervention, one variable) | docs/newworld-boot/I1165-V0224-MMU-AUTHORIZATION.md |
| `1151-TAIL-DISPLACED-COPY` | The real 68k code at `0x004791e2`, exactly `+0x4000` above the fill at `0x004751e2`, is a **displaced copy** of the module — i.e. the `+0x4000` shear relocated the same bytes ([#681](https://github.com/khawkins98/NewSheep/issues/681) "logical 0 -> physical 0x4000")<br><br>Refutation / closure evidence: `631aa0919` (`I1151-BOMB-POINTER-PROVENANCE.md`) kills it three ways, **each a read, not an argument**: **(1) mid-instruction** — `0x004751e2 + 0x4000 = 0x004791e2` falls *inside* `move.l #$ffffbf95,-(a7)` at `0x004791e0`; a `jmp (a0)` to a displaced routine lands on its **entry**, and the nearest entry is `0x004791f6`, `0x14` bytes away. **(2) no seam coincidence** — with the scan widened to +/-4 MB and both ends labelled `real-boundary`, the fill run `[0x003bb400,0x00478be4)` matches **no** shadow seam: start `+0x43400` off, end `+0xbe4` off, and the end is **not even page-aligned**. **(3) it is simply where the hole ends** — above the run is **zeros** until `0x00479000` (`first_other=00479000`), the first populated page; `0x004791e2` is `0x1e2` into it. **(4)** `73a5f83f6` retires it for a better reason: `pa - ea = 0x4000` produces a physical-only **TAIL**, not a displacement — `0x004751e2` is inside the clobbered tail and `0x004791e2` is past `union_end = 0x479000`. ⚠ Sub-refutation also closed: the fill is **not** an unloaded-code hole but a **NanoKernel table** the NK itself writes one bit at a time by `rlwimi` (`7548ec10f`, confirmed live by `73a5f83f6`); and the base `0x00475092` is a **caller-pushed 68k stack parameter**, not systematically wrong — sibling records in the same array carry bases in populated memory. | CLOSED / REFUTED (measured, killed four ways) | Structured record below. |
| `1151-SELECTOR-WRITERS-ABSENT` | A Finder-reaching QEMU boot issues **five VM-state-WRITING** VMDispatch selectors we never issue (`2 VMFinalInit`, `8 VMMarkBacking`, `19 VMGetPTEntryGivenPage`, `20 VMSetPTEntryGivenPage`, `23 VMMarkUndefined`), and our `VMInit` is called once and never returns — naming the missing operations behind the 0-PTE structural differential<br><br>Refutation / closure evidence: `0c8dba358` (`I1151-VMINIT-RETURN-LANE-AWARE.md`, branch `agent/1151-vminit-return`): **both halves are artifacts of one instrument gate.** We **do** return from the late `VMInit` (the 68k `rts` at `0x002d209e` executes) and we **do** issue all five writing selectors — receipt-ON arm: sel 2 HIT 16, sel 8 HIT 112, sel 23 HIT 48, **sel 19 and sel 20 HIT 5,808 each**; a lane-demotion-suppressed arm reaches the same verdict with no receipt at all (sel 8 HIT 127,253). Boot outcome **unchanged**, hwm ~19.4k both arms, fatal=0. **The blindness, read from source:** `NS_M18_REACH`'s unconditional latch sites (`ppc-cpu.cpp:31464`, `:32212`) live in the **legacy** dispatch loops that the VM-shadow publish routes away from, and the post-publish arena copy (`ppc-cpu.cpp:33219`) fires only inside `ns_m18_vm_postpublish_receipt_postanchor_active()`, which requires `NS_M18_VM_POSTPUBLISH_RECEIPT` enabled and at `state==3`. Receipt **off** reproduces the published difference set **exactly**; receipt **on** dissolves it. ⛔ **Standing consequence: every 68k reach measurement taken across the VM-shadow publish without that receipt armed is a NON-MEASUREMENT.** ⚠ The QEMU census (`I1151-QEMU-SELECTOR-CENSUS.md`, `3f86d818b`) is not withdrawn — its **QEMU-side** enumeration and the live selector stub table at `0x002d2080` stand; only the **difference set** is void. | CLOSED / REFUTED (same binary, same medium, one variable) | Structured record below. |
| `1151-UNMAPPED-87M` | `unmapped = 87,812,153` in the guest page-table census is evidence that the guest runs translated over ~87.8 M accesses for which it installed no translation — "every one a DSI on hardware"<br><br>Refutation / closure evidence: `88aeb4966` (`I1151-OFFLINE-VM-FORENSICS.md` §2, branch `agent/1151-offlineforensics`). Two mundane explanations were eliminated first (BAT-arena aliasing — `DBAT0=ffc0007f/00c00043`, `DBAT1=6800001f/00f00043`, so the 68k shadow arena **is** an architectural DBAT and the classifier was not blind to it; and MSR writes mistaken for accesses). The defect is **construct validity, provable by arithmetic on the census's own line** (`checked=146271802 identity_ok=58472541 REMAPPED=0 unmapped=87812153 dr1_seen=87801049 dr0_seen=58474505`): `unmapped - dr1_seen = 11,104` (**0.0126%**) and `identity_ok - dr0_seen = -1,964` — a **tautology by construction**, since `paged_mmu_translate_access` (`src/machine/paged_mmu.cpp:425`) returns `pa = ea, true` immediately when `MSR[DR]=0`, **before** any BAT or HTAB is consulted. And `forced_dr1{unmapped=146,287,410}` = 100.01% of `checked`, i.e. **zero** of the 146 M accesses hit either installed DBAT. Given `valid_ptes = 0` (the 2 MB HTAB is **byte-wise all zero**), **`unmapped == dr1_seen` is entailed with certainty; it cannot take any other value.** The count does not shrink — it collapses to **zero epistemic content**: it is `dr1_seen` relabelled. The census itself flagged it "not interpretable"; **Verdict 3 of `I1151-PAGE-TABLE-CENSUS-VERIFICATION.md` (`870a7c154`) OVER-READ it** and that verdict is withdrawn. ⚠ The **350,252 post-publish `DR=1` MSR writes** measured in the same doc are a separate, still-standing observation — do not retire them with this row. | CLOSED / REFUTED (zero construct validity; the value is ENTAILED) | Structured record below. |
| `1151-TAIL-MODULE-CLOBBERED` | The `0x00000080` fill in the VM-shadow physical-only tail overwrote a guest module that had been loaded there first, i.e. the NanoKernel page-array walk CLOBBERED live code (front C of `I1151-VM-PAGE-ARRAY-TAIL-OWNER.md`)<br><br>Refutation / closure evidence: `7260e9c31` (`I1151-TAIL-OWNER-FALSIFICATION.md`, branch `agent/1151-falsify`, three live `heavy-finder-v0227` boots, `EXC-NK] FATAL` = 0 in every run). The tail-owner document was derived **entirely offline**; this lane measured it with its own instruments (`NS_1151F`, `NS_1151F_CF`). Fronts **A** (the NK walk really does reach the tail — `fill80` runs continuously from `0x003bb400`, array entry `0x10900` = `configured_pages`, to `0x00478be0`, with a positive control reporting `fill80=0` for the 4 KiB below the array base and the 16 KiB above its end) and **B** (the store lands flat; the detached snapshot never sees it) **SURVIVE**. Front **C is KILLED**: nothing was there to clobber. Front **D** (is the collision causal?) is **UNSETTLED** but its counterfactual is killed; front **E**'s gate enumeration is complete but the gate is **mis-named**. ⛔ Do not cite `I1151-VM-PAGE-ARRAY-TAIL-OWNER.md`'s clobber narrative without this row. | CLOSED / REFUTED (measured, with positive control) | Structured record below. |
| `1151-TAIL-ROUTING-CAUSES-BOMB` | Our SUBPAGE VM-shadow tail routing is the defect that causes the `0x0047601e` bomb — correcting the routing should clear the park<br><br>Refutation / closure evidence: `0b0cd0741` / `1bf47809e` (`I1151-TAIL-ROUTING-CAUSAL-TEST.md`, branch `agent/1151-tailfix`). Fifth in the series, and the first to **build the intervention the diagnosis implies and boot both arms** (`NS_M18_VM_TAIL_PHYS`, default-off, two levels, SUBPAGE-only, geometry-derived and never hard-coded; disarmed runs emit byte-identical codegen). **(1) The routing defect is REAL and is an exact two-way swap** — proven byte-for-byte against a control at the same addresses at the same live moment: with the intervention off, flat guest memory holds the NK page-array fill and the detached snapshot holds real 68k code; with it on they are exactly exchanged, and neither storage is a copy of the other. **CONFIRMS.** **(2) It does not cause the bomb** — `FAULT_PC=0047601e` fires identically in the control and in the fully-corrected arm. Per the lane's pre-registered categories that is **KILLS IT** for the causal claim. **`0x0047601e` is unexplained again.** ⚠ No claim is made about the `HOST_ALIAS` branch: it installs physical backing inside the `NATMEM_EMU` view, is materially different, and was untested. | CLOSED / SPLIT: routing defect **CONFIRMED**, causal claim **REFUTED** | Structured record below. |
| `1151-LOST-COMPLETION-IRQ` | The ATA park after command **[#859](https://github.com/khawkins98/NewSheep/issues/859)** is a LOST COMPLETION INTERRUPT — the device's INTRQ for the terminal command was never raised, was masked by `nIEN`, or was dropped before the guest saw it, so the driver waits forever for a completion that never arrives<br><br>Refutation / closure evidence: `3e263004e` (`I1151-ATA-859-COMPLETION.md`, branch `agent/1151-ata859`, worktree `/private/tmp/ns1151-ata859`, binary `3ff0a65e2400de35ea59b52d2be9186b`; four runs T1-T4, private COW clone of `target-921-classic-hfs.dsk`, `[NW-VM-SHADOW] INSTALLED`, `EXC-NK] FATAL` = 0, arms read from `<RUNDIR>/launch`). `NS_M18_ATA_ACCESS_RING` captured the last four taskfile accesses: the final data word of the 18th sector retires the command and **raises INTRQ** (`irq_pending 0->1`, `irq_asserted 0->1`); the guest reads AltStatus (correctly non-clearing) and then Status, which **clears it** (`irq 1/1 -> 0/0`). `nIEN` was not masking — the issuing routine writes `8` to Device Control (`stb r10,0x160(r28)`, `r10 = 8`) before every command. Whole-run counters agree on both arms: latched `raises=5468 lowers=5468`, suppressed `raises=6227 lowers=6227`, both ending `irq=0 pending=0`, and `lowers` is incremented **only** by a Status read (`clear_irq`, `dev_ata.cpp:861`) or a soft reset. Terminal device state `status=0x50` (DRDY\&#124;DSC), `error=0x00`, `cmd=0x00`: no error, no BSY, no DRQ, nothing in flight. **The completion was raised AND consumed.** The divergence also reproduces on an independent binary and a fresh disk (terminal `cmd=30 sc=12 lba=00:06:30`, WRITE SECTORS 18 sectors, LBA 1584 = the HFS+ allocation bitmap), so it is not a sibling-tree artefact. ⚠ What survives is only that **[#860](https://github.com/khawkins98/NewSheep/issues/860) is never *submitted*** — that is a guest-side non-issue, not a device-side loss. | CLOSED / REFUTED (measured at the device, with in-run positive controls) | Structured record below. |
| `1151-859-860-TWELVE-BYTES` | The latched and suppressed arms diverge at a guest **test** in the twelve bytes between the two PCs the ATA command ledger reports for [#859](https://github.com/khawkins98/NewSheep/issues/859) and [#860](https://github.com/khawkins98/NewSheep/issues/860) (`0x000b4234` vs `0x000b4240`) — i.e. "why does the latched arm never reach `0x000b4240`?"<br><br>Refutation / closure evidence: `3e263004e` §2. `AtaCmdRingRecord::pc` (and `AtaAccessRingRecord::pc`) is **`ns_jit_last_block_pc`**, published at the **JIT block-entry dispatch hook** (`ppc-cpu.cpp:31618`, "[#284](https://github.com/khawkins98/NewSheep/issues/284): publish block-entry PC for MMIO-path guest-PC attribution"). With `JIT_BLOCK_CHAINING=1` a chained block never passes through dispatch, so the field is the **last DISPATCHED block entry, not the executing instruction** — the record's own struct comment already says "issuing PPC **block**". There is exactly **one** command-register store site, `0x000b4240`; the twelve bytes between the two reported PCs contain **no branch, no test and no wait** (a TOC restore, a flag store, and the opcode load). Both PCs are two dispatch entries reaching the **same store**. Corroborated across the rest of the ledger: `pc=0x000b2ab8` is a `nop` (the return slot of `bl 0xb3fe0`) attributed to a Status read at `0x000b2acc`, and `pc=0x000b5f88` is a function *entry* attributed to a Status read several instructions earlier in the chained predecessor. **The latched arm reaches `0x000b4240` 859 times.** The whole-tail PC change is a systematic change in where the JIT dispatched, i.e. an observation about our translator, **not a guest predicate**. ⛔ Standing consequence: never read a `ns_jit_last_block_pc`-derived `pc` field as an instruction address. | CLOSED / VOID (instrument artifact; the question does not refer to anything) | Structured record below. |
| `1151-BRIDGE-LOST-AT-PUBLISH` | The VM publish LOSES the arena's EmulOp/`EXEC_RETURN` F-line bridge: the arena 68LC040 emulator raises its `0xfe41` sentinel at the sealed raise stub in `[0x6806d700,0x6806d800)`, and the two installations that intercept it are the JIT codegen hook (`emit_emulop_fline_bridge`) and the `do_interpret` hook — the latter guarded on `execute_depth > 1` because "the depth-1 main 68k stream gets its bridge from the JIT codegen hook". The VM-shadow publish demotes depth-1 arena execution off the JIT into `do_interpret`, so neither installation covers it and the sentinel becomes a genuine 68k vector-11 F-line that never returns to the host<br><br>Refutation / closure evidence: `a2cbea8e6` (`NS_M18_BRIDGE_CENSUS=1`, default-off, branch `agent/1151-bridge`, worktree `/private/tmp/ns1151-bridge`; COW per run, **4 latched + 3 suppressed** complete runs, 0 `EXC-NK FATAL`, 0 SIGSEGV). **Premise CONFIRMED:** post-publish the latched arm shows **266,228 / 266,963 / 274,276 / 274,560** depth-1 arrivals in the raise-stub band inside `do_interpret` — depth-1 arena execution really is demoted off the JIT. **Consequence KILLED:** arrivals at the raise PC `0x6806d764` itself are **ZERO**, in every run, at every depth, in both phases; the per-word histogram shows the arena executing `0x6806d770-0x6806d7a8` and `0x6806d7c8-0x6806d7fc` and **never the raise word**; `escapes 0`, `sentinel_fe41 0` — **no vector-11 F-line is delivered at all. The bridge is not lost; the raise is never issued.** Positive control PASSES: JIT-derived pre-publish bridge calls are **552/552** handled on BOTH arms in every park-disk run (and ~18,000 on a VM-off medium that reaches Finder), so the zero is a **measured** zero. ⚠ **Carried forward, and this is the part other lanes keep re-finding under other names:** from the LANE-BLIND in-bridge counter (valid on both arms), post-publish bridge calls are **LATCHED 0 vs SUPPRESSED 278** — the arena's host round trips really do cease on the latched arm — **but the histogram shows it LOOPING, not blocked at a lost F-line, so the cause is UPSTREAM of the bridge.** ⛔ The `do_interpret` band counters are INTERP-LANE-ONLY and read zero by construction on a JIT-served arena; never compare them across arms (the suppressed arm self-reports that blindness by printing its raise PC as `UNSET`). | CLOSED / REFUTED **on its own pre-registered second limb** (the premise HOLDS; the consequence does not) | Structured record below. |
| `1151-SWALLOWED-OPCODES` | The NanoKernel's page-fault / pager entry sequence contains an instruction our decoder does not know, which the `ignoreillegal` fall-through in `execute_illegal` discards with no receipt — so that path is structurally dead regardless of any MMU work<br><br>Refutation / closure evidence: `a7e46fc94` (`NS_ILL_CENSUS=1`, default-off, branch `agent/1151-swallowed`, worktree `/private/tmp/ns1151-swallowed`; `heavy-finder-v0227` + `target-921-classic-hfs.dsk`, two arms). The census enumerates the silent disposal bucket by identity (`primary<<10 \&#124; xo` for the XO-bearing primaries 4/19/31/59/63, else `primary<<10`), with first PC and first raw opcode word per identity, split PRE- vs POST-publish on `ns_m18_vm_shadow_active_flag`, capped at 64 identities per phase **with an explicit overflow row so a full table cannot lie by omission**. Placed at the LAST fall-through, after the `twi`/`tw` trap arm has returned, so it counts only what is actually discarded; it covers **both** engines, because the aarch64 JIT `return false`s on any unknown opcode and the interpreter then retires it here. **RESULT: only `tlbie` and `tlbsync`, on both arms.** Positive control reproduced exactly — `tlbie` **256** pre-publish and **31,747** post-publish with the instruction-lane demotion suppressed. **Zero overflow, no third identity, no FPU F-lines. Nothing else is being swallowed.** | CLOSED / REFUTED (full enumeration, with a reproduced positive control) | Structured record below. |
| `1151-ATA-PRODUCER-UNKNOWN` | The client that submits ATA commands (and that stops submitting at the park) cannot be identified, and/or the ATA ledger's PC fields name it<br><br>Refutation / closure evidence: `29c5fa4fa` (`I1151-ATA-PRODUCER-NAMED.md`, branch `agent/1151-ata-860-producer`, base `8a481dbea`; seven runs on three binaries, `EXC-NK] FATAL` = 0 in every one, private `--clone-ata` COW clones, three Finder controls PASSing `[SYSV]`+`[READY]`). `NS_M18_ATA_CALLER` (default-OFF, read-only, exit-only) takes an **architectural** register snapshot at each command-register write - the shared `powerpc_registers` both engines write back, reached through the MMIO device callback that the JIT, the interpreter, the guest-data-MMU path and the Mach-fault path all converge on - and walks the PowerPC back chain. The stack is **byte-identical in 856/856 park records and 320/320 Finder records**: KeyLargo bus driver `0x000b4240` <- `0xb2db0/0xb2f50/0xb31c8/0xb3b7c` <- ROM ATA Manager `0x501d3c68..0x501d48c4` <- `NativeATAMgr` `0x501d49a0` (exported TVector `0x501d4940` per ADDRESS-CODEX, disassembly-confirmed) <- Mixed Mode dispatcher `0x500ecac0` (the return slot of `bctrl` through r12). The crawl stops at a frame whose back-chain word is **ODD in 320/320 records on both arms** = the PowerPC Mac OS **switch-frame** marker for a 68k<->PowerPC transition; its `+8` (saved LR) reads `0x500ecac0` 320/320 and its `+0x14` (saved RTOC) reads `0x0008cd04` 320/320. **The producer is 68k Mac OS calling the ROM ATA Manager synchronously through Mixed Mode - one producer, no deferred queue.** `tools/hfsplus-lba-resolve.py` resolves what it was doing: the terminal burst is bitmap reads (blocks 4-5) -> HFS+ Volume Header + HFS wrapper MDB reads -> writes of the Volume Header, two `CatalogFile` nodes and the `AllocationFile` = a **File Manager volume flush after a block allocation**, matching the offline `VM Storage` resize receipt. The whole 856-command stream occupies **1.138 s**, followed by ~119 s of silence: a stopped client, not a slow disk. ⚠ What is NOT settled: whether the missing next request is an unraised VM page-in or a symptom of an unrelated 68k stall. ⚠ The 68k caller's PC is NOT named - the crawl stops at the switch frame by construction; decoding its extension is the next step. ⛔ Standing consequences: the ATA ledger PC fields name **neither** the client nor an instruction; `r24` is not a 68k-PC oracle inside a PowerPC excursion (0 on every park record); and the instrument's own first control (`r0 & 0xff == command`) is **defeated by the register allocator** - it printed `control_ok=0` and INCONCLUSIVE on all three arms until replaced by the r28/LR control. | CLOSED / NAMED (measured, with a 320/320 intrinsic control and the guest's own ABI marker) | Structured record below. |
| `1151-794-VS-860-ONE-ORDINAL` | The ATA first-divergence ordinal is a single number, so [#794](https://github.com/khawkins98/NewSheep/issues/794) and [#859](https://github.com/khawkins98/NewSheep/issues/859)/[#860](https://github.com/khawkins98/NewSheep/issues/860) must be reconciled into one<br><br>Refutation / closure evidence: `29c5fa4fa` §4. "[#859](https://github.com/khawkins98/NewSheep/issues/859)/[#860](https://github.com/khawkins98/NewSheep/issues/860)" is VM-on **latched** vs VM-on **lane-suppressed** (`NS_M18_VM_SHADOW_LANE=legacy`, a knob that does not exist on `feat/1148-vm-file-mapping`); "[#794](https://github.com/khawkins98/NewSheep/issues/794)" is VM-**on** vs VM-**off** (`NS_M18_CLASSIC_VM_DISABLE`). Different comparisons cannot share a first-divergence ordinal, and both are real. Offline resolution also dissolves the sharper reading of [#794](https://github.com/khawkins98/NewSheep/issues/794): `0x81d65` and `0x83acf` **both** resolve to `/System Folder/System`, **resource fork** (blocks 66281 and 67222; the identical predecessor [#793](https://github.com/khawkins98/NewSheep/issues/793) at `0x81b9b` is block 66224 of the same fork) - a *sequence* divergence inside one producer's read stream, not a change of producer, exactly as the single-producer result requires. ⚠ **Ordinal hygiene:** on this base the park arm issues **856** commands (829 reads) on every run; the portable invariant is `[ATA] read=829`, never a command ordinal. | CLOSED / VOID (they are different ARM PAIRS) | Structured record below. |
| `1151-NO-PAGEIN-SYNTHESIS` | Our flat window suppresses the page-in fault: because a translated access into a file-mapped fragment cannot fault, the guest never learns the page is absent, never asks the pager, and never submits the disk read that would become ATA command **[#860](https://github.com/khawkins98/NewSheep/issues/860)** — i.e. the no-page-in synthesis CAUSES the [#859](https://github.com/khawkins98/NewSheep/issues/859) park<br><br>Refutation / closure evidence: `b5cddc0bb` (`I1151-NO-PAGEIN-SYNTHESIS.md`, `NS_M18_NOPAGEIN=1`, default-off and read-only, branch `agent/1151-nopagein`, worktree `/private/tmp/ns1151-nopagein`; **four parked + three lane-suppressed runs on one binary**). The instrument classifies every translated (`MSR[DR]=1`) data access against the guest's OWN NanoKernel FlatPageList row: `NONRESIDENT-SERVED` (the synthesis's event, counted directly), `resident` (the matched control, printed on the same line so a zero in `served` is only readable beside a nonzero here), and `DSI`/`ISI` (the architectural faults the canonical lanes actually prepared — this closes the census lane's own blind edge #3). **Two hooks so the parked arm's coverage is total:** `ppc_data_needs_canonical_dr1` (interpreter/canonical choke) *and* `ppc_jit_canonical_scalar_realm` (the canonical JIT's per-access realm helper) — under the routing latch every non-arena PC compiles into the latter, and hooking only the interpreter would have turned a real zero into an unearned one. **In-run positive control `SELFTEST` PASSED in every run** (`probe_page=0fa23`), and two instrument faults were caught before any zero was believed — notably **geometry latching** on the PRE-VMInit array (`FlatPageListPtr=0x0fdb4000`, `VMLogicalPages=64035 == TotalPhysicalPages`), a 1:1 table that HAS no non-resident rows. ⚠ Read the doc's own split before citing: the synthesis is a real defect, it is simply **not** what stops the disk at [#859](https://github.com/khawkins98/NewSheep/issues/859). | CLOSED / SPLIT: **FALSE as the cause of the [#859](https://github.com/khawkins98/NewSheep/issues/859) park**; **TRUE as a standing defect on the arm that gets further** | Structured record below. |
| `1151-EXCEPTION-STREAM-PATHOLOGY` | The post-publish 68k exception stream in the arena is a pathology — a ~270,000-iteration spin loop at `0x6806d770-0x6806d7fc`, an F-line trap storm, a permanently-asserted interrupt, or EmulOp sentinels being trapped through `[$005C]` — and naming it names the wall<br><br>Refutation / closure evidence: `801b64c26` / `2b6cad60d` / `e2087bb76` (`NS_M18_ARENA_EXC=1`, default-off, branches `agent/1151-arenaloop` -> `agent/1151-vec2326` -> `agent/1151-level2src`, which carries the union; `heavy-finder-v0227` + private COW `target-921-classic-hfs.dsk`, six runs, 0 `EXC-NK] FATAL`, `[NW-VM-SHADOW] INSTALLED` on every park arm). **(1) It is not a loop.** Disassembly names `0x6806d750-0x6806d7fc` as the DR/68LC040 emulator's SHARED, STRAIGHT-LINE 68k exception dispatcher; the 274,560 is an INSTRUCTION count over a 15-word tail, and the quantity that means anything is **14,150 / 14,619 exception DELIVERIES**. The three histogram tiers (43 / 7,932 / 14,150) are three **ENTRY POINTS**, reproduced to the unit by an independent GPR census (`v10=43`, `srbuild_ext=7889`, `supcheck_ext=6218`, sum = deliveries) — that arithmetic closure is the positive control at a site where phase=0 is empty. **(2) It is not an F-line storm.** Vector mix `$0068` (vec 26) 7,889/8,100, `$E05C` (vec 23) 6,218/6,476, `$0028` (vec 10) 43, `$2058` (vec 22) 1-2; `user_mode_stack_switches = 0` (the 68k is in supervisor mode for all 14,150). The `$FE0x` words are the DR's own escape opcodes dispatched by the DR opcode table, they never take the F-line **exception**, and vector 23 is raised **afterwards** by a status check — **EmulOp sentinels are NOT trapped through `[$005C]`.** **(3) The level-2 source is ORDINARY HARDWARE.** Following the ROM's own scan (`0x5000ec78`) at fault time gives `PendingInts=0x04000000`, `VectorMaskTable[L2]=0x1c000000`, `bfffo` -> vector `0x05` = source `0x1d` = `OPENPIC_IRQ_DISPLAY`/USB PCI-INTA wire-OR = **our own display VBL at 16,625,000 ns = 60.15 Hz** (`assertions=8064`, `[PIC] src=0x1d raises=8078 iacks=8077 eois=8077` vs 7,885 level-2 deliveries; the `bit = 1<<(31-vector)` identity closes on four independent pairs in both runs). **The cross-arm control kills the pathology reading outright: a VM-off boot that reaches `[SYSV]` and `[READY]` carries the SAME stream at the SAME rate (`src=0x1d raises=8827`).** **(4) `$FE07` never returns nonzero** — the `[$005C]` stub `$FE07; bne.s +2; rte; jmp $500049c4; rte` shows `00082a40/42/44/46` all at exactly 6,539 / 6,526 and `0x00082a48..4c` (the only values a taken branch can produce) at **ZERO**, so `jmp $500049c4` runs **0 times in ~6.5k escalations**: Mac OS is never asked to handle the condition. ⛔ **CAUSAL ORDER, and it is one-directional:** `ns_m18_ata_read_cmds` reads **829 at the VM publish, 829 at the FIRST exception delivery and 829 at the LAST** — the whole exception stream is DOWNSTREAM of the disk stop and cannot have caused it. ⚠ Two sub-refutations to carry: the "all-zero region at `0x07e11202`" was an **atexit artifact** (at fault time it reads `... fe02 \&#124;0000 0000 0000 07e1 1270`; `0x07e1xxxx` is a live, actively rewritten arena of generated 68k->native escape stubs, **not** a sheared page and **not** the [#1148](https://github.com/khawkins98/NewSheep/issues/1148)/[#681](https://github.com/khawkins98/NewSheep/issues/681) phys-0 shape); and a `ReadMacInt32` of the forge `Hnfo` resolves through **NATMEM** (the PPC/NK view) and returns `PendingInts=0`, a **MAPPING ARTIFACT** present on all four arms including the healthy one — `NS_M18_IRP_ALIAS` re-points only the `NATMEM_EMU` view, which is the one the arena-relocated 68k direct-addresses. ⚠ Still open, reported as an association and NOT a cause: `delta(L1)=0` is "raised and never acknowledged", producer-side between the VIA/Cuda raise and the PIC IACK (`[EDP+0xc0+4] = 2` for the whole boot, matching `[PIC] src=0x19 raises=281 iacks=2 eois=2` exactly); MASKED and LOST-BY-OVERWRITE are both refuted. | CLOSED / REFUTED four ways (disassembly + two independent derivations + a cross-arm control) | Structured record below. |
| `1151-ZERO-PTES-DISCRIMINATOR` | "**0 valid PPC page-table entries**" on the VM-on parked arm is a structural finding about the park — the differential against the healthy control's 11,147 names what is wrong<br><br>⚠ **SCOPE CORRECTION (2026-11-05, [#2847](https://github.com/khawkins98/NewSheep/issues/2847) E0): the "zero valid PTEs on a VM-off Finder boot" reading below belongs to the arm it was measured on, not to VM-off in general.** Runs A/A2 used the `heavy-finder` profile at base `da9da88ec`, which selects the v02.24 ROM (`rom-newworld-921`) with the Mac OS 9.2.1 ATA disk (`disk-ata-921`), guest VM off. On **v02.28 (container md5 `d69b40cf8fe0fa00c98c75dd41e888d4`) x guest VM declined (hybrid, `[VM-STATE] decision=declined`) x a private clone of the installed 9.2.2 productivity disk**, profile `newworld-native-product-v0228`, clean `origin/main` `54eb2a86e`, the exit census after `[READY] desktop settled frontApp='Finder' ... (50.1s)` reads `[VM-CENSUS HTAB] sdr1=0x0fe0001f htaborg=0x0fe00000 ... valid_ptes=498 ... read_failures=0` and `[VM-CENSUS HTAB] kdp=0x0fdfe000 created=521 deleted=23 created_minus_deleted=498 valid_ptes=498 match=YES` (n=1, one boot; private packet `classic-bluebox-research-20261105/spikes/E0/run1/rundir/boot.log`). So the HTAB is **not** empty on the shipping 9.2.2 arm; do not cite "the HTAB is empty on VM-off" for it. The retirement still stands on both arms: a Finder-reaching boot carries 0 or 498, so the PTE count is not a park discriminator. <br><br>Refutation / closure evidence: `fd8bd7d55` (`I1151-THREE-DECISIVE-MEASUREMENTS.md`, branch `agent/1151-decisive`, binary `58edd173937df9f2025dffa49c44e323`). **A VM-OFF boot that reaches the Finder desktop has ZERO valid PPC page-table entries** — `[VM-CENSUS HTAB] htaborg=0fe00000 bytes=2097152 ptegs=32768 valid_ptes=0 ... read_failures=0`, reproduced **2/2** (runs A, A2, Finder in 14.6 s), with the whole 2 MiB HTAB byte-for-byte zero in `htab.exit.bin` and confirmed by an independent offline decoder that never touches the emulator; the NanoKernel's own `HtabSingleEA/PTE` and `HtabLastEA/PTE` witnesses are all 0. So the zero is a property of our **coarse-MMU substrate, present on a boot that works**, and **carries no information about the park**. **The instrument is not at fault and the origin worry is discharged, not assumed:** the NK's own `HTABORG` `[KDP+0x6a4]` = `0x0fe00000` and `PTEGMask` `[KDP+0x6a0]` = `0x001fffc0` -> 2 MiB, *identical* to shadow SDR1 `0x0fe0001f`, so all three candidate descriptors coincide and nothing was walked at the wrong origin; positive controls: the same census code returned `valid_ptes=49` on run B (`VERDICT: INSTRUMENT LIVE`) and the same physical reader returned 64,037 non-zero page descriptors from the array next door on the VM-off runs. **What fails is the PrimeHTAB floor premise, not the reader.** ⚠ **Correction to the record made by the same lane: the VM-on parked arm measured `valid_ptes` = 49, NOT 0** — the earlier "0 on the VM-on arm" datum did not reproduce. What survives is the weaker, still-real **magnitude** gap: **49 vs QEMU's 11,147**. ⛔ Do not cite "0 PTEs" as a structural finding, and do not cite the four-row differential table as a discriminator. | CLOSED / RETIRED as a discriminator (it is a property of a boot that WORKS) | Structured record below. |
| `1151-1EF4-RESTORE-CLOBBERED` | `ptch` 420's `move.l ($0108).W,($1EF4).W` at payload `+0x7980` lands after `ns_m18_memsize_legacy_c5_restore()` and silently undoes its verified read-back — a green receipt for a value that no longer holds<br><br>Refutation / closure evidence: `I1151-1EF4-WRITE-ORDERING.md`, branch `agent/1151-1ef4-ordering`, `binary_md5=e68db43bc8b639672cdd735a3c28f72d`, three solo `heavy-finder-v0227` boots on a private COW clone of `target-921-classic-hfs.dsk`, all `fatal=0`. **Ordering, MEASURED by one watchpoint** (`NS_JIT_TRACE_RING=1 NS_JIT_WATCH_ADDR=1ef4,1ef8,108,16c`): our write lands with **V = `0x0fbfff88`**, the guest's at record **`#71199929`** with **W = `0x10000000`**, and at the park the cell holds **Z = `0x10000000`** — the feared order exactly. **Why it is harmless:** `[MEMSIZE-LEGACY] … tops phys=0fc00000 logical=0fbfff88 -> sizes phys=0fc00000 logical=0fbfff88 (RAMBase=00000000)` — the conversion subtracts `RAMBase`, which is `0`, so our write is the identity and there is no altered state to clobber. **And the bracket never opens:** `[RSRC-PATCH] ptch 420 VM range adapter … armed=0` on both arms, because the sole arming site is guarded `range_adapters == 1 && RAMBase != 0` while `static_assert(guest_main_ram_base(true) == 0)` makes `RAMBase != 0` unreachable on the NewWorld profile that gates `rebase()`/`restore()` — so `c5_restore()` has **no caller on any NewWorld boot** (0 `MEMSIZE-LEGACY] C5` lines, 3/3 runs). **Matched same-medium VM-off control** (`NS_M18_GUEST_VM_OFF=1` → `[VM-OFF] StartVM stubbed at payload +0x6b8c`): the `0x10000000` write is **absent**, `[$1EF4] = 0x0fbfff88` at exit, and `[$0570] = 0x5000a590` (the **ROM** `_MemoryDispatch`, so `StartVM`'s body provably did not run) — while the same watch in the same run caught **9,056** `$016C` edges, **7** earlier edges on these very words, and `[WATCH-SAMPLE]` out to `obs=100000000`, an order of magnitude past where the VM-on arm had already changed. ⚠ The **store PC was not resolved dynamically** (the ring window at the change is all NanoKernel `type=C` records); `+0x7980` remains the static attribution from `I1151-FILE-MAPPING-TRAMPOLINE.md` §6. ⚠ Absence of a `MEMSIZE-LEGACY] C5` line is **ambiguous on its own** (the idempotent early return also prints nothing) — it is disambiguated by `armed=0`, not by the missing print. Two residual items reported, not landed: `ns_nw_vm_range_adapter_consume()` lacks its sibling's `continuation != 0` guard (latent, unreached), and the whole `#397` conversion is a no-op in every reachable configuration. | CLOSED / SPLIT: the **ordering** is CONFIRMED (the guest does write last); the **defect** is REFUTED (there is nothing to undo, and the restore has no caller) | Structured record below. |
| `1151-NK-IMAGE-RELOCATABLE` | The NanoKernel code image that a guest `BlockMove` clobbers can be moved out of the blue heap's path by staging the Mac OS ROM parcels container elsewhere (`NS_M18_ROM_VIRT` / a top-of-usable carve) -- i.e. `I1151-NK-IMAGE-BANK-CARVE.md`'s costed "relocate the image above the usable top" option is a program that would work<br><br>Refutation / closure evidence: Moving the container 240 MB (`rom_virt` `0x00c00000` -> `0x0f800000`, both via `NS_M18_ROM_VIRT` and via the new default-off `NS_M18_NK_IMAGE_TOP`) leaves the LIVE NanoKernel exactly where it was: three runs, three `rom_virt` values, byte-identical launch receipts `[JIT] first compile in 64KB region 00f00000 (pc=00f03000)` and `... 00f10000 (pc=00f10000)`, and the fault register set still reads `r14 = 0x00f1007c`. Corroborated from the other side by `[NK-RELOC-V2P] REFUSED at 0fb18cf8 ... 00000000,00000000,00000000` -- nothing NK-shaped exists at the moved aperture's kernel offset. The Trampoline decompresses to an address carried INSIDE the ROM image; `TRAMP_ROM_VIRT_DEFAULT + 0x310000 == 0x00f10000` is why the two ever agreed. Relocating the live image therefore means rewriting the ROM's own boot-script constants = a FORGE, not a cost. Deep doc: [`docs/newworld-boot/I1151-PARK-MEDIUM-CONTROL.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-PARK-MEDIUM-CONTROL.md) SS3. | CLOSED / REFUTED | Structured record below. |
| `1151-VMINIT-IS-LAST-68K-INSN` | **Claim:** the guest issues `$FE06` selector 0 (`VMInit`) from `0x002d209c` and that is the **last 68k<br>instruction of every VM-on run** — zero records of the `rts` at `0x002d20a0` in any ring, 4/4 on two<br>engines, ring total flat from 120 s to 1800 s.<br><br>**Falsifier fired, one boot, one invocation.** `002d20a0`: r24 RING = **0**, r24 STREAM = **1**,<br>`NS_M18_REACH 0x002d20a0` = **HIT**. Stream adjacency verbatim:<br>`002d209e 00f188f8 002d209e -> 002d20a0 -> 002d1ce2 002d1ce4`, followed by **4,429,129 / 4,238,910**<br>further 68k transitions, of which `002dxxxx` is **1,825,139 in both runs, byte-identical**.<br><br>**Cause — the same rule, for the sixteenth time.** `r24ring_record()` is called only from the two<br>legacy-JIT block-entry sites inside `ns_m18_block_observers_armed()` (`ppc-cpu.cpp:31530`, `:32278`),<br>the lane the publish routes away from. The ring's filters are innocent: `002d20a0` was never<br>**offered**. `r24stream_emit`'s `:33284` path sits in the arena lane before the `other_scope` receipt<br>computation and does survive.<br><br>⛔ **The counter-argument "the ring fired 192,139 times post-publish, so it is not blind" conflates<br>hook-fires with target-visible** — those firings are legacy-lane PPC block completions sampling a<br>**stale** `gpr(24)`.<br><br>**Consequence FALSIFIED with it:** *"the 68k world has nothing to be slow in after the publish."* It has<br>4.4M transitions to be slow in. The lane-demotion slowdown is back on the table.<br><br>⚠ `1151-68K-TERMINATES` must **NOT** be re-scoped to `VMInit`. The true 68k terminal state is downstream<br>in the `002dxxxx`/`002cxxxx`/`000ddxxx`/`07e10axx` tail and is **UNNAMED**. Adjudication:<br>`docs/archive/2026-11/newworld-boot/I1151-VMINIT-RETURN-ADJUDICATION.md`.<br><br>**Surviving from the same exploration** (replicated, unaffected): the `002d21xx` loop is **pre-publish**<br>page-array preparation and it **ENDS** — it was read from the **oldest end of an oldest-first dump**;<br>`0x50038150` = 16-way-unrolled MemMgr block fill; `0x5000a660` = `LockMemoryContiguous`, which<br>**succeeds** on exactly 256 pages = 1 MB at `0x375000`, the same buffer `VMInit` receives in A1 and the<br>same 1 MB the shadow publish re-routes. | FALSIFIED (2026-09-02) | docs/archive/2026-11/newworld-boot/I1151-VMINIT-RETURN-ADJUDICATION.md |
| `1151-V0224-DOES-NOT-BOOT` | **Claim:** the v02.24 ROM does not boot on this rig (filed as the original title of [#1165](https://github.com/khawkins98/NewSheep/issues/1165)).<br><br>**Falsified:** v02.24 reaches a **settled Finder desktop**, `[SYSV] osVersion=0x0921`, `[READY] ...<br>frontApp='Finder'` at **16.3 s**, zero `EXC-NK] FATAL`, on the same COW-cloned q314 ATA medium as the<br>v02.27 baseline. Both ROM families reach Finder on that medium.<br><br>**What is true is narrower:** the `[GUEST-DATA-MMU] FATAL pc=000abcf8 ea=3f91c000 status=1 reject=1`<br>abort is **VM-ON ONLY**. `guest_dsi_live_route_authorized()` admits only v02.27/v02.28, and the path it<br>gates exists only **after the VM shadow publish**; a VM-off boot never reaches it.<br><br>**Process lesson — the general form of this error.** A result was reported as a property of **one<br>factor** (the ROM) when it was a property of a **pairing** (ROM x VM-state x medium). This has now<br>happened repeatedly; a sibling row records the same shape for the park disk. Standing rule and the<br>measured cells: `docs/newworld-boot/BOOT-PAIRING-MATRIX.md`. ⛔ Also note `NS_GUEST_DATA_MMU` is inert<br>**for production arming only** (`ppc_data_needs_canonical_dr1()` ORs in `production_active`) — it is<br>*not* globally inert; it has ~10 other live call sites. | FALSIFIED (2026-09-02) | docs/newworld-boot/BOOT-PAIRING-MATRIX.md |
| `1151-MISSING-EDGE-IS-THE-WALL` | **Claim:** an HTAB miss never becomes a guest DSI, so `PutPTE` never runs, so the four census<br>zeros follow — and restoring that edge is therefore the fix. Banked as *"THE THREE ZEROS ARE ONE<br>MISSING EDGE"* and *"the remedy is to REMOVE A SHORTCUT."*<br><br>**Built it. It works. The park does not move.** `NS_M18_HTAB_FAULT=1&#124;2` (default-off, post-publish<br>only, `816459df9`): `HashTableCreateCount` (`KDP+0xe94`) **0 -> 9** at level 1 and **0 -> 69** at<br>level 2, each **2/2**, with the chain traced instruction by instruction — DSI -> System table -> NK<br>opcode load under DR=1 -> `MemRetry` re-execute -> nested DSI -> **`PutPTE`** -> retry hits PTE -><br>guest resumes. Park unchanged: `$210=0008`, `[ATA] read=829`, ticks equal to control.<br>**Verdict: a real fidelity defect and a standing liability. NOT this wall.**<br><br>⛔ **The path we had all been citing was wrong.** `paged_mmu_live.h:57-66` is true text but not the<br>shortcut. The shortcut is `pml_translate()`'s **`!pml_in_nonidentity -> IDENTITY` default at<br>`paged_mmu_live.cpp:190`** plus the arena's unconditional `EMU_DIRECT` in `VmDataRealmClassify`.<br>**RAM has NO BAT at all on this machine**, so "not in a non-identity DBAT" is not "V=P".<br><br>**Two further claims died with it:** *"arena 68k code can NEVER take a DSI"* (it can, and did) and<br>*"demoted lanes are sand for a fault path"* (the chain ran entirely inside the demoted regime and<br>behaved architecturally on every traced event). Also: `NS_PPC_CANONICAL_ARENA_COMPLETED_ONLY` is a<br>**comment-only contract with zero behavioural consumers** — verified.<br><br>⚠ **The negative is SCOPED, not total.** Level 2 does not fault the packed band: **9.4M of 10.1M**<br>rerouted arena spans are claimed by `LOGICAL_DIRECT`/`EMU_DIRECT` before the walk, so System-heap<br>68k traffic still never consults the HTAB. Whether faulting *that* band moves the park is<br>**UNMEASURED**. Do not upgrade this row to "settled" until it is. | FALSIFIED by implementation (2026-09-03) | Structured record below. |
| `1151-DRAIN-RESIDUAL-12X` | **Claim:** the SIH drain does identical per-drain work at ~500x the wall time, and after<br>subtracting the standing ~41x lane demotion that leaves **~12x unexplained** — "attack why a drain<br>is slow."<br><br>**There is no residual and there is no slow drain.** Measured inside a single park run, host cost<br>per unit of guest work is **identical inside and outside a drain: 15,630 vs 15,426 ns/record,<br>1.013x.** A drain costs exactly what any other guest work costs.<br><br>**What is real is a phase change at the publish:** 72.8 ns/record pre-publish vs **15,619**<br>post-publish — **>=215x** (and ~1,435x per guest instruction, derived). The ~500x-per-drain and its<br>~12x residual were **artifacts of dividing a wall-clock duty cycle by an event count across a large<br>throughput change**. ⛔ **The "~41x demotion" baseline being subtracted everywhere is also wrong.**<br><br>Method, with zero code change and worth reusing: `[WATCH]` lines already carry `record #N`, so<br>wall-stamping the live `boot.log` gives every transition both a wall time and a host-load-immune<br>work count. The under-counting blind edge closes in the safe direction — post-publish yields 6.7x<br>*more* records per identical drain — so 215x is a **floor**.<br><br>⛔ **`MMIOBusLookup` is a PASSENGER.** Reproduced and revised UP to 46.7% (family 52.1%), but<br>removing it entirely buys at most **~1.9x of a 215x gap**. The driver is structural: ~88% of<br>post-publish CPU is `guest_instruction_jit_live_begin` + `ppc_jit_aarch64_compile_canonical` +<br>`_finalize` — a full `paged_mmu_walk_instruction`, an A64 compile, an `sys_icache_invalidate` and a<br>W^X toggle **per guest instruction, discarded.**<br><br>⛔ **"`MMIOBusLookup` is an exact 0 on the healthy control" — FALSIFIED.** That control was **idle**<br>(7.4% CPU, 88% `__semwait_signal`). A *busy* control — the park arm's own pre-publish phase — pays<br>**15.5%**. A hot `MMIOBusLookup` is not a park signature; the **ratio** is (11.3 -> 7,299 ns/record).<br><br>⛔ **"5,755 lock sets vs 5,754 clears" — FALSIFIED.** SIGTERM truncation; the next log line is<br>`[TERM-DUMP] SIGTERM received`. Not a stuck lock, and it closes that lane's blind edge 3.<br><br>⚠⚠ **SCOPE: >=215x slow is almost certainly NOT the wall, and must not become the new wall by<br>default.** Row `1151-WRONG-DURATION` established the park is **scale-invariant** (12.2x guest ticks<br>-> bit-identical state), and the terminal regime is **idle, not slow** (~230 68k instructions per<br>60 Hz tick for 160 s). This is a large, real emulator performance defect worth fixing on its own<br>merits — not a demonstrated cause of the park. ★ Neither target needs the park to reproduce. | FALSIFIED; the baseline was wrong too (2026-09-03) | Structured record below. |
| `1151-EE8E-NEVER-RETURNS` | **Claim:** the 68k frame `jsr ([ExpandMem+$26e])` at `0x5000ee8e` is entered **once** and never<br>returns — 4/4 streams, re-test/exit sites `0x5000eeba`/`eebc`/`eebe` = 0.<br><br>**It returns.** Issued **6,886** times on the park arm, and the last one went out and came back in<br>~1 us, 5 ms before teardown, captured as an ordered wall-clocked ring:<br>`r24=0x5000ee90` (t=177.811960) -> `0x5000ee92`, the return address (t=177.811961) -> `0x5000ee94`.<br>Balances: `st.b $2fa` 5,876 vs `clr.b` 5,875; path entry 24,893 vs `rte` 24,892 — **exactly one<br>frame outstanding at SIGTERM**, the one live in the ring. No accumulation. **Positive control**<br>(VM-off Finder arm): pre-jsr 52,515 and post-jsr 52,515, exactly equal.<br><br>★★★ **The artifact was reproduced BY CONSTRUCTION** — the clearest demonstration of lane blindness<br>in this investigation. With only the legacy-JIT sites the observation window **goes silent at<br>t=2.507 s of a 178 s run**; adding **one** interp-lane site carries it to **t=177.812 s**. On the<br>control the legacy-only view already covered the whole run, so **the blindness is a property of the<br>park arm**. That is why one lane read a live routine as terminal.<br><br>⛔ **The coordinator's own adjudication of this dispute is also FALSIFIED.** It held that "the 68k<br>issues the `jsr` once, thereafter the guard correctly skips, and the callee's 5,663 entries arrive<br>by the other route." The guard **cycles** 5,876/5,875. The synthesis was right that the two lanes<br>were not in simple conflict and **wrong about the mechanism** — the truth is simpler: one<br>instrument was blind.<br><br>⛔ **`$2fa = 0xff` at 132 consecutive 1 Hz samples is NOT persistence** — it is a **94.6% duty cycle<br>at ~33 cycles/s**. The same correction applies to the SIH lane's §16 duty-cycle argument, and<br>`0x5000eeba`/`eebc` are **175/175**, not 0.<br><br>⚠ **This removes a candidate wall; it does not move the wall** (`[ATA] read=829`, no `[READY]`,<br>3/3). It corroborates `1151-DRAIN-RESIDUAL-12X`'s >=215x post-publish slowdown as the standing<br>explanation for the throughput collapse. ⚠ Per-PC counts remain **lower bounds**: the verdict rests<br>on **order**, on **balance between two sites in one routine**, and on an in-run **witness** — never<br>on an absolute count or a zero. ⚠ Why the legacy-JIT sites go dark at t~2.5 s is **unexplained**,<br>and that is *earlier* than the publish landmark; no causal claim is made. | FALSIFIED, and the artifact reproduced by construction (2026-09-03) | Structured record below. |
| `1151-MMIO-SHARE-46-PERCENT` | **Claim:** `MMIOBusLookup` is **46.7%** of parked CPU (family 52.1%), so eliminating it is worth<br>~1.9x of the post-publish gap.<br><br>**The share was measured before the canonical translation cache landed in the same profile.** With<br>`NS_IJIT_CACHE=1` the family is **29.92%**, not 46.7%. The span-at-a-time fix then takes it to<br>**9.62%** — about two thirds of the *live* base, or **~1.29x whole-lane by Amdahl**.<br>★ **General lesson: re-measure a share after a sibling lands in the same profile.** A stale<br>denominator silently inflates or deflates every prize estimate derived from it.<br><br>⚠ **Two speedup figures disagree and were deliberately not reconciled:** 1.29x (profile share) vs<br>1.80x (`NS_IJIT_STATS` pair), whose own `__thread_selfusage` was **42.9%/25.4%** of the two arms.<br>**1.29x is the honest figure; 1.80x is an instrumented upper bound.**<br><br>⛔ **`make bench` cannot serve as the baseline harness for this path** — `rom-harness.cpp:205-212`<br>stubs the entire MMIO bus (`mmio_bus_active = false`, no-op read/write) and never links<br>`mmio_bus.cpp`. A "no change" result from it would have been a non-measurement.<br><br>**What the per-byte structure actually guaranteed: nothing that dispatch depends on.** Every<br>per-byte `MMIOBusLookup` call is a **pure ownership query** against the static registry — it reads<br>`regions[]` and touches no device. **No region ever saw a per-byte transaction**, so none needed<br>per-byte dispatch preserved; device work is still exactly one `region_read`/`region_write` per<br>architectural access.<br><br>⚠ Behaviour change in **both** modes, recorded rather than hidden: `MMIOBusSpanIntersects` and<br>`MMIOApertureSpanInRange` now return **true** for a span wrapping past 2^32, where the old loops<br>wrapped and scanned. Conservative for a bypass guard and unreachable at the widths in use. | STALE, and a baseline tool falsified (2026-09-03) | Structured record below. |
| `1151-HOST-TICK-JITTER-IS-THE-COUPLING` | **Claim:** the solo-vs-concurrent `StartVM` effect above is carried by **host timer jitter** — the<br>60 Hz tick arriving late, or being dropped, because another emulator is competing for the host.<br>This was the natural mechanism to propose: two emulators have private COW disks and separate<br>address spaces, so they are isolated in memory and on disk but **not in time**, and<br>`tick_func()` (`main_unix.cpp`) is a plain pthread sleeping to a deadline that drives the guest's<br>VBL, its `Ticks` rider, the DEC re-kick and the host EXT source.<br><br>**Leg 1 — the channel is EMPTY, organically.** `[TICK-HEALTH]` (new, always-on, exit-time receipt)<br>measures each wake-up against the thread's own intended deadline and, for the first time, counts<br>the schedule **resyncs** — the `next = GetTicks_usec()` reset that `tick_func` performs after<br>falling more than a whole period behind, which previously left a dropped tick with **no witness<br>anywhere**. Across every boot this lane ran, at 3 and at 6 live emulators on a 10-core host:<br>**`resyncs = 0` and `>16 ms = 0`, every run.** Not one tick was ever dropped or arrived a whole<br>period late. Mean lateness moves only 1.65 ms -> 1.81 ms with load, and is **not monotone** in<br>emulator count — the dominant term is our own CPU thread competing with our own tick thread inside<br>one process.<br><br>**Leg 2 — a stimulus 59x worse than anything organic does NOT move the endpoint.**<br>`NS_TICK_LATE_INJECT_US=50000` (new, DEFAULT-OFF, arming-receipted) makes the tick late on purpose.<br>Measured on the park arm: mean lateness **1.66 ms -> 97.5 ms** (59x), max **157 ms**, **every** tick<br>late by more than a period, **every** tick dropping the schedule, and the guest's VBL cadence<br>falling **60 Hz -> 17.5 Hz**. `blocks_per_s` and `cpu_per_wall` are unchanged, so the rate channel<br>is untouched by construction. **`StartVM` completed anyway**, scored on the two non-perturbing<br>witnesses (`[PTCH420-SIZE] phys 0x7c20 -> 0x6ba0`, `A7` post-latch max) with the band ring agreeing:<br>**`on` 4/4 and `off` 4/4** in an interleaved,<br>serial, 8-boot A/B, with the SAME endpoint values in all eight runs (`phys=0x6ba0`,<br>`A7 max-latch=+498`, band `hits=77` ending `0x002d18ea`, `hash=f459f486`, `FATAL=0`). Fisher<br>`p = 1.0`. The injected arm delivered the guest **2600-2628** VBLs where the control delivered<br>**8954-8968**. ★ This also extends `1151-WRONG-DURATION` onto a new axis: that row showed the park<br>invariant to `NS_TIME_SCALE`, which inflates the guest *clock* at a true 60 Hz *cadence*; this<br>changes the **cadence** by 3.4x and the park is invariant to that too.<br><br>**Leg 3 — an independent, code-free stimulus drives the cadence 11.3x down, same answer.** Three<br>boots under `taskpolicy -c background` (background QoS, which macOS implements partly as timer<br>coalescing): **170-174 ms mean lateness, `resyncs` on ~99% of wake-ups, and the guest's VBL cadence<br>falling to 5.3 Hz**. `StartVM` completed **3/3**, byte-identical endpoint. **Across all 11 boots of<br>that lane, on three tick-delivery regimes (60 Hz, 17.5 Hz, 5.3 Hz), completion is 11/11.**<br><br>⛔ **So the jitter channel is not merely small here — it is absent, and it is inert at 59x.** This<br>does **not** falsify the 11/14 vs 0/8 association itself (that row's own pre-registered falsifier, a<br>randomised interleaved block, is still unrun). It removes one proposed mechanism.<br>⚠ **The RATE channel is NOT closed by this lane** — it is neither measured nor excluded here. The<br>`taskpolicy` arm was proposed as a rate stimulus and the receipt showed it is not one for this<br>workload (`blocks_per_s` fell ~5%, `cpu_per_wall` 1.026 -> 0.985); isolating rate would need<br>something that starves the CPU thread without touching timer delivery, which does not exist yet.<br>★ **The row above does supply a prior negative for it:** its witness counts **109.6-111.6M 68k hook<br>calls in every run, concurrent and solo alike** — i.e. the guest did the same amount of work in<br>both arms, which is a prior negative against the RATE channel. Between the two,<br>**the timing-coupling explanation for that association currently has no surviving mechanism.**<br>⚠ Scope: this is measured on the NewWorld 9.0.1 ROM x VM-ON x `target-921-classic-hfs.dsk` x<br>`heavy-finder-v0227` park, on a 4P+6E 10-core host. It says nothing about a host loaded far past<br>what this lane could create — `cpu_per_wall` never fell below 1.0 in any arm. Deep doc:<br>[`docs/newworld-boot/I1151-TIMING-HEALTH.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-TIMING-HEALTH.md).<br><br>⚠ **ANNOTATED 2026-09-16 (pointer, not a reopen):** [#1608](https://github.com/khawkins98/NewSheep/issues/1608)'s SIGSTOP throttle is a stimulus past this row's stated scope (`cpu_per_wall` never below 1.0). See the 2026-09-16 annotation on `1151-WRONG-DURATION`. | FALSIFIED (measured, two legs, 2026-09-03) | Structured record below. |
| `1166-COMPLETION-TRACKS-MEASURED-THROUGHPUT` | **Claim:** `StartVM` completion on the [#1151](https://github.com/khawkins98/NewSheep/issues/1151) NewWorld VM-on park is a function of the guest's<br>**throughput**, as measured by `[RATE-HEALTH]`. This was the leading surviving mediator in [#1166](https://github.com/khawkins98/NewSheep/issues/1166) —<br>the observer recipe, throughput truncation, tick jitter/cadence and the latch shift are all dead,<br>and the rate channel was recorded there as *"neither measured nor excluded"*.<br><br>**Pre-registered before any boot** (`docs/archive/2026-09/newworld-boot/I1166-RATE-DOSE-DATA/PREREG.md`, commit `6b35d72e6`, plus three<br>amendments/stages each committed before the boots they govern): the four [#1151](https://github.com/khawkins98/NewSheep/issues/1151) perf gates as the<br>dose knob, five combinations chosen from the chain's source-read dependency structure, n = 6 per<br>point, interleaved, the non-perturbing W1/W2 witnesses, `NS_M18_REACH` never armed, and a decision<br>rule fixed in advance. **One binary (`md5 c91cafd649a7d05d4c516d6ab605c8d7`), gate state the only<br>difference, gate state quoted from each run's own `armed=` banner.**<br><br>**FALSIFIED, two ways.**<br><br>1. **The dose does not predict the outcome.** `bps_active` spans **1.93x** (10.4M-19.8M) across<br>   every point with **no** relationship to completion: pooled completing-vs-non-completing<br>   Mann-Whitney **`p = 0.938`**, every adjacent pair of dose points **`p > 0.48`**, and the<br>   **highest-rate all-off run FAILED while lower-rate runs completed**. Stage 1: all-off **0/6**,<br>   the other four points **6/6 each** (`p = 0.00108` each) — a flipped outcome at an<br>   indistinguishable dose.<br>2. **⛔ AND THE SENSOR CANNOT SEE THIS ARM AT ALL, which is why.** `SheepGuestWorkBlocks()` sums ten<br>   diag-region counters; the guest **leaves those lanes at ~5 s** when it enters the arena.<br>   `cum_blocks` freezes and **142 of 147** one-second windows read a **hard zero** while<br>   `cpu_per_wall` holds at **~1.03** and `[FRAMEW] WITNESS` counts **1,367,959,820** hook calls out<br>   to **t = 147.963 s**. Both arms then do the **same counted work** over the **same fixed run<br>   length**, so `overall_blocks_per_s` is **pinned near 5.2e5 regardless of guest speed** — it read<br>   **521,022 vs 512,824 (1.6 % apart)** for arms whose real speed differed **22 %**.<br><br>⚠ **WHAT IS NOT FALSIFIED, AND THE DISTINCTION IS THE POINT.** *Rate* is not dead — **rate as this<br>tree measures it** is. On a **continuous** endpoint (**dwell**: `[FRAMEW] LATCH` to the worker's<br>`rts`) the gates are a **clean monotone ladder over 2,080x**: `NS_IJIT_CACHE` alone **0.43 s**,<br>`NS_MMIO_SPAN_HULL` alone **2.41 s**, `NS_GDM_SPAN_ONCE` alone **3.60 s**, `NS_MMIO_SPAN_FAST`<br>alone **4.41 s**, all four on **0.125 s**, all four off **bimodal**. **All four gates are<br>individually sufficient**, `NS_IJIT_CACHE` dominant by 5-10x, for the **same guest work**<br>(`band_hits` 77-80, terminal record `0x002d18ea`, in all **38** runs reaching it). Same trajectory<br>in different time **is** a rate. A pre-registered duration arm settles what remained: given **450 s**<br>instead of 150 s the all-off configuration completes **5/5** (against `2/12` at 150 s, one-sided<br>Fisher **`p = 0.0034`**) with dwell **8.4-131.0 s** against the all-on control's **0.06 s** —<br>**all-off is SLOW, not broken**, and binary "completion" is this continuum **censored by the<br>observation window**. That ladder lives in the **arena phase**, which **no counter in this tree<br>measures**, so the rate is inferred from a time and an invariant trajectory rather than read off an<br>instrument — building that counter is the named next step.<br><br>⚠ **A truncation this exposes, which reaches beyond this lane:** the all-off dwells visible at 150 s<br>were **10.6 and 14.3 s**, the only ones that fit; the untruncated 450 s sample is<br>**8.4 / 15.3 / 30.3 / 104.9 / 131.0 s**. **Any statistic taken from completing runs near this<br>park's window edge is biased fast.**<br><br>⚠ **Scope.** One arm: v02.27 x VM-ON x `target-921-classic-hfs.dsk` x 9.2.1 x `--clone-ata`.<br>**All runs are the `0,0,0,0` gates-present-and-forced-off configuration, banner-verified per run —<br>NOT the older `no-banner` binary**, which [#1166](https://github.com/khawkins98/NewSheep/issues/1166) records as a different arm that behaves differently.<br>`bps_active` ends near the latch, so it is only mostly pre-outcome, and the pre-registered<br>contamination control could not run (no point had both outcomes at n = 6). Deep doc:<br>[`docs/newworld-boot/I1166-RATE-DOSE-RESPONSE.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1166-RATE-DOSE-RESPONSE.md). | FALSIFIED (pre-registered, 64 boots, 2026-09-04) | Structured record below. |
| `1151-CB486-HANGS` | **Claim:** `0x002cb486`, entered by the second `jsr` at `0x002d185a` and not returned, is where the<br>foreground stops.<br><br>**`0x002cb486` is the 68k VM Manager's `HoldMemory`-class page-hold entry** (live disassembly,<br>1568/1568 cells MEASURED), and its caller `0x002d13ce` is the VM Manager's **startup** routine,<br>which publishes its globals at low memory `$B78`. **Call #1 holds the VM module's own code; call #2<br>holds its own globals block — ONE PAGE.** Both `flag=1`, counters-only. **Call #2 is the smaller, so<br>its arithmetic is a single 16-bit increment: nothing in `0x002cb486` can hang for a one-page hold.**<br><br>⛔ **"Entered and never returns" was never even tested.** Its only evidence was `r24=0x002d185e`,<br>which by the DR's **word+2 convention** is the **extension word of the `jsr`**, not entry to the<br>callee. In-run control: `SPLIT=0x002cb486-0x002cb48a` gives FOREGROUND n=0 / **DEEP n=10-12**, last<br>at t=122.1 s, and the band ring catches HoldMemory's epilogue **and its `rts`**. **The routine<br>works.**<br><br>★ **Replacement candidate, with a falsifier** — ⛔ **the falsifier was RUN and the candidate is<br>CLEARED (2026-09-03), and this row's `FOREGROUND n=0` evidence is a `TOP=64` threshold artifact; see<br>the correction under `1151-NEVER-RESUMED` and `docs/archive/2026-11/newworld-boot/I1151-REGION-WALK-CLEARED.md`.**<br>Band `0x002cadb2-0x002cae20` run solo is hot and then goes SILENT (1,167/1,227/1,221/1,221 deduped<br>transitions, last at t=25.5-47.7 s of ~148 s runs, ring tail = the walk's own exit path), and<br>`0x002cb486` is entered **from the FOREGROUND** and returns, three times. **No unbounded construct<br>remains on the path; the wall is downstream of the VM-startup chain.** Original text follows.<br>`0x002cadb2` is a **bare linked-list walk over the<br>region list with no iteration cap**, and the two calls take **different branches** of it. It is the<br>only unbounded construct on call #2's path **and it runs BEFORE the IPL-7 raise** — so a stall there<br>is consistent with deep interrupts continuing for 120 s, **which an IPL-7 stall inside `0x002cb418`<br>would not be.** Falsifier: band `0x002cadb2-0x002cae20` on a run that reaches `0x002d185a`.<br><br>★ **Two tooling traps:** the **`@twi-trap` `NS_M18_PAGED_READ` dump is not the code** (1567/1568<br>cells differ from `@atexit`) — disassembling it would have produced a **fabricated routine**; and<br>**capstone `CS_ARCH_M68K` invents an instruction at a truncated buffer end**. | FALSIFIED, and a replacement candidate named (2026-09-03) | docs/archive/2026-11/newworld-boot/I1151-REGION-WALK-CLEARED.md |
| `1634-TIME-COST-IS-ATA-PIO` | The VM-on paging job's wall-clock cost is ATA PIO device work<br><br>Refutation / closure evidence: Profile: `__findenv_locked` (uncached `getenv("NS_CHRP_ACCESS_LEDGER")`) is ~66% of the CPU thread; `AtaRead` 11 samples (<0.1%). [#1634](https://github.com/khawkins98/NewSheep/issues/1634#issuecomment-5707625807) | CLOSED / REFUTED | Structured record below. |
| `1620-21-PAGE-INS-THEN-FIXED-STOP` | On the [#1620](https://github.com/khawkins98/NewSheep/issues/1620) EDP-redirect arm the guest pager stops at a fixed point after 21 page-ins<br><br>Refutation / closure evidence: T6 lean arm paged ~38 s earlier and went past 21 (REFUSED 1,960 vs 1,768), with no 60 s quiet stretch. [#1620 T6](https://github.com/khawkins98/NewSheep/issues/1620#issuecomment-5707058520) | WITHDRAWN (timing plus cap) | Structured record below. |
| `1621-68K-TOLD-RAM-EXTENDS-INTO-NK-CARVE` | Our memory map tells the 68k side that RAM extends into the NanoKernel carve, so the `[$378]` list is legitimately placed at phys `0x0fffbd40`<br><br>Refutation / closure evidence: Static, 26 RAM dumps: `$1EF8`=`0fc00000` on every arm; `MemTop=10000000` is written by ptch 420 as the VM logical top after StartVM. Scope: low-mem cells only; same-ROM QEMU reads `$1EF8`=`0fa23000` (layout difference open). [#1621](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5708468393), [PM check](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5708476725) | CLOSED / REFUTED | Structured record below. |
| `1620-OPTION-A-FOUR-PAGE-SHARE-IS-FAITHFUL` | Option A (a 16 KiB host share of forge `0x68ffc000-0x68ffffff` onto the live EmulatorData/KDP pages) is faithful to hardware<br><br>Refutation / closure evidence: QEMU oracle run 3: logical `68ffc000`/`68ffd000` do not translate in emulator context (23/23 `all4_contiguous=no`). [#1620 oracle](https://github.com/khawkins98/NewSheep/issues/1620#issuecomment-5705387994), [decision](https://github.com/khawkins98/NewSheep/issues/1620#issuecomment-5705432434) | CLOSED / REFUTED | Structured record below. |
| `1620-VM-DATA-IRP-DIRECT-IS-RUNTIME-PRECEDENT` | `VM_DATA_IRP_DIRECT` is a working runtime aperture redirect that option D can copy<br><br>Refutation / closure evidence: Grep: `VM_DATA_IRP_DIRECT` and `translated_address` appear only in `vm_data_realm.*`, `vm_irp_aperture.*` and unit tests; no runtime consumer. [#1620](https://github.com/khawkins98/NewSheep/issues/1620#issuecomment-5705405375) | CLOSED / WITHDRAWN | Structured record below. |
| `1621-HTAB-FAULT-3-IS-NO-CODE-WIDENED-P1` | `NS_M18_HTAB_FAULT=3` is a no-new-code stand-in for a widened [#1621](https://github.com/khawkins98/NewSheep/issues/1621) P1 on the P1+P2 stack<br><br>Refutation / closure evidence: T13: 0 post-publish `$FE06` calls, sel 7 = 0, SIGABRT `[GUEST-DATA-MMU] FATAL pc=00f14758 ea=6806d444` (descriptive: the C13 window rule voids a T13 verdict). `$AF0` `000b` = dsMiscErr. [#1621 T13](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5708850399), [correction](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5709129500). Amended 2026-09-17: [#1642](https://github.com/khawkins98/NewSheep/issues/1642) A4f hit the same FATAL without the HTAB-fault gate, so the FATAL is not level 3's signature; the closure stands. [A4 diag](https://github.com/khawkins98/NewSheep/pull/1642#issuecomment-5711723904) | CLOSED / REFUTED | Structured record below. |
| `1621-BANK0-FLOOR-FIXES-RING-COLLISION` | Lowering the [#1609](https://github.com/khawkins98/NewSheep/issues/1609) reroute floor to the Bank0 top `0x0fc00000` fixes the `[$378]` ring collision at phys `0x0fffbd40`<br><br>Refutation / closure evidence: T14: ring still broken at `0fffbd40` byte-identically, route and bomb still happen. W2a: the NK MemRetry store leaf `00f15eb8` re-does the faulted store flat. [T14](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5709194709), [W2](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5709845736), [PM check](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5709854621). Mechanism amended 2026-09-17: first-level DSI re-executes in the FDP leaf and returns to pc+4; paging needs a nested DSI our flat native lane never raises (mini-M3 T). [Fable](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5711782536), [mini-M3](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5712090718) | CLOSED / REFUTED | Structured record below. |
| `1621-VSID-300000-IS-SR0-LOW-RAM` | The VSID `0x300000` PTEs (including the one at `0fffbd40`) are SR0 low-RAM pages `f7ee`-`fef8`<br><br>Refutation / closure evidence: W2a event #18 `ea 3fef5000 -> pa 083fa000`; NK FlatPageList row `0x3fef5` is InHTAB -> PTE@`0fffbd40`. VSID = segment<<20 (segment 3). [reflection #3](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5710139902), [static checks](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5710285724) | CLOSED / REFUTED | Structured record below. |
| `1621-ROUTE1-DAR-0005F560-IS-WRONG` | `route#1 ea=98000053` is paired with a wrong DSI DAR `0005f560`, so the bomb may come from our route's DAR<br><br>Refutation / closure evidence: Source: the route's own DSI is delivered by the `execute_loadstore` scalar branch with no receipt hook; `0005f560` is credited from the next macro-path DSI; `prepare_fault` rejects any DAR != request EA. [static checks](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5710285724) | CLOSED / REFUTED | Structured record below. |
| `1621-PROVIDER-PAGE-REFUSED-IS-PAGING-SIGNAL` | The `[NW-VM-PROVIDER-PAGE] REFUSED` count signals guest paging progress or paging failure<br><br>Refutation / closure evidence: It is our ptch 420 provider seam and a no-op when `RAMBase==0`, which is why it equals sel 7. [reflection #3](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5710139902) | CLOSED / REFUTED | Structured record below. |
| `1621-BAND-DSIS-ARE-A-PAGER-FAILURE` | The ~753k post-publish band DSIs with 0 page-ins on the T14/W2a floor arm show the guest VM pager failing or refusing to page the band<br><br>Refutation / closure evidence: the pager is never asked. A first-level NK DSI re-executes the access in an FDP/MemRetry leaf with DR on and returns to pc+4 (W2a: 753,484 of 753,484 resume at pc+4, 0 completions); paging needs a nested DSI inside the leaf, which our native lane never raises because it serves `[0,RAMSize)` flat. Forcing the leaf PCs to the canonical route (mini-M3 T) produced 1,022 nested DSIs to `00f135a0`, sel 5 = 1,022 and KDP Create +2,172 = sel 7. [W2](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5709845736), [Fable](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5711782536), [mini-M3](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5712090718), [PM check](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5712100980) | CLOSED / REFUTED (mechanism VERIFIED inside mini-M3 T; its control is VOID) | Structured record below. |
| `1639-RUNDIAGS-IS-THE-M3-BAND-BASE` | Letting ROM RunDiags run (`NS_ROM_RUN_DIAGS`) is a prerequisite base for [#1621](https://github.com/khawkins98/NewSheep/issues/1621) M3-band, because its `$1EF8 = 0fa23000` layout removes the unmapped-band bomb<br><br>Refutation / closure evidence: VM-on 3C vs 3T (same binary, n=1): sel 7 = 1,591 / 1,591, SDR1 `0fe0001f` both, screen PARK both, no crash either arm. A band exclusion (translate `[0fc00000,10000000)`, leave `[0fa23000,0fc00000)` flat with a counter) addresses the same unmapped range without RunDiags. [3C/3T](https://github.com/khawkins98/NewSheep/issues/1639#issuecomment-5713514319), [re-scope](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5716476008) | CLOSED / WITHDRAWN | Structured record below. |

| `1653-CONFIGURED-PAGES-IS-NOT-LOGICAL-SPACE` | **THE WRONG-FIELD BOUND.** `ns_apr_extension_end()` latched `VMGlobals+$00` and used it as **the end of the guest's logical address space**. `VMGlobals+$00` is **configured / backing-store pages** (`0x10900` = 265 MiB). The end of logical space is `VMGlobals+$17c` = `0x3fef9` pages (~1 GiB), corroborated by `KDP+0x6a8 VMLogicalPages = 0x3ff00`. **Two different NanoKernel concepts that both look like "a size in pages".**<br><br>**Cost: weeks.** Guest accesses above the wrong bound were served **flat**, discarding valid translations. A host SIGSEGV at `ea 0x44003f8c2b30` was taken on a page that **had a live PTE** (VSID `0x300000`, RPN `087fc000`, R=1; 1,862 valid segment-3 PTEs) — re-walked by **three independent implementations**, byte-identical. The campaign chased it as a paging failure, a region-enumeration problem and a candidate general-MMU rewrite before the bound was questioned.<br><br>**Fix:** bound on the logical extent (`NS_M18_APR_EXT_BOUND=logical`; measured on draft PR [#1658](https://github.com/khawkins98/NewSheep/issues/1658), which closed unmerged — the code that merged is PR [#1674](https://github.com/khawkins98/NewSheep/issues/1674) / `57cfd3611`, and PR [#1932](https://github.com/khawkins98/NewSheep/issues/1932) made it the default, provenance corrected 2026-09-23). Host SIGSEGV **6/6 -> 0/2 pairs**, arm then runs the full 331 s schedule, `1151-GATE-PERTURBS-INTERRUPTS` does **not** re-arm. **`logical` is the default since [#1883](https://github.com/khawkins98/NewSheep/issues/1883) Z6**; `NS_M18_APR_EXT_BOUND=configured` is a temporary opt-out that restores the wrong field. The selector only changes behaviour while `NS_M18_ARENA_PAST_RAM_FAULT` is armed. ⚠ **Updated 2026-09-24:** that gate is **default-on since PR [#1962](https://github.com/khawkins98/NewSheep/issues/1962)** ([#1883](https://github.com/khawkins98/NewSheep/issues/1883); `=0` is a temporary opt-out) and acts only after the NewWorld VM-shadow publish, so the logical bound is live by default on VM-on (the [#1962](https://github.com/khawkins98/NewSheep/issues/1962) `def` arm latched `extension_end=3fef9000 … source=default`, n=1, [result](https://github.com/khawkins98/NewSheep/issues/1883#issuecomment-5801286598)). This row said "still default-off" until then.<br><br>⛔ **PROVENANCE DEMOTED 2026-09-19 — the annotation below rests entirely on K2, which was NOT canonically gated.** K2's evidence directory carries a **private `bootgate.sh`** (the pattern `HOW-WE-WORK.md` forbids), its `K2-loadgate.log` has **zero** `[LOADGATE] verdict=` lines, and `K2-host-before.txt` records **`load5 8.90`** — more than double the canonical threshold. `ns-loadgate.sh`'s own WHY block names K2 as a run the gate is strict enough to refuse. **So the 365 s host-SIGSEGV counter-example is SUSPECTED / ungated-host, not VERIFIED**, and the claim it withdrew — "no host fault within 330 s" — may still be live. Re-measure on a canonically-gated 365 s run before treating either as settled.

⚠ **SCOPE ANNOTATION 2026-09-18 (Rule 1, not a reopen).** That outcome is measured **within a 331 s window**. A **365 s** run of the same configuration took a host `SIGSEGV ea 0x440048ab03c0` in `ppc_data_read_2` (`i1653-converge-20260918/K2`), so **"host SIGSEGV gone" is window-scoped, not unqualified**. That fault is a **different producer** — a relocation applier at `0x0068b740` following a `JMP.L` island, whose pointer came from a 32-byte scribble over live 68k code at `[0x00674ee0,0x00674f00)` — and `0x48ab03c0` has **no valid PTE** (segment 4 is empty in the whole HTAB), so unlike `0x3f8c2b30` there is **no discarded translation** and this row's mechanism does not extend to it. ⚠ Separately, the **downstream** selector counts behind this fix are load-dependent and did not reproduce at high host load ([#1608](https://github.com/khawkins98/NewSheep/issues/1608)); the **primary SIGSEGV claim above held on every arm**. | **CONFIRMED defect, ours; fix measured at n=2, SIGSEGV outcome scoped to 331 s** | Structured record below. |
| `1691-HLE-FLAT-ACCESSORS-IGNORE-THE-MMU` | **THE SAME MISTAKE ONE LAYER UP.** `Read/WriteMacInt*` compute `NATMEM_OFFSET + guest_addr` and dereference, with **no MMU translation**. They are correct only while every guest pointer handed to HLE code lies inside `[RAMBase, RAMBase+RAMSize)`. **Guest VM-on destroys that precondition**: `VMLogicalPages = 0x3ff00` (~1 GiB) while `RAMSize = 0x10000000` (256 MiB), so a *legitimate, mapped* logical pointer can sit far above RAM.<br><br>**Proven instance ([#1691](https://github.com/khawkins98/NewSheep/issues/1691)), the terminal wall of every VM-on run that reaches a settled Finder, 3/3 byte-identical:** `SIGSEGV ea 0x4000102d5ec0` in `ExtFSComm` (`extfs.cpp:778`, `case ffsGetIconMessage` — the Finder asking for our ExtFS volume's desktop icon, which is why it fires only *after* `[READY]`). ★ **The out-of-RAM pointer is `iconBufferPtr`, not `paramBlock`** — `paramBlock = 0x0f432e98` is *inside* RAM; the `FSMGetIconRec` it points at supplies `iconBufferPtr = 0x102d5e00` (`requestSize=256`, `iconType=kLargeIcon`), and `0x102d5e00 + 0xc0` is the fault EA exactly. So the dangerous pattern is precisely **a guest pointer read *out of* guest memory and then dereferenced flat**, and the access is a **256-byte WRITE** (clang inlined the memcpy; `+0xfc` is its first `str q0`). **No bytes landed** — the target differs from `ExtFSIcon` in all three images, so this instance corrupted nothing. `RAMBase=00000000`, `RAMSize=10000000`, so the address is **2.96 MiB past the end of the NATMEM mapping**. ★ **A valid PTE exists** — PTEG `0x0fe0b540` slot 0, `w0=88000000 w1=089a2192`, VSID `0x100000`, RPN `0x089a2000`, **R=1 and C=1**, PP=2 — re-derived independently from all three retained exit images and confirmed by the NK FlatPageList through a separate path. The correct physical address `0x089a2ec0` is resident and holds real data. **A translation we held, and ignored.**<br><br>**Same *shape* as `1653-CONFIGURED-PAGES-IS-NOT-LOGICAL-SPACE`, different *layer*:** that one was the CPU serving path bounded by the wrong field; this one is HLE host code that never consults the MMU at all. Unlike `0x48ab03c0` (no PTE to discard), this one had a live mapping.<br><br>★ **The actionable subclass is ~10 logical sites, not 1,826.** ⛔ **Both counts in this paragraph are WITHDRAWN** (2026-09-19, `1695-GREP-R-DOES-NOT-FOLLOW-SYMLINKS` below): `grep -r` did not follow the `SheepShaver/src` → `shared/` symlinks; the corrected figure is **>=47 logical sites in 14 files, a FLOOR**. The site list that follows is the pre-correction list, kept as the historical record. (⚠ This headline read "11 sites" until 2026-09-19 and matched neither of the two numbers in its own paragraph; [#1695](https://github.com/khawkins98/NewSheep/issues/1695)'s body was corrected the same day to ~10 logical sites in 4 files, 12 line citations.) Grepping every `Read/WriteMacInt*` gives 1,826 across 23 files, but the dangerous pattern — a guest pointer *read out of guest memory* then dereferenced flat, usually with a multi-byte copy — occurs at **~10 logical sites in 4 files (12 line citations; `video.cpp` 1170/1171 and 1174/1175 are memcmp/memcpy pairs on one pointer)**: `video.cpp` 1170/1171/1174/1175 (cursor), `emul_op.cpp` 1804/1826/1830/1835/2167 (ADB, Scrap, SCSI), `gfxaccel.cpp` 163/277, and `shared/extfs.cpp` 778 (⚠ `SheepShaver/src/extfs.cpp` is a SYMLINK to it; cite the real file). Direct sites (`base + field`, `r->a[7] + 8`) are under our control or on the 68k stack and are far less exposed. ⚠ **1,826 is EXPOSURE, not defect count** — reachability with an above-`RAMSize` pointer is **UNMEASURED per site**, and counting call sites from a file is exactly the proxy-for-behaviour trap this ledger exists to catch. ⛔ **The originally proposed predicate `guest_addr >= RAMSize` is FALSIFIED and must not be built:** `ROM_BASE = 0x50000000` and the SheepMem thunk window sit above `RAMSize` by design, so every ROM read and every `SheepVar` access would trip it — a flood of false positives and an unreadable denominator. The correct predicate is **"no host backing"**, for which `vm_instruction_realm.h` already declares `ram_base`/`ram_size`/`rom_area_size`/`host_thunk_base`/`host_thunk_size`.<br><br>⚠ **NARROWED 2026-09-19, not discharged — and the difference matters.** This row read *"NOT established: that the PTE existed at fault time — the dumps are written at exit"*, and *"the VSID comes from the NK FlatPageList rather than `SR1`, so a different NK address space at fault time would make `0x089a2000` the wrong frame"*. A live architectural walk now exists: `[EXTFS-ICON] buf=102d5e00 len=256 verdict=REFUSED reason=no-translation pa=089a2e00 arch=1`, taken **at the call site**, against the **live** segment registers, with `0x089a2e00` = RPN `0x089a2000` + `0xe00` — byte-exact against all three exit dumps. ⛔ **But it is NOT a fault-time observation, and an earlier draft of this row said it was.** The walk ran on the **gate-ARMED** arm, on which **no fault occurred**; the arm that actually faulted (`E`) took no walk at all. So the correct reading is: **VERIFIED at call time on the armed arm; fault-time identity SUSPECTED by construction.** That is much stronger than an exit image and weaker than the thing the row originally asked for. ⚠ Scope: this address only, **n=1**, on a **[#1703](https://github.com/khawkins98/NewSheep/issues/1703) binary** whose instrument was **not in the tree when this was written**; ⚠ [#1703](https://github.com/khawkins98/NewSheep/issues/1703) merged 2026-09-19 (`bbae5784a`) and `NS_M18_HLE_GUEST_BUFFER_XLATE` is now in the tree, default-OFF — the n=1 and the address scope are unchanged. (⚠ UPDATED 2026-09-23: default-**ON** since PR [#1934](https://github.com/khawkins98/NewSheep/issues/1934) ([#1883](https://github.com/khawkins98/NewSheep/issues/1883)); `=0` is a temporary opt-out. So on current main this site is REFUSED by default rather than served flat; the n=1 and the address scope above are still unchanged.) ⚠ Also note what the walk is not: `paged_mmu_translate_access()` consults **no PP bits** and mutates **no PTE R/C** (`SheepShaver/src/machine/paged_mmu.cpp`), and `paged_mmu.h` says of the result verbatim *"This is evidence, not permission to access `pa`"* — it is not a serving or authorisation route. ⚠ Still unmeasured: whether disabling ExtFS lets the run survive — although the **refusal** path now has a matched pair one env apart, `D` (armed) surviving ~460 s past `[READY]` and ended by our own 900 s timeout against `E` (unarmed) dying ~51 s past it.<br><br>⛔ **Two items previously listed here are CLOSED and have been struck** (same day, same commit chain — a correction has to walk its own row): *which* access faults is the inlined memcpy's **first `str q0`**, by `otool -tV` disassembly, and the **guest 68k caller PC is `0x006bcdc0`** (`addresses.tsv`). The `pc 6806d764` in the fatal block is the **PPC-side arena EmulOp trampoline**, not the guest caller, and naming it as the caller was the confusion. **This does NOT close [#1621](https://github.com/khawkins98/NewSheep/issues/1621)** — 98.4% of arena DR=1 traffic is still served flat — and [#1691](https://github.com/khawkins98/NewSheep/issues/1691) manifests only *after* a settled Finder. <!-- CLAIM-REF: 1621-FLAT-SHARE-IS-A-DEFECT-RATE status=WITHDRAWN --> ⚠ **Reading corrected 2026-09-23 (`1621-FLAT-SHARE-IS-A-DEFECT-RATE`):** [#1621](https://github.com/khawkins98/NewSheep/issues/1621) is open again (reopened and rescoped 2026-09-23). The 98.4% is a **work-scope meter**, not the size of the [#1621](https://github.com/khawkins98/NewSheep/issues/1621) defect. It counts unwalked interpreter-lane verdicts, which include flat-and-correct accesses. The defect subset (BLIND-REMAP) was unmeasured then. ⚠ **Updated 2026-09-24:** it is now measured. On the interpreter lane, none of 501.1 M post-publish flat DR=1 accesses is AGREE-IDENTITY and BLIND-REMAP is 213.7 M ([#1976 EFF census](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5802750656), n=2, one VM-on arm); the S0 census measured every other lane ([results](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5807472580), PR [#1988](https://github.com/khawkins98/NewSheep/issues/1988)). HLE sites guarded since: [#1703](https://github.com/khawkins98/NewSheep/issues/1703) (ExtFS icon), [#1772](https://github.com/khawkins98/NewSheep/issues/1772) (native CheckLoad), [#1974](https://github.com/khawkins98/NewSheep/issues/1974) (68k CheckLoad), [#1971](https://github.com/khawkins98/NewSheep/issues/1971) (ExtFS fe74/fe75 and Prime buffers); the remaining class is [#1967](https://github.com/khawkins98/NewSheep/issues/1967). | **CONFIRMED defect, ours (instance); class scope UNMEASURED** | [#1691](https://github.com/khawkins98/NewSheep/issues/1691), class tracker [#1695](https://github.com/khawkins98/NewSheep/issues/1695) (superseded by [#1760](https://github.com/khawkins98/NewSheep/issues/1760); residual sites [#1967](https://github.com/khawkins98/NewSheep/issues/1967)). |
<!-- CLAIM-REF: 1695-GREP-R-DOES-NOT-FOLLOW-SYMLINKS status=WITHDRAWN -->
| `1695-GREP-R-DOES-NOT-FOLLOW-SYMLINKS` | **A COUNT WHOSE DOMAIN WAS NEVER STATED, FOR THE THIRD TIME ON ONE NUMBER.** [#1695](https://github.com/khawkins98/NewSheep/issues/1695)'s class size read "1,826 call sites", then "11 sites in 5 files", then "~10 logical sites in 4 files (12 line citations)". All three are **withdrawn**. The last one failed for a mechanical reason no amount of re-counting would have caught: **`grep -r` does not follow symlinks**, and `SheepShaver/src/{adb,audio,cdrom,disk,extfs,scsi,sony,timer}.cpp` plus `SDL/`, `Unix/`, `MacOSX/`, `CrossPlatform/` and `dummy/` **are** symlinks into the repo-root `shared/`. Every sweep scored a silent zero on **1,248 matching lines in 20 files**. `extfs.cpp` was on the list only because [#1691](https://github.com/khawkins98/NewSheep/issues/1691) *crashed* there.<br><br>**Corrected: >=47 logical sites in 14 files, 62 line citations — and that is a FLOOR**, because the composite regex only finds `X(ReadMacInt...)` written on one line, while [#1691](https://github.com/khawkins98/NewSheep/issues/1691)'s own shape is `uint32 p = ReadMacInt32(...);` with the dereference twenty lines later. A complete count needs dataflow, not grep.<br><br>**Standing limit: state the DOMAIN of every grep — which paths, and whether symlinks were followed — before stating its result.** An unstated domain is what made all three of these numbers unfalsifiable. Inventory, domain statement and explicit not-checked list: [#1695 comment](https://github.com/khawkins98/NewSheep/issues/1695#issuecomment-5744405536). Zero boots, zero builds. | **WITHDRAWN (the count); the method limit is CONFIRMED** | [#1695 comment](https://github.com/khawkins98/NewSheep/issues/1695#issuecomment-5744405536), reproducible offline: `find SheepShaver/src -type l` then the same regex over `shared/`. |
| `1691-ASSERTED-WITHOUT-OPENING-THE-ARTEFACT` | **THREE SELF-CORRECTIONS IN ONE DAY, ONE SHAPE: a fact was asserted about an artefact that the same sentence was citing, without opening it — and in all three the refuting bytes were already on disk, inside the directory being cited.** Recorded as instances, not as a new rule: the standing rule is *"quote command output; do not recall it"* (`docs/dev/HOW-WE-WORK.md`), and this is that rule's most expensive special case. Sharpened there on 2026-09-18 with the check **"if you can name the artefact, open it"**.<br><br>**Instance 1 — "a SIGSEGV exit writes no RAM dump."** Written into [#1691](https://github.com/khawkins98/NewSheep/issues/1691) and into `FINDER-VM-ON-RECIPE.md` §5 as a *blocker* on the decisive offline check, inherited from the recipe draft without testing. **Three 256 MiB `*-ram-at-exit.bin` images were on disk, one per cited run**, with `S`'s dump mtime equal to `boot.log`'s final mtime to the second and `[DUMP-REGISTRY] pre-barrier rescue done: ran=5 held=1` as the in-band witness. Cost: it argued the cheapest decisive move was unavailable. (See also the withdrawn `1648-EXIT-RAMDUMP-SURVIVES-THE-FATAL-PATH` claim-ref in HANDOFF — the same artefact had already been mis-described once in the other direction.)<br><br>**Instance 2 — "`paramBlock` is above `RAMSize`."** The root-cause comment named the wrong pointer while the 68k call frame sat in the three dumps it was already citing. `paramBlock = 0x0f432e98` is **inside** RAM; the out-of-RAM pointer is `iconBufferPtr = 0x102d5e00`, a field read *out of* the in-RAM `FSMGetIconRec`. **This one propagated** — into issue [#1695](https://github.com/khawkins98/NewSheep/issues/1695) and into an `addresses.tsv` row — before it was caught, which is what makes it the expensive member of the set. ★ **What caught it is the transferable part: the correct decode is self-validating.** Only one stack alignment yields `message=1` **and** `requestSize==256` **and** `iconType==1` simultaneously; the wrong offset produced `requestSize=2752651`, obvious garbage. A struct decode with three independent fields that must each land on a known constant refutes itself when it is wrong — prefer one over a decode whose only check is that it looks plausible.<br><br>**Instance 3 — "1,826 call sites" as the headline for the class.** A number counted out of files, correct as arithmetic, used as the size of a defect class whose actionable subclass is **~10 logical sites in 4 files (12 line citations; `video.cpp` 1170/1171 and 1174/1175 are memcmp/memcpy pairs on one pointer)**. Exposure is not defect count; this is the project's standing proxy-for-behaviour trap wearing a new number, and it would have licensed a 23-file sweep.<br><br>**What this row does NOT say:** that any of the three findings is wrong — all three were corrected the same day, in public, before anything was built on them, and the [#1691](https://github.com/khawkins98/NewSheep/issues/1691) root cause stands. The failure is the interval between assertion and opening the file, and the fact that in all three cases that interval contained a propagation step. ⚠ Not claimed: that a check can eliminate the class. The check is narrow — *before writing a property of a named artefact, open it in the same working session* — and it addresses exactly the case where the artefact is at hand. | **PROCESS — instances recorded; the governing rule already existed** | [#1691](https://github.com/khawkins98/NewSheep/issues/1691), [#1695](https://github.com/khawkins98/NewSheep/issues/1695); `docs/dev/HOW-WE-WORK.md` §Measuring. |

| `1621-M1-CENSUS-HTAB-WALKER-IS-BLIND` | The M1 translation census's HTAB walk resolved **0 PTEs across 12.05 M samples** while every "translated" result came from the NK page list, so the walker may be **blind** — which would make the `98.4%` arena flat-share figure a measurement of the instrument rather than of the guest.<br><br>**Refutation / closure evidence (2026-09-18, zero boots, [#1621](https://github.com/khawkins98/NewSheep/issues/1621) open question 3).** The census walk (`data_pteg_address` / `paged_mmu_walk_data`, `SheepShaver/src/machine/paged_mmu.cpp`, branch `diag/1621-m1-translation-census` @ `ef4f0ee98` — **not on main**, which is why earlier searches missed it) was run against the independently validated [#1691](https://github.com/khawkins98/NewSheep/issues/1691) walker over **4 VSIDs × 9,363 page indices × primary and secondary: 0 mismatches**, and both reproduce the two known-good cases (`0x102d5ec0 → PTEG 0x0fe0b540`, `0x3f8c2b30 → PTEG 0x0ffe3080`). SDR1 is read live, the secondary hash is present with `H` required, reads are physical and refused past `RAMSize`, and `read_geometry` fails closed unless `KDP+0x6a4 == sdr1 & 0xffff0000`. **The instrument was armed** for the lane that matters: `[M1-XC] WALK lane=arena-interp invalid=0 real=0 bat=3761 pte=0 direct_store=0 miss=7884741 backend_failure=0` — **3,761 BAT resolutions** prove live BATs and `MSR[DR]=1`, so the zero is a real negative, not an unarmed one. **The decisive test:** the census's own **73 hottest sampled EA pages**, re-walked against three retained images, **MISS 73/73 in all three**, with an in-band positive control in the same function resolving (`0x102d5ec0`, `0x3f8c2b30`, `0x81000000`, and two segment-0 rows inside the census's own top region). **The sets are disjoint by construction:** segment 0 has 1,120 PTEs spanning `0f332000..0fffd000`, 1,022 of them inside the census's top region, and **not one of the 73 hot pages lands there** — the hot pages are `002xxxxx`/`0004a000`/`07e11000`/`68fff000`. **Selection effect, not a blind walk.**<br><br>⚠ **Scope, understated in the first report and recorded here:** arming is demonstrated for **`arena-interp` only**. `native-interp` and `native-ijit` show `bat=0 pte=0` across 4,163,477 samples, so for those two lanes "the walker was armed" rests on shared code, **not on their own evidence** — do not quote it for them. The flat-share claim is about *arena* DR=1 traffic, so the verdict holds.<br><br>⚠ **Also not established:** the M1 run's own HTAB was never measured (`i1621-m1-20260917/T1/` retains no RAM dump; the three images are from different 2026-09-18 arms), its SDR1 is unrecorded (`0x0fe0001f` assumed), and **the exact arithmetic producing `98.4253%` was not located in this pass — UNMEASURED** (⚠ LOCATED 2026-09-23, PR [#1924](https://github.com/khawkins98/NewSheep/issues/1924) and the [#1621](https://github.com/khawkins98/NewSheep/issues/1621) reopen: `ns_realm_split_report()` in `ppc-execute.cpp` prints `[REALM-SPLIT] FLAT-SHARE arena_dr1 flat=348290180 of 353862564 = 98.4253%` from `A1/boot.log` ([#1669](https://github.com/khawkins98/NewSheep/issues/1669)). The figure counts unwalked interpreter-lane verdicts, so it is a work-scope meter, not a defect rate; see `1621-FLAT-SHARE-IS-A-DEFECT-RATE`). Two census controls were separately explained: `rom-ffc00000-identity` UNEXPECTED is a **pre-registration bug** (the walk correctly resolved `ffc00000 → 00c00000` via a BAT; the expectation asked for identity), and `framebuffer-identity` UNEXPECTED is an **arm-state difference** (SUSPECTED). | CLOSED — selection effect; the 98.4% figure's evidence base does not need rebuilding on this account (it is still a work-scope meter, not a defect rate: `1621-FLAT-SHARE-IS-A-DEFECT-RATE`, 2026-09-23) | [#1621](https://github.com/khawkins98/NewSheep/issues/1621) open question 3. |
| `1621-FLAT-VS-ARCH-CENSUS-IS-UNRUN` | A census separating *"our flat route is blind to a live architectural remap"* from *"no architectural mapping exists at all"* on the arena DR=1 population has never been built or run, so HANDOFF §4's [#1621](https://github.com/khawkins98/NewSheep/issues/1621) adjudication is blocked on an instrument that does not exist.<br><br>⚠ **Pointer updated 2026-09-23:** the adjudication is now decided. [#1621](https://github.com/khawkins98/NewSheep/issues/1621) was reopened and rescoped on 2026-09-23 and owns the translation fix. A BLIND-REMAP reading is its named first measurement. [#1749](https://github.com/khawkins98/NewSheep/issues/1749)'s `NS_M18_FLATMAP_CENSUS` is in the tree but still unrun, so the census gap described here still stands.<br><br>★ **Answered 2026-09-24 (the gap this row describes is closed; the row's historical reading stands).** PR [#1976](https://github.com/khawkins98/NewSheep/issues/1976) added an effective-map (EFF) tally under `NS_M18_FLATMAP_CENSUS` with an in-window **walker** positive control (`102d5000` → PTE `089a2000`) and an exact denominator (it partitions `[REALM-SPLIT]`), which is what item (1) below asked for. Result on ROM 9.0.1 v02.27 × VM on × `photoshop701-clean-benchmark-v2.dsk`, n=2 (VERIFIED for these counts): **0 AGREE-IDENTITY** among 501.1 M post-publish flat interpreter accesses; arena flat 429.9 M = REMAP 46.1% / NONRESIDENT 18.5% / UNMAPPED 35.4%; BLIND-REMAP 213.7 M, 20.0 M of them writes ([result](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5802750656)). As this row predicted, the six-class [#1749](https://github.com/khawkins98/NewSheep/issues/1749) tally read its null again (`blind_remap=0`, BOTH-BLIND 99.9%, ZERO-RULE NOT-SATISFIED) and must not be cited. The all-lanes S0 census followed ([results](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5807472580)). REMAP names exposure, not corruption.<br><br>**Refutation evidence (found 2026-09-19, zero boots — it was run on 2026-09-17 and lives only in `/Users/Shared/macemu/dumps/`, cited by no tracked document).** `NS_ARENA_IDENTITY_CENSUS` — branch `diag/1621-arena-identity-census` @ `203f33f25`, **not on main** — hooks `ns_arena_unbacked_fault_consider()`'s `ram_fast` branch, samples 1-in-64 of the post-publish arena DR=1 operands, walks the guest translation read-only with `guest_data_mmu_live_evaluate_span()` and buckets **identity / translated / miss / protection / unmeasurable**. `translated` is the BLIND-REMAP class and `miss` is the BOTH-BLIND class; it keeps a top-16 `EA page → PA page` table. It was run as a pre-registered C12/T12 pair on one binary, both arms `/tmp/ns-boot-lock` + `--exclusive`, no VOID rule triggered (`/Users/Shared/macemu/dumps/i1621-census-20260917/`, README written before either boot). **Quoted from `T12/boot.log`:**<br>`[ARENA-ID-CENSUS] SUMMARY ... ram_fast=64923599 sampled=1014432 sampled_x_N=64923648 dev_pct=0.0001 control=PASS ... ns_per_walk=194 LIVE`<br>`[ARENA-ID-CENSUS] cell bucket=translated region=ea<0fc00000 ... total=0` / `region=ea>=0fc00000 ... total=0`<br>`[ARENA-ID-CENSUS] cell bucket=miss ... total=1005584` / `total=8848`<br>`[ARENA-ID-CENSUS] mapped_route{real=0 bat=0 pte=0 other=0}`<br>**So a per-page flat-vs-architectural census has already read `translated = 0` and `miss = 100%` of 1,014,432 samples** — identity, protection and unmeasurable all 0 in both regions.<br><br>⛔ **But the zero is NOT a result, and the run's own README says so:** *"translated = 0 everywhere, so the census found no remap, only absence of mapping … The census as built does not answer arm (1)'s question."* Its SUSPECTED mechanism: because V=P serves these operands without a DSI, the NanoKernel is never asked to insert PTEs, so the live HTAB has no entry for the pages the 68k touches, and the walk answers *"no mapping"* — which cannot discriminate *"would be identity"* from *"would be translated"*.<br><br>★ **The diagnosis this ledger can add: the run had a SAMPLER positive control and no WALKER positive control.** `control=PASS` compares `sampled × N` against `ram_fast` — it proves the *sampler* fired, and nothing about whether the *walk* could resolve anything. `mapped_route{real=0 bat=0 pte=0 other=0}` says no walk resolved by any route, anywhere in the run, so the zero is `gate_abstention_prints_pass` / `witness_must_be_in_the_window` in a new costume. Contrast the M1 census's `bat=3761`, which is what an armed walker looks like.<br><br>⚠ **Scope — this does NOT make a new census redundant.** The 2026-09-17 arm is **v02.27, `--timeout 360`, and BOMBs at ~88 s**; it never reached a Finder, so it measured a **pre-settle** population. It is also restricted to EA in `[0, RAMSize)` (so [#1691](https://github.com/khawkins98/NewSheep/issues/1691)'s `0x102d5e00`, 2.96 MiB *past* `RAMSize`, is **outside it by construction**), requires `NS_M18_ARENA_UNBACKED_FAULT=1`, uses a different walker, and samples 1-in-64 rather than deduplicating by page.<br><br>★ **What a new census must therefore pre-register:** (1) an in-band **walker** positive control at a known-mapped EA inside the window the claim covers — not a sampler control; (2) how it will tell a genuine `BLIND-REMAP = 0` from the 2026-09-17 no-mapping artefact, since the SUSPECTED mechanism above predicts `BOTH-BLIND ≈ 100%` for exactly the same reason again, with the selftest passing while the population reads zero — the same **selection effect** shape as `1621-M1-CENSUS-HTAB-WALKER-IS-BLIND`, now seen twice; and (3) that a real zero is therefore **the expected reading, not a major result**, until (1) and (2) are satisfied.<br><br>★ **A measured cost figure, for a design that has none:** `ns_per_walk=194` over 1,014,432 walks on this codebase's own live walker. Any nanosecond-per-walk estimate derived from instruction counts should be reconciled against it rather than guessed.<br><br>⚠ **Not established:** why no sample hit the ~1,591 resident VSID-`0x300000` PTEs (pages `f7ee`–`fef8`) — either no sampled operand touched them or the snapshot SR0's VSID is not `0x300000`; the README names the cheap discriminator (log SR0..SR15 + BATs once, then census by page over `0x0f7ee`–`0x0fef8`). The T12 run is **n=1**, was never gated with `gates.sh task-observer`, and its instrument has no PR. | **PARTLY REFUTED** — a census of this shape has been built and run once; its zero is uninterpretable for want of a walker control, and its arm and EA range do not cover the post-settle population | [#1621](https://github.com/khawkins98/NewSheep/issues/1621). Prior art for any new census; see also `1621-M1-CENSUS-HTAB-WALKER-IS-BLIND`. |
| `1704-UNGATED-COMPOSITE-DEFENCES-ARE-SAFE` | **AN UNGATED CHANGE INSIDE A GATED PR.** `c1fe0052e` ([#1704](https://github.com/khawkins98/NewSheep/issues/1704), PR [#1706](https://github.com/khawkins98/NewSheep/issues/1706)) adds the default-off `NS_M18_COMPOSITE_APERTURE_WRITES`, but two of its changes are **ungated** and by the commit message's own words "also harden the RAM path": (1) a **pre-flight** that resolves every byte's destination via `composite_store_host()` *before* the R/C CAS and rejects the whole span if any byte fails, and (2) a **two-pass commit** that resolves all destinations into `dest[]` and only then stores, so no refusal can leave a partially written vector. Both alter the pre-existing registered-RAM composite-write path for every run, armed or not.<br><br>⚠ **NEITHER IS TESTED.** `test_guest_data_mmu_live.cpp` gained five blocks in the same commit — sub-gate off refuses, sub-gate on completes and lands in the attested host buffer, attestation not widened (edge-straddle + trapped MMIO), disarm restores the refusal, and an ordinary RAM composite write still completes. **None of them constructs the only case that exercises either defence: a composite write whose *middle* byte fails to resolve.** With the sub-gate off an aperture write is refused in `composite_classify_endpoint` before the pre-flight is reached, so the pre-flight's `Rejected` branch and the two-pass ordering property are **unexercised by the suite that shipped with them**.<br><br>**The missing test, stated so it can just be written:** stage a composite `DataWrite` whose endpoints are individually resolvable except for one byte in the middle of the span, and assert (a) the transaction is `Rejected` with `BackingUnsupported`, (b) **no** R/C bit was published, and (c) **not one byte** of the destination changed. That is the whole claim the two defences make. Cost: build + `gates.sh task`, zero boots.<br><br>⚠ Scope: this row is about **test coverage**, not a measured defect. Nothing here says the defences are wrong — the argument in the commit is sound on its face. It says the argument is **unwitnessed**, and this project has been caught before by a guard justified on reasoning that no test pinned.<br><br>⚠ **UPDATED 2026-09-23:** `NS_M18_COMPOSITE_APERTURE_WRITES` and its parent `NS_M18_DATA_TXN_HOST_APERTURE` are **default-ON since PR [#1933](https://github.com/khawkins98/NewSheep/issues/1933)** ([#1883](https://github.com/khawkins98/NewSheep/issues/1883)), with `=0` as a temporary opt-out. So the "default-off" above is history. Aperture composite writes now reach the untested pre-flight by default, not only when a run arms the gate. This raises the value of the missing test. It does not measure a defect. | **OPEN — UNMEASURED** (default behaviour changed, coverage absent) | [#1704](https://github.com/khawkins98/NewSheep/issues/1704), PR [#1706](https://github.com/khawkins98/NewSheep/issues/1706), `c1fe0052e`. |
| `1937-6806E244-IS-THE-FAULT-SITE` | The [#1937](https://github.com/khawkins98/NewSheep/issues/1937) address-error frame's `0x6806e244` is where the exception was raised<br><br>Refutation / closure evidence: `0x6806e244` (ROM `0x5036e244`) is the return address of `beql cr7,0x5036e2a0`, the 68k emulator's `$E` exception-frame builder, which stores its `mflr` at F+0xc. It appears in 38 of 39 `$E`-shaped matches across the A1/Q1b/Q1c exit dumps, interrupt frames included. The faulting load is the frame CB's PC, `0x500e4d08` in Q1c. [decode](https://github.com/khawkins98/NewSheep/issues/1937#issuecomment-5795531230) | CLOSED / REFUTED | Structured record below. |
| `1937-BOMB-HAS-A-COMMIT-ONSET` | The VM-on recipe's pre-`[SYSV]` extension-load bomb ([#1937](https://github.com/khawkins98/NewSheep/issues/1937)) was introduced by a commit after `5a53e009c`<br><br>Refutation / closure evidence: pre-registered OLD/NEW pair; OLD = `5a53e009c`, the last clean-pass commit, bombed on its first run (O1: `$AF0` `ffff→0002` at 168.5 s, one code-0x12 `$E` frame). The registered rule "OLD ≥1 bomb" gives no commit onset. [result](https://github.com/khawkins98/NewSheep/issues/1937#issuecomment-5799624571) | CLOSED / REFUTED (n=1 OLD run; load not separated) | Structured record below. |
| `1882-WRITER-IS-WATCH-BLOCK-000B7174` | The block `0x000b7174` that `[WATCH] type=C` credited is the guest code that stored into the NK window<br><br>Refutation / closure evidence: `0x000b7174` is the `bctr` of CFM glue into DriverServicesLib `SynchronizeIO` (`eieio; blr`), called after every `sth`; the watch sees each store one record late. `NS_M18_TRACEDB_JIT` names the store-precise writer: the keylargo ATA PIO read at `0x000b5288` (`0x000b52bc..0x000b53ac`). | WITHDRAWN | Structured record below. |
| `1959-PAGE-LIST-OVERRUN-CLOBBERS-HEAP` | The NK FlatPageList overruns its logical home by `0x3c00` and clobbers the 68k heap block header at `0x478000` (read from a [#1959](https://github.com/khawkins98/NewSheep/issues/1959) observer run's exit dump)<br><br>Refutation / closure evidence: an exit RAM dump is the NATMEM physical view; after publish the VM shadow gives NATMEM_EMU `[0x478000,0x47c000)` a private block, so the bytes read were the page list's physical-only tail, not the heap. Withdrawn by its author the same day. | WITHDRAWN | Structured record below. |


## Full records

### `H1` — CLOSED

No NameRegistry entry findable as "root" (our OF root is "device-tree")

Refutation / closure evidence: Live EMDN dump + disasm: entries carry their name INLINE at EMDN+0x20; "root"/"Devices"/"device-tree" are populated. (fwd §21)

### `H3` — CLOSED (2×)

ROM `Devices:root` structural records have EMPTY names → search never matches

Refutation / closure evidence: Inline entry-name IS "root"; the `len=0` EMPN is a normal awaiting-value property slot; the hot `strlen` is entry CONSTRUCTION (memcpy to +0x20), not a search. (fwd §21 s405, §22)

### `WILD` — CLOSED

Park is wild-execution / null-dispatch (`0x1005b1d2` → addr 0)

Refutation / closure evidence: Stale-r24-during-native-excursion artifact (documented `NS_DR_R24_RING` caveat), not a real transfer to 0. (fwd §21 s405)

Instrument: `NS_DR_R24_RING`

### `GROW` — CLOSED

SysZone capped too small / GrowZone can't expand

Refutation / closure evidence: Watchpoint on bkLim: it advances 57× (~6 KB→~1 MB) into the 256 MB bank. Zone grows fine. (fwd §17)

### `DF212` — CLOSED/EXHAUSTED

A disk-free [#212](https://github.com/khawkins98/NewSheep/issues/212) connect-issuance producer would grow the closure/zone

Refutation / closure evidence: Candidate "builders" disassemble as CONSUMERS; max disk-free force leaves enroll=43=baseline, park unchanged. ("7th re-derivation" — fwd §8/§11/§12)

### `$A092` — CLOSED

$A092 ADB neuter-patch is the root

Refutation / closure evidence: Direct intervention: removing it did not move the park. (trajdiff s404)

### `TICKS` — RETRACTED

Frozen-Ticks / [#284](https://github.com/khawkins98/NewSheep/issues/284) timer-wall reframe

Refutation / closure evidence: Probe misread; corrected. (trajdiff cont.7)

### `SCSI-VAR2-BOOT` — CLOSED; retention timing treatment REFUTED

Retaining the pristine NewWorld `scsi_var2` routine is the slow-boot fix

Refutation / closure evidence: The original S15 intervention moved residency out of inner `0x5000394e/52` but was formally inconclusive. PR [#500](https://github.com/khawkins98/NewSheep/issues/500) reran retention through the sealed plan and qualified ISO-backed counterbalanced lifecycle. Host READY was 36.618s median OFF versus 36.339s ON (0.8%); guest READY 38.5s versus 38.7s. A same-ROM/same-ATA-disk QEMU differential proved the retention arm reaches early `GetDevConfig`, activation, loaded driver, primary accept, boot read, and mount like QEMU, but Sheep's retained routine traverses zeroed fake SCSI globals rather than QEMU's real structure. Retention is still not a boot-speed fix and remains default OFF. Artifact `e2e/artifacts/pr500-scsi-var2-ab-20260730/timing.json`; report `2026-07-30-newworld-pre-happymac-investigation.md`.

Date: `2026-07-30`

### `SCSI-VAR2-NOSCSI-RESULT` — VERIFIED; timing treatment PASSED

Under `DISABLE_SCSI` plus `InternalWaitFlags=DynWait`, the NewWorld compatibility stub must return scan-complete D0=1 rather than legacy D0=0

Refutation / closure evidence: The media-matched QEMU stream records the pristine routine returning exactly D0=1 and the caller taking the completed-scan branch. SheepShaver's zero stub dates to the 2002 import; its explicit DynWait/no-SCSI policy dates to 2005. Correcting the stub moves the real first ATADisk `GetDevConfig` from roughly Tick 1515 to Tick 45. A same-binary counterbalanced 3+3 measured host READY at 34.226s corrected versus 35.653s legacy median (4.0%), ranges 33.930--34.824s versus 34.976--36.004s; all six visual, clock, shutdown, dump, and exit gates passed. A separate emulator began during the final legacy arm, which was nevertheless that arm's fastest and did not determine either median. The temporary A/B gate was removed. Artifact `e2e/artifacts/newworld-ab-scsi-scan-complete-20260730/timing.json`.

### `ATA-POST-ADDBUS-NOTIFY` — CLOSED for the retention arm

Sheep's AIM fails to publish the ATA disk-online/`'load'` event after successful AddBus, causing the retained arm's long delay

Refutation / closure evidence: The first CD-backed QEMU comparison was topology-confounded. A disposable clone of Sheep's exact `q314` APM disk was given the byte-identical admitted 9.0.1 ROM, attached to QEMU with `snapshot=on`, and booted visually to Finder. Its T0 stream and retention-on Sheep both execute the first `'load'` slot, `GetDevConfig`, activation, loaded driver, scanner, primary accept, boot read, and mount. Missing AddBus notification is not the retained-arm delay.

### `SCSI-VAR2-STARTLIB-FALLBACK` — CLOSED for the natural Apple-driver retention arm

After retaining pristine `scsi_var2`, Sheep still loses StartLib eligibility because bootpath partition 6 mismatches DQE partition 7

Refutation / closure evidence: That 6-versus-7 mismatch remains VERIFIED for the earlier S19 clean-room-driver experiment, but it does not transfer to this arm. Same-ROM/same-disk r24 streams show both QEMU and retention-on Sheep hitting ROM primary accept `0x50003ada`, boot read `0x500039d6`, and mount continuation `0x50003b56`. The flat READY result must be explained downstream of mount.

### `MOUNT194` — CLOSED

Mounting a real boot volume ([#194](https://github.com/khawkins98/NewSheep/issues/194) disk substrate) is the fix for THIS park

Refutation / closure evidence: `NS_M18_REACH` latched on all 7 ROM `_MountVol` call sites + both drive-queue-enum sites: all MISS on HEAVY. Park is strictly upstream of `_MountVol` — mounting cannot fix a park that precedes the mount. (fwd §24; pre-registered build-test in §25 landed Outcome C without needing to run — see §25's RESOLVED banner). **Independently CORROBORATED by pre-existing prior art**: `docs/newworld-boot/ADDRESS-CODEX.md` row 382 (dated 2026-07-19, BEFORE this finding) already stated "RULED OUT (measured-dead, do NOT re-chase): ... [#194](https://github.com/khawkins98/NewSheep/issues/194)/mount ... LEVER = why the closure is ~1 vs 493 imports (connect-issuance, [#101](https://github.com/khawkins98/NewSheep/issues/101)/[#137](https://github.com/khawkins98/NewSheep/issues/137) family)" — this citation should have been checked before this session's §19-23 [#194](https://github.com/khawkins98/NewSheep/issues/194) detour (see fwd §26 and the new Rule 4 below).

Date: `2026-07-19` · Instrument: `NS_M18_REACH` · Evidence: `docs/newworld-boot/ADDRESS-CODEX.md`

### `OFNR-DEAD` — CLOSED

ROM OF→NameRegistry importer `0x50044740` never runs; make it run instead of supplying ATA inputs

Refutation / closure evidence: The exact leader false-missed. `NS_M18_DECODE_TRACE` at leader+2 `0x50044742` fired 33 times; at the later power-ready seam `RegistryEntrySearch(name=ata-3)` returns the live node with the complete 23,764-byte PEF. Raw OF-tree import is active. The remaining PR [#314](https://github.com/khawkins98/NewSheep/issues/314) stand-ins concern derived DriverLoader/DriverServices representation and host scheduling, not reachability of this importer. (`ADDRESS-CODEX.md` row `0x50044740`, 2026-07-21/22.)

Date: `2026-07-21` · Instrument: `NS_M18_DECODE_TRACE`

### `ATA-LOCK622` — CLOSED for this trajectory

`LockMemoryContiguous -622` is still the active AddBus wall and requires a new VM/DMA-pool implementation before ATA can proceed

Refutation / closure evidence: The exact-byte relocated FE0A V=P repair makes both real lock calls return 0 without changing their result. AddBus subsequently returns 0, manager inquiry is 1/1, and the guest reaches IDENTIFY. A future unrelated contiguous allocation may still expose a general VM gap, but -622 is not the current PR [#314](https://github.com/khawkins98/NewSheep/issues/314) wall.

### `ATA-CHS-ABORT` — CLOSED

The post-`0x91` failure is another missing OF/NameRegistry property, or CHS may be rejected because Sheep only needs LBA

Refutation / closure evidence: Same-ROM QEMU emits `af/3f -> 0x91`, then `a0/01/01/0000 -> 0x20`; Sheep formerly aborted that exact CHS taskfile. After strict CHS translation and the MacIO Data-port endian correction, the real AIM reads an `ER` Driver Descriptor Record and `PM` partition-map sectors without any new property. The next checkpoint exposed a repeated queued/main EOI deficit, subsequently cleared by exact `ExternalInt6` EDP publication. (`20260722-104921.57784` plus anchored `.ATALoad` stream.)

### `EXT-SYSTEM-ONLY` — CLOSED

External injection may always resolve the System table at KDP+0x374

Refutation / closure evidence: Static 0x500-stub semantics plus live trace show SPRG3 selects System KDP+0x360 or Alternate KDP+0x420. The unconditional resolver entered the wrong context at ATA's first edge. Current-table selection composes Alternate→System→NewWorldPIH→68k level 2 and reaches IDENTIFY.

### `IRP-ALIAS-STORM-ONLY` — CLOSED

Full live-IRP alias regresses only because POKE #14 directly raises source 0x19; disabling that drive should restore `.ATALoad` by itself

Refutation / closure evidence: Alias-on + `NS_M18_SYNTH_PIC_TICK=0` alone stopped in HardwareInit (`20260722-080254.35150`), so the single-cause claim is false. The later root composition adds the real ESCC producer topology and decouples faithful guest PIC-window replay from POKE #14; with both, the alias preserves `.ATALoad`/AddBus and completes two ATA IRQs. No Hnfo field mirror was needed.

Instrument: `NS_M18_SYNTH_PIC_TICK`

### `ATA-IRQ-REENTRY-14` — CLOSED for the measured trajectory

The outstanding source-0x0d IRQ after the 14th sector is another lost fallback-IACK to queued/main-EOI re-entry

Refutation / closure evidence: Exact `ExternalInt6`-rfi EDP publication advances reproducibly to 14 sectors. The adjacency-faithful r24 stream records 14 `$AAF4` service entries and 14 completion-path visits, then returns to ATADisk and synchronously enters `_NewPtrSysClear`. The allocation was subsequently proven finite/successful; after the later r11 fix the authentic run retires all 129 source-0x0d cycles. The old pending IRQ was downstream state, not a missing re-entry.

### `ATA-ALLOC-2A00` — CLOSED

The current authentic path asks for a larger/wrong driver allocation or fails in SysZone pressure

Refutation / closure evidence: Same-anchor QEMU and Sheep both request `0x2a00`. Sheep `_NewPtrSysClear` returns real Ptr `0x10126420` after a finite 17-block walk; flat NATMEM, NATMEM_EMU, and paged/VM views agree. The authentic run later balances ATA raises/lowers 37/37. (`20260722-141126.60088`.)

### `ATA-JIT-PTE-CACHE` — CLOSED for this failure

The allocated driver bytes exist in another view, or generic PPC JIT/PTE/cache execution turns valid bytes into the zero walk

Refutation / closure evidence: The allocation is zero in all three views before `A098`; a narrow interpreter A/B moves execution to the interpreter trampoline but preserves the zero walk. QEMU executes valid driver bytes `base+0x0a -> base+0x22`; Sheep's missing bytes are upstream of handoff.

### `ATA-PAYLOAD-DROP` — CLOSED

The ATA backend drops or zeros the final LBA-64 payload despite reporting the requested byte count

Refutation / closure evidence: In the failing run the taskfile honestly requested LBA 53,298 because D3 had become SRR1 `0xd032`; the backend returned that real `PM` sector. After removal of the false interrupt r11 preload, the guest requests LBA 64 and the allocation contains and executes the real driver bytes. No payload fill or backend change was needed. (`20260722-141503.66940`, `20260722-145626.25588`.)

### `ATA-DDR-MISALIGNED-LOAD` — CLOSED

`0x5019d5fa move.l $12(a0,d0.l),d3` misloads the word-aligned-but-not-long-aligned DDR block number

Refutation / closure evidence: The enhanced snapshot records the exact before/mid/after memory operation and D3=64 immediately after the load. D3 remains 64 through raw r24 `0x5019d628`, then changes only across the `$AAF1` native excursion. No 68LC040 load-semantic change is warranted. (`20260722-143427.96593`, `20260722-144043.2948`.)

### `ATA-EXT-R11` — CLOSED / fix verified

The D3 corruption across `$AAF1` is caused by Sheep's direct external-interrupt shim preloading PPC r11 with SRR1 even though the real 0x500 vector preserves interrupted r11

Refutation / closure evidence: Raw-ROM disassembly and live QEMU physical memory agree: vector 0x500 touches only r1/LR/SPRG1/SPRG2; the shared handler first saves interrupted r11, then reads SRR1 into r11. QEMU preserves r11/D3=64 across the same seam. Removing Sheep's false preload preserves D3=64, reads LBA 64, executes the driver, and advances to drive registration with balanced IRQs. This removes an invented input; it does not forge D3 or an output. (`20260722-145626.25588`, `/tmp/q314-qemu-d3-post3-20260722/qemu.log`.)

### `CUDA-DEFAULT-60HZ` — CLOSED

A real Cuda emits a default 60Hz ADB autopoll packet/interrupt even when the guest has not enabled autopoll and no device has data

Refutation / closure evidence: Pinned QEMU source resets `autopoll_enabled=false` and `cuda_adb_poll` sends only when `adb_poll>0`; pinned DingusPPC likewise defaults OFF and sends only for a nonzero poll command. HEAVY sends no Cuda command (`packets=0`, `autopoll=0`). A fresh gate-ON idle-bus run reaches Finder with `apoll=0 apoll_pkts=0` and no source-0x19 row. PR [#343](https://github.com/khawkins98/NewSheep/issues/343) removes the periodic idle source.

### `CUDA-ZERO-DELTA-IDLE` — CLOSED / intervention-refuted

Talk-R0 returning zero bytes licenses a canned `[80 80]` mouse report, and repeatedly delivering that packet is a faithful idle control

Refutation / closure evidence: Neither primary oracle emits on a zero-length poll. After the SR timer fix made the intervention real, HEAVY drained `4934` bytes from `987` fabricated `[00 40 3c 80 80]` packets and then SIGSEGV'd ~15s after arming. This is a forged service-request stream, not idle behavior. The fallback, bare mode, re-signal pulse, and VIA edge-forcer were deleted in PR [#343](https://github.com/khawkins98/NewSheep/issues/343).

### `CUDA-RX-DRAIN-DEAD` — CLOSED

The queued Cuda autopoll packet is not consumed because the ROM SR path cannot reach the modeled MMIO/transport

Refutation / closure evidence: Direct counters plus reach anchors: with classic VIA patches suppressed and the rail clean, the ROM reaches `0x5000918c/0x5000920c`; before the scheduler fix it consumes byte 0 then stalls (`sr_rx=1`, `sr_fires=0`). Marking real Cuda SR completions `fire_while_yielded` yields `sr_reads=4937`, `sr_rx=4934`, `sr_fires=3141`. PR [#351](https://github.com/khawkins98/NewSheep/issues/351) later closes the production boundary too: a held-mouse run drains 15/15 real bytes and balances source `0x19` 15/15 IACK/EOI.

### `CUDA-LAST-RX-NO-COMPLETE` — CLOSED / fix verified

The ROM's post-response `0x500092b8..0x500092c6` wait is an ADB-manager, OpenPIC, or trap-4 failure rather than a missing device completion

Refutation / closure evidence: The guest had already consumed all three response bytes (`sr_rx=3`) but Sheep scheduled no completion for the last byte (`sr_arms=8 sr_fires=5`). Pinned QEMU schedules after every data-in byte, including the last. Arming the completed final shift moves the identical controlled transaction out of the poll (`sr_arms=11 sr_fires=8`) and exposes the separate raw-ADB init wait. The raw `_ADBOp` and `[0x648]` controls were removed; default guest command production remains open.

### `CUDA-HLE-SAFEPOINT` — CLOSED

After native Cuda drains a report, a host queue plus the next generic safe-point/idle hook is the necessary completion boundary

Refutation / closure evidence: It can deliver, but the next safe point took roughly 45 seconds for a Power release and a held-mouse path risked sync-tracking deadlock. The ROM already reaches its native 68k completion synchronously. PR [#351](https://github.com/khawkins98/NewSheep/issues/351) uses a 46-byte ROM-resident 68k adapter there; real Power and held-mouse events arrive without a post-drain host queue, new emul-op, or host callback.

### `CUDA-INLINE-EMULOP` — CLOSED

An F-line operation inserted at `0x500092e8`, `0x5000932e`, `0x50009346`, or the original completion can bridge the native interrupt frame back to the host

Refutation / closure evidence: F-lines at the later parser/completion sites were reached but not dispatched in this native interrupt context; the earlier `0x500092e8` placement caused source-`0x19` re-entry storms. The accepted callback is pure 68k and never re-enters the host.

### `CUDA-DUAL-ADB-MANAGER` — CLOSED

Run the original native completion and then the HLE callback so both managers observe each real report

Refutation / closure evidence: The original `0x500098a2` completion tail-dispatches into the native ADB manager that HLE `_ADBOp` displaced. Chaining it with the HLE path sent a real Power report into SysError. PR [#351](https://github.com/khawkins98/NewSheep/issues/351) chooses one callback owner: native ROM transport/parser/dequeue, HLE manager callback.

### `CUDA-CLASSIC-VIA-BENIGN` — CLOSED / real-event fix verified

The lenient fallback's Classic `via_int`/`via_int2`/`via_int3` patches are harmless on the NewWorld real-event path because their earlier synthetic-stream suppression A/B did not rescue boot

Refutation / closure evidence: The earlier t=0 fabricated-stream A/B had a floor effect and only showed the patches were not sufficient to explain that crash. A later production Power event measured at the actual consumer was decisive: patched `sr_rx=0`, source `0x19` IACK/EOI 1/0; pristine NewWorld dispatcher drained 10/10 bytes and balanced 10/10. NewWorld now suppresses the Classic patches by default; Classic is unchanged.

### `CUDA-RAW-ADBOP-SMALLER` — CLOSED for this PR; future architecture remains open

Restoring raw NewWorld `_ADBOp` is a smaller drop-in replacement for the HLE/native completion seam in PR [#351](https://github.com/khawkins98/NewSheep/issues/351)

Refutation / closure evidence: The controlled raw path still required the unfaithful `[0x648]=0x50009bfa` transport-vector write and then exposed a separate ADB-init wait. It is not a ready production replacement. A future complete solicited Cuda/ADB-manager startup producer may retire the HLE and adapter, but PR [#351](https://github.com/khawkins98/NewSheep/issues/351) does not claim or forge that missing producer.

### `ATA-MOUNT-TAIL` — REFUTED as a sink fix; DCE capability defect repaired, partition identity is the next measured producer gate

Successful driver execution and drive registration imply the volume is already mounted, or a VCB/blue sink should be repaired directly

Refutation / closure evidence: S17 observed materializer `-56`; S18 localized failure before Driver Gestalt delivery. S19 proved and repaired the missing DCE `0x0004` advertisement (`0x4f20` -> `0x4f24`). Its sole controlled lifecycle conserved 65 natural calls and 13 successful materializers, then exposed bootpath partition 6 versus DQE partition 7; primary reject HIT, accept MISSed, and fallback read/`'LK'`/mount remained live. A VCB/mount sink edit is still downstream and forbidden. No forced response, fake DCE/DQE/ID/VCB, fallback, clock, matcher, resolver, or JIT intervention is licensed.

### `STARTLIB-PACKED-BOOT-RESOLVER` — REFUTED for the current profile

StartLib receives a usable packed `'boot'` response and fails while associating it with the ATA-family NameRegistry node

Refutation / closure evidence: After the DCE-bit repair, all 13 `'boot'` results were non-sentinel, all 13 family resolver calls returned zero, and resolved/DQE RegEntryIDs were nonnil and equal. Packing and NameRegistry association are not the current rejection owner.

### `STARTLIB-PARTITION-IDENTITY` — VERIFIED mismatch; exact producer OPEN

Once Driver Gestalt delivery and NameRegistry resolution work, the primary candidate still rejects because the materialized DQE partition differs from the parsed bootpath partition

Refutation / closure evidence: All 13 conserved S19 attempts had successful materializer, ID, and address results but `boot_partition=6` and `dqe_partition=7`; final-result MISSed, ROM reject HIT, accept MISSed, and fallback stayed live. The same attempts observed natural noErr `'ofpt'` response word 2 and non-sentinel `'boot'=0x00062000`, but this run does not prove which contract or transformation owns 7. Per §47.3, stop and statically attribute the producer before any `'ofpt'`, StartLib, bootpath, or matcher edit.

### `421-IDLE-R31-STRIDE` — CLOSED

The NanoKernel idle loop wake-path uses a 4-byte PPC register stride (`+0x180`) instead of an 8-byte stride (`+0x1fc`)

Refutation / closure evidence: Disassembly of Apple's ROM at `0x50319d70` (`stw r31, 0x1fc(r6)`) and `0x50319e44` (`lwz r31, 0x1fc(r6)`) shows symmetric 8-byte stride (`r7@0x13c`, `r14@0x174`, `r26@0x1d4`, `r31@0x1fc`). The `gpr(31)=0` code is a default-OFF intervention control (`NS_M18_IDLE_R31_RESTORE`), not a stride fix.

Instrument: `NS_M18_IDLE_R31_RESTORE`

### `421-IDLE-SCHED-UNLINK` — CLOSED / REFUTED

Scheduler unlink at `0x50322f74` writes the idle task's r31 slot during nap

Refutation / closure evidence: Static disassembly shows `0x50322f74` is a load. QEMU executed the relevant unlink 3,740 times with zero idle-slot targets. Sheep's exact store trace names `0x50323910` (`stw r31,0x1fc(r6)`), the full-context save, as the writer.

### `421-IDLE-DEC-CURRENT-VECTOR` — VERIFIED / FIXED

Sheep incorrectly routes DEC through VecBaseSystem while SPRG3 selects VecBaseIdle, causing a full-context save of temporary r31

Refutation / closure evidence: Reference NK source and v02.27 ROM disassembly agree that physical DEC dispatch uses `SPRG3+0x24` and VecBaseIdle points DEC to `IntReturnToFullOn`. QEMU: 89/89 zero restores and 4,463/4,463 zero-r31 idle full saves. Fixed Sheep: 2,399/2,399 zero restores and 7,300/7,300 zero-r31 idle full saves; countdown PCs disappear. A pre-integration qualified A/B improves 36.618s→34.430s with non-overlapping ranges; exact final-tree legacy/fixed medians are 42.104s/36.594s but overlap due one outlier. No guest state is forged.

### `1151-SITE1-BGT-PREDICATE` — CLOSED / REFUTED

Site 1's VM-on/VM-off discriminator is `001c6882 bgt.b`, with `$16(a4) > 0` in VM-off and `<= 0` in VM-on

Refutation / closure evidence: The wave's **own replicated set data**, independently by two lanes: `1c688e` and `1c6892` are present in **BOTH** arms at the same early first-visit index (**8978 / 8979**), proving both arms fall through `6882` **and** `6886` and take the `bgt` at `6890`. The real discriminating edge is **`001c6886 bne.b $1c688c`**, predicate `tst.w d5`; the typed difference is that VM-on **additionally** sees **`$16(a4) == 0`** (the default-volume `vRefNum`) — **not** a sign difference.

### `1151-SITE1-WDREFNUM-BIAS` — CLOSED / REFUTED

Site 1 is identified as the WDCB/`_GetVol` family by its `subi.w #$8001` WDRefNum-bias instruction

Refutation / closure evidence: That instruction is **DEAD IN BOTH ARMS** — it never executes. The site is **`GetVolInfo`** on an **HVolumeParam-family** parameter block in `a4`. `$16` = `ioVRefNum` is **VERIFIED** from repo disassembly at guest `0x1bff31ec` (`move.w $0016(a0),$0210`, `ioVRefNum` → `BootDrive`). ⚠ Field names beyond `$16` (`ioVolIndex`, `vcbVRefNum`, WDCB layout) are general classic-Mac knowledge = **SUSPECTED**, not measured.

### `1151-TEN-SITES` — CLOSED / CORRECTED

The VM-on-only clusters are **ten** independent events

Refutation / closure evidence: Sites **8 and 9 are ONE code path** (site 9 is the tail site 8 branches to). **Nine** independent events.

### `1151-SYSTRAJ-LAST-NEW-PC` — CLOSED / REFUTED

The last new PC in an `NS_M18_SYSTRAJ` sequence names where execution is stuck

Refutation / closure evidence: Source: `SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp:16834-16847` — `ns_systraj_record` appends a PC **once, ever**; a routine running for the rest of the boot contributes **zero** further entries. **"Last new PC" NEVER means "where it is stuck."** Related: the recorder's own header (`:16759-16764`) records that within-arm **ordering reproduces only to ~55 entries**, so any ordinal claim deeper than that is uncertified — one such claim this session rested on index **2,581 of 2,586** and was **withdrawn**.

Instrument: `NS_M18_SYSTRAJ`

### `1151-SYSTRAJ-FLAT-EDGES` — CLOSED / REFUTED

A flat `in-range-edges` count proves in-band execution stopped

Refutation / closure evidence: `s_systraj_prev` updates **only** for in-range `r24` (`ppc-cpu.cpp:16836-16837`), so a loop that leaves the band and re-enters at the **same** in-band PC records **ZERO edges forever**. A flat count is consistent with **both** "in-band execution stopped" and "the loop's in-band footprint collapsed to one PC"; it distinguishes nothing.

### `1151-68K-TERMINATES` — CLOSED / CONTRADICTED

Loaded-System 68k execution **terminates** at the park

Refutation / closure evidence: Live measurement: the terminal 68k state is a **bounded ROM counting loop at `0x5000a69c`** — **outside both bands**; blue yields between polls (hence `PC-PROF=0`); ~**6.77M** dispatches; NK sites `f23308` / `f25708` reached **27,536** / **1,034** times in one **220 s** park. Defensible form: *"in-band first-visit and in-band edge accrual both cease well before the timeout; execution moved out of bands 1 and 2 into the ROM idle/counting loop."*

---

### 1151-68K-TERMINATES — RE-SCOPED, not reopened (2026-09-03)

The row stays CLOSED as written (*"do not write '68k execution terminates'"*). It is now replaceable
by something exact: **the VM-init routine's return to the boot code never executes.**

Last visible VM-init instruction is `0x002d1826 move.w d0,sr`; the pending vector-26 fires with
pushed PC `0x002d1828`, and **no `002dxxxx` token appears again** — 3/3 streams, identical index
2,015,138. Receipt-gated `NS_M18_REACH`: `0x002d1830`/`183e`/`1840` **MISS** with `0x002d1824`
**HIT x4** as the in-run positive control. The routine's tail (`002d182e..002d18e8 rts`) never runs,
so its `rts` to the ROM boot code never runs, which is why the engine-blind consequences
(`BootDrive=0008`, `CurApName` unset) hold on every run.

⛔ **THE TAIL CLAIM IN THE PARAGRAPH ABOVE IS FALSIFIED (2026-09-03) — see the correction under
`1151-NEVER-RESUMED`.** `002d182e..002d18e8` DOES run and the `rts` DOES execute (3/3 at `TOP=1024`);
the `REACH … MISS` controls were `block_observers`-blind and the band zero was a `TOP=64` threshold
artifact. `BootDrive=0008` therefore still needs an explanation.
Primary: `docs/archive/2026-11/newworld-boot/I1151-REGION-WALK-CLEARED.md`.

**And the frame above it is named:** `jsr ([ExpandMem+$26e])` at `0x5000ee8e` -> RD `0x00084b30` ->
TVector `0x000845b0` -> **ROM PPC `0x5018792c`**, entered **once** and never returned (4/4 streams;
re-test/exit sites `5000eeba`/`eebc`/`eebe` = **0**). The native side is demonstrably alive
(`[[EM+$272]]` flips 0->1 near t=90 s), so this is a call that does not come back, not a dead
machine. `I1151-68K-TAIL-TERMINAL-STATE.md`.

⛔ **"The 4.4M transitions may be merely slow" is FALSIFIED for the terminal regime.** They are
2.0M deterministic loop iterations finishing in **4 s**, then ~230 68k instructions per 60 Hz tick
for 160 s. **Idle, not slow.** Lane demotion is real inside the loops and irrelevant after them —
which closes the door reopened earlier the same day.

Evidence: `docs/archive/2026-11/newworld-boot/I1151-REGION-WALK-CLEARED.md`

Conflicts with: `1151-VMINIT-IS-LAST-68K-INSN`
Resolution: {'1151-VMINIT-IS-LAST-68K-INSN': '1151-VMINIT-IS-LAST-68K-INSN'}

### `1151-GETVOL-NEVER-RAN` — CLOSED / SCOPED (claim narrowed, not overturned)

"`_GetVol` is never called" means no `_GetVol`/WDCB code ran anywhere in the boot

Refutation / closure evidence: The claim is bound to **ONE** authenticated 6-word signature `42a8 0012 a014 31e8 0016 0210` inside `MakeBootDriveWDRefNum` (`ppc-cpu.cpp:9093`). It means **THAT `$A014` never executed** — nothing more. Site 1 (`GetVolInfo`) executing is **fully CONSISTENT** with it; neither statement overturns the other.

### `1151-SELECTOR0-BROKEN` — CLOSED / REFUTED

Selector 0 of the `ptch`-420 `$FE06` bridge is broken / never returns

Refutation / closure evidence: I1151 §Spike 16: an **earlier StartVM-time selector-0 `$FE06` DID return** (run `20260901-193216.29362`, `r3=0`). Only the **late** instance fails (I1151 §Spike 21 A). Do not generalize the non-return to the selector. Related: the prior *"resumed at SRR0 `0x6806e1a4`"* finding is the **slot-1** continuation, **NOT** the `0x6806da60` slot-3 return point.

### `1151-FE06-RTS-NEVER-RAN` — **SCOPED — true only within the arena-gated view**

The `rts` at 68k `0x002d209e` executed 0 times, i.e. the wrapper never returned anywhere

Refutation / closure evidence: Run `/tmp/ss-slots/slot1/runs/20260902-112026.21189` under `NS_JIT_NO_CHAIN=1` **and** `NS_JIT_BTB_FASTPATH=0`: `[T68K-PC] r24=002d20a0 (insn 002d209e) executed 0 times`, positive control `r24=5000a69e (insn 5000a69c) executed 332 times`, and `r24=002d209c executed 1 times`. That is a **certified true negative within the arena-gated view**; the residual hole is **out-of-arena execution** (`NS_PROBE_68K_ALLBANDS` would close it). ⛔ Do **not** upgrade to "the `rts` never executed anywhere."

### `1151-WRONG-DURATION` — CLOSED / REFUTED (measured, two independent legs)

The VM-on park is a blown guest DEADLINE: after the shadow publishes the guest runs ~41x slower on the canonical lane, so a driver timeout / retry budget / timebase deadline expires that would not expire at native speed ("wrong duration, not wrong value")

Refutation / closure evidence: **Leg 1 - scale invariance.** `NS_TIME_SCALE` (an EXISTING knob, 1..16, `main_unix.cpp:3143-3150`) makes the guest clock run fast relative to work, i.e. mimics a slower CPU. Scored with `NS_M18_BOOT_LADDER=1`: scale 1 / 4 / 16 burned **13,036 / 38,431 / 158,671** guest ticks in ~148 s and landed **bit-identical** - same shadow hash, `bootdrive=0008`, `defvcbptr=0017b1e0`, `vec64=5000ec50`, SYSV/READY 0/0 in every arm. **12.2x the guest time, identical work, identical state.** Landmarks arrive at the same WALL-CLOCK time, not the same tick count. (x16 is stochastic - 3 of 5 derail early - so the load-bearing comparison is scale 1 vs 4, where neither arm derails.) **Leg 2 - positive control proving the test had power.** VM-**off** at x16 often loses the boot volume outright (`bootdrive=ffff`, `vec64` still in ROM) - almost certainly the documented 1500-tick boot-volume deadline at `0x50003690` expiring in ~1.6 s wall. So the knob demonstrably CAN break a boot by timeout - and a genuinely time-governed failure lands in a **visibly different, EARLIER, divergent** state. The park does not move at all. **Under-powered-observation objection retired:** a **3,598 s** run (`[BOOT-LADDER] SUMMARY armed=1 elapsed=3598.934 samples=3561 unreadable=0 view=MEASURED ticks=0004bc26`) saw all four landmark changes in the first **7 seconds** and nothing for the remaining 59 minutes, while burning 310,310 guest ticks (~5,172 s of guest-perceived time) - so the guest was demonstrably alive and clocking throughout. At 41x that is ~88 s of pre-VM-equivalent work with zero progress, versus ~15 s for the prior 600 s runs. ⚠ **Epistemic limit, stated rather than papered over:** no finite run can *prove* "hang" over "slow". The weight rests on scale invariance plus the positive control, not on the long run. **Correction to the record made by this lane:** the canonical lane's justification is a **live-PTE-change invariant**, NOT WIMG cache-inhibit - no such test exists on that path. The invariant is real; never-cache / never-chain / full-page-walk-per-compile is a conservative **over-approximation** of it, and a translation-keyed cache invalidated on PTE generation would honour it without the 41x. That is **[#1164](https://github.com/khawkins98/NewSheep/issues/1164) (performance)**, explicitly **NOT the wall**.

> ⚠ **ANNOTATED 2026-09-16 — instrument caveat on Leg 1. This is NOT a reopen under Rule 1: no new
> overturning datum is claimed, the verdict above is unchanged, and the impact on it is UNMEASURED.**
>
> - **The knob is not uniform (VERIFIED in `origin/main` source, per [#1616](https://github.com/khawkins98/NewSheep/issues/1616)).**
>   At `NS_TIME_SCALE=S>1`, TB/DEC, the `EventScheduler` timers and the Mac wall clock are dilated,
>   but not the rest. The host `Ticks` rider in `tick_func` adds `S` per host tick (the rate scales,
>   in steps of `S`). The guest `Ticks` ownership handoff runs only when `g_time_scale == 1`. The
>   synthetic PIC `0x19` tick, the host-IRQ `INTFLAG_VIA` cadence and `irq_tick_due` stay at 60 Hz of
>   host time, i.e. 60/S Hz of guest time. So Leg 1's tick counts at x4/x16 do not show that every
>   guest-visible clock was dilated by the same factor, and Leg 2's positive control used the same knob.
> - **Runtime consequence, different medium (VERIFIED as log values in [#1616](https://github.com/khawkins98/NewSheep/issues/1616), one run each).** ROM 9.0.1
>   x VM on x `photoshop701-clean-benchmark-v2.dsk`: the x4 arm exits `ticks_unix60=86400 ticks_guest60=1
>   owner=0` (the host rider never retired) while the x1 arm logs `OWNER=guest`. That the rider and the
>   authentic writer then both wrote `Ticks` is SUSPECTED, not traced. This is not the medium Leg 1 ran on.
> - **Related mechanism class ([#1608](https://github.com/khawkins98/NewSheep/issues/1608)).** On the same
>   ROM 9.0.1 x VM on x `photoshop701-clean-benchmark-v2.dsk` arm, host load changes the guest outcome. A
>   SIGSTOP/SIGCONT throttle of one emulator from the first post-publish sel-7 call stops the paging job at
>   64 pages in six runs, three of which post `SysError(113)` 3-6 s after the throttle is released
>   (VERIFIED from the logs; 20/80 or 10/40 ms duty cycles; 50/50 and 200/200 did not stop at 64). The mechanism, a guest-side timeout, is SUSPECTED.
>   Compensating TB/DEC/VIA/event_sched for stopped time split 1-1 at n=2 (inconclusive); the
>   uncompensated `Ticks` clock is the leading candidate (SUSPECTED). That is the "blown guest
>   deadline" class this row closed, on a different arm and phase from the [#1151](https://github.com/khawkins98/NewSheep/issues/1151) park.
> - **Cross-reference.** `1151-HOST-TICK-JITTER-IS-THE-COUPLING` extended this row onto the tick-cadence
>   axis and states that it says nothing about a host loaded past `cpu_per_wall` 1.0; [#1608](https://github.com/khawkins98/NewSheep/issues/1608)'s
>   throttle is past that scope.
> - **Not established here:** that Leg 1's arm was perturbed by the non-uniform clocks; that the
>   [#1151](https://github.com/khawkins98/NewSheep/issues/1151) park is time-governed; any mechanism for [#1608](https://github.com/khawkins98/NewSheep/issues/1608). A reopen needs the Rule 1 block with a
>   uniform-clock instrument ([#1616](https://github.com/khawkins98/NewSheep/issues/1616) design, boot-unvalidated) and a new datum.
>
> ⚠ **ANNOTATED 2026-09-23 (source read, not a reopen; verdict unchanged).** Two points in the
> annotation above are stale or incomplete
> ([#1616 correction](https://github.com/khawkins98/NewSheep/issues/1616#issuecomment-5799080446)):
> - "The guest `Ticks` ownership handoff runs only when `g_time_scale == 1`" was true of the Leg 1
>   binary and is **not** true of current main. [#1617](https://github.com/khawkins98/NewSheep/issues/1617) made `guest_clock_trace_sample` gate on
>   `handoff_enabled` alone.
> - "Dilated" TB/DEC means scaled **host** time. `g_virt_clock` is host `SYSTEM_CLOCK` × S, so no
>   arm of Leg 1 or Leg 2 ran on a guest-paced clock. Instruction-paced time is
>   [#1938](https://github.com/khawkins98/NewSheep/issues/1938), and its determinism instruments
>   (`NS_RTC_EPOCH`, `NS_DETLOG`, `ss-determinism-diff`) are the uniform-clock tooling a reopen
>   would now start from.

### `1151-PTE-WRITES-DROPPED` — CLOSED / DISSOLVED (the premise was false)

The guest issues `VMSetPTEntryGivenPage` 5,808 times on an arm that measures 0 valid PTEs, so our emulator DROPS or MISROUTES the guest's PTE stores

Refutation / closure evidence: `f226dc8e0` joined both measurements in ONE boot, one process, one exit: `valid_ptes=0 read_failures=0` alongside `[REACH] 0x002d21c4 HIT (in-arena hits=5808)` and control `0x5000a69e = 657`. Neither prior number was an artifact. **Selector 20 does NOT write a PPC PTE** — the NanoKernel's "PTEntry" is a **68040 PAGE DESCRIPTOR**. Register capture at the `$FE06` word (D0 reads exactly `0x14`): `A0=0x00068031 A1=0x64` and `A0=0x00478435 A1=0x474`, both with `0x800 M68pdInHTAB` **CLEAR**, so the kernel's own decode never touches HTABORG. Located by READ-BACK, not inference: `FPL+(0x64<<2)` went `0x00000000 -> 0x00068031` and `FPL+(0x474<<2)` went `0x00000000 -> 0x00478435` within one process, byte-identical to the captured args. Independently corroborated by primary RE source (`3e92badfd`): selectors 19/20 are pure 68k-descriptor bookkeeping; only `VMMarkResident`/`QuickCalcPTE`/`PutPTE` create PPC PTEs.

### `1151-CENSUS-NONIDENTITY-HEADLINE` — CLOSED / REFUTED (true but licenses nothing)

"64,035 of 64,035 resident FlatPageList rows are NON-IDENTITY" is evidence that our memory model is wrong

Refutation / closure evidence: `870a7c154`: resolved by index range it is ONE monotone injective map (64,035 distinct frames) with four **SKIPPED RESERVED REGIONS** — the vector pages `0..0x3fff`, `0xc00000..0xe57fff` behind DBAT0 (ROM shadow), `0xeff000..0xffffff` behind DBAT1 (68k arena), and the NK/HTAB top. That is identity-plus-reserved-hole-skipping, an **authentic** structure, and **the healthy QEMU control shows the SAME `+0x4000` base for its own first 3,068 rows**. The census's decision rule was keyed on this row alone; it cannot carry it. ⚠ What SURVIVES is the quantity the census called vacuous: 0 valid PTEs vs 11,147, 0 InHTAB vs 10,575, 0 backing-marked vs 594.

### `1151-BOMB-STALE-CODE` — CLOSED / REFUTED

The 68k illegal-instruction System Error on the lane-latch suppressed arm is caused by executing STALE TRANSLATED CODE — code cached for an EA whose mapping has since changed

Refutation / closure evidence: `6f18676cc`: **0 byte mismatches across 198 distinct (pc,opcode) events in 19 runs**, each event re-reading its own PC through BOTH the flat NATMEM view AND the live architectural translation. `NS_M18_CODE_COHERENCY` compile-time block fingerprints: `flat_stale=220` **IDENTICALLY on both arms — including the LATCHED control, which caches nothing (`resident=0`)** — so it is ordinary pre-publication RAM reuse, not a suppression effect. `flat_stale_resident=0` at the bomb and at exit in every suppressed run; `arch_shear` never differed from `flat_stale`. Corroborated by `NS_JIT_NO_CHAIN=1` (n=2), which does not change the bomb. ⚠ ONE named mechanism ruled out, NOT the class.

### `1151-FPL-TWO-REGIMES` — CLOSED / REFUTED (measured false twice; never measured true)

`KDP+0x6b0` carries TWO REGIMES — pre-VM the NK's physical free list, post-VMInit a System-heap buffer indexed by logical page — so a census may have read the wrong array

Refutation / closure evidence: The claim is **re-cited from unvendored sources and was never measured**. `870a7c154` proved the array SELF-DESCRIBES: `prevm [KDP+0x6b0]=0x00376000`, `exit=0x0037a000` — the same 1 MB buffer in two coordinate systems (our EmulOp converts EA->PA); it lives at EA `0x376000` = logical pages 886..1141, and rows 886..1141 are exactly the 256 rows carrying attribute `0x435` with frames `0x37a000..0x479000`. **Index = EA page, origin = 0, proven by self-reference.** The archivist separately found `incomingFlatPageList` is byte-identical to the post-VMInit `pageArray` and that **no live pre-VM read of that array exists anywhere in the tree**. ⚠ The banked "5,885 InHTAB rows / 411 invalid PTEs" figure could not be reconciled with either stage — its source doc sits on an unmerged branch, so it is a DIFFERENT RUN, not a different regime. This claim was used as the primary reason to doubt the census; it was not a sound basis.

### `1151-V0224-TRAMPOLINE-BLOCKER` — CLOSED / REFUTED (measured)

Running the disk's own v02.24 ROM on our emulator is blocked because it needs a v02.24-derived `MacOS.elf` trampoline

Refutation / closure evidence: `md5` of `/tmp/newsheep/dump-9.0.1/MacOS.elf`, `…/2001-12-19 - Mac OS ROM 9.0.1.rom.src/MacOS.elf` and `…/2001-07-30-MacOS-921.rom.src/MacOS.elf` are **all `1300a95e1a243c582c6c7d619075075a`** — one binary across ROM variants. `rom_variant_classifier.py`: `2001-07-30 - Mac OS ROM 8.4.rom` = `0x0224000c` (v02.24, the family QEMU boots) vs 9.0.1 `0x0227000c` (v02.27); `assets.toml` registers `[assets.rom-newworld-921]`; `sheep doctor` reports `[ok] [boot] rom-newworld-921`. The stale claim lives at `I1151-VM-ON-FINDER-INVESTIGATION.md:46-47` (text kept, correction box added). ⚠ **A bringup experiment is IN FLIGHT — this closes the BLOCKER only; it does NOT claim a v02.24 arm boots.**

### `1165-V0224-ALLOWLIST-IS-THE-WALL` — CLOSED / REFUTED (intervention, one variable)

Our ROM allowlist on the live guest-DSI route is what stands between v02.24 and whatever is past the [#1151](https://github.com/khawkins98/NewSheep/issues/1151) park — v02.24 was observed flipping BootDrive and inside live guest paging where v02.27 never flips it, so removing the refusal should let it go further

Refutation / closure evidence: `docs/newworld-boot/I1165-V0224-MMU-AUTHORIZATION.md` §4. The allowlist was protecting **two hard-coded handler physical addresses**, not a behaviour; v02.24's own addresses were measured by signature in its decoded image (DSI system `0x003132a0`, mem-retry `0x003135c0`, ISI `0x00313960` — deltas **−0x20 / +0x20 / +0x20**, opposite signs, so no uniform shift exists). With the measured row admitted behind default-off `NS_M18_V0224_MMU_AUTH`, the v02.24 VM-ON park arm **no longer aborts** (2/2, full 150 s, `TIMED_OUT=1`) — and lands on **the same park as its v02.27 control in the same batch** (`hwm` 18958/19229 vs 18949, no `[SYSV]`/`[READY]` in any arm). The gate-off arm on the same binary and medium reproduces `[GUEST-DATA-MMU] FATAL pc=000abcf8 op=b4df0020 ea=3f91c000 status=1 reject=1` verbatim, `EXIT=134`. ⇒ **"v02.24 gets strictly further" was about where each arm STOPPED, not how far it could go.** ⚠ Scope: this closes the *authorization* gap only. The `route=dsi` receipt is **absent** on the gate-on arms, i.e. the DSI preflight was never consulted there — the DSI row is installed and unit-tested but was **not** exercised by a live fault in these runs; the ISI row was. No default was flipped.

Instrument: `NS_M18_V0224_MMU_AUTH` · Evidence: `docs/newworld-boot/I1165-V0224-MMU-AUTHORIZATION.md`

### `1151-TAIL-DISPLACED-COPY` — CLOSED / REFUTED (measured, killed four ways)

The real 68k code at `0x004791e2`, exactly `+0x4000` above the fill at `0x004751e2`, is a **displaced copy** of the module — i.e. the `+0x4000` shear relocated the same bytes ([#681](https://github.com/khawkins98/NewSheep/issues/681) "logical 0 -> physical 0x4000")

Refutation / closure evidence: `631aa0919` (`I1151-BOMB-POINTER-PROVENANCE.md`) kills it three ways, **each a read, not an argument**: **(1) mid-instruction** — `0x004751e2 + 0x4000 = 0x004791e2` falls *inside* `move.l #$ffffbf95,-(a7)` at `0x004791e0`; a `jmp (a0)` to a displaced routine lands on its **entry**, and the nearest entry is `0x004791f6`, `0x14` bytes away. **(2) no seam coincidence** — with the scan widened to +/-4 MB and both ends labelled `real-boundary`, the fill run `[0x003bb400,0x00478be4)` matches **no** shadow seam: start `+0x43400` off, end `+0xbe4` off, and the end is **not even page-aligned**. **(3) it is simply where the hole ends** — above the run is **zeros** until `0x00479000` (`first_other=00479000`), the first populated page; `0x004791e2` is `0x1e2` into it. **(4)** `73a5f83f6` retires it for a better reason: `pa - ea = 0x4000` produces a physical-only **TAIL**, not a displacement — `0x004751e2` is inside the clobbered tail and `0x004791e2` is past `union_end = 0x479000`. ⚠ Sub-refutation also closed: the fill is **not** an unloaded-code hole but a **NanoKernel table** the NK itself writes one bit at a time by `rlwimi` (`7548ec10f`, confirmed live by `73a5f83f6`); and the base `0x00475092` is a **caller-pushed 68k stack parameter**, not systematically wrong — sibling records in the same array carry bases in populated memory.

### `1151-SELECTOR-WRITERS-ABSENT` — CLOSED / REFUTED (same binary, same medium, one variable)

A Finder-reaching QEMU boot issues **five VM-state-WRITING** VMDispatch selectors we never issue (`2 VMFinalInit`, `8 VMMarkBacking`, `19 VMGetPTEntryGivenPage`, `20 VMSetPTEntryGivenPage`, `23 VMMarkUndefined`), and our `VMInit` is called once and never returns — naming the missing operations behind the 0-PTE structural differential

Refutation / closure evidence: `0c8dba358` (`I1151-VMINIT-RETURN-LANE-AWARE.md`, branch `agent/1151-vminit-return`): **both halves are artifacts of one instrument gate.** We **do** return from the late `VMInit` (the 68k `rts` at `0x002d209e` executes) and we **do** issue all five writing selectors — receipt-ON arm: sel 2 HIT 16, sel 8 HIT 112, sel 23 HIT 48, **sel 19 and sel 20 HIT 5,808 each**; a lane-demotion-suppressed arm reaches the same verdict with no receipt at all (sel 8 HIT 127,253). Boot outcome **unchanged**, hwm ~19.4k both arms, fatal=0. **The blindness, read from source:** `NS_M18_REACH`'s unconditional latch sites (`ppc-cpu.cpp:31464`, `:32212`) live in the **legacy** dispatch loops that the VM-shadow publish routes away from, and the post-publish arena copy (`ppc-cpu.cpp:33219`) fires only inside `ns_m18_vm_postpublish_receipt_postanchor_active()`, which requires `NS_M18_VM_POSTPUBLISH_RECEIPT` enabled and at `state==3`. Receipt **off** reproduces the published difference set **exactly**; receipt **on** dissolves it. ⛔ **Standing consequence: every 68k reach measurement taken across the VM-shadow publish without that receipt armed is a NON-MEASUREMENT.** ⚠ The QEMU census (`I1151-QEMU-SELECTOR-CENSUS.md`, `3f86d818b`) is not withdrawn — its **QEMU-side** enumeration and the live selector stub table at `0x002d2080` stand; only the **difference set** is void.

### `1151-UNMAPPED-87M` — CLOSED / REFUTED (zero construct validity; the value is ENTAILED)

`unmapped = 87,812,153` in the guest page-table census is evidence that the guest runs translated over ~87.8 M accesses for which it installed no translation — "every one a DSI on hardware"

Refutation / closure evidence: `88aeb4966` (`I1151-OFFLINE-VM-FORENSICS.md` §2, branch `agent/1151-offlineforensics`). Two mundane explanations were eliminated first (BAT-arena aliasing — `DBAT0=ffc0007f/00c00043`, `DBAT1=6800001f/00f00043`, so the 68k shadow arena **is** an architectural DBAT and the classifier was not blind to it; and MSR writes mistaken for accesses). The defect is **construct validity, provable by arithmetic on the census's own line** (`checked=146271802 identity_ok=58472541 REMAPPED=0 unmapped=87812153 dr1_seen=87801049 dr0_seen=58474505`): `unmapped - dr1_seen = 11,104` (**0.0126%**) and `identity_ok - dr0_seen = -1,964` — a **tautology by construction**, since `paged_mmu_translate_access` (`src/machine/paged_mmu.cpp:425`) returns `pa = ea, true` immediately when `MSR[DR]=0`, **before** any BAT or HTAB is consulted. And `forced_dr1{unmapped=146,287,410}` = 100.01% of `checked`, i.e. **zero** of the 146 M accesses hit either installed DBAT. Given `valid_ptes = 0` (the 2 MB HTAB is **byte-wise all zero**), **`unmapped == dr1_seen` is entailed with certainty; it cannot take any other value.** The count does not shrink — it collapses to **zero epistemic content**: it is `dr1_seen` relabelled. The census itself flagged it "not interpretable"; **Verdict 3 of `I1151-PAGE-TABLE-CENSUS-VERIFICATION.md` (`870a7c154`) OVER-READ it** and that verdict is withdrawn. ⚠ The **350,252 post-publish `DR=1` MSR writes** measured in the same doc are a separate, still-standing observation — do not retire them with this row.

### `1151-TAIL-MODULE-CLOBBERED` — CLOSED / REFUTED (measured, with positive control)

The `0x00000080` fill in the VM-shadow physical-only tail overwrote a guest module that had been loaded there first, i.e. the NanoKernel page-array walk CLOBBERED live code (front C of `I1151-VM-PAGE-ARRAY-TAIL-OWNER.md`)

Refutation / closure evidence: `7260e9c31` (`I1151-TAIL-OWNER-FALSIFICATION.md`, branch `agent/1151-falsify`, three live `heavy-finder-v0227` boots, `EXC-NK] FATAL` = 0 in every run). The tail-owner document was derived **entirely offline**; this lane measured it with its own instruments (`NS_1151F`, `NS_1151F_CF`). Fronts **A** (the NK walk really does reach the tail — `fill80` runs continuously from `0x003bb400`, array entry `0x10900` = `configured_pages`, to `0x00478be0`, with a positive control reporting `fill80=0` for the 4 KiB below the array base and the 16 KiB above its end) and **B** (the store lands flat; the detached snapshot never sees it) **SURVIVE**. Front **C is KILLED**: nothing was there to clobber. Front **D** (is the collision causal?) is **UNSETTLED** but its counterfactual is killed; front **E**'s gate enumeration is complete but the gate is **mis-named**. ⛔ Do not cite `I1151-VM-PAGE-ARRAY-TAIL-OWNER.md`'s clobber narrative without this row.

### `1151-TAIL-ROUTING-CAUSES-BOMB` — CLOSED / SPLIT: routing defect **CONFIRMED**, causal claim **REFUTED**

Our SUBPAGE VM-shadow tail routing is the defect that causes the `0x0047601e` bomb — correcting the routing should clear the park

Refutation / closure evidence: `0b0cd0741` / `1bf47809e` (`I1151-TAIL-ROUTING-CAUSAL-TEST.md`, branch `agent/1151-tailfix`). Fifth in the series, and the first to **build the intervention the diagnosis implies and boot both arms** (`NS_M18_VM_TAIL_PHYS`, default-off, two levels, SUBPAGE-only, geometry-derived and never hard-coded; disarmed runs emit byte-identical codegen). **(1) The routing defect is REAL and is an exact two-way swap** — proven byte-for-byte against a control at the same addresses at the same live moment: with the intervention off, flat guest memory holds the NK page-array fill and the detached snapshot holds real 68k code; with it on they are exactly exchanged, and neither storage is a copy of the other. **CONFIRMS.** **(2) It does not cause the bomb** — `FAULT_PC=0047601e` fires identically in the control and in the fully-corrected arm. Per the lane's pre-registered categories that is **KILLS IT** for the causal claim. **`0x0047601e` is unexplained again.** ⚠ No claim is made about the `HOST_ALIAS` branch: it installs physical backing inside the `NATMEM_EMU` view, is materially different, and was untested.

Instrument: `NS_M18_VM_TAIL_PHYS`

### `1151-LOST-COMPLETION-IRQ` — CLOSED / REFUTED (measured at the device, with in-run positive controls)

The ATA park after command **[#859](https://github.com/khawkins98/NewSheep/issues/859)** is a LOST COMPLETION INTERRUPT — the device's INTRQ for the terminal command was never raised, was masked by `nIEN`, or was dropped before the guest saw it, so the driver waits forever for a completion that never arrives

Refutation / closure evidence: `3e263004e` (`I1151-ATA-859-COMPLETION.md`, branch `agent/1151-ata859`, worktree `/private/tmp/ns1151-ata859`, binary `3ff0a65e2400de35ea59b52d2be9186b`; four runs T1-T4, private COW clone of `target-921-classic-hfs.dsk`, `[NW-VM-SHADOW] INSTALLED`, `EXC-NK] FATAL` = 0, arms read from `<RUNDIR>/launch`). `NS_M18_ATA_ACCESS_RING` captured the last four taskfile accesses: the final data word of the 18th sector retires the command and **raises INTRQ** (`irq_pending 0->1`, `irq_asserted 0->1`); the guest reads AltStatus (correctly non-clearing) and then Status, which **clears it** (`irq 1/1 -> 0/0`). `nIEN` was not masking — the issuing routine writes `8` to Device Control (`stb r10,0x160(r28)`, `r10 = 8`) before every command. Whole-run counters agree on both arms: latched `raises=5468 lowers=5468`, suppressed `raises=6227 lowers=6227`, both ending `irq=0 pending=0`, and `lowers` is incremented **only** by a Status read (`clear_irq`, `dev_ata.cpp:861`) or a soft reset. Terminal device state `status=0x50` (DRDY\|DSC), `error=0x00`, `cmd=0x00`: no error, no BSY, no DRQ, nothing in flight. **The completion was raised AND consumed.** The divergence also reproduces on an independent binary and a fresh disk (terminal `cmd=30 sc=12 lba=00:06:30`, WRITE SECTORS 18 sectors, LBA 1584 = the HFS+ allocation bitmap), so it is not a sibling-tree artefact. ⚠ What survives is only that **[#860](https://github.com/khawkins98/NewSheep/issues/860) is never *submitted*** — that is a guest-side non-issue, not a device-side loss.

Instrument: `NS_M18_ATA_ACCESS_RING` · Binary MD5: `3ff0a65e2400de35ea59b52d2be9186b`

### `1151-859-860-TWELVE-BYTES` — CLOSED / VOID (instrument artifact; the question does not refer to anything)

The latched and suppressed arms diverge at a guest **test** in the twelve bytes between the two PCs the ATA command ledger reports for [#859](https://github.com/khawkins98/NewSheep/issues/859) and [#860](https://github.com/khawkins98/NewSheep/issues/860) (`0x000b4234` vs `0x000b4240`) — i.e. "why does the latched arm never reach `0x000b4240`?"

Refutation / closure evidence: `3e263004e` §2. `AtaCmdRingRecord::pc` (and `AtaAccessRingRecord::pc`) is **`ns_jit_last_block_pc`**, published at the **JIT block-entry dispatch hook** (`ppc-cpu.cpp:31618`, "[#284](https://github.com/khawkins98/NewSheep/issues/284): publish block-entry PC for MMIO-path guest-PC attribution"). With `JIT_BLOCK_CHAINING=1` a chained block never passes through dispatch, so the field is the **last DISPATCHED block entry, not the executing instruction** — the record's own struct comment already says "issuing PPC **block**". There is exactly **one** command-register store site, `0x000b4240`; the twelve bytes between the two reported PCs contain **no branch, no test and no wait** (a TOC restore, a flag store, and the opcode load). Both PCs are two dispatch entries reaching the **same store**. Corroborated across the rest of the ledger: `pc=0x000b2ab8` is a `nop` (the return slot of `bl 0xb3fe0`) attributed to a Status read at `0x000b2acc`, and `pc=0x000b5f88` is a function *entry* attributed to a Status read several instructions earlier in the chained predecessor. **The latched arm reaches `0x000b4240` 859 times.** The whole-tail PC change is a systematic change in where the JIT dispatched, i.e. an observation about our translator, **not a guest predicate**. ⛔ Standing consequence: never read a `ns_jit_last_block_pc`-derived `pc` field as an instruction address.

### `1151-BRIDGE-LOST-AT-PUBLISH` — CLOSED / REFUTED **on its own pre-registered second limb** (the premise HOLDS; the consequence does not)

The VM publish LOSES the arena's EmulOp/`EXEC_RETURN` F-line bridge: the arena 68LC040 emulator raises its `0xfe41` sentinel at the sealed raise stub in `[0x6806d700,0x6806d800)`, and the two installations that intercept it are the JIT codegen hook (`emit_emulop_fline_bridge`) and the `do_interpret` hook — the latter guarded on `execute_depth > 1` because "the depth-1 main 68k stream gets its bridge from the JIT codegen hook". The VM-shadow publish demotes depth-1 arena execution off the JIT into `do_interpret`, so neither installation covers it and the sentinel becomes a genuine 68k vector-11 F-line that never returns to the host

Refutation / closure evidence: `a2cbea8e6` (`NS_M18_BRIDGE_CENSUS=1`, default-off, branch `agent/1151-bridge`, worktree `/private/tmp/ns1151-bridge`; COW per run, **4 latched + 3 suppressed** complete runs, 0 `EXC-NK FATAL`, 0 SIGSEGV). **Premise CONFIRMED:** post-publish the latched arm shows **266,228 / 266,963 / 274,276 / 274,560** depth-1 arrivals in the raise-stub band inside `do_interpret` — depth-1 arena execution really is demoted off the JIT. **Consequence KILLED:** arrivals at the raise PC `0x6806d764` itself are **ZERO**, in every run, at every depth, in both phases; the per-word histogram shows the arena executing `0x6806d770-0x6806d7a8` and `0x6806d7c8-0x6806d7fc` and **never the raise word**; `escapes 0`, `sentinel_fe41 0` — **no vector-11 F-line is delivered at all. The bridge is not lost; the raise is never issued.** Positive control PASSES: JIT-derived pre-publish bridge calls are **552/552** handled on BOTH arms in every park-disk run (and ~18,000 on a VM-off medium that reaches Finder), so the zero is a **measured** zero. ⚠ **Carried forward, and this is the part other lanes keep re-finding under other names:** from the LANE-BLIND in-bridge counter (valid on both arms), post-publish bridge calls are **LATCHED 0 vs SUPPRESSED 278** — the arena's host round trips really do cease on the latched arm — **but the histogram shows it LOOPING, not blocked at a lost F-line, so the cause is UPSTREAM of the bridge.** ⛔ The `do_interpret` band counters are INTERP-LANE-ONLY and read zero by construction on a JIT-served arena; never compare them across arms (the suppressed arm self-reports that blindness by printing its raise PC as `UNSET`).

Instrument: `NS_M18_BRIDGE_CENSUS`

> ⚠ **SCOPED 2026-09-23 (not a reopen; the closure stands for the stack it measured).** "No vector-11
> F-line is delivered at all" was measured on the 2026-09-02 [#1151](https://github.com/khawkins98/NewSheep/issues/1151) park stack, where post-publish arena
> PCs ran in the legacy JIT lane. On the later VM-on recipe stack, post-publish arena PCs run in
> `do_interpret`, and depth-1 EmulOp F-lines **are** raised there ([#1451](https://github.com/khawkins98/NewSheep/issues/1451)). [#1883](https://github.com/khawkins98/NewSheep/issues/1883) TD2 (ROM 9.0.1 NewWorld
> v02.27 x guest VM ON x `photoshop701-clean-benchmark-v2.dsk`, `NS_M18_INTERP_EMULOP_DEPTH1` unset,
> n=1, VERIFIED) refused 4,485 depth-1 `fe73` arrivals at `0x502fcf08` and then took `$AF0 = 000a`
> ([result](https://github.com/khawkins98/NewSheep/issues/1883#issuecomment-5795932961)). The depth-1
> bridge ([#1568](https://github.com/khawkins98/NewSheep/issues/1568)) is default-ON since PR [#1946](https://github.com/khawkins98/NewSheep/issues/1946). Do not carry this row's zero forward to the current
> stack.

### `1151-SWALLOWED-OPCODES` — CLOSED / REFUTED (full enumeration, with a reproduced positive control)

The NanoKernel's page-fault / pager entry sequence contains an instruction our decoder does not know, which the `ignoreillegal` fall-through in `execute_illegal` discards with no receipt — so that path is structurally dead regardless of any MMU work

Refutation / closure evidence: `a7e46fc94` (`NS_ILL_CENSUS=1`, default-off, branch `agent/1151-swallowed`, worktree `/private/tmp/ns1151-swallowed`; `heavy-finder-v0227` + `target-921-classic-hfs.dsk`, two arms). The census enumerates the silent disposal bucket by identity (`primary<<10 \| xo` for the XO-bearing primaries 4/19/31/59/63, else `primary<<10`), with first PC and first raw opcode word per identity, split PRE- vs POST-publish on `ns_m18_vm_shadow_active_flag`, capped at 64 identities per phase **with an explicit overflow row so a full table cannot lie by omission**. Placed at the LAST fall-through, after the `twi`/`tw` trap arm has returned, so it counts only what is actually discarded; it covers **both** engines, because the aarch64 JIT `return false`s on any unknown opcode and the interpreter then retires it here. **RESULT: only `tlbie` and `tlbsync`, on both arms.** Positive control reproduced exactly — `tlbie` **256** pre-publish and **31,747** post-publish with the instruction-lane demotion suppressed. **Zero overflow, no third identity, no FPU F-lines. Nothing else is being swallowed.**

Instrument: `NS_ILL_CENSUS`


> ⚠ **ADDENDUM 2026-09-24 ([#1621](https://github.com/khawkins98/NewSheep/issues/1621) design Q8, zero boots, VERIFIED from ROM and source).** The two
> swallowed ops have no decoder entry (`ppc-decode.cpp`), so they reach `powerpc_cpu::execute_illegal`,
> and `ignoreillegal` defaults to **true** (`prefs_items.cpp`), so they are silently dropped; with it
> false the emulator aborts. The NK issues `tlbie` at 7 sites (`00f10b60`, `00f138dc` on the
> `0x00f135a0` nested-DSI path, `00f14f64`, `00f150c0`, `00f155f0`, `00f19af8`, `00f2253c`) and
> `tlbsync` at 6, `tlbia` at 0, in the architectural pattern (clear V, store PTE word 0, `sync; tlbie;
> tlbsync; sync; isync`). "Dropping them is harmless today" is SUSPECTED (no default-on lane caches a
> PTE translation); it becomes a correctness bug once [#1621](https://github.com/khawkins98/NewSheep/issues/1621) S2's software TLB exists
> ([Q8](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5806067110)).

### `1151-ATA-PRODUCER-UNKNOWN` — CLOSED / NAMED (measured, with a 320/320 intrinsic control and the guest's own ABI marker)

The client that submits ATA commands (and that stops submitting at the park) cannot be identified, and/or the ATA ledger's PC fields name it

Refutation / closure evidence: `29c5fa4fa` (`I1151-ATA-PRODUCER-NAMED.md`, branch `agent/1151-ata-860-producer`, base `8a481dbea`; seven runs on three binaries, `EXC-NK] FATAL` = 0 in every one, private `--clone-ata` COW clones, three Finder controls PASSing `[SYSV]`+`[READY]`). `NS_M18_ATA_CALLER` (default-OFF, read-only, exit-only) takes an **architectural** register snapshot at each command-register write - the shared `powerpc_registers` both engines write back, reached through the MMIO device callback that the JIT, the interpreter, the guest-data-MMU path and the Mach-fault path all converge on - and walks the PowerPC back chain. The stack is **byte-identical in 856/856 park records and 320/320 Finder records**: KeyLargo bus driver `0x000b4240` <- `0xb2db0/0xb2f50/0xb31c8/0xb3b7c` <- ROM ATA Manager `0x501d3c68..0x501d48c4` <- `NativeATAMgr` `0x501d49a0` (exported TVector `0x501d4940` per ADDRESS-CODEX, disassembly-confirmed) <- Mixed Mode dispatcher `0x500ecac0` (the return slot of `bctrl` through r12). The crawl stops at a frame whose back-chain word is **ODD in 320/320 records on both arms** = the PowerPC Mac OS **switch-frame** marker for a 68k<->PowerPC transition; its `+8` (saved LR) reads `0x500ecac0` 320/320 and its `+0x14` (saved RTOC) reads `0x0008cd04` 320/320. **The producer is 68k Mac OS calling the ROM ATA Manager synchronously through Mixed Mode - one producer, no deferred queue.** `tools/hfsplus-lba-resolve.py` resolves what it was doing: the terminal burst is bitmap reads (blocks 4-5) -> HFS+ Volume Header + HFS wrapper MDB reads -> writes of the Volume Header, two `CatalogFile` nodes and the `AllocationFile` = a **File Manager volume flush after a block allocation**, matching the offline `VM Storage` resize receipt. The whole 856-command stream occupies **1.138 s**, followed by ~119 s of silence: a stopped client, not a slow disk. ⚠ What is NOT settled: whether the missing next request is an unraised VM page-in or a symptom of an unrelated 68k stall. ⚠ The 68k caller's PC is NOT named - the crawl stops at the switch frame by construction; decoding its extension is the next step. ⛔ Standing consequences: the ATA ledger PC fields name **neither** the client nor an instruction; `r24` is not a 68k-PC oracle inside a PowerPC excursion (0 on every park record); and the instrument's own first control (`r0 & 0xff == command`) is **defeated by the register allocator** - it printed `control_ok=0` and INCONCLUSIVE on all three arms until replaced by the r28/LR control.

Instrument: `NS_M18_ATA_CALLER`

### `1151-794-VS-860-ONE-ORDINAL` — CLOSED / VOID (they are different ARM PAIRS)

The ATA first-divergence ordinal is a single number, so [#794](https://github.com/khawkins98/NewSheep/issues/794) and [#859](https://github.com/khawkins98/NewSheep/issues/859)/[#860](https://github.com/khawkins98/NewSheep/issues/860) must be reconciled into one

Refutation / closure evidence: `29c5fa4fa` §4. "[#859](https://github.com/khawkins98/NewSheep/issues/859)/[#860](https://github.com/khawkins98/NewSheep/issues/860)" is VM-on **latched** vs VM-on **lane-suppressed** (`NS_M18_VM_SHADOW_LANE=legacy`, a knob that does not exist on `feat/1148-vm-file-mapping`); "[#794](https://github.com/khawkins98/NewSheep/issues/794)" is VM-**on** vs VM-**off** (`NS_M18_CLASSIC_VM_DISABLE`). Different comparisons cannot share a first-divergence ordinal, and both are real. Offline resolution also dissolves the sharper reading of [#794](https://github.com/khawkins98/NewSheep/issues/794): `0x81d65` and `0x83acf` **both** resolve to `/System Folder/System`, **resource fork** (blocks 66281 and 67222; the identical predecessor [#793](https://github.com/khawkins98/NewSheep/issues/793) at `0x81b9b` is block 66224 of the same fork) - a *sequence* divergence inside one producer's read stream, not a change of producer, exactly as the single-producer result requires. ⚠ **Ordinal hygiene:** on this base the park arm issues **856** commands (829 reads) on every run; the portable invariant is `[ATA] read=829`, never a command ordinal.

### `1151-NO-PAGEIN-SYNTHESIS` — CLOSED / SPLIT: **FALSE as the cause of the [#859](https://github.com/khawkins98/NewSheep/issues/859) park**; **TRUE as a standing defect on the arm that gets further**

Our flat window suppresses the page-in fault: because a translated access into a file-mapped fragment cannot fault, the guest never learns the page is absent, never asks the pager, and never submits the disk read that would become ATA command **[#860](https://github.com/khawkins98/NewSheep/issues/860)** — i.e. the no-page-in synthesis CAUSES the [#859](https://github.com/khawkins98/NewSheep/issues/859) park

Refutation / closure evidence: `b5cddc0bb` (`I1151-NO-PAGEIN-SYNTHESIS.md`, `NS_M18_NOPAGEIN=1`, default-off and read-only, branch `agent/1151-nopagein`, worktree `/private/tmp/ns1151-nopagein`; **four parked + three lane-suppressed runs on one binary**). The instrument classifies every translated (`MSR[DR]=1`) data access against the guest's OWN NanoKernel FlatPageList row: `NONRESIDENT-SERVED` (the synthesis's event, counted directly), `resident` (the matched control, printed on the same line so a zero in `served` is only readable beside a nonzero here), and `DSI`/`ISI` (the architectural faults the canonical lanes actually prepared — this closes the census lane's own blind edge #3). **Two hooks so the parked arm's coverage is total:** `ppc_data_needs_canonical_dr1` (interpreter/canonical choke) *and* `ppc_jit_canonical_scalar_realm` (the canonical JIT's per-access realm helper) — under the routing latch every non-arena PC compiles into the latter, and hooking only the interpreter would have turned a real zero into an unearned one. **In-run positive control `SELFTEST` PASSED in every run** (`probe_page=0fa23`), and two instrument faults were caught before any zero was believed — notably **geometry latching** on the PRE-VMInit array (`FlatPageListPtr=0x0fdb4000`, `VMLogicalPages=64035 == TotalPhysicalPages`), a 1:1 table that HAS no non-resident rows. ⚠ Read the doc's own split before citing: the synthesis is a real defect, it is simply **not** what stops the disk at [#859](https://github.com/khawkins98/NewSheep/issues/859).

Instrument: `NS_M18_NOPAGEIN`

### `1151-EXCEPTION-STREAM-PATHOLOGY` — CLOSED / REFUTED four ways (disassembly + two independent derivations + a cross-arm control)

The post-publish 68k exception stream in the arena is a pathology — a ~270,000-iteration spin loop at `0x6806d770-0x6806d7fc`, an F-line trap storm, a permanently-asserted interrupt, or EmulOp sentinels being trapped through `[$005C]` — and naming it names the wall

Refutation / closure evidence: `801b64c26` / `2b6cad60d` / `e2087bb76` (`NS_M18_ARENA_EXC=1`, default-off, branches `agent/1151-arenaloop` -> `agent/1151-vec2326` -> `agent/1151-level2src`, which carries the union; `heavy-finder-v0227` + private COW `target-921-classic-hfs.dsk`, six runs, 0 `EXC-NK] FATAL`, `[NW-VM-SHADOW] INSTALLED` on every park arm). **(1) It is not a loop.** Disassembly names `0x6806d750-0x6806d7fc` as the DR/68LC040 emulator's SHARED, STRAIGHT-LINE 68k exception dispatcher; the 274,560 is an INSTRUCTION count over a 15-word tail, and the quantity that means anything is **14,150 / 14,619 exception DELIVERIES**. The three histogram tiers (43 / 7,932 / 14,150) are three **ENTRY POINTS**, reproduced to the unit by an independent GPR census (`v10=43`, `srbuild_ext=7889`, `supcheck_ext=6218`, sum = deliveries) — that arithmetic closure is the positive control at a site where phase=0 is empty. **(2) It is not an F-line storm.** Vector mix `$0068` (vec 26) 7,889/8,100, `$E05C` (vec 23) 6,218/6,476, `$0028` (vec 10) 43, `$2058` (vec 22) 1-2; `user_mode_stack_switches = 0` (the 68k is in supervisor mode for all 14,150). The `$FE0x` words are the DR's own escape opcodes dispatched by the DR opcode table, they never take the F-line **exception**, and vector 23 is raised **afterwards** by a status check — **EmulOp sentinels are NOT trapped through `[$005C]`.** **(3) The level-2 source is ORDINARY HARDWARE.** Following the ROM's own scan (`0x5000ec78`) at fault time gives `PendingInts=0x04000000`, `VectorMaskTable[L2]=0x1c000000`, `bfffo` -> vector `0x05` = source `0x1d` = `OPENPIC_IRQ_DISPLAY`/USB PCI-INTA wire-OR = **our own display VBL at 16,625,000 ns = 60.15 Hz** (`assertions=8064`, `[PIC] src=0x1d raises=8078 iacks=8077 eois=8077` vs 7,885 level-2 deliveries; the `bit = 1<<(31-vector)` identity closes on four independent pairs in both runs). **The cross-arm control kills the pathology reading outright: a VM-off boot that reaches `[SYSV]` and `[READY]` carries the SAME stream at the SAME rate (`src=0x1d raises=8827`).** **(4) `$FE07` never returns nonzero** — the `[$005C]` stub `$FE07; bne.s +2; rte; jmp $500049c4; rte` shows `00082a40/42/44/46` all at exactly 6,539 / 6,526 and `0x00082a48..4c` (the only values a taken branch can produce) at **ZERO**, so `jmp $500049c4` runs **0 times in ~6.5k escalations**: Mac OS is never asked to handle the condition. ⛔ **CAUSAL ORDER, and it is one-directional:** `ns_m18_ata_read_cmds` reads **829 at the VM publish, 829 at the FIRST exception delivery and 829 at the LAST** — the whole exception stream is DOWNSTREAM of the disk stop and cannot have caused it. ⚠ Two sub-refutations to carry: the "all-zero region at `0x07e11202`" was an **atexit artifact** (at fault time it reads `... fe02 \|0000 0000 0000 07e1 1270`; `0x07e1xxxx` is a live, actively rewritten arena of generated 68k->native escape stubs, **not** a sheared page and **not** the [#1148](https://github.com/khawkins98/NewSheep/issues/1148)/[#681](https://github.com/khawkins98/NewSheep/issues/681) phys-0 shape); and a `ReadMacInt32` of the forge `Hnfo` resolves through **NATMEM** (the PPC/NK view) and returns `PendingInts=0`, a **MAPPING ARTIFACT** present on all four arms including the healthy one — `NS_M18_IRP_ALIAS` re-points only the `NATMEM_EMU` view, which is the one the arena-relocated 68k direct-addresses. ⚠ Still open, reported as an association and NOT a cause: `delta(L1)=0` is "raised and never acknowledged", producer-side between the VIA/Cuda raise and the PIC IACK (`[EDP+0xc0+4] = 2` for the whole boot, matching `[PIC] src=0x19 raises=281 iacks=2 eois=2` exactly); MASKED and LOST-BY-OVERWRITE are both refuted.

### `1151-ZERO-PTES-DISCRIMINATOR` — CLOSED / RETIRED as a discriminator (it is a property of a boot that WORKS)

"**0 valid PPC page-table entries**" on the VM-on parked arm is a structural finding about the park — the differential against the healthy control's 11,147 names what is wrong

⚠ **SCOPE CORRECTION (2026-11-05, [#2847](https://github.com/khawkins98/NewSheep/issues/2847) E0): the "zero valid PTEs on a VM-off Finder boot" reading below belongs to the arm it was measured on, not to VM-off in general.** Runs A/A2 used the `heavy-finder` profile at base `da9da88ec`, which selects the v02.24 ROM (`rom-newworld-921`) with the Mac OS 9.2.1 ATA disk (`disk-ata-921`), guest VM off. On **v02.28 (container md5 `d69b40cf8fe0fa00c98c75dd41e888d4`) x guest VM declined (hybrid, `[VM-STATE] decision=declined`) x a private clone of the installed 9.2.2 productivity disk**, profile `newworld-native-product-v0228`, clean `origin/main` `54eb2a86e`, the exit census after `[READY] desktop settled frontApp='Finder' ... (50.1s)` reads `[VM-CENSUS HTAB] sdr1=0x0fe0001f htaborg=0x0fe00000 ... valid_ptes=498 ... read_failures=0` and `[VM-CENSUS HTAB] kdp=0x0fdfe000 created=521 deleted=23 created_minus_deleted=498 valid_ptes=498 match=YES` (n=1, one boot; private packet `classic-bluebox-research-20261105/spikes/E0/run1/rundir/boot.log`). So the HTAB is **not** empty on the shipping 9.2.2 arm; do not cite "the HTAB is empty on VM-off" for it. The retirement still stands on both arms: a Finder-reaching boot carries 0 or 498, so the PTE count is not a park discriminator.

Refutation / closure evidence: `fd8bd7d55` (`I1151-THREE-DECISIVE-MEASUREMENTS.md`, branch `agent/1151-decisive`, binary `58edd173937df9f2025dffa49c44e323`). **A VM-OFF boot that reaches the Finder desktop has ZERO valid PPC page-table entries** — `[VM-CENSUS HTAB] htaborg=0fe00000 bytes=2097152 ptegs=32768 valid_ptes=0 ... read_failures=0`, reproduced **2/2** (runs A, A2, Finder in 14.6 s), with the whole 2 MiB HTAB byte-for-byte zero in `htab.exit.bin` and confirmed by an independent offline decoder that never touches the emulator; the NanoKernel's own `HtabSingleEA/PTE` and `HtabLastEA/PTE` witnesses are all 0. So the zero is a property of our **coarse-MMU substrate, present on a boot that works**, and **carries no information about the park**. **The instrument is not at fault and the origin worry is discharged, not assumed:** the NK's own `HTABORG` `[KDP+0x6a4]` = `0x0fe00000` and `PTEGMask` `[KDP+0x6a0]` = `0x001fffc0` -> 2 MiB, *identical* to shadow SDR1 `0x0fe0001f`, so all three candidate descriptors coincide and nothing was walked at the wrong origin; positive controls: the same census code returned `valid_ptes=49` on run B (`VERDICT: INSTRUMENT LIVE`) and the same physical reader returned 64,037 non-zero page descriptors from the array next door on the VM-off runs. **What fails is the PrimeHTAB floor premise, not the reader.** ⚠ **Correction to the record made by the same lane: the VM-on parked arm measured `valid_ptes` = 49, NOT 0** — the earlier "0 on the VM-on arm" datum did not reproduce. What survives is the weaker, still-real **magnitude** gap: **49 vs QEMU's 11,147**. ⛔ Do not cite "0 PTEs" as a structural finding, and do not cite the four-row differential table as a discriminator.

Binary MD5: `58edd173937df9f2025dffa49c44e323`

### `1151-1EF4-RESTORE-CLOBBERED` — CLOSED / SPLIT: the **ordering** is CONFIRMED (the guest does write last); the **defect** is REFUTED (there is nothing to undo, and the restore has no caller)

`ptch` 420's `move.l ($0108).W,($1EF4).W` at payload `+0x7980` lands after `ns_m18_memsize_legacy_c5_restore()` and silently undoes its verified read-back — a green receipt for a value that no longer holds

Refutation / closure evidence: `I1151-1EF4-WRITE-ORDERING.md`, branch `agent/1151-1ef4-ordering`, `binary_md5=e68db43bc8b639672cdd735a3c28f72d`, three solo `heavy-finder-v0227` boots on a private COW clone of `target-921-classic-hfs.dsk`, all `fatal=0`. **Ordering, MEASURED by one watchpoint** (`NS_JIT_TRACE_RING=1 NS_JIT_WATCH_ADDR=1ef4,1ef8,108,16c`): our write lands with **V = `0x0fbfff88`**, the guest's at record **`#71199929`** with **W = `0x10000000`**, and at the park the cell holds **Z = `0x10000000`** — the feared order exactly. **Why it is harmless:** `[MEMSIZE-LEGACY] … tops phys=0fc00000 logical=0fbfff88 -> sizes phys=0fc00000 logical=0fbfff88 (RAMBase=00000000)` — the conversion subtracts `RAMBase`, which is `0`, so our write is the identity and there is no altered state to clobber. **And the bracket never opens:** `[RSRC-PATCH] ptch 420 VM range adapter … armed=0` on both arms, because the sole arming site is guarded `range_adapters == 1 && RAMBase != 0` while `static_assert(guest_main_ram_base(true) == 0)` makes `RAMBase != 0` unreachable on the NewWorld profile that gates `rebase()`/`restore()` — so `c5_restore()` has **no caller on any NewWorld boot** (0 `MEMSIZE-LEGACY] C5` lines, 3/3 runs). **Matched same-medium VM-off control** (`NS_M18_GUEST_VM_OFF=1` → `[VM-OFF] StartVM stubbed at payload +0x6b8c`): the `0x10000000` write is **absent**, `[$1EF4] = 0x0fbfff88` at exit, and `[$0570] = 0x5000a590` (the **ROM** `_MemoryDispatch`, so `StartVM`'s body provably did not run) — while the same watch in the same run caught **9,056** `$016C` edges, **7** earlier edges on these very words, and `[WATCH-SAMPLE]` out to `obs=100000000`, an order of magnitude past where the VM-on arm had already changed. ⚠ The **store PC was not resolved dynamically** (the ring window at the change is all NanoKernel `type=C` records); `+0x7980` remains the static attribution from `I1151-FILE-MAPPING-TRAMPOLINE.md` §6. ⚠ Absence of a `MEMSIZE-LEGACY] C5` line is **ambiguous on its own** (the idempotent early return also prints nothing) — it is disambiguated by `armed=0`, not by the missing print. Two residual items reported, not landed: `ns_nw_vm_range_adapter_consume()` lacks its sibling's `continuation != 0` guard (latent, unreached), and the whole `#397` conversion is a no-op in every reachable configuration.

Binary MD5: `e68db43bc8b639672cdd735a3c28f72d`

### `1151-NK-IMAGE-RELOCATABLE` — CLOSED / REFUTED

> ⚠ **RE-PROPOSED AND RE-WITHDRAWN 2026-09-22/23 ([#1882](https://github.com/khawkins98/NewSheep/issues/1882)), a Rule 1 slip.** On 2026-09-22 [#1882](https://github.com/khawkins98/NewSheep/issues/1882)'s
> producer comment named "relocate the NK image above the usable top (~40 hard-coded constants)" as the
> fix, citing `I1151-NK-IMAGE-BANK-CARVE.md` §6 and not this row. Phase 1 withdrew it the next day
> (`I1882-NK-WINDOW-DESIGN.md` §4(a)) and added second-firmware evidence that the placement is Apple's.
> On QEMU/OpenBIOS with the 9.2.2 CD's own ROM, the NK is at the same physical `0x00f10000` and the live
> table has the same `[0x00eff000,0x01000000)` gap. This refutation stands unchanged.

The NanoKernel code image that a guest `BlockMove` clobbers can be moved out of the blue heap's path by staging the Mac OS ROM parcels container elsewhere (`NS_M18_ROM_VIRT` / a top-of-usable carve) -- i.e. `I1151-NK-IMAGE-BANK-CARVE.md`'s costed "relocate the image above the usable top" option is a program that would work

Refutation / closure evidence: Moving the container 240 MB (`rom_virt` `0x00c00000` -> `0x0f800000`, both via `NS_M18_ROM_VIRT` and via the new default-off `NS_M18_NK_IMAGE_TOP`) leaves the LIVE NanoKernel exactly where it was: three runs, three `rom_virt` values, byte-identical launch receipts `[JIT] first compile in 64KB region 00f00000 (pc=00f03000)` and `... 00f10000 (pc=00f10000)`, and the fault register set still reads `r14 = 0x00f1007c`. Corroborated from the other side by `[NK-RELOC-V2P] REFUSED at 0fb18cf8 ... 00000000,00000000,00000000` -- nothing NK-shaped exists at the moved aperture's kernel offset. The Trampoline decompresses to an address carried INSIDE the ROM image; `TRAMP_ROM_VIRT_DEFAULT + 0x310000 == 0x00f10000` is why the two ever agreed. Relocating the live image therefore means rewriting the ROM's own boot-script constants = a FORGE, not a cost. Deep doc: [`docs/newworld-boot/I1151-PARK-MEDIUM-CONTROL.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-PARK-MEDIUM-CONTROL.md) SS3.

⚠ **CORROBORATED 2026-09-23 ([#1882](https://github.com/khawkins98/NewSheep/issues/1882), PR [#1904](https://github.com/khawkins98/NewSheep/issues/1904)).** The QEMU oracle (mac99, 9.2.2 CD ROM, 512 MiB, VM off) places the NK body at the same physical `0x00f10000`, and its live bank table has the same hole `[0x00eff000,0x01000000)`. So there is nothing to relocate *to*. The [#1882](https://github.com/khawkins98/NewSheep/issues/1882) producer comment's "Fix = relocate the NK image above the usable top" was withdrawn the same day ([`newworld-boot/I1882-NK-WINDOW-DESIGN.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I1882-NK-WINDOW-DESIGN.md) §0, option (a)). The fix direction is translation ([#1621](https://github.com/khawkins98/NewSheep/issues/1621)), not relocation.

### `1151-VMOFF-CONTROL-EXISTS` — OPEN / STILL FALSE

The park medium has (or can be given) a healthy VM-off control arm, so a VM-on-vs-VM-off comparison on it is a VM comparison

Refutation / closure evidence: 8 solo boots on the guest-authored clone pair, ROM v02.27, `EXC-NK] FATAL`=0 throughout. The VM-off arm's host SIGSEGV reproduced 3/3 with the named signature (NK `sc` dispatcher `0x00f1aca4`, selector `0x1f`, recovered table words `0x16161616` and `0x5574696c` = ASCII `"Util"`). `NS_GUEST_DATA_MMU=1` moves the VM-off wall from `PROGRESS hwm` ~41.3k to ~54.8k (3/3) but does not remove the class; adding `NS_M18_NK_IMAGE_BANK=1` gave 1 clean run and 2 SIGSEGVs on the SAME command line -- variance, not a repair, and the clean run halted at the same `hwm` with `blocks` frozen and `comp` running 145M -> 467M. Best matched pair (same binary/env/batch, 300 s each): VM-off = host SIGSEGV, VM-on = clean park with `[NW-VM-SHADOW] INSTALLED` and `[ATA] read=793`; **neither reaches `[SYSV]` or `[READY]`**. The question "does the wall survive VM-off?" is UNANSWERED on this medium. Deep doc: [`docs/newworld-boot/I1151-PARK-MEDIUM-CONTROL.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-PARK-MEDIUM-CONTROL.md).

### `1151-FE06-NONRETURN-DEPRIORITIZED` — WITHDRAWN 2026-09-02 — THE REOPEN BELOW IS RETRACTED. DO NOT ACT ON IT.

```
> ## ⛔ WITHDRAWN 2026-09-02 — THE REOPEN BELOW IS RETRACTED. DO NOT ACT ON IT.
>
> The overturning datum (`$FE06` selector-0 `entries=1 returns=0`) was **not a measurement**. It was
> produced by instruments that are structurally blind after the VM shadow publishes. A lane-aware
> re-measurement (`/tmp/ss-slots/slot0/runs/20260902-123823.72475`, hwm 19,610, fatal=0, SIGSEGV=0)
> shows the opposite:
>
> ```
> [GUEST-IJIT] pc=00f187bc status=Complete        <- r3=0, the SUCCESS exit
> [GUEST-IJIT] pc=00f12cb0 status=Complete        <- the scheduler
> [REACH] 0x002d20a0 HIT (in-arena hits=1)        <- the 68k `rts` EXECUTED
> [REACH] 0x5000a69e HIT (in-arena hits=657)      <- positive control
> ```
> corroborated by the return ledger in `…-122856.33606`: `anchor 00f18c28` -> `restore-result 00f23984`
> -> `return-continuation 00f18c2c` -> `success-continuation 00f187bc` -> `scheduler-entry 00f12cb0`,
> `restore-return-proven=1 success-entry-observed=1`.
>
> **The handler completes, returns `r3=0`, reaches the scheduler, and the 68k `rts` runs. There is no
> non-returning call.** The original §3 deprioritization of `$FE06` therefore **STANDS**; nothing was
> validly reopened, and no REOPEN is owed to restore it.
>
> Root cause of the error: `ns_m18_vm_shadow_publish()` sets `ns_m18_vm_shadow_active_flag`, which
> re-routes the dispatcher to two lanes that call none of `NS_PROBE_PC`, `NS_M18_DECODE_TRACE`'s arena
> feed, `NS_JIT_PROFILE`, `t68k_trace`, `ns_progress_hwm_record`, `ns_systraj_record` or `hb_tick`.
> Single-run proof: `[PROBE-SUM] 0x00f18a4c visits=0` alongside receipt `EDGE seq=1 entry=00f18a4c`.
> The same blindness explains the 64,550-vs-64,549 "off-by-one", the "certified 0-hit" exits, the
> 27 -> 0.83 MIPS "freeze" (an uncached interpreter, not a stall), and the `PROGRESS hwm` plateau.
> Those lanes are now documented in `SheepShaver/docs/DIAGNOSTICS.md` "probe blindness" (3 -> 5 engines).
>
> ⚠ Also withdrawn with it: "the last rung is our `PPC_OP_NW_VM_SHADOW_PUBLISH` EmulOp at `0x00f18a48`"
> (execution continues into three **counted** fills of 261,888 / 67,840 / 256 iterations, and
> `[KDP+0x6b0]` is consumed only as the descriptor-array **base**, never as a loop bound), and any
> reading of the QEMU comparison as an asymmetry — **both arms return**.

REOPEN 1151-FE06-NONRETURN-DEPRIORITIZED
- Prior refutation:   docs/archive/2026-11/newworld-boot/I1151-VM-ON-FINDER-INVESTIGATION.md §3 row
                      "VM provider return (FE06 entries=1 returns=0) / MixedMode $FE01 switch-back" —
                      DEPRIORITIZED because the park-vs-success both-arms diff was byte-identical
                      (success does more of it). The row itself flags the diff as sitting on the
                      confounded pair and the provider return as observer-dependent, and concludes
                      "Very unlikely to be the root, but not cleanly proven irrelevant."
                      NOTE: $FE06 never had a ledger row; this REOPEN creates its record.
- Not-ruled-out gap:  There was NO VALID SAME-MEDIUM HEALTHY CONTROL, so `returns=0` could not be read
                      as anomalous at all — the pair it was diffed against is the §4.1 lock-bit-
                      confounded disk pair (an INVALID control), and the observer used was perturbing
                      (it reported 0x3f; unperturbed, FE06 stays entries=1 returns=0).
- New instrument:     Differs in kind twice over. (i) A CROSS-EMULATOR content-identified healthy
                      control: QEMU mac99 booting the SAME disk to Finder, with the wrapper located by
                      BYTE SIGNATURE (`226f 0004 206f 0008 7000 fe06 4e75`) via the tracked plugin's
                      dynamic GetResource('ptch',420) chain — not by absolute address, and not our
                      emulator. (ii) `@r24=`-gated PPC block-entry probes carrying a DECODE_TRACE
                      liveness anchor, on a same-medium private-COW arm.
- Overturning datum:  Healthy arm: `[QEMU-S0RET] summary provider_authenticated=1 fe06_exec=2
                      rts_exec=1 caller_resume=2 verdict=RETURNS` plus `[QEMU-PTCH420] vm-result
                      err=0000 attrs=0000003f vm_present=1 file_mapping_on=1`, 2/2 runs, live Finder.
                      Our arm (run /tmp/ss-slots/slot0/runs/20260902-111853.18526, hwm 19,790,
                      fatal=0, SIGSEGV=0, DECODE-TRACE anchors fired 2x): the r24==0x002d209e-gated
                      probe matches ENTRY 1x / RETURN 0x, and the arithmetic closes exactly —
                      `0x6806e8cc` (the NanoKernelCall twi) 64,550 visits vs `0x6806da60`
                      (the return point) 64,549. It is the LAST NanoKernelCall of the run.
```

**What is NOT novel here.** `entries=1 returns=0` was **already on record**. The new content is (i) the
**valid same-medium healthy counterpart** and (ii) the **named return address** `0x6806da60`, plus the
full live-disassembled chain (I1151 §Spike 21 A).

⚠ **This reopen does NOT assert a hang.** *Deschedule-and-never-reselect* fits the evidence identically,
and **where inside the NK handler `0x00f18640` execution stops is UNMEASURED**. Nothing here licenses a
fix. ⚠ `0x6806da44 visits=1` is chained-block blindness, not an invocation count.

⚠ **The tracked `SELECTOR0-BRIDGE` receipt did NOT arm on this medium** (`arms=0`, **INCONCLUSIVE**) —
its landmarks are pinned to a different rig. **Cite it only after checking `arms`/`entries`, never on
`rejects=0` alone.**

### Process lesson (2026-09-02) — four correlated readings off one hook are n=1

The `1151-68K-TERMINATES` row above is **CLOSED/CONTRADICTED** and says in terms *"Do not write '68k
execution terminates.'"* The documentarian lane **restated that hypothesis anyway, without a REOPEN
block**, on the T68K ring's `LAST-reached`. Red-team review destroyed it: **the ring, the exact-PC
histogram, `NS_M18_REACH` and the JIT heartbeat all hang off the SAME block-entry hook**, so four
"independent" agreeing readings are **n=1, not n=4**. Agreement between instruments that share a hook is
**not** corroboration — and a CLOSED row still binds even when a fresh reading seems to support it. The
row's status is **unchanged**; only the partial, scoped rescue in `1151-FE06-RTS-NEVER-RAN` survives.

Date: `2026-09-02` · Evidence: `docs/archive/2026-11/newworld-boot/I1151-VM-ON-FINDER-INVESTIGATION.md`

### `1151-VMINIT-IS-LAST-68K-INSN` — FALSIFIED (2026-09-02)

**Claim:** the guest issues `$FE06` selector 0 (`VMInit`) from `0x002d209c` and that is the **last 68k
instruction of every VM-on run** — zero records of the `rts` at `0x002d20a0` in any ring, 4/4 on two
engines, ring total flat from 120 s to 1800 s.

**Falsifier fired, one boot, one invocation.** `002d20a0`: r24 RING = **0**, r24 STREAM = **1**,
`NS_M18_REACH 0x002d20a0` = **HIT**. Stream adjacency verbatim:
`002d209e 00f188f8 002d209e -> 002d20a0 -> 002d1ce2 002d1ce4`, followed by **4,429,129 / 4,238,910**
further 68k transitions, of which `002dxxxx` is **1,825,139 in both runs, byte-identical**.

**Cause — the same rule, for the sixteenth time.** `r24ring_record()` is called only from the two
legacy-JIT block-entry sites inside `ns_m18_block_observers_armed()` (`ppc-cpu.cpp:31530`, `:32278`),
the lane the publish routes away from. The ring's filters are innocent: `002d20a0` was never
**offered**. `r24stream_emit`'s `:33284` path sits in the arena lane before the `other_scope` receipt
computation and does survive.

⛔ **The counter-argument "the ring fired 192,139 times post-publish, so it is not blind" conflates
hook-fires with target-visible** — those firings are legacy-lane PPC block completions sampling a
**stale** `gpr(24)`.

**Consequence FALSIFIED with it:** *"the 68k world has nothing to be slow in after the publish."* It has
4.4M transitions to be slow in. The lane-demotion slowdown is back on the table.

⚠ `1151-68K-TERMINATES` must **NOT** be re-scoped to `VMInit`. The true 68k terminal state is downstream
in the `002dxxxx`/`002cxxxx`/`000ddxxx`/`07e10axx` tail and is **UNNAMED**. Adjudication:
`docs/archive/2026-11/newworld-boot/I1151-VMINIT-RETURN-ADJUDICATION.md`.

**Surviving from the same exploration** (replicated, unaffected): the `002d21xx` loop is **pre-publish**
page-array preparation and it **ENDS** — it was read from the **oldest end of an oldest-first dump**;
`0x50038150` = 16-way-unrolled MemMgr block fill; `0x5000a660` = `LockMemoryContiguous`, which
**succeeds** on exactly 256 pages = 1 MB at `0x375000`, the same buffer `VMInit` receives in A1 and the
same 1 MB the shadow publish re-routes.

Date: `2026-09-02` · Evidence: `docs/archive/2026-11/newworld-boot/I1151-VMINIT-RETURN-ADJUDICATION.md`

Conflicts with: `1151-68K-TERMINATES`
Resolution: {'1151-68K-TERMINATES': '1151-VMINIT-IS-LAST-68K-INSN'}

### `1151-V0224-DOES-NOT-BOOT` — FALSIFIED (2026-09-02)

**Claim:** the v02.24 ROM does not boot on this rig (filed as the original title of [#1165](https://github.com/khawkins98/NewSheep/issues/1165)).

**Falsified:** v02.24 reaches a **settled Finder desktop**, `[SYSV] osVersion=0x0921`, `[READY] ...
frontApp='Finder'` at **16.3 s**, zero `EXC-NK] FATAL`, on the same COW-cloned q314 ATA medium as the
v02.27 baseline. Both ROM families reach Finder on that medium.

**What is true is narrower:** the `[GUEST-DATA-MMU] FATAL pc=000abcf8 ea=3f91c000 status=1 reject=1`
abort is **VM-ON ONLY**. `guest_dsi_live_route_authorized()` admits only v02.27/v02.28, and the path it
gates exists only **after the VM shadow publish**; a VM-off boot never reaches it.

**Process lesson — the general form of this error.** A result was reported as a property of **one
factor** (the ROM) when it was a property of a **pairing** (ROM x VM-state x medium). This has now
happened repeatedly; a sibling row records the same shape for the park disk. Standing rule and the
measured cells: `docs/newworld-boot/BOOT-PAIRING-MATRIX.md`. ⛔ Also note `NS_GUEST_DATA_MMU` is inert
**for production arming only** (`ppc_data_needs_canonical_dr1()` ORs in `production_active`) — it is
*not* globally inert; it has ~10 other live call sites.

Date: `2026-09-02` · Instrument: `NS_GUEST_DATA_MMU` · Evidence: `docs/newworld-boot/BOOT-PAIRING-MATRIX.md`

### `1653-CONFIGURED-PAGES-IS-NOT-LOGICAL-SPACE` — CONFIRMED defect, ours (2026-09-18)

**One field used as if it meant another, for weeks.** Full detail in the summary row above.

**Why it survived so long — four independent camouflages, each worth recognising on sight:**

1. **The log line asserted the wrong meaning.** The gate printed `logical_pages=%08x` for a value
   that was `configured_pages`. Every reader who checked the log saw a bound that looked principled.
   **A wrong name is how a wrong bound survives review.**
2. **A unit test pinned the resulting behaviour as an invariant.** `test_vm_data_realm.cpp` asserted
   `ea=0x3f8c2000 -> VM_DATA_EMU_DIRECT` under the comment `(advisor review 1)`, as though
   `[0x3f8c2000,0x3fef9000)` were a bounded object with a rightful flat owner. It is not:
   `0x3fef9000` is the top of logical space and `0x3f8c2` is merely where that run's CFM containers
   began. **The bug had a green test.**
3. **The narrowing had four restatement sites and no primary source.** `vm_data_realm.h`,
   `vm_data_realm.cpp`, `ppc-execute.cpp` and the test all restated the exclusion; the reasoning was
   in none of them, nor in `docs/`, nor on [#1603](https://github.com/khawkins98/NewSheep/issues/1603) (7 comments), nor on PR [#1609](https://github.com/khawkins98/NewSheep/issues/1609) (reviews and comments
   both empty — it was never a GitHub review). Recovered only from a dropped commit comment and a
   branch pre-registration: the reviewer's concern was **blast radius**, and they asked for a
   **census**, not for a harm to be avoided. That census returned `outside_extension=0`.
   **A restatement is not a record.**
4. **The corrective fact was already written down.** `docs/newworld-boot/addresses.tsv:547`
   (rows `0x00f194b8` / `0x503194b8`; the line number has since drifted)
   (MEASURED, two runs byte-identical) records that the NK page-array bit-set run *"starts at array
   entry `0x10900` = configured_pages exactly and ends 7 entries short of
   `VMLogicalPages = 0x3ff00`"*. The distinction was in the corpus the whole time and nobody joined
   it to the bound.

**The generalisable rule.** When a guest structure exposes several quantities that are all "a size in
pages" or all "a top of memory", **the field name in our code must say which one, and the log line
must print the field's own name, not the role we are hoping it plays.** Where two such fields
coincide today but need not, print **both** with a MISMATCH marker — the fix does this
(`VMG+$17c` cross-checked against `KDP+0x6a8` as an *ordering*, since they legitimately differ by 7
pages; an equality test here would have looked reassuring while measuring the wrong thing).

**Related rows.** `1151-NO-PAGEIN-SYNTHESIS` (closed **TRUE as a standing defect**) already said that
our flat window over file-mapped fragments *suppresses the page-in fault* — flat serving in that
range was the known bug, not protected behaviour. `1151-MISSING-EDGE-IS-THE-WALL` (amended
2026-09-18) records what faulting the band does and does not achieve.

**What the fix does NOT establish.** No Finder. The treatment arm's 331 s end state is
**UNCHARACTERISED** — the harness stopped it while the VM engine was still working. Against a
matched-arm oracle the guest still does structurally **different** VM work, not merely less:
~2x query traffic per `VMMarkResident`, and 1.00 `VMMakePageCacheable` per `VMMarkResident` where the
oracle issues 1.82 (`/Users/Shared/macemu/dumps/i1300-oracle-matched-20260918/`).

Date: `2026-09-18`

### `1151-MISSING-EDGE-IS-THE-WALL` — FALSIFIED by implementation (2026-09-03)

**Claim:** an HTAB miss never becomes a guest DSI, so `PutPTE` never runs, so the four census
zeros follow — and restoring that edge is therefore the fix. Banked as *"THE THREE ZEROS ARE ONE
MISSING EDGE"* and *"the remedy is to REMOVE A SHORTCUT."*

**Built it. It works. The park does not move.** `NS_M18_HTAB_FAULT=1|2` (default-off, post-publish
only, `816459df9`): `HashTableCreateCount` (`KDP+0xe94`) **0 -> 9** at level 1 and **0 -> 69** at
level 2, each **2/2**, with the chain traced instruction by instruction — DSI -> System table -> NK
opcode load under DR=1 -> `MemRetry` re-execute -> nested DSI -> **`PutPTE`** -> retry hits PTE ->
guest resumes. Park unchanged: `$210=0008`, `[ATA] read=829`, ticks equal to control.
**Verdict: a real fidelity defect and a standing liability. NOT this wall.**

⛔ **The path we had all been citing was wrong.** `paged_mmu_live.h:57-66` is true text but not the
shortcut. The shortcut is `pml_translate()`'s **`!pml_in_nonidentity -> IDENTITY` default at
`paged_mmu_live.cpp:190`** plus the arena's unconditional `EMU_DIRECT` in `VmDataRealmClassify`.
**RAM has NO BAT at all on this machine**, so "not in a non-identity DBAT" is not "V=P".

**Two further claims died with it:** *"arena 68k code can NEVER take a DSI"* (it can, and did) and
*"demoted lanes are sand for a fault path"* (the chain ran entirely inside the demoted regime and
behaved architecturally on every traced event). Also: `NS_PPC_CANONICAL_ARENA_COMPLETED_ONLY` is a
**comment-only contract with zero behavioural consumers** — verified.

⚠ **The negative is SCOPED, not total.** Level 2 does not fault the packed band: **9.4M of 10.1M**
rerouted arena spans are claimed by `LOGICAL_DIRECT`/`EMU_DIRECT` before the walk, so System-heap
68k traffic still never consults the HTAB. Whether faulting *that* band moves the park is
**UNMEASURED**. Do not upgrade this row to "settled" until it is.

> **AMENDMENT 2026-09-18 — that band is now being faulted, and the clause has a PARTIAL answer.**
> This is an amendment to a standing row, not a reopen: the row's verdict (*a real fidelity defect,
> NOT this wall*) is unchanged, and no reopen block is owed.
>
> [#1621](https://github.com/khawkins98/NewSheep/issues/1621) **Option 1** (`NS_M18_ARENA_PAST_RAM_FAULT_FLOOR=bank0` + `NS_MEMRETRY_TOKEN_ROUTE=1`,
> n=2) routes the band's MemRetry leaf retries so the nested DSI fires, and [#1653](https://github.com/khawkins98/NewSheep/issues/1653)
> `NS_M18_APR_EXT_BOUND=logical` (n=2, draft PR [#1658](https://github.com/khawkins98/NewSheep/issues/1658)) corrects the extension's upper bound from
> `VMGlobals+$00` (configured pages) to the guest's logical extent. Together they fault the band the
> clause names.
>
> **What moved:** band `pc+4_resumes` 753,484 -> **0**; 1,022 routed retries each taking the nested
> MemRetry DSI into `00f135a0`; sel 5 114 -> 1,178; sel 7 2,090 -> 5,698; **sel 9 `VMMarkCleanUnused`
> 0 -> 7,499**; the host SIGSEGV at `ea 0x44003f8c2b30` cleared 0/2 pairs against 6/6. The
> `1151-GATE-PERTURBS-INTERRUPTS` confound did **not** re-arm (`HashTableDeleteCount` 40,424, not 0).
>
> **What did NOT move:** no Finder, no screen change that survives scrutiny (the screen verdict is
> capture noise on this profile — counter-identical control runs returned PARK vs CHANGING), and
> **what the treatment arm's 331 s ends in is UNCHARACTERISED** — the harness stopped it while the
> VM engine was still working, so this is *not* the old `$210=0008` / `[ATA] read=829` park
> signature, and it is not a claim that the park is unchanged either.
>
> ⚠ **The sel-9 contrast is SUSPECTED, not VERIFIED:** the control dies ~750 ms before the window in
> which sel 9 fires, so its zero is a *window* zero. Against the matched-arm oracle
> (`/Users/Shared/macemu/dumps/i1300-oracle-matched-20260918/`, sel 9 = 15,624) our 7,499 is 48% of a
> completing set, and our counts are truncated lower bounds.
>
> **So: faulting the band moves the selectors substantially and does not deliver a boot.** The clause
> stays open for the outcome half; it is answered for the mechanism half. Evidence:
> `/Users/Shared/macemu/dumps/i1653-bound-20260917/`, `.../i1653-bound-r2-20260917/`.

Date: `2026-09-03` (amended `2026-09-18`)

### `1151-SIH-DRAIN-IS-THE-WALL` — FALSIFIED (2026-09-03)

**Claim shape:** the 68k frame `jsr ([ExpandMem+$26e])` at `0x5000ee8e` never returns, and its
callee ROM PPC `0x5018792c` has three unbounded back-edges and no bail-out counter, so the callee
is where the boot stops.

**Falsified.** `0x5018792c` is DriverServicesLib's **Secondary Interrupt Handler drain**, named
from the ROM fragment's own nametable. Under `NS_JIT_NO_CHAIN=1` every interior stage tracks the
entry count 1:1 on both arms — **1.006** callback loop-backs per drain on the park arm vs **1.008**
on the VM-off Finder control, CAS succeeding on every call, and the final invocation (5,598 of
5,598) finding the lock free. **All three back-edges falsified. The callee is the victim, not the
wall.**

★ **Unification worth keeping:** the drain's lock is `0x0008331c`, which is **exactly
`[ExpandMem+$272]`** — the cell the 68k interrupt-exit guard at `0x5000ee7a` tests before issuing
the `jsr`. The two halves of this wall were looking at one lock from two sides. The call-count
collapse (5,663 park vs 62,813 control) is produced by the ROM's **own correct re-entrancy guard**:
the lock reads held at 174/175 samples on the park arm, free at 50/54 on the control.

⚠ **Residual, and it is the live handoff:** identical per-drain *work*, ~500x the wall time,
against a standing ~41x lane demotion — **~12x unexplained**. Attack *why a drain is slow*, not
what it does.

⚠ **`1151-68K-TERMINATES` is NOT thereby settled.** Whether that single `jsr` returned remains
**OPEN**: a hung drain contributes +1 against a control noise floor of 3-4, below what a counter
can see, and the opposing instrument's stream is a documented lower bound. The two lanes
*reconcile* — the guard correctly skips while a drain holds the lock, which is exactly what the
zero re-test counts predict — but neither closes the return. **"The stream cannot show the return"
is not "the return happened."**

**Two self-retractions by the same lane, recorded because they were caught by its own controls:**
*"a third party holds the SIH lock and never releases it"* — retracted by direct watch, **5,755
sets against 5,754 clears**, the setter `0x50188b40` being the tail of `CompareAndSwap` itself
(block-entry attribution is why it did not read as `0x5018799c`); and *"the lock toggles"* —
asserted a rate never measured.

Date: `2026-09-03` · Instrument: `NS_JIT_NO_CHAIN`

### `1151-PROBE-PC-ZEROS` — instrument defect with retroactive reach (2026-09-03)

**`NS_PROBE_PC` counts dispatched block entries, not executions**, and under-counts through **both**
chaining and fall-through — `NS_JIT_NO_CHAIN=1` fixes only chaining. Demonstration: `0x50187a04`
reads **0** on the arm that returns from its enclosing function **62,813 times**, caught by the
lane's own control on its first measurement.

**Every past reading of a zero on an interior probe address is suspect.** Prefer `[PROBE-SUM]` at
atexit for totals. ⚠ `[WATCH] pc` is block-entry granularity too. ⚠ **`lane-visibility-audit.py`
cannot see `NS_PROBE_PC` at all** — it is inline in `powerpc_cpu::execute`, so it is in neither the
30 derived rows nor the 130-symbol backlog, and the audit's "all 30 match" says nothing about it.

---

### 1151-PROBE-PC-ZEROS — remedy line CORRECTED 2026-09-03

The defect stands as written. Its stated remedy — *"Prefer `[PROBE-SUM]` at atexit for totals"* —
**does not fix it**: `ns_probe_summary_atexit()` (`ppc-cpu.cpp:3051-3076`) prints `p.visits`, the
same counter, merely unsampled. The `0x50187a04 visits=0` that exposed the defect **was** a
`[PROBE-SUM]` reading.

**Correct remedy:** probe only addresses reached by a `bl`, a `bctr`/`bctrl`, or a taken branch, and
run under `NS_JIT_NO_CHAIN=1`. A fall-through address is unmeasurable by `NS_PROBE_PC` at any
setting. Use `[PROBE-SUM]` to tell a true zero from a truncated log — never to make an interior
address countable.

⚠ **One retroactive casualty, and it matters.** The single-run proof cited for post-publish lane
blindness — `[PROBE-SUM] 0x00f18a4c visits=0` alongside `EDGE seq=1 entry=00f18a4c`
(`I1151-VM-ON-FINDER-INVESTIGATION.md` §0.5, `I1151-README.md`, and the withdrawn-REOPEN box above)
— is **DEAD as a proof**: `0x00f18a4c` is the fall-through successor of the publish EmulOp at
`0x00f18a48`, an address class that reads 0 in every lane on every arm. Replacement is **UNMEASURED
by that datum**, not the opposite. **Lane blindness itself SURVIVES** on source evidence (the only
two probe hooks are `ppc-cpu.cpp:31819`/`:32554`, both on the legacy-JIT lane) and on the positive
re-measurements that overturned all six retracted conclusions. Triage:
[`docs/newworld-boot/I1151-INSTRUMENT-DEFECT-TRIAGE.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-INSTRUMENT-DEFECT-TRIAGE.md).

Date: `2026-09-03`

### `1151-MISSING-EDGE` — negative now TOTAL, and one claim on it FALSIFIED (2026-09-03)

> ⛔⛔ **PROVENANCE CORRECTION, 2026-09-07 — READ THIS BEFORE THE SHEAR BULLET BELOW.** The row's
> first bullet ends by reframing the shear family as *"the guest computes these descriptors from
> something wrong,"* attributed to the `RAMBase` root in [#1148](https://github.com/khawkins98/NewSheep/issues/1148). **That reframe is WRONG and is
> withdrawn.** The router declares the ledger wins over every narrative doc, so a cold reader lands
> here and is sent to re-chase a question that was already CLOSED — which is what happened on
> 2026-09-07, when two architecture reviews were consulted on a wedge whose provenance half had
> been VERIFIED and banked a fortnight earlier.
>
> ★ **The `+0x4000` shear is the guest NanoKernel's own, legitimate construction.** VERIFIED
> 2026-08-19/20, two independent ways, both *predating* this row:
> - **HTAB reverse-walk** —
>   [`archive/2026-09/planning/newsheep/2026-08-19-681-g0-phys0-gate.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-09/planning/newsheep/2026-08-19-681-g0-phys0-gate.md)
>   §"G0.5 RESOLVED". A PTE's virtual page is encoded in the *hardware hash function* (PTEG index,
>   VSID, API), not in an array index we chose to interpret, and production code only ever **reads**
>   the HTAB — so this walk is arbitrated by guest-authored data, which the FlatPageList census
>   structurally cannot be. `delta=-4 count=2618` (the only in-window bucket; `delta=0 count=0`),
>   `affine(+0x4000)=64895 nonAffine=0`. The strongest artifact form — *"our array read is 4 entries
>   late"* — is **positively REFUTED**: `arr[-4..-1]` are zero, so we read the true base.
> - **QEMU oracle** —
>   [`archive/2026-09/planning/newsheep/2026-08-19-681-oracle-verdict-one-namespace.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-09/planning/newsheep/2026-08-19-681-oracle-verdict-one-namespace.md),
>   same 9.0.1 NK: EA 0 -> gpa `0x4000` throughout the Mac OS phase, uniform low-region shear. The
>   mechanism **cannot be a BAT** (BAT blocks are >=128 KB and block-aligned, so 16 KB is
>   unrepresentable) — it is the hash page table under SDR1, the same structure our own guest's walk
>   found. Oracle and guest agree on the rule independently.
>
> ⛔ **Second consequence — the boundary is NOT VMInit.** `SDR1` takes exactly two values all boot
> and never changes after NK cold-init installs the sheared map; the 68k world is *born* inside it.
> Any treatment framed as "implement the VMInit switch-on transition" aims at a transition that does
> not exist.
>
> ★ **What IS ours** — and this row's discarded *"our routing is wrong"* half was nearer the mark
> than its replacement: `grep` for `0x10004000` / `RAMBase + 0x4000` in `SheepShaver/src` returns
> **zero hits**. Our EA 0 is physical 0, always, in every phase, for both worlds; we never implement
> the guest's namespace at all, so the guest's legitimate 16 KB displacement lands on memory we never
> back. Directly observed at a crash on 2026-09-07 — both the flat address and its `+0x4000` twin
> read all-zero, and the data the copy was moving is backed only at the flat address:
> [`newworld-boot/I1151-NK-COLLISION-SHEAR-PROVENANCE.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-NK-COLLISION-SHEAR-PROVENANCE.md) §3-§4.
>
> ⚠ **Everything else in this row stands as written** — the missing-edge negative, the bit-identical
> census, *"the walk RATIFIES the shear"*, and the shadow bullet. Only the final two sentences of the
> shear bullet (the reframe and its `RAMBase`/[#1148](https://github.com/khawkins98/NewSheep/issues/1148) attribution) are withdrawn; they are left in
> place below so the record of what was believed on 2026-09-03 stays legible.

The earlier row scoped the negative: level 2 left the packed band unfaulted, so "would faulting
*that* band move the park" was UNMEASURED. **It has now been measured. It does not.**

`NS_M18_HTAB_FAULT=3` (default-off, requires level 2, band-scoped, five lines) routes ~3.3M
System-heap spans per run to the architectural walk. **Create 0 -> 2004 / 2084 / 2312**, and
`valid_ptes == Create - Delete` with `match=YES` on every arm. **The park does not move** — ATA
`read=829`, `program_max=8` identical across **11 runs**. Cost 3.8x canonical completions, so the
proposed translation-keyed page cache is an optimization, **not a precondition**. The
missing-edge hypothesis is now closed in full.

> ⚠ **SCOPED 2026-09-17 (not a reopen; the [#1151](https://github.com/khawkins98/NewSheep/issues/1151) verdict stands).** "Level 3 is sound" holds on
> the [#1151](https://github.com/khawkins98/NewSheep/issues/1151) park env it was measured on. It does **not** carry over to the [#1620](https://github.com/khawkins98/NewSheep/issues/1620)/[#1621](https://github.com/khawkins98/NewSheep/issues/1621) P1+P2 stack:
> there T13 made 0 post-publish `$FE06` calls and aborted with `FATAL pc=00f14758 ea=6806d444`
> ([#1621 T13](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5708850399); row
> `1621-HTAB-FAULT-3-IS-NO-CODE-WIDENED-P1`).

⛔ **"This subsumes the VM shadow and the `+0x4000` shear family" — FALSE, both halves.**
- **Shear, falsified by measurement, and it REFRAMES the family.** The FlatPageList census is
  bit-identical across control/L2/L3/L4 in every field except `inhtab`/`direct`:
  `nonidentity_modal=3620`, `topk[0] delta=0x00004000 hits=3068`. **The shear is 3,068 rows of the
  guest's own descriptors.** Faulting moves rows from `direct` to `inhtab` and the guest installs
  a PTE that *reproduces* the frame — **the walk RATIFIES the shear** and is structurally
  incapable of removing it. ⛔ *(WITHDRAWN 2026-09-07 — see the banner above; kept as the 2026-09-03
  record, not as a current position:)* ~~The family therefore moves from *"our routing is wrong"* to
  **"the guest computes these descriptors from something wrong"**, consistent with the `RAMBase` root
  in [#1148](https://github.com/khawkins98/NewSheep/issues/1148).~~
- **Shadow.** `NsVmShadowUseEmu()` short-circuits **ahead of both walk checks**, so levels 1-3
  never contested the shadow at all and no level-2/3 result bears on subsumption.

Date: `2026-09-03` · Instrument: `NS_M18_HTAB_FAULT` · Evidence: `docs/archive/2026-11/newworld-boot/I1151-NK-COLLISION-SHEAR-PROVENANCE.md`

### `1151-GATE-PERTURBS-INTERRUPTS` — observer effect, retroactive (2026-09-03)

**Arming `NS_M18_HTAB_FAULT` at ANY level shifts the guest's interrupt regime:** `dec_expiries`
15,845 -> ~430-990 (**~36x down**), `irq_fired` 26,363 -> ~215,000 (**~8x up**), 5/5. The same
inversion is visible **unremarked in the predecessor lane's own `ExternalIntCount` column**
(control `0x347f`, armed `0x2538d`), so it reproduces across two sessions and two authors.

**Every level-1/2 conclusion was taken under this perturbation.** The headline negative survives —
the park did not move *despite* a large observer effect — but any fine-grained claim from L1/L2 is
suspect and must be re-read with this in hand.

⚠ **Related: `HashTableCreateCount` on the default arm is NOT deterministically zero.** One control
in five gave **212** (all VSID 0, frames `0x08180000`-`0x08253000`), confirmed by two instruments.
**"Off -> Create = 0" is 4-in-5, not an invariant** — re-read anything that leaned on 0-vs-N as a
clean discriminator.

Date: `2026-09-03` · Instrument: `NS_M18_HTAB_FAULT`

### `1151-CENSUS-NEVER-RAN` — instrument had no live caller (2026-09-03)

**`ns_vm_page_census_arm()` had a public declaration and NO definition**, and
`vm_page_census.cpp` was compiled **only** into the unit test `test_vm_page_census`, never into
the emulator binary. **Independently verified on the pre-merge tree:** the symbol appears exactly
once in all of `SheepShaver/src` — its own declaration.

**So the repo's HTAB and FlatPageList walkers had no live caller and never ran in a boot.** Every
"census" reading in the [#1151](https://github.com/khawkins98/NewSheep/issues/1151) record came from some *other* instrument, whatever the write-up
called it. Re-read any conclusion citing "the census" and establish which code produced the number.

⚠ **A passing unit-test suite certifies the walker, not that anything calls it.** Same family as
the 16+ silent instruments. Now defined as `NS_VM_PAGE_CENSUS` (default-off, read-only, atexit,
fails closed per row, `match=YES|NO` cross-check) and declared in `lane-visibility.json` — the
audit flagged it as drift on its first run, which is the audit working as intended.

---

### 1151-CENSUS-NEVER-RAN — CORRECTED 2026-09-03 (the row above overstates its own reach)

**The retroactive half of the row above is FALSE. The census ran.** `ns_vm_page_census_arm()` was
defined and called on the branch the census was built on — the definition is in **`ppc-execute.cpp`**
(+190 lines, together with `ns_vm_page_census_dump()`, the `[VM-CENSUS VERIFY]` four-way split and
the `[VM-CENSUS TOUCH]` bitmap), **not** in `vm_page_census.cpp`, which is why a grep of that file
finds nothing. `475b6a562` / `51a4d4971` (`agent/1151-pagetable-census`, 2026-09-02 14:18) add it,
add the `powerpc_cpu::initialize()` call site, and add `vm_page_census.cpp` to `Makefile.in`. Seven
`agent/1151-*` branches carry the full four-file wiring; every census-citing document names its
cherry-pick by SHA.

**What is true is a SALVAGE LOSS.** `18b4a4060` (2026-09-02 17:46) rescued the walkers without their
caller, so the **mainline branch** carried a declaration with no definition until `0bc6eca08`
(2026-09-03 01:22) — a real defect, **prospectively, for about 7.5 hours**, during which nothing on
that branch measured the census. It is a merge-completeness defect, not a measurement defect.

- **Do not act on "re-read any conclusion citing the census".** In-run positive control:
  `I1151-THREE-DECISIVE-MEASUREMENTS.md` records `valid_ptes=49 (VERDICT: INSTRUMENT LIVE)`; and
  `0bc6eca08`'s independently written replacement reproduces the older lane's FlatPageList line
  **field for field** (`nonidentity_modal=3620`, `topk[0] delta=0x00004000 hits=3068`). A dead
  instrument does not reproduce.

✅ **The live residual is CLOSED 2026-09-03 (lane AU).** All three stranded arms — the
`NS_PML_VERIFY_IDENTITY` four-way split + forced-DR1 re-walk, the `NS_VM_PAGE_CENSUS_TOUCH` bitmap
and their `paged_mmu_live` storage — are re-landed, wired end to end and proven live in three boots
(`heavy-finder-v0227`, v02.27, 0 `EXC-NK] FATAL`), with the marks positive control firing
(`marks=85,878,006`). Decode table + the corrected TOUCH figure:
[`I1151-GUEST-PAGE-TABLE-CENSUS.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-GUEST-PAGE-TABLE-CENSUS.md) "Decoding the
split". Triage that scoped the rescue:
[`I1151-INSTRUMENT-DEFECT-TRIAGE.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-INSTRUMENT-DEFECT-TRIAGE.md).

⛔ **Two defects the rescue found in the stranded code itself, both fixed before landing.** The
original TOUCH bitmap was sized `RAMSize>>12` at base `RAMBase` (99.2% of the claimed rows never
eligible — the `ns_instrument_guard.h` "Coverage" example), *and* it probed two candidate bases
without noticing that `RAMBase==0` makes them the same address, counting every hit **twice**. The
published **"touched = 8 of 197,853"** is therefore wrong twice over. Re-measured with a whole-32-bit
page-space bitmap and per-row dedup: **4 of 197,853, coverage COMPLETE** — rows 65012/65021/65022/
65023, i.e. `0x0fdf4000`-`0x0fdff000`, the NK/HTAB reserved pages just under `htaborg=0x0fe00000`.
The *conclusion* the figure supported ("the intersection is effectively empty, all NK-reserved") is
unchanged; the number was never a measurement of that population.

Date: `2026-09-03` · Instrument: `NS_VM_PAGE_CENSUS`

### `1151-DRAIN-RESIDUAL-12X` — FALSIFIED; the baseline was wrong too (2026-09-03)

**Claim:** the SIH drain does identical per-drain work at ~500x the wall time, and after
subtracting the standing ~41x lane demotion that leaves **~12x unexplained** — "attack why a drain
is slow."

**There is no residual and there is no slow drain.** Measured inside a single park run, host cost
per unit of guest work is **identical inside and outside a drain: 15,630 vs 15,426 ns/record,
1.013x.** A drain costs exactly what any other guest work costs.

**What is real is a phase change at the publish:** 72.8 ns/record pre-publish vs **15,619**
post-publish — **>=215x** (and ~1,435x per guest instruction, derived). The ~500x-per-drain and its
~12x residual were **artifacts of dividing a wall-clock duty cycle by an event count across a large
throughput change**. ⛔ **The "~41x demotion" baseline being subtracted everywhere is also wrong.**

Method, with zero code change and worth reusing: `[WATCH]` lines already carry `record #N`, so
wall-stamping the live `boot.log` gives every transition both a wall time and a host-load-immune
work count. The under-counting blind edge closes in the safe direction — post-publish yields 6.7x
*more* records per identical drain — so 215x is a **floor**.

⛔ **`MMIOBusLookup` is a PASSENGER.** Reproduced and revised UP to 46.7% (family 52.1%), but
removing it entirely buys at most **~1.9x of a 215x gap**. The driver is structural: ~88% of
post-publish CPU is `guest_instruction_jit_live_begin` + `ppc_jit_aarch64_compile_canonical` +
`_finalize` — a full `paged_mmu_walk_instruction`, an A64 compile, an `sys_icache_invalidate` and a
W^X toggle **per guest instruction, discarded.**

⛔ **"`MMIOBusLookup` is an exact 0 on the healthy control" — FALSIFIED.** That control was **idle**
(7.4% CPU, 88% `__semwait_signal`). A *busy* control — the park arm's own pre-publish phase — pays
**15.5%**. A hot `MMIOBusLookup` is not a park signature; the **ratio** is (11.3 -> 7,299 ns/record).

⛔ **"5,755 lock sets vs 5,754 clears" — FALSIFIED.** SIGTERM truncation; the next log line is
`[TERM-DUMP] SIGTERM received`. Not a stuck lock, and it closes that lane's blind edge 3.

⚠⚠ **SCOPE: >=215x slow is almost certainly NOT the wall, and must not become the new wall by
default.** Row `1151-WRONG-DURATION` established the park is **scale-invariant** (12.2x guest ticks
-> bit-identical state), and the terminal regime is **idle, not slow** (~230 68k instructions per
60 Hz tick for 160 s). This is a large, real emulator performance defect worth fixing on its own
merits — not a demonstrated cause of the park. ★ Neither target needs the park to reproduce.

Date: `2026-09-03`

### `1151-EE8E-NEVER-RETURNS` — FALSIFIED, and the artifact reproduced by construction (2026-09-03)

**Claim:** the 68k frame `jsr ([ExpandMem+$26e])` at `0x5000ee8e` is entered **once** and never
returns — 4/4 streams, re-test/exit sites `0x5000eeba`/`eebc`/`eebe` = 0.

**It returns.** Issued **6,886** times on the park arm, and the last one went out and came back in
~1 us, 5 ms before teardown, captured as an ordered wall-clocked ring:
`r24=0x5000ee90` (t=177.811960) -> `0x5000ee92`, the return address (t=177.811961) -> `0x5000ee94`.
Balances: `st.b $2fa` 5,876 vs `clr.b` 5,875; path entry 24,893 vs `rte` 24,892 — **exactly one
frame outstanding at SIGTERM**, the one live in the ring. No accumulation. **Positive control**
(VM-off Finder arm): pre-jsr 52,515 and post-jsr 52,515, exactly equal.

★★★ **The artifact was reproduced BY CONSTRUCTION** — the clearest demonstration of lane blindness
in this investigation. With only the legacy-JIT sites the observation window **goes silent at
t=2.507 s of a 178 s run**; adding **one** interp-lane site carries it to **t=177.812 s**. On the
control the legacy-only view already covered the whole run, so **the blindness is a property of the
park arm**. That is why one lane read a live routine as terminal.

⛔ **The coordinator's own adjudication of this dispute is also FALSIFIED.** It held that "the 68k
issues the `jsr` once, thereafter the guard correctly skips, and the callee's 5,663 entries arrive
by the other route." The guard **cycles** 5,876/5,875. The synthesis was right that the two lanes
were not in simple conflict and **wrong about the mechanism** — the truth is simpler: one
instrument was blind.

⛔ **`$2fa = 0xff` at 132 consecutive 1 Hz samples is NOT persistence** — it is a **94.6% duty cycle
at ~33 cycles/s**. The same correction applies to the SIH lane's §16 duty-cycle argument, and
`0x5000eeba`/`eebc` are **175/175**, not 0.

⚠ **This removes a candidate wall; it does not move the wall** (`[ATA] read=829`, no `[READY]`,
3/3). It corroborates `1151-DRAIN-RESIDUAL-12X`'s >=215x post-publish slowdown as the standing
explanation for the throughput collapse. ⚠ Per-PC counts remain **lower bounds**: the verdict rests
on **order**, on **balance between two sites in one routine**, and on an in-run **witness** — never
on an absolute count or a zero. ⚠ Why the legacy-JIT sites go dark at t~2.5 s is **unexplained**,
and that is *earlier* than the publish landmark; no causal claim is made.

Date: `2026-09-03`

### `1151-IDENTITY-VIOLATIONS-ZERO` — decoded; the reassurance was real-mode (2026-09-03)

**The old `identity_violations == 0` was ambiguous three ways** and was routinely read as "identity
holds, V=P is sound." It incremented only when the re-walk **both succeeded and returned a different
PA**, so zero was equally consistent with: the walk agreeing (`identity_ok`), the walk finding **no
translation at all** and being served flat where hardware would DSI (`unmapped`), or **the branch
never running** (a non-measurement). The rescued four-way split separates them, with
`checked == identity_ok + unmapped + REMAPPED` plus `dr1_seen`/`dr0_seen` and a forced-DR1 re-walk
to close the stale-MSR-shadow escape.

**Measured, 3/3 boots, 0 fatals: the zero is the `unmapped` class at 124M.** `identity_ok`
(105,401,274) tracks `dr0_seen` (105,401,726) to **0.0005%** — **every "clean" answer came from real
mode, where translation remaps nothing by definition** — while **every DR=1 check found no
translation.** Under forced DR=1, **all 229.6M checks are unmapped and none identity**, consistent
with `valid_ptes=0` and not producible by a stale MSR bit.

⛔ **So `identity_violations=0` was never evidence about translated mode.** Any conclusion that took
comfort from it was reading a real-mode statistic.

Date: `2026-09-03`

### `1151-TOUCHED-8-OF-197853` — FALSIFIED twice over (2026-09-03)

The published **"touched = 8 of 197,853"** is wrong two independent ways, both found by *running*
the stranded instrument rather than porting it: the bitmap was sized `RAMSize>>12` at base
`RAMBase`, leaving **99.2% of the claimed rows never eligible**; and it probed two candidate bases
without noticing that **`RAMBase == 0` makes them the same address**, so every hit was counted
twice.

**Corrected: 4 of 197,853, coverage COMPLETE** — rows `0x0fdf4000`-`0x0fdff000`, the NK/HTAB
reserved pages under `htaborg=0x0fe00000`. ★ **The conclusion it supported is unchanged** (the
intersection is effectively empty and entirely NK-reserved).

⚠ **Bounding blind edge for this whole family: TOUCH and VERIFY are INTERPRETER-PATH-ONLY.** The
hook is inline in `vm_do_get_real_address` (`vm.hpp`), so a JIT block's inline NATMEM load never
reaches it. **A hit is real; a zero is not proof of no access**, and `lane-visibility-audit.py`
cannot see that site at all — it scans `ppc-cpu.cpp` only.

Date: `2026-09-03`

### `1151-ATA-ORDINALS` — "[#794](https://github.com/khawkins98/NewSheep/issues/794)" and "[#859](https://github.com/khawkins98/NewSheep/issues/859)/[#860](https://github.com/khawkins98/NewSheep/issues/860)" are DIFFERENT ARM PAIRS (2026-09-03)

Two lanes reported a "first divergence" in the ATA stream at incompatible ordinals and the
disagreement was read as a contradiction. **It is not — they are different comparisons and cannot
share an ordinal. Both are real.**

- **"[#859](https://github.com/khawkins98/NewSheep/issues/859)/[#860](https://github.com/khawkins98/NewSheep/issues/860)"** = VM-on **latched** vs VM-on **lane-suppressed** (via `NS_M18_VM_SHADOW_LANE`,
  a knob that **does not exist on this base**).
- **"[#794](https://github.com/khawkins98/NewSheep/issues/794)"** = VM-**on** vs VM-**off** (`NS_M18_CLASSIC_VM_DISABLE`).

**The sharper [#794](https://github.com/khawkins98/NewSheep/issues/794) reading also dissolves on offline resolution:** `0x81d65` and `0x83acf` **both**
resolve to `/System Folder/System`, **resource fork** — same file, same fork, different offset. That
is a *sequence* divergence inside one producer's read stream, exactly as the single-producer result
requires.

⚠⚠ **Two citation traps, both live:** (1) the terminal ATA command is a **WRITE**, so *"all disk
activity ended before the publish"* is **NOT licensed** — only the READ stream had ended at/before
it; (2) this base issues **856 commands** while the portable invariant is **`[ATA] read=829`
READS**. **Never cite an ordinal**; cite the read count.

Date: `2026-09-03`

### `1151-ATA-PRODUCER` — named, and the wall is above Mixed Mode (2026-09-03)

**The producer is 68k Mac OS — the classic File Manager — calling the ROM ATA Manager synchronously
through the Mixed Mode Manager. One producer, no deferred queue, no second submitter.** An
architectural register snapshot at each command-register write, walking the PowerPC back chain,
gives a **byte-identical stack in 856/856 park records and 320/320 Finder-control records**:
KeyLargo command store -> driver internals -> ROM ATA Manager -> `0x501d49a0` inside `NativeATAMgr`
-> `0x500ecac0`, the Mixed Mode dispatcher's return slot. **The client is 68k, proven by the guest's
own ABI** — the crawl stops at a frame whose back-chain word is **odd in 320/320 on both arms**, the
PowerPC Mac OS switch-frame marker, with saved LR and saved RTOC at their fixed offsets in 320/320.

**What it decided:** the terminal burst resolves to a **File Manager volume flush after a block
allocation** (AllocationFile, HFS+ volume header, wrapper MDB, catalog blocks, terminal 18-sector
AllocationFile write), matching the standing receipt that `VM Storage` is resized to
`configured_pages x 4096`. **It finishes committing the VM backing store's metadata and never asks
for another block.** The whole stream occupies **1.138 s**, followed by ~119 s of silence — **a
stopped client, not a slow disk.**

**SETTLED:** the wall is in 68k Mac OS **above the Mixed Mode boundary** — not the ATA Manager, not
the bus driver, not the device. **NOT SETTLED:** whether the missing request is an unraised VM
page-in of the System's resource fork or an unrelated 68k stall. ⚠ The 68k caller's PC is **not
named** — the crawl stops at the switch frame by construction.

★ **Self-falsifications worth keeping:** the lane's own first control (`(r0 & 0xff) == command`) is
defeated by the register allocator, and the instrument **printed INCONCLUSIVE and refused its
records** rather than reporting them. `r24` is **not** a 68k-PC oracle inside a PPC excursion. The
switch frame's `+0x10` is the **CR save slot**, not a return address — a tempting `0x5000ee94`
sighting there was checked and killed (60+ distinct values, `0` in 91/320).

Date: `2026-09-03`

### `1151-MMIO-SHARE-46-PERCENT` — STALE, and a baseline tool falsified (2026-09-03)

**Claim:** `MMIOBusLookup` is **46.7%** of parked CPU (family 52.1%), so eliminating it is worth
~1.9x of the post-publish gap.

**The share was measured before the canonical translation cache landed in the same profile.** With
`NS_IJIT_CACHE=1` the family is **29.92%**, not 46.7%. The span-at-a-time fix then takes it to
**9.62%** — about two thirds of the *live* base, or **~1.29x whole-lane by Amdahl**.
★ **General lesson: re-measure a share after a sibling lands in the same profile.** A stale
denominator silently inflates or deflates every prize estimate derived from it.

⚠ **Two speedup figures disagree and were deliberately not reconciled:** 1.29x (profile share) vs
1.80x (`NS_IJIT_STATS` pair), whose own `__thread_selfusage` was **42.9%/25.4%** of the two arms.
**1.29x is the honest figure; 1.80x is an instrumented upper bound.**

⛔ **`make bench` cannot serve as the baseline harness for this path** — `rom-harness.cpp:205-212`
stubs the entire MMIO bus (`mmio_bus_active = false`, no-op read/write) and never links
`mmio_bus.cpp`. A "no change" result from it would have been a non-measurement.

**What the per-byte structure actually guaranteed: nothing that dispatch depends on.** Every
per-byte `MMIOBusLookup` call is a **pure ownership query** against the static registry — it reads
`regions[]` and touches no device. **No region ever saw a per-byte transaction**, so none needed
per-byte dispatch preserved; device work is still exactly one `region_read`/`region_write` per
architectural access.

⚠ Behaviour change in **both** modes, recorded rather than hidden: `MMIOBusSpanIntersects` and
`MMIOApertureSpanInRange` now return **true** for a span wrapping past 2^32, where the old loops
wrapped and scanned. Conservative for a bypass guard and unreachable at the widths in use.

Date: `2026-09-03`

### `1151-NEVER-RESUMED` — FALSIFIED, and the context is INTACT (2026-09-03)

**Claim (from `I1151-68K-TAIL-TERMINAL-STATE.md` §0, carried into the `HANDOFF` RIGHT-NOW box):**
"the foreground VM-init routine is never resumed" after the VBL taken at pushed PC `0x002d1828`;
control cited was `REACH 0x002d1830` = **MISS** with `0x002d1824` HIT x4.

**FALSIFIED.** `0x002d1828` executes: `r24=0x002d182a` recorded in **8/8** VM-on park runs; on one
run (`slot0/…043841.65033`) execution walks straight-line `0x002d182a … 0x002d185c` with every stack
push matching a live disassembly of the same bytes, and **`0x002d1830` executes**
(`r24=0x002d1832`). The MISS was the known `block_observers` blindness: REACH is legacy-JIT-lane
only and the park arm is where that lane goes dark — the same artifact as `1151-EE8E-NEVER-RETURNS`,
in a second place. ⛔ **Do not cite `REACH … MISS` on the park arm as a measured zero.**

**SURVIVES, and is now properly controlled:** the routine's `unlk`/`rts` at `0x002d18e6`/`0x002d18e8`
**never execute** — zero hits in a band spanning the whole routine (`0x002d13c0-0x002d18f0`) in 5/5
runs, with hits at `0x002d182x` in the SAME band in the SAME run as the in-run positive control.

⛔ **THAT SURVIVOR IS ITSELF FALSIFIED (2026-09-03).** The 5/5 zero was taken at
`NS_M18_FRAME_WATCH_TOP=64`, **below the routine's own ~490-byte frame**. At `TOP=1024` the same band
on the same arm records the `unlk` **and** the `rts` executing in **3/3** solo runs at
t = 26.0 / 22.4 / 30.2 s, `a7 = A7_latch+2`, corroborated by `A7 post-latch max = A7_latch+486`
(predecessors never exceeded `+0`) and `samples_with_a7 >= A7_latch` rising from 18 to 19,210-136,168.
**`0x002d13ce` COMPLETES; the wall is downstream of the whole VM-startup chain.** This is the FOURTH
instrument artifact in this wave to produce a false "never happened".
Primary: `docs/archive/2026-11/newworld-boot/I1151-REGION-WALK-CLEARED.md`.
⛔ **Any `FOREGROUND n=0` taken at `TOP=64` on a PC deeper than 64 bytes into a call chain is a
NON-MEASUREMENT.**

**And the context is INTACT, read from guest memory, not inferred:** the 68k format-0 exception
frame is at `[0x07e113a8, 0x07e113b0)` — `SR=0x2004` (S=1, **IPL=0**), `PC=0x002d1828`,
format/vector `0x0068` (level-2 autovector) — with `A7_latch = 0x07e113b0` identical in **9/9** runs
and the frame still readable at the last sample of a 148 s run in 4/5. Instrument:
`NS_M18_FRAME_WATCH` (default-off, self-tested in-log, declared in `lane-visibility.json`, 0 drift).
Full write-up: `docs/archive/2026-11/newworld-boot/I1151-FRAME-INTACT-VERDICT.md`.

Date: `2026-09-03` · Boots: `8` · Evidence: `docs/archive/2026-11/newworld-boot/I1151-REGION-WALK-CLEARED.md`

Conflicts with: `1151-STARTVM-EPILOGUE`, `1151-STARTVM-DOES-NOT-COMPLETE`
Resolution: {'1151-STARTVM-EPILOGUE': '1151-STARTVM-DOES-NOT-COMPLETE', '1151-STARTVM-DOES-NOT-COMPLETE': '1151-STARTVM-DOES-NOT-COMPLETE'}

### `1151-DEPTH-IS-THE-DISCRIMINATOR` — the two `jsr` lanes are reconciled (2026-09-03)

`I1151-68K-TAIL-TERMINAL-STATE.md` ("the `jsr` at `0x5000ee8e` is entered once and never returns")
and `I1151-JSR-RETURN-VERDICT.md` ("it is issued 6,886 times and returns, last round trip 5 ms
before teardown") are **both correct**. Neither measured **stack depth**, and that is the
discriminator.

Same instruction, same run, split by A7 (`NS_M18_FRAME_WATCH_SPLIT` on the ROM interrupt-exit `rte`
tail `0x5000eec8-0x5000eecc`, threshold `A7 >= A7_latch-64`):

| run | FOREGROUND | last | DEEP | last |
|---|---|---|---|---|
| `slot0/…043841.65033` | 42 | t=32.051 s | 39,279 | t=147.869 s |
| `slot1/…043846.65759` | 12 | t=28.907 s | 37,569 | t=148.057 s |
| `slot1/…044255.73845` | 12 | t=22.469 s | 27,888 | t=148.269 s |
| `slot2/…044300.74068` | 39 | t=24.271 s | 26,754 | t=147.783 s |

The DEEP arm is the in-run positive control; it runs to the last 150 ms. The FOREGROUND arm — the
depth that owns the frame holding `PC=0x002d1828` — stops **~116-125 s before teardown** in 4/4.
⛔ **A whole-run count on this machine's 68k stack says nothing about the outermost frame.** State
the depth or state nothing.

Date: `2026-09-03` · Instrument: `NS_M18_FRAME_WATCH_SPLIT`

### `1151-CONCURRENCY-CHANGES-THE-EXPERIMENT` — measurement hazard (2026-09-03)

**A park measurement taken concurrently and one taken solo are not the same experiment.** Same
binary, profile, ROM, disk and instrument spec:

| arm | runs | band `0x2cb400-0x2cb520` hits | last foreground 68k |
|---|---|---|---|
| **SOLO** | 3 | **696 / 815 / 705** | 13.5 / 49.0 / 15.2 s |
| **CONCURRENT** (2-, 4-way) | 8 | **0 x8** | 20.1-24.9 s |

**3/3 vs 0/8, perfectly separated, p ~ 0.006.** Slot number is not the discriminator.
★ **It is NOT a speed effect** — the witness counts **109.6-111.6M 68k hook calls in every run**,
concurrent and solo alike.

⛔ **NARROWED 2026-09-03 — THIS ROW ORIGINALLY OVERSTATED ITS OWN REACH, AND THE ERROR WAS THE
COORDINATOR'S.** It said "a **foreground** band is reached in one condition and not the other."
**That is FALSE.** The originating lane's own text places its solo band hits at **`d_a7 = -1994`,
which is DEEP**; its solo depth splits read **FOREGROUND 0 / DEEP 10-12**; its §6 attributes the
difference to **deep VM traffic**; and the foreground column **does not separate** (13.5/49.0/15.2
solo vs 20.1-24.9 concurrent). **Foreground activity is present under concurrency.** The banded
counts above are a **deep**-traffic difference, which is a far narrower claim.
⛔ **"Essentially every measurement was taken with 2-6 emulators live" is a default assumption, not
a finding** — only **5 of 20** docs declare host condition, and several ran their arms
**simultaneously into adjacent slots**, a matched design that neutralises the hazard for the
comparison they make.

**Reach, as actually triaged** (`docs/archive/2026-11/newworld-boot/I1151-CONCURRENCY-TRIAGE.md`): **24 IMMUNE / 6
AT RISK / 3 UNCLEAR** across 33 claims in 20 docs, and **only two AT RISK claims carry downstream
weight**. ★ **The park signature is IMMUNE and was reproduced on the originating lane's own SOLO arm
3/3 — the wall is not a contention artifact.** The ATA producer chain (byte-identical stacks, the
640/640 opcode prediction, the 638/638 LBA prediction), the depth discriminator, and the entire
perf/gate program are immune. **The four-gate defaults decision does not need to wait for any of
this.**

⚠ **Honest scope, from the lane itself: association, not mechanism, and order was NOT randomised** —
all three solo runs came after all eight concurrent ones, so **monotonic host drift is not
excluded**. **Falsifier: a randomised interleaved block.** Not yet run.
⛔ This does **not** invalidate concurrent boots generally: counts, ratios, disassembly, byte
identity and same-run depth splits were unaffected and remain sound.

Date: `2026-09-03` · Evidence: `docs/archive/2026-11/newworld-boot/I1151-CONCURRENCY-TRIAGE.md`

### `1151-BURST-PREEMPTION-IS-THE-SHAPE` — DEAD AT BOTH TESTABLE MARGINS; the knob could not deliver it (2026-09-04)

**Claim:** the solo-vs-concurrent `StartVM` effect is carried by the **SHAPE** of the interruption —
a long contiguous stall rather than a uniform slowdown — since the four dead mechanisms (observer
recipe, truncation, tick jitter/cadence, a uniform 0.57x rate cut) are all **uniform**.
Deep doc: [`newworld-boot/I1151-BURST-PREEMPTION.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-BURST-PREEMPTION.md).

**⛔ LEG 0 — THE INSTRUMENT COULD NOT DELIVER THE EXPERIMENT, AND ITS RECEIPT SAID IT HAD.**
`I1151-TIMING-HEALTH.md` §7 named `NS_TICK_LATE_INJECT_US`/`_EVERY`/`_AFTER` as able to produce a
burst and called it the cheapest un-run experiment. It could not. `Delay_usec()`
(`timer_unix.cpp`) is documented and built for **`<1 second`**; its macOS `USE_NANOSLEEP` path sets
`tv_sec = 0, tv_nsec = usec*1000`, so any request `>= 1 s` is an **invalid `timespec`** that
`nanosleep` rejects with `EINVAL`, sleeping **ZERO**. A `3,000,000us x 27` arm printed
`injected_us=81000000` while the **same run's** `[TICK-HEALTH]` read **1.55 ms mean lateness,
`>16ms=0`, `resyncs=0`**. ★ Caught **only** because that lane built two instruments and wrote the
rule *"the injector cannot claim an effect the health line does not also show"*. Fixed
(`4f2744f43`): chunked sleep, **delivered time MEASURED**, receipt prints `requested` **and**
`delivered` with a `WARNING` below 90%. `make test-jit` 420/420, `make e2e` PASS.

**⛔ LEG 1 — A DELIVERED BURST IS INERT AT GATES ON.** Post-fix the same request delivers
`18240961us` against `18000000us` requested, **max lateness 3.05 s**, `resyncs=6`, cadence
60.15 -> 44.3 Hz. At `armed=1,1,1,1`, **57.7 s of delivered burst stall** gave dwell **0.104 s**
against a control's **0.105 s**, both completing. Burst, uniform and no-stimulus are
indistinguishable. **Bounded:** dead *at a margin of 300-2000x*, not in general.

**⛔ LEG 2 — AND IT IS UNTESTABLE AT GATES OFF, because that end is fully censored.** A
pre-registered 16-boot block (`PREREG-2-RESCOPED.md`, committed with no data), gates forced
`0,0,0,0` and quoted per run, `FATAL=0`, 0 excluded: arm A **0/6** `[0.00,0.39]`, arm U **0/4**
`[0.00,0.49]`, arm X **0/6** `[0.00,0.39]` — **16/16 censored**, all with the identical signature
`band hits=4, last_r24=0x002d1828` (the first unmask), `A7 max-latch=+0`, `phys=0x7c20`. Zero
events means the log-rank has **no power**: P1/P2 are **UNTESTED, not falsified**, and the block's
own pre-registered validity check (arm A must reproduce the 10-125 s dwell band) **FAILED**.

**★★ LEG 3 — THE FINDING WITH THE WIDEST BLAST RADIUS: "gates OFF" names TWO configurations.**
The 21-completer band **dwell 10.62-124.82 s, median 34.65, 21/28** belongs to binary
`5b470cc6…`, whose 28 committed rows report the four gates as **`no-banner`** — *the gate code is
not in that binary*. That is **not** `0,0,0,0` (gates present, forced off), which gives `zg-*GO`
**0/4** plus this lane's **0/16** = **0/20**. `I1151-ZERO-OF-14-RESIDUAL.md` §9 limit 3 already
warned *"Do NOT compare the `0,0,0,0` sub-arm to the primary's arm H — they are different
binaries"*. **`0,0,0,0` is a FLOOR, not the documented middle:** an arm run there is censored
before the stimulus is applied, exactly as an arm at `1,1,1,1` completes before it is applied.
Both ends are draws, at opposite ends.

**★★ LEG 5 — AND THE MIDDLE *IS* REACHABLE, WHICH FALSIFIES THIS LANE'S OWN FIRST READING.**
A 6-boot dose-finding block (exploratory, n=2 per cell, `FATAL=0`, **6/6 completing**, gate state
quoted per run) finds a **monotone ladder**, not a switch: `1,1,1,1` -> dwell **0.104-0.207 s**;
`1,0,0,1` (both MMIO span gates off) -> **0.348, 0.363 s**; `0,1,1,1` (**`NS_IJIT_CACHE` off
alone**) -> **2.872, 4.048 s**; `0,1,1,0` -> **4.99, 5.638 s**; `0,0,0,0` -> **censored**.
⚠ Precise claim: *all four together* is a **cliff**; *individually* they are a **dial**, and
**`NS_IJIT_CACHE` is the dominant term** (~30x on its own, against ~3.4x for both MMIO span gates).
`blocks_per_s` moves only 357k-364k across the whole ladder, so **dwell is not a simple function of
throughput**. ★ **HANDOFF: cell `0,1,1,0` is a reachable near-critical regime — dwell ~5 s, ~50x the
default margin, uncensored, completing 2/2 — so dwell has spread and a log-rank has power there.
Rerun arms A/X/U/burst in that cell, n=4 each on dwell.** That is the powered version of the
experiment this lane could not run, ~16 boots.

**★ LEG 4 — "solo by emulator count is not solo by CPU" gets a partial, measured answer.**
16 `yes > /dev/null` spinners drove `loadavg` to **81.36** on a 10-core host and cost the emulator
**~3-4 % of throughput** (`blocks_per_s` 355k vs 365k) with **`cpu_per_wall` unmoved** (1.017-1.023
in both arms). macOS does not take the core away at default QoS, so non-emulator CPU load of this
kind **cannot be assumed** to account for the residual lane's six pruned emulator-solo runs. ⚠ Arm
X is therefore **weak, not null** — and on that ~4 % dose it still shifted the **latch** (median
**13.18 s** vs A **10.34 s**, exact one-sided Mann-Whitney **`p = 0.0022`**; X vs U `p = 0.0048`).
⚠ **Latch is post hoc and was not the endpoint.** `A` vs `U` is **not** significant (`p = 0.381`),
so the counter-intuitive prediction that a uniform tick delay *shortens* progress is neither
supported nor refuted.

⚠ **The ATA/AIM watchdog was NOT examined, and could not have been by these arms.** Verified from
the frozen binary (`nm` shows `timer_thread_active` = `PRECISE_TIMING_MACH`): `timer_func` sleeps on
its own Mach clock and delivers via `TriggerInterrupt()`, and `emul_op.cpp`'s 60 Hz
`TimerInterrupt()` calls are under `#if !PRECISE_TIMING`. **The Time Manager's clock and its
delivery both bypass the tick thread**, so no tick-injector arm can trip a host-time watchdog;
only a CPU-thread arm could. Examination was pre-registered as conditional on the burst
suppressing, and it did not.

⚠ Scope: ROM v02.27 x VM-ON x `target-921-classic-hfs.dsk` x 9.2.1 x `sheep boot --clone-ata`,
210 s, 24 scored boots, `FATAL=0` in every one, 0 excluded. Foreign emulators were live for most
runs (`NLIVE` 1-2, recorded per run from `ps`); arms were run in a strict rotation so this is
shared across arms, and **no run here is claimed to be host-solo**. No boot reached the Finder.

Date: `2026-09-04` · Evidence: `docs/archive/2026-11/newworld-boot/I1151-BURST-PREEMPTION.md`

### `1151-HOST-TICK-JITTER-IS-THE-COUPLING` — FALSIFIED (measured, two legs, 2026-09-03)

**Claim:** the solo-vs-concurrent `StartVM` effect above is carried by **host timer jitter** — the
60 Hz tick arriving late, or being dropped, because another emulator is competing for the host.
This was the natural mechanism to propose: two emulators have private COW disks and separate
address spaces, so they are isolated in memory and on disk but **not in time**, and
`tick_func()` (`main_unix.cpp`) is a plain pthread sleeping to a deadline that drives the guest's
VBL, its `Ticks` rider, the DEC re-kick and the host EXT source.

**Leg 1 — the channel is EMPTY, organically.** `[TICK-HEALTH]` (new, always-on, exit-time receipt)
measures each wake-up against the thread's own intended deadline and, for the first time, counts
the schedule **resyncs** — the `next = GetTicks_usec()` reset that `tick_func` performs after
falling more than a whole period behind, which previously left a dropped tick with **no witness
anywhere**. Across every boot this lane ran, at 3 and at 6 live emulators on a 10-core host:
**`resyncs = 0` and `>16 ms = 0`, every run.** Not one tick was ever dropped or arrived a whole
period late. Mean lateness moves only 1.65 ms -> 1.81 ms with load, and is **not monotone** in
emulator count — the dominant term is our own CPU thread competing with our own tick thread inside
one process.

**Leg 2 — a stimulus 59x worse than anything organic does NOT move the endpoint.**
`NS_TICK_LATE_INJECT_US=50000` (new, DEFAULT-OFF, arming-receipted) makes the tick late on purpose.
Measured on the park arm: mean lateness **1.66 ms -> 97.5 ms** (59x), max **157 ms**, **every** tick
late by more than a period, **every** tick dropping the schedule, and the guest's VBL cadence
falling **60 Hz -> 17.5 Hz**. `blocks_per_s` and `cpu_per_wall` are unchanged, so the rate channel
is untouched by construction. **`StartVM` completed anyway**, scored on the two non-perturbing
witnesses (`[PTCH420-SIZE] phys 0x7c20 -> 0x6ba0`, `A7` post-latch max) with the band ring agreeing:
**`on` 4/4 and `off` 4/4** in an interleaved,
serial, 8-boot A/B, with the SAME endpoint values in all eight runs (`phys=0x6ba0`,
`A7 max-latch=+498`, band `hits=77` ending `0x002d18ea`, `hash=f459f486`, `FATAL=0`). Fisher
`p = 1.0`. The injected arm delivered the guest **2600-2628** VBLs where the control delivered
**8954-8968**. ★ This also extends `1151-WRONG-DURATION` onto a new axis: that row showed the park
invariant to `NS_TIME_SCALE`, which inflates the guest *clock* at a true 60 Hz *cadence*; this
changes the **cadence** by 3.4x and the park is invariant to that too.

**Leg 3 — an independent, code-free stimulus drives the cadence 11.3x down, same answer.** Three
boots under `taskpolicy -c background` (background QoS, which macOS implements partly as timer
coalescing): **170-174 ms mean lateness, `resyncs` on ~99% of wake-ups, and the guest's VBL cadence
falling to 5.3 Hz**. `StartVM` completed **3/3**, byte-identical endpoint. **Across all 11 boots of
that lane, on three tick-delivery regimes (60 Hz, 17.5 Hz, 5.3 Hz), completion is 11/11.**

⛔ **So the jitter channel is not merely small here — it is absent, and it is inert at 59x.** This
does **not** falsify the 11/14 vs 0/8 association itself (that row's own pre-registered falsifier, a
randomised interleaved block, is still unrun). It removes one proposed mechanism.
⚠ **The RATE channel is NOT closed by this lane** — it is neither measured nor excluded here. The
`taskpolicy` arm was proposed as a rate stimulus and the receipt showed it is not one for this
workload (`blocks_per_s` fell ~5%, `cpu_per_wall` 1.026 -> 0.985); isolating rate would need
something that starves the CPU thread without touching timer delivery, which does not exist yet.
★ **The row above does supply a prior negative for it:** its witness counts **109.6-111.6M 68k hook
calls in every run, concurrent and solo alike** — i.e. the guest did the same amount of work in
both arms, which is a prior negative against the RATE channel. Between the two,
**the timing-coupling explanation for that association currently has no surviving mechanism.**
⚠ Scope: this is measured on the NewWorld 9.0.1 ROM x VM-ON x `target-921-classic-hfs.dsk` x
`heavy-finder-v0227` park, on a 4P+6E 10-core host. It says nothing about a host loaded far past
what this lane could create — `cpu_per_wall` never fell below 1.0 in any arm. Deep doc:
[`docs/newworld-boot/I1151-TIMING-HEALTH.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-TIMING-HEALTH.md).

> ⚠ **ANNOTATED 2026-09-16 (pointer, not a reopen; verdict unchanged).** [#1608](https://github.com/khawkins98/NewSheep/issues/1608)
> changes the guest outcome with host load and with a SIGSTOP/SIGCONT throttle, a stimulus past this
> row's stated scope (`cpu_per_wall` never below 1.0). Its bearing on this row is UNMEASURED. See the
> 2026-09-16 annotation on `1151-WRONG-DURATION`, which also records that `NS_TIME_SCALE` is not
> uniform across guest clocks ([#1616](https://github.com/khawkins98/NewSheep/issues/1616)).

Date: `2026-09-03`

### `1166-COMPLETION-TRACKS-MEASURED-THROUGHPUT` — FALSIFIED (pre-registered, 64 boots, 2026-09-04)

**Claim:** `StartVM` completion on the [#1151](https://github.com/khawkins98/NewSheep/issues/1151) NewWorld VM-on park is a function of the guest's
**throughput**, as measured by `[RATE-HEALTH]`. This was the leading surviving mediator in [#1166](https://github.com/khawkins98/NewSheep/issues/1166) —
the observer recipe, throughput truncation, tick jitter/cadence and the latch shift are all dead,
and the rate channel was recorded there as *"neither measured nor excluded"*.

**Pre-registered before any boot** (`docs/archive/2026-09/newworld-boot/I1166-RATE-DOSE-DATA/PREREG.md`, commit `6b35d72e6`, plus three
amendments/stages each committed before the boots they govern): the four [#1151](https://github.com/khawkins98/NewSheep/issues/1151) perf gates as the
dose knob, five combinations chosen from the chain's source-read dependency structure, n = 6 per
point, interleaved, the non-perturbing W1/W2 witnesses, `NS_M18_REACH` never armed, and a decision
rule fixed in advance. **One binary (`md5 c91cafd649a7d05d4c516d6ab605c8d7`), gate state the only
difference, gate state quoted from each run's own `armed=` banner.**

**FALSIFIED, two ways.**

1. **The dose does not predict the outcome.** `bps_active` spans **1.93x** (10.4M-19.8M) across
   every point with **no** relationship to completion: pooled completing-vs-non-completing
   Mann-Whitney **`p = 0.938`**, every adjacent pair of dose points **`p > 0.48`**, and the
   **highest-rate all-off run FAILED while lower-rate runs completed**. Stage 1: all-off **0/6**,
   the other four points **6/6 each** (`p = 0.00108` each) — a flipped outcome at an
   indistinguishable dose.
2. **⛔ AND THE SENSOR CANNOT SEE THIS ARM AT ALL, which is why.** `SheepGuestWorkBlocks()` sums ten
   diag-region counters; the guest **leaves those lanes at ~5 s** when it enters the arena.
   `cum_blocks` freezes and **142 of 147** one-second windows read a **hard zero** while
   `cpu_per_wall` holds at **~1.03** and `[FRAMEW] WITNESS` counts **1,367,959,820** hook calls out
   to **t = 147.963 s**. Both arms then do the **same counted work** over the **same fixed run
   length**, so `overall_blocks_per_s` is **pinned near 5.2e5 regardless of guest speed** — it read
   **521,022 vs 512,824 (1.6 % apart)** for arms whose real speed differed **22 %**.

⚠ **WHAT IS NOT FALSIFIED, AND THE DISTINCTION IS THE POINT.** *Rate* is not dead — **rate as this
tree measures it** is. On a **continuous** endpoint (**dwell**: `[FRAMEW] LATCH` to the worker's
`rts`) the gates are a **clean monotone ladder over 2,080x**: `NS_IJIT_CACHE` alone **0.43 s**,
`NS_MMIO_SPAN_HULL` alone **2.41 s**, `NS_GDM_SPAN_ONCE` alone **3.60 s**, `NS_MMIO_SPAN_FAST`
alone **4.41 s**, all four on **0.125 s**, all four off **bimodal**. **All four gates are
individually sufficient**, `NS_IJIT_CACHE` dominant by 5-10x, for the **same guest work**
(`band_hits` 77-80, terminal record `0x002d18ea`, in all **38** runs reaching it). Same trajectory
in different time **is** a rate. A pre-registered duration arm settles what remained: given **450 s**
instead of 150 s the all-off configuration completes **5/5** (against `2/12` at 150 s, one-sided
Fisher **`p = 0.0034`**) with dwell **8.4-131.0 s** against the all-on control's **0.06 s** —
**all-off is SLOW, not broken**, and binary "completion" is this continuum **censored by the
observation window**. That ladder lives in the **arena phase**, which **no counter in this tree
measures**, so the rate is inferred from a time and an invariant trajectory rather than read off an
instrument — building that counter is the named next step.

⚠ **A truncation this exposes, which reaches beyond this lane:** the all-off dwells visible at 150 s
were **10.6 and 14.3 s**, the only ones that fit; the untruncated 450 s sample is
**8.4 / 15.3 / 30.3 / 104.9 / 131.0 s**. **Any statistic taken from completing runs near this
park's window edge is biased fast.**

⚠ **Scope.** One arm: v02.27 x VM-ON x `target-921-classic-hfs.dsk` x 9.2.1 x `--clone-ata`.
**All runs are the `0,0,0,0` gates-present-and-forced-off configuration, banner-verified per run —
NOT the older `no-banner` binary**, which [#1166](https://github.com/khawkins98/NewSheep/issues/1166) records as a different arm that behaves differently.
`bps_active` ends near the latch, so it is only mostly pre-outcome, and the pre-registered
contamination control could not run (no point had both outcomes at n = 6). Deep doc:
[`docs/newworld-boot/I1166-RATE-DOSE-RESPONSE.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1166-RATE-DOSE-RESPONSE.md).

Date: `2026-09-04` · Boots: `64` · Binary MD5: `c91cafd649a7d05d4c516d6ab605c8d7`

### `1151-CB486-HANGS` — FALSIFIED, and a replacement candidate named (2026-09-03)

**Claim:** `0x002cb486`, entered by the second `jsr` at `0x002d185a` and not returned, is where the
foreground stops.

**`0x002cb486` is the 68k VM Manager's `HoldMemory`-class page-hold entry** (live disassembly,
1568/1568 cells MEASURED), and its caller `0x002d13ce` is the VM Manager's **startup** routine,
which publishes its globals at low memory `$B78`. **Call #1 holds the VM module's own code; call #2
holds its own globals block — ONE PAGE.** Both `flag=1`, counters-only. **Call #2 is the smaller, so
its arithmetic is a single 16-bit increment: nothing in `0x002cb486` can hang for a one-page hold.**

⛔ **"Entered and never returns" was never even tested.** Its only evidence was `r24=0x002d185e`,
which by the DR's **word+2 convention** is the **extension word of the `jsr`**, not entry to the
callee. In-run control: `SPLIT=0x002cb486-0x002cb48a` gives FOREGROUND n=0 / **DEEP n=10-12**, last
at t=122.1 s, and the band ring catches HoldMemory's epilogue **and its `rts`**. **The routine
works.**

★ **Replacement candidate, with a falsifier** — ⛔ **the falsifier was RUN and the candidate is
CLEARED (2026-09-03), and this row's `FOREGROUND n=0` evidence is a `TOP=64` threshold artifact; see
the correction under `1151-NEVER-RESUMED` and `docs/archive/2026-11/newworld-boot/I1151-REGION-WALK-CLEARED.md`.**
Band `0x002cadb2-0x002cae20` run solo is hot and then goes SILENT (1,167/1,227/1,221/1,221 deduped
transitions, last at t=25.5-47.7 s of ~148 s runs, ring tail = the walk's own exit path), and
`0x002cb486` is entered **from the FOREGROUND** and returns, three times. **No unbounded construct
remains on the path; the wall is downstream of the VM-startup chain.** Original text follows.
`0x002cadb2` is a **bare linked-list walk over the
region list with no iteration cap**, and the two calls take **different branches** of it. It is the
only unbounded construct on call #2's path **and it runs BEFORE the IPL-7 raise** — so a stall there
is consistent with deep interrupts continuing for 120 s, **which an IPL-7 stall inside `0x002cb418`
would not be.** Falsifier: band `0x002cadb2-0x002cae20` on a run that reaches `0x002d185a`.

★ **Two tooling traps:** the **`@twi-trap` `NS_M18_PAGED_READ` dump is not the code** (1567/1568
cells differ from `@atexit`) — disassembling it would have produced a **fabricated routine**; and
**capstone `CS_ARCH_M68K` invents an instruction at a truncated buffer end**.

Date: `2026-09-03` · Instrument: `NS_M18_PAGED_READ` · Evidence: `docs/archive/2026-11/newworld-boot/I1151-REGION-WALK-CLEARED.md`

### `1151-REGION-WALK` — cleared, and the threshold named (2026-09-03)

⚠ **The `never resumed` half of this is already recorded above under `1151-NEVER-RESUMED`; this row
adds what that one does not — the cleared region walk, the threshold mechanism, and the
consequence for where the wall now is. Do not read them as two independent findings.**

**Claim:** the routine at `0x002d13ce` is resumed after its VBL but its `unlk`/`rts` at
`0x002d18e6/e8` never execute, so the foreground stops there. Two lanes, two instruments.

**The `rts` executes.** At `NS_M18_FRAME_WATCH_TOP=1024`, 3/3 solo runs record the identical
sequence through `0x002d18e6 unlk` and `0x002d18e8 rts` with `a7 = A7_latch+2`, at t = 26.00 /
22.35 / 30.23 s. Confirmed by a quantity the ring cannot fake: **`A7 post-latch max` reaches
`A7_latch+486`** where predecessors never exceeded **+0**, and samples with `a7 >= A7_latch` rise
from **18** to **19,210 / 52,624 / 136,168**. The frame stays popped, and `0x002cb486` is entered
**from the foreground** three times, returning each time.

⛔ **The cause was the instrument. `TOP=64` sits BELOW the routine's own ~490-byte frame**, so it
classified the routine's own execution as DEEP and reported FOREGROUND zero. **Same band, same arm,
same run: FOREGROUND 0 / DEEP 1167 at `TOP=64`; FOREGROUND 726 / DEEP 495-501 at `TOP=1024`.** The
zero is demonstrated to be the threshold, by construction.

**Retroactive:** any `FOREGROUND n=0` taken at `TOP=64` on a PC deeper than 64 bytes into a call
chain is a **non-measurement** — this voids the eleven zeros in `I1151-CB486-NAMED.md` §0(2)/§2.

★ **The region walk is cleared as well** (its own target): band `0x002cadb2-0x002cae20` runs hot then
goes **silent** at t=25-48 s of ~148 s runs whose witness counted execution to the last millisecond;
its final records are **the walk's own exit path** at constant `d_a7=-176`, and the foreground count
is **exactly 726 in 3/3**. *A spin does not stop, and does not stop after the same instruction count
every time.* `0x002cb23a` was dumped and has **no unbounded construct**.

★★ **THEREFORE THE WALL IS DOWNSTREAM OF THE ENTIRE VM-STARTUP CHAIN.** The guest is alive at
t=148 s cycling `0x002ce716-0x002ce734` <-> ROM `0x5000e370`/`0x5000ec58` <-> `0x5000eec8` at
`d_a7 ~ -1000`, **1.87M foreground transitions in. That loop is unidentified.**

⚠ **This is the FOURTH instrument artifact to produce a false "never happened" in one night**, after
the `block_observers` family (twice) and the `r24` word+2 convention. **The pattern is always a
threshold or hook boundary the analyst did not check against the thing being measured.**

Date: `2026-09-03` · Instrument: `NS_M18_FRAME_WATCH_TOP`

Conflicts with: `1151-STARTVM-EPILOGUE`, `1151-STARTVM-DOES-NOT-COMPLETE`, `1151-6B82-SHRINK`
Resolution: {'1151-STARTVM-EPILOGUE': '1151-STARTVM-DOES-NOT-COMPLETE', '1151-STARTVM-DOES-NOT-COMPLETE': '1151-STARTVM-DOES-NOT-COMPLETE', '1151-6B82-SHRINK': '1151-STARTVM-DOES-NOT-COMPLETE'}

### `1151-CB486-FOREGROUND-ZEROS` — cleared, and the threshold named (2026-09-03)

Joint source record: `1151-REGION-WALK` / `1151-CB486-FOREGROUND-ZEROS`. See `1151-REGION-WALK`.

Date: `2026-09-03` · Instrument: `NS_M18_FRAME_WATCH_TOP`

### `1151-WILD-BLR` — ⛔ PARTLY WITHDRAWN 2026-09-23 ([#1882](https://github.com/khawkins98/NewSheep/issues/1882), PR [#1904](https://github.com/khawkins98/NewSheep/issues/1904): the ROOT paragraph), was ROOT CAUSE, and it is ours (2026-09-03)

<!-- CLAIM-REF: 1151-WILD-BLR status=PARTLY_WITHDRAWN -->
> ⛔ **PARTLY WITHDRAWN 2026-09-23.** The dispatcher, jump-table and clobber measurements below
> stand. The **ROOT** paragraph ("publishes `Bank0` … **as usable**, which contains all of them …
> **The NK's code image is carved from nothing**") is **withdrawn**. That `Bank0` is our *forge*
> NKSystemInfo at `0x68ff4000`, which the live NanoKernel does not read. The live table the
> Trampoline builds (`[KDP-0x20]+0xDF0`) already excludes `[0x00eff000,0x01000000)`. VERIFIED in five
> retained v02.27 dumps, on the [#1882](https://github.com/khawkins98/NewSheep/issues/1882) v02.28 arm, and on the QEMU oracle, which places the NK at the
> same physical `0x00f10000`. The guest's map is right. What is ours is the **translation**: our
> lanes serve blue DR=1 stores flat, while the NK maps blue logical addresses elsewhere (QEMU:
> `0x00f0ff40` -> `0x0126cf40`). That is the [#1621](https://github.com/khawkins98/NewSheep/issues/1621) flat-serving class, which also withdraws [#1882](https://github.com/khawkins98/NewSheep/issues/1882)'s
> earlier "not the [#1760](https://github.com/khawkins98/NewSheep/issues/1760) class". The regression is the RAM-at-page-0 rebase `db4be3e0d` (landed in
> `4919cd5ba`). It moved blue's flat range onto the window; the window did not move. "Not fixed:
> `Bank0` cannot express a hole" is moot, because the live table already has the hole. Replacement:
> [`newworld-boot/I1882-NK-WINDOW-DESIGN.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I1882-NK-WINDOW-DESIGN.md) §0-§2,
> [#1882 comment](https://github.com/khawkins98/NewSheep/issues/1882#issuecomment-5787524339), and
> the `addresses.tsv` rows `[0x00eff000,0x01000000)`, `0x00f0ff40` and `0x00f1ad88`. Kept verbatim
> below as history.

**Claim under test:** something writes a garbage link register on the VM-off arm, producing a `blr`
to a wild address and a host SIGSEGV at ~10.5 s.

**Nobody wrote a garbage LR.** Guest `0x00f1aca4` (static ROM `0x5031aca4`) is the **NanoKernel's
`sc` dispatcher** — disassembled and read back live (`MEASURED(IDENTITY)`). It ran **14 times** in
the retained window: **13 sane exits, one wild.** Because `target = entry + 0x00f1007c`, the raw
table word is recoverable from every recorded `lr`: healthy `0x0000d824` (confirmed by a live read
of `[0x00f1ad34]`); wild `0x16161616`, `0xab00000a`, `0x80497268`, and **`0x5363616e` = ASCII
`"Scan"`.** **Heap text, sitting in a jump table.**

**Producer named:** `NS_JIT_WATCH_ADDR=00f1ad34` points at **ROM `0x500f4e40`, the `lfd`/`stfd`
BlockMove loop**, and that same run faulted with `lr = 0x80497268 + 0x00f1007c` — **exactly the
watched write.** One BlockMove wipes at least `0x00f10000..0x00f1ad34` of the **live NK image**.

**★ ROOT, AND IT IS OURS:** `[S2B-PARCEL]` stages the parcels, the NK launch stub and the **NK body
at `0x00f10000`**; `[NW-TRAMP]` then publishes `Bank0 = [0x00000000..+0x0fc00000)` **as usable**,
which contains all of them. The **[#324](https://github.com/khawkins98/NewSheep/issues/324) carve reserves only the top 4 MB** — the NK's KDP/IRP
**data**. **The NK's code image is carved from nothing.** Same wrong-memory-map class as [#324](https://github.com/khawkins98/NewSheep/issues/324), one
region lower. ⚠ **Not fixed: `Bank0` cannot express a hole. That is a design call.**

**Hypotheses:** **A killed** — `[r6+0x104]` is the selector and it is correct (`0x1f`, matching all
13 sane dispatches); nothing restores an LR. **B survives, refined.** **C killed** — the same watch
on the VM-**on** clone over 90 s never sees the clobber, with the instrument proven live in that
same run by its NK-install receipt.

⛔ **Also falsified:** the `0b10` low-bit regularity across the wild LRs (`0x80497268 & 3 = 0`);
**`NS_JIT_TRACE_RING` does not suppress the phenomenon** — the single run suggesting it was variance,
caught only because the control was run; and the lane's own register-only reading of `r14`,
corrected by disassembly.

⚠⚠ **Operational trap, relevant to every future use of the guest-authored pair:** the staged clones
are `r--r--r--` and **`cp -c` preserves mode**, so a bare `--clone-ata` off the staged directory
hands the emulator a **read-only disk** and parks far earlier (`read=63`) — **a different
experiment.** Copy to writable scratch first.

⚠ **Blind edges:** BlockMove's **caller, source, dest base and length are NOT named** (`[WATCH]`
prints the JIT block-entry PC, not the storing instruction). The clobbered extent is **bounded by
four watch addresses, not measured.** **Why VM-off reaches this allocation and VM-on does not is
INFERRED** — VM-on's own park is ~148 s and the watch ran 90 s, so a later clobber would have been
missed. Scoped to this clone pair on v02.27.

Date: `2026-09-03`

### `1151-NK-BANK-CARVE` — the remedy is constructible, faithful, and INERT (2026-09-03)

> ⚠ **SUPERSEDED IN PART 2026-09-23 ([#1882](https://github.com/khawkins98/NewSheep/issues/1882), PR [#1904](https://github.com/khawkins98/NewSheep/issues/1904); `1151-WILD-BLR` above is now PARTLY
> WITHDRAWN).** The **INERT** verdict stands, with an earlier reason than the one given here: the
> gate edits our *forge* NKSystemInfo, and the live Trampoline table already has the hole
> `[0x00eff000,0x01000000)`. So the **Proposal** premise ("the NK's code image sits inside published
> `Bank0`") and "★ The reason is the finding" are superseded as explanations. "A SECOND uncarved live
> region `[0x01000000, RAMSize)`" is a forge-table reading: the live table's usable banks
> `[01000000,01181000) [01184000,10000000)` hand that range to the guest. "What would work … relocating
> the image above the usable top" is **REFUTED** (`1151-NK-IMAGE-RELOCATABLE`; the QEMU oracle places the
> NK at the same `0x00f10000`). See
> [`newworld-boot/I1882-NK-WINDOW-DESIGN.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I1882-NK-WINDOW-DESIGN.md) §0-§2. Kept
> verbatim below.

**Proposal:** the NK's code image sits inside published `Bank0` and gets overwritten by a guest
`BlockMove`; express a hole with a second bank so it is not in any published bank.

**Both unknowns resolved, both in the reassuring direction.** From the NanoKernel's own source
(`NKInit.s ListFreePhysicalPages`, the v2 kernel we run): a **fixed 26-iteration loop, no early exit
on a zero bank, no contiguity or sortedness requirement** — non-contiguous banks are handled. And
**`NKSystemInfo` expresses 26 banks** (`Bank0Start..Bank25Size` at `+0x030..+0x0FC`); the IRP table
is not a separate structure. **The remedy was fully constructible.**

⛔ **And it is measured INERT: the clobber survives 6/6 armed** (3/3 two-bank hole, 2/2 raised single
bank, plus the pre-change and final gate-off controls at 1/1 each, every run with its watch's own
positive control, all 9 solo, `EXC-NK] FATAL`=0).

★ **The reason is the finding:** the free list is a **linear array** and the blue area is anchored at
the **first non-zero bank**, so a hole only subtracts pages from the **top** of the logical area. The
clobbered table at `0x00f1ad34` sits at **15.7 MB, near the bottom** of the blue heap — **trimming
the top cannot stop an allocator walking up from low memory from handing it out.** Option C (raise
the single bank) is **worse** for the same reason.

**The NK image extent, measured not guessed:** guest **`[0x00C00000, 0x01000000)`, exactly 4 MB**,
taken from the staging side and confirmed against the live guest image and the decompressed ROM
word-for-word (7 of 8 probes exact, the one non-match being residual bytes at the end of the staged
compressed container).

⚠ **A SECOND uncarved live region, named not chased:** `[0x01000000, RAMSize)` is our OF-CI claim
arena, holds live content, and is **also inside published `Bank0` and also carved from nothing.**

**What would work, and why it was not attempted:** relocating the image above the usable top. **~40
production constants hard-code addresses inside the image at its current base** (`kIsiHandlerPa`,
`kSystemHandlerPa`, the whole v02.27 activation-ledger PC set, `NS_POST_MR_NK_EXEC_BEGIN`). **That
is a program, not a flip-last gate.**

Date: `2026-09-03` · Instrument: `NS_POST_MR_NK_EXEC_BEGIN`

### `1151-FRONTIER-GATE-UNARMABLE` — a default-off gate that cannot arm (2026-09-03)

`MachineFrontierGate()` resolves **only names in the `k_graduated_gates` DEFAULT-ON catalog** and
**returns false for everything else**, so a new **default-off** gate routed through it is **silently
unarmable**. Three boots reported "armed and inert" **with no receipt line in the log at all** and
were **caught by the missing receipt, not the outcome**, then discarded.

**Standing rule: every gate prints an arming receipt, and a run with no receipt is a
NON-MEASUREMENT — not evidence the gate did nothing.** This is the fifth boundary-of-the-instrument
trap in this campaign, after the `block_observers` family (twice), the `r24` word+2 convention, and
a frame-watch threshold below the watched routine's own frame.

Date: `2026-09-03` · Boots: `3` · Gate state: `default-off; unarmable through MachineFrontierGate`

### `1151-FLMP-OBSERVER-READY-TO-RUN` — the sixth boundary trap (2026-09-03)

**Claim under test:** *"`Gestalt('flmp')` on the park arm is the highest value-per-second run
available and the instrument is already on `main`"* —
[`newworld-boot/I1151-PTCH420-ENGINE-REQUIREMENTS.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-PTCH420-ENGINE-REQUIREMENTS.md)
§7 item 1. The *instrument* half is true. The **ready-to-run** half is **FALSIFIED**.

`file_mapping_gestalt_idle_service()` is called only from the `OP_IDLE_TIME` handler
(`SheepShaver/src/emul_op.cpp`, symbol `EmulOp` idle path) and returns immediately unless
`g_boot_idle_emitted` is set. That flag is set in exactly one place: the one-shot `[BOOT] idle`
block, i.e. **the guest's first Finder idle**. Arming the gate on a boot that never reaches that
idle produces no sample, no `[FILE-MAPPING-GESTALT]` line, and no arming banner — **an empty log,
not a negative result.**

**Receipt, zero boots:** of the 40 most recent retained runs under `/tmp/ss-slots/*/runs/`,
**exactly one** emits `[BOOT] idle` and `[SYSV]` — the VM-off Finder control. **Every park arm
emits zero.** So on the arm where the question matters, `flmp` "undefined" and "never sampled" are
the same log.

⛔ **Do not read a missing `[FILE-MAPPING-GESTALT]` line as "`StartVM` did not complete."** To
answer §7 item 1 the sample must be taken from a hook the park arm actually reaches; that is work
to build, not a run to schedule.

★ **The pattern, sixth instance:** the observer's arming precondition sits **downstream of the
thing it was built to measure.** After the `block_observers` family (twice), the `r24` word+2
convention, the frame-watch threshold below its own frame, and `MachineFrontierGate()` resolving
only default-ON names. Same shape every time.

Date: `2026-09-03` · Evidence: `docs/archive/2026-11/newworld-boot/I1151-PTCH420-ENGINE-REQUIREMENTS.md`

### `1151-VM-OWNS-TICK-CHAIN` — FALSIFIED (2026-09-03)

**Claim under test:** *"The VM module owns the 60 Hz tick chain. `[$568] = 002CF0E4` is the `ptch`
420 hook that the ROM tick PIH at `5000BBB8` calls before `addq.l #1,$16A`, so if that hook stops
returning, `Ticks` freezes and every 68k time-wait hangs forever — which is consistent with the park
being idle, scale-invariant in guest ticks, and needing no page fault"* —
[`newworld-boot/I1151-NEW-THREADS.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-NEW-THREADS.md) T1.

**FALSIFIED by direct host-side reads of `NATMEM_OFFSET + 0x16a`,** with our own NewWorld host tick
rider disabled (`NS_NW_NO_TICK_BUMP=1`) so the guest is the cell's **only** writer — `unix60 =
mode68k = 0` for the whole run, no derived residual. On the VM-on park (guest-authored VM-on clone of
the park disk, ROM v02.27, profile `heavy-finder-v0227`), `Ticks` advances **continuously for the
entire 147 s park at ~24 ticks/s** (n=2: 24.3 /s, 23.1 /s). It is never frozen.

The **medium-matched, guest-authored VM-off control** runs a textbook **60.1 ticks/s** — and in one
of its two runs `Ticks` **hard-froze for 90 s** (`dec_expiries` also 0). The arm *without* the VM
module is the one whose clock died.

⛔ **The trap this row exists to record:** by default `tick_func` writes `$16A` itself on every
NewWorld boot (`WriteMacInt32(0x16a, … + g_time_scale)` unless the `ticks_guest_owner` latch is set).
**"I read `$16A` from the host and it was advancing" is not a measurement of the guest** until the
rider is off or `unix60`/`mode68k` are shown flat. The first arm of this lane had the rider on and
the latch flapping, and our rider supplied 300 of 441 ticks in the deep-park window.

⚠ **What survives, scoped to this medium/ROM/System only:** VM-on runs the guest clock at ~40 % of
cadence where the matched VM-off arm runs it at 100 %. But `dec_expiries` falls in lockstep
(≈85 /s → ≈30–50 /s), and the decrementer is **upstream** of the NanoKernel level-1 post, the ROM
PIH, and `[$568]` alike — so a 68k routine hanging off `[$568]` cannot be its cause. Recorded as an
unexplained VM-attributed rate observation, **not** as the park's mechanism.
[`newworld-boot/I1151-TICK-CHAIN-RATE.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-TICK-CHAIN-RATE.md).

---

Date: `2026-09-03` · Instrument: `NS_NW_NO_TICK_BUMP`

### `1151-STARTVM-DOES-NOT-COMPLETE` — FALSIFIED by observation, 9 boots (2026-09-03)

**Claim under test:** *"`StartVM` is entered exactly once and DOES NOT COMPLETE … the worker never
reaches its `rts` at `+0x78f8`, control never returns to `StartVM`, and neither epilogue arm
(`_SetHandleSize` `+0x6d9e` / `_DisposHandle` `+0x6da6`) is taken, so `d7` is never even
computed"* — [`newworld-boot/I1151-STARTVM-EPILOGUE-ADJUDICATION.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-STARTVM-EPILOGUE-ADJUDICATION.md)
§4.3, on `MISS 14/14 runs on two binaries`. Also the sharper localisation *"`move.l %d0,%a4@(248)`
at `+0x783a` never dispatches"* (§4.2), and
[`newworld-boot/I1151-PTCH420-HANDLE-SHRINK.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-PTCH420-HANDLE-SHRINK.md)
§0's *"the shrink NEVER happens"*.

**FALSIFIED BY A POSITIVE OBSERVATION, on the doubting lane's own recipe and own binary.** An
adjudication lane ran a pre-registered, ENV-alternated 2×2 (observer recipe × binary), 9 boots,
`FATAL=0`/`hash=f459f486` in every one. **The `rts` at `+0x78f8` executes in 4 of 9 runs**
(rate 0.444, Wilson 95 % CI [0.189, 0.733]), on **both** contested binaries and in **both**
observer configurations. One run — the epilogue document's **§8 recipe verbatim**, on its **own
binary** (`md5 5b470cc6…`), **solo** — drew the completing trajectory with all three
previously-conflicting instruments co-armed, and **they agree**:

* `[REACH] 0x002d18ea HIT … SP=0x07e113b2` (= `A7_latch+2`) — the `rts` ran;
* `[FRAMEW]` band `hits=77` ending `0x002d18e6 → 0x002d18e8 → 0x002d18ea` at `d_a7=+2`,
  `A7 post-latch max = A7_latch+486`, `samples_with_a7>=A7_latch = 39,126`;
* **`[PTCH420-SIZE] phys 0x7c20 → 0x6ba0`** — the handle **SHRANK**. This instrument has **no
  arming window**, and its own `ARMED` line had pre-registered *"~0x6b8a after a SUCCESSFUL
  StartVM"*.

`StartVM` completes on its **SUCCESS** arm: `D7 = 0x07e10000` captured at the `tstw %d7`
(`+0x6d92`) — and `tstw` tests the **low word**, `0x0000`, so the `bnes` is not taken — then
`_SetHandleSize` at `+0x6d9e` HIT with **`D0 = 0x00006b82`**, the exact size the committed listing
predicts. `+0x783a` and `+0x783e` **do** dispatch, which also **reconciles the orphaned
`r24 = 0x002d1832`** datum in row `1151-NEVER-RESUMED` below.

⚠ **The zeros were not a broken instrument, and this row does not say the epilogue lane erred in
method.** Its §2 hazard analysis, its §2c/§2d in-run controls and its §4.4 re-scoping of `[$0B78]`
to a **worker-ENTRY** receipt all stand; `[$0B78]` still cannot carry "`StartVM` succeeded". What
is falsified is only the step from *"MISS in my 14 runs"* to *"the guest does not do this"*.
**This is a minority trajectory, and 0-of-14 was a draw from it, not a property of the guest.**

⚠ **What is ESTABLISHED about the discriminator, and what is NOT.** The observer recipe shifts
`[FRAMEW] LATCH t=` — a **guest** event — with light `{7.76…9.46 s}` and heavy `{12.34…25.48 s}`
**perfectly separated**, one-sided Fisher **`p = 0.0079`**; this reproduces both lanes' own
reported latch times and is the measured replacement for the **withdrawn** `ADDRESS-CODEX.md`
timing argument. **NOT established at n=9:** that the recipe changes the completion *rate*
(3/5 vs 1/4, `p = 0.36`) or that a late latch *causes* non-completion (4/6 vs 0/3, `p = 0.119`).
⛔ ~~**Still open:** why the epilogue lane drew 0-of-14~~ — **ANSWERED 2026-09-03, see the
RESIDUAL-VARIABLE addendum immediately below.**

★★ **RESIDUAL-VARIABLE ADDENDUM — the 0-of-14 is EXPLAINED: HOST CONCURRENCY** (50 boots,
`agent/1151-zero-of-14`, base `276059b51`, deep doc
[`newworld-boot/I1151-ZERO-OF-14-RESIDUAL.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-ZERO-OF-14-RESIDUAL.md)).
A pre-registered lane (prereg committed **before any boot ran**) held the scoring instrument
constant — the two witnesses that need no `NS_M18_REACH` arming window, `A7` and the block
header — and varied only the suspected perturbing pair.

* ⛔ **THE OBSERVER RECIPE IS EXONERATED.** Arm H — the epilogue lane's §8 recipe **verbatim**, on
  **its own binary** (`md5 5b470cc6…`), **solo** — drew **11 completions in 14** (Wilson 95 % CI
  [0.524, 0.924]) where that lane drew 0/14: **one-sided Fisher `p = 1.7 × 10⁻⁵`.** The removal
  arm (no `NS_M18_REACH`) went 10/14; suppression `p = 0.808`. **H1 REJECTED.**
* ★ **THE RESIDUAL VARIABLE IS HOST CONCURRENCY.** Arm H with a second emulator deliberately live
  (`NLIVE_PRE = NLIVE_POST = 1` from `ps`, never from a label) drew **0 of 8** at 150 s and
  **0 of 6** at 450 s — **0 of 14 pooled**, `p = 1.7 × 10⁻⁵` against solo. All fourteen reproduce
  the epilogue lane's signature **field for field**: band `hits=4`, max `r24=0x002d1828`,
  `A7 max-latch=+0`, `phys=0x7c20`, `[REACH] 0x002d18ea` MISS.
* ⛔ **AND IT IS NOT TRUNCATION.** The 450 s concurrent runs did **1.37× MORE total guest work**
  than the solo runs that completed (`WITNESS` median 1.591e8 vs 1.164e8) and still went 0/6.
  **Total work executed is not the limiting quantity; more wall clock does not recover it.**
* ⛔ **The latch is a CORRELATE, not the mediator.** The §6a latch shift reproduces at n=28
  (13-of-14 separation), but within these data a later latch does not predict non-completion
  (`p = 0.31`), and a concurrent run latching at 11.6 s — inside solo arm H's completing range —
  did not complete.
* ✅ **The §8 perf-gate prediction is CONFIRMED.** Same binary, gate state the only difference,
  quoted from each run's `armed=` banner: **ON 4/4, OFF 0/4, `p = 0.0143`**; blind 9/9 replication
  by [`newworld-boot/I1151-PARK-VISUAL-EVIDENCE.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-PARK-VISUAL-EVIDENCE.md)
  (banner-verified in 1 of its 9 surviving rundirs; the rest inferred from ancestry).
  **The gates are now default-ON: quote the banner in every future run, or the rate is not
  comparable to anything in this row.**
* ⚠ **NOT accounted for:** the epilogue lane's six *emulator*-solo runs (`P(0 of 6 | 0.786) ≈
  1e-4`). They ran inside one busy multi-agent window and "solo by emulator count" is not "solo by
  CPU"; **their rundirs are pruned, so that measurement is gone permanently.**
* ⛔ **MECHANISM OPEN, and narrower than "timing".** Tick **jitter** is falsified
  ([`newworld-boot/I1151-TIMING-HEALTH.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-TIMING-HEALTH.md): channel empty
  at 6 emulators, inert at 59× injected lateness, 11/11 across 60/17.5/5.3 Hz VBL) and a uniform
  **0.57× rate** reduction did not suppress (3/3). What a competing process adds beyond a uniform
  slowdown is its **shape**; the named one-boot next test is a **burst** stall, not a uniform delay.
* ★ **REOPENS, on a narrow front:** host-real-time dependence. `NS_TIME_SCALE` scale-invariance
  scales the guest clock **and its deadlines together**, so it is **structurally unable** to see a
  dependence on guest work *per host second*. This is a claim about that instrument's **coverage**,
  not its correctness; the scale-invariance runs were not re-run.
* ★ **STANDING RULE this yields:** record `NLIVE_PRE`/`NLIVE_POST` from `ps` at every launch and
  read provenance from `<RUNDIR>/launch`, **never from a label**. A load-bearing NEGATIVE about a
  MINORITY-rate event, taken without host provenance, is a **draw, not a measurement**.

★ **INSTRUMENT FINDING worth more than the tally.** Six ablation boots split the heavy recipe up:
`NS_M18_REACH` alone latches at 10.5-11.1 s, `NS_M18_PTCH420_SIZE_WATCH` +
`NS_M18_VM_POSTPUBLISH_RECEIPT` alone at 7.85-7.94 s (indistinguishable from the bare light
recipe) — **only the two TOGETHER** give 12.3-25.5 s. The `[REACH] SCOPE:` guard states the
mechanism itself: *"the interp-lane site is gated on that receipt"*. So
`NS_M18_VM_POSTPUBLISH_RECEIPT` is **not a passive receipt** — it arms an extra interpreter-lane
observer block (`snap68k_check`, `reach_latch_record`, `ns_vm_postpublish_aline_context`,
`ns_vm_postpublish_continuation_tuple`, `ns_vm_organic_gestalt`, by symbol), and REACH only costs
post-publish work once it does. ⚠ **The flag that makes a REACH MISS meaningful is half of the
pair that shifts the guest's latch.** Do not resolve this by dropping the receipt — a MISS without
it is void by the latch's own guard. Resolve it by preferring the two witnesses that need neither:
**`A7`, and the Memory Manager block header.** Those are what carried this row's positive.

⛔ **Consequence for anyone re-running either recipe:** a single non-completing run reproduces
**nothing** — this is a ~4-in-9 event (8 of 15 across all arms). And any future rate must state whether `NS_IJIT_CACHE` /
`NS_MMIO_SPAN_FAST` / `NS_MMIO_SPAN_HULL` / `NS_GDM_SPAN_ONCE` were armed, because those are
**throughput** gates (3.03–3.25× guest throughput) and every measurement here was taken with all
four **OFF**. Full write-up, run table and reproduction:
[`newworld-boot/I1151-RTS-FORK-SETTLED.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-RTS-FORK-SETTLED.md).

---

Date: `2026-09-03` · Boots: `9`

Conflicts with: `1151-STARTVM-EPILOGUE`, `1151-NEVER-RESUMED`, `1151-STARTVM-ABORT-JOIN`, `1151-6B82-SHRINK`, `1151-REGION-WALK`
Resolution: {'1151-STARTVM-EPILOGUE': '1151-STARTVM-DOES-NOT-COMPLETE', '1151-NEVER-RESUMED': '1151-STARTVM-DOES-NOT-COMPLETE', '1151-STARTVM-ABORT-JOIN': '1151-STARTVM-DOES-NOT-COMPLETE', '1151-6B82-SHRINK': '1151-STARTVM-DOES-NOT-COMPLETE', '1151-REGION-WALK': '1151-STARTVM-DOES-NOT-COMPLETE'}

### `1151-STARTVM-ABORT-JOIN` — FALSIFIED by the corpus itself, zero boots (2026-09-03)

> ⛔⛔ **SCOPE CORRECTION, SAME DAY — READ THIS BEFORE THE ROW.** This row's headline reads
> *"`StartVM` SUCCEEDS on the park arm"*, and the router declares **the ledger wins over every
> narrative doc** — so a cold reader is sent here and lands on the opposite of the live frontier.
> A fresh-agent handoff audit hit exactly that on 2026-09-03.
>
> **What this row got right and still stands:** `StartVM`'s **success PATH runs**. Table A is
> installed at `+0x7814`, the success byte is set at `+0x7826`, `Gestalt('flmp')` is created, the
> `$AA81` call at `+0x7830` is dispatched **and returns** (`+0x7832` HITs). The claim it
> falsified — *"selector 0 never returns, therefore `StartVM` never reaches `+0x7814`"* — is
> **correctly** falsified. None of that is withdrawn.
>
> ⛔ **What it over-scoped:** *"`StartVM` SUCCEEDS"* is a claim about the **whole routine**, and
> every receipt in this row is **upstream of `StartVM`'s epilogue**. `1151-STARTVM-DOES-NOT-COMPLETE`
> measured the rest: the stop is **one instruction wide** — `moveq #0,%d0` at `+0x7838` is the last
> instruction ever dispatched and `move.l %d0,%a4@(248)` at `+0x783a` **never** dispatches; the
> worker `rts` `+0x78f8`, the `tstw %d7` `+0x6d92` that **chooses** the epilogue arm, both arms
> `+0x6d9e`/`+0x6da6` and the `rtd #4` `+0x6db8` are **MISS 14/14 runs on two binaries**.
> ⛔ And **receipt 4 of this row (`[$0B78]` = a heap pointer) is a worker-ENTRY receipt, not a
> success receipt** — its only longword writer is `+0x741e`, sixteen instructions into the worker.
>
> ★ **THE CORRECTLY SCOPED SENTENCE:** *`StartVM` is entered exactly once and **DOES NOT COMPLETE**.
> Its worker installs the File-Mapping API, sets the success byte, gets its `$AA81` call back, then
> stops at `+0x7838`.*
>
> ⚠ **This row's receipt on the `rts` at `0x002d18e8` is now an OPEN FORK**, not a settled fact:
> `I1151-REGION-WALK-CLEARED.md` **does not reproduce on its own binary** (0 completions in 6 solo
> runs against its 4-of-7, Fisher p=0.049). See `1151-STARTVM-DOES-NOT-COMPLETE` and
> `docs/archive/2026-11/newworld-boot/I1151-STARTVM-EPILOGUE-ADJUDICATION.md`.


**Claim under test:** [`newworld-boot/I1151-PTCH420-SERVICES-TABLE-READ.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-PTCH420-SERVICES-TABLE-READ.md)
§4 — services slot `+0x4c` calls `$FE06` selector 0 from `0x002d209c`, *"selector 0 never returns
-> `+0x4c` never returns its word OSErr -> `StartVM` never reaches `+0x7702`, `+0x7814`, `+0x7822`
or the `VMGlobals+0x101 = 1` success flag"*; **"the ptch-420 `StartVM` abort and the `VMInit` park
are the SAME EDGE."** Relayed as decisive and carried into the next lane's brief as an open item.

**The premise was already dead when the doc was written.** Its "standing [#1151](https://github.com/khawkins98/NewSheep/issues/1151) finding" is row
`1151-VMINIT-IS-LAST-68K-INSN` above — **FALSIFIED 2026-09-02**, one boot, the `rts` at `0x002d20a0`
HIT, 4.4M 68k transitions after it; the `$FE06` REOPEN row is WITHDRAWN. The doc cites the
adjudication that killed the claim as if it supported it.

**And four receipts, all measured before the doc and all on its own arm (v02.27 +
`target-921-classic-hfs.dsk` + `--clone-ata`), say `StartVM` runs its ENTIRE SUCCESS PATH:**

1. **The listing is straight-line.** `I1151-PTCH420-VM-ENGINE-DISASM.txt`: `+0x7814 jsr +0x4d02`
   (Table A install) -> `+0x7818` -> `+0x7822 jsr +0x7320` (Gestalt publish) -> `+0x7826 move.b
   #1,+0x101(a4)` (the success flag) -> `+0x782c/+0x782e` -> **`+0x7830 $AA81`** -> `+0x7836 move.w
   d0,sr`. No branch between them; the builder's only error exit is `+0x7690 bne +0x78ba`. Base
   `0x002c9ff0` puts these at `0x002d1804 / 1812 / 1816 / 1820 / 1826`.
2. **The foreground executes `0x002d1820`** (`$AA81`, `d0=-1`) **and `0x002d1824`** (`NS_M18_REACH`
   HIT x4, in-run control), and the VBL frame's pushed PC is **`0x002d1828`**, `A7=0x07e113b0`, 9/9 —
   [`I1151-FM-CLIENT-NAMED.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-FM-CLIENT-NAMED.md) §6,
   [`I1151-68K-TAIL-TERMINAL-STATE.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-68K-TAIL-TERMINAL-STATE.md) §4/§6,
   [`I1151-FRAME-INTACT-VERDICT.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-FRAME-INTACT-VERDICT.md) §3. Reaching
   `+0x7830` means `+0x7814`, `+0x7822` and `+0x7826` already ran.
3. **Engine-blind:** the `$AA81` Toolbox slot **`[0x1804] = 0x002d0a5e`** from **t=14 s to
   teardown** (TAIL-TERMINAL §6 ladder, per-second reads). `0x002d0a5e = 0x002c9ff0 + 0x6a6e` = the
   payload's own `$AA81` handler — **Table A IS installed**, and Table A is installed only from
   `+0x7814`. Two later lanes posed this exact read as *unrun*
   ([`I1151-PTCH420-FILE-MAPPING-API.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-PTCH420-FILE-MAPPING-API.md) §7 Q2).
4. The routine's `rts` at `0x002d18e8` executes 3/3 solo (row `1151-REGION-WALK` above), and `[$B78]`
   reads a **heap pointer** at the park (`I1151-VM-ON-FINDER-INVESTIGATION.md` Spike 7, older ROM
   arm) — the `+0x6d92` epilogue wrote no failure OSErr into it.

**Consequences.**

* **`StartVM` SUCCEEDS on the park arm. VM is ON.** Table A is installed (`$A002`–`$A005`, `$AA81`,
  `$03E6`, …), `Gestalt('flmp'/'vmcl'/'vmbs')` is published, `VMGlobals+0x101 = 1`. The "`StartVM`
  abort", the `+0x4c` "provider abort" story, and FILE-MAPPING-API §6's *"we have never observed any
  of the File-Mapping substrate"* are dead as descriptions of **this** park. Nothing in the
  services-table doc's §2/§3/§5 (the table itself) is affected.
* FILE-MAPPING-API §7 Q1 (`[$07B0]`) is answered **by inference for the selector the engine itself
  uses**: the `$AA81` at `0x002d1820` returned (the foreground continued at `0x002d1822/1824`), so
  `[$07B0]` is not NULL and not the `dsCoreErr` stub. A direct read for the other selectors is still
  owed and costs one `NS_M18_PAGED_READ`.
* **The wall is downstream of a SUCCESSFUL VM start**, and the ordering is sharp: the last disk
  command is the builder's `_FlushVol` at `+0x727a`; Table A's patch of the four Device Manager traps
  at `+0x7814` comes **after** it; every `_Read`/`_Write` after that point enters the payload first
  (ENGINE-REQUIREMENTS §3b). **Whether any Device Manager call is issued after `+0x7814`, and whether
  the payload's wrapper forwards it, is UNMEASURED** — that is the sharpest untested link between a
  VM-on start and "the guest stops asking the disk", and §7 item 4 of ENGINE-REQUIREMENTS already
  names the read (`$0408..$0414` at teardown, plus a live probe on the Table A `A002` handler).
* Since `+0x7822` ran, any hook the park arm actually reaches would read `flmp_attrs = 3`; the
  existing observer still cannot arm there (row `1151-FLMP-OBSERVER-READY-TO-RUN`).

⛔ **Process finding, and it is structural.** A LIVE document merged 2026-09-03 restated a claim
the ledger had FALSIFIED on 2026-09-02, cited the falsifying adjudication as support, passed all
four documentation gates, was relayed as the decisive result of its tick, and reached the next
lane's briefing as an open item. Two mechanisms, neither cultural: (1) **no gate compares a new
document's premises against the ledger's FALSIFIED rows** — the gates check budgets, links, tool
paths and positioning, not claims; (2) **the router's STATUS is per-document**, so the live,
engine-blind, main-reproducible measurements inside a FALSIFIED-headline document (TAIL-TERMINAL
§6) were invisible to the two later lanes that re-posed them as unrun. The Rule-1 reopening
protocol only helps a reader who knows a row exists.

Date: `2026-09-03` · Boots: `0`

Conflicts with: `1151-STARTVM-EPILOGUE`, `1151-STARTVM-DOES-NOT-COMPLETE`
Resolution: {'1151-STARTVM-EPILOGUE': '1151-STARTVM-ABORT-JOIN', '1151-STARTVM-DOES-NOT-COMPLETE': '1151-STARTVM-DOES-NOT-COMPLETE'}

### `1151-6B82-SHRINK` — the shrink is REAL IN THE CODE and ABSENT ON OUR ARM (2026-09-03)

**Premise (from the codex consistency audit, carried in `ADDRESS-CODEX.md` "Open / unconfirmed"):**
a successful `StartVM` shrinks its own `ptch` 420 resource handle to `0x6B82` bytes, discarding
`StartVM`, its `+0x73de` worker and VM-init `+0x7b1a`; *"several documents read `+0x78xx` addresses
at teardown … if the shrink precedes them they run in freed storage. **Nobody has measured when.**"*

**The producer is NAMED, statically:** `_SetHandleSize` (`$A024`) at payload **`+0x6d9e`**, in
`StartVM`'s own epilogue, taken when `d7 == 0` on return from the worker; the `d7 != 0` arm at
`+0x6da6` is `_DisposHandle` instead. The size is not a loaded literal — `+0x783e..+0x784a` is
`lea %pc@(0x6b82),a0 / suba.l *h,a0 / move.l a0,(out)`, a PC-relative difference that equals
`0x6b82` at any base. VM-init `+0x7b1a` has exactly one caller, `+0x7476`, **inside** the worker,
so it is not late.

**MEASURED — NO SHRINK, and no dispose either.** The payload block holds physical **`0x7c20`** from
ptch-420 load to `atexit`, sampled every 50 ms for 140 s, in **2/2** VM-ON park boots
(`slot1/…124921.70831`, `slot1/…125228.76141`; `EXC-NK] FATAL` = 0 in both; zero `CHANGED` samples
after arming). Instrument `NS_M18_PTCH420_SIZE_WATCH` (default-off, host-side observer, writes no
guest memory). **In-run positive controls:** `[0x1804]` moved `0x5000e12e → 0x002d0a5e` by t=10 s
(= `+0x6a6e`, ptch 420's own `$AA81` dispatcher — the instrument sees change), and `phys=0x7c20` =
31,776 matches the independent `NS_M18_PTCH420_DUMP` size. A shrink would have printed a `CHANGED`
line at `phys≈0x6b8a`; a dispose would have changed or freed the block. Neither appeared.

**CONSEQUENCE — the feared invalidation DOES NOT APPLY on this arm.** `+0x78xx` / `+0x7b1a` /
`+0x73de` / `+0x7980` were inside the live handle at every teardown read this corpus has taken here.
**No teardown reading is voided.** The receipt named UNTAKEN in
`I1151-STARTVM-SUCCESS-RECEIPT.md` §10 is now TAKEN and reads `0x7c20`.

**NEW TENSION, not adjudicated here:** at face value `0x7c20` says StartVM's epilogue never ran,
which conflicts with `1151-REGION-WALK` / `I1151-REGION-WALK-CLEARED.md` measuring the worker's
`unlk`/`rts` as executing by t≈30 s. Cheapest settling test: `NS_M18_REACH` on
`payload_base+0x6d9e` **and** `+0x6da6` with the size watch armed in the same run.

**SCOPE — ROM v02.27 (`heavy-finder-v0227`) × VM-ON × park disk `target-921-classic-hfs.dsk`
(`--clone-ata`, wrapper-verified writable) × Mac OS 9.2.1 × `ss-slot-boot.sh --profile`, 150 s,
concurrent with a foreign `make e2e`.** Nothing measured about a healthy boot, VM-OFF, another
medium, or another ROM. Primary: `docs/archive/2026-11/newworld-boot/I1151-PTCH420-HANDLE-SHRINK.md`.

Date: `2026-09-03` · Evidence: `docs/archive/2026-11/newworld-boot/I1151-PTCH420-HANDLE-SHRINK.md`

Conflicts with: `1151-REGION-WALK`, `1151-STARTVM-DOES-NOT-COMPLETE`
Resolution: {'1151-REGION-WALK': '1151-STARTVM-DOES-NOT-COMPLETE', '1151-STARTVM-DOES-NOT-COMPLETE': '1151-STARTVM-DOES-NOT-COMPLETE'}

### `1151-PRIMETIME-MISS` — the native `_PrimeTime` "never arms the timer" is FALSIFIED (2026-09-03)

**Premise (two documents, both LIVE until now):** `I1151-PAST-FE01-NATIVE-TIMEMGR.md` §0 — *"Across
the ~900 intervening calls the timer was **never armed** … native `_PrimeTime` returns −1"*; and its
successor `I1151-TIMER-WAITER-NAMED.md` §0 — *"the defect is that `_PrimeTime` runs **outside** the
`[install, remove]` window."* Both closed as follows, on the matched arm, in three boots.

**FALSIFIED (1) — `_PrimeTime` runs INSIDE the window.** With `_InsTime` (`0x0006cddc`), `_RmvTime`
(`0x0006ceb0`) and `_PrimeTime` (`0x0006cfec`) all probed `NS_PROBE_PC` **`@always`**
(`NS_PROBE_GATE_SKIP=0 NS_PROBE_GATE_CAP=100000`) onto **one ordered stderr stream**, the target-only
trigram counts are `RMV→INS→PRM` **854**, `PRM→RMV→INS` **853**, `INS→PRM→RMV` **851** — one cycle,
one order, ~860 times. `NS_JIT_WATCH_ADDR=000dd75c` head transitions interleave into the same stream
between the `INS` and `PRM` lines, chaining-immunely.

**FALSIFIED (2) — the lookup does not miss; the node is PRESENT and at the HEAD.** The registry
chain was reconstructed at **every** `_PrimeTime` entry from the head word plus all four node cells:
node bearing task `0x001a7526` on the chain **869/869**, at the head **868/869**. And `r2` reads
`0x000dd6d8` on **1507/1507** entries, so the "second `r2` / second registry" sub-hypothesis
(`I1151-TIMER-WAITER-NAMED.md` §7.1(b)) is closed too.

**FALSIFIED (3) — the timer IS armed, every cycle.** Reading the TMTask at the entry of the routine
that runs *next* (`_RmvTime`) gives the state `_PrimeTime` just left: **`qType = 0xc000`** (the
`0x8000` active bit SET) **874/874**, **`tmWakeUp ≠ 0`** 874/874, **`tmCount = 0x7530`** — the very
`r5 = 0x00007530` the predecessor measured at `_PrimeTime`'s entry. In-run positive control: the
same cell reads `0x0000` at `_InsTime` entry, `0x4000` at `_PrimeTime` entry, `0xc000` at `_RmvTime`
entry — three values, one run.

**FALSIFIED (4) — the `+0x20000` "second code copy" (`I1151-TIMER-WAITER-NAMED.md` §7.1).**
`0x0008cd80` and `0x0008cfe0` share **0/96 and 0/96** words with `0x0006cd80` / `0x0006cfe0`; they
are `{code, toc}` glue records pointing into ROM (`[0x0008cd88] = 0x500eb9d8`,
`[0x0008cddc] = 0x500ed8c8`). Glue, not a copy. One live read.

**WHY THE PREDECESSOR WAS WRONG — a PHASE error, not a blind instrument.** Its reading (`qType`
`0x4000`, `tmCount` `0` at `_PrimeTime` visits 100 and 1000, ~900 calls apart) is **real and
replicates here 869/869** — because `NS_PROBE_PC` fires at block **entry**, and `_InsTime`, which
runs immediately before every `_PrimeTime` in this cycle, **clears** `qType`'s `0x8000` bit. A field
sampled at a fixed point in a repeating cycle measures the **cycle's phase**, not the routine's
outcome. **Generalised rule:** before reading "field X never changed ⇒ routine Y failed", show that
nothing between the samples *rewrites* X. This is a sibling of the standing "a zero proves nothing"
rule for the case where the misleading observation is a **stable non-zero**.

**CONSEQUENCE — the Time Manager lane is CLOSED, and the frontier moves out one layer.** The ATA/AIM
driver installs, arms and then **cancels** its I/O-timeout watchdog ~860 times, at a timeout that
escalates `20 s → 1 s → 960 ms → 10 s → 30 s` and then settles at 30 s for the last **828** cycles.
The watchdog callback `0x000b5a6c` correctly never fires and `gKLP+0x84` correctly stays `0x00`:
the timer is removed long before its deadline. That is a healthy watchdog around a completing I/O,
not starvation. ~~The open question is what the driver is issuing ~830 times without the boot
advancing.~~ ⛔ **RETIRED 2026-09-04 ([#1166](https://github.com/khawkins98/NewSheep/issues/1166)): that question carried a FALSE PREMISE and is CLOSED.**
Nothing is issued repeatedly — one synchronous producer, no deferred queue, every command completes,
and the disk goes quiet because the producer **stopped asking**. "~830" conflated FIVE counts: **829**
completed READ commands, **856** TOTAL commands in this branch's park run, **828** observations at the
final 30 s watchdog interval, **~860** watchdog arm/cancel cycles (this row's own figure), and
**[#859](https://github.com/khawkins98/NewSheep/issues/859)/[#860](https://github.com/khawkins98/NewSheep/issues/860)**, ordinals from another tree declared non-portable. The terminal guest request is
**command 856** (ATA WRITE SECTORS, 18 sectors, LBA `0x630`), not 829 — anchor any follow-up there.
The surviving pointer is still the ATA thread (`I1151-ATA-PRODUCER-NAMED.md`, `I1151-68K-CALLER.md`),
not the Time Manager, but as a *trajectory* question:
[`newworld-boot/I1166-EXTERNAL-REVIEW/codex-ata-frontier-review.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1166-EXTERNAL-REVIEW/codex-ata-frontier-review.md).

**SCOPE — ROM v02.27 (`heavy-finder-v0227`) × VM-ON (`[0x0b78] = 0x001aa080`, 3/3) × park disk
`target-921-classic-hfs.dsk` (`--clone-ata`, wrapper-verified writable) × Mac OS 9.2.1 ×
`sheep boot --profile`, 90–150 s, `EXC-NK] FATAL` = 0 in 3/3, all runs declared non-solo, no timing
claim made.** Nothing measured about a healthy boot, VM-OFF, another medium, or another ROM. No
intervention run. Primary: `docs/archive/2026-11/newworld-boot/I1151-PRIMETIME-WINDOW-CLOSED.md`.

Date: `2026-09-03` · Boots: `3` · Gate state: `NS_PROBE_PC=@always NS_PROBE_GATE_SKIP=0 NS_PROBE_GATE_CAP=100000` · Evidence: `docs/archive/2026-11/newworld-boot/I1151-PRIMETIME-WINDOW-CLOSED.md`

### `1151-STARTVM-EPILOGUE` — `StartVM` does NOT complete; "StartVM succeeds" was OVER-SCOPED (2026-09-03)

**Claim under test (coordinator, repeated to the project owner and in a PR description):**
"**`StartVM` SUCCEEDS**." **Settling test named by `1151-6B82-SHRINK`:** `NS_M18_REACH` on
`payload_base+0x6d9e` and `+0x6da6` with `NS_M18_PTCH420_SIZE_WATCH` armed in the same run.

**RUN, and the claim is OVER-SCOPED.** **The epilogue never executes.** `_SetHandleSize`
`+0x6d9e` and `_DisposHandle` `+0x6da6` are both **MISS**, and so are the `tstw %d7` `+0x6d92`
that selects between them, the `movew %d0,%d7` `+0x6d8c` that control lands on when the worker
returns, and the `rtd #4` `+0x6db8` by which `StartVM` returns to its caller — **14/14 runs**,
12 on `agent/1151-startvm-epilogue` (`md5 5b470cc643ba07e3dcc9a9e65c566935`) and **2 on
`agent/1151-region-walk`'s own binary** (`md5 2363e98a81f81c55a1d2101b138ac0b3`). **So `d7` is
never computed: the arm is not "failure", it is never chosen.** The worker `+0x73de` never
returns either — `rts` `+0x78f8` MISS 14/14, with `NS_M18_FRAME_WATCH` `A7 post-latch max =
A7_latch+0` (frame never popped) in 9/9 runs carrying it and `phys=0x7c20` at `atexit` in 8/8
carrying the size watch.

**THE STOP IS ONE INSTRUCTION WIDE.** Last instruction ever dispatched: **`moveq #0,%d0` at
`+0x7838`** (43 in-arena hits). Its successor **`move.l %d0,%a4@(248)` at `+0x783a` never
dispatches** (MISS 5/5 armed), nor does `+0x783e` (MISS 14/14). Everything upstream HITs:
`+0x7814` (7), `+0x7826` the success byte (3), `+0x782c` (5), `+0x7830` `$AA81` (15), **`+0x7832`
— the `$AA81` trap RETURNS** (4), `+0x7836` `movew %d0,%sr` (56).

⛔ **`[$0B78]` IS A WORKER-ENTRY RECEIPT, NOT A COMPLETION RECEIPT.** The only longword writer of
that cell is **`move.l %a4,0xb78` at `+0x741e`** — sixteen instructions into the worker, right
after the `VMGlobals` allocation and ~1,050 bytes of code before the `$AA81` call. Closed **live**,
not inferred: REACH captured **`A4 = 0x001aa080`** at `+0x7838`, the same value
`I1151-STARTVM-SUCCESS-RECEIPT.md` §0(1) read from `[$0B78]` at atexit and cited as proof of
success. The only other writer, `movew %d7,0xb78` at `+0x6dac`, is in the epilogue (high word
only) and never runs, so the *absence* of a failure code is not evidence either.
**Correct claim: "the worker reached the success flag and installed the File-Mapping API, then
stopped at `+0x7838`" — NOT "StartVM succeeds."**

**Why these zeros are believable** (four hazards closed before anything was read): the base was
authenticated **in-run** (`[0x1804]-0x6a6e = 0x002c9ff0`, 14/14) rather than assumed;
**`NS_M18_VM_POSTPUBLISH_RECEIPT=1` was armed** and neither `[REACH] VOID` nor `[REACH] SCOPE`
appears in any log, which is the guard row `1151-NEVER-RESUMED` demands; the **positive control
sits three instructions upstream in the same window** (43 in-arena dispatches at `+0x7838` — a
dark lane cannot produce those); and the `r24 = leader+2` convention was **settled in-run for
4-byte instructions** by the `+0x7832` HIT, with the band ring independently showing the
`leader+4` value for the same instruction.

⚠ **DIRECT CONFLICT with `1151-NEVER-RESUMED`'s current survivor and
`I1151-REGION-WALK-CLEARED.md` §0(3)** ("the `unlk`/`rts` DO execute, 3/3 solo at `TOP=1024`").
**It does not reproduce on its own binary:** 2/2 solo runs of its §6 recipe verbatim give band
`hits=4`, last record `r24=0x002d1828`, `A7 max = A7_latch+0`, `DEPTH-SPLIT n=0`, `REACH
0x002d18ea` MISS. **0 completions in 6 genuinely solo runs across two binaries** against that
document's own **4 of 7** (one-sided Fisher `p = 35/715 = 0.049`). **NOT CLOSED — a two-limb
fork:** either the `rts` does run on a minority trajectory and control after it does *not* reach
`+0x6d92` (no lane has ever seen the handle shrink or the block freed, so the frame it returns
through would not be `StartVM`'s), or those band records lack a same-run second witness. The
settling experiment is **built and armed** in this lane's §8 recipe (REACH + size watch + band at
`TOP=1024` co-armed); it needs a run that draws the completing trajectory (`band hits >= 24`,
`A7 max > A7_latch`). ⚠ `ADDRESS-CODEX.md` "Open / unconfirmed" §1 currently adjudicates this the
other way, on a timing argument rather than a reproduction; reported, not edited.

⚠ **NOT established here:** where control goes instead. The 68k format-0 frame at
`[0x07e113aa, 0x07e113b0)` (`SR=0x2004`, `PC=0x002d1828`) is re-observed and the band's last four
records run `+0x7836 -> +0x7838 -> +0x7836`, but the vector, the handler and the reason the
routine is never re-entered are **unmeasured**. ⚠ The band ring under-counts the same PC ~43x
against REACH in the same run — band counts are LOWER BOUNDS, presences and absences are what is
load-bearing.

**SCOPE — ROM v02.27 (`heavy-finder-v0227`) x VM-ON x `target-921-classic-hfs.dsk` (private
`--clone-ata` COW clone) x Mac OS 9.2.1 x `sheep boot`, 150 s, 14 runs, `EXC-NK] FATAL` = 0 and
`BOOT-VERDICT: FAIL` in every one, `hash=f459f486`; 6 solo, 8 two-way concurrent (hosts read from
each slot's `launch` provenance, never from recency — three runs are labelled `-solo` and were
NOT).** Nothing measured about a healthy boot, VM-OFF, another medium or another ROM.
Primary: `docs/archive/2026-11/newworld-boot/I1151-STARTVM-EPILOGUE-ADJUDICATION.md`.

Date: `2026-09-03` · Boots: `14` · Gate state: `NS_M18_VM_POSTPUBLISH_RECEIPT=1` · Evidence: `docs/archive/2026-11/newworld-boot/I1151-STARTVM-EPILOGUE-ADJUDICATION.md`

Conflicts with: `1151-NEVER-RESUMED`, `1151-STARTVM-DOES-NOT-COMPLETE`, `1151-STARTVM-ABORT-JOIN`, `1151-REGION-WALK`
Resolution: {'1151-NEVER-RESUMED': '1151-STARTVM-DOES-NOT-COMPLETE', '1151-STARTVM-DOES-NOT-COMPLETE': '1151-STARTVM-DOES-NOT-COMPLETE', '1151-STARTVM-ABORT-JOIN': '1151-STARTVM-ABORT-JOIN', '1151-REGION-WALK': '1151-STARTVM-DOES-NOT-COMPLETE'}

### `1166-COMPLETING-ARM-RUNS-NO-DIFFERENT-CODE` — FALSIFIED by its own instrument's blind spot, 8 boots (2026-09-04)

**Claim under test:** *"the completing and non-completing arms of `StartVM` execute the same 68k
code; there is no control-flow difference between them, only a difference in how fast the guest
runs."* This was **never asserted in the corpus** — it is the answer the trajectory instrument
**returned** the first time it was asked, cleanly and with every control green:
`ss-systraj-setdiff.py` on 2 completing vs 2 non-completing runs reported **`A-only stable PCs: 0`,
Jaccard 0.997**. Recorded here because a lane that read that number and stopped would have banked
a false negative of exactly the class [#1166](https://github.com/khawkins98/NewSheep/issues/1166) exists to warn about.

**FALSIFIED — the recorder was blind to the routine under study, in both arms.** `NS_M18_SYSTRAJ`
(`ns_systraj_record`) had **only two legacy-JIT call sites**. In all four of those runs it logged
~23,350 distinct 68k PCs and **not one inside `0x002d1800-0x002d18f0`** — the ptch-420 `StartVM`
worker band — including in the two runs whose `[FRAMEW]` band ring recorded that same band up to
`0x002d18ea` **in the same process** and whose `A7` high-water and `[PTCH420-SIZE]` block-header
witnesses both scored `StartVM` **COMPLETE**. `fw_record`, which does see the band, differs from
the recorder in exactly one thing — an **interp-lane** call site (derived, not asserted:
`tools/lane-visibility-audit.py --show`). Adding the matching site raised in-range 68k dispatch
edges **7.6 M → 20.3 M**, band coverage **0 PCs → 89**, and `A-only stable PCs` **0 → 2,060**.

**AND THE REAL ANSWER IS A BRANCH.** With the site added, 4 boots (2 per arm, same binary
`md5 43636d2131cd05a4db2859c3fec19cce`, gate state the only difference, `FATAL=0` and
`hash=f459f486` and `base_ok` and no `CAP-REACHED` in all 4, both witnesses agreeing 4/4,
`NS_M18_REACH` never armed): the arms are identical for the first ~24,175 distinct 68k PCs
(`0x002d182a` at first-visit ordinal 24191/24199 vs 24175/24196 — 0.1 % alignment), then part at
the payload branch **`beq.s 0x4fb4` at `+0x4fa2`**, predicate **`cmpi.l #1,%d0` on the selector at
`4(sp)`**. Selector 0 → `+0x3aea` (tests bit 14 of low-mem `0x160`) runs in **both** arms;
selector 1 → `+0x3b4a` (decrements `VMGlobals+74`, drains the `a3@(220)` deferred queue, and
**clears** that same bit 14) runs in the **completing arm only**, and its `unlk` at `+0x3bdc` is
immediately followed by `move.l %d0,%a4@(248)` at **`+0x783a`** — the instruction row
`1151-STARTVM-DOES-NOT-COMPLETE` records as never dispatching. Arm-B-only stable set: **1 PC**, in
a noise region. So the non-completing arm does not branch elsewhere and does not error out — it
**opens the VM defer and never closes it**, and thereafter first-visits nothing new for ~140 s of
a 150 s boot while still retiring ~10.6 M in-range dispatch edges.

**Scope, and what is NOT closed.** ROM v02.27 × VM-ON × `target-921-classic-hfs.dsk` COW clone ×
9.2.1 × `sheep boot`, 150 s; DR-dispatch-seam instrument only (no PPC, no recompiler steady state,
first-visit not a trace). ⚠ The host was **1-2 way concurrent** in every run (`ps`, before and
after) so the 4/4-vs-0/4 separation is a **bounded observation, not a rate**, and this row does not
bear on [#1166](https://github.com/khawkins98/NewSheep/issues/1166)'s concurrency finding. ⛔ **The caller of `+0x4f96` — who supplies the selector, and
on what — is NOT identified.** Full record:
[`newworld-boot/I1166-TRAJECTORY-DIFF.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1166-TRAJECTORY-DIFF.md). Issue [#1166](https://github.com/khawkins98/NewSheep/issues/1166),
part of [#1151](https://github.com/khawkins98/NewSheep/issues/1151).

**Standing consequence:** before reading a trajectory instrument's *answer*, ask it a question
whose answer another instrument already gave **in the same run**. Here: "does the band appear?"
The blind reading passed every control the harness has; the cross-instrument check inside one run
is what caught it.

---

Date: `2026-09-04` · Boots: `8` · Binary MD5: `43636d2131cd05a4db2859c3fec19cce` · Evidence: `docs/archive/2026-11/newworld-boot/I1166-TRAJECTORY-DIFF.md`

### `1166-BLOCK-EXTENSION-BUYS-LANE-THROUGHPUT` — FAILS ITS OWN PRE-REGISTERED TEST, 12 boots (2026-09-04)

**Claim under test:** *"the post-publish canonical lane is slow because blocks are only ~1.40
instructions long, so joining the two FAST arms of `emit_canonical_scalar_terminator()` will
convert into throughput."* Proposed as **R1** in
[`newworld-boot/I1166-LANE-DEMOTION-COST.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1166-LANE-DEMOTION-COST.md) §5,
sized at **1.87x** by a STATIC, n=1, uniform-entry zero-boot tool whose own absolute (2.146
insns/block) does not reconcile with the measured 1.40.

**Pre-registered before any boot** (`docs/archive/2026-11/newworld-boot/I1166-SCALAR-JOIN.md` §2, commit `52631c0a2`):
all four of `insns_per_disp` >= 2.2, cache `hit_rate` >= 90%, >= 1.3x on ns per retired guest
instruction, and `NS_IJIT_CACHE_VERIFY=1` with 0 mismatches over >= 1e7 **and non-zero
misses/stale as its positive control**.

**MEASURED**, 12 boots, 6 per arm, counterbalanced, one binary, 150 s, 0 `EXC-NK] FATAL`, 0
`[GUEST-IJIT] FATAL`, 0 excluded — ROM v02.27 x VM-ON x `target-921-classic-hfs.dsk` x 9.2.1:

* **C1 PASS, decisively.** `insns_per_disp` **1.41 -> 3.15** (ranges disjoint: 1.40–1.41 vs
  3.12–3.18). **2.23x, BEATING the 1.87x static prediction.** The mechanism is not in doubt.
* **C2 PASS at the margin, and it CONFIRMS the named risk.** `hit_rate` **95.09% -> 90.69%**
  (min 90.58%), `stale` **3.7x** (12,042 -> 45,087). `kCacheMaxRecords = 8` refuses the longer
  record sets, so the join buys block length and pays part of it back in retention. 0.58 points
  of headroom left.
* **C3 FAIL.** ns per retired guest instruction **407.4 -> 313.9 = 1.298x**, against a 1.30x
  threshold. ⛔ **The estimator was NOT pre-registered — my defect — and it decides the verdict:**
  median 1.298x (FAIL), mean 1.337x (pass), 1-trimmed 1.436x (pass), **min-vs-min 1.183x (FAIL)**.
  The reading that most nearly removes host contamination is the *worst* of the four. Recorded as
  FAIL on the median; calling it a pass would mean choosing the estimator after seeing the data.
* **C4 PASS.** 67,880,692 verified, **0 mismatches**, positive control live (misses 7,685,955,
  stale 188,009).

**★ THE RESULT THAT MATTERS MORE THAN C3: the win does not convert.** Instructions retired in the
same fixed 150 s window went **149,964,600 -> 145,599,728 = 0.971x**. The lane got materially
cheaper per instruction and **the machine did not do more work.** C3 is LANE COST on
`CLOCK_THREAD_CPUTIME_ID`, never a machine speedup — the same distinction
`I1151-PER-INSTRUCTION-RECOMPILE.md` records for the cache (4.11x lane / 2.68x end-to-end).

**⛔ A MEASURED DEFECT, AND IT WAS OURS.** The first batch aborted in 5 s on the armed arm with
`[GUEST-IJIT] FATAL scalar realm pc=00f23f14 ea=e6cecdb3` while the matched control run was
clean. Root cause: **`ra_flush_all()` writes dirty registers back but does NOT invalidate the
mappings** — harmless while every terminator arm exited immediately, fatal across a join, because
the GPR pool is x21..x28 and the terminator uses x21/x22 as hand-coded scratch while the FP pool
v16..v23 is entirely CALLER-saved and destroyed by the `blr`. Fixed (`4b9729f19`) with
`ra_reset()` + `ra_fp_reset()`; the first batch was discarded, not merged. The doc keeps the
original "the allocator starts clean" sentence, struck, because it is the exact shape of the
assumption a "codegen shape only" change invites.

**THE CEILING THIS IMPLIES.** Block extension over-delivered on its own terms and still bought
nothing end-to-end, and the retention bound makes the *next* increment of block length worth less
than this one — a diminishing lever, not a linear one. The park is **not throughput-limited by
this lane**, which is consistent with `I1166-LANE-DEMOTION-COST.md` §7: `ptch` 420's payload is
**68k**, run by the arena emulator on the **uncached interpreter** (`do_interpret`), a lane this
join does not touch at all. **The remaining arena cost is not where block extension can reach
it.** Not recommended for a default flip on this evidence.

**WHAT SURVIVES.** The gate ships default-OFF and is now **offline-testable**, which it was not
before: `make test-jit`'s instruction-MMU lane does reach the scalar terminator, and its two
compile-receipt-COUNT assertions are now gate-conditional (the architectural-value and
`[GUEST-IJIT] FATAL` checks run first and are NOT conditional). Both gate arms: `test-jit`
420/420 score=100, data-MMU 10/10, instruction-MMU 45/45, `make e2e` booted to Finder with a
clean shutdown. ⚠ The armed `make e2e` is weak evidence — it boots 8.6 on the OldWorld ROM, which
never publishes a VM shadow, so the terminator is almost certainly never reached.

**Hazard H7 (cross-page speculative tail), the third named risk: exposure stated, and covered.**
A canonical block structurally cannot execute a word outside its entry page — the probe returns
`Rejected` off-page and `StopAtCandidate` at the boundary, and the single boundary candidate is
**recorded, not executed**, then re-walked by `record_current()` on every cache hit. The
speculative tail is one word deep, always was, and R1 does not deepen it; R1 changes the COUNT of
boundary records, not their depth or authority (which also feeds the C2 retention loss, since the
boundary record consumes one of the 8 slots). **H7 itself remains UNTESTED** for the dispatcher's
own second demotion reason; R1 neither tests nor needs it.

Full write-up + all 12 runs' receipts:
[`newworld-boot/I1166-SCALAR-JOIN.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1166-SCALAR-JOIN.md). Issue [#1166](https://github.com/khawkins98/NewSheep/issues/1166), branch
`agent/1166-r1-scalar-terminator`.

Date: `2026-09-04` · Boots: `12` · Instrument: `NS_IJIT_CACHE_VERIFY`

### `1166-DWELL-IS-EITHER-SAME-WORK-SLOWER-OR-MORE-WORK` — BOTH HORNS FALSIFIED AS POSED, 12 ladder boots (2026-09-04)

**Claim under test:** *"the [#1166](https://github.com/khawkins98/NewSheep/issues/1166) unmask dwell is either the SAME guest work run slower (a
performance problem) or FAR MORE guest work (a fidelity defect), and measuring in-dwell 68k fetches
on our arm will pick one."* The fork was posed that way because the corpus scored the dwell in host
seconds only, while the QEMU oracle scored it in 68k fetches and interrupt services.

**MEASURED, pre-registered (`docs/archive/2026-09/newworld-boot/I1166-IN-DWELL-WORK-DATA/PREREG.md`, written before the ladder was
read), 12 boots on one binary with gate state the only difference, 11 scoring a closed window.**

**Neither horn survives as posed, and the third reading fits all four rungs:**

1. **At gates ON we do the HEALTHY AMOUNT OF WORK.** 18,839 in-dwell 68k fetches against the
   oracle's **16,265-20,863**, and 113 interrupt services against **71-94** — in the band on both
   units that cross emulators, while the dwell is 9.4x. So the "more work = fidelity defect" horn
   is **FALSE where the machine works**.
2. **But work is NOT flat across the ladder.** Fetches grow **23.8x** and services **21.4x** over a
   **170x** dwell span, monotone across four rungs (`1,1,1,1` -> `1,0,0,0` -> `0,0,1,0` ->
   `0,0,0,0`). So "same work, slower" is **FALSE as a description of the ladder**, and the
   pre-registered rule returns H2.
3. **★ The extra work is not DIFFERENT work.** **Fetches per service is 132-188 across the whole
   170x ladder (a 1.4x spread) and is BELOW the oracle's 222-229 at every rung.** The per-event cost
   is constant and cheaper than the healthy machine's; what grows is the NUMBER of events.

**What is closed POSITIVE.** The dwell is *the same work per interrupt service, drained ~6x slower
than a healthy machine at our best and ~45x slower at our worst, over a window that therefore
accumulates that many more services*. Services absorbed per second of dwell falls
**892-1,107 -> 331-459 -> 207-247 -> 114-120** down the ladder (oracle ~5,200/s), with the floor at
~2x a 60 Hz tick. That is `I1166-ADVISOR-UNMASK-DWELL.md`'s **drain-vs-refill margin with both
terms measured on our machine** for the first time, in the guest's own units. It is a **performance
problem whose consequence is more work**, not a fidelity defect that causes it.

**Refines, does not contradict, `1166-COMPLETION-TRACKS-MEASURED-THROUGHPUT`'s companion finding.**
`I1166-RATE-DOSE-RESPONSE.md` §5.3's `band_hits` = 77-or-80 across a 2,080x dwell range counts hits
in the **0xf0-byte worker band**; this counts **all** 68k dispatches in the window, of which
**48-72 % are outside the 31,776-byte payload entirely**. The worker's trajectory is invariant; the
interrupt work it waits through is not. §5.3's "that is a rate" needs the qualifier *for the
worker*.

**⛔ INSTRUMENT DEFECTS FOUND IN THIS LANE'S OWN TOOL, both recorded rather than quietly fixed.**
(a) An unclosed window printed **`ticks_delta = -659`** — `ticks_close` was never read, so the delta
was `0 - ticks_open`: a number with no referent in exactly the place a reader looks for the service
count. A censored window now prints NON-MEASUREMENT and no delta. (b) The first smoke boot produced
**no receipt at all**, because `main_unix.cpp`'s `[DUMP-DONE]` atexit hook calls **`_exit(0)`** and
so skips every handler registered EARLIER — including one registered at static-init time, the
earliest point there is. The run looked healthy in every other respect and simply said nothing;
**that silence would have read as "the guest never reached the unmask."**

**⚠ NOT settled:** which interrupt we service (`Ticks` is an EVENT COUNT; the oracle's "every
service is stub 22" is a **QEMU-model fact** and is not carried across); why our per-service cost is
*below* the oracle's; and whether the one all-off run that never reached the exit band
(`exitctl_total = 0`, correctly excluded as CENSORED, not counted as a slow one) is the same margin
taken further. Full write-up:
[`newworld-boot/I1166-IN-DWELL-WORK.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1166-IN-DWELL-WORK.md). Issue [#1166](https://github.com/khawkins98/NewSheep/issues/1166),
branch `agent/1166-in-dwell-work`.

Date: `2026-09-04`

### `1166-SELECTOR-1-WITHHELD-BY-AN-UNFINISHED-DRAIN` — REFUTED, 6 boots (2026-09-04)

**Claim under test:** *"the non-completing arm never supplies selector 1 to `+0x4f96` because a
DRAIN never finished — a self-referential predicate ('close the defer only if the deferred queue
looks drained') is what withholds it, which would make [#1166](https://github.com/khawkins98/NewSheep/issues/1166)'s drain-vs-refill margin
(`I1166-ADVISOR-UNMASK-DWELL.md`) and the trajectory branch (`I1166-TRAJECTORY-DIFF.md`) one
fact."*

**REFUTED, two independent ways.** (1) **Statically, there is no such predicate.** `+0x4f96` reads
`4(sp)` and compares it with `0` and `1`; it branches on nothing else — not `[$0160]`, not
`VMGlobals+72/74`, not the `+220` queue. (2) **There is nothing to drain.** With
`NS_M18_PAGED_READ` @atexit, `VMGlobals+0xdc` (the deferred-proc list head) reads **`0x00000000`
on BOTH arms**, in all 5 of the 6 runs whose spec reached that cell (3 completing, 2 not). The
refill-beats-drain loop is real — it is `+0x3b78 … +0x3bb0`, which unmasks around each
`jsr %pc@(0x4fc2)` and rescans — but the non-completing arm **never reaches it**.

**WHAT IS CLOSED POSITIVE INSTEAD.** ⛔ The predecessor's open item ("the caller of `+0x4f96` is
NOT identified") is **CLOSED**: the payload contains **exactly one** reference to `+0x4f96`, a
`lea` at `+0x746a` that installs it into **services slot `+0x48`** of `[$0CF0]` **only if that
slot was NULL** — corroborated by the live census's "ptch420 calls: **0** (written only)". So
`+0x4f96` is a **callback the VM engine publishes for its host**, and the selector comes from
outside the payload. The route is **an interrupt, not a call-out**: `0x002ce72e` is payload
`+0x473e`, entry 26 of `ptch` 420's **own** 64-stub VBR forwarding table (`+0x46a2 … +0x4822`,
built at `+0x458c`, installed by **`+0x459a: movec %a0,%vbr`**), forwarding through longword
`0x68` = **the level-2 interrupt autovector**, measured **`[0x68] = 0x5000ec58`** (ROM) in **6/6**
runs. **The state at the park is one unmatched acquire:** arm B reads `[$0160]` bit 14 **SET**
(`0x40000000`) with `VMGlobals+72 = +74 = 1`; arm A reads the bit **CLEAR** with both counters
**0** — every cell identical across all three runs of its arm. So the two [#1166](https://github.com/khawkins98/NewSheep/issues/1166) lanes name the
**same edge** (the level-2 interrupt's acquire/release bracket around the `StartVM` worker at
`+0x7838`) but **not the same mechanism**: what fails is that the interrupt service between the
two calls never reaches its exit.

**Corrections made by this row.** (a) `I1166-TRAJECTORY-DIFF.md` §4d calls selector 0 the half
that *"tests"* bit 14 of `$0160`; it also **SETS** it (`+0x3b0c: ori.w #16384,0x160`) and
**increments both** `+72` and `+74` — it is the acquire, not a probe. (b) `ADDRESS-CODEX.md`'s
`0x000dd8ee / 0x002ce71c` row attributes the `0x002ce7xx` vector trampolines to *"the **DR**"*;
they are **`ptch` 420's own** (payload `+0x46xx..+0x47xx` at base `0x002c9ff0`, built and
`movec`-installed by the payload). The row's vector identifications are correct and re-confirmed.

**Scope.** 6 boots, one binary (`md5 c09683f13ae6a0f56341996c31ca76b6`, **no code change** from
base `d402f3523`), ROM **v02.27** × VM-ON × private `--clone-ata` COW clone of
`target-921-classic-hfs.dsk` × 9.2.1 × `sheep boot`, 150 s. `EXC-NK] FATAL` = 0 and
`base_now=0x002c9ff0 base_ok` in every run; completion scored only by the `[PTCH420-SIZE]`
`0x7c20 → 0x6ba0` shrink, agreeing with the gate arm **6/6**; `NS_M18_REACH` never armed;
in-run positive control = the reader's `@twi-trap` dump reading `0` on the very cells its
`@atexit` dump reads non-zero. ⚠ **Host non-solo** (`NLIVE = 2`, 200-204 % foreign CPU, `ps`
before and after all 6) — **no rate claim**. ⚠ The reads are `@atexit`, not at the decision; that
is sound for a nesting counter and a latch, and nothing is claimed from the phase-varying
`+0xcf`. ⛔ Still open: what the level-2 handler at `0x5000ec58` does between its two calls, and
why the non-completing arm never reaches the second. Full record:
[`newworld-boot/I1166-DEFER-CALLER.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1166-DEFER-CALLER.md). Issue [#1166](https://github.com/khawkins98/NewSheep/issues/1166),
part of [#1151](https://github.com/khawkins98/NewSheep/issues/1151).

---

Date: `2026-09-04` · Boots: `6` · Binary MD5: `c09683f13ae6a0f56341996c31ca76b6` · Evidence: `docs/archive/2026-11/newworld-boot/I1166-DEFER-CALLER.md`

### `1166-DWELL-IS-OUR-OWN-ARTIFACT` — SPLIT: the dwell is REAL, the CONTINUUM is ours, QEMU oracle, 8 boots (2026-09-04)

**Claim under test:** *"the ~65 ms unmask dwell is an artifact of our emulator's execution speed;
on a real machine the interval from `StartVM`'s `move.w %d0,%sr` to the worker's `rts` is
microseconds, so `dwell` is not a guest behaviour at all and the whole [#1166](https://github.com/khawkins98/NewSheep/issues/1166) continuum is
self-inflicted."*

**Verdict: HALF FALSIFIED, HALF CONFIRMED, and the split is quantitative.** On the QEMU `mac99`
behavioural oracle booting the **same park disk** to a Finder desktop with VM on, the dwell —
payload `+0x7836` (the unmask) to the worker's exit band `+0x78aa..+0x78f8` — is
**0.0112 / 0.0121 / 0.0126 / 0.0133 / 0.0146 / 0.0180 s, median 0.0130 s** (n=6 scoring runs of
8 boots),
and it contains **16,265–20,863 68k instruction fetches**, **10,134–13,294 of them outside the
payload**, and **71–94 serviced interrupts**. **It is not microseconds and it is not empty**: the
guest genuinely does work there, so studying the dwell is studying something real. But our best
case (0.069 s, gates ON, solo) is **5.3x** the oracle and our gates-OFF band (10.6–124.8 s) is
**815–9,600x** it. **Nothing in the oracle's behaviour licenses three orders of magnitude** — the
*ladder* is ours, the *dwell* is not.

**★ The healthy signature, cell for cell, on a machine that is not ours.** Inside the dwell the
oracle enters `ptch` 420's published defer callback `+0x4f96` **twice** — **acquire `+0x3aea` = 1,
release `+0x3b4a` = 1**, matched — and both endpoints read `[$0160]` bit 14 **CLEAR** with
`VMGlobals+72 = +74 = 0`. **6/6 runs, every cell identical.** That is arm A's signature from
`1166-DEFER-CALLER`, independently reproduced, and it settles that the balanced bracket is what a
healthy boot does rather than an accident of our fast arm.

**★ Mechanism, with a unit-exact cross-check.** Every one of the 71–94 services is the *same*
exception — `ptch` 420's own VBR forwarding **stub 22** — and the guest's `Ticks` (`$16A`)
advances **exactly one per exception**: `213/3 = 71`, `219/3 = 73`, `225/3 = 75`, `234/3 = 78`,
`246/3 = 82`, `282/3 = 94` — **exact in 6/6** runs, against an independently read low-memory
counter. The
services arrive at **~5,200/s inside the window** against **~55/s over the run** (the same read) —
a **95x burst**. So the dwell is a **bounded absorb of ~75–94 periodic-interrupt services**
costing ~16–21 k 68k instructions. That is the **denominator** the drain-vs-refill margin model of
`I1166-ADVISOR-UNMASK-DWELL.md` never had.

**⛔ Bounded negative on the level-2 route.** Low-mem `[0x68]` reads `ffc0eb88` (run-local); stub
26, the entry that forwards through `0x68`, is hit **0** times in-window while stub 22 is hit
213–282 by the **same counter** — so the zero is bounded, not blind. It is bounded **to the 13 ms
window** and is **not** comparable with our side's `@atexit` reading at a 150 s park; that
difference is **not** established as a guest difference. Which vector carries the periodic
interrupt is a **QEMU-model** fact and must not be carried across.

**⛔⛔ Three instrument defects inside this one lane, two of them producing the campaign's
signature false headline.** (a) The observer's `ptch` state machine stops at `PTCH_DONE`, and the
organic `Gestalt('vm  ')` that ends it fires **while the worker is still inside its unmask** — the
instrument switched itself off mid-window. (b) With that fixed, matching the endpoint on
`+0x78f8` alone gave a window that stayed open for a whole 180 s run with 321 M dropped
records — reading exactly like our park — while the run's own authenticated `payload return`
receipt proved the worker had returned. The run-wide endpoint observability control named it:
**`+0x78f8` is fetched 0 times run-wide** at arena-block granularity. Widening to a six-member
exit band closed the very next run in 11 ms. (c) The first stub histogram indexed off the
prefetch PC rather than the instruction leader, smearing one vector across seven and
manufacturing a plausible-looking `26:12903` — a level-2 count that was pure arithmetic error.
**Two independent truncation mechanisms presented as the identical headline, in a lane that had
been warned about exactly this.**

**⛔ Guest `Ticks` is not a clock here.** 71–94 ticks against 0.0130 s is ~5,200 Hz. The reading
is self-consistent (two back-to-back reads at every endpoint, `TICKS-READ-INCONSISTENT` never
fired) and is a valid **event count**; reporting "dwell = 71 guest ticks" would have fabricated
1.2 s of guest time.

**⚠ Labelled inference, not measurement:** that the burst is a **backlog held off by the IPL-7
section** is the natural reading and is **not** measured — the pre-mask probe samples `Ticks`
immediately *before* the unmask (`841` at both sites in r7, `687` in r8), not at the start of the
masked section. What is measured is that the services are burst-delivered at the unmask.

**Scope.** 8 QEMU boots, ROM-from-disk × VM-ON × a **rig-owned writable clone**
(`QEMU_DISK_DERIVE`) of `target-921-classic-hfs.dsk` × 9.2.1, `--timeout 180 --quit`. QEMU 11.0.2,
`-M mac99`, TCG. **Our emulator was never booted**, no slot was leased or reaped,
`/Users/Shared/macemu/` was never written. Payload identity `extent=31776 prefix_hash=d5e69250`
(the same payload as our arm) and VM-on (`vm_present=1 file_mapping_on=1`) verified in every
scoring run; `reject=0 read_fail=0 verdict=PASS` in every scoring run. Instrument: new
default-inert gate **`NS_QEMU_STARTVM_DWELL=1`** in the tracked
`SheepShaver/tools/qemu_oracle/qemu-gestalt-observer-plugin.c`; read-only (no guest write, no trap, no
gdbstub — hazard 5.1 avoided by construction); unit suite 15/15. ⚠ n=6 on one host, one medium,
one ROM, unloaded; the 1.61x spread is a floor on natural variation, not a characterisation.
⚠ Other lanes' SheepShaver boots were live on the host and were not measured — **no rate claim**.
⛔ Our side has **no comparable guest-work figure**; the 5.3x-vs-2,670x split rests on host
seconds until our arms report in-dwell 68k fetches. Full record:
[`newworld-boot/I1166-QEMU-DWELL-ORACLE.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1166-QEMU-DWELL-ORACLE.md).

Date: `2026-09-04` · Boots: `8` · Instrument: `NS_QEMU_STARTVM_DWELL` · Evidence: `docs/archive/2026-11/newworld-boot/I1166-QEMU-DWELL-ORACLE.md`

### `1166-RATE-CHANNEL-UNMEASURABLE` — CLOSED by building the counter, 18 boots (2026-09-04)

**The claim, as it stood.** `I1166-RATE-DOSE-RESPONSE.md` §8.2 recorded that *"no counter in
this tree counts guest work in the arena lane, so the rate is not read off an instrument — it
is derived from a time and an invariant trajectory"*, and named building that counter *"the
single highest-value follow-up this lane leaves."* Every rate conclusion on this park rested on
an inference.

**CLOSED: the counter exists, it is in the guest's lane, and dwell IS a rate.**
`[ARENA-WORK]` (`SheepShaver/src/include/ns_arena_work.h`, always-on, no env gate) counts
`do_instruction_jit` sessions and `do_interpret` instructions.

**⛔ THE BLIND LANE WAS NOT THE ONE THE CORPUS NAMED.** The standing note
[[i1151_arena_runs_in_legacy_jit]] reads *"100 % of post-publish arena dispatches run in
jit-fast-dispatch (LEGACY)"*. Whatever that measured, it does **not** identify the uncounted
lane: the legacy fast-dispatch path ends `fn(...); goto pdi_jit_post;` and `pdi_jit_post` lands
**above** `rgn_jit_blocks[...]++`, so that path **does** feed the diag-region counter. The lanes
with no counter are `powerpc_cpu::execute()`'s **`do_instruction_jit`** — which states it in its
own comment, *"VM publication leaves both legacy heartbeat sites and enters this sealed
immediate-use lane"* — and **`do_interpret`**, which it routes every arena PC to. The
corroborating runtime fact was already in the campaign's data and read as being about something
else: `[FRAMEW] WITNESS`'s ~1.4e9 calls come from its **`do_interpret`** site.

**The placement is proved by a join, not an argument.** In all 18 boots the legacy lane's LAST
advance and the three new lanes' FIRST advance are the **same second** (4.055–4.057 s); legacy
coverage **4 of 147 windows (2.7–4.1 %)**, new lanes **141–144 of 147 (95.9–98.0 %)**, with
`cpu_per_wall ≈ 1.02` throughout and **2.4e9** instructions retired inside the windows the old
receipt scored as a hard zero. `interp-insn` is **99.57–99.98 % `arena-insn`**: after the
publish the interpreter lane *is* the arena.

**Pre-registered acceptance test (A2), on the SAME 18 runs, one process, one receipt.** Old
`overall_blocks_per_s` medians span **1.034×** (523,097 … 541,031); `arena-insn/s` spans
**36.19×** (401,610 … 14,536,244). Per run across all 18: **1.075× vs 41.24×**.

**H1 SUPPORTED.** Spearman against the fixed dwell ladder: **`rho = -0.943`** for
`arena-insn/s`, `+0.714` for the old field. Post-hoc per run against each run's own observed
dwell (n = 16 uncensored): **`-0.976`** vs **`-0.053`**. The old field's rank correlation
**flips sign** between the two framings — it is noise in both. Same work in both arms:
`band_hits = 77`, terminal `r24 = 0x002d18ea`, **15 of 15** runs that reach it.

**New, and only visible with two lanes:** `ijit-dispatch/s` is nearly **flat** (1.86×) while
`arena-insn/s` spans 36×. Arena instructions per ijit session falls **19.2 → 12.5 → 1.2 → 1.1 →
0.9 → 0.9** across the ladder. The gates change how much arena work rides on each PPC-side
dispatch, not how many dispatches happen. Descriptive; no mechanism is claimed.

**⛔ THE INSTRUMENT SHIPPED WITH THE DEFECT IT WAS BUILT TO PREVENT, AND ITS OWN EXPERIMENT
CAUGHT IT.** The first `[ARENA-WORK]` printed one `DOSE` headline, picking the lane with the
most coverage and breaking ties on total. The ladder measured that rule choosing **`interp-insn`
on the fast arms and `ijit-dispatch` on the slow ones** — silently changing UNITS (instructions
vs sessions) between the arms of the comparison it existed to serve. The rule is **deleted, not
tuned**: with more than one live lane the receipt prints `NO SINGLE DOSE` and requires the
caller to name a lane. This also means **the pre-registration's own primary measure was
unusable**; PREREG §5 rule 3 fired, and every published number is `arena-insn/s`, the same named
lane in every run. **A headline that changes its unit with the data is worse than no headline.**

**Scope.** 18 boots + 1 confirmation, ROM **v02.27** × VM-ON × private `--clone-ata` clone of
`target-921-classic-hfs.dsk` × 9.2.1, 150 s, interleaved round-robin, n = 3 per point over six
gate points. One binary (`md5 43e1edc3d662…`) in all 18, **0 excluded**, `EXC-NK] FATAL = 0`
everywhere, `NLIVE_PRE = NLIVE_POST = 0` in every row (solo host, `ps` before **and** after each
run). ⚠ Point A is **right-censored 2 of 3** at the 150 s window; its dwell is effectively n = 1
and it is excluded from the per-run correlation, which biases that test **toward the null**.
⚠ **Outcome contamination is BOUNDED, not removed** — a strictly pre-outcome dose window does
not exist on this arm (the arena lane opens at ~4 s; the fast arms decide within ~0.1 s of the
latch), so instead: the ladder is already **26.2×** on the first 20 arena windows vs **36.2×**
whole-run, i.e. post-outcome work accounts for at most ~1.4× of a 36× effect. ⚠ Co-variation
across gate configurations is **not causation**: the gates move both terms, and nothing here
manipulates rate independently. ⛔ Single-gate points are off-envelope combinations run as
experimental doses, **not** candidate defaults; no defaults change. Full record:
[`newworld-boot/I1166-ARENA-WORK-COUNTER.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1166-ARENA-WORK-COUNTER.md).
Issue [#1166](https://github.com/khawkins98/NewSheep/issues/1166), part of [#1151](https://github.com/khawkins98/NewSheep/issues/1151).

---

Date: `2026-09-04` · Boots: `18` · Evidence: `docs/archive/2026-11/newworld-boot/I1166-ARENA-WORK-COUNTER.md`

### `1166-TICKS-DELTA-IS-THE-IN-DWELL-SERVICE-COUNT` — FALSIFIED, 11 ladder boots (2026-09-04)

**Claim under test:** *"the low-memory `Ticks` ($016A) delta across the [#1166](https://github.com/khawkins98/NewSheep/issues/1166) unmask dwell counts
the interrupt services absorbed in it"* — the assumption behind every derived quantity in
`I1166-IN-DWELL-WORK.md`: its **113 services**, its **920 services/s**, and its **167 fetches per
service** (reported as CHEAPER than the QEMU oracle's 222-229). The QEMU oracle earned the
assumption honestly on its own machine, where `Ticks` Δ equalled the stub-22 exception count
**exactly, 6/6**.

**MEASURED, pre-registered (`docs/archive/2026-09/newworld-boot/I1166-NAME-THE-INTERRUPT-DATA/PREREG.md`, written before the ladder was
read), with a new default-inert gate `NS_M18_VECTOR_HIST=1` that counts exception dispatches at
`ptch` 420's own VBR stubs — armed IN THE SAME RUN as `NS_M18_DWELL_WORK` so the two lanes
adjudicate each other run by run.**

**It is not a service count on our machine, and the tie is broken by a third measurement.** In-window
`Ticks` Δ is **93-106** while observed exception dispatches are **19-28** at gates ON (a **3.5-5.0x**
disagreement; **2.5-2.6x** at rung C). Sampling `$016A` at arm, open, close and report shows why:
`Ticks` advances at **60.1 / 60.7 advances/s before** the window and **61.2-61.8/s after** it, and at
**426-1,092/s inside** it. A counter that runs at a clean 60 Hz on both sides of an 86 ms interval and
at 18x that inside it is not counting a 60 Hz periodic service across that interval.

**Consequences, and they invert a published finding.** On observed dispatches our per-service cost is
**600-844 fetches** (gates ON) against the oracle's **222-229** — **~3x MORE**, not cheaper. So
`I1166-IN-DWELL-WORK.md` §3.4's unexplained "cheaper per service" gap had neither of the explanations
it offered; the denominator was wrong. Its **fetch** count (15.8-18.9 k in-window, against the
oracle's 16.3-20.9 k) is untouched and stands.

⚠ **What is NOT decided:** whether the surplus `Ticks` advances are the counter being advanced
without a 68k exception, or services delivered through a VBR this lane cannot see. The second is
*bounded* — the live table read confirms all three in-window vectors are still routed through
`ptch` 420's stubs, and vector 26 does not vanish inside the window but roughly doubles — and is not
excluded. Full record:
[`newworld-boot/I1166-NAME-THE-INTERRUPT.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1166-NAME-THE-INTERRUPT.md) §4.1.
Issue [#1166](https://github.com/khawkins98/NewSheep/issues/1166), part of [#1151](https://github.com/khawkins98/NewSheep/issues/1151).

---

Date: `2026-09-04`

### `1166-IN-DWELL-BURST-IS-A-HELD-OFF-BACKLOG-DRAIN` — FALSIFIED FOR OUR MACHINE, 11 ladder boots (2026-09-04)

**Claim under test:** *"the dwell is the guest absorbing a burst of held-off periodic-interrupt
services released by `StartVM`'s IPL-7 unmask"* — the drain-vs-refill margin's shape. The oracle
measured a real **~95x** burst (~5,200/s in-window against ~55/s over the run) and labelled "held-off
backlog" explicitly as **inference**; `I1166-IN-DWELL-WORK.md` §4 left it untested on our side.

**MEASURED with the arrival background taken on our own machine, OUTSIDE the window.** The
background is the post-window rate over **143-353 s**, so it is independent of the window's own
length. Burst factor: **1.55-2.24x** at gates ON, **1.07-1.22x** at rung C, **0.83-1.07x** all-off.
★ **Used as a predictor it gives 0.8x / 1.0x / 1.1x** against the three all-off runs' observed
in-window counts (8,197 / 16,929 / 68,499 events over 51 / 85 / 357 s dwells): a rate measured
entirely outside the window predicts the count inside it to within 20 % across windows spanning 7x.
The verbatim in-window series settles it without any rate arithmetic: rung C service times run
`43.9, 61.3, 77.0, 93.7, 110.4, 127.0, 143.8, 160.3, 177.0, 193.5, 210.1, 227.0, 243.4, 260.1` ms —
**a 16.5 ms cadence, 60.6 Hz**, two to three exceptions per tick, for the whole window. Per vector
against **its own** background, the level-2 autovector's background is **59.1-60.2/s in every run at
every rung** and it converges to **1.00-1.01x** in-window at the all-off rung.

**What is closed POSITIVE.** Our dwell is **the ordinary 60 Hz interrupt stream running at its
ordinary rate for however long the window stays open**, plus the 1-3 services released in the first
2 ms. There is no backlog to drain. ⚠ Stated carefully: this refutes the backlog SHAPE. It does not
by itself measure a drain CAPACITY, because "services per second of dwell" divides completed events
by a denominator during which arrivals are still happening — what is measured is that the in-window
rate never exceeds the outside-measured arrival rate by more than 2.24x and at long dwells is
indistinguishable from it. ⛔ This says nothing about the oracle's dwell, which is a genuine burst; the two machines are
doing different things in the same interval. Full record:
[`newworld-boot/I1166-NAME-THE-INTERRUPT.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1166-NAME-THE-INTERRUPT.md).
Issue [#1166](https://github.com/khawkins98/NewSheep/issues/1166), part of [#1151](https://github.com/khawkins98/NewSheep/issues/1151).

---

Date: `2026-09-04` · Evidence: `docs/archive/2026-11/newworld-boot/I1166-NAME-THE-INTERRUPT.md`

### `1166-WE-SERVICE-THE-SAME-EVENT-AS-THE-ORACLE` — FALSIFIED, 11 ladder boots (2026-09-04)

**Claim under test:** the fork posed in `I1166-IN-DWELL-WORK.md` §3.4 — *"either we service a
DIFFERENT (cheaper) source, or the SAME source down a SHORTER path"*. Both horns assume our dwell is
one event repeated, as the oracle's is.

**MEASURED per vector, on our own guest, with the vector identity derived independently.** `ptch` 420
installs its own 68k VBR forwarding table (64 six-byte stubs at payload `+0x46a2`, table `+0x45a0`,
installed by its own `movec %a0,%vbr` at `+0x459a`), so **stub index == 68k vector number** — proved
by the builder's own `movel 0x70,%a0@(112)`, by every stub's `4*i` memory-indirect displacement, and
by a **live guest read of the table in each run** (`in-window-vectors checked=3 agree=3`, 8/8).

**We do not service the oracle's event.** Its dwell is **100 % vector 22** with **vector 26 at zero**;
ours is **vector 22: 2-3, vector 23: 7-15, vector 26: 10-12** at gates ON. Measured against **each
vector's own background**, the only things elevated in-window at gates ON are **vector 23
(6.5-19.5x)** and **vector 26 (1.68-2.04x)**, while **vector 22 is SUPPRESSED to 0.31-0.51x** — the
one event the healthy machine bursts on is the one event ours slows down. ★ Vector 26's background is
**59.1-60.2/s in every run at every rung** (a 4,200x dwell range), so its in-window **~2x** is the
level-2 autovector being delivered **twice per 60 Hz tick instead of once** — a bounded fidelity
signal, and the corpus's first discriminator between host slowness and an interrupt-DELIVERY defect.
⚠ It does not close that fork.

⚠ **The two sides are not counting the same population, and no dedup boundary converts one into the
other.** Theirs is one vector; ours is three, one of which is the emulator's own escape. The
per-event cost comparison (600-844 vs 222-229) is therefore *our mixed population versus their single
one*, not like-for-like. The conversion rule IS checkable per vector and is printed: **words per
leader is exactly 3.00 for vector 26 in every run** (so that count is directly comparable with the
oracle's count-words-divide-by-three), but 3.22-6.90 for vector 22 and 2.32-2.61 for vector 23 —
those two are the least certain numbers in the write-up and are labelled as such.

**And roughly half of ours is not a device interrupt at all.** Vector 23's handler is
`[0x5c] = 0x00082a40`, the `$FE07` **DR escape stub**, which the `1151-EXCEPTION-STREAM-PATHOLOGY`
entry above already measured never reaching Mac OS (`jmp $500049c4` runs 0 times in ~6.5 k
escalations). Vector 26 is the **68k level-2 autovector**, `[0x68] = 0x5000ec58`, whose source that
same entry resolved to OpenPIC `src 0x1d` = our own display VBL at 60.15 Hz — reproduced here
independently on this arm as **8,606-8,673 dispatches at 60.2/s**.

⚠ **The instrument is blind to any exception taken under a different VBR**, and says so in every
run beside its liveness witness; a zero histogram would be a bounded negative, not a vector count of
0. Full record:
[`newworld-boot/I1166-NAME-THE-INTERRUPT.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1166-NAME-THE-INTERRUPT.md).
Issue [#1166](https://github.com/khawkins98/NewSheep/issues/1166), part of [#1151](https://github.com/khawkins98/NewSheep/issues/1151).

---

Date: `2026-09-04` · Evidence: `docs/archive/2026-11/newworld-boot/I1166-NAME-THE-INTERRUPT.md`

### `1166-REACH-HITS-ARE-EXECUTION-COUNTS` — FALSIFIED with no oracle, 1 boot (2026-09-04)

**Claim under test:** *"`NS_M18_REACH`'s `in-arena hits=K` is how many times the target instruction
executed, so two targets' counts can be compared and a rate derived from one."* Never argued
explicitly — it is what `SheepShaver/docs/DIAGNOSTICS.md` invited ("useful to count loop
iterations") and what the campaign has repeatedly done.

**FALSIFIED by DOMINANCE VIOLATION, inside a single run — no control arm and no oracle required.**
If instruction B is reachable only by falling through instruction A, then `count(B) <= count(A)` for
any true execution count. `heavy-finder-v0227`, park medium, `--clone-ata`,
`NS_M18_VM_POSTPUBLISH_RECEIPT=1` (so REACH is not blind post-publish), `FATAL=0`, park reached; six
targets covering three instructions of one straight-line ROM routine and their `r24 = PC+2` partners.
Three violations: `bne` **60,639** > its own dominator `addq` **26,048**; the `nop` **34,356** that
falls straight into that `addq` > **26,048**; the `andi` **48,438** one step below > **26,048**.

**What it actually is:** a **SAMPLE of `r24` at in-arena DR dispatch boundaries**. `DIAGNOSTICS.md`
already warned `r24` is block-boundary/prefetch-biased; what was never recorded is that the hit COUNT
inherits that bias, so two addresses four bytes apart can differ by **2.3x** for reasons that have
nothing to do with the guest.

**Standing consequence.** A `HIT` still proves **reachability** — unaffected, and that is what the
latch was built for. ⛔ Do **not** compare `hits=` between addresses, read one as loop iterations, or
derive any per-event rate from one. **To COUNT, use `NS_DR_R24_STREAM`** (ordered tokens, exact,
order preserved). ⚠ Every past REACH-count comparison in this corpus should be re-derived from a
stream before it is quoted again. **Scope:** one binary, one profile, one medium, one routine — the
dominance contradiction is medium-independent arithmetic, but the measured MAGNITUDE of the bias is
not claimed to generalise. Full record:
[`newworld-boot/I1166-REACH-COUNTS-ARE-NOT-EXECUTIONS.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1166-REACH-COUNTS-ARE-NOT-EXECUTIONS.md).
Issue [#1166](https://github.com/khawkins98/NewSheep/issues/1166), part of [#1151](https://github.com/khawkins98/NewSheep/issues/1151).

---

Date: `2026-09-04` · Boots: `1` · Evidence: `docs/archive/2026-11/newworld-boot/I1166-REACH-COUNTS-ARE-NOT-EXECUTIONS.md`

### `1166-TICK-PROC-INCREMENTS-THEN-BAILS` — REFUTED for the common case, DRAW for a rare one, 3 boots (2026-09-04)

**Claim under test:** *"the surplus `Ticks` advances are re-entrant early exits: `addq.l #1,$16a` at
`0x5000bbd0` sits BEFORE the `bset`/`bne` re-entrancy guard, so a re-entrant entry increments `Ticks`
and then does none of the handler's work."* Raised by
[`I1166-TICK-PROC-DISASSEMBLY.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1166-TICK-PROC-DISASSEMBLY.md) §4 as a third
explanation neither the "poked counter" nor the "invisible VBR" candidate covered. **The ordering it
rests on is CORRECT and primary-sourced** — the listing is disassembled from two independent
decompressed ROM images, byte-identical at this offset.

**REFUTED as an actual behaviour.** `NS_DR_R24_STREAM` anchored at `NS_DR_R24_START_PC=0x5000bbba`,
400,000 tokens, `heavy-finder-v0227` + park medium + `--clone-ata`, `FATAL=0`, park reached
(`hash=f459f486`, `PROGRESS hwm=19354`). Exact counts, not samples: proc ENTRY **4**, `jsr` through
`[$568]` **4**, `addq` (`Ticks++`) **4**, the guard `bne` **4**, the REAL-SERVICE `andi.w #$f8ff,sr`
**4** — and the early-exit `rts` **0**, the skipped `nop` **0**. Every `bne` token is followed by the
service token, 4 of 4. **Entry : increment : full service = 1 : 1 : 1, with ZERO bails.** The bail
path exists in the listing; it is not taken.

⛔⛔ **SCOPE — the load-bearing limit.** The stream armed at the first proc entry and filled its budget
immediately; its own header records **`postpublish=0`** while the run *did* reach
`[NW-VM-SHADOW] INSTALLED`. So the measured window is **early boot, before the publish**, and the
surplus-`Ticks` anomaly is a **post-publish, in-dwell** phenomenon. What is settled is the proc's
BASELINE behaviour; whether the 1:1:1 ratio still holds inside the dwell is **not**. At **n = 4** a
rare bail would not appear: a clean negative for the common case, a **DRAW** for a minority-rate one
(`TRUTH-PROTOCOL.md` §3). A late-armed stream (anchored at the un-mask `+0x7836`, not at the proc) is
the run that would answer it.

★ **Side result, banked:** the `jsr` through `[$568]` is **observed live** landing at `0x000dd7e8` —
RAM, not ROM — and entering `0x5000dfa0`, the OS trap dispatcher. That `[$568]` is hooked to loaded
System code was previously an inference from trap-table arithmetic. Issue [#1166](https://github.com/khawkins98/NewSheep/issues/1166), part of [#1151](https://github.com/khawkins98/NewSheep/issues/1151).

Date: `2026-09-04` · Boots: `3` · Evidence: `docs/archive/2026-11/newworld-boot/I1166-TICK-PROC-DISASSEMBLY.md`

### `1151-VM-GESTALT-NEVER-CONSUMED` — CLOSED, 2 boots (2026-09-05)

**Claim under test:** *a candidate mechanism for the stalled VM handoff is that nothing downstream
of a successful `StartVM` ever actually consults the `Gestalt('vm  ')` completion signal it is
documented to need before proceeding* — i.e. the guest never checks, so a stall downstream of the
check is not explained by the check having failed or having been skipped.

**CLOSED.** Two boots, pre-existing read-only instrument `NS_M18_VM_ORGANIC_GESTALT=1` (gated on
`NS_M18_VM_POSTPUBLISH_RECEIPT=1`), with an in-run positive control (`NS_M18_REACH` on the `$AA81`
File-Mapping call site, confirmed live/non-blind in the same run). The guest calls
`Gestalt('vm  ')` repeatedly post-publish from a previously-unnamed caller at guest-heap address
`0x07e134fe` — at least 8 calls (`calls=4/returns=4` matched, `overflow=4`, so this is a floor).
Every call returns `err=0000`/`attrs=0x0000003F`, the ROM's documented literal constant for
`'vm  '` ([`newworld-boot/ADDRESS-CODEX.md`](../newworld-boot/ADDRESS-CODEX.md) `+0x32ae` row).
Disassembly of the caller (bytes read live via `NS_M18_PAGED_READ`, confirmed live-allocated not
static) shows it tests `err==0` then bit 4 of `attrs`, with two real conditional branches; on
every observed call it falls through the capability-satisfied path, taking neither error branch.
Both boots reproduce the standard park signature (`hash=f459f486`).

**Scope, per Rule 2:** this is a **proximate-mechanism closure**, not a terminal-cause claim. It
rules out "the completion signal is never checked" specifically; it says nothing about what does
stall the park, and does not touch [`newworld-boot/I1151-SETTLED.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-SETTLED.md)
§2.1's disk-stop ordering or any other live thread. The caller identity at `0x07e134fe` is an open
RE item, not resolved here. Full account:
[`newworld-boot/I1151-EXTENSION-LOOP-VM-SIGNAL-VECTOR-SWEEP.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-EXTENSION-LOOP-VM-SIGNAL-VECTOR-SWEEP.md)
§3. Issue [#1151](https://github.com/khawkins98/NewSheep/issues/1151).

Date: `2026-09-05` · Boots: `2`

### `1151-VECTOR26-DWELL-ANOMALY-PERSISTS` — CLOSED/FALSIFIED, 1 boot (2026-09-05)

**Claim under test:** *the vector-26 elevation (~2x) measured in the ~62 ms window right after
`StartVM`'s interrupt-unmask persists for the whole ~150 s park*, rather than being bounded to
that dwell window (companion to the `1166-WE-SERVICE-THE-SAME-EVENT-AS-THE-ORACLE` row above,
which established the in-dwell elevation itself).

**FALSIFIED.** One boot, pre-existing instrument `NS_M18_VECTOR_HIST=1`
(`SheepShaver/src/include/ns_vector_hist.h`). Vector 26's post-dwell rate reverts cleanly to its
established baseline: **60.24/s measured vs 60.1–60.2/s baseline**. The elevation is transient and
bounded to the dwell window, not a standing condition of the park.

⚠ **Instrument scope note, not a defect in this result:** the instrument's `report()` fires once,
at `atexit`, so "post-dwell" here is one aggregate average over virtually the whole run
(~144 s), not resolved into sub-windows — see
[`newworld-boot/I1151-SETTLED.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-SETTLED.md) §4.2. This does not weaken a
clean revert-to-baseline result; it would matter for a claim about exactly *when* within that
window a rate changes.

**Companion finding, NOT closed here:** the same run's vector-23 post-dwell rate (17.68/s)
measures above its prior corpus baseline (8.1–13.4/s, n=7), a real but single-run (n=1) residual.
Per Rule 2 this stays **SUSPECTED at most** — no second method, no intervention, and the deviation
is not large relative to the prior band's own width. No ledger row is opened for it; it is
recorded narratively in
[`newworld-boot/I1151-EXTENSION-LOOP-VM-SIGNAL-VECTOR-SWEEP.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-EXTENSION-LOOP-VM-SIGNAL-VECTOR-SWEEP.md)
§4 pending replication. Issue [#1151](https://github.com/khawkins98/NewSheep/issues/1151)/[#1166](https://github.com/khawkins98/NewSheep/issues/1166).

Date: `2026-09-05` · Boots: `1` · Instrument: `NS_M18_VECTOR_HIST`

### `1151-EXTENSION-LOADING-CAUSES-PARK` — CLOSED/FALSIFIED, 1 boot (2026-09-05)

**Claim under test:** *loading Extensions/Control Panels content (a specific extension, or the
loading phase in general) causes or contributes to the [#1151](https://github.com/khawkins98/NewSheep/issues/1151) VM-on park.*

**FALSIFIED.** One boot. A private, writable copy of the park disk
(`/Users/Shared/macemu/target-921-classic-hfs.dsk`, MD5-verified against the shared original before
and after; the shared original was never opened) had all 138 Extensions items and all 32 Control
Panels items physically moved out to a holding folder, leaving both folders empty. The boot still
parks with the identical qualitative signature as the standard reproduction: `program_max=8`, high
water mark in the same ~19k band, no `[SYSV]`/`[READY]`, no fatal, no crash, no different failure
mode. Extension loading — any specific extension or the phase in general — is ruled out as the
park's cause.

**Distinguished from a prior INCONCLUSIVE, not a repeat of it:** an earlier pass
(`NS_M18_BOOT_SHIFT`, [`newworld-boot/I1151-VM-ON-FINDER-INVESTIGATION.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-VM-ON-FINDER-INVESTIGATION.md)
Spike 10) tried to induce extensions-off via a software Shift-key stub and came back INCONCLUSIVE
because there was no confirmation Shift actually propagated to the guest's extensions-disable
check. This pass sidesteps that gap entirely by removing the content physically, with an MD5-verified
disk-integrity control — a genuinely new experiment, confirmed via `git grep` to have never been run
before, not a re-run of Spike 10.

⛔ **Explicitly NOT established by this row, despite a since-corrected claim to the contrary:** this
result does **not** imply the memory-model wall (`DIRECT_ADDRESSING` cannot deliver a guest page
fault) is the park's cause. That specific theory was tested directly and separately closed the same
day — see rows `1151-MISSING-EDGE-IS-THE-WALL` and `1151-MISSING-EDGE` above (HTAB-miss DSI fault
edge restored end-to-end, traced fully working, park did not move across 11 runs). An agent report
on this experiment suggested redirecting to that theory; that inference is incorrect and is not
carried by this row. Full account:
[`newworld-boot/I1151-EXTENSION-LOOP-VM-SIGNAL-VECTOR-SWEEP.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-EXTENSION-LOOP-VM-SIGNAL-VECTOR-SWEEP.md)
§6. Issue [#1151](https://github.com/khawkins98/NewSheep/issues/1151).

Date: `2026-09-05` · Boots: `1` · Instrument: `NS_M18_BOOT_SHIFT`

### `1151-BLUE-TIMED-DEADLINE-SLEEP` — SUSPECTED-COMPLICATED, 1 boot (2026-09-05)

**Claim under test:** *Blue's block at the [#1151](https://github.com/khawkins98/NewSheep/issues/1151) park is explained by an ordinary timed-deadline
sleep on a 64-bit-deadline timer queue* — the functional reading `docs/newworld-boot/ADDRESS-CODEX.md`
row `0x00f23308`/`0x00f25708` and the 2026-09-02 handoff note both already carried (SUSPECTED, not
symbol-confirmed): Blue blocks by linking a wait node with a stored 64-bit deadline (read at
`[node+0x38]`/`[node+0x3c]`) onto a queue that a periodic walker (disassembly-confirmed at NK reloc
`0x00f22f50`/`0x00f23750`, the `0x50322f50`-family routine) later drains on expiry.

**Pre-registered test.** One boot, `sheep boot --profile heavy-finder-v0227`, `NS_M18_BLUE_CTX=0x0fdfbb40`
plus `NS_PROBE_PC` on both candidate deadline-walker relocations (`0x00f22f50`, `0x00f23750`). Two
pre-registered outcomes for a direct deadline read: near-future-and-advancing (ordinary sleep, closes
the question) vs. absurdly-far-future (a real timebase-scaling defect).

**Result — the pre-registered question could not be asked; a different, decisive fact was found
instead.** Both `NS_PROBE_PC` probes came back INCONCLUSIVE, for the already-documented reason: this
NK code runs in a decode-cache interpretive path `NS_PROBE_PC` cannot observe (same blind spot as
the immediately preceding attempt) — one candidate address logged zero hits (non-measurement, not a
negative), the other logged exactly one untimed hit early in the run, not representative of park-time
state. But the reliable raw-memory read (`NS_M18_BLUE_CTX`, not a JIT block-entry probe, so this blind
spot does not apply) showed **Blue's TCB QLinks (`+0x10`/`+0x14`) = `0`/`0` — Blue is not linked onto
any queue at all, timer or otherwise** (same boot also reproduced the previously-recorded saved
PC/MSR pair `0x6806e1a0`/`0x0002d032`, a fourth independent confirmation of that fact, not new). See
[`newworld-boot/I1151-EXTENSION-LOOP-VM-SIGNAL-VECTOR-SWEEP.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-EXTENSION-LOOP-VM-SIGNAL-VECTOR-SWEEP.md)
§7.

**Verdict — SUSPECTED-COMPLICATED, not FALSIFIED.** A queue-node deadline check requires the node to
be ON a queue; QLinks=0/0 is a genuine structural fact inconsistent with Blue currently being the
subject of a pending timer-queue deadline check. This is a real complication to the leading
hypothesis, not a clean refutation: **residual uncertainty is real and stated plainly** — Blue could
in principle have been on such a queue and been unlinked by something else in the interval between
whatever put it there and this snapshot, so a single static read cannot rule out transient queue
membership. Per Rule 2, the instrument-blindness gap also means the *walker-fires-on-Blue* half of
the hypothesis remains untested in either direction (INCONCLUSIVE, not refuted) — closing it needs a
`NS_M18_DECODE_TRACE`-family instrument, not `NS_PROBE_PC`. Issue [#1151](https://github.com/khawkins98/NewSheep/issues/1151).

Date: `2026-09-05` · Boots: `1`

### `1151-PHOTOSHOP-V0228-B78-TRANSFERS-TO-V0227` — CLOSED/REFUTED, 1 boot (2026-09-07)

**Claim under test:** *the `[$B78]=0x0000ffff` intermediate [#1198](https://github.com/khawkins98/NewSheep/issues/1198) found booting the Photoshop
benchmark disk (`photoshop701-clean-benchmark-v2.dsk`) with real `StartVM` on, on ROM v02.28, is a
manifestation of [#1151](https://github.com/khawkins98/NewSheep/issues/1151)'s own NewWorld VM-on wall* — i.e. reproducing it on [#1151](https://github.com/khawkins98/NewSheep/issues/1151)'s own
`heavy-finder-v0227` (v02.27) pairing with the same disk would hand [#1151](https://github.com/khawkins98/NewSheep/issues/1151) a cheap fast-repro lane,
sparing it the full boot-to-Finder apparatus. Two architecture reviewers (Codex, then Fable) were
consulted before committing effort; both pointed at the existing writer census in
`I1151-STARTVM-SUCCESS-RECEIPT.md` and concluded "shared wall" was the *less* supported of the two
hypotheses going in, making a real test worthwhile.

**REFUTED.** One boot, `heavy-finder-v0227` (v02.27, [#1151](https://github.com/khawkins98/NewSheep/issues/1151)'s own canonical ROM/profile pairing)
with the Photoshop disk substituted for the park medium on a private `--clone-ata` copy, real
`StartVM` on (`NS_M18_GUEST_VM_OFF=0`, confirmed live: the [#1198](https://github.com/khawkins98/NewSheep/issues/1198) stub's own
`[VM-OFF] StartVM stubbed at payload +0x...` receipt is **absent** from this run's log). At
`@atexit`: **`[$0B78] = 0x0026dc80`** (a real heap pointer) and **`[0x1804] = 0x002d3b5e`** (a
patched `$AA81` handler) — the same qualitative "state 3 of 3" outcome
`I1151-STARTVM-SUCCESS-RECEIPT.md` measured on [#1151](https://github.com/khawkins98/NewSheep/issues/1151)'s own canonical park disk, **not** the
v02.28-specific `0x0000ffff` pattern [#1198](https://github.com/khawkins98/NewSheep/issues/1198) found. No `SysError`/`bomb`/`226`/`EXC-NK] FATAL`, full
150 s timeout run to completion. Per the pre-registered decision rule, a real-heap-pointer `$B78`
here means the v02.28 symptom is ROM/disk-pairing-specific and does not transfer — Steps 2–3
(naming the live writer, QEMU-oracle fidelity check) were correctly not run; they would have tested
a symptom that does not reproduce on this pairing.

⚠ **Scope, not reopening `1151-STARTVM-EPILOGUE` above:** a heap-pointer `$B78` is a
**worker-entry** receipt only — that row already established, on the canonical park disk, that
`$B78` reaching a heap pointer (the `move.l a4,$B78` write at payload `+0x741e`) is 14/14
followed by the worker permanently stalling one instruction past its `+0x7838` success-flag write,
with the epilogue (`+0x783a` onward) never dispatching. **This run did not arm `NS_M18_REACH` on
`+0x7838`/`+0x783a`**, so whether this Photoshop-disk boot hit that exact same already-tracked
stall (another instance of the known wall, reached via a different disk) or actually completed the
epilogue and reached a live guest state is **UNMEASURED — not ruled out either way**. Only the
narrow Step-1 question (does the v02.28 `0x0000ffff` symptom transfer to v02.27) is settled here.

**SCOPE — ROM v02.27 (`heavy-finder-v0227`) × real VM-on × Photoshop benchmark disk (private
`--clone-ata` copy of `photoshop701-clean-benchmark-v2.dsk`) × `sheep`/`ss-slot-boot.sh`, 150 s, one
solo boot, `rom_md5=66210b4f71df8a580eb175f52b9d0f88`,
`binary_md5=f2cede8d86d2056d4efde1230bf12b60`.** Nothing measured about `+0x7838`/`+0x783a` REACH
on this disk, another ROM family, VM-off, or repeated/concurrent runs. No intervention run. Full
account: [`newworld-boot/I1151-B78-SHARED-WALL-TASK0.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-B78-SHARED-WALL-TASK0.md).
Issues [#1151](https://github.com/khawkins98/NewSheep/issues/1151), [#1198](https://github.com/khawkins98/NewSheep/issues/1198).

Date: `2026-09-07` · Boots: `1` · Binary MD5: `f2cede8d86d2056d4efde1230bf12b60` · Evidence: `docs/archive/2026-11/newworld-boot/I1151-B78-SHARED-WALL-TASK0.md`

### `1227-CLOSURE-RULE-CANNOT-EXPRESS-A-LEGITIMATE-TRANSFER` — CLOSED/FALSIFIED, 2 arms + 11 supporting boots (2026-09-10). The refusal is CORRECT and [#1227](https://github.com/khawkins98/NewSheep/issues/1227)'s premise is dead. AMENDMENT the same day: the stated mechanism ("the 0xF20 stub is installed at a later boot phase than the fault") is FALSE — the stub IS installed, IS correct, and is destroyed before the fault by shared low-memory.

**Claim under test:** *when the first `rfi` taken while `ns_vector_route` is armed lands on
`0x500f0f48` instead of `ns_vector_origin` (`0x500f50f4`), the transfer is a **legitimate**
intra-guest one that our single-level vector-custody rule is simply too narrow to express* —
i.e. the refusal (`ns_m18_vector_stop(UnsupportedNested)`) is ours, not the guest's. The rival
was the ordinary one: guest state is corrupt and refusing is correct.

**FALSIFIED — the refusal is CORRECT, and the premise of [#1227](https://github.com/khawkins98/NewSheep/issues/1227) is dead.** `NS_M18_VECTOR_EXCURSION_TRACE`
was pointed at what the guest actually *fetches* after we vector to physical `0xF20`. At fault
time that memory holds `5002d808` (`0xf20`), `5002d748` (`0xf24`), `5002d5fe` (`0xf28`) — the
Toolbox source-table words already catalogued in
[`ADDRESS-CODEX.md`](../newworld-boot/ADDRESS-CODEX.md), i.e. **data, not a stub**. So we
deliver faithfully into a vector that no longer holds a stub, `5002d808` decodes as a harmless
`rlwimi`, and execution walks the table word by word (`f20 → f24 → f28 …`). **Execution of that
data is what leads to the refusal.**

⚠ **SCOPE CORRECTION (audit, 2026-09-10) — do not repeat the overclaim this row first made.** An
earlier wording said execution walks the table "until it reaches a word that decodes as `rfi`", and
called the refused `rfi` "the tail of executing data as code". **The `rfi` was never measured.**
`grep -c '4c000064'` across all 13 preserved boots finds exactly one occurrence, and it is a
*static memory cell* in a `[PAGED-READ]` dump (`[0x00f141f8] -> val=0x4c000064`, inside the NK
handler), **not a fetch**. In `excursion.boot.log` the walk's measured terminus is different: 957
sequential low-memory fetches ending at `insn_seq 957, pc 00001e10, opcode 0fbfff88` — a **`twi`**,
i.e. a PROGRAM trap — after which the trace shows `srr0=00001e10 srr1=00021000` and execution in
the NK vector region (`00f14700`, `00f13d40…`), then `{"event":"END","reason":"TRUNCATED"}` at
`insn_seq 1024`. So the data-walk is MEASURED; the join from it to the refused `rfi` at
`0x500f0f48` is **INFERENCE**, and the instrument's certified extent stops at the `twi`. The
verdict does not depend on that join — executing table data is already sufficient for the refusal
to be correct — but the join must not be restated as measured. This also explains, with no further
assumptions, the three loose ends the transfer reading had to hand-wave: `KDP+0xed4 = 0` (nothing
serviced it), the return to a function entry `0x500f0f48`, and the regime flip
(`arm_msr=0x0000d032` user/translated → `target_msr=0x00001000` supervisor/real).

**Consequences (binding):**
- `NS_M18_VECTOR_CLOSE_ANY` ([#1244](https://github.com/khawkins98/NewSheep/issues/1244)) **must not be promoted**; it relaxes a correct rule. It stays
  default-off and diagnostic-only, with its retirement tied to the ordering defect, not to [#1227](https://github.com/khawkins98/NewSheep/issues/1227).
- The nestable-custody transfer rule on `research/1227-nestable-custody` **must not land at all**.
- The real defect is **upstream of the vector machinery**. See the AMENDMENT below for what it
  actually is; [#1227](https://github.com/khawkins98/NewSheep/issues/1227) is not it either way.

**Every source that encoded the falsified reading, corrected in the same change:**
`SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp` (`ns_m18_vector_stop` comment),
`SheepShaver/docs/DIAGNOSTIC-INDEX.md` (`NS_M18_VECTOR_CLOSE_ANY` row),
`docs/newworld-boot/I1227-CLOSURE-EXPERIMENT-20260910.md` §"two explanations".

⚠ **The instrument error that made this take a whole session, recorded so it is not repeated:**
`NS_M18_PAGED_READ` samples at **CPU teardown**. Read at teardown, `0xF20` holds the *real* stub
(`7c3143a6 / 38200f20 / 4bfff258`), and that was asserted to hold at fault time. It does not. A
memory instrument whose output does not carry its **phase of sampling** cannot support any claim
about state *at* an event — only about state at its own sampling point. Nine successive readings
were overturned on the way to this row, all of them downstream of that one ambiguity.

**SCOPE — `heavy-finder-v0227` × VM-on (`NS_M18_GUEST_VM_OFF=0`) × `NS_M18_NK_COPY_ACCESS=0` ×
private `--clone-ata` clone × ROM `rom901_inventory.bin`
(`sha256:0bc7a4a4…7546d59d8`, confirmed to be the image the live boot loads).** Both experiment
arms plus 11 preserved supporting boots (13 files total, 2 of them the arms) under
`/Users/Shared/macemu/dumps/i1227-experiment-20260910/`. Nothing measured here about *which* ROM
routine installs the `0xF20` stub, or *when* — that is the open ordering question. Issues [#1227](https://github.com/khawkins98/NewSheep/issues/1227),
[#1244](https://github.com/khawkins98/NewSheep/issues/1244), [#1248](https://github.com/khawkins98/NewSheep/issues/1248).

---

**AMENDMENT (same day, 2026-09-10) — the row's verdict stands; its stated MECHANISM was wrong and is corrected here.**

**The row's verdict stands. Its stated MECHANISM was wrong and is corrected here.**

The row above (and, for a few hours, `ppc-cpu.cpp`, `DIAGNOSTIC-INDEX.md` and
`I1227-CLOSURE-EXPERIMENT-20260910.md`) said *"the `0xF20` vector stub is installed at a later
boot phase than the AltiVec-unavailable fault."* **That is false.** The stub is installed, is
correct, and is then **destroyed before the fault**.

**What overturned it:** `f20-chain.boot.log` contains **no teardown dump at all** —
`ns_m18_vector_stop()` calls `abort()`, so `atexit` never runs. Its one `[PAGED-READ]` dump is
tagged **`@twi-trap`** (line 192), early in the boot, even though the armed line (119) advertises
itself as *"CPU-teardown final trigger"*. At that early dump the vector page is intact and
coherent in **both** memory views:

```
[0x00000f00] -> pa=0x00000f00 val=0x7c3143a6  MEASURED(IDENTITY)
[0x00000f00] -> EMU-PAGE     val=0x7c3143a6  (68k private low-mem; NATMEM above = PPC vector page)
[0x00000f20] -> 0x7c3143a6   [0x00000f24] -> 0x38200f20   [0x00000f28] -> 0x4bfff258
```

By line 531 the fault reads table data at `0xf20`. That is a **before/after inside one boot**:
installed and correct → destroyed. It also dissolves the open item the "late install" reading
created ("who re-installs the stub between the fault and teardown?") — nobody does; there was no
teardown reading and the premise was false.

**The mechanism the same log names:** `[LOWMEM-ALIAS] SAFE context map: NATMEM_EMU 68fec000 <-
phys 00000000 (16384 B, shared)`. Guest low memory at physical 0 is mapped **shared** with the 68k
arena's low-mem view, so the 68k vector/trap region and the PPC exception vector page are **the
same bytes**. Line 460 shows a write of exactly that kind landing on one:
`[HEAVY-68K] 68k reset vectors re-seeded ... [0] 7c3143a6->00100000` — overwriting a word holding
the **stub prologue**.

**VERIFIED:** stub present at `@twi-trap` and absent at the fault, one boot; the shared
low-memory map; the `[0]` overwrite of a stub-prologue word.
**SUSPECTED, NOT measured in this boot:** that the specific writer of `0xf20` is the 68k Toolbox
trap-table fill at `0xE00 + 4*0x48`. That join comes from a *different* boot's
`[INTERP-F20-TABLE]` capture. Do not state it as measured until one boot shows both.

⚠ **A second instrument defect, worse than the one the row already records.** The row said
`NS_M18_PAGED_READ` samples at teardown and omits its phase. The truth is sharper: its **armed
line advertises a trigger that is not the one that fires**, and only the dump's own tag says
which fired. I read an `@twi-trap` dump and called it a teardown reading. An instrument that
names its trigger in the arming line and a *different* trigger in the output invites exactly this.
Filed on [#1263](https://github.com/khawkins98/NewSheep/issues/1263).

⚠ **Do not use `[HEAVY-68K] 68k reset vectors re-seeded post-PPC-vector-copy` as an ordering
oracle.** It fires unconditionally at every arena PROGRAM-trap resume (~600k/boot) and detects
nothing; *"post-PPC-vector-copy"* is static text, not a runtime observation. Its `old0`/`old4`
values are genuine `ReadMacInt32` reads and remain usable.

⚠ **Unresolved:** two agents agree a 0x3000-byte copy from `0x00f00000` plants the vector page but
disagree on the guest PC that does it (`0x0159c3b8` per the `sheepshaver_glue.cpp` comment vs a
Trampoline ELF va `0x0020f248`), and `ADDRESS-CODEX.md`'s own relocation delta maps them off by
exactly `0x3000`. **Do not cite `0x0159c3b8` until it is re-derived.** Issues [#1248](https://github.com/khawkins98/NewSheep/issues/1248), [#1263](https://github.com/khawkins98/NewSheep/issues/1263).

Date: `2026-09-10` · Boots: `13` · Instrument: `NS_M18_VECTOR_EXCURSION_TRACE` · Gate state: `NS_M18_VECTOR_CLOSE_ANY=1 (default-off, diagnostic-only; must not be promoted)` · Evidence: `newworld-boot/I1227-CLOSURE-EXPERIMENT-20260910.md`

### `1248-LOWMEM-SHARING-IS-DELIVERY-SAFE` — FALSIFIED (2026-09-10) — ROOT CAUSE NAMED, AND IT IS OURS. AltiVec-unavailable delivery is a raw architectural entry that DOES read NATMEM|0, so the 2026-06-22 NS_M18_LOWMEM_COHERENT de-risk premise no longer holds.

**Claim under test:** the de-risk premise banked on 2026-06-22 when `NS_M18_LOWMEM_COHERENT` was
made **default-ON for NewWorld** and classed **FAITHFUL** (POKE-LEDGER row 8), stated verbatim in
`SheepShaver/src/Unix/main_unix.cpp`:

> *"The NK real-mode vector page is host-seeded separately (glue NW-TRAMP) and **KDP-driven
> delivery never reads NATMEM|0**, so sharing is delivery-safe (§Q1/Q4 de-risk)."*

**FALSIFIED. This delivery does read it, and that is the root cause of the AltiVec fault.**

**The chain, with what is verified at each link:**

1. **The gate skips the private overlay.** `main_unix.cpp` builds a private `[0..LOW_WIN)` 68k
   overlay for `NATMEM_EMU` only `if (!coherent)`. Coherent is the NewWorld default, so
   `NATMEM_EMU [0..0x4000)` stays a `copy=FALSE` **mirror of `NATMEM|0`** — shared. **VERIFIED in
   source.**
2. **The shared window contains the PPC vector page**, and the code says so itself:
   `const uint64 LOW_WIN = 0x4000ULL;  // 68k low-mem page (>= the 0x3000 PPC vector extent,
   page-rounded)`. **VERIFIED in source.**
3. **The 68k Toolbox trap-table relocation lands on it.** Base lowmem `0x0E00`, entry `0x48`:
   `0x0E00 + 4*0x48 = 0x0F20` — **exactly the AltiVec-unavailable vector.** **VERIFIED
   (arithmetic).**
4. **The fault-time content matches a Toolbox table, not a stub.** `NS_M18_VECTOR_EXCURSION_TRACE`:
   `0xf20=5002d808`, `0xf24=5002d748`, `0xf28=5002d5fe` — the Toolbox source-table words in
   `ADDRESS-CODEX.md`. **VERIFIED.**
5. **The stub was there first.** `f20-chain.boot.log` `@twi-trap` dump (line 192) shows `0xf00` and
   `0xf20` holding their correct stubs; the fault (line 531) reads table data. **VERIFIED,
   before/after inside one boot.**
6. **The alias is announced at runtime:** `[LOWMEM-ALIAS] SAFE context map: NATMEM_EMU 68fec000 <-
   phys 00000000 (16384 B, shared)`. `16384 = 0x4000 = LOW_WIN`. **VERIFIED.**

**Why the premise was true when banked and false now.** §Q3 measured that all low-mem traffic at
the contested offsets was **logical-0 DR=1**, and explicitly noted there was *"no DR=0 install to
discriminate."* AltiVec-unavailable delivery is a **raw architectural entry** — `MSR[IR]=[DR]=0`,
physical `0xF20`, not logical 0. The lane that exposes it landed **2026-09-08, ~11 weeks after the
premise was banked.** This is not a careless de-risk; it is a correctly-scoped one whose scope
condition later stopped holding, and nothing was watching the condition.

**SUSPECTED, NOT VERIFIED HERE:** the specific arena store said to perform the write
(`0x68061474`, `stw r4,0(r17)`, `ea=0x00000f20`, `r4=5002d808`).

⛔ **CORRECTION (2026-09-10): that "not measured" claim was FALSE — link 7 is VERIFIED, and the boot
this row recommended is REDUNDANT.** I searched only `/Users/Shared/macemu/dumps/` and concluded "no
preserved log". The measurement is in a **tracked doc**:
`docs/archive/2026-11/newworld-boot/I1151-VECTOR-OBSERVER-AUTHENTIC-20260908.md:1000`, from the
`[INTERP-F20-TABLE]` instrument (`ppc-execute.cpp`):

```
[INTERP-F20-TABLE] boundary=PRE_ACCESS pc=68061474 op=90910000 ea=00000f20 r4=5002d808
                   r17=00000f20 r24=5000e0fa r27=fffffff2 r18=500a8ff4 r19=50000000
```

Every join checks out: `r24` is a 68k PC inside the ROM A-line/`InitTraps` band
`0x5000dfa2`–`0x5000e01a`; `r27 = 0xfffffff2` is the sign-extended `DBRA` displacement of the fill
loop; `r18 = r19 + 0xa8ed0 + 4*(0x48+1)` is the ROM source-table walk. **The writer is guest ROM
code running in the arena, and the chain is closed.** A wrong-search-scope false zero, the same
class as [#1263](https://github.com/khawkins98/NewSheep/issues/1263)/[#1264](https://github.com/khawkins98/NewSheep/issues/1264) — grep the archive, not just the dump directory.

⚠ **`NS_M18_LOWMEM_COHERENT=0` IS NOT THE A/B CONTROL.** It re-opens the S3 `[0x478]` wall and that
arm dies at sub-check-4 without ever reaching `0x500f50f4`. An arm that never reaches the site is
not a negative result about the site.

**Fix direction (design only, nothing written): split by TRANSLATION REGIME, not by world.**
Blue-world logical 0 stays shared, so row 8's original `[0x478]` win is untouched; a third base
backs `[0, 0x4000)` for real-mode (`MSR[IR]/[DR]==0`) accesses only. Default-OFF gated.

⚠ **Scope correction to this paragraph (2026-09-10):** it first said the mach primitive "is already
de-risked in `test_emu_lowmem_alias.cpp` and the `RMEMBASE` selection point already exists", which
overstates what that fixture attests. It attests the **mach primitive** (T1–T4: a `copy=FALSE`
mirror plus a named-entry overlay, diverging below a window while staying coherent above it) for a
**per-block, PC-selected** second base — the arrangement that shipped in `emit_load_mem_base`. It
attests **nothing** about an MSR-selected base, and its own header assumes the PPC vector page stays
where it is. The separate per-context precedent that *does* exist is `ns_m18_lowmem_alias` ([#290](https://github.com/khawkins98/NewSheep/issues/290)).
Full history, graveyard and the reopen: [`newworld-boot/LOWMEM-ADDRESSING-GRAVEYARD.md`](../newworld-boot/LOWMEM-ADDRESSING-GRAVEYARD.md).

**SCOPE — `heavy-finder-v0227` × VM-on × NewWorld default `NS_M18_LOWMEM_COHERENT`.** Nothing
measured about OldWorld, about the writer's identity, or about whether removing the sharing lets
the boot proceed. Issues [#1277](https://github.com/khawkins98/NewSheep/issues/1277), [#1248](https://github.com/khawkins98/NewSheep/issues/1248), [#1227](https://github.com/khawkins98/NewSheep/issues/1227) (closed), POKE-LEDGER row 8.

Date: `2026-09-10` · Boots: `1` · Instrument: `NS_M18_LOWMEM_COHERENT` · Gate state: `NS_M18_LOWMEM_COHERENT default-ON for NewWorld (POKE-LEDGER row 8); NS_M18_LOWMEM_COHERENT=0 is NOT the A/B control` · Evidence: `newworld-boot/LOWMEM-ADDRESSING-GRAVEYARD.md`


> ⚠ **SCOPED 2026-09-24 ([#1621](https://github.com/khawkins98/NewSheep/issues/1621) design check (ii), zero boots; this record is not reopened).** The
> **premise** is falsified as stated, and the **structural share** is VERIFIED from source: with the
> default-on `NS_M18_LOWMEM_COHERENT`, `ns_m18_build_natmem_emu`'s coherent branch makes
> `NATMEM_EMU[0,0x4000)` the physical page that holds the PPC vectors, and trap entry `0x48` sits at
> `0xE00 + 4*0x48 = 0xF20`, the AltiVec-unavailable vector. The same-ROM QEMU oracle does **not**
> share them (logical `0` reads the 68k vectors, physical `0` the PPC vectors; la `0108` → pa `4108`).
> The **causal** half of this heading ("root cause named") is **SUSPECTED, not VERIFIED**: the 68k
> store to `0xF20` is recorded only as a `PRE_ACCESS` boundary, not a completed store, and [#1277](https://github.com/khawkins98/NewSheep/issues/1277)'s
> own status says no causality claim follows. [#1277](https://github.com/khawkins98/NewSheep/issues/1277) owns the collision (stalled pending a
> write-authority design); the fix direction is [#1621](https://github.com/khawkins98/NewSheep/issues/1621) S1
> ([check](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5806067411)). Do not use
> `NS_M18_LOWMEM_COHERENT=0` as a control (graveyard G4).

### `S3-B1-DR-DISCRIMINATOR-CANNOT-SEPARATE` — REOPENED 2026-09-10 under Rule 1 ([#1277](https://github.com/khawkins98/NewSheep/issues/1277)). The 2026-06-22 refutation of variant b1 (a base for guest [0,0x4000) selected by translation regime) stated its own scope condition — "no DR=0 install to discriminate" — and that condition stopped holding when the raw physical vector-unavailable delivery landed on 2026-09-08. UNRESOLVED: the reopen authorises building and measuring a default-OFF regime-selected base, nothing more.

Filed under Rule 1's reopening protocol. The hypothesis being reopened is the 2026-06-22 refutation
of variant **b1** (a base for guest `[0, 0x4000)` selected by translation regime), recorded in
`docs/archive/2026-07/superpowers/plans/2026-06-22-s3-vector-reloc-task0.md` §Q3 R1.

```
REOPEN S3-B1-DR-DISCRIMINATOR-CANNOT-SEPARATE
- Prior refutation:   2026-06-22-s3-vector-reloc-task0.md §Q3 "R1 VERDICT — MSR[DR] does NOT
                      separate the collision; b1-via-DR is REFUTED". It measured that the vector-page
                      install (memcpy at 0x0159c3b8, MSR=0xd032), the 'pwpc' reader, and the 68k
                      low-mem globals are ALL the DR=1 / logical-0 view, so no DR-keyed selector can
                      tell them apart; and that the JIT did not model MSR[DR] for addressing.
- Not-ruled-out gap:  The refutation states its own scope condition in the same paragraph -- "no DR=0
                      install to discriminate" -- and the design doc names the escape hatch verbatim:
                      "b1's DR discriminator is only needed if a real DR=0 install to these offsets
                      ever appears -- none does here." The measurement therefore ruled out a DR-keyed
                      selector GIVEN a window containing no DR=0 traffic. It did not, and could not,
                      rule out the mechanism once DR=0 traffic exists.
- New instrument:     ExcVectorUnavailablePC(msr) (commit 33c8acc70, 2026-09-08) -- a delivery path
                      that vectors to raw PHYSICAL 0xF20 with MSR[IR]=[DR]=0. This differs IN KIND
                      from the 2026-06 instruments: those observed the translated install/read
                      traffic, which by construction could not contain a real-mode access. Corroborated
                      by NS_M18_VECTOR_EXCURSION_TRACE, which samples at the fault rather than at a
                      later phase.
- Overturning datum:  Two, jointly. (1) A real-mode DR=0 access to [0,0x4000) now exists and is on the
                      critical path: at fault time physical 0xF20 reads 5002d808 / 5002d748 /
                      5002d5fe -- Toolbox source-table DATA -- where f20-chain.boot.log's @twi-trap
                      dump (line 192) had shown the correct stub 7c3143a6 / 38200f20 / 4bfff258.
                      (2) The refutation's companion de-risk, quoted in this ledger's row
                      1248-LOWMEM-SHARING-IS-DELIVERY-SAFE -- "the NATMEM|0 vector page is vestigial
                      for delivery" -- is FALSIFIED by that same measurement.
```



**What this reopen does and does not authorise.** It authorises *building and measuring* a
regime-selected base, default-OFF gated, with a POKE-LEDGER row and a retirement condition. It does
**not** authorise any address-range split (**graveyard G1 — physically impossible on this host,
built and measured, issue [#42](https://github.com/khawkins98/NewSheep/issues/42)**), nor using `NS_M18_LOWMEM_COHERENT=0` as the A/B control
(**graveyard G4** — that arm dies at sub-check-4 without ever reaching `0x500f50f4`).

⚠ **KNOWN HARD OBSTACLE, omitted from this block when first filed and added the same day — the
`XLM_*` third tenant.** `[0, 0x3000)` is not two-tenant. SheepShaver's own host↔guest handshake
block lives at `0x2800..0x28C4` (`src/include/xlowmem.h`: `XLM_SIGNATURE` `0x2800`,
`XLM_KERNEL_DATA` `0x2804`, `XLM_EXEC_RETURN_OPCODE` `0x284c`), is written **host-side through the
plain NATMEM view**, and is read by guest PPC with absolute `r0`-relative loads. The load-bearing
one is patched into the ROM's `sr_init` site (`src/rom_patches.cpp`, under the literal comment
`// Skip SR/BAT/SDR init`): `*lp++ = htonl(0x80200000 + XLM_KERNEL_DATA);  // lwz r1,(pointer to
Kernel Data)`. **Code that replaces SR/BAT/SDR installation necessarily runs before translation
exists**, so a real-mode read of physical `0x2804` must observe a value the host wrote through
NATMEM. Under a regime-selected base it would read zero, and KDP becomes 0 at the first step of NK
init.

This is the same counterexample that killed the "private page for real mode" framing, and **b1 is
the same mechanism**, so it applies here in full. It is **not obviously fatal** — `XLM_*` is a
small, static, host-owned block that could simply be seeded into both views — but
`XLM_EXEC_RETURN_OPCODE` is known to be re-seeded at runtime after the NK clobbers low memory
(`sheepshaver_glue.cpp`) and consumed by the 68k arena through the EMU base, i.e. there IS runtime
churn across views. **Whether `XLM_*` can be dual-seeded without a coherence requirement is the
FIRST thing Task-0 must measure. If it cannot, b1 dies here and this reopen should be closed.**

⚠ Two further scope notes on the `sr_init` claim: the "runs in real mode" step is **INFERRED from
the code's purpose, not measured** — it must be confirmed with an instrument that samples MSR at
that PC. And `ns_m18_guest_host_addr()` (`ppc-cpu.cpp`) is the repo's only view-aware host reader
and discriminates by **address** (`ea < 0x3000`), not regime; a third view needs a third rule there
and at every caller.

⛔ **THE COST ARGUMENT IN THIS REOPEN WAS WRONG, corrected the same day by Task-0 Q3.** It said R2
is *"believed retired because `emit_shadow_base()` now tests `PPCR_MSR` per access… across all 8
guest-access emitters with no bare-`RMEMBASE` holes remaining"*, and inferred that b1 could simply
ride that check. **Both halves are false.**

- **R2 is retired, but not for that reason.** No JIT block can span an MSR change because the JIT
  cannot compile `rfi`, `mtmsr`, `mtsr`, `mtsrin` or `sc` at all — each `return false`s and ends the
  block. The per-access test is irrelevant to R2.
- **`emit_shadow_base()`'s MSR test never fires for the addresses this issue is about.** It gates on
  `ns_m18_vm_shadow_active_flag`, then `MSR[DR]`, then an **EA-interval test against the selector-56
  EA/PA union** — a main-RAM window that low memory never intersects. Every access below `0x4000`
  falls through to the `MOV X10,X19` fallback today. **There is no existing per-access low-memory
  check to ride.**

**b1 is therefore substantially larger than this reopen represented**: it must invert an existing
precedence (`NsVmEmuLowmemContains` is tested *before* the regime test in
`machine/vm_data_realm.cpp:70-75`, so DR=0 accesses to `0xF20` route to the 68k page **today**,
opposite to b1's intent) across three files, edit **two** independent JIT base selectors, and
contend with a per-block chain-inherited base whose safety is a comment rather than an enforcement.

⚠ **And b1 may not even fix [#1277](https://github.com/khawkins98/NewSheep/issues/1277).** Instruction fetch at `[0,0x3000)` is regime- and address-blind
(`jit_fetch_ptr`, and the interpreter's `vm_read_memory_4(pc())`) → NATMEM, while the data path →
NATMEM_EMU. `LOWMEM_COHERENT` makes those the same bytes today, so nothing diverges; **split them
and a private vector page written through the DATA path is not the page the guest EXECUTES after
vectoring to `0xF20`.** The fetch path does not participate in base selection at all.

⚠ **Self-referential validation trap:** `ns_m18_guest_host_addr()` is address-keyed with no regime
input and has **51 callers**, including the `NS_M18_REACH` `[0xADDR]` readers and probe memory
fields used to *validate* low-memory state — and three trap-vector *writers*. A b1 boot's
low-memory receipts are untrustworthy until that function is made regime-aware first.

**Never-run instrument that would settle the cheapest open questions:** `NS_M18_SHADOW_JIT_PROBE=1`
(`ppc-jit.cpp:3010-3040`) self-reports `never fired` vs `FIRED sample_ea=…`. Task-0 found no
evidence it has ever been run. Full hazard list:
[`newworld-boot/LOWMEM-ADDRESSING-GRAVEYARD.md`](../newworld-boot/LOWMEM-ADDRESSING-GRAVEYARD.md) §4.

**Corroborating oracle evidence (measured, not inferred), from the [#681](https://github.com/khawkins98/NewSheep/issues/681) campaign:** on real
hardware the two namespaces are distinct physical frames —
`x/4wx 0` (virtual) = `ffc10000 ffc10000 ffc049b0 ffc049b2` (68k low-mem vectors) versus
`xp/4wx 0` (physical) = `7c3143a6 7c3342a6 802100bc 7c2803a6` (PowerPC exception vectors). That
campaign's verdict — *"the guest has two namespaces and we have one, so no selector operating
inside a single namespace can ever be right"* — is the same conclusion reached here from a
different direction. ⚠ This is **corroboration of direction, not a join**: no measurement ties the
`0xF20` clobber to the `+0x4000` shear, and the shared constant alone is not evidence.

Full chronology and graveyard: [`newworld-boot/LOWMEM-ADDRESSING-GRAVEYARD.md`](../newworld-boot/LOWMEM-ADDRESSING-GRAVEYARD.md).
Issues [#1277](https://github.com/khawkins98/NewSheep/issues/1277), [#1248](https://github.com/khawkins98/NewSheep/issues/1248).

Date: `2026-09-10` · Instrument: `NS_M18_SHADOW_JIT_PROBE` · Gate state: `no gate built; XLM_* dual-seeding is the first thing Task-0 must measure` · Evidence: `newworld-boot/LOWMEM-ADDRESSING-GRAVEYARD.md`

### `1248-THE-COLLISION-IS-ONE-VECTOR` — FALSIFIED (2026-09-10) — the 68k Toolbox trap dispatch table spans 0xE00-0x15FF and overlaps SEVEN 7400 exception vectors, not one. But only ONE is consequential: this engine cannot deliver TLB-miss vectors at all (no such ExcClass; a 7400 has no software TLB-miss vectors), so the wall is two days old and self-inflicted, not a seven-vector structural crisis.

**Claim under test:** implicit throughout this campaign — that the defect is "the `0xF20` stub", a
single-vector problem admitting a single-cell repair.

**FALSIFIED.** The 68k Toolbox trap dispatch table spans **`0xE00`–`0x15FF`** (512 entries x 4 B).
On a 7400 that range covers **seven** PPC exception vectors:

| vector | name |
|---|---|
| `0x0F00` | performance monitor |
| `0x0F20` | **AltiVec unavailable** |
| `0x1000` | instruction TLB miss |
| `0x1100` | data TLB miss (load) |
| `0x1200` | data TLB miss (store) |
| `0x1300` | instruction address breakpoint |
| `0x1400` | system management interrupt |

⛔ **BUT ONLY ONE OF THEM IS CONSEQUENTIAL, AND THE "TLB-miss next" READING IS FALSE.** An earlier
version of this row said the TLB-miss vectors *"are the ones most likely to matter next"*. That is
impossible twice over: **this engine cannot deliver them** — `ExcClass` (`exc_core.h`) is
DEC/EXT/SC/PROGRAM/DSI/ISI plus the raw vector-unavailable entry, with no TLB-miss class — and **a
7400 has no software TLB-miss vectors at all**; those are 603-family (the 7400 walks page tables in
hardware).

**The reframing that actually matters:** every deliverable `ExcClass` resolves its handler from the
NanoKernel's KDP-published vector table and **never reads host `NATMEM|0`**. So **the vector page
has been shredded since June and the engine did not care — by design.** The AltiVec-unavailable
lane (`33c8acc70`, 2026-09-08) is the **first and only raw physical-vector delivery in this engine's
life**. Of the seven addresses the trap table overlaps, exactly **one** is consequential, only since
2026-09-08, and only at **three hard-coded `(pc,op)` pairs**.

The table-span fact stands and is worth keeping — any future raw delivery in `0xE00`–`0x15FF` lands
on shredded memory — but the wall this campaign chased is **two days old and self-inflicted**, not a
seven-vector structural crisis. Mitigated by `NS_M18_VECTOR_LANE=0` ([#1277](https://github.com/khawkins98/NewSheep/issues/1277), POKE-LEDGER row 126);
the architecturally honest fix is milestone-scale ([#1286](https://github.com/khawkins98/NewSheep/issues/1286)).

**VERIFIED** (arithmetic; vector numbering per MPC7400UM, which `exc_core.h`'s own comment cites).
Issues [#1277](https://github.com/khawkins98/NewSheep/issues/1277), [#1248](https://github.com/khawkins98/NewSheep/issues/1248).

Date: `2026-09-10` · Instrument: `NS_M18_VECTOR_LANE` · Gate state: `mitigated by NS_M18_VECTOR_LANE=0 (#1277, POKE-LEDGER row 126)` · Evidence: `newworld-boot/I1227-CLOSURE-EXPERIMENT-20260910.md`

### `1151-B78-ATEXIT-DISCRIMINATES-V0227-V0228` — CLOSED/REFUTED, 2 boots (2026-09-11)

**Claim under test (the premise `1151-PHOTOSHOP-V0228-B78-TRANSFERS-TO-V0227`'s refutation rests on):** *at-exit `[$0B78]` distinguishes the ROM v02.28 Photoshop VM-on outcome from the ROM v02.27 one* — that row read `[$0B78]=0x0026dc80` @atexit on v02.27 and contrasted it against "the v02.28-specific `0x0000ffff` pattern [#1198](https://github.com/khawkins98/NewSheep/issues/1198) found", treating the two as two readings of one cell.

**REFUTED, and the contrast was never like-for-like.** Two solo boots on one build (`git_head=56ba0ea2b`), same disk asset (`photoshop701-clean-benchmark-v2.dsk`, a private APFS `cp -c` clone per arm), real `StartVM` (`NS_M18_GUEST_VM_OFF=0`, the `[VM-OFF] StartVM stubbed` receipt ABSENT from both logs), `NS_M18_PAGED_READ=0x0b78:1;0x1804:1`:

| arm | ROM | guest outcome | `[$0B78]` @atexit |
|---|---|---|---|
| `newworld-e2e-v0228` | v02.28 | `error type 226` bomb at the Welcome screen | **`0x0026dc80`** |
| `heavy-finder-v0227` | v02.27 | silent Welcome-screen park, no dialog | **`0x0026dc80`** |

Identical. The authenticated `ptch 420` payload base is also identical on both arms (`0x002cd0f0`, `[VMCS] ARMED ... sources=0x002cd0f0/0x002cd0f0 agree=1`). At-exit `[$0B78]` therefore does NOT discriminate these two arms, and cannot be a health receipt: a bombed guest and a parked guest carry the same value. This is independent corroboration of `1151-STARTVM-EPILOGUE`'s existing scope note that `[$0B78]` is a worker-ENTRY receipt, now demonstrated across two DIFFERENT terminal outcomes rather than one.

**Category mismatch, verifiable from the two documents without re-running anything:** [#1198](https://github.com/khawkins98/NewSheep/issues/1198)'s `0x0000ffff` is written up as a `B78-INTERMEDIATE` — a `NS_M18_C5_PTCH` observation of a WRITE DURING bring-up (`before=ffffffff bytes=00/00/ff/ff value=0000ffff publication=UNPROVEN`) — whereas Task-0 §2 read the CELL @atexit. Those are different measurements at different times, not two readings of one thing. No claim is made here about whether [#1198](https://github.com/khawkins98/NewSheep/issues/1198)'s intermediate still occurs on v02.28; this run did not arm `NS_M18_C5_PTCH`, so that is UNMEASURED.

**SCOPE — build `git_head=56ba0ea2b` `binary_md5=9a0c43f0023243c6d68f368d87a8a4d5`, two solo boots (one per ROM arm), the Photoshop benchmark disk only, VM-on only, `sheep`/`ss-slot-boot.sh`. `rom_md5=66210b4f71df8a580eb175f52b9d0f88` (v02.27 arm).** The v02.27 arm additionally required `NS_M18_VECTOR_LANE=0`; without it that arm SIGABRTs at 2.4 s on `[VECTOR-UNAVAILABLE] pc=500f0f48` and measures nothing (the v02.28 arm never fires that lane). Nothing measured here about `+0x7838`/`+0x783a` REACH, other disks, other ROM families, VM-off, or repeated/concurrent runs. No intervention run. Issues [#1151](https://github.com/khawkins98/NewSheep/issues/1151), [#1198](https://github.com/khawkins98/NewSheep/issues/1198).

Date: `2026-09-11` · Boots: `2` · Instrument: `NS_M18_PAGED_READ` · Binary MD5: `9a0c43f0023243c6d68f368d87a8a4d5` · Gate state: `NS_M18_GUEST_VM_OFF=0 both arms; NS_M18_VECTOR_LANE=0 on the v02.27 arm` · Evidence: `docs/archive/2026-11/newworld-boot/I1151-B78-SHARED-WALL-TASK0.md`

### `1151-PHOTOSHOP-V0227-VMON-COMPLETES-CLEANLY` — CLOSED/REFUTED, 2 boots (2026-09-11)

**Claim under test:** *the ROM v02.27 x Photoshop-disk x real-VM-on boot may have "actually completed the epilogue and reached a live guest state"* — one of the two branches `1151-PHOTOSHOP-V0228-B78-TRANSFERS-TO-V0227` and its evidence doc explicitly left **UNMEASURED, not ruled out either way**.

**REFUTED.** It does not complete. Two solo boots (`heavy-finder-v0227`, `NS_M18_GUEST_VM_OFF=0` confirmed live, `NS_M18_VECTOR_LANE=0`, 150 s each) captured VNC framebuffer frames at t=20/40/70/110 s and t=25/80/140 s. Every frame is **byte-identical** (`md5=fbf78b72e8dfaebad1ffd4605d595db0`): the Mac OS 9.2 Welcome screen with no extension icons, no error dialog, no Finder. `EXPECT-MISS: [SYSV] osVersion=0x0921` and `EXPECT-MISS: [READY]`; the process ran to its full timeout rather than exiting. The guest parks at the Welcome screen indefinitely.

**Why the prior "no crash" reading could not have decided this:** the earlier pass grepped `boot.log` for `SysError`/`bomb`/`226`/`EXC-NK] FATAL` and found none, and correctly self-tagged that as SUSPECTED because it was a text-log absence rather than a display check. Measured on the v02.28 arm of the same campaign: a guest `error type 226` bomb emits **ZERO** host-log text — no `SysError`, no `FATAL`, no `SIGSEGV`. A text grep is structurally incapable of separating "no crash dialog" from "a crash dialog we cannot see". The v02.27 conclusion (no 226) happens to be correct and is now VERIFIED by framebuffer capture; the evidence originally cited for it was not capable of supporting it.

**This closes one of the two open branches, not both.** Whether this park is the SAME already-tracked stall as `1151-STARTVM-EPILOGUE` (worker stalling one instruction past `+0x7838`, epilogue never dispatching) remains **UNMEASURED**: no `NS_M18_REACH` pass was armed on `+0x7838`/`+0x783a`. The purpose-built landmark (`NS_M18_SELECTOR12_NORMALIZE`, `event_id=resume-783a`) armed and authenticated on this arm but reported `closed=0 overflow=1` with `tail=4096/4096 tail_overflow=203381291` — and `tail_add()` returns BEFORE calling `landmark()` once the ring is full, so no landmark at all is recorded after overflow. **`closed=0` under `overflow=1` is not evidence of absence** and is not read as such here.

**SCOPE — build `git_head=56ba0ea2b` `binary_md5=9a0c43f0023243c6d68f368d87a8a4d5`, `rom_md5=66210b4f71df8a580eb175f52b9d0f88`, `heavy-finder-v0227` x VM-ON x `photoshop701-clean-benchmark-v2.dsk` (private `cp -c` clone per run) x 150 s x 2 solo boots.** Prefs differ from the built-in slot template by exactly one added key (`vncserver true`) — without it that arm has no display surface and this measurement is impossible. Nothing measured about other disks, ROM families, VM-off, or `+0x783a`. No intervention run. Issues [#1151](https://github.com/khawkins98/NewSheep/issues/1151), [#1198](https://github.com/khawkins98/NewSheep/issues/1198).

Date: `2026-09-11` · Boots: `2` · Instrument: `NS_M18_SELECTOR12_NORMALIZE` · Binary MD5: `9a0c43f0023243c6d68f368d87a8a4d5` · Gate state: `NS_M18_GUEST_VM_OFF=0 NS_M18_VECTOR_LANE=0 NS_M18_SELECTOR12_NORMALIZE=1 NS_M18_VM_POSTPUBLISH_RECEIPT=1 NS_M18_VM_CS_BRACKET=1` · Evidence: `docs/archive/2026-11/newworld-boot/I1151-B78-SHARED-WALL-TASK0.md`

### `1151-ORACLE-REACHES-B78-STATE3-AND-BOOTS` — SUPPORTED-AS-SCOPED, 1 oracle boot + 2 SheepShaver arms (2026-09-11; scoped same day by [#1298](https://github.com/khawkins98/NewSheep/issues/1298)'s red team -- the divergence is not the publication store itself, but 'downstream of a CORRECT publication' is OPEN)

**Claim under test:** *our NewWorld VM-on failure lies at or before the `VMGlobals` publication — i.e. `[$0B78]` reaching state 3 (a heap pointer, the `+0x741e move.l a4,$B78` longword store) is the thing our arms fail to do properly, and is therefore diagnostic of the wall.*

> ⛔ **SCOPED IN PLACE 2026-09-11 by [#1298](https://github.com/khawkins98/NewSheep/issues/1298)'s red team, before you read the row.** This row's original text said the result *"moves the wall DOWNSTREAM"* and quoted the two engines' raw `[$0B78]` heap values side by side. **Both are corrected below.** (i) State 3 certifies only that the `+0x741e` longword store **EXECUTED** — not that the globals block is well-formed; `VMGlobals+0xDC` is separately recorded as zeroed/empty on our path. So the defensible statement is **"the divergence is not the publication store itself; whether it is downstream of a CORRECT publication is OPEN"**, not "the wall is downstream of publication". (ii) `SheepShaver/docs/DIAGNOSTICS.md:753` — *"QEMU run-local heap addresses are never emitted or compared"* — forbids the cross-engine value comparison the original text performed, so the raw values are struck and **only the typed predicate (heap pointer ⇒ state 3)** is citable. This row is not migrated (absent from `docs/ledger-migration.json`, checked), so the correction is applied here rather than as a superseding row. The **measurements are untouched**; only the inference and the emitted values change.

**SUPPORTED in the direction that matters, and the direction is narrower than first stated.** A behavioral oracle reaches the SAME state and then keeps going. QEMU `mac99` booting `photoshop701-clean-benchmark-v2.dsk` on its **own System Folder ROM** (`QEMU_DISK_IMAGE`, `snapshot=on`, source never written) reaches a **settled Finder** — screendump retained — whose `[$0B78]` satisfies the **heap-pointer predicate: state 3, VM up**, per the three-state semantics VERIFIED against Apple ROM source in `docs/newworld-boot/addresses.tsv` row `0x00000b78` (`GetReal.a:81`, `MemoryMgrPriv.a:134`).

Our two VM-on arms on that same disk asset also reach state 3 — the same @atexit heap-pointer predicate on BOTH — and then **bomb** (v02.28, `error type 226` at the Welcome screen by 8 s) or **park** (v02.27, silent Welcome screen to timeout). The canonical [#1151](https://github.com/khawkins98/NewSheep/issues/1151) VM-on park reaches state 3 as well (already recorded on that row).

**Therefore state 3 is necessary-but-not-sufficient and is NOT diagnostic of the wall: a booted guest, a bombed guest and a parked guest all carry a heap-pointer `[$0B78]`.** ⛔ **What follows from that, and no more: the divergence is not the publication store itself. Whether it is downstream of a CORRECT publication is OPEN** — state 3 is a store-executed receipt, and a store can execute over a block that is not well-formed. The result is therefore **CONSISTENT WITH** `1151-STARTVM-EPILOGUE`'s localization (worker stalling one instruction past the `+0x7838` success-flag write, epilogue never dispatching) without **CONFIRMING** it; nothing here measured `+0x7838`/`+0x783a` on either side. This is the first matched-disk oracle counterpart for that row.

**⚠ TOOL TRAP, and it produced a false result in this very investigation before being caught.** On QEMU, 68k low memory is NOT identity-mapped: monitor `xp` (physical) returns **`0x00000000`** for `0xb78` even while Mac OS holds a value there, and even `x` (virtual) samples intermittently return 0. (★ 2026-09-11: `docs/planning/newsheep/ORACLE-STRATEGY.md:69-70` records a **measured** contributor — samples taken while the guest is MMU-off, `MSR & 0x30 == 0`, read zeros or garbage; 4 of 121 samples on a 9.0.4 run. `SheepShaver/tools/qemu_oracle/qemu-boot-ladder.py` already filters those.) A first pass here read `xp`, got `0x00000000`, and briefly concluded the healthy value was zero — i.e. that the three-state polarity was backwards. That conclusion was WRONG and is retracted. The measurement standard applied for the predicate reported above: monitor `x` (virtual), **two consecutive agreeing samples**, plus a positive liveness control in the SAME run (`Ticks` `$16A` advancing `0x2b48` -> `0x2c11`, +201 ticks over 3.35 s = 60 Hz).

**Corroboration, independent of the cell:** the oracle's Finder reports **885.1 MB** free on the volume where our VM-OFF arm reports **1.37 GB** for the same folder and the same 15 items — a ~485 MB delta against QEMU's `-m 512`, the shape of a VM backing store that only exists if VM actually started.

**SCOPE — QEMU `mac99`, `qemu-system-ppc` 11.0.2, `-m 512`, `photoshop701-clean-benchmark-v2.dsk` read-only with `snapshot=on`, booted on its own System Folder ROM: `ROM=from-disk`, `ss_delta=unverified`, and that ROM was NOT classified with `rom_variant_classifier.py`, so it is not pinned to a family.** One oracle boot. OpenBIOS is not Apple Open Firmware and device addresses differ. **NOT measured:** that the oracle and our arms reach state 3 by the same path or at the same boot stage; where after publication they diverge; `+0x7838`/`+0x783a` REACH on either side; any landmark trajectory diff (no `oracle.traj.jsonl` was captured). No intervention run. No code changed. Issues [#1151](https://github.com/khawkins98/NewSheep/issues/1151), [#1198](https://github.com/khawkins98/NewSheep/issues/1198).

Date: `2026-09-11` · Boots: `1` · Instrument: `NS_M18_PAGED_READ` · Binary MD5: `9a0c43f0023243c6d68f368d87a8a4d5` · Gate state: `oracle: none (authentic ROM). SheepShaver arms: NS_M18_GUEST_VM_OFF=0` · Evidence: `docs/archive/2026-11/newworld-boot/I1151-B78-SHARED-WALL-TASK0.md`

### `1298-ORACLE-UNDERUSED-AND-DISPLAY-NEGLECTED` — FALSIFIED as stated (4 counts + a truncated central exhibit); three small survivors, one of them un-retro-fixable

**Claim under test ([#1298](https://github.com/khawkins98/NewSheep/issues/1298)'s founding premise, in its own words):** *the [#1151](https://github.com/khawkins98/NewSheep/issues/1151) VM-on campaign "built a differential oracle and then investigated symptomatically anyway" and shipped its results with "no display check" — so oracle-first and framebuffer evidence are missing method that must be added.*

**FALSIFIED as stated, on four independent counts, each re-read at its source by the issue's own red team and re-verified by the coordinator.**

1. **The oracle is not under-used in this campaign.** **111 of 215 top-level `.md` files (127 of 318 recursively)** files under `docs/newworld-boot/` reference QEMU.
2. **A purpose-built oracle observer already exists for this exact receipt.** `NS_QEMU_PTCH420_VM_OBSERVER=1` is documented at `SheepShaver/docs/DIAGNOSTICS.md:753` for the `ptch 420` VM receipt [#1298](https://github.com/khawkins98/NewSheep/issues/1298) says was never checked against an oracle, and `docs/archive/2026-11/planning/newsheep/2026-09-01-1151-vm-semantic-oracle.md` predates the issue by ten days.
3. **Display evidence already exists.** `SheepShaver/tools/core/ss-visual-capture.py` boots through the slot protocol with VNC and hashes a timed frame series; `docs/archive/2026-11/newworld-boot/I1151-PARK-VISUAL-EVIDENCE.md` is a **10-boot / 114-frame** study that had already banked the menu-bar-clock frame drift [#1298](https://github.com/khawkins98/NewSheep/issues/1298) presented as a new finding.
4. **⚠ And the prescription may be wrong where it was aimed.** `docs/planning/newsheep/ORACLE-STRATEGY.md:18` rates the QEMU oracle **UNRELIABLE** at the `CFM / NameRegistry / driver-load / mount / System-load` altitude and `:40` rules that at that altitude, when a QEMU reading and a HEAVY gate disagree, **the gate wins**. `ptch 420` VM bring-up sits at or above that line. Making oracle-first an enforced gate would have institutionalized a method this repo had already judged unreliable exactly where [#1298](https://github.com/khawkins98/NewSheep/issues/1298) pointed it. That thread (T4) is **CUT**.

**⛔ ALSO FALSIFIED: the issue's central exhibit is a truncation.** [#1298](https://github.com/khawkins98/NewSheep/issues/1298) quoted *"Steps 2-3 (naming the live writer, QEMU-oracle fidelity check) were correctly not run"* as evidence of skipped discipline. The full sentence (ledger row `1151-PHOTOSHOP-V0228-B78-TRANSFERS-TO-V0227`) continues: *"Per the **pre-registered decision rule** ... they would have tested a symptom that does not reproduce on this pairing."* A pre-registered kill-switch fired on a falsified premise. That is the discipline working. "The rule is written in three places and skipped in practice" is **WITHDRAWN**.

**WHAT SURVIVES — three small, measured items, and the scope is stated honestly rather than as a rescue of the premise.**

(a) `SheepShaver/tools/core/ss-visual-capture.py` hashes **whole frames with no region support**. Measured counterexample: two oracle boots of the same disk reaching the same settled Finder hashed differently on the **menu-bar clock alone** (`5:35 AM` vs `4:43 AM`), nothing else in the frame moving. A one-argument gap, real, and the only concrete deliverable [#1298](https://github.com/khawkins98/NewSheep/issues/1298) has left.

(b) **The `226` grep is broken in BOTH directions.** `grep -a -c -E 'SysError|FATAL|SIGSEGV|bomb|226'` over `20260911-000127.788.boot.log` returns 1, not 0 — the hit is `[GUEST-CLOCK] ... ticks=2264`, i.e. `226` matched inside a tick counter (false positive). It also misses every real bomb, because a guest `error type 226` emits **zero** host-log text (VERIFIED: frame `armG-t20.png` renders the bomb while that run's host log carries none). Anchoring the numeral (`(^|[^0-9])226([^0-9]|$)`) returns 0.

(c) **`EXC-NK] FATAL == 0` was the SOLE admission criterion in three PREREG files**, so bombed boots were admissible into three datasets. **⛔ This one CANNOT be retro-fixed: those runs are gone.** No re-audit can recover whether any admitted boot was in fact a bomb. **The honest outcome is a scope caveat recorded against those three datasets, NOT a revalidation** — and specifically not a claim that the datasets were checked and found clean, which no available evidence could support.

**NOT MEASURED / NOT CLAIMED.** That the campaign's oracle usage was *sufficient* or *well-aimed* — only that it was not absent, which is the claim [#1298](https://github.com/khawkins98/NewSheep/issues/1298) made. That any specific banked finding is wrong because of (c). That (a) or (b) changed any conclusion already in the corpus; neither has been applied retroactively. No boot was run for this row: it is an adjudication over tracked repo state and preserved evidence. Issue [#1298](https://github.com/khawkins98/NewSheep/issues/1298); red-team record and rev-2 amendments in `docs/superpowers/plans/2026-09-11-1298-oracle-first-task0.md`.

Date: `2026-09-11` · Boots: `0` · Binary MD5: `9a0c43f0023243c6d68f368d87a8a4d5` · Gate state: `no boot; adjudication over tracked repo state (docs/newworld-boot/, ORACLE-STRATEGY.md, DIAGNOSTICS.md) and the preserved i1298-evidence-20260911 logs/frames` · Evidence: `superpowers/plans/2026-09-11-1298-oracle-first-task0.md`

### `1300-VM-WALL-IS-AN-AGGREGATE-OF-PARTLY-EMULATED-PILLARS` — NOT SUPPORTED AS STATED, offline census 0 boots (2026-09-11) — both the pillars framing and its single-cause complement refused; the ONLY-VIA-VM set reframed as things never READ

**Claim under test ([#1300](https://github.com/khawkins98/NewSheep/issues/1300) Thread B, pre-registered):** *the VM wall is an aggregate of several **partly-emulated** subsystems that `ptch 420` bring-up is simply the first workload to exercise at once.*

**NOT SUPPORTED AS STATED — and its complement is not vindicated either.** An 18-row offline census (0 boots) over source, the `make` gate graph and the corpus returns **VALIDATED-INDEPENDENTLY 9 / ONLY-VIA-VM 7 / UNKNOWN 2**.

**The split is STRUCTURAL, not statistical — it is the host/guest seam.** Every pillar on OUR side carries a named non-VM gate: paged MMU + DSI/ISI (`test_paged_mmu(_live)`, `test_guest_*_mmu(_live)`, plus the data/instruction MMU vector lanes inside `make test-jit`), exception delivery (`test-exc-vectors`), Mixed Mode (`test_mixedmode_return_route`), low-mem aliasing (`test_emu_lowmem_alias`, `make test-vector-unavailable` [amended 2026-11-27: that target was retired by [#3373](https://github.com/khawkins98/NewSheep/issues/3373) with the research lane's fixtures; the pillar is now covered by `test_emu_lowmem_alias` plus the pure research-plan unit `test_vector_unavailable` in the machine suite, see [VECTOR-LANE-COMPATIBILITY](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/VECTOR-LANE-COMPATIBILITY.md#fixture-dispositions-2210-step-2)] [amended again 2026-11-27, #2210 step 3: `test_vector_unavailable` was deleted with the research runtime, so `test_emu_lowmem_alias` alone remains]), RAMBase/phys-0 (`test_natmem_logical_alias`), the ATA substrate, NK init (`test-nw-init`). Every pillar on the GUEST side is ONLY-VIA-VM **by construction** and admits no independent test at all, because it is `ptch` 420's own code: the `$0CF0` services vtable (UNREAD; 23 slots, 93 call sites, 8 on the `StartVM` success path, and every slot but two called with NO NULL check), the File Mapping API semantics (its guest-native probe at `SheepShaver/tools/guest-file-mapping-probe/` gates itself on `Gestalt('vm  ')` bit 0, so it is VM-dependent by design), the `$AA81` handler body, the backing-store builder at `+0x701e` (evidence is DISASSEMBLY ONLY — `VMGlobals+$87` has never been read back), the `$FE06` VM selector set, and the Gestalt publication.

**So the partly-emulated subsystems are exactly the ones that ARE gated.** Single-root-cause hunting is separately not vindicated: **P5 low-memory coherence is independently validated AND independently KNOWN-BROKEN with no VM present** (row `1248-LOWMEM-SHARING-IS-DELIVERY-SAFE`).

★ **THE REFRAME:** the ONLY-VIA-VM set is not a list of *suspects*, it is **a list of things we have never READ**.

**Ranked first move:** read the `$0CF0` 23 slots — `NS_M18_PAGED_READ <value>:0x94`, a recipe already written in `addresses.tsv` and **never run**. Then `VMGlobals+$87` read-back, then `Gestalt('flmp')/('vm  ')` on the failing arm (a shipped instrument, already adjudicated best value-per-second, still unrun).

**⚠ COLLATERAL GATE-QUALITY FINDINGS, both coordinator-verified:** (1) the `test-c5-*` / `test-vm-activation-ledger` / `test-nw-vm-range-adapter` / `test_file_mapping_gestalt_observer` family is **SOURCE-SHAPE TEXT ASSERTION over `ppc-cpu.cpp`, not behaviour** — `test_vm_activation_ledger_source.py:4` does `.read_text()` and asserts on exact substrings including embedded whitespace, so it passes regardless of what the code does and would fail on a semantically identical reformat — and **two of them sit inside `test-all-offline`**. Counting that gate green as pillar validation is wrong. (2) `make -C SheepShaver/src/machine test` (~75 units, `CONTRIBUTING.md:160`) is **NOT** part of `test-all-offline`, which invokes only five individual machine binaries — the largest body of real pillar evidence is outside the default offline gate.

**⚠ `addresses.tsv`'s provenance column is NOT a validation verdict:** the `0x00000cf0` row reads `independent / INDEPENDENT` *and* `UNREAD (#1151)` simultaneously. That column records where the address came from, not whether its contents were ever observed; misreading it inverts the P1 verdict.

**SCOPE — offline census, ZERO boots, no instrument armed.** Verdicts are over source, the `make` gate graph and tracked docs; no runtime behaviour was measured by this row. A `VALIDATED-INDEPENDENTLY` verdict means a non-VM test EXISTS and is named — not that the pillar is correct (P5 is proof of the difference). Issues [#1300](https://github.com/khawkins98/NewSheep/issues/1300), [#1151](https://github.com/khawkins98/NewSheep/issues/1151).

Date: `2026-09-11` · Boots: `0` · Evidence: `docs/archive/2026-11/newworld-boot/I1300-PILLAR-CENSUS.md`

### `1300-V0228-PAGE-COORD-REFUSED` — CONFIRMED, 2 solo boots one-axis (2026-09-11) — the v02.28 bomb is our missing recipe row, not ROM behaviour

**Claim under test:** *on `photoshop701-clean-benchmark-v2.dsk` with VM on, the v02.27-vs-v02.28 divergence is a ROM behaviour difference.*

**REFUTED — the divergence is OURS.** `ns_m18_patch_vm_page_coord()` (`SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp`, the `NwVmPageCoordRecipeFor()` family switch) carries measured page-coordination recipes for **v02.24 and v02.27 only**. v02.28 resolves to `NW_VM_PAGE_COORD_FAMILY_NONE`, the function prints `[NW-VM-PAGE-COORD] REFUSED: no measured page-coordination window recipe for the admitted NanoKernel family (v02.24=0 v02.27=0)` and **returns before installing the copied-NK seams** (verified at the `return;` immediately after that fprintf). `[NW-VM-SHADOW]` therefore never publishes, the guest runs VM bring-up against an uncoordinated NanoKernel, and bombs with `error type 226`. **A missing row in OUR table, not the ROM.**

**One-axis pair (2 serial boots, `diag/1300-pillars` base `3a339770e`, 2026-09-11):** `newworld-e2e-v0228` (`rom_md5 d69b40cf…`) -> REFUSED, `[NW-VM-SHADOW] INSTALLED` count **0**, bomb frame `1a71bd00887b0638925393e9b6370518` by t=15 s, evidence `/Users/Shared/macemu/dumps/i1300-evidence-20260911/t1a-v0228-20260911-083445.2152.boot.log` (preserved; the slot rundir is reaped). `newworld-e2e` (`rom_md5 66210b4f…`) -> seams installed at `00f18a24/00f18a40/00f18a50/00f18ac8/00f18f60`, shadow **2** `hash=dba3a1f4`, clean-Welcome park t015-t085, evidence `/Users/Shared/macemu/dumps/i1300-evidence-20260911/t1b-v0227-20260911-084603.48130.boot.log` (preserved). `--print-resolved` identical but for label/expect/assets/prefs; the two prefs differ in **exactly two lines** (`rom`, `cdrom`); env identical (`NS_M18_GUEST_VM_OFF=0 NS_M18_VECTOR_LANE=0`). Boot 2's `hash=dba3a1f4` reproduces the v02.27 shadow across a different profile lineage.

**SCOPE — says NOTHING about the v02.27 VM-on park.** That arm publishes its shadow and parks anyway; the [#1151](https://github.com/khawkins98/NewSheep/issues/1151) wall is untouched. It does **NOT** predict that adding a measured v02.28 row reaches Finder — [#1165](https://github.com/khawkins98/NewSheep/issues/1165) is the precedent for such a row landing on the same park. Widening the gate without measured header rows is forbidden by the function's own header. n=1 per arm on the one-axis pair. Issues [#1300](https://github.com/khawkins98/NewSheep/issues/1300), [#1151](https://github.com/khawkins98/NewSheep/issues/1151).

Date: `2026-09-11` · Boots: `2` · Binary MD5: `9a0c43f0023243c6d68f368d87a8a4d5` · Gate state: `NS_M18_GUEST_VM_OFF=0 NS_M18_VECTOR_LANE=0, both arms` · Evidence: `docs/archive/2026-11/newworld-boot/I1300-V0228-PAGE-COORD-DIVERGENCE.md`

### `1300-I1299-VMON-PAIR-METHOD-CORRECTIONS` — FALSIFIED, both halves (2026-09-11) — [#1299](https://github.com/khawkins98/NewSheep/issues/1299)'s VM-on pair was five-axis, and its two frame hashes are one screen with and without the bomb dialog

**Claim under test:** *[#1299](https://github.com/khawkins98/NewSheep/issues/1299)'s two VM-on arms were a one-axis ROM comparison on one disk, and their frame hashes recorded two distinct terminal states.* **BOTH HALVES FALSIFIED.**

**(a) The pair was CONFOUNDED.** `newworld-e2e-v0228` vs `heavy-finder-v0227` also differ in **Trampoline source** (94,216 B extracted from ROM vs a 94,144 B staged ELF), **mousebus** (adb vs usb), **clipboard**, **attached CD**, and **prefs template** — five axes, not one. This is exactly checklist item 1 of `BOOT-PAIRING-MATRIX.md` ("Is there a control cell?"). The conclusion survived only because the divergence is read off a log line that names the ROM family as its own cause. [#1300](https://github.com/khawkins98/NewSheep/issues/1300) re-ran it one-axis (`newworld-e2e-v0228` vs `newworld-e2e`) and the result held — see `1300-V0228-PAGE-COORD-REFUSED`.

**(b) The two frame hashes are the SAME SCREEN.** `fbf78b72e8dfaebad1ffd4605d595db0` is the **clean Welcome screen**; `1a71bd00887b0638925393e9b6370518` is that same screen **plus the bomb dialog**. The v02.28 arm emits **both** (`t008` clean, `t015`+ bomb), so it passes through the exact screen the v02.27 arm parks on. **Corollary with teeth: a single early frame at `fbf78b72…` CANNOT distinguish "parked" from "about to bomb".** Any determinism or taxonomy claim keyed on that hash must state its capture time. This is the concrete form of the [#1298](https://github.com/khawkins98/NewSheep/issues/1298) ADVERSARY's "frame hash is a saturating sensor" objection, which was upheld.

**(c) "bomb by 8 s" is a BOUND, not a constant** — an independent run placed it between t=8 and t=15 s.

**SCOPE** — corrects method and sensor interpretation for the [#1299](https://github.com/khawkins98/NewSheep/issues/1299) arms only; the measured outcomes (v02.28 bombs, v02.27 parks, VM-off reaches Finder) are unaffected. Issues [#1300](https://github.com/khawkins98/NewSheep/issues/1300), [#1299](https://github.com/khawkins98/NewSheep/issues/1299), [#1151](https://github.com/khawkins98/NewSheep/issues/1151).

Date: `2026-09-11` · Boots: `2` · Binary MD5: `9a0c43f0023243c6d68f368d87a8a4d5` · Evidence: `docs/archive/2026-11/newworld-boot/I1300-V0228-PAGE-COORD-DIVERGENCE.md`

### `1300-CF0-NO-NULL-ON-SUCCESS-PATH` — CONFIRMED NEGATIVE, 3 boots (2026-09-11) - the $0CF0 vtable is fully populated; no NULL-without-NULL-check defect on the StartVM success path

**Claim under test ([#1300](https://github.com/khawkins98/NewSheep/issues/1300) Thread D, the pillar census's ranked first move):** *a NULL slot in the `$0CF0` VM services vtable, called without a NULL check, is a concrete defect on the `StartVM` success path.*

**NOT PRESENT. A decisive negative.** `[$0CF0] = 0x002687c0`. All **23 defined slots are non-NULL**, and all **eight `StartVM` success-path slots** (`+0x18 +0x4c +0x54 +0x6c +0x70 +0x78 +0x7c +0x80`) are non-NULL. The six NULL words in the 37-word window (`+0x38 +0x3c +0x68 +0x88 +0x8c +0x90`) are all offsets `ptch` 420 never references.

**Measurement quality.** All 37 words returned `MEASURED(IDENTITY)` — no `TRANSLATE-FAIL`, so the NULLs are measured NULLs, not ambiguous zeros. Pointer stable `0x002687c0` on **3/3 boots** across three separate clones; slot words byte-identical between boots 2 and 3. The `@twi-trap` dump is a decoy reading `0x00000000` pre-publication; the values above are `@atexit`.

**Three independent alignment confirmations** — an off-by-one word would have invalidated the whole table: (1) our own long-standing observer logs `[NW-VM-PROVIDER-PAGE] INSTALLED services=002687c0 provider=002d4dae` in the same boot, landing on both `[$0CF0]` and `+0x4c`; (2) `+0x40 = 0x002cd7c6` = base + `0x6d6`; (3) `+0x48 = 0x002d2086` = base + `0x4f96` — two *different* documented offsets solving to the same payload base `0x002cd0f0` already on record.

**Bonus, in scope and MEASURED:** `+0x40` and `+0x48` carrying precisely the engine's own fallbacks proves both were NULL at publication and the default-if-NULL writes at `+0x7460`/`+0x746e` ran and filled them. **The two slots the engine guards were the two that needed guarding, and the guard worked.**

**SCOPE — v02.27 VM-ON on the photoshop medium only, 3 boots.** ⚠ **Non-NULL is NOT validity.** No slot target was disassembled or executed. This rules out `jsr 0`; it does **NOT** rule out a silent `moveq #0,d0; rts` stub, and it does **NOT** close `I1151-PTCH420-FACILITIES-AUDIT.md` hazard #2 on non-`+0x4c` slots. Meanings, writers and target sanity are follow-ups, deliberately out of this thread's bound. Issues [#1300](https://github.com/khawkins98/NewSheep/issues/1300), [#1151](https://github.com/khawkins98/NewSheep/issues/1151).

Date: `2026-09-11` · Boots: `3` · Instrument: `NS_M18_PAGED_READ` · Binary MD5: `9a0c43f0023243c6d68f368d87a8a4d5` · Gate state: `NS_M18_GUEST_VM_OFF=0 NS_M18_VECTOR_LANE=0` · Evidence: `docs/archive/2026-11/newworld-boot/I1300-CF0-SLOT-READ.md`

### `1300-PAGED-READ-RECIPE-WAS-NEVER-RUN` — FALSIFIED (2026-09-11) - the recorded recipe was wrong in two independent ways and had never been executed

**Claim under test:** *the `NS_M18_PAGED_READ <value>:0x94` recipe recorded on `addresses.tsv`'s `0x00000cf0` row was usable.* **FALSIFIED — it was wrong twice, and had never been run.**

**(1) The length is DECIMAL WORDS.** `ns_m18_paged_read_emit()` in `ppc-cpu.cpp` parses it with `atoi(colon + 1)` and clamps `len < 1` to 1. `atoi("0x94")` is **0**, so the recipe would have dumped **ONE word** — and printed a normal-looking `[PAGED-READ]` block while doing it. `0x94` bytes is **37 words**. The address half of the same spec IS hex (`strtoul(..., 16)`), which is how the two bases got mixed. `ss-slot-boot.sh` already prints "len is DECIMAL words" as a launch tip.

**(2) Even with the right length it could not reach the slots.** `[$0CF0]` holds a **pointer**; a single-stage read of the cell can never dump the vtable. It needs two stages: read the cell, then read `<pointer>:37`.

**Neither was noticed because the recipe was never executed** — it was written from the parser's signature rather than from an invocation. Corrected in place to the two-stage decimal-words form, and that row's `UNREAD (#1151)` flipped to `READ 2026-09-11 (#1300)`.

★ **The transferable lesson: a recipe recorded but never run carries no more evidence than a guess, while reading as authoritative.** Its failure mode here was not an error message — it was a plausible one-word dump. Issues [#1300](https://github.com/khawkins98/NewSheep/issues/1300), [#1151](https://github.com/khawkins98/NewSheep/issues/1151).

Date: `2026-09-11` · Boots: `3` · Instrument: `NS_M18_PAGED_READ` · Binary MD5: `9a0c43f0023243c6d68f368d87a8a4d5` · Evidence: `docs/archive/2026-11/newworld-boot/I1300-CF0-SLOT-READ.md`

### `1300-CF0-SLOTS-NOT-STUB-SHAPED` — CONFIRMED NEGATIVE, 1 boot (2026-09-11) - no success-path slot is stub-shaped; the silent-success hazard relocates to our own $FE06 selectors 8/21/23 ⛔ RETRACTED IN PART 2026-09-11: the "relocates to our own $FE06 selectors 8/21/23" half is FALSE (the $FE06 dispatch is the GUEST NanoKernel's, not ours, and our six patch sites are selector-0/17 exclusive) — see 1300-FE06-PATCH-SITES-EXCLUSIVE; what survives is effect-coupling via SHADOW_PUBLISH, not control flow. The stub-shape negative itself stands.

**Claim under test (Thread D's own stated limit):** *a `$0CF0` success-path slot may point at a silent stub — `moveq #0,d0; rts` — which in a pointer dump is indistinguishable from a working service.*

**NOT PRESENT. A second decisive negative.** Zero occurrences of `moveq #0,d0; rts`, `clr.l d0; rts`, or a bare entry `rts` across all eight `StartVM` success-path bodies. Every body's first instruction is an argument fetch, a prologue, or an address load.

| slot | target | insns | classification |
|---|---|---|---|
| `+0x18` | `0x002d51e2` | 5 | `$FE06` selector veneer, selector **8** |
| `+0x4c` | `0x002d4dae` | 34 | REAL BODY - `link`/`movem`, 2x `jsr`, loop back-edge |
| `+0x54` | `0x002d4e16` | 29 | REAL BODY - `link`/`movem`, `mulu.l`/`muls.l`, nested loops |
| `+0x6c` | `0x002d52ea` | 6 | `$FE06` selector veneer, selector **21** |
| `+0x70` | `0x002d51fa` | 6 | `$FE06` selector veneer, selector **23** |
| `+0x78` | `0x002d4fb8` | 3 | SETTER - `move.l $4(a7),(a0)`; sets no return register |
| `+0x7c` | `0x002d4fc6` | 3 | CONSTANT ACCESSOR - returns a non-zero pointer, not `noErr` |
| `+0x80` | `0x002d52fc` | 16 | REAL BODY - installs 3 exception vectors via `movec vbr` + `fe05` |



⛔ **RETRACTED 2026-09-11 — THE "RELOCATED TO OUR SIDE" PARAGRAPH BELOW IS FALSE TWICE OVER; the table above and the stub-shape negative STAND.** **(a) The dispatch is not ours.** `0xfe06 < M68K_EMUL_BREAK (0xfe43)`, so `try_fline_emulop_bridge()` (`SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp:2201`, early return at `:2301`) returns 0 and never handles `$FE06`; there is **no selector switch anywhere in our source**. The DR emulator is the **guest ROM's** PowerPC code that our JIT merely runs (`I1151-PTCH420-FACILITIES-AUDIT.md` §2: *"We execute no 68k instructions at all."*), and `$FE06` routes to the guest NanoKernel VMDispatch at `0x00f18640`. **(b) Our patches are not on those paths either.** An offline decode of the guest's own 26-entry dispatch table returns **EXCLUSIVE**: all six of our EMUL_OP patch sites are reachable from selector **0** only (5 words) or selector **17** only (1 word); selectors 8/21/23 reach none (`1300-FE06-PATCH-SITES-EXCLUSIVE`, `docs/archive/2026-11/newworld-boot/I1300-FE06-PATCH-SCOPE.md`). ★ **WHAT REPLACES IT — and it is not "nothing of ours is involved": PC-EXCLUSIVE IS NOT EFFECT-EXCLUSIVE.** `PPC_OP_NW_VM_SHADOW_PUBLISH` is the one patch site installed **even when `RAMBase == 0`**, and its handler does more than reproduce the `stw`: it calls `ns_m18_vm_shadow_publish()` and `ns_nw_vm_provider_page_install()` and `abort()`s on refusal, i.e. it changes **globally visible mapping state**. Selectors 8/21/23 never execute that word, but they can **observe its effects**. Also surviving: the `REFUSED` arms are **fail-open** — `[NW-VM-LOOKUP-COORD] REFUSED … original srwi preserved` (`sheepshaver_glue.cpp:2008-2009`) lets the guest proceed with un-normalised, RAMBase-biased coordinates on a shape mismatch, which is itself a "succeeds without doing the work" shape. ⚠ The exclusivity verdict holds only **up to LR-indirect callbacks** (nine statically unresolvable `blrl` sites) and **v02.24 was not re-derived** (SUSPECTED word-identical at a uniform `-0xc14`).

⛔ **SUPERSEDED PARAGRAPH, KEPT VERBATIM (do not cite it):** ★★ **THE HAZARD IS NOT CLOSED - IT IS RELOCATED TO OUR SIDE, AND THAT IS THE ACTIONABLE FINDING.** Three of the eight (`+0x18`, `+0x6c`, `+0x70`) do no work themselves. They marshal stack arguments and delegate **100% of behaviour** to `$FE06` selectors **8/21/23**, which are dispatched by **OUR** DR opcode table. Coordinator-verified from the raw bytes at `+0x18`: `206f 0004` / `226f 0008` / `7008` / `fe06` / `4e75` - the `moveq #8,d0` is the SELECTOR going in, so `d0` on return is whatever our gate returns. **If our handler for one of those selectors returns 0 without doing the work, the guest sees exactly the silent success `I1151-PTCH420-FACILITIES-AUDIT.md` §3 hazard #2 describes - and NO read of guest memory can ever see it.**

**Rule refined once, openly:** `+0x7c` matches the letter of the stub rule (3 insns, no memory access, no loop, no call, sets a return register to a constant) but the constant is a non-zero **pointer** (`0x002d4fce`) into populated static data, not `0`/`noErr`. A caller reading it as an OSErr would see an *error*, so it cannot manufacture a silent success.

**INTEGRITY.** One boot. 192/192 words `MEASURED(IDENTITY)`, zero `TRANSLATE-FAIL`, `EXC-NK] FATAL` = 0. Four of the eight read windows OVERLAP (`+0x18`/`+0x70`, `+0x78`/`+0x7c`, `+0x6c`/`+0x80`) yielding 536 distinct bytes from 192 words with **zero byte conflicts** - a byte-order or off-by-one transcription error would have surfaced there. Disassembled with `tools/m68k-dis.py`, NOT capstone (which mis-decodes `fe1f`-style words); truncated decodes at each buffer end excluded from all counts. Same-boot `[NW-VM-PROVIDER-PAGE] INSTALLED services=002687c0 provider=002d4dae` confirms these bodies belong to the table Thread D read.

**SCOPE - guest-side bodies ONLY.** Does NOT close hazard #2: a silent-success stub on OUR side of the `$FE06` gate is invisible to any guest-memory read and remains **UNMEASURED**. v02.27 only. Issues [#1300](https://github.com/khawkins98/NewSheep/issues/1300), [#1151](https://github.com/khawkins98/NewSheep/issues/1151).

Date: `2026-09-11` · Boots: `1` · Instrument: `NS_M18_PAGED_READ` · Binary MD5: `9a0c43f0023243c6d68f368d87a8a4d5` · Gate state: `NS_M18_GUEST_VM_OFF=0 NS_M18_VECTOR_LANE=0` · Evidence: `docs/archive/2026-11/newworld-boot/I1300-CF0-SLOT-READ.md`

### `1300-CF0-SELECTOR-MAP-CROSSVALIDATED` — SUPPORTED, 3/3 across two table bases (2026-09-11)

**Unplanned cross-validation, 3/3, across two independent reads at two different table bases.** `I1151-PTCH420-SERVICES-TABLE-READ.md` §3 derived a slot-to-selector map from a different run whose `[$0CF0]` was `0x001a3430`. This arm's table base is `0x002687c0`. That map predicts `+0x18` -> selector **8**, `+0x6c` -> **21**, `+0x70` -> **23**.

Thread E decoded **8, 21, 23** directly from the body bytes *before* comparing against that document. Exact agreement, 3/3.

**Why it matters beyond the map:** two independent reads, two different table bases, agreeing on the slot-to-selector correspondence **independently corroborates Thread D's offset alignment** for those rows - the property whose failure (an off-by-one word) would have invalidated the entire 23-slot table. Issues [#1300](https://github.com/khawkins98/NewSheep/issues/1300), [#1151](https://github.com/khawkins98/NewSheep/issues/1151).

Date: `2026-09-11` · Boots: `1` · Instrument: `NS_M18_PAGED_READ` · Binary MD5: `9a0c43f0023243c6d68f368d87a8a4d5` · Evidence: `docs/archive/2026-11/newworld-boot/I1300-CF0-SLOT-READ.md`

### `1300-FE06-PATCH-SITES-EXCLUSIVE` — FALSIFIED, 0 boots (2026-09-11, offline) - our six VMDispatch patch sites are reachable from selectors 0 and 17 ONLY; selectors 8/21/23 reach none, and the $FE06 dispatch is the guest NanoKernel's, not ours. Exclusive up to nine LR-indirect blrl callbacks; v02.24 SUSPECTED-identical, not re-derived; PC-exclusive is not effect-exclusive (SHADOW_PUBLISH mutates shared mapping state).

**Claim under test:** *our `$FE06`/VMDispatch EMUL_OP patches may perturb `$0CF0` success-path selectors 8, 21 and 23 — i.e. the `1300-CF0-SLOTS-NOT-STUB-SHAPED` silent-success hazard is "relocated to our side of the gate".*

**DOES NOT HOLD, on two independent grounds.**

**(1) The `$FE06` dispatch is not ours at all.** `0xfe06 < M68K_EMUL_BREAK (0xfe43)`, so `try_fline_emulop_bridge()` (`SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp:2201`, early return at `:2301`) returns 0 and never handles it, and **no selector switch for `$FE06` exists anywhere in our source**. The DR emulator is the **guest ROM's** PowerPC code that our JIT merely runs; `$FE06` routes to the guest NanoKernel VMDispatch at `0x00f18640`. The phrase "dispatched by OUR DR opcode table" was wrong.

**(2) EXCLUSIVE (control flow).** Offline disassembly of `/Users/Shared/macemu/dumps/rom901_inventory.bin` (md5 `7b1378be15d99ac1a15ab2fc22bcc56f`, the genuine UNPATCHED decompressed v02.27 image) decodes the guest's own two 26-entry self-relative dispatch tables (table A `0x503186a8`, table B `0x50318710`) and computes a forward reachability closure from each of the 26 table-A arms over `b` / `bc` (both edges) / `bl` callees. **All six of our EMUL_OP patch sites are reachable from selector 0 only (`PAGE_COORD`, `LOOKUP_COORD` ×2, `SHADOW_PUBLISH`, `ARRAY_COORD` — 5,111 insns) or selector 17 only (`SELECTOR17_COORD` — 4,672 insns). Selectors 8 (`0x503193c0`), 21 (`0x50319548`) and 23 (`0x50319484`) reach NONE of them**, and none of the six is in the ~3,900-instruction shared tail the arms have in common. Table B creates no sharing either (sel 0 → `li r3,1`/return; sel 21/23 → an error stub).

**SELF-VALIDATING ANCHOR.** The decode is not asserted, it reproduces a site we already own: **selector 17 resolves to `0x50318f60`, byte-for-byte our `SELECTOR17_COORD` patch site, where the ROM word is `40860004` — exactly the `bne cr1,+4` preimage `SheepShaver/src/include/nw_vm_page_coord_recipe.h` expects**; selector 0 lands at `0x503188bc`, immediately above the patch window. Both other v02.27 recipe windows also match word-for-word in the same image (`0x318a14: 38e403ff 54e6b2be 54a8a33e 7d083214 812106ac`; `0x318ac0: 4082ffe8 81e106b0 54a7b2be 7def3a14 80a106a8`). The anchor word was re-read directly from the image by a second reader.

**THREE CAVEATS, OWED.** **(i) Exclusive only up to LR-indirect callbacks.** Each closure contains **zero** `bctr`/`bctrl` but **nine `blrl`** (`0x5031ec34, 0x50327678, 0x50327698, 0x50329018, 0x50329058, 0x503290a0, 0x50329ab0, 0x50329b00, 0x50329b20`) — the same nine in the sel-0 and sel-8 closures, all far outside the VMDispatch body, statically unresolvable. Closing them needs a **runtime edge** (a boot), not another offline pass. **(ii) v02.24 NOT re-derived.** Only the v02.27 image was on disk unpatched; the recipe header records the v02.24 windows as word-identical at a uniform `-0xc14`, and that is **SUSPECTED**, not measured here. **(iii) PC-exclusive is NOT effect-exclusive.** `PPC_OP_NW_VM_SHADOW_PUBLISH` is the one site installed **even when `RAMBase == 0`**, and its handler does more than reproduce the `stw`: it calls `ns_m18_vm_shadow_publish()` and `ns_nw_vm_provider_page_install()` and `abort()`s on refusal — it changes **globally visible mapping state**. Selectors 8/21/23 never execute that word but can **observe its effects**. Relatedly, the `REFUSED` arms are **fail-open**: `[NW-VM-LOOKUP-COORD] REFUSED … original srwi preserved` (`sheepshaver_glue.cpp:2008-2009`) lets the guest proceed with un-normalised, RAMBase-biased coordinates on a shape mismatch — itself a "succeeds without doing the work" shape.

**INTEGRITY. NO BOOT WAS RUN** (`n_boots: 0`, `binary_md5: null`): offline static disassembly and reachability closure over a file on disk, plus a source reading. Corrects the ★★ paragraph of `1300-CF0-SLOTS-NOT-STUB-SHAPED`, whose table and stub-shape negative are untouched. v02.27 only. Issues [#1300](https://github.com/khawkins98/NewSheep/issues/1300), [#1151](https://github.com/khawkins98/NewSheep/issues/1151).

Date: `2026-09-11` · Boots: `0` · Evidence: `docs/archive/2026-11/newworld-boot/I1300-FE06-PATCH-SCOPE.md`

### `1300-FE06-SEL8-SILENT-SUCCESS` — CONFIRMED NEGATIVE, 4 boots (2026-09-11) - selector 8 returns with d0 unwritten; not the noErr-0 silent-success shape

**Claim under test:** *`$0CF0` success-path veneer `+0x18` (selector 8) returns a silent success — `d0 = 0` (noErr) without the work having been done.* **REFUTED.**

The veneer at `0x002d51e2` **IS entered and its `$FE06` trap RETURNS** to its caller at `0x002d4864` — 7 complete traversals in one post-publish `NS_DR_R24_STREAM` window. On return **`d0 = 0x00000008`**: still the value the veneer's own `moveq #8,d0` loaded. `d1`, `a0`, `a1` and `sp` are **bit-identical** across the trap (`D0=0x00000008 D1=0x0003fef9 A0=0x0003fef9 A1=0x00000000 SP=0x07e11276`, coordinator-verified at both capture points). **`d0` is not written at all — this is not the noErr-0 shape.**

⛔ **AMENDED 2026-09-11 — the SUSPECTED half is now SETTLED, and its premise was wrong: see `1300-SEL8-DOES-REAL-WORK` below.** `a0`/`a1` are **not pointers** (selector 8 is `VMMarkBacking`: `a0` = logical page, `a1` = an `is_inited` flag), and the call **does** do work — `d0` is unwritten because the routine is **void**. *(Original text, superseded: "⚠ SUSPECTED-NOT-PROVEN that the call therefore did no work. Its ABI hands the NanoKernel two pointers (`a0`, `a1`); any result could be written through them into memory this measurement never read. No suspect is manufactured from the unchanged registers.")*

**Selector 23 (`+0x70`) is likewise entered and returns** (3 traversals, returning to `0x002d481e`/`4836`/`484c`; pre-`fe06` capture shows `D0=0x00000017`). Its `d0`-on-return is **NOT DETERMINED** — the `rts` target `0x002d520c` is contaminated: the veneers are densely packed so each `rts` byte abuts the next veneer's leader, and the neighbouring selector-10 `rts` reports a byte-identical `D1/A1/SP` snapshot.

**VALIDITY.** 4 serial boots, canonical VM-on arm. `NS_M18_REACH`'s built-in `[REACH] VOID`/`SCOPE` controls both clean, but they are **not** the load-bearing gate — `atexit(reach_latch_dump)` registers inside the very lane whose silence it detects, so absence of `VOID` is not evidence. The gate relied on is the **in-band positive control** `0x002d4db0` (the `+0x4c` provider body, independently proven live by `[NW-VM-PROVIDER-PAGE] INSTALLED services=002687c0 provider=002d4dae`): **HIT on 4/4**. Addresses were run-local-valid on every boot.

**Boot outcome: silent PARK 4/4**, VNC frames byte-identical t=20-140 s, no bomb dialog — the documented v02.27 park, shadow `hash=dba3a1f4`. Issues [#1300](https://github.com/khawkins98/NewSheep/issues/1300), [#1151](https://github.com/khawkins98/NewSheep/issues/1151).

Date: `2026-09-11` · Boots: `4` · Instrument: `NS_M18_REACH` · Gate state: `NS_M18_GUEST_VM_OFF=0 NS_M18_VECTOR_LANE=0 NS_M18_VM_POSTPUBLISH_RECEIPT=1` · Evidence: `docs/archive/2026-11/newworld-boot/I1300-FE06-SELECTOR-REACH.md`

### `1300-FE06-SEL21-NEVER-CALLED` — CONFIRMED (pre-registered), 4 boots (2026-09-11) - selector 21 is never called, for an independently known reason

**PRE-REGISTERED PREDICTION, WRITTEN BEFORE MEASUREMENT, CONFIRMED.** The `+0x6c` veneer (`0x002d52ea`, selector 21) is **never entered** on the VM-on arm: MISS at its entry (`0x002d52ec`, 2 runs), MISS at its own `fe06` (`0x002d52fa`), and **0 tokens** in the `NS_DR_R24_STREAM`.

Predicted from `I1151-PTCH420-FACILITIES-AUDIT.md` §2 hazard 1: `+0x6c` is the bus-error/page-fault-path slot, and a flat always-resident arena raises no bus error, so it is never called.

**This is NOT a finding and must not be cited as one.** It is recorded solely to close the pre-registration and to stop a future reader reading the MISS as an instrument failure or as a missing edge. Issues [#1300](https://github.com/khawkins98/NewSheep/issues/1300), [#1151](https://github.com/khawkins98/NewSheep/issues/1151).

Date: `2026-09-11` · Boots: `4` · Instrument: `NS_M18_REACH` · Gate state: `NS_M18_GUEST_VM_OFF=0 NS_M18_VECTOR_LANE=0 NS_M18_VM_POSTPUBLISH_RECEIPT=1` · Evidence: `docs/archive/2026-11/newworld-boot/I1300-FE06-SELECTOR-REACH.md`

### `1300-R24STREAM-POSTPUBLISH-FLAG-MISLEADING` — VERIFIED instrument trap (2026-09-11) - the postpublish= header field echoes an env var, not the publish state

**⛔ INSTRUMENT TRAP.** The `postpublish=` field in the `NS_DR_R24_STREAM` header echoes **only whether `NS_M18_VM_POSTPUBLISH_R24` was set in the environment** (`ppc-cpu.cpp:3603` sets it, `:3616` prints it). **It is NOT a pre/post-VM-shadow-publish marker.**

Measured: a stream armed at boot-log line 486 — well after `[NW-VM-SHADOW] INSTALLED` at line 430, i.e. genuinely post-publish — still prints `postpublish=0`.

**Use log ORDERING to place a stream window, never this flag.** A reader trusting it would classify a post-publish capture as pre-publish and draw the opposite conclusion. Issues [#1300](https://github.com/khawkins98/NewSheep/issues/1300), [#1151](https://github.com/khawkins98/NewSheep/issues/1151).

Date: `2026-09-11` · Boots: `4` · Instrument: `NS_M18_REACH` · Gate state: `NS_M18_GUEST_VM_OFF=0 NS_M18_VECTOR_LANE=0 NS_M18_VM_POSTPUBLISH_RECEIPT=1` · Evidence: `docs/archive/2026-11/newworld-boot/I1300-FE06-SELECTOR-REACH.md`

### `1300-SEL8-DOES-REAL-WORK` — REFUTED, 3 boots (2026-09-11) - the `$FE06` VM path writes 31,747 page-state rows per boot; it is not a stub

**Claim under test:** *the `$0CF0` vtable is populated with stubs that do nothing — selector 8 is entered, returns, leaves every register unchanged, and performs no work.* **REFUTED.**

**Two errors in the framing, both settled.** (1) Selector 8's `a0`/`a1` are **not pointers**: it is `VMMarkBacking`, and per the NanoKernel source already in this corpus (`I1151-VM-FAULT-LOOP.md` §3.1) it takes a **logical page number** in `a0` and an **`is_inited` flag** in `a1`. Measured values are page numbers (`0x0003fef9`, `0x0000fa22`). (2) `d0` returns unwritten because the routine is **void** — its only effect is `stw r16, 0(r15)` into the FlatPageList.

**MEASURED, 2/2 VM-on boots bit-identical, against a matched VM-off control:**

| `[VM-CENSUS]` | VM-on b1 | VM-on b2 | VM-off control |
|---|---|---|---|
| `FPL entries` / `resident` | 261,888 / **32,288** | 261,888 / **32,288** | 64,035 / **64,035** |
| `HashTableCreateCount` / `DeleteCount` | **31,747 / 31,747** | **31,747 / 31,747** | **0 / 0** |
| `read_failures` | 0 | 0 | 0 |

`TotalPhysicalPages (64,035, measured on the control) − HashTableDeleteCount (31,747) = resident (32,288)`, exact, 2/2. The only prior census of the same 261,888-entry VM-on array measured `resident = 64,035` with `created = deleted = 0` (`I1151-GUEST-PAGE-TABLE-CENSUS.md`) — same array, no PTE activity, resident at the ceiling.

**SUSPECTED (not verified): that selector 8 is the specific writer.** Mechanistic, not counted — `VMMarkBacking` is the routine that both deletes the InHTAB PTE and clears `M68pdResident`, one page per call, and those are exactly the two counters that moved by the same number. Closing it needs a Sheep-side per-selector census at the arena VMDispatch bridge, which does not exist.

**VALIDITY.** In-band positive control `0x002d4db0` **HIT 2/2** on the VM-on boots; no `[REACH] VOID`/`SCOPE`; run-local check `services=002687c0 provider=002d4dae` present; `SCREEN-VERDICT: PARK` 2/2 (settled frame `21be039ec42e`, byte-identical to [#1300](https://github.com/khawkins98/NewSheep/issues/1300)'s boot 2 — bomb ruled out by pixels). The control's MISS on the VM-off boot is expected and explained: VM-off stubs `StartVM`, so the whole payload lane is absent; that boot is used **only** for its path-independent `atexit` census.

**NOT DETERMINED:** `nonres_inited = 0` is not reconciled with the `A1 = 1` capture; the refusal rate (`vmRetNeg1`) is unmeasured; nothing here connects the work to the park. Issues [#1300](https://github.com/khawkins98/NewSheep/issues/1300), [#1151](https://github.com/khawkins98/NewSheep/issues/1151).

Date: `2026-09-11` · Boots: `3` · Instrument: `NS_VM_PAGE_CENSUS` + `NS_M18_REACH` · Gate state: `NS_M18_GUEST_VM_OFF=0 NS_M18_VECTOR_LANE=0 NS_M18_VM_POSTPUBLISH_RECEIPT=1 NS_VM_PAGE_CENSUS=1` (control: `NS_M18_GUEST_VM_OFF=1`) · Evidence: `docs/archive/2026-11/newworld-boot/I1300-SEL8-EFFECT.md`

### `1300-SEL8-IS-THE-WRITER` — CONFIRMED, 5 boots (2026-09-11) - `VMMarkBacking` is called 31,754 times against 31,747 PTE deletions; [#1330](https://github.com/khawkins98/NewSheep/issues/1330)'s attribution is VERIFIED

**Claim under test:** *selector 8 `VMMarkBacking` is the specific writer of the 31,747 `M68pdResident` clears and 31,747 PTE create/delete pairs measured by `1300-SEL8-DOES-REAL-WORK`.* **CONFIRMED — and it is now a COUNT, not a mechanistic inference.**

**MEASURED, 2/2 bit-identical VM-on boots, against a matched VM-off control:**

| POST-publish `[VM-SEL-CENSUS]` | VM-on | VM-off control |
|---|---|---|
| sel 3 `VMIsResident` | **99,734** | 0 |
| sel 19 `VMGetPTEntryGivenPage` | **32,115** | 0 |
| **sel 8 `VMMarkBacking`** | **31,754** | **0** |
| sel 10 `VMGetPhysicalPage` | **31,752** | 0 |
| sel 20 / 17 / 23 / 2 | 368 / 3 / 3 / 1 | 0 |
| sel **7 `VMMarkResident`**, **9**, 21 `VMPTest`, and 10 others | **0** | 0 |
| `selector_calls_fe06` (rows sum to it exactly) | **195,730** | **0** |

⚠ **SCOPE OF "bit-identical" ([#1351](https://github.com/khawkins98/NewSheep/issues/1351), [#1359](https://github.com/khawkins98/NewSheep/issues/1359), [#1357](https://github.com/khawkins98/NewSheep/issues/1357)): within a MODE, not "the arm's numbers".** `selector_calls_fe06` has been measured at **195,730 AND 195,712 from the same binary, 3/3 each way** — bimodal at the RUN level, mode selector unknown, discriminated by whether sel 10's first POST call is `a0=0000017a` (the eighteen calls are one burst on one guest page; `grep a0=0000017a`). **Sel 3 and sel 8 above, and every zero this row rests on, hold in both modes**; sel 10/17/19/20 move by ≤ 5 each. A claim resting on a delta of that order must state its mode and name its build: these totals are `src_tree_hash=7320dff4109b76024341cf4d83b1382eb200b383` (four distinct `binary_md5`s for one tree — `binary_md5` cannot identify a build), recorded in `launch` since [#1357](https://github.com/khawkins98/NewSheep/issues/1357). ⚠ *Scoped 2026-09-24: true of pre-[#1966](https://github.com/khawkins98/NewSheep/issues/1966) builds. Since PR [#1966](https://github.com/khawkins98/NewSheep/issues/1966) ([#1957](https://github.com/khawkins98/NewSheep/issues/1957)) a clean rebuild of one commit in the same directory reproduces the whole-file hash, and `binary_build_id=` in the launch record is a path-independent identity; see `HOW-WE-WORK.md` §Measuring.*

`31,754 calls − 31,747 HashTableDeleteCount = 7` (0.022%), the size of a refusal residual: `VMMarkBacking` has exactly two `vmRetNeg1` branches that return without touching the row. That closes the refusal rate `1300-SEL8-DOES-REAL-WORK` left explicitly unmeasured. The next-best candidate, the RANGE call `VMMarkUndefined`, was called **3** times.

**Two decode facts, both VERIFIED, both contrary to the brief.** The selector is **`r8`** (68k `D0`), not `r3` — `mr r3,r8` is at `0x6806da48`, one instruction *after* the observed PC. And the `$FE0A` column on this shared bridge is **not** selector traffic: the VM-off control measured **36 `$FE0A` arrivals and 0 `$FE06`** with no VM work at all, so its `d0` is whatever the 68k left behind. Before that was separated, ambient rows overwrote selector 8's captured arguments with a snapshot byte-identical to selector 3's. With them excluded, selector 8's last tuple is `{d1=0000fa21 a0=0000fa22 a1=00000001}` — **exactly** the tuple `NS_M18_REACH` captured in `1300-SEL8-DOES-REAL-WORK`, a cross-instrument, cross-lane agreement.

⛔ **A 45.9-MILLION-STRONG LIVENESS WITNESS CERTIFIED A WRONG ZERO.** The first run of this instrument read `sel 8 = 0`. The observer's legacy-JIT lane stops compiling at `[NW-VM-SHADOW] INSTALLED` and every selector-8 call is after it, so the whole-run witness was alive in the **wrong window**. Splitting table and witness at the publish boundary made the run print `POST ... NON-MEASUREMENT ... which is NOT a count of 0`, and an added interp-lane site then made the window measurable. **A non-zero witness is not enough; it must be non-zero in the window the claim is about.**

**VALIDITY.** `SCREEN-VERDICT: PARK` **5/5** (VM-on frames settle to `21be039ec42e`, bomb ruled out by pixels). Per-window in-band witnesses: PRE 46.5 M / POST 1.70 G arena block entries at the same call sites; the VM-off arm's POST window correctly renders VOID (no shadow publishes there). `NS_JIT_CHAIN_BREAK_PC` probed back as `AT-BRIDGE armed_pc=6806da44` on every boot, so the numbers are executions, not block-entry samples. `out_of_range = 0` everywhere. Self-authenticating cross-checks: `VMInit`'s `a0 = 0x0003ff00` = the 261,888 `FlatPageList` entries measured on the same boot, and the pre-publish `VMGetPhysicalPage` count is `0xfc00`, the RAM-scaled provider scan limit.

**NOT DETERMINED:** `sel 8 ambient_fe0a = 34,743` and `sel 9 ambient_fe0a = 31,747` (the latter equal to `HashTableDeleteCount` to the unit) are reported, not explained — the control proves `$FE0A` arrivals happen without VM work, not that every one of them is ambient. **Nothing here connects the VM work to the park**: the engine reaches `VMFinalInit`, marks 31,754 pages backed, and the guest parks anyway. ★ New and unasked-for: `VMMarkResident` = **0** — 31,754 pages are marked non-resident and **not one is ever marked resident again**. Issues [#1300](https://github.com/khawkins98/NewSheep/issues/1300), [#1151](https://github.com/khawkins98/NewSheep/issues/1151).

Date: `2026-09-11` · Boots: `5` · Instrument: `NS_VM_SELECTOR_CENSUS` (new) + `NS_VM_PAGE_CENSUS` · Gate state: `NS_M18_GUEST_VM_OFF=0 NS_M18_VECTOR_LANE=0 NS_M18_VM_POSTPUBLISH_RECEIPT=1 NS_VM_SELECTOR_CENSUS=1 NS_VM_PAGE_CENSUS=1` (control: `NS_M18_GUEST_VM_OFF=1`) · Evidence: `docs/archive/2026-11/newworld-boot/I1300-SELECTOR-CENSUS.md`

### `1300-ORACLE-ISSUES-VMMARKRESIDENT` — CONFIRMED DIVERGENCE, 1 Sheep boot + 3 oracle boots (2026-09-11) - selectors 7, 9 and 5 are issued in the thousands by a Finder-reaching oracle and ZERO times by our parked arm, on the same medium

**Claim under test (pre-registered, `I1300-SELECTOR-CENSUS.md` §10):** *a healthy 9.2.1 boot on the QEMU oracle should show `VMMarkResident` non-zero, which would turn our measured 0 into a named per-selector divergence.* **CONFIRMED, and the divergence is wider than selector 7.**

Both arms on `photoshop701-clean-benchmark-v2.dsk`, VM **on**, same authenticated ptch/420 payload (`extent=31776 prefix_hash=d5e69250`). Ours: ROM v02.27, `--clone-ata` private copy, `SCREEN-VERDICT: PARK`. Oracle: QEMU `mac99` 11.0.2 `-m 512`, the medium's own System Folder ROM (`ROM=from-disk`, `ss_delta=unverified`, family not classified), `snapshot=on`, **Finder** (screendumps retained).

| sel | routine | ours (POST-publish, park) | oracle `q2` | oracle `q3` |
|---|---|---|---|---|
| **7** | **`VMMarkResident`** | **0** | **11,589** | **8,655** |
| **9** | **`VMMarkCleanUnused`** | **0** | **7,787** | **7,650** |
| **5** | **`VMIsInited`** | **0** | **3,318** | **2,538** |
| 3 / 19 / 8 / 10 | `VMIsResident` / `GetPTEntry` / `MarkBacking` / `GetPhysicalPage` | 99,734 / 32,115 / 31,754 / 31,752 | 351,542 / 95,240 / 74,664 / 74,606 | 335,404 / 87,352 / 71,829 / 72,430 |
| 20 / 17 / 23 / 2 | `SetPTEntry` / `MakePageCacheable` / `MarkUndefined` / `FinalInit` | 368 / 3 / 3 / 1 | 29,685 / 21,423 / 54 / 1 | 22,580 / 16,336 / 36 / 1 |
| 21 `VMPTest`, 1, 4, 6, 11, 12, 14-16, 18, 24 | | 0 | 0 | 0 |

**`ours only` is EMPTY** — there is no selector we issue that the oracle does not. `I1300-SELECTOR-CENSUS.md` §7's "the pager's return half never runs" is therefore a **named divergence**, not a property of this engine: the oracle runs both halves.

⛔ **THE FIRST ORACLE BOOT SAID THE OPPOSITE, AND THE INSTRUMENT WAS THE REASON.** On the plugin exactly as it stood on `433f17db6`, `q1` reported 7 selectors and **no selector 7** — i.e. the pre-registered outcome that KILLS the lead. `vmsel_census()` is called from `ptch_exec_cb()`, which early-returns once the ptch/420 state machine reaches `PTCH_DONE` — set at the organic `Gestalt('vm  ')` result, a few seconds into a 180-second boot. Every `q1` count is a count over VM bring-up while reading as a count over the run. **This is the same wrong-window false zero `1300-SEL8-IS-THE-WRITER` caught on the SheepShaver side, in the other emulator, eight days apart.** The census now keeps polling when armed and emits `calls_after_ptch_done=` per selector plus a run-wide `post_ptch_done_pc_edges=` / `post_done_window=MEASURED|VOID-UNMEASURED` in-band window witness. The patch is proved additive by `q1` itself: `q2`'s pre-`PTCH_DONE` counts reproduce `q1` selector for selector (sel 8: 7 and 7; sel 19@+280: 378 and 378; sel 23: 3 and 3).

**VALIDITY.** Window witnesses in the window each claim is about: ours 1,403,756,457 arena block entries POST-publish; oracle `post_done_window=MEASURED` with 189,983,757 (`q2`) / 150,953,682 (`q3`) post-`PTCH_DONE` 68k-PC edges, counted by the same call site that files the rows. Oracle blindness counters `off_table=0 unanchored=0 overflow=0 read_fail=0` on both runs — `off_table` is the counter that would hide a selector issued from outside the stub table. `static_stubs=27`, with stubs present for selectors 7 (`+66`) and 9 (`+90`), so their absence is the guest's and not a missing stub. Our boot ran a freshly built `binary_md5=030c84c0d657fa0fa1ad9dcf5eadd2ae` off `433f17db6` and reproduced `1300-SEL8-IS-THE-WRITER`'s counts exactly. No cross-engine address or heap value is compared; the comparison is on selector numbers, which are content.

⚠ **THIS IS AN ORDERING RESULT AND DOES NOT ESTABLISH CAUSE.** The competing reading is the reverse of the intuitive one: our guest parks at the Welcome splash, never runs Finder or any workload, so nothing ever demands a page back in — making the absence of `VMMarkResident` a **consequence** of the park rather than its cause. This census cannot separate the two, exactly as `I1151-QEMU-SELECTOR-CENSUS.md` §5.4 could not for a different difference set. The decisive follow-up is whether the oracle first issues selector 7 before or after a milestone our arm also reaches; the instrument emits no per-call phase tag today. **No fix was attempted.**

⛔ **THAT COMPETING READING IS NOW REFUTED** by `1300-SEL7-FIRST-ISSUE-ON-THE-SPLASH` (below, same day): the oracle's first `VMMarkResident` fires **on the bare Welcome splash our arm parks on**, before the oracle's own screen changes and ~90 s before its Finder. The paragraph above stands as the honest statement of what THAT census could see; it is superseded as a live alternative.

**NOT DETERMINED / NOT MEASURED:** why the guest parks (this is a call census on both sides; no fault, no page-in, no scheduler state is observed); whether the engines reach a given selector by the same path; ROM families are not matched and cannot be (oracle boots the medium's own ROM); RAM sizes are not matched (`-m 512`), so **counts are not normalisable and only presence-vs-absence is claimed** — the magnitude gaps at selector 20 (368 vs ~22-30k, an 87:1 vs ~3-4:1 read/write ratio) and selector 17 (3 vs ~16-21k) are reported as shape, not as divergences. Keeping the census armed to the end slows the oracle guest, so every oracle count is a **lower bound**. ROM v02.28, the default disk and every other medium were not measured. Our arm was not re-run for n=2. Issues [#1300](https://github.com/khawkins98/NewSheep/issues/1300), [#1151](https://github.com/khawkins98/NewSheep/issues/1151).

Date: `2026-09-11` · Boots: `1 Sheep + 3 oracle` · Instrument: `NS_VM_SELECTOR_CENSUS` (ours) + `NS_QEMU_VM_SELECTOR_CENSUS` (oracle, window-corrected here) · Gate state: ours `NS_M18_GUEST_VM_OFF=0 NS_M18_VECTOR_LANE=0 NS_VM_SELECTOR_CENSUS=1 NS_VM_PAGE_CENSUS=1 NS_M18_VM_POSTPUBLISH_RECEIPT=1`; oracle `NS_QEMU_PTCH420_VM_OBSERVER=1 NS_QEMU_VM_SELECTOR_CENSUS=1` · Evidence: `docs/archive/2026-11/newworld-boot/I1300-ORACLE-SELECTOR-DIFFERENTIAL.md`

### `1300-ISRESIDENT-ANSWERS-NOT-RESIDENT` — ⛔ PARTLY WITHDRAWN 2026-09-13 ([#1402](https://github.com/khawkins98/NewSheep/issues/1402)), was REFUTED (the "we lie about residency" reading), 6 Sheep boots + 2 oracle boots (2026-09-12) — our engine answers "not resident" for every page of the final survey; ~~and the oracle turns around on the same answer~~ (same-answer/exact-call withdrawn — see banner and `I1300-QEMU-POSTRET-TRAIL.md`)

> ⛔ **PARTLY WITHDRAWN 2026-09-13 ([#1402](https://github.com/khawkins98/NewSheep/issues/1402) `a7d9c9a4b`, [#1408](https://github.com/khawkins98/NewSheep/issues/1408) `b507f5e96`, [#1436](https://github.com/khawkins98/NewSheep/issues/1436) `656a2e226`).**
> The walk encoder `vm_walk_segments.h` extends a run on `a0 == previous + 1` and **records no
> caller**, so it merged calls issued from different callers. On QEMU the final survey's
> `a0=200fc` call returns to payload `+1196`, but `a0=200fd` — the query just before the first
> selector 7 — returns to a **different caller `+0094`**, with **20 other `$FE06` calls strictly
> between them**. WITHDRAWN: "both engines reach the same call", "the answer is excluded as the
> divergence", "distance 0", "[#1300](https://github.com/khawkins98/NewSheep/issues/1300)'s Q1 and Q2 are one event". SURVIVES: every count and
> endpoint below, the observed zero answers, and the caller-matched `+1196` final-survey anchor.
> Current owner: [`I1300-QEMU-POSTRET-TRAIL.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1300-QEMU-POSTRET-TRAIL.md).
> The original row is preserved unedited below.

**Claim under test (pre-registered in `/Users/Shared/macemu/dumps/i1300-ret-answer-20260912/PREREG.md` before a line of the instrument existed):** *[#1368](https://github.com/khawkins98/NewSheep/issues/1368)'s own named gap — the instrument records arguments, never results. What does `VMIsResident` answer, and does our answer differ from the oracle's?* **It does NOT differ. The answer is excluded as the divergence.**

**Arms.** Ours, OLD (integration branch, no [#1369](https://github.com/khawkins98/NewSheep/issues/1369)): v02.27 × VM-on × `photoshop701-clean-benchmark-v2.dsk`, 256 MB, `src_tree_hash=c3a300fd3ac9670c03475db8797178669fccd44f`, `SCREEN-VERDICT: PARK` 4/4 (`w1`/`w2`/`w3` + control `c1`). Ours, NEW (`main` **with** [#1369](https://github.com/khawkins98/NewSheep/issues/1369)): same arm, `src_tree_hash=88c48730a4b03acfb6499d2c0515775c09b970cc`, `SCREEN-VERDICT: CHANGING` 2/2 — a repaint of the same Welcome splash by the now-live video bridge, park unmoved (frame read directly). Oracle: QEMU `mac99` `-m 512`, medium's own ROM, `snapshot=on`, **Finder 2/2**.

**THE ANSWER (5/5 bit-identical, across two builds that differ in whether a driver bridge runs).** POST-publish selector 3 = **99,734 paired answers, exactly 2 distinct values, in exactly FOUR segments**: `ans=1` over `[0x7e20..0xfa22]` (**31,747** — the physical pages in the survey), `ans=0` over `[0xfa23..0xfffc]` (1,498 — above `TotalPhysicalPages`), `ans=1` over `[0x7e20..0xfa22]` again (31,747 — each page still resident *as the eviction pass asks it*), then `ans=0` for **34,742 consecutive calls** covering the tail of walk run 2, all of run 3 and **all 33,245 calls of run 4**, [#1368](https://github.com/khawkins98/NewSheep/issues/1368)'s clean re-survey. Totals `1`: 63,494 · `0`: 36,240. **The last answer of the boot is `0` at `a0=0x0000fffc`.** The answer flips exactly at `TotalPhysicalPages−1`, closing this campaign's 31,747 from the answer side as well as the argument side.

**AND THE ORACLE ANSWERS THE SAME THING AT THE SAME PLACE.** Same three-phase shape at 2× the addresses; and its **first `VMMarkResident`** — sel-3 call **200,531** (`q1`) / **200,530** (`q2`), `open_run_end=0x000200fd`, the last call of its second full survey, **distance 0**, replicating [#1368](https://github.com/khawkins98/NewSheep/issues/1368) on two further oracle boots — falls **inside an `ans=0` segment**. **Both engines reach the same call and receive the same answer; one issues selector 7 and one issues nothing.**

**INSTRUMENT VALIDITY.** `NS_VM_RET_TRACE` / `NS_QEMU_VM_RET_TRACE` over one shared pure header (`vm_return_values.h`, unit-gated C++17 **and** C99). The register attribution is checked **in band**, not restated from a brief: a one-shot decode reads the running arena and prints `6806da44=80df0968 6806da48=7d034378 6806da60=2c03ffff 6806da64=7c681b78` — `lwz`/`mr r3,r8`/`cmpwi r3,-1`/`mr r8,r3`, capstone-decoded — VERIFIED 5/5, reproducing `addresses.tsv` from live memory. Pairing: `nested=0`, `unpaired=0` POST / 1 PRE (one call that spans the publish boundary), and `orphan_returns=66,492` accounted for **exactly** as the $FE0A ambient returns, which open no pair and are filed nowhere — had they been filed, 66,491 non-VM values would have entered the distributions. Void selectors return `d0` unchanged (`8`→`8`, `0x11`, `0x17`) on BOTH engines, and `VMGetPhysicalPage` answers the page it was asked about 64,512/64,512 times in the PRE window: two independent instruments demonstrably reading the same quantity.

⛔ **PRE-REGISTRATION SCORED, INCLUDING THREE ERRORS.** **R2 half wrong**: I predicted `orphan <= 2` and measured **66,492** — I had not thought about the shared bridge. **R3 wrong on the oracle**: it answers **3** distinct values, a `3` appearing 9 times per boot (2/2), RELAXED arm only, unexplained. **R4 confirmed in direction and dead in purpose**: run 1 gives 31,747 ones and run 4 gives **zero** ones as predicted — and the reading that motivated the experiment ("we say resident, so the guest has no reason to act") is thereby REFUTED, because `0` is the answer that should provoke the return half. R1, R5 (a **2,744×** sampling lift with its exact subset agreeing), R6 and most of R7 confirmed.

**CONTROLS.** Registered perturbation control `c1` (census + walk armed, answer trace off) reproduces `bridge_arrivals=262,221 / selector_calls_fe06=195,730` and the same `ENDS 0000fffc:3 0000fbfe:1` — the addition is inert. `w2` sits in [#1351](https://github.com/khawkins98/NewSheep/issues/1351)'s other census mode (195,712, sel-10 discriminator `a0=00007e20`) with **identical answers**. `[GUEST-IJIT]` 520-558 on the old arm and **0** on the new one — the entry-fault retry loop is gone and not one answer moves. sel 5/7/9 = 0 on all six boots; 0 SysError / `EXC-NK] FATAL`. ⚠ Four `hwm` readings outside [#1368](https://github.com/khawkins98/NewSheep/issues/1368)'s widened band (19,054 / 19,257 / 19,021 in / 19,142); observed range across both PRs is now **19,021-19,257** and `hwm` should stop being quoted as a tight control until someone explains it. **The control that carried the most weight was again unregistered** — the new-arm replication, which did not exist when the pre-registration was written and which turns "3/3 on one build" into "5/5 across two behaviourally different builds".

**NOT DETERMINED / NOT MEASURED:** whether either engine's answer is **correct** (no ground truth exists here — both say "not resident"); **why the oracle acts on a `0` and we do not** — the answer is now excluded, and what the guest reads next is unmeasured because this instrument stops at the bridge; the oracle's third value `3`; why the oracle's above-physical band is 1.577× ours while its resident band is 2.031× and RAM is 2.000×; `d1`, the `0x0003fexx` band and the arithmetic behind `0xfffc` (all inherited unopened from [#1368](https://github.com/khawkins98/NewSheep/issues/1368)); VM-off, ROM v02.28, other media, `NS_USE_JIT=0`, `-m 256` on the oracle. Nothing here explains the park; **no fix attempted**. Issue [#1300](https://github.com/khawkins98/NewSheep/issues/1300).

Date: `2026-09-12` · Boots: `6 Sheep + 2 oracle` · Instrument: `NS_VM_RET_TRACE` (ours) + `NS_QEMU_VM_RET_TRACE` (oracle, EXACT and RELAXED arms), one shared answer header; `ns_vm_ret_arm` / `ns_vm_ret_decode_bridge` declared in `lane-visibility.json`, audit green 60/60 · Gate state: ours `NS_M18_GUEST_VM_OFF=0 NS_M18_VECTOR_LANE=0 NS_VM_SELECTOR_CENSUS=1 NS_VM_WALK_TRACE=1 NS_VM_RET_TRACE=1 NS_M18_VM_POSTPUBLISH_RECEIPT=1` (control `c1`: same minus the last-but-one); oracle `NS_QEMU_PTCH420_VM_OBSERVER=1 NS_QEMU_VM_SELECTOR_CENSUS=1 NS_QEMU_VM_WALK_TRACE=1 NS_QEMU_VM_RET_TRACE=1` · Evidence: `docs/archive/2026-11/newworld-boot/I1300-RESIDENCY-ANSWER.md`

### `1300-WALK-FINISHES-WHERE-THE-ORACLE-TURNS-AROUND` — ⛔ PARTLY WITHDRAWN 2026-09-13 ([#1402](https://github.com/khawkins98/NewSheep/issues/1402)), was CONFIRMED, 4 Sheep boots + 2 oracle boots (2026-09-12) — the `VMIsResident` walk does not stop at `a0=0x0000fffc`, it completes a fixed range for the third time; ~~and that exact call is where the oracle issues its first `VMMarkResident`~~ (exact-call/distance-0 withdrawn — see banner and `I1300-QEMU-POSTRET-TRAIL.md`)

> ⛔ **PARTLY WITHDRAWN 2026-09-13 ([#1402](https://github.com/khawkins98/NewSheep/issues/1402) `a7d9c9a4b`, [#1408](https://github.com/khawkins98/NewSheep/issues/1408) `b507f5e96`, [#1436](https://github.com/khawkins98/NewSheep/issues/1436) `656a2e226`).**
> The walk encoder `vm_walk_segments.h` extends a run on `a0 == previous + 1` and **records no
> caller**, so it merged calls issued from different callers. On QEMU the final survey's
> `a0=200fc` call returns to payload `+1196`, but `a0=200fd` — the query just before the first
> selector 7 — returns to a **different caller `+0094`**, with **20 other `$FE06` calls strictly
> between them**. WITHDRAWN: "both engines reach the same call", "the answer is excluded as the
> divergence", "distance 0", "[#1300](https://github.com/khawkins98/NewSheep/issues/1300)'s Q1 and Q2 are one event". SURVIVES: every count and
> endpoint below, the observed zero answers, and the caller-matched `+1196` final-survey anchor.
> Current owner: [`I1300-QEMU-POSTRET-TRAIL.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1300-QEMU-POSTRET-TRAIL.md).
> The original row is preserved unedited below.

**Claim under test (pre-registered in `/Users/Shared/macemu/dumps/i1300-walk-shape-20260912/PREREG.md` before the instrument existed):** *is `0x0000fffc` a boundary the ROM chose, or where one walk happened to stop?* **A boundary — the top of a RAM-derived range the guest sweeps four times.**

**Arms.** Ours: v02.27 × VM-on × `photoshop701-clean-benchmark-v2.dsk`, 256 MB, `binary_md5=548a77b7e214558254884f4a769316fb` `src_tree_hash=f2c2d2b1c27aef246473561243c6444608c62d59`, `SCREEN-VERDICT: PARK` 4/4. Oracle: QEMU `mac99` 11.0.2 `-m 512`, medium's own ROM, `snapshot=on`, **Finder 2/2**.

**THE SHAPE (3/3 bit-identical).** POST-publish `VMIsResident` = **exactly four monotone runs over one range `[0x00007e20..0x0000fffc]`**; ENDS table `0000fffc:3 0000fbfe:1`, STARTS `00007e20:3 0000fc00:1`. Run 1 = a clean survey (33,245 calls, `foreign=18`); runs 2+3 = the same range again carrying **95,241** foreign calls (the 31,747-call eviction runs of selectors 8/10/19 over `[0x7e20..0xfa22]`); run 4 = **exactly run 1's range and call count with `foreign=0`** — 33,245 residency questions and not one page-moving call — ending at `0x0000fffc`, after which [#1352](https://github.com/khawkins98/NewSheep/issues/1352)'s measured silence begins (128,504 ms, witness 1,032,502,372 arena block entries).

**THE ORACLE TURNS AROUND AT THAT CALL.** Same structure at 2× the addresses (`[0x0000fbe3..0x000200fc]`), and the **first `VMMarkResident` is issued on the LAST CALL of the second full survey**: `sel3_calls_at_first_sel7` = 200,528 (`q2`) / 200,532 (`q1`), each the exact cumulative selector-3 total through the run that reaches the top page, `open_run_end=0x000200fd` both. Distance from the top of the survey: **0 calls** (pre-registration allowed 100). **[#1300](https://github.com/khawkins98/NewSheep/issues/1300)'s Q1 and Q2 are one event.**

**RAM-DERIVED, NOT CONSTANT.** Survey start 32,288 vs 64,483 (**1.997×**) and top 65,532 vs 131,324 (**2.004×**) against a 2.000× RAM change; the survey covers the upper **49.3% / 49.2%** of each machine's logical pages. The formula is NOT established — the top is neither `RAM_pages−1` nor `TotalPhysicalPages`, and sits 4 pages below RAM on ours and 252 above on the oracle.

**ARITHMETIC CLOSURE.** Physical pages are `0..0xfa22` (64,035 = `TotalPhysicalPages`). The survey's intersection with them is `0xfa22−0x7e20+1` = **31,747** — the `HashTableCreate`/`Delete` pairs, the `M68pdResident` clears and selector 8's non-refused calls, all of which this campaign has quoted for two weeks; and `0x7e20` = **32,288** is the "resident remainder". Selector 8's 7-call refusal residual is a separate contiguous run at `a0=0x0003fef9..0x0003feff`.

⛔ **PRE-REGISTRATION SCORED, INCLUDING ITS ERRORS.** P1 predicted the final run starts at `0x0000fc00` with 1,021 calls: that run exists and is exactly 1,021 calls, but it is run **3**, the tail of the eviction pass — with a tail-only ring it would have read as confirmation and the re-survey (the whole result) would have been missed. **P3 REFUTED**: `0xfffc` is not a global ceiling — our own selectors reach `0x0003feff` (sel 8) and `0x0047b435` (sel 20), and the `0x3fexx` band is *identical* on both machines, so it is not RAM-scaled. P2, P4 (in kind) and P5 (at distance 0, stronger than registered) confirmed.

**CONTROLS.** Registered instrument-perturbation control `c1` (census armed, walk trace off): `bridge_arrivals=262,221`, `selector_calls_fe06=195,730`, same 16-call tail ending `a0=0x0000fffc` — the addition is inert. All four boots in the `a0=0000017a` census mode ([#1359](https://github.com/khawkins98/NewSheep/issues/1359)). `[GUEST-IJIT]` 418/585/568/571; `hwm` 19,070 / **19,056** / 19,118 / **19,130** — two readings just outside the recorded 19,060–19,127 band, one of them the control, reported not smoothed.

**NOT DETERMINED / NOT MEASURED:** **why** the guest does not turn around — this instrument records call ARGUMENTS, never results, so what `VMIsResident` answered is unmeasured on both engines and is the named next experiment (read `r3` at the bridge return point `0x6806da60`, per selector-3 call, and compare the two engines' answers); the meaning of `d1`; what the `0x0003fexx` band is; the exact arithmetic behind `0xfffc`; VM-off, ROM v02.28, other media, `NS_USE_JIT=0`, `-m 256` on the oracle. Oracle **run counts** are weaker than its endpoints (stub sampling can undercount and a missed call is indistinguishable from a run boundary), which is why the verdict rests on endpoints and the first-issue snapshot. Nothing here explains the park; **no fix attempted**. Issue [#1300](https://github.com/khawkins98/NewSheep/issues/1300).

Date: `2026-09-12` · Boots: `4 Sheep + 2 oracle` · Instrument: `NS_VM_WALK_TRACE` (ours) + `NS_QEMU_VM_WALK_TRACE` (oracle), one shared segmentation header · Gate state: ours `NS_M18_GUEST_VM_OFF=0 NS_M18_VECTOR_LANE=0 NS_VM_SELECTOR_CENSUS=1 NS_VM_WALK_TRACE=1 NS_M18_VM_POSTPUBLISH_RECEIPT=1`; oracle `NS_QEMU_PTCH420_VM_OBSERVER=1 NS_QEMU_VM_SELECTOR_CENSUS=1 NS_QEMU_VM_WALK_TRACE=1` · Evidence: `docs/archive/2026-11/newworld-boot/I1300-WALK-SHAPE.md`

### `1300-SEL7-FIRST-ISSUE-ON-THE-SPLASH` — REFUTED (the "consequence of the park" reading), 2 Sheep boots + 4 oracle boots (2026-09-11) - the oracle issues `VMMarkResident` on the same Welcome splash our arm parks on, at the RAM-scaled point where our arm's VM traffic permanently stops

**Claim under test (pre-registered in `/Users/Shared/macemu/dumps/i1300-sel7-ordering-20260911/PREREG.md` before any command):** *on the oracle, is selector 7 first issued BEFORE or AFTER a milestone our arm also reaches?* **BEFORE, on the milestone that answers the question; AT, to within 1.6%, on the pre-registered workload milestone.**

Same arms as `1300-ORACLE-ISSUES-VMMARKRESIDENT`. Ours: v02.27 × VM-on × `photoshop701-clean-benchmark-v2.dsk`, fresh `binary_md5=de5330ff5cb4c26dfafdcc5fc75f6c45`, `SCREEN-VERDICT: PARK` 2/2. Oracle: QEMU `mac99` 11.0.2 `-m 512`, medium's own ROM, `snapshot=on`, Finder 4/4.

**THE SCREEN ANCHOR (normalisation-free, and the answer).** On two boots whose screendump series is anchored to QEMU's own start epoch, the first selector-7 call lands at `t_ms=36,957` (`o3`) / `33,281` (`o4`), and the frame at that second is the **bare Mac OS 9.2 "Welcome to Mac OS" splash**, `sha=e8909f8e71ce`, byte-identical across the two runs, unchanged from t=25-30 s and not changing until t=45-55 s — with no extension icons, ~90 s before Finder. Our arm's park frame (`sha256 21be039ec42e`) is the same splash at 640×480. **So the oracle's first `VMMarkResident` predates its own workload, its own Finder, and any change to its splash: selector 7 is NOT a Finder-era call, and "we never ran a workload so nothing demanded a page back" cannot explain our zero.**

**THE WORKLOAD ANCHOR.** `k7` = selector-8 (`VMMarkBacking`) calls completed at the oracle's first selector 7: **64,536 / 64,539 / 64,529 / 64,532** over four boots — a spread of 10 in 64,534. Against our 31,754 that is 2.032×, crossing the pre-registered 2× O-AFTER line by **1.6%**, which the rule cannot resolve; the literal verdict is O-AFTER, the substantive one is **AT the boundary**. Post-hoc (not pre-registered) RAM normalisation by a **measured** constant — the initial `VMGetPhysicalPage` sweep, 64,512 on our pre-publish window vs 128,965 ± 3 on the oracle's pre-`PTCH_DONE` window, ratio **1.9991**, matching 512/256 MB — puts our arm at **98.4%** (sel 8), **99.4%** (sel 3), **99.5%** (sel 10) and **99.0%** (sel 19) of the oracle's counts at that instant. Four independent selectors agree.

**THE CONTROL THAT DECIDES SHORT FROM SLOW.** The same arm at a **300 s** timeout (double) returns every selector count **bit-identical** to the 150 s boot (31,754 / 99,734 / 31,752 / 32,115 / 368 / 3 / 3 / 1; 5, 7, 9 = 0) and the same 262,221 POST-publish bridge executions, while the in-band witness **2.3×**es from 1,912,895,628 to 4,468,254,611 arena block entries. `SCREEN-VERDICT: PARK` both. **Our arm's `$FE06` traffic is terminal, not truncated.**

**VALIDITY.** Oracle blindness counters `off_table=0 unanchored=0 overflow=0 read_fail=0` and `post_done_window=MEASURED` on all four runs; `payload_authenticated=1 extent=31776 prefix_hash=d5e69250` — the same ptch/420 payload as our arm. The instrument patch (a first-issue snapshot of the milestone selectors' running counts, emitted in-stream as `FIRST-ISSUE` and per row at exit) is **additive**: it changes no existing counter and reproduces `q2`/`q3`'s columns. Every number compared across engines is a selector number, a call count, a screen hash or a clock — **no address, no heap value**.

**NOT DETERMINED / NOT MEASURED:** ~~**when inside our 150 s our own last `$FE06` call occurs** — the Sheep census has no first/last-call timestamp, so "our arm stops at the doorstep" is SUSPECTED, not VERIFIED~~ → **MEASURED 2026-09-12, and the SUSPECTED reading held**: the stream stops at `ms=19,383/24,895/20,811` on 3 boots with a 0.96-2.50 G witness in the silence — see `1300-FE06-STREAM-STOPS-AT-20S` below; whether identical screen state means identical boot progress (the splash spans a phase and the oracle may be further into it); whether the 0.5-1.6% shortfall is real or the QEMU census's declared undercount; the 2.00× normalisation is post-hoc and rests on one same-phase selector; `d0_mismatch` 258-335 is reported, not explained; ROM families are not matched and cannot be; no oracle boot ran past 180 s; ROM v02.28, VM-off and every other medium were not measured. **Nothing here explains the park** — it removes one explanation for one absence, and **no fix was attempted**. Issues [#1300](https://github.com/khawkins98/NewSheep/issues/1300), [#1151](https://github.com/khawkins98/NewSheep/issues/1151).

Date: `2026-09-11` · Boots: `2 Sheep + 4 oracle` · Instrument: `NS_VM_SELECTOR_CENSUS` (ours, unchanged) + `NS_QEMU_VM_SELECTOR_CENSUS` (oracle, first-issue ordering snapshot added here) + epoch-anchored monitor screendump series · Gate state: ours `NS_M18_GUEST_VM_OFF=0 NS_M18_VECTOR_LANE=0 NS_VM_SELECTOR_CENSUS=1`; oracle `NS_QEMU_PTCH420_VM_OBSERVER=1 NS_QEMU_VM_SELECTOR_CENSUS=1` · Evidence: `docs/archive/2026-11/newworld-boot/I1300-SEL7-ORDERING.md`

### `1300-FE06-STREAM-STOPS-AT-20S` — CONFIRMED (promotes [#1346](https://github.com/khawkins98/NewSheep/issues/1346)'s SUSPECTED "terminal" to VERIFIED), 3 boots (2026-09-12) - our `$FE06` traffic stops ~14 s after the VM shadow publishes, mid-residency-walk, and the observer then processes 0.96-2.50 G further arena block entries without seeing another call

**Claim under test (pre-registered in `/Users/Shared/macemu/dumps/i1300-fe06-clock-20260912/PREREG.md` before the instrument was written and before any boot):** *when does our `$FE06` traffic stop, and what else is happening at that moment?* [#1346](https://github.com/khawkins98/NewSheep/issues/1346) could only infer "terminal, not truncated" from two runs with equal totals — which is also what a FROZEN OBSERVER prints.

**Arm:** v02.27 × VM-**on** × `photoshop701-clean-benchmark-v2.dsk` (per-run writable clone), fresh `binary_md5=012d5b925d837ae7396e507b4e6c3f2f`, `SCREEN-VERDICT: PARK` **3/3**.

**THE STOP.** `[NW-VM-SHADOW]` publishes at `ms=5,811 / 7,515 / 6,179`; the last POST-publish `$FE06` call lands at **`ms=19,383` (`s1`, 150 s) / `24,895` (`s2`, 150 s) / `20,811` (`s3`, 300 s)** — 13.6-17.4 s after publish, i.e. **87-93 % of every boot contains no `$FE06` traffic at all**.

**THE SILENCE IS MEASURED, NOT INFERRED.** After that last call the same observer, at the same bridge PC, in the same lane, processes **955,504,625 / 1,115,833,727 / 2,498,582,415** further arena block entries and sees no further `$FE06`, over **129,464 / 123,558 / 277,963 ms**. The duration is rendered through `ns_instrument::Measure` and physically cannot print without that witness. **Doubling the window does not move the stop** (`s3`'s 20.8 s sits between the two 150 s runs') while its silence and witness both roughly double: **C-TRUNCATED is refuted and [#1346](https://github.com/khawkins98/NewSheep/issues/1346)'s "terminal, not truncated" is VERIFIED, with a time.**

**THE SHAPE.** The page-moving selectors 8/10/19 all last fire at the *same* ms with the *identical* argument tuple (`d1=0000fa21 a0=0000fa22 a1=00000001`); `VMIsResident` then runs ~2.5 s longer as a **monotone page-by-page walk, `a0` +1 per call, which simply ceases after `a0=0x0000fffc`** — no refusal, no out-of-range selector, no argument anomaly (identical 16-call tail 3/3). Through the silence the only recurring guest output is `[GUEST-IJIT] pc=5058ffc8 status=ArchitecturalFaultAtEntry` (335× in `s1`) and `JIT cache flush, blocks compiled so far: 0`.

**VALIDITY.** Chain break `AT-BRIDGE` 3/3, `out_of_range=0`. ⚠ **PARTIAL additivity, reported not smoothed:** `VMIsResident=99,734` and `VMMarkBacking=31,754` reproduce [#1340](https://github.com/khawkins98/NewSheep/issues/1340) bit-for-bit, but sel 10/19/20 are each **−5** and sel 17 is **0 vs 3** (`selector_calls_fe06` 195,712 vs 195,730, −0.009 %) — bit-identical across my 3 runs, so a build/day difference rather than noise; cause UNMEASURED (no A/B against the unpatched binary), tracked as [#1351](https://github.com/khawkins98/NewSheep/issues/1351). ⚠ **The pre-registered ±10 % agreement criterion was on the wrong axis** and is not met (19.4/24.9/20.8 s spans 28 %, tracking host jitter that also moves the publish landmark), so the literal verdict is neither C-TERMINAL nor C-TRUNCATED as written; what IS invariant is **content, not clock** — same last selector, same last `a0`, same tail, identical totals, 3/3 — reported as an unregistered observation, not retro-fitted as the criterion. ⚠ **The PRE-publish silence rests on a witness of exactly 1** on all three runs (the legacy-JIT lane stops compiling at publish): above the refusal threshold and therefore printed, but one observation is not a measurement of a window — treat the PRE numbers as effectively unmeasured.

**NOT DETERMINED / NOT MEASURED:** **why** the stream stops — this is a WHEN instrument and **nothing here explains the park**; whether the `[GUEST-IJIT] ArchitecturalFaultAtEntry` loop **precedes or follows** the stop (its first line falls in a 9.8-24.4 s bracket and it carries no timestamp) — the obvious next measurement; whether `a0=0x0000fffc` is a boundary the ROM chose, or where that walk began (the ring holds 16 of 99,734); whether a `$FE06` dispatch could be routed away from the arena bridge post-publish (the witness proves the observer's LANE stayed alive, not that no dispatch took another path); the −18 selector delta above; cross-engine comparison of any kind (host-monotonic clock, one boot only); VM-off, ROM v02.28, any other medium, `NS_USE_JIT=0`. **No fix was attempted.** Issues [#1300](https://github.com/khawkins98/NewSheep/issues/1300), [#1151](https://github.com/khawkins98/NewSheep/issues/1151).

Date: `2026-09-12` · Boots: `3` · Instrument: `NS_VM_SELECTOR_CENSUS` (first/last-call clock, silence-window Measure, 16-entry tail ring, live `SILENCE`/`FIRST`/`LANDMARK` lines added here; `ns_vm_selector_census_silence_check` declared in `lane-visibility.json`) · Gate state: `NS_M18_GUEST_VM_OFF=0 NS_M18_VECTOR_LANE=0 NS_VM_SELECTOR_CENSUS=1 NS_M18_VM_POSTPUBLISH_RECEIPT=1` · Evidence: `docs/archive/2026-11/newworld-boot/I1300-FE06-CLOCK.md`

### `1300-SPIN-DOES-NOT-PRECEDE-THE-VM-STOP` — REFUTES "spin first", 5 boots + 1 control (2026-09-12) - the first `[GUEST-IJIT] ArchitecturalFaultAtEntry` lands 43-52 ms AFTER the last `$FE06` call and 1.81-2.48 s after the pager's page-moving selectors go quiet, on 5/5 boots

**Claim under test (pre-registered in `/Users/Shared/macemu/dumps/i1300-ijit-fault-clock-20260912/PREREG.md` before the instrument was written and before any boot):** [#1352](https://github.com/khawkins98/NewSheep/issues/1352) could bracket the entry-fault spin only to 9.8-24.4 s because the line carries no timestamp, so "the guest was already stuck and the VM stop is a consequence" (SPIN-FIRST) and "the VM engine gave up and the spin is downstream" (STOP-FIRST) were both live. Either answer was pre-declared informative.
**Arm:** v02.27 × VM-**on** × `photoshop701-clean-benchmark-v2.dsk` (per-run writable clone). `SCREEN-VERDICT: PARK` **6/6**. Binaries `binary_md5=78ae3ed8fdfa063e4dd608d329c31a68` (r1-r3) and `c6dcb819e6b81bd56ba0ed9db7b3931c` (r4, r5, c1; src-tree `8344c25d934b0a7f37281089d8b496066a552dfe`).
**THE ORDER.** First entry fault at `ms=17,719 / 22,148 / 16,646 / 16,552 / 19,387`; last `$FE06` at `17,676 / 22,096 / 16,598 / 16,504 / 19,335`. **Δ = +43 / +52 / +48 / +48 / +52 ms, 5/5**, while the stop itself ranges over 5.6 s between runs. SPIN-FIRST is refuted.
**THE ROBUST MARGIN.** Selectors 8/10/19 (`VMMarkBacking`, `VMGetPhysicalPage`, `VMGetPTEntryGivenPage`) last fire **1.81-2.48 s BEFORE** that first fault on 5/5. Only the lone `VMIsResident` walk is still running in that window, and it ends ~50 ms before the guest first fails to enter `5058ffc8`. `distinct_fault_pcs = 1` on 5/5: there is no second faulting address.
**THE ZERO IS WITNESSED IN ITS OWN WINDOW.** "No fault yet at time T" is qualified by an in-band witness registered in the very `do_instruction_jit` loop that hosts the fault branch, **printed periodically with the clock** (`NOFAULT-YET t_ms= dispatches=`), not totalled at exit. The lane is live from **5.3-6.6 s**, ~10 s before every stop, so the registered `C-LANE-LATE` escape ("the spin starts after the stop because the lane starts after the stop") is measured false, not assumed false.
**PERTURBATION, MEASURED NOT ASSUMED ([#1351](https://github.com/khawkins98/NewSheep/issues/1351)/[#1355](https://github.com/khawkins98/NewSheep/issues/1355)).** The instrument was run at two observation loads on two binaries: clock reads of **1.56-2.71 M/boot** (2^6 mask, ~5x the load [#1355](https://github.com/khawkins98/NewSheep/issues/1355) implicates) and **~1.5 k/boot** (2^16, the committed default). Δ and the 2 s margin are unchanged across both. `[GUEST-IJIT]` count and `hwm` stay inside the census-only control `c1`'s band. `r2`'s possible host-contention overlap was checked against IJIT dispatch rate (669,757/s vs 673,555 and 669,277) and cleared, not discarded.
**⚠ THE 50 ms HALF IS NOT DECISIVE ON ITS OWN,** and is tagged SUSPECTED-as-decisive / VERIFIED-as-sign: 50 ms is inside the envelope this arm is now known to have. The 1.81-2.48 s page-moving margin is the VERIFIED half. What would settle the tail: one ordered event stream carrying bridge arrivals and entry faults as adjacent records, not two timestamps.
**★ AND IT CONTRADICTS [#1355](https://github.com/khawkins98/NewSheep/issues/1355):** `selector_calls_fe06` is **195,730 on r1/r4/r5 and 195,712 on r2/r3/c1** — **both totals from the same binary, on two different binaries**. The -18 is **run-level bimodal, not build-level**; [#1355](https://github.com/khawkins98/NewSheep/issues/1355)'s "tracks the binary, not the day" is falsified. Its *identification* is corroborated and pinned: the modes differ in selector 10's first POST call — `a0=0000017a` at ~7 s in the 195,730 runs, absent (first call `a0=00007e20` at ~9-11 s) in the 195,712 runs. Mechanism UNMEASURED. Consequence: the pre-registered additivity control was unrunnable, because no binary here has one reproducible total.
**Descriptive, and it corrects a repeated characterisation:** the "spin" has a median inter-fault gap of **215-248 ms** (~4-5 attempts/s) while the same lane dispatches ~6.7e5 blocks/s. It is a periodic retry, not a tight spin.
**NOT DETERMINED / NOT MEASURED:** **why** the guest cannot enter `5058ffc8` — this is a WHEN instrument and **nothing here explains the park**; what ends the `VMIsResident` walk or whether `a0=0x0000fffc` is a ROM-chosen boundary; what happens in the ~2 s between the page-moving stop and the first fault; faults short-circuited by `NS_IJIT_CACHE` or occurring in the interp/legacy-JIT lanes; the mechanism of the 195,730/195,712 bimodality; cross-engine comparison of any kind (one host-monotonic clock, one boot); VM-off, ROM v02.28, any other medium, `NS_USE_JIT=0`. **No fix was attempted.** Issues [#1300](https://github.com/khawkins98/NewSheep/issues/1300), [#1351](https://github.com/khawkins98/NewSheep/issues/1351), [#1151](https://github.com/khawkins98/NewSheep/issues/1151).

Date: `2026-09-12` · Boots: `6` · Instrument: `NS_IJIT_FAULT_CLOCK` (new, default-OFF; timestamps the IJIT entry-fault branch on the `NS_VM_SELECTOR_CENSUS` clock and refuses to arm without it; in-band lane witness rendered through `ns_instrument::Measure`, periodic `NOFAULT-YET` heartbeat, `ORDER` line with five structural refusals; `ns_ijit_fault_clock_arm`/`_dispatch`/`_fault` declared in `lane-visibility.json`, audit green 57/57) · Gate state: `NS_M18_GUEST_VM_OFF=0 NS_M18_VECTOR_LANE=0 NS_VM_SELECTOR_CENSUS=1 NS_IJIT_FAULT_CLOCK=1` (control `c1`: same minus the last) · Evidence: `docs/archive/2026-11/newworld-boot/I1300-IJIT-FAULT-CLOCK.md`

### `1300-POSTRET-TRAIL-DIVERGES-AT-31` — CONFIRMED (a within-engine locus), 4 boots (2026-09-12) — the guest runs 31 identical 68k PCs after the identical answer and then takes a different branch

**Claim under test (pre-registered in `/Users/Shared/macemu/dumps/i1300-postret-trail-20260912/PREREG.md` before a line of the instrument existed):** *[#1372](https://github.com/khawkins98/NewSheep/issues/1372)'s own named gap — every instrument in this campaign stops at the bridge; what does the guest DO with the answer?* **It branches, on this path, 31 PCs after the return.**

**THE DIFFERENTIAL IS INSIDE ONE ENGINE, so it needs no shared anchor.** `(sel 3 `VMIsResident`, `a0=0x0000fffc`, `ans=0`) fires **exactly three times** a boot (#1368's `ENDS 0000fffc:3`; #1372 put all three inside `ans=0` segments). Twice the guest carries on; the third time — the boot's **last** `$FE06` call, ordinal **195,730** — it never touches `$FE06` again for ~128 s. Comparing the post-return 68k trajectories of the *same* call site (`002ce286`) at run 1's end and run 4's end: **bit-identical for 31 trail entries**, through a shared tail `002d1cb6 → 002d532a → 002d532c`, then `07e13532` (continues) vs `07e13542 → 07e135a8` (stops). **FIRST-DIFF-AT-INDEX 31**, byte-identical on 2/2 deep boots.

★ **`VMIsResident` has TWO call sites and they partition [#1368](https://github.com/khawkins98/NewSheep/issues/1368)'s runs exactly.** `002ce286` × **66,490** = `33,245 + 33,245` = runs 1 and 4, **the surveys**; `002cffc6` × **33,244** = `32,223 + 1,021` = runs 2 and 3, **the eviction pass**. The survey/eviction distinction is two pieces of 68k code, not an interpretation of the `a0` shape. 3/3 boots.

⛔ **The rival I ranked second — "the decision is made off this path entirely" — is REFUTED**, and it was *apparently confirmed* at the pre-registered depth of 24, where both trails were bit-identical and both flagged `TRUNCATED`. ⚠ But both paths received the **same answer**, so whatever selects the branch is **state the guest already carries, not the answer**: this extends [#1372](https://github.com/khawkins98/NewSheep/issues/1372)'s negative, it does not overturn it. It is a **LOCUS, not a cause**, and it is **within-engine** — the cross-engine question the task actually asked is **NOT answered** (no oracle boot was run).

**NEGATIVE CONTROL, unregistered and decisive.** The second predicate `a0=0x0000fbfe` — a **mid-walk** page, same two passes — is **IDENTICAL**, untruncated, 2/2. The two passes are not generally drifting; the divergence appears **only at the walk's terminal page**.

**LIVENESS, in band, in the window the claim covers.** The last call's trail is **TRUNCATED at 4,096**: the guest executed at least 4,096 further 68k PC transitions with no `$FE06` call, still inside the same module (`002d1c98…`, `002d225e…`, `002ce2d0…`). It is not halted at the answer; it walks away from it.

**INSTRUMENT VALIDITY.** `NS_VM_POSTRET_TRAIL` over a pure unit-gated header (`vm_postret_trail.h`, C++17 **and** C99, `make test-vm-postret-trail`). The caller is `[A7]`; `r1 = A7` is a `DIAGNOSTICS.md` claim and is **predicted, not restated** — the value read at `[r1]` must be where the stub's `rts` lands. Per selector: **sel 3 = 99,536 / 99,734 = 99.80%**, and the whole residual is attributed in two named classes and no third — three-word stubs (`sel 10`→stub+4 ×31,691, `sel 20`→stub+4 ×368, `sel 19`→stub+4 ×368) and a ~0.2% asynchronous path (`002d182e`/`002d1816`) common to four unrelated selectors. ⚠ The check FAILED on its first run (`match=0 mismatch=195,730`) because the stub is **two** words and the first draft skipped only one — the register map was right and the predicate was mine; fixed to a span and re-measured. A control that could not fail loudly would have published a caller column that happened to be correct with no evidence that it was.

**CONTROLS.** Registered perturbation control `c1` (census + walk + answer trace armed, trail **off**) reproduces `bridge_arrivals=262,221 / selector_calls_fe06=195,730 / sel 3 = 99,734` and the same `runs=4`, `ENDS 0000fffc:3 0000fbfe:1` — bit-identical, and so does raising the depth from 24 to 4096. sel 5/7/9 = 0 on all four boots; 0 SysError / `EXC-NK] FATAL`; `SCREEN-VERDICT: PARK` 4/4 (this branch lacks [#1369](https://github.com/khawkins98/NewSheep/issues/1369), so `PARK` and not [#1370](https://github.com/khawkins98/NewSheep/issues/1370)'s `PARK_LIVE` is correct here; `[GUEST-IJIT]` 489–541). `hwm` 19,069–19,092, **reported and not relied on**.

**NOT DETERMINED / NOT MEASURED:** **the oracle** — no QEMU boot was run, so *the first point at which the two ENGINES differ* is **open**, and the named next step is porting the trail to the plugin, which already carries ptch/420-relative offsets so a divergence PC can be expressed as an offset into the same authenticated payload (`extent=31776 prefix_hash=d5e69250`) on both engines; what `002d532a`/`002d532c` and `07e135xx` **are** (not disassembled; they appear in no census `FIRST` line, so they are not `$FE06` VM selector calls); whether index 31 is causal or downstream of state taken earlier; anything between two arena block entries; beyond 4,096 PCs; run 1 vs run 3; VM-off; ROM v02.28; other media; `NS_USE_JIT=0`; the `main`+[#1369](https://github.com/khawkins98/NewSheep/issues/1369) arm. Nothing here explains the park; **no fix attempted**. Issue [#1300](https://github.com/khawkins98/NewSheep/issues/1300).

Date: `2026-09-12` · Boots: `4` (no oracle) · Instrument: `NS_VM_POSTRET_TRAIL` (new, default-OFF, UNARMABLE without `NS_VM_SELECTOR_CENSUS`; reuses `NS_DR_R24_STREAM`'s adjacency rule verbatim; per-selector in-band landing check; `ns_vm_trail_arm` declared in `lane-visibility.json`, audit green 61/61) · Gate state: `NS_M18_GUEST_VM_OFF=0 NS_M18_VECTOR_LANE=0 NS_VM_SELECTOR_CENSUS=1 NS_VM_WALK_TRACE=1 NS_VM_RET_TRACE=1 NS_VM_POSTRET_TRAIL=1 NS_VM_POSTRET_TRAIL_DEPTH=4096 NS_M18_VM_POSTPUBLISH_RECEIPT=1` (control `c1`: same minus the last two but one) · Evidence: `docs/archive/2026-11/newworld-boot/I1300-POSTRET-TRAIL.md`

### `1634-TIME-COST-IS-ATA-PIO` — CLOSED / REFUTED

**Claim:** the time the VM-on paging job takes is ATA PIO device work ([#1634](https://github.com/khawkins98/NewSheep/issues/1634)'s original premise).

**Refuted by profile (VERIFIED from the `sample` files).** Two `sample` runs on the T8/T9 binary (sha `3fefbef3`), 20 s pre-job and 30 s during the sel 7 job. In `sample-sel7.txt` `__findenv_locked` is the top frame with 14,793 of 22,932 CPU-thread samples (~66%; ~64% pre-job). `AtaRead` has 11 samples, MMIO `region_read` 19, `pread` 4. The cost is `ns_chrp_access_ledger_mode()` calling `getenv("NS_CHRP_ACCESS_LEDGER")` on every call from the per-block ijit path. Fixed by [#1635](https://github.com/khawkins98/NewSheep/issues/1635) (cached, with a reload hook): the sel 7 job ends at 63.4 s instead of 250.9 s with identical sel 5/7/8 counts (n=1 A/B).

**Scope:** profiling runs only; the guest outcome of those runs is not evidence. Arm: ROM 9.0.1 NewWorld v02.27 x guest VM ON x `photoshop701-clean-benchmark-v2.dsk`, 256 MiB. Other uncached `getenv` sites were not profiled.

Date: `2026-09-17` · Boots: `0 (2 profiling samples)` · Instrument: `macOS `sample`` · Evidence: `/Users/Shared/macemu/dumps/i1634-profile-20260917/` · Source: [#1634](https://github.com/khawkins98/NewSheep/issues/1634#issuecomment-5707625807)

### `1620-21-PAGE-INS-THEN-FIXED-STOP` — WITHDRAWN (timing plus cap)

<!-- CLAIM-REF: 1620-21-PAGE-INS-THEN-FIXED-STOP status=WITHDRAWN -->

**Claim:** on the [#1620](https://github.com/khawkins98/NewSheep/issues/1620) EDP-redirect arm the guest pager stops at a fixed point after 21 page-ins (sel 5 = 21 on T2, T2r, T3, T4).

**Withdrawn as timing plus the cap (VERIFIED from logs).** The last DSI on T2/T4 came within 10 s of the 360 s cap, and the ring-on T5/T5b arms started paging ~20 s later and got 2 page-ins. T6 (T4's binary, census and hand-off rings off) paged 37.9 s earlier than its same-session control C6, had no 60 s quiet stretch, took a second page-in burst at 285.6 s and logged REFUSED 1,960 against C6's 1,768. The page-in count follows when paging starts and when the cap lands.

**Not measured:** sel 5 on T6 (lost to the abort). Arm: ROM 9.0.1 NewWorld v02.27 x guest VM ON x `photoshop701-clean-benchmark-v2.dsk`, 256 MiB, 360 s.

Date: `2026-09-17` · Boots: `2 (T6, C6) plus T2-T5b` · Instrument: `VM-SEL-CENSUS + DSI-BAND` · Evidence: `/Users/Shared/macemu/dumps/i1620-t6-20260917/` · Source: [#1620](https://github.com/khawkins98/NewSheep/issues/1620#issuecomment-5707058520)

### `1621-68K-TOLD-RAM-EXTENDS-INTO-NK-CARVE` — CLOSED / REFUTED

**Claim:** our memory map tells the 68k side that RAM extends into the NanoKernel's reserved top, so the `[$378]` list node at phys `0x0fffbd40` sits in RAM the guest was legitimately given.

**Refuted for the low-mem cells `MemTop`/`$1EF8` (VERIFIED, static, 0 boots).** In all 26 retained RAM-at-exit dumps the physical-RAM cell `$1EF8` reads `0fc00000`, on VM-on and VM-off-equivalent (C3) arms alike, and every boot log prints `Bank0=[00000000..+0fc00000)`. `MemTop=10000000` is written by ptch 420 (`+0x78fa`) as the VM's logical top only after StartVM. No guest PTE maps a logical page onto phys `>= 0x0fc00000` (0 of 1,726). The same break appears on plain-main lineage dumps without [#1609](https://github.com/khawkins98/NewSheep/issues/1609)/[#1622](https://github.com/khawkins98/NewSheep/issues/1622). What remains is post-publish arena operands being served logical=physical (leading cause, SUSPECTED; write order in [#1621](https://github.com/khawkins98/NewSheep/issues/1621) W0/W1).

**Scope:** this refutes only the claim that those cells hand the 68k RAM into the NK carve; it says nothing about whether our wider published layout matches hardware. **Same-ROM QEMU read, now measured** (v02.27, n=1, on battery): `MemTop=10100000`, `$1EF8=0fa23000`, VMGlobals+0 = `10a00`, SDR1 `0fc0001f`, against ours `$1EF8=0fc00000`, `10900`, `0fe0001f`. That layout difference is an open item, UNTESTED as a bug ([same-ROM oracle](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5709870749)).

> ⚠ **SCOPED 2026-09-17 (archivist; not a reopen, the claim as stated stays refuted).** The refuted claim is that the ring node at `0x0fffbd40` sits in RAM the guest was given. A **narrower** statement is VERIFIED **true**: the 68k side is told about `[0x0fa23000, 0x0fc00000)`, ~1.86 MiB the NK never maps. The NK's usable top is `0fa23000` (`[SYSINFO-PUB] usable=0fa23000`, derived exactly from the live bank table at IRP+0xdf0); the NK FlatPageList descriptors for pages `[0xfa23,0xffff]` are `00000000` in C14; same-ROM QEMU reads `$1EF8 = 0fa23000`; ours is `0fc00000` from the sealed-plan `patch68k-run-diags` lea at `0x500000d6`, which hardcodes `RAMSize - 0x400000` (the [#324](https://github.com/khawkins98/NewSheep/issues/324) carve), and the default-off `NS_ROM_RUN_DIAGS` gate that lets RunDiags build BootGlobs gives `$1EF8 = 0fa23000` on a VM-off boot ([#1639 static](https://github.com/khawkins98/NewSheep/issues/1639#issuecomment-5710674391), [RunDiags history](https://github.com/khawkins98/NewSheep/issues/1639#issuecomment-5711309563), [RunDiags prototype](https://github.com/khawkins98/NewSheep/issues/1639#issuecomment-5712201361), [Fable advisory](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5711248216)). Whether that gap matters to the boot is UNMEASURED. **Scoped 2026-09-17 evening:** the VM-on RunDiags pair has now reported no change on this arm (3C = 3T on sel 7, SDR1 and screen, n=1), RunDiags is no longer the M3 base (`1639-RUNDIAGS-IS-THE-M3-BAND-BASE`), and its default-on candidacy is a separate [#1639](https://github.com/khawkins98/NewSheep/issues/1639) track gated on five prerequisites, including the unexplained gate-on shutdown SIGSEGV.

Date: `2026-09-17` · Boots: `0 (26 RAM dumps)` · Instrument: `offline low-mem read` · Evidence: `/Users/Shared/macemu/dumps/i1621-a4trace-20260917/` · Source: [#1621](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5708468393)

### `1620-OPTION-A-FOUR-PAGE-SHARE-IS-FAITHFUL` — CLOSED / REFUTED

**Claim:** option A for [#1620](https://github.com/khawkins98/NewSheep/issues/1620) (one EmulatorData page shared by host `mach_vm_remap`) is faithful. On a 16 KiB host page the share necessarily aliases forge `0x68ffc000-0x68ffffff` onto four live pages.

**Refuted by the QEMU oracle (VERIFIED within scope).** Oracle run 3 (QEMU 11.0.2 mac99, 256 MiB, same medium, guest VM on): logical `68ffc000` and `68ffd000` do not translate at any snapshot after cold entry (23/23 `all4_contiguous=no`). A four-page share would map two pages that are unmapped in emulator context on the oracle. Option A's arms E1/E2 also took host SIGSEGVs at launch. The maintainer chose option D (software redirect).

**Scope:** the oracle used the disk's own ROM, v02.28 (NK `0228000c`; corrected 2026-09-17 from "v02.24-family", [same-ROM oracle](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5709870749)); translations were read in emulator context only, so NK-context mapping of `68ffd000` is not measured.

Date: `2026-09-16` · Boots: `1 oracle boot (run 3)` · Instrument: `qemu-cb-oracle-plugin` · Evidence: `/Users/Shared/macemu/dumps/i1620-qemu-cb-oracle-20260916/run3/` · Source: [#1620](https://github.com/khawkins98/NewSheep/issues/1620#issuecomment-5705387994)

### `1620-VM-DATA-IRP-DIRECT-IS-RUNTIME-PRECEDENT` — CLOSED / WITHDRAWN

<!-- CLAIM-REF: 1620-VM-DATA-IRP-DIRECT-IS-RUNTIME-PRECEDENT status=WITHDRAWN -->

**Claim:** the IRP aperture already redirects `0x68ff4000` to `0x0fdf4000` at runtime (`VM_DATA_IRP_DIRECT`), so option D has a working precedent.

**Withdrawn (VERIFIED by grep on `diag/1620-shared-edp-page`).** Only the classifier half exists. `VM_DATA_IRP_DIRECT`, `translated_address` and `ns_m18_vm_irp_aperture_publish`/`_snapshot` appear only in `vm_data_realm.*`, `vm_irp_aperture.*` and unit tests; nothing at runtime consumes them. Option D has a classifier design to copy, not a runtime path, and a classifier change alone misses the interpreter host-pointer router, the ijit scalar realm, legacy JIT arena blocks and host C++ copiers.

Date: `2026-09-17` · Boots: `0` · Instrument: `source grep` · Evidence: `diag/1620-shared-edp-page` · Source: [#1620](https://github.com/khawkins98/NewSheep/issues/1620#issuecomment-5705405375)

### `1621-HTAB-FAULT-3-IS-NO-CODE-WIDENED-P1` — CLOSED / REFUTED

**Claim:** `NS_M18_HTAB_FAULT=3`, sound over 11 runs on the [#1151](https://github.com/khawkins98/NewSheep/issues/1151) park, is a no-new-code stand-in for widening [#1621](https://github.com/khawkins98/NewSheep/issues/1621) P1 to non-identity arena operands on the P1+P2 (`NS_M18_ARENA_UNBACKED_FAULT=1` + `NS_M18_EDP_REDIRECT=1`) stack.

**Refuted by T13 (VERIFIED from logs; descriptive, see the void note).** On the T11 binary (sha `46b49e22`), T13 printed `[HTAB-FAULT] ARMED level=3`, then made 0 post-publish `$FE06` calls (sel 7 = 0) and aborted at ~275 s with `[GUEST-DATA-MMU] FATAL pc=00f14758 op=810a0000 ea=6806d444 msr=00001010 status=1 reject=4`. Level 3 breaks the post-publish VM bridge on this stack. **Void note:** the pre-registered window rule fired (C13's `route#1` came at ~147 s, outside 75-100 s), so the README records no T13 verdict and every T13 readout is descriptive only. C13 itself ran and bombed; the cause of its timing drift is UNMEASURED.

**Resolved:** `$AF0` reads `000b` at exit (T13 README; UI-AUTH never sampled). `$AF0` holds hex, so `000b` = 11 = **dsMiscErr** (dsLineFErr is 10 = `000a`). The earlier dsLineFErr reading and its link to the [#1451](https://github.com/khawkins98/NewSheep/issues/1451) undispatched-EmulOp pattern are **withdrawn** ([correction](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5709129500)); the dsMiscErr cause is UNMEASURED. Arm: ROM 9.0.1 NewWorld v02.27 x guest VM ON x `heavy-finder-v0227-vmon`, 360 s.

> ⚠ **AMENDED 2026-09-17 (archivist; the closure stands, its attribution is narrowed).** The same line, `[GUEST-DATA-MMU] FATAL pc=00f14758 op=810a0000 ea=6806d444 width=4 msr=00001010`, ended **[#1642](https://github.com/khawkins98/NewSheep/issues/1642) A4f** about 0.9 s after publish (5.6 s, n=1) with **no** `NS_M18_HTAB_FAULT` gate: that arm ran `NS_M18_KDP_REDIRECT` plus the T1b IRP-window fix ([A4 diag](https://github.com/khawkins98/NewSheep/pull/1642#issuecomment-5711723904); `/Users/Shared/macemu/dumps/i1642-a4-diag-20260917/`). So the FATAL is **not** level 3's signature, and the sentence "Level 3 breaks the post-publish VM bridge on this stack" is scoped to T13's outcome (0 post-publish `$FE06`), not to the FATAL. Both arms carried the [#1620](https://github.com/khawkins98/NewSheep/issues/1620) EDP redirect; T11/C14/T14 carried it too and did not FATAL, so the redirect alone is not sufficient (VERIFIED from those rows' logs). Static decode, 0 boots (VERIFIED: decompressed ROM, and the C14 staged image holds `810a0000` at phys `0x00f14758` and `0f030000` at phys `0x00f6d444`): `0x6806d444` is ROM `0x5036d444` **`twnei r3,0`**, the second instruction of the emulator exception entry (`rlwinm r3,r25,21,31,31; twnei r3,0; mfcr r3; ori r25,r25,0x800`), and `0x00f14758` is NK code that sets MSR[DR] and loads the word at `r10` after comparing `r10` with KDP+0x648 (EmuTrapTableLogical). **SUSPECTED:** the emulator took an exception while already in its exception entry, trapped to the NK, and the NK's DR=1 fetch of the trapping word at `6806d444` has no route in our canonical transaction (host-placed emulator image). Same class as the [#1151](https://github.com/khawkins98/NewSheep/issues/1151) first-run trap in `docs/archive/2026-11/newworld-boot/I1151-MAKE-IT-FAULT.md` (the NK's DR=1 opcode load from SRR0 on the ROM aperture needed a carve-out). What raised the nested exception is NOT MEASURED.

Date: `2026-09-17` · Boots: `2 (C13 VOID, T13)` · Instrument: `HTAB-FAULT + VM-SEL-CENSUS` · Evidence: `/Users/Shared/macemu/dumps/i1621-t13-20260917/` · Source: [#1621](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5708850399)

### `1621-BANK0-FLOOR-FIXES-RING-COLLISION` — CLOSED / REFUTED

**Claim:** with `NS_M18_ARENA_PAST_RAM_FAULT_FLOOR=bank0` (branch `diag/1621-t14-bank0-floor`), arena stores into `[0x0fc00000, RAMSize)` fault instead of landing flat, so the 68k `[$378]` list can no longer be written onto the NK HTAB frame.

**Refuted by the pre-registered T14 criterion (VERIFIED from logs and exit dumps).** The floor latched `0fc00000` and rerouted 753,484 band accesses, yet T14's exit dump breaks the ring at `0fffbd40` (`9800003f 083fa113`), byte-identical to C14 over `0fffbd00..50`; `route#1 ea=98000053` and the bomb still happen (113,215 ms vs 85,729 ms). **W2 names the path (VERIFIED at block granularity, n=1 per arm):** without the floor (W2b) the link writes come from arena interpreter stores with EA == PA; with the floor (W2a) the same three writes come from the ijit block `00f15eb8`, the NK MemRetry 4-byte store leaf `stw r21,-4(r19)` (disassembly VERIFIED in the static checks). All 753,484 band DSIs resume at pc+4 with 0 completed transactions. The floor moved the writer from the arena lane to the native lane, which our emulator also serves flat for `[0, RAMSize)`; it did not move where the link lands.

**Scope:** timing differences are confounded (battery on W2, load, the watch). "The native lane is flat" is scoped to `[0, RAMSize)`: T6's FATAL on the same MemRetry code went through the canonical transaction. Arm: ROM 9.0.1 NewWorld v02.27 x guest VM ON x `heavy-finder-v0227-vmon`, 256 MiB, 150-360 s.

> ⚠ **MECHANISM AMENDED 2026-09-17 (archivist; the closure stands).** Why the floor moves the writer instead of the landing site is now named, and it is not specific to the floor. From the NanoKernel source (`powermac-rom` `NKInterrupts.s`; PM-verified that line 2946 reads "sc -3: used by FDP to go back to supervisor mode after instruction emulation" and that `MemRetryDSI` tests `andis. r28,r31,0xc030`): a **first-level DSI never pages**. The handler (entry `00f132c0`) re-executes the faulting access in the FDP/MemRetry leaf table `[0x00f158f8,0x00f15edc]` with DR on and returns to pc+4. Paging happens only on a **nested** DSI inside the leaf (`00f135a0` MRDataStorageInt -> PutPTE, or ecDataPageFault -> ptch 420). Our native lane serves the leaf's `[0,RAMSize)` access flat, so the nested DSI never happens ([Fable](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5711782536)). **[#1621](https://github.com/khawkins98/NewSheep/issues/1621) mini-M3** tested this: forcing the 64 leaf PCs to `CANONICAL_SLOW` for EAs in `[0fc00000,10000000)` gave, inside T, 1,022 nested DSIs to `00f135a0` (dsisr `40000000`), 1,022 completed retries, sel 5 = 1,022, KDP Create +2,172 = sel 7, 0 band resumes at pc+4, no FATAL and no bomb within 150 s (VERIFIED T log lines). Its control C did **not** reproduce W2a's ring break under host load 32-101, so every C-vs-T comparison is VOID ([mini-M3](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5712090718), [PM check](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5712100980)). Precedent not cited on [#1621](https://github.com/khawkins98/NewSheep/issues/1621): the [#1451](https://github.com/khawkins98/NewSheep/issues/1451) md1-r2 run (2026-09-14) already showed the same `00f132c0` -> leaf `00f15ed8` -> `00f135a0` chain on the `0x10000080` storm, with no `$FE06` call between faults.

Date: `2026-09-17` · Boots: `4 (C14, T14, W2a, W2b)` · Instrument: `ARENA-UNBACKED-FAULT + NS_PHYS_WRITE_WATCH + NS_EXIT_RAMDUMP` · Evidence: `/Users/Shared/macemu/dumps/i1621-t14-20260917/`, `i1621-w2-20260917/` · Source: [#1621 T14](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5709194709), [W2](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5709845736)

> ⚠ **CROSS-REFERENCE 2026-09-23 — refuted as a *fix*, shown *necessary* in the recipe.** Do not read
> this row as "drop the floor". In the full FINDER-VM-ON-RECIPE gate set, removing
> `NS_M18_ARENA_PAST_RAM_FAULT_FLOOR=bank0` ([#1883](https://github.com/khawkins98/NewSheep/issues/1883) arm TF) brought back `SIGSEGV ea 0x440098000053` in
> `ppc_data_read_4`, at terminal `$FE06` ordinal 269,327 against the control's 374,285. Verdict
> `NECESSARY-AS-PREDICTED`, n=1, VERIFIED
> ([result](https://github.com/khawkins98/NewSheep/issues/1883#issuecomment-5795721905),
> [`newworld-boot/I1883-GATE-ABLATION-PLAN.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I1883-GATE-ABLATION-PLAN.md)).
> ⚠ **Updated 2026-09-24:** the floor is **default-on since PR [#1962](https://github.com/khawkins98/NewSheep/issues/1962)** (with the gate and
> `NS_MEMRETRY_TOKEN_ROUTE`), so deleting the env line no longer removes it. The opt-out is
> `NS_M18_ARENA_PAST_RAM_FAULT_FLOOR=0`; [#1962](https://github.com/khawkins98/NewSheep/issues/1962)'s `optf` arm with it died the same way (`ea 0x440098000053`,
> `r29 680a5560`, terminal `$FE06` 269,309, n=1, VERIFIED, [result](https://github.com/khawkins98/NewSheep/issues/1883#issuecomment-5801286598)).

### `1621-VSID-300000-IS-SR0-LOW-RAM` — CLOSED / REFUTED

**Claim:** the VSID `0x300000` PTEs the NK installs (1,862 on C13, including `9800003f 083fa113` at `0fffbd40`) belong to SR0 and map low-RAM logical pages `0x0f7ee000`-`0x0fef8000` (the A4-origin comment, the T14 commit note, the census positive-control note).

**Refuted (VERIFIED).** W2a's canonical event #18 records `ea 3fef5000 -> pa 083fa000` for that PTE, and the NK FlatPageList decode (base `0037c000`, logical-page index with origin 0) has row `0x3fef5` as InHTAB -> PTE@`0fffbd40` -> pa `083fa000`. VSID = segment<<20 fits every VSID seen (`0x800000` <-> the frame buffer at `0x81000000`). The pages are segment 3, EA `0x3f4ec000..0x3fef8000`. The physical collision at `0x0fffbd40` is unaffected: the HTAB slot is the same bytes whatever the VA.

**Scope:** one arm; statements elsewhere that say "SR0" or "pages f7ee-fbff" for these PTEs are withdrawn by this row. Arm: ROM 9.0.1 NewWorld v02.27 x guest VM ON x `heavy-finder-v0227-vmon`, 256 MiB.

Date: `2026-09-17` · Boots: `0 (W2a log + C14/W2b RAM dumps)` · Instrument: `NS_PHYS_WRITE_WATCH CANON records + offline FlatPageList decode` · Evidence: `/Users/Shared/macemu/dumps/i1621-static-falsify-20260917/` · Source: [#1621 static checks](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5710285724)

### `1621-ROUTE1-DAR-0005F560-IS-WRONG` — CLOSED / REFUTED

**Claim:** every `[ARENA-UNBACKED-FAULT] route#1 ea=98000053` line is followed by an outcome with `dar=0005f560`, so our route delivers a DSI with the wrong DAR and the guest bombs on that, not on the dereference.

**Refuted as a receipt-credit artefact (VERIFIED from source at `830e8f0bf` and from logs).** `ns_arena_unbacked_fault_consider` only sets a pending flag; the receipt `ns_arena_unbacked_fault_outcome` is called only from the `PPC_CANONICAL_DR1_REQUIRE_COMPLETED` macro. The faulting `lwzx` at `680a5560` runs through `execute_loadstore`, whose scalar `FaultPrepared` branch delivers the DSI without calling the receipt, so the flag survives and is consumed by the next macro-path DSI. `guest_dsi_live.cpp` `prepare_fault` aborts on any fault whose DAR differs from the request EA, so the route's own DSI can only carry `98000053`. The same pairing appears in T11, C14, T14, W2a and W2b.

**Not witnessed:** no log line prints the scalar-path DSI's DAR, and which instruction took the `dar=0005f560` DSI is NOT MEASURED. The SUMMARY `outcomes` line under-counts and mislabels the route's own DSI. [#1609](https://github.com/khawkins98/NewSheep/issues/1609)'s reroutes share this receipt blindness.

Date: `2026-09-17` · Boots: `0` · Instrument: `source read + existing logs` · Evidence: `/Users/Shared/macemu/dumps/i1621-static-falsify-20260917/` · Source: [#1621 static checks](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5710285724)

### `1621-PROVIDER-PAGE-REFUSED-IS-PAGING-SIGNAL` — CLOSED / REFUTED

**Claim:** the `[NW-VM-PROVIDER-PAGE] REFUSED` count (e.g. 1,768 / 1,960 / 2,090 across the [#1620](https://github.com/khawkins98/NewSheep/issues/1620)/[#1621](https://github.com/khawkins98/NewSheep/issues/1621) arms) measures how far the guest pager got, or how often paging failed.

**Refuted (PM-accepted in adversarial reflection #3; the REFUSED = sel 7 equality is VERIFIED on C13).** The line comes from NewSheep's own ptch 420 provider seam, which is a no-op when `RAMBase==0`. Its count equals sel 7 (e.g. 2,090 = 2,090 on C13), so it carries no information beyond the selector census and says nothing about success or failure of a page-in.

**Scope:** stop reading REFUSED as progress; use the selector census (sel 5/7/8) instead. Earlier comparisons that cite REFUSED counts are valid only as sel 7 counts.

Date: `2026-09-17` · Boots: `0` · Instrument: `source read` · Evidence: `#1621 reflection #3` · Source: [#1621 reflection #3](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5710139902)


> ⚠ **2026-09-24:** since PR [#1968](https://github.com/khawkins98/NewSheep/issues/1968) the seam is skipped at `RAMBase == 0`, so on current main the
> per-arrival `[NW-VM-PROVIDER-PAGE] REFUSED` lines no longer print by default (one `SKIPPED` line
> instead; `NS_NW_VM_PROVIDER_PAGE_PHYS_ZERO_SEAM=1` restores them). REFUSED counts exist only in
> pre-[#1968](https://github.com/khawkins98/NewSheep/issues/1968) logs.

### `1621-BAND-DSIS-ARE-A-PAGER-FAILURE` — CLOSED / REFUTED

**Claim:** on the T14/W2a floor arm the 753,484 post-publish band DSIs with 0 page-ins and unchanged KDP Create/Delete show the guest VM pager failing, declining, or treating the band as a probe miss (the design note's pre-registered M2 refutation shape, "the T14 pattern repeats", and T14's "caused no page-ins").

**Refuted: the pager is never asked (mechanism VERIFIED inside one arm; comparison to its control VOID).**
- W2a (VERIFIED from its log): 0 completed band transactions, and all 753,484 band DSIs resume the arena at fault pc+4 with the same r24; handler entry `00f132c0`; the three link writes come from the FDP store leaf `00f15eb8` ([W2](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5709845736)).
- NK source (PM-verified lines, `powermac-rom` `NKInterrupts.s`): a first-level DSI emulates the access in an FDP leaf and `sc -3` returns to supervisor mode after the emulation; only a nested DSI inside the leaf reaches `MRDataStorageInt` -> PutPTE / ecDataPageFault -> ptch 420 ([Fable](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5711782536)). Our native lane serves the leaf's `[0,RAMSize)` access flat, so no nested DSI is raised and ptch 420 is never entered. DSISR/DAR bits, context, and descriptor-0 handling are consulted only on the nested fault, so they are not the cause.
- [#1621](https://github.com/khawkins98/NewSheep/issues/1621) mini-M3 T (`NS_MINI_M3=1`, branch `diag/1621-mini-m3` @ `744e2ca07`, VERIFIED T log lines): with the 64 leaf PCs forced to the canonical route for EAs in `[0fc00000,10000000)`, 1,022 of 1,022 forced accesses took a nested DSI to `00f135a0`, ptch 420's bus-error handler ran 1,022 times, sel 5 = 1,022, KDP Create rose by 2,172 (= sel 7), created - deleted = valid PTEs, 0 band resumes at pc+4, and no FATAL or bomb within 150 s ([mini-M3](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5712090718), [PM check](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5712100980)).

**Scope and limits.** The mini-M3 control C ran under host load 32-101, did not reproduce W2a's ring break or bomb, and is VOID under its own rule, so "more page-ins than C" is SUSPECTED; the T-internal chain is the evidence. The mini-M3 README's "vector 8" dispatches are VBR offset 0x8, i.e. vector 2 (bus error, where ptch 420 installs `+0x4448`), not vector 8. Precedent: [#1451](https://github.com/khawkins98/NewSheep/issues/1451) md1-r2 (2026-09-14) recorded the same `00f132c0` -> leaf `00f15ed8` -> `00f135a0` shape for the `0x10000080` storm with no `$FE06` between faults. Whether page-in continues past 150 s, what bombs next, and whether the ring stays intact under a translated walk are NOT MEASURED. Arm: ROM 9.0.1 NewWorld v02.27 x guest VM ON x `heavy-finder-v0227-vmon` (`photoshop701-clean-benchmark-v2.dsk`), 256 MiB, 150 s.

Date: `2026-09-17` · Boots: `2 (mini-M3 C VOID, T) plus W2a/W2b logs` · Instrument: `NS_PHYS_WRITE_WATCH BAND-DISPOSITION + NS_MINI_M3` · Evidence: `/Users/Shared/macemu/dumps/i1621-w2-20260917/`, `i1621-mini-m3-20260917/` · Source: [Fable](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5711782536), [mini-M3](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5712090718)

### `1639-RUNDIAGS-IS-THE-M3-BAND-BASE` — CLOSED / WITHDRAWN

<!-- CLAIM-REF: 1639-RUNDIAGS-IS-THE-M3-BAND-BASE status=WITHDRAWN -->

**Claim:** RunDiags should be the base for [#1621](https://github.com/khawkins98/NewSheep/issues/1621) M3 because it aligns `$1EF8` with the QEMU oracle
(`0fa23000`), so the guest is no longer told about `[0fa23000,0fc00000)`, which the NK never maps.
The claim was adopted into the HANDOFF main line on 2026-09-17 on reasoning, before the VM-on pair
reported.

**Withdrawn (VERIFIED, n=1 per arm).** On the frontier arm the gate changed nothing measured:
3C / 3T sel 7 = 1,591 / 1,591, sel 8 = 33,511 / 33,748, sel 20 = 6,899 / 6,899, SDR1 `0fe0001f`
on both, screen PARK on both with the same hash, and no crash on either
([3C/3T](https://github.com/khawkins98/NewSheep/issues/1639#issuecomment-5713514319)). 3T's
readout confirmed `usable=0fa23000`, so the gate did take effect. The re-scoped M3-band leaves
`[0fa23000,0fc00000)` flat behind an exclusion counter, which covers the same hazard without
RunDiags ([re-scope](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5716476008)).
On VM-off `newworld-e2e` the gate also carries a shutdown SIGSEGV at `ea=0x4400c08df9e1` (3/3
gate-on, 0/1 gate-off control), and it needs `NS_M18_VECTOR_LANE=0` to boot
([r24 ring](https://github.com/khawkins98/NewSheep/issues/1639#issuecomment-5716410769)).

**Scope and limits.** This withdraws RunDiags as the M3 base only. It does **not** withdraw
RunDiags as a default-on candidate for NewWorld ROMs. That is a separate [#1639](https://github.com/khawkins98/NewSheep/issues/1639) track, gated on
the five prerequisites in [Ken's comment](https://github.com/khawkins98/NewSheep/issues/1639#issuecomment-5713558215):
explain the shutdown SIGSEGV, 8.6 `make e2e` gate-on, clean `task-observer`, VM-on exit-dump pair,
n=2. The 3C/3T pair did not read the exit dumps (VMGlobals, MemTop after VM, ring, KDP): NOT
MEASURED. Whether the layout matters once M3-band translates the band is NOT MEASURED. Arm: ROM
9.0.1 NewWorld v02.27 x guest VM ON x `heavy-finder-v0227-vmon`
(`photoshop701-clean-benchmark-v2.dsk`), 256 MiB.

Date: `2026-09-17` · Boots: `2 (3C, 3T)` · Instrument: `VM-SEL-CENSUS + ROM-RUN-DIAGS readout` · Evidence: `/Users/Shared/macemu/dumps/i1639-rundiags-20260917/rerun/` · Source: [#1639 3C/3T](https://github.com/khawkins98/NewSheep/issues/1639#issuecomment-5713514319)

### `1648-EXIT-RAMDUMP-SURVIVES-THE-FATAL-PATH` — ⛔ WITHDRAWN 2026-09-17 ([#1653](https://github.com/khawkins98/NewSheep/issues/1653)), was asserted by [#1648](https://github.com/khawkins98/NewSheep/pull/1648) — `NS_EXIT_RAMDUMP` did NOT write a usable image on the fatal host-SIGSEGV path; it wrote a 0-byte file on 9 of 9 such runs

> ⛔ **WITHDRAWN 2026-09-17 ([#1653](https://github.com/khawkins98/NewSheep/issues/1653)).** [#1648](https://github.com/khawkins98/NewSheep/issues/1648) shipped `NS_EXIT_RAMDUMP` documented as writing guest
> RAM "at exit (NSExitDump chain, **including the fatal-SIGSEGV QuitEmulator path**)". The chain
> does run on that path — the `[EXIT-RAMDUMP]` result line is printed, followed by `[DUMP-DONE]`
> and the `[DUMP-REGISTRY]` census — but the **write returns 0** and the file is empty.
> WITHDRAWN: "the exit RAM dump is available on the fatal path". SURVIVES: every [#1648](https://github.com/khawkins98/NewSheep/issues/1648) reading
> taken on a clean exit (its I3 arm ended at timeout, so its "the RAM image is written" result was
> measured on a path where it is true, then generalised in the catalogue prose).

**Claim under test.** *Does an armed `NS_EXIT_RAMDUMP` produce a readable image when the run dies
by host SIGSEGV?* **No, it produced a 0-byte file.**

**THE DISCRIMINATOR IS THE HOST SIGSEGV, AND IT IS PERFECT.** Across every retained run under
`/Users/Shared/macemu/dumps/` that armed the gate (n=23): **9 of 9** runs whose `boot.log` contains
a host `SIGSEGV` printed `wrote=0 SHORT-WRITE` and left a 0-byte `.bin`; **14 of 14** runs without
one wrote the full 268,435,456 bytes. The split is visible **inside one directory on one binary** —
`i1621-m3-band-20260917/` C1,C2 = 0 and T1,T2 = full.

**MECHANISM (VERIFIED, in source and in band).** The dump ran **after guest RAM had been freed**.
`Quit()` (`main_unix.cpp`) calls `vm_mac_release(RAMBase, RAMSize)` and only then `exit()`, so
libc's atexit chain — where `ns_exit_ramdump` was registered — executes against a released mapping.
A host SIGSEGV reaches `exit()` **through** `QuitEmulator()`/`Quit()`; the `NS_TERM_DUMP` drain
path calls `exit()` directly and never enters `Quit()`, which is exactly why clean exits wrote a
full image and SIGSEGV exits wrote none.

**IN-BAND WITNESS (2026-09-17, `i1653-dumpfix-20260917/C`).** With the instrument rewritten to
write in chunks and count what it cannot read, the same arm printed
`wrote=0 unreadable=268435456 io_failed=0 image=268435456 HOLES` and
`unreadable host pages: runs=1 first_pa=00000000 errno=14 (Bad address)` — **one hole covering the
entire image**, not a stray page. `RAMBaseHost` was still non-NULL (the separate `NO-RAM-BASE`
outcome did not fire), so the pointer survived and the mapping did not.

**WHY THE OLD CODE LOST EVERYTHING RATHER THAN MOST.** It issued one
`fwrite(RAMBaseHost, 1, RAMSize, f)` over the whole span, and `write(2)` is **all-or-nothing
against `EFAULT`**. Reproduced standalone on this host: a 256 MiB anonymous mapping with a single
`PROT_NONE` page inside it returns `wrote=0 errno=14`; with no hole it writes all 268,435,456
bytes. So even a one-page defect would have cost the whole image; here the defect was the whole
mapping.

**WHAT IT IS NOT.** It is **not** "abort() skips atexit" — the handler demonstrably runs and prints.
It is **not** signal-handler context: the same standalone program dumps the full image from inside a
SIGSEGV handler when there is no hole. It is **not** disk space (113 GiB free) and **not** a
`RAMBaseHost == NULL`, which the rewritten instrument now reports as a distinct `NO-RAM-BASE`
outcome rather than as `wrote=0`.

⚠ **WHAT DID NOT HAPPEN / NOT ESTABLISHED.** This is **not** "abort() skips atexit" — the handler
ran and printed on every affected arm. It is **not** signal-handler context: the standalone program
dumps a full image from inside a SIGSEGV handler when the mapping is intact. It is **not** disk
space (113 GiB free) and **not** a null `RAMBaseHost`. **Not established:** whether any *other*
atexit consumer of guest memory is reading released RAM on this same path — plausible from the same
ordering, unmeasured here, and not claimed.

**COST OF THE WRONG CLAIM.** The [#1621](https://github.com/khawkins98/NewSheep/issues/1621) Option 1 decision pair produced four 0-byte dumps, so the
translated `[$378]` ring check and the offline Model T vs Model B `frames.py` comparison had **no
input** and were recorded as NOT MEASURED — the M3-paged decision input did not exist.

**FIX (two parts; the first alone is not enough and its own first run proved that).**
(1) `Quit()` now takes the image **before** `vm_mac_release`, at the existing
"must run before ExitAll()/vm_mac_release" site, and the writer is once-guarded so the surviving
atexit registration cannot `O_TRUNC` the good image afterwards. The atexit registration remains the
fallback for exit paths that never enter `Quit()`. (2) The writer itself is now 1 MiB `pwrite`s
with a per-4-KiB-page retry inside any failing chunk, then `ftruncate` to `RAMSize`: file offset
still equals guest PA, the image is always `RAMSize` bytes, one bad page costs one page, and an
unreadable range is **named** in the log instead of silently becoming a 0-byte file. Diagnostic
path only; opt-in via `NS_EXIT_RAMDUMP`; no emulator default moves.

Date: `2026-09-17` · Boots: `2` (the `i1653-dumpfix` C/T pair, which produced the in-band witness;
the correlation itself is an archive re-read of 23 retained runs plus a standalone host
reproduction) · Instrument: `NS_EXIT_RAMDUMP` (rewritten) · Evidence:
`/Users/Shared/macemu/dumps/i1621-option1-20260917/`, `/Users/Shared/macemu/dumps/i1621-m3-band-20260917/`,
`/Users/Shared/macemu/dumps/i1653-dumpfix-20260917/` · Issue [#1653](https://github.com/khawkins98/NewSheep/issues/1653)

### `1691-VMON-DESKTOP-SURVIVES-TO-THE-CAP` — ⛔ PARTLY WITHDRAWN 2026-09-19 (same day it was written), asserted by [#1743](https://github.com/khawkins98/NewSheep/pull/1743)/[#1740](https://github.com/khawkins98/NewSheep/pull/1740) — the desktop DOES render completely; "and stays up to the 900 s cap" does NOT hold on canonical prefs

> ⛔ **WITHDRAWN half: "STAYS UP".** `HANDOFF.md` §1 and the recipe's header claimed a VM-on
> Finder desktop that *"renders completely and STAYS UP"*, ended only by our own 900 s cap. A
> canonical-prefs run of the published recipe **died at ~755 s on `SIGSEGV`**, `EXIT=70`,
> `TIMED_OUT=0` — **a fault, not the cap**.
> ★ **SURVIVING half: "RENDERS COMPLETELY".** It does, and this run is the strongest instance
> yet: `t750.png` is a full Mac OS 9.2 desktop — File/Edit/View/Window/Special/Help drawn, the
> Finder application menu, a live clock, the `untitled`/`Unix` volumes, Sherlock 2 and the whole
> Browse-the-Internet icon column, and an **open AppleWorks 6 window** listing 6 items. Frame
> opened and viewed, not inferred from a hash.

**Claim under test.** *Does the recipe's §1.3 arm, with [#1703](https://github.com/khawkins98/NewSheep/issues/1703)'s gate armed, survive to the 900 s
cap?* **No. On canonical prefs it dies on the next flat-accessor site along.**

**⛔ THE GROUND FOR DISCOUNTING THE KNOWN COUNTER-INSTANCE IS GONE.** `HANDOFF.md` discounted the
third gate-armed run (`i1691-drive3-20260919`) — which died 59.0 s past settle at
`ea 0x4000102d64e8` — because it *"carries deviated prefs (`mousebus adb`) and four extra
diagnostics, so it is a counter-instance, not a rate"*. **The same EA has now reproduced with
neither deviation.** VERIFIED from the run's own retained files:

| | reading | where |
|---|---|---|
| prefs | **no `mousebus` line** (`prefs_file_md5=4aaa5a621f402bd077d10bd4cf1a03af`, `visual-park-v0227.prefs`) | `S/prefs`, `S/launch` |
| env | **zero deltas** from recipe §1.3 — the same 15 `--setenv` values, no extras | `S/launch` `env=`, `S/launcher.out` |
| binary | `8935fee53`, `git_dirty=no`, `binary_md5=341468c3532a95aa675886eb8acf7e12` | `S/launch` |
| guest | `[SYSV] osVersion=0x0922 (9.2.2)` | `S/boot.log:7770` |
| settle | `[BOOT] idle frontApp='Finder' … title='Desktop'` **558.2 s**; `[READY] desktop settled` **581.8 s** | `S/boot.log:7771,7917` |
| [#1703](https://github.com/khawkins98/NewSheep/issues/1703) | `[EXTFS-ICON] buf=102d5e00 len=256 verdict=REFUSED reason=no-translation pa=089a2e00 arch=1` — fired once, refused correctly; **[#1691](https://github.com/khawkins98/NewSheep/issues/1691) did NOT recur** | `S/boot.log:8966` |
| death | `SIGSEGV`, `ea 0x4000102d64e8`, historical raw `host-sym _ZL12ReadMacInt32j+0x50` at ~755 s (**the offset is unverified; cite the EA and symbol name, or use `host-atos` for an instruction**) | `S/boot.log:9056-9059` |
| how it ended | `EXIT=70 TIMED_OUT=0` — **a fault, not the cap** | `S/launcher.out` |

`8935fee53` is an ancestor of today's tip and `git diff 8935fee5..origin/main -- SheepShaver/src
shared` is **empty**, so the binary is the current emulator source; the six intervening commits are
docs and tools only.

**★ THIS IS [#1760](https://github.com/khawkins98/NewSheep/issues/1760) §1b's OWN PREDICTION, REPRODUCED.** That section says *"[#1703](https://github.com/khawkins98/NewSheep/issues/1703) fixed one site; the
next one along is 1.7 KiB away"*. `0x102d64e8 − 0x102d5e00 = 0x6e8 = **1,768 bytes***. The refused,
handled site and the fatal one are **1,768 bytes apart**, in the same contiguous logical region at
consecutive physical pages. The fix worked at its site and the class stepped one buffer along.

**⛔ DO NOT DERIVE A NEW RATE FROM THIS.** What is measured: **four** gate-armed runs are now on
disk — `i1691-ctct-20260919/T1`, `.../T2` (ended by the cap), `i1691-drive3-20260919` (died 59.0 s
past settle, deviated prefs), and this one (died ~174 s past settle, canonical prefs). What is
**NOT** measured: the denominator, the definition of a gate-passing attempt (the recipe's §6
withdraws the last rate headline for exactly that reason), and whether the two cap-ended runs would
have faulted later. "2 of 3", "3 of 4" and "2 of 2" are all unfalsifiable until that denominator is
written down. **A survival figure on this arm is a floor on one run, never a lifetime.**

**What did NOT happen.** No `[GUEST-DATA-MMU] FATAL` (the [#1704](https://github.com/khawkins98/NewSheep/issues/1704) composite-write wall did not fire —
`NS_M18_COMPOSITE_APERTURE_WRITES=1` was armed). No recurrence of [#1691](https://github.com/khawkins98/NewSheep/issues/1691)'s own `0x102d5e00` fault —
the gate refused it in band. No timeout. No `mousebus` deviation. No extra diagnostics. Nobody
drove the desktop: **no click or keystroke has still ever been delivered on this arm.**

**⚠ ONE LIMIT ON THIS RUN ITSELF, STATED RATHER THAN RESOLVED.** Its `during` load gate reports
`verdict=INVADED mean=7.18 max=14.51`, past the void rule the recipe's §4 proposes
(`mean > 6 or max > 8`) — and it reached a complete desktop anyway, against §4's *"on an invaded
host it is 0 for 3"*. Either the proposed void rule or §4's causal reading needs re-deriving; this
row does not pick one. ⚠ The load rose from `load5 3.72` at launch to `14.51` near the end, so
"invaded late" and "invaded throughout" are not separated here either.

Date: `2026-09-19` · Boots: `1` (an authentic canonical-recipe run by a newcomer agent; this row is
an offline read of its retained artefacts, **0 boots by the author**) · Instrument: none added —
the recipe's own §1.3 env · Evidence: `/Users/Shared/macemu/dumps/ken-watch2-20260919/` (run dir
`S/`) · Issues [#1691](https://github.com/khawkins98/NewSheep/issues/1691), [#1695](https://github.com/khawkins98/NewSheep/issues/1695), [#1760](https://github.com/khawkins98/NewSheep/issues/1760)


> ⚠ **ADDENDUM 2026-09-24 — two later runs DID survive to the cap; the withdrawal is unchanged.** [#1883](https://github.com/khawkins98/NewSheep/issues/1883)'s
> regression-check run `B1` (`origin/main` `0e85f29c1`, recipe §1.3 verbatim) reached `[READY]` at 434.3 s
> and ran to the 900 s cap with 0 `SIGSEGV` and a complete desktop at `t870`
> ([result](https://github.com/khawkins98/NewSheep/issues/1883#issuecomment-5801741324)). [#1958](https://github.com/khawkins98/NewSheep/issues/1958)'s
> `vmon-i1958-S` (binary `aa4324179`, md5 `3707a83c…b17d`, which carries [#1932](https://github.com/khawkins98/NewSheep/issues/1932)-[#1934](https://github.com/khawkins98/NewSheep/issues/1934), [#1946](https://github.com/khawkins98/NewSheep/issues/1946), [#1772](https://github.com/khawkins98/NewSheep/issues/1772) and
> [#1971](https://github.com/khawkins98/NewSheep/issues/1971)'s new guards; recipe §1.3 plus `NS_M18_GUEST_BUFFER_CENSUS=1`, `--timeout 900`) reached
> `[READY]` at 451.9 s and was ended by the 900 s cap: 0 `SIGSEGV`, 0 `[GUEST-DATA-MMU] FATAL`, `$AF0`
> ending `0000`, `t895.png` a full desktop. So it ran past the ~755 s point where this row's `S` died.
> **Each is n=1 on its own binary, both hosts INVADED, not a rate, and not attributable to one PR:** `S` was on
> `8935fee53`, before [#1772](https://github.com/khawkins98/NewSheep/issues/1772), and [#1772](https://github.com/khawkins98/NewSheep/issues/1772) is in both later binaries (`git merge-base --is-ancestor`);
> on the [#1958](https://github.com/khawkins98/NewSheep/issues/1958) run no [#1971](https://github.com/khawkins98/NewSheep/issues/1971) site received an
> above-RAM pointer on that run (633 SERVED, 0 REFUSED)
> ([result](https://github.com/khawkins98/NewSheep/issues/1958#issuecomment-5802014528)). "Stays up" is
> still not a property of the arm, and nobody has run past 900 s or driven the desktop.

### `1937-6806E244-IS-THE-FAULT-SITE` — CLOSED / REFUTED

**Claim:** the arena address `0x6806e244` carried by the [#1937](https://github.com/khawkins98/NewSheep/issues/1937) Q1c "address error" frame is the site that raised the exception (the issue body asked "what raised the exception at `0x6806e244`").

**Refuted offline (VERIFIED, 0 boots).** `0x6806e244` is the arena alias of ROM `0x5036e244`, the instruction after `beql cr7,0x5036e2a0` at `0x5036e240`. `0x5036e2a0` is the 68k emulator's `$E` exception-frame builder (`mflr r5; …; bl 0x5036d7a8; addi r1,r1,-0x310; …; stw r5,4(r1)`), so its return address lands at F+0xc of every frame it builds. Re-counted 2026-09-23 with `scanframes.py`: 39 `$E`-shaped matches across the three dumps, 38 with `0x6806e244` at F+0xc. The 39th (Q1b `0x0f71b578`, SR `5018`) overlaps the real frame at `0x0f71b5d8`. Interrupt (code 0) frames carry it too. The faulting instruction is the CB PC at F+0x114: `0x500e4d08` (`lwz r12,0xc(r4)`, ROM CFM) in Q1c, with `r4 = 0x75a00000` read from the field at `0x0080574c`. The NK raised cause `0x12` (`ecDataInvalidAddress`), which `$FE07` declines, and the mapper at `0x00047b96` turned it into `SysError(2)`.

**Also closed by the same decode:** the frame's DAR slot (F+0x4c) is stale in every code-0x12 frame checked, so it must not be read as the EA. This is a different protocol end from [#1603](https://github.com/khawkins98/NewSheep/issues/1603)'s `$FE07` DAR probe (`0x5036e3f8`), which only code `0x14` reaches.

**Not established:** who wrote the bad field (see `addresses.tsv` `0x00805748`); which of the two NK `0x12` producers fired. Arm: ROM 9.0.1 NewWorld v02.27 x guest VM ON x `photoshop701-clean-benchmark-v2.dsk`, 256 MiB.

Date: `2026-09-23` · Boots: `0 (3 RAM-at-exit dumps)` · Instrument: `capstone + scanframes.py + tools/m68k-dis.py` · Evidence: `/Users/Shared/macemu/dumps/i1937-decode-20260923/` · Source: [#1937](https://github.com/khawkins98/NewSheep/issues/1937#issuecomment-5795531230)

### `1937-BOMB-HAS-A-COMMIT-ONSET` — CLOSED / REFUTED (n=1 OLD run; load not separated)

**Claim:** the pre-`[SYSV]` extension-load bomb on the VM-on recipe arm was introduced by a commit in `5a53e009c..0e85f29c1`. The zero-boot onset census had it SUSPECTED: 0 such bombs in 18 full passes from 2026-09-18 to 2026-09-20, then 4 bombs in 8 full-exposure runs from 2026-09-21 to 2026-09-23. It also noted that host load tracked that shift as closely as commit order did.

**Refuted under the pre-registered rule (VERIFIED).** [Pre-registration](https://github.com/khawkins98/NewSheep/issues/1937#issuecomment-5795765657): OLD = `5a53e009c` (the T4 commit, clean pass on 2026-09-20), NEW = `0e85f29c1`, interleaved, recipe §1.3 env plus `NS_DSI_BAND_CENSUS=1`, stop early once an OLD run bombs. O1 (OLD, sha256 `45792ff9…`, lease identity OK, all five arming receipts present) did not print `[SYSV]`. `$AF0` went `ffff→0002` at 168.5 s. Frames show a half-drawn "Sorry, a system error occurred / address error" from t210 to the cap, and the exit dump holds one code-0x12 `$E` frame with ia `0x500e02f8`. Rule "OLD ≥1 bomb" means no commit onset, so no bisect.

**Scope and limits.** n=1 OLD run. O1's during-run load was INVADED (mean load5 5.68, max 10.84), and the rule has no load clause for this outcome, so **intermittency versus load is not separated**. N1 was not scored when the result was posted; O2..N5 were not run. [#1937](https://github.com/khawkins98/NewSheep/issues/1937) is now carried as the prime suspect for the host-timing class ([#1938](https://github.com/khawkins98/NewSheep/issues/1938)): the corrupted CFM field in Q1c holds an IEEE double equal to 340.27 s at 25 MHz, against a bomb at about 340.5 s. That link is SUSPECTED; the writer is not identified.

⚠ **UPDATED 2026-09-25: the refutation now has n=8+8 (VERIFIED).** A pre-registered interleaved pair on one host and date, OLD `5a53e009c` vs NEW `be0115439`, 8 rounds each, recipe §1.3 env verbatim, 600 s cap: pre-`[SYSV]` failure of any kind OLD 2/8, NEW 3/8; clean to cap 3/8 each; post-READY failure OLD 3/8, NEW 2/8. Under the registered rule this is "both fail at similar counts": the bomb needs no commit after 09-20. It cannot exclude a moderate binary effect. Four rounds ran INVADED after an amendment that made load record-only. The date/host follow-on is withdrawn (`1937-ONSET-IS-THE-MACOS-27-UPGRADE`). [Result](https://github.com/khawkins98/NewSheep/issues/1937#issuecomment-5829725365); evidence `/Users/Shared/macemu/dumps/i1937-bisect-20260925/`.

Date: `2026-09-23` · Boots: `1 (O1)` · Instrument: `recipe §1.3 env + NS_DSI_BAND_CENSUS=1 + NS_EXIT_RAMDUMP` · Evidence: `/Users/Shared/macemu/dumps/i1937-onset-pair-20260923/` · Source: [#1937](https://github.com/khawkins98/NewSheep/issues/1937#issuecomment-5799624571)
### `1882-WRITER-IS-WATCH-BLOCK-000B7174` — ⛔ WITHDRAWN 2026-09-23 (was SUSPECTED)

<!-- CLAIM-REF: 1882-WRITER-IS-WATCH-BLOCK-000B7174 status=WITHDRAWN -->

**Claim.** The guest block at `0x000b7174`, credited by every `[WATCH] … type=C` record in W2, is the
code that stored into the NK window.

**Withdrawn (VERIFIED, run X2).** `0x000b7174` is the `bctr` of CFM glue `0x000b7160` into
DriverServicesLib `SynchronizeIO` (ROM `0x50188878`: `eieio; blr`). The PIO loop calls it after every
`sth` through `jit_interp_one`, so a change-detecting watch reports each store one record late, and
credits host `Time` writes to the same record. `NS_M18_TRACEDB_JIT` recorded all 256 stores into the
watched NK windows from 16 writer PCs at `0x000b52bc..0x000b53ac`, inside the keylargo-ata AIM PIO read
routine `0x000b5288`. The data was `'sfnt'` Palatino font resources read into a System-heap handle.
**Instrument lesson:** `[WATCH] type=C` names the block running when a change is detected, not the
storing instruction.

Arm: ROM 9.0.1 NewWorld v02.28 × guest VM off (StartVM stub) × private
`photoshop701-clean-benchmark-v2.dsk` clone × `run_photoshop_smoke.py`. Date: `2026-09-23` · Boots: `3`
guest boots (X1b, X2, X3) plus 1 harness void · Evidence: `/Users/Shared/macemu/dumps/i1882-watch2-20260923/`
· Source: [#1882 comment](https://github.com/khawkins98/NewSheep/issues/1882#issuecomment-5787258994)

### `1621-FLAT-SHARE-IS-A-DEFECT-RATE` — WITHDRAWN 2026-09-23 ([#1621](https://github.com/khawkins98/NewSheep/issues/1621) reopen; PR [#1924](https://github.com/khawkins98/NewSheep/issues/1924))

**Claim:** the `[REALM-SPLIT]` figure "98.4% of post-publish arena DR=1 traffic is served flat" (range
~98.3–98.6% across runs) measures the [#1621](https://github.com/khawkins98/NewSheep/issues/1621) defect: the share of guest accesses our lanes serve
wrongly.

**Withdrawn (VERIFIED from source and the [#1621](https://github.com/khawkins98/NewSheep/issues/1621) rescope).** The figure is printed by
`ns_realm_split_report()` in `ppc-execute.cpp` ([#1669](https://github.com/khawkins98/NewSheep/issues/1669)) as `[REALM-SPLIT] FLAT-SHARE arena_dr1
flat=348290180 of 353862564 = 98.4253%` (`A1/boot.log`). It counts **interpreter-lane** arena DR=1
verdicts that were **not walked**. That count folds together three classes:
- AGREE-IDENTITY: flat, and correct.
- BOTH-BLIND: no architectural mapping either.
- BLIND-REMAP: a live mapping we ignored. Only this class is the defect.

So it is a **work-scope meter**: how much traffic a translation fix would have to touch. It is not a
defect rate, and it says nothing about the other lanes.

**Not measured (as of 2026-09-23):** the BLIND-REMAP share itself. [#1749](https://github.com/khawkins98/NewSheep/issues/1749)'s `NS_M18_FLATMAP_CENSUS` is in the tree
default-off and unrun. The 2026-09-17 census is uninterpretable (`1621-FLAT-VS-ARCH-CENSUS-IS-UNRUN`).
⚠ **Updated 2026-09-24: now measured.** The [#1976](https://github.com/khawkins98/NewSheep/issues/1976) EFF census found 0 AGREE-IDENTITY and 213.7 M BLIND-REMAP
on the interpreter lane (n=2, one VM-on arm; its scored run's flat share reads 98.7%, outside the
range quoted above) ([result](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5802750656)), and the S0 per-lane census found IDENTITY = 0 wherever a
lane had an in-window witness ([results](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5807472580)). The withdrawal stands: the flat share is
still a work-scope meter, and REMAP is exposure, not measured corruption.
**What this does NOT withdraw:** that flat serving ignores the guest map. That class is live and
reopened as [#1621](https://github.com/khawkins98/NewSheep/issues/1621) (all lanes, VM on and off), and its demonstrated consequences are [#1882](https://github.com/khawkins98/NewSheep/issues/1882) and [#1912](https://github.com/khawkins98/NewSheep/issues/1912).

**Owners of the restatement (tagged):** this ledger (`1691-HLE-FLAT-ACCESSORS-IGNORE-THE-MMU`) and
`docs/archive/2026-11/newworld-boot/I1151-VM-ON-FINDER-INVESTIGATION.md`. ⚠ `HANDOFF.md` §1b's table ("~98.3–98.6% …
served flat, ignoring the NK's map") and its Background paragraphs are **not** tagged. HANDOFF edits
require a RIGHT NOW re-stamp, so they are left for the next person who verifies RIGHT NOW.
✅ *Done 2026-09-24 (second reconciliation pass): HANDOFF §1b and the Background paragraphs are
relabelled and `HANDOFF.md` is now a tagged owner of this claim.* HANDOFF §3
already carries the corrected reading.

Date: `2026-09-23` · Boots: `0` · Instrument: `source read of ns_realm_split_report()` · Evidence:
`A1/boot.log` as cited in [#1621](https://github.com/khawkins98/NewSheep/issues/1621) · Source: [#1621 reopen](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5790008881), PR [#1924](https://github.com/khawkins98/NewSheep/issues/1924)

### `1912-UNMOUNT-SIGSEGV-IS-AN-EXTFS-BUG` — CLOSED / REFUTED (2026-09-23)

**Claim ([#1912](https://github.com/khawkins98/NewSheep/issues/1912) as filed):** with `NS_EXTFS_DISK_UNIT62=1`, the Shut Down `_HUnmountVol` of the ExtFS
`Unix` volume SIGSEGVs (`ea 0x44003ffbfff4`, `jit-owner 0x680d1138`) because of an ExtFS/HLE defect.
The source of the bad `r31` was UNRESOLVED.

**Refuted by decode and intervention (VERIFIED).** The fault's `lr` and `r29` are `0x680d1070` =
`LA_DispatchTable` `0x68080000 + 8 × 0xA20E`, the DR entry for `_HUnmountVol`. The table sits at physical
`0x00f80000`, inside the NK window. In four of four control dumps (two binaries), the entries for
opcodes `0x5588..0xFFFF` (physical `[0x00faac40,0x01000000)`) hold pixel data. Executing that data from
`r31 = 0x68fff000` gives exactly `r31 = 0x3ffc0000`, and then `stmw r31,-12(r31)` stores to the fault
EA. No ExtFS HLE code is involved.

The intervention was C,T,C,T on one binary. Arm: ROM 9.0.1 NewWorld v02.28 × guest VM OFF × a private
`photoshop701-clean-benchmark-v2.dsk` clone. Default control: [#1909](https://github.com/khawkins98/NewSheep/issues/1909) SIGSEGV 2/2. T (UNIT62 + NK-window
SPLIT + GUARD): authentic POWERDOWN 2/2. With the split armed, the table stays intact.

**Scope and limits.** T changes three variables at once, so it credits no single gate. The writer is
SUSPECTED to be the Shut Down alert's save-behind buffer; it was not attributed. It is also SUSPECTED
that `$A20E` fails first because it is the first opcode translated fresh after the overwrite. VM-on
and v02.24 were not run. This is a symptom of [#1882](https://github.com/khawkins98/NewSheep/issues/1882) (flat blue DR=1 stores into the NK window, the
[#1621](https://github.com/khawkins98/NewSheep/issues/1621) class).

Date: `2026-09-23` · Boots: `4 (PC1, PT1, PC2, PT2) plus R1/R2` · Instrument: `dispatch_census.py over
RAM dumps + NS_M18_NK_WINDOW_SPLIT alive counter` · Evidence: `/Users/Shared/macemu/dumps/i1909-phase2-20260923/` · Source: [#1912](https://github.com/khawkins98/NewSheep/issues/1912#issuecomment-5789560117), [`newworld-boot/I1909-SHUTDOWN-EXTFS.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I1909-SHUTDOWN-EXTFS.md)

### `1902-ROM-HARNESS-0760B0-IS-A-JIT-BRANCH-DEFECT` — WITHDRAWN (2026-09-23; PR [#1913](https://github.com/khawkins98/NewSheep/issues/1913))

<!-- CLAIM-REF: 1902-ROM-HARNESS-0760B0-IS-A-JIT-BRANCH-DEFECT status=WITHDRAWN -->

**Claim (PR [#1901](https://github.com/khawkins98/NewSheep/issues/1901), SUSPECTED):** the `make test-rom` PC-only mismatch at `ROM+0x0760b0` (`42aeffe4`,
`bc 21,14,-28`) is a real JIT branch-target computation difference. The JIT PC was exactly `0x1E09900`
below the oracle's, on two ROM bases.

**Withdrawn: a harness chaining artefact (VERIFIED three ways, PR [#1913](https://github.com/khawkins98/NewSheep/issues/1913)).**
1. The previous block in the scan, `ROM+0x076094` = `4a1f6700`, decodes as `b -0x1E09900`. The JIT took
   the `bc` correctly and then chained into that already-compiled `b`.
2. The block run alone passes.
3. `NS_TEST_HEX` on the real emulator gives byte-identical interpreter and JIT results, with a taken/not-taken negative control.

In the same PR, `ROM+0x05133c` (`bdnzf 0,.`) was a chained self-loop, and `ROM+0x01b0dc` (`crorc`) was
an **oracle** bug (`a | ~b` on 0/1 ints). The oracle also lacked `crnand`. [#1928](https://github.com/khawkins98/NewSheep/issues/1928) then attributed the
95 failures of the 100K-block scan ([#1914](https://github.com/khawkins98/NewSheep/issues/1914)). They fall into four clusters; 6 blocks sit in two clusters
at once:
- 36 blocks: an oracle OE-bit bug;
- 15 blocks: an oracle `bclr` mask bug;
- 47 blocks: a harness block-model artefact (odd LR);
- 3 blocks: a **real** JIT defect, [#1925](https://github.com/khawkins98/NewSheep/issues/1925), fixed by [#1930](https://github.com/khawkins98/NewSheep/issues/1930) (`slw`/`srw`/`addme`/`subfme`/`sraw` leaving
  or reading a dirty upper half).

**Lesson and scope.** A ROM-harness mismatch is not a JIT bug until the oracle and the block model are
cleared. Across [#1902](https://github.com/khawkins98/NewSheep/issues/1902) and [#1914](https://github.com/khawkins98/NewSheep/issues/1914), every cluster but the last was on the harness side. All offsets are **file offsets in the
OldWorld TNT ROM `96CD923D`** (asset `rom-copland-tnt`), not NewWorld 9.0.1 addresses, so they have no
`addresses.tsv` rows. The harness now forces `NS_JIT_NO_CHAIN=1` and refuses to score if any chain site
was recorded. That means the harness no longer exercises chaining at all; chaining is covered by
`make test-jit` and by boots. No guest boot was run for any of this.

Date: `2026-09-23` · Boots: `0` · Instrument: `make test-rom (rom-harness), NS_TEST_HEX` · Source: PR [#1913](https://github.com/khawkins98/NewSheep/pull/1913), PR [#1928](https://github.com/khawkins98/NewSheep/pull/1928), PR [#1930](https://github.com/khawkins98/NewSheep/pull/1930), issue [#1902](https://github.com/khawkins98/NewSheep/issues/1902)

### `1959-PAGE-LIST-OVERRUN-CLOBBERS-HEAP` — WITHDRAWN 2026-09-24 (by its author, same day; never entered a tracked doc)

<!-- CLAIM-REF: 1959-PAGE-LIST-OVERRUN-CLOBBERS-HEAP status=WITHDRAWN -->

**Claim:** in [#1959](https://github.com/khawkins98/NewSheep/issues/1959)'s `NS_LOWMEM_WRITE_OBS` observer runs, the NK FlatPageList at physical
`[0x37c000,0x47bc00)` overruns its logical home `[0x378000,0x477c00)` by `0x3c00` and so clobbers the
68k heap block header at `0x478000`; the heap walk "breaks" there in the exit dump.

**Withdrawn (VERIFIED from source and the runs' own shadow lines).** `NS_EXIT_RAMDUMP` writes the
**NATMEM (physical) view**. At publish the VM shadow (`[NW-VM-SHADOW] INSTALLED ... ea=00378000
pa=0037c000 size=00100000 tail=00478000+00004000` in every R-run) remaps NATMEM_EMU
`[0x378000,0x478000)` onto physical `[0x37c000,0x47c000)` and gives NATMEM_EMU `[0x478000,0x47c000)` a
**private** block filled from a pre-publish snapshot. The 68k view of logical `0x478000` is therefore
that private block; the descriptors read at physical `0x478000..0x47bc00` are the list's physical-only
tail, and a heap walk breaking there in a physical dump is expected.

**What stands:** the list is at physical `[0x37c000,0x47bc00)`; the observer's `dr0j` hits on
`0x478000..0x47b000` are NK real-mode writes to that tail; the `pte`/`vmc` 0-hit result holds; R4 stays
INCONCLUSIVE. The `0x3c00` is plain arithmetic of the `+0x4000` shift less `0x400` of slack (VERIFIED,
[#1621](https://github.com/khawkins98/NewSheep/issues/1621) design check (i)). **Not established:** whether a lane that reads logical `0x478000..0x47c000`
through NATMEM rather than NATMEM_EMU (HLE `ReadMacInt`/`WriteMacInt`, ijit `NATMEM_DIRECT`) sees the
list tail instead of the heap. [#1621](https://github.com/khawkins98/NewSheep/issues/1621)'s S1 design must interlock with the shadow's private tail
([check](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5806067411)).

**Lesson:** a dump of a shadowed range must say which view it reads.

Arm: ROM 9.0.1 NewWorld v02.27 × guest VM on × `photoshop701-clean-benchmark-v2.dsk` ([#1959](https://github.com/khawkins98/NewSheep/issues/1959) R1-R4).
Date: `2026-09-24` · Boots: `0` (reading of retained dumps) · Source:
[withdrawal](https://github.com/khawkins98/NewSheep/issues/1959#issuecomment-5805902462), withdrawing
[the finding](https://github.com/khawkins98/NewSheep/issues/1959#issuecomment-5804087326) and the [#1621](https://github.com/khawkins98/NewSheep/issues/1621)
cross-note (withdrawn by [5805904146](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5805904146)).
Codex row: `0x0037c000`.

### `1170-QEMU-NK-COPY-SITES-ZERO` — WITHDRAWN 2026-09-24 ([#1983](https://github.com/khawkins98/NewSheep/issues/1983); VOID as a measurement)

**Claim (I1170, 2026-09-06..07):** on the QEMU mac99 oracle, the 57 admitted NanoKernel copy-family
sites (`0x500f4e68..0x500f514c`, including [#1970](https://github.com/khawkins98/NewSheep/issues/1970)'s `lvx 500f50f4` / `stvx 500f5108`) took **0 DSIs
and were never executed** (`site_hits=0`, `site_exec_total=0`), across four VM-on/off workloads.
From that the campaign concluded the routine is an "internal-only primitive" and parked.

**Withdrawn: the instrument could not have counted a hit (VERIFIED from source).**
`qemu-nk-dsi-census-plugin.c` matched SRR0 and `qemu_plugin_insn_vaddr()` only against
`SS − 0x4F400000` (`00cf50f4`), the image's physical alias. Both are **effective** addresses. That
key is right for the NK DSI handler, which runs with IR=0 at `00f132c0`. It is wrong for code that
runs with MSR[IR]=1: the oracle's ROMBase is logical `ffc00000` → physical `00c00000` (i1621-qemu-v0227
README), so the sites would execute at `ffcf50f4`. The 2026-09-07 `site_exec_total` control used the
same key, so it could not tell "never ran" from "ran at an address nobody watched". SUSPECTED, not
measured: that the oracle runs these sites translated. Our side does (MSR `0200d032`, [#1970](https://github.com/khawkins98/NewSheep/issues/1970) D2/D3).
The I1170 runs also used the disk's own, unidentified ROM, and the site table is for 9.0.1/v02.27.

**What this does NOT withdraw:** the DSI-handler entry totals (6,231 / 10,587 / 9,903 / 10,134 /
16,563) and the DSISR mix, which come from the IR=0 hook. The [#1621](https://github.com/khawkins98/NewSheep/issues/1621) Q2 comment uses them as an
upper bound. It also does not claim the sites do fault on the oracle; that is still unmeasured.

**Fix (PR for [#1983](https://github.com/khawkins98/NewSheep/issues/1983)):** the plugin now matches both aliases (IR=0 `SS − 0x4F400000`, IR=1
`SS − 0x50000000 + ir1_rom_base`, default `ffc00000`) and counts a positive control,
`0x500e2544` (CFM connection worker; the retained oracle trace
`oracle-corpus/MMTRACK-processmgr-connect-0x500e2544.txt` shows it at `ffce2544`). A zero prints
`UNMEASURED(reason)` unless the control fired in the same run. Offline test:
`SheepShaver/tools/tests/test_qemu_nk_dsi_census_match.py`. **No QEMU run was made with the fixed
plugin; its live behaviour is UNMEASURED.** [#1970](https://github.com/khawkins98/NewSheep/issues/1970) step 1 still needs that run.

**Owners of the restatement (tagged):** `newworld-boot/I1170-VM-ON-QEMU-CENSUS-CORRECTED.md`,
`I1170-VM-ON-HEAVY-WORKLOAD-CENSUS.md`, `I1170-VM-ON-PAGING-PRESSURE-CENSUS.md`, `I1151-README.md`,
`docs/archive/2026-11/planning/newsheep/2026-09-06-1170-fault-chain-design.md`, and both
`evidence/1170-qemu-tcg-plugin/*manifest.json`. ⚠ `docs/archive/2026-11/newworld-boot/evidence/1170-dsisr-force-admit/manifest.json`
and the archived `ADDRESS-CODEX-pre-w21.md` mention the 57 sites but not this zero, so they are
not tagged.

Date: `2026-09-24` · Boots: `0` · Instrument: `source read of qemu-nk-dsi-census-plugin.c` ·
Source: [#1983](https://github.com/khawkins98/NewSheep/issues/1983), [#1621 Q2](https://github.com/khawkins98/NewSheep/issues/1621#issuecomment-5806066459), [#1970](https://github.com/khawkins98/NewSheep/issues/1970)

<!-- CLAIM-REF: 1938-SIGSTOP-WEDGE-PARKS-IN-NK-MEMRETRY status=WITHDRAWN -->
### `1938-SIGSTOP-WEDGE-PARKS-IN-NK-MEMRETRY` — WITHDRAWN 2026-09-25 (same day; was stated as VERIFIED)

**Claim:** the unarmed VM-off `sigstop:50/50` wedge parks at PC `0x00f1591c..0x00f1593c`, EE=0, in the
NK MemRetry tail, with a [#1970](https://github.com/khawkins98/NewSheep/issues/1970) link SUSPECTED. It was stated in the [#1938](https://github.com/khawkins98/NewSheep/issues/1938) decision comment (fact 2) and
the [#1995](https://github.com/khawkins98/NewSheep/issues/1995) "Fixes, VM off" bullet, with the unarmed count given as 3/8.

**Withdrawn (VERIFIED from the retained logs, 0 boots).** Those PCs are **exit snapshots** taken about
15 s after the stimulus was released (Soff2: hand-off at 582.42 JIT-s, exit at about 598 s). In every
retained unarmed 50/50 wedge the guest is stuck in the Trampoline **before the NK hand-off**
(`[JIT <t>s] first compile in 64KB region 00f10000` at 580.5–583.0 s against stimulus spans of
583.0–584.3 s). The wedged arms read VIA T1CL exactly 2.00 times per SIGSTOP cycle, against 1 in the
escapes, which places them in the bus-clock calibration `MacOS.elf` `0x0020fea0` (codex row). The
unarmed count is **7/10**, not 3/8: four "READY" arms finished only about 13 s after the stimulus ended.
The [#1970](https://github.com/khawkins98/NewSheep/issues/1970) link is withdrawn with it.

**What replaced it (VERIFIED counts, model SUSPECTED):** the step-2 sweep. The wedge is a resonance
between periodic guest-visible time jumps and the calibration's 42 ms measurement (S30r60 3/3 wedged
with shorter stops than S50; S200 and S80r20 0/3; `NS_TIME_SCALE=2` 0/3).

**Lesson:** an exit PC is where a run was when it stopped. It is not where it was stuck, and a run that
recovers after the stimulus shows the catch-up, not the wall. The [#681](https://github.com/khawkins98/NewSheep/issues/681) spike made the mirror-image
mistake on the same loop (it named the calibration as a park and then refuted that).

Arm: ROM 9.0.1 NewWorld v02.27 × guest VM off × per-run COW clone of q314, `ns-load-ab --recipe
vmoff-finder`, unarmed. Date: `2026-09-25` · Boots: `0` (retained arms) · Instrument: `t_nk` from the
ungated NK-region JIT line + the `[VIA] reads:` exit histogram · Source:
[#1938 correction](https://github.com/khawkins98/NewSheep/issues/1938#issuecomment-5828597616),
[#1995 correction](https://github.com/khawkins98/NewSheep/issues/1995#issuecomment-5828598032),
[step-1 re-score](https://github.com/khawkins98/NewSheep/issues/1938#issuecomment-5828341719).

<!-- CLAIM-REF: 1938-VIA-POSTEXPIRY-FIXES-THE-WEDGE status=WITHDRAWN -->
### `1938-VIA-POSTEXPIRY-FIXES-THE-WEDGE` — WITHDRAWN 2026-09-25 (same day; was "a candidate direct fix")

**Claim:** making VIA T1 keep counting after a one-shot expiry, as a real 6522 does, is a candidate
direct fix for the VM-off SIGSTOP wedge, independent of the clock design.

**Withdrawn (VERIFIED against the pre-registration's own model, 0 boots).** Our VIA reads T1 as 0 after
expiry (`machine/dev_via6522.cpp` `timer_count_now`). In the calibration loop at `0x0020fea0` that
reading is the **escape**, not the trap: a pass longer than 83.66 ms reads `v = 0`, which equals the
loop's initial `r7 = 0`, so the loop exits. That is why 80/20 escapes. The 50/50 wedge comes from a
stop that straddles a DEC zero-crossing and corrupts alternate passes. A counting T1 does not touch that
alternation. **Predicted:** no change at 50/50, and 80/20 may start to wedge. The step-2 sweep then
showed rate is innocent and the trigger is the time jump, so the bounded-step clamp remains the fix.

**What stands:** the post-expiry behaviour is a real fidelity gap, and a `v = 0` exit SUSPECTEDLY
divides by zero so that `0x0020ff90` returns −1 as BusClockRateHz (consumer not traced). Branch
`fix/via-t1-postexpiry` is a fidelity change to measure on its own, registered with the prediction
above.

Date: `2026-09-25` · Boots: `0` · Instrument: `offline MacOS.elf disassembly + phase model` · Source:
[#1938 correction](https://github.com/khawkins98/NewSheep/issues/1938#issuecomment-5829702488),
[sweep result](https://github.com/khawkins98/NewSheep/issues/1938#issuecomment-5830445443).

<!-- CLAIM-REF: 1937-ONSET-IS-THE-MACOS-27-UPGRADE status=WITHDRAWN -->
### `1937-ONSET-IS-THE-MACOS-27-UPGRADE` — WITHDRAWN 2026-09-25 (downgraded from SUSPECTED onset to an unsupported confound)

**Claim:** the [#1937](https://github.com/khawkins98/NewSheep/issues/1937)/[#1959](https://github.com/khawkins98/NewSheep/issues/1959) pre-`[SYSV]` VM-on bomb has a date onset (0/18 pre-SYSV bombs 09-18..20,
about 1/3 since 09-21) that coincides with this host's macOS 26.4.1 → 27.0 upgrade at 2026-09-20 19:04
UTC. It was stated in the OLD-vs-NEW pre-registration and in the [#1995](https://github.com/khawkins98/NewSheep/issues/1995) consolidated status.

**Withdrawn (VERIFIED counts, 0 extra boots).**
- 17 retained SheepShaver crash reports from macOS 26.4.1 exist (09-17..20). Before the upgrade,
  several VM-on runs failed before `[SYSV]` as **host SIGABRTs**, which the census classed as FAULT,
  not BOMB. Most are the since-fixed framebuffer wall at `0x81xxxxxx` ([#1620](https://github.com/khawkins98/NewSheep/issues/1620)/[#1704](https://github.com/khawkins98/NewSheep/issues/1704)). So "0, then about
  1/3" is at least partly a **change in how the failure shows**. `$AF0` was UNMEASURED in 25 of 37
  rows from 09-18..20.
- Counting every pre-`[SYSV]` failure: before vs after, quiet hosts only, 2/10 vs 18/44 (p=0.19);
  dropping the one run that died on the since-fixed VRAM stvx wall and adding the 09-25 quiet
  rounds, 1/9 vs 20/54 (p=0.12–0.25). The all-load gap (3/13 vs 45/84, p=0.039) is driven by wedges
  on hosts at load5 15–110.
- The OLD 09-20 binary `5a53e009c` fails 2/8 before `[SYSV]` on 27.0 against 2/10 on 26.4.1.
- Timestamp-double wild pointers occur on both OS versions (codex row `[0x41f00000,0x42000000)`).
- The upgrade reboot also changed uptime, compressor state and Docker, so a macOS 26 VM would not
  isolate the OS; that follow-on step is withdrawn.

**What remains:** a weak residual onset is at most SUSPECTED. The "older reports purged, no 26.x
comparison" line in the macOS 27 investigation was false.

Arm: ROM 9.0.1 NewWorld v02.27 × guest VM on × private `photoshop701-clean-benchmark-v2.dsk` clone,
recipe §1.3. Date: `2026-09-25` · Boots: `0` (re-score of retained runs and `.ips` reports) · Source:
[correction](https://github.com/khawkins98/NewSheep/issues/1937#issuecomment-5829702793),
[re-score](https://github.com/khawkins98/NewSheep/issues/1937#issuecomment-5829793145),
[OLD/NEW result](https://github.com/khawkins98/NewSheep/issues/1937#issuecomment-5829725365).

<!-- CLAIM-REF: 1937-PLUS-4000-SINGLES-OUT-THE-VICTIMS status=WITHDRAWN -->
### `1937-PLUS-4000-SINGLES-OUT-THE-VICTIMS` — WITHDRAWN 2026-09-25 (true, but licenses nothing)

**Claim:** every [#1937](https://github.com/khawkins98/NewSheep/issues/1937)/[#1959](https://github.com/khawkins98/NewSheep/issues/1959) victim sits where flat serving and the guest map disagree (the guest map
puts each victim +0x4000 from the frame the emulator serves), and this is a new collision class that
singles out the victims.

**Withdrawn (VERIFIED base rate).** The layout fact is right for each victim (Q1c `0x0080574c`, c2
`0x008c90f0`, N1 `0x007af077`/`0x0079d840`, handle `0x0004340c`). But **everything** in 68k low memory
and the System-heap region is served +0x4000 from the guest map: 100% of 3.27 M samples in the
2026-09-17 retrospective, ledger `1151-CENSUS-NONIDENTITY-HEADLINE` ("true but licenses nothing"). A
property every address has cannot separate the victims. The "new class" is the general
identity-serving collision already on record ([#1621](https://github.com/khawkins98/NewSheep/issues/1621) M1: 23,560 writes landing in the HTAB). It becomes a
wrong-page mechanism only if an agent that translates through the guest map writes the victim's address
minus `0x4000`; none has been identified. The exit HTAB holds no stale slots, so remap history is not
recoverable from exit dumps.

**What stands:** no victim shares a frame or alias with the pager window `0x3fef9000` or the page-in
frames (VERIFIED); the victims are live Memory Manager blocks (`1937-STACK-OVER-HEAP-RECORD`).

Date: `2026-09-25` · Boots: `0` · Instrument: `HTAB + FlatPageList walk of Q1c, c2, N1 exit dumps` ·
Source: [finding](https://github.com/khawkins98/NewSheep/issues/1937#issuecomment-5828601839),
[base-rate correction](https://github.com/khawkins98/NewSheep/issues/1937#issuecomment-5829702793).

<!-- CLAIM-REF: 1937-STACK-OVER-HEAP-RECORD status=REFUTED -->
### `1937-STACK-OVER-HEAP-RECORD` — CLOSED / REFUTED (2026-09-25, zero-boot scan)

**Claim (SUSPECTED, second review item 3):** the [#1937](https://github.com/khawkins98/NewSheep/issues/1937) victims are a PPC stack sitting over a heap
record. The premise was that `0x43300000`, found in A1's victim, exists only as the int-to-double stack
temporary, and that thread/MP-task stacks are heap blocks inside the victim range.

**Refuted (VERIFIED).**
1. No victim has stack shape. Ten victim windows (Q1c, S, B2, O1, Q1b, VC, c2, N1, rQ4-OLD, rQ6-NEW),
   ±512 B each, show 0 back-chains with code LRs, 0 `0x43300000` words and 0 68k A6 links. Positive
   controls on the same dumps are detected: the `0xccbd0` stack (8 chains, 2× `0x43300000`), a READY
   task stack at `0x65b800` (16 chains) and the flat `0bff1xxx` stack.
2. The premise is false: every dump's heap holds 57–100 copies of `0x43300000`, mostly the static
   constants `4330000080000000` and `4330000000000000`.
3. The victims are **live** blocks owned by someone else: NONREL 0x2010 CFM-pool blocks (sub-owner
   `000b6e00`) for Q1c, S, B2, O1 and rQ6-NEW; the REL `[[$1E0C]]` table block for c2 and N1; a REL
   resource-map block for rQ4-OLD; the header of the next REL block for Q1b and VC. None is free and
   none is a stack.

**What replaced it (SUSPECTED):** a 16-byte record `{x, 0, TB-double}`, whose double is a deadline
about 14.5 ms ahead, written into or copied over live memory another owner holds. That is, a timer or
wait record. A later same-day decode placed the two `$FE06` wedges inside the AppleTalk startup wait
(codex rows `0x3f261054`, `0x0bff25dc`); a link between that timer window and the bombs is a SUSPECTED,
untested hypothesis.

⚠ **Corrected 2026-09-25 (evening), 0 boots.** The "timer or wait record" reading above is
**withdrawn**; the paragraph is kept as the record of what was believed. **VERIFIED:** a victim
differs from READY dumps of the same arm and binary **only in the 8 bytes at +8** of the 16-byte
unit. In rQ3-be's AE table block (REL, relhandle `2fd0`), rows `00a3d500` and `00a3d520` differ from
READY rQ1/rQ7 in those 8 bytes alone; the `x` field (`008b9700`) and the 0 field are the block
owner's pre-existing contents. The double's lane is not fixed (mod 16 = 0 in S, B2, rQ6; mod 16 = 8
in O1, Q1b, c2, rQ3-be, rQ4-OLD), so these are not 16-byte register images
([§2](https://github.com/khawkins98/NewSheep/issues/1937#issuecomment-5835915199)). So no foreign
16-byte record was written; one foreign double was.
**Candidate writer (SUSPECTED at runtime):** the FP twin of [#2051](https://github.com/khawkins98/NewSheep/issues/2051),
[#2053](https://github.com/khawkins98/NewSheep/issues/2053). The NK saves FPRs lazily (`0x50323988`,
clearing SRR1[FP] at `0x5032398c`, `mffs f0` at `0x50323a44`) and we never raise FP Unavailable
(`0x800`), so ROM BlockMove's `stfd f1` at `0x500f4e78` can store another context's double at +8.
A boot-free harness running the verbatim BlockMove FP loop and NK FP save reproduces `{x, 0, foreign}`
exactly, in the interpreter and the JIT
([harness](https://github.com/khawkins98/NewSheep/issues/2053#issuecomment-5837096342)). A zero-boot
scan of retained exit dumps finds the "+8" signature in **72 of 195 VM-on** dumps and **0 of 31
VM-off**, but the VM-off side is **not a usable control**: only 4 VM-off dumps ran 150 s or more,
and the filter uses no control diff. Not shown: that any retained victim was written this way.
⚠ **UPDATED 2026-09-26.** The pre-registered VM-on A/B2 (`NS_VEC_GATE=1 NS_FP_GATE=1`, PR [#2052](https://github.com/khawkins98/NewSheep/issues/2052))
scored FP+8 victims with [#2053](https://github.com/khawkins98/NewSheep/issues/2053)'s corrected classifier at **U 5/11 vs VF 0/13**, and pre-`[SYSV]` failures
at U 4/11 vs VF 0/13 (one-sided Fisher p=0.031) ([result](https://github.com/khawkins98/NewSheep/issues/2051#issuecomment-5843724541)). That supports the FP twin as a
runtime writer on this arm; it still does not attribute any single retained victim, and which gate
carries the bomb effect is not shown. The census figure "72 of 195" is corrected to **67 of 195**
once thread-stack hits are excluded (ledger `2053-FP8-PERSISTED-IN-VF`).
⚠ **Scope of the A/B2 (added 2026-09-26 pm).** It armed the **interpreted** gate form ([#2052](https://github.com/khawkins98/NewSheep/issues/2052) tip
`8f722d0e3`), ran 12 concurrent rounds of 3, and sent SIGTERM 45 s after `[READY]`. It therefore
covers pre-`[SYSV]` failures and the first 45 s after `[READY]` only. It says nothing about the native
form ([#2061](https://github.com/khawkins98/NewSheep/issues/2061)), later post-READY failures ([#2043](https://github.com/khawkins98/NewSheep/issues/2043)), authentic Shut Down, or the [#2071](https://github.com/khawkins98/NewSheep/issues/2071) unit-62 hang.
Ledger `1937-1621-FLAT-SERVING-IS-THE-LEAD-SUSPECT` records what this displaces.

Arm: ROM 9.0.1 NewWorld v02.27 × guest VM on × private `photoshop701-clean-benchmark-v2.dsk` clone.
Date: `2026-09-25` · Boots: `0` (exit RAM dumps) · Instrument: `stack-shape scan + Memory Manager
block-header walk` · Source: [refutation](https://github.com/khawkins98/NewSheep/issues/1937#issuecomment-5831130423),
withdrawing item 3 of [the second review](https://github.com/khawkins98/NewSheep/issues/1937#issuecomment-5831002853).

<!-- CLAIM-REF: 1937-1621-FLAT-SERVING-IS-THE-LEAD-SUSPECT status=WITHDRAWN -->
### `1937-1621-FLAT-SERVING-IS-THE-LEAD-SUSPECT` — WITHDRAWN 2026-09-25 (superseded by [#2051](https://github.com/khawkins98/NewSheep/issues/2051)/[#2053](https://github.com/khawkins98/NewSheep/issues/2053); [#1621](https://github.com/khawkins98/NewSheep/issues/1621) stays open)

**Claim:** [#1621](https://github.com/khawkins98/NewSheep/issues/1621) flat serving (VM-on memory served without the guest's translation) is the leading
upstream suspect for the [#1937](https://github.com/khawkins98/NewSheep/issues/1937)/[#1959](https://github.com/khawkins98/NewSheep/issues/1959) VM-on heap corruption. Stated in the
[#1937 plain-language status](https://github.com/khawkins98/NewSheep/issues/1937#issuecomment-5834247104)
("the leading upstream suspect, and it is unproven").

**Superseded (0 boots).** Two concrete mechanisms, both the NanoKernel's lazy register switch with
no Unavailable exception, now fit the two damage shapes:
- **Vector, [#2051](https://github.com/khawkins98/NewSheep/issues/2051) (reproduced).** The NK VR
  save (`0x50323c90`, `mfvscr v0` at `0x50323cd4`) leaves `v0` holding the VSCR image and clears
  SRR1[VEC]; we never raise Vector Unavailable (`0xF20`), so ROM BlockMove's misaligned AltiVec loop
  (`0x500f4f98..0x500f5078`) writes `{vA[0] ×14, vB[1], vA[12]}` rows. 51/51 damaged rows in retained
  dumps fit, and inserting the one `mfvscr` word reproduces the pattern in a boot-free harness
  (interpreter and JIT) (VERIFIED). Runtime order SUSPECTED.
- **FP, [#2053](https://github.com/khawkins98/NewSheep/issues/2053) (harness-reproduced,
  dump-consistent, SUSPECTED at runtime).** The same shape through the lazy FPR save and a missing
  FP Unavailable (`0x800`); see the correction under `1937-STACK-OVER-HEAP-RECORD`.

Both are VM-on-weighted for a reason [#1621](https://github.com/khawkins98/NewSheep/issues/1621) did not supply: the NK MemRetry paths set VEC/FP in the
saved MSR (`oris r11,r11,0x200` at `0x5031681c` for VEC), and VM-on page-in waits are where the
tasks switch. [#1959](https://github.com/khawkins98/NewSheep/issues/1959)'s own offline test had already not supported BLIND-REMAP flat writes as the
cause of the damaged objects. Draft PR [#2052](https://github.com/khawkins98/NewSheep/pull/2052)
holds default-off gates (`NS_VEC_GATE`, `NS_FP_GATE`) whose regression tests show each fixes its
repro; a VM-on A/B is pre-registered and **not run**.
⚠ **UPDATED 2026-09-26: the A/B has run and is POSITIVE** under its pre-registration: pre-`[SYSV]`
failures U 4/11 vs VF 0/13 (one-sided Fisher p=0.031), splat 6/11 vs 0/13, FP+8 victims 5/11 vs 0/13
([result](https://github.com/khawkins98/NewSheep/issues/2051#issuecomment-5843724541); [#1937](https://github.com/khawkins98/NewSheep/issues/1937) [milestone](https://github.com/khawkins98/NewSheep/issues/1937#issuecomment-5843731849)).
n is below the registered 15 per arm because 4 rounds were VOID-CONTAMINATED by foreign builds.

**What stands:** [#1621](https://github.com/khawkins98/NewSheep/issues/1621) is **open, as a separate defect**. Its BLIND-REMAP census ([#1976](https://github.com/khawkins98/NewSheep/issues/1976), S0) is
unaffected; this entry withdraws only its standing as [#1937](https://github.com/khawkins98/NewSheep/issues/1937)'s lead suspect. **Not claimed:** that
[#2051](https://github.com/khawkins98/NewSheep/issues/2051)/[#2053](https://github.com/khawkins98/NewSheep/issues/2053) explain every [#1937](https://github.com/khawkins98/NewSheep/issues/1937)/[#1959](https://github.com/khawkins98/NewSheep/issues/1959) bomb (P4-B1's period-44 fill is unexplained), or any rate.

Arm: ROM 9.0.1 NewWorld v02.27 × guest VM on × private `photoshop701-clean-benchmark-v2.dsk` clone.
Date: `2026-09-25` · Boots: `0` · Instrument: `ROM 9.0.1 disassembly + boot-free opcode harness +
retained exit-dump scan` · Source: [#2051 mechanism](https://github.com/khawkins98/NewSheep/issues/1937#issuecomment-5836133122),
[#2053 tests](https://github.com/khawkins98/NewSheep/issues/2053#issuecomment-5837096342),
[design](https://github.com/khawkins98/NewSheep/issues/1286#issuecomment-5836563697).

<!-- CLAIM-REF: 2053-FP8-PERSISTED-IN-VF status=WITHDRAWN -->
### `2053-FP8-PERSISTED-IN-VF` — WITHDRAWN 2026-09-26 (same session; both VF hits are a legitimate thread stack)

**Claim:** in the first (VOID) VM-on gate A/B, "the FP+8 SysZone signature persisted in VF" (both gates
armed) in 2/8 runs, so the FP gate did not remove it. Stated in the
[#2053 A/B comment](https://github.com/khawkins98/NewSheep/issues/2053#issuecomment-5840172792).

**Withdrawn (VERIFIED, 0 boots).** Classifying each hit by its owning heap block puts both VF hits
(`0065b0f0` in r3-VF, `0065b8a0` in r7-VF) inside the 40 KiB nonrel thread-stack block `006521d0`, with
32 and 48 PPC back-chain frames around them. The same compiled FP routine frame (`{0,0,D}` then
`{D,0,0}` beside `43300000` temporaries) sits there in READY dumps too, so it is legitimate data.
Re-scored, VF has **0/8** victim dumps against U 3/8 and V 2/8. The same pass corrects the census
from 72 to **67 of 195** VM-on dumps with at least one non-stack hit; VM-off stays 0/31 and is still
not a usable control.

**What replaced it:** the corrected classifier (`classify.py`, now `fp8` in
`SheepShaver/tools/diagnostics/ss-ram-corruption-scan.py`, PR [#2068](https://github.com/khawkins98/NewSheep/issues/2068)) scored the powered A/B2 at U 5/11 vs VF 0/13
([result](https://github.com/khawkins98/NewSheep/issues/2051#issuecomment-5843724541)).

Arm: ROM 9.0.1 NewWorld v02.27 × guest VM on × private `photoshop701-clean-benchmark-v2.dsk` clone.
Date: `2026-09-26` · Boots: `0` (exit RAM dumps of the first gate A/B and the 226-dump census) ·
Source: [re-score](https://github.com/khawkins98/NewSheep/issues/2053#issuecomment-5840287923).

<!-- CLAIM-REF: 2044-WRONG-PATTERN-IS-TRANSIENT status=PARTLY_WITHDRAWN -->
### `2044-WRONG-PATTERN-IS-TRANSIENT` — PARTLY WITHDRAWN 2026-09-26 (true for Sw3 and rQ4 only)

**Claim:** the VM-on wrong desktop-pattern colours are transient (the pattern is correct again at
exit), and "no evidence links this to [#1937](https://github.com/khawkins98/NewSheep/issues/1937)/[#1959](https://github.com/khawkins98/NewSheep/issues/1959)". Stated in the
[#2044 body](https://github.com/khawkins98/NewSheep/issues/2044) and restated as "transient wrong image
colour tables" in HANDOFF.

**Withdrawn for the retained runs (VERIFIED, 0 boots).** In **6/6** wrong-pattern runs that kept exit
RAM (i1704 T3/T4, i1653 Q, i1691-drive3, i1650 S after1850, i1959 R3) the ppat colour table and the
expanded `patXData` are still wrong at exit. The damage is byte-identical across runs in two variants,
and each variant is a fixed 16-byte lane function of the correct table: a vector-register image.
Variant A equals [#2051](https://github.com/khawkins98/NewSheep/issues/2051)'s `vperm` output `{vA[0]×14, vB[1], vA[12]}` seen through a 2-byte-shifted later
copy. So the desktop-pattern flavour is attributed to the **[#2051](https://github.com/khawkins98/NewSheep/issues/2051) vector lazy-switch class, VERIFIED by
signature, SUSPECTED by site**. In the first gate A/B, U 2/8 dumps carry the damaged ctab against V 0/8
and VF 0/8 (p≈0.10, matrix VOID).

**What stands:** "transient" holds for Sw3 and rQ4, which are different symptoms. The splash flavour
(rQ4) is unrecoverable at exit and UNMEASURED. The old `{X×14,Y,Z}` splat filter could not see these
rows, so splat totals from it are a floor (`2068-SPLAT-FIT-IS-ATTRIBUTION`).

Arm: ROM 9.0.1 NewWorld v02.27 × guest VM on × private `photoshop701-clean-benchmark-v2.dsk` clone.
Date: `2026-09-26` · Boots: `0` · Source: [decode](https://github.com/khawkins98/NewSheep/issues/2044#issuecomment-5840344584),
[#2056 residual triage](https://github.com/khawkins98/NewSheep/issues/2056#issuecomment-5840347456).

### `2068-SPLAT-FIT-IS-ATTRIBUTION` — SCOPED 2026-09-26 (a FIT is a lane-function match, not an attribution)

**Claim (implicit in the session scanners):** a region that the splat fitter reports as `FIT` is
[#2051](https://github.com/khawkins98/NewSheep/issues/2051) damage, and the unconstrained lane-offset search's 65 `FIT` runs on Soff1 counted damage.

**Scoped (VERIFIED on retained dumps).** The unconstrained ±offset search "fitted" 65 runs on Soff1,
nearly all of them bitmap data; that count is withdrawn. PR [#2068](https://github.com/khawkins98/NewSheep/issues/2068)'s aligned-quad `vperm` model (sources
must be 16-aligned, because `lvx` ignores the low four address bits) with source dominance and
`--min-rows 5` gives 3 `FIT`s on Soff1: two are true `lane_function_2051` hits (AINI `007af060`,
table `0890a700`) and the third, `08789720`, is an **alpha-mask bitmap, a false positive**. So a
non-2051 `FIT` can be structured data: read the bytes. Separately, the old `{X×14,Y,Z}` filter missed
the [#2044](https://github.com/khawkins98/NewSheep/issues/2044) colour-table variants, so every splat total from it is a floor.

**Limits kept in the tool:** exit RAM cannot see damage rewritten before exit; a run whose source is
gone is `UNFIT`; `fp8` has no control diff; `vm_guess` is a `$B78` heuristic; real-dump validation is
n=1 per control and not in CI. R3's 77 `FIT` runs sharing one variant-B signature are UNMEASURED as
separate events versus copies.

Date: `2026-09-26` · Boots: `0` · Instrument: `SheepShaver/tools/diagnostics/ss-ram-corruption-scan.py` ·
Source: [PR #2068](https://github.com/khawkins98/NewSheep/pull/2068).

### `2052-VMOFF-HAS-NO-FORGE-GAP` — WITHDRAWN for VM off 2026-09-26 (held for VM on only)

<!-- CLAIM-REF: 2052-VMOFF-HAS-NO-FORGE-GAP status=WITHDRAWN -->

**Claim:** the gated F20 delivery reads the NK's vector save area from the page the NK wrote, so there
is no forge-copy gap ([PR #2052 comment](https://github.com/khawkins98/NewSheep/pull/2052#issuecomment-5838767847)).

**Withdrawn for VM off (VERIFIED).** On the VM-off `newworld-audio` arm the armed boots hung 3/3 in
early boot (68k `0x500047b0`, DEC frozen, `[KDP+0xe88]=1`). VM off keeps two copies of the EDP page
([#1620](https://github.com/khawkins98/NewSheep/issues/1620)/[#1621](https://github.com/khawkins98/NewSheep/issues/1621)): the NK wrote blue's vector save area to the live copy (`0fdff1d8 = 0fdfb8e0`), the ROM's
MixedMode setup (`0x5036dde8`) read the forge copy, which held 0, so F20 took the NK's no-save-area path.
VM on never hit it because the [#1620](https://github.com/khawkins98/NewSheep/issues/1620) EDP redirect makes the copies one page. `cd89f3fda` hands the value
across under `NS_VEC_GATE=1` only (`[VEC-GATE] VSA-HANDOFF`); VM-off armed boots then reached Finder 3/3.

Arm: ROM 9.0.1 NewWorld v02.27 × guest VM off × `macos922-bench-ata.dsk` + e2e apps. Date: `2026-09-26`
· Boots: `6` · Source: [hang](https://github.com/khawkins98/NewSheep/issues/1858#issuecomment-5841772453),
[fix](https://github.com/khawkins98/NewSheep/pull/2052#issuecomment-5842333762).

### `1858-LAZY-SWITCH-GATES-FIX-PINBALL-FREEZE` — CLOSED / REFUTED 2026-09-26

**Claim (hypothesis under test):** the [#1858](https://github.com/khawkins98/NewSheep/issues/1858) Pinball quit freeze is a lazy-switch symptom that
`NS_VEC_GATE=1 NS_FP_GATE=1` clears.

**Refuted (VERIFIED, n=3 per arm).** After the VM-off VSA hand-off fix, VF reached Pinball 3/3 and
froze at the quit 3/3; U froze 3/3. The NK restored VRs about 5.5k and FPRs about 35.8k times in the
armed runs, so the gates were live.

**Also refuted in the same thread:** that the post-`RESIZE` freeze is a VBL, CUDA or clock defect.
Every retained freeze dump holds the `$28=00360000`/`$2c=003649c2` vector damage (6/6), and Ticks/DEC
stop because the interrupted work is a host-nested `Execute68k` (ExtFS `PBSetCatInfo` →
`UTDetermineVol`, not GetCatInfo as first written) while `exc_core.cpp` defers delivery at
`execute_depth != 1`. The "failed file create / Sierra folder" lead is retired: the NULL is Pinball's
own `fclose(NULL)` on a debug "VCR" slot that is never opened, on every machine.

**What replaced it:** guest `$0` differs from hardware (codex rows `0x00000000`,
`[0x0000000c,0x0000002d]`); fixed opt-in by `NS_LOWMEM_ZERO_CANONICAL=1` (PR [#2062](https://github.com/khawkins98/NewSheep/issues/2062)).

Arm: ROM 9.0.1 NewWorld v02.27 × guest VM off × `macos922-bench-ata.dsk` + e2e apps graft. Date:
`2026-09-26` · Boots: `7` · Source: [gates](https://github.com/khawkins98/NewSheep/issues/1858#issuecomment-5842231545),
[decode](https://github.com/khawkins98/NewSheep/issues/1858#issuecomment-5842561509),
[root](https://github.com/khawkins98/NewSheep/issues/1858#issuecomment-5842637602).

### `1858-UNIT62-DEFAULT-ON-IS-SAFE-ON-VM-ON` — CLOSED / REFUTED 2026-09-26 (draft PR [#2071](https://github.com/khawkins98/NewSheep/issues/2071), not merged)

**Claim (default-flip premise):** `NS_EXTFS_DISK_UNIT62` (with `NS_LOWMEM_ZERO_CANONICAL`, which needs
it) can be default-on for NewWorld, as its VM-off results showed.

**Refuted on VM on (VERIFIED, 2/2 installs).** On ROM 9.0.1 v02.27 × VM on × photoshop701 clone, both
default-path runs that reached `[READY]` then reached the unit-62 install about 30 s later, and its
`.Disk` Open never returned: A1 took a host SIGSEGV in the 68k arena (68k PC `ce00f0c3`, `$AF0=0003`);
D3 hung until SIGTERM. VM off was clean (Pinball quit + POWERDOWN 5/5). SUSPECTED mechanism: the install
writes its stub and DCE through flat guest addresses, which VM on does not map as the guest does
([#1621](https://github.com/khawkins98/NewSheep/issues/1621)). Not measured.

**What stands:** both switches stay default-off. Successor options (refuse the install on VM on; route
it through the [#1958](https://github.com/khawkins98/NewSheep/issues/1958) HLE span layer; flip VM off only) are listed in PR [#2071](https://github.com/khawkins98/NewSheep/issues/2071) and unmeasured.

Date: `2026-09-26` · Boots: `19` (functional, load recorded) · Evidence:
`/Users/Shared/macemu/dumps/defB-1858-20260926/` · Source:
[result](https://github.com/khawkins98/NewSheep/issues/1858#issuecomment-5844559875),
[PR #2071](https://github.com/khawkins98/NewSheep/pull/2071).

### `2043-LAZY-SWITCH-STAMPS-CAUSE-USE-AFTER-FREE` — NOT SUPPORTED 2026-09-26 (exit RAM only)

**Claim (hypothesis):** [#2043](https://github.com/khawkins98/NewSheep/issues/2043)'s unattributed wild PCs (rQ1-NEW, rQ3-OLD, rQ8-OLD) and P4-B1's
period-44 fill are [#2051](https://github.com/khawkins98/NewSheep/issues/2051)/[#2053](https://github.com/khawkins98/NewSheep/issues/2053) damage, either directly or because FP+8/splat stamps on Memory Manager
headers or master pointers made live blocks look free.

**Not supported (VERIFIED at exit, 0 boots, 248 dumps).**
- None of the three wild-PC windows carries a splat or FP+8 signature. Their shared shape is
  freed-block reuse: a dangling component entry point (`006ddf90`), execution inside a free SysZone
  block (`0071bb60`), and a list parse that consumed free-block debris. A stale-length BlockMove is not
  supported for rQ8.
- No FP+8 unit (634) or splat row (3,842) sits on an MM header or in a master-pointer block. TB@+8 on a
  header occurs twice (Q1b, c70-A1), below the ~17 uniform placement predicts. Victim dumps are not the
  broken-heap dumps (1/72 vs 8/145, p=0.28). The three [#2043](https://github.com/khawkins98/NewSheep/issues/2043) heaps are intact at exit.
- P4-B1's fill is exactly 88×44 bytes, its 11-word unit appears nowhere else in RAM, and period 44
  cannot come from 16-byte vector or 8-byte FP stores; it looks like an `stmw`-of-11-GPRs or template
  loop. Writer unknown.

**What exit RAM cannot rule out:** a header damaged, used to free a block, and then rewritten. That
needs a live write watch on headers/MPs. The next test named on [#2043](https://github.com/khawkins98/NewSheep/issues/2043) is counting use-after-free
exits by arm in a clean gated A/B. Tracked in [#2056](https://github.com/khawkins98/NewSheep/issues/2056) items 1 and 3.

**Scope update 2026-09-29:** the later route-on `0x4400deadbeef` fatal in
`i1164-postready-auth-20260929/T` has `r24-2` inside a **live** REL block header with its master
pointer intact. Its pending indirect-call frame points A0 at the preceding 16-byte live payload.
The retained rQ1-NEW and Soff1 frames have different immediate return sites. Thus the older
freed-block classification above does not describe every [#2043](https://github.com/khawkins98/NewSheep/issues/2043) occurrence, and the shared
`deadbeef` sink does not establish one upstream pointer source. See [#2043](https://github.com/khawkins98/NewSheep/issues/2043)'s 2026-09-29 comments.

Arm: ROM 9.0.1 NewWorld v02.27 × guest VM on × private `photoshop701-clean-benchmark-v2.dsk` clone.
Date: `2026-09-26` · Boots: `0` · Source: [wild PCs](https://github.com/khawkins98/NewSheep/issues/2043#issuecomment-5840344405),
[MM headers](https://github.com/khawkins98/NewSheep/issues/2043#issuecomment-5840487469),
[P4-B1](https://github.com/khawkins98/NewSheep/issues/2056#issuecomment-5840347456).

### `2056-MPP-STALL-UNDER-MIXED-LOAD` — UNMEASURED 2026-09-26 (20/20 arms VOID-CONTAMINATED)

**Question (pre-registered):** does a mixed build-like host load (CPU spinners plus fsync-heavy disk
writes plus 6 GiB memory churn) reproduce the VM-off AppleTalk `.MPP` startup stall seen once (exp (a)
C1) under a foreign `make`?

**No scored answer.** Both cells were `clean=1`, and on every arm the compiler census saw a foreign
`make` (another agent's worktree test run) before launch, so by the registered rule all 20 arms are
`HARNESS` / VOID-CONTAMINATED and scored n = 0. The foreign make ignored the measurement lease ([#2064](https://github.com/khawkins98/NewSheep/issues/2064)).
**Unscored, for the record only:** Q 10/10 and M 10/10 reached `[READY]`, 0 BOMB, 0 host fault; the
exit-dump decoder (positive-controlled on C1) found `.MPP` idle with an empty queue and no
`WaitForSignal` frame on 20/20. The M stressor bit (0-9% idle, 103-299 GiB written per arm, ~+100%
ticks@READY).

**Do not quote** this as "mixed load cannot cause the stall" or "C1 was rare". No fork/exec churn was
modelled, and the conditional gated arm was not run. Re-run under a honoured measurement lease ([#2064](https://github.com/khawkins98/NewSheep/issues/2064),
[#2070](https://github.com/khawkins98/NewSheep/issues/2070)), or with `clean=0` in both cells and census counts reported.

Arm: ROM 9.0.1 NewWorld v02.27 × guest VM off × per-run COW clone of q314 (`ns-load-ab --recipe
vmoff-finder`), binary main `3f5fef49a`. Date: `2026-09-26` · Boots: `20` (all VOID) · Evidence:
`/Users/Shared/macemu/dumps/i2056-mixed-vmoff-20260926/` · Source:
[pre-registration](https://github.com/khawkins98/NewSheep/issues/2056#issuecomment-5844067886),
[result](https://github.com/khawkins98/NewSheep/issues/2056#issuecomment-5844548292).

<!-- CLAIM-REF: 1858-FFC00000-IS-UNMAPPED status=WITHDRAWN -->
### `1858-FFC00000-IS-UNMAPPED` — WITHDRAWN 2026-09-26 (same day; the address is served on both views)

**Claim:** nothing is mapped at guest `0xFFC00000` here (our ROM lives at `0x50000000`), so once [#1858](https://github.com/khawkins98/NewSheep/issues/1858)
puts the hardware word `0xFFC10000` at `$0`, any guest NIL-handle chase through `[$0]` becomes a host
SIGSEGV instead of a ROM read. Stated as blocking item 1 of the
[adversarial review on #2071](https://github.com/khawkins98/NewSheep/pull/2071), as the premise of
[#2075](https://github.com/khawkins98/NewSheep/issues/2075), and in the `NS_LOWMEM_ZERO_CANONICAL`
entry of `instruments.yaml`.

**Withdrawn (VERIFIED from source and logs, 0 boots).** On the HEAVY NewWorld lanes, where the rewrite
can arm:
- **68k view (NATMEM_EMU):** a 4 MiB `mach_vm_remap` of the host ROM at `EMU_BASE+0xFFC00000`
  (`main_unix.cpp:1894-1915`), receipt `[HEAVY-68K] NATMEM_EMU ROM shadow mapped` in [#2062](https://github.com/khawkins98/NewSheep/issues/2062) A1 and [#2071](https://github.com/khawkins98/NewSheep/issues/2071)
  VM-on A1/D3. Decoded v02.27 and v02.28 both hold `"Entry"` at offset `0x10000`.
- **PPC view (NATMEM):** the guest's DBAT0 alias of PA `0x00C00000` (`main_unix.cpp:981-1003`),
  logged `[BAT-ARENA] DBAT0 ... FULLY aliased` before the first `[LOWMEM-ZERO] canonical` line in the
  same three logs. On VM off that PA range holds heap bytes, not ROM (the [#1882](https://github.com/khawkins98/NewSheep/issues/1882) exposure), so a PPC
  chase reads RAM that is not ROM; it does not host-fault.
- The [#1909](https://github.com/khawkins98/NewSheep/issues/1909) walk read `[0xFFC10000]` = `456e7472` through the shadow and faulted one level further, at
  `0x456e7484` (`"Entr"+0x12`), because unit 62 is empty. The unit-62 coupling is real; its stated
  reason was not. The same fact was REFUTED once before, for the native ROM band, in
  `docs/archive/2026-07/planning/newsheep/2026-07-13-281-machine-description-producer-task0.md`.

**What replaced it:** a SUSPECTED risk that the 68k shadow is **writable**. It is remapped before the
ROM is write-protected, and the PPC-view ROM-write drop matches `ROMBaseHost` only, so a 68k store
through `$0` may modify the live ROM. [#2075](https://github.com/khawkins98/NewSheep/issues/2075) option D (read-only shadow, dropped writes, exit-time
ROM-integrity receipt) is the adopted direction; unbuilt. The source comments in
`ns_lowmem_zero_canonical.h` and `sheepshaver_glue.cpp` still carry the old premise on main; draft
[#2071](https://github.com/khawkins98/NewSheep/issues/2071) corrects them in `ef3860331`.

Date: `2026-09-26` · Boots: `0` · Source: [audit](https://github.com/khawkins98/NewSheep/issues/2075#issuecomment-5845794504),
[withdrawal on #2071](https://github.com/khawkins98/NewSheep/pull/2071).

### `1938-CLAMP-DEFAULT-KEEPS-INPUT-LATENCY` — REFUTED 2026-09-26 (pre-registered rule; draft PR [#2073](https://github.com/khawkins98/NewSheep/issues/2073), not merged)

**Claim (default-flip premise):** `NS_GUEST_CLOCK=clamp` can be the default guest clock because, on a
quiet host, it changes nothing a user can feel. The pre-registered input-latency rule was: mean ADB
drain age under the default within 10% of `NS_GUEST_CLOCK=host`.

**Refuted (VERIFIED, n=2 per arm, solo, every arm QUIET).** `ss-input-latency.py`, ADB pinned, ROM 9.0.1
× VM off × 9.2.1 ISO. TALK-R0 mean drain age: host 5.61 / 5.29 ms, clamp 7.85 / 7.19 ms (+36-40%).
After `7841a7653` (ADB autopoll on the host clock under clamp): host 5.26 / 5.61 ms, clamp 6.40 / 6.32
ms (+22% / +13%). Still outside the rule. Late drains (≥16.7 ms) were no worse under clamp.

**SUSPECTED cause, not measured.** First pass: `tick_func` kept `next_adb` on the paced clock and woke
late by up to one 1 ms slice plus the publish lag (CONFIRMED by code read, and fixing it halved the
gap). The rest is SUSPECTED to be guest-visible Cuda/VIA timing, which reads the published paced
clock.

**What stands:** clamp stays default-off. Audio e2e, `make e2e` and a VM-on smoke on the default all
passed, so the flip is blocked by latency alone. Accepting the cost or finding the remaining delay
is a maintainer decision.

Date: `2026-09-26` · Boots: `8` latency arms (functional arms listed in [#2073](https://github.com/khawkins98/NewSheep/issues/2073)) · Evidence:
`/Users/Shared/macemu/dumps/defC-1938-20260926/` · Source:
[result](https://github.com/khawkins98/NewSheep/pull/2073#issuecomment-5845407268),
[follow-up](https://github.com/khawkins98/NewSheep/pull/2073#issuecomment-5845785477).

### `2079-GATES-COST-50PCT-VMON-READY` — WITHDRAWN 2026-09-26 (superseded; the comparison was confounded)

<!-- CLAIM-REF: 2079-GATES-COST-50PCT-VMON-READY status=WITHDRAWN -->

**Claim:** arming the lazy-switch gates costs about 50% VM-on time to `[READY]`: "about 660-700 s,
against about 420-440 s unarmed". Stated in the [#2079 body](https://github.com/khawkins98/NewSheep/pull/2079)
as the trade-off the maintainer must decide.

**Withdrawn as a measurement.** The armed figures are [#2061](https://github.com/khawkins98/NewSheep/issues/2061)'s native VF n=3 (664-667 s: three
concurrent boots, 17 foreign compiler or test processes, "outcome-only and not a clean timing
measurement") and [#2052](https://github.com/khawkins98/NewSheep/issues/2052)'s interpreted A/B2 VF (683-707 s, concurrent rounds of 3), plus one branch
trial (604.4 s, INVADED). In those same A/B2 rounds the unarmed U arm took 630-680 s. The 420-440 s
unarmed figure does not come from those rounds, and [#2079](https://github.com/khawkins98/NewSheep/issues/2079) cites no source for it. So the gap mixed
concurrency and load with the gates.

**What replaced it (n=1, not a rate):** the first [#2079](https://github.com/khawkins98/NewSheep/issues/2079) pair on the native form, solo and QUIET, on one
binary (sha256 `5efe24b4…c3`): U1 READY 411.9 s, VF1 READY 418.7 s. The cost is UNMEASURED until the
pre-registered matrix (median and range per arm) reports. The interpreter lanes still pay a
per-instruction wrapper while armed, so an `NS_USE_JIT=0` cost may be real; [#2079](https://github.com/khawkins98/NewSheep/issues/2079) arm (d2) measures it.

Arm: ROM 9.0.1 NewWorld v02.27 × guest VM on × per-run clone of `photoshop701-clean-benchmark-v2.dsk`.
Date: `2026-09-26` · Boots: `2` (U1, VF1) · Evidence: `/Users/Shared/macemu/dumps/defA-1286-20260926/a/`
· Source: [#2061 boots](https://github.com/khawkins98/NewSheep/pull/2061#issuecomment-5843841594),
[pre-registration](https://github.com/khawkins98/NewSheep/pull/2079#issuecomment-5846022591).

<!-- CLAIM-REF: 1608-HOST-LOAD-DOES-NOT-CHANGE-OUTCOMES status=PARTLY_WITHDRAWN -->
### `1608-HOST-LOAD-DOES-NOT-CHANGE-OUTCOMES` — PARTLY WITHDRAWN 2026-09-26 (held as SUSPECTED, not VERIFIED)

**Claim:** "Ordinary host load does not change VM-on guest outcomes", the reason
[#1608](https://github.com/khawkins98/NewSheep/issues/1608) was closed as answered on 2026-09-26
([closure](https://github.com/khawkins98/NewSheep/issues/1608#issuecomment-5843992813)).

**Downgraded.** The closure rests on the zero-boot outcome re-score of retained matrices
([re-score](https://github.com/khawkins98/NewSheep/issues/1938#issuecomment-5828341719)), whose own
limits say:
- n is 2-3 per cell across 9 VM-off binaries, and most VM-off arms, quiet ones included, ran INVADED
  (load5 up to 48.8); 9 of the unarmed quiet arms were harness-void.
- **VM-on busy loops were never run.** The VM-on evidence is SIGSTOP 80/20 from sel 7 (non-READY 4/10
  against 10/26 quiet), which is one stimulus, not "ordinary load".
- The [#2056](https://github.com/khawkins98/NewSheep/issues/2056) mixed-load matrix that would have tested the `.MPP` stall is 20/20 VOID-CONTAMINATED
  (ledger `2056-MPP-STALL-UNDER-MIXED-LOAD`).

**What stands:** load slows boots (wall caps censor them, [#2003](https://github.com/khawkins98/NewSheep/issues/2003)); the one load-triggered outcome
change found (VM-off SIGSTOP 50/50 resonance) is fixed by the clamp; the quiet-host VM-on failures are
the lazy switch ([#2051](https://github.com/khawkins98/NewSheep/issues/2051)). That load never changes a VM-on outcome is SUSPECTED. A gated VM-on
busy-loop arm under a honoured measurement lease would test it.

**Evidence note, 2026-10-02 (added 2026-10-03; see the maintainer ruling below; verdict and status
above unchanged).** A Finder-only VM-on Shut Down repro for [#2082](https://github.com/khawkins98/NewSheep/issues/2082) (ROM 9.0.1 v02.27 ×
guest-authored VM on × private `photoshop701-clean-benchmark-v2` clones, main `760e1926f`, guest
clock clamped to wall time by default) ran some cells under foreign build load
([S1-S3](https://github.com/khawkins98/NewSheep/issues/2082#issuecomment-5959389357)):
- S1, during-run load5 mean 16.8: the Power key was never released (`Power key up` never logged)
  and there was no POWERDOWN in 150 s.
- S3, load5 mean 8.6: Shut Down completed, but in 71.5 s against about 8 s for the uninstrumented
  quiet-host successes (W30, W31).

On a near-quiet host the same Finder-only Shut Down completed 2/2
([S4-S6](https://github.com/khawkins98/NewSheep/issues/2082#issuecomment-5960854746)). So a
functional outcome within a bounded window changed with load on VM on. Limits: n=1 per loaded
cell, those cells were VOID by their own pre-registration (load-confounded, not scored), the S5/S6
durations were inflated by the 68k stream instrument, and starvation under the clamp is not
separable from a guest bug. This bears on the "SUSPECTED" claim above; it does not change it.

**Maintainer ruling, 2026-10-03.** General flakiness under high host load is a known issue. Treat
load as a known variable when scoring a failure: record load5 next to every outcome, and score a
failure on a loaded host as load-confounded rather than as evidence against a fix. Do not rely on
this claim to dismiss load as a cause. Making the emulator stable under load is a wanted but
separate, larger goal, not part of any single fix. The status tag is unchanged pending a measured
VM-on busy-loop arm.

Date: `2026-09-26` · Boots: `0` · Source: the closure and re-score comments above.

<!-- The two 2026-11-12 records below sit here, out of date order, so they do not collide with
     concurrent appends at the end of this list. -->

### `WP1-MAIN-QEMU-DIVERGE-AT-ROM-70322` — WITHDRAWN 2026-11-12 (same day; was DIVERGED-CANDIDATE)

<!-- CLAIM-REF: WP1-MAIN-QEMU-DIVERGE-AT-ROM-70322 status=WITHDRAWN -->

**Claim:** main and QEMU first diverge in early 9.2.2 boot at ladder row `rom-70322`, the second
ScreenBase store (`move.l (a3),$0824` under a `bne` at ROM `0x70320`), because QEMU reads that
opcode between `rom-33a` and `rom-33e` and main's latch first saw it far later.

**Withdrawn by the [#2927](https://github.com/khawkins98/NewSheep/issues/2927) red-team correction.** Main's `[0x824]` changed from `000fdeb0` to
`82008000` in the same `rom-33a`..`rom-33e` interval, which fits the store executing. Main's only
sighting of the row was a stale-`r24` latch with no in-arena hit, and the same MISS appears on the
void v02.27 run, so it is a blind spot of the latch. On QEMU the opcode read comes about 629k
instructions before the `[0x824]` store (19 and 10 instructions for the two comparable writer rows),
so it is most likely a lookahead read, and "the writer is `rom-70322`" is not supported. Corrected
status: no divergence between main and QEMU in early boot is established; this is absence of a
finding, not a certified match. Five of main's "in order" rows were flagged `REGS UNRELIABLE`, and
main's save-record depth is a sampled lower bound while QEMU's is exact, so neither the order nor
the "depth 2 on both rigs" comparison is certified. An opcode READ in a ladder is not execution; see
codex rows `0x50000344` and `0x50070322`.

Arm: universal Mac OS 9.2.2 ISO with its own v02.28 ROM x guest VM off; main via
`newworld-native-product-v0228 --optical` (Coherent Memory), QEMU `mac99` TCG 256 MiB. Date:
`2026-11-12` · Boots: `1` main + `1` QEMU (q1), plus the void v02.27 run · Evidence:
`/Users/Shared/macemu/dumps/epicycle-v2-2886-20261107-f9dg2ajs/lead-20261112-wp1-oracle/` ·
Source: [#2927](https://github.com/khawkins98/NewSheep/issues/2927) (WP1 verdict and its correction comment).

### `SLOW-CPU-WALL-CLOCK-ALONE-REACHES-SLOT15` — NOT REPRODUCED 2026-11-12 on QEMU at ~77x slowdown (n=1); sufficiency at v2's 0.3-1.4M instr/s UNTESTED (open, not closed)

**Claim:** a CPU interpreting far below real speed while guest time follows the host wall clock is,
by itself, enough to produce Epicycle v2's trap-15 stop: seven nested 68k save records and an eighth
request inside the StartInit call at ROM `ffc00344`.

**Result (VERIFIED, n=1).** QEMU slowed with `-icount shift=8,sleep=off` (run r5, about 3.9M
instructions/s, about 77 times slower than unslowed QEMU) follows the healthy ladder to ROM `344`
(ic 2,575,768,907), then never reads `34a` in 15.27B instructions; the screen stays black and the
guest is interrupt-bound (about 21.5k external interrupts, 2.6k DECs and 11k save-record
allocations per 100M instructions). So a slow CPU against a wall clock reproduces v2's stall
point. This run did **not** reproduce v2's stop: the uncapped exception census has 0 program traps from
the slot-15 trap word `0x6806e8fc` over the whole run. Save-record depth was at least 3 within the
logged first 3.48B of 15.27B instructions (d1 270, d2 96,888, d3 2,843): the plugin keeps depth only
while its allocation log is under its 200,000-row cap, which r5 hit at ic 3,477,868,810, so depth
after that point is UNMEASURED and "depth 3, not 7" is not established for the whole run. Slot 15
was never hit over the whole run. Epicycle v2 reached 7 of 7 and slot 15 in both 2026-11-12 trials.

**Status: open.** This is a not-reproduced observation, not a refutation, and it does not close the
idea under Rule 1. r5 ran at about 3.9M instructions/s; v2 ran at about 0.3-1.4M/s, so r5 had 3 to
13 times more instructions per 60 Hz tick than v2 and did not test the claim at v2's rate. It agrees
with the [#2927](https://github.com/khawkins98/NewSheep/issues/2927) correction (whether a slow clock alone fills all seven records is not settled) and
leaves `EPICYCLE-V2-RAW-ROM-OWN-MACHINE-ROUTE`'s SUSPECTED clock cause standing.

**Limits.** QEMU's firmware (OpenBIOS) and devices (Cuda, IDE) differ from v2's own Core99 layer.
This does not refute clock-versus-CPU pressure as a cause or a contributor to v2's stop, and the decisive v2 control (guest clock tied to work) was
never run, because v2 refuses the clock switches. A second v2 defect remains possible.
`shift=10` (r4) hung in the Cuda handshake and is not comparable.

Arm: QEMU 11.0.2 `mac99 -cpu 7400` TCG, 256 MiB, universal 9.2.2 ISO with its own v02.28 ROM, no
disk. Date: `2026-11-12` · Boots: `1` QEMU (r5), against v2's retained trap-15 dumps · Evidence:
`/Users/Shared/macemu/dumps/epicycle-v2-2886-20261107-f9dg2ajs/lead-20261112-qemu-oracle/r5/`
(`observation/analysis.json`, `observation/census.json`, `rt/qemu.log`) · Source: [#2927](https://github.com/khawkins98/NewSheep/issues/2927).

### `2681-PM-LIST-HEAD-IS-STACK` — WITHDRAWN 2026-10-30 (a numeric-range resemblance, not a stack-ownership witness)

<!-- CLAIM-REF: 2681-PM-LIST-HEAD-IS-STACK status=WITHDRAWN -->

**Claim:** the Process Manager list-head values at `0x0f129394`/`0x0f129398` (moving slot
data+0x35f4, TOC+0x2cf8) are stack addresses, so the list head is bad or dangles into a stack.
Stated in the [#2681](https://github.com/khawkins98/NewSheep/issues/2681) `nm-owner-offline` and `battery-offline` packets and in coordinator messages.

**Withdrawn.** A re-read of all three immutable exit dumps (S3-seven, eight, nine) gives low-memory
HeapEnd `[$114]` = `0x0f129550` and BufPtr `[$10c]` = `0x0f12f6f6`. The candidate addresses lie below
both, in the tail of heap/zone storage, not in the separately observed `0x0f141xxx` system-side
stack region. Nearby seven/nine words hold many self-links. That is consistent with a list
sentinel, but a sentinel is not proved. The PEF data-base derivation and the slot locations still
stand. Exact ProcessMgr field meaning, allocator ownership and a node free/reuse order are not
established. Do not infer a bad head, a dangling stack owner or a writer from these values. The
addresses are run-local heap addresses and get no `addresses.tsv` row.

Arm: universal Mac OS 9.2.2 v02.28 × product hybrid (guest VM activation declined) × per-run private
clone of the installed golden 9.2.2 target.
Date: `2026-10-30` · Boots: `0` (offline re-read of retained dumps) · Evidence:
`/Users/Shared/macemu/dumps/nvram-s3-20261030/sentinel-correction/REPORT.md` and
`raw-boundary-check.json` beside it; supersedes the stack reading in
`/Users/Shared/macemu/dumps/nvram-s3-20261030/nm-owner-offline/REPORT.md` and `battery-offline/REPORT.md`
· Source: [#2681](https://github.com/khawkins98/NewSheep/issues/2681).

### `2681-LEGACY-NVRAM-HLE-LIVE-UNDER-WIRE` — REFUTED 2026-10-30 (the v02.28 sealed cutover installs no nvram2..7 HLE site)

**Claim:** under `NS_NVRAM_NATIVE_WIRE=1` the legacy `EMUL_OP` NVRAM/XPRAM HLE (the ROM's nvram2..7
routines patched to `M68K_EMUL_OP_NVRAM*`/`XPRAM*`) is still live beside the native bank, so PRAM
reads or writes may be served by the host XPRAM array.

**Refuted (VERIFIED from source plus an in-band commit receipt, n=1).** Every NVRAM/XPRAM `EMUL_OP`
emitter is in the legacy mutator in `rom_patches.cpp` (around lines 4060-4200). The S3-seven boot
committed the sealed plan with that mutator skipped:
`[ROM-COMPAT-CUTOVER] COMMITTED: sealed plan 87/87, ... legacy-mutators=skipped, identity=ecc6f29a`
(`native-map-s3-seven/slot-copy/boot.log:79`). The sealed plan's `patch68k-nvram-policy`
(`rom_compat_plan.hpp:4698-4736`) is a no-write site off v02.13. It commits only when the nvram2..5
and nvram7 prologues, and off v02.13 nvram6 too, are absent from the whole admitted image, so no
NVRAM HLE opcode exists in the v02.28 ROM. The native route, not the host XPRAM array, serves the
classic accessors (rows `[0x50007770,0x500077d2]` and `[0x500077e0,0x50007834]` in `addresses.tsv`).

**Limit.** This refutes installation of the ROM-site HLE, not every possible host XPRAM caller. The
S3-eleven `XPRAM-TRACE` printer registers only on its first traced HLE call, so its zero rows are
UNPRINTED, not a measured zero (`native-map-s3-eleven-xpram-watch/REPORT.md`).

Arm: universal Mac OS 9.2.2 v02.28 × product hybrid (guest VM activation declined) × per-run private
clone of the installed golden 9.2.2 target.
Date: `2026-10-30` · Boots: `1` (S3-seven receipt) · Evidence:
`/Users/Shared/macemu/dumps/nvram-s3-20261030/native-map-s3-seven/slot-copy/boot.log` · Source: [#2681](https://github.com/khawkins98/NewSheep/issues/2681),
[#2746](https://github.com/khawkins98/NewSheep/issues/2746).


### `2681-APPLETALK-TRAFFIC-NECESSARY` — REFUTED 2026-10-31 (the tested inactive arm still fails)

**Claim:** AppleTalk network traffic is necessary for the S3 native-wire failure,
so disabling the network/AppleTalk provides a healthy remedy.

**Refuted within the retained arms.** S3-thirteen with `NS_NW_GMAC=0` still
reported DSErrCode `0003` before READY. S3-twenty's guest-authored AppleTalk-inactive
arm still reported `000a`, with GMAC driver reads/writes and TX/RX zero. This does
not prove every AppleTalk software path inactive or exclude its participation in
another arm; the failure code also changed. Source `ee0dc67a2d95b4149b98feb9d918704a3479843e`; emulator SHA256
`b9725a6cb96230efcf1c1398ce5cd46fef9f6c38c438dad5210b493dcf5d8b25`.

### `2681-MODEM-REMOVAL-HEALTHY-REMEDY` — REFUTED 2026-10-31

**Claim:** removing Internal USB Modem makes native-wire S3 healthy.

**Refuted, n=1.** S3-eight removed that exact extension and failed with DSErrCode
`0002` before SYSV/READY. The different error is not a healthy boot and does not
exclude modem code from other failure paths. The host mount also added HFS+
metadata, so this was not a byte-isolated disk comparison. Source `ee0dc67a2d95b4149b98feb9d918704a3479843e`; binary SHA256
`b9725a6cb96230efcf1c1398ce5cd46fef9f6c38c438dad5210b493dcf5d8b25`.

### `2681-SPEECH-REMOVAL-HEALTHY-REMEDY` — REFUTED 2026-10-31

**Claim:** removing Speech Recognition makes native-wire S3 healthy.

**Refuted, n=1.** S3-23 disabled Speech Recognition, Speakable Items, Speech
Listener and Speakable Items Strip, preserving forks/CNIDs; speech synthesis
remained. DSErrCode became `0005`, READY stayed false. The equivalent `gpch` 779
fallback reached a different victim in Modem PPC code. This rejects the tested
remedy, not every role for speech code. Source `c16eccabbc0c05e96b2432c2a43f17f931986987`; binary SHA256
`fd63f0aef84c4aafd1330abe996d9ca1f471fa26ab95f47fda82998205e3097c`.

### `2681-FORMATTED-GENESIS-NECESSARY-CAUSE` — REFUTED 2026-10-31

**Claim:** the host-authored formatted bank image is necessary for S3's failure.

**Refuted, n=1.** S3-seventeen used the actual all-FF erased genesis, with
`NS_NVRAM_NATIVE_WIRE_GENESIS=erased`; it still failed with `000a` before READY.
The device counted 8193 A reads, one B read and zero writes. Source
`c06c9e7eef1c07f8bc872701276f023dce7faed4`. This does not qualify a healthy
all-FF first factory writer or refute every bank-content defect. The later healthy
formatted S3-28 arm is separately qualified in
[newworld-boot/NVRAM-NATIVE-WIRE.md](../newworld-boot/NVRAM-NATIVE-WIRE.md).

### `2681-JIT-CONTENT-REUSE-ROLLBACK-REMEDY` — REFUTED 2026-10-31

**Claim:** disabling JIT content reuse makes this S3 arm healthy.

**Refuted, n=1.** S3-ten-a's launch receipt recorded
`NS_JIT_CONTENT_REUSE=0`, requested=0/effective=0; it still reported `000a`.
This is an outcome probe, not a performance measurement. It does not refute a
general JIT cause: interpreter ON arms were capped/INCONCLUSIVE, not equivalent
failures. S3-ten-b's past-RAM rollback branch was not reached and is UNMEASURED
as a wild-access discriminator. Source `ee0dc67a2d95b4149b98feb9d918704a3479843e`; binary SHA256
`b9725a6cb96230efcf1c1398ce5cd46fef9f6c38c438dad5210b493dcf5d8b25`.

### `2681-PHYSICAL-INTERZONE-OVERLAP` — REFUTED 2026-10-31 (four snapshots only)

**Claim:** physical System/Application zone overlap explains the retained S3
ControlsLib storage reuse.

**Refuted for the four inspected snapshots.** Independent big-endian low-memory
reads show SysZone starts at `00040000`; its bkLim is respectively `01ad38f0`,
`01541020`, `014d5580`, `0158ca60` in healthy OFF, seven, 22 and 23. Their
ApplZone starts are `0ec41ea0`, `0ec41f50`, `0ec41f30`, `0ec41f70`, all above
the System zone limit. ExpandMem is `000628a0`, BufPtr `0f12f6f6` in all four.
The inspected reuse lies inside SysZone. This does not establish all virtual
mapping, aliasing or lifetime invariants, nor identify the original cause.
Independent byte reads and full dump hashes: `layout-pins.json` under
`/Users/Shared/macemu/dumps/nvram-codex-learnings-20261031/`.

### `2681-500ED8A8-NK-SWITCH-WITNESS` — REFUTED 2026-10-31 (unauthenticated classification)

**Claim:** counts at `0x500ed8a8` measure the NanoKernel switch, and the paired
739772/880329 visits discriminate the S3 failure mechanism.

**Refuted as a measurement claim.** Independent retained v02.28 decode gives
`crclr cr5eq` at that coordinate, then `mfcr r12`; no NK-switch identity was
established. The adjacent sequence includes a later `sc`, so these two opcodes
alone also do not classify the whole routine's purpose. The visit counts remain
counts at that coordinate; they are not an authenticated NK-switch witness.
Reference ROM SHA256
`76d2b20e6c3e077c2c24d7d82c0b477bf855592450dde73e1527b7c132ec4933`;
independent decode `nvram-codex-learnings-20261031/source-pins.json` under
`/Users/Shared/macemu/dumps/`.

**Common scope and provenance for the seven records above:** universal Mac OS
9.2.2 v02.28 x product hybrid (guest VM activation declined) x private installed
golden clones, diagnostic native wire ON except the named OFF snapshot.
Date `2026-10-31`; new boots `0` (retained evidence reconciliation). Primary
packets under `/Users/Shared/macemu/dumps/nvram-s3-20261030/`:
`native-map-s3-thirteen-gmac-off/`, `native-map-s3-twenty-appletalk-inactive/`,
`native-map-s3-eight-raw/`, `native-map-s3-23-speech-disabled/`,
`native-map-s3-seventeen-erased/`, `s3-ten-review/`, `s3-23-offline/`.
The separate `2681-LEGACY-NVRAM-HLE-LIVE-UNDER-WIRE` record above already
refutes ROM-site dual authority; an unarmed XPRAM trace is UNPRINTED, not proof
that all host XPRAM callers are absent. Trackers [#2681](https://github.com/khawkins98/NewSheep/issues/2681) and [#2706](https://github.com/khawkins98/NewSheep/issues/2706) are not made
complete by these finite refutations.

### `EPICYCLE-HVF-BACKEND-FASTER-ON-922-BOOT` — REFUTED 2026-11-12 (boot to READY on the supported arm; per-exit cost assumed)

**Claim:** running the guest on Epicycle's hypervisor-backed CPU, behind main's machine, would make
the supported 9.2.2 boot faster, because hardware translation removes main's software MMU cost.
Stated in the 2026-11-03 Epicycle PRD and carried by [#2843](https://github.com/khawkins98/NewSheep/issues/2843), [#2885](https://github.com/khawkins98/NewSheep/issues/2885) and [#2924](https://github.com/khawkins98/NewSheep/issues/2924).

**Refuted against kill lines registered before the run (VERIFIED counts, n=1 per boot).** The leg
that needs no assumed quantity is the "RAM-region JIT code below 30% of the CPU thread" line: RAM
code, the part a hardware MMU could speed up, is 15.7% including the NanoKernel, 5.0% without it.
The boot also executes **54.4M** system-class instructions to READY (SPRG/SRR moves, `rfi`, `sc`,
traps, DEC and timebase reads, `mtmsr`, `mtsr`), each an exit if delegated to main's interpreter
(54.6M including interrupts; 13.4M if SPRG/SRR moves stay in the VM; 8.7M with optimistic
batching). The "exit cost above 25% of CPU-s to READY" line is crossed above 0.12 µs per exit in
the fully delegated case and above about 0.77 µs in the batched case; v1's own logs bound the mean
at no more than 1.17 µs, so in the batched case this leg rests on the assumed exit cost. The C-side
software translation (XLATE) bucket is about 5.8% of the CPU thread; translation emitted inline in
JIT code is counted in the JIT-code buckets. CPU-s to READY was 28.18 (census boot) and 26.71
(clean boot). Wording corrected 2026-11-12
([#2927 correction](https://github.com/khawkins98/NewSheep/issues/2927#issuecomment-6825792536)).

**Limits.** The per-exit cost was assumed (1-3 µs), never measured: the HVF microbenchmark was
skipped because no HVF binary could be called host-safe. Exits were counted per instruction, not
per batched exit; even the most optimistic batching (8.7M exits) adds 33-98%. One 35 s sample
window, missing the last ~12 s before READY. This covers boot to READY only, not application
workloads ([#2827](https://github.com/khawkins98/NewSheep/issues/2827) studied one and stayed INCONCLUSIVE). It does not refute hardware-assisted
translation in general, and it does not say the Epicycle work was wrong. Reopen conditions are in
[Epicycle history and decision](../planning/EPICYCLE-DECISION.md#when-to-reconsider).

Arm: `origin/main` `fe9c2e584` plus two default-off diagnostic commits; Coherent Memory x universal
Mac OS 9.2.2 v02.28 x guest VM off x private clone of an installed 9.2.2 disk, profile
`newworld-native-product-v0228`. Date: `2026-11-12` · Boots: `2` · Evidence:
`/Users/Shared/macemu/dumps/epicycle-v2-2886-20261107-f9dg2ajs/lead-20261112-exit-cost/`,
[#2927 WP0 result](https://github.com/khawkins98/NewSheep/issues/2927#issuecomment-6823494886),
[report](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/epicycle/2026-11-12-wp0-exit-cost-report.md) · Source: [#2927](https://github.com/khawkins98/NewSheep/issues/2927).

### `NATIVE-BCTR-WITHOUT-LINKING-CUTS-DISPATCH` — REFUTED 2026-11-12 (as a dispatch-cost lever; bounded estimate)

**Claim:** compiling `bcctr`/`bclr` natively, without block linking or a jump cache, removes a
significant share of main's per-dispatch cost, because bridged indirect branches are frequent.

**Refuted as a lever.** Two earlier trials changed nothing useful: a narrow native conditional
`bcctr` was semantically correct but made the visual lifecycle 7.3% slower, and an
unconditional-even `bctr` treatment moved a pre-Finder phase median 3.14 to 3.13 s while settled
Finder regressed slightly (comment at the `bcctr` case in
`SheepShaver/src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp`; 2026-07, 9.2.1-era arms). The WP0 sample
explains why: such a change removes only the bridge call, and every block exit still returns to the
C dispatcher. The branch handler is 0.9% of samples and bridge glue about 1.1%, so the ceiling is
about 2% (ESTIMATED), below those trials' noise, while the round trip itself, about 29 ns per
dispatch, is untouched.

**Limits.** The ceiling is arithmetic on one sample window. This does not refute an inline jump
cache, which skips the round trip on a hit (WP5 C4, conditional on an exit-kind histogram), nor
native SPRG/SRR moves, which let the block continue (WP5 C2).

Date: `2026-11-12` · Boots: `0` new (re-read of the WP0 B1 sample) · Evidence:
[WP5 design](../planning/2026-11-12-CPU-DISPATCH-THINNING.md) section 2 · Source: [#2927](https://github.com/khawkins98/NewSheep/issues/2927).

### `EPICYCLE-V2-RAW-ROM-OWN-MACHINE-ROUTE` — CLOSED 2026-11-12 (route abandoned; stall mechanism VERIFIED, cause SUSPECTED)

**Claim:** booting the unpatched v02.28 ROM on Epicycle's interpreter, under v2's own Core99
firmware and devices and without SheepShaver's ROM patches or HLE services, is a viable route to a
9.2.2 desktop.

**Closed on its record.** Five days and 305 commits (+49,981/-730 lines) produced no Happy Mac; the
last trial stopped at "trap 15" inside ROM StartInit after 1,227,517,520 attempts. VERIFIED from
two trials' RAM dumps: trap 15 is the NanoKernel's fatal debugger stop, taken because the native
Time Manager interrupt handler had nested through all 7 of the 68k emulator's save records.
SUSPECTED cause: guest time taken from the host wall clock while interpreting at roughly 0.3-1.4M
instructions/s. VERIFIED in QEMU: a healthy boot never uses more than 2 save records, and QEMU
slowed about 77 times stalls at the same StartInit call (`ffc00344`, never returning to
`ffc0034a`) with a logged depth of at least 3 (the allocation log is capped and covers only the
first 3.48B of 15.27B instructions; slot 15 was never hit over the whole run). INFERRED: at that rate, QEMU's ~290M-instruction stretch
to the first screen publication alone takes ten minutes or more, so timeouts would look like hangs.

**Limits.** The clock cause was never tested on v2, which refused the clock switches; a second v2
defect is possible. This closes the route as run, not full-machine emulation in general: QEMU boots
the same ROM to the Finder. It also does not refute v1's shape (Epicycle inside the patched-ROM
SheepShaver), which reached Welcome and stopped on separate problems.

Arm: universal 9.2.2 ISO with its own v02.28 ROM, v2's owned machine, no disk; QEMU `mac99` TCG,
256 MiB, same ISO. Date: `2026-11-12` · Boots: `0` new on v2 (retained dumps), 4 QEMU runs (r1, r2, r4, r5) ·
Evidence: [trap-15 analysis](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/epicycle/2026-11-12-trap15-analysis.md),
[QEMU oracle](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/epicycle/2026-11-12-qemu-oracle-report.md),
`/Users/Shared/macemu/dumps/epicycle-v2-2886-20261107-f9dg2ajs/` · Source: [#2885](https://github.com/khawkins98/NewSheep/issues/2885), [#2924](https://github.com/khawkins98/NewSheep/issues/2924), [#2927](https://github.com/khawkins98/NewSheep/issues/2927).

### `2982-EDGE-CELL-IS-THE-MECHANISM` — REFUTED 2026-11-14 (a trigger, not the mechanism; SUSPECTED same class as the [#1151](https://github.com/khawkins98/NewSheep/issues/1151) SUBPAGE tail bomb)

**Claim:** the [#2623](https://github.com/khawkins98/NewSheep/issues/2623) change that marks the `ata-3` DMA interrupt cell (source `0x0e`) edge-sensed
breaks the VM-on Photoshop lane through interrupt handling. The suspected route was that the guest
ATA driver programs the interrupt controller differently and disk interrupt servicing goes wrong.

**Refuted as a mechanism.** The cell is one of several device-tree changes that move the guest's
VM-shadow address. That address predicts the outcome in 41 of 41 scored runs, and two device-tree
interventions change the outcome by changing the address.

- VERIFIED: the hypothesis test passes on its own terms. On one binary, forcing the level cell
  with packet DMA left on gave no `$AF0` error 2/2, and the edge control failed with `0003` 1/1.
- VERIFIED: the guest's disk I/O does not diverge. `NS_M18_ATA_CMD_RING` (cap raised to 4096 in a
  temporary build) shows the first 1,310 commands, with LBA and count, identical in the edge and
  level arms. The edge arm stops at command 1,310 (1,286 reads).
- VERIFIED: the outcome follows the `[NW-VM-SHADOW] INSTALLED selector=56` geometry. The scope is
  every boot log carrying that line under the evidence root from 2026-11-13/14: this record, the
  bisect and the WP5 round-6 runs.
  - `mode=subpage`: 20 of 20 failed (19 with `0003`, one with `000c`, at 29-58 s).
  - 16 KiB-aligned shadow (`ea=00378000` or `0037c000`): 21 of 21 had no `$AF0` error through
    their 75 s-30 min caps.
  - That is 41 scored runs. Two more (`d6`, `d7`, rc=70) were host SIGSEGVs in this record's own
    temporary tail-view probe, caused by a 64-bit address-arithmetic bug in the probe, and are not
    scored.
- UNDETERMINED: whether aligned runs are healthy. **None of the aligned runs reached READY**,
  including a 30-minute WP5 run (`vmon2-on`). The short aligned runs executed about five times
  fewer blocks per second than the subpage ones (about 1.0M/s against about 5M/s), so "no error"
  may hide a different stall. Whether an aligned run reaches the Finder in a full-length lane is
  UNMEASURED here.
- VERIFIED, n=1 and n=2: the interventions. Both used a temporary patched build that is not in the
  repository; its patch, `temp-diag-v2.patch`, is kept with the evidence.
  - The level cell plus an unused 256-byte `ata-3` property moved the shadow to `00377000` and
    failed exactly as the edge arm did (same 1,310 commands, same loop registers), n=1.
  - The edge cell plus a 20,480- or 21,504-byte property moved it to `0037c000` (aligned) with no
    error, n=2.
  - An 8 KiB pad gave `00379000` and a 16 KiB pad gave `0037b000`; both are subpage and both failed.
- VERIFIED, the fault: a 68k illegal-instruction exception (vector 4, `SR=0000`, PC `0x004773de`,
  `A0 = 0x004771e2` = tail start `0x477000` + `0x1e2`) is taken inside the subpage tail
  `[0x477000,0x47b000)`. At the exception, the tail snapshot holds `0x00040048` at `0x004773dc`, so
  the word at the PC is `0x0048`. As a 68k opcode that is ORI with an address register
  destination, which is illegal. Flat memory holds the `0x00000080` page-array fill there
  (`pml_live_consult_ea` returned the identity address, which can also mean a miss).
- SUSPECTED: this is the same class as the [#1151](https://github.com/khawkins98/NewSheep/issues/1151) tail bomb (`ea=00375000`, `0x0047601e`). The A0
  offset (tail + `0x1e2`) and the `0x00040048` heap-link word match. The fault offsets differ: tail
  + `0x3de` here against `0x101e`, and the link word at tail + `0x3dc` against `0x101c`.
- SUSPECTED: how the cell moves the shadow. The level and edge device trees are the same size, so
  some guest allocation made for an edge-sensed source is the likely cause. That allocation is not
  identified. One visible difference: the guest's virtual-window copy of `IVPR[0x0e]` is
  `0x80040004` (edge, priority 4) against `0x80420004` (level, priority 2).
- UNDETERMINED: why the subpage fault happens. `1151-TAIL-ROUTING-CAUSES-BOMB` already showed that
  correcting the tail routing does not clear the September bomb.

**Consequences.**

- Advertising the level cell when no CD drive is attached would remove this error code only by
  moving the shadow back to `00378000`. Any later device-tree or early-allocation change of a few
  hundred bytes can undo that. It would also make the no-CD device tree differ from real KeyLargo,
  which declares the DMA cell edge-sensed.
- `NS_M18_ATAPI_DMA=0` is a rollback for the error code, not a demonstrated pass.
- INFERRED: the lane avoided this error between [#2319](https://github.com/khawkins98/NewSheep/issues/2319) and [#2623](https://github.com/khawkins98/NewSheep/issues/2623) because the guest happened to choose
  an aligned address. The evidence is six bisect boots before [#2623](https://github.com/khawkins98/NewSheep/issues/2623), all aligned and error-free;
  none reached READY.
- A VM-on result is readable only with its shadow line.

Arm: `heavy-finder-v0227-vmon` (v02.27 ROM 9.0.1, Routed Memory, guest VM on) on a private APFS
clone of `photoshop701-clean-benchmark-v2.dsk`, no CD drive, one host. Base `origin/main`
`bde74183c` (binary sha256 prefix `fb2f7cb5fa6278cb`), plus temporary diagnostic builds that were
never committed.

Step-3 controls:
- The same medium with `NS_M18_GUEST_VM_OFF=1` published no shadow and had no error.
- The q314 disk under `heavy-finder-v0227` with `NS_M18_GUEST_VM_OFF=0` also published no shadow
  (READY at 23.6 s). It could not test VM on with a second medium, so that question is
  UNDETERMINED.

Date: `2026-11-14` · Boots: `22` new (2 unscored probe crashes) plus retained bisect and WP5 runs ·
Evidence: `/Users/Shared/macemu/dumps/epicycle-v2-2886-20261107-f9dg2ajs/lead-20261113-ata-dma-edge-cell/`
(`runs.log`, per-run `rundir/boot.log`, `temp-diag-v2.patch`), `lead-20261113-bisect-vmon/`,
`lead-20261113-wp5-c4-stage2/round6/` · Source: [#2982](https://github.com/khawkins98/NewSheep/issues/2982), [#2623](https://github.com/khawkins98/NewSheep/issues/2623), [#1151](https://github.com/khawkins98/NewSheep/issues/1151).

<!-- LEDGER-RECORDS-END -->
