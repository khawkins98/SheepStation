/*
 * webview_bridge_test.cpp - Offline C++ unit tests for SHEEP-WEBVIEW v1.0 bridge.
 *
 * Covers:
 *   1. Env/pref enable resolution (default OFF, explicit override, fail-closed).
 *   2. Envelope packing/parsing (47 bytes, magic, proto version, bad length/magic).
 *   3. Unrelated DebugStr strings return 0; disabled returns WV_ERR_DISABLED.
 *   4. HELLO returns proto 1.0, nonzero boot_epoch, backend caps; helper down on
 *      non-HELLO ops returns WV_ERR_HELPER_DOWN; bad epoch returns WV_ERR_BAD_EPOCH.
 *   5. URL scheme allowlist (http/https/about:blank only) and loopback gate
 *      (127.0.0.0/8, localhost, *.localhost, ::1, ::, ::ffff:127.0.0.1, 0.0.0.0).
 *   6. All opcodes 2..12 dispatch cleanly with exact arg unpacking and tab_id checks.
 *   7. Discontiguous VM-on translated pages copy correctly on read (URL) and write
 *      (GET_STATE and ACQUIRE_FRAME chunks).
 *   8. Forbidden ranges rejected with WV_ERR_FORBIDDEN_MEM and zero partial writes:
 *      LowMem < 0x3000 (including 0x2000..0x2FFF!), PA alias into < 0x3000,
 *      ROM, MMIO, SheepMem, KernelData, KernelData2, out-of-RAM, flat-no-MMU.
 *   9. Active UnClassic peer physical page alias rejected on read and write.
 *  10. GET_STATE overflow from backend returns WV_ERR_INTERNAL with zero bytes written.
 *  11. ACQUIRE_FRAME geometry/rowbytes/overflow checks and same-seq no-op path.
 *  12. Warm restart bumps boot_epoch, resets backend, rejects stale epochs.
 *  13. Snapshot blocked when backend reports active tabs, unblocked after close.
 */
#include "include/webview_bridge.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>

static NsWebViewWireHeader make_hdr(uint16_t op, uint32_t boot_epoch, uint16_t tab_id = 0u,
                                    uint32_t arg0 = 0u, uint32_t arg1 = 0u,
                                    uint32_t arg2 = 0u, uint32_t arg3 = 0u)
{
	NsWebViewWireHeader h;
	memset(&h, 0, sizeof(h));
	h.magic = NS_WEBVIEW_WIRE_MAGIC;
	h.proto_major = NS_WEBVIEW_PROTO_MAJOR;
	h.proto_minor = NS_WEBVIEW_PROTO_MINOR;
	h.op = op;
	h.tab_id = tab_id;
	h.boot_epoch = boot_epoch;
	h.arg0 = arg0;
	h.arg1 = arg1;
	h.arg2 = arg2;
	h.arg3 = arg3;
	return h;
}

static std::vector<uint8_t> pack_env(const NsWebViewWireHeader &h)
{
	std::vector<uint8_t> buf(NS_WEBVIEW_WIRE_TOTAL_BYTES, 0u);
	const size_t n = ns_webview_pack_envelope(&h, buf.data(), buf.size());
	assert(n == NS_WEBVIEW_WIRE_TOTAL_BYTES);
	return buf;
}

class MockWebViewBackend : public WebViewBrokerBackend {
public:
	uint32_t mock_caps = WV_CAP_VIDEO_SHM | WV_CAP_DIRECT_AUDIO | WV_CAP_HOVER_JS;
	bool active = false;
	uint32_t reset_calls = 0u;
	uint32_t open_calls = 0u;
	uint32_t close_calls = 0u;
	uint32_t nav_calls = 0u;
	uint32_t nav_action_calls = 0u;
	uint32_t resize_calls = 0u;
	uint32_t visible_calls = 0u;
	uint32_t mouse_calls = 0u;
	uint32_t scroll_calls = 0u;
	uint32_t key_calls = 0u;
	uint32_t get_state_calls = 0u;
	uint32_t acquire_calls = 0u;

	uint16_t last_tab_id = 0u;
	uint16_t last_w = 0u, last_h = 0u;
	std::string last_url;
	uint32_t last_action = 0u;
	bool last_visible = false;
	uint16_t last_mouse_kind = 0u, last_mouse_mod = 0u;
	int16_t last_mouse_x = 0, last_mouse_y = 0;
	int16_t last_scroll_x = 0, last_scroll_y = 0, last_scroll_dx = 0, last_scroll_dy = 0;
	uint16_t last_key_kind = 0u, last_key_mod = 0u, last_key_vkey = 0u, last_key_ch = 0u;
	uint32_t last_dst_rb = 0u, last_seen_seq = 0u;
	size_t last_chunk_count = 0u;
	uint32_t latest_seq = 7u;
	std::string next_state_json = "{\"url\":\"https://example.com\",\"title\":\"Example\"}";
	bool force_state_overflow = false;

	uint32_t caps() const override { return mock_caps; }
	bool has_active_tabs() const override { return active; }
	void reset_on_guest_restart() override {
		++reset_calls;
		active = false;
	}
	WebViewReply open_tab(uint16_t w, uint16_t h, const char *url, uint32_t url_len) override {
		++open_calls;
		active = true;
		last_w = w;
		last_h = h;
		last_url.assign(url, url_len);
		return {WV_OK, 1u, 0u, 0u};
	}
	WebViewReply close_tab(uint16_t tab_id) override {
		++close_calls;
		last_tab_id = tab_id;
		active = false;
		return {WV_OK, 0u, 0u, 0u};
	}
	WebViewReply navigate(uint16_t tab_id, const char *url, uint32_t url_len) override {
		++nav_calls;
		last_tab_id = tab_id;
		last_url.assign(url, url_len);
		return {WV_OK, 0u, 0u, 0u};
	}
	WebViewReply nav_action(uint16_t tab_id, uint32_t action) override {
		++nav_action_calls;
		last_tab_id = tab_id;
		last_action = action;
		return {WV_OK, 0u, 0u, 0u};
	}
	WebViewReply resize(uint16_t tab_id, uint16_t w, uint16_t h) override {
		++resize_calls;
		last_tab_id = tab_id;
		last_w = w;
		last_h = h;
		return {WV_OK, 0u, 0u, 0u};
	}
	WebViewReply set_visible(uint16_t tab_id, bool visible) override {
		++visible_calls;
		last_tab_id = tab_id;
		last_visible = visible;
		return {WV_OK, 0u, 0u, 0u};
	}
	WebViewReply mouse(uint16_t tab_id, uint16_t kind, uint16_t modifiers, int16_t x, int16_t y) override {
		++mouse_calls;
		last_tab_id = tab_id;
		last_mouse_kind = kind;
		last_mouse_mod = modifiers;
		last_mouse_x = x;
		last_mouse_y = y;
		return {WV_OK, 0u, 0u, 0u};
	}
	WebViewReply scroll(uint16_t tab_id, int16_t x, int16_t y, int16_t dx, int16_t dy) override {
		++scroll_calls;
		last_tab_id = tab_id;
		last_scroll_x = x;
		last_scroll_y = y;
		last_scroll_dx = dx;
		last_scroll_dy = dy;
		return {WV_OK, 0u, 0u, 0u};
	}
	WebViewReply key(uint16_t tab_id, uint16_t kind, uint16_t modifiers, uint16_t vkey, uint16_t ch) override {
		++key_calls;
		last_tab_id = tab_id;
		last_key_kind = kind;
		last_key_mod = modifiers;
		last_key_vkey = vkey;
		last_key_ch = ch;
		return {WV_OK, 0u, 0u, 0u};
	}
	WebViewReply get_state(uint16_t tab_id, uint8_t *out_buf, uint32_t out_cap, uint32_t *out_written) override {
		++get_state_calls;
		last_tab_id = tab_id;
		if (force_state_overflow) {
			*out_written = out_cap + 1u;
			return {WV_OK, 0u, 0u, 0u};
		}
		const uint32_t n = (uint32_t)next_state_json.size();
		if (n > out_cap)
			return {WV_ERR_BAD_ARG, 0u, 0u, 0u};
		memcpy(out_buf, next_state_json.data(), n);
		*out_written = n;
		return {WV_OK, 0u, latest_seq, WV_ST_CAN_BACK | WV_ST_FRAME_READY | (WV_CURSOR_HAND << WV_ST_CURSOR_SHIFT)};
	}
	WebViewReply acquire_frame(uint16_t tab_id, uint32_t dst_rowbytes, uint16_t dst_w, uint16_t dst_h,
	                           uint32_t last_seen_seq, const WebViewGuestChunk *chunks, size_t chunk_count) override {
		++acquire_calls;
		last_tab_id = tab_id;
		last_dst_rb = dst_rowbytes;
		last_w = dst_w;
		last_h = dst_h;
		this->last_seen_seq = last_seen_seq;
		last_chunk_count = chunk_count;
		if (last_seen_seq == latest_seq)
			return {WV_OK, 0u, latest_seq, 0u};
		/* Fill every validated chunk byte deterministically from its offset. */
		for (size_t i = 0; i < chunk_count; ++i) {
			const WebViewGuestChunk &c = chunks[i];
			for (uint32_t j = 0; j < c.len; ++j)
				c.host_ptr[j] = (uint8_t)((c.offset + j) & 0xFFu);
		}
		return {WV_OK, 1u, latest_seq, (uint32_t)dst_rowbytes * (uint32_t)dst_h};
	}
};

struct FakeGuestMem {
	static constexpr uint32_t kRamSize = 0x00400000u;
	static constexpr uint32_t kRomBase = 0x50000000u;
	static constexpr uint32_t kRomSize = 0x00020000u;
	static constexpr uint32_t kMmioBase = 0xF0000000u;
	static constexpr uint32_t kMmioSize = 0x00010000u;
	static constexpr uint32_t kSheepMemBase = 0x00300000u;
	static constexpr uint32_t kSheepMemSize = 0x00004000u;
	static constexpr uint32_t kKernelBase = 0x00310000u;
	static constexpr uint32_t kKernel2Base = 0x00320000u;
	static constexpr uint32_t kKernelSize = 0x00002000u;

	std::vector<uint8_t> ram;
	std::map<uint32_t, uint32_t> va_to_pa_page;
	bool force_flat_no_mmu = false;

	FakeGuestMem() : ram(kRamSize, 0x5Au) {}

	static FakeGuestMem *&current() {
		static FakeGuestMem *ptr = nullptr;
		return ptr;
	}
	static uint32_t ram_base() { return 0u; }
	static uint32_t ram_size() { return kRamSize; }
	static uintptr_t ram_host_base() { return reinterpret_cast<uintptr_t>(current()->ram.data()); }
	static uint32_t rom_base() { return kRomBase; }
	static uint32_t sheepmem_base() { return kSheepMemBase; }
	static uint32_t sheepmem_size() { return kSheepMemSize; }
	static uint32_t kernel_data_addr() { return kKernelBase; }
	static bool is_mmio(uint32_t addr) { return addr >= kMmioBase && addr < kMmioBase + kMmioSize; }
	static bool mmio_intersects(uint32_t addr, uint32_t len) {
		const uint64_t a0 = addr, a1 = a0 + len;
		const uint64_t b0 = kMmioBase, b1 = b0 + kMmioSize;
		return a0 < b1 && b0 < a1;
	}
	static uint8_t *access_ex(uint32_t addr, uint32_t len, int, int *out_reason, uint32_t *out_pa, int *) {
		FakeGuestMem *self = current();
		if (self->force_flat_no_mmu) {
			if (out_reason) *out_reason = 10;
			return self->ram.data();
		}
		const uint32_t va_page = addr & ~0xFFFu;
		const uint32_t page_off = addr & 0xFFFu;
		if (page_off + len > 0x1000u) return nullptr;
		auto it = self->va_to_pa_page.find(va_page);
		if (it != self->va_to_pa_page.end()) {
			const uint32_t pa = it->second + page_off;
			if (pa + len > kRamSize) return nullptr;
			if (out_reason) *out_reason = 1;
			if (out_pa) *out_pa = pa;
			return self->ram.data() + pa;
		}
		if (addr + len > kRamSize) return nullptr;
		if (out_reason) *out_reason = 0;
		if (out_pa) *out_pa = addr;
		return self->ram.data() + addr;
	}

	Uc3GuestMemOps make_ops() {
		current() = this;
		Uc3GuestMemOps ops;
		ops.access_ex = access_ex;
		ops.is_mmio = is_mmio;
		ops.mmio_intersects = mmio_intersects;
		ops.ram_base = ram_base;
		ops.ram_size = ram_size;
		ops.ram_host_base = ram_host_base;
		ops.rom_base = rom_base;
		ops.rom_size = kRomSize;
		ops.sheepmem_base = sheepmem_base;
		ops.sheepmem_size = sheepmem_size;
		ops.kernel_data_addr = kernel_data_addr;
		ops.kernel_data_base = kKernelBase;
		ops.kernel_data2_base = kKernel2Base;
		ops.kernel_area_size = kKernelSize;
		return ops;
	}
};

static int dispatch(const std::vector<uint8_t> &frame, const Uc3GuestMemOps *ops,
                    const Uc3PeerPageFilter *peers,
                    uint32_t *d0, uint32_t *d1, uint32_t *d2, uint32_t *d3)
{
	return ns_webview_dispatch_0xfe67_ex(
	    reinterpret_cast<const char *>(frame.data()), frame.size(),
	    ops, peers, d0, d1, d2, d3);
}

static void test_enable_and_loopback_flags()
{
	assert(ns_webview_parse_enabled(nullptr, 0) == 0);
	assert(ns_webview_parse_enabled("", 0) == 0);
	assert(ns_webview_parse_enabled(nullptr, 1) == 1);
	assert(ns_webview_parse_enabled("1", 0) == 1);
	assert(ns_webview_parse_enabled("true", 0) == 1);
	assert(ns_webview_parse_enabled("YES", 0) == 1);
	assert(ns_webview_parse_enabled("0", 1) == 0);
	assert(ns_webview_parse_enabled("false", 1) == 0);
	assert(ns_webview_parse_enabled("garbage", 1) == 0); /* fail closed */

	assert(ns_webview_parse_allow_loopback(nullptr) == 0);
	assert(ns_webview_parse_allow_loopback("") == 0);
	assert(ns_webview_parse_allow_loopback("0") == 0);
	assert(ns_webview_parse_allow_loopback("1") == 1);
	assert(ns_webview_parse_allow_loopback("true") == 1);
	assert(ns_webview_parse_allow_loopback("weird") == 0);
}

static void test_envelope_and_disabled()
{
	uint32_t d0 = 99u, d1 = 99u, d2 = 99u, d3 = 99u;
	assert(ns_webview_dispatch_0xfe67("not ours", 8u, &d0, &d1, &d2, &d3) == 0);
	assert(d0 == 99u && d1 == 99u);
	assert(ns_webview_dispatch_0xfe67("[SHEEP-HYBRID]xyz", 17u, &d0, &d1, &d2, &d3) == 0);

	ns_webview_configure_enabled("0", 0);
	auto hello = pack_env(make_hdr(WV_OP_HELLO, 0u));
	assert(ns_webview_dispatch_0xfe67(reinterpret_cast<const char *>(hello.data()),
	                                  hello.size(), &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_ERR_DISABLED);

	ns_webview_configure_enabled("1", 0);
	/* Truncated / oversized */
	assert(ns_webview_dispatch_0xfe67(NS_WEBVIEW_WIRE_PREFIX, NS_WEBVIEW_WIRE_PREFIX_LEN,
	                                  &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_ERR_BAD_HEADER);
	auto extra = hello;
	extra.push_back(0u);
	assert(dispatch(extra, nullptr, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_ERR_BAD_HEADER);

	/* Bad magic */
	NsWebViewWireHeader bad_magic = make_hdr(WV_OP_HELLO, 0u);
	bad_magic.magic = 0xDEADBEEFu;
	assert(dispatch(pack_env(bad_magic), nullptr, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_ERR_BAD_HEADER);

	/* Bad protocol version */
	NsWebViewWireHeader bad_ver = make_hdr(WV_OP_HELLO, 0u);
	bad_ver.proto_minor = 1u;
	assert(dispatch(pack_env(bad_ver), nullptr, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_ERR_BAD_HEADER);

	/* Bad opcode */
	assert(dispatch(pack_env(make_hdr(99u, 0u)), nullptr, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_ERR_BAD_HEADER);

	/* Helper down (no backend) */
	ns_webview_set_backend(nullptr);
	assert(dispatch(hello, nullptr, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_OK);
	assert(d1 == ((1u << 16) | 0u));
	const uint32_t epoch = d2;
	assert(epoch >= 1u);
	assert(d3 == 0u);

	assert(dispatch(pack_env(make_hdr(WV_OP_OPEN_TAB, epoch, 0u, (800u << 16) | 600u)),
	                nullptr, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_ERR_HELPER_DOWN);
}

static void test_url_allowlist_and_loopback()
{
	auto ok = [](const char *u, int lb = 0) {
		return ns_webview_validate_url(u, strlen(u), lb) == 1;
	};
	assert(ok("about:blank", 0));
	assert(ok("ABOUT:BLANK", 0));
	assert(ok("https://example.com", 0));
	assert(ok("https://www.youtube.com/watch?v=aqz-KE-bpKQ", 0));
	assert(ok("http://example.org:8080/path?a=1#frag", 0));
	assert(ok("http://[2001:db8::1]:8080/x", 0));

	/* Blocked schemes */
	assert(!ok("file:///etc/passwd", 1));
	assert(!ok("javascript:alert(1)", 1));
	assert(!ok("data:text/html,<h1>x</h1>", 1));
	assert(!ok("ftp://example.com/", 1));
	assert(!ok("blob:https://example.com/123", 1));
	assert(!ok("about:srcdoc", 1));
	assert(!ok("https://example.com/\r\nX-Inject: 1", 1));
	assert(!ok("https://", 1));
	assert(!ok("https://example.com\\@127.0.0.1/", 1));
	assert(!ok("http://example.com:0/", 1));
	assert(!ok("http://example.com:/", 1));
	assert(!ok("http://example.com:abc/", 1));
	assert(!ok("http://example.com:99999/", 1));
	assert(!ok("http://[not-ipv6]/", 1));
	assert(!ok("http://[::1]foo/", 1));
	assert(!ok("http://[::1]:/", 1));

	/* Loopback blocked unless allowed (canonical + POSIX/inet_aton forms) */
	assert(!ok("http://127.0.0.1/", 0));
	assert(!ok("http://127.0.0.1:8080/api", 0));
	assert(!ok("http://127.99.1.2/", 0));
	assert(!ok("http://127.1/", 0));
	assert(!ok("http://127.0.1/", 0));
	assert(!ok("http://0x7f000001/", 0));
	assert(!ok("http://0x7f.0.0.1/", 0));
	assert(!ok("http://0X7F000001./", 0));
	assert(!ok("http://2130706433/", 0));
	assert(!ok("http://0177.0.0.1/", 0));
	assert(!ok("http://017700000001/", 0));
	assert(!ok("http://0/", 0));
	assert(!ok("http://0.0.0.0/", 0));
	assert(!ok("http://0.1.2.3/", 0));
	assert(!ok("http://localhost/", 0));
	assert(!ok("http://LOCALHOST./", 0));
	assert(!ok("http://sub.localhost:3000/", 0));
	assert(!ok("http://[::1]/", 0));
	assert(!ok("http://[0:0:0:0:0:0:0:1]:8000/", 0));
	assert(!ok("http://[::]/", 0));
	assert(!ok("http://[::ffff:127.0.0.1]/", 0));
	assert(!ok("http://[::ffff:7f00:1]/", 0));
	assert(!ok("http://[::ffff:0.1.2.3]/", 0));
	assert(!ok("http://example.com@127.0.0.1/", 0));

	/* Allowed when allow_loopback=1 */
	assert(ok("http://127.0.0.1:8080/", 1));
	assert(ok("http://localhost:3000/", 1));
	assert(ok("http://[::1]:8000/", 1));
	/* Non-loopback domains and userinfo pointing to public host allowed */
	assert(ok("http://127.0.0.1@example.com/", 0));
	assert(ok("http://0xdeadbeef.com/", 0));
	assert(ok("http://123456.example.com/", 0));
}

static void test_dispatch_all_ops_and_mem_validation()
{
	FakeGuestMem gm;
	Uc3GuestMemOps ops = gm.make_ops();
	MockWebViewBackend mock;
	ns_webview_configure_enabled("1", 0);
	ns_webview_configure_allow_loopback("0");
	ns_webview_set_backend(&mock);

	uint32_t d0 = 0, d1 = 0, d2 = 0, d3 = 0;
	const uint32_t epoch = ns_webview_current_boot_epoch();

	/* HELLO reports backend caps */
	assert(dispatch(pack_env(make_hdr(WV_OP_HELLO, 0u)), &ops, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_OK && d1 == ((1u << 16) | 0u) && d2 == epoch && d3 == mock.mock_caps);

	/* Bad epoch on HELLO and non-HELLO */
	assert(dispatch(pack_env(make_hdr(WV_OP_HELLO, epoch + 1u)), &ops, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_ERR_BAD_EPOCH);
	assert(dispatch(pack_env(make_hdr(WV_OP_CLOSE_TAB, epoch + 1u, 1u)), &ops, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_ERR_BAD_EPOCH);

	/* OPEN_TAB with url_ptr=0 -> about:blank */
	assert(dispatch(pack_env(make_hdr(WV_OP_OPEN_TAB, epoch, 0u, (800u << 16) | 540u, 0u, 0u)),
	                &ops, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_OK && d1 == 1u && d2 == epoch);
	assert(mock.last_w == 800u && mock.last_h == 540u && mock.last_url == "about:blank");
	assert(ns_webview_snapshot_blocked() == 1);

	/* OPEN_TAB geometry bounds and url_ptr=0 with nonzero len */
	assert(dispatch(pack_env(make_hdr(WV_OP_OPEN_TAB, epoch, 0u, (159u << 16) | 540u, 0u, 0u)),
	                &ops, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_ERR_BAD_ARG);
	assert(dispatch(pack_env(make_hdr(WV_OP_OPEN_TAB, epoch, 0u, (800u << 16) | 540u, 0u, 10u)),
	                &ops, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_ERR_BAD_ARG);

	/* Discontiguous translated pages for NAVIGATE URL */
	const uint32_t va_url = 0x00100FF0u;
	gm.va_to_pa_page[0x00100000u] = 0x00180000u;
	gm.va_to_pa_page[0x00101000u] = 0x00140000u;
	const std::string pub_url = "https://example.com/discontiguous";
	memcpy(gm.ram.data() + 0x00180FF0u, pub_url.data(), 16u);
	memcpy(gm.ram.data() + 0x00140000u, pub_url.data() + 16u, pub_url.size() - 16u);
	assert(dispatch(pack_env(make_hdr(WV_OP_NAVIGATE, epoch, 1u, va_url, (uint32_t)pub_url.size())),
	                &ops, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_OK && mock.last_url == pub_url);

	/* Blocked scheme and loopback over guest memory */
	const uint32_t va_bad = 0x00110000u;
	const std::string file_url = "file:///etc/hosts";
	memcpy(gm.ram.data() + va_bad, file_url.data(), file_url.size());
	assert(dispatch(pack_env(make_hdr(WV_OP_NAVIGATE, epoch, 1u, va_bad, (uint32_t)file_url.size())),
	                &ops, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_ERR_BLOCKED_SCHEME);

	const std::string lo_url = "http://127.0.0.1:9000/";
	memcpy(gm.ram.data() + va_bad, lo_url.data(), lo_url.size());
	assert(dispatch(pack_env(make_hdr(WV_OP_NAVIGATE, epoch, 1u, va_bad, (uint32_t)lo_url.size())),
	                &ops, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_ERR_BLOCKED_SCHEME);
	ns_webview_configure_allow_loopback("1");
	assert(dispatch(pack_env(make_hdr(WV_OP_NAVIGATE, epoch, 1u, va_bad, (uint32_t)lo_url.size())),
	                &ops, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_OK && mock.last_url == lo_url);
	ns_webview_configure_allow_loopback("0");

	/* Invalid tab_id rejected */
	assert(dispatch(pack_env(make_hdr(WV_OP_NAV_ACTION, epoch, 0u, WV_NAV_RELOAD)),
	                &ops, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_ERR_BAD_TAB);
	assert(dispatch(pack_env(make_hdr(WV_OP_NAV_ACTION, epoch, 9u, WV_NAV_RELOAD)),
	                &ops, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_ERR_BAD_TAB);

	/* NAV_ACTION, RESIZE, SET_VISIBLE, MOUSE, SCROLL, KEY */
	assert(dispatch(pack_env(make_hdr(WV_OP_NAV_ACTION, epoch, 1u, 0u)),
	                &ops, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_ERR_BAD_ARG);
	assert(dispatch(pack_env(make_hdr(WV_OP_NAV_ACTION, epoch, 1u, WV_NAV_MUTE_TOGGLE)),
	                &ops, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_OK && mock.last_action == WV_NAV_MUTE_TOGGLE);

	assert(dispatch(pack_env(make_hdr(WV_OP_RESIZE, epoch, 1u, (1024u << 16) | 768u)),
	                &ops, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_OK && mock.last_w == 1024u && mock.last_h == 768u);

	assert(dispatch(pack_env(make_hdr(WV_OP_SET_VISIBLE, epoch, 1u, 2u)),
	                &ops, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_ERR_BAD_ARG);
	assert(dispatch(pack_env(make_hdr(WV_OP_SET_VISIBLE, epoch, 1u, 1u)),
	                &ops, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_OK && mock.last_visible);

	const uint32_t mpos = ((uint32_t)(uint16_t)(int16_t)-10 << 16) | (uint16_t)250;
	assert(dispatch(pack_env(make_hdr(WV_OP_MOUSE, epoch, 1u, (WV_MOUSE_RIGHT_CLICK << 16) | 0x05u, mpos)),
	                &ops, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_OK && mock.last_mouse_kind == WV_MOUSE_RIGHT_CLICK &&
	       mock.last_mouse_mod == 0x05u && mock.last_mouse_x == -10 && mock.last_mouse_y == 250);
	assert(dispatch(pack_env(make_hdr(WV_OP_MOUSE, epoch, 1u, (7u << 16), 0u)),
	                &ops, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_ERR_BAD_ARG);

	const uint32_t sdelta = ((uint32_t)(uint16_t)(int16_t)-20 << 16) | (uint16_t)(int16_t)-300;
	assert(dispatch(pack_env(make_hdr(WV_OP_SCROLL, epoch, 1u, (100u << 16) | 200u, sdelta)),
	                &ops, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_OK && mock.last_scroll_x == 100 && mock.last_scroll_y == 200 &&
	       mock.last_scroll_dx == -20 && mock.last_scroll_dy == -300);

	assert(dispatch(pack_env(make_hdr(WV_OP_KEY, epoch, 1u, (WV_KEY_AUTO << 16) | 0x02u, (0x24u << 16) | '\r')),
	                &ops, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_OK && mock.last_key_kind == WV_KEY_AUTO &&
	       mock.last_key_mod == 0x02u && mock.last_key_vkey == 0x24u && mock.last_key_ch == '\r');
	assert(dispatch(pack_env(make_hdr(WV_OP_KEY, epoch, 1u, (4u << 16), 0u)),
	                &ops, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_ERR_BAD_ARG);

	/* GET_STATE across two discontiguous pages */
	const uint32_t va_state = 0x00120FE8u;
	gm.va_to_pa_page[0x00120000u] = 0x00190000u;
	gm.va_to_pa_page[0x00121000u] = 0x00150000u;
	memset(gm.ram.data() + 0x00190FE8u, 0xCC, 24u);
	memset(gm.ram.data() + 0x00150000u, 0xCC, 64u);
	assert(dispatch(pack_env(make_hdr(WV_OP_GET_STATE, epoch, 1u, va_state, 64u)),
	                &ops, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_OK && d1 == mock.next_state_json.size() && d2 == mock.latest_seq);
	assert((d3 & WV_ST_CAN_BACK) != 0u && ((d3 >> WV_ST_CURSOR_SHIFT) & WV_ST_CURSOR_MASK) == WV_CURSOR_HAND);
	std::string got;
	got.append(reinterpret_cast<const char *>(gm.ram.data() + 0x00190FE8u), 24u);
	got.append(reinterpret_cast<const char *>(gm.ram.data() + 0x00150000u), mock.next_state_json.size() - 24u);
	assert(got == mock.next_state_json);

	/* GET_STATE overflow from backend writes zero bytes */
	memset(gm.ram.data() + 0x00190FE8u, 0xDD, 24u);
	mock.force_state_overflow = true;
	assert(dispatch(pack_env(make_hdr(WV_OP_GET_STATE, epoch, 1u, va_state, 64u)),
	                &ops, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_ERR_INTERNAL);
	assert(gm.ram[0x00190FE8u] == 0xDDu);
	mock.force_state_overflow = false;

	/* ACQUIRE_FRAME: same seq -> d0=WV_OK, d1=0; new seq -> discontiguous chunk fill */
	const uint32_t fb_w = 160u, fb_h = 120u, fb_rb = 160u * 4u;
	const uint32_t fb_bytes = fb_rb * fb_h; /* 76800 bytes = 19 pages */
	const uint32_t va_fb = 0x00200000u;
	for (uint32_t p = 0; p < 19u; ++p)
		gm.va_to_pa_page[va_fb + p * 0x1000u] = 0x00280000u + ((p & 1u) ? (p * 0x1000u) : ((18u - p) * 0x1000u));
	assert(dispatch(pack_env(make_hdr(WV_OP_ACQUIRE_FRAME, epoch, 1u, va_fb, fb_rb,
	                                  (fb_w << 16) | fb_h, mock.latest_seq)),
	                &ops, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_OK && d1 == 0u);
	assert(dispatch(pack_env(make_hdr(WV_OP_ACQUIRE_FRAME, epoch, 1u, va_fb, fb_rb,
	                                  (fb_w << 16) | fb_h, mock.latest_seq - 1u)),
	                &ops, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_OK && d1 == 1u && d2 == mock.latest_seq && d3 == fb_bytes);
	assert(mock.last_chunk_count == 19u);
	for (uint32_t p = 0; p < 19u; ++p) {
		const uint32_t pa = gm.va_to_pa_page[va_fb + p * 0x1000u];
		assert(gm.ram[pa] == (uint8_t)((p * 0x1000u) & 0xFFu));
	}

	/* ACQUIRE_FRAME geometry/rowbytes/overflow guards */
	assert(dispatch(pack_env(make_hdr(WV_OP_ACQUIRE_FRAME, epoch, 1u, va_fb, fb_rb - 4u,
	                                  (fb_w << 16) | fb_h, 0u)),
	                &ops, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_ERR_BAD_ARG);
	assert(dispatch(pack_env(make_hdr(WV_OP_ACQUIRE_FRAME, epoch, 1u, va_fb, fb_rb + 2u,
	                                  (fb_w << 16) | fb_h, 0u)),
	                &ops, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_ERR_BAD_ARG);
	assert(dispatch(pack_env(make_hdr(WV_OP_ACQUIRE_FRAME, epoch, 1u, va_fb, 0x04000000u,
	                                  (fb_w << 16) | fb_h, 0u)),
	                &ops, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_ERR_BAD_ARG);

	/* Forbidden ranges: LowMem < 0x3000 (including 0x2000..0x2FFF!), PA alias < 0x3000,
	 * ROM, MMIO, SheepMem, KernelData, KernelData2, out-of-RAM, flat-no-MMU */
	const uint32_t bad_addrs[] = {
		0x00000000u,
		0x00001800u,
		0x00002000u, /* specifically tests stricter 0x3000 guard vs UC3 0x2000 */
		0x00002FFCu,
		FakeGuestMem::kRomBase,
		FakeGuestMem::kMmioBase,
		FakeGuestMem::kSheepMemBase,
		FakeGuestMem::kKernelBase,
		FakeGuestMem::kKernel2Base,
		FakeGuestMem::kRamSize - 8u,
		0xFFFFF000u
	};
	for (uint32_t addr : bad_addrs) {
		assert(dispatch(pack_env(make_hdr(WV_OP_GET_STATE, epoch, 1u, addr, 64u)),
		                &ops, nullptr, &d0, &d1, &d2, &d3) == 1);
		assert(d0 == WV_ERR_FORBIDDEN_MEM);
		assert(dispatch(pack_env(make_hdr(WV_OP_NAVIGATE, epoch, 1u, addr, 16u)),
		                &ops, nullptr, &d0, &d1, &d2, &d3) == 1);
		assert(d0 == WV_ERR_FORBIDDEN_MEM);
	}

	/* VA alias pointing into LowMem PA 0x2000 must also be rejected */
	gm.va_to_pa_page[0x00130000u] = 0x00002000u;
	assert(dispatch(pack_env(make_hdr(WV_OP_GET_STATE, epoch, 1u, 0x00130000u, 64u)),
	                &ops, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_ERR_FORBIDDEN_MEM);

	/* Flat-no-MMU rejected */
	gm.force_flat_no_mmu = true;
	assert(dispatch(pack_env(make_hdr(WV_OP_GET_STATE, epoch, 1u, 0x00100000u, 64u)),
	                &ops, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_ERR_FORBIDDEN_MEM);
	gm.force_flat_no_mmu = false;

#ifdef __APPLE__
	/* UnClassic active peer physical page alias rejected on read and write */
	Uc3PeerPageFilter peers;
	peers.sorted_pframes.push_back(gm.va_to_pa_page[va_fb + 5u * 0x1000u] >> 12);
	const uint32_t prev_acq = mock.acquire_calls;
	assert(dispatch(pack_env(make_hdr(WV_OP_ACQUIRE_FRAME, epoch, 1u, va_fb, fb_rb,
	                                  (fb_w << 16) | fb_h, 0u)),
	                &ops, &peers, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_ERR_FORBIDDEN_MEM && mock.acquire_calls == prev_acq);

	peers.sorted_pframes.clear();
	peers.sorted_pframes.push_back(0x00140000u >> 12);
	assert(dispatch(pack_env(make_hdr(WV_OP_NAVIGATE, epoch, 1u, va_url, (uint32_t)pub_url.size())),
	                &ops, &peers, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_ERR_FORBIDDEN_MEM);
#endif

	/* Close tab unblocks snapshot */
	assert(dispatch(pack_env(make_hdr(WV_OP_CLOSE_TAB, epoch, 1u)),
	                &ops, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_OK && ns_webview_snapshot_blocked() == 0);

	/* Warm restart bumps boot_epoch, calls reset_on_guest_restart, rejects old epoch */
	assert(dispatch(pack_env(make_hdr(WV_OP_OPEN_TAB, epoch, 0u, (800u << 16) | 540u, 0u, 0u)),
	                &ops, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(ns_webview_snapshot_blocked() == 1);
	const uint32_t prev_resets = mock.reset_calls;
	const uint32_t epoch2 = ns_webview_reset_on_guest_restart();
	assert(epoch2 == epoch + 1u);
	assert(mock.reset_calls == prev_resets + 1u);
	assert(ns_webview_snapshot_blocked() == 0);
	assert(dispatch(pack_env(make_hdr(WV_OP_CLOSE_TAB, epoch, 1u)),
	                &ops, nullptr, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == WV_ERR_BAD_EPOCH);

	ns_webview_set_backend(nullptr);
}

int main()
{
	test_enable_and_loopback_flags();
	test_envelope_and_disabled();
	test_url_allowlist_and_loopback();
	test_dispatch_all_ops_and_mem_validation();
	printf("webview_bridge_test: ALL PASS\n");
	return 0;
}
