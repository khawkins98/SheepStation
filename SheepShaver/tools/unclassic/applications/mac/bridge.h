#ifndef UNCLASSIC_APPLICATIONS_BRIDGE_H
#define UNCLASSIC_APPLICATIONS_BRIDGE_H

#include "../../../../src/include/unclassic_abi_v3.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifndef UNCLASSIC_V3_HOST_TEST
#include "../../../guest-tools-launcher/guest_tools_common.h"
#include <Processes.h>

#ifndef UNCLASSIC_HAVE_STUB
/* Guest Tools Settings ABI. The stub saves D2/D3, pushes the Pascal
 * message and copies D0..D3 into caller memory on the guest side. */
static UInt16 stub[] = {
    0x2f02,         /* move.l d2,-(sp) */
    0x2f03,         /* move.l d3,-(sp) */
    0x2f2f, 0x000c, /* move.l 12(sp),-(sp)  -> pstr */
    0x42a7,         /* clr.l  -(sp)         -> dummy return slot */
    0x7000,         /* moveq  #0,d0 */
    0x7200,         /* moveq  #0,d1 */
    0x7400,         /* moveq  #0,d2 */
    0x7600,         /* moveq  #0,d3 */
    0xfe67,         /* M68K_EMUL_OP_DEBUG_STR */
    0x508f,         /* addq.l #8,sp */
    0x226f, 0x0010, /* movea.l 16(sp),a1    -> out_regs */
    0x22c0,         /* move.l d0,(a1)+ */
    0x22c1,         /* move.l d1,(a1)+ */
    0x22c2,         /* move.l d2,(a1)+ */
    0x22c3,         /* move.l d3,(a1)+ */
    0x261f,         /* move.l (sp)+,d3 */
    0x241f,         /* move.l (sp)+,d2 */
    0x4e75          /* rts */
};

_Static_assert(TARGET_CPU_PPC && sizeof(UInt32) == 4, "PPC32 CFM only");

extern pascal OSErr GetFrontProcess(ProcessSerialNumber *);
enum { suspendResumeMessage = 1, resumeFlag = 1 };
#endif /* !UNCLASSIC_HAVE_STUB */
#endif /* !UNCLASSIC_V3_HOST_TEST */

typedef void (*Uc3TransportFn)(const uint8_t *pstr_msg, uint32_t out_regs[4], void *ctx);

typedef struct {
    uint32_t session_id;
    uint32_t generation;
    uint32_t grant;
    uint32_t last_error;
    uint8_t attached;
    uint8_t paused;
#ifdef UNCLASSIC_V3_HOST_TEST
    Uc3TransportFn transport;
    void *transport_ctx;
#endif
} Uc3Session;

typedef struct {
    uint16_t flags;
    uint32_t revision;
    uint32_t close_reason;
    uint16_t top;
    uint16_t left;
    uint16_t bottom;
    uint16_t right;
    uint16_t resize_w;
    uint16_t resize_h;
} Uc3AcquireResult;

static inline uint16_t uc3_calc_rowbytes(uint16_t width, uint8_t depth)
{
    if (width < UC3_MIN_WIDTH || width > UC3_MAX_WIDTH) return 0;
    if (depth != 16u && depth != 32u) return 0;
    uint32_t bpp = (depth == 16u) ? 2u : 4u;
    uint32_t rb = ((uint32_t)width * bpp + 15u) & ~15u;
    /* QuickDraw PixMap.rowBytes reserves bits 14..15 as flags, so bit 14
     * must stay clear (< 0x4000). Both 16bpp and 32bpp share the 2048px cap. */
    if (rb == 0 || rb > UC3_MAX_ROWBYTES) return 0;
    return (uint16_t)rb;
}

static inline uint16_t uc3_max_width_for_depth(uint8_t depth)
{
    (void)depth;
    return (uint16_t)UC3_MAX_WIDTH;
}

static inline int uc3_valid_geometry(uint16_t width, uint16_t height, uint8_t depth,
                                     uint16_t *out_row_bytes, uint32_t *out_buf_len)
{
    if (height < UC3_MIN_HEIGHT || height > UC3_MAX_HEIGHT) return 0;
    uint16_t rb = uc3_calc_rowbytes(width, depth);
    if (!rb) return 0;
    uint32_t len = (uint32_t)rb * (uint32_t)height;
    if (len == 0 || len > UC3_MAX_BUFFER_BYTES) return 0;
    if (out_row_bytes) *out_row_bytes = rb;
    if (out_buf_len) *out_buf_len = len;
    return 1;
}

static inline int uc3_last_err_is(const Uc3Session *s, uint16_t code)
{
    return s && s->last_error == uc3_make_err(code);
}

static inline int uc3_set_prereq_err(Uc3Session *s)
{
    if (s) s->last_error = !s->attached ? uc3_make_err(UC3_ERR_DISCONNECTED)
                                        : uc3_make_err(UC3_ERR_BAD_GRANT);
    return 0;
}

static inline void uc3_build_hdr(uint8_t *msg, size_t payload_len, uint8_t op, uint16_t flags,
                                 uint32_t session_id, uint32_t gen, uint32_t grant_val)
{
    msg[0] = (uint8_t)(UC3_HDR_LEN + payload_len);
    memcpy(msg + 1, UC3_MAGIC, UC3_MAGIC_LEN);
    msg[1u + 12u] = UC3_ABI_VERSION;
    msg[1u + 13u] = op;
    uc3_put_be16(msg + 1u + 14u, flags);
    uc3_put_be32(msg + 1u + 16u, session_id);
    uc3_put_be32(msg + 1u + 20u, gen);
    uc3_put_be32(msg + 1u + 24u, grant_val);
}

static inline int uc3_call(Uc3Session *s, uint8_t op, uint16_t flags, uint32_t grant_val,
                           const uint8_t *payload, size_t payload_len, uint32_t out_regs[4])
{
    uint8_t msg[256];
    memset(out_regs, 0, sizeof(uint32_t) * 4u);
    if (!s || UC3_HDR_LEN + payload_len > UC3_MAX_PSTR_LEN) return 0;
    if (payload_len && !payload) return 0;

    uint32_t sid = (op == UC3_OP_OPEN || op == UC3_OP_LIST || op == UC3_OP_INSTALL_REQ)
                       ? 0u
                       : s->session_id;
    uint32_t gen = (op == UC3_OP_OPEN || op == UC3_OP_LIST || op == UC3_OP_INSTALL_REQ)
                       ? 0u
                       : s->generation;
    uc3_build_hdr(msg, payload_len, op, flags, sid, gen, grant_val);
    if (payload_len) memcpy(msg + 1u + UC3_HDR_LEN, payload, payload_len);

#ifdef UNCLASSIC_V3_HOST_TEST
    if (!s->transport) return 0;
    s->transport(msg, out_regs, s->transport_ctx);
#else
    if (!gt_host_present()) {
        s->last_error = 0;
        return 0;
    }
    CallUniversalProc((UniversalProcPtr)(void *)stub, 0x3f1, msg, out_regs);
#endif
    if (!uc3_is_ok(out_regs[0])) {
        s->last_error = out_regs[0];
        if (uc3_err_code(out_regs[0]) == UC3_ERR_BAD_GRANT) {
            s->grant = 0u;
        }
        return 0;
    }
    s->last_error = 0;
    return 1;
}

static inline int uc3_open(Uc3Session *s, uint32_t buf_addr, uint32_t buf_len,
                           uint16_t width, uint16_t height, uint16_t row_bytes,
                           uint8_t pixel_depth, const char *app_id)
{
    if (!s || !app_id) return 0;
    size_t id_len = strlen(app_id);
    if (!uc3_valid_app_id((const uint8_t *)app_id, id_len)) return 0;
    if (buf_addr < UC3_LOWMEM_GUARD || !uc3_valid_geometry(width, height, pixel_depth, NULL, NULL))
        return 0;
    if (row_bytes < (uint16_t)(width * (pixel_depth == 16u ? 2u : 4u)) ||
        row_bytes > UC3_MAX_ROWBYTES || (uint32_t)row_bytes * (uint32_t)height > buf_len ||
        buf_len > UC3_MAX_BUFFER_BYTES) {
        return 0;
    }

    uint8_t payload[16u + UC3_MAX_APP_ID_LEN];
    uc3_put_be32(payload + 0u, buf_addr);
    uc3_put_be32(payload + 4u, buf_len);
    uc3_put_be16(payload + 8u, width);
    uc3_put_be16(payload + 10u, height);
    uc3_put_be16(payload + 12u, row_bytes);
    payload[14u] = pixel_depth;
    payload[15u] = (uint8_t)id_len;
    memcpy(payload + 16u, app_id, id_len);

    uint32_t regs[4];
    if (!uc3_call(s, UC3_OP_OPEN, 0u, 0u, payload, 16u + id_len, regs)) return 0;
    if (regs[3] != UC3_ABI_VERSION || regs[1] == 0u) return 0;
    s->session_id = regs[1];
    s->generation = regs[2];
    s->grant = 0u;
    s->attached = 1u;
    s->paused = 0u;
    return 1;
}

static inline int uc3_acquire(Uc3Session *s, int request_refresh, Uc3AcquireResult *out)
{
    if (!s || !s->attached || !out) return 0;
    memset(out, 0, sizeof *out);
    uint32_t regs[4];
    if (!uc3_call(s, UC3_OP_ACQUIRE, request_refresh ? 1u : 0u, 0u, NULL, 0u, regs))
        return 0;
    out->flags = (uint16_t)(regs[0] & 0x7FFFu);
    if (out->flags & UC3_ACQ_CLOSED) {
        out->close_reason = regs[1];
    } else if (out->flags & UC3_ACQ_RESIZED) {
        out->resize_w = (uint16_t)(regs[1] >> 16);
        out->resize_h = (uint16_t)(regs[1] & 0xFFFFu);
    } else if (out->flags & UC3_ACQ_FRAME) {
        out->revision = regs[1];
        out->top = (uint16_t)(regs[2] >> 16);
        out->left = (uint16_t)(regs[2] & 0xFFFFu);
        out->bottom = (uint16_t)(regs[3] >> 16);
        out->right = (uint16_t)(regs[3] & 0xFFFFu);
    }
    return 1;
}

static inline int uc3_present(Uc3Session *s, uint32_t revision)
{
    if (!s || !s->attached) return 0;
    uint8_t payload[4];
    uc3_put_be32(payload, revision);
    uint32_t regs[4];
    return uc3_call(s, UC3_OP_PRESENT, 0u, 0u, payload, sizeof payload, regs);
}

static inline int uc3_present_dropped(Uc3Session *s, uint32_t revision)
{
    if (!s || !s->attached) return 0;
    uint8_t payload[4];
    uc3_put_be32(payload, revision);
    uint32_t regs[4];
    return uc3_call(s, UC3_OP_PRESENT, UC3_PRESENT_DROPPED, 0u, payload, sizeof payload, regs);
}

static inline int uc3_focus(Uc3Session *s, int acquire)
{
    if (!s || !s->attached) return 0;
    uint32_t regs[4];
    uint32_t req_grant = acquire ? 0u : s->grant;
    if (!uc3_call(s, UC3_OP_FOCUS, acquire ? 1u : 0u, req_grant, NULL, 0u, regs))
        return 0;
    if (acquire) {
        if (regs[1] == 0u) return 0;
        s->grant = regs[1];
    } else {
        s->grant = 0u;
    }
    return 1;
}

static inline int uc3_input_key(Uc3Session *s, uint16_t kind, uint8_t mac_vkey,
                                uint8_t key_flags, uint16_t modifiers, uint8_t ch)
{
    if (!s || !s->attached || !s->grant) return uc3_set_prereq_err(s);
    if (kind != UC3_INPUT_KEY_DOWN && kind != UC3_INPUT_KEY_UP) return 0;
    uint8_t payload[6];
    payload[0] = mac_vkey;
    payload[1] = key_flags;
    uc3_put_be16(payload + 2u, modifiers);
    payload[4] = ch;
    payload[5] = 0u;
    uint32_t regs[4];
    return uc3_call(s, UC3_OP_INPUT, kind, s->grant, payload, sizeof payload, regs);
}

static inline int uc3_input_modifiers(Uc3Session *s, uint16_t modifiers)
{
    if (!s || !s->attached || !s->grant) return uc3_set_prereq_err(s);
    uint8_t payload[2];
    uc3_put_be16(payload, modifiers);
    uint32_t regs[4];
    return uc3_call(s, UC3_OP_INPUT, UC3_INPUT_MODIFIERS, s->grant, payload, sizeof payload, regs);
}

static inline int uc3_input_pointer(Uc3Session *s, uint16_t kind, uint16_t x, uint16_t y,
                                    uint8_t buttons)
{
    if (!s || !s->attached || !s->grant) return uc3_set_prereq_err(s);
    if (kind != UC3_INPUT_POINTER_MOVE && kind != UC3_INPUT_POINTER_BUTTON) return 0;
    uint8_t payload[6];
    uc3_put_be16(payload + 0u, x);
    uc3_put_be16(payload + 2u, y);
    payload[4] = buttons;
    payload[5] = 0u;
    uint32_t regs[4];
    return uc3_call(s, UC3_OP_INPUT, kind, s->grant, payload, sizeof payload, regs);
}

static inline int uc3_input_wheel(Uc3Session *s, uint16_t x, uint16_t y, int16_t dx, int16_t dy)
{
    if (!s || !s->attached || !s->grant) return uc3_set_prereq_err(s);
    uint8_t payload[8];
    uc3_put_be16(payload + 0u, x);
    uc3_put_be16(payload + 2u, y);
    uc3_put_be16(payload + 4u, (uint16_t)dx);
    uc3_put_be16(payload + 6u, (uint16_t)dy);
    uint32_t regs[4];
    return uc3_call(s, UC3_OP_INPUT, UC3_INPUT_POINTER_WHEEL, s->grant, payload, sizeof payload, regs);
}

static inline int uc3_input_release_all(Uc3Session *s, uint16_t reason)
{
    if (!s || !s->attached || !s->grant) return uc3_set_prereq_err(s);
    uint8_t payload[2];
    uc3_put_be16(payload, reason);
    uint32_t regs[4];
    return uc3_call(s, UC3_OP_INPUT, UC3_INPUT_RELEASE_ALL, s->grant, payload, sizeof payload, regs);
}

static inline int uc3_input_menu(Uc3Session *s, int active)
{
    if (!s || !s->attached || !s->grant) return uc3_set_prereq_err(s);
    uint8_t payload[2] = { active ? 1u : 0u, 0u };
    uint32_t regs[4];
    return uc3_call(s, UC3_OP_INPUT, UC3_INPUT_MENU, s->grant, payload, sizeof payload, regs);
}

static inline int uc3_resize(Uc3Session *s, uint32_t buf_addr, uint32_t buf_len,
                             uint16_t width, uint16_t height, uint16_t row_bytes,
                             uint8_t pixel_depth)
{
    if (!s || !s->attached) return 0;
    if (buf_addr < UC3_LOWMEM_GUARD || !uc3_valid_geometry(width, height, pixel_depth, NULL, NULL))
        return 0;
    if (row_bytes < (uint16_t)(width * (pixel_depth == 16u ? 2u : 4u)) ||
        row_bytes > UC3_MAX_ROWBYTES || (uint32_t)row_bytes * (uint32_t)height > buf_len ||
        buf_len > UC3_MAX_BUFFER_BYTES) {
        return 0;
    }
    uint8_t payload[16];
    uc3_put_be32(payload + 0u, buf_addr);
    uc3_put_be32(payload + 4u, buf_len);
    uc3_put_be16(payload + 8u, width);
    uc3_put_be16(payload + 10u, height);
    uc3_put_be16(payload + 12u, row_bytes);
    payload[14u] = pixel_depth;
    payload[15u] = 0u;
    uint32_t regs[4];
    if (!uc3_call(s, UC3_OP_RESIZE, 0u, 0u, payload, sizeof payload, regs)) return 0;
    s->generation = regs[1];
    return 1;
}

static inline int uc3_clipboard_put(Uc3Session *s, uint32_t buf_addr, uint32_t byte_len)
{
    if (!s || !s->attached || !s->grant || buf_addr < UC3_LOWMEM_GUARD || byte_len > UC3_CLIP_MAX_BYTES)
        return 0;
    uint8_t payload[8];
    uc3_put_be32(payload + 0u, buf_addr);
    uc3_put_be32(payload + 4u, byte_len);
    uint32_t regs[4];
    return uc3_call(s, UC3_OP_CLIPBOARD, UC3_CLIP_PUT, s->grant, payload, sizeof payload, regs);
}

static inline int uc3_clipboard_get(Uc3Session *s, uint32_t buf_addr, uint32_t cap_len,
                                    uint32_t *out_written, uint32_t *out_total)
{
    if (!s || !s->attached || !s->grant || buf_addr < UC3_LOWMEM_GUARD || cap_len == 0u ||
        cap_len > UC3_CLIP_MAX_BYTES) {
        return 0;
    }
    uint8_t payload[8];
    uc3_put_be32(payload + 0u, buf_addr);
    uc3_put_be32(payload + 4u, cap_len);
    uint32_t regs[4];
    if (!uc3_call(s, UC3_OP_CLIPBOARD, UC3_CLIP_GET, s->grant, payload, sizeof payload, regs))
        return 0;
    uint32_t written = regs[1];
    if (written > cap_len) written = cap_len;
    if (out_written) *out_written = written;
    if (out_total) *out_total = regs[2];
    return 1;
}

static inline int uc3_clipboard_arm_copy(Uc3Session *s)
{
    if (!s || !s->attached || !s->grant) return 0;
    uint32_t regs[4];
    return uc3_call(s, UC3_OP_CLIPBOARD, UC3_CLIP_ARM_COPY, s->grant, NULL, 0u, regs);
}

static inline int uc3_pause(Uc3Session *s, int paused)
{
    if (!s || !s->attached) {
        if (s) s->last_error = uc3_make_err(UC3_ERR_DISCONNECTED);
        return 0;
    }
    uint32_t regs[4];
    if (!uc3_call(s, UC3_OP_PAUSE, paused ? 1u : 0u, 0u, NULL, 0u, regs)) return 0;
    s->paused = regs[1] ? 1u : 0u;
    return 1;
}

static inline int uc3_close(Uc3Session *s)
{
    if (!s || (!s->attached && s->session_id == 0u)) return 0;
    uint32_t regs[4];
    int ok = uc3_call(s, UC3_OP_CLOSE, 0u, 0u, NULL, 0u, regs);
    s->attached = 0u;
    s->paused = 0u;
    s->session_id = 0u;
    s->generation = 0u;
    s->grant = 0u;
    return ok;
}

static inline int uc3_list(Uc3Session *s, uint32_t buf_addr, uint32_t buf_cap,
                           uint32_t *out_written, uint32_t *out_total, uint16_t *out_count)
{
    if (!s || buf_addr < UC3_LOWMEM_GUARD || buf_cap == 0u) return 0;
    uint8_t payload[8];
    uc3_put_be32(payload + 0u, buf_addr);
    uc3_put_be32(payload + 4u, buf_cap);
    uint32_t regs[4];
    if (!uc3_call(s, UC3_OP_LIST, 0u, 0u, payload, sizeof payload, regs)) return 0;
    uint32_t written = regs[1];
    if (written > buf_cap) written = buf_cap;
    if (out_written) *out_written = written;
    if (out_total) *out_total = regs[2];
    if (out_count) *out_count = (uint16_t)(regs[0] & 0x7FFFu);
    return 1;
}

static inline int uc3_install_req(Uc3Session *s, uint32_t buf_addr, uint32_t buf_cap,
                                  int is_install, const char *flatpak_id,
                                  uint32_t *out_written, uint32_t *out_total, uint16_t *out_status)
{
    if (!s || !flatpak_id || buf_addr < UC3_LOWMEM_GUARD || buf_cap == 0u) return 0;
    size_t flen = strlen(flatpak_id);
    if (flen == 0u || UC3_HDR_LEN + 10u + flen > UC3_MAX_PSTR_LEN) return 0;
    uint8_t payload[UC3_MAX_PSTR_LEN];
    uc3_put_be32(payload + 0u, buf_addr);
    uc3_put_be32(payload + 4u, buf_cap);
    payload[8u] = is_install ? 1u : 0u;
    payload[9u] = (uint8_t)flen;
    memcpy(payload + 10u, flatpak_id, flen);
    uint32_t regs[4];
    if (!uc3_call(s, UC3_OP_INSTALL_REQ, 0u, 0u, payload, 10u + flen, regs)) return 0;
    uint32_t written = regs[1];
    if (written > buf_cap) written = buf_cap;
    if (out_written) *out_written = written;
    if (out_total) *out_total = regs[2];
    if (out_status) *out_status = (uint16_t)(regs[0] & 0x7FFFu);
    return 1;
}

static inline int uc3_open_url(Uc3Session *s, uint32_t url_addr, uint32_t url_len)
{
    if (!s || !s->attached) {
        if (s) s->last_error = uc3_make_err(UC3_ERR_DISCONNECTED);
        return 0;
    }
    if (url_addr < UC3_LOWMEM_GUARD || url_len < 8u || url_len > UC3_MAX_URL_LEN) {
        s->last_error = uc3_make_err(UC3_ERR_INVALID_ARG);
        return 0;
    }
    uint8_t payload[8];
    uc3_put_be32(payload + 0u, url_addr);
    uc3_put_be32(payload + 4u, url_len);
    uint32_t regs[4];
    return uc3_call(s, UC3_OP_OPEN_URL, 0u, 0u, payload, sizeof payload, regs);
}

static inline int uc3_inbox_put(Uc3Session *s, uint32_t buf_addr, uint32_t chunk_len,
                                uint32_t total_len, uint32_t offset, const char *name,
                                int commit)
{
    if (!s || !s->attached) {
        if (s) s->last_error = uc3_make_err(UC3_ERR_DISCONNECTED);
        return 0;
    }
    if (!name || chunk_len > UC3_MAX_INBOX_CHUNK || total_len > UC3_MAX_INBOX_FILE ||
        (chunk_len > 0u && buf_addr < UC3_LOWMEM_GUARD)) {
        s->last_error = uc3_make_err(UC3_ERR_INVALID_ARG);
        return 0;
    }
    size_t nlen = strlen(name);
    if (nlen == 0u || nlen > UC3_MAX_INBOX_NAME || UC3_HDR_LEN + 17u + nlen > UC3_MAX_PSTR_LEN) {
        s->last_error = uc3_make_err(UC3_ERR_INVALID_ARG);
        return 0;
    }
    uint8_t payload[UC3_MAX_PSTR_LEN];
    uc3_put_be32(payload + 0u, buf_addr);
    uc3_put_be32(payload + 4u, chunk_len);
    uc3_put_be32(payload + 8u, total_len);
    uc3_put_be32(payload + 12u, offset);
    payload[16u] = (uint8_t)nlen;
    memcpy(payload + 17u, name, nlen);
    uint32_t regs[4];
    return uc3_call(s, UC3_OP_INBOX_PUT, commit ? 1u : 0u, 0u, payload, 17u + nlen, regs);
}

/* Apple MacRoman 0x80..0xFF -> Unicode codepoints (Mac OS 8.5+ with Euro at 0xDB). */
static inline const uint16_t *uc3_macroman_table(void)
{
    static const uint16_t tbl[128] = {
        0x00C4u, 0x00C5u, 0x00C7u, 0x00C9u, 0x00D1u, 0x00D6u, 0x00DCu, 0x00E1u,
        0x00E0u, 0x00E2u, 0x00E4u, 0x00E3u, 0x00E5u, 0x00E7u, 0x00E9u, 0x00E8u,
        0x00EAu, 0x00EBu, 0x00EDu, 0x00ECu, 0x00EEu, 0x00EFu, 0x00F1u, 0x00F3u,
        0x00F2u, 0x00F4u, 0x00F6u, 0x00F5u, 0x00FAu, 0x00F9u, 0x00FBu, 0x00FCu,
        0x2020u, 0x00B0u, 0x00A2u, 0x00A3u, 0x00A7u, 0x2022u, 0x00B6u, 0x00DFu,
        0x00AEu, 0x00A9u, 0x2122u, 0x00B4u, 0x00A8u, 0x2260u, 0x00C6u, 0x00D8u,
        0x221Eu, 0x00B1u, 0x2264u, 0x2265u, 0x00A5u, 0x00B5u, 0x2202u, 0x2211u,
        0x220Fu, 0x03C0u, 0x222Bu, 0x00AAu, 0x00BAu, 0x03A9u, 0x00E6u, 0x00F8u,
        0x00BFu, 0x00A1u, 0x00ACu, 0x221Au, 0x0192u, 0x2248u, 0x2206u, 0x00ABu,
        0x00BBu, 0x2026u, 0x00A0u, 0x00C0u, 0x00C3u, 0x00D5u, 0x0152u, 0x0153u,
        0x2013u, 0x2014u, 0x201Cu, 0x201Du, 0x2018u, 0x2019u, 0x00F7u, 0x25CAu,
        0x00FFu, 0x0178u, 0x2044u, 0x20ACu, 0x2039u, 0x203Au, 0xFB01u, 0xFB02u,
        0x2021u, 0x00B7u, 0x201Au, 0x201Eu, 0x2030u, 0x00C2u, 0x00CAu, 0x00C1u,
        0x00CBu, 0x00C8u, 0x00CDu, 0x00CEu, 0x00CFu, 0x00CCu, 0x00D3u, 0x00D4u,
        0xF8FFu, 0x00D2u, 0x00DAu, 0x00DBu, 0x00D9u, 0x0131u, 0x02C6u, 0x02DCu,
        0x00AFu, 0x02D8u, 0x02D9u, 0x02DAu, 0x00B8u, 0x02DDu, 0x02DBu, 0x02C7u
    };
    return tbl;
}

static inline size_t uc3_macroman_to_utf8(const uint8_t *src, size_t src_len,
                                          uint8_t *dst, size_t dst_cap)
{
    if (!dst || dst_cap == 0u || !src) return 0u;
    const uint16_t *tbl = uc3_macroman_table();
    size_t out = 0u;
    for (size_t i = 0u; i < src_len; i++) {
        uint8_t ch = src[i];
        if (ch == '\r') {
            if (out + 1u > dst_cap) break;
            dst[out++] = '\n';
            if (i + 1u < src_len && src[i + 1u] == '\n') i++;
        } else if (ch < 0x80u) {
            if (out + 1u > dst_cap) break;
            dst[out++] = ch;
        } else {
            uint16_t cp = tbl[ch - 0x80u];
            if (cp < 0x0800u) {
                if (out + 2u > dst_cap) break;
                dst[out++] = (uint8_t)(0xC0u | (cp >> 6));
                dst[out++] = (uint8_t)(0x80u | (cp & 0x3Fu));
            } else {
                if (out + 3u > dst_cap) break;
                dst[out++] = (uint8_t)(0xE0u | (cp >> 12));
                dst[out++] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
                dst[out++] = (uint8_t)(0x80u | (cp & 0x3Fu));
            }
        }
    }
    return out;
}

static inline size_t uc3_utf8_to_macroman(const uint8_t *src, size_t src_len,
                                          uint8_t *dst, size_t dst_cap)
{
    if (!dst || dst_cap == 0u || !src) return 0u;
    const uint16_t *tbl = uc3_macroman_table();
    size_t i = 0u, out = 0u;
    while (i < src_len && out < dst_cap) {
        uint8_t b0 = src[i];
        if (b0 < 0x80u) {
            if (b0 == '\r') {
                dst[out++] = '\r';
                i++;
                if (i < src_len && src[i] == '\n') i++;
            } else if (b0 == '\n') {
                dst[out++] = '\r';
                i++;
            } else {
                dst[out++] = b0;
                i++;
            }
            continue;
        }
        uint32_t cp = 0xFFFFFFFFu;
        size_t adv = 1u;
        if (b0 >= 0xC2u && b0 <= 0xDFu && i + 1u < src_len) {
            uint8_t b1 = src[i + 1u];
            if ((b1 & 0xC0u) == 0x80u) {
                cp = ((uint32_t)(b0 & 0x1Fu) << 6) | (uint32_t)(b1 & 0x3Fu);
                adv = 2u;
            }
        } else if (b0 >= 0xE0u && b0 <= 0xEFu && i + 2u < src_len) {
            uint8_t b1 = src[i + 1u], b2 = src[i + 2u];
            if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u &&
                !(b0 == 0xE0u && b1 < 0xA0u) && !(b0 == 0xEDu && b1 >= 0xA0u)) {
                cp = ((uint32_t)(b0 & 0x0Fu) << 12) | ((uint32_t)(b1 & 0x3Fu) << 6) |
                     (uint32_t)(b2 & 0x3Fu);
                adv = 3u;
            }
        } else if (b0 >= 0xF0u && b0 <= 0xF4u && i + 3u < src_len) {
            uint8_t b1 = src[i + 1u], b2 = src[i + 2u], b3 = src[i + 3u];
            if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u && (b3 & 0xC0u) == 0x80u &&
                !(b0 == 0xF0u && b1 < 0x90u) && !(b0 == 0xF4u && b1 > 0x8Fu)) {
                cp = 0x10000u; /* Valid supplementary plane char, no MacRoman mapping */
                adv = 4u;
            }
        }
        uint8_t mapped = '?';
        if (cp <= 0xFFFFu) {
            for (size_t k = 0u; k < 128u; k++) {
                if (tbl[k] == (uint16_t)cp) {
                    mapped = (uint8_t)(0x80u + k);
                    break;
                }
            }
        }
        dst[out++] = mapped;
        i += adv;
    }
    return out;
}
#endif
