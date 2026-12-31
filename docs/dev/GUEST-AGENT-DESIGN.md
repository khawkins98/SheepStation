# Guest Agent Design: Threat Model and Wire Format (`#158` / C1)

> **Status** The original four-verb design (#158) is implemented (#159).
> The [selection experiment](FINDER-SELECTION-SPIKE.md) adds an optional
> diagnostic extension (#289). Standard Guest Tools do not have it.
> [Guest files and AppleScript](GUEST-FILES-AND-SCRIPTS-DESIGN.md) (#353) extends it, in stages.
> **Parent epic:** `#154` (guest-driving API) under `#98`.
> **Product target:** Universal Mac OS 9.2.2 with `v02.28` ROM on Coherent Memory (`NS_M18_XLATE=1`).

---

## 0. Scope, Trust Model, and Pre-Decided Constraints

SheepStation's host-guest boundary (`docs/ARCHITECTURE.md`, "Limits that hold without a guest agent") keeps `Execute68kTrap()` and `ExecuteNative()` restricted to `MODE_EMUL_OP` inside an active EmulOp handler. The host cannot interrupt guest execution at an arbitrary point to invoke the Toolbox or send Apple Events. Existing Guest Tools either run once interactively (`Setup Guest Tools`, `SheepStation Settings`, `SheepStation Dock`) or poll at interrupt time inside a Time Manager task (`SheepStation Pointer`), which Mac OS 9 prohibits from calling `AESend` or Process Manager traps.

Decisions carried forward from `#154` and `#158`:

1. **Background-only application**, not a System Extension (`'INIT'`) or Time Manager task, because `AESend`, `LaunchApplication`, and Process Manager / Finder queries require a real Mac OS 9 process context and `WaitNextEvent` loop.
2. **Opt-in Guest Tools component** (`unchecked` by default), inert on any non-SheepStation host via the `'SHST'` / `'Baah'` guard (`gt_host_guard.h`), and functional in the packaged release build of `SheepStation.app` when enabled for that Mac.
3. **Bounded host write into a guest-supplied buffer** for host-to-guest request payloads over `OP_DEBUG_STR` (`0xfe67`), with register chunking (`D0`-`D3`) specified in full as the fallback if buffer writes are rejected.
4. **No `"list processes"` verb:** Process enumeration stays with the host-initiated Process Manager census (`UI_SNAPSHOT` with `processes:"census-v1"`, `SheepShaver/src/process_census_guest.h`, qualified in `#157` B) so the process list remains witness-grade when properly guarded.
5. **Cooperative trust only:** Classic Mac OS 9 has no process isolation or memory protection. Any running guest binary can invoke `0xfe67` with `[SHEEPSTATION-...]` strings and can forge guest-side replies. Therefore, **guest agent replies are setup/convenience signals only and are never a gate verdict** (the sole repo exception is `[SHEEPSTATION-TESTBENCH]` exit codes under `NS_TESTBENCH=1`, `SheepShaver/src/include/testbench_bridge.h`). Clients confirm effects with host-observed witnesses.
6. **Sealed ROM plan preserved:** No new EmulOp selector is added outside `FE40..FE79`; the agent shares `OP_DEBUG_STR` (`0xfe67`) dispatch in `SheepShaver/src/emul_op.cpp` alongside `[SHEEPSTATION-SETTINGS]`, `[SHEEPSTATION-TESTBENCH]`, `[SHEEPSTATION-POINTER]`, and `[SHEEPSTATION-ACTION]`.

---

## 1. Buffer Write Contract and Chunked `D0`-`D3` Fallback

### 1.1 Why a guest-supplied buffer is used

Existing `0xfe67` protocols (`guest_settings_bridge.h`, `testbench_bridge.h`, `[SHEEPSTATION-POINTER]`) perform zero guest RAM writes and return up to 16 bytes across `D0`-`D3`. An agent verb request needs a verb identifier, a request ID, and structured target parameters (such as an application signature/name or an HFS document path up to 255+ bytes), which exceed 16 bytes per trap.

Having the **guest agent allocate and own the request buffer** keeps address-space ownership on the guest side: the host never selects a guest address, never calls `NewPtr` or Memory Manager traps from `OP_DEBUG_STR`, and never writes outside an explicitly bounded buffer offered by the caller for that exact synchronous trap.

### 1.2 Wire layout over `OP_DEBUG_STR` (`0xfe67`)

The guest agent constructs a 68k Mixed Mode stub identical in calling convention to `gt_emit_guest_tools_installed()` (`SheepShaver/tools/guest-tools-launcher/guest_tools_common.h:392-458`):

- `0xfe67` (`M68K_EMUL_OP_DEBUG_STR`) receives the Pascal string pointer on the 68k stack (`a7 + 4`), validated page-wise by `emul_op.cpp:3557-3566` (`NS_HLE_SITE(EMULOP_STACK)` and `NS_HLE_SITE(DEBUG_STR)`).
- Prefix: `"[SHEEPSTATION-AGENT]"` (20 bytes), dispatched in `emul_op.cpp` before `WarningAlert()` so no agent string can leak to `WarningAlert` even when malformed or refused.
- Register inputs at `0xfe67` entry (preserved/loaded by the 68k stub):
  - `D0`: Protocol magic/version `0x47410100` (`'GA'`, version `1`, `0x00`) for `poll` and `reply` calls (ignored/unused on `nonce` queries, which only read `D0..D3` outputs).
  - `D1`: `guest_buf_ptr` (`uint32_t`, guest logical address of the agent's request/reply buffer). On `reply` with no payload (e.g. `open`, `quit`, `activate`, or error replies), the agent MUST pass `D1 = 0, D2 = 0` so the host skips `VMGB_ACCESS_READ` buffer validation completely.
  - `D2`: `guest_buf_max_len` (`uint32_t`, byte capacity on `poll` in `[64, 2048]`; on `reply`, exact payload length in `[0, 2048]`).
  - `D3`: on `poll`, what the agent supports (see [Capability report](#capability-report-353)); `request_seq` (`uint32_t`) on `reply`.
- Command Pascal string forms (all <= 255 bytes):
  - `"[SHEEPSTATION-AGENT]nonce part=<0|1|2>"` (zero guest RAM writes; returns up to 12 ASCII hex chars per part of the 32-char `NS_GUEST_AGENT_NONCE` in `D1..D3` when `NS_GUEST_AGENT_ARM=1`, else `0`).
  - `"[SHEEPSTATION-AGENT]poll nonce=<32-hex>"`
  - `"[SHEEPSTATION-AGENT]reply seq=<u32> status=<ok|err> oserr=<i16> nonce=<32-hex>"`
  - `more`, `part` and `check`: see [Requests and replies in parts](#requests-and-replies-in-parts-353)

#### Exact `D0..D3` Output Register Contract

Numeric status constants (`NS_GA_RESULT_*` returned in `D0`):

| Constant | Value | Meaning |
|---|---|---|
| `NS_GA_RESULT_IDLE` | `0` | `poll` succeeded; no request pending (`D1=D2=D3=0`). |
| `NS_GA_RESULT_OK` | `1` | On `poll`: request written to `[ptr, ptr + payload_len)` (`D1 = request_seq`, `D2 = payload_len`, `D3 = (verb_id << 16) | flags`). On `reply`: reply accepted (`D1=D2=D3=0`). |
| `NS_GA_RESULT_UNARMED` | `2` | `NS_GUEST_AGENT_ARM != 1` or missing nonce; zero guest RAM written (`D1=D2=D3=0`). |
| `NS_GA_RESULT_BAD_NONCE` | `3` | Armed, but `nonce=` mismatches `NS_GUEST_AGENT_NONCE` (e.g. post-snapshot restore or rogue caller); zero guest RAM written (`D1=D2=D3=0`). Agent re-syncs via `[SHEEPSTATION-AGENT]nonce part=<0|1|2>`. |
| `NS_GA_RESULT_RATE_LIMITED` | `4` | Guest polled faster than `10 ms` or over-rate reply; zero guest RAM written (`D1=D2=D3=0`). |
| `NS_GA_RESULT_INVALID_BUF` | `5` | Invalid `(ptr, max_len)` or VM/bounds/span check failed; zero guest RAM written (`D1=D2=D3=0`). |
| `NS_GA_RESULT_REJECTED` | `6` | Malformed Pascal string, unknown subcommand, or stale/unmatched `reply` `seq` (`D1=D2=D3=0`). |
| `NS_GA_RESULT_STOP` | `7` | On `more`, `part` and `check`: the request was cancelled or its time is up. |

For `"[SHEEPSTATION-AGENT]nonce part=<0|1|2>"`:
- When `NS_GUEST_AGENT_ARM=1` and `part` is `0`, `1`, or `2`: `D0 = 0x47410000u | (part << 8) | chunk_len` (`chunk_len` is `12` for parts `0` and `1`, `8` for part `2` of the 32-hex nonce), and `D1..D3` hold 4 big-endian ASCII bytes per register (matching `ns_testbench_pack_nonce_regs()` in `testbench_bridge.h:69-84`, zero-padded in `D3` for `part=2`).
- When unarmed or `part` is invalid: `D0 = D1 = D2 = D3 = 0`.

#### Fixed-Endian Binary Buffer Payload Format (No Guest JSON Parser)

Retro68 guest C applications in `SheepShaver/tools/guest-tools-launcher/` link only Classic Toolbox libraries (`InterfaceLib`, `AppearanceLib`, `ObjectSupportLib`, `NavigationLib`) and carry no JSON parser. To keep the guest binary small and eliminate string-escape parsing bugs inside Mac OS 9, the **host C++ bridge** parses/validates RPC JSON and packs a fixed big-endian binary request into `[ptr, ptr + payload_len)`, and parses the binary `list Finder windows` reply back into JSON:

- **Host-to-guest request packet (`poll` output, `payload_len <= 2048`):**
  - **Header (16 bytes, big-endian):** `magic: uint32_t` (`0x47415251`, `'GARQ'`), `version: uint16_t` (`1`), `verb_id: uint16_t` (`1=open, 2=quit, 3=activate, 4=list_finder_windows, 5=get_finder_selection (opt-in), 6=read, 7=run_script`), `seq: uint32_t` (equals `D1`), `flags: uint16_t`, `body_len: uint16_t` (`payload_len - 16`, `<= 2032`).
  - **Verb bodies (strings encoded as MacRoman via `guest_settings_bridge.cpp`'s `utf8_to_macroman` table, rejecting control bytes `< 0x20` and `0x7f`):**
    - `verb_id=1` (`open`, `flags=0` app): `creator: uint32_t` (`0` if by name), `name_len: uint8_t` (`0..63`), `name_macroman[name_len]`.
    - `verb_id=1` (`open`, `flags=1` doc): `app_creator: uint32_t` (`0` = Finder `'MACS'`), `app_name_len: uint8_t` (`0..63`), `hfs_path_len: uint8_t` (`1..255`), `app_name_macroman[app_name_len]`, `hfs_path_macroman[hfs_path_len]`.
    - `verb_id=2` (`quit`) / `verb_id=3` (`activate`): `flags=0`, `creator: uint32_t` (`0` if by name), `name_len: uint8_t` (`0..63`), `name_macroman[name_len]`.
    - `verb_id=5` (selection extension) takes no arguments, `flags=0`, `body_len=0`.
    - `verb_id=4` (`list Finder windows`): `flags=0`, `max_windows: uint8_t` (`1..32`), `body_len = 1`.
- **Guest-to-host reply packet (Finder reads, `reply_len <= 2048`):**
  - **Header (8 bytes, big-endian):** `magic: uint32_t` (`0x47415250`, `'GARP'`), `version: uint16_t` (`1`), `count: uint8_t` (`0..32`), `truncated: uint8_t` (`0|1`).
  - **Entries (`count` records, packed sequentially):** `index: int16_t`, `visible: uint8_t`, `bounds_top: int16_t`, `bounds_left: int16_t`, `bounds_bottom: int16_t`, `bounds_right: int16_t`, `name_len: uint8_t` (`0..127`), `name_macroman[name_len]`. Host verifies exact byte exhaustion (`offset == reply_len`) and converts `name_macroman` to UTF-8 via `guest_settings_bridge.cpp`'s `kMacRomanToUnicode` table. If `32` windows would exceed `2048` bytes, the agent stops appending and sets `truncated = 1`.

### 1.3 Buffer bounds, pointer validation, and VM-on page presence

- **Allocator & size limits:**
  - The guest agent allocates a single fixed **2048-byte (`NS_GA_BUF_MAX_LEN = 2048`)** request/reply buffer once at startup, **contained strictly inside one 4 KiB page** (`(ptr & 0xfffu) + max_len <= 0x1000u`, e.g., `NewPtr(4096)` rounded up to a 4 KiB boundary).
  - Host enforces `NS_GA_BUF_MIN_LEN = 64` and `NS_GA_BUF_MAX_LEN = 2048` on `poll` (and `0 <= reply_len <= 2048` on `reply`, skipping buffer checks entirely when `D1 == 0 && D2 == 0`).
- **Zero-fault host validation (reusing `guest_ptr_bounds.h` + `hle_guest_span.h`):**
  1. **Alignment, wrapping, and VM-off bounds (`guest_ptr_bounds.h`):**
     - Check `(ptr & 1u) == 0` and `(ptr & 0xfffu) + max_len <= 0x1000u` (single-page containment).
     - Check 64-bit non-wrapping extent: `(uint64_t)ptr + (uint64_t)max_len <= 0x100000000ULL`.
     - Under `!PagedMmuEnabled()` (VM off), `vm_guest_buffer_policy.h` step 4 (`VMGB_SERVED_FLAT_NO_MMU`) does **not** reject out-of-RAM pointers by itself (`vm_guest_buffer_policy.h:69-71`). Therefore, the bridge calls `guest_ptr_ok_vm(ptr, RAMBase, RAMSize, paged_vm_active, logical_mapped)` and `guest_range_ok_vm(ptr + max_len - 1, RAMBase, RAMSize, paged_vm_active, logical_mapped)` (`SheepShaver/src/guest_ptr_bounds.h:50-61`), where under `!paged_vm_active` they enforce `[0x100, RAMBase + RAMSize)` (rejecting `< 0x100` and past-RAM pointers), and under `paged_vm_active` `logical_mapped` is supplied from a non-faulting MMU translation probe before/alongside `ns_hle_guest_span_access()` so `< 0x100` and unmapped logical addresses are refused cleanly.
     - Explicitly reject overlap with emulator-invented/kernel apertures (`ROMBase..+ROM_AREA_SIZE`, `ns_sheepmem_data_base..+ns_sheepmem_data_size`, `KERNEL_DATA_BASE`, `KERNEL_DATA2_BASE`, and `mmio_bus` ranges).
  2. **Contiguous host-backing & VM-on page-presence check (`hle_guest_span.h` / `vm_guest_buffer.cpp`):**
     - Add `NS_HLE_SITE_GUEST_AGENT_BUF` (append-only) to `enum` in `SheepShaver/src/include/hle_guest_span.h` and `k_site_names[]` in `SheepShaver/src/machine/hle_guest_span.cpp`.
     - Call `ns_hle_guest_span_access(NS_HLE_SITE_GUEST_AGENT_BUF, ptr, max_len, VMGB_ACCESS_WRITE)` (or `VMGB_ACCESS_READ` for `reply` when `D2 > 0`).
     - Under Coherent Memory VM-on (`NS_M18_XLATE=1`), `vm_guest_buffer_host_access_ex()` runs:
       - Refusal checks for `len == 0`, 32-bit wrap, `is_mmio()` endpoints, and `VMGB_REFUSED_ROM_WRITE` (`vm_guest_buffer.cpp:609-612`).
       - `vmgb_hle_span_precheck` (`ns_xlate_vmgb_precheck` in `ppc-execute.cpp:8999-9035`) / `translate_span()` verifying `MSR[DR] == 1`, active BAT/HTAB translation on the page (`VMGB_REFUSED_NO_TRANSLATION` if paged out), physical contiguity (`VMGB_REFUSED_DISCONTIGUOUS`), and physical backing inside `[RAMBase, RAMBase + RAMSize)` (`VMGB_REFUSED_PHYS_UNBACKED`).
       - **Paging under Mac OS 9 Virtual Memory:** If the guest buffer's page is currently paged out to the VM backing file, `ns_xlate_vmgb_precheck()` / `translate_span()` finds no present translation and returns `NULL` (`VMGB_REFUSED_NO_TRANSLATION`). The host **never touches guest memory and never takes a SIGSEGV**.
     - **Important existing `VMGB_ACCESS_WRITE` gap (`vm_guest_buffer.cpp:495-507, 602-618` and `ppc-execute.cpp:8810-8852, 9021`):**
       - Today, `vm_guest_buffer_host_access_ex()` checks `ROMBase` overlap for `VMGB_ACCESS_WRITE` (`:609-612`), then delegates to `vm_guest_buffer_host_ex()`, which does **not** forward `VMGB_ACCESS_WRITE`: `ns_xlate_vmgb_precheck()` calls `guest_xlate_hle_resolve(addr, false, ...)` (`write = false`), and `vm_do_get_real_address_width()` / `vm_do_get_real_address_intent(..., NS_XL_HLE_UNKNOWN)` do not enforce `PP` or mark guest PTE `C=1` (dirty). (Reading or `HoldMemory()` alone would leave `C=0`, allowing the Mac OS 9 VM pager to discard host-written bytes on eviction!)
       - **Mandatory guest write-touch rule:** Immediately before **every** `0xfe67` `poll` trap, the guest agent MUST execute an unconditional **guest write store** into the single-page buffer (`*(volatile uint32_t *)ptr = 0` and touch the tail word `*(volatile uint32_t *)(ptr + max_len - 4) = 0`). In PPC user mode, that store faults in any paged-out page (`DSI`), verifies guest `PP` writability natively, and sets `R=1, C=1` in the guest's `FlatPageList`/HTAB PTE **before** `0xfe67` enters the host. (`HoldMemory()` or a read-only touch is NOT sufficient as a standalone alternative.)
       - **C2 host defense-in-depth:** In Wave 4 C2 (`#159`), extend `vm_guest_buffer_host_access_ex()` / `ns_xlate_vmgb_precheck()` to propagate `NS_XL_HLE_WRITE` (`write = true`) when `VMGB_ACCESS_WRITE` is passed, checking `PP` writability and setting `C=1` on the host side as well.

### 1.4 Host failure handling when validation fails

If **any** check above fails (unaligned `ptr`, `max_len` out of `[64, 2048]`, `guest_range_ok_vm == false`, aperture overlap, or `ns_hle_guest_span_access(...) == NULL`):

- The host writes **zero bytes** to guest memory.
- The pending RPC request stays queued (or transitions to `refused` / `agent-busy` depending on failure class: a non-resident page due to transient VM paging leaves the request pending for the next poll after guest page-in; an invalid/out-of-bounds `(ptr, max_len)` returns `D0 = NS_GA_RESULT_INVALID_BUF`, leaves the RPC request unconsumed until timeout or fails it closed as `refused`, and increments a bounded `[GUEST-AGENT]` diagnostic counter without crashing).

### 1.5 Chunked `D0`-`D3` fallback specification (if buffer write is rejected)

If maintainer review or future policy rejects **all** host writes to guest RAM on `0xfe67`, the exact fallback transfers the identical fixed-endian binary request packet (§1.2) exclusively through 68k registers `D0`-`D3` (mirroring `ns_guest_settings_read_name_chunk` in `guest_settings_bridge.cpp:526-557` and `ns_testbench_pack_nonce_regs` in `testbench_bridge.h:69-84`):

- **Guest poll command:**
  `"[SHEEPSTATION-AGENT]poll-chunk seq=<u32> chunk=<0..64> nonce=<32-hex>"`
  (Pass `seq=0, chunk=0` when idle to check whether a new request is pending; `D1=D2=0`.)
- **Register layout returned in `D0`-`D3` (zero guest RAM writes):**
  - `D0`: `[31:24] = 0x47 ('G')`, `[23:16] = 0x02 (chunked proto v2)`, `[15:8] = status` (`0 = idle`, `1 = chunk_ok`, `2 = unarmed`, `3 = bad_nonce`, `4 = rate_limited`, `5 = stale_seq`, `6 = rejected`), `[7:0] = chunk_index (0..64)`.
  - For `chunk == 0` when `status == 1` (request pending): `D1 = request_seq`, `D2 = (total_bytes << 16) | crc16` (`total_bytes <= 768`, CRC-16/CCITT over the binary request packet), `D3 = (verb_id << 16) | total_chunks` (`1 <= total_chunks <= 64`).
  - For `chunk == k` (`1 <= k <= total_chunks`): `D0 = 0x47020100u | k`, `D1` = bytes `0..3` big-endian, `D2` = bytes `4..7` big-endian, `D3` = bytes `8..11` big-endian (zero-padded at tail).
  - **Integrity & concurrency:** If `request_seq` changes or cancels mid-transfer, `D0` reports `status = 5 (stale_seq)` so the agent discards partial chunks cleanly. The agent verifies `crc16` across `total_bytes` before executing.
- **Guest-to-host replies in fallback mode:** Small fixed replies (`open`, `quit`, `activate`, errors) carry `D1 = 0, D2 = 0` in the existing Pascal string `"[SHEEPSTATION-AGENT]reply seq=<u32> status=<ok|err> oserr=<i16> nonce=<32-hex>"`. Larger replies (`list Finder windows`) stream guest-to-host via consecutive `"[SHEEPSTATION-AGENT]reply-chunk seq=<u32> idx=<k> total=<n> data=<hex> nonce=<32-hex>"` Pascal strings (each <= 255 bytes, zero host reads of guest pointers needed).
- **Latency cost:** A typical 64-byte verb request takes 7 synchronous `0xfe67` calls (a 256-byte request takes 23 calls) inside one `WaitNextEvent` turn (~<1 ms total inside one idle slice, no extra `WaitNextEvent` tick needed between chunks).

---

## 2. Start-up, Install/Removal, Host Guard, Restart, and Hibernate/Snapshot

### 2.1 Background-only application (`'APPL'`, `onlyBackground`)

- **Binary format:** PowerPC CFM application (`add_application(SheepStationAgent ... TYPE APPL CREATOR NSGA)` in `SheepShaver/tools/guest-tools-launcher/CMakeLists.txt`), built with Retro68 inside the pinned Guest Tools build.
- **`'SIZE'` resource (`-1`):** Set **`onlyBackground`** (instead of `backgroundAndForeground` used by `sheepstation_dock.r` in [SheepStation-Apps](https://github.com/khawkins98/SheepStation-Apps) and `sheepstation_settings.r`), along with `acceptSuspendResumeEvents`, `canBackground`, `is32BitCompatible`, `isHighLevelEventAware`, `onlyLocalHLEvents`, and a compact partition (`384 * 1024` preferred / `256 * 1024` minimum).
  - In Classic Mac OS 9, `onlyBackground` in `'SIZE'` (`LSBGOnly` equivalent for Classic Process Manager) keeps the process out of the Application Switcher menu, gives it no menu bar or windows, and lets it receive Apple Event replies and call `WaitNextEvent()` cleanly in the background.
- **Single-instance guard:** At launch, the agent checks `GetNextProcess` / `GetProcessInformation` strictly for another running process with its dedicated creator code **`'NSGA'`** (`processSignature == 'NSGA'`) and exits quietly if already running. Using dedicated creator `'NSGA'` (rather than sharing `'NSGT'`) ensures single-instance checks never collide with `Setup Guest Tools`, `SheepStation Dock`, `SheepStation Settings`, or the `"Setup Agent"` installer app (`'NSGT'`).

### 2.2 `'SHST'` / `'Baah'` host guard (`gt_host_guard.h`)

- Before installing any memory buffer or issuing any `0xfe67` call, `main()` checks `gt_host_present()` (`SheepShaver/tools/guest-tools-launcher/gt_host_guard.h:31-35`), which reads `0x2860` (`'SHST'`) and `0x2864` (`'Baah'`).
- **Behavior when absent (real Mac, QEMU, DingusPPC, stock SheepShaver):** The agent exits immediately and silently (`ExitToShell()`), issuing **no** `0xfe67` F-line trap and **no** `DebugStr` (preventing `dsLineFErr` error 10 or debug break).
- **Note on early boot timing:** `ns_publish_guest_host_signatures()` (`SheepShaver/src/emul_op.cpp:1196-1257`) publishes `'SHST'`/`'Baah'` once `SysVersion` (`0x015a`) is initialized, well before Finder and `Startup Items` run.

### 2.3 Start-up, installation, and removal paths

- **Start-up mechanism (`Startup Items`):**
  - Classic Mac OS 9 launches items placed inside `System Folder:Startup Items` (`FindFolder(kOnSystemDisk, kStartupFolderType, ...)`).
  - Consistent with SheepStation Dock (`guest-tools/sheepstation_dock.c` in SheepStation-Apps), installing the agent places either an alias (created via `NewAlias` / Finder alias file pointing to a permanent copy in `System Folder:Application Support:SheepStation:` or `Applications (Mac OS 9):SheepStation:`, or direct self-copy in `Startup Items` using `copy_self_to_folder(kStartupFolderType)` + `FlushVol`). Using an alias in `Startup Items` pointing to `System Folder:Application Support:SheepStation:SheepStation Agent` (or direct self-copy into `Startup Items` as `SheepStation Dock` does) ensures Finder launches it automatically after extensions load and Finder reaches desktop. Direct self-copy into `Startup Items` (matching `sheepstation_dock.c`) avoids broken aliases if the user moves an Applications folder; both paths are clean and standard, and `Startup Items` self-copy with `FSpDelete` removal is already proven in `sheepstation_dock.c`.
- **Guest Tools manifest (`SheepShaver/tools/guest-tools/guest-tools.json`):**
  - Bump `disc_version` from `13` to `14`.
  - Add component `id: "guest-agent"`, `name: "SheepStation Agent"`, `wizard_default: false` (explicitly **unchecked by default** in Setup Guest Tools, matching `desktop-setup` / `sheepstation-dock`), and exclude it from routine Guest Tools update auto-install prompts (add `"guest-agent"` alongside `"hosted-opengl"` in `OPT_IN_ONLY_COMPONENTS` in `SheepStation/core/src/guest_tools.rs:64`).
  - Provide an installer/uninstaller GUI app `"Setup Agent"` (creator `'NSGT'`, pattern: `setup_pointer.c` / `setup_hibernate.c`) with explicit `"Install"` and `"Remove"` actions (using `gt_extension_changed()` / `gt_defer_restart()` from `restart_request.h`, or launching immediately if installed live), plus a `Read Me` (`read-me.txt`) explaining what it does and how to remove it (drag `"SheepStation Agent"` out of `System Folder:Startup Items` or click `"Remove"` in `"Setup Agent"`).
  - **Benchmark / timing profile rule (`#159` AC #6):** Benchmark and timing profiles in `SheepShaver/tools/boot-profiles/` must **never** pre-install or mount this component onto test media.

### 2.4 Behavior across Restart, Hibernate, and Snapshot Restore

- **Warm or cold Guest Restart (`Special -> Restart` / same-PID Restart):**
  - Mac OS 9 quits all running background apps (including `SheepStation Agent`) during Shutdown/Restart, resets guest RAM, and re-launches `SheepStation Agent` from `Startup Items` on the next boot.
  - On the host side, `EmulOpResetGuestServices()` (`SheepShaver/src/emul_op.cpp:427-449`) calls `ns_guest_agent_reset()`: clears any in-flight mailbox request (returning `stale-session` to any waiting RPC caller), clears rate-limiter timestamps, resets `agent_present = false`, and **retains** the launch-session `NS_GUEST_AGENT_ARM` / `NS_GUEST_AGENT_NONCE` (since same-PID Restart keeps the same VM session; or rotates if `main.rs` / `supervisor.rs` relaunches). Wait-for-agent polls return `agent-absent` until the new generation's agent starts up and sends its first `poll`.
- **Hibernate (`0xfe7f` / `hibernate_requested`) and Snapshot Restore (`RPC_METHOD_SAVE_SNAPSHOT` / `RPC_METHOD_GET_SNAPSHOT_STATUS`):**
  - During Hibernate or VM snapshot save, guest RAM (including the running agent's `WaitNextEvent` stack, buffer pointer, and last `seq`) is frozen and saved to disk.
  - When restored later (possibly in a new host PID with a **new** 32-hex `NS_GUEST_AGENT_NONCE`), the agent cannot keep a stale pre-snapshot nonce hardcoded forever, yet an unarmed session must never reveal a nonce:
    1. **Chunked nonce resync (`[SHEEPSTATION-AGENT]nonce part=<0|1|2>`):** Because `ns_testbench_pack_nonce_regs()` (`SheepShaver/src/include/testbench_bridge.h:29, 70-84`) enforces `NS_TB_NONCE_REG_MAX_LEN = 12u` and zeroes `out_regs[0..3]` for `len > 12`, the full 128-bit (`32`-hex) `NS_GUEST_AGENT_NONCE` is read across 3 zero-RAM register calls (`part=0` bytes `0..11`, `part=1` bytes `12..23`, `part=2` bytes `24..31`). On startup, and whenever a `poll` returns `NS_GA_RESULT_BAD_NONCE (3)` after a snapshot restore, the agent queries `part=0..2`; if `NS_GUEST_AGENT_ARM != 1`, all three calls return `0` (`refused`) without revealing anything.
    2. **Epoch / sequence fencing across snapshot restore:** Host bridge tracks a monotonic `host_epoch` (random 32-bit epoch generated at host process start and bumped on `ss_vm_snapshot_restore_status` completion) and `request_seq` starting from a fresh counter. Any guest `reply` whose `seq` does not match the currently active `in_flight_seq` (for example, a pre-snapshot `reply` arriving right after restore) is discarded cleanly as `NS_GA_RESULT_REJECTED (6)` without completing any new request.
    3. **In-flight RPC during snapshot save:** Before `ss_vm_snapshot_save()` quiesces the guest, any pending agent RPC is either drained or ended with `interrupted` / `timeout` so no pre-snapshot RPC blocks indefinitely across save/restore.

---

## 3. Poll Cadence Tied to Idle and Idle Cost Measurement Plan

### 3.1 Poll cadence tied to Mac OS 9 `WaitNextEvent` idle

The agent runs a cooperative `WaitNextEvent(everyEvent, &ev, sleepTicks, NULL)` loop:

- **Steady-state idle cadence (`kIdleSleepTicks = 15`, ~250 ms = 4 Hz):**
  - When no request was received on the previous poll, the agent passes `sleepTicks = 15` (250 ms at 60 Hz `Ticks`) to `WaitNextEvent()`.
  - Because `WaitNextEvent` yields the CPU immediately to the Process Manager and Finder/foreground apps, Mac OS 9 spends almost zero guest CPU scheduling a background-only process at 4 Hz, and `SynchIdleTime` (`OP_IDLE_TIME`) still triggers `idle_wait()` (`emul_op.cpp:2999-3020`).
- **Active-burst cadence (`kActiveSleepTicks = 2`, ~33 ms):**
  - When a poll returns a request, the agent executes the verb, sends the reply, and sets a 2-second burst window using `sleepTicks = 2` (~33 ms) so multi-step client workflows (e.g., `activate` then `open`) feel responsive without waiting 250 ms per step, decaying back to `15` ticks once idle.
- **Host-side wake:** When `RPC_METHOD_GUEST_AGENT_REQUEST` queues a request in the host mailbox, the RPC handler calls `idle_resume()` (just like `ns_ui_snapshot_wake_cpu()` in `rpc_server.cpp:1668-1674`) so if the emulator thread is sleeping in `idle_wait()`, it wakes immediately to deliver the request on the agent's next `WaitNextEvent` wake.
- **Latency bound:** Worst-case pickup latency at cold idle is <= 250 ms (average ~125 ms); during an active burst <= 33 ms.

### 3.2 Idle cost measurement plan (no request pending)

Before C2 (`#159`) merges, idle cost with the agent installed and armed (and zero requests pending) MUST be measured on the supported arm (**Mac OS 9.2.2 x `v02.28` x Coherent Memory default VM policy x named private installed disk**) in an A/B comparison:

1. **Arms (same machine, same private disk clone, `n >= 3` runs per arm under `ns-host-lease exclusive`):**
   - **Control A:** Agent **not installed** (baseline 9.2.2 desktop).
   - **Treatment B:** Agent **installed in `Startup Items` and armed (`NS_GUEST_AGENT_ARM=1`)**, idle at Finder desktop for 60 seconds after `[READY]`, zero RPC requests sent.
2. **Metrics captured (all host-observed):**
   - Boot-to-`[READY]` cost via `NS_READY_CPU=1` (`[READY-CPU]` `cpu_s`, `wall_s`; `[READY-INSN]` `instructions`, `cycles` via `proc_pid_rusage`), plus **`ss-fastpath.py` state** and the **3-part boot verdict line (`top-level verdict`, `shutdown=...`, `dserr=...` / `[$AF0]`)**.
   - Post-`[READY]` 60 s idle window: host process CPU utilization (`getrusage` delta `cpu_s / 60s`), `proc_pid_rusage` retired instructions/sec, and `idlestat` sleep ratio (`emul_op.cpp` `OP_IDLE_TIME` `idle_wait()` count / total calls).
3. **Pass criteria to state in `#159`:**
   - Measure and report exact deltas (idle CPU %, instructions/s delta, boot-to-READY delta) along with `ss-fastpath.py` state and the 3-part boot verdict line (`top-level verdict`, `shutdown=...`, `dserr=...` / `[$AF0]`) in receipts. Target: < 1% additional host CPU at idle and negligible boot-to-`[READY]` delta; if 4 Hz exceeds 1% idle overhead, widen `kIdleSleepTicks` to `30` (500 ms = 2 Hz) and re-measure.

---

## 4. Arming Model

### 4.1 Per-Mac setting + per-session CSPRNG nonce

The host-side agent bridge is **default OFF** at both compile-time configuration defaults and runtime policy:

1. **Per-Mac setting (`VmProfile` in `SheepStation/core/src/vm.rs`):**
   - `allow_mcp_automation: bool` (`#[serde(default, skip_serializing_if = "is_false")]`), `false` by default on fresh installs and upgraded profiles.
   - Controlled exclusively in **Mac Settings** (`"Allow automation (MCP)"` switch).
2. **Per-session CSPRNG nonce (current `main.rs` / planned `supervisor.rs` post-`#98` 4D -> `SheepShaver` launch contract):**
   - When launching a Mac with `allow_mcp_automation == true`, `SheepStation` generates a fresh 128-bit (32 lowercase hex chars) CSPRNG nonce via OS entropy (`getrandom` / `SecRandomCopyBytes` / `/dev/urandom`) and passes `NS_GUEST_AGENT_ARM=1` and `NS_GUEST_AGENT_NONCE=<32-hex>` in the child `SheepShaver` launch environment (and records both in immutable `MachineConfig` at startup).
   - When `allow_mcp_automation == false`, `SheepStation` **scrubs** `NS_GUEST_AGENT_ARM` and `NS_GUEST_AGENT_NONCE` (same scrubbing pattern as `scrub_console_transport_env` in `main.rs:622-633`) and keeps them rejected in `validate_newworld_env_vars` (`LAUNCHER_OWNED`).
   - Note: `NS_GUEST_AGENT_ARM` / `NS_GUEST_AGENT_NONCE` stay compiled into release builds (`NS_ENABLE_DIAGNOSTICS=0` does **not** strip `guest_agent_bridge` or `RPC_METHOD_GUEST_AGENT_REQUEST`, per `#154` and `#159`) so opt-in automation works in `SheepStation.app`.
   - **Threat boundary of `NS_GUEST_AGENT_NONCE`:** `NS_GUEST_AGENT_NONCE` is strictly a **session and snapshot-restore freshness fence, NOT intra-guest process isolation**. Because Classic Mac OS 9 has no process isolation or memory protection and §2.4 allows any running guest process to query `[SHEEPSTATION-AGENT]nonce part=<0|1|2>` while the session is armed (`NS_GUEST_AGENT_ARM=1`), the nonce fences stale pre-snapshot or cross-session callers rather than isolating one guest binary from another.

### 4.2 Unarmed behavior

- **If `NS_GUEST_AGENT_ARM != 1` or `NS_GUEST_AGENT_NONCE` is empty/invalid:**
  - Any `RPC_METHOD_GUEST_AGENT_REQUEST` (75) call from an RPC client returns immediately with outcome `"refused"` (`reason: "agent-unarmed"`), without queueing anything to the guest.
  - Any `[SHEEPSTATION-AGENT]nonce part=<0|1|2>` call from the guest returns `D0..D3 = 0` (`refused`).
  - Any `[SHEEPSTATION-AGENT]poll` or `reply` call from the guest returns `D0 = NS_GA_RESULT_UNARMED` (`2`), writes **zero** bytes to guest RAM, and emits no RPC events.
- **If armed (`NS_GUEST_AGENT_ARM == 1`), but guest sends wrong/missing nonce:**
  - Host returns `D0 = NS_GA_RESULT_BAD_NONCE` (`3`), writes zero bytes to guest RAM, and increments a bounded refusal counter (rate-limited logging).

### 4.3 How a test harness arms it

- E2E / integration harnesses (never benchmark or timing profiles) arm the channel explicitly per launch by passing `NS_GUEST_AGENT_ARM=1` and a freshly generated `NS_GUEST_AGENT_NONCE=<nonce>` when constructing the `GuestSession` / `SlotRunner`, and verifying the `NS_CONSOLE_OWNER_PID` matches the harness PID.
- Direct `sheep boot` / `ss-slot-boot.sh` users must pass both `--env NS_GUEST_AGENT_ARM=1 --env NS_GUEST_AGENT_NONCE=<nonce>` explicitly on a private non-benchmark disk; no boot profile sets it by default.

---

## 5. Verb Allowlist v1

v1 has the first four verbs below. #353 adds `read`. Unknown verbs, extra/unknown JSON fields, embedded NULs, or oversized arguments are rejected fail-closed (`refused`) on **both** the host bridge (before queueing to the guest) and inside the guest agent (before invoking any Toolbox/Apple Event API).

| Verb | Allowed arguments | Allowed targets | Explicit refusals |
|---|---|---|---|
| `open` | `{ "kind": "app", "name"?: string, "creator"?: 4-char OSType }` OR `{ "kind": "doc", "hfs_path": string, "app_name"?: string, "app_creator"?: 4-char OSType }` | **App:** launch/open an `'APPL'` resolved via Desktop DB / catalog search or `Startup HD:Applications (Mac OS 9):...` (`LaunchApplication`). **Doc:** open an existing HFS file path (`FSMakeFSSpec`, length <= 255, must contain `:` and no `\0`) in Finder (`open_doc_explicit_timeout` brings the Finder to the front before the request, not after, so that the app it starts ends up in front; the Finder also stays there if it reports an error) or a specified app (`gt_open_document_in_app` in `guest_tools_common.h:296-339`). | Refuses host filesystem paths (anything starting with `/`), raw Apple Event descriptors, arbitrary scripts/applescript, `'INIT'`/`'cdev'`/`'DRVR'` raw execution, or paths > 255 bytes. |
| `quit` | `{ "name"?: string, "creator"?: 4-char OSType }` (at least one required) | Running non-system user application (`ProcessSerialNumber` matched via `GetNextProcess` / `GetProcessInformation`), sent standard `kCoreEventClass / kAEQuitApplication` (`'aevt'`/`'quit'`) via `AESend` with `kAEWaitReply` and an explicit `120`-tick (`2 s`) bounded timeout (never `kAEDefaultTimeout`). | **Refuses** quitting Finder (`'MACS'`), refusing `kCurrentProcess` (the agent itself), refusing `'System'` / kernel pseudo-processes, refusing `processModeOnlyBackground` system daemons (except explicit user background apps if not protected), and refusing force-kill (`ExitToShell` on another process). If a dirty-document "Save changes?" modal sheet/dialog blocks quit beyond `120` ticks, `AESend` returns `errAETimeout` (`-1712`), surfaced cleanly as `guest-error(-1712)`; callers should inspect `UI_SNAPSHOT` for modal dialogs. |
| `activate` | `{ "name"?: string, "creator"?: 4-char OSType }` | Any running visible process (`GetNextProcess` / `GetProcessInformation`) brought to front via `SetFrontProcess(&psn)`. (`'MACS'` Finder IS allowed for `activate`.) | Refuses background-only (`modeOnlyBackground`) processes that have no foreground UI, and refuses non-running targets (`guest-error(-600)` / `procNotFound`). |
| `list Finder windows` | `{}` (empty object, max_windows capped at `32`) | Queries **Finder (`'MACS'`)** via standard Apple Event Core Suite (`kAECoreSuite / kAEGetData` for `cWindow` properties: `pName`, `pIndex`, `pBounds`, `pVisible`, or target folder `FSSpec` name) with `kAEWaitReply` and an explicit `120`-tick (`2 s`) timeout (never `kAEDefaultTimeout`). Returns bounded array (<= 32 windows, title <= 127 UTF-8 bytes) with zero host paths. | Refuses querying non-Finder applications, refuses reading file contents, refuses AppleScript `do script`, and refuses unbounded lists (truncates cleanly at 32 with `"truncated": true`). |
| `read` (#353) | `{ "path": string, "fork"?: "data" \| "resource", "offset"?: int, "limit"?: int }` | A folder or file on a local HFS or HFS Plus disk, System Folder included. See [Reading folders and files](#reading-folders-and-files-353). | Refuses Shared Folders, file servers and other formats by file system, whatever the disk is called (-123). Never follows an alias. |
| `run_script` (#353) | `{ "script": string }` (`<= 16,384` MacRoman bytes, `timeout_ms` `100`..`30,000`, default `10,000`) | Compiles and executes AppleScript inside the resident agent's Process Manager context (OSA / AppleScript component) under a shared deadline (`check` every <= 250 ms) and returns structured `NSGS` stages (`ok`, `compile`, `run`, `display`). Result capped at 32 KiB. | Refuses empty/NUL/non-MacRoman scripts, refuses while a writable Shared Folder (ExtFS root) is mounted, and stops on cancel/deadline expiry (`-128`). `the clipboard` fails cleanly with `-619` (`onlyBackground` agent). |

**Mandatory `AESend` timeout rule (`AppleEvents.h`):** Never pass `kAEDefaultTimeout` (`-1`) on any `AESend` call. In Classic Mac OS 9 `AppleEvents.h`, `kAEDefaultTimeout` is 60 seconds (`3600` ticks), not ~2 s, which would wedge the single-threaded agent for a full minute whenever a target app shows a modal dialog (such as an unsaved-document "Save changes?" sheet during `quit`). Every `AESend` call MUST pass an explicit tick count of **`120` ticks (`2 s`)**. On `quit` (`kAEQuitApplication`), using `kAEWaitReply` with `120` ticks guarantees dirty-document modal sheets return `guest-error(-1712)` (`errAETimeout`) cleanly instead of hanging, directing callers to inspect `UI_SNAPSHOT` for modal dialogs (and confirm process exit via `processes:"census-v1"`).

**Explicitly excluded from v1:** `list processes` (owned by `#157` Process Manager census), raw `AESend` passthrough, file write/copy/delete, Shutdown/Restart verbs (handled by host lifecycle / `OP_POWEROFF` / MCP lifecycle tools). `#353` added `read` and `run_script`; writing, copying, and deleting files, plus raw `AESend` passthrough, remain excluded.

---

### Capability report (#353)

With each poll the agent says which verbs it has, in `D3`:

| `D3` on `poll` | Agent | Verbs |
|---|---|---|
| `0` | Guest Tools 14 to 16 | `1` to `4`, assumed |
| `0x53454c31` (`SEL1`) | Finder selection builds before #353 | `1` to `5`, assumed |
| `0x43000000` plus bits 1 to 23 | Guest Tools 17 (`0x4300005e`) / `#353` scripts (`0x430000de`) | verb `n` if bit `n` is set |

- **An old agent** keeps working. The engine never sends it a verb it does not have, because the
  answer would be `paramErr` (-50), which the Finder also returns for other reasons. The caller gets
  `refused` with `agent-outdated`, and MCP turns that into "Update Guest Tools". The check uses the
  poll that would take the request, not an earlier one.
- **A new agent on an old engine:** RC4 rejects this `D3` before it touches the buffer or mailbox. The
  agent then polls again at once with `D3 = 0`.
- **A newer agent on this engine:** unknown bits are ignored.
- **Asking:** the verb `agent_info` returns `{"reported": bool, "verbs": [...]}` from the last poll.
  The engine answers it, so nothing reaches the guest and it takes no rate-limit token. MCP shows it
  in `get_vm_status` with `include: ["guest_agent"]`.

This is the agent's own word, like its replies. It is never a gate verdict.

Seen in a live Mac OS 9.2.2 guest on 2026-12-30: `get_vm_status` said `absent`, then `outdated` with the
RC4 agent, whose four verbs still worked, then `current` after **Setup Agent > Update**. The new agent
under a released RC4 app has not been tried; only RC4's engine source was tested, offline.

### Requests and replies in parts (#353)

Verbs `1` to `5` fit in one buffer each way. Later verbs can send and return more, and can be stopped.
Having the capability bit of such a verb means the agent also knows these calls.

- **Request.** `poll` delivers the usual packet. Its body starts with the total length of the content
  (`uint32_t`), then the first bytes of it. The agent fetches the rest with
  `more seq=<u32> off=<u32> nonce=<32-hex>` and its buffer; the engine copies what fits and answers with
  `D1` = offset, `D2` = length. Asking twice is harmless.
- **Reply.** `part seq=<u32> off=<u32> nonce=<32-hex>` hands over the next `D2` bytes of the buffer, in
  order. The final `reply` has `D1 = 0` and repeats the total length in `D2`. Until then the caller sees
  nothing. A gap, an overlap, a repeat, more than 65,600 bytes or a different total ends the request with
  `refused`, and an error `reply` drops the parts.
- **`check seq=<u32> nonce=<32-hex>`** asks whether to go on, at least every 250 ms during long work.
  `D1` is the time left in ms.
- **Stop.** Any answer other than `NS_GA_RESULT_OK` to these calls means stop: cancelled, out of time, a
  new session after a restart or snapshot restore, or a request that is no longer active. The agent then
  replies with -128 (`userCanceledErr`).
- **Cancel.** The host verb `cancel` with `args.request`, the nonce of the request to stop, goes over a
  second connection. The engine answers it, without a rate-limit token and also while all its agent
  workers are busy. `found: false` means that request is not waiting or running, perhaps not yet.
- **Time limit.** The engine alone keeps the time. After the limit or a cancel it waits 3 s
  (`NS_GA_STOP_GRACE_MS`) for the agent to confirm that it stopped.
- **`started` and `stopped`** are in every answer. `started: false` means the guest never took the request.
  `stopped: false` means it may still be running. Then, also for verbs `1` to `5`, new requests get
  `agent-busy` until the agent polls: it runs one request at a time, so a poll proves the old one is over.
- **A lost agent.** If nothing is heard from the agent for 15 s after that (`NS_GA_LOST_MS`), the answer
  becomes `agent-absent`, saying that it stopped responding and how to start it again. New requests stay
  refused. `agent_info` gives the same answer at every moment. `more`, `part`, `check` and a late
  reply count as signs of life.
- **`interrupted`** means the request ended early but the Mac session goes on: the agent polled without
  replying, or the Mac was being saved or hibernated. `stale-session` is only for a restart or a restore.
- **Text.** Only the field `text` may hold tabs and line breaks. LF and CRLF become CR in the guest, and CR
  and CRLF become LF on the way out. A character Mac Roman lacks is refused.

`test_work` (verb `23`) waits and returns text or a pattern, to test all this. The engine knows it, but only
an agent built with `NS_GUEST_AGENT_TEST_VERB=ON` runs it. That build contains a marker, and
`make-guest-tools-disc.py` refuses any program with it, for development discs too.

### Reading folders and files (#353)

`read` is verb `6`. It only reads: the agent opens files with read permission and never writes to the disk.

- **Request.** `flags` is the fork: `0` data, `1` resource. After the total length: `offset` and `limit`
  (`uint32_t` each), `path_len: uint8_t` and the path in Mac Roman. `limit` counts bytes (16,384 by default,
  65,536 at most) or folder entries (200 at most).
- **Which disks.** The agent finds the mounted disk with that name, ignoring case. It must have file system ID 0, an HFS
  or HFS Plus signature and no server address. Otherwise the answer is -123 (`wrgVolTypErr`). A disk that is
  ejected but still on the desktop has no drive and gets -53 (`volOffLinErr`): touching it would make
  Mac OS ask for the disk, and that alert stops the whole Mac. `open` answers the same for an item on such a
  disk, whatever kind of disk it is, and its search for an application passes over them. The rest of
  the path is looked up on that disk only.
- **Reply header (24 bytes).** `kind: uint8_t` (`1` folder, `2` file), `alias: uint8_t`, two zero bytes,
  then `uint32_t` each: type, creator, data size (or the number of items in a folder), resource size, modified.
- **After the header.** For a file, the bytes asked for. For a folder, one record per item:
  `kind: uint8_t` (`0` file, `1` folder, `2` alias), `name_len: uint8_t`, `uint32_t` each for type, creator,
  data size, resource size and modified, then the name.
- **Too large to page.** The File Manager numbers folder items up to 32,767, and file positions are signed
  32-bit numbers. A page that ends there with more to come has `eof: false`, `next_offset: null` and
  `truncated: "too-large-to-page"`.
- **Checked by the engine.** Kind, lengths, counts and names must fit the request exactly, or the caller gets
  `refused` and nothing from the reply.
- **Text.** The data fork comes back as `text` if it holds only printable Mac Roman, tabs and line
  breaks, otherwise as `data_base64`. This is decided for each page, so a file can mix both. In `text`,
  CR and CRLF both become LF, so it does not show which one the file has. With `args.encoding: "base64"` text
  comes as `data_base64` too. The engine handles this; the agent is not told.
- **Changes.** `modified` has a resolution of one second, and may not move while an application still has the file open.
  The agent compares date and sizes before and after each page, and answers -47 (`fBsyErr`) if they differ.

### Optional Finder selection diagnostics (#289)

Only a guest compiled with `NS_FINDER_SELECTION_SPIKE=ON` reports
verb 5 in poll D3. The host checks the actual poll delivering the request.
A standard agent receives no packet for verb 5 and the caller receives
`refused` with `selection-unsupported`. A legacy host rejects the extended
poll before delivery, so the guest falls back to the ordinary poll. No
capability is cached over restart or restore. There is no new MCP permission.

One noninteractive Finder selection Apple event returns aliases. The guest
coerces each to an FSSpec. The GARP header carries emitted count and truncation.
Each of at most 32 entries contains signed big-endian volume (16 bits), parent
ID (32 bits) and a Pascal MacRoman name (1 to 63 bytes). The packet is capped
at 2048 bytes. Compare all three fields only during this mount. A folder or
volume can itself be selected. A name match says nothing about the active
window, selection highlight, input delivery or whether a child will open.

Python callers use `rpc.guest_agent_get_finder_selection()`. Rust callers send
`GuestAgentRequest::get_finder_selection(nonce)` with a fresh caller nonce
and decode via `reply.finder_selection(nonce)`. Retain the envelope for raw
errors. Both clients require a matching nonce. Only complete success with zero
entries means empty. A truncated reply is partial even at count zero. A guest
error (including -50), refusal, timeout, absent agent, malformed response or
stale session leaves selection unknown. Transport and decoding errors propagate.
Never retry by activating Finder. Restrict this read to explicit diagnostics
because Finder activity during background queries may affect the experiment.
Directory enumeration and application-specific queries would expose additional
guest data without establishing which window receives input and are omitted.

## 6. Failure Vocabulary

`RPC_METHOD_GUEST_AGENT_REQUEST` (method ID `75`, reserved in `shared/Unix/rpc.h`) accepts a JSON request `{"nonce": "<rpc_nonce>", "verb": "...", "args": {...}, "timeout_ms": <u32>}` and always returns a structured JSON reply (plus `"trust": "guest-cooperative"`, `"started": bool`, `"stopped": bool`, and echoed `"nonce"`):

```json
{
  "ok": false,
  "trust": "guest-cooperative",
  "nonce": "...",
  "outcome": "agent-absent",
  "os_err": null,
  "result": null,
  "detail": "no guest agent poll observed in current boot generation"
}
```

Defined `outcome` values (exhaustive for v1):

| Outcome | Meaning & exact trigger condition |
|---|---|
| `ok` | Verb executed and agent returned `os_err == 0` (`noErr`) with valid matching `seq` and `nonce`. |
| `refused` | Host-side policy/validation refusal: `NS_GUEST_AGENT_ARM != 1` (`agent-unarmed`), unauthorized RPC peer (`NS_CONSOLE_OWNER_PID` mismatch), unlisted verb, disallowed target (e.g. `quit` Finder `'MACS'`), a verb the running agent does not have (`agent-outdated`), a writable Shared Folder mounted during `run_script`, malformed/oversized/non-MacRoman args, rate limit exceeded, or invalid guest buffer `(ptr, max_len)`. Nothing queued to guest. |
| `agent-absent` | Channel is armed, but no valid authenticated `poll` from `SheepStation Agent` has been seen in the current boot generation (agent not installed, not running, or Finder has not finished launching `Startup Items`), OR an unconfirmed request got no `poll`/`more`/`part`/`check`/`reply` for `NS_GA_LOST_MS` (15 s). |
| `agent-busy` | Another `GUEST_AGENT_REQUEST` is currently `Pending` or `InFlight` in the depth-1 mailbox, or an earlier unconfirmed stop (`stopped: false`) has not yet been cleared by a fresh agent `poll`. Caller should retry rather than queuing behind an unknown backlog. |
| `timeout` | Request was queued (or claimed by the agent), and `timeout_ms` (default `5000` or `10000` for `run_script`; capped at `15000` or `30000` for `run_script`) elapsed without a matching `reply` from the agent (e.g., guest hung in a modal dialog, VM paused, or agent stalled). See `started` and `stopped` for what is known about the work. |
| `guest-error(OSErr)` | Agent claimed and executed the request, and Mac OS 9 returned a non-zero `OSErr` (e.g., `-600` `procNotFound`, `-43` `fnfErr`, `-1712` `errAETimeout` such as a dirty-document "Save changes?" modal blocking `quit` past the explicit `120`-tick `AESend` timeout, `-1700` `errAECoercionFail`). JSON carries `"outcome": "guest-error"`, `"os_err": <int16>`, and human-readable `"detail"` (on `-1712` during `quit`, callers should inspect `UI_SNAPSHOT` for modal dialogs). |
| `stale-session` | Guest Restart (`EmulOpResetGuestServices`), snapshot restore, or VM exit occurred while the request was pending/in-flight. |
| `interrupted` | The agent polled again without replying to the request, or the Mac was being saved or hibernated. The Mac session goes on. |
| `cancelled` | A `cancel` named this request. |

---

## 7. Rate Limits and Request Queue Depth

- **Request queue depth = 1:**
  - Single-slot atomic mailbox (`GuestAgentMailbox`, modeled directly on `ns_ui_snapshot::Mailbox` in `SheepShaver/src/include/ns_ui_snapshot_mailbox.h`): `Idle -> Pending -> InFlight -> Completed/Cancelled -> Idle`.
  - If a request arrives while the mailbox is not `Idle`, or while an earlier unconfirmed stop (`stopped: false`) holds the slot waiting for a proof-of-idle `poll` (or `NS_GA_LOST_MS` expiry -> `agent-absent`), `RPC_METHOD_GUEST_AGENT_REQUEST` returns `agent-busy` immediately (no unbounded queue, no head-of-line blocking on `ns_rpc_poll_main`).
- **Pre-queue rate limits (both directions):**
  - **Host RPC -> Guest:** Token bucket on `RPC_METHOD_GUEST_AGENT_REQUEST` (capacity `4` bursts, refill `1` request per `500 ms`, matching `NS_GS_TOGGLE_BUCKET_CAP = 4`, `NS_GS_TOGGLE_REFILL_MS = 500` in `guest_settings_bridge.h:94-95`). Over-rate calls return `refused` (`reason: "rate-limited"`) before touching the mailbox.
  - **Guest `0xfe67` -> Host:**
    - `poll` rate limit: if a rogue guest calls `[SHEEPSTATION-AGENT]poll` tighter than once per `10 ms`, host answers `D0 = NS_GA_RESULT_RATE_LIMITED` without touching any buffer or logging unconditionally.
    - `reply` rate limit: only a `reply` whose `seq` equals the single currently `InFlight` `seq` is accepted; once consumed, `InFlight` clears so duplicate/replayed replies are ignored (`NS_GA_RESULT_REJECTED`) before touching any shared mutex or `ns_rpc_event_queue` (`NS_RPC_MAX_EVENT_QUEUE = 64`), preventing a guest flood from evicting `close_requested` or `focus_changed` events (`guest_settings_bridge.h:15-17`).

---

## 8. Confirming Effects with Host-Observed Witnesses

Because guest agent replies are **cooperative-only** (any guest code can forge `[SHEEPSTATION-AGENT]reply ... status=ok`), no client or test may treat an `"outcome": "ok"` reply from the agent as proof that the Mac OS 9 state changed. Every verb has an independent host-observed confirmation path:

| Agent verb | Cooperative signal (convenience only) | Independent host-observed confirmation |
|---|---|---|
| `open` (app or doc) | `outcome: "ok"`, `os_err: 0` | Poll `UI_SNAPSHOT` (`17`, Tier 1/2): observe target app in `ownership:"foreground-v1"` or `processes:"census-v1"` (`#157`), new window title/bounds in `windows[]`, and `dserrCode [$AF0]` clean (`0000`/`ffff` or unchanged, no crash). |
| `quit` | `outcome: "ok"`, `os_err: 0` | Poll `UI_SNAPSHOT` (`17`) with `processes:"census-v1"` (two independent complete censuses with advancing `ticks` confirming the target `PSN` + `launchDate` exited, per `UI-INTROSPECTION.md` §"Coverage and identity"), plus `windows[]` no longer showing its window and `dserrCode [$AF0]` clean (no `unexpectedly quit` error code). |
| `activate` | `outcome: "ok"`, `os_err: 0` | Poll `UI_SNAPSHOT` (`17`) with `ownership:"foreground-v1"` (`CurApName` / `frontWindowIndex` / `active: true` window matches target) and `CONSOLE_FRAME` (`46`) visual confirmation. |
| `list Finder windows` | `outcome: "ok"`, returned window array | Cross-check returned window titles against host-side `UI_SNAPSHOT` (`17`) `windows[]` (WindowList walk at `0x9D6`), which reads Finder's `WindowRecord` chain directly from guest RAM without guest cooperation. |

**Trust boundary rule:**
- Rust and Python client wrappers tag every agent response `"trust": "guest-cooperative"`.
- Python gate helpers (`sse2e`) must refuse to accept guest agent replies as gate verdicts (`#163` E enforces this via `test_gate_verdict_boundaries.py`).

---

## 9. Rejected Alternatives

| Alternative | Why rejected |
|---|---|
| **Host-initiated Apple Events from `OP_IDLE_TIME` (`Execute68k` / `Execute68kTrap`)** | Violates `docs/ARCHITECTURE.md` ("Limits that hold without a guest agent") and repeats the `#42` / `#2043` hazard class: host code running inside `OP_IDLE_TIME` borrows whatever process context happens to be at idle, cannot safely construct arbitrary Apple Event / `AESend` / `LaunchApplication` parameter blocks across arbitrary Finder/modal states, and risks nested `Execute68k` hangs (`emul_op.cpp:3721-3765`). Using a dedicated background-only Mac OS 9 process keeps `AESend` / `LaunchApplication` in genuine Process Manager context. |
| **Time Manager task (`SheepStation Pointer` pattern)** | `SheepStation Pointer` runs at interrupt time (`Time Manager` task). Mac OS 9 explicitly prohibits `AESend`, `LaunchApplication`, and `GetProcessInformation` at interrupt time (`Inside Macintosh: Processes`, `UI-INTROSPECTION.md` §"Source and ABI"). |
| **HTTP server or ExtFS shared-folder file polling** | Rejected per the `#35` decision and `#154` Non-goals: HTTP adds network/firewall surface inside the guest/host, and ExtFS requires Shared Folder (`Unix`) to be configured and mounted (many VMs have Shared Folder disabled or read-only, and file polling touches disk state and leaks host paths). |
| **Raw Apple Event passthrough (unbounded OSA / `AESend`)** | Raw Apple Event passthrough remains rejected because arbitrary descriptors bypass host audit and bounded-step guarantees. `#353` reversed the AppleScript exclusion by adding `run_script` behind its own session-only `run_scripts` consent, a 10 s / 30 s bounded deadline (`check` stop support), 16 KB / 32 KB size bounds, and a writable-Shared-Folder refusal, because Mac OS 9 workflows need scripted app automation that no fixed verb table covers. |
| **New EmulOp selector (e.g., `0xfe80`)** | Breaks `rom_compat_plan.hpp`'s sealed `FE40..FE79` EmulOp bridge schema (`emul_op.cpp:3583-3586`, `3707`). Reusing `OP_DEBUG_STR` (`0xfe67`) behind `'SHST'`/`'Baah'` keeps the sealed plan unchanged. |
| **Host choosing guest RAM addresses (`SheepMem` or overwriting lowmem)** | `SheepMem` / lowmem are emulator apertures or fixed OS globals, not arbitrary writeable app scratch under Coherent Memory VM-on. Guest-allocated `(ptr, max_len)` validated through `guest_range_ok_vm` + `ns_hle_guest_span_access(..., VMGB_ACCESS_WRITE)` is safe under both VM-off and VM-on. |
