/*
 * guest_settings_bridge.h — In-guest SheepStation Settings bridge (Issue #35).
 *
 * Pure, dependency-free protocol, allowlist, pre-queue rate limiter, and
 * lock-free status snapshot store shared between OP_DEBUG_STR (0xfe67 in
 * emul_op.cpp) and the UDS RPC server (rpc_server.cpp).
 *
 * Security invariants:
 * - Zero guest RAM writes on status/name reads (packed registers d0..d3 only).
 * - Zero host filesystem paths anywhere in the status snapshot.
 * - Strict allowlists for Mac Settings sections (ALL_SETTINGS_SECTIONS subset),
 *   live-mutable toggles, bounded VM rename, and host-qualified RAM tiers.
 * - Rate limiting happens BEFORE ns_rpc_event_queue so a hostile guest spin
 *   loop cannot evict close_requested / focus_changed events.
 */
#ifndef GUEST_SETTINGS_BRIDGE_H
#define GUEST_SETTINGS_BRIDGE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
	NS_GS_MAGIC_SHIFT = 24,
	NS_GS_VERSION_SHIFT = 16,
	NS_GS_MAGIC = 0x53u,
	NS_GS_VERSION = 0x01u,
	NS_GS_NAME_VERSION = 0x02u,
	NS_GS_CAP_VERSION = 0x03u,
	NS_GS_TZ_VERSION = 0x04u,
	NS_GS_TZNAME_VERSION = 0x05u,
	NS_GS_HEADER = (NS_GS_MAGIC << NS_GS_MAGIC_SHIFT) | (NS_GS_VERSION << NS_GS_VERSION_SHIFT),
	NS_GS_NAME_HEADER = (NS_GS_MAGIC << NS_GS_MAGIC_SHIFT) | (NS_GS_NAME_VERSION << NS_GS_VERSION_SHIFT),
	NS_GS_CAP_HEADER = (NS_GS_MAGIC << NS_GS_MAGIC_SHIFT) | (NS_GS_CAP_VERSION << NS_GS_VERSION_SHIFT),
	NS_GS_TZ_HEADER = (NS_GS_MAGIC << NS_GS_MAGIC_SHIFT) | (NS_GS_TZ_VERSION << NS_GS_VERSION_SHIFT),
	NS_GS_TZNAME_HEADER = (NS_GS_MAGIC << NS_GS_MAGIC_SHIFT) | (NS_GS_TZNAME_VERSION << NS_GS_VERSION_SHIFT),

	/* VM name bounds (MacRoman bytes visible inside Classic Mac OS 9) */
	NS_GS_NAME_MAX_LEN = 63u,
	NS_GS_NAME_CHUNK_BYTES = 12u,
	NS_GS_NAME_MAX_CHUNKS = 6u,

	/* Machine capability flags (d0 bits in NS_GS_REQ_CAPABILITY) */
	NS_GS_CAP_FLAG_ENHANCED = 1u << 0,

	/* Live host timezone flags & bounds */
	NS_GS_TZ_FLAG_VALID = 1u << 0,
	NS_GS_TZ_FLAG_DST   = 1u << 1,
	NS_GS_TZNAME_MAX_LEN = 35u,
	NS_GS_TZNAME_CHUNK_BYTES = 12u,
	NS_GS_TZNAME_MAX_CHUNKS = 3u,
	NS_GS_TZ_MAX_GMT_OFFSET_SEC = 86400,

	/* d0 flag bits (bits 0..15) */
	NS_GS_FLAG_HOST_APP_CONNECTED       = 1u << 0,
	NS_GS_FLAG_SHEEPSSL_EFFECTIVE       = 1u << 1,
	NS_GS_FLAG_PRINTER_EFFECTIVE        = 1u << 2,
	NS_GS_FLAG_GHOSTSCRIPT_AVAILABLE    = 1u << 3,
	NS_GS_FLAG_PRINTER_OPEN_PREVIEW     = 1u << 4,
	NS_GS_FLAG_SHARED_FOLDER_CONFIGURED = 1u << 5,
	NS_GS_FLAG_DYNAMIC_RESIZE_ENABLED   = 1u << 6,
	NS_GS_FLAG_RESOLUTION_LOCKED        = 1u << 7,
	NS_GS_FLAG_CLIPBOARD_ENABLED        = 1u << 8,
	NS_GS_FLAG_HOST_AUDIO_MUTED         = 1u << 9,
	NS_GS_FLAG_MOUSE_GRABBED            = 1u << 10,
	NS_GS_FLAG_FULLSCREEN               = 1u << 11,
	NS_GS_FLAG_CAN_TOGGLE_RES_LOCK      = 1u << 12,
	NS_GS_FLAG_CAN_TOGGLE_OPEN_PREVIEW  = 1u << 13,
	NS_GS_FLAG_CAN_TOGGLE_AUDIO_MUTED   = 1u << 14,
	NS_GS_FLAG_CAN_OPEN_HOST_SETTINGS   = 1u << 15,

	/* d1 enum / bounded integer fields */
	NS_GS_NET_OFF   = 0u,
	NS_GS_NET_SLIRP = 1u,
	NS_GS_NET_VDE   = 2u,
	NS_GS_NET_OTHER = 3u,

	NS_GS_VM_AUTO    = 0u,
	NS_GS_VM_OFF     = 1u,
	NS_GS_VM_ON      = 2u,
	NS_GS_VM_UNKNOWN = 3u,

	NS_GS_GS_NONE    = 0u,
	NS_GS_GS_MANAGED = 1u,
	NS_GS_GS_SYSTEM  = 2u,

	NS_GS_ETH_GMAC      = 0u,
	NS_GS_ETH_HOST_CALL = 1u,
	NS_GS_ETH_OTHER     = 2u,

	/* d3 bits 16..19: host-admitted RAM slider mask */
	NS_GS_RAM_BIT_64  = 1u << 0,
	NS_GS_RAM_BIT_128 = 1u << 1,
	NS_GS_RAM_BIT_256 = 1u << 2,
	NS_GS_RAM_BIT_512 = 1u << 3,
	NS_GS_RAM_MASK_ALL = 0x0fu,

	/* Action return codes in d0 */
	NS_GS_RESULT_REJECTED     = 0u,
	NS_GS_RESULT_ACCEPTED     = 1u,
	NS_GS_RESULT_RATE_LIMITED = 2u,

	/* Pre-queue rate-limit policy (milliseconds / tokens) */
	NS_GS_OPEN_COOLDOWN_MS      = 1500,
	NS_GS_TOGGLE_BUCKET_CAP     = 4,
	NS_GS_TOGGLE_REFILL_MS      = 500,

	/* Guest Tools installed-version handshake bounds */
	NS_GS_GUEST_TOOLS_MAX_PAYLOAD_LEN = 128u,
	NS_GS_GUEST_TOOLS_MAX_DISC_VER    = 65535u
};

typedef enum {
	NS_GS_REQ_NOT_OURS = 0,
	NS_GS_REQ_STATUS = 1,
	NS_GS_REQ_OPEN_SECTION = 2,
	NS_GS_REQ_SET_TOGGLE = 3,
	NS_GS_REQ_REJECTED = 4,
	NS_GS_REQ_READ_NAME = 5,
	NS_GS_REQ_SET_VM_NAME = 6,
	NS_GS_REQ_SET_RAM_MB = 7,
	NS_GS_REQ_GUEST_TOOLS_INSTALLED = 8,
	NS_GS_REQ_CAPABILITY = 9,
	NS_GS_REQ_TIMEZONE = 10,
	NS_GS_REQ_TZNAME = 11
} NsGuestSettingsReqKind;

typedef struct {
	NsGuestSettingsReqKind kind;
	const char *target; /* canonical static string for OPEN_SECTION / SET_TOGGLE / SET_VM_NAME / SET_RAM_MB */
	int value;          /* 0/1 for SET_TOGGLE; chunk index 0..5 for READ_NAME; MB for SET_RAM_MB; -1 otherwise */
	char text[256];     /* sanitized UTF-8 payload for SET_VM_NAME */
} NsGuestSettingsRequest;

typedef struct {
	uint32_t d0_flags;
	uint32_t d1_details;
	uint32_t running_ram_mb;
} NsGuestSettingsFallback;

/* Parse an OP_DEBUG_STR payload. Returns non-zero if the string begins with
 * "[SHEEPSTATION-SETTINGS]" (meaning the caller MUST consume it and must NOT
 * fall through to WarningAlert even when kind == NS_GS_REQ_REJECTED). */
int ns_guest_settings_parse_request(const char *str, size_t len, NsGuestSettingsRequest *out);

/* Called by RPC_METHOD_SYNC_GUEST_STATUS (60) to publish a new packed host snapshot.
 * d3_extra carries ram_allowed_mask in bits 0..3 (stored at d3 bits 16..19). */
void ns_guest_settings_set_snapshot(uint32_t d0_flags, uint32_t d1_details, uint32_t d3_extra);

/* Called by RPC_METHOD_SYNC_GUEST_NAME (62) to publish the VM's display name (UTF-8). */
void ns_guest_settings_set_vm_name(const char *utf8_name);

/* Called by engine subsystems (audio mute, resolution lock, mouse grab, fullscreen)
 * to keep live engine-observed bits fresh immediately without waiting for the next push. */
void ns_guest_settings_set_live_flag(uint32_t flag_bit, int enabled);

/* Called from MachineConfigInit() to publish whether the resolved machine
 * capability is Enhanced (1) or Faithful (0). */
void ns_guest_settings_set_machine_capability_enhanced(int enhanced);

/* Reset global snapshot, name, capability, timezone override, and rate limiter state (intended for unit tests). */
void ns_guest_settings_reset_for_test(void);

/* Read current machine capability into out_regs[0..3] (register-only, no guest RAM writes). */
void ns_guest_settings_read_capability(uint32_t out_regs[4]);

/* Pure encoders for live host timezone and 12-byte ASCII tzname chunks (register-only). */
void ns_guest_settings_encode_timezone(int32_t gmt_offset_sec,
                                       int is_dst,
                                       const char *tz_name,
                                       int valid,
                                       uint32_t out_regs[4]);
void ns_guest_settings_encode_tzname_chunk(const char *tz_name,
                                           unsigned chunk_index,
                                           uint32_t out_regs[4]);

/* Read live host timezone / tzname chunk (or test override when armed) into out_regs[0..3]. */
void ns_guest_settings_read_timezone(uint32_t out_regs[4]);
void ns_guest_settings_read_tzname_chunk(unsigned chunk_index, uint32_t out_regs[4]);

/* Test-only timezone override (cleared by ns_guest_settings_reset_for_test). */
void ns_guest_settings_set_tz_override_for_test(int enabled,
                                                int32_t gmt_offset_sec,
                                                int is_dst,
                                                const char *tz_name,
                                                int valid);

/* Read current packed status into out_regs[0..3] without blocking or guest RAM writes. */
void ns_guest_settings_read_status(int subscriber_connected,
                                   const NsGuestSettingsFallback *fallback,
                                   uint32_t out_regs[4]);

/* Read a 12-byte chunk (index 0..5) of the MacRoman VM name into out_regs[0..3]
 * without touching guest RAM. */
void ns_guest_settings_read_name_chunk(unsigned chunk_index, uint32_t out_regs[4]);

/* Pre-queue rate limiter check (injectable monotonic ms clock for tests).
 * Returns 1 if admitted, 0 if rate-limited. */
int ns_guest_settings_rate_limit_allow(NsGuestSettingsReqKind kind, int64_t now_ms);

/* Monotonic steady clock helper in milliseconds. */
int64_t ns_guest_settings_now_ms(void);

/* Top-level OP_DEBUG_STR (0xfe67) dispatcher hook.
 * Returns 1 if the payload belonged to "[SHEEPSTATION-SETTINGS]" (handled; caller
 * breaks without calling WarningAlert), 0 otherwise. */
typedef int (*NsGuestSettingsEmitFn)(const char *kind,
                                     const char *target,
                                     int value_tristate,
                                     const char *value_str);

int ns_guest_settings_dispatch(const char *str,
                               size_t len,
                               int subscriber_connected,
                               const NsGuestSettingsFallback *fallback,
                               int64_t now_ms,
                               NsGuestSettingsEmitFn emit_fn,
                               uint32_t *d0,
                               uint32_t *d1,
                               uint32_t *d2,
                               uint32_t *d3);

#ifdef __cplusplus
}
#endif

#endif /* GUEST_SETTINGS_BRIDGE_H */
