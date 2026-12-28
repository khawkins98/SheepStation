/*
 * webview_broker.h - Host-side WKWebView broker and helper IPC contract.
 *
 * Manages one lazily spawned out-of-process sheepstation-web-helper child over
 * a private Unix domain socket with SCM_RIGHTS per-tab double-buffered POSIX SHM.
 */
#ifndef WEBVIEW_BROKER_H
#define WEBVIEW_BROKER_H

#include "host_helper_supervisor.h"
#include "host_policy.h"
#include "host_shm_surface.h"
#include "webview_abi.h"
#include "webview_broker_iface.h"

#include <arpa/inet.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>

/* ---- Private broker <-> sheepstation-web-helper IPC framing ----
 * Each frame is: [u32 payload_len_le][u32 msg_type_le][payload bytes...].
 * OPEN_TAB and RESIZE responses may carry 1 POSIX SHM fd via SCM_RIGHTS.
 */
enum : uint32_t {
	WV_IPC_PING        = 0x0001u,
	WV_IPC_OPEN_TAB    = 0x0002u,
	WV_IPC_CLOSE_TAB   = 0x0003u,
	WV_IPC_NAVIGATE    = 0x0004u,
	WV_IPC_NAV_ACTION  = 0x0005u,
	WV_IPC_RESIZE      = 0x0006u,
	WV_IPC_SET_VISIBLE = 0x0007u,
	WV_IPC_MOUSE       = 0x0008u,
	WV_IPC_SCROLL      = 0x0009u,
	WV_IPC_KEY         = 0x000Au,
	WV_IPC_GET_STATE   = 0x000Bu,
	WV_IPC_SHUTDOWN    = 0x000Fu
};

static constexpr uint32_t kWebViewIpcMaxPayloadBytes = 65536u;

/* Per-tab double-buffered BGRA32 LE shared-memory header (64-byte aligned). */
using WebViewShmHeader = HostShmSurfaceHeader;

inline size_t wv_shm_round_page(size_t n) {
	return ns_shm_round_page(n);
}

inline size_t wv_shm_total_bytes(uint32_t w, uint32_t h) {
	return ns_shm_total_bytes(w, h);
}

inline bool wv_parse_allow_loopback_str(const char *env) {
	return ns_host_parse_bool_env(env, 0) != 0;
}

inline bool wv_env_allow_loopback() {
	return wv_parse_allow_loopback_str(std::getenv("NS_WEBVIEW_ALLOW_LOOPBACK"));
}

inline bool wv_valid_port_str(const std::string &port) {
	if (port.empty() || port.size() > 5) return false;
	uint32_t val = 0;
	for (unsigned char c : port) {
		if (c < '0' || c > '9') return false;
		val = val * 10u + static_cast<uint32_t>(c - '0');
	}
	return val >= 1u && val <= 65535u;
}

/* Shared strict URL scheme + loopback allowlist validator (used by broker and helper).
 * Allows ONLY https://, http://, and exact about:blank.
 * Rejects loopback hosts (including non-canonical IPv4 forms via inet_aton) unless allow_loopback is true.
 */
inline bool wv_is_loopback_host(const std::string &raw_host) {
	if (raw_host.empty()) return true;
	std::string h = raw_host;
	for (char &c : h) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	while (!h.empty() && h.back() == '.') h.pop_back();
	if (h.empty()) return true;

	/* Strip IPv6 brackets if present. */
	if (h.front() == '[' && h.back() == ']') {
		std::string inner = h.substr(1, h.size() - 2);
		/* Reject zone IDs (e.g. fe80::1%lo0) conservatively. */
		if (inner.find('%') != std::string::npos) return true;
		struct in6_addr a6 {};
		if (::inet_pton(AF_INET6, inner.c_str(), &a6) != 1) return true;
		static const uint8_t kLoopback6[16] = {0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,1};
		static const uint8_t kAny6[16]      = {0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0};
		if (std::memcmp(a6.s6_addr, kLoopback6, 16) == 0) return true;
		if (std::memcmp(a6.s6_addr, kAny6, 16) == 0) return true;
		/* IPv4-mapped IPv6 ::ffff:a.b.c.d */
		static const uint8_t kV4Map[12] = {0,0,0,0,0,0,0,0,0,0,0xff,0xff};
		if (std::memcmp(a6.s6_addr, kV4Map, 12) == 0) {
			uint8_t first = a6.s6_addr[12];
			if (first == 127u || first == 0u) return true;
		}
		return false;
	}

	if (h == "localhost") return true;
	const std::string suffix = ".localhost";
	if (h.size() > suffix.size() &&
	    h.compare(h.size() - suffix.size(), suffix.size(), suffix) == 0) {
		return true;
	}

	/* Parse IPv4 with BSD inet_aton() FIRST: macOS inet_pton() mis-parses octal
	 * literals like "0177.0.0.1" as decimal 177.0.0.1 instead of 127.0.0.1. */
	struct in_addr a4 {};
	if (::inet_aton(h.c_str(), &a4) == 1) {
		uint32_t ip = ntohl(a4.s_addr);
		uint32_t first = (ip >> 24) & 0xFFu;
		return first == 127u || first == 0u;
	}
	if (::inet_pton(AF_INET, h.c_str(), &a4) == 1) {
		uint32_t ip = ntohl(a4.s_addr);
		uint32_t first = (ip >> 24) & 0xFFu;
		return first == 127u || first == 0u;
	}
	return false;
}

inline uint32_t wv_validate_url(const uint8_t *url, uint32_t url_len, bool allow_loopback) {
	if (!url || url_len == 0 || url_len > NS_WEBVIEW_MAX_URL_LEN) {
		return WV_ERR_BAD_ARG;
	}
	for (uint32_t i = 0; i < url_len; ++i) {
		uint8_t c = url[i];
		if (c <= 0x20u || c == 0x7Fu) return WV_ERR_BAD_ARG;
	}
	std::string s(reinterpret_cast<const char *>(url), url_len);
	auto starts_ci = [&](const char *pfx) -> bool {
		size_t n = std::strlen(pfx);
		if (s.size() < n) return false;
		for (size_t i = 0; i < n; ++i) {
			if (std::tolower(static_cast<unsigned char>(s[i])) != pfx[i]) return false;
		}
		return true;
	};
	auto eq_ci = [&](const char *val) -> bool {
		size_t n = std::strlen(val);
		if (s.size() != n) return false;
		for (size_t i = 0; i < n; ++i) {
			if (std::tolower(static_cast<unsigned char>(s[i])) != val[i]) return false;
		}
		return true;
	};

	if (eq_ci("about:blank")) return WV_OK;

	size_t auth_start = 0;
	if (starts_ci("https://")) {
		auth_start = 8;
	} else if (starts_ci("http://")) {
		auth_start = 7;
	} else {
		return WV_ERR_BLOCKED_SCHEME;
	}

	if (auth_start >= s.size()) return WV_ERR_BAD_ARG;
	size_t auth_end = s.find_first_of("/?#", auth_start);
	if (auth_end == std::string::npos) auth_end = s.size();
	std::string authority = s.substr(auth_start, auth_end - auth_start);
	if (authority.empty()) return WV_ERR_BAD_ARG;
	if (authority.find('\\') != std::string::npos) return WV_ERR_BAD_ARG;

	/* Parse host after last '@' so userinfo cannot disguise loopback hosts. */
	size_t at = authority.rfind('@');
	std::string hostport = (at == std::string::npos) ? authority : authority.substr(at + 1);
	if (hostport.empty()) return WV_ERR_BAD_ARG;

	std::string host;
	if (hostport.front() == '[') {
		size_t close = hostport.find(']');
		if (close == std::string::npos) return WV_ERR_BAD_ARG;
		host = hostport.substr(0, close + 1);
		if (close + 1 < hostport.size()) {
			if (hostport[close + 1] != ':') return WV_ERR_BAD_ARG;
			if (!wv_valid_port_str(hostport.substr(close + 2))) return WV_ERR_BAD_ARG;
		}
	} else {
		size_t colon = hostport.find(':');
		if (colon == std::string::npos) {
			host = hostport;
		} else {
			if (hostport.find(':', colon + 1) != std::string::npos) return WV_ERR_BAD_ARG;
			host = hostport.substr(0, colon);
			if (!wv_valid_port_str(hostport.substr(colon + 1))) return WV_ERR_BAD_ARG;
		}
	}
	if (host.empty()) return WV_ERR_BAD_ARG;

	if (!allow_loopback && wv_is_loopback_host(host)) {
		return WV_ERR_BLOCKED_SCHEME;
	}
	return WV_OK;
}

/* Subframe allowlist: permits about:srcdoc in addition to wv_validate_url(). */
inline uint32_t wv_validate_subframe_url(const uint8_t *url, uint32_t url_len, bool allow_loopback) {
	if (url && url_len == 12u) {
		static const char kSrcdoc[] = "about:srcdoc";
		bool match = true;
		for (uint32_t i = 0; i < 12u; ++i) {
			if (std::tolower(static_cast<unsigned char>(url[i])) != kSrcdoc[i]) {
				match = false;
				break;
			}
		}
		if (match) return WV_OK;
	}
	return wv_validate_url(url, url_len, allow_loopback);
}

inline bool wv_validate_profile_id(const std::string &id) {
	if (id.empty() || id.size() > 64u) return false;
	if (id == "." || id == "..") return false;
	for (unsigned char c : id) {
		bool ok = (c >= 'A' && c <= 'Z') ||
		          (c >= 'a' && c <= 'z') ||
		          (c >= '0' && c <= '9') ||
		          c == '.' || c == '_' || c == '-';
		if (!ok) return false;
	}
	return true;
}

struct WebViewBrokerConfig {
	std::string helper_bin_path; /* empty => NS_WEBVIEW_HELPER_BIN or sibling next to exe */
	bool allow_loopback = false; /* OR'd with NS_WEBVIEW_ALLOW_LOOPBACK=1|true|yes */
	std::string profile_id;      /* precedence: profile_id > NS_WEBVIEW_PROFILE_ID > profile_id_fallback */
	std::function<std::string()> profile_id_fallback; /* optional prefs fallback callback */
};

class WebViewBroker : public WebViewBrokerBackend {
public:
	explicit WebViewBroker(const WebViewBrokerConfig &cfg = WebViewBrokerConfig{});
	~WebViewBroker() override;

	WebViewBroker(const WebViewBroker &) = delete;
	WebViewBroker &operator=(const WebViewBroker &) = delete;

	uint32_t caps() const override;
	bool has_active_tabs() const override;
	void reset_on_guest_restart() override;

	WebViewReply open_tab(uint16_t w, uint16_t h, const char *url, uint32_t url_len) override;
	WebViewReply close_tab(uint16_t tab_id) override;
	WebViewReply navigate(uint16_t tab_id, const char *url, uint32_t url_len) override;
	WebViewReply nav_action(uint16_t tab_id, uint32_t action) override;
	WebViewReply resize(uint16_t tab_id, uint16_t w, uint16_t h) override;
	WebViewReply set_visible(uint16_t tab_id, bool visible) override;
	WebViewReply mouse(uint16_t tab_id, uint16_t kind, uint16_t modifiers, int16_t x, int16_t y) override;
	WebViewReply scroll(uint16_t tab_id, int16_t x, int16_t y, int16_t dx, int16_t dy) override;
	WebViewReply key(uint16_t tab_id, uint16_t kind, uint16_t modifiers, uint16_t vkey, uint16_t ch) override;
	WebViewReply get_state(uint16_t tab_id, uint8_t *out_buf, uint32_t out_cap, uint32_t *out_written) override;
	WebViewReply acquire_frame(uint16_t tab_id, uint32_t dst_rowbytes, uint16_t dst_w, uint16_t dst_h,
	                           uint32_t last_seen_seq, const WebViewGuestChunk *chunks,
	                           size_t chunk_count) override;

	/* Effective validated profile ID (empty => ephemeral nonPersistentDataStore). */
	std::string profile_id_effective() const;

	/* Diagnostic/test hook: returns live helper PID or -1 if not running. */
	int32_t helper_pid_for_test() const;

private:
	struct TabSlot {
		bool active = false;
		uint32_t tab_id = 0;
		uint32_t width = 0;
		uint32_t height = 0;
		void *shm_map = nullptr;
		size_t shm_size = 0;
	};

	bool allow_loopback_effective() const;
	bool has_active_tabs_locked() const;
	std::string resolve_helper_bin() const;
	bool ensure_helper_locked();
	void shutdown_helper_locked(bool try_graceful);
	void best_effort_close_tab_locked(uint32_t tab_id);
	void unmap_tab_locked(TabSlot &slot);
	TabSlot *find_tab_locked(uint32_t tab_id);
	bool send_req_recv_rsp_locked(uint32_t msg_type, const void *req, uint32_t req_len,
	                              uint32_t &out_rsp_type, uint8_t *rsp_buf, uint32_t rsp_cap,
	                              uint32_t &out_rsp_len, int *out_fd);

	mutable std::mutex mu_;
	std::string helper_bin_override_;
	std::string profile_id_cfg_;
	std::function<std::string()> profile_id_fallback_;
	mutable std::atomic<bool> profile_id_warned_{false};
	bool allow_loopback_cfg_ = false;
	HostUnixHelperSession session_;
	TabSlot tabs_[NS_WEBVIEW_MAX_TABS];
};

#endif /* WEBVIEW_BROKER_H */
