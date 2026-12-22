# Wave 4 VNC Retirement Live Receipt (`#156` A Steps 3-4)

This receipt records the matched VNC-vs-SHM live controls executed **before** flipping `resolve_console_transport()` to `"shm"` or removing `vncdotool` (Step 3), followed by the `--without-vnc` live qualification matrix (Step 4).

All runs used `Mac OS 9.2.2` (`[SYSV] osVersion=0x0922 (9.2.2)`) with `rom=v02.28`, profile `newworld-native-product-v0228`, host lock `/tmp/ns-boot-flock` (`ns-boot-lock.sh shared`), and private per-run CoW disk clones.

## 1. Step 3 Matched VNC-vs-SHM Live Controls (pre-flip)

Seed medium for Hosted OpenGL and Quake III controls:
- Private CoW seed `/tmp/ns-w4-hgl-seed.dsk` cloned from `quake-control-51d707e0.sheepvm/system.dsk` (`size=7794071040`, `mtime_ns=1797840811148790784`).

### 1.1 Hosted OpenGL Pixel Probe (`run_host_opengl_pixel.py`, `--display sheepstation --guest-vm on`)

| Arm | `console_transport` | Condition (`ROM x VM policy/state x private medium`) | Verdict | Shutdown & `[$AF0]` / `dserr` | `ss-fastpath.py` | `exact_lease_identity` |
|---|---|---|---|---|---|---|
| `gl-vnc` | `vnc` | `rom=v02.28` (`osVersion=0x0922`) x `policy=guest-controlled state=guest-controlled vmStarted=True` x private `/tmp/ns-w4-step3/gl-vnc/system.dsk` | `PASS` (`swaps=6`, `rejected=0`) | `powerdown=True`, `exit_code=0`, `slot_outcome=exit:0`; `dserr=clean (codes=[])`, `[UI-AUTH] AF0-LIVE` clean (`0000->ffff->0000`) | `LIVE` (`probe_hits=437178911`, `mask_miss_pct=1.8`, `off_checks=0`) | `emu_pid=46518`, `start_token=1797950443:20261222-154042.45765`, `rundir=/tmp/ss-slots/slot0/runs/20261222-154042.45765` |
| `gl-shm` | `shm` | `rom=v02.28` (`osVersion=0x0922`) x `policy=guest-controlled state=guest-controlled vmStarted=True` x private `/tmp/ns-w4-step3/gl-shm/system.dsk` | `PASS` (`swaps=6`, `rejected=0`) | `powerdown=True`, `exit_code=0`, `slot_outcome=exit:0`; `dserr=clean (codes=[])`, `[UI-AUTH] AF0-LIVE` clean (`0000->ffff->0000`) | `LIVE` (`probe_hits=552614458`, `mask_miss_pct=1.4`, `off_checks=0`) | `emu_pid=35952`, `start_token=1797952562:20261222-161601.35568`, `rundir=/tmp/ss-slots/slot1/runs/20261222-161601.35568` |

### 1.2 Quake III Arena Timedemo (`run_quake3_demo.py --renderer host-opengl --display sheepstation --guest-vm on`)

| Arm | `console_transport` | Condition (`ROM x VM policy/state x private medium`) | Verdict | Shutdown & `[$AF0]` / `dserr` | `ss-fastpath.py` | `exact_lease_identity` |
|---|---|---|---|---|---|---|
| `q3-vnc` | `vnc` | `rom=v02.28` (`osVersion=0x0922`) x `policy=guest-controlled state=guest-controlled vmStarted=True` x private `/tmp/ns-w4-step3/q3-vnc/system.dsk` | `PASS` (`median_fps=46.8`, `frames=1346`, `swaps=4722`, `rejected=0`, `scene_content_tiles=8`) | `powerdown=True`, `exit_code=0`, `slot_outcome=exit:0`; `dserr=clean (codes=[])`, `[UI-AUTH] AF0-LIVE` clean (`0000->ffff->0000`, `HOLD value=0000`) | `LIVE` (`probe_hits=1018720951`, `mask_miss_pct=0.8`, `off_checks=0`) | `emu_pid=98297`, `start_token=1797951881:20261222-160440.98010`, `rundir=/tmp/ss-slots/slot0/runs/20261222-160440.98010` |
| `q3-shm` | `shm` | `rom=v02.28` (`osVersion=0x0922`) x `policy=guest-controlled state=guest-controlled vmStarted=True` x private `/tmp/ns-w4-step3/q3-shm/system.dsk` | `PASS` (`median_fps=72.7`, `frames=1346`, `swaps=4693`, `rejected=0`, `scene_content_tiles=6`) | `powerdown=True`, `exit_code=0`, `slot_outcome=exit:0`; `dserr=clean (codes=[])`, `[UI-AUTH] AF0-LIVE` clean (`0000->ffff->0000`, `HOLD value=0000`) | `LIVE` (`probe_hits=948831834`, `mask_miss_pct=0.8`, `off_checks=0`) | `emu_pid=29771`, `start_token=1797952378:20261222-161258.29464`, `rundir=/tmp/ss-slots/slot1/runs/20261222-161258.29464` |

### Defects Isolated During Step 3 Matched Controls (Fixed Before Step 4)
1. **Nested `LeaseBoundClient` in SHM `RpcConsole` (`sse2e/session.py`, `sse2e/driver.py`)**: `GuestSession.attach_console()` and `UiDriver._acquire_vnc()` passed `LeaseBoundClient(RpcClient)` into `RpcConsole`, causing every individual `input_key`/`input_pointer`/`input_button` RPC inside `type_text("TestOut")` to run two `ps(1)` lease censuses (18.62s for 7 characters), breaking Finder type-ahead selection. Unwrapping the inner `LeaseBoundClient` while keeping the outer `LeaseBoundClient(RpcConsole)` preserved lease binding around every `RpcConsole` operation and dropped `gl-shm` end-to-end runtime to 65s.
2. **Pre-staged stale frame in `take_console_frame()` (`SheepShaver/src/SDL/video_sdl3.cpp`)**: `take_console_frame()` unconditionally set `s_console_frame_requested = true` even when returning a consumed frame, causing `sample_console_frame_locked()` to pre-stage a frame immediately after the previous capture that was then returned as stale pixels to a later `capture_region()` call (`q3-shm` initially captured the pre-demo console over the main menu during `demo001`). Sampling is now armed only while a request is awaiting a frame, and any unconsumed frame older than 2s is discarded as stale.
