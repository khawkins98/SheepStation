/*
 * webview_bridge.h - SHEEP-WEBVIEW v1.0 opt-in 0xfe67 bridge.
 *
 * Pure protocol helpers, URL scheme/loopback guard, snapshot gate, and
 * page-validated broker dispatch shared between emul_op.cpp,
 * vm_snapshot_runtime.cpp, and offline unit tests.
 */
#ifndef WEBVIEW_BRIDGE_H
#define WEBVIEW_BRIDGE_H

#include "webview_abi.h"

#ifdef __cplusplus
#include "webview_broker_iface.h"
#include "unclassic_sessions_mem.h"
#ifndef __APPLE__
struct Uc3PeerPageFilter;
#endif

extern "C" {
#endif

/* Returns 1 if WebView bridge is enabled, 0 otherwise.
 * Explicit non-empty env_val overrides pref_val; unknown env_val fails closed (0). */
int ns_webview_parse_enabled(const char *env_val, int pref_val);

/* Configure runtime enable state from env and pref. Returns resulting state (0/1). */
int ns_webview_configure_enabled(const char *env_val, int pref_val);

/* Query current configured enable state (default 0). */
int ns_webview_is_enabled(void);

/* Configure loopback URL allowance (default 0; only explicit truthy env enables). */
int ns_webview_parse_allow_loopback(const char *env_val);
int ns_webview_configure_allow_loopback(const char *env_val);
int ns_webview_is_loopback_allowed(void);

/* Returns 1 if any active WebView tab blocks VM snapshot save or restore. */
int ns_webview_snapshot_blocked(void);

/* Nonzero machine boot epoch, starting at 1 and incrementing monotonically on reset. */
uint32_t ns_webview_current_boot_epoch(void);
uint32_t ns_webview_reset_on_guest_restart(void);
/* Reset backend tabs without advancing the shared boot epoch. */
void ns_webview_reset_backend_only(void);

/* URL allowlist check: accepts only about:blank, http://, and https:// with a
 * valid non-empty host and no control chars. Blocks loopback hosts (127.0.0.0/8,
 * localhost, *.localhost, ::1, ::, 0.0.0.0, IPv4-mapped loopback) unless
 * allow_loopback is nonzero. Returns 1 if allowed, 0 if rejected. */
int ns_webview_validate_url(const char *url, size_t len, int allow_loopback);

/* Pack a 47-byte envelope (15-byte prefix + 32-byte big-endian header) into out_buf.
 * Returns 47 on success, or 0 if out_cap is insufficient or pointers are null. */
size_t ns_webview_pack_envelope(
	const NsWebViewWireHeader *hdr,
	uint8_t *out_buf,
	size_t out_cap);

/* Parse a raw OP_DEBUG_STR payload buffer.
 * Returns:
 *   0 = NOT ours (prefix absent; caller proceeds down OP_DEBUG_STR chain)
 *   1 = valid 47-byte SHEEP-WEBVIEW envelope parsed cleanly
 *  -1 = prefix matched "[SHEEP-WEBVIEW]" but length or magic is invalid
 */
int ns_webview_parse_envelope(
	const char *buf,
	size_t len,
	NsWebViewWireHeader *out_hdr);

/* Legacy 6-arg wrapper (no guest memory ops / no UnClassic peer filter).
 * Consumes "[SHEEP-WEBVIEW]..." cleanly; returns WV_ERR_FORBIDDEN_MEM on any
 * op that requires reading or writing guest buffers. */
int ns_webview_dispatch_0xfe67(
	const char *buf,
	size_t len,
	uint32_t *out_d0,
	uint32_t *out_d1,
	uint32_t *out_d2,
	uint32_t *out_d3);

#ifdef __cplusplus
}

/* Install or clear the broker backend (nullptr returns WV_ERR_HELPER_DOWN on tab ops). */
void ns_webview_set_backend(WebViewBrokerBackend *backend);

/* Dispatch a "[SHEEP-WEBVIEW]..." request arriving on OP_DEBUG_STR (0xfe67) with
 * page-validated guest memory access and UnClassic peer physical page isolation.
 * Returns 0 if NOT ours (out_d0..out_d3 untouched).
 * Returns 1 if consumed (caller MUST break and NEVER leak to WarningAlert). */
int ns_webview_dispatch_0xfe67_ex(
	const char *buf,
	size_t len,
	const Uc3GuestMemOps *mem_ops,
	const Uc3PeerPageFilter *unclassic_pages,
	uint32_t *out_d0,
	uint32_t *out_d1,
	uint32_t *out_d2,
	uint32_t *out_d3);
#endif

#endif /* WEBVIEW_BRIDGE_H */
