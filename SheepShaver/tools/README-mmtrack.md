# qemu-mmtrack-plugin — MixedMode-aware caller-chain tracker

Reconstructs the REAL caller chain into a target PC **across** the Mac's
68k<->PPC MixedMode switches, where naive LR/return back-chaining dies on the
synthetic `0xffXXXXXX` MixedMode/CFM return glue. It maintains a **forward
shadow call stack** (records the call SOURCE as calls execute) plus a fallback
transition ring, and dumps both when a configured target PC is reached.

This is the QEMU-oracle tool that replaces "we need DingusPPC" for MixedMode RE.

## Build

```bash
cc -O2 -fPIC -shared -Wl,-undefined,dynamic_lookup \
   -I/opt/homebrew/include $(pkg-config --cflags glib-2.0) \
   SheepShaver/tools/qemu_oracle/qemu-mmtrack-plugin.c $(pkg-config --libs glib-2.0) \
   -o /tmp/qemu-mmtrack-plugin.so
```

(macOS needs `-Wl,-undefined,dynamic_lookup`; on Linux it is the default.)

## Run (via the rig)

```bash
QEMU_EXTRA_ARGS="-plugin /tmp/qemu-mmtrack-plugin.so -d plugin" \
  MMTRACK_TARGET=0x500e2544 MMTRACK_OUT=/tmp/mmtrack.txt \
  MMTRACK_ARENA_LO=0x68000000 MMTRACK_ARENA_HI=0x68100000 MMTRACK_RING=4096 \
  SheepShaver/tools/qemu_oracle/qemu-rig.sh --timeout 30
# dump lands in /tmp/mmtrack.txt (and qemu.log via -d plugin)
```

The QEMU rig owns normal timeout cleanup. If it leaves an orphan, verify the exact PID in that
run's `qemu-rig-*/qemu.pid` before sending `SIGTERM`. `ss-reap.sh` concerns SheepShaver slot
leases only and is unnecessary for this QEMU-only recipe. Never kill by process name.

## Env knobs

| Env | Meaning |
|-----|---------|
| `MMTRACK_TARGET=0xADDR` | native PPC target; `< 0x80000000` is rebased SS->QEMU by +0xafc00000 (Rule 0), e.g. `0x500e2544` -> `0xffce2544` |
| `MMTRACK_TARGET_RAW=0xADDR` | exact QEMU-virt target (no rebase) |
| `MMTRACK_TARGET_WORDS=W,...` | exact PPC words at a translated block entry (up to 8); first match becomes the native target |
| `MMTRACK_TARGET_WORDS_FOLLOW=DELTA` | also trigger at signed byte `DELTA` from the relocated `TARGET_WORDS` match |
| `MMTRACK_TARGET_WORDS_FOLLOW_R4=VALUE` | require exact entry `r4` at the signature-relative target |
| `MMTRACK_TARGET_R24=0xADDR` | trigger when the interpreted 68k PC (r24) reaches this |
| `MMTRACK_AFTER_R24=N` | with `TARGET_R24`, retain N subsequent translated blocks before dumping (default 0) |
| `MMTRACK_ARENA_LO/HI=0xADDR` | 68k-emulator blob band (**default 0x68060000/0x68070000 is too NARROW — set 0x68000000/0x68100000**, see below) |
| `MMTRACK_OUT=/path` | also write the dump to a file |
| `MMTRACK_RING=N` | fallback ring depth (default 512, max 65536) |
| `MMTRACK_DEC_RING=N` | retain and dump the last N guest `mtspr DEC` writes as exact `{site,value,r24}` observations (default 0, max 65536) |
| `MMTRACK_PC_EVENTS=P[@W],...` | line-ordered sparse PPC event snapshots; SS-space PCs are Rule-0 rebased, and optional exact word `W` guards against virtual-address reuse |
| `MMTRACK_PC_EVENTS_RAW=P[@W],...` | same sparse event stream at exact QEMU guest PCs, without rebasing |
| `MMTRACK_PC_EVENTS_MAX=N` | cap live sparse event snapshots (default 256, max 65536) |
| `MMTRACK_PC_EVENTS_COUNT_ONLY=1` | record guarded-PC counts and host-monotonic timestamps without reading guest registers; use when frequency/timing is the observable or a QEMU build rejects callback-time register reads |
| `MMTRACK_MAXHITS=N` | dump on first N target hits then exit (default 1) |
| `MMTRACK_NOEXIT=1` | dump but keep running |

Each target-hit header includes `r1,r8,r11,r16,r17,r18,r22,r24,lr,ctr`. This is intentionally
read-only and supports exact native/vector contract comparisons without inferring register state from
the shadow call chain.

`MMTRACK_AFTER_R24` is the forward-boundary companion to the normal target
dump. The target callback only arms the delay, so `N` counts literal subsequent
translated blocks. This is useful when the exact 68k anchor is already known
and the question is which PPC path the ROM takes next.

`MMTRACK_TARGET_WORDS` is for a relocated PEF export whose runtime address is
unknown but whose extracted code is exact. It reports the matched native PC and
then uses the ordinary native-target dump path on first execution. Use enough
words to make the signature unique; a no-hit exit remains explicit.
Write instruction words with `0x` prefixes; malformed or overlong lists now
fail plug-in installation instead of silently accepting a partial word.

`MMTRACK_TARGET_WORDS_FOLLOW` is for a second routine in that same relocated
fragment. The plug-in derives its address only after the signature matches, so
the offset is stable PEF structure rather than a heap address from one boot.
Set `MMTRACK_MAXHITS=2` to retain the signature call and exit on the follower.
For a shared import stub, add `MMTRACK_TARGET_WORDS_FOLLOW_R4` to distinguish
the intended ABI operation from unrelated calls through the same stub. A value
of zero is valid and is distinguished from an absent guard.

No-hit summaries deliberately do not call the caller-chain dumper: QEMU has no
current vCPU in its atexit callback, so register reads there would abort the
oracle and destroy an otherwise valid negative result.

`MMTRACK_DEC_RING` is a read-only DEC-scheduling differential. The plug-in
decodes real PPC `mtspr DEC` instructions and reads their source GPRs at
execution time. At the chosen target it reports the total write count and the
retained values/sites, making it possible to compare QEMU with SheepShaver's
`[VCLK] dec writes` census at the same guest execution anchor. It does not
inject an exception, replace a deadline, or modify guest state.

`MMTRACK_PC_EVENTS[_RAW]` is the sequence tool for correlating sparse ROM/RAM
landmarks with QEMU `-trace` device events in one `qemu.log`. Prefer `P@W` over a
bare PC for ROM high-address events: OpenBIOS can execute unrelated mappings at the
same virtual address before the Mac ROM takes over. The exact instruction-word guard
is the positive control that prevents those false hits. The ATA interrupt oracle used
entry, PIC-base, dispatch, fallback-IACK, compare, and main-EOI landmarks to prove the
ordering `IDE edge -> fallback IACK -> queued/main re-entry -> unconditional EOI`.

For a pure frequency/timing census, add `MMTRACK_PC_EVENTS_COUNT_ONLY=1`.
Each retained line then has a host-monotonic timestamp and the atexit
`[MMTRACK-PC-SUM]` reports the exact total even if `MMTRACK_PC_EVENTS_MAX`
truncated the live lines. This deliberately does not call QEMU's register-read
API: a callback-time `current_cpu` assertion must not be misreported as a guest
MISS when the requested observable needs no registers.

## IMPORTANT — the arena band must span the whole emulator blob

"68k world" is detected by the executing PPC block PC (nip) being inside the
DR/Apple-68LC040 emulator blob. On QEMU mac99 (9.0.1 ROM) that blob spans
roughly **0x68000000–0x680fffff** (dispatcher ~0x6806xxxx, per-opcode semantic
routines ~0x6808xxxx–0x680exxxx). If you use only the 0x6806x dispatcher
subrange, every opcode's semantic routine reads as "native" and the plugin
emits a spurious MixedMode frame per 68k instruction (observed: depth ~7M, r24
marching as the raw instruction stream). Always set
`MMTRACK_ARENA_LO=0x68000000 MMTRACK_ARENA_HI=0x68100000`.

## Reading the dump

Frames are innermost-first. `PPC-call` = a native `bl/bcl/bctrl/bclrl` site.
`MM-68k-call(68k->native)` = the MixedMode boundary: `68k_caller_r24` is the 68k
PC that issued the outbound call into native (the synthetic return glue is
ignored). SS-virt = QEMU-virt − 0xafc00000.

### Verified result (ProcessMgrSupport connect, first hit ~9s)

`MMTRACK_TARGET=0x500e2544` (QEMU 0xffce2544, the CFM connect worker):

```
#00 PPC-call                 src=0xffcdcf60 -> target=0xffce2544 (r24=0xffffffff)
#01 PPC-call                 src=0xffcecabc -> ...
#02 PPC-call                 src=0x00f12cb8 -> 0x00f12ccc
#03 PPC-call                 src=0x00f12c24 -> 0x00f13e20   (r24=0x0006fee2)
#04 PPC-call                 src=0x00f143a4 -> 0x00f12cb0   (r24=0x0006fee2)
#05 MM-68k-call(68k->native) 68k_caller_r24=0x0006fee2 -> native=0x00000700
#06 PPC-call                 src=0x6806e19c -> 0x6806e8c4   (r24=0x0006fee2)
```

The chain crosses the MixedMode boundary at #05, up to the ROM CFM connect
worker at 0xffce2544 (SS 0x500e2544). Positive control: frame #00's statically
-decoded `bl` target (0xffce2544) matches the observed next-executed native
block.

> ⚠ **CORRECTED (S40 re-verify, ce6bc3934):** the raw frame src/target values
> `0x00f12xxx`/`0x00f13xxx`/`0x00f14xxx` in #02–#04 above are **NOT** "native CFM
> in System RAM" — that band is EMPTY/unmapped at connect time (a later,
> unrelated region). The connect machinery is **entirely ROM**: worker
> `0x500e2544` ← `0x500dcc5c` (connect-one-library) ← `0x500ecac0` (MixedMode RD
> dispatcher, ×2) ← `0x500dd184`. The 68k trigger back-chain above the switch is
> the ROM 68k CFM connect cluster (`0x5000f576` = the `'pwpc'` connect-by-name
> fix hook, `0x500112a0` = the `$AAFE` issuer). The `r24=0x0006fee2` shown in
> #03–#05 is a **data pointer**, not a code PC — see the caveat below.

### CAVEAT — r24 at blob-exit can be a DATA pointer, NOT a code PC

`0x0006fee2` was initially read as "the 68k enumerator PC". **That is wrong.**
Disassembling it yields garbage — `0x0006fee2` is a **data pointer into a
MixedMode RoutineDescriptor / parcel-table entry** in the parcel section
directory `0x0006fee0` (of the ncod "ProcessMgrSupport" parcel image
`0x0006e210`), not an instruction PC. When the emulator blob exits, r24 is
whatever the DR handler last loaded; on a data-fetch path that is a data/RD
address, not the interpreted 68k PC. **ALWAYS disasm-validate a reported "PC"
before trusting it** — the r24-at-blob-exit can be an RD/parcel-table pointer
(as here) or CallUniversalProc glue, not just a genuine 68k PC; if it does not
decode to plausible 68k, treat it as a data pointer and locate the real caller
another way (corrected S40 wallbreaker residual ce6bc3934).
```
