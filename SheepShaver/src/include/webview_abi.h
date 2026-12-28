/*
 * webview_abi.h - Wire protocol constants and layout for SHEEP-WEBVIEW v1.0.
 *
 * Host Web Service bridge over OP_DEBUG_STR (0xfe67) for the Mac OS 9
 * Platinum browser helper (Option A: dedicated out-of-process WKWebView).
 * Default OFF unless NS_WEBVIEW=1 or `webview true` pref is set.
 *
 * Distinct from frozen Hybrid Applications 1.0 (never reuses '[SHEEP-HYBRID]'
 * or Hybrid Gestalt selectors).
 */
#ifndef WEBVIEW_ABI_H
#define WEBVIEW_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Protocol version ---- */
#define NS_WEBVIEW_PROTO_MAJOR 1u
#define NS_WEBVIEW_PROTO_MINOR 0u

/* ---- Wire envelope (47 bytes fixed, big-endian, fits inside Str255) ---- */
#define NS_WEBVIEW_WIRE_PREFIX       "[SHEEP-WEBVIEW]"
#define NS_WEBVIEW_WIRE_PREFIX_LEN   15u
#define NS_WEBVIEW_WIRE_MAGIC        0x53485756u /* 'SHWV' */
#define NS_WEBVIEW_WIRE_HEADER_BYTES 32u
#define NS_WEBVIEW_WIRE_TOTAL_BYTES  47u
#define NS_WEBVIEW_WIRE_MAX_PSTR_LEN 255u

/* Byte offsets relative to start of the 47-byte envelope. */
#define NS_WEBVIEW_ENV_OFF_PREFIX      0u
#define NS_WEBVIEW_ENV_OFF_MAGIC       15u
#define NS_WEBVIEW_ENV_OFF_PROTO_MAJOR 19u
#define NS_WEBVIEW_ENV_OFF_PROTO_MINOR 21u
#define NS_WEBVIEW_ENV_OFF_OP          23u
#define NS_WEBVIEW_ENV_OFF_TAB_ID      25u
#define NS_WEBVIEW_ENV_OFF_BOOT_EPOCH  27u
#define NS_WEBVIEW_ENV_OFF_ARG0        31u
#define NS_WEBVIEW_ENV_OFF_ARG1        35u
#define NS_WEBVIEW_ENV_OFF_ARG2        39u
#define NS_WEBVIEW_ENV_OFF_ARG3        43u

/* ---- Resource and geometry bounds ---- */
#define NS_WEBVIEW_MAX_TABS        8u
#define NS_WEBVIEW_MAX_URL_LEN     2048u
#define NS_WEBVIEW_MAX_STATE_BYTES 4096u
#define NS_WEBVIEW_MIN_W           160u
#define NS_WEBVIEW_MAX_W           1600u
#define NS_WEBVIEW_MIN_H           120u
#define NS_WEBVIEW_MAX_H           1200u

/* Stricter than UC3_LOWMEM_GUARD (0x2000): Mac OS 9 low-memory globals and
 * vectors below 0x3000 must never be read or written by the WebView bridge. */
#define NS_WEBVIEW_LOWMEM_GUARD    0x3000u

/* ---- Error codes returned in d0 ---- */
enum {
	WV_OK                 = 0u,
	WV_ERR_DISABLED       = 1u,
	WV_ERR_BAD_HEADER     = 2u,
	WV_ERR_BAD_EPOCH      = 3u,
	WV_ERR_BAD_TAB        = 4u,
	WV_ERR_LIMIT          = 5u,
	WV_ERR_BAD_ARG        = 6u,
	WV_ERR_FORBIDDEN_MEM  = 7u,
	WV_ERR_BLOCKED_SCHEME = 8u,
	WV_ERR_HELPER_DOWN    = 9u,
	WV_ERR_INTERNAL       = 10u
};

/* ---- Capability bits returned in d3 of WV_OP_HELLO ---- */
#define WV_CAP_VIDEO_SHM    (1u << 0)
#define WV_CAP_DIRECT_AUDIO (1u << 1)
#define WV_CAP_HOVER_JS     (1u << 2)

/* ---- State flags returned in d3 of WV_OP_GET_STATE ---- */
#define WV_ST_LOADING      (1u << 0)
#define WV_ST_CAN_BACK     (1u << 1)
#define WV_ST_CAN_FWD      (1u << 2)
#define WV_ST_MUTED        (1u << 3)
#define WV_ST_FRAME_READY  (1u << 4)
#define WV_ST_CURSOR_SHIFT 8u
#define WV_ST_CURSOR_MASK  0x0Fu /* bits 8..11 */

enum {
	WV_CURSOR_ARROW = 0u,
	WV_CURSOR_HAND  = 1u,
	WV_CURSOR_IBEAM = 2u
};

/* ---- Navigation actions (arg0 of WV_OP_NAV_ACTION) ---- */
enum {
	WV_NAV_BACK        = 1u,
	WV_NAV_FORWARD     = 2u,
	WV_NAV_RELOAD      = 3u,
	WV_NAV_STOP        = 4u,
	WV_NAV_MUTE_TOGGLE = 5u,
	WV_NAV_ZOOM_IN     = 6u,
	WV_NAV_ZOOM_OUT    = 7u,
	WV_NAV_ZOOM_RESET  = 8u
};

/* ---- Mouse event kinds (high 16 bits of arg0 in WV_OP_MOUSE) ---- */
enum {
	WV_MOUSE_DOWN        = 1u,
	WV_MOUSE_UP          = 2u,
	WV_MOUSE_MOVE        = 3u,
	WV_MOUSE_DRAG        = 4u,
	WV_MOUSE_DBLCLICK    = 5u,
	WV_MOUSE_RIGHT_CLICK = 6u
};

/* ---- Key event kinds (high 16 bits of arg0 in WV_OP_KEY) ---- */
enum {
	WV_KEY_DOWN = 1u,
	WV_KEY_UP   = 2u,
	WV_KEY_AUTO = 3u
};

/* ---- Wire opcodes ---- */
enum {
	WV_OP_HELLO         = 1u,
	WV_OP_OPEN_TAB      = 2u,
	WV_OP_CLOSE_TAB     = 3u,
	WV_OP_NAVIGATE      = 4u,
	WV_OP_NAV_ACTION    = 5u,
	WV_OP_RESIZE        = 6u,
	WV_OP_SET_VISIBLE   = 7u,
	WV_OP_MOUSE         = 8u,
	WV_OP_SCROLL        = 9u,
	WV_OP_KEY           = 10u,
	WV_OP_GET_STATE     = 11u,
	WV_OP_ACQUIRE_FRAME = 12u
};

/* Host-endian decoded representation of the 32-byte big-endian header. */
typedef struct NsWebViewWireHeader {
	uint32_t magic;
	uint16_t proto_major;
	uint16_t proto_minor;
	uint16_t op;
	uint16_t tab_id;
	uint32_t boot_epoch;
	uint32_t arg0;
	uint32_t arg1;
	uint32_t arg2;
	uint32_t arg3;
} NsWebViewWireHeader;

#ifdef __cplusplus
}

/* Compile-time contract checks. */
static_assert(NS_WEBVIEW_WIRE_PREFIX_LEN == 15u, "wire prefix must be 15 bytes");
static_assert(NS_WEBVIEW_WIRE_HEADER_BYTES == 32u, "wire header must be 32 bytes");
static_assert(NS_WEBVIEW_WIRE_PREFIX_LEN + NS_WEBVIEW_WIRE_HEADER_BYTES ==
              NS_WEBVIEW_WIRE_TOTAL_BYTES, "wire total must equal prefix + header");
static_assert(NS_WEBVIEW_WIRE_TOTAL_BYTES == 47u, "wire envelope must be 47 bytes");
static_assert(NS_WEBVIEW_WIRE_TOTAL_BYTES <= NS_WEBVIEW_WIRE_MAX_PSTR_LEN,
              "wire envelope must fit inside Str255");
static_assert(NS_WEBVIEW_ENV_OFF_ARG3 + 4u == NS_WEBVIEW_WIRE_TOTAL_BYTES,
              "envelope offsets must end cleanly at 47 bytes");
static_assert(NS_WEBVIEW_WIRE_MAGIC == 0x53485756u, "'SHWV' magic mismatch");
static_assert(sizeof(NsWebViewWireHeader) == NS_WEBVIEW_WIRE_HEADER_BYTES,
              "decoded NsWebViewWireHeader must match 32-byte field layout without padding");
#endif

#endif /* WEBVIEW_ABI_H */
