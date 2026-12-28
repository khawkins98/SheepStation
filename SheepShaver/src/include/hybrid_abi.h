/*
 * hybrid_abi.h - Frozen v1.0 contracts for Hybrid Applications.
 *
 * Covers the three independent 1.0 contracts:
 *   1. Guest-to-broker discovery (3-selector Gestalt gate) and 0xfe67 wire envelope
 *   2. Classic two-fork APPL package format ('ShHM' 128 manifest + bounded 'cfrg' 0 + optional SHSG v1)
 *   3. Generic zero-import WebAssembly module ABI (explicit max_pages + optional tiles/streams)
 *
 * Default OFF during experimental stages (NS_HYBRID=1 env or `hybrid true` pref).
 * Never reuse PixelProof's private test opcode for discovery.
 */
#ifndef HYBRID_ABI_H
#define HYBRID_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Protocol version (frozen 1.0 contract, no legacy shims) ---- */
#define NS_HYBRID_PROTO_MAJOR 1u
#define NS_HYBRID_PROTO_MINOR 0u

/* ---- Additive Hybrid 1.1 protocol and module ABI extensions ---- */
#define NS_HYBRID_PROTO_V11_MINOR        1u
#define NS_HYBRID_MODULE_ABI_V11_MINOR   1u
#define NS_HYBRID_MODULE_ABI_V11_VERSION 0x00010001u

/* ---- 3-selector Gestalt discovery gate ----
 * Guest MUST verify all three selectors (noErr, exact high 16-bit magics,
 * and exact XOR invariant) BEFORE ever invoking OP_DEBUG_STR (0xfe67).
 */
#define NS_HYBRID_GESTALT_PROTO 0x53684862u /* 'ShHb' */
#define NS_HYBRID_GESTALT_CAPS  0x53684863u /* 'ShHc' */
#define NS_HYBRID_GESTALT_CHECK 0x5368486Bu /* 'ShHk' */

#define NS_HYBRID_GESTALT_PROTO_MAGIC 0x5348u
#define NS_HYBRID_GESTALT_CAPS_MAGIC  0x4859u
#define NS_HYBRID_GESTALT_CHECK_SALT  0x53684862u

/* ---- Capability bits (low 16 bits of 'ShHc', low 15 bits of HELLO D0) ---- */
#define HYBRID_CAP_DISCOVERY      0x0001u
#define HYBRID_CAP_PKG_STREAM     0x0002u
#define HYBRID_CAP_DOC_STREAM     0x0004u
#define HYBRID_CAP_VIEWPORT_TILES 0x0008u
#define HYBRID_CAP_SHM_SURFACE    0x0010u
#define HYBRID_CAP_DIAG_ERR       0x0020u
#define HYBRID_CAPS_STAGE0        HYBRID_CAP_DISCOVERY
#define HYBRID_CAPS_STAGE1 \
	(HYBRID_CAP_DISCOVERY | HYBRID_CAP_PKG_STREAM | \
	 HYBRID_CAP_DOC_STREAM | HYBRID_CAP_VIEWPORT_TILES)
#define HYBRID_CAPS_V11 \
	(HYBRID_CAPS_STAGE1 | HYBRID_CAP_SHM_SURFACE | HYBRID_CAP_DIAG_ERR)

/* ---- Wire envelope (1.0) on OP_DEBUG_STR (0xfe67) ---- */
#define NS_HYBRID_WIRE_PREFIX     "[SHEEP-HYBRID]"
#define NS_HYBRID_WIRE_PREFIX_LEN 14u
#define NS_HYBRID_WIRE_HEADER_LEN 40u
#define NS_HYBRID_WIRE_MIN_FRAME_LEN \
	(NS_HYBRID_WIRE_PREFIX_LEN + NS_HYBRID_WIRE_HEADER_LEN)
#define NS_HYBRID_WIRE_MAX_PSTR_LEN 255u
#define NS_HYBRID_WIRE_MAX_INLINE_PAYLOAD \
	(NS_HYBRID_WIRE_MAX_PSTR_LEN - NS_HYBRID_WIRE_MIN_FRAME_LEN)

/* Big-endian header field byte offsets (relative to start of 40-byte header). */
#define NS_HYBRID_HDR_OFF_PROTO_MAJOR  0u
#define NS_HYBRID_HDR_OFF_PROTO_MINOR  2u
#define NS_HYBRID_HDR_OFF_OP           4u
#define NS_HYBRID_HDR_OFF_FLAGS        6u
#define NS_HYBRID_HDR_OFF_BOOT_EPOCH   8u
#define NS_HYBRID_HDR_OFF_SESSION_ID   12u
#define NS_HYBRID_HDR_OFF_SESSION_GEN  16u
#define NS_HYBRID_HDR_OFF_VIEWPORT_GEN 20u
#define NS_HYBRID_HDR_OFF_REQUEST_ID   24u
#define NS_HYBRID_HDR_OFF_DOC_HANDLE   28u
#define NS_HYBRID_HDR_OFF_EXPECTED_REV 32u
#define NS_HYBRID_HDR_OFF_PAYLOAD_LEN  36u

/* Wire opcodes (frozen 1.0; verbatim from 0.4). */
enum {
	NS_HYBRID_OP_HELLO         = 0x0001u,
	NS_HYBRID_OP_OPEN_BEGIN    = 0x0002u,
	NS_HYBRID_OP_OPEN_CHUNK    = 0x0003u,
	NS_HYBRID_OP_OPEN_COMMIT   = 0x0004u,
	NS_HYBRID_OP_SUBMIT        = 0x0005u,
	NS_HYBRID_OP_POLL          = 0x0006u,
	NS_HYBRID_OP_STREAM_BEGIN  = 0x0007u,
	NS_HYBRID_OP_STREAM_CHUNK  = 0x0008u,
	NS_HYBRID_OP_STREAM_COMMIT = 0x0009u,
	NS_HYBRID_OP_VIEWPORT_OPEN = 0x000Au,
	NS_HYBRID_OP_TILE_ACK      = 0x000Bu,
	NS_HYBRID_OP_CANCEL          = 0x000Cu,
	NS_HYBRID_OP_CLOSE           = 0x000Du,
	NS_HYBRID_OP_RENDER_TILE     = 0x000Eu,
	/* Additive 1.1 opcodes (require envelope proto_minor >= 1). */
	NS_HYBRID_OP_SURFACE_OPEN    = 0x000Fu,
	NS_HYBRID_OP_SURFACE_RENDER  = 0x0010u,
	NS_HYBRID_OP_SURFACE_ACQUIRE = 0x0011u,
	NS_HYBRID_OP_GET_LAST_ERROR  = 0x0012u
};

/* Header flag bits for opcodes that define flags. */
#define NS_HYBRID_FLAG_OPEN_CHUNK_PAYLOAD 0x0001u /* 0=PEF, 1=payload */
#define NS_HYBRID_FLAG_STREAM_DOWNLOAD    0x0001u /* 0=upload, 1=download */

/* Exact inline payload lengths (big-endian bytes following the 40-byte header). */
#define NS_HYBRID_PL_HELLO_LEN           0u
#define NS_HYBRID_PL_OPEN_BEGIN_LEN      16u
#define NS_HYBRID_PL_OPEN_CHUNK_LEN      12u
#define NS_HYBRID_PL_OPEN_COMMIT_LEN     0u
#define NS_HYBRID_PL_SUBMIT_LEN          12u
#define NS_HYBRID_PL_POLL_LEN            8u
#define NS_HYBRID_PL_STREAM_BEGIN_LEN    16u
#define NS_HYBRID_PL_STREAM_CHUNK_LEN    16u
#define NS_HYBRID_PL_STREAM_COMMIT_LEN   8u
#define NS_HYBRID_PL_VIEWPORT_OPEN_LEN   8u
#define NS_HYBRID_PL_TILE_ACK_LEN        8u
#define NS_HYBRID_PL_CANCEL_LEN          4u
#define NS_HYBRID_PL_CLOSE_LEN           0u
#define NS_HYBRID_PL_RENDER_TILE_LEN     12u
#define NS_HYBRID_PL_SURFACE_OPEN_LEN    8u
#define NS_HYBRID_PL_SURFACE_RENDER_LEN  12u
#define NS_HYBRID_PL_SURFACE_ACQUIRE_LEN 16u
#define NS_HYBRID_PL_GET_LAST_ERROR_LEN  8u
#define NS_HYBRID_SHA256_LEN             32u

/* Inline payload field offsets (relative to start of inline payload at frame offset 54). */
#define NS_HYBRID_OB_OFF_MANIFEST_ADDR 0u
#define NS_HYBRID_OB_OFF_MANIFEST_LEN  4u
#define NS_HYBRID_OB_OFF_PEF_LEN       8u
#define NS_HYBRID_OB_OFF_PAYLOAD_LEN   12u

#define NS_HYBRID_OC_OFF_OFFSET        0u
#define NS_HYBRID_OC_OFF_BUF_ADDR      4u
#define NS_HYBRID_OC_OFF_CHUNK_LEN     8u

#define NS_HYBRID_SUB_OFF_APP_OP       0u
#define NS_HYBRID_SUB_OFF_REQ_ADDR     4u
#define NS_HYBRID_SUB_OFF_REQ_LEN      8u

#define NS_HYBRID_POLL_OFF_OUT_ADDR    0u
#define NS_HYBRID_POLL_OFF_OUT_CAP     4u

#define NS_HYBRID_SB_OFF_KIND          0u
#define NS_HYBRID_SB_OFF_TOTAL_BYTES   4u
#define NS_HYBRID_SB_OFF_META_ADDR     8u
#define NS_HYBRID_SB_OFF_META_LEN      12u

#define NS_HYBRID_SC_OFF_STREAM_ID     0u
#define NS_HYBRID_SC_OFF_SEQ           4u
#define NS_HYBRID_SC_OFF_BUF_ADDR      8u
#define NS_HYBRID_SC_OFF_CHUNK_LEN     12u

#define NS_HYBRID_SCM_OFF_STREAM_ID    0u
#define NS_HYBRID_SCM_OFF_SHA256_ADDR  4u

#define NS_HYBRID_VP_OFF_WIDTH         0u
#define NS_HYBRID_VP_OFF_HEIGHT        2u
#define NS_HYBRID_VP_OFF_TILE_SIZE     4u
#define NS_HYBRID_VP_OFF_MAX_INFLIGHT  6u

#define NS_HYBRID_TA_OFF_VIEWPORT_GEN  0u
#define NS_HYBRID_TA_OFF_TILE_SEQ      4u

#define NS_HYBRID_CAN_OFF_TARGET_REQ   0u

#define NS_HYBRID_RT_OFF_X             0u
#define NS_HYBRID_RT_OFF_Y             4u
#define NS_HYBRID_RT_OFF_WIDTH         8u
#define NS_HYBRID_RT_OFF_HEIGHT        10u

/* Additive 1.1 inline payload field offsets. */
#define NS_HYBRID_SO_OFF_WIDTH         0u
#define NS_HYBRID_SO_OFF_HEIGHT        4u

#define NS_HYBRID_SR_OFF_ARG0          0u
#define NS_HYBRID_SR_OFF_ARG1          4u
#define NS_HYBRID_SR_OFF_TS_MS         8u

#define NS_HYBRID_SA_OFF_DST_ADDR      0u
#define NS_HYBRID_SA_OFF_DST_ROWBYTES  4u
#define NS_HYBRID_SA_OFF_PACKED_WH     8u
#define NS_HYBRID_SA_OFF_LAST_SEQ      12u

#define NS_HYBRID_GLE_OFF_OUT_ADDR     0u
#define NS_HYBRID_GLE_OFF_OUT_CAP      4u

/* Additive 1.1 SHM surface and diagnostics bounds. */
#define NS_HYBRID_SHM_SURFACE_MAGIC    0x53485346u /* 'SHSF' */
#define NS_HYBRID_SURFACE_MIN_W        16u
#define NS_HYBRID_SURFACE_MIN_H        16u
#define NS_HYBRID_SURFACE_MAX_W        1600u
#define NS_HYBRID_SURFACE_MAX_H        1200u
#define NS_HYBRID_DIAG_ERR_MAX_LEN     256u

/* Reply D0 status masks, POLL event kinds, and error codes (0 means absent). */
#define NS_HYBRID_REPLY_STATUS_MASK 0xFFFF8000u
#define NS_HYBRID_REPLY_OK_BASE     0x53480000u
#define NS_HYBRID_REPLY_ERR_BASE    0x53488000u

enum {
	HYBRID_EVT_CODE_JOB_REPLY      = 1u,
	HYBRID_EVT_CODE_JOB_ERROR      = 2u,
	HYBRID_EVT_CODE_TILE_FRAME     = 3u,
	HYBRID_EVT_CODE_STREAM_CREDIT  = 4u,
	HYBRID_EVT_CODE_STREAM_CHUNK   = 5u,
	HYBRID_EVT_CODE_OPEN_READY     = 6u,
	HYBRID_EVT_CODE_SESSION_CLOSED = 7u
};

#define HYBRID_EVT_JOB_REPLY      (NS_HYBRID_REPLY_OK_BASE | HYBRID_EVT_CODE_JOB_REPLY)
#define HYBRID_EVT_JOB_ERROR      (NS_HYBRID_REPLY_OK_BASE | HYBRID_EVT_CODE_JOB_ERROR)
#define HYBRID_EVT_TILE_FRAME     (NS_HYBRID_REPLY_OK_BASE | HYBRID_EVT_CODE_TILE_FRAME)
#define HYBRID_EVT_STREAM_CREDIT  (NS_HYBRID_REPLY_OK_BASE | HYBRID_EVT_CODE_STREAM_CREDIT)
#define HYBRID_EVT_STREAM_CHUNK   (NS_HYBRID_REPLY_OK_BASE | HYBRID_EVT_CODE_STREAM_CHUNK)
#define HYBRID_EVT_OPEN_READY     (NS_HYBRID_REPLY_OK_BASE | HYBRID_EVT_CODE_OPEN_READY)
#define HYBRID_EVT_SESSION_CLOSED (NS_HYBRID_REPLY_OK_BASE | HYBRID_EVT_CODE_SESSION_CLOSED)

enum {
	HYBRID_ERR_CODE_DISABLED         = 1u,
	HYBRID_ERR_CODE_BAD_VERSION      = 2u,
	HYBRID_ERR_CODE_MALFORMED        = 3u,
	HYBRID_ERR_CODE_STALE_EPOCH      = 4u,
	HYBRID_ERR_CODE_STALE_SESSION    = 5u,
	HYBRID_ERR_CODE_BUSY             = 6u,
	HYBRID_ERR_CODE_OVERFLOW         = 7u,
	HYBRID_ERR_CODE_UNAPPROVED       = 8u,
	HYBRID_ERR_CODE_FORBIDDEN_MEM    = 9u,
	HYBRID_ERR_CODE_TIMEOUT          = 10u,
	HYBRID_ERR_CODE_CANCELLED        = 11u,
	HYBRID_ERR_CODE_INTERNAL         = 12u,
	HYBRID_ERR_CODE_REVOKED          = 13u,
	HYBRID_ERR_CODE_PENDING_APPROVAL = 14u,
	HYBRID_ERR_CODE_STALE_REV        = 15u,
	HYBRID_ERR_CODE_WORKER_TRAP      = 16u,
	HYBRID_ERR_CODE_WORKER_EXITED    = 17u,
	HYBRID_ERR_CODE_QUOTA_EXCEEDED   = 18u,
	HYBRID_ERR_CODE_NO_DATA          = 19u
};

#define HYBRID_ERR_DISABLED         (NS_HYBRID_REPLY_ERR_BASE | HYBRID_ERR_CODE_DISABLED)
#define HYBRID_ERR_BAD_VERSION      (NS_HYBRID_REPLY_ERR_BASE | HYBRID_ERR_CODE_BAD_VERSION)
#define HYBRID_ERR_MALFORMED        (NS_HYBRID_REPLY_ERR_BASE | HYBRID_ERR_CODE_MALFORMED)
#define HYBRID_ERR_STALE_EPOCH      (NS_HYBRID_REPLY_ERR_BASE | HYBRID_ERR_CODE_STALE_EPOCH)
#define HYBRID_ERR_STALE_SESSION    (NS_HYBRID_REPLY_ERR_BASE | HYBRID_ERR_CODE_STALE_SESSION)
#define HYBRID_ERR_BUSY             (NS_HYBRID_REPLY_ERR_BASE | HYBRID_ERR_CODE_BUSY)
#define HYBRID_ERR_OVERFLOW         (NS_HYBRID_REPLY_ERR_BASE | HYBRID_ERR_CODE_OVERFLOW)
#define HYBRID_ERR_UNAPPROVED       (NS_HYBRID_REPLY_ERR_BASE | HYBRID_ERR_CODE_UNAPPROVED)
#define HYBRID_ERR_FORBIDDEN_MEM    (NS_HYBRID_REPLY_ERR_BASE | HYBRID_ERR_CODE_FORBIDDEN_MEM)
#define HYBRID_ERR_TIMEOUT          (NS_HYBRID_REPLY_ERR_BASE | HYBRID_ERR_CODE_TIMEOUT)
#define HYBRID_ERR_CANCELLED        (NS_HYBRID_REPLY_ERR_BASE | HYBRID_ERR_CODE_CANCELLED)
#define HYBRID_ERR_INTERNAL         (NS_HYBRID_REPLY_ERR_BASE | HYBRID_ERR_CODE_INTERNAL)
#define HYBRID_ERR_REVOKED          (NS_HYBRID_REPLY_ERR_BASE | HYBRID_ERR_CODE_REVOKED)
#define HYBRID_ERR_PENDING_APPROVAL (NS_HYBRID_REPLY_ERR_BASE | HYBRID_ERR_CODE_PENDING_APPROVAL)
#define HYBRID_ERR_STALE_REV        (NS_HYBRID_REPLY_ERR_BASE | HYBRID_ERR_CODE_STALE_REV)
#define HYBRID_ERR_WORKER_TRAP      (NS_HYBRID_REPLY_ERR_BASE | HYBRID_ERR_CODE_WORKER_TRAP)
#define HYBRID_ERR_WORKER_EXITED    (NS_HYBRID_REPLY_ERR_BASE | HYBRID_ERR_CODE_WORKER_EXITED)
#define HYBRID_ERR_QUOTA_EXCEEDED   (NS_HYBRID_REPLY_ERR_BASE | HYBRID_ERR_CODE_QUOTA_EXCEEDED)
#define HYBRID_ERR_NO_DATA          (NS_HYBRID_REPLY_ERR_BASE | HYBRID_ERR_CODE_NO_DATA)

/* ---- Stage 1/3 budgets ---- */
#define NS_HYBRID_MAX_CHUNK_BYTES         32768u      /* 32 KiB */
#define NS_HYBRID_MAX_STREAM_META_BYTES   4096u       /* 4 KiB */
#define NS_HYBRID_UPLOAD_CAP_DEFAULT      33554432u   /* 32 MiB */
#define NS_HYBRID_UPLOAD_CAP_STRESS       134217728u  /* 128 MiB */
#define NS_HYBRID_TILE_WIDTH              256u
#define NS_HYBRID_TILE_HEIGHT             256u
#define NS_HYBRID_TILE_BYTES_PER_PIXEL    4u          /* RGBA8 */
#define NS_HYBRID_TILE_RGBA8_BYTES        262144u     /* 256 * 256 * 4 */
#define NS_HYBRID_POLL_MAX_CAP            NS_HYBRID_TILE_RGBA8_BYTES
#define NS_HYBRID_TILE_MAX_IN_FLIGHT      2u
#define NS_HYBRID_LABKIT_IDLE_BYTE_BUDGET 524288u     /* 512 KiB */
#define NS_HYBRID_LABKIT_IDLE_MAX_TICKS   1u          /* <= 1 tick / 16.6 ms */

/* ---- Package format (1.0) ---- */
#define NS_HYBRID_PKG_TYPE_APPL        0x4150504Cu /* 'APPL' */
#define NS_HYBRID_CFRG_RSRC_TYPE       0x63667267u /* 'cfrg' */
#define NS_HYBRID_CFRG_RSRC_ID         0
#define NS_HYBRID_MANIFEST_RSRC_TYPE   0x5368484Du /* 'ShHM' */
#define NS_HYBRID_MANIFEST_RSRC_ID     128
#define NS_HYBRID_MANIFEST_MAGIC       "SHM1"
#define NS_HYBRID_MANIFEST_MAGIC_LEN   4u
#define NS_HYBRID_MANIFEST_FORMAT_MAJ  1u
#define NS_HYBRID_MANIFEST_FORMAT_MIN  0u
#define NS_HYBRID_MANIFEST_HEADER_LEN  220u
#define NS_HYBRID_MANIFEST_DIGEST_LEN  212u /* manifest[0..212] before sig_offset/sig_length */
#define NS_HYBRID_MANIFEST_OPT_TILES   0x0001u
#define NS_HYBRID_MANIFEST_OPT_STREAMS 0x0002u
#define NS_HYBRID_MANIFEST_OPT_SURFACE 0x0004u
#define HYBRID_FEAT_VIEWPORT_TILES     NS_HYBRID_MANIFEST_OPT_TILES
#define HYBRID_FEAT_STREAMS            NS_HYBRID_MANIFEST_OPT_STREAMS
#define NS_HYBRID_FEAT_SURFACE         (1u << 2)
#define HYBRID_FEAT_SURFACE            NS_HYBRID_FEAT_SURFACE
#define HYBRID_FEAT_KNOWN_MASK         (HYBRID_FEAT_VIEWPORT_TILES | HYBRID_FEAT_STREAMS)
#define HYBRID_FEAT_KNOWN_MASK_V11     (HYBRID_FEAT_KNOWN_MASK | HYBRID_FEAT_SURFACE)
#define NS_HYBRID_MANIFEST_PKG_ID_LEN  64u
#define NS_HYBRID_MANIFEST_APP_VER_LEN 32u
#define NS_HYBRID_PAYLOAD_ALIGN        8u

/* Optional SHSG v1 publisher signature block appended inside the payload slice. */
#define NS_HYBRID_SIG_MAGIC            "SHSG"
#define NS_HYBRID_SIG_MAGIC_U32        0x53485347u
#define NS_HYBRID_SIG_VERSION_1        1u
#define NS_HYBRID_SIG_ALG_P256_SHA256  1u
#define NS_HYBRID_SIG_HEADER_LEN       16u
#define NS_HYBRID_SIG_MIN_PUB_ID_LEN   1u
#define NS_HYBRID_SIG_MAX_PUB_ID_LEN   64u
#define NS_HYBRID_SIG_PUBKEY_LEN       65u /* uncompressed X9.63: 0x04 || X(32) || Y(32) */
#define NS_HYBRID_SIG_MIN_DER_LEN      1u
#define NS_HYBRID_SIG_MAX_DER_LEN      80u
#define NS_HYBRID_SIG_MIN_TOTAL_LEN \
	(NS_HYBRID_SIG_HEADER_LEN + NS_HYBRID_SIG_MIN_PUB_ID_LEN + \
	 NS_HYBRID_SIG_PUBKEY_LEN + NS_HYBRID_SIG_MIN_DER_LEN)
#define NS_HYBRID_SIG_MAX_TOTAL_LEN \
	(NS_HYBRID_SIG_HEADER_LEN + NS_HYBRID_SIG_MAX_PUB_ID_LEN + \
	 NS_HYBRID_SIG_PUBKEY_LEN + NS_HYBRID_SIG_MAX_DER_LEN)

/* Manifest big-endian byte offsets (total 220 bytes). */
#define NS_HYBRID_MAN_OFF_MAGIC          0u
#define NS_HYBRID_MAN_OFF_FORMAT_MAJOR   4u
#define NS_HYBRID_MAN_OFF_FORMAT_MINOR   6u
#define NS_HYBRID_MAN_OFF_HEADER_LEN     8u
#define NS_HYBRID_MAN_OFF_FLAGS          10u
#define NS_HYBRID_MAN_OFF_REQ_FEATURES   12u
#define NS_HYBRID_MAN_OFF_OPT_FEATURES   14u
#define NS_HYBRID_MAN_OFF_MIN_SDK_MAJ    16u
#define NS_HYBRID_MAN_OFF_MIN_SDK_MIN    18u
#define NS_HYBRID_MAN_OFF_MIN_RT_MAJ     20u
#define NS_HYBRID_MAN_OFF_MIN_RT_MIN     22u
#define NS_HYBRID_MAN_OFF_MOD_ABI_MAJ    24u
#define NS_HYBRID_MAN_OFF_MOD_ABI_MIN    26u
#define NS_HYBRID_MAN_OFF_PEF_OFFSET     28u
#define NS_HYBRID_MAN_OFF_PEF_LENGTH     32u
#define NS_HYBRID_MAN_OFF_PAYLOAD_OFFSET 36u
#define NS_HYBRID_MAN_OFF_PAYLOAD_LENGTH 40u
#define NS_HYBRID_MAN_OFF_REQ_MEM_MIB    44u
#define NS_HYBRID_MAN_OFF_REQ_TIMEOUT_MS 48u
#define NS_HYBRID_MAN_OFF_PEF_SHA256     52u
#define NS_HYBRID_MAN_OFF_PAYLOAD_SHA256 84u
#define NS_HYBRID_MAN_OFF_PACKAGE_ID     116u
#define NS_HYBRID_MAN_OFF_APP_VERSION    180u
#define NS_HYBRID_MAN_OFF_SIG_OFFSET     212u
#define NS_HYBRID_MAN_OFF_SIG_LENGTH     216u

/* ---- Generic WebAssembly module ABI (frozen 1.0) ---- */
#define NS_HYBRID_MODULE_ABI_MAJOR   1u
#define NS_HYBRID_MODULE_ABI_MINOR   0u
#define NS_HYBRID_MODULE_ABI_VERSION 0x00010000u

#define NS_HYBRID_WASM_EXPORT_MEMORY        "memory"
#define NS_HYBRID_WASM_EXPORT_ABI_VERSION   "sh_abi_version"
#define NS_HYBRID_WASM_EXPORT_ALLOC         "sh_alloc"
#define NS_HYBRID_WASM_EXPORT_FREE          "sh_free"
#define NS_HYBRID_WASM_EXPORT_DISPATCH      "sh_dispatch"
#define NS_HYBRID_WASM_EXPORT_CLOSE         "sh_close"
#define NS_HYBRID_WASM_EXPORT_RENDER_TILE   "sh_render_tile"
#define NS_HYBRID_WASM_EXPORT_STREAM_COMMIT  "sh_stream_commit"
#define NS_HYBRID_WASM_EXPORT_STREAM_EXPORT  "sh_stream_export"
#define NS_HYBRID_WASM_EXPORT_RENDER_SURFACE "sh_render_surface"

/* Host-endian decoded representation of the 40-byte big-endian wire header. */
typedef struct NsHybridWireHeader {
	uint16_t proto_major;
	uint16_t proto_minor;
	uint16_t op;
	uint16_t flags;
	uint32_t boot_epoch;
	uint32_t session_id;
	uint32_t session_gen;
	uint32_t viewport_gen;
	uint32_t request_id;
	uint32_t doc_handle;
	uint32_t expected_rev;
	uint32_t payload_len;
} NsHybridWireHeader;

#ifdef __cplusplus
}

/* Compile-time contract checks. */
static_assert(NS_HYBRID_WIRE_PREFIX_LEN == 14u, "wire prefix must be 14 bytes");
static_assert(NS_HYBRID_WIRE_HEADER_LEN == 40u, "wire header must be 40 bytes");
static_assert(NS_HYBRID_WIRE_MIN_FRAME_LEN == 54u, "min wire frame must be 54 bytes");
static_assert(NS_HYBRID_WIRE_MIN_FRAME_LEN <= NS_HYBRID_WIRE_MAX_PSTR_LEN,
              "min wire frame must fit in a 255-byte Pascal string");
static_assert(NS_HYBRID_HDR_OFF_PAYLOAD_LEN + 4u == NS_HYBRID_WIRE_HEADER_LEN,
              "wire header offsets must end cleanly at 40 bytes");
static_assert((NS_HYBRID_REPLY_OK_BASE & NS_HYBRID_REPLY_STATUS_MASK) == NS_HYBRID_REPLY_OK_BASE,
              "OK base must align with status mask");
static_assert((NS_HYBRID_REPLY_ERR_BASE & NS_HYBRID_REPLY_STATUS_MASK) == NS_HYBRID_REPLY_ERR_BASE,
              "ERR base must align with status mask");
static_assert(NS_HYBRID_REPLY_OK_BASE != NS_HYBRID_REPLY_ERR_BASE,
              "OK and ERR status spaces must be disjoint");
static_assert(HYBRID_CAPS_STAGE1 == 0x000Fu, "HYBRID_CAPS_STAGE1 mismatch");
static_assert(HYBRID_CAPS_V11 == 0x003Fu, "HYBRID_CAPS_V11 mismatch");
static_assert(HYBRID_ERR_DISABLED == 0x53488001u, "HYBRID_ERR_DISABLED mismatch");
static_assert(HYBRID_ERR_INTERNAL == 0x5348800Cu, "HYBRID_ERR_INTERNAL mismatch");
static_assert(HYBRID_ERR_REVOKED == 0x5348800Du, "HYBRID_ERR_REVOKED mismatch");
static_assert(HYBRID_ERR_PENDING_APPROVAL == 0x5348800Eu, "HYBRID_ERR_PENDING_APPROVAL mismatch");
static_assert(HYBRID_ERR_STALE_REV == 0x5348800Fu, "HYBRID_ERR_STALE_REV mismatch");
static_assert(HYBRID_ERR_WORKER_TRAP == 0x53488010u, "HYBRID_ERR_WORKER_TRAP mismatch");
static_assert(HYBRID_ERR_WORKER_EXITED == 0x53488011u, "HYBRID_ERR_WORKER_EXITED mismatch");
static_assert(HYBRID_ERR_QUOTA_EXCEEDED == 0x53488012u, "HYBRID_ERR_QUOTA_EXCEEDED mismatch");
static_assert(HYBRID_ERR_NO_DATA == 0x53488013u, "HYBRID_ERR_NO_DATA mismatch");
static_assert(HYBRID_EVT_JOB_REPLY == 0x53480001u, "HYBRID_EVT_JOB_REPLY mismatch");
static_assert(HYBRID_EVT_SESSION_CLOSED == 0x53480007u, "HYBRID_EVT_SESSION_CLOSED mismatch");
static_assert(NS_HYBRID_GESTALT_PROTO == 0x53684862u, "'ShHb' mismatch");
static_assert(NS_HYBRID_GESTALT_CAPS  == 0x53684863u, "'ShHc' mismatch");
static_assert(NS_HYBRID_GESTALT_CHECK == 0x5368486Bu, "'ShHk' mismatch");
static_assert(NS_HYBRID_GESTALT_CHECK_SALT == NS_HYBRID_GESTALT_PROTO,
              "XOR check salt must equal 'ShHb'");
static_assert((0x53480100u ^ 0x4859000Fu ^ 0x53684862u) == 0x4879496Du,
              "v1.0 'ShHk' check invariant mismatch");
static_assert(HYBRID_FEAT_KNOWN_MASK == 0x0003u, "known optional feature mask mismatch");
static_assert(HYBRID_FEAT_KNOWN_MASK_V11 == 0x0007u, "v1.1 known feature mask mismatch");
static_assert(NS_HYBRID_MODULE_ABI_V11_VERSION == 0x00010001u, "v1.1 module ABI version mismatch");
static_assert(NS_HYBRID_SO_OFF_HEIGHT + 4u == NS_HYBRID_PL_SURFACE_OPEN_LEN,
              "SURFACE_OPEN inline payload must be 8 bytes");
static_assert(NS_HYBRID_SR_OFF_TS_MS + 4u == NS_HYBRID_PL_SURFACE_RENDER_LEN,
              "SURFACE_RENDER inline payload must be 12 bytes");
static_assert(NS_HYBRID_SA_OFF_LAST_SEQ + 4u == NS_HYBRID_PL_SURFACE_ACQUIRE_LEN,
              "SURFACE_ACQUIRE inline payload must be 16 bytes");
static_assert(NS_HYBRID_GLE_OFF_OUT_CAP + 4u == NS_HYBRID_PL_GET_LAST_ERROR_LEN,
              "GET_LAST_ERROR inline payload must be 8 bytes");
static_assert((0x53480101u ^ 0x4859003Fu ^ 0x53684862u) == 0x4879495Cu,
              "v1.1 'ShHk' check invariant mismatch");
static_assert(NS_HYBRID_MAX_STREAM_META_BYTES == 4096u, "stream meta cap must be 4096 bytes");
static_assert(NS_HYBRID_TILE_WIDTH * NS_HYBRID_TILE_HEIGHT * NS_HYBRID_TILE_BYTES_PER_PIXEL ==
              NS_HYBRID_TILE_RGBA8_BYTES, "tile byte count mismatch");
static_assert(NS_HYBRID_POLL_MAX_CAP == 262144u, "POLL out_cap max mismatch");
static_assert(NS_HYBRID_MAN_OFF_SIG_OFFSET == NS_HYBRID_MANIFEST_DIGEST_LEN,
              "manifest digest prefix must exclude sig_offset/sig_length");
static_assert(NS_HYBRID_MAN_OFF_SIG_LENGTH + 4u == NS_HYBRID_MANIFEST_HEADER_LEN,
              "manifest offsets must end cleanly at 220 bytes");
static_assert(NS_HYBRID_MAN_OFF_PACKAGE_ID + NS_HYBRID_MANIFEST_PKG_ID_LEN ==
              NS_HYBRID_MAN_OFF_APP_VERSION, "package_id field length mismatch");
static_assert(NS_HYBRID_MAN_OFF_APP_VERSION + NS_HYBRID_MANIFEST_APP_VER_LEN ==
              NS_HYBRID_MAN_OFF_SIG_OFFSET, "app_version field length mismatch");
static_assert(NS_HYBRID_MODULE_ABI_VERSION == 0x00010000u, "module ABI version mismatch");
static_assert(NS_HYBRID_SIG_MIN_TOTAL_LEN == 83u, "SHSG v1 min size mismatch");
static_assert(NS_HYBRID_SIG_MAX_TOTAL_LEN == 225u, "SHSG v1 max size mismatch");
static_assert(NS_HYBRID_RT_OFF_HEIGHT + 2u == NS_HYBRID_PL_RENDER_TILE_LEN,
              "RENDER_TILE inline payload must be 12 bytes");
static_assert(sizeof(NsHybridWireHeader) == NS_HYBRID_WIRE_HEADER_LEN,
              "decoded NsHybridWireHeader must match 40-byte field layout without padding");
#endif

#endif /* HYBRID_ABI_H */
