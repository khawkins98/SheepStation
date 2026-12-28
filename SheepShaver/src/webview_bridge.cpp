/*
 * webview_bridge.cpp - SHEEP-WEBVIEW v1.0 opt-in 0xfe67 bridge.
 *
 * Security boundary: no guest pointer is ever retained past return or passed
 * raw to the backend. Every guest read/write validates all 4 KiB pages through
 * Uc3GuestMem plus the stricter NS_WEBVIEW_LOWMEM_GUARD (0x3000) floor on both
 * virtual and physical addresses, rejecting LowMem, ROM, MMIO, SheepMem,
 * KernelData/KernelData2, flat-no-MMU spans, out-of-RAM spans, and physical
 * aliases overlapping active UnClassic peer pages.
 */
#include "webview_bridge.h"

#include "host_guest_mem.h"
#include "host_policy.h"
#include "host_service.h"

#include <atomic>
#include <limits.h>
#include <mutex>
#include <string.h>
#include <vector>

static std::atomic<int> g_webview_enabled(0);
static std::atomic<int> g_webview_allow_loopback(0);
static std::mutex g_webview_backend_mu;
static WebViewBrokerBackend *g_webview_backend = nullptr;

static inline HostGuestMemPolicy webview_mem_policy(void)
{
	return HostGuestMemPolicy(NS_WEBVIEW_LOWMEM_GUARD, NS_WEBVIEW_LOWMEM_GUARD, false);
}

static bool buf_eq_ascii_ci(const char *a, size_t a_len, const char *lit, size_t lit_len)
{
	if (a_len != lit_len)
		return false;
	for (size_t i = 0; i < lit_len; ++i) {
		if (ns_host_ascii_lower((unsigned char)a[i]) != ns_host_ascii_lower((unsigned char)lit[i]))
			return false;
	}
	return true;
}

static bool buf_starts_with_ascii_ci(const char *a, size_t a_len, const char *prefix, size_t prefix_len)
{
	if (a_len < prefix_len)
		return false;
	return buf_eq_ascii_ci(a, prefix_len, prefix, prefix_len);
}

static bool parse_ipv4_dotted(const char *s, size_t len, uint8_t out[4])
{
	size_t idx = 0;
	for (int part = 0; part < 4; ++part) {
		if (idx >= len)
			return false;
		uint32_t val = 0;
		size_t digits = 0;
		while (idx < len && s[idx] >= '0' && s[idx] <= '9') {
			val = val * 10u + (uint32_t)(s[idx] - '0');
			if (val > 255u)
				return false;
			++idx;
			++digits;
		}
		if (digits == 0)
			return false;
		out[part] = (uint8_t)val;
		if (part < 3) {
			if (idx >= len || s[idx] != '.')
				return false;
			++idx;
		}
	}
	return idx == len;
}

static int hex_val(char c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
	if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
	return -1;
}

static bool parse_ipv6_bytes(const char *s, size_t len, uint8_t out[16])
{
	memset(out, 0, 16);
	if (len == 0)
		return false;

	uint16_t head[8] = {};
	uint16_t tail[8] = {};
	int head_n = 0;
	int tail_n = 0;
	bool seen_dc = false;

	size_t i = 0;
	while (i < len) {
		if (s[i] == ':') {
			if (i + 1 < len && s[i + 1] == ':') {
				if (seen_dc)
					return false;
				seen_dc = true;
				i += 2;
				if (i == len)
					break;
				continue;
			}
			if (i == 0)
				return false;
			++i;
			if (i >= len || s[i] == ':')
				return false;
		}

		/* Check for trailing embedded IPv4 (e.g. ::ffff:127.0.0.1). */
		const size_t seg_start = i;
		bool has_dot = false;
		while (i < len && s[i] != ':') {
			if (s[i] == '.')
				has_dot = true;
			++i;
		}
		const size_t seg_len = i - seg_start;
		if (seg_len == 0)
			return false;

		if (has_dot) {
			if (i != len)
				return false;
			uint8_t v4[4];
			if (!parse_ipv4_dotted(s + seg_start, seg_len, v4))
				return false;
			const uint16_t w0 = (uint16_t)(((uint16_t)v4[0] << 8) | v4[1]);
			const uint16_t w1 = (uint16_t)(((uint16_t)v4[2] << 8) | v4[3]);
			if (!seen_dc) {
				if (head_n + 2 > 8) return false;
				head[head_n++] = w0;
				head[head_n++] = w1;
			} else {
				if (head_n + tail_n + 2 > 8) return false;
				tail[tail_n++] = w0;
				tail[tail_n++] = w1;
			}
			break;
		}

		if (seg_len > 4)
			return false;
		uint16_t val = 0;
		for (size_t k = 0; k < seg_len; ++k) {
			const int hv = hex_val(s[seg_start + k]);
			if (hv < 0)
				return false;
			val = (uint16_t)((val << 4) | (uint16_t)hv);
		}
		if (!seen_dc) {
			if (head_n >= 8) return false;
			head[head_n++] = val;
		} else {
			if (head_n + tail_n >= 8) return false;
			tail[tail_n++] = val;
		}
	}

	if (!seen_dc && head_n != 8)
		return false;
	if (seen_dc && head_n + tail_n >= 8)
		return false;

	uint16_t words[8] = {};
	for (int k = 0; k < head_n; ++k)
		words[k] = head[k];
	for (int k = 0; k < tail_n; ++k)
		words[8 - tail_n + k] = tail[k];
	for (int k = 0; k < 8; ++k) {
		out[k * 2] = (uint8_t)(words[k] >> 8);
		out[k * 2 + 1] = (uint8_t)(words[k] & 0xFFu);
	}
	return true;
}

static bool parse_ipv4_posix(const char *s, size_t len, uint32_t *out_addr)
{
	if (len == 0u)
		return false;
	uint64_t parts[4] = {};
	int nparts = 0;
	size_t i = 0u;
	while (i < len) {
		if (nparts >= 4)
			return false;
		const size_t start = i;
		uint64_t base = 10u;
		if (s[i] == '0' && i + 1u < len && s[i + 1u] != '.') {
			if (s[i + 1u] == 'x' || s[i + 1u] == 'X') {
				base = 16u;
				i += 2u;
				if (i >= len || s[i] == '.')
					return false;
			} else {
				base = 8u;
			}
		}
		const size_t digits_start = i;
		uint64_t val = 0u;
		while (i < len && s[i] != '.') {
			uint64_t d = 0u;
			if (base == 16u) {
				const int hv = hex_val(s[i]);
				if (hv < 0)
					return false;
				d = (uint64_t)hv;
			} else if (base == 8u) {
				if (s[i] < '0' || s[i] > '7')
					return false;
				d = (uint64_t)(s[i] - '0');
			} else {
				if (s[i] < '0' || s[i] > '9')
					return false;
				d = (uint64_t)(s[i] - '0');
			}
			val = val * base + d;
			if (val > 0xFFFFFFFFULL)
				return false;
			++i;
		}
		if (i == digits_start || i == start)
			return false;
		parts[nparts++] = val;
		if (i < len) {
			if (s[i] != '.' || i + 1u == len)
				return false;
			++i;
		}
	}
	uint32_t addr = 0u;
	switch (nparts) {
	case 1:
		addr = (uint32_t)parts[0];
		break;
	case 2:
		if (parts[0] > 0xFFu || parts[1] > 0xFFFFFFu) return false;
		addr = ((uint32_t)parts[0] << 24) | (uint32_t)parts[1];
		break;
	case 3:
		if (parts[0] > 0xFFu || parts[1] > 0xFFu || parts[2] > 0xFFFFu) return false;
		addr = ((uint32_t)parts[0] << 24) | ((uint32_t)parts[1] << 16) | (uint32_t)parts[2];
		break;
	case 4:
		if (parts[0] > 0xFFu || parts[1] > 0xFFu || parts[2] > 0xFFu || parts[3] > 0xFFu) return false;
		addr = ((uint32_t)parts[0] << 24) | ((uint32_t)parts[1] << 16) |
		       ((uint32_t)parts[2] << 8) | (uint32_t)parts[3];
		break;
	default:
		return false;
	}
	if (out_addr)
		*out_addr = addr;
	return true;
}

static bool is_loopback_host(const char *host, size_t host_len, bool is_ipv6)
{
	if (is_ipv6) {
		uint8_t ip6[16];
		if (!parse_ipv6_bytes(host, host_len, ip6))
			return true; /* Unparseable bracketed literal fails closed. */
		bool all_zero_prefix = true;
		for (int i = 0; i < 15; ++i) {
			if (ip6[i] != 0) {
				all_zero_prefix = false;
				break;
			}
		}
		if (all_zero_prefix && (ip6[15] == 0u || ip6[15] == 1u))
			return true; /* :: or ::1 */
		bool is_v4_mapped = true;
		for (int i = 0; i < 10; ++i) {
			if (ip6[i] != 0) {
				is_v4_mapped = false;
				break;
			}
		}
		if (is_v4_mapped && ip6[10] == 0xFFu && ip6[11] == 0xFFu) {
			if (ip6[12] == 127u || ip6[12] == 0u)
				return true;
		}
		return false;
	}

	/* Trim trailing DNS root dots (e.g. "localhost.", "0x7f000001."). */
	while (host_len > 0 && host[host_len - 1] == '.')
		--host_len;
	if (host_len == 0)
		return true;

	if (buf_eq_ascii_ci(host, host_len, "localhost", 9u))
		return true;
	if (host_len > 10u &&
	    buf_eq_ascii_ci(host + (host_len - 10u), 10u, ".localhost", 10u))
		return true;

	/* Reject POSIX/inet_aton IPv4 forms (hex, octal, 1/2/3/4-part) in 0/8 or 127/8. */
	uint32_t ip4 = 0u;
	if (parse_ipv4_posix(host, host_len, &ip4)) {
		const uint32_t first_octet = ip4 >> 24;
		if (first_octet == 127u || first_octet == 0u)
			return true;
	}
	return false;
}

extern "C" int ns_webview_validate_url(const char *url, size_t len, int allow_loopback)
{
	if (!url || len == 0u || len > NS_WEBVIEW_MAX_URL_LEN)
		return 0;

	/* Reject NUL, CR/LF, control chars, and raw spaces inside URLs. */
	for (size_t i = 0; i < len; ++i) {
		const unsigned char c = (unsigned char)url[i];
		if (c <= 0x20u || c == 0x7Fu)
			return 0;
	}

	if (buf_eq_ascii_ci(url, len, "about:blank", 11u))
		return 1;

	size_t scheme_len = 0u;
	if (buf_starts_with_ascii_ci(url, len, "https://", 8u))
		scheme_len = 8u;
	else if (buf_starts_with_ascii_ci(url, len, "http://", 7u))
		scheme_len = 7u;
	else
		return 0;

	/* Extract authority up to first '/', '?', or '#'. Reject '\' confusion. */
	size_t auth_end = scheme_len;
	while (auth_end < len && url[auth_end] != '/' && url[auth_end] != '?' && url[auth_end] != '#') {
		if (url[auth_end] == '\\')
			return 0;
		++auth_end;
	}
	if (auth_end == scheme_len)
		return 0;

	/* Strip optional userinfo up to the last '@' in the authority. */
	size_t host_start = scheme_len;
	for (size_t i = scheme_len; i < auth_end; ++i) {
		if (url[i] == '@')
			host_start = i + 1u;
	}
	if (host_start >= auth_end)
		return 0;

	const char *host = url + host_start;
	size_t host_len = 0u;
	size_t port_start = auth_end;
	bool has_port = false;
	bool is_ipv6 = false;

	if (host[0] == '[') {
		is_ipv6 = true;
		size_t rb = host_start + 1u;
		while (rb < auth_end && url[rb] != ']')
			++rb;
		if (rb >= auth_end || rb == host_start + 1u)
			return 0;
		host = url + host_start + 1u;
		host_len = rb - (host_start + 1u);
		if (rb + 1u < auth_end) {
			if (url[rb + 1u] != ':')
				return 0;
			has_port = true;
			port_start = rb + 2u;
		}
	} else {
		size_t colon = auth_end;
		for (size_t i = host_start; i < auth_end; ++i) {
			if (url[i] == ':') {
				colon = i;
				break;
			}
		}
		host_len = colon - host_start;
		if (host_len == 0u)
			return 0;
		if (colon < auth_end) {
			has_port = true;
			port_start = colon + 1u;
		}
	}

	if (has_port) {
		if (port_start >= auth_end)
			return 0;
		uint32_t port = 0u;
		for (size_t i = port_start; i < auth_end; ++i) {
			if (url[i] < '0' || url[i] > '9')
				return 0;
			port = port * 10u + (uint32_t)(url[i] - '0');
			if (port > 65535u)
				return 0;
		}
		if (port == 0u)
			return 0;
	}

	if (is_ipv6) {
		uint8_t ip6[16];
		if (!parse_ipv6_bytes(host, host_len, ip6))
			return 0;
	}

	if (!allow_loopback && is_loopback_host(host, host_len, is_ipv6))
		return 0;

	return 1;
}

static bool webview_read_guest(
	const Uc3GuestMemOps *mem_ops,
	const Uc3PeerPageFilter *unclassic_pages,
	uint32_t guest_addr,
	uint32_t len,
	std::vector<uint8_t> *out)
{
	return ns_host_guest_read(mem_ops, unclassic_pages, guest_addr, len, webview_mem_policy(), out);
}

static bool webview_collect_write_chunks(
	const Uc3GuestMemOps *mem_ops,
	const Uc3PeerPageFilter *unclassic_pages,
	uint32_t guest_addr,
	uint32_t total_len,
	std::vector<WebViewGuestChunk> *out_chunks)
{
	return ns_host_guest_collect_write_chunks(
	    mem_ops, unclassic_pages, guest_addr, total_len, webview_mem_policy(), out_chunks);
}

static void copy_to_guest_chunks(
	const std::vector<WebViewGuestChunk> &chunks,
	const uint8_t *src,
	uint32_t len)
{
	ns_host_guest_copy_to_chunks(chunks, src, len);
}

static void assign_reply(
	const WebViewReply &reply,
	uint32_t *out_d0,
	uint32_t *out_d1,
	uint32_t *out_d2,
	uint32_t *out_d3)
{
	if (out_d0) *out_d0 = reply.d0;
	if (out_d1) *out_d1 = reply.d1;
	if (out_d2) *out_d2 = reply.d2;
	if (out_d3) *out_d3 = reply.d3;
}

static bool valid_tab_id(uint16_t tab_id)
{
	return tab_id >= 1u && tab_id <= NS_WEBVIEW_MAX_TABS;
}

static bool valid_dims(uint16_t w, uint16_t h)
{
	return w >= NS_WEBVIEW_MIN_W && w <= NS_WEBVIEW_MAX_W &&
	       h >= NS_WEBVIEW_MIN_H && h <= NS_WEBVIEW_MAX_H;
}

extern "C" int ns_webview_parse_enabled(const char *env_val, int pref_val)
{
	return ns_host_parse_bool_env(env_val, pref_val);
}

extern "C" int ns_webview_configure_enabled(const char *env_val, int pref_val)
{
	const int enabled = ns_webview_parse_enabled(env_val, pref_val);
	g_webview_enabled.store(enabled, std::memory_order_release);
	return enabled;
}

extern "C" int ns_webview_is_enabled(void)
{
	return g_webview_enabled.load(std::memory_order_acquire);
}

extern "C" int ns_webview_parse_allow_loopback(const char *env_val)
{
	return ns_host_parse_bool_env(env_val, 0);
}

extern "C" int ns_webview_configure_allow_loopback(const char *env_val)
{
	const int allowed = ns_webview_parse_allow_loopback(env_val);
	g_webview_allow_loopback.store(allowed, std::memory_order_release);
	return allowed;
}

extern "C" int ns_webview_is_loopback_allowed(void)
{
	return g_webview_allow_loopback.load(std::memory_order_acquire);
}

void ns_webview_set_backend(WebViewBrokerBackend *backend)
{
	std::lock_guard<std::mutex> lock(g_webview_backend_mu);
	g_webview_backend = backend;
}

extern "C" int ns_webview_snapshot_blocked(void)
{
	std::lock_guard<std::mutex> lock(g_webview_backend_mu);
	return (g_webview_backend && g_webview_backend->has_active_tabs()) ? 1 : 0;
}

extern "C" uint32_t ns_webview_current_boot_epoch(void)
{
	return ns_host_boot_epoch();
}

extern "C" uint32_t ns_webview_reset_on_guest_restart(void)
{
	/* Route through HostServiceRegistry's lifecycle barrier so epoch advance
	 * and backend teardown are atomic against dispatches and any registered
	 * sibling service stays in sync. Standalone unit tests without a registered
	 * WebViewHostService still run the fallback reset under the same barrier. */
	return ns_host_services().reset_on_guest_restart_or_fallback(
	    NS_WEBVIEW_WIRE_PREFIX,
	    [](uint32_t) { ns_webview_reset_backend_only(); });
}

extern "C" void ns_webview_reset_backend_only(void)
{
	/* g_webview_backend_mu serializes backend pointer access; HostServiceRegistry's
	 * lifecycle barrier guarantees no dispatch runs concurrently with restart. */
	std::lock_guard<std::mutex> lock(g_webview_backend_mu);
	if (g_webview_backend)
		g_webview_backend->reset_on_guest_restart();
}

extern "C" size_t ns_webview_pack_envelope(
	const NsWebViewWireHeader *hdr,
	uint8_t *out_buf,
	size_t out_cap)
{
	if (!hdr || !out_buf || out_cap < NS_WEBVIEW_WIRE_TOTAL_BYTES)
		return 0u;
	memcpy(out_buf + NS_WEBVIEW_ENV_OFF_PREFIX, NS_WEBVIEW_WIRE_PREFIX, NS_WEBVIEW_WIRE_PREFIX_LEN);
	ns_host_write_be32(out_buf + NS_WEBVIEW_ENV_OFF_MAGIC, hdr->magic);
	ns_host_write_be16(out_buf + NS_WEBVIEW_ENV_OFF_PROTO_MAJOR, hdr->proto_major);
	ns_host_write_be16(out_buf + NS_WEBVIEW_ENV_OFF_PROTO_MINOR, hdr->proto_minor);
	ns_host_write_be16(out_buf + NS_WEBVIEW_ENV_OFF_OP, hdr->op);
	ns_host_write_be16(out_buf + NS_WEBVIEW_ENV_OFF_TAB_ID, hdr->tab_id);
	ns_host_write_be32(out_buf + NS_WEBVIEW_ENV_OFF_BOOT_EPOCH, hdr->boot_epoch);
	ns_host_write_be32(out_buf + NS_WEBVIEW_ENV_OFF_ARG0, hdr->arg0);
	ns_host_write_be32(out_buf + NS_WEBVIEW_ENV_OFF_ARG1, hdr->arg1);
	ns_host_write_be32(out_buf + NS_WEBVIEW_ENV_OFF_ARG2, hdr->arg2);
	ns_host_write_be32(out_buf + NS_WEBVIEW_ENV_OFF_ARG3, hdr->arg3);
	return NS_WEBVIEW_WIRE_TOTAL_BYTES;
}

extern "C" int ns_webview_parse_envelope(
	const char *buf,
	size_t len,
	NsWebViewWireHeader *out_hdr)
{
	if (!buf || len < NS_WEBVIEW_WIRE_PREFIX_LEN)
		return 0;
	if (memcmp(buf, NS_WEBVIEW_WIRE_PREFIX, NS_WEBVIEW_WIRE_PREFIX_LEN) != 0)
		return 0;
	if (len != NS_WEBVIEW_WIRE_TOTAL_BYTES)
		return -1;

	const uint8_t *b = reinterpret_cast<const uint8_t *>(buf);
	NsWebViewWireHeader hdr;
	hdr.magic = ns_host_read_be32(b + NS_WEBVIEW_ENV_OFF_MAGIC);
	hdr.proto_major = ns_host_read_be16(b + NS_WEBVIEW_ENV_OFF_PROTO_MAJOR);
	hdr.proto_minor = ns_host_read_be16(b + NS_WEBVIEW_ENV_OFF_PROTO_MINOR);
	hdr.op = ns_host_read_be16(b + NS_WEBVIEW_ENV_OFF_OP);
	hdr.tab_id = ns_host_read_be16(b + NS_WEBVIEW_ENV_OFF_TAB_ID);
	hdr.boot_epoch = ns_host_read_be32(b + NS_WEBVIEW_ENV_OFF_BOOT_EPOCH);
	hdr.arg0 = ns_host_read_be32(b + NS_WEBVIEW_ENV_OFF_ARG0);
	hdr.arg1 = ns_host_read_be32(b + NS_WEBVIEW_ENV_OFF_ARG1);
	hdr.arg2 = ns_host_read_be32(b + NS_WEBVIEW_ENV_OFF_ARG2);
	hdr.arg3 = ns_host_read_be32(b + NS_WEBVIEW_ENV_OFF_ARG3);

	if (hdr.magic != NS_WEBVIEW_WIRE_MAGIC)
		return -1;
	if (hdr.proto_major != NS_WEBVIEW_PROTO_MAJOR ||
	    hdr.proto_minor != NS_WEBVIEW_PROTO_MINOR)
		return -1;

	if (out_hdr)
		*out_hdr = hdr;
	return 1;
}

int ns_webview_dispatch_0xfe67_ex(
	const char *buf,
	size_t len,
	const Uc3GuestMemOps *mem_ops,
	const Uc3PeerPageFilter *unclassic_pages,
	uint32_t *out_d0,
	uint32_t *out_d1,
	uint32_t *out_d2,
	uint32_t *out_d3)
{
	if (!buf || len < NS_WEBVIEW_WIRE_PREFIX_LEN)
		return 0;
	if (memcmp(buf, NS_WEBVIEW_WIRE_PREFIX, NS_WEBVIEW_WIRE_PREFIX_LEN) != 0)
		return 0;

	if (out_d0) *out_d0 = 0u;
	if (out_d1) *out_d1 = 0u;
	if (out_d2) *out_d2 = 0u;
	if (out_d3) *out_d3 = 0u;

	if (!ns_webview_is_enabled()) {
		if (out_d0) *out_d0 = WV_ERR_DISABLED;
		return 1;
	}

	NsWebViewWireHeader hdr;
	if (ns_webview_parse_envelope(buf, len, &hdr) != 1) {
		if (out_d0) *out_d0 = WV_ERR_BAD_HEADER;
		return 1;
	}

	std::lock_guard<std::mutex> lock(g_webview_backend_mu);
	const uint32_t epoch = ns_webview_current_boot_epoch();

	if (hdr.op == WV_OP_HELLO) {
		if (hdr.boot_epoch != 0u && hdr.boot_epoch != epoch) {
			if (out_d0) *out_d0 = WV_ERR_BAD_EPOCH;
			return 1;
		}
		if (out_d0) *out_d0 = WV_OK;
		if (out_d1) *out_d1 = ((uint32_t)NS_WEBVIEW_PROTO_MAJOR << 16) | NS_WEBVIEW_PROTO_MINOR;
		if (out_d2) *out_d2 = epoch;
		if (out_d3) *out_d3 = g_webview_backend ? g_webview_backend->caps() : 0u;
		return 1;
	}

	if (hdr.op < WV_OP_OPEN_TAB || hdr.op > WV_OP_ACQUIRE_FRAME) {
		if (out_d0) *out_d0 = WV_ERR_BAD_HEADER;
		return 1;
	}

	if (hdr.boot_epoch != epoch) {
		if (out_d0) *out_d0 = WV_ERR_BAD_EPOCH;
		return 1;
	}

	if (!g_webview_backend) {
		if (out_d0) *out_d0 = WV_ERR_HELPER_DOWN;
		return 1;
	}

	const int allow_loopback = ns_webview_is_loopback_allowed();

	switch (hdr.op) {
	case WV_OP_OPEN_TAB: {
		const uint16_t w = (uint16_t)(hdr.arg0 >> 16);
		const uint16_t h = (uint16_t)(hdr.arg0 & 0xFFFFu);
		const uint32_t url_ptr = hdr.arg1;
		const uint32_t url_len = hdr.arg2;
		if (!valid_dims(w, h)) {
			if (out_d0) *out_d0 = WV_ERR_BAD_ARG;
			return 1;
		}
		if (url_ptr == 0u) {
			if (url_len != 0u) {
				if (out_d0) *out_d0 = WV_ERR_BAD_ARG;
				return 1;
			}
			static const char kAboutBlank[] = "about:blank";
			WebViewReply r = g_webview_backend->open_tab(w, h, kAboutBlank, 11u);
			if (r.d0 == WV_OK)
				r.d2 = epoch;
			assign_reply(r, out_d0, out_d1, out_d2, out_d3);
			return 1;
		}
		if (url_len == 0u || url_len > NS_WEBVIEW_MAX_URL_LEN) {
			if (out_d0) *out_d0 = WV_ERR_BAD_ARG;
			return 1;
		}
		std::vector<uint8_t> url_bytes;
		if (!webview_read_guest(mem_ops, unclassic_pages, url_ptr, url_len, &url_bytes)) {
			if (out_d0) *out_d0 = WV_ERR_FORBIDDEN_MEM;
			return 1;
		}
		const char *url_str = reinterpret_cast<const char *>(url_bytes.data());
		if (!ns_webview_validate_url(url_str, url_len, allow_loopback)) {
			if (out_d0) *out_d0 = WV_ERR_BLOCKED_SCHEME;
			return 1;
		}
		WebViewReply r = g_webview_backend->open_tab(w, h, url_str, url_len);
		if (r.d0 == WV_OK)
			r.d2 = epoch;
		assign_reply(r, out_d0, out_d1, out_d2, out_d3);
		return 1;
	}
	case WV_OP_CLOSE_TAB: {
		if (!valid_tab_id(hdr.tab_id)) {
			if (out_d0) *out_d0 = WV_ERR_BAD_TAB;
			return 1;
		}
		assign_reply(g_webview_backend->close_tab(hdr.tab_id), out_d0, out_d1, out_d2, out_d3);
		return 1;
	}
	case WV_OP_NAVIGATE: {
		if (!valid_tab_id(hdr.tab_id)) {
			if (out_d0) *out_d0 = WV_ERR_BAD_TAB;
			return 1;
		}
		const uint32_t url_ptr = hdr.arg0;
		const uint32_t url_len = hdr.arg1;
		if (url_len == 0u || url_len > NS_WEBVIEW_MAX_URL_LEN) {
			if (out_d0) *out_d0 = WV_ERR_BAD_ARG;
			return 1;
		}
		std::vector<uint8_t> url_bytes;
		if (!webview_read_guest(mem_ops, unclassic_pages, url_ptr, url_len, &url_bytes)) {
			if (out_d0) *out_d0 = WV_ERR_FORBIDDEN_MEM;
			return 1;
		}
		const char *url_str = reinterpret_cast<const char *>(url_bytes.data());
		if (!ns_webview_validate_url(url_str, url_len, allow_loopback)) {
			if (out_d0) *out_d0 = WV_ERR_BLOCKED_SCHEME;
			return 1;
		}
		assign_reply(g_webview_backend->navigate(hdr.tab_id, url_str, url_len), out_d0, out_d1, out_d2, out_d3);
		return 1;
	}
	case WV_OP_NAV_ACTION: {
		if (!valid_tab_id(hdr.tab_id)) {
			if (out_d0) *out_d0 = WV_ERR_BAD_TAB;
			return 1;
		}
		if (hdr.arg0 < WV_NAV_BACK || hdr.arg0 > WV_NAV_ZOOM_RESET) {
			if (out_d0) *out_d0 = WV_ERR_BAD_ARG;
			return 1;
		}
		assign_reply(g_webview_backend->nav_action(hdr.tab_id, hdr.arg0), out_d0, out_d1, out_d2, out_d3);
		return 1;
	}
	case WV_OP_RESIZE: {
		if (!valid_tab_id(hdr.tab_id)) {
			if (out_d0) *out_d0 = WV_ERR_BAD_TAB;
			return 1;
		}
		const uint16_t w = (uint16_t)(hdr.arg0 >> 16);
		const uint16_t h = (uint16_t)(hdr.arg0 & 0xFFFFu);
		if (!valid_dims(w, h)) {
			if (out_d0) *out_d0 = WV_ERR_BAD_ARG;
			return 1;
		}
		assign_reply(g_webview_backend->resize(hdr.tab_id, w, h), out_d0, out_d1, out_d2, out_d3);
		return 1;
	}
	case WV_OP_SET_VISIBLE: {
		if (!valid_tab_id(hdr.tab_id)) {
			if (out_d0) *out_d0 = WV_ERR_BAD_TAB;
			return 1;
		}
		if (hdr.arg0 > 1u) {
			if (out_d0) *out_d0 = WV_ERR_BAD_ARG;
			return 1;
		}
		assign_reply(g_webview_backend->set_visible(hdr.tab_id, hdr.arg0 != 0u), out_d0, out_d1, out_d2, out_d3);
		return 1;
	}
	case WV_OP_MOUSE: {
		if (!valid_tab_id(hdr.tab_id)) {
			if (out_d0) *out_d0 = WV_ERR_BAD_TAB;
			return 1;
		}
		const uint16_t kind = (uint16_t)(hdr.arg0 >> 16);
		const uint16_t modifiers = (uint16_t)(hdr.arg0 & 0xFFFFu);
		const int16_t x = (int16_t)(hdr.arg1 >> 16);
		const int16_t y = (int16_t)(hdr.arg1 & 0xFFFFu);
		if (kind < WV_MOUSE_DOWN || kind > WV_MOUSE_RIGHT_CLICK) {
			if (out_d0) *out_d0 = WV_ERR_BAD_ARG;
			return 1;
		}
		assign_reply(g_webview_backend->mouse(hdr.tab_id, kind, modifiers, x, y), out_d0, out_d1, out_d2, out_d3);
		return 1;
	}
	case WV_OP_SCROLL: {
		if (!valid_tab_id(hdr.tab_id)) {
			if (out_d0) *out_d0 = WV_ERR_BAD_TAB;
			return 1;
		}
		const int16_t x = (int16_t)(hdr.arg0 >> 16);
		const int16_t y = (int16_t)(hdr.arg0 & 0xFFFFu);
		const int16_t dx = (int16_t)(hdr.arg1 >> 16);
		const int16_t dy = (int16_t)(hdr.arg1 & 0xFFFFu);
		assign_reply(g_webview_backend->scroll(hdr.tab_id, x, y, dx, dy), out_d0, out_d1, out_d2, out_d3);
		return 1;
	}
	case WV_OP_KEY: {
		if (!valid_tab_id(hdr.tab_id)) {
			if (out_d0) *out_d0 = WV_ERR_BAD_TAB;
			return 1;
		}
		const uint16_t kind = (uint16_t)(hdr.arg0 >> 16);
		const uint16_t modifiers = (uint16_t)(hdr.arg0 & 0xFFFFu);
		const uint16_t vkey = (uint16_t)(hdr.arg1 >> 16);
		const uint16_t ch = (uint16_t)(hdr.arg1 & 0xFFFFu);
		if (kind < WV_KEY_DOWN || kind > WV_KEY_AUTO) {
			if (out_d0) *out_d0 = WV_ERR_BAD_ARG;
			return 1;
		}
		assign_reply(g_webview_backend->key(hdr.tab_id, kind, modifiers, vkey, ch), out_d0, out_d1, out_d2, out_d3);
		return 1;
	}
	case WV_OP_GET_STATE: {
		if (!valid_tab_id(hdr.tab_id)) {
			if (out_d0) *out_d0 = WV_ERR_BAD_TAB;
			return 1;
		}
		const uint32_t out_ptr = hdr.arg0;
		const uint32_t out_cap = hdr.arg1;
		if (out_cap == 0u || out_cap > NS_WEBVIEW_MAX_STATE_BYTES) {
			if (out_d0) *out_d0 = WV_ERR_BAD_ARG;
			return 1;
		}
		std::vector<WebViewGuestChunk> chunks;
		if (!webview_collect_write_chunks(mem_ops, unclassic_pages, out_ptr, out_cap, &chunks)) {
			if (out_d0) *out_d0 = WV_ERR_FORBIDDEN_MEM;
			return 1;
		}
		uint8_t state_buf[NS_WEBVIEW_MAX_STATE_BYTES];
		uint32_t written = 0u;
		WebViewReply r = g_webview_backend->get_state(hdr.tab_id, state_buf, out_cap, &written);
		if (r.d0 == WV_OK) {
			if (written > out_cap) {
				if (out_d0) *out_d0 = WV_ERR_INTERNAL;
				return 1;
			}
			if (written > 0u)
				copy_to_guest_chunks(chunks, state_buf, written);
			r.d1 = written;
		}
		assign_reply(r, out_d0, out_d1, out_d2, out_d3);
		return 1;
	}
	case WV_OP_ACQUIRE_FRAME: {
		if (!valid_tab_id(hdr.tab_id)) {
			if (out_d0) *out_d0 = WV_ERR_BAD_TAB;
			return 1;
		}
		const uint32_t dst_ptr = hdr.arg0;
		const uint32_t dst_rowbytes = hdr.arg1;
		const uint16_t dst_w = (uint16_t)(hdr.arg2 >> 16);
		const uint16_t dst_h = (uint16_t)(hdr.arg2 & 0xFFFFu);
		const uint32_t last_seen_seq = hdr.arg3;
		if (!valid_dims(dst_w, dst_h)) {
			if (out_d0) *out_d0 = WV_ERR_BAD_ARG;
			return 1;
		}
		const uint64_t min_rb = (uint64_t)dst_w * 4u;
		if ((dst_rowbytes & 3u) != 0u || (uint64_t)dst_rowbytes < min_rb) {
			if (out_d0) *out_d0 = WV_ERR_BAD_ARG;
			return 1;
		}
		const uint64_t total_bytes64 = (uint64_t)dst_rowbytes * (uint64_t)dst_h;
		if (total_bytes64 == 0u || total_bytes64 > (uint64_t)UINT32_MAX) {
			if (out_d0) *out_d0 = WV_ERR_BAD_ARG;
			return 1;
		}
		const uint32_t total_bytes = (uint32_t)total_bytes64;
		std::vector<WebViewGuestChunk> chunks;
		if (!webview_collect_write_chunks(mem_ops, unclassic_pages, dst_ptr, total_bytes, &chunks)) {
			if (out_d0) *out_d0 = WV_ERR_FORBIDDEN_MEM;
			return 1;
		}
		assign_reply(
		    g_webview_backend->acquire_frame(
		        hdr.tab_id, dst_rowbytes, dst_w, dst_h, last_seen_seq,
		        chunks.data(), chunks.size()),
		    out_d0, out_d1, out_d2, out_d3);
		return 1;
	}
	default:
		if (out_d0) *out_d0 = WV_ERR_BAD_HEADER;
		return 1;
	}
}

extern "C" int ns_webview_dispatch_0xfe67(
	const char *buf,
	size_t len,
	uint32_t *out_d0,
	uint32_t *out_d1,
	uint32_t *out_d2,
	uint32_t *out_d3)
{
	return ns_webview_dispatch_0xfe67_ex(buf, len, nullptr, nullptr, out_d0, out_d1, out_d2, out_d3);
}
