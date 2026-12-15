#ifdef NDEBUG
#error "Profile tests require assertions"
#endif
#define UNCLASSIC_V3_HOST_TEST 1
#include "bridge.h"
#include "profile.h"
#include <assert.h>
#include <stdio.h>

static size_t makeUprfV2(uint8_t *buf, uint8_t caps, const char *app_id, const char *title)
{
    size_t id_len = strlen(app_id);
    size_t t_len = strlen(title);
    buf[0] = '2';
    buf[1] = caps;
    buf[2] = (uint8_t)id_len;
    memcpy(buf + 3, app_id, id_len);
    buf[3 + id_len] = (uint8_t)t_len;
    memcpy(buf + 4 + id_len, title, t_len);
    return 4 + id_len + t_len;
}

static void testProfileV1AndV2(void)
{
    const uint32_t signatures[] = {
        0x55635762, 0x55634361, 0x55634d70, 0x55634177,
        0x5563476e, 0x55635269, 0x55635772, 0x55633230
    };
    const char *records[] = {
        "1WUcWb", "1CUcCa", "1MUcMp", "1AUcAw",
        "1GUcGn", "1RUcRi", "1LUcWr", "1PUc20"
    };
    const char *expected_ids[] = {
        "firefox", "galculator", "mousepad", "abiword",
        "gnumeric", "ristretto", "libreoffice-writer", "gnome-2048"
    };
    for (unsigned i = 0; i < 8; i++) {
        const AppProfile *p = matchProfile(signatures[i], records[i], 6);
        assert(p && p->record[1] == "WCMAGRLP"[i]);
        assert(strlen(p->name) + strlen(" - UnClassic") <= 31);

        ParsedProfile parsed;
        assert(parseAppProfile(signatures[i], records[i], 6, &parsed));
        assert(parsed.version == 1);
        assert(parsed.legacy_slot == "WCMAGRLP"[i]);
        assert(!strcmp(parsed.app_id, expected_ids[i]));
        assert(!strcmp(parsed.title, p->name));

        for (unsigned j = 0; j < 8; j++) {
            if (i == j) continue;
            assert(!matchProfile(signatures[j], records[i], 6));
            assert(!parseAppProfile(signatures[j], records[i], 6, &parsed));
            char mixed[6];
            memcpy(mixed, records[i], 6);
            mixed[1] = records[j][1];
            assert(!matchProfile(signatures[i], mixed, 6));
            assert(!parseAppProfile(signatures[i], mixed, 6, &parsed));
        }
    }
    assert(!matchProfile(signatures[0], "2WUcWb", 6));
    assert(!matchProfile(signatures[0], "1WUcWb", 7));
    assert(!matchProfile(signatures[0], "1W", 2));
    assert(!matchProfile(signatures[0], NULL, 6));
    assert(!matchProfile(0, "1WUcWb", 6));

    /* v2 generic 'UPrf' accepts arbitrary 9th+ apps regardless of creator code. */
    uint8_t v2[128];
    ParsedProfile parsed;
    size_t len = makeUprfV2(v2, UC_PROF_CAP_DOCUMENT | UC_PROF_CAP_VOLUME_SHARE,
                            "geany", "Geany");
    assert(parseAppProfile(0x55303039u, v2, len, &parsed));
    assert(parsed.version == 2);
    assert(parsed.caps == (UC_PROF_CAP_DOCUMENT | UC_PROF_CAP_VOLUME_SHARE));
    assert(parsed.legacy_slot == 0);
    assert(!strcmp(parsed.app_id, "geany"));
    assert(!strcmp(parsed.title, "Geany"));

    /* Max valid boundaries: 64-char app_id + 31-char title. */
    char max_id[65], max_title[32];
    memset(max_id, 'a', 64);
    max_id[64] = '\0';
    memset(max_title, 'Z', 31);
    max_title[31] = '\0';
    len = makeUprfV2(v2, UC_PROF_CAP_BROWSER, max_id, max_title);
    assert(len == 99);
    assert(parseAppProfile(0u, v2, len, &parsed));
    assert(!strcmp(parsed.app_id, max_id));
    assert(!strcmp(parsed.title, max_title));

    /* Reject truncated, oversized, bad-char, or wrong-version v2 payloads. */
    assert(!parseAppProfile(0x55634170u, v2, len - 1, &parsed));
    assert(!parseAppProfile(0x55634170u, v2, len + 1, &parsed));
    v2[0] = '3';
    assert(!parseAppProfile(0x55634170u, v2, len, &parsed));

    len = makeUprfV2(v2, 0, "bad/id", "Title");
    assert(!parseAppProfile(0x55634170u, v2, len, &parsed));
    len = makeUprfV2(v2, 0, "BadId", "Title");
    assert(!parseAppProfile(0x55634170u, v2, len, &parsed));
    len = makeUprfV2(v2, 0, ".dot", "Title");
    assert(!parseAppProfile(0x55634170u, v2, len, &parsed));
    len = makeUprfV2(v2, 0, "-dash", "Title");
    assert(!parseAppProfile(0x55634170u, v2, len, &parsed));
    len = makeUprfV2(v2, 0, "_under", "Title");
    assert(!parseAppProfile(0x55634170u, v2, len, &parsed));
    len = makeUprfV2(v2, 0, "0app.1_2-3", "Valid");
    assert(parseAppProfile(0x55634170u, v2, len, &parsed));
    assert(parseAppProfile(signatures[1], records[1], 6, &parsed) && (parsed.caps & UC_PROF_CAP_CALC));
    assert(parseAppProfile(signatures[5], records[5], 6, &parsed) && (parsed.caps & UC_PROF_CAP_VIEWER));
    assert(parseAppProfile(signatures[7], records[7], 6, &parsed) && (parsed.caps & UC_PROF_CAP_GAME));

    /* v2 role + volume capability parity with MUX_MANIFEST across bits 0..5. */
    struct {
        uint8_t caps;
        const char *id;
        const char *title;
    } v2_roles[] = {
        {UC_PROF_CAP_BROWSER, "firefox", "Firefox"},
        {UC_PROF_CAP_CALC, "galculator", "Calculator"},
        {UC_PROF_CAP_DOCUMENT, "geany", "Geany"},
        {UC_PROF_CAP_DOCUMENT | UC_PROF_CAP_VOLUME_SHARE, "geany", "Geany"},
        {UC_PROF_CAP_DOCUMENT | UC_PROF_CAP_VIEWER, "ristretto", "Ristretto"},
        {UC_PROF_CAP_DOCUMENT | UC_PROF_CAP_VOLUME_SHARE | UC_PROF_CAP_VIEWER, "ristretto", "Ristretto"},
        {UC_PROF_CAP_DOCUMENT | UC_PROF_CAP_GAME, "gnome-2048", "2048"},
    };
    for (unsigned i = 0; i < sizeof v2_roles / sizeof v2_roles[0]; i++) {
        len = makeUprfV2(v2, v2_roles[i].caps, v2_roles[i].id, v2_roles[i].title);
        assert(parseAppProfile(0x55303039u, v2, len, &parsed));
        assert(parsed.version == 2);
        assert(parsed.caps == v2_roles[i].caps);
        assert(!strcmp(parsed.app_id, v2_roles[i].id));
        assert(!strcmp(parsed.title, v2_roles[i].title));
    }
    const uint8_t bad_caps[] = {
        0x40u,
        UC_PROF_CAP_BROWSER | UC_PROF_CAP_CALC,
        UC_PROF_CAP_BROWSER | UC_PROF_CAP_DOCUMENT,
        UC_PROF_CAP_CALC | UC_PROF_CAP_VOLUME_SHARE,
        UC_PROF_CAP_GAME | UC_PROF_CAP_VOLUME_SHARE,
        UC_PROF_CAP_VOLUME_SHARE,
    };
    for (unsigned i = 0; i < sizeof bad_caps / sizeof bad_caps[0]; i++) {
        len = makeUprfV2(v2, bad_caps[i], "geany", "Geany");
        assert(!parseAppProfile(0x55303039u, v2, len, &parsed));
    }
    len = makeUprfV2(v2, 0, "good_id.1-2", "Bad\nTitle");
    assert(!parseAppProfile(0x55634170u, v2, len, &parsed));
    v2[0] = '2'; v2[1] = 0; v2[2] = 0; v2[3] = 1; v2[4] = 'X';
    assert(!parseAppProfile(0x55634170u, v2, 5, &parsed));
    v2[0] = '2'; v2[1] = 0; v2[2] = 65;
    assert(!parseAppProfile(0x55634170u, v2, 72, &parsed));
    v2[0] = '2'; v2[1] = 0; v2[2] = 1; v2[3] = 'a'; v2[4] = 0;
    assert(!parseAppProfile(0x55634170u, v2, 5, &parsed));
    v2[0] = '2'; v2[1] = 0; v2[2] = 1; v2[3] = 'a'; v2[4] = 32;
    assert(!parseAppProfile(0x55634170u, v2, 37, &parsed));
}

typedef struct {
    uint8_t last_msg[256];
    uint32_t next_regs[4];
    int calls;
} MockTransport;

static void mockTransport(const uint8_t *pstr_msg, uint32_t out_regs[4], void *ctx)
{
    MockTransport *m = (MockTransport *)ctx;
    m->calls++;
    memcpy(m->last_msg, pstr_msg, (size_t)pstr_msg[0] + 1u);
    memcpy(out_regs, m->next_regs, sizeof(uint32_t) * 4u);
}

static void testV3WireAndGeometry(void)
{
    /* Geometry and QuickDraw < 0x4000 rowBytes checks. */
    uint16_t rb = 0;
    uint32_t blen = 0;
    assert(uc3_calc_rowbytes(512, 32) == 2048);
    assert(uc3_calc_rowbytes(513, 32) == 2064);
    assert(uc3_calc_rowbytes(512, 16) == 1024);
    assert(uc3_calc_rowbytes(513, 16) == 1040);
    assert(uc3_max_width_for_depth(32) == 2048);
    assert(uc3_max_width_for_depth(16) == 2048);
    assert(uc3_calc_rowbytes(2048, 32) == 8192);
    assert(uc3_calc_rowbytes(2049, 32) == 0);
    assert(uc3_calc_rowbytes(2048, 16) == 4096);
    assert(uc3_calc_rowbytes(2049, 16) == 0);
    assert(uc3_valid_geometry(1024, 768, 32, &rb, &blen) && rb == 4096 && blen == 4096u * 768u);
    assert(!uc3_valid_geometry(63, 64, 32, &rb, &blen));
    assert(!uc3_valid_geometry(64, 63, 16, &rb, &blen));
    assert(uc3_valid_geometry(2048, 2048, 32, &rb, &blen) && rb == 8192u && blen == 16u * 1024u * 1024u);
    assert(!uc3_valid_geometry(2048, 2049, 32, &rb, &blen));
    assert(!uc3_valid_geometry(2049, 600, 32, &rb, &blen));

    MockTransport mock = {0};
    Uc3Session s = {0};
    s.transport = mockTransport;
    s.transport_ctx = &mock;

    /* LowMem address must fail closed before calling transport. */
    assert(!uc3_open(&s, 0x1000u, 512u * 4u * 384u, 512, 384, 2048, 32, "geany"));
    assert(mock.calls == 0);

    mock.next_regs[0] = uc3_make_ok(0);
    mock.next_regs[1] = 7u;
    mock.next_regs[2] = 42u;
    mock.next_regs[3] = UC3_ABI_VERSION;
    assert(uc3_open(&s, 0x01000000u, 2048u * 384u, 512, 384, 2048, 32, "geany"));
    assert(s.attached == 1 && s.session_id == 7u && s.generation == 42u && s.grant == 0u);
    assert(mock.last_msg[0] == UC3_HDR_LEN + 16u + 5u);
    assert(!memcmp(mock.last_msg + 1, UC3_MAGIC, UC3_MAGIC_LEN));
    assert(mock.last_msg[1 + 12] == UC3_ABI_VERSION);
    assert(mock.last_msg[1 + 13] == UC3_OP_OPEN);
    assert(uc3_get_be32(mock.last_msg + 1 + 16) == 0u);
    assert(uc3_get_be32(mock.last_msg + 1 + 20) == 0u);
    assert(uc3_get_be32(mock.last_msg + 1 + UC3_HDR_LEN) == 0x01000000u);
    assert(uc3_get_be32(mock.last_msg + 1 + UC3_HDR_LEN + 4) == 2048u * 384u);
    assert(uc3_get_be16(mock.last_msg + 1 + UC3_HDR_LEN + 8) == 512u);
    assert(uc3_get_be16(mock.last_msg + 1 + UC3_HDR_LEN + 10) == 384u);
    assert(uc3_get_be16(mock.last_msg + 1 + UC3_HDR_LEN + 12) == 2048u);
    assert(mock.last_msg[1 + UC3_HDR_LEN + 14] == 32u);
    assert(mock.last_msg[1 + UC3_HDR_LEN + 15] == 5u);
    assert(!memcmp(mock.last_msg + 1 + UC3_HDR_LEN + 16, "geany", 5));

    /* Input calls require focus grant. */
    assert(!uc3_input_key(&s, UC3_INPUT_KEY_DOWN, 0x00u, 0u, UC3_MOD_CMD, 'a'));

    /* Clipboard ops fail closed when s.grant == 0; UC3_ERR_BAD_GRANT clears grant. */
    uint32_t pre_written = 0, pre_total = 0;
    assert(!uc3_clipboard_arm_copy(&s));
    assert(!uc3_clipboard_put(&s, 0x03000000u, 12u));
    assert(!uc3_clipboard_get(&s, 0x03000000u, 64u, &pre_written, &pre_total));

    /* Focus acquire. */
    mock.next_regs[0] = uc3_make_ok(0);
    mock.next_regs[1] = 0x12345678u;
    assert(uc3_focus(&s, 1) && s.grant == 0x12345678u);
    assert(mock.last_msg[1 + 13] == UC3_OP_FOCUS);
    assert(uc3_get_be16(mock.last_msg + 1 + 14) == 1u);
    assert(uc3_get_be32(mock.last_msg + 1 + 16) == 7u);
    assert(uc3_get_be32(mock.last_msg + 1 + 20) == 42u);

    /* Key + raw modifiers + pointer + menu + release_all. */
    mock.next_regs[0] = uc3_make_ok(0);
    assert(uc3_input_key(&s, UC3_INPUT_KEY_DOWN, 0x11u, 1u, UC3_MOD_CMD | UC3_MOD_OPTION, 0));
    assert(mock.last_msg[0] == UC3_HDR_LEN + 6u);
    assert(mock.last_msg[1 + 13] == UC3_OP_INPUT);
    assert(uc3_get_be16(mock.last_msg + 1 + 14) == UC3_INPUT_KEY_DOWN);
    assert(uc3_get_be32(mock.last_msg + 1 + 24) == 0x12345678u);
    assert(mock.last_msg[1 + UC3_HDR_LEN + 0] == 0x11u);
    assert(mock.last_msg[1 + UC3_HDR_LEN + 1] == 1u);
    assert(uc3_get_be16(mock.last_msg + 1 + UC3_HDR_LEN + 2) == (UC3_MOD_CMD | UC3_MOD_OPTION));

    assert(uc3_input_pointer(&s, UC3_INPUT_POINTER_BUTTON, 120u, 240u, UC3_BTN_LEFT));
    assert(uc3_get_be16(mock.last_msg + 1 + 14) == UC3_INPUT_POINTER_BUTTON);
    assert(uc3_get_be16(mock.last_msg + 1 + UC3_HDR_LEN + 0) == 120u);
    assert(uc3_get_be16(mock.last_msg + 1 + UC3_HDR_LEN + 2) == 240u);
    assert(mock.last_msg[1 + UC3_HDR_LEN + 4] == UC3_BTN_LEFT);

    assert(uc3_input_menu(&s, 1));
    assert(uc3_get_be16(mock.last_msg + 1 + 14) == UC3_INPUT_MENU);
    assert(mock.last_msg[1 + UC3_HDR_LEN + 0] == 1u);

    assert(uc3_input_release_all(&s, UC3_RELEASE_MENU));
    assert(uc3_get_be16(mock.last_msg + 1 + 14) == UC3_INPUT_RELEASE_ALL);
    assert(uc3_get_be16(mock.last_msg + 1 + UC3_HDR_LEN) == UC3_RELEASE_MENU);

    /* Acquire frame & clip ready. */
    Uc3AcquireResult acq;
    mock.next_regs[0] = uc3_make_ok(UC3_ACQ_FRAME | UC3_ACQ_CLIP_READY);
    mock.next_regs[1] = 99u;
    mock.next_regs[2] = (10u << 16) | 20u;
    mock.next_regs[3] = (110u << 16) | 220u;
    assert(uc3_acquire(&s, 1, &acq));
    assert(uc3_get_be16(mock.last_msg + 1 + 14) == 1u);
    assert(acq.flags == (UC3_ACQ_FRAME | UC3_ACQ_CLIP_READY));
    assert(acq.revision == 99u);
    assert(acq.top == 10u && acq.left == 20u && acq.bottom == 110u && acq.right == 220u);

    /* Acquire resized. */
    mock.next_regs[0] = uc3_make_ok(UC3_ACQ_RESIZED);
    mock.next_regs[1] = (1024u << 16) | 768u;
    assert(uc3_acquire(&s, 0, &acq));
    assert((acq.flags & UC3_ACQ_RESIZED) && acq.resize_w == 1024u && acq.resize_h == 768u);

    /* Acquire closed propagates close_reason (0/1/2/3). */
    const uint32_t close_reasons[4] = {
        UC3_CLOSE_APP_EXIT_OK,
        UC3_CLOSE_ERROR,
        UC3_CLOSE_APP_FAILED,
        UC3_CLOSE_TRANSPORT_EOF,
    };
    for (unsigned i = 0; i < 4; i++) {
        mock.next_regs[0] = uc3_make_ok(UC3_ACQ_CLOSED);
        mock.next_regs[1] = close_reasons[i];
        assert(uc3_acquire(&s, 0, &acq));
        assert((acq.flags & UC3_ACQ_CLOSED) && acq.close_reason == close_reasons[i]);
    }

    /* Present & present-dropped & Resize (16bpp). */
    mock.next_regs[0] = uc3_make_ok(0);
    mock.next_regs[1] = 99u;
    assert(uc3_present(&s, 99u));
    assert(mock.last_msg[1 + 13] == UC3_OP_PRESENT);
    assert(uc3_get_be16(mock.last_msg + 1 + 14) == 0u);
    assert(uc3_get_be32(mock.last_msg + 1 + UC3_HDR_LEN) == 99u);

    assert(uc3_present_dropped(&s, 100u));
    assert(mock.last_msg[1 + 13] == UC3_OP_PRESENT);
    assert(uc3_get_be16(mock.last_msg + 1 + 14) == UC3_PRESENT_DROPPED);
    assert(uc3_get_be32(mock.last_msg + 1 + UC3_HDR_LEN) == 100u);

    mock.next_regs[0] = uc3_make_ok(0);
    mock.next_regs[1] = 43u;
    assert(uc3_resize(&s, 0x02000000u, 2048u * 768u, 1024, 768, 2048, 16));
    assert(s.generation == 43u);
    assert(mock.last_msg[0] == UC3_HDR_LEN + 16u);
    assert(mock.last_msg[1 + 13] == UC3_OP_RESIZE);
    assert(mock.last_msg[1 + UC3_HDR_LEN + 14] == 16u);

    /* Clipboard ops + Pause + Focus release + Close. */
    mock.next_regs[0] = uc3_make_ok(0);
    assert(uc3_clipboard_arm_copy(&s));
    assert(uc3_get_be16(mock.last_msg + 1 + 14) == UC3_CLIP_ARM_COPY);
    assert(uc3_clipboard_put(&s, 0x03000000u, 12u));
    assert(uc3_get_be16(mock.last_msg + 1 + 14) == UC3_CLIP_PUT);
    mock.next_regs[1] = 15u;
    mock.next_regs[2] = 15u;
    uint32_t written = 0, total = 0;
    assert(uc3_clipboard_get(&s, 0x03000000u, 64u, &written, &total));
    assert(written == 15u && total == 15u);

    mock.next_regs[0] = uc3_make_ok(0);
    mock.next_regs[1] = 1u;
    assert(uc3_pause(&s, 1) && s.paused == 1u);
    mock.next_regs[1] = 0u;
    assert(uc3_pause(&s, 0) && s.paused == 0u);

    assert(uc3_focus(&s, 0) && s.grant == 0u);
    assert(uc3_close(&s) && s.attached == 0u && s.session_id == 0u);

    /* UC3_ERR_BAD_GRANT clears cached grant automatically. */
    s.attached = 1u;
    s.session_id = 9u;
    s.generation = 2u;
    s.grant = 0xDEADBEEFu;
    mock.next_regs[0] = uc3_make_err(UC3_ERR_BAD_GRANT);
    assert(!uc3_input_modifiers(&s, UC3_MOD_SHIFT));
    assert(s.grant == 0u);

    /* Idempotent uc3_close still sends UC3_OP_CLOSE even if attached cleared on error. */
    s.attached = 0u;
    mock.next_regs[0] = uc3_make_ok(0);
    assert(uc3_close(&s) && s.session_id == 0u);
    assert(mock.last_msg[1 + 13] == UC3_OP_CLOSE);
    assert(!uc3_close(&s));
}

static void testClipboardTranscoding(void)
{
    /* MacRoman -> UTF-8: '\r' -> '\n', Euro 0xDB, Apple 0xF0, accented chars. */
    const uint8_t mac_in[] = {'H', 'i', '\r', 0xDB, 0x8E, 0xF0};
    uint8_t utf8_out[32];
    size_t ulen = uc3_macroman_to_utf8(mac_in, sizeof mac_in, utf8_out, sizeof utf8_out);
    const uint8_t expected_utf8[] = {
        'H', 'i', '\n',
        0xE2, 0x82, 0xAC, /* U+20AC Euro */
        0xC3, 0xA9,       /* U+00E9 e-acute */
        0xEF, 0xA3, 0xBF  /* U+F8FF Apple logo */
    };
    assert(ulen == sizeof expected_utf8);
    assert(!memcmp(utf8_out, expected_utf8, ulen));

    /* UTF-8 -> MacRoman round-trip + CRLF + unmappable/invalid UTF-8. */
    const uint8_t utf8_in[] = {
        'A', '\r', '\n', 'B', '\n',
        0xE2, 0x82, 0xAC,       /* Euro -> 0xDB */
        0xCF, 0x80,             /* pi -> 0xB9 */
        0xF0, 0x9F, 0x98, 0x80, /* emoji -> '?' */
        0xFF                    /* invalid UTF-8 -> '?' */
    };
    uint8_t mac_out[32];
    size_t mlen = uc3_utf8_to_macroman(utf8_in, sizeof utf8_in, mac_out, sizeof mac_out);
    const uint8_t expected_mac[] = {'A', '\r', 'B', '\r', 0xDB, 0xB9, '?', '?'};
    assert(mlen == sizeof expected_mac);
    assert(!memcmp(mac_out, expected_mac, mlen));

    /* Truncated capacity never writes partial multi-byte UTF-8. */
    assert(uc3_macroman_to_utf8(mac_in + 3, 1, utf8_out, 2) == 0);
}

int main(void)
{
    testProfileV1AndV2();
    testV3WireAndGeometry();
    testClipboardTranscoding();
    return 0;
}
