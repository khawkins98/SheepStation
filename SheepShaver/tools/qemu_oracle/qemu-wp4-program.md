# WP4 ordinary program-exception QEMU observer

This is an **offline-tested tool slice for [#3256](https://github.com/khawkins98/NewSheep/issues/3256)**, not a completed oracle run.
It accompanies the ordinary native APPL in
`tools/experimental/wp4-program-stimulus/`. The plugin reads guest state and
observes execution; it has no guest writes, exception injection, monitor commands,
launch command, or shutdown authority. The host checker consumes guest receipts
preserved separately by the experiment owner.

## Build and focused controls

Use the actual installed QEMU API-6 header. On the current macOS host:

```sh
cc -std=c11 -O2 -Wall -Wextra -Werror -fPIC -shared \
  -Wl,-undefined,dynamic_lookup -I/opt/homebrew/include \
  $(pkg-config --cflags glib-2.0) \
  SheepShaver/tools/qemu_oracle/qemu-wp4-program-plugin.c -o /your/artifacts/wp4-program.dylib
python3 -m unittest discover -s SheepShaver/tools -p test_qemu_wp4_program.py -v
```

The host C harness includes the **actual producer source and installed header**;
its replacement API functions supply explicitly synthetic states. It never runs
an emulator. The separate shared-library build checks the real API declarations.
On systems without the real header/compiler/glib, producer controls explicitly
skip as UNMEASURED; checker fixture/mutation controls still run. Checked-in
`test-data/wp4-program-oracle/synthetic-*.jsonl` files are synthetic controls, not
measurements of Mac OS. The default harness keeps branch-held architectural NIP
instead of assigning GDB PC at every instruction; an alternative precise-PC
synthetic model remains a control. The asset-free actual QEMU11 F-prefix receipt
and provenance in the same test-data directory replay only the producer's
source/read/metadata helper, preserving the observed raw NIP. Those F observations
have no fresh application nonce, PR=1, Mac OS, cause, or handler qualification.
Tests cover split and whole translation blocks, with no
normal instruction-exec callback for the cause word, stale translated words,
missing producers, identities, PR, SRR state, physical read shape/value type,
unknown handles, caps, and registration/guard mutants.

## Admission and deliberately bounded observation

Plugin arguments are exactly `nonce=<16 lowercase hex>`,
`mode=benign|illegal|privileged`, `run=<32 lowercase hex>`, once each. The experiment
owner supplies a fresh nonzero nonce and independent run token. Installation
requires system `ppc`, API >=6, one current and maximum vCPU, and a 64-bit host.
Use single-threaded TCG, explicitly pinned by the experiment owner; the plugin API
info does not independently authenticate the accelerator command line.

All 13 required 32-bit registers must be exposed by their exact names: `pc`,
`msr`, `r1`, `r3` through `r7`, `lr`, `srr0`, `srr1`, `sprg0`, `sprg3`. Missing
handles, failed reads and wrong byte widths refuse; unavailable registers are
never represented as zero. No aliases are guessed. Live QEMU exposure of the
required SPRs is **UNMEASURED**.

The admitted six-word application stub is:

| Offset | Word | Meaning |
| --- | --- | --- |
| +0 | `7c651b78` | Copy nonce high from r3 into r5 |
| +4 | `7c862378` | Copy nonce low from r4 into r6 |
| +8 | `38e06a17` | Load marker 0x6a17 into r7 |
| +12 | `60000000` / `00000000` / `7ce000a6` | Benign NOP / illegal / privileged mfmsr |
| +16 | `7ce33b78` | Copy response r7 into r3 |
| +20 | `4e800020` | Return through LR |

Translation selects this narrow prefix and retains candidates split across TBs.
Unconditional register callbacks apply only to candidate first words. Conditional
instruction callbacks and TB boundary callbacks read registers only during the
active stimulus window. The six actual source words are reread at admitted
application execution boundaries; translated lookahead is checked where present,
and a cause at a split TB boundary must match the configured cause word. Source
reads authenticate code identity; they do **not** supply the handler pointer.
An active prefix cannot detour to an unrelated TB and later reuse its latch.
The nonce copies must execute in order with incoming MSR[PR]=1.

Observation is limited to 4096 active TB boundaries and 128 records including the
final summary. No per-TB heap metadata accumulates in the plugin. The producer
refuses unexpected discontinuities during its active window, so an ordinary
interrupt can leave an otherwise legitimate guest response unmeasured. It does
not mask or modify interrupts. The window closes at caller continuation; it
makes no observation of later application or OS health.

## Event contract and evidence meaning

Every tagged JSON row has `schema=2`, contiguous `seq`, `run`, `nonce`, `mode`,
and `kind`. The checker refuses schema 1 and legacy ambiguous `pc` fields; old
sealed logs retain their original meaning and are never silently upgraded.

| Producer context | Authoritative site | Register-PC evidence |
| --- | --- | --- |
| `callback=instruction-exec-pre` | `callback_pc` bound from `qemu_plugin_insn_vaddr` at registration | Required available, unmodified `raw_nip` sample |
| `callback=tb-exec-pre` | `callback_pc` bound from the first instruction's translation metadata | Required available, unmodified `raw_nip` sample |
| `callback=memory-read` | `callback_pc` bound from the memory instruction's translation metadata | No register read or `raw_nip` field |
| `callback=discontinuity` | QEMU event's `from` and `to` | No register read or `raw_nip` field |

Callback metadata authenticates an execution **boundary**, not instruction or
whole-TB retirement. The GDB register named `pc` supplies `raw_nip`; it is not an
independent current-instruction or current-TB witness. PPC instruction-start
metadata does not synchronize NIP, and directly chained blocks can preserve a
previous architectural value even at TB entry. The plugin reads but never writes,
normalizes or substitutes that value. Missing/wrong-width reads still refuse.
All source-word, offset/order, nonce-copy, incoming PR/MSR, SRR cause, table,
actual memory-value, target, continuation, ownership and cap guards remain.

The asset-free QEMU11 nine-cell fixed-work fixture observed raw NIP differing
from metadata in7/8 D-TB samples,8/8 D-dirty samples and2/3 F-prefix samples.
F's first metadata sites `fff00180/fff00184/fff00188` all returned raw NIP
`fff00180`. These are API temporal-contract observations, not application or
exception delivery measurements; no overhead or startup cause follows.
The source explains the distinction: QEMU v11.0.2
[`qemu_plugin_read_register`](https://github.com/qemu/qemu/blob/v11.0.2/plugins/api.c#L463)
calls the GDB register reader; PPC
[`ppc_tr_insn_start`](https://github.com/qemu/qemu/blob/v11.0.2/target/ppc/translate.c#L6576)
records instruction metadata, while
[`gen_goto_tb`](https://github.com/qemu/qemu/blob/v11.0.2/target/ppc/translate.c#L3672)
updates NIP after the direct-chain jump on the fallback path.
Neither API source nor this fixture establishes all program-exception callback
ordering or register/source visibility in a live application.

Producers are separate, in this exact order:

1. `armed`: all required handles exist; **not** proof that subsequent reads work.
2. `stub-entry-pre`: pre-execution callback at the first nonce-copy instruction,
   source identity and actual incoming PR, stack and LR.
3. `nonce-high-copied`: pre-execution callback at +4 sees the result of +0.
4. `prefix-pre-marker`: pre-execution callback at +8 sees both nonce copies and
   unchanged incoming MSR. It does not claim the cause instruction retired.
5. Error modes only: `discontinuity` from the actual cause PC to physical 0x700,
   using QEMU's EXCEPTION event metadata. No architectural registers are read in
   this callback. Faulting instructions need not receive normal exec callbacks.
6. `physical-vector-pre`: the vector TB's pre-execution callback has metadata
   `callback_pc=0x700`,
   MSR EE/PR/IR/DR/LE clear, SRR0=cause PC and SRR1 equal to
   `(incoming_msr & 0x0200ffff) | cause` (illegal 0x80000, privileged 0x40000).
   IP is not independently checked by the MSR mask; the low vector PC and exception
   discontinuity are authenticated separately. Actual r5/r6/r7 bind nonce/marker. Aligned nonzero SPRG0 is admitted as KDP
   below 256 MiB; SPRG3 must equal KDP+0x360. This is the admitted active-table
   regime, not a general proof that every possible NanoKernel regime is covered.
7. `handler-pointer-load`: an actual READ memory callback from executing vector
   code at 0x700..0x7ff sees EA=PA=KDP+0x37c, non-MMIO, width=4, a U32 value.
   `qemu_plugin_mem_get_value` supplies the loaded handler in host byte order;
   a debug reread of physical memory is never substituted. Duplicate slot reads
   refuse. The resolved target must be aligned in 0x00f10000..0x00f2ffff.
8. `handler-entry-pre`: the next TB outside the vector must enter that actual
   loaded target, still in physical supervisor mode. This is **pre-execution**,
   not instruction retirement. Active callbacks cover all TBs, rather than a
   guessed fixed handler PC; the admitted NK address band is deliberately narrow.
9. `handler-continued-tb`: a later **distinct TB boundary with no intervening
   discontinuity**. This proves execution continued beyond the entry boundary;
   it does not count retired handler instructions, assert completion of the
   previous whole TB, or certify handler completion. The name deliberately says
   continued boundary, never handler-retired.
10. `stub-resumed`: actual application +16 boundary, observed response r7/stack/MSR.
    Mac OS may emulate mfmsr; error modes impose no predetermined r7 result.
11. `stub-result-pre-blr`: +20 sees the actual r3 response and original LR.
12. `stub-return`: original caller TB sees original stack and actual response.

Benign mode replaces steps 5..10 with `post-nop-boundary` at +16, positively
seeing the marker survive the NOP. Any program exception in that window refuses.
It then requires the same result and caller continuation producers.

`summary` is mandatory and reports complete/overflow state, record count, active
TB count, read failures and source rejections. `observed` means this bounded stub
return sequence was observed. A handler-only sequence remains `unmeasured` with
its last authenticated boundary preserved. Missing final summary, gaps, bad
identities, malformed JSON, refusals or inconsistent summary cannot become an
observed sequence. `guest_error=external-unmeasured` is explicit: this producer
has no DSErrCode, dialog, UI, or lifecycle witness.

## Host checker

The experiment owner freezes identities and independently preserves BEFORE and,
if produced, AFTER from the ordinary APPL. The checker demands the exact receipt
CR grammar, build token, actual descriptor/code entry/cause PC, nonce halves and
all six words. A BEFORE file alone does not prove its own close/FlushVol or any
instruction execution. The build token identifies the app recipe; complete fork
hashes and signed-off media custody remain external to this event schema.

```sh
python3 SheepShaver/tools/qemu_oracle/qemu-wp4-program.py \
  --log /your/artifacts/qemu.log --before /your/artifacts/BEFORE \
  --nonce "$WP4_NONCE" --mode illegal --run "$WP4_RUN_TOKEN" \
  --build "$WP4_APP_BUILD_TOKEN"
```

Optional `--after` must bind the same identities and actual caller response.
Without AFTER the checker can report observed instruction boundaries, but never
claims a guest filesystem receipt exists. Exit 0 means bounded stub return
observed; 1 means incomplete observation; 2 means refused input/evidence.
`handler_continued` and `stub_returned` remain separate fields. Guest health and
cross-emulator equivalence always remain UNMEASURED.

## Work still required before a live claim

The parent checker has no qualified live program-exception result. The experiment owner
must freeze the candidate, fresh nonce/run identities, app fork hashes, medium,
private writable clone, TCG/smp1 command, receipt retrieval and bounded run/cleanup
protocol. Actual program-context register availability, QEMU application/exception callback
ordering and discontinuity semantics, source-read visibility, vector table regime/handler address, APPL
relocation, and real Mac OS responses are UNMEASURED. No observer state may be
filled in from guessed guest memory or fabricated metadata if QEMU refuses them.

The SheepShaver side still needs its own post-commit route and handler witnesses;
its existing DELIVER log precedes architectural commit and its opt-in route goes
directly to the resolved KDP target. This QEMU observer does not establish that
SheepShaver executed physical 0x700 or that the two emulators agree. Subsequent
handler/response, guest error, UI and lifecycle comparisons require independent
live evidence and their own bounded claims.


## Rejected vector diagnostic

A `vector-table-regime` refusal still leaves the parent observer **REFUSED**.
The System-table admission guard, handler band, parent records/counters and
checker remain unchanged. The pinned v02.28 template uses `mfspr r1,SPRG3`
then `lwz r1,0x1c(r1)`; its current serving table need not equal KDP+0x360.
The diagnostic captures missing facts before any future expansion of that lane.
It does not accept another table, infer a handler or repair an old result.

A separate `[WP4-PROGRAM-VECTOR-DIAG]` prefix (schema 1) reports the refused
vector's metadata PC/word, unmodified raw NIP, KDP/SPRG3/MSR/SRR values and each
original guard predicate. Its qualified register snapshot binds unique exact
`(name,feature)` descriptors: integer/PC/MSR/LR use
`org.gnu.gdb.power.core`; SRR/SPRG use `org.qemu.power.spr`. Separate match counts
permit a valid zero r0 handle. Missing/ambiguous providers or false/non-four-byte
reads remain explicit null fields and close only the diagnostic.

An independent scoreboard enables at most 32 actual instruction-pre boundaries
inside 0x700..0x7ff and 64 actual memory callbacks. Metadata/opcode/ordinal joins
retain the pre-latched r1/SPRG3/LR/MSR; memory callbacks never read registers or
reread guest memory to manufacture a value. They copy actual EA/PA/hardware/IO,
width/direction/endian/type/value data while the hardware handle is valid.
Unavailable non-U32 values stay null. The first outside TB boundary is captured
and stops the side window immediately, with status `incomplete` and qualification
`none`; it is not an authenticated handler. Competing discontinuity/extra vCPU,
missing pre-token, missing state, memory-shape failure, caps or process end close
the window with an explicit reason. No subsequent event can reopen it.

Limits are 256 diagnostic rows and 128 KiB, with a footer reserved before writing.
All diagnostic rows retain run/nonce/cause identity, parent_status=refused and
qualification=none. `qemu_plugin_outs` has no acknowledgement: complete retained
output and run custody must still be authenticated externally. Closed execution
callbacks use the independent cold scoreboard; QEMU's memory API has no
conditional callback, so its inactive memory callback retains a cheap return.
Observer overhead and general live temporal behavior are unqualified.

The existing checker ignores this separate prefix and continues to refuse the
parent transcript. Registered offline producer controls cover the real callback
implementation, NULL handles, provider ambiguity/shadow aliases, ordering,
first-outside closure, caps, missing state and loaded-value versus pre-base
separation. Actual forbidden-API mutants exercise failed memory-callback register
reads and debug-read substitution. These controls are synthetic host executions,
not QEMU/Mac OS observations. A fresh source/packet review and explicit release
are required before any guest capture; old refused packets remain immutable.

### One live rejected-vector observation

A reviewed QEMU successor on installed universal Mac OS 9.2.2/v02.28 and a private derived
disk recorded one illegal-case lookup; guest VM policy was unknown. The parent checker remained
**REFUSED: vector-table-regime**. The separate diagnostic observed current SPRG3
`0x0fbfe420` (KDP+`0x420`) at the vector; the instruction at `0x718` read four bytes
from `0x0fbfe43c` and reported `0x00f14700`, followed by a first outside TB at that address.
Independent custody and structural replay are recorded in [#3256](https://github.com/khawkins98/NewSheep/issues/3256#issuecomment-7115651232).
This is one lookup observation, not a validated handler, return, general table rule or
cross-emulator comparison. The earlier refused run is not promoted.
