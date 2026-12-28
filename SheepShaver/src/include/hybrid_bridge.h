/*
 * hybrid_bridge.h - Stage 1 opt-in discovery and page-validated 0xfe67 bridge.
 *
 * Pure protocol helpers and broker dispatch seam shared between emul_op.cpp,
 * vm_snapshot_runtime.cpp, and offline unit tests. Compiles cleanly under both
 * C++11 and C++17.
 */
#ifndef HYBRID_BRIDGE_H
#define HYBRID_BRIDGE_H

#include "hybrid_abi.h"

#ifdef __cplusplus
#include "hybrid_broker_iface.h"
#include "unclassic_sessions_mem.h"
#ifndef __APPLE__
struct Uc3PeerPageFilter;
#endif

extern "C" {
#endif

/* Returns 1 if Hybrid is enabled, 0 otherwise.
 * Explicit non-empty env_val overrides pref_val; unknown env_val fails closed (0). */
int ns_hybrid_parse_enabled(const char *env_val, int pref_val);

/* Configure runtime enable state from env and pref. Returns resulting state (0/1). */
int ns_hybrid_configure_enabled(const char *env_val, int pref_val);

/* Query current configured enable state (default 0). */
int ns_hybrid_is_enabled(void);

/* Returns 1 if any active Hybrid session blocks VM snapshot save or restore. */
int ns_hybrid_snapshot_blocked(void);

/* Gestalt selector value constructors and guest-equivalent triplet verifier. */
uint32_t ns_hybrid_gestalt_proto_value(uint16_t proto_major, uint16_t proto_minor);
uint32_t ns_hybrid_gestalt_caps_value(uint16_t cap_bits);
uint32_t ns_hybrid_gestalt_check_value(uint32_t proto_val, uint32_t caps_val);

/* Returns 1 only when all three selectors returned noErr (0), both high 16-bit
 * magics match verbatim, and v_check == v_proto ^ v_caps ^ 'ShHb'. */
int ns_hybrid_verify_gestalt_triplet(
	int32_t err_proto, uint32_t val_proto,
	int32_t err_caps,  uint32_t val_caps,
	int32_t err_check, uint32_t val_check,
	uint16_t *out_major, uint16_t *out_minor, uint16_t *out_caps);

/* Nonzero machine boot epoch, starting at 1 and incrementing monotonically on reset. */
uint32_t ns_hybrid_current_boot_epoch(void);
uint32_t ns_hybrid_reset_on_guest_restart(void);
/* Reset backend sessions using the already-advanced shared boot epoch. */
void ns_hybrid_reset_backend_only(uint32_t new_epoch);

/* Pack a 14-byte prefix + 40-byte big-endian header + optional payload into out_buf.
 * Returns total bytes written, or 0 if out_cap is insufficient. */
size_t ns_hybrid_pack_envelope(
	const NsHybridWireHeader *hdr,
	const uint8_t *payload,
	size_t payload_len,
	uint8_t *out_buf,
	size_t out_cap);

/* Parse a raw OP_DEBUG_STR payload buffer.
 * Returns:
 *   0 = NOT ours (prefix absent; caller proceeds down OP_DEBUG_STR chain)
 *   1 = valid Hybrid envelope parsed cleanly
 *  -1 = prefix matched "[SHEEP-HYBRID]" but envelope is truncated or malformed
 */
int ns_hybrid_parse_envelope(
	const char *buf,
	size_t len,
	NsHybridWireHeader *out_hdr,
	const uint8_t **out_payload,
	size_t *out_payload_len);

/* Legacy 6-arg wrapper (no guest memory ops / no UnClassic peer filter).
 * Consumes "[SHEEP-HYBRID]..." cleanly; returns HYBRID_ERR_FORBIDDEN_MEM on any
 * op that requires reading or writing guest buffers. */
int ns_hybrid_dispatch_0xfe67(
	const char *buf,
	size_t len,
	uint32_t *out_d0,
	uint32_t *out_d1,
	uint32_t *out_d2,
	uint32_t *out_d3);

#ifdef __cplusplus
}

/* Install or clear the broker backend (nullptr disables Stage 1 session ops). */
void ns_hybrid_set_backend(HybridBrokerBackend *backend);

/* Dispatch a "[SHEEP-HYBRID]..." request arriving on OP_DEBUG_STR (0xfe67) with
 * page-validated guest memory access and UnClassic peer physical page isolation.
 * Returns 0 if NOT ours (out_d0..out_d3 untouched).
 * Returns 1 if consumed (caller MUST break and NEVER leak to WarningAlert). */
int ns_hybrid_dispatch_0xfe67_ex(
	const char *buf,
	size_t len,
	const Uc3GuestMemOps *mem_ops,
	const Uc3PeerPageFilter *unclassic_pages,
	uint32_t *out_d0,
	uint32_t *out_d1,
	uint32_t *out_d2,
	uint32_t *out_d3);
#endif

#endif /* HYBRID_BRIDGE_H */
