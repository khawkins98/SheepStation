# Post-1.0 Networking Migration Blueprint: `libslirp` and `passt`

> **Status:** Design blueprint (post-1.0) · **Scope:** Replacing vendored `SheepShaver/src/slirp/` with upstream `libslirp` (`BSD-3-Clause`) and adding rootless Linux `passt` / `pasta` (`GPL-2.0-or-later` / `BSD-3-Clause`) alongside VDE/TAP.
> **Licence note:** `libslirp` (`BSD-3-Clause`) and `passt` (`GPL-2.0-or-later` / `BSD-3-Clause`) are referenced as architectural targets only; no external source is copied here.

## 1. Why migrate off vendored `SheepShaver/src/slirp/`

SheepStation currently embeds the 25-year-old forked `slirp` C stack under [`SheepShaver/src/slirp/`](../../SheepShaver/src/slirp/slirp.c). While pre-1.0 hardening fixed specific TCP/reassembly and DNS defects (verified by [`test_slirp_egress_and_dns.py`](../../SheepShaver/tools/tests/test_slirp_egress_and_dns.py) and `test_slirp_reass_asan.py`), keeping a forked in-tree TCP/IP NAT stack carries three long-term liabilities:

1. **Security & RFC maintenance burden:** Every IPv4/ICMP/TCP/UDP parser, fragment reassembly, and DNS proxy defect must be patched by hand instead of tracking upstream `libslirp` (`gitlab.freedesktop.org/slirp/libslirp`).
2. **Global mutable state & single-instance assumptions:** [`SheepShaver/src/slirp/libslirp.h`](../../SheepShaver/src/slirp/libslirp.h) exposes process-global state (`slirp_init`, `slirp_select_fill`, `slirp_select_poll`, `slirp_input`, global `tcb` / `udb` / `dns_addr` / `special_addr` / `alias_addr`). Upstream `libslirp` isolates each guest instance behind an opaque `Slirp *` handle and explicit `SlirpCb` callbacks.
3. **Host socket / proxy inflexibility:** Linux rootless bridged/host-integrated networking (`passt` / `pasta`) cannot reuse raw `slirp` pipes without an explicit L2 frame backend in [`SheepShaver/src/Unix/ether_unix.cpp`](../../SheepShaver/src/Unix/ether_unix.cpp).

---

## 2. Current SheepStation Hooks in `SheepShaver/src/slirp/` & `ether_unix.cpp`

Any replacement for vendored `SheepShaver/src/slirp/` MUST preserve four existing product behaviours that are wired directly into `SheepShaver/src/slirp/` today:

| Hook / Behaviour | Current Implementation | Contract to Preserve |
|---|---|---|
| **Frame RX/TX & select loop** | [`SheepShaver/src/Unix/ether_unix.cpp`](../../SheepShaver/src/Unix/ether_unix.cpp): `slirp_receive_func`, `slirp_can_output`, `slirp_output`, `slirp_input`, `slirp_select_fill`, `slirp_select_poll`, `slirp_add_redirs`, `slirp_add_redir`. Bridges GMAC frames via `bridge_active()`, `bridge_tx_drain_slirp()`, `bridge_rx_offer()`, `bridge_rx_flush()`, and `bridge_wake_fd()`. | Single-thread `libslirp` ownership; GMAC lock order `GMAC region -> bridge_txq_lock` never held across `slirp_output` -> `bridge_rx_offer()`. |
| **SheepSSL HTTPS bridge (port 443 & CA `10.0.2.2:4430`)** | [`SheepShaver/src/slirp/tcp_subr.c`](../../SheepShaver/src/slirp/tcp_subr.c) (`tcp_fconnect`) calls `sheepssl_route(so->so_faddr.s_addr, so->so_fport, special_addr.s_addr, CTL_ALIAS)` and `sheepssl_attach(...)` inside `#ifdef ENABLE_SHEEPSSL` (defined in [`SheepShaver/src/sheepssl/sheepssl.h`](../../SheepShaver/src/sheepssl/sheepssl.h) and [`SheepShaver/src/sheepssl/sheepssl_bridge.cpp`](../../SheepShaver/src/sheepssl/sheepssl_bridge.cpp)). [`SheepShaver/src/slirp/socket.c`](../../SheepShaver/src/slirp/socket.c) also calls `sheepssl_dns_observe(...)` and `sheepssl_test_dns_addr(...)` on DNS responses. | Port 443 TLS interception and `http://10.0.2.2:4430/sheepssl-ca.crt` local CA fetch over an `AF_UNIX` `socketpair`, plus passive DNS name-to-IP learning for multi-name leaf certificates. |
| **In-process PDF LPD printer (`10.0.2.2:515`)** | [`SheepShaver/src/slirp/tcp_subr.c`](../../SheepShaver/src/slirp/tcp_subr.c) (`tcp_fconnect`) calls `host_service_attach(so->so_faddr.s_addr, so->so_fport, special_addr.s_addr, CTL_ALIAS)` (from [`SheepShaver/src/printer/printer_lpd.cpp`](../../SheepShaver/src/printer/printer_lpd.cpp) / [`printer_policy.cpp`](../../SheepShaver/src/printer/printer_policy.cpp)), returning an `AF_UNIX` `socketpair` fd or `HOST_SERVICE_ATTACH_REFUSED` (`-2`). Output folder policy (`PRINTER_PREF`, `PRINTER_DIR_PREF`, `default_printer_dir`) is managed in [`SheepStation/src-tauri/src/printer.rs`](../../SheepStation/src-tauri/src/printer.rs). | Always-built (independent of `ENABLE_SHEEPSSL`) LPD/LPR interception at `10.0.2.2:515` without binding a host TCP port; concurrency-cap refusal returns `ECONNREFUSED` rather than falling through to host `127.0.0.1:515`. |
| **Rate-limited host DNS refresh** | [`SheepShaver/src/slirp/slirp.c`](../../SheepShaver/src/slirp/slirp.c) implements `slirp_get_dns_addr()` (`SLIRP_DNS_REFRESH_MS = 10000u`), re-reading `/etc/resolv.conf` in `get_dns_addr()` and retaining the previous valid `dns_addr` across transient empty/missing reads; called in `tcp_subr.c` and `socket.c` for `CTL_DNS`. | VPN/Wi-Fi network changes reach running Mac OS 9 guests within 10 s without failing on empty transient `resolv.conf` states. |

---

## 3. Mapping onto Upstream `libslirp` (`BSD-3-Clause`)

Upstream `libslirp` (>= 4.7) decouples guest frame I/O, timers, and polling from OS event loops via `SlirpConfig` and `SlirpCb`:

1. **Instance lifecycle (`ether_init` / `ether_exit` / `EtherResetHostTransport`):**
   - Replace global `slirp_init()` with `slirp_new(&cfg, &cbs, opaque)` configured with `vnetwork = 10.0.2.0`, `vnetmask = 255.255.255.0`, `vhost = 10.0.2.2` (`CTL_ALIAS`), `vdhcp_start = 10.0.2.15`, `vnameserver = 10.0.2.3` (`CTL_DNS`), and `slirp_cleanup(slirp)` on `ether_exit()`.
   - On `EtherResetHostTransport()` (same-PID guest Restart), tear down and recreate the `Slirp *` instance alongside `sheepssl::runtime_restart()` and `printer::runtime_restart()` so stale TCP state cannot survive across guest generations.
2. **Callbacks (`SlirpCb`):**
   - `send_packet(buf, len, opaque)` -> replaces `slirp_output()`, forwarding frames to `bridge_rx_offer()` (when `bridge_active()`) or `slirp_output_fd`.
   - `guest_error(msg, opaque)` -> routes to SheepShaver's `fprintf(stderr, "[SLIRP] ...")` log budget.
   - `clock_get_ns(opaque)` -> wraps monotonic `GetTicks_usec() * 1000` (or `clock_gettime(CLOCK_MONOTONIC)`).
   - `timer_new` / `timer_free` / `timer_mod` -> drives `libslirp` timers inside `slirp_receive_func()`'s `poll()` loop using computed `next_timeout_ms`.
   - `register_poll_fd` / `unregister_poll_fd` -> replaces `FD_SET` traversal in `slirp_select_fill()`, feeding `poll()` in `slirp_receive_func()` cleanly (`slirp_pollfds_fill` + `slirp_pollfds_poll`).
3. **Preserving SheepSSL (443 / 4430) & LPD Printer (`10.0.2.2:515`) without patching upstream `libslirp`:**
   - **Preferred clean-seam approach (`slirp_add_guestfwd()` / `slirp_add_unix()` adapter to the existing `socketpair` contract):**
     - SheepStation's `host_service_attach()` (LPD `10.0.2.2:515`) and `sheepssl_attach()` (`10.0.2.2:4430` CA fetch and port 443 HTTPS) currently return an in-memory `AF_UNIX` `socketpair` fd directly to `tcp_subr.c` without binding a filesystem socket path or spawning a subprocess.
     - Upstream `libslirp` provides two relevant guest-forwarding APIs (plus `slirp_add_exec()`, which spawns an external command and is unsuitable for in-process services):
       - `slirp_add_guestfwd()` uses a callback/pipe model (`SlirpWriteCb` for guest-to-host bytes and `slirp_socket_can_recv()` / `slirp_socket_recv()` for host-to-guest replies) rather than taking ownership of a `socketpair` fd. An adapter can bridge `SlirpWriteCb` / `slirp_socket_recv()` to the `socketpair` fd returned by `host_service_attach()` or `sheepssl_attach()` with zero filesystem socket paths while preserving in-process concurrency-cap `ECONNREFUSED` semantics.
       - `slirp_add_unix()` connects guest TCP traffic at `10.0.2.2:515` or `10.0.2.2:4430` to a filesystem Unix socket path (`unixsock`), which requires binding a private per-instance `AF_UNIX` listener socket path (e.g. under a `0700` runtime dir) that hands accepted streams to `host_service_attach()` / `sheepssl_attach()`.
     - For **SheepSSL TLS port 443** (wildcard external destination IPs) and **DNS observation (`sheepssl_dns_observe`)**: upstream `libslirp` does not expose a wildcard pre-connect socket hook or raw DNS-response tap out of the box. Two clean options exist:
       1. *In-loop L2/TCP transparent proxy shim* in `ether_unix.cpp` before `slirp_input()` (or a lightweight `slirp` outbound-proxy callback) that intercepts guest SYN frames to port 443 and UDP port 53 responses at the Ethernet/IP boundary, keeping upstream `libslirp` completely unmodified and packaged as a standard system/Flatpak shared library.
       2. *Minimal upstreamable `libslirp` `SlirpCb` hook* (e.g., `connect_override` + `dns_observe`) proposed upstream; until accepted, Option 1 keeps Linux Flatpak/distro builds on unpatched system `libslirp`.
4. **Host DNS refresh (`slirp_get_dns_addr`):**
   - Upstream `libslirp` already parses `/etc/resolv.conf` (and macOS/Windows resolvers) dynamically via `get_dns_addr()` / `get_dns6_addr()` on DNS requests in recent versions; verify rate-limiting and transient-empty retention with the existing `test_slirp_egress_and_dns.py` invariants before removing `SheepShaver/src/slirp/`.

---

## 4. Linux Rootless `passt` / `pasta` Backend vs VDE/TAP

On Linux, `NET_IF_TUNTAP` requires `CAP_NET_ADMIN` / root helper scripts (`execute_network_script`), and `NET_IF_VDE` (`vde_open_connection` / `bridge_vde_receive_step` in [`SheepShaver/src/Unix/ether_unix.cpp`](../../SheepShaver/src/Unix/ether_unix.cpp)) requires an external `vde_switch` + `slirpvde` daemon.

**`passt` / `pasta` (`GPL-2.0-or-later` / `BSD-3-Clause`)** provides rootless, unprivileged user-mode L2 frame translation via a standard `AF_UNIX` stream socket (QEMU `-netdev stream` framing: 4-byte big-endian length prefix + raw Ethernet frame):

- **How it attaches to `ether_unix.cpp`:**
  - Add `NET_IF_PASST` (`ether passt:/path/to/socket` or `ether passt` spawning `passt --socket <unix_sock>`).
  - Reuse the exact same bounded GMAC frame bridge (`bridge_rx_offer`, `bridge_rx_flush`, `bridge_tx_drain_*`, `bridge_wake_fd`) already proven for `NET_IF_SLIRP` and `NET_IF_VDE`.
  - On `EtherResetHostTransport()` and `ether_exit()`, drain/close the `AF_UNIX` stream cleanly with idempotent fd reset (matching `test_ether_teardown.py`).
- **When to use `libslirp` vs `passt` vs `VDE`:**
  - **`libslirp` (default NAT on macOS & Linux):** Zero external processes, instant startup inside Flatpak/AppImage/macOS sandbox, hosts in-process SheepSSL (443/4430) and LPD PDF printer (515).
  - **`passt` (Linux rootless external NAT/IPv6/ICMP):** Optional Linux backend when guests need full ICMP/IPv6/host-namespace forwarding or shared-socket networking without `CAP_NET_ADMIN`.
  - **`VDE` (`HAVE_LIBVDEPLUG`):** Retained for guest-to-guest / AppleTalk L2 bridging between multiple Mac OS instances on a shared virtual switch.

---

## 5. Pre-Migration Red Tests & Verification Criteria

Before deleting `shared/slirp/` or adding `NET_IF_PASST`, land the following failing tests first and keep all existing suites green:

1. **DNS refresh & empty-`resolv.conf` retention:** Port [`SheepShaver/tools/tests/test_slirp_egress_and_dns.py`](../../SheepShaver/tools/tests/test_slirp_egress_and_dns.py) to run against the `libslirp` wrapper and assert `10.0.2.3` (`CTL_DNS`) refreshes within 10 s on `resolv.conf` changes and retains the last valid server when `resolv.conf` is temporarily empty.
2. **LPD `10.0.2.2:515` & refusal semantics:** Extend `SheepShaver/src/printer/printer_unit_test.cpp` (and [`printer-unit-test.sh`](../../SheepShaver/src/printer/printer-unit-test.sh)) to verify `10.0.2.2:515` reaches `host_service_attach()` and concurrency-cap refusal (`HOST_SERVICE_ATTACH_REFUSED`) returns `ECONNREFUSED` without connecting to host `127.0.0.1:515`.
3. **SheepSSL port 443 & `10.0.2.2:4430` CA routing:** Verify `sheepssl_route` + `sheepssl_attach` + `sheepssl_dns_observe` pass end-to-end through the `libslirp` integration layer without blocking the event loop thread.
4. **Teardown & ASan/UBSan hygiene:** Run [`SheepShaver/tools/tests/test_ether_teardown.py`](../../SheepShaver/tools/tests/test_ether_teardown.py) across `libslirp` and `passt` backends to verify repeated `EtherExit()` / `ether_exit()` / `EtherResetHostTransport()` idempotency with zero fd leaks or UAF.
5. **macOS + Linux 9.2.2 E2E smoke:** Boot Mac OS 9.2.2 over GMAC (`NS_NW_GMAC`) with `libslirp` and confirm DHCP lease (`10.0.2.15`), DNS resolution (`10.0.2.3`), PDF printing (`10.0.2.2:515`), and clean shutdown.
