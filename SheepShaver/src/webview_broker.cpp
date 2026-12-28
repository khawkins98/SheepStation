/*
 * webview_broker.cpp - Host-side WKWebView broker implementation.
 *
 * Implements WebViewBrokerBackend over a private Unix domain socket to one
 * lazily spawned sheepstation-web-helper process, with SCM_RIGHTS per-tab
 * double-buffered POSIX SHM and NEON BGRA32-LE -> BE ARGB32 scatter copy.
 */
#include "webview_broker.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

namespace {

inline void wr_u32_le(uint8_t *p, uint32_t v) {
	std::memcpy(p, &v, sizeof(v));
}

inline void wr_i32_le(uint8_t *p, int32_t v) {
	std::memcpy(p, &v, sizeof(v));
}

inline uint32_t rd_u32_le(const uint8_t *p) {
	uint32_t v = 0;
	std::memcpy(&v, p, sizeof(v));
	return v;
}

inline WebViewReply make_err(uint32_t code, uint32_t d1 = 0, uint32_t d2 = 0, uint32_t d3 = 0) {
	WebViewReply r;
	r.d0 = code;
	r.d1 = d1;
	r.d2 = d2;
	r.d3 = d3;
	return r;
}

inline uint32_t map_scatter_status(HostShmScatterStatus st) {
	switch (st) {
		case HostShmScatterStatus::Ok: return WV_OK;
		case HostShmScatterStatus::BadArg: return WV_ERR_BAD_ARG;
		case HostShmScatterStatus::ForbiddenMem: return WV_ERR_FORBIDDEN_MEM;
	}
	return WV_ERR_INTERNAL;
}

bool valid_dims(uint32_t w, uint32_t h) {
	return w >= NS_WEBVIEW_MIN_W && w <= NS_WEBVIEW_MAX_W &&
	       h >= NS_WEBVIEW_MIN_H && h <= NS_WEBVIEW_MAX_H;
}

} // namespace

WebViewBroker::WebViewBroker(const WebViewBrokerConfig &cfg)
    : helper_bin_override_(cfg.helper_bin_path),
      profile_id_cfg_(cfg.profile_id),
      profile_id_fallback_(cfg.profile_id_fallback),
      allow_loopback_cfg_(cfg.allow_loopback) {}

WebViewBroker::~WebViewBroker() {
	std::lock_guard<std::mutex> lk(mu_);
	for (uint32_t i = 0; i < NS_WEBVIEW_MAX_TABS; ++i) {
		unmap_tab_locked(tabs_[i]);
		tabs_[i].active = false;
	}
	shutdown_helper_locked(true);
}

uint32_t WebViewBroker::caps() const {
	return WV_CAP_VIDEO_SHM | WV_CAP_DIRECT_AUDIO | WV_CAP_HOVER_JS;
}

bool WebViewBroker::has_active_tabs_locked() const {
	for (uint32_t i = 0; i < NS_WEBVIEW_MAX_TABS; ++i) {
		if (tabs_[i].active) return true;
	}
	return false;
}

bool WebViewBroker::has_active_tabs() const {
	std::lock_guard<std::mutex> lk(mu_);
	return has_active_tabs_locked();
}

int32_t WebViewBroker::helper_pid_for_test() const {
	std::lock_guard<std::mutex> lk(mu_);
	return session_.helper_pid();
}

bool WebViewBroker::allow_loopback_effective() const {
	return allow_loopback_cfg_ || wv_env_allow_loopback();
}

std::string WebViewBroker::profile_id_effective() const {
	std::string raw = profile_id_cfg_;
	if (raw.empty()) {
		const char *env = std::getenv("NS_WEBVIEW_PROFILE_ID");
		if (env != nullptr) {
			/* Explicit empty NS_WEBVIEW_PROFILE_ID="" overrides pref fallback to ephemeral. */
			if (*env == '\0') return std::string();
			raw = env;
		} else if (profile_id_fallback_) {
			raw = profile_id_fallback_();
		}
	}
	if (raw.empty()) return std::string();
	if (!wv_validate_profile_id(raw)) {
		bool expected = false;
		if (profile_id_warned_.compare_exchange_strong(expected, true)) {
			std::fprintf(stderr,
			             "sheepstation-webview: invalid profile_id (expected 1..64 ASCII [A-Za-z0-9._-], not '.' or '..'); falling back to ephemeral store\n");
		}
		return std::string();
	}
	return raw;
}

std::string WebViewBroker::resolve_helper_bin() const {
	if (!helper_bin_override_.empty()) return helper_bin_override_;
	const char *env = std::getenv("NS_WEBVIEW_HELPER_BIN");
	if (env && *env) return std::string(env);
	std::string dir = ns_host_executable_dir();
	if (dir.empty()) return std::string();
	return dir + "/sheepstation-web-helper";
}

void WebViewBroker::unmap_tab_locked(TabSlot &slot) {
	if (slot.shm_map && slot.shm_size > 0) {
		::munmap(slot.shm_map, slot.shm_size);
	}
	slot.shm_map = nullptr;
	slot.shm_size = 0;
}

WebViewBroker::TabSlot *WebViewBroker::find_tab_locked(uint32_t tab_id) {
	if (tab_id == 0) return nullptr;
	for (uint32_t i = 0; i < NS_WEBVIEW_MAX_TABS; ++i) {
		if (tabs_[i].active && tabs_[i].tab_id == tab_id) return &tabs_[i];
	}
	return nullptr;
}

void WebViewBroker::best_effort_close_tab_locked(uint32_t tab_id) {
	if (tab_id == 0 || !session_.is_connected()) return;
	uint8_t req[4];
	wr_u32_le(req, tab_id);
	uint32_t rsp_type = 0, rsp_len = 0;
	uint8_t rsp[16] = {};
	if (!send_req_recv_rsp_locked(WV_IPC_CLOSE_TAB, req, sizeof(req),
	                              rsp_type, rsp, sizeof(rsp), rsp_len, nullptr)) {
		shutdown_helper_locked(false);
	}
}

void WebViewBroker::shutdown_helper_locked(bool try_graceful) {
	session_.shutdown(try_graceful);
}

void WebViewBroker::reset_on_guest_restart() {
	std::lock_guard<std::mutex> lk(mu_);
	for (uint32_t i = 0; i < NS_WEBVIEW_MAX_TABS; ++i) {
		unmap_tab_locked(tabs_[i]);
		tabs_[i] = TabSlot{};
	}
	shutdown_helper_locked(true);
}

bool WebViewBroker::ensure_helper_locked() {
	HostUnixHelperConfig cfg;
	cfg.helper_bin = resolve_helper_bin();
	cfg.argv0 = "sheepstation-web-helper";
	cfg.max_payload_bytes = kWebViewIpcMaxPayloadBytes;
	cfg.connect_timeout_ms = 10000;
	cfg.ipc_timeout_ms = 15000;
	cfg.graceful_reap_ms = 1500;
	cfg.kill_reap_ms = 100;
	cfg.shutdown_msg_type = WV_IPC_SHUTDOWN;
	if (allow_loopback_cfg_) {
		cfg.env_overrides.emplace_back("NS_WEBVIEW_ALLOW_LOOPBACK", "1");
	}
	std::string pid_opt = profile_id_effective();
	if (!pid_opt.empty()) {
		cfg.extra_args.emplace_back("--profile-id");
		cfg.extra_args.push_back(std::move(pid_opt));
	}

	bool restarted = false;
	const bool ok = session_.ensure_running(cfg, &restarted);
	if (restarted) {
		for (uint32_t i = 0; i < NS_WEBVIEW_MAX_TABS; ++i) {
			unmap_tab_locked(tabs_[i]);
			tabs_[i] = TabSlot{};
		}
	}
	return ok;
}

bool WebViewBroker::send_req_recv_rsp_locked(uint32_t msg_type, const void *req, uint32_t req_len,
                                             uint32_t &out_rsp_type, uint8_t *rsp_buf, uint32_t rsp_cap,
                                             uint32_t &out_rsp_len, int *out_fd) {
	if (!session_.send_req_recv_rsp(msg_type, req, req_len,
	                                out_rsp_type, rsp_buf, rsp_cap, out_rsp_len, out_fd,
	                                kWebViewIpcMaxPayloadBytes, 15000)) {
		return false;
	}
	if (out_rsp_type != msg_type) {
		if (out_fd && *out_fd >= 0) {
			::close(*out_fd);
			*out_fd = -1;
		}
		return false;
	}
	return true;
}

WebViewReply WebViewBroker::open_tab(uint16_t w, uint16_t h, const char *url, uint32_t url_len) {
	if (!valid_dims(w, h)) return make_err(WV_ERR_BAD_ARG);
	uint32_t url_rc = wv_validate_url(reinterpret_cast<const uint8_t *>(url), url_len,
	                                  allow_loopback_effective());
	if (url_rc != WV_OK) return make_err(url_rc);

	std::lock_guard<std::mutex> lk(mu_);
	int free_idx = -1;
	for (uint32_t i = 0; i < NS_WEBVIEW_MAX_TABS; ++i) {
		if (!tabs_[i].active) {
			free_idx = static_cast<int>(i);
			break;
		}
	}
	if (free_idx < 0) return make_err(WV_ERR_LIMIT);

	if (!ensure_helper_locked()) return make_err(WV_ERR_HELPER_DOWN);

	std::vector<uint8_t> req(12u + url_len);
	wr_u32_le(req.data() + 0, w);
	wr_u32_le(req.data() + 4, h);
	wr_u32_le(req.data() + 8, url_len);
	std::memcpy(req.data() + 12, url, url_len);

	uint32_t rsp_type = 0, rsp_len = 0;
	uint8_t rsp[64] = {};
	int shm_fd = -1;
	if (!send_req_recv_rsp_locked(WV_IPC_OPEN_TAB, req.data(), static_cast<uint32_t>(req.size()),
	                              rsp_type, rsp, sizeof(rsp), rsp_len, &shm_fd)) {
		if (shm_fd >= 0) ::close(shm_fd);
		shutdown_helper_locked(false);
		return make_err(WV_ERR_HELPER_DOWN);
	}
	if (rsp_len < 4) {
		if (shm_fd >= 0) ::close(shm_fd);
		if (!has_active_tabs_locked()) shutdown_helper_locked(false);
		return make_err(WV_ERR_INTERNAL);
	}
	uint32_t st = rd_u32_le(rsp);
	if (st != WV_OK) {
		if (shm_fd >= 0) ::close(shm_fd);
		if (!has_active_tabs_locked()) shutdown_helper_locked(true);
		return make_err(st);
	}
	if (rsp_len < 20 || shm_fd < 0) {
		if (shm_fd >= 0) ::close(shm_fd);
		if (rsp_len >= 8) best_effort_close_tab_locked(rd_u32_le(rsp + 4));
		if (!has_active_tabs_locked()) shutdown_helper_locked(false);
		return make_err(WV_ERR_INTERNAL);
	}

	uint32_t tab_id = rd_u32_le(rsp + 4);
	uint32_t out_w = rd_u32_le(rsp + 8);
	uint32_t out_h = rd_u32_le(rsp + 12);
	uint32_t shm_size = rd_u32_le(rsp + 16);
	/* Validate dimensions BEFORE computing ns_shm_total_bytes(), then fstat before mmap. */
	if (tab_id == 0 || tab_id > NS_WEBVIEW_MAX_TABS || !valid_dims(out_w, out_h) ||
	    !ns_shm_validate_fd(shm_fd, out_w, out_h, NS_WEBVIEW_MAX_W, NS_WEBVIEW_MAX_H, shm_size)) {
		::close(shm_fd);
		best_effort_close_tab_locked(tab_id);
		if (!has_active_tabs_locked()) shutdown_helper_locked(true);
		return make_err(WV_ERR_INTERNAL);
	}

	void *map = ::mmap(nullptr, shm_size, PROT_READ, MAP_SHARED, shm_fd, 0);
	::close(shm_fd);
	if (map == MAP_FAILED) {
		best_effort_close_tab_locked(tab_id);
		if (!has_active_tabs_locked()) shutdown_helper_locked(true);
		return make_err(WV_ERR_INTERNAL);
	}

	TabSlot &slot = tabs_[free_idx];
	slot.active = true;
	slot.tab_id = tab_id;
	slot.width = out_w;
	slot.height = out_h;
	slot.shm_map = map;
	slot.shm_size = shm_size;

	/* Canonical WV_OP_OPEN_TAB reply: d0=WV_OK, d1=tab_id, d2=0 (bridge sets boot_epoch), d3=0. */
	WebViewReply rep;
	rep.d0 = WV_OK;
	rep.d1 = tab_id;
	rep.d2 = 0;
	rep.d3 = 0;
	return rep;
}

WebViewReply WebViewBroker::close_tab(uint16_t tab_id) {
	std::lock_guard<std::mutex> lk(mu_);
	TabSlot *slot = find_tab_locked(tab_id);
	if (!slot) return make_err(WV_ERR_BAD_TAB);

	unmap_tab_locked(*slot);
	*slot = TabSlot{};

	bool any_active = has_active_tabs_locked();

	uint32_t st = WV_OK;
	if (session_.is_connected()) {
		uint8_t req[4];
		wr_u32_le(req, tab_id);
		uint32_t rsp_type = 0, rsp_len = 0;
		uint8_t rsp[16] = {};
		if (!send_req_recv_rsp_locked(WV_IPC_CLOSE_TAB, req, sizeof(req),
		                              rsp_type, rsp, sizeof(rsp), rsp_len, nullptr)) {
			shutdown_helper_locked(false);
			return make_err(WV_ERR_HELPER_DOWN);
		}
		st = rsp_len >= 4 ? rd_u32_le(rsp) : WV_ERR_INTERNAL;
	}

	if (!any_active) {
		/* Release WebKit helper processes immediately once the last tab closes. */
		shutdown_helper_locked(true);
	}
	return make_err(st);
}

WebViewReply WebViewBroker::navigate(uint16_t tab_id, const char *url, uint32_t url_len) {
	uint32_t url_rc = wv_validate_url(reinterpret_cast<const uint8_t *>(url), url_len,
	                                  allow_loopback_effective());
	if (url_rc != WV_OK) return make_err(url_rc);

	std::lock_guard<std::mutex> lk(mu_);
	if (!find_tab_locked(tab_id)) return make_err(WV_ERR_BAD_TAB);
	if (!session_.is_connected()) return make_err(WV_ERR_HELPER_DOWN);

	std::vector<uint8_t> req(8u + url_len);
	wr_u32_le(req.data() + 0, tab_id);
	wr_u32_le(req.data() + 4, url_len);
	std::memcpy(req.data() + 8, url, url_len);

	uint32_t rsp_type = 0, rsp_len = 0;
	uint8_t rsp[16] = {};
	if (!send_req_recv_rsp_locked(WV_IPC_NAVIGATE, req.data(), static_cast<uint32_t>(req.size()),
	                              rsp_type, rsp, sizeof(rsp), rsp_len, nullptr)) {
		shutdown_helper_locked(false);
		return make_err(WV_ERR_HELPER_DOWN);
	}
	if (rsp_len < 4) return make_err(WV_ERR_INTERNAL);
	WebViewReply r;
	r.d0 = rd_u32_le(rsp);
	r.d1 = rsp_len >= 8 ? rd_u32_le(rsp + 4) : 0;
	return r;
}

WebViewReply WebViewBroker::nav_action(uint16_t tab_id, uint32_t action) {
	if (action < WV_NAV_BACK || action > WV_NAV_ZOOM_RESET) return make_err(WV_ERR_BAD_ARG);

	std::lock_guard<std::mutex> lk(mu_);
	if (!find_tab_locked(tab_id)) return make_err(WV_ERR_BAD_TAB);
	if (!session_.is_connected()) return make_err(WV_ERR_HELPER_DOWN);

	uint8_t req[8];
	wr_u32_le(req + 0, tab_id);
	wr_u32_le(req + 4, action);
	uint32_t rsp_type = 0, rsp_len = 0;
	uint8_t rsp[16] = {};
	if (!send_req_recv_rsp_locked(WV_IPC_NAV_ACTION, req, sizeof(req),
	                              rsp_type, rsp, sizeof(rsp), rsp_len, nullptr)) {
		shutdown_helper_locked(false);
		return make_err(WV_ERR_HELPER_DOWN);
	}
	if (rsp_len < 4) return make_err(WV_ERR_INTERNAL);
	WebViewReply r;
	r.d0 = rd_u32_le(rsp);
	r.d1 = rsp_len >= 8 ? rd_u32_le(rsp + 4) : 0;
	return r;
}

WebViewReply WebViewBroker::resize(uint16_t tab_id, uint16_t w, uint16_t h) {
	if (!valid_dims(w, h)) return make_err(WV_ERR_BAD_ARG);

	std::lock_guard<std::mutex> lk(mu_);
	TabSlot *slot = find_tab_locked(tab_id);
	if (!slot) return make_err(WV_ERR_BAD_TAB);
	if (!session_.is_connected()) return make_err(WV_ERR_HELPER_DOWN);

	uint8_t req[12];
	wr_u32_le(req + 0, tab_id);
	wr_u32_le(req + 4, w);
	wr_u32_le(req + 8, h);

	uint32_t rsp_type = 0, rsp_len = 0;
	uint8_t rsp[32] = {};
	int shm_fd = -1;
	if (!send_req_recv_rsp_locked(WV_IPC_RESIZE, req, sizeof(req),
	                              rsp_type, rsp, sizeof(rsp), rsp_len, &shm_fd)) {
		if (shm_fd >= 0) ::close(shm_fd);
		shutdown_helper_locked(false);
		return make_err(WV_ERR_HELPER_DOWN);
	}
	if (rsp_len < 4) {
		if (shm_fd >= 0) ::close(shm_fd);
		return make_err(WV_ERR_INTERNAL);
	}
	uint32_t st = rd_u32_le(rsp);
	if (st != WV_OK) {
		if (shm_fd >= 0) ::close(shm_fd);
		return make_err(st);
	}
	if (rsp_len < 20 || shm_fd < 0) {
		if (shm_fd >= 0) ::close(shm_fd);
		unmap_tab_locked(*slot);
		*slot = TabSlot{};
		best_effort_close_tab_locked(tab_id);
		return make_err(WV_ERR_INTERNAL);
	}
	uint32_t flags = rd_u32_le(rsp + 4);
	uint32_t out_w = rd_u32_le(rsp + 8);
	uint32_t out_h = rd_u32_le(rsp + 12);
	uint32_t shm_size = rd_u32_le(rsp + 16);
	/* Validate dimensions BEFORE computing ns_shm_total_bytes(), then fstat before mmap. */
	if (!valid_dims(out_w, out_h) ||
	    !ns_shm_validate_fd(shm_fd, out_w, out_h, NS_WEBVIEW_MAX_W, NS_WEBVIEW_MAX_H, shm_size)) {
		::close(shm_fd);
		unmap_tab_locked(*slot);
		*slot = TabSlot{};
		best_effort_close_tab_locked(tab_id);
		if (!has_active_tabs_locked()) shutdown_helper_locked(true);
		return make_err(WV_ERR_INTERNAL);
	}
	void *map = ::mmap(nullptr, shm_size, PROT_READ, MAP_SHARED, shm_fd, 0);
	::close(shm_fd);
	if (map == MAP_FAILED) {
		unmap_tab_locked(*slot);
		*slot = TabSlot{};
		best_effort_close_tab_locked(tab_id);
		if (!has_active_tabs_locked()) shutdown_helper_locked(true);
		return make_err(WV_ERR_INTERNAL);
	}

	unmap_tab_locked(*slot);
	slot->width = out_w;
	slot->height = out_h;
	slot->shm_map = map;
	slot->shm_size = shm_size;

	WebViewReply r;
	r.d0 = WV_OK;
	r.d1 = flags;
	r.d2 = out_w;
	r.d3 = out_h;
	return r;
}

WebViewReply WebViewBroker::set_visible(uint16_t tab_id, bool visible) {
	std::lock_guard<std::mutex> lk(mu_);
	if (!find_tab_locked(tab_id)) return make_err(WV_ERR_BAD_TAB);
	if (!session_.is_connected()) return make_err(WV_ERR_HELPER_DOWN);

	uint8_t req[8];
	wr_u32_le(req + 0, tab_id);
	wr_u32_le(req + 4, visible ? 1u : 0u);
	uint32_t rsp_type = 0, rsp_len = 0;
	uint8_t rsp[16] = {};
	if (!send_req_recv_rsp_locked(WV_IPC_SET_VISIBLE, req, sizeof(req),
	                              rsp_type, rsp, sizeof(rsp), rsp_len, nullptr)) {
		shutdown_helper_locked(false);
		return make_err(WV_ERR_HELPER_DOWN);
	}
	if (rsp_len < 4) return make_err(WV_ERR_INTERNAL);
	WebViewReply r;
	r.d0 = rd_u32_le(rsp);
	r.d1 = rsp_len >= 8 ? rd_u32_le(rsp + 4) : 0;
	return r;
}

WebViewReply WebViewBroker::mouse(uint16_t tab_id, uint16_t kind, uint16_t modifiers,
                                  int16_t x, int16_t y) {
	if (kind < WV_MOUSE_DOWN || kind > WV_MOUSE_RIGHT_CLICK) return make_err(WV_ERR_BAD_ARG);

	std::lock_guard<std::mutex> lk(mu_);
	if (!find_tab_locked(tab_id)) return make_err(WV_ERR_BAD_TAB);
	if (!session_.is_connected()) return make_err(WV_ERR_HELPER_DOWN);

	uint8_t req[20];
	wr_u32_le(req + 0, tab_id);
	wr_u32_le(req + 4, kind);
	wr_u32_le(req + 8, modifiers);
	wr_i32_le(req + 12, x);
	wr_i32_le(req + 16, y);
	uint32_t rsp_type = 0, rsp_len = 0;
	uint8_t rsp[16] = {};
	if (!send_req_recv_rsp_locked(WV_IPC_MOUSE, req, sizeof(req),
	                              rsp_type, rsp, sizeof(rsp), rsp_len, nullptr)) {
		shutdown_helper_locked(false);
		return make_err(WV_ERR_HELPER_DOWN);
	}
	if (rsp_len < 4) return make_err(WV_ERR_INTERNAL);
	WebViewReply r;
	r.d0 = rd_u32_le(rsp);
	r.d1 = rsp_len >= 8 ? rd_u32_le(rsp + 4) : 0;
	return r;
}

WebViewReply WebViewBroker::scroll(uint16_t tab_id, int16_t x, int16_t y, int16_t dx, int16_t dy) {
	std::lock_guard<std::mutex> lk(mu_);
	if (!find_tab_locked(tab_id)) return make_err(WV_ERR_BAD_TAB);
	if (!session_.is_connected()) return make_err(WV_ERR_HELPER_DOWN);

	uint8_t req[20];
	wr_u32_le(req + 0, tab_id);
	wr_i32_le(req + 4, x);
	wr_i32_le(req + 8, y);
	wr_i32_le(req + 12, dx);
	wr_i32_le(req + 16, dy);
	uint32_t rsp_type = 0, rsp_len = 0;
	uint8_t rsp[16] = {};
	if (!send_req_recv_rsp_locked(WV_IPC_SCROLL, req, sizeof(req),
	                              rsp_type, rsp, sizeof(rsp), rsp_len, nullptr)) {
		shutdown_helper_locked(false);
		return make_err(WV_ERR_HELPER_DOWN);
	}
	if (rsp_len < 4) return make_err(WV_ERR_INTERNAL);
	WebViewReply r;
	r.d0 = rd_u32_le(rsp);
	r.d1 = rsp_len >= 8 ? rd_u32_le(rsp + 4) : 0;
	return r;
}

WebViewReply WebViewBroker::key(uint16_t tab_id, uint16_t kind, uint16_t modifiers,
                                uint16_t vkey, uint16_t ch) {
	if (kind < WV_KEY_DOWN || kind > WV_KEY_AUTO) return make_err(WV_ERR_BAD_ARG);

	std::lock_guard<std::mutex> lk(mu_);
	if (!find_tab_locked(tab_id)) return make_err(WV_ERR_BAD_TAB);
	if (!session_.is_connected()) return make_err(WV_ERR_HELPER_DOWN);

	uint8_t req[20];
	wr_u32_le(req + 0, tab_id);
	wr_u32_le(req + 4, kind);
	wr_u32_le(req + 8, modifiers);
	wr_u32_le(req + 12, vkey);
	wr_u32_le(req + 16, ch);
	uint32_t rsp_type = 0, rsp_len = 0;
	uint8_t rsp[16] = {};
	if (!send_req_recv_rsp_locked(WV_IPC_KEY, req, sizeof(req),
	                              rsp_type, rsp, sizeof(rsp), rsp_len, nullptr)) {
		shutdown_helper_locked(false);
		return make_err(WV_ERR_HELPER_DOWN);
	}
	if (rsp_len < 4) return make_err(WV_ERR_INTERNAL);
	WebViewReply r;
	r.d0 = rd_u32_le(rsp);
	r.d1 = rsp_len >= 8 ? rd_u32_le(rsp + 4) : 0;
	return r;
}

WebViewReply WebViewBroker::get_state(uint16_t tab_id, uint8_t *out_buf, uint32_t out_cap,
                                      uint32_t *out_written) {
	if (out_written) *out_written = 0;
	std::lock_guard<std::mutex> lk(mu_);
	if (!find_tab_locked(tab_id)) return make_err(WV_ERR_BAD_TAB);
	if (!session_.is_connected()) return make_err(WV_ERR_HELPER_DOWN);

	uint8_t req[4];
	wr_u32_le(req, tab_id);
	std::vector<uint8_t> rsp(16u + NS_WEBVIEW_MAX_STATE_BYTES);
	uint32_t rsp_type = 0, rsp_len = 0;
	if (!send_req_recv_rsp_locked(WV_IPC_GET_STATE, req, sizeof(req),
	                              rsp_type, rsp.data(), static_cast<uint32_t>(rsp.size()),
	                              rsp_len, nullptr)) {
		shutdown_helper_locked(false);
		return make_err(WV_ERR_HELPER_DOWN);
	}
	if (rsp_len < 4) return make_err(WV_ERR_INTERNAL);
	uint32_t st = rd_u32_le(rsp.data());
	if (st != WV_OK) return make_err(st);
	if (rsp_len < 16) return make_err(WV_ERR_INTERNAL);

	uint32_t flags = rd_u32_le(rsp.data() + 4);
	uint32_t frame_seq = rd_u32_le(rsp.data() + 8);
	uint32_t json_len = rd_u32_le(rsp.data() + 12);
	if (json_len > NS_WEBVIEW_MAX_STATE_BYTES || static_cast<uint32_t>(16u + json_len) > rsp_len) {
		return make_err(WV_ERR_INTERNAL);
	}
	if (out_buf && out_cap > 0) {
		uint32_t n = std::min(json_len, out_cap);
		std::memcpy(out_buf, rsp.data() + 16, n);
		if (out_written) *out_written = n;
	} else if (out_written) {
		*out_written = 0;
	}

	/* Canonical WV_OP_GET_STATE reply: d0=WV_OK, d1=0 (bridge sets written), d2=frame_seq, d3=flags. */
	WebViewReply r;
	r.d0 = WV_OK;
	r.d1 = 0;
	r.d2 = frame_seq;
	r.d3 = flags;
	return r;
}

WebViewReply WebViewBroker::acquire_frame(uint16_t tab_id, uint32_t dst_rowbytes,
                                          uint16_t dst_w, uint16_t dst_h,
                                          uint32_t last_seen_seq,
                                          const WebViewGuestChunk *chunks,
                                          size_t chunk_count) {
	if (dst_w == 0 || dst_h == 0 || dst_rowbytes < static_cast<uint32_t>(dst_w) * 4u) {
		return make_err(WV_ERR_BAD_ARG);
	}

	std::lock_guard<std::mutex> lk(mu_);
	TabSlot *slot = find_tab_locked(tab_id);
	if (!slot) return make_err(WV_ERR_BAD_TAB);
	if (!slot->shm_map || slot->shm_size < sizeof(WebViewShmHeader)) {
		return make_err(WV_ERR_INTERNAL);
	}

	const WebViewShmHeader *hdr = static_cast<const WebViewShmHeader *>(slot->shm_map);
	if (__atomic_load_n(&hdr->magic, __ATOMIC_ACQUIRE) != NS_WEBVIEW_WIRE_MAGIC) {
		return make_err(WV_ERR_INTERNAL);
	}

	uint32_t src_w = __atomic_load_n(&hdr->width, __ATOMIC_ACQUIRE);
	uint32_t src_h = __atomic_load_n(&hdr->height, __ATOMIC_ACQUIRE);
	uint32_t src_rowbytes = __atomic_load_n(&hdr->rowbytes, __ATOMIC_ACQUIRE);
	uint32_t buf_bytes = __atomic_load_n(&hdr->buf_bytes, __ATOMIC_ACQUIRE);
	if (!valid_dims(src_w, src_h) || src_w != slot->width || src_h != slot->height ||
	    src_rowbytes < src_w * 4u ||
	    static_cast<uint64_t>(src_rowbytes) * src_h > buf_bytes ||
	    sizeof(WebViewShmHeader) + static_cast<uint64_t>(buf_bytes) * 2u > slot->shm_size) {
		return make_err(WV_ERR_INTERNAL);
	}

	for (int attempt = 0; attempt < 2; ++attempt) {
		uint32_t s1 = __atomic_load_n(&hdr->seq, __ATOMIC_ACQUIRE);
		if (s1 == 0 || s1 == last_seen_seq) {
			/* Canonical WV_OP_ACQUIRE_FRAME reply: d0=WV_OK, d1=updated(0), d2=seq, d3=0. */
			WebViewReply r;
			r.d0 = WV_OK;
			r.d1 = 0u;
			r.d2 = s1;
			r.d3 = 0u;
			return r;
		}

		uint32_t idx = __atomic_load_n(&hdr->active_idx, __ATOMIC_ACQUIRE) & 1u;
		const uint8_t *src_bgra = static_cast<const uint8_t *>(slot->shm_map) +
		                          sizeof(WebViewShmHeader) +
		                          static_cast<size_t>(idx) * buf_bytes;
		uint32_t copy_w = std::min(src_w, static_cast<uint32_t>(dst_w));
		uint32_t copy_h = std::min(src_h, static_cast<uint32_t>(dst_h));

		uint32_t rc = map_scatter_status(
		    ns_shm_scatter_bgra_to_beargb(src_bgra, src_rowbytes, copy_w, copy_h,
		                                  dst_rowbytes, chunks, chunk_count));
		if (rc != WV_OK) return make_err(rc);

		uint32_t s2 = __atomic_load_n(&hdr->seq, __ATOMIC_ACQUIRE);
		if (s2 == s1 || (s2 - s1) < 2u) {
			/* Canonical WV_OP_ACQUIRE_FRAME reply: d0=WV_OK, d1=updated(1), d2=seq, d3=bytes_written. */
			WebViewReply r;
			r.d0 = WV_OK;
			r.d1 = 1u;
			r.d2 = s1;
			r.d3 = copy_w * copy_h * 4u;
			return r;
		}
	}

	/* Torn retry exhausted: never report updated=1 on a potentially torn buffer. */
	WebViewReply r;
	r.d0 = WV_OK;
	r.d1 = 0u;
	r.d2 = last_seen_seq;
	r.d3 = 0u;
	return r;
}
