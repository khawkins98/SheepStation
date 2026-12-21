# Guest Agent Design: Threat Model and Wire Format (`#158` / C1)

> **Status:** Design for maintainer sign-off (`#158` C1, Wave 0). No engine, guest, or app code is implemented under this document; Wave 4 (`#159` C2) starts only after explicit maintainer approval.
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

- `0xfe67` (`M68K_EMUL_OP_DEBUG_STR`) receives the Pascal string pointer on the 68k stack (`a7 + 4`), validated page-wise by `emul_op.cpp:3559-3569` (`NS_HLE_SITE(EMULOP_STACK)` and `NS_HLE_SITE(DEBUG_STR)`).
- Prefix: `"[SHEEPSTATION-AGENT]"` (20 bytes), dispatched in `emul_op.cpp` before `WarningAlert()` so no agent string can leak to `WarningAlert` even when malformed or refused.
- Register inputs at `0xfe67` entry (preserved/loaded by the 68k stub):
  - `D0`: Protocol magic/version `0x47410100` (`'GA'`, version `1`, `0x00`) for poll/reply calls.
  - `D1`: `guest_buf_ptr` (`uint32_t`, guest logical address of the agent's request/payload buffer).
  - `D2`: `guest_buf_max_len` (`uint32_t`, byte capacity of `guest_buf_ptr`).
  - `D3`: For `poll`: `0` (or last completed `seq` ack). For `reply`: `request_seq` (`uint32_t`), while `D1`/`D2` point to the agent's reply buffer (read-only from host perspective).
- Command Pascal string forms (all <= 255 bytes):
  - `"[SHEEPSTATION-AGENT]poll nonce=<session_nonce_hex>"`
  - `"[SHEEPSTATION-AGENT]reply seq=<u32> status=<ok|err> oserr=<i16> nonce=<session_nonce_hex>"` (with optional bounded payload in `[D1, D1+D2)` for `list Finder windows`, read by the host via `NS_HLE_SITE_GUEST_AGENT_BUF` `VMGB_ACCESS_READ`).

### 1.3 Buffer bounds, pointer validation, and VM-on page presence

- **Allocator & size limits:**
  - The guest agent allocates a single fixed **2048-byte (`NS_GA_BUF_MAX_LEN = 2048`)** request/reply buffer once at startup, **4 KiB page-aligned** (or `NewPtr(4096)` sliced to a 2048-byte region that does **not** cross a 4 KiB page boundary: `(ptr & 0xfffu) + max_len <= 0x1000u`).
  - Host enforces `NS_GA_BUF_MIN_LEN = 64` and `NS_GA_BUF_MAX_LEN = 2048`. Requests with `max_len < 64` or `max_len > 2048` are refused immediately before any address lookup.
- **Zero-fault host validation (reusing `guest_ptr_bounds.h` + `hle_guest_span.h`):**
  1. **Arithmetic & alignment guard (`guest_ptr_bounds.h`):**
     - Check `(ptr & 1u) == 0` (word-aligned guest buffer).
     - Check 64-bit non-wrapping extent: `(uint64_t)ptr + (uint64_t)max_len <= 0x100000000ULL`.
     - Under `!PagedMmuEnabled()` (VM off), `vm_guest_buffer_policy.h` step 4 (`VMGB_SERVED_FLAT_NO_MMU`) does **not** reject out-of-RAM pointers by itself (`vm_guest_buffer_policy.h:69-71`). Therefore, the bridge MUST first check `guest_ptr_ok_vm(ptr, RAMBase, RAMSize, paged_vm_active, logical_mapped)` and `guest_range_ok_vm(ptr + max_len - 1, RAMBase, RAMSize, paged_vm_active, logical_mapped)` (`SheepShaver/src/guest_ptr_bounds.h:50-61`), rejecting `< 0x100`, ROM, SheepMem, and anything outside `[RAMBase, RAMBase + RAMSize)` when `!paged_vm_active`.
     - Also reject overlap with emulator-invented/kernel apertures (`ROMBase..+ROM_AREA_SIZE`, `ns_sheepmem_data_base..+ns_sheepmem_data_size`, `KERNEL_DATA_BASE`, `KERNEL_DATA2_BASE`, and `mmio_bus` ranges).
  2. **Contiguous host-backing & VM-on page-presence check (`hle_guest_span.h` / `vm_guest_buffer.cpp`):**
     - Add `NS_HLE_SITE_GUEST_AGENT_BUF` (append-only) to `enum` in `SheepShaver/src/include/hle_guest_span.h` and `k_site_names[]` in `SheepShaver/src/machine/hle_guest_span.cpp`.
     - Call `ns_hle_guest_span_access(NS_HLE_SITE_GUEST_AGENT_BUF, ptr, max_len, VMGB_ACCESS_WRITE)`.
     - Under Coherent Memory VM-on (`NS_M18_XLATE=1`), `vm_guest_buffer_host_access_ex()` runs:
       - Refusal checks for `len == 0`, 32-bit wrap, `is_mmio()` endpoints, and `VMGB_REFUSED_ROM_WRITE` (`vm_guest_buffer.cpp:609-612`).
       - `vmgb_hle_span_precheck` (`ns_xlate_vmgb_precheck` in `ppc-execute.cpp:8406`) / `translate_span()` verifying `MSR[DR] == 1`, active BAT/HTAB translation on every page of `[ptr, ptr + max_len)`, physical contiguity (`VMGB_REFUSED_DISCONTIGUOUS` if straddling non-adjacent frames), and physical backing inside `[RAMBase, RAMBase + RAMSize)` (`VMGB_REFUSED_PHYS_UNBACKED`).
       - **Paging under Mac OS 9 Virtual Memory:** If the guest buffer's page is currently paged out to the VM backing file, `translate_span()` / `ns_xlate_vmgb_precheck()` finds no present translation and returns `NULL` (`VMGB_REFUSED_NO_TRANSLATION`). The host **never touches guest memory and never takes a SIGSEGV**.
       - **Guest-side residency requirement:** Immediately before entering the `0xfe67` trap for `poll` or `reply`, the agent writes a sentinel pattern (e.g., `memset(buf, 0, 4)` / touches the first and last byte of `[ptr, ptr + max_len)` in guest code, or pins the small 2 KiB buffer via `HoldMemory()` if Virtual Memory is active, releasing on quit). Touching the buffer page(s) in user mode immediately prior to `0xfe67` triggers any normal guest DSI page-in cleanly in PPC mode before the EmulOp runs, ensuring `ns_hle_guest_span_access` finds a resident, translated page with `zero` host-write faults. Because `max_len <= 2048` fits inside one 4 KiB page (when aligned as required above), `VMGB_REFUSED_DISCONTIGUOUS` cannot occur for valid agent buffers.
     - **Page-protection caveat (`vm_guest_buffer.h:20-23`):** `vm_guest_buffer_host_access_ex` does not consult guest PTE `PP` bits, only host-owned RAM backing. Because the buffer is guest-allocated heap (`NewPtr`) and touched writable by the agent before trapping, and because the host rejects `< 0x100`, ROM, SheepMem, KDP/EDP, and MMIO, a rogue guest cannot aim the host write at ROM or host structures. (A guest aiming `ptr` at its own writable heap can overwrite its own heap, which it already has privilege to do directly.)

### 1.4 Host failure handling when validation fails

If **any** check above fails (unaligned `ptr`, `max_len` out of `[64, 2048]`, `guest_range_ok_vm == false`, aperture overlap, or `ns_hle_guest_span_access(...) == NULL`):

- The host writes **zero bytes** to guest memory.
- The pending RPC request stays queued (or transitions to `refused` / `agent-busy` depending on failure class: a non-resident page due to transient VM paging leaves the request pending for the next poll after guest page-in; an invalid/out-of-bounds `(ptr, max_len)` returns `D0 = NS_GA_RESULT_INVALID_BUF`, leaves the RPC request unconsumed until timeout or fails it closed as `refused`, and increments a bounded `[GUEST-AGENT]` diagnostic counter without crashing).

### 1.5 Chunked `D0`-`D3` fallback specification (if buffer write is rejected)

If maintainer review or future policy rejects **all** host writes to guest RAM on `0xfe67`, the exact fallback transfers host-to-guest request payloads exclusively through 68k registers `D0`-`D3` (mirroring `ns_guest_settings_read_name_chunk` in `guest_settings_bridge.cpp:526-557` and `ns_testbench_pack_nonce_regs` in `testbench_bridge.h:69-84`):

- **Guest poll command:**
  `"[SHEEPSTATION-AGENT]poll-chunk seq=<u32> chunk=<0..15> nonce=<session_nonce_hex>"`
  (Pass `seq=0, chunk=0` when idle to check whether a new request is pending.)
- **Register layout returned in `D0`-`D3` (zero guest RAM writes):**
  - **Chunk 0 (header + first 8 payload bytes, or 12 bytes with compact header):**
    - `D0`: `[31:24] = 0x47 ('G')`, `[23:16] = 0x02 (chunked proto v2)`, `[15:8] = status` (`0 = idle/none`, `1 = chunk_ok`, `2 = unarmed`, `3 = bad_nonce`, `4 = busy/stale`), `[7:0] = chunk_index (0..15)`.
    - For `chunk == 0` when `status == 1`:
      - `D1`: `[31:16] = total_bytes (1..192)` (or `<= 192` across 16 chunks of 12 bytes), `[15:0] = request_seq_low16` (or full `D1 = request_seq` and `D2[31:16] = total_bytes`, `D2[15:0] = crc16`, carrying 12 payload bytes per chunk in chunks `1..16`). Using chunk `0` solely as metadata (`D1 = request_seq`, `D2 = (total_bytes << 16) | crc16`, `D3 = (verb_id << 16) | max_chunk`) and chunks `1..N` (`1 <= N <= 64`, 12 bytes/chunk, up to 768 bytes) in `D1..D3` gives clean framing:
        - Chunk `k >= 1`: `D0 = 0x47020100 | k`, `D1` = bytes `0..3` big-endian, `D2` = bytes `4..7` big-endian, `D3` = bytes `8..11` big-endian (zero-padded at tail).
    - **Integrity & concurrency:** If `request_seq` changes or cancels mid-transfer, `D0` reports `status = 4 (stale)` so the agent discards partial chunks cleanly. The agent verifies `crc16` across `total_bytes` before executing.
  - **Guest-to-host replies in fallback mode:** Small fixed replies (`ok` / `OSErr`) fit directly in the Pascal string `"[SHEEPSTATION-AGENT]reply seq=<u32> oserr=<i16> nonce=<X>"`. Larger replies (`list Finder windows`) stream guest-to-host via consecutive `"[SHEEPSTATION-AGENT]reply-chunk seq=<u32> idx=<k> total=<n> data=<hex_or_b64> nonce=<X>"` Pascal strings (each <= 255 bytes, zero host reads of arbitrary pointers needed).
  - **Latency cost:** A 256-byte verb request takes ~22 synchronous `0xfe67` calls inside one `WaitNextEvent` turn (~<1 ms total inside one idle slice, no extra `WaitNextEvent` tick needed between chunks).

---

## 2. Start-up, Install/Removal, Host Guard, Restart, and Hibernate/Snapshot

### 2.1 Background-only application (`'APPL'`, `onlyBackground`)

- **Binary format:** PowerPC CFM application (`add_application(SheepStationAgent ... TYPE APPL CREATOR NSGT)` in `SheepShaver/tools/guest-tools-launcher/CMakeLists.txt`), built with Retro68 inside the pinned Guest Tools build.
- **`'SIZE'` resource (`-1`):** Set **`onlyBackground`** (instead of `backgroundAndForeground` used by `sheepstation_dock.r` and `sheepstation_settings.r`), along with `acceptSuspendResumeEvents`, `canBackground`, `is32BitCompatible`, `isHighLevelEventAware`, `onlyLocalHLEvents`, and a compact partition (`384 * 1024` preferred / `256 * 1024` minimum).
  - In Classic Mac OS 9, `onlyBackground` in `'SIZE'` (`LSBGOnly` equivalent for Classic Process Manager) keeps the process out of the Application Switcher menu, gives it no menu bar or windows, and lets it receive Apple Event replies and call `WaitNextEvent()` cleanly in the background.
- **Single-instance guard:** At launch, the agent checks `GetNextProcess` / `GetProcessInformation` for another running process with its signature/name (`'NSGA'` or `'NSGT'` + process name `"SheepStation Agent"`, avoiding collision with other `'NSGT'` tools) and exits quietly if already running.

### 2.2 `'SHST'` / `'Baah'` host guard (`gt_host_guard.h`)

- Before installing any memory buffer or issuing any `0xfe67` call, `main()` checks `gt_host_present()` (`SheepShaver/tools/guest-tools-launcher/gt_host_guard.h:31-35`), which reads `0x2860` (`'SHST'`) and `0x2864` (`'Baah'`).
- **Behavior when absent (real Mac, QEMU, DingusPPC, stock SheepShaver):** The agent exits immediately and silently (`ExitToShell()`), issuing **no** `0xfe67` F-line trap and **no** `DebugStr` (preventing `dsLineFErr` error 10 or debug break).
- **Note on early boot timing:** `ns_publish_guest_host_signatures()` (`SheepShaver/src/emul_op.cpp:1196-1257`) publishes `'SHST'`/`'Baah'` once `SysVersion` (`0x015a`) is initialized, well before Finder and `Startup Items` run.

### 2.3 Start-up, installation, and removal paths

- **Start-up mechanism (`Startup Items`):**
  - Classic Mac OS 9 launches items placed inside `System Folder:Startup Items` (`FindFolder(kOnSystemDisk, kStartupFolderType, ...)`).
  - Consistent with `sheepstation_dock.c:139-151`, installing the agent places either an alias (created via `NewAlias` / Finder alias file pointing to a permanent copy in `System Folder:Application Support:SheepStation:` or `Applications (Mac OS 9):SheepStation:`, or direct self-copy in `Startup Items` using `copy_self_to_folder(kStartupFolderType)` + `FlushVol`). Using an alias in `Startup Items` pointing to `System Folder:Application Support:SheepStation:SheepStation Agent` (or direct self-copy into `Startup Items` as `SheepStation Dock` does) ensures Finder launches it automatically after extensions load and Finder reaches desktop. Direct self-copy into `Startup Items` (matching `sheepstation_dock.c`) avoids broken aliases if the user moves an Applications folder; both paths are clean and standard, and `Startup Items` self-copy with `FSpDelete` removal is already proven in `sheepstation_dock.c`.
- **Guest Tools manifest (`SheepShaver/tools/guest-tools/guest-tools.json`):**
  - Bump `disc_version` from `13` to `14`.
  - Add component `id: "guest-agent"`, `name: "SheepStation Agent"`, `wizard_default: false` (explicitly **unchecked by default** in Setup Guest Tools, matching `desktop-setup` / `sheepstation-dock`), and exclude it from routine Guest Tools update auto-install prompts (add `"guest-agent"` alongside `"hosted-opengl"` in `OPT_IN_ONLY_COMPONENTS` in `SheepStation/src-tauri/src/guest_tools.rs:64`).
  - Provide an installer/uninstaller GUI app `"Setup Agent"` (creator `'NSGT'`, pattern: `setup_pointer.c` / `setup_hibernate.c`) with explicit `"Install"` and `"Remove"` actions (using `gt_extension_changed()` / `gt_defer_restart()` from `restart_request.h`, or launching immediately if installed live), plus a `Read Me` (`read-me.txt`) explaining what it does and how to remove it (drag `"SheepStation Agent"` out of `System Folder:Startup Items` or click `"Remove"` in `"Setup Agent"`).
  - **Benchmark / timing profile rule (`#159` AC #6):** Benchmark and timing profiles in `SheepShaver/tools/boot-profiles/` must **never** pre-install or mount this component onto test media.

### 2.4 Behavior across Restart, Hibernate, and Snapshot Restore

- **Warm or cold Guest Restart (`Special -> Restart` / same-PID Restart):**
  - Mac OS 9 quits all running background apps (including `SheepStation Agent`) during Shutdown/Restart, resets guest RAM, and re-launches `SheepStation Agent` from `Startup Items` on the next boot.
  - On the host side, `EmulOpResetGuestServices()` (`SheepShaver/src/emul_op.cpp:427-449`) calls `ns_guest_agent_reset()`: clears any in-flight mailbox request (returning `stale-session` to any waiting RPC caller), clears rate-limiter timestamps, resets `agent_present = false`, and **retains** the launch-session `NS_GUEST_AGENT_ARM` / `NS_GUEST_AGENT_NONCE` (since same-PID Restart keeps the same VM session; or rotates if `Supervisor` relaunches). Wait-for-agent polls return `agent-absent` until the new generation's agent starts up and sends its first `poll`.
- **Hibernate (`0xfe7f` / `hibernate_requested`) and Snapshot Restore (`RPC_METHOD_SAVE_SNAPSHOT` / `RPC_METHOD_GET_SNAPSHOT_STATUS`):**
  - During Hibernate or VM snapshot save, guest RAM (including the running agent's `WaitNextEvent` stack, buffer pointer, and last `seq`) is frozen and saved to disk.
  - When restored later (possibly in a brand-new host PID with a **new** `NS_GUEST_AGENT_NONCE`!):
    1. **Nonce refresh:** The guest agent does **not** cache the session nonce across polls indefinitely if a poll returns `bad_nonce`; or better: the guest agent queries the current session nonce only if/when armed? Wait: **security invariant check!** If any guest app could query the nonce at any time without restriction, a rogue guest process could also read it! Wait: let's think carefully about this!
       - Under Classic Mac OS 9, there is no per-process isolation inside the guest. The session nonce (`NS_GUEST_AGENT_NONCE`) is a **host-to-launch-instance** binding (preventing a stale guest snapshot, pre-authored disk image, or un-armed emulator launch from matching a different session, and binding guest poll/reply logs to the active session). Wait: if the snapshot was taken while armed with nonce `N1`, and later restored in a new host session with `NS_GUEST_AGENT_ARM=1` and new nonce `N2`:
         - If the guest agent hardcoded/cached `N1` forever at startup, every poll after snapshot restore would carry `N1 != N2` and fail permanently!
         - Conversely, if the guest agent can query `[SHEEPSTATION-AGENT]nonce` only when `NS_GUEST_AGENT_ARM=1` (exactly like `[SHEEPSTATION-TESTBENCH]nonce` in `testbench_bridge.h:111-114`), OR if the host hands `N2` via a `resync` / `nonce` query gated on `NS_GUEST_AGENT_ARM=1`, then after snapshot restore (when `restoring` clears and the user has MCP automation enabled on that Mac), the agent sees `bad_nonce` on its first post-restore poll and re-fetches the active session nonce (while unarmed sessions refuse `[SHEEPSTATION-AGENT]nonce` with `0`!).
         - **Even simpler and safer:** In `poll`, the agent does NOT need to guess `N2` on startup; on startup (and on `NS_GA_RESULT_NONCE_STALE` returned after a snapshot restore), if `NS_GUEST_AGENT_ARM=1` is active for this VM launch, `[SHEEPSTATION-AGENT]nonce` returns the current session's nonce in `D0..D3` (zero guest RAM writes, identical to `ns_testbench_pack_nonce_regs` in `testbench_bridge.h`). If `NS_GUEST_AGENT_ARM` is **not** set (default off), `[SHEEPSTATION-AGENT]nonce` returns `0` (`refused`).
    2. **Epoch / sequence fencing across snapshot restore:** Host bridge tracks a monotonic `host_epoch` (random 32-bit epoch generated at host process start + snapshot restore notification from `ss_vm_snapshot_restore_status`) and `request_seq` starting from a fresh random/monotonic counter. Any guest `reply` whose `seq` does not match the currently active `in_flight_seq` (for example, a pre-snapshot `reply` arriving right after restore) is discarded cleanly as stale without completing any new request.
    3. **In-flight RPC during snapshot save:** Before `ss_vm_snapshot_save()` quiesces the guest, any pending agent RPC is either drained or cancelled with `stale-session` / `timeout` so no pre-snapshot RPC blocks indefinitely across save/restore.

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
   - Boot-to-`[READY]` cost via `NS_READY_CPU=1` (`[READY-CPU]` `cpu_s`, `wall_s`; `[READY-INSN]` `instructions`, `cycles` via `proc_pid_rusage`).
   - Post-`[READY]` 60 s idle window: host process CPU utilization (`getrusage` delta `cpu_s / 60s`), `proc_pid_rusage` retired instructions/sec, and `idlestat` sleep ratio (`emul_op.cpp` `OP_IDLE_TIME` `idle_wait()` count / total calls).
3. **Pass criteria to state in `#159`:**
   - Measure and report exact deltas (idle CPU %, instructions/s delta, boot-to-READY delta) with receipts. Target: < 1% additional host CPU at idle and negligible boot-to-`[READY]` delta; if 4 Hz exceeds 1% idle overhead, widen `kIdleSleepTicks` to `30` (500 ms = 2 Hz) and re-measure.

---

## 4. Arming Model

### 4.1 Per-Mac setting + per-session CSPRNG nonce

The host-side agent bridge is **default OFF** at both compile-time configuration defaults and runtime policy:

1. **Per-Mac setting (`VmProfile` in `SheepStation/src-tauri/src/vm.rs`):**
   - `allow_mcp_automation: bool` (`#[serde(default, skip_serializing_if = "is_false")]`), `false` by default on fresh installs and upgraded profiles.
   - Controlled exclusively in **Mac Settings** (`"Allow automation (MCP)"` switch).
2. **Per-session CSPRNG nonce (`supervisor.rs` -> `SheepShaver` launch contract):**
   - When launching a Mac with `allow_mcp_automation == true`, `SheepStation` generates a fresh 128-bit (32 lowercase hex chars) CSPRNG nonce via OS entropy (`getrandom` / `SecRandomCopyBytes` / `/dev/urandom`) and passes `NS_GUEST_AGENT_ARM=1` and `NS_GUEST_AGENT_NONCE=<32-hex>` in the child `SheepShaver` launch environment (and records both in immutable `MachineConfig` at startup).
   - When `allow_mcp_automation == false`, `SheepStation` **scrubs** `NS_GUEST_AGENT_ARM` and `NS_GUEST_AGENT_NONCE` (same scrubbing pattern as `scrub_console_transport_env` in `main.rs:622-633`) and keeps them rejected in `validate_newworld_env_vars` (`LAUNCHER_OWNED`).
   - Note: `NS_GUEST_AGENT_ARM` / `NS_GUEST_AGENT_NONCE` stay compiled into release builds (`NS_ENABLE_DIAGNOSTICS=0` does **not** strip `guest_agent_bridge` or `RPC_METHOD_GUEST_AGENT_REQUEST`, per `#159` and `SPEC.md` §3.2) so opt-in automation works in `SheepStation.app`.

### 4.2 Unarmed behavior

- **If `NS_GUEST_AGENT_ARM != 1` or `NS_GUEST_AGENT_NONCE` is empty/invalid:**
  - Any `RPC_METHOD_GUEST_AGENT_REQUEST` (75) call from an RPC client returns immediately with outcome `"refused"` (`reason: "agent-unarmed"`), without queueing anything to the guest.
  - Any `[SHEEPSTATION-AGENT]nonce` call from the guest returns `D0..D3 = 0` (`refused`).
  - Any `[SHEEPSTATION-AGENT]poll` or `reply` call from the guest returns `D0 = NS_GA_RESULT_UNARMED` (`2`), writes **zero** bytes to guest RAM, and emits no RPC events.
- **If armed (`NS_GUEST_AGENT_ARM == 1`), but guest sends wrong/missing nonce:**
  - Host returns `D0 = NS_GA_RESULT_BAD_NONCE` (`3`), writes zero bytes to guest RAM, and increments a bounded refusal counter (rate-limited logging).

### 4.3 How a test harness arms it

- E2E / integration harnesses (never benchmark or timing profiles) arm the channel explicitly per launch by passing `NS_GUEST_AGENT_ARM=1` and a freshly generated `NS_GUEST_AGENT_NONCE=<nonce>` when constructing the `GuestSession` / `SlotRunner`, and verifying the `NS_CONSOLE_OWNER_PID` matches the harness PID.
- Direct `sheep boot` / `ss-slot-boot.sh` users must pass both `--env NS_GUEST_AGENT_ARM=1 --env NS_GUEST_AGENT_NONCE=<nonce>` explicitly on a private non-benchmark disk; no boot profile sets it by default.

---

## 5. Verb Allowlist v1

Only four verbs exist in v1. Unknown verbs, extra/unknown JSON fields, embedded NULs, or oversized arguments are rejected fail-closed (`refused`) on **both** the host bridge (before queueing to the guest) and inside the guest agent (before invoking any Toolbox/Apple Event API).

| Verb | Allowed arguments | Allowed targets | Explicit refusals |
|---|---|---|---|
| `open` | `{ "kind": "app", "name"?: string, "creator"?: 4-char OSType }` OR `{ "kind": "doc", "hfs_path": string, "app_name"?: string, "app_creator"?: 4-char OSType }` | **App:** launch/open an `'APPL'` resolved via Desktop DB / catalog search (`gt_find_app`) or `Startup HD:Applications (Mac OS 9):...` (`LaunchApplication`). **Doc:** open an existing HFS file path (`FSMakeFSSpec`, length <= 255, must contain `:` and no `\0`) in Finder (`gt_open_in_finder`) or a specified app (`gt_open_document_in_app` in `guest_tools_common.h:296-339`). | Refuses host filesystem paths (anything starting with `/`), raw Apple Event descriptors, arbitrary scripts/applescript, `'INIT'`/`'cdev'`/`'DRVR'` raw execution, or paths > 255 bytes. |
| `quit` | `{ "name"?: string, "creator"?: 4-char OSType }` (at least one required) | Running non-system user application (`ProcessSerialNumber` matched via `GetNextProcess` / `GetProcessInformation`), sent standard `kCoreEventClass / kAEQuitApplication` (`'aevt'`/`'quit'`) via `AESend`. | **Refuses** quitting Finder (`'MACS'`), refusing `kCurrentProcess` (the agent itself), refusing `'System'` / kernel pseudo-processes, refusing `processModeOnlyBackground` system daemons (except explicit user background apps if not protected), and refusing force-kill (`ExitToShell` on another process). |
| `activate` | `{ "name"?: string, "creator"?: 4-char OSType }` | Any running visible process (`GetNextProcess` / `GetProcessInformation`) brought to front via `SetFrontProcess(&psn)`. (`'MACS'` Finder IS allowed for `activate`.) | Refuses background-only (`modeOnlyBackground`) processes that have no foreground UI, and refuses non-running targets (`guest-error(-600)` / `procNotFound`). |
| `list Finder windows` | `{}` (empty object, max_windows capped at `32`) | Queries **Finder (`'MACS'`)** via standard Apple Event Core Suite (`kAECoreSuite / kAEGetData` for `cWindow` properties: `pName`, `pIndex`, `pBounds`, `pVisible`, or target folder `FSSpec` name) with bounded `kAEDefaultTimeout` (~2 s). Returns bounded array (<= 32 windows, title <= 127 UTF-8 bytes) with zero host paths. | Refuses querying non-Finder applications, refuses reading file contents, refuses AppleScript `do script`, and refuses unbounded lists (truncates cleanly at 32 with `"truncated": true`). |

**Explicitly excluded from v1:** `list processes` (owned by `#157` Process Manager census), `do script` / AppleScript compilation, raw `AESend` passthrough, file read/write/copy/delete, Shutdown/Restart verbs (handled by host lifecycle / `OP_POWEROFF` / MCP lifecycle tools).

---

## 6. Failure Vocabulary

`RPC_METHOD_GUEST_AGENT_REQUEST` (method ID `75`, reserved in `shared/Unix/rpc.h`) accepts a JSON request `{"nonce": "<rpc_nonce>", "verb": "...", "args": {...}, "timeout_ms": <u32>}` and always returns a structured JSON reply (plus `"trust": "guest-cooperative"` and echoed `"nonce"`):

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
| `refused` | Host-side policy/validation refusal: `NS_GUEST_AGENT_ARM != 1` (`agent-unarmed`), unauthorized RPC peer (`NS_CONSOLE_OWNER_PID` mismatch), unlisted verb, disallowed target (e.g. `quit` Finder `'MACS'`), malformed args, rate limit exceeded, or invalid guest buffer `(ptr, max_len)`. Nothing queued to guest. |
| `agent-absent` | Channel is armed, but no valid authenticated `poll` from `SheepStation Agent` has been seen in the current boot generation (agent not installed, not running, or Finder has not finished launching `Startup Items`), OR last poll was > `NS_GA_HEARTBEAT_STALE_MS` (e.g., `5000` ms) ago while CPU was running. |
| `agent-busy` | Another `GUEST_AGENT_REQUEST` is currently `Pending` or `InFlight` in the depth-1 mailbox. Caller should retry rather than queuing behind an unknown backlog. |
| `timeout` | Request was queued (or claimed by the agent), and `timeout_ms` (default `5000`, capped at `15000`) elapsed without a matching `reply` from the agent (e.g., guest hung in a modal dialog, VM paused, or agent stalled). Mailbox resets cleanly after cancelling the expired `seq`. |
| `guest-error(OSErr)` | Agent claimed and executed the request, and Mac OS 9 returned a non-zero `OSErr` (e.g., `-600` `procNotFound`, `-43` `fnfErr`, `-1712` `errAETimeout`, `-1700` `errAECoercionFail`). JSON carries `"outcome": "guest-error"`, `"os_err": <int16>`, and human-readable `"detail"`. |
| `stale-session` | Guest Restart (`EmulOpResetGuestServices`), snapshot save/restore, or VM exit occurred while the request was pending/in-flight. |

---

## 7. Rate Limits and Request Queue Depth

- **Request queue depth = 1:**
  - Single-slot atomic mailbox (`GuestAgentMailbox`, modeled directly on `ns_ui_snapshot::Mailbox` in `SheepShaver/src/include/ns_ui_snapshot_mailbox.h`): `Idle -> Pending -> InFlight -> Completed/Cancelled -> Idle`.
  - If a request arrives while the mailbox is not `Idle`, `RPC_METHOD_GUEST_AGENT_REQUEST` returns `agent-busy` immediately (no unbounded queue, no head-of-line blocking on `ns_rpc_poll_main`).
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
| **Arbitrary AppleScript (`OSA` / `do script`) or raw Apple Event passthrough** | Unbounded attack surface inside the guest (can run Finder file deletions, modify System Folder, quit Finder, or execute arbitrary scripting additions). A 4-verb allowlist covers real automation needs with auditable bounds. |
| **New EmulOp selector (e.g., `0xfe80`)** | Breaks `rom_compat_plan.hpp`'s sealed `FE40..FE79` EmulOp bridge schema (`emul_op.cpp:3583-3586`, `3707`). Reusing `OP_DEBUG_STR` (`0xfe67`) behind `'SHST'`/`'Baah'` keeps the sealed plan unchanged. |
| **Host choosing guest RAM addresses (`SheepMem` or overwriting lowmem)** | `SheepMem` / lowmem are emulator apertures or fixed OS globals, not arbitrary writeable app scratch under Coherent Memory VM-on. Guest-allocated `(ptr, max_len)` validated through `guest_range_ok_vm` + `ns_hle_guest_span_access(..., VMGB_ACCESS_WRITE)` is safe under both VM-off and VM-on. |
