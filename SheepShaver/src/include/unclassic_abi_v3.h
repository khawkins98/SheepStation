/*
 * unclassic_abi_v3.h - Frozen transport-agnostic FE67 v3 + uc3 + virtio-serial
 *                      MUX wire contract (Milestone 1).
 *
 * Shared across:
 *   - SheepShaver C++ engine (unclassic_sessions.h, test_sessions.cpp)
 *   - Classic Mac PPC client (applications/mac/bridge.h, calc.c)
 *   - Host RFB relay / Linux session MUX (matching constants documented in
 *     docs/dev/UNCLASSIC-FE67-V3-CONTRACT.md)
 *
 * Must compile cleanly as both C11 and C++17 with -Wall -Wextra -Werror.
 */
#ifndef UNCLASSIC_ABI_V3_H
#define UNCLASSIC_ABI_V3_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define UC3_MAGIC "[UNCLASSIC3]"
#define UC3_MAGIC_LEN 12u
#define UC3_ABI_VERSION 3u
#define UC3_HDR_LEN 28u
#define UC3_MAX_PSTR_LEN 255u

#define UC3_OK_TAG 0x55430000u
#define UC3_ERR_FLAG 0x00008000u
#define UC3_STATUS_MASK 0xFFFF8000u

#define UC3_MAX_SESSIONS 32u
#define UC3_MAX_WIDTH 2048u
#define UC3_MAX_HEIGHT 2048u
#define UC3_MIN_WIDTH 64u
#define UC3_MIN_HEIGHT 64u
#define UC3_MAX_ROWBYTES 0x3FFFu
#define UC3_LOWMEM_GUARD 0x2000u
#define UC3_MAX_BUFFER_BYTES (64u * 1024u * 1024u)
#define UC3_MAX_APP_ID_LEN 64u
#define UC3_CLIP_MAX_BYTES 65536u
#define UC3_MAX_URL_LEN 2048u
#define UC3_MAX_INBOX_NAME 128u
#define UC3_MAX_INBOX_CHUNK 32768u
#define UC3_MAX_INBOX_FILE (16u * 1024u * 1024u)
#define UC3_HOST_MAX_FRAME (64u * 1024u * 1024u)
#define UC3_HOST_HDR_LEN 8u
#define UC3_MUX_HDR_LEN 12u
#define UC3_MUX_MAX_PAYLOAD (1024u * 1024u)

#define UC3_SOCKET_NAME "uc3"

enum Uc3Op {
	UC3_OP_OPEN = 'O',
	UC3_OP_ACQUIRE = 'Q',
	UC3_OP_PRESENT = 'P',
	UC3_OP_FOCUS = 'F',
	UC3_OP_INPUT = 'I',
	UC3_OP_RESIZE = 'Z',
	UC3_OP_CLIPBOARD = 'C',
	UC3_OP_PAUSE = 'U',
	UC3_OP_CLOSE = 'X',
	UC3_OP_LIST = 'L',
	UC3_OP_INSTALL_REQ = 'N',
	UC3_OP_OPEN_URL = 'G',
	UC3_OP_INBOX_PUT = 'B'
};

enum Uc3Error {
	UC3_ERR_NONE = 0,
	UC3_ERR_INVALID_ARG = 1,
	UC3_ERR_NO_SESSION = 2,
	UC3_ERR_BAD_GENERATION = 3,
	UC3_ERR_BAD_GRANT = 4,
	UC3_ERR_INVALID_BUFFER = 5,
	UC3_ERR_FORBIDDEN_RANGE = 6,
	UC3_ERR_DISCONNECTED = 7,
	UC3_ERR_BUSY = 8,
	UC3_ERR_UNSUPPORTED = 9,
	UC3_ERR_NOT_READY = 10,
	UC3_ERR_OVERFLOW = 11
};

enum Uc3AcquireFlags {
	UC3_ACQ_FRAME = 1u << 0,
	UC3_ACQ_CLOSED = 1u << 1,
	UC3_ACQ_RESIZED = 1u << 2,
	UC3_ACQ_FULL = 1u << 3,
	UC3_ACQ_CLIP_READY = 1u << 4
};

enum Uc3InputKind {
	UC3_INPUT_KEY_DOWN = 1,
	UC3_INPUT_KEY_UP = 2,
	UC3_INPUT_MODIFIERS = 3,
	UC3_INPUT_POINTER_MOVE = 4,
	UC3_INPUT_POINTER_BUTTON = 5,
	UC3_INPUT_POINTER_WHEEL = 6,
	UC3_INPUT_RELEASE_ALL = 7,
	UC3_INPUT_MENU = 8
};

enum Uc3ReleaseReason {
	UC3_RELEASE_MENU = 1,
	UC3_RELEASE_SUSPEND = 2,
	UC3_RELEASE_FOCUS_LOSS = 3,
	UC3_RELEASE_DETACH = 4
};

enum Uc3CloseReason {
	UC3_CLOSE_APP_EXIT_OK = 0,
	UC3_CLOSE_ERROR = 1,
	UC3_CLOSE_APP_FAILED = 2,
	UC3_CLOSE_TRANSPORT_EOF = 3
};

enum Uc3ClipOp {
	UC3_CLIP_PUT = 1,
	UC3_CLIP_GET = 2,
	UC3_CLIP_ARM_COPY = 3
};

/* Classic EventRecord.modifiers bitmasks */
enum Uc3ModMask {
	UC3_MOD_CMD = 0x0100u,
	UC3_MOD_SHIFT = 0x0200u,
	UC3_MOD_ALPHA_LOCK = 0x0400u,
	UC3_MOD_OPTION = 0x0800u,
	UC3_MOD_CONTROL = 0x1000u,
	UC3_MOD_RIGHT_SHIFT = 0x2000u,
	UC3_MOD_RIGHT_OPTION = 0x4000u,
	UC3_MOD_RIGHT_CONTROL = 0x8000u
};

/* Pointer button mask bits */
enum Uc3ButtonMask {
	UC3_BTN_LEFT = 1u << 0,
	UC3_BTN_RIGHT = 1u << 1,
	UC3_BTN_MIDDLE = 1u << 2
};

/* Host Unix socket ($NS_UNCLASSIC_DIR/uc3) framed binary message types */
enum Uc3HostMsgType {
	UC3H_OPEN = 1,
	UC3H_FRAME = 2,
	UC3H_RESIZED = 3,
	UC3H_CLOSED = 4,
	UC3H_PRESENT = 5,
	UC3H_FOCUS = 6,
	UC3H_INPUT = 7,
	UC3H_RESIZE = 8,
	UC3H_CLIP_PUT = 9,
	UC3H_CLIP_ARM_COPY = 10,
	UC3H_CLIP_DATA = 11,
	UC3H_PAUSE = 12,
	UC3H_CLOSE = 13,
	UC3H_MENU = 14,
	UC3H_REFRESH = 15,
	UC3H_LIST = 16,
	UC3H_LIST_REPLY = 17,
	UC3H_INSTALL_REQ = 18,
	UC3H_INSTALL_REPLY = 19,
	UC3H_OPEN_URL = 20,
	UC3H_INBOX_PUT = 21
};

enum Uc3PresentFlags {
	UC3_PRESENT_DROPPED = 1u << 0
};

enum Uc3HostPresentFlags {
	UC3H_PRESENT_DROPPED = 1u << 0
};

enum Uc3HostFrameFlags {
	UC3H_FRAME_FULL = 1u << 0,
	UC3H_FRAME_DEPTH16 = 1u << 1,
	UC3H_FRAME_SHM = 1u << 2
};

/* Framed virtio-serial MUX (channel_id u16, epoch u32, flags u16, len u32) */
enum Uc3MuxFlags {
	UC3_MUX_DATA = 0x0001u,
	UC3_MUX_OPEN = 0x0002u,
	UC3_MUX_READY = 0x0004u,
	UC3_MUX_CLOSE = 0x0008u,
	UC3_MUX_ERROR = 0x0010u,
	UC3_MUX_RESET_ACK = 0x0020u,
	UC3_MUX_HELLO = 0x0040u,
	UC3_MUX_QUARANTINED = 0x0080u,
	UC3_MUX_ACTION = 0x0100u
};

enum Uc3MuxActionKind {
	UC3_ACTION_OPEN_URL = 1,
	UC3_ACTION_INBOX_PUT = 2
};

static inline void uc3_put_be16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v >> 8);
	p[1] = (uint8_t)(v & 0xffu);
}

static inline void uc3_put_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)((v >> 16) & 0xffu);
	p[2] = (uint8_t)((v >> 8) & 0xffu);
	p[3] = (uint8_t)(v & 0xffu);
}

static inline uint16_t uc3_get_be16(const uint8_t *p)
{
	return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline uint32_t uc3_get_be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline int uc3_is_ok(uint32_t d0)
{
	return (d0 & UC3_STATUS_MASK) == UC3_OK_TAG;
}

static inline uint32_t uc3_make_ok(uint16_t flags)
{
	return UC3_OK_TAG | (uint32_t)(flags & 0x7FFFu);
}

static inline uint32_t uc3_make_err(uint16_t err)
{
	return UC3_OK_TAG | UC3_ERR_FLAG | (uint32_t)(err & 0x7FFFu);
}

static inline uint16_t uc3_err_code(uint32_t d0)
{
	return (uint16_t)(d0 & 0x7FFFu);
}

static inline int uc3_valid_app_id(const uint8_t *id, size_t len)
{
	if (!id || len < 1u || len > UC3_MAX_APP_ID_LEN) return 0;
	uint8_t c0 = id[0];
	if (!((c0 >= 'a' && c0 <= 'z') || (c0 >= '0' && c0 <= '9'))) return 0;
	for (size_t i = 1u; i < len; ++i) {
		uint8_t c = id[i];
		if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
		      c == '.' || c == '_' || c == '-')) {
			return 0;
		}
	}
	return 1;
}

#ifdef __cplusplus
}
#endif

#endif /* UNCLASSIC_ABI_V3_H */
