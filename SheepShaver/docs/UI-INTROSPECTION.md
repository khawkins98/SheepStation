# Guest UI Introspection — Canonical Reference

> **Status:** Plan 1 + 2a (dialog items) + 2b (control state) + 2c (menu bar, depth, desktop role) + control-list items for non-dialog windows shipped (2026-06-06) + 2e (live item state, [#1046](https://github.com/khawkins98/NewSheep/issues/1046)) shipped · **Track:** A5 (E2E harness) / Track C (SheepStation)
> **Canonical reference for the shipped feature.** Design history and the full aspirational schema
> live in `docs/archive/2026-06/superpowers/specs/2026-06-06-guest-ui-introspection-design.md`.

---

## 1. What & why

Guest UI introspection is a **host-side, read-only** dump of the running classic Mac OS guest's
on-screen window list, emitted as a nonce-stamped JSON file. It is completely **env-gated** —
zero cost unless `NS_UI_DUMP_DIR` is set.

An additional, separately requested [Process Manager census](#process-manager-census)
executes guest query traps. Ordinary Backend A snapshots and plain/nonce-only
`RPC_METHOD_UI_SNAPSHOT` calls do not execute these queries; optioned
`"ownership":"foreground-v1"` and `"processes":"census-v1"` requests over either
`NS_UI_DUMP_DIR` or `RPC_METHOD_UI_SNAPSHOT` execute on the `OP_IDLE_TIME` EMUL_OP
seam after `[READY]` when explicitly env-armed.

The key property: classic Mac global screen coordinates map 1:1 to the guest display
framebuffer (and shared-memory `CONSOLE_FRAME` captures). Every rect this tool emits is directly
clickable through the native console (`RpcConsole`), `UiDriver`, or SheepStation MCP tools without
coordinate translation, screenshots, or OCR.

**Three consumers (current + future):**
1. **E2E test harness** — click an element by name; assert which dialog is showing; check
   z-order clickability. Used by `run_finder_open_smoke.py` and `sse2e/uidump.py`.
2. **Ad-hoc human debugging** — "dump what's on screen" while diagnosing a live boot.
3. **SheepStation** (future, Track C) — host-side knowledge of guest windows for
   coherence-lite: guest WindowList polling at 0x9D6 is already proven in the E2E code.

The trigger is a **signal-free file poll** serviced at the guest idle hook — not a Unix signal.
(SIGUSR2 is the nanokernel's interrupt and must not be used for this purpose.)

---

## Process Manager census

**Default-off diagnostic; W29 qualified one full guest-owned census.** This supplies process identities
for a future application-lifetime checker. A Finder window or APP transition can occur while
Photoshop remains a background process, so neither establishes that the application exited.
The census is not a Quit command and this change does not alter any lifecycle runner's verdict.

W20-W25's opt-in first query did not return on ROM 9.0.1/NK v02.27 x VM on x
private Photoshop 9.2.2 clone. W25's qualified native error frame implicates the
host-only SheepVar output buffer; exact first-store attribution remains SUSPECTED.
The separate default-off **`NS_UI_PROCESS_CENSUS_GUEST_PSN=1`** trial allocates a
24-byte guest-owned current-process buffer and refuses front/next/info. It always
returns partial coverage, even when the current PSN is valid. Allocation/query/
disposal receipts, ABI and pre-run interpretation limits are in
[W26](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/sheepshaver-docs/PROCESS-CENSUS-W26.md). **VERIFIED once:** W26 returned a canonical PSN,
intact guards and MemErr=0 disposal with a nonce-matched partial reply on that
arm ([sealed result](https://github.com/khawkins98/NewSheep/issues/2043#issuecomment-5924180661)).
It is not a complete census or exit witness.

The separate exact **`NS_UI_PROCESS_CENSUS_GUEST_FULL=1`** mode uses one 240-byte
guest allocation for current/front/next/info. Fixed guest code initializes the
record and nested name/FSSpec storage; ten 24-byte register exports per call
avoid host dereferences of guest VM pointers. Guards, metadata, terminal
-600/nil, controls, disposal and clear pre/post AF0 are required for COMPLETE.
Its JSON adds a `guestBuffer` ownership/export/error receipt. It refuses if the
current-only flag is also selected. **VERIFIED once:** W29 returned nine distinct
PSNs with authenticated current/front Finder, -600/nil termination, guards and
disposal on ROM 9.0.1/NK v02.27 x guest-authored VM on x a fresh private canonical
Photoshop 9.2.2 clone. It is functional/load-recorded/timing-unqualified and does
not establish stable Finder UI, process exit, shutdown or the original crash's
cause. [Exact W29 identity, receipts and bounds](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/sheepshaver-docs/PROCESS-CENSUS-GUEST-FULL.md)
own that limited result. Its requested narrow DR1 opt-in was inert in the frozen
source; [route activation is unproven](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/sheepshaver-docs/PROCESS-CENSUS-W27.md#arm-label-correction-2026-10-01).
The unsafe legacy SheepMem full route is refused.

The host must explicitly enable **`NS_UI_PROCESS_CENSUS=1`** and exactly one
guest-owned mode above, and submit either an `NS_UI_DUMP_DIR` UIDUMP request or an
`RPC_METHOD_UI_SNAPSHOT` (`id=17`) JSON request with the string field **`"processes":"census-v1"`**.
For `NS_UI_DUMP_DIR`, the nonce must be 1-64 ASCII letters, digits, underscores or hyphens
(never truncated for a census). For `RPC_METHOD_UI_SNAPSHOT`, `"nonce"` is optional and
auto-generates `"rpc-<seq>"` if omitted (or validates 1-64 `[A-Za-z0-9_-]` if supplied).
This request shape has offline transport coverage and was used by W26, W29, and the
9.2.2 `v02.28` RPC qualification:

```json
{"nonce":"unique-run-request-token","backends":["A"],"processes":"census-v1"}
```

Only the `OP_IDLE_TIME` (`ns_idle_time_service`) EMUL_OP seam after the existing Finder
`[READY]` latch supplies the guest-query callback for both `NS_UI_DUMP_DIR` and
`RPC_METHOD_UI_SNAPSHOT`. Ordinary file requests and plain/0-arg or plain-nonce RPC calls
retain Backend A's memory-walking behavior (`1000 ms` RPC mailbox default timeout, serviced at
`check_spcflags` with zero guest traps). Optioned RPC requests (`"processes":"census-v1"` or
`"ownership":"foreground-v1"`, `requires_idle() == true`) skip `check_spcflags`, wait for
`OP_IDLE_TIME` post-`[READY]`, and default to a **`3500 ms`** mailbox timeout.
A request without the environment/provider returns `processCensus.status="UNAVAILABLE"`,
`complete=false`, with `disabled` or `no-idle-provider` (never calling guest traps or
allocating guest memory). A bare base gate returns `UNAVAILABLE` with `guest-mode-required`;
both exact guest modes return `conflicting-guest-modes`, before any adapter allocation or
nested guest call. A missing/invalid census nonce on `NS_UI_DUMP_DIR` consumes the request
without executing queries or publishing a sentinel; over RPC, malformed JSON or invalid options
return `snapshotStatus:"UNAVAILABLE"`, `snapshotReason:"invalid-request"`. Census v1 accepts
only the flat fields shown here (`backends:["A"]` and a boolean `screenshot` are optional;
`processes` cannot be combined with `ownership`, `dialogText`, or `contractPhase`). Duplicate
keys, escaped strings, nested/unknown fields, trailing data and requests above 1024 bytes
are refused. On `NS_UI_DUMP_DIR`, use one pending request at a time and verify **all three
nonces** (`ns_ui.done`, top-level `ns_ui.A.json`, and `processCensus`), binding the dump
directory to the exact live slot lease. Over RPC, bind the socket to the exact slot lease
(`exact_lease_identity()` + `peer_pid()`) and verify both top-level `nonce` and
`processCensus.nonce`. See [Live 9.2.2 x v02.28 Qualification & Armed Release Policy](#live-922-x-v0228-qualification--armed-release-policy)
and [RPC Guest-State Read API Reference](#rpc-guest-state-read-api-reference).

### Source and ABI

`src/process_census_guest.h` invokes guest `GetCurrentProcess`, `GetFrontProcess`,
`GetNextProcess` and `GetProcessInformation` using `Execute68k` from that EMUL_OP seam. It writes
only its own selected buffer/code storage and legitimate call arguments/result slots.
The guest-owned modes use immutable SheepProc code and Memory Manager allocations;
the legacy temporary SheepMem output route is not admitted. It does
not patch process lists, switch the foreground application, send Quit, or synthesize entries.
Nested service is guarded before invoking the callback.

The Classic Pascal ABI is sourced from Apple's
[Processes.h, QuickTime 6.0.2 mirror](https://www.cs.vu.nl/~eliens/research/media/lib-of-vs-libs-QTDevWin-CIncludes-Processes.h.html):
`$A88F`, stack selectors `$0037/$0039/$0038/$003A`, a two-byte OSErr result, and declaration-order
pointer arguments. `GetFrontProcess` additionally pushes a `-1` long. The result slot starts at
an explicit unattempted value so an unwritten result cannot become success. The adapter encodes
the Classic 60-byte `ProcessInfoRec` and 70-byte `FSSpec` in big-endian scratch; it never overlays
host pointer-sized structs. The remaining output scratch is poisoned and an end guard is checked.
Apple prohibits calling `GetProcessInformation` at interrupt time; see
[Inside Macintosh](https://dev.os9.ca/techpubs/mac/Processes/Processes-42.html).

### Bounded reentry diagnostic

Add exact **`NS_UI_PROCESS_CENSUS_ENTRY_DIAG=1`** to an owned census request to run
one plain RTS control before the selected query mode. The RTS and each Process Manager
query must return through the host's `$284c/$fe41` sentinel at their own nesting depth.
Legacy and W26 modes remain current-only and `PARTIAL`. With the separate full flag,
all four selectors are observed and the provider can publish `COMPLETE` only after its
existing controls, guards, disposal and error checks also pass. This is sequential
coverage, not application-exit acceptance. Full live safety remains **UNRUN**.

`[PROCESS-CENSUS-ENTRY]` records code and scratch addresses, register state, bounded
stack bytes before and after host preparation, the pushed return slot, and the return
opcode. On macOS, bounded `mach_vm_read_overwrite` reads compare NATMEM and NATMEM_EMU;
an unreadable alias is `UNMEASURED`, never equality. An unconfirmed code alias refuses
the call. These host alias reads do not establish architectural guest translations.
Other platforms refuse the experiment if safe host reads are unavailable.

The RTS control has a separate permanent code address. The provider's immutable full
query thunks are 38/44/42/76 bytes for selectors `$0037/$0038/$0039/$003A`; the descriptor
must match the selector, code length and 240-byte allocation span before any read. Code
receipts use at most three checked pieces of at most 32 bytes each. W26's 48-byte/24-byte
descriptor remains distinct. The observer's output is bounded to one RTS plus at most
131 query windows per full request; allocation, exports and disposal do not open query
windows. A hung Execute68k still needs the owning runner's external deadline.
`entered=1 sentinel=1 returned=1 authenticated=1` authenticates only that call's return;
an inner nested call's identical sentinel cannot authenticate the outer call.

This is an observation instrument, not a fix for the failed W20 query on ROM 9.0.1
v02.27 x guest VM on x the private Photoshop 9.2.2 clone ([#2043](https://github.com/khawkins98/NewSheep/issues/2043)). That run's first
selector `$0037` was followed by a fetch from `$7fffdead`, AF0 `$0002`, and no RETURN.
The producer of the bad target remains SUSPECTED. The instrument neither restores
vector state nor repairs guest stacks, process lists, completion flags, or modes.

For the next bounded producer measurement, add exact
`NS_UI_PROCESS_CENSUS_FAULT_DIAG=1`. It observes actual nested interpreter
instructions, requires the RTS load/successor control before the API, and pairs
scalar stores overlapping AF0. The query's existing result-sentinel push is its
in-window store control. Its address is prepared SP-2 for the legacy thunk and SP-6
for guest-buffer thunks, which first save A2. W26's former SP-2-only control did not fire;
the corrected control's live coverage is still **UNRUN**. A bounded live AAFE descriptor snapshot supplies only a
native-entry candidate; a matching actual instruction-entry event is separate.
Route escape and exhausted bounds leave coverage UNMEASURED. See the
[W24 preregistration](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/sheepshaver-docs/PROCESS-CENSUS-W24.md) for exact positive controls, safe-read
bounds, retained W23 identity, required gates and the 360-second total boot cap.
W24's pre-registration is historical; its measured limits and W26's current-only result
are retained in [#2043](https://github.com/khawkins98/NewSheep/issues/2043). [W27](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/sheepshaver-docs/PROCESS-CENSUS-W27.md) owns the prospective full-selector
observer contract. No semantic repair is proposed.

### Coverage and identity

The optional `processCensus` object has `schemaVersion:1`, `source:"ProcessManager"`, `nonce`,
monotonic host-service `sequence`, `ticksBegin`, `ticksEnd`, `status`, `complete`, `reason`, and
`limit:64`. `current` and `front` each contain `err` and a canonical `[high,low]` PSN.
`enumeration` retains `nextCalls`, `infoCalls`, `lastInfoErr`, `terminalErr` and `terminalPSN`.
An unattempted/error-output sentinel is JSON `null`, not `noErr`.

Each `processes` entry contains guest-returned `psn`, MacRoman-decoded `name` plus original
`nameHex`, `typeHex`, `signatureHex`, `launchDate`, and `appSpec` with signed `vRefNum`, `parID`,
decoded `name` and original `nameHex`. Keep PSN, launch date and file identity together; a
replacement process with the same display name is a different lifetime.

`COMPLETE` requires a walk from `{0,kNoProcess}` ending with **`procNotFound=-600` and
`{0,kNoProcess}`**, successful information for every returned PSN, no duplicate/reserved PSNs,
valid output bounds/identity, and both successfully queried current/front PSNs in the inventory.
The [documented terminator](https://dev.os9.ca/techpubs/mac/Processes/Processes-41.html) is required;
an arbitrary error does not mean end of list. The maximum is 64 information calls, 65 next calls
and 2 positive-control queries (131 guest calls). Exceeding the entry limit, corruption, a query
error or a missing control returns `PARTIAL`, `complete=false`, retaining the entries already read.
There is no fallback to APP or an empty successful inventory.

These are sequential guest queries, not an atomic snapshot. UI fields are read before the census;
their top-level `ticks` may precede `ticksBegin`. Guest ticks need not advance inside a fast census.
An exit during the walk can cause a partial result. A future Quit checker should first bind a
complete Photoshop instance and require it to be the front process, then require two independent
complete post-action censuses with advancing ticks, the same surviving Finder identity, and no
target or replacement instance, alongside fresh UI/error evidence. This instrument implements
the census only; it cannot distinguish normal Quit from an application crash.

### Bounds and validation

The observer runs on the CPU thread's idle EMUL_OP path, independently of JIT/interpreter dispatch
lane. It is blind when that path is not serviced. It may page or perturb scheduling. A finite
call count cannot interrupt a nested trap that fails to return: retain the runner's outer timeout,
periodic passive console frame captures and a terminal frame. `[PROCESS-CENSUS] BEGIN/END` bind nonce and
sequence; `CALL/RETURN` identify a pending selector. Missing END/reply means **UNMEASURED**, not
process absence. No guest-state mutation is used to make a call return.

`python3 -m unittest -v tools.test_process_census` from `SheepShaver/` compiles and runs the real
walk and guest adapter against an independent miniature 68k instruction executor with fake
Process Manager traps. It checks actual thunk encodings, Pascal stack balance, record decoding,
normal termination, truncation, duplicate IDs, failed/unwritten calls, corrupt records and guards.
It also runs the real UIDUMP file and RPC mailbox serializer/transport fixture, including
nonce binding, explicit opt-in, plain/0-arg RPC query-free isolation, `3500 ms` optioned
RPC idle-seam routing, and nested service refusal. It is registered in `test-tools-ci`.
While offline tests do not prove guest traps return on every arm, live 9.2.2 x `v02.28`
qualification is recorded in [Live 9.2.2 x v02.28 Qualification & Armed Release Policy](#live-922-x-v0228-qualification--armed-release-policy).

## 2. Name map

| Name | Layer | Role |
|------|-------|------|
| `NS_UI_DUMP_DIR` | env var | Feature gate + dump directory; dormant when unset |
| `SheepShaver/src/ui_introspect.h` | C++ | Public API (`guest_ptr_ok`, `ui_introspect_service`, `ns_ui_snapshot_rpc`) |
| `SheepShaver/src/ui_introspect.cpp` | C++ | Backend A: WindowList/MenuList walk + JSON + file/mailbox transport |
| `SheepShaver/src/ui_introspect_text.h` | C++ | MacRoman→UTF-8 + JSON-escape (header-only) |
| `SheepShaver/src/include/ns_ui_snapshot_mailbox.h` | C++ | Lock-free CPU-thread atomic mailbox for `RPC_METHOD_UI_SNAPSHOT` |
| `SheepShaver/src/Unix/rpc_unix.cpp`, `SheepShaver/src/Unix/rpc_server.cpp` | C++ | C2.0 `RPC_METHOD_UI_SNAPSHOT` (`id=17`) server handler and read RPCs |
| `SheepShaver/src/ui_introspect_test.cpp` | C++ | Standalone unit test for the text transforms |
| `SheepShaver/src/ui_introspect_serialize_test.cpp` | C++ | Mock-RAM serializer, `MenuList`, and RPC mailbox unit tests |
| `make -C SheepShaver ui-introspect-test`, `make -C SheepShaver ui-introspect-serialize-test` | build | Build + run the C++ unit tests |
| `SheepShaver/e2e/sse2e/uidump.py` | Python | `snapshot()` handshake + `Snapshot`/`Window`/`MenuBar`/`Rect` |
| `SheepShaver/e2e/sse2e/driver.py` | Python | `UiDriver` facade over `NS_UI_DUMP_DIR` and `RPC_METHOD_UI_SNAPSHOT` |
| `SheepShaver/e2e/inspect_ui.py`, `SheepShaver/e2e/sse2e/inspect_ui.py` | Python | Read-only live UI dump + annotated PNG overlay CLI |
| `SheepShaver/e2e/run_finder_open_smoke.py` | Python | End-to-end gate: boots 8.6 (OldWorld), opens a volume by name and reads the resulting window |
| `ns_ui.req` | artifact | Request file written by the Python consumer |
| `ns_ui.A.json` | artifact | Backend-A window-list snapshot |
| `ns_ui.done` | artifact | Nonce-stamped sentinel (written last) |
| `.ns_ui.req.consumed` | artifact | Consumed request (rename-on-read prevents double-service) |

---

## 3. Enable + quick start

**Enable:** set `NS_UI_DUMP_DIR` to any writable directory before launching the emulator (or in
the child env). When enabled, the emulator checks `$NS_UI_DUMP_DIR/ns_ui.req` on every
`OP_IDLE_TIME`; leaving the variable unset is the zero-cost path.

**Important:** do not create the request file until **after** `[READY]`. The service may be enabled
in the child environment from launch, as the e2e runners do; the boot-time hazard is polling an
already-present request at the wrong guest phase. See §8 for details.

```bash
# Launch an isolated, profile-backed emulator with introspection enabled.
# Supported 9.2.2 arm: --profile newworld-native-product-v0228 --optical <iso-922 path>
# (heavy-finder is the advanced 9.2.1/v02.27 diagnostic rig).
ns_ui_dir="$(mktemp -d "${TMPDIR:-/tmp}/newsheep-ui.XXXXXX")"
echo "UI dump dir: $ns_ui_dir"
SheepShaver/tools/sheep boot --profile newworld-native-product-v0228 --optical /path/to/macos-922-uni.iso --timeout 0 \
  --env "NS_UI_DUMP_DIR=$ns_ui_dir"

# Request a snapshot manually (from another terminal):
# Use the unique directory printed by the launch terminal:
ns_ui_dir=/path/printed/above
echo '{"nonce":"abc1","backends":["A"],"screenshot":false}' > "$ns_ui_dir/ns_ui.req"
# Wait for ns_ui.done (nonce="abc1"), then read:
cat "$ns_ui_dir/ns_ui.A.json"

# Inspect a live slot via C2.0 RPC (RPC_METHOD_UI_SNAPSHOT, id=17).
cd SheepShaver/e2e && .venv/bin/python inspect_ui.py --slot /tmp/ss-slots/slot0 --json
```

See the [inspection API](../e2e/AGENT-API.md#inspect-a-live-or-recorded-session)
for native frame overlays from the console owner, optional foreground and
Finder diagnostics, and offline use. A separate CLI process can read a plain
snapshot where authorized but cannot inherit the launching process's control.

**Python quick start:** with a guest already running and its desktop settled, read its
windows with `inspect_ui.py --slot`, as above. To start a private 9.2.2 guest and work it by
name, use `SheepStation/tools/mcp_guest.py`
([how](../../docs/dev/AGENT-CONTEXT.md#trying-things-in-a-live-guest)). In a test, use
`sse2e.driver.UiDriver`. A returned snapshot alone does not prove a settled Finder: require
`[READY]` before the first request. In summary (not literal tool output), a clean
9.2.2 desktop holds:

```
snapshot: backend=A schema=1 sysVersion=9.2.2 screen={'width': 800, 'height': 600, 'depth': 32} windows=2 modal=False frontWindowIsDialogRecord=False front=0
  [0] 'Desktop' role=desktop class=document active=True vis=True bounds=(0,20,800,600) clickable=True
  [1] '' class=document active=False vis=False bounds=(0,0,0,0) clickable=False
  menuBar: height=20 lastRight=252 menus=[Apple, File, Edit, View, Special, Help] submenus=[]
```

(Exact window list depends on boot media and guest state. A clean Mac OS 9.2.2 `v02.28` boot
typically shows the desktop window at `(0,20,800,600)` as the front document window.)

---

## 4. JSON schema — Plan 1 emitted subset

Only fields **actually emitted** by the shipped `ui_introspect.cpp` are documented here.
`schemaVersion` stays `1` across plans — additions are backward-compatible. Feature-detect new
fields rather than asserting their absence:

```python
if "menuBar" in snap.raw:   # Plan 2+
    ...
```

### Top-level object

| Field | Type | Notes |
|-------|------|-------|
| `schemaVersion` | integer | Always `1` in Plan 1 |
| `backend` | string | Always `"A"` in Plan 1 |
| `nonce` | string | Echoed from the request; truncated to 64 chars |
| `ticks` | integer | `LMGetTicks()` at snapshot time (guest low-mem `0x016A`) |
| `sysVersion` | string | e.g. `"8.6.0"` — decoded from `SysVersion` at `0x015A` |
| `coords` | string | Always `"global"`: rects are screen-global / console framebuffer pixels |
| `text` | string | Always `"utf-8"` — titles are MacRoman-decoded to UTF-8 |
| `dserrCode` | object | On the same UI snapshot request, samples the two bytes at guest low-memory `$AF0` through a copied typed READ2 (`source:typed guest READ2`; older receipts name `ReadMacInt16`). `address`, `source`, and `view` identify the read; `status` is `readable` with a four-digit `valueHex`, or `unavailable` with `valueHex:null` if the declared RAM view does not cover both bytes. `0000` and `ffff` can be initialization/clear values, not system errors. This is one sample, not a write trace or proof of an alert's cause; feature-detect the field on older snapshots. |
| `hiliteRGB` | object | Same shape as `dserrCode`, for the six bytes of the low-memory highlight colour `HiliteRGB` at `$0DA0` (`source:copied guest READ6`). `valueHex` is 12 lowercase hex digits, R,G,B as big-endian 16-bit components; QEMU mac99 reads `ccccccccffff` (factory lavender, [#2681](https://github.com/khawkins98/NewSheep/issues/2681)). `unavailable` with `valueHex:null` means the RAM view did not cover the bytes, not black. A read-only sample: it never writes the cell and does not say who wrote the value. `Snapshot.hilite_rgb` returns `(r, g, b)` or `None`. |
| `screen` | object | `{"width": N, "height": N, "depth": 0}` — from `CrsrPin` at `0x0834` |
| `screen.depth` | integer | Always `0` in Plan 1; GDevice depth deferred to Plan 2 |
| `modalActive` | boolean | True if the front **visible** window has `modality:"modal"`. **A WDEF-variant INFERENCE, not a measurement — see the modality-semantics note in §4a below before treating this as authoritative runtime modality.** |
| `frontWindowIsDialogRecord` | boolean \| null | **([#1045](https://github.com/khawkins98/NewSheep/issues/1045))** The mechanical fact: is the **raw `WindowList` head**'s `windowKind == 2`? Computed identically to the guest's own `[APP]` log line's `modal=` field (`emul_op.cpp`) — unconditional, with **no visibility filter** — so the two are always directly comparable, including the case where the head window is hidden-but-linked. This is deliberately *not* filtered to the first visible window like `modalActive`/`frontWindowIndex` are; that filter is exactly what would reintroduce the two-signals-disagree confusion this field exists to eliminate. `null` only when the raw head itself can't be measured (no head, or it's unmapped). |
| `frontWindowIndex` | integer | Index of the first **visible** window in `windows[]`; `-1` if all hidden |
| `windows` | array | Front-to-back z-order; may be empty (valid, not an error) |

### Per-window object (`windows[]`)

| Field | Type | Notes |
|-------|------|-------|
| `index` | integer | 0 = frontmost; z-order position in `windows[]` |
| `ptr` | string | e.g. `"0x00abe340"` — `WindowRecord` guest address; NOT a stable identity across snapshots |
| `title` | string | MacRoman→UTF-8; empty string for untitled windows (valid) |
| `windowClass` | string | `"dialog"` (`windowKind==2`) or `"document"` (all others) |
| `modality` | string | For dialogs: `"modal"`, `"movableModal"`, or `"modeless"` (variant-derived — see §4a). For non-dialogs: always `"none"`. |
| `wdefVariant` | integer | **([#1045](https://github.com/khawkins98/NewSheep/issues/1045))** The raw high byte of `windowDefProc` (`GetWVariant` code) `modality` was inferred from. `-1` for non-dialog windows (not applicable). |
| `modalitySource` | string | **([#1045](https://github.com/khawkins98/NewSheep/issues/1045))** Present only on dialog windows; always `"wdefVariant"` today — names the inference method, same convention as `rectSource`/`textSource` (§7a). |
| `isDialog` | boolean | True if `windowKind == 2` — the mechanical DialogRecord fact. This is the ONLY field `[APP]`'s `modal=` log line reports; it does not itself assert runtime modality (see §4a). |
| `active` | boolean | True if the `hilited` byte (`+0x6F`) is set |
| `visible` | boolean | True if the `visible` byte (`+0x6E`) is non-zero |
| `collapsed` | boolean | Always `false` in Plan 1 (window-shade state deferred to Plan 2) |
| `contentBounds` | object | `{"left":N,"top":N,"right":N,"bottom":N}` — `contRgn` bounding box, global |
| `structBounds` | object | `{"left":N,"top":N,"right":N,"bottom":N}` — `strucRgn` bounding box, global |
| `suspect` | boolean | Optional — present and `true` when any field read was wild (bad `strucRgn`/`contRgn` handle, or title had an invalid pointer or control bytes). Treat such windows as best-effort. |

**`modality` detail:** the variant is the high byte of `windowDefProc` at `+0x7E`
(`GetWVariant` semantics): variant 1 or 3 → `"modal"`; variant 5 → `"movableModal"`; any
other variant → `"modeless"`. This is **only applied to dialog windows** (`isDialog:true`).
Non-dialogs are always `"none"`. Note: `movableModal` dialogs do **not** set `modalActive` —
only `"modal"` modality triggers it.

### 4a. Modality semantics: three distinct signals, never one boolean ([#1045](https://github.com/khawkins98/NewSheep/issues/1045))

There are exactly three things a consumer might mean by "is this modal?", and this tool
distinguishes them instead of collapsing them into one field:

1. **Front-window-is-DialogRecord** — `frontWindowIsDialogRecord` (top-level) / `isDialog`
   (per-window). A **mechanical fact**: `windowKind == 2`, nothing else. This is the *only*
   thing the guest's own `[APP]` log line's `modal=` field means (`emul_op.cpp`,
   `e2e_emit_idle_signals`) — it is not itself an assertion that anything is blocking input. A
   plain, non-modal Standard File dialog is still a `DialogRecord`.
2. **WDEF variant** — `wdefVariant` (raw byte) and `modality` (the label derived from it: `"modal"`
   / `"movableModal"` / `"modeless"` / `"none"`), tagged with `modalitySource:"wdefVariant"`. An
   **inference**, not a measurement: non-standard WDEFs and third-party DAs can carry a variant
   this 1/3/5 mapping gets wrong (§8.2). `modalActive` (top-level) is built from this inference
   (`modality == "modal"` on the front visible window) and is kept for compatibility, but it is
   **not** authoritative runtime modality — treat it exactly as approximate as `modality` itself.
3. **A genuinely calibrated runtime-modal signal** (e.g. a `ModalDialog`/`GetNextEvent` loop
   oracle) — **does not exist yet**. Backend B (Plan 3, the `Execute68kTrap` Toolbox oracle,
   §8.4/§9) is the intended calibration path; until it ships, no field in this schema measures
   "the guest is actually blocked in a modal event loop." `sse2e/modal_alert.py`'s structural
   detector (frontmost visible non-suspect dialog with an enabled, non-hidden button) is the
   closest calibration-free proxy the harness has, and it deliberately does not key on
   `modality`/`modalActive` for that reason.

**Why the captured Setup Assistant quit alert (`uidump-assistant-quit-alert.json`, [#1028](https://github.com/khawkins98/NewSheep/issues/1028)) shows
`modalActive:false` while the guest's `[APP]` log line reported `modal=1` for the identical
window, at the identical moment:** both signals agree on fact 1 — the front window IS a
`DialogRecord` (`isDialog:true`, and `[APP]`'s `modal=1` is exactly that same `windowKind==2`
check). They disagree on fact 2 because `modalActive` additionally requires the WDEF-variant
inference to land on `"modal"` (variant 1 or 3), and this alert's window carries a variant that
decodes to `"modeless"` instead. A bare `DialogRecord` was never a claim about the variant, and the
variant inference was never a claim about whether input is actually blocked — the two log lines
were reporting *different things about the same window*, not disagreeing about one fact. With
`wdefVariant`/`modalitySource` now in the schema, a consumer can see this directly instead of
inferring it from a fixture and this paragraph.

**Positive controls:** `tests/test_modal_alert.py::test_dbox_proc_alert_dialog_record_and_variant_inference_agree`
(a dBoxProc-variant-1 alert, where `frontWindowIsDialogRecord`/`modality`/`modalActive` all agree)
and `::test_vm_not_enough_alert_awaits_input_and_surfaces_text` (a known modeless StopAlert that
still gets classified as awaiting input via the structural signal). **Negative control:**
`::test_modeless_dialog_dialog_record_alone_does_not_assert_modal` — `frontWindowIsDialogRecord`
is `true` while `modalActive` stays `false` for the SAME window, proving a bare DialogRecord fact
never by itself asserts runtime modality. C++ serializer coverage:
`ui_introspect_serialize_test.cpp`'s `modalityA`/`modalityC` scenarios (`make -C SheepShaver
ui-introspect-serialize-test`).

**Compatibility:** `frontWindowIsDialogRecord`, `wdefVariant`, and `modalitySource` are additive
fields — `schemaVersion` stays `1` (see §9's stated policy) and `modalActive`/`modality` keep
their exact prior computation and JSON position. A pre-[#1045](https://github.com/khawkins98/NewSheep/issues/1045) consumer that ignores unknown keys
is unaffected; `frontWindowIsDialogRecord`/`wdefVariant`/`modalitySource` are simply absent
(`None` in Python) on a pre-[#1045](https://github.com/khawkins98/NewSheep/issues/1045) snapshot — absence means *unmeasured*, not `false`/`-1`, the
same convention Plan 2e established for `liveState`.

**Dialog items (Plan 2a, shipped 2026-06-06):** dialog windows (`isDialog:true`) additionally emit
`refCon` (int32), `defaultItem` (int16, the `aDefItem` number), and an `items` array — one entry per
DITL item with `index` (1-based), `type` (`button`/`checkbox`/`radio`/`control`/`staticText`/
`editText`/`popupMenu`/`icon`/`picture`/`userItem`), `rect` (**globalized**, console-clickable), `enabled` (false when
the DITL `itemDisable` bit is set), `text` (for button/checkbox/radio/static/edit types), and
`default:true` on the default item. Live-verified against the Speedometer choose-disk dialog (8 items,
`OK`/`Cancel` titles, `refCon='sped'`). Consume via `Window.items` / `find_item` / `click_item`.

**Control state (Plan 2b, shipped 2026-06-06):** control-type items (button/checkbox/radio/control)
additionally emit `value` (checkbox/radio 0/1; popup current), `hilite` (0 = active, **255 = dimmed/
disabled**), and `crect` (the `ControlRecord` rect, globalized — a self-check that equals `rect`).
When a DITL control has a valid live `ControlHandle`, its bounded `ControlRecord.contrlTitle` is
preferred over inline DITL text. This is essential for type-7 resource controls: their inline bytes
are a resource ID, so only a valid live title is emitted and their type remains the conservative
`"control"`. Invalid handles/titles fall back to inline text only for button/checkbox/radio items.
The sole bounded `contrlData` read is the standard Classic popup format described below; the reader
does not chase resources or traps to guess a missing title or role.
Text items containing `^0`–`^3` get `hasParams:true`. Consume via `Item.value`/`.hilite`/`.checked`
(checkbox/radio on) / `.dimmed` (hilite==255) / `.has_params`. Live-verified (`crect_ok=True`, dimmed
buttons reported `hil=255`).

**Menu bar (Plan 2c + `#3549`):** a top-level `menuBar` object: `{height, lastRight, menus:[{id,
menuLeft, menuWidth, menuHeight, menuTitleRight, enabled, role?, title, items:[{index, text,
enabled, cmdKey?, submenu?, iconOrScript?, markChar?, style?}]}], submenus:[{id, menuWidth,
menuHeight, enabled, role?, title, items:[...]}]}`.
Each bar menu carries signed `id`, visible-bar `menuLeft`, `menuTitleRight` (from the next entry's
`menuLeft`, or `MenuBarHeader.lastRight` for the rightmost menu), `MenuInfo` `menuWidth`/`menuHeight`
(`-1` means not yet calculated), `title`, `enabled` (`enableFlags` bit 0), and `role:"apple"`.
Hierarchical menus inserted via `InsertMenu(m, -1)` past `lastMenu` are emitted separately in
`submenus[]`. Each item decodes its 4-byte item trailer (`iconOrScript`, `cmdChar` -> `cmdKey` when
`cmdChar > 0x20`, non-submenu `markChar`, `style`), `enabled` (`enableFlags` bit k), and `submenu`
(id, when the item opens a hierarchical menu). `screen.depth` reads the main GDevice depth; the
Finder desktop window carries `role:"desktop"`. Consume via `Snapshot.menu_bar`, `MenuBar.submenus`,
`MenuBar.title_bounds_for(menu)`, or `sse2e.menus.select_menu` / `select_submenu`.

**Window control-list items (shipped 2026-06-06):** *non-dialog* windows (document, movable-modal —
`isDialog:false`) now also emit an `items` array, built by walking `WindowRecord.controlList` (+0x8C) →
the `ControlRecord` chain (`nextControl`/`contrlRect`/`contrlHilite`/`contrlValue`/`contrlTitle`, the
same `ControlRecord` layout Plan 2b uses for dialog control state). Each control becomes an item with
the **same schema** as dialog items — `type` (`button` when the control has a title, else `control`),
`rect` (globalized, console-clickable), `enabled` (`hilite != 255`), `value`, `hilite`, and `text`, so
`find_item`/`click_item`/`assert_window` work on any window, not just dialogs. (Dialog windows stay on
the richer DITL path; this is the `else` branch.) This closes the gap that blind-Return papered over
when driving the Apple Installer: its **"Continue"/"Install" buttons** are document-window controls,
now surfaced as `items`. Verified by re-running the CarbonLib installer on the new build — its Continue
is now clicked **by name** via introspection (`click 'Continue'`), where pre-feature a non-dialog
window carried no items and the driver fell back to blind Return. Also **offline-unit-tested**:
`ui_introspect_serialize_test.cpp` builds a non-dialog window with a `controlList` in a mock RAM and
asserts the controls emit as globalized `items` (`make ui-introspect-serialize-test`). Guarded reads
(`guest_ptr_ok` on each handle/record, `guest_range_ok` on the title extent, degenerate-rect skip,
64-control cap). See `ui_introspect.cpp` `serialize_window_controls`.

**Classic popup inventory ([#1151](https://github.com/khawkins98/NewSheep/issues/1151)):** when a live control has non-nil `contrlData`, Backend A attempts
the standard Classic `PopupPrivateData` handle (`{MenuHandle mHandle; SInt16 mID}`). It emits a
top-level `popup` object on that item. `state:"available"` is emitted only after private `mID` equals
`MenuInfo.menuID`, `ControlRecord.contrlValue` is a 1-based in-range item index, and either that
item's decoded label exactly equals the live `contrlTitle` or the control's range is exactly
1 to the number of menu items (at least two). Mac OS 9.2.2 needs the second: Finder's Get Info
pop-ups have no title, and others carry a caption
([#343](https://github.com/khawkins98/NewSheep/issues/343)). Only then does the item become
`type:"popupMenu"`; `popup` contains `menuID`, `selectedIndex`, `selectedLabel`, MenuInfo
`menuWidth`/`menuHeight`, and ordered `{index,label,enabled}` rows. Pointer, extent, ID, selection,
or title failures expose `state:"unavailable"` plus a bounded `reason` and no partial rows. This is
read-only semantic inventory; it deliberately does **not** derive item-row geometry.
The mock-RAM serializer (`ui_introspect_serialize_test.cpp`) verifies every pointer layer, extent,
and semantic mismatch, and `#3572` tightened `read_popup_live` bounds containment for unmapped
CDEF `contrlData`. Before the range rule, live Mac OS 9.2.2 (`v02.28`) pop-ups such as Appearance's
Highlight Color returned `state:"unavailable"` (`selected-title-mismatch`). Pop-ups exposing
`state:"available"` are driven closed-loop by `sse2e.menus.select_popup`.

**Not yet emitted (Plan 3 / later):** window `parts` (close/zoom/grow rects), `dialogId` (numeric
resource id — not reliably stored in a live `DialogRecord`; use the item set + `refCon` for identity),
list-box rows, and popup item-row geometry. (Hierarchical `InsertMenu(m, -1)` submenus are emitted
in `menuBar.submenus` since `#3549`.)

### Live item state (Plan 2e, [#1046](https://github.com/khawkins98/NewSheep/issues/1046))

Before this plan, `rect`/`text` on a dialog item were **always the authored DITL template** —
the coordinates a resource editor last saved, not necessarily where the item is drawn or whether
it can currently be clicked. `HideDialogItem` shifts a hidden item's rect (both the DITL item
record *and* its live `ControlRecord`) by **+16384** on `left`/`right`; a template rect can also be
stale after `SetDialogItemText`/`ParamText` substitution or `MoveControl`. [#1027](https://github.com/khawkins98/NewSheep/issues/1027) hit this directly:
a reported default-button rect sat 196 log frames without dismissing the guest's real alert.

**The fix: `rect`/`text` are now "best available live value, else the authored template" — and
every item now says which one it used and why.**

| Field | Type | Notes |
|-------|------|-------|
| `authored` | object | **Always present.** `{"rect", "enabled"[, "text"]}` — the raw DITL template values, unconditionally (never overwritten). `text` is omitted for non-text item types (icon/picture/userItem/`control`). |
| `rectSource` | string | `"ControlRecord"` (top-level `rect` is the live control rect) or `"DITL"` (fell back to `authored.rect`). Only control-type items (button/checkbox/radio/`control`) can ever be `"ControlRecord"`. |
| `textSource` | string | `"ControlRecord"` \| `"ParamText"` \| `"TERecord"` \| `"DITL"`. Omitted for item types with no text concept (icon/picture/userItem/`control`). |
| `liveState` | string | `"live"` (a live source was read and trusted), `"unavailable"` (no live source applies, or a nil/absent handle — see `liveReason`), or `"suspect"` (a non-nil live source looked like corruption — wild pointer or an owner that doesn't match this dialog). |
| `liveReason` | string | Present iff `liveState != "live"`. One of `nil-handle`, `wild-handle`, `owner-mismatch`, `no-length-source`, `paramtext-unreadable`, `not-focused`, `type-has-no-live-source`. |
| `live` | object | Present iff `liveState == "live"`. Shape depends on `live.source`: <br>• **ControlRecord**: `rect`, `visible` (`contrlVis`), `hilite`, `value`, `min`, `max`, `title`.<br>• **ParamText**: `text` (post-substitution), `params` (which of `^0`–`^3` were actually resolved — a nil `DAStrings` slot is not itself a failure), `complete` (false if any placeholder stayed a literal `^N`, or the result was truncated at 1024 chars).<br>• **TERecord**: `text`, `focused` (always `true` when present), `length`. |
| `hidden` | boolean | `true` iff the authored **or** live local (pre-globalizing) `left` is `>= 16384` (the `HideDialogItem` convention — see `backend_a_bogus_button_rects` in project memory), or a valid `live.visible` is `false`. |
| `onScreen` | boolean | `true` iff the final (best-available) `rect` is non-degenerate and overlaps the screen (`CrsrPin`). |
| `actionable` | boolean | `true` only for a control-type item where `liveState=="live"`, `!hidden`, `onScreen`, `live.hilite != 255`, the authored `enabled` bit is set, **and** the item's window is `visible`. **Always `false` for non-control types** (staticText/editText/icon/picture/userItem never have click semantics). |

`value`/`hilite`/`crect` are kept, unchanged in shape, for existing consumers; `crect` is a
**deprecated alias of `live.rect`** (present under the same condition: a live ControlRecord).

**A schema-v1 snapshot from before this plan (or the committed
`uidump-assistant-quit-alert.json` research fixture) has NONE of these keys.** Their absence means
*unmeasured* — nothing tried to read the guest's live state and failed — not `liveState:
"unavailable"`, which means a live read WAS attempted and had no source. Consumers must not
promote that absence to "actionable": `Item.actionable`/`.hidden`/`.live_state` in `uidump.py` are
`None` on such data, `default_button()` returns `None`, and `click_item()` applies none of the new
refusals (only the pre-existing `enabled`/`clickable` checks) — see `tests/test_uidump.py::
test_legacy_item_has_unknown_not_actionable_live_state`.

**Guarding a live read that "should" work.** Every live source is guarded end-to-end
(`guest_ptr_ok`/`guest_range_ok`, plus an owner check comparing the ControlRecord's `contrlOwner`
to the dialog window itself) and fails **closed** to `authored`/`unavailable`/`suspect` rather than
guessing — a wild or corrupt read must never look like a successful one. `ParamText` resolution
(`DAStrings` at low-mem `$0AA0`, four StringHandles for `^0`–`^3`) and the focused-edit path
(`DialogRecord.textH`/`.editField` at `+0xA0`/`+0xA4`, `TERecord.teLength`/`.hText` at
`+0x3c`/`+0x3e`) are **offset hypotheses from Inside Macintosh**, verified against the offline
mock-RAM test (`ui_introspect_serialize_test.cpp`) but not yet against a live guest at the time
these offsets were written; see §7a and the live-fixture provenance note below for the measured
correction, if any. `ControlRecord` offsets `contrlOwner`/`contrlVis`/`contrlMin`/`contrlMax`/
`contrlTitle` (`+0x04`/`+0x10`/`+0x14`/`+0x16`/`+0x28`) reuse the same struct Plan 2b already
live-verified for `contrlRect`/`contrlHilite`/`contrlValue`.

**Two committed fixtures: one pre-[#1046](https://github.com/khawkins98/NewSheep/issues/1046) (unmeasured), one measured-live.** `tests/fixtures/uidump-assistant-quit-alert.json`
is **byte-identical** historical evidence of the pre-[#1046](https://github.com/khawkins98/NewSheep/issues/1046) bug (unexpanded `^0`/`^1`, off-screen-looking
button rects) — it is schema-v1 and every item on it is `liveState: None` (unmeasured) under the new API,
by design. `tests/fixtures/uidump-live-choose-disk-dialog.json` is the **measured live oracle**: captured
from a real booted guest (Mac OS 9 on ROM 1.1) via `run_uidump_live_speedometer.py` — Speedometer's
"choose a disk" modal, whose default button reads `liveState:"live"`/`actionable:true` from the live
ControlRecord (and whose edit field reads live from the `TERecord`), clicked and dismissed by the
live-aware `click_item` path. `make e2e-uidump-live` reproduces it into the run's work directory, and
`E2E_UIDUMP_LIVE_ARGS=--update-fixture` replaces the committed copy ([#2309](https://github.com/khawkins98/NewSheep/issues/2309)); `test_measured_live_shutdown_fixture_is_actionable`
guards it offline. The offset hypotheses above are additionally validated by `ui-introspect-serialize-test`
(hand-built ControlRecord/TERecord/DAStrings fixtures). *(A richer live carrier — the 9.2.2 Setup Assistant
quit alert, which also exercises ParamText + a `+16384` hidden button — is blocked at the installed-target
HFS+ boot and tracked in **[#1156](https://github.com/khawkins98/NewSheep/issues/1156)**.)*

---

## 5. The file handshake

The transport is a simple, race-free, signal-free file poll:

```
Consumer (Python)                        Emulator (idle hook)
─────────────────                        ────────────────────
1. Delete stale ns_ui.done (if any)
2. Write .ns_ui.req.tmp (atomic)
3. rename → ns_ui.req                ─► 4. access(ns_ui.req) → present
                                         5. rename → .ns_ui.req.consumed
                                         6. Read nonce from consumed file
                                         7. write_atomic(ns_ui.A.json, data)
                                         8. write_atomic(ns_ui.done, {nonce})
9. Poll ns_ui.done; match nonce ◄────────
10. Read ns_ui.A.json → Snapshot
```

Key properties:
- **Exactly-once service:** the idle hook renames `ns_ui.req` → `.ns_ui.req.consumed` before
  reading it. A second idle trip sees no `ns_ui.req` and is a no-op.
- **Atomic writes:** both artifacts use `write(tmp) + rename(tmp, dst)`. The consumer only
  reads `ns_ui.A.json` after seeing `ns_ui.done` with the matching nonce.
- **windows:[] is valid-empty**, not an error — the guest may legitimately have no windows
  during early boot or after all windows are closed.
- **If the A.json write fails**, no `ns_ui.done` is written and the consumer's `snapshot()`
  call raises `TimeoutError` after the configured timeout.
- **Latency:** approximately one idle round-trip (~16 ms at the 60 Hz VBL cadence; a few
  hundred ms in a loaded system or during boot).

---

## 6. Python API

Module: `sse2e.uidump` (in `SheepShaver/e2e/sse2e/uidump.py`)

### `snapshot(dump_dir, *, timeout=5.0, poll=0.05) -> Snapshot`

Request a fresh snapshot. Writes the request file and polls for `ns_ui.done` with the matching
nonce. Raises `TimeoutError` on timeout.

```python
from sse2e import uidump

snap = uidump.snapshot("/path/to/this-runs-unique-ui-dump", timeout=10.0)
```

### `Snapshot`

| Attribute | Type | Notes |
|-----------|------|-------|
| `raw` | dict | The full parsed JSON — use for feature-detection (`"menuBar" in snap.raw`) |
| `backend` | str | `"A"` in Plan 1 |
| `nonce` | str | Echo of the request nonce |
| `modal_active` | bool | `modalActive` from JSON — a WDEF-variant inference, not a measurement; see §4a |
| `front_window_is_dialog_record` | bool \| None | **([#1045](https://github.com/khawkins98/NewSheep/issues/1045))** `frontWindowIsDialogRecord` from JSON — the mechanical DialogRecord fact; `None` on a pre-[#1045](https://github.com/khawkins98/NewSheep/issues/1045) snapshot (unmeasured, not `False`) |
| `front_index` | int | `frontWindowIndex` from JSON |
| `windows` | list[Window] | All windows, front-to-back |

| Method | Returns | Notes |
|--------|---------|-------|
| `front_window()` | `Window \| None` | Window at `front_index`; None if list is empty |
| `front_dialog()` | `Window \| None` | Front window only if `is_dialog`; else None |
| `find(*, title=None, window_class=None, visible=None)` | `list[Window]` | Exact-match filter on any combination of keyword args |
| `clickable(win: Window)` | bool | True if visible, not collapsed, and not behind a modal |

### `Window`

Attributes: `index`, `title`, `window_class`, `is_dialog`, `active`, `visible`, `collapsed`,
`content_bounds` (`Rect`), `struct_bounds` (`Rect`), `suspect`. **([#1045](https://github.com/khawkins98/NewSheep/issues/1045))** `wdef_variant`
(int | None, raw byte, `-1` for non-dialogs) and `modality_source` (str | None, always
`"wdefVariant"` on a dialog window) — see §4a.

### `Rect`

Attributes: `left`, `top`, `right`, `bottom`.
Properties: `center` → `(x, y)` tuple.
Method: `intersects(other: Rect) -> bool`.

### Module-level helpers — the element-driven API

These are what harness code should reach for. Driving by element beats blind keystrokes and
coordinates: it fails with a message naming what IS on screen, and it survives layout changes.

| Function | Returns / raises | Use for |
|----------|------------------|---------|
| `wait_for_window(dump_dir, *, title=…, title_contains=…, window_class=…, timeout=30.0)` | `Snapshot`; `TimeoutError` | Block until a window exists. The convergence primitive — prefer over `time.sleep()`. |
| `assert_window(snap, *, title=…, title_contains=…, window_class=…)` | `Window`; `AssertionError` listing what is on screen | Gate a step on the right window actually being up. |
| `find_item(win, *, text=…, text_contains=…, type=…, default=…, actionable=…)` | `Item`; `AssertionError` listing the items present | Locate a button/checkbox/field in a window or dialog. `actionable=True` filters to [#1046](https://github.com/khawkins98/NewSheep/issues/1046)-proven-safe items. |
| `default_button(win)` | `Item \| None` | **[#1046](https://github.com/khawkins98/NewSheep/issues/1046).** The dialog's default button, but only if it is actually `actionable` right now — `None` for a hidden/dimmed/unavailable default (never blind-Return one). |
| `click_item(console, snap, win, *, settle=0.2, **criteria)` | clicked `(x, y)` | **Click a control by name.** Refuses if the window is occluded/behind a modal, the item is disabled, **hidden** (`+16384`), or `actionable is False`, naming the reason. |
| `click_window(console, snap, win)` | clicked `(x, y)` | Click a window itself (focus/raise), refusing if not clickable. |
| `find_menu_item(snap, text, *, menu=…)` | `MenuItem`; `AssertionError` | Locate a menu command; use `.cmd_key` to fire it as a ⌘-combo. |

```python
snap = uidump.wait_for_window(dump_dir, title_contains="Installer", timeout=60.0)
win  = uidump.assert_window(snap, title_contains="Installer")
uidump.click_item(console, snap, win, text="Continue")       # by NAME, not coordinates
```

### Finder navigation

Finder icons are not introspectable (§8.1), so opening a disk, folder, or application means
type-to-select + ⌘O. Use these rather than open-coding it: the exchange is lossy and must
converge, not sleep.

| Function | Notes |
|----------|-------|
| `finder_open(console, name, *, select_settle=2.0)` | Fire-and-forget: types `name`, then ⌘O. Confirms nothing. Only correct when no window titled `name` will appear (e.g. launching an **application**, where the caller converges on the front-app event instead). |
| `finder_open_and_wait(console, dump_dir, name, *, window_title=None, title_contains=None, attempts=3, timeout=15.0, close_stale_front=False, parent_title=None, alive=None)` | **The one to use.** Opens, then polls for the resulting window; returns the `Snapshot` containing it. Retries a dropped type-to-select (Escape between attempts). Raises `TimeoutError` naming what IS on screen. |

Match the resulting window with either `window_title` (exact, defaults to `name`) or
`title_contains` (substring): the latter for a document that opens in an application whose
window title decorates the filename. `alive=lambda: proc.poll() is None` fails fast on a dead
emulator and reports it as an **exit** rather than as a Finder failure.

**`close_stale_front` needs `parent_title` whenever you open an item inside a folder.** The
recovery closes (⌘W) a front window that is neither the target nor `parent_title`, because
type-to-select addresses the *front* window's contents. Without `parent_title` the recovery
closes the very folder you are typing into, and every later attempt then types at whatever was
behind it, turning one transient miss into a guaranteed failure. Leave the flag off entirely
when opening from the desktop; closing a window unasked is destructive.

```python
# Open a volume, then a folder INSIDE it. The volume is legitimately front, so it must be
# named as the parent -- otherwise a single miss closes it and no retry can recover.
uidump.finder_open_and_wait(console, dump_dir, "Mac OS 9.2.2", alive=lambda: proc.poll() is None)
uidump.finder_open_and_wait(console, dump_dir, "Applications",
                            close_stale_front=True, parent_title="Mac OS 9.2.2")
```

> **Caveat — this converges on the window EXISTING, not on it being new or frontmost.**
> `wait_for_window` matches anywhere in the z-order, so if a window with that title is already
> open from an earlier step the first poll succeeds even though ⌘O was dropped, and the next step
> types into whatever is actually front. Close or disambiguate beforehand when that distinction
> matters.

### Modal-alert detector — "parked on an alert" vs a real stall

`sse2e/modal_alert.py` is a host-side classifier over the Backend-A snapshot that answers one
question a **log-only** boot heuristic gets wrong: a headless boot that reaches Finder and then
throws a StopAlert (e.g. the VM-off *"There is not enough Virtual Memory to continue booting with
extensions enabled …"* box) never emits `[READY]` — settled requires `!modal` — so a
`[SYSV]`-present / `[READY]`-absent / PROGRESS-plateau heuristic scores an **alive, input-blocked**
guest identically to a hang. The detector reports `MODAL-AWAITING-INPUT` (with the alert text)
instead.

**It deliberately does NOT key on `modalActive`/`modality`.** Those are variant-derived and
uncalibrated (§4a/§8.2): a real blocking StopAlert commonly reports `modality:"modeless"` /
`modalActive:false` while `frontWindowIsDialogRecord` (or, pre-[#1045](https://github.com/khawkins98/NewSheep/issues/1045), `isDialog`) is `true` for
the same window (see `tests/fixtures/uidump-vm-not-enough-alert.json` and the pre-[#1046](https://github.com/khawkins98/NewSheep/issues/1046)
`uidump-assistant-quit-alert.json`). The structural signal is calibration-free: *the frontmost
visible, non-suspect window is a dialog carrying at least one enabled, non-hidden button.* Alert
text is the joined `staticText`/`editText` (ParamText-expanded on a [#1046](https://github.com/khawkins98/NewSheep/issues/1046) live snapshot).
`ModalVerdict.front_window_is_dialog_record` carries the same-moment mechanical fact alongside the
inference fields, for context — it is reported, never keyed on.

```bash
# Live boot (issues a fresh snapshot request against its NS_UI_DUMP_DIR):
python -m sse2e.modal_alert --dump-dir "$NS_UI_DUMP_DIR"
# After the fact, over a captured snapshot in the RUNDIR:
python -m sse2e.modal_alert --snapshot path/to/ns_ui.A.json --json
# -> '[MODAL] awaiting input: "There is not enough Virtual Memory ..." buttons=OK'
#    exit code 10 == awaiting input, 0 == not a modal.
```

Python: `modal_alert.classify(snap)` / `.detect_live(dump_dir)` / `.from_file(path)` →
`ModalVerdict(awaiting_input, reason, title, text, buttons, default_button, …)`. Wired into
`run_newworld_virtual_memory.py`'s `[READY]`-timeout branch so it emits the `[MODAL]` line and an
`evidence["bootOutcome"]={"state":"modal-awaiting-input", …}` receipt in place of a bare
"did not authenticate READY". Offline-tested in `tests/test_modal_alert.py` (true-positive alerts +
true-negative idle-Finder/early-boot). Caveat: it detects the dialog and reads its text; it does not
click it (dismissal stays with the `click_item`/`default_button` path).

### Copy-paste example

```python
from sse2e import uidump

snap = uidump.snapshot("/path/to/this-runs-unique-ui-dump", timeout=15.0)

# Is a modal dialog up right now?
if snap.modal_active:
    dlg = snap.front_dialog()
    print(f"Modal dialog: title={dlg.title!r} bounds={dlg.content_bounds}")

# Find the Finder desktop window
desktop_wins = snap.find(window_class="document", visible=True)
for w in desktop_wins:
    cx, cy = w.content_bounds.center
    print(f"  window {w.index!r}: center=({cx},{cy}) clickable={snap.clickable(w)}")

# Feature-detect Plan-2 fields
if "menuBar" in snap.raw:
    print("Plan 2+ snapshot: menu bar available")
```

---

## 7. WindowRecord offset table

These are the offsets read by Backend A from each `WindowRecord` in the z-ordered
`WindowList` chain. The `WindowList` global is at low-mem address `0x09D6`. All reads
are big-endian (PPC Mac OS convention).

This table assumes an initialized WindowManager chain in Backend A's read domain.
An empty or invalid `0x09D6` value does not exclude a pre-System ROM alert or a
visible error surface. The [current #1419 observation](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I1419-WINDOW-AUTH.md)
reads `ffffffff` through the live DR view while the blank foreground is visible;
its title path is unavailable, not an empty title or proof of no alert. Historical
pre-System alert evidence establishes this limitation, not the identity of the
current surface.

| Field | Offset | Type | Notes |
|-------|--------|------|-------|
| `windowKind` | +0x6C | int16 | 2 = `dialogKind`; determines `isDialog`/`windowClass` |
| `visible` | +0x6E | byte | 0/1 |
| `hilited` | +0x6F | byte | 0/1 — the real "active" bit |
| `strucRgn` | +0x72 | RgnHandle | Structure region handle; bounding box = `structBounds` |
| `contRgn` | +0x76 | RgnHandle | Content region handle; bounding box = `contentBounds` |
| `windowDefProc` | +0x7E | Handle (high byte) | High byte = `GetWVariant` code; used for `modality` on dialog windows |
| `titleHandle` | +0x86 | StringHandle | Pascal string (Str255); decoded MacRoman→UTF-8 |
| `nextWindow` | +0x90 | WindowPeek | Next window in z-order chain (front→back) |
| `refCon` | +0x98 | int32 | Window refCon — emitted for dialog windows (Plan 2a); part of dialog identity |

**Region bounding-box read pattern:**
A `Region` (pointed to by an `RgnHandle`) is `{int16 rgnSize; Rect rgnBBox; …}`. The
bounding box lives at `masterPtr + 2`:

```
masterPtr+2  = top    (int16, big-endian)
masterPtr+4  = left
masterPtr+6  = bottom
masterPtr+8  = right
```

`guest_ptr_ok()` (defined in `ui_introspect.h`) validates each dereference before reading:
a handle or master pointer outside Mac RAM or with an odd address sets `suspect:true`.

**Low-mem globals used:**

| Symbol | Address | Type | Notes |
|--------|---------|------|-------|
| `WindowList` | `0x09D6` | WindowPeek | Front window (start of z-order chain) |
| `CrsrPin` | `0x0834` | Rect | Screen bounds (`top/left/bottom/right`) — used for `screen.width`/`height` |
| `Ticks` | `0x016A` | uint32 | Tick count at snapshot time |
| `SysVersion` | `0x015A` | uint16 | BCD `$0860` = 8.6.0 |

### 7a. Live item state offsets ([#1046](https://github.com/khawkins98/NewSheep/issues/1046))

Read by `read_control_live()`/`resolve_paramtext()` in `ui_introspect.cpp`, shared by the dialog
control-state path and the non-dialog control-list walk.

**`ControlRecord`** (reached via the item's leading `ControlHandle`, or a `controlList` node):

| Field | Offset | Type | Notes |
|-------|--------|------|-------|
| `contrlOwner` | +0x04 | WindowPtr | Must equal the dialog/window being walked, or the read is `owner-mismatch` |
| `contrlRect` | +0x08 | Rect | `top/left/bottom/right` (int16 each) — Plan 2b, live-verified |
| `contrlVis` | +0x10 | byte | 0 = `HideControl`'d (feeds `live.visible`/`hidden`) |
| `contrlHilite` | +0x11 | byte | 255 = dimmed — Plan 2b, live-verified |
| `contrlValue` | +0x12 | int16 | Plan 2b, live-verified |
| `contrlMin` | +0x14 | int16 | |
| `contrlMax` | +0x16 | int16 | |
| `contrlTitle` | +0x28 | Str255 | MacRoman→UTF-8, same guard as a window title |

A rect is accepted as *meaningfully hidden* rather than garbage when
`top,left >= -4096` and `bottom,right <= 0x7fff` — wide enough for the `+16384` `HideDialogItem`
shift, which the pre-[#1046](https://github.com/khawkins98/NewSheep/issues/1046) non-dialog control-list bound (`±4096/8192`) would have rejected.

**`DialogRecord`** (focused-edit fields, past the `WindowRecord`/`kDlgItems`/`kDlgDefItem` region
already read for Plan 2a):

| Field | Offset | Type | Notes |
|-------|--------|------|-------|
| `textH` | +0xA0 | TEHandle | The currently-focused edit field's `TERecord`, or nil |
| `editField` | +0xA4 | int16 | The focused item's number **minus 1** (0-based); `-1` = none |

**`TERecord`** (via `textH`):

| Field | Offset | Type | Notes |
|-------|--------|------|-------|
| `teLength` | +0x3c | int16 | Capped to 1024 for the emitted `live.length`/text read |
| `hText` | +0x3e | Handle | The raw text bytes (NOT a Pascal string — no length prefix) |

**ParamText low-mem globals** (`DAStrings`, four consecutive `StringHandle`s for `^0`–`^3`):

| Symbol | Address | Type | Notes |
|--------|---------|------|-------|
| `DAStrings[0..3]` | `0x0AA0`, `+4`, `+8`, `+0xC` | StringHandle | Nil is a legitimate "this parameter unset" state, not a failure |

**These offsets are Inside-Macintosh-derived hypotheses.** They are exercised by the offline
mock-RAM test, but the `#1046` contract ("emit `unavailable`, never guess") only has teeth once at
least one has been checked against real guest memory — see the "live item state" note in §4 for
which fixture carries that verification and any offset correction it produced.

---

## 8. Limitations & approximations

> Scope note: this section tracks the **shipped** feature (Plan 1 + 2a/2b/2c + control-list items + 2e).
> It is the companion to §4 — §4 says what IS emitted, §8 says where that emission stops or
> approximates. If the two ever disagree, `src/ui_introspect.cpp` is the authority: §4's field
> tables and §9's roadmap are derived from it, and this section is verified against it.

### 8.1 The big one: only *windows and their controls* are visible

The walk is `WindowList` ($09D6) → `WindowRecord` chain, and per window either the `DITL`
(dialogs) or `WindowRecord.controlList` (+0x8C) → `ControlRecord` chain. **Anything that is not a
window or a control in one of those two chains does not exist to this tool.** In particular:

**Finder desktop and folder icons are NOT enumerated.** Finder draws its icons itself; they are
not `ControlRecord`s and they are not windows. So there is no `Item` to match and
`find_item`/`click_item` cannot address a disk, folder, or application by name. This is why
harness code opens things by *typing* (`console.type_text(name)`, Finder type-to-select, followed by
`⌘O` — instead of clicking an element. Use `uidump.finder_open_and_wait()` (§6) rather than
open-coding that exchange: type-to-select is asynchronous and lossy on the NewWorld input path, so
the open must **converge** on the resulting window rather than trust a fixed sleep.

Also invisible for the same reason: list-box / `LDEF` rows (Standard File's file list, installer
package lists), popup menu **row geometry** (authenticated standard-CDEF labels are available as
`Item.popup`), text inside a `TextEdit` record, and anything drawn by a
custom `userItem` procedure. `type:"userItem"` tells you a rect is *there*, not what it contains.

### 8.2 Field-level approximations

**`windowClass` is binary.** Only `"dialog"` (`windowKind == 2`) vs `"document"` (everything else),
so floating tool windows and desk accessories both read as `"document"`. The one refinement is the
Finder desktop, tagged `role:"desktop"` — and that tag is a **geometry heuristic** (non-dialog whose
content bounds span the full screen within tolerance: `left<=0 && top<=40 && right>=screenW-1 &&
bottom>=screenH-1`), not a Finder-authoritative signal. A maximized document window can in principle
collide with it.

**`modality` is variant-derived, and not calibrated.** Taken from the high byte of `windowDefProc`
at +0x7E (`GetWVariant` semantics): variant 1 or 3 → `modal`, 5 → `movableModal`, anything else →
`modeless`; non-dialogs are always `"none"`. Non-standard WDEFs and third-party DAs may yield
variants this mapping gets wrong. Backend B (Plan 3) is the intended calibration oracle. See §4a
for the full three-way split (DialogRecord fact / WDEF-variant inference / calibrated signal) and
why this is never sufficient on its own to assert runtime modality.

**`enabled` means two different things** depending on which path produced the item. Dialog/DITL
items derive it from the DITL `itemDisable` high bit; control-list items derive it from
`contrlHilite != 255`. A DITL button can therefore report `enabled:true` while being visually
dimmed, if the dimming was done by `HiliteControl` without touching the DITL bit — check
`.dimmed` (hilite == 255) as well as `.enabled` when the distinction matters.

**Control-list `type` is inferred from the title, not read.** In the non-dialog path a control is
typed `"button"` when `contrlTitle` is non-empty and `"control"` otherwise. A checkbox, radio
button, or popup in a document window is therefore reported as `"button"`. Its `value`/`hilite`
are still correct, so `.checked` remains usable — but do not filter document-window controls by
`type="checkbox"`. (Dialog items, which read the real DITL type byte, are unaffected.)

**`collapsed` is hardcoded `false`.** Window-shade state is not read.

**`screen.depth` is 0 when unknown, not when mono.** It reads `MainDevice` ($08A4) → `GDevice`
+0x16 → `PixMap` +0x20 `pixelSize` and accepts only 1/2/4/8/16/32. Any failed deref or
out-of-set value yields `0`. Treat `0` as "could not read", never as a depth.

**`ptr` is not a stable identity.** The `WindowRecord` guest address changes between snapshots if
the Memory Manager relocates handles. Do not use it as a persistent window key; use title +
`refCon` + the item set.

### 8.3 Silent caps and skips

Except where a window's `items` stop early, these short-change the output **without any error field**, so a short list
is indistinguishable from a complete one. Assert on the item you want, never on a count.

A window whose `items` stopped early, for either limit below or an unreadable record, carries
`"itemsIncomplete":true` (#343). MCP refuses to pick a control by name there. The Python harness does
not look at the flag. A control with the wrong owner or an impossible rectangle is skipped and does not
set it.

Note the two different failure modes — **truncate** stops partway and keeps what it had;
**reject** discards the entire collection and emits an empty array. A reject is the more
confusing one: an over-large dialog reports `"items":[]`, and only `itemsIncomplete` tells it from a
dialog with no items.

| Guard | Behaviour | Where |
|-------|-----------|-------|
| Windows walked | **Truncate** past ~256 (`idx > 256`) | `serialize_snapshot` runaway guard |
| Controls per non-dialog window | **Truncate** after 255 chain nodes *visited* — skipped controls still consume a slot; sets `itemsIncomplete` | `serialize_window_controls` |
| DITL item count > 255 | **Reject** — emits `"items":[]` for that dialog; sets `itemsIncomplete` | `serialize_dialog_items` |
| Menu count > 64 | **Reject** — emits `"menus":[]` for the whole bar | `serialize_menu_bar` |
| Menu items per menu | **Truncate** past 256 (`k > 255`) | `serialize_menu_bar` |
| Menu title > 63 chars, or an unreadable `MenuInfo` | **Truncate the whole menu bar** — the walk stops at that menu (handle-anchoring) | `serialize_menu_bar` |
| Menu item text > 63 chars | **Truncate that menu's item list** | `serialize_menu_bar` |
| Window title > 63 chars | Title emitted empty + window tagged `suspect:true` | `window_title` |

Additional silent behaviours: a control whose `contrlRect` is degenerate or wildly out of range
(`bottom<=top`, `right<=left`, or outside ±4096/8192) is **skipped** and the walk continues; a
control whose `ControlRecord` fails a guarded deref **stops the rest of that window's chain** (it
is assumed corrupt), so a window can emit fewer items than it has. A title containing a byte < 32
is treated as a junk read and dropped to empty — which, in the control-list path, also flips the
inferred `type` from `"button"` to `"control"`.

**Menu item `enabled` is only meaningful for items 1–31.** `MenuInfo.enableFlags` is a 32-bit
mask; items past index 31 are unconditionally reported `enabled:true`.

### 8.4 Transport

**The file transport is serviced at the guest idle hook.** `ui_introspect_service()` runs from
the `OP_IDLE_TIME` task-time handler in `emul_op.cpp` (cite by symbol, not line — it has moved).
A guest that is busy and not idling — a long install, a
modal spin loop, a hung app — will not service the request, and `snapshot()` raises `TimeoutError`.
**A timeout means "the guest did not idle", not "there are no windows".** Do not treat it as an
empty snapshot.

`NS_UI_DUMP_DIR` may be present from launch, as it is in the e2e runners. Keep the unique
directory free of `ns_ui.req` until `[READY]`; an early request can be serviced during the VBL
spin-wait at `0x5031040c` and perturb that boot phase.

**The live C2.0 RPC transport (`RPC_METHOD_UI_SNAPSHOT`, `id=17`) uses an unbounded `std::string`
CPU-thread mailbox (`#3549`, `#3575`).** `ns_rpc_handle_ui_snapshot` (`Unix/rpc_server.cpp`) preserves
0-argument wire compatibility for `SiliconSheep` and accepts either an optional caller nonce
string (`1000 ms` default timeout, serviced at `check_spcflags` with zero guest queries) or an
optional JSON options string (`ownership:"foreground-v1"`, `processes:"census-v1"`,
`dialogText:"static-v1"`, `contractPhase`, optional `nonce`) via `ns_ui_snapshot_rpc()` (`ui_introspect.cpp`),
returning `invalid-request` on invalid or conflicting options (`#3603` / `#3575`). Optioned
requests that require guest queries (`requires_idle() == true`, i.e., `ownership:"foreground-v1"` or
`processes:"census-v1"`) are skipped by `check_spcflags`, wait for `OP_IDLE_TIME` post-`[READY]`
(`ns_ui_snapshot_mailbox_service_idle`), require explicit launch-time env arming (default-off),
and use a **`3500 ms`** default mailbox timeout (clients such as `sse2e.rpc.RpcClient` must
set a socket timeout above `3.5 s` so the client does not time out before the engine's mailbox).
`ns_ui_snapshot_rpc()` enqueues the request in the lock-free `ns_ui_snapshot::Mailbox`
(`ns_ui_snapshot_mailbox.h`), wakes the CPU thread if idle, serializes on the CPU thread in
`emul_op.cpp` / `ppc-cpu.cpp`, and sends the full `std::string` JSON reply via
`rpc_method_send_reply` (`SheepShaver/src/Unix/rpc_unix.cpp`). The historical 16 KiB fixed-buffer
truncation cap is retired for live RPC; if the mailbox cannot complete, `ns_ui_snapshot_rpc()`
returns a valid JSON object with `"snapshotStatus":"UNAVAILABLE"` and `"snapshotReason"`
(`cpu-not-running`, `snapshot-busy`, `snapshot-timeout`, or `snapshot-unavailable`). Legacy
`ns_ui_snapshot_json(char *buf, int bufsz)` remains only for direct offline serializer unit tests
(`ui_introspect_serialize_test.cpp`).

**Backend B is Plan 3.** Only Backend A (the memory walk) is implemented. The Toolbox-trap oracle
(`Execute68kTrap`) for calibration/comparison is future work; the `backends` and `screenshot`
fields in the request file are parsed but ignored.

---

## 9. Staging roadmap

| Plan | Status | What it adds |
|------|--------|-------------|
| **Plan 1** | Shipped (2026-06-06) | Window list: title, class, modality, bounds, active/visible, suspect. Signal-free file poll. Python `uidump.py`. |
| **Plan 2a** | Shipped (2026-06-06) | Dialog **items**/DITL: type + globalized clickable rect + title/text + `enabled` (itemDisable) + `default`; window `refCon` + `defaultItem`. Python `Item`/`find_item`/`click_item`. Live-verified vs the choose-disk dialog. Also: harness gates use it (`assert_window`/`click_window`, the benchmark quit-to-Finder check). |
| **Plan 2b** | Shipped (2026-06-06) | Control state: `value`/`hilite`/`crect` (deref the item's `ControlHandle` → `ControlRecord`), `checked`/`dimmed` conveniences, `hasParams` flag on ParamText templates. Self-verified via `crect == rect` on the live dialog. |
| **Plan 2c + `#3549`** | Shipped | **Menu bar & live RPC**: `MenuBar.lastRight`, `menuTitleRight`, `submenus`, 4-byte item trailers, `screen.depth`, `role:"desktop"`, and CPU-thread atomic `RPC_METHOD_UI_SNAPSHOT` (`id=17`) removing the 16 KiB RPC cap. Python `MenuBar` / `sse2e.menus`. |
| **Control list** | Shipped (2026-06-06) | **Non-dialog window controls** as `items` (`WindowRecord.controlList` → `ControlRecord` chain, reusing Plan 2b's reads): type/rect/text/value/hilite, same schema → `find_item`/`click_item` on any window. Dogfooding fix from the CarbonLib installer (document-window Continue/Install buttons now found by name). `serialize_window_controls`, commit `ac4363a2`. |
| **Plan 2e** | Shipped ([#1046](https://github.com/khawkins98/NewSheep/issues/1046)) | **Live item state**: `authored`/`rectSource`/`textSource`/`liveState`/`liveReason`/`live`/`hidden`/`onScreen`/`actionable` on every dialog item and non-dialog control-list item. `rect`/`text` now prefer the live ControlRecord/ParamText/focused-TERecord value over the authored DITL template. Python `default_button()`; `find_item(actionable=…)`; `click_item` refuses hidden/non-actionable items by name. Offline-verified by `ui-introspect-serialize-test`, and **live-verified** against a real booted guest (`make e2e-uidump-live` → `tests/fixtures/uidump-live-choose-disk-dialog.json`). |
| **Popup inventory** | Implemented/offline-verified ([#1151](https://github.com/khawkins98/NewSheep/issues/1151), [#3572](https://github.com/khawkins98/NewSheep/issues/3572)) | Fail-closed Classic `PopupPrivateData` → `MenuInfo` inventory with ID/index/title authentication and `#3572` `contrlData` bounds containment; labels and enabled state only, no inferred row geometry. Untitled and captioned pop-ups are accepted when the control's range matches the menu ([#343](https://github.com/khawkins98/NewSheep/issues/343)). |
| **Plan 2d** | Deferred | Window parts/hot-zones (close/zoom/grow rects), popup/list row geometry. |
| **Plan 3** | Partial (`inspect_ui.py` overlay shipped in `#3551`; Backend B deferred) | Dev PNG overlay (`inspect_ui.py` / `sse2e/inspect_ui.py`); Backend B (Toolbox-trap oracle via `Execute68kTrap`) + static recursion guard and `compare(A,B)` remain future work. |

`schemaVersion` stays `1` across all plans — additions are backward-compatible field additions.
Feature-detect with `"menuBar" in snap.raw` rather than asserting on schema version.

For the full action plan and prioritized queue, see
`docs/archive/2026-06/planning/UI-INTROSPECTION-REVIEW-SYNTHESIS.md`.

---

## 10. Troubleshooting

**`TimeoutError: no UI snapshot with nonce … within Xs`**
- Is your own bound slot emulator still running? Check your slot lease (`emu_pid`, `start`, `rundir`); never kill by process name (`pkill`/`killall`), and use `pgrep -x SheepShaver` read-only if checking host activity.
- Is `NS_UI_DUMP_DIR` set in the **child** env (the env of the `SheepShaver` process), not just
  the shell? `os.environ["NS_UI_DUMP_DIR"] = ...` before `Popen` (or set in the parent before
  `exec`). Runner.start() inherits the parent env.
- Did a request file exist before `[READY]`? Remove stale `ns_ui.req`/sentinels before launch and
  wait for `[READY]` before creating the next request.
- `ls $NS_UI_DUMP_DIR`:
  - `ns_ui.req` present but no `.ns_ui.req.consumed` — the idle hook never fired. The guest
    is not reaching `OP_IDLE_TIME`. Check the emulator log for `[BOOT]`; if absent, the
    guest hasn't booted yet.
  - `.ns_ui.req.consumed` present but no `ns_ui.A.json` — the idle hook serviced the request
    but the `write_atomic` to `ns_ui.A.json` failed. Check that `NS_UI_DUMP_DIR` is writable
    and has space.
  - `ns_ui.done` present but wrong nonce — a stale result from a prior request. The consumer
    clears `ns_ui.done` before writing the request; if that unlink failed (permissions), a
    stale sentinel blocks the poll. Remove it manually.

**Bounds look wrong / off by a constant**
- Verify `NS_UI_DUMP_DIR` points at the right emulator instance (only one should run at a
  time — use the slot protocol to end your own run cleanly: `SheepShaver/tools/ss-reap.sh`
  reaps stale, PID-verified leases; never kill by name, since other agents/users may have
  live runs on the same machine. See `SheepShaver/tools/README-slots.md`).
- Compare against a console frame capture (`RpcConsole.capture()` or `inspect_ui.py`). Rects should visually overlay the drawn windows. A
  systematic offset usually means the `CrsrPin` screen bounds are reading from a stale or
  pre-init low-mem area — only request snapshots after `[READY]`.
- Use `SheepShaver/e2e/inspect_ui.py` (`sse2e/inspect_ui.py`) to dump an annotated PNG overlay
  of live window/item rects and `MenuBar` bounds against the guest framebuffer.

**`suspect:true` on all windows**
- The guest is in early boot or a crash state — `WindowRecord` pointers are not yet valid.
  Wait for `[READY]` before requesting.

---

## 11. Testing

**Offline unit tests (no emulator, no assets):**
```bash
cd SheepShaver/e2e
make e2e-test          # runs the offline harness suite, including test_uidump.py
# or directly:
.venv/bin/python -m pytest -q tests/test_uidump.py
```

**C++ transform unit test:**
```bash
make -C SheepShaver ui-introspect-test
# Output: ui_introspect_text: ALL OK
```

**Integration gate (boots a guest; ask before running it as an agent):**
```bash
make -C SheepShaver e2e-finder-open   # OldWorld/8.6 media; not 9.2.2 evidence
```


## Qualified foreground snapshots

Backend A's low-memory window/menu lists belong to the **executing** process.
Background extensions can therefore produce empty or suspect records while Finder
is visible; a background Finder menu does not prove keyboard ownership.

The shared-folder journey explicitly scopes requests with
`"ownership":"foreground-v1"` and launches with
`NS_UI_FOREGROUND_SNAPSHOT=1`. Ordinary UIDUMP, plain/0-arg RPC, and census requests retain
their existing behavior and do not implicitly request this authority (explicit `"ownership":"foreground-v1"`
over `RPC_METHOD_UI_SNAPSHOT` shares the identical `OP_IDLE_TIME` post-`[READY]` provider and `3500 ms`
default mailbox timeout when `NS_UI_FOREGROUND_SNAPSHOT=1` is armed).

The CPU-thread idle service waits for current/front Process Manager identities to
agree, reads process information, serializes UI, then checks both identities
again. A qualified reply binds its nonce, process identity, guest-owned buffer
receipt and tick interval in `uiOwnership`. This is a bounded sequential witness,
not an atomic OS snapshot or a promise that later input retains that owner.
The adapter disposes its guarded 240-byte guest allocation on returning paths;
API, guard, disposal or AF0 failures refuse authority. Qualified requests use five
queries and fifty register-export chunks; background deferral uses two queries.
Qualification expires 2.5 seconds after first service; late returned captures
refuse authority. Nested guest calls can overrun or fail to return, so this is
not a hard execution-duration limit. Existing host request deadlines remain
authoritative (three seconds for the explicit ownership guard; some window
polls request up to five seconds). Background deferral preserves the original
request; request replacement cannot be consumed or completed by an older reply.

The Python scope refuses missing/partial authority and checks the data nonce as
well as the completion nonce. Finder navigation retries reauthenticate ownership
before typing; an already-open target returns without further filename input.
Duplicate and Restart retries also require fresh authority. These checks establish
no installer-shutdown cause and no observer-cost or timing acceptance.


### Copied snapshot reads

The Toolbox serializer uses the `ui-snapshot` HLE site with explicit READ
intent for every scalar, string and payload. Page-sized chunks are copied into
host-owned buffers before another memory-helper call, so readable disjoint
physical frames can form one guest string without becoming a borrowed pointer.
A serialization frame retains at most1MiB and65536 spans; it releases its copies
on success or refusal. Existing Toolbox pointer/range and geometry checks remain.
These limits do not establish atomicity or pointer validity after serialization.

A refused read returns nonce-bound `snapshotStatus:UNAVAILABLE` and no window or
menu verdict. Foreground identity success cannot override that refusal; the
producer marks `uiOwnership` unavailable. Consumers must refuse that snapshot
rather than treat missing windows as a healthy empty desktop. Ordinary read-only
snapshots still make no Process Manager calls. The real-MMU fixture covers a
complete window/menu snapshot from readonly remapped pages, a string across
readable disjoint frames, and an unhosted page refusal with no partial verdict.

### Assistant exit and shutdown input

The helper requires a fresh positively qualified Finder owner (`FNDR`/`MACS`),
File/Special menus and no active modal, DialogRecord or Assistant window before
accepting Assistant absence. Empty menu lists or background Finder records are
not success. Input to Assistant requires current named Assistant ownership;
missing replies cannot fall back to an APP-log default-button guess. Snapshot
budgets use the remaining original deadline, and optional absence ends with a
fresh Finder witness. These predicates establish input readiness only, not a
completed restart/shutdown or a new deadline.


### Optional authentic static-dialog-text observation

Only an explicit foreground request (`NS_UI_DUMP_DIR` or `RPC_METHOD_UI_SNAPSHOT` with
`"ownership":"foreground-v1"`) carrying `dialogText: "static-v1"` and launch gate
`NS_UI_DIALOG_TEXT=1` selects the CPU-owned SynchIdleTime/EMUL_OP provider. Ordinary
snapshots, foreground-only requests and plain/0-arg RPC remain unchanged. The existing outer
Process Manager identity bracket encloses selection, all guest calls and disposal.
The optional `dialogText` object is source `GetDialogItemText`, schema1, bound to
that nonce and exact front active DialogPtr. It never upgrades DITL, global
ParamText, TERecord, or ordinary `items.live` metadata.

The provider selects at most4 static items from a complete bounded DITL inventory,
skipping any static item whose local rect `left` is `>= 16384` (the `HideDialogItem`
convention, the same rule as the snapshot's `hidden`; [#3643](https://github.com/khawkins98/NewSheep/issues/3643)). Without that, a hidden
empty placeholder such as item 6 of IE 5's connection Error dialog refused the whole
reply with `text-extent`. The skip is selection only: a visible empty item still
refuses, the unchanged-inventory check still covers hidden items, and the looser
`> 8192` ShowDialogItem test is deliberately not used. The provider then authenticates each with GetDialogItem before and after. It masks only the
item-disable bit: userItem procedure pointers and editable/control items are
refused. GetHandleSize authenticates the extent; GetDialogItemText/GetIText copies
into a full256-byte Str255 inside a576-byte NewPtr-owned allocation, with external
canaries, item outputs and PSN scratch. No movable handle data pointer crosses a
call. Zero/255/truncated/unresolved/control-character text is unavailable. The
returned type, handle, local rectangle and extent must agree after each text read;
PSN and exact front-dialog checks bracket the operation, with per-call dialog
checks and a final unchanged-inventory check. This is stability evidence at the
observed boundaries, not an atomic OS snapshot.

At most24 query calls and600 register-export chunks occur, including one full
initialization export. Every returned call has a bounded raw owned-buffer trace;
void GetDialogItem/GetIText APIs have no invented OSErr. Size, allocation and
disposal use their real Memory Manager errors. All confirmed owned allocations
are disposed on returned paths; AF0, canaries, exports and cleanup must be clean.
Apple forbids interrupt-time GetHandleSize. This provider runs only on the CPU thread's
`OP_IDLE_TIME` (`MODE_EMUL_OP`) seam (never from an interrupt or off-thread RPC poll handler)
and reentry is refused by the existing request-active guard; these limits are not a theorem
of Dialog Manager reentrancy. Host fake-CPU/ABI tests do not qualify native safety.

Primary contracts: [Apple GetDialogItem](https://dev.os9.ca/techpubs/mac/Toolbox/Toolbox-408.html),
[Apple GetDialogItemText](https://dev.os9.ca/techpubs/mac/Toolbox/Toolbox-418.html),
[Apple Memory Manager](https://dev.os9.ca/techpubs/mac/pdf/Memory/Memory_Manager.pdf),
and the [Apple MPW Pascal interfaces](https://mirrors.apple2.org.za/ftp.apple.asimov.net/documentation/macintosh/Mac%20MPW%20Interfaces%201991%20PASCAL.pdf)
(GetDItem A98D/GetIText A990). Independent assembly pins the immutable thunk bytes.

---

## RPC Guest-State Read API Reference

Single declarative wire schema: [`tools/rpc_schema.json`](../../tools/rpc_schema.json)
(generated into [`SheepShaver/src/Unix/rpc.h`](../src/Unix/rpc.h),
[`SheepShaver/src/include/console_frame.h`](../src/include/console_frame.h),
[`SheepStation/core/src/rpc_client.rs`](../../SheepStation/core/src/rpc_client.rs),
and [`SheepShaver/e2e/sse2e/_rpc_schema.py`](../e2e/sse2e/_rpc_schema.py)).

### Capability tiers

Every read surface keeps its capability tier distinct in code, docs, and MCP tool descriptions:

| Tier | Schema key | Trust & bounds |
|------|-----------|----------------|
| **Host-observed, read-only** | `host_observed_readonly` | Witness-grade. Reads host state or bounded guest memory walks (`rpc_mem_guard.h` / `ns_hle_guest_span_access`) without executing guest Toolbox calls. |
| **Host-initiated guest query** | `host_initiated_guest_query` | Witness-grade **only** with nonce binding, guest-owned buffer guards/disposal receipts, clear `DSErrCode [$AF0]`, and named-arm qualification. Runs only on `OP_IDLE_TIME` (`MODE_EMUL_OP`) post-`[READY]` when explicitly env-armed. |
| **Guest-cooperative** | `guest_cooperative` | Setup and convenience only; **never** a gate verdict. (`RPC_METHOD_GUEST_AGENT_REQUEST = 75`, reserved for Wave 4 C2). |
| **Dev / diagnostic-only** | `dev_only` | Out of product read scope (`READ_MEMORY` 15, `DUMP_REGISTERS` 16, profiler 18-22/25-26, `MEM_SEARCH` 23, `MEM_READ_JSON` 24, `SFX_CAPSULE_*` 31-32, `INPUT_TRACE_PHASE` 40, `AUDIO_MUTE` 42, `RUNTIME_PC_PROBE` 43, `CPU_STATE_SNAPSHOT` 44, `EXTFS_SAVE_TRACE` 59). Compiled out of shipping release builds in Wave 2. |

### In-scope read methods

All methods below are served on the C2.0 Unix-domain RPC server (`SheepShaver/src/Unix/rpc_server.cpp`).
When `NS_CONSOLE_OWNER_PID` is configured, `ns_rpc_authorize_peer_callback` gates dispatch to the
exact local owner PID + same EUID before handlers execute (otherwise same-UID local peers).

| Method (ID) | Args | Tier | Reply schema summary | Explicit refusal meaning | Timeout semantics |
|---|---|---|---|---|---|
| `RPC_METHOD_GET_STATS` (`14`) | `()` | `host_observed_readonly` | `RPC_TYPE_STRING`: key=value stream (`blocks=... pool=... cache=... system_reads=... present_frames=... ready=true\|false cpu_pct=...`; `no-jit ...` without AArch64 JIT). | Empty/whitespace reply or `RPC_MESSAGE_FAILURE` indicates incomplete read or protocol mismatch; never treat as zero counters. | Socket timeout means stats were not observed; raise explicit timeout error, never zero counters. |
| `RPC_METHOD_UI_SNAPSHOT` (`17`, plain) | `()` or `string nonce` (or flat JSON without `ownership`/`processes`) | `host_observed_readonly` | `RPC_TYPE_STRING` JSON: `{schemaVersion:1, backend:"A", nonce, ticks, sysVersion, coords:"global", text:"utf-8", dserrCode, hiliteRGB, screen, menuBar, modalActive, frontWindowIsDialogRecord, windows:[...], frontWindowIndex, frontApp}`. | `snapshotStatus:"UNAVAILABLE"` (`guest-read-refused`, `snapshot-busy`, `cpu-not-running`, `snapshot-timeout`, `snapshot-unavailable`, `invalid-request`), nonce mismatch, or `RPC_MESSAGE_FAILURE` raises explicit refusal; never treat as an empty window list. | Engine mailbox default **`1000 ms`** (serviced at `check_spcflags`). Engine expiry returns `snapshotStatus:"UNAVAILABLE", snapshotReason:"snapshot-timeout"`. Client socket timeout leaves UI state unmeasured. |
| `RPC_METHOD_UI_SNAPSHOT` (`17`, `ownership:"foreground-v1"`) | JSON string `{"ownership":"foreground-v1", ...}` (optional `nonce`, `dialogText:"static-v1"`, `contractPhase:"wp3-stage1-v1"`) | `host_initiated_guest_query` | Plain snapshot JSON plus `uiOwnership` (`{schemaVersion:1, source:"ProcessManager", nonce, status:"QUALIFIED"\|"UNQUALIFIED"\|"UNAVAILABLE", reason, ticksBegin, ticksEnd, currentBefore, frontBefore, currentAfter, frontAfter, infoErr, process, guestBuffer}`) and optional `dialogText` / `contractPhase`. | `snapshotStatus:"UNAVAILABLE"` (overrides `uiOwnership` to `UNAVAILABLE`/`snapshot-read-refused`), `uiOwnership.status != "QUALIFIED"` (`disabled`, `no-idle-provider`, `foreground-budget`, `guest-full-*`, `wrong-owner`), invalid JSON options (`invalid-request`), or nonce mismatch. Never treat refused/unqualified reply as Finder ownership. | Engine mailbox default **`3500 ms`** (waits for `OP_IDLE_TIME` post-`[READY]`; `2500 ms` foreground deferral budget). Client socket timeout must exceed `3500 ms` (`sse2e.rpc.RpcClient.connect` defaults to `2.0 s` and must be raised for optioned calls). |
| `RPC_METHOD_UI_SNAPSHOT` (`17`, `processes:"census-v1"`) | JSON string `{"processes":"census-v1", ...}` (optional `nonce`; mutually exclusive with `ownership`) | `host_initiated_guest_query` | Plain snapshot JSON plus `processCensus` (`{schemaVersion:1, source:"ProcessManager", nonce, sequence, status:"COMPLETE"\|"PARTIAL"\|"UNAVAILABLE", complete:bool, reason, ticksBegin, ticksEnd, limit:64, current, front, enumeration:{nextCalls,infoCalls,lastInfoErr,terminalErr,terminalPSN}, processes:[...], guestBuffer}`). | `snapshotStatus:"UNAVAILABLE"`, `processCensus.status != "COMPLETE"` (`disabled`, `no-idle-provider`, `guest-mode-required`, `conflicting-guest-modes`, `not-emul-op`, `reentrant`, `guest-full-*`, `next-error`, `info-error`, `process-limit`, etc.), `invalid-request`, or nonce mismatch. Never treat `PARTIAL` or `UNAVAILABLE` as an empty process list. | Engine mailbox default **`3500 ms`** (waits for `OP_IDLE_TIME` post-`[READY]`). Client socket timeout must exceed `3500 ms` so engine `snapshot-timeout` is observed cleanly rather than premature client socket expiry. |
| `RPC_METHOD_VOLUME_LIST` (`37`) | `()` | `host_observed_readonly` | `RPC_TYPE_STRING` JSON: `{ok:bool, driver_open:bool, refnum:int, window_refusals:uint, volumes:[{path, drive, read_only, installed, host_window, blocks, mount_state:"mounted"\|"not-mounted"\|"cannot-measure", volume_name}], count:int}`. | `RPC_MESSAGE_FAILURE`, malformed JSON, missing `driver_open`/`volumes`, or unknown `mount_state` fails closed; `"cannot-measure"` stays distinct from `"not-mounted"` (never infer mounted from attachment). | Bounded host-thread VCB walk (`rpc_guard_*`); socket timeout leaves mount state unmeasured and raises explicit timeout error. |
| `RPC_METHOD_INPUT_CURSOR_POINT` (`41`) | `()` | `host_observed_readonly` | `RPC_TYPE_STRING`: `"<x>,<y>"` (big-endian `MTemp` at `$0828`) or `"unreadable"`. | `"unreadable"` means guest cursor state could not be read (clients return `None` / `Unavailable`, never `(0,0)`); malformed text or `RPC_MESSAGE_FAILURE` raises protocol/refusal error. | Immediate host-thread read; socket timeout raises explicit timeout error. |
| `RPC_METHOD_CONSOLE_FRAME` (`46`) | `(uint32 session, string socket_path)` | `host_observed_readonly` | `RPC_TYPE_INT32`: `1` (Ready; `ConsoleFrameHeader` `<8Q` + SHM FD via `SCM_RIGHTS` on `socket_path`), `0` (Pending), `-1` (Unavailable). | `-1` (`Unavailable`) or `RPC_MESSAGE_FAILURE` (console frame disabled or peer PID != `NS_CONSOLE_OWNER_PID`) means no frame is available; `0` means no newer frame for `session` yet. | Server expires unconsumed console channel peer after `750 ms`; Rust client enforces `CONSOLE_RPC_BUDGET_MS`. Budget/socket timeout leaves no frame. |
| `RPC_METHOD_SUBSCRIBE_EVENTS` (`48`) | `()` | `host_observed_readonly` | `RPC_MESSAGE_ACK`, then server-pushed `RPC_TYPE_STRING` JSON frames (`{event, seq, ...}`: `close_requested`, `resize_requested`, `files_dropped`, `focus_changed`, `menu_action`, `sleep_state`, `hang_state`, `guest_ready`, `guest_settings_action`, `guest_tools_installed`, `hibernate_requested`). | `RPC_MESSAGE_FAILURE` means unauthorized peer (`NS_CONSOLE_OWNER_PID` / same-UID check failed) or server error; client writes after subscription close the stream. | Event-read timeout means no event arrived in the wait window (distinct from stream EOF/disconnect). |
| `RPC_METHOD_GET_WINDOW_FRAME` (`51`) | `()` | `host_observed_readonly` | `RPC_TYPE_STRING` JSON: `{x, y, width, height, position_valid, fullscreen, display_width, display_height}`. | `RPC_MESSAGE_FAILURE` (SDL3 frame unavailable) or missing/malformed fields fails closed. | Immediate host SDL query; socket timeout means window frame was not observed. |
| `RPC_METHOD_GET_VM_SLEEP` (`61`) | `()` | `host_observed_readonly` | `RPC_TYPE_STRING` JSON: `{"sleeping":bool}`. | `RPC_MESSAGE_FAILURE` or missing `sleeping` boolean fails closed (never defaults to `false`). | Immediate host atomic state read; socket timeout leaves VM sleep state unknown. |
| `RPC_METHOD_GET_SNAPSHOT_STATUS` (`66`) | `()` | `host_observed_readonly` | `RPC_TYPE_STRING` JSON: `{"restoring":bool, "restore_completed":bool}`. `restoring` is true only until the restore completes; then `restore_completed` is true until the process exits, also after a guest Restart. Both are false after an ordinary start. | `RPC_MESSAGE_FAILURE` or missing boolean fields fails closed. | Immediate host state read; socket timeout leaves restore status unmeasured. |
| `RPC_METHOD_GET_SEAMLESS` (`68`) | `()` | `host_observed_readonly` | `RPC_TYPE_STRING` JSON: `{"seamless":bool}`. | `RPC_MESSAGE_FAILURE` or missing `seamless` boolean fails closed. | Immediate host SDL query; socket timeout leaves seamless state unmeasured. |
| `RPC_METHOD_GET_MEDIA_CAPTURE` (`70`) | `()` | `host_observed_readonly` | `RPC_TYPE_STRING` JSON: `{"mic_enabled":bool, "mic_active":bool, "mic_device":str, "camera_enabled":bool, "camera_active":bool, "camera_device":str, "restart_required":bool}`. | `RPC_MESSAGE_FAILURE` or missing required fields fails closed. | Immediate host audio/webcam query; socket timeout leaves media capture state unmeasured. |
| `RPC_METHOD_EXTFS_LIST_ROOTS` (`71`) | `()` | `host_observed_readonly` | `RPC_TYPE_STRING` JSON: `{"mounted":bool, "virtual_root":bool, "primary":str, "roots":[{"cnid":uint, "name":str, "path":str, "read_only":bool, "open_handles":uint}]}`. | `RPC_MESSAGE_FAILURE` (unauthorized peer fails `NS_CONSOLE_OWNER_PID` / same-UID check) or missing/malformed fields fails closed (never returns empty roots on refusal). | Immediate host ExtFS snapshot read; socket timeout leaves ExtFS root listing unmeasured. |

### Bounded guest-timed native gesture control (`RPC_METHOD_INPUT_GESTURE`, `id=76`)

`RPC_METHOD_INPUT_GESTURE` (`id=76`, tier `host_control`, `#228` / `#205`) executes a bounded sequence
of pointer positions, button transitions, and guest-tick dwells through the normal emulated USB/ADB
input route without guest software, AppleBridge, or SheepStation Agent. Concept inspired by Pit
Forster's AppleBridge virtual mouse experiment
(<https://td5.390er.de/applebridge/virtual-mouse-power-mac-g4-illustrator-8/>).

- **Wire format:** one `RPC_TYPE_STRING` JSON object; returns one `RPC_TYPE_STRING` JSON object.
  - Capabilities query: `{"action":"capabilities"}` -> reports `capabilities.supported`, `max_steps` (`128`), `max_coord` (`4096`), `max_step_dwell_ticks` (`600`), `max_total_dwell_ticks` (`1800`), `default_tolerance_px` (`0`), `max_tolerance_px` (`16`), `default_settle_ticks` (`1`), `max_settle_ticks` (`10`), `min_stall_timeout_ms` (`50`), `max_stall_timeout_ms` (`10000`), `max_wall_timeout_ms` (`30000`), `clock:"guest_ticks_0x016a"`, and `convergence:"mouse_rawmouse_mtemp_vbl"`.
  - Cancel active gesture: `{"action":"cancel"}` -> sets the atomic cancel latch so the active worker releases held buttons and exits cleanly.
  - Execute gesture: `{"action":"run","path":"linear"|"direct","steps":[{"x":int,"y":int,"buttons":0..7,"dwell_ticks":0..600},...],"tolerance_px":0..16,"settle_ticks":0..10,"stall_timeout_ms":50..10000,"wall_timeout_ms":100..30000,"allow_held_end":false}`.
- **Pre-press rejection:** malformed JSON, unknown or duplicate keys, empty or oversized `steps`, out-of-bounds coordinates (checked against guest `CrsrPin [$0838]` screen bounds and `max_coord`), excessive per-step or total dwell ticks, or a final step leaving buttons pressed (`buttons != 0` unless `allow_held_end:true`) return `ok:false, status:"rejected"` before any pointer move or button press.
- **Guest-timed convergence & physical USB mouse invariance:** `usb_hid_mouse.h` and standard profiles stay unchanged. Click-after-burst settling (`Mouse [$0830] == RawMouse [$082C] == MTemp [$0828]` plus `settle_ticks` guest `Ticks [$016A]` dwell) and guest-tick-paced `path:"linear"` relative stepping live strictly in `SheepShaver/src/include/input_gesture.h`.
- **Safety, stall, and Restart isolation:** peer disconnect (`MSG_PEEK` EOF), `action:"cancel"`, physical user input (`ns_rpc_emit_user_input_observed()` takeover sequence), or warm Restart (`ns_rpc_gesture_notify_restart()`) immediately abort the gesture. On abort during the same session, held buttons are released and confirmed against `MBState [$0172]` and USB report counters; if guest polling is stalled and release cannot be confirmed within `stall_timeout_ms`, the reply sets `release_confirmed:false, unconfirmed_release:true` explicitly (never reporting success or retrying automatically). Across Restart (`session_epoch` change), zero compensating events are injected into the new session.

---

## Live 9.2.2 x v02.28 Qualification & Armed Release Policy

### Live qualification summary (`VERIFIED`, `n=2` interleaved `C1, T1, C2, T2`)

- **Arm:** `Mac OS 9.2.2` (`[SYSV] osVersion=0x0922`) x `v02.28` ROM (`md5=d69b40cf8fe0fa00c98c75dd41e888d4`) x `Coherent Memory` (`[VM-STATE] policy=guest-controlled`, guest VM **ON**, `[XLATE] REPORT armed=1`) x private APFS `cp -c` clone of `disk-apps-922` (`macos922-productivity-photoshop701-appleworks62.dsk`) x `newworld-native-product-v0228` (`HARNESS_DIAGNOSTICS=0`).
- **Binary:** `SheepShaver` (`sha256=b64617b77d719f7442762f2334e4af3de6f72d078f97a59da9ffbaeb20113f95`, `binary_build_id=macho-loaded-v1:2b0c1aec0deb64d161c0452514970f43387b3afb5c7bd0f0269a5433ae58b468`).
- **Binding & liveness:** Every boot acquired `ns-host-lease shared` and bound strictly via `exact_lease_identity()` + `RpcClient.peer_pid() == emu_pid`. All 4 runs passed `ss-fastpath.py --require-live` (`JIT-FASTPATH LIVE`, `0` heartbeat checks OFF), recorded `DSErrCode [$AF0] = 0000` across queries and shutdown (`[POWER-RECEIPT] AF0=0000`), and completed authentic `CUDA` shutdown (`Shutdown complete.`, `EXIT=0 TIMED_OUT=0`). Full per-boot receipt packet: `docs/dev/W1-READ-QUAL-922-RECEIPT.md`.

| Measurement | Unarmed (`C1`, `C2`) | Armed (`T1`, `T2`: `NS_UI_FOREGROUND_SNAPSHOT=1`, `NS_UI_PROCESS_CENSUS=1`, `NS_UI_PROCESS_CENSUS_GUEST_FULL=1`) |
|---|---|---|
| **Idle CPU% (`GET_STATS` `cpu_pct`, 5x 1s)** | `before` median `7%` / `3%`; `after` median `4%` / `3%` | `before` median `4%` / `4%`; `after` median `3%` / `4%` (zero measurable idle overhead) |
| **Plain `UI_SNAPSHOT` (10 queries/boot)** | Median `6.55 ms` / `7.87 ms` (`frontApp='Finder'`) | Median `7.28 ms` / `7.48 ms` (both sampled `frontApp='Control Strip Extension'`, showing why `foreground-v1` is needed) |
| **`ownership:"foreground-v1"` (5 queries/boot)** | 10/10 `status="UNAVAILABLE"`, `reason="disabled"`, 0 guest calls (`7.32 ms` / `8.26 ms`) | 10/10 `status="QUALIFIED"`, `reason="stable-foreground"`, `Finder` (`4d414353`), `5` queries / `50` chunks, `guardsValid=true`, `disposalErr=0` (median `7.47 ms` / `16.78 ms`; first call `157.2 ms` / `206.67 ms` due to background deferral) |
| **`processes:"census-v1"` (5 queries/boot)** | 10/10 `status="UNAVAILABLE"`, `complete=false`, `reason="disabled"`, 0 guest calls (`7.06 ms` / `8.74 ms`) | 10/10 `status="COMPLETE"`, `complete=true`, `reason="end-of-list"`, `terminalErr=-600`, `terminalPSN=[0,0]`, 5 canonical processes (Finder matching `current`/`front`), `13` queries / `130` chunks, `guardsValid=true`, `disposalErr=0`, `dserrBefore=0`, `dserrAfter=0` (median `15.38 ms` / `8.55 ms`) |
| **Invalid combined request (`processes` + `ownership`)** | `snapshotStatus="UNAVAILABLE"`, `snapshotReason="invalid-request"` | `snapshotStatus="UNAVAILABLE"`, `snapshotReason="invalid-request"` |

### Idle cost, query cost, and armed release-session verdict

- **Idle cost when armed (zero measurable overhead):** With `NS_UI_PROCESS_CENSUS=1`, `NS_UI_PROCESS_CENSUS_GUEST_FULL=1`, and `NS_UI_FOREGROUND_SNAPSHOT=1` armed (and `NS_UI_DUMP_DIR` unset), `check_spcflags()` and `OP_IDLE_TIME` poll `ns_ui_snapshot_mailbox_pending()` via one relaxed atomic load (`State::Pending`). No locks, no `getenv()` calls, no lazy `SheepProc` thunk emissions, and no guest allocations or `Execute68k` calls occur at idle until a client sends an optioned `UI_SNAPSHOT` RPC request.
- **Query cost:** When requested, `census-v1` performs `2 + 2N + 1` Process Manager calls (`GetCurrentProcess`, `GetFrontProcess`, `N+1` `GetNextProcess`, `N` `GetProcessInformation`) and `10 * (2 + 2N + 1)` register-export chunks inside one `240`-byte `NewPtrSysClear`/`DisposePtr` allocation on `OP_IDLE_TIME` (13 queries / 130 chunks for 5 desktop processes, ~8.6-15.4 ms median, completing within one 60 Hz tick; hard-capped at 64 processes / 131 queries).
- **Release-session qualification statement:** **`census-v1` (and `foreground-v1`) is QUALIFIED to be enabled for armed release sessions on Mac OS 9.2.2 x `v02.28`**, subject to all four bounds:
  1. **Default-off unless explicitly armed per session:** Leave `NS_UI_PROCESS_CENSUS`, `NS_UI_PROCESS_CENSUS_GUEST_FULL`, and `NS_UI_FOREGROUND_SNAPSHOT` unset for unarmed user VMs so unarmed calls fail closed with `reason="disabled"` at zero guest cost; arm only per-session when automation/MCP is enabled for that Mac.
  2. **Owner-bound RPC transport:** Require `NS_CONSOLE_OWNER_PID` + same-UID peer authorization on the C2.0 RPC socket.
  3. **`OP_IDLE_TIME` post-`[READY]` + guest-owned buffer guards:** Execute only on `MODE_EMUL_OP` after `[READY]` (never from interrupts or `check_spcflags`), using the 240-byte `NewPtrSysClear` + `0xa5` guards + register-export + `DisposePtr` path (`NS_UI_PROCESS_CENSUS_GUEST_FULL=1`), `64`-process / `131`-query cap, and `3500 ms` mailbox timeout.
  4. **Explicit capability tier & non-empty refusal:** Keep `census-v1` and `foreground-v1` classified as `host_initiated_guest_query` (never `host_observed_readonly`), and never turn `PARTIAL` or `UNAVAILABLE` into an empty process list.
