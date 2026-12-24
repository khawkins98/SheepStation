# 68k-PC path-differ (diag-loop-v2)

Directly diff our NewWorld 68k execution path against a **known-good reference**
instead of relocating the boot root by static RE. The qemu-rig boots the *same*
9.0.1 ROM on QEMU mac99, and QEMU runs the PPC ROM natively, so Apple's built-in
68LC040 emulator (a PPC blob in the ROM) is the reference 68k interpreter. Inside
that emulator the **68k PC lives in guest GPR r24** — exactly our DR-emulator
convention. The r24 values it sees (`0x5000xxxx`-class 68k PCs) are directly
comparable to the ones our `NS_DR_R24_RING` records.

Three pieces:

| File | Role |
|------|------|
| `qemu-r24-plugin.c` | QEMU TCG plugin: records QEMU's r24 transition ring, same format as our `[R24RING]`. |
| `r24-pathdiff.py` | Aligns our ring vs QEMU's, prints the first divergence, symbolized via `docs/newworld-boot/ADDRESS-CODEX.md`. |
| `../src/kpx_cpu/.../ppc-cpu.cpp` | `r24ring_dump_atexit()` — our side, enabled with `NS_DR_R24_RING=1`. |

## 1. Capture OUR ring

```bash
# A NewWorld diagnostic boot with the r24 ring enabled (slot protocol):
SheepShaver/tools/ss-slot-boot.sh --profile heavy-baseline --label pathdiff --timeout 60 \
    --env 'NS_DR_R24_RING=1 NS_TERM_DUMP=1'
# -> grep the "[R24RING]" block out of <rundir>/boot.log into ours.log
```

## 2. Build + run the QEMU plugin

```bash
# Build (macOS — the -undefined dynamic_lookup is REQUIRED; see the .c header):
cc -O2 -fPIC -shared -Wl,-undefined,dynamic_lookup \
   -I/opt/homebrew/include $(pkg-config --cflags glib-2.0) \
   SheepShaver/tools/qemu_oracle/qemu-r24-plugin.c $(pkg-config --libs glib-2.0) \
   -o /tmp/qemu-r24-plugin.so

# Run via the rig (capture stderr -> theirs.log):
QEMU_EXTRA_ARGS="-plugin /tmp/qemu-r24-plugin.so -d plugin" \
    SheepShaver/tools/qemu_oracle/qemu-rig.sh --timeout 120 2>&1 | tee theirs.log
```

### Early-boot capture (witnessing machine-detect / the first ftentox)

The plugin's ring would otherwise keep only the most recent transitions and dump
at quit, so the brief, very early init events (machine-detect, the first
`ftentox` at QEMU `0xffc075d0`) are buried by the Finder idle loop long before a
timed quit. Two NS-prefixed env knobs fix this:

```bash
# Stop + dump the instant QEMU's r24 first reaches a target 68k PC. The ring
# then ENDS at the target, so the whole path leading up to it is preserved.
# NOTE: this is the QEMU-NATIVE address (0xffc0xxxx), not the rebased 0x5000xxxx.
QEMU_EXTRA_ARGS="-plugin /tmp/qemu-r24-plugin.so -d plugin" \
    NS_R24_STOP_PC=0xffc075d0 \
    SheepShaver/tools/qemu_oracle/qemu-rig.sh --timeout 120 2>&1 | tee theirs.log
#   NS_R24_STOP_PC_NOEXIT=1  -> dump at the PC but keep QEMU running.

# Or: never overwrite the first N records (frozen boot prefix) + a wrapping tail.
QEMU_EXTRA_ARGS="-plugin /tmp/qemu-r24-plugin.so -d plugin" \
    NS_R24_KEEP_FIRST=4096 SheepShaver/tools/qemu_oracle/qemu-rig.sh --timeout 120 2>&1 | tee theirs.log
```

`NS_R24_STOP_PC=0xffc075d0` is the recommended recipe: it captures the 68k path
from reset up to QEMU's first `ftentox`, exactly the window we need to answer
"does QEMU run the vector-installer (`0xffc04912`) / FP-presence probe
(`0xffc0ccfa`) before the first `ftentox` (`0xffc075d0`), and where does our path
diverge?" Combine with `NS_R24_KEEP_FIRST` if you want to keep running past the
target while still guaranteeing the early prefix survives.

### Full-path coverage (multi-dispatcher capture)

The 68k emulator has **several** dispatch blocks — the `lhau`/`mtctr`/`bctr`
opcode-dispatch idiom recurs at multiple PCs, and reset/VBR-setup plus the
exception sub-dispatch paths route through *other* blocks entirely. Attaching to
just one idiom block records only a **subset** of 68k PCs, so the installer's
**caller** (which runs in another block) is missed and the QEMU ring starts
mid-stream. The plugin captures the full path three ways:

- **All-blocks (default, no `dispatch=`):** attach the r24-read callback to
  **every** translated block — mirroring our side (`ppc-cpu.cpp` records r24 at
  every PPC JIT block-entry). This captures the whole 68k path (reset → … →
  installer → … → ftentox) regardless of which block produced each transition.
  Non-68k-PC garbage (r24 is just a GPR outside the emulator) is rejected by a
  value window `[NS_R24_LO, NS_R24_HI]` (default the mac99 ROM
  `0xffc00000..0xffffffff` — where reset, the installer `0xffc04912`, and
  `ftentox` all live). Widen with `NS_R24_LO`/`NS_R24_HI` for RAM-resident 68k
  code, or set `NS_R24_NOFILTER=1` to record every changed r24. Idiom blocks are
  still logged as `[R24RING-QEMU] candidate dispatcher PPC PC=0x...`.
- **Pin it (`...,dispatch=0x5036xxxx`):** sample only that one block (sets
  all-blocks off).
- **Idiom-only (`...,allblocks=0`):** the legacy mode — attach only to
  opcode-dispatch-idiom blocks. Narrower; superseded by all-blocks.

**Caveat:** the rig's OpenBIOS CD boot is flaky under QEMU 11.x (~2/3 stall at
`Trying cd:,\:tbxi…`). If the dump shows ~0 transitions, that's the rig — retry
(loop the rig a few times).

## 3. Diff

```bash
python3 SheepShaver/tools/diagnostics/r24-pathdiff.py ours.log theirs.log
# -> common-run length + first N PCs on each side at the divergence, named.

# Align on a different shared PC (default = the 68k reset entry 0x5000002a):
python3 SheepShaver/tools/diagnostics/r24-pathdiff.py ours.log theirs.log --anchor 0x50004912
# Or align on the longest common contiguous run instead of a fixed PC:
python3 SheepShaver/tools/diagnostics/r24-pathdiff.py ours.log theirs.log --lcs

# Quick self-test (rebase + anchor-align of rings with different prefixes):
python3 SheepShaver/tools/diagnostics/r24-pathdiff.py --selftest
```

Exit 0 = identical, 1 = divergence (or one ring a prefix of the other), 2 = parse
error. Both inputs may be raw logs — the parser picks out the ring lines.

**Anchor alignment (why it's required):** the two rings rarely start at the same
boot event — the QEMU plugin may begin recording mid-stream, or each side
captures a different amount of early prefix. Aligning from index 0 then reports a
**false "divergence at index 0"** that is purely a coverage/start-point artifact.
The tool instead aligns both rings at a **shared anchor PC** (default the 68k
reset entry `0x5000002a`, in canonical rebased terms) and reports the first
**real** divergence *after* the anchor. If the anchor is absent from either ring
it falls back to the longest common contiguous PC run (`--lcs` forces this);
`--anchor 0xADDR` picks a different shared PC.

**Rebasing (why it's required):** both emulators load the same 9.0.1 ROM but at
different bases — ours at `0x50000000` (PCs read `0x5000xxxx`), QEMU mac99 at
`0xffc00000` (PCs read `0xffc0xxxx`). Without normalization the diff reports total
divergence purely from the base offset, and the codex (authored in `0x5000xxxx`
terms) symbolizes nothing on the QEMU side. The tool now **rebases both rings to
the canonical `0x50000000` base** (`pc - rombase + 0x50000000`) before aligning
and symbolizing. Each side's ROMBase is auto-detected (the dominant 1MB-aligned
cluster of its PCs) or pinned with `--our-rombase` / `--qemu-rombase`.

## Status (2026-06-19)

- `qemu-r24-plugin.c`: **proven live end-to-end.** A rig boot loaded the plugin,
  the translate callback attached to dispatcher-idiom blocks, the exec callback
  read guest r24 via `qemu_plugin_read_register`, and the atexit dump fired on a
  graceful monitor `quit` — **177,615 transitions recorded**. (NB: the rig leaves
  QEMU running; send `qemu-mon.py --sock <rundir>/mon.sock quit` to trigger the
  atexit ring dump into `<rundir>/qemu.log`. A SIGKILL loses the ring.)
  - **Remaining gap = the rig boot, not the plugin.** That run hit the documented
    OpenBIOS stall and never reached the 9.0.1 68k ROM, so r24 held firmware-era
    data (`0x0034xxxx`/`0xffc0xxxx`) and the auto-detect candidates
    (`0x6806e974`, `0x6806e9b8`, `0x68065e48`, `0x68065e50`) are early
    false positives, not the 68k opcode dispatcher. We have NOT yet seen r24 march
    through `0x5000xxxx` 68k PCs — that needs a non-stalled boot (retry the rig).
    Once a candidate's r24 shows `0x5000xxxx`, pin it with `dispatch=0x...`.
- `r24-pathdiff.py`: **working** on sample input (identical / divergence /
  prefix paths, `*N` dedup parsing, codex range+singleton symbolization).

### 2026-06-19 — COVERAGE fix (full 68k-path capture + anchor align)

The path-differ confirmed the key divergence (QEMU runs the CPU-vector installer
`0xffc04912`; ours doesn't) but two coverage bugs blocked pinning the installer's
**caller**:

- **MULTI-DISPATCHER CAPTURE (`qemu-r24-plugin.c`).** The plugin attached only to
  one opcode-dispatcher idiom block, recording a subset of 68k PCs; the caller's
  block (which runs earlier, in another dispatch block) was never captured, so
  QEMU's ring started mid-stream at the installer. Fixed by **all-blocks capture**
  (default): the r24-read callback now attaches to *every* translated block, with
  a 68k-PC value window (`NS_R24_LO`/`NS_R24_HI`, default mac99 ROM) rejecting the
  non-emulator r24 garbage. This mirrors our side and captures reset → … →
  installer → … → ftentox, so the caller (the PC immediately before `0xffc04912`)
  is now in the ring. Plugin rebuilds clean; logic verified by code review (a
  non-stalled live rig boot is still needed to witness the caller — see caveat).
- **ANCHOR ALIGN (`r24-pathdiff.py`).** Index-0 alignment reported a false
  divergence at index 0 whenever the two rings had different start points. Now
  aligns both at a shared anchor PC (default the 68k reset `0x5000002a`) — or the
  longest-common-substring — and reports the first *real* divergence after it.
  Covered by the extended `--selftest` (two rings with different prefixes align at
  the reset anchor and find the real divergence; LCS fallback too).
- **OUR SIDE was already broad.** `r24ring_record()` in `ppc-cpu.cpp` is called at
  *every* PPC JIT block-entry (the DR dispatch hook), not at a single dispatcher,
  so `NS_DR_R24_RING` already captures the full path (reset → ftentox). No change
  needed on our side — only the QEMU side was single-dispatcher-limited.

### 2026-06-19 — dogfood fixes (rebase + early-boot capture)

Two bugs found in live use were fixed:

- **REBASE (`r24-pathdiff.py`).** QEMU's 68k PCs are at `0xffc0xxxx` (ROMBase
  `0xffc00000`); ours are at `0x5000xxxx` (`0x50000000`). The aligner and codex
  symbolization assumed `0x5000xxxx`, so a real QEMU ring yielded 0 symbol matches
  and "total divergence" from the base offset alone. Both rings are now rebased to
  the canonical `0x50000000` base (auto-detected ROMBase or `--our-rombase` /
  `--qemu-rombase`) before alignment + symbolization. Covered by `--selftest`
  (synthetic rings at the two bases align 3/3 after rebasing) and verified
  manually (QEMU `0xffc075d0` rebases to `0x500075d0` and symbolizes as `ftentox`).
- **EARLY-BOOT CAPTURE (`qemu-r24-plugin.c`).** Added `NS_R24_STOP_PC=0xADDR`
  (dump + stop when QEMU's r24 first reaches the target 68k PC, so the ring ends
  AT the early event) and `NS_R24_KEEP_FIRST=N` (segmented ring: frozen boot
  prefix + wrapping tail). The recommended recipe `NS_R24_STOP_PC=0xffc075d0`
  captures reset → first `ftentox`. **Validation:** the plugin rebuilds clean with
  the documented `cc -shared … -undefined dynamic_lookup` recipe; the early-capture
  logic (stop-PC compare on the recorded r24, idempotent `dump_ring`, segmented
  slot selection + chronological dump ordering) is verified by code review — a
  fresh live rig run to witness the stop at `0xffc075d0` was not performed here
  (the rig's ~2/3 OpenBIOS stall makes a live confirmation flaky; retry the rig to
  confirm on hardware-real timing).

## Capture completeness and scope

The text consumers `r24-runs.py`, `r24-pathdiff.py` and `ss-r4-forward-diff.py`
share `r24_capture.py`. They read the producer's actual format: Sheep bare-token
streams with `[R24STREAM-END] tokens=N`, or indexed QEMU streams with
`# stream-end distinct_records=N capped=D`. Sheep's graceful trailer legitimately
omits `capped`; it means zero. QEMU's optional A7 column follows its header.
Malformed rows, index gaps, inconsistent counts, empty captures, missing END and
capped streams yield nonzero `NON-MEASUREMENT` where closure is required. A clean
END establishes closure of this filtered capture, not completion of guest work.

`--prefix N` explicitly selects a stream prefix in the membership/path tools;
forward-diff already uses `--limit N` (default 2,000,000). Reaching that bound
reports `explicit-prefix; tail/end/cap-uninspected`. It does not pretend to have
read a trailer. A shorter file is refused by exact `--prefix N`; forward-diff's maximum `--limit`
accepts a shorter file only with a valid uncapped END. These options
can inspect the first N records of a longer capped capture, but cannot license
claims about its missing continuation.

Retained rings have a different contract. Sheep's `shown` counts records and
must equal the parsed record count. `total > shown` indicates omitted history;
it is not a parse shortfall. QEMU's current ring format has a fixed 2,097,152
record capacity and requires its explicit ring END. An unfamiliar producer
capacity is unsupported. `repeat_sum` is printed separately: last-four
suppression can merge nonconsecutive observations, so expansion does not restore
chronology. The repository-root `<repo-root>/tools/ring-walk.py` uses the same checked Sheep
ring parser. Interrupted/interleaved sections are refused before heuristic flow
output; its separate PPC trace-ring format is unchanged by this work.

Every parser verdict/refusal includes inspected lines, parsed records and
available producer counts. Raw membership, offset candidates, inferred ROM
rebasing and codex symbols do not establish current instruction execution or
cross-engine code identity. The older recipe interpretations above are historical;
use these narrower output contracts for new analysis. JSONL trace-DB store
databases are outside this text-stream parser scope ([#1257](https://github.com/khawkins98/NewSheep/issues/1257)).

Validation uses synthetic real-format files through the actual CLIs in
`test_r24_capture.py`; it does not re-adjudicate a historical guest run or require
a new boot.

`ss-r4-forward-diff.py --raw` and capture validation use only the Python standard
library. ROM leader disassembly requires Capstone (`python3 -m pip install
capstone`); a missing disassembler is a dependency error, not evidence that a
capture is malformed. CLI controls run with `python -S` so ambient site packages
cannot conceal this distinction.
