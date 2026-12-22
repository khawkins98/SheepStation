# Wave 1 (`#157` B) Live 9.2.2 x v02.28 Read-API Qualification Receipt

> **Status:** `VERIFIED` (`n=2` interleaved `C1, T1, C2, T2`) · **Date:** 2026-12-22 · **Branch:** `rc4/w1-read-qual-922`

## 1. Exact Arm & Binary Identity

- **OS & ROM:** `Mac OS 9.2.2` (`[SYSV] osVersion=0x0922 (9.2.2)`) x `v02.28` ROM (`md5=d69b40cf8fe0fa00c98c75dd41e888d4`, `decoded-sha256=7d40a03654aadaec731e98ae797b219f613284cb54ac7722b6c03aaa3f9f6fb7`)
- **VM Policy & Architecture:** `Coherent Memory` (`[ARCHITECTURE] architecture=coherent source=default rom=v02.28 vm=on xlate=requested`), `[VM-STATE] policy=guest-controlled source=default(scope=exact-v02.28/coherent/256MiB) (#1897, #3451)`, `[XLATE] REPORT armed=1`
- **Boot Medium:** Private per-run APFS `cp -c` clone of `disk-apps-922` (`/Users/Shared/macemu/macos922-productivity-photoshop701-appleworks62.dsk`, `size=2147483648`, `file=16777231:380937818`)
- **Profile:** `newworld-native-product-v0228` (`HARNESS_DIAGNOSTICS=0`)
- **Binary:**
  - `sha256`: `b64617b77d719f7442762f2334e4af3de6f72d078f97a59da9ffbaeb20113f95`
  - `binary_md5`: `369ed814d4709d18702a273e5888de52`
  - `binary_build_id`: `macho-loaded-v1:2b0c1aec0deb64d161c0452514970f43387b3afb5c7bd0f0269a5433ae58b468`
- **Host Concurrency & Identity Binding:** Every boot held `SheepShaver/tools/ns-host-lease shared` and bound strictly via `exact_lease_identity()` (`wrapper_pid`, `emu_pid`, `start`, `rundir`, `binary`, `label`) plus kernel `RpcClient.peer_pid() == emu_pid` verification (no log-scraping).

## 2. Per-Boot Receipts (`C1, T1, C2, T2`)

| Run | Mode | Lease Token (`start:run`) | `emu_pid` | `boot_sig` | `ss-fastpath.py` | `DSErrCode [$AF0]` | Shutdown |
|---|---|---|---|---|---|---|---|
| `C1` (`unarmed-1`) | Unarmed (`HARNESS_DIAGNOSTICS=0`) | `1797899701:20261222-013501.61173` | `61486` | `ce38da69558c` | `LIVE` (`883,494,770` hits / `10,431,146` mask misses; `0` HB OFF) | `0000` (queries + `[POWER-RECEIPT]`) | `exited` (`2.4 s`, `EXIT=0 TIMED_OUT=0`, `Shutdown complete.`) |
| `T1` (`armed-1`) | Armed (`NS_UI_FOREGROUND_SNAPSHOT=1`, `NS_UI_PROCESS_CENSUS=1`, `NS_UI_PROCESS_CENSUS_GUEST_FULL=1`) | `1797899739:20261222-013538.66989` | `67292` | `86c025ca3028` | `LIVE` (`1,036,612,067` hits / `10,449,166` mask misses; `0` HB OFF) | `0000` (queries + `af0_before=0000` / `af0_after=0000` + `[POWER-RECEIPT]`) | `exited` (`2.4 s`, `EXIT=0 TIMED_OUT=0`, `Shutdown complete.`) |
| `C2` (`unarmed-2`) | Unarmed (`HARNESS_DIAGNOSTICS=0`) | `1797899772:20261222-013612.68818` | `69141` | `d66ef538fb21` | `LIVE` (`1,010,913,323` hits / `10,059,636` mask misses; `0` HB OFF) | `0000` (queries + `[POWER-RECEIPT]`) | `exited` (`2.6 s`, `EXIT=0 TIMED_OUT=0`, `Shutdown complete.`) |
| `T2` (`armed-2`) | Armed (`NS_UI_FOREGROUND_SNAPSHOT=1`, `NS_UI_PROCESS_CENSUS=1`, `NS_UI_PROCESS_CENSUS_GUEST_FULL=1`) | `1797899808:20261222-013648.71733` | `72020` | `f7bb06fd95a6` | `LIVE` (`1,051,226,705` hits / `10,582,118` mask misses; `0` HB OFF) | `0000` (queries + `af0_before=0000` / `af0_after=0000` + `[POWER-RECEIPT]`) | `exited` (`2.4 s`, `EXIT=0 TIMED_OUT=0`, `Shutdown complete.`) |

## 3. Measured Results & Idle/Query Cost

### Idle CPU Cost (`GET_STATS` `cpu_pct`, 5x 1 s samples before and after queries)

- `C1` (unarmed): before `[102, 67, 7, 6, 5]` (median `7%`, settled `5-6%`); after `[7, 3, 4, 5, 3]` (median `4%`).
- `T1` (armed): before `[63, 4, 3, 4, 5]` (median `4%`); after `[3, 3, 3, 4, 4]` (median `3%`).
- `C2` (unarmed): before `[48, 3, 2, 4, 3]` (median `3%`); after `[3, 2, 3, 3, 3]` (median `3%`).
- `T2` (armed): before `[17, 4, 4, 3, 4]` (median `4%`); after `[6, 2, 4, 4, 3]` (median `4%`).
- **Outcome:** Zero measurable idle CPU overhead when armed (`ns_ui_snapshot_mailbox_pending()` performs one relaxed atomic load while idle).

### RPC Query Latencies & Outcomes

- **Plain `UI_SNAPSHOT` (10 queries/boot):**
  - `C1`: median `6.55 ms` (`frontApp='Finder'`)
  - `T1`: median `7.28 ms` (`frontApp='Control Strip Extension'`)
  - `C2`: median `7.87 ms` (`frontApp='Control Strip Extension'`)
  - `T2`: median `7.48 ms` (`frontApp='Control Strip Extension'`)
- **`ownership:"foreground-v1"` (5 queries/boot):**
  - `C1`: 5/5 `UNAVAILABLE`, `reason="disabled"`, 0 guest calls (`3.45, 6.32, 10.55, 7.32, 9.09 ms`, median `7.32 ms`)
  - `T1`: 5/5 `QUALIFIED`, `reason="stable-foreground"`, `Finder` (`4d414353`), `5` queries / `50` chunks (`2` queries / `20` chunks per background deferral), `guardsValid=true`, `disposalErr=0` (`157.2, 2.75, 6.24, 7.47, 11.2 ms`, median `7.47 ms`)
  - `C2`: 5/5 `UNAVAILABLE`, `reason="disabled"`, 0 guest calls (`7.59, 8.78, 8.6, 7.65, 8.26 ms`, median `8.26 ms`)
  - `T2`: 5/5 `QUALIFIED`, `reason="stable-foreground"`, `Finder` (`4d414353`), `5` queries / `50` chunks, `guardsValid=true`, `disposalErr=0` (`206.67, 15.05, 16.78, 16.74, 17.52 ms`, median `16.78 ms`)
- **`processes:"census-v1"` (5 queries/boot):**
  - `C1`: 5/5 `UNAVAILABLE`, `complete=false`, `reason="disabled"`, 0 guest calls (`6.52, 10.85, 5.67, 10.7, 7.06 ms`, median `7.06 ms`)
  - `T1`: 5/5 `COMPLETE`, `complete=true`, `reason="end-of-list"`, `terminalErr=-600`, `terminalPSN=[0,0]`, 5 canonical processes (`Application Switcher`, `Control Strip Extension`, `FBC Indexing Scheduler`, `Folder Actions`, `Finder`), `current==front==[0, 32964609]`, `13` queries / `130` chunks, `guardsValid=true`, `disposalErr=0`, `af0_before=0000`, `af0_after=0000` (`8.43, 10.74, 17.35, 17.23, 15.38 ms`, median `15.38 ms`)
  - `C2`: 5/5 `UNAVAILABLE`, `complete=false`, `reason="disabled"`, 0 guest calls (`8.77, 8.74, 7.93, 8.9, 6.98 ms`, median `8.74 ms`)
  - `T2`: 5/5 `COMPLETE`, `complete=true`, `reason="end-of-list"`, `terminalErr=-600`, `terminalPSN=[0,0]`, 5 canonical processes, `current==front==[0, 32964609]`, `13` queries / `130` chunks, `guardsValid=true`, `disposalErr=0`, `af0_before=0000`, `af0_after=0000` (`18.23, 8.02, 8.55, 4.49, 13.22 ms`, median `8.55 ms`)
- **Negative control (invalid combined `processes` + `ownership`):**
  - All 4 boots returned `{"schemaVersion":1,"nonce":"...","snapshotStatus":"UNAVAILABLE","snapshotReason":"invalid-request"}`.

## 4. Armed Release Session Policy Verdict

`processes:"census-v1"` (and `ownership:"foreground-v1"`) is **QUALIFIED** to be enabled for armed release sessions on `Mac OS 9.2.2` x `v02.28`, subject to the explicit bounds documented in [`SheepShaver/docs/UI-INTROSPECTION.md`](../../SheepShaver/docs/UI-INTROSPECTION.md#live-922-x-v0228-qualification--armed-release-policy):
default-off when automation/MCP is disabled, per-session opt-in arming behind `NS_CONSOLE_OWNER_PID`, `OP_IDLE_TIME` post-`[READY]` execution only, 240-byte guest-owned `NewPtrSysClear`/`DisposePtr` + `0xa5` guards + `64`-process / `131`-query cap, `3500 ms` mailbox timeout, and `host_initiated_guest_query` capability-tier labeling.
