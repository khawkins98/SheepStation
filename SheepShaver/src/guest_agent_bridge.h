/*
 * guest_agent_bridge.h — Cooperative Guest Agent bridge over OP_DEBUG_STR (0xfe67)
 * and RPC_METHOD_GUEST_AGENT_REQUEST (75) (#159 C2 / #158 C1).
 *
 * Security & trust invariants:
 * - Default-off unless NS_GUEST_AGENT_ARM=1 and NS_GUEST_AGENT_NONCE is a valid
 *   32-character lowercase hex token (session/snapshot freshness fence).
 * - Host never chooses a guest address: guest allocates its own single-page
 *   request/reply buffer (64..2048 bytes), validated on every 0xfe67 trap via
 *   guest_ptr_bounds.h + hle_guest_span.h (VMGB_ACCESS_WRITE / VMGB_ACCESS_READ)
 *   without faulting on unmapped or paged-out RAM.
 * - Long requests and replies move in parts through the same buffer (#353). Every offset and
 *   length from the guest is checked, and nothing reaches the caller until the reply is whole.
 * - Depth-1 mailbox (agent-busy when occupied), pre-queue token-bucket rate
 *   limiter, strict allowlist (including the experimental Finder selection read),
 *   and cooperative-only trust ("guest-cooperative"; never a gate verdict).
 */
#ifndef GUEST_AGENT_BRIDGE_H
#define GUEST_AGENT_BRIDGE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
#include <string>
#endif

#ifdef __cplusplus
extern "C" {
#endif

enum {
	NS_GA_PROTO_MAGIC       = 0x47410100u, /* 'GA', v1, 0x00 */
	NS_GA_NONCE_MAGIC       = 0x47410000u,
	NS_GA_REQ_PACKET_MAGIC  = 0x47415251u, /* 'GARQ' */
	NS_GA_REPLY_PACKET_MAGIC = 0x47415250u, /* 'GARP' */
	NS_GA_PACKET_VERSION    = 1u,

	NS_GA_BUF_MIN_LEN       = 64u,
	NS_GA_BUF_MAX_LEN       = 2048u,
	NS_GA_REQ_HEADER_LEN    = 16u,
	NS_GA_REPLY_HEADER_LEN  = 8u,

	NS_GA_NONCE_HEX_LEN     = 32u,
	NS_GA_NONCE_CHUNK_LEN   = 12u,
	NS_GA_NONCE_PARTS       = 3u,

	NS_GA_MAX_NAME_LEN      = 63u,
	NS_GA_MAX_HFS_PATH_LEN  = 255u,
	NS_GA_MAX_WINDOWS       = 32u,
	NS_GA_POLL_SELECTION    = 0x53454c31u, /* SEL1 */
	NS_GA_MAX_WINDOW_NAME   = 127u,

	/* Capability report in D3 of a poll (#353): NS_GA_POLL_CAPS in the top byte, then one bit
	 * per verb id in the low 24. Unknown bits are ignored, so a newer agent works here. The
	 * top byte must differ from NS_GA_POLL_SELECTION's ('S'). */
	NS_GA_POLL_CAPS         = 0x43000000u, /* 'C' */
	NS_GA_POLL_VERBS_MASK   = 0x00ffffffu,
	/* Verbs of an agent that polls with D3 = 0 (Guest Tools 14 and 15): 1 to 4. */
	NS_GA_LEGACY_VERBS      = 0x0000001eu,

	/* Pre-queue rate limits & timeouts */
	NS_GA_POLL_COOLDOWN_MS     = 10,
	NS_GA_RPC_BUCKET_CAP       = 4,
	NS_GA_RPC_BUCKET_REFILL_MS = 500,
	NS_GA_HEARTBEAT_STALE_MS   = 5000,
	NS_GA_DEFAULT_TIMEOUT_MS   = 5000u,
	NS_GA_MAX_TIMEOUT_MS       = 15000u,
	NS_GA_MIN_TIMEOUT_MS       = 100u,
	NS_GA_RUN_SCRIPT_DEFAULT_TIMEOUT_MS = 10000u,
	NS_GA_RUN_SCRIPT_MAX_TIMEOUT_MS     = 30000u,
	/* How long to wait, after a deadline or a cancel, for the guest to say it stopped. */
	NS_GA_STOP_GRACE_MS        = 3000u,
	/* After an unconfirmed stop, how long the agent may stay silent before it counts as lost. Longer
	 * than a slow disc or a held menu takes. */
	NS_GA_LOST_MS              = 15000,

	/* Requests and replies in parts (#353). */
	NS_GA_LONG_HEADER_LEN   = 4u,       /* total content length, before the first bytes */
	NS_GA_ERR_STOPPED       = -128,     /* userCanceledErr: the agent stopped because it was told to */
	NS_GA_READ_HEADER_LEN   = 24u,
	NS_GA_READ_ENTRY_LEN    = 22u,      /* one folder entry, without its name */
	NS_GA_READ_DEFAULT_LEN  = 16384u,
	NS_GA_READ_MAX_LEN      = 65536u,
	NS_GA_READ_MAX_ENTRIES  = 200u,
	/* The last offsets a page can start at. The File Manager counts folder items from 1 to 32,767
	 * and positions in a file as signed 32-bit numbers. */
	NS_GA_READ_LAST_ITEM    = 32766u,
	NS_GA_READ_LAST_BYTE    = 0x7fffffffu,
	NS_GA_MAX_LONG_TEXT     = 65536u,
	NS_GA_MAX_LONG_REPLY    = 65536u + 64u,

	/* AppleScript execution (#353 Stage 3). */
	NS_GA_MAX_SCRIPT_SOURCE_BYTES  = 16384u,
	NS_GA_MAX_SCRIPT_RESULT_BYTES  = 32768u,
	NS_GA_SCRIPT_REPLY_HEADER_LEN  = 16u,
	NS_GA_SCRIPT_REPLY_MAGIC       = 0x4e534753u, /* 'NSGS' */
	NS_GA_SCRIPT_FLAG_TRUNCATED    = 0x01u,
	NS_GA_SCRIPT_FLAG_BLOCKED      = 0x02u,
};

typedef enum {
	NS_GA_RESULT_IDLE         = 0u,
	NS_GA_RESULT_OK           = 1u,
	NS_GA_RESULT_UNARMED      = 2u,
	NS_GA_RESULT_BAD_NONCE    = 3u,
	NS_GA_RESULT_RATE_LIMITED = 4u,
	NS_GA_RESULT_INVALID_BUF  = 5u,
	NS_GA_RESULT_REJECTED     = 6u,
	NS_GA_RESULT_STOP         = 7u, /* more, part, check: give up and reply */
} NsGaResult;

typedef enum {
	NS_GA_VERB_NONE                = 0u,
	NS_GA_VERB_OPEN                = 1u,
	NS_GA_VERB_QUIT                = 2u,
	NS_GA_VERB_ACTIVATE            = 3u,
	NS_GA_VERB_LIST_FINDER_WINDOWS = 4u,
	NS_GA_VERB_GET_FINDER_SELECTION = 5u,
	NS_GA_VERB_READ                = 6u, /* list a folder or read part of a file (#353) */
	NS_GA_VERB_RUN_SCRIPT          = 7u, /* compile and run an AppleScript (#353) */
	/* Only a test build of the agent has this verb, so any other agent is refused it. */
	NS_GA_VERB_TEST_WORK           = 23u,
	/* Answered by the host; never sent to the guest. */
	NS_GA_VERB_CANCEL = 0xfffeu,
	NS_GA_VERB_AGENT_INFO = 0xffffu,
} NsGaVerbId;

typedef enum {
	NS_GA_SCRIPT_STAGE_OK      = 0u,
	NS_GA_SCRIPT_STAGE_COMPILE = 1u,
	NS_GA_SCRIPT_STAGE_RUN     = 2u,
	NS_GA_SCRIPT_STAGE_DISPLAY = 3u,
} NsGaScriptStage;

typedef enum {
	NS_GA_OPEN_APP = 0u,
	NS_GA_OPEN_DOC = 1u,
} NsGaOpenFlags;

typedef enum {
	NS_GA_READ_DATA_FORK     = 0u,
	NS_GA_READ_RESOURCE_FORK = 1u,
} NsGaReadFlags;

typedef struct {
	uint32_t ram_base;
	uint32_t ram_size;
	uint32_t rom_base;
	uint32_t rom_area_size;
	uint32_t sheepmem_base;
	uint32_t sheepmem_size;
	uint32_t kernel_data_base;
	uint32_t kernel_data2_base;
	uint32_t kernel_area_size;
	bool paged_vm_active;
	bool (*is_mmio)(uint32_t addr, uint32_t len, void *opaque);
	bool (*is_logical_mapped)(uint32_t addr, uint32_t len, void *opaque);
	uint8_t *(*resolve_span)(uint32_t addr, uint32_t len, int access, void *opaque);
	void *opaque;
} GuestAgentMemOps;

typedef int64_t (*GuestAgentNowMsFn)(void *opaque);
typedef bool (*GuestAgentWakeCpuFn)(void *opaque);
typedef bool (*GuestAgentHasWritableShareFn)(void *opaque);
typedef bool (*GuestAgentWritableShareCommitFn)(void *opaque);

/* Validate and resolve (arm_env, nonce_env) into armed + 32-hex nonce. */
int ns_guest_agent_nonce_valid(const char *nonce, size_t len);
void ns_guest_agent_pack_nonce_part(const char *expected_nonce,
                                    uint32_t part,
                                    uint32_t out_regs[4]);

/* Process-wide bridge lifecycle hooks (called by emul_op.cpp, rpc_server.cpp,
 * machine_restart.cpp, vm_snapshot_runtime.cpp). */
void ns_guest_agent_configure(bool armed, const char *nonce_32hex);
void ns_guest_agent_reset_guest_session(void);
void ns_guest_agent_prepare_snapshot_quiesce(void);
void ns_guest_agent_on_snapshot_restore(void);
bool ns_guest_agent_is_armed(void);
bool ns_guest_agent_is_present(void);

/* Two-way writable Shared Folder reservation hooks (#353).
 * rpc_server.cpp wires ExtFS at startup; guest-agent-unit-test injects mocks.
 * Lock order is strictly g_bridge.mu -> g_extfs_mutex. */
void ns_guest_agent_set_writable_share_hook(GuestAgentHasWritableShareFn fn, void *opaque);
bool ns_guest_agent_commit_writable_share(GuestAgentWritableShareCommitFn commit,
                                          void *opaque,
                                          char *err_buf,
                                          size_t err_cap);

/* Pure/injectable buffer span validation (never faults; returns NULL on any violation). */
uint8_t *ns_guest_agent_validate_span(uint32_t ptr,
                                      uint32_t len,
                                      uint32_t min_len,
                                      uint32_t max_len,
                                      int access,
                                      const GuestAgentMemOps *mem_ops);

/* Dispatch a 0xfe67 "[SHEEPSTATION-AGENT]..." Pascal string payload.
 * Returns 1 if the prefix matched "[SHEEPSTATION-AGENT]" (caller MUST consume
 * it and never pass it to WarningAlert), 0 otherwise. */
int ns_guest_agent_dispatch_0xfe67(const char *str,
                                   size_t len,
                                   uint32_t in_d0,
                                   uint32_t in_d1,
                                   uint32_t in_d2,
                                   uint32_t in_d3,
                                   int64_t now_ms,
                                   const GuestAgentMemOps *mem_ops,
                                   uint32_t out_regs[4]);

int64_t ns_guest_agent_now_ms(void);

#ifdef __cplusplus
}

std::string ns_guest_agent_rpc_busy(const std::string &request_json);

/* Host RPC handler for RPC_METHOD_GUEST_AGENT_REQUEST (75).
 * Always returns a structured JSON object containing:
 *   ok, trust="guest-cooperative", nonce, outcome, os_err, result, detail, started, stopped.
 * started: the guest took the request. stopped: nothing of it is still running. */
std::string ns_guest_agent_rpc_request(const std::string &request_json,
                                       GuestAgentWakeCpuFn wake_cpu = nullptr,
                                       void *wake_opaque = nullptr,
                                       int64_t (*now_ms_fn)(void *) = nullptr,
                                       void *now_opaque = nullptr);

/* Standalone bridge instance helpers for unit tests (resetting state cleanly). */
void ns_guest_agent_test_reset_all(void);
void ns_guest_agent_test_set_stop_grace_ms(uint32_t ms);
#endif

#endif /* GUEST_AGENT_BRIDGE_H */
