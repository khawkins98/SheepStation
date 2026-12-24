# SheepShaver concurrency model — why this fork is *not* multicore-sensitive

> **Status:** 📖 Reference · **Created:** 2026-06-06 · **Updated:** 2026-11-29
> **Why this doc exists:** It answers whether to pin SheepShaver, whether the JIT is thread-safe,
> and the one constraint on future multithreading.

## The short answer

**Do not pin this fork to one core.** It has one guest CPU on one host thread; synchronized helper
threads only perform host I/O. There is no guest SMP, concurrent guest execution, or core-count-
dependent guest race.

Forum advice to pin older/upstream builds does not apply to this AArch64 fork.

There is exactly **one** caveat — the JIT code cache is single-writer *by construction, not by lock*
— and it is a property to **preserve**, not a bug to fix. See [§The one real caveat](#the-one-real-caveat).

## Execution model: one guest CPU = one host thread

The cooperative “Blue” guest runs on `emul_thread`/`emul_func`. JIT and interpreter execute only
inside `powerpc_cpu::execute()`, guarded by `s_active_cpu`; no second thread runs guest code or
compiles into the cache.

## The host helper threads, and how each shared touchpoint is synchronized

Other threads are host-I/O helpers. Their guest-visible touchpoints are synchronized, so core
placement does not matter. Cite mechanisms, not line numbers.

| Helper thread / source | Shared touchpoint | Synchronization (mechanism) |
|---|---|---|
| 60 Hz timer (`tick_thread` / `tick_func`) | `spcflags` (sets the interrupt-trigger bit) | **`std::atomic<uint32>`** with `fetch_or`/`fetch_and`, release/relaxed ordering — `spcflags.hpp` (the "P0d" lock-free spcflags) |
| 60 Hz timer (and the Time Manager, audio, ether, serial and ADB producers; under `NS_VIRT_EVENTS=cpu` they only queue, and the CPU thread applies the flag) | `InterruptFlags` | **`atomic_or`/`atomic_and`**: `seq_cst` CAS loops (`Unix/interrupt_flag_atomics.h`, called from `SetInterruptFlag`/`ClearInterruptFlag` in `main_unix.cpp`) with per-op CAS retry counters reported at exit (`[INTERRUPT-FLAG-ATOMICS]`; contention test `make test-interrupt-flag-atomics`, run by `test-jit`). Lock-free, so it no longer depends on `spin_lock`, which was an empty function on macOS arm64 until `sysdeps.h` gained an aarch64 `testandset`. Each CAS commit is `seq_cst` atomic; a caller's multi-step sequence (RMW, latch, PIC edge, kick) is not, and `ClearInterruptFlag` re-checks the level after deasserting to cover that. |
| 60 Hz timer → CPU | interrupt *delivery* | **async-signal-safe `pthread_kill(emul_thread, SIGUSR2)`** guarded by `ready_for_signals` (`TriggerInterrupt`, `main_unix.cpp`) — no lock, signal-safe by construction |
| Video redraw (`redraw_thread` / `redraw_func`) & VNC (`vnc_thread` / `vnc_thread_func`) | guest framebuffer (`the_buffer`) / scanout | X11/legacy paths retain their `frame_buffer_lock`. The SDL3 native-PCI path cannot lock ordinary guest stores to BAR0; instead the refresh worker copies dirty pixels to a host-owned staging surface while holding `sdl_update_video_mutex`, and the main-thread texture/VNC reader holds the same mutex (plus `vnc_mutex`/`vnc_cond` between frame producer and `vnc_thread`). |
| Cuda system-control callback (`cuda_system_control_adapter`) | guest system-control notification | Cuda invokes the adapter synchronously under the VIA MMIO-region lock after ACK framing and counters. NewWorld's adapter accepts both `CUDA_CMD_POWERDOWN` and `CUDA_CMD_RESET_SYSTEM`: it release-stores intent and requests `ns_request_cpu_exec_return()` (`SPCFLAG_CPU_EXEC_RETURN`); it never logs, blocks, calls `Quit()`, or tears down devices. On `emul_thread` after `execute()` returns, `SaveXPRAM()` runs and `CUDA_CMD_RESET_SYSTEM` on `MachineProfileIsNewWorld()` runs `ns_newworld_reset_machine()` for same-PID warm Restart (`#3360` Stage 3; `#3507` retired exit-75 relaunch), failing closed (`exit(70)`) on durability/reopen errors. |
| NVRAM watchdog (`nvram_thread` / `nvram_func`) | XPRAM low-mem | periodic `memcmp` + save; touches no hot guest state |
| NVRAM bank checkpoint & native flash (`BankCheckpoint::Impl::worker`, `NativeFlashBridge::Impl::worker`) | host flash/bank checkpoint files | `std::thread` workers (`nvram_bank_checkpoint.cpp`, `nvram_native_bridge.cpp`) fed through queue mutexes + condition variables; drained synchronously before Restart/exit; touch no hot guest CPU state |
| Event scheduler pump (`sched_pump_thread` / `sched_pump_main`) | timed host device events (`event_sched`) | `sched_pump_mtx` + `sched_pump_cv` (`sched_pump_kicked`, `sched_pump_quit` in `main_unix.cpp`) coordinate with VIA/timer consumers and `emul_thread` |
| Guest clock heartbeat (`hb_thread` / `gclk_heartbeat_main`) | clamped guest clock / heartbeat (`NS_GUEST_CLOCK=clamp`) | runs in `main_unix.cpp` on atomic/clock snapshots; touches no JIT cache or CPU registers |
| SIGTERM signal router & diagnostic drain (`ns_term_route_thread`, `ns_term_dump_drain`) | process shutdown / exit-dump barriers | block `SIGTERM` process-wide and take it synchronously via `sigwait()` (`ns_term_route.h` / `main_unix.cpp`); route force-quit or quiesced `[DUMP-DONE]` drain without async-signal races |
| Mach exception handler (`exc_thread` / `handleExceptions`) | guest/MMIO page-fault traps | macOS Mach exception server thread (`CrossPlatform/sigsegv.cpp`); inspects fault PC / registers when the faulting thread is stopped on exception reply, never compiles into JIT cache |
| Audio (`interrupt_thread` / `interrupt_thread_func`, `startup_thread` / `play_startup`, SDL callback) | audio device / IRQ semaphore | `audio_sdl3.cpp` threads synchronize via `SDL_Semaphore` / atomic flags and SDL callback locks; not main guest memory |
| Network & serial workers (`ether_thread`/`slirp_thread`, `input_thread`/`output_thread`) | host I/O queues & device interrupts | `ether_unix.cpp` and `serial_unix.cpp` isolate blocking host sockets/ttys behind semaphores and device state, raising guest interrupts via `SetInterruptFlag` + `TriggerInterrupt` |
| CD media watcher (`media_thread` / `media_poll_func`) | open CD handles & mount queue | `SheepShaver/src/MacOSX/sys_darwin.cpp` polls IOKit media events via `CFRunLoopRun()` and forwards arrivals/removals through `SysMediaArrived`/`SysMediaRemoved` (`SheepShaver/src/Unix/sys_unix.cpp` → `MountVolume` / `is_media_present = false`, without calling `SetInterruptFlag`/`TriggerInterrupt`) |
| Opt-in diagnostic samplers (`gs_worker`, `s_xl_samp_thread`, `ns_ptch420_size_watch`) | telemetry counters / guest low-mem reads | armed only by explicit opt-in flags (`guest-cycle-sampler.inc`, `ppc-jit.cpp`, `rsrc_patches.cpp`); read-only sampling outside JIT cache emission |

Notes on non-threaded and offline-only modules on `origin/main`:
- **RPC control (`ns_rpc_server`):** runs **non-blocking on the SDL3 main thread** (`rpc_listen_socket_nb()` + `rpc_wait_dispatch()`/`rpc_dispatch()` in `SheepShaver/src/SDL/video_sdl3.cpp`, initialized in `main_unix.cpp`). `rpc_listen()` (`rpc_server_func` in `SheepShaver/src/Unix/rpc_unix.cpp`) has no active production callers.
- **I/O readahead & observer ring (`io_readahead_start`, `obs_ring_start`):** helper thread implementations in `src/machine/io_readahead.cpp` and `src/machine/obs_ring.cpp` are exercised only by their standalone machine tests (`test_io_readahead`, `test_obs_ring`) and are not wired into emulator startup on `origin/main`.

The JIT block-entry poll reads `spcflags`; the timer writes it atomically. This is the only hot
cross-thread pair, and it is lock-free and ordered.

### Why relaxed `spcflags` readers remain sound (`#717`, post-`#51`)

Now that `#51` replaced the broken no-op `spin_lock` around `InterruptFlags` with real `seq_cst`
atomic RMWs (explicit CAS loops with retry counters), the memory-ordering contract of
`basic_spcflags` (`spcflags.hpp`) can be stated cleanly by separating the single control-plane word
from any associated cross-thread payload (`#717`):

1. **Single-word modification-order coherence:** `basic_spcflags` stores a single
   `std::atomic<uint32>` word. Cross-thread writers publish bits via `fetch_or(..., release)` and
   clear via `fetch_and(..., release)`. Fast-path readers (`empty()`, `test()`, and the JIT
   block-entry/exit `ldr + tst` check) load with `memory_order_relaxed`, which still obeys C++
   modification-order coherence for the `spcflags` word itself and never tears or loses individual
   bits across concurrent producers.
2. **Three bit classes, separated by payload synchronization:**
   - **Class A — Control-only wake bits whose state lives in independent atomics**
     (`SPCFLAG_CPU_TRIGGER_INTERRUPT`, `SPCFLAG_CPU_HANDLE_INTERRUPT`, `SPCFLAG_CPU_EXEC_RETURN`,
     `SPCFLAG_CPU_TERMINAL_UNWIND`, `SPCFLAG_JIT_FLUSH_REQUEST`, `SPCFLAG_CPU_CLOCK_CHECKPOINT`):
     the `spcflags` bit only wakes `check_spcflags()`. Once there, `HandleInterrupt` / exception
     delivery reads `InterruptFlags` (`seq_cst` CAS RMWs) and dedicated release/acquire latches
     (`g_virt_clock.dec_pending`, `SheepExcExtPending`, `SheepExcHostIrqPending`). Correctness does
     not depend on the `spcflags` load forming a happens-before edge.
   - **Class B — Payload-gated wake bits** (`SPCFLAG_CPU_VIRT_EVENTS`,
     `SPCFLAG_CPU_STATE_SNAPSHOT`, `SPCFLAG_CPU_SFX_CAPSULE`): these bits signal separately
     published host-written mailboxes or rings. Their consumers inside `check_spcflags()` use
     `spcflags().test_acquire(...)` (`memory_order_acquire`) to pair with `set()`'s `release`
     before reading or clearing the payload.
   - **Class C — CPU-thread-only bits** (`SPCFLAG_JIT_EXEC_RETURN`, `SPCFLAG_CPU_VIRT_TICK`): set
     and consumed exclusively on `emul_thread`, so single-thread program order governs them.

Because Class B consumers enforce acquire ordering before reading payload and `InterruptFlags` is
independently `seq_cst`-atomic, keeping the hot `spcflags` poll `relaxed` avoids an acquire barrier
at every block boundary without reintroducing stale-payload reads.

## Why "pin to one core" doesn't apply here

“The JIT is multicore-sensitive” is false here:

- Guest execution is single-threaded, so there is **no guest-vs-guest memory
  race** for more cores to surface. Host I/O readers still need explicit
  synchronization or staging when they inspect guest-owned memory; native BAR0
  presentation is the concrete example.
- The one shared hot variable (`spcflags`) is `std::atomic` (this was deliberate work — the "P0d"
  change replaced an earlier spinlock; see `OPTIMIZATION-PLAN.md` §0d).
- Interrupt delivery is a signal, not shared mutable state read in a race.
- There is **no thread-affinity / `sched_setaffinity` / core-pinning code anywhere** — the design
  doesn't depend on core placement, so it neither needs nor benefits from pinning.

If pinning appears to fix a build, root-cause that bug; it does not confirm the folklore.

### Provenance of the folklore — and how to falsify our claim empirically

The advice traces to threads such as
[emaculation #7159](https://www.emaculation.com/forum/viewtopic.php?t=7159): on an **Intel Core
i5-2500 (Sandy Bridge), 32-bit Debian / Windows 7, Mac OS 7.5.3–9.0.4**, specific games crashed on
multicore that hadn't before — **Royal Flush** (pinball), **The Dig**, **A-Train** — and single-core
affinity fixed it. Note what that is: the **upstream x86 build** (the legacy dyngen/`kpx_cpu` JIT and
the host-thread interactions of that era), **not** our hand-written AArch64 JIT. It's real evidence
that *older builds had host-side races* — which is exactly why the lore exists — but it says nothing
about this fork's code, which the audit above shows is cleanly synchronized.

Use those games as a concurrency stress test on a busy multicore Apple Silicon host with
`NS_JIT_VERIFY`. Stability confirms the audit; a crash is a race to root-cause. They are tracked
in `docs/TESTING.md`.

## The one real caveat

**The JIT code cache is single-writer by *assumption*, not by lock.** Because compilation only ever
happens on `emul_thread`, there are intentionally **no locks** on:
- the cache write pointer `jit_cache_wp` (`ppc-jit.cpp`),
- the block-hash allocator `jit_bc_pool_next` and its bucket lists,
- the chain-site pool,
- and the W^X toggle, which on macOS is `pthread_jit_write_protect_np` — **per-thread** state.

This is **correct and optimal for a single writer** — it is not a latent bug. But it is the precise
reason that **adding a second thread that writes the JIT cache (e.g. background compilation, R9) is
not free**. Before any such thread is safe, in this order:

1. **R8 dual-W^X mapping** — replace the per-thread `pthread_jit_write_protect_np` toggle (which would
   collide between threads, flipping one thread's region to executable mid-write) with separate
   RW/RX address aliases.
2. **Atomic / locked cache allocation** — CAS or mutex around `jit_cache_wp` and `jit_bc_pool_next`
   so two compilers can't overwrite each other.
3. **Cross-thread invalidation** — SMC/`icbi` invalidation must reach a thread executing stale code.

This is the mechanical, code-grounded reason the multithreading dependency is **R8 → R9**, and it
lives in detail in [`../../docs/archive/2026-06/planning/MULTICORE-OFFLOAD-PLAN.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-06/planning/MULTICORE-OFFLOAD-PLAN.md)
(the "Concurrency baseline & Tier-1 prerequisites" section).

## FAQ

- **Should I pin SheepShaver to one core?** No. The design doesn't depend on core placement.
- **Is the JIT thread-safe?** The guest path is single-threaded *by design*; the cache has no locks
  *because it has exactly one writer*. Don't add a second writer without the R8→R9 prerequisites above.
- **Did the community "multicore sensitivity" reports apply to us?** No — older/upstream builds.
- **So adding worker threads is dangerous?** No — *I/O* helper threads (disk, net, blit, audio) are
  fine and partly already exist; they don't write the JIT cache. Only a second *compiler* thread hits
  the caveat.

## References

- `docs/archive/2026-06/planning/MULTICORE-OFFLOAD-PLAN.md` — the parallelism plan; this model is its foundation.
- `OPTIMIZATION-PLAN.md` §0d (atomic spcflags), R8 (dual W^X), R9 (background compile).
- Source of truth: `main_unix.cpp` (threads, `TriggerInterrupt`, `InterruptFlags`),
  `kpx_cpu/src/cpu/spcflags.hpp` (atomic spcflags), `ppc-cpu.cpp` (`s_active_cpu`),
  `ppc-jit.cpp` (cache write pointer / pools), `jit-target-cache.hpp` (per-thread W^X toggle),
  `video_x.cpp` (`frame_buffer_lock`).
