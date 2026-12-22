# Wave 4 C2 Cooperative Guest Agent Qualification Receipt (#159)

- **Branch:** `rc4/w4-guest-agent-c2` (synced with Wave 3 AWACS hotfix `af674f8b`)
- **Platform / ROM / Profile:** `Mac OS 9.2.2` (`[SYSV] osVersion=0x0922 (9.2.2)`) x `v02.28` (`newworld-native-product-v0228`, `NS_UI_AUTH=1`, `NS_UI_FOREGROUND_SNAPSHOT=1`, `NS_UI_PROCESS_CENSUS=1`, `NS_UI_PROCESS_CENSUS_GUEST_FULL=1`, `NS_SDL_HIDE_WINDOW=1`)
- **Base medium:** Private per-leg clones of `disk-apps-922` (`macos922-productivity-photoshop701-appleworks62.dsk`), plus generated `SheepShaver/build/guest-tools/sheepstation-guest-tools.img` (`disc_version: 14`)
- **Retained qualification packet:** `/Users/Shared/macemu/dumps/2026-12-22-w4-guest-agent-c2/` (contains `live-results.json`, `phase0..3.json`, `ui/` snapshot artifacts, and `slots/*/{boot.log,jit_diag.log,verdict,lease}`)
- **Important tier boundary:** All `GUEST_AGENT_REQUEST` (`RPC_METHOD_GUEST_AGENT_REQUEST = 75`) replies carry `"trust": "guest-cooperative"` and `"cooperative_only": true`. Foreground switches, process exits, clean shutdowns, `DSErrCode [$AF0]`, and `ss-fastpath.py` state were independently verified via host-observed `UI_SNAPSHOT` (`foreground-v1`, `census-v1`), `[CUDA]` powerdown/reset logs, and `boot.log` observers.

---

## 1. Live Boot & Session Matrix (`Mac OS 9.2.2 x v02.28`)

| Leg | ROM x VM policy/state x medium | `exact_lease_identity()` / `emu_pid` | Top-level verdict | `shutdown=...` | `dserr=...` / `[$AF0]` | `ss-fastpath.py` state |
|---|---|---|---|---|---|---|
| **Phase 0: Uninstalled baseline + Setup Agent install** | `v02.28` x `vm-on(guest-controlled, started)` x `disk-apps-922` clone | `1797953747:20261222-163547.81674` (`emu_pid=81937`) | PASS | `clean` (`POWERDOWN` ack, `exit=0`) | `0000` (`ui_dserr=['0000']`, 0 transitions) | `LIVE` (`1,052,203,460` hits, `0` off) |
| **Phase 1: Installed + Host unarmed** | `v02.28` x `vm-on(guest-controlled, started)` x installed clone | `1797953841:20261222-163721.82952` (`emu_pid=83217`) | PASS | `clean` (`POWERDOWN` ack, `exit=0`) | `clean` (0 `$AF0` transitions) | `LIVE` (`645,551,520` hits, `0` off) |
| **Phase 2: Armed VM-on verbs + Restart + Sleep/Wake + Save Snapshot** | `v02.28` x `vm-on(guest-controlled, started)` x installed clone | `1797953897:20261222-163817.84208` (`emu_pid=84475`, preserved across Restart) | PASS | `clean` (`POWERDOWN` ack, `exit=0`) | `0000` (`ui_dserr=['0000']`, 0 transitions) | `LIVE` (`1,292,972,964` hits, `0` off) |
| **Phase 2b: Snapshot Restore (`NONCE_A -> NONCE_B`)** | `v02.28` x `vm-on(guest-controlled)` snapshot restore x pre-shutdown clone | `1797954065:20261222-164105.93599` (`emu_pid=93889`) | PASS | `clean` (`POWERDOWN` ack, `exit=0`) | `clean` (0 `$AF0` transitions) | `LIVE` (`32,618,639` hits, `0` off) |
| **Phase 3: Armed VM-off verbs + Restart** | `v02.28` x `vm-off(hybrid, declined)` x installed clone | `1797954086:20261222-164125.95796` (`emu_pid=96366`, preserved across Restart) | PASS | `clean` (`POWERDOWN` ack, `exit=0`) | `0000` (`ui_dserr=['0000']`, 0 transitions) | `LIVE` (`809,582,102` hits, `0` off) |

Notes on `boot.log` readiness:
- Phase 0 settled at `[READY] desktop settled frontApp='Finder' menubar=20 modal=0 ticks=1813 (30.2s)`.
- Phase 1 settled at `[READY] desktop settled frontApp='Finder' menubar=20 modal=0 ticks=1140 (19.0s)`.
- Phase 2 settled pre-Restart at `ticks=1333 (22.2s)` and post-Restart at `ticks=1143 (19.1s)`.
- Phase 2b restored `[SNAPSHOT-RESTORE] status=ok ... digest=6e91d6f7b204186437ba272b1cba184ef4bfa23e30ead848863721890690c99a ram_mmap=1 clock_policy=resync_rtc mac_override=none ms=4275` and settled at `ticks=2306 (38.4s)`.
- Phase 3 settled pre-Restart at `ticks=3990 (66.5s)` and post-Restart at `ticks=1998 (33.3s)`.

---

## 2. Cooperative Verb, Negative, Restart & Snapshot Receipts

### 2.1 Installation & Unarmed Gating (Phase 0 & Phase 1)

- **Agent-absent before install (Phase 0, host armed):** `list_finder_windows` returned `ok=false, outcome="agent-absent", trust="guest-cooperative", detail="no guest agent poll observed in current boot generation"`.
- **In-guest opt-in install (Phase 0):** Inserted `sheepstation-guest-tools.img` (`disc_version: 14`), opened `SheepStation Guest Tools:SheepStation Agent:Setup Agent`, accepted completion dialog (`"installed"`), closed back to desktop. `SheepStation Agent` (`APPL/NSGA`) launched immediately and answered `list_finder_windows` (`outcome="ok"`, `os_err=0`).
- **Host unarmed refusal (Phase 1, agent installed & running):** With `NS_GUEST_AGENT_ARM` unset, both `list_finder_windows` and `open` (`SimpleText`) returned `ok=false, outcome="refused", detail="agent-unarmed", trust="guest-cooperative"`.

### 2.2 Full Verb & Negative Matrix (Both VM-on Phase 2 & VM-off Phase 3)

Every case below executed identically and passed on **both** `vm-on(guest-controlled, started)` (`Phase 2`) and `vm-off(hybrid, declined)` (`Phase 3`):

| Operation / Case | Expected & Observed Reply (`trust="guest-cooperative"`) | Independent Host Witness |
|---|---|---|
| `open` (`kind="app"`, `SimpleText` / `'ttxt'`) | `ok=true, outcome="ok", os_err=0` | `UI_SNAPSHOT(ownership="foreground-v1")` confirmed `ownerProcess` = `SimpleText` |
| `activate` (`Finder` / `'MACS'`) | `ok=true, outcome="ok", os_err=0` | `UI_SNAPSHOT(ownership="foreground-v1")` confirmed `ownerProcess` = `Finder` |
| `list_finder_windows` (`max_windows=16`) | `ok=true, outcome="ok", count=1`, window `"untitled"` (`bounds={top:47,left:13,bottom:265,right:417}, visible=true`) | Matched open Finder window `"untitled"` |
| `activate` (`SimpleText` / `'ttxt'`) | `ok=true, outcome="ok", os_err=0` | `UI_SNAPSHOT(ownership="foreground-v1")` confirmed `ownerProcess` = `SimpleText` |
| `quit` clean (`SimpleText` / `'ttxt'`) | `ok=true, outcome="ok", os_err=0` | `UI_SNAPSHOT(processes="census-v1")` confirmed `SimpleText` exited |
| `open` (`kind="doc"`, `untitled:Applications (Mac OS 9):Apple Extras:ColorSync Extras:AppleScript Files:Sample Scripts ReadMe`, `app_creator='ttxt'`) | `ok=true, outcome="ok", os_err=0` | `UI_SNAPSHOT(ownership="foreground-v1")` confirmed `SimpleText` active |
| `quit` dirty (`Script Editor` / `'ToyS'` with unsaved edits) | **`ok=false, outcome="guest-error", os_err=-1712, detail="guest-error(-1712)"`** (120-tick `AESend` timeout) | Agent stayed unwedged (`list_finder_windows` returned `ok=true` immediately while modal was visible); `Cmd+D` dismissed Save modal and `processCensus` confirmed exit. Note: `SimpleText` (`'ttxt'`) itself returns `noErr` from `kAEQuitApplication` before showing its `"Save changes?"` alert on its main event loop. |
| `quit` refused targets (`Finder` `'MACS'`, self `'NSGA'`) | `ok=false, outcome="refused"` (`"refused to quit Finder"`, `"refused to quit SheepStation Agent"`) | Both Finder and `SheepStation Agent` remained running |
| Unlisted verb (`"shell_exec"`) | `ok=false, outcome="refused", detail="unlisted verb"` | Refused host-side before guest queue |
| Unix path refusal (`"/etc/passwd"`) | `ok=false, outcome="refused", detail="hfs_path must be an HFS path containing ':'"` | Refused host-side before guest queue |
| RPC correlation nonce echo | `ok=true, outcome="ok", nonce="aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"` | Echoed caller correlation token verbatim |
| Nonexistent HFS doc (`"untitled:DoesNotExist999"`) | `ok=false, outcome="guest-error", os_err=-43, detail="guest-error(-43)"` | Classic Mac OS `fnfErr (-43)` surfaced cleanly |

### 2.3 Restart, Host Sleep/Wake, and Snapshot Restore (#159 AC #5)

- **Guest Restart (`Special -> Restart`):** Preserved `emu_pid` and exact lease identity (`Phase 2`: `84475`, `Phase 3`: `96366`). `EmulOpResetGuestServices` cleared pre-reset session state, `SheepStation Agent` auto-launched from `Startup Items` on the new boot generation, and `list_finder_windows` + `open` (`Sample Scripts ReadMe`) + `quit` (`SimpleText`) all returned `ok=true, outcome="ok"` on both VM-on and VM-off.
- **Host VM Sleep/Wake (`SET_VM_SLEEP(1)` -> `SET_VM_SLEEP(0)` in Phase 2):** Host bridge quiesced/resumed cleanly (`{"ok":true,"sleeping":true}` -> `{"ok":true,"sleeping":false}`), and post-wake `list_finder_windows` returned `ok=true, outcome="ok"`.
- **Snapshot Save + Restore (`NONCE_A -> NONCE_B` in Phase 2b):**
  - Saved snapshot `d875442b-42ac-4932-93d8-184fd6477da4` (`SAVE_SNAPSHOT`).
  - Restored into a fresh VM armed with `NONCE_B = fedcba9876543210fedcba9876543210`.
  - Pre-snapshot guest RAM holding `NONCE_A` hit `[GUEST-AGENT] poll refused: nonce mismatch (#1)` (`NS_GA_RESULT_BAD_NONCE`), automatically re-fetched `NONCE_B` via `0xfe67` `[SHEEPSTATION-AGENT]nonce part=<0|1|2>`, and completed `list_finder_windows`, `open` (`SimpleText`), and `quit` (`SimpleText`) with `ok=true, outcome="ok"`.

---

## 3. Idle Cost Receipt (`GUEST-AGENT-DESIGN.md` §3.2)

Measured over `15.0s` desktop-idle windows on `Mac OS 9.2.2 x v02.28` (`vm-on(guest-controlled, started)`):

| Configuration | Window (s) | JIT `blocks` delta | Host `rpc cpu_pct` (start -> end) | `ps` CPU time delta (s) / core % | `ss-fastpath.py` |
|---|---|---|---|---|---|
| **Uninstalled (host armed, agent absent)** (`Phase 0`, +12s settle) | `15.016` | `+330` (`156284 -> 156614`) | `4% -> 7%` | `0.87s` (`5.79%` core) | `LIVE` |
| **Installed + Host unarmed** (`Phase 1`, 1s cadence poll skip) | `15.002` | `+354` (`145491 -> 145845`) | `9% -> 16%` | `2.31s` (`15.40%` core) | `LIVE` |
| **Installed + Host armed** (`Phase 2`, 4 Hz `WaitNextEvent`, +12s settle) | `15.001` | `+374` (`146584 -> 146958`) | `12% -> 10%` | `2.03s` (`13.53%` core) | `LIVE` |

Summary: With `SheepStation Agent` installed and armed at idle (`4 Hz` `WaitNextEvent` cadence), JIT dispatch delta was `+20` blocks over installed-unarmed (`+44` blocks over uninstalled) over a `15s` window (`10-13.5%` vs `9-16%` installed-unarmed), with `ss-fastpath.py` remaining `LIVE` (`0` off checks) and zero `DSErrCode` transitions across all boots.
