/*
 * webview_broker_test.cpp - End-to-end tests for WebViewBroker + sheepstation-web-helper.
 *
 * Spawns the real WKWebView helper with NS_WEBVIEW_ALLOW_LOOPBACK=1, serves a
 * local HTML5 page (animated canvas with known color quadrants, <input>, <button>,
 * <a href>), and verifies scheme blocking, canonical WV_OP_* reply register order,
 * JSON state, SHM frame delivery with exact big-endian k32ARGBPixelFormat ([A,R,G,B])
 * byte order across split chunks (including mid-row and mid-pixel boundaries),
 * synthetic input/scroll/hover, resize, mute toggle, close_tab, guest restart reset,
 * and zero orphan helpers.
 */
#include "webview_broker.h"

#include <arpa/inet.h>
#include <atomic>
#include <cassert>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <netinet/in.h>
#include <spawn.h>
#include <sstream>
#include <string>
#include <sys/socket.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

#if defined(__APPLE__)
#include <crt_externs.h>
#endif

namespace {

#define WV_CHECK(cond, msg)                                                      \
	do {                                                                         \
		if (!(cond)) {                                                           \
			std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg); \
			return 1;                                                            \
		}                                                                        \
	} while (0)

class LocalHttpServer {
public:
	explicit LocalHttpServer(std::string html) : html_(std::move(html)) {}
	~LocalHttpServer() { stop(); }

	bool start() {
		listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
		if (listen_fd_ < 0) return false;
		int yes = 1;
		::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

		struct sockaddr_in addr {};
		addr.sin_family = AF_INET;
		addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		addr.sin_port = 0;
		if (::bind(listen_fd_, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) != 0) {
			::close(listen_fd_);
			listen_fd_ = -1;
			return false;
		}
		socklen_t alen = sizeof(addr);
		if (::getsockname(listen_fd_, reinterpret_cast<struct sockaddr *>(&addr), &alen) != 0) {
			::close(listen_fd_);
			listen_fd_ = -1;
			return false;
		}
		port_ = ntohs(addr.sin_port);
		if (::listen(listen_fd_, 8) != 0) {
			::close(listen_fd_);
			listen_fd_ = -1;
			return false;
		}
		running_.store(true);
		thread_ = std::thread([this]() { loop(); });
		return true;
	}

	void stop() {
		if (running_.exchange(false)) {
			if (listen_fd_ >= 0) {
				::shutdown(listen_fd_, SHUT_RDWR);
				::close(listen_fd_);
				listen_fd_ = -1;
			}
			if (thread_.joinable()) thread_.join();
		}
	}

	int port() const { return port_; }

private:
	void loop() {
		while (running_.load()) {
			struct sockaddr_in cli {};
			socklen_t clen = sizeof(cli);
			int cfd = ::accept(listen_fd_, reinterpret_cast<struct sockaddr *>(&cli), &clen);
			if (cfd < 0) {
				if (!running_.load()) break;
				continue;
			}
			char buf[2048];
			ssize_t n = ::recv(cfd, buf, sizeof(buf) - 1, 0);
			if (n > 0) {
				std::ostringstream hdr;
				hdr << "HTTP/1.1 200 OK\r\n"
				    << "Content-Type: text/html; charset=utf-8\r\n"
				    << "Content-Length: " << html_.size() << "\r\n"
				    << "Connection: close\r\n\r\n";
				std::string h = hdr.str();
				(void)::send(cfd, h.data(), h.size(), 0);
				(void)::send(cfd, html_.data(), html_.size(), 0);
			}
			::close(cfd);
		}
	}

	std::string html_;
	int listen_fd_ = -1;
	int port_ = 0;
	std::atomic<bool> running_{false};
	std::thread thread_;
};

std::string get_state_json(WebViewBroker &broker, uint16_t tab_id, uint32_t &out_flags, uint32_t &out_seq) {
	uint8_t buf[NS_WEBVIEW_MAX_STATE_BYTES];
	uint32_t written = 0;
	WebViewReply r = broker.get_state(tab_id, buf, sizeof(buf), &written);
	if (r.d0 != WV_OK) return "";
	/* Canonical WV_OP_GET_STATE register order: d1=0, d2=frame_seq, d3=flags. */
	assert(r.d1 == 0u);
	out_seq = r.d2;
	out_flags = r.d3;
	return std::string(reinterpret_cast<const char *>(buf), written);
}

bool wait_for_pid_gone(pid_t pid, int timeout_ms) {
	if (pid <= 0) return true;
	auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
	while (std::chrono::steady_clock::now() < deadline) {
		if (::kill(pid, 0) != 0 && errno == ESRCH) return true;
		::usleep(20000);
	}
	return (::kill(pid, 0) != 0 && errno == ESRCH);
}

int count_helper_pids() {
	FILE *fp = ::popen("/bin/ps -axo pid=,comm=", "r");
	if (!fp) return -1;
	int count = 0;
	char line[512];
	while (std::fgets(line, sizeof(line), fp)) {
		if (std::strstr(line, "sheepstation-web-helper") != nullptr) {
			count++;
		}
	}
	::pclose(fp);
	return count;
}

bool wait_for_state_contains(WebViewBroker &broker, uint16_t tab_id, const char *needle, int timeout_ms,
                             std::string &last_state, uint32_t &last_flags) {
	auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
	while (std::chrono::steady_clock::now() < deadline) {
		uint32_t seq = 0;
		last_state = get_state_json(broker, tab_id, last_flags, seq);
		if (last_state.find(needle) != std::string::npos) return true;
		::usleep(50000);
	}
	return false;
}

bool wait_for_frame(WebViewBroker &broker, uint16_t tab_id, uint16_t w, uint16_t h,
                    uint32_t after_seq, uint32_t &out_seq, uint32_t &out_bytes,
                    std::vector<uint8_t> &out_argb, int timeout_ms) {
	const uint32_t rowbytes = static_cast<uint32_t>(w) * 4u;
	const uint32_t total = rowbytes * h;
	out_argb.assign(total, 0);

	/* Intentionally split across 3 non-aligned chunks (mid-row & mid-pixel!). */
	uint32_t split1 = rowbytes * (h / 3u) + 17u;          /* mid-row, +1 byte into pixel */
	uint32_t split2 = rowbytes * ((2u * h) / 3u) + 103u;  /* mid-row, +3 bytes into pixel */
	WebViewGuestChunk chunks[3] = {
		{out_argb.data(), 0, split1},
		{out_argb.data() + split1, split1, split2 - split1},
		{out_argb.data() + split2, split2, total - split2},
	};

	auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
	while (std::chrono::steady_clock::now() < deadline) {
		/* Canonical WV_OP_ACQUIRE_FRAME reply: d0=WV_OK, d1=updated, d2=seq, d3=bytes_written. */
		WebViewReply r = broker.acquire_frame(tab_id, rowbytes, w, h, after_seq, chunks, 3);
		if (r.d0 == WV_OK && r.d1 == 1u && r.d2 > after_seq) {
			out_seq = r.d2;
			out_bytes = r.d3;
			return true;
		}
		::usleep(40000);
	}
	return false;
}

bool send_click(WebViewBroker &broker, uint16_t tab_id, int16_t x, int16_t y) {
	WebViewReply r1 = broker.mouse(tab_id, WV_MOUSE_DOWN, 0, x, y);
	::usleep(20000);
	WebViewReply r2 = broker.mouse(tab_id, WV_MOUSE_UP, 0, x, y);
	return r1.d0 == WV_OK && r2.d0 == WV_OK;
}

bool send_char(WebViewBroker &broker, uint16_t tab_id, uint16_t vkey, uint16_t ch) {
	WebViewReply r1 = broker.key(tab_id, WV_KEY_DOWN, 0, vkey, ch);
	::usleep(10000);
	WebViewReply r2 = broker.key(tab_id, WV_KEY_UP, 0, vkey, ch);
	return r1.d0 == WV_OK && r2.d0 == WV_OK;
}

int run_helper_delete_profile(const std::string &helper_bin, const std::string &profile_id) {
	if (helper_bin.empty()) return -1;
	std::string bin_copy = helper_bin;
	std::string id_copy = profile_id;
	char arg0[] = "sheepstation-web-helper";
	char arg1[] = "--delete-profile-id";
	char *argv[] = {arg0, arg1, &id_copy[0], nullptr};
#if defined(__APPLE__)
	char **envp = *_NSGetEnviron();
#else
	extern char **environ;
	char **envp = environ;
#endif
	pid_t child = -1;
	int sp_rc = ::posix_spawn(&child, bin_copy.c_str(), nullptr, nullptr, argv, envp);
	if (sp_rc != 0 || child <= 0) return -1;
	int status = 0;
	while (::waitpid(child, &status, 0) < 0) {
		if (errno != EINTR) return -1;
	}
	if (!WIFEXITED(status)) return -1;
	return WEXITSTATUS(status);
}

} // namespace

int main() {
	::signal(SIGPIPE, SIG_IGN);

	const char *helper_env = std::getenv("NS_WEBVIEW_HELPER_BIN");
	std::string resolved_helper_bin;
	if (helper_env && *helper_env) {
		resolved_helper_bin = helper_env;
	} else {
		std::string exe_dir = ns_host_executable_dir();
		if (!exe_dir.empty()) {
			std::string sibling = exe_dir + "/sheepstation-web-helper";
			if (::access(sibling.c_str(), X_OK) == 0) {
				resolved_helper_bin = sibling;
			}
		}
		if (resolved_helper_bin.empty() && ::access("build/webview/sheepstation-web-helper", X_OK) == 0) {
			resolved_helper_bin = "build/webview/sheepstation-web-helper";
		}
	}
	std::printf("[test] helper_bin=%s\n",
	            resolved_helper_bin.empty() ? "(unresolved)" : resolved_helper_bin.c_str());

	/* 0. Env parser parity with WP 1A. */
	WV_CHECK(!wv_parse_allow_loopback_str(nullptr), "env null");
	WV_CHECK(!wv_parse_allow_loopback_str(""), "env empty");
	WV_CHECK(!wv_parse_allow_loopback_str("0"), "env 0");
	WV_CHECK(!wv_parse_allow_loopback_str("weird"), "env weird");
	WV_CHECK(wv_parse_allow_loopback_str("1"), "env 1");
	WV_CHECK(wv_parse_allow_loopback_str("true"), "env true");
	WV_CHECK(wv_parse_allow_loopback_str("YES"), "env YES");

	/* 0b. Profile ID validation and fail-closed effective resolution. */
	{
		WV_CHECK(wv_validate_profile_id("default"), "profile default valid");
		WV_CHECK(wv_validate_profile_id("vm_1-a.b"), "profile vm_1-a.b valid");
		WV_CHECK(wv_validate_profile_id(std::string(64, 'a')), "profile 64-char valid");
		WV_CHECK(!wv_validate_profile_id(""), "profile empty invalid");
		WV_CHECK(!wv_validate_profile_id("."), "profile dot invalid");
		WV_CHECK(!wv_validate_profile_id(".."), "profile dotdot invalid");
		WV_CHECK(!wv_validate_profile_id("a/b"), "profile slash invalid");
		WV_CHECK(!wv_validate_profile_id("a b"), "profile space invalid");
		WV_CHECK(!wv_validate_profile_id(std::string(65, 'a')), "profile 65-char invalid");
		WV_CHECK(!wv_validate_profile_id("abc\n"), "profile newline invalid");
		WV_CHECK(!wv_validate_profile_id(std::string("abc\x01", 4)), "profile ctrl invalid");

		WebViewBrokerConfig bad_cfg;
		bad_cfg.profile_id = "../escape";
		WebViewBroker bad_broker(bad_cfg);
		WV_CHECK(bad_broker.profile_id_effective().empty(), "invalid cfg profile fails closed to ephemeral");

		WebViewBrokerConfig good_cfg;
		good_cfg.profile_id = "vm_1-a.b";
		good_cfg.profile_id_fallback = []() { return std::string("from-pref"); };
		WebViewBroker good_broker(good_cfg);
		WV_CHECK(good_broker.profile_id_effective() == "vm_1-a.b", "valid cfg profile preserved");

		/* Verify precedence: cfg.profile_id > NS_WEBVIEW_PROFILE_ID > profile_id_fallback. */
		{
			struct EnvSave {
				bool had = false;
				std::string prev;
				EnvSave() {
					const char *v = std::getenv("NS_WEBVIEW_PROFILE_ID");
					if (v) { had = true; prev = v; }
				}
				~EnvSave() {
					if (had) ::setenv("NS_WEBVIEW_PROFILE_ID", prev.c_str(), 1);
					else ::unsetenv("NS_WEBVIEW_PROFILE_ID");
				}
			} env_save;

			::setenv("NS_WEBVIEW_PROFILE_ID", "from-env", 1);
			WV_CHECK(good_broker.profile_id_effective() == "vm_1-a.b", "cfg overrides env and pref");

			WebViewBrokerConfig env_or_pref_cfg;
			env_or_pref_cfg.profile_id_fallback = []() { return std::string("from-pref"); };
			WebViewBroker env_or_pref_broker(env_or_pref_cfg);
			WV_CHECK(env_or_pref_broker.profile_id_effective() == "from-env", "env overrides pref");

			::setenv("NS_WEBVIEW_PROFILE_ID", "../escape", 1);
			WV_CHECK(env_or_pref_broker.profile_id_effective().empty(),
			         "invalid non-empty env fails closed even with valid pref fallback");

			::setenv("NS_WEBVIEW_PROFILE_ID", "", 1);
			WV_CHECK(env_or_pref_broker.profile_id_effective().empty(),
			         "explicit empty env overrides valid pref fallback to ephemeral");

			::unsetenv("NS_WEBVIEW_PROFILE_ID");
			WV_CHECK(env_or_pref_broker.profile_id_effective() == "from-pref", "pref fallback used when cfg/env unset");
		}
		std::printf("[test] PASS: wv_validate_profile_id + fail-closed profile_id_effective + precedence\n");
	}

	/* 1. Strict scheme + loopback (incl. non-canonical IPv4) + malformed authority blocking. */
	{
		WebViewBroker strict_broker;
		const char *blocked[] = {
			"file:///etc/passwd",
			"javascript:alert(1)",
			"data:text/html,<h1>hi</h1>",
			"http://127.0.0.1:8080/",
			"http://localhost/",
			"http://[::1]:8080/",
			"http://user:pass@127.0.0.1/",
			"http://2130706433/",
			"http://0x7f000001/",
			"http://127.1/",
			"http://0177.0.0.1/",
			"http://0/",
			"ftp://example.com/",
		};
		for (const char *u : blocked) {
			WebViewReply r = strict_broker.open_tab(640, 480, u, static_cast<uint32_t>(std::strlen(u)));
			if (r.d0 != WV_ERR_BLOCKED_SCHEME) {
				std::fprintf(stderr, "FAIL: expected WV_ERR_BLOCKED_SCHEME for %s, got %u\n", u, r.d0);
				return 1;
			}
		}
		const char *bad_arg[] = {
			"http://example.com/ bad",
			"http://[::1]junk/",
			"http://example.com:99999/",
			"http://example.com:abc/",
			"http://example.com:0/",
		};
		for (const char *u : bad_arg) {
			WebViewReply r = strict_broker.open_tab(640, 480, u, static_cast<uint32_t>(std::strlen(u)));
			if (r.d0 != WV_ERR_BAD_ARG) {
				std::fprintf(stderr, "FAIL: expected WV_ERR_BAD_ARG for %s, got %u\n", u, r.d0);
				return 1;
			}
		}
		/* Subframe validator allows about:srcdoc, blocks data:/file:/javascript:/loopback. */
		const char *srcdoc = "about:srcdoc";
		WV_CHECK(wv_validate_subframe_url(reinterpret_cast<const uint8_t *>(srcdoc),
		                                  static_cast<uint32_t>(std::strlen(srcdoc)), false) == WV_OK,
		         "subframe allows about:srcdoc");
		const char *sf_blocked[] = {"file:///etc/passwd", "javascript:alert(1)", "data:text/html,hi", "http://127.0.0.1/"};
		for (const char *u : sf_blocked) {
			WV_CHECK(wv_validate_subframe_url(reinterpret_cast<const uint8_t *>(u),
			                                  static_cast<uint32_t>(std::strlen(u)), false) == WV_ERR_BLOCKED_SCHEME,
			         "subframe blocks disallowed scheme/loopback");
		}
		WV_CHECK(!strict_broker.has_active_tabs(), "blocked URLs must not open tabs");
		WV_CHECK(strict_broker.helper_pid_for_test() == -1, "blocked URLs must not spawn helper");
		std::printf("[test] PASS: strict scheme + non-canonical loopback + authority + subframe allowlist\n");
	}

	/* 2. Start local HTML5 test page (top 200px solid pure RED #ff0000 canvas,
	 *    button, link, input, tall scrollable body, plus disallowed iframes). */
	std::string html = R"(<!doctype html>
<html>
<head>
<meta charset="utf-8">
<title>WP1B Test</title>
<style>
  * { box-sizing: border-box; margin: 0; padding: 0; }
  body { width: 640px; height: 2400px; background: #0000ff; font: 14px sans-serif; }
  #cvs { display: block; width: 640px; height: 200px; }
  #bar { width: 640px; height: 120px; background: #ffffff; padding: 10px; }
  #btn { position: absolute; left: 20px; top: 210px; width: 120px; height: 40px; cursor: pointer; }
  #lnk { position: absolute; left: 160px; top: 210px; width: 120px; height: 40px; line-height: 40px; text-align: center; background: #eee; color: #00f; cursor: pointer; }
  #txt { position: absolute; left: 300px; top: 210px; width: 200px; height: 40px; cursor: text; }
</style>
</head>
<body>
<canvas id="cvs" width="640" height="200"></canvas>
<div id="bar">
  <button id="btn" type="button">Btn</button>
  <a id="lnk" href="https://example.com/target">Link</a>
  <input id="txt" type="text">
</div>
<iframe src="data:text/html,<h1>blocked</h1>" width="1" height="1"></iframe>
<iframe src="file:///etc/passwd" width="1" height="1"></iframe>
<script>
  const cvs = document.getElementById('cvs');
  const ctx = cvs.getContext('2d');
  let tick = 0;
  function paint() {
    ctx.fillStyle = '#ff0000';
    ctx.fillRect(0, 0, 640, 200);
    ctx.fillStyle = '#00ff00';
    ctx.fillRect(580, (tick * 10) % 160, 40, 30);
    tick++;
  }
  paint();
  setInterval(paint, 100);

  let clicks = 0;
  function setTitle(s) { document.title = s; }
  document.getElementById('btn').addEventListener('click', () => {
    clicks++;
    setTitle('clicked=' + clicks);
  });
  document.getElementById('txt').addEventListener('input', (e) => {
    setTitle('typed=' + e.target.value);
  });
  document.getElementById('txt').addEventListener('keydown', (e) => {
    if (e.key === 'Enter') {
      setTitle('enter=' + e.target.value);
    }
  });
  window.addEventListener('scroll', () => {
    setTitle('scroll=' + Math.round(window.scrollY));
  });
</script>
</body>
</html>)";

	LocalHttpServer server(html);
	WV_CHECK(server.start(), "local HTTP server start");
	std::string url = "http://127.0.0.1:" + std::to_string(server.port()) + "/";

	int baseline_helpers = count_helper_pids();
	pid_t first_helper_pid = -1;

	{
		WebViewBrokerConfig cfg;
		cfg.allow_loopback = true;
		if (!resolved_helper_bin.empty()) cfg.helper_bin_path = resolved_helper_bin;
		WebViewBroker broker(cfg);

		/* Open tab: canonical reply d0=WV_OK, d1=tab_id, d2=0, d3=0. */
		WebViewReply open_r = broker.open_tab(640, 480, url.c_str(), static_cast<uint32_t>(url.size()));
		WV_CHECK(open_r.d0 == WV_OK && open_r.d1 != 0 && open_r.d2 == 0 && open_r.d3 == 0,
		         "open_tab canonical reply");
		uint16_t tab_id = static_cast<uint16_t>(open_r.d1);
		WV_CHECK(broker.has_active_tabs(), "has_active_tabs true");
		first_helper_pid = broker.helper_pid_for_test();
		WV_CHECK(first_helper_pid > 0, "helper spawned");

		/* Verify helper-side scheme rejection on navigate. */
		const char *bad_js = "javascript:alert(2)";
		WebViewReply bad_nav = broker.navigate(tab_id, bad_js, static_cast<uint32_t>(std::strlen(bad_js)));
		WV_CHECK(bad_nav.d0 == WV_ERR_BLOCKED_SCHEME, "navigate blocks javascript:");

		/* Wait for initial page load & title. */
		std::string state;
		uint32_t flags = 0;
		WV_CHECK(wait_for_state_contains(broker, tab_id, "WP1B Test", 10000, state, flags),
		         "initial page title loaded");
		WV_CHECK(state.find("\"w\":640") != std::string::npos &&
		         state.find("\"h\":480") != std::string::npos, "state JSON dims");
		std::printf("[test] PASS: open_tab + initial state: %s\n", state.c_str());

		/* Verify real SHM frame delivery + split-chunk BE k32ARGBPixelFormat byte order. */
		std::vector<uint8_t> argb;
		uint32_t seq1 = 0, bytes1 = 0;
		size_t red_off = (100u * 640u + 100u) * 4u;
		size_t blue_off = (400u * 640u + 100u) * 4u;
		auto paint_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		while (std::chrono::steady_clock::now() < paint_deadline) {
			uint32_t next_seq = 0, next_bytes = 0;
			if (!wait_for_frame(broker, tab_id, 640, 480, seq1, next_seq, next_bytes, argb, 2000)) continue;
			seq1 = next_seq;
			bytes1 = next_bytes;
			if (argb[red_off + 0] == 255 && argb[red_off + 1] >= 245 &&
			    argb[red_off + 2] <= 10 && argb[red_off + 3] <= 10) {
				break;
			}
		}
		WV_CHECK(seq1 > 0 && bytes1 == 640u * 480u * 4u, "first SHM frame canonical bytes_written");
		uint8_t a = argb[red_off + 0], r = argb[red_off + 1], g = argb[red_off + 2], b = argb[red_off + 3];
		std::printf("[test] frame seq=%u bytes=%u red_px=[A=%u,R=%u,G=%u,B=%u]\n", seq1, bytes1, a, r, g, b);
		WV_CHECK(a == 255 && r >= 245 && g <= 10 && b <= 10, "BE ARGB32 red pixel byte order");

		uint8_t ba = argb[blue_off + 0], br = argb[blue_off + 1], bg = argb[blue_off + 2], bb = argb[blue_off + 3];
		std::printf("[test] frame seq=%u blue_px=[A=%u,R=%u,G=%u,B=%u]\n", seq1, ba, br, bg, bb);
		WV_CHECK(ba == 255 && br <= 10 && bg <= 10 && bb >= 245, "BE ARGB32 blue pixel byte order");

		/* Re-acquiring with same seq returns d1=0 (updated=0), d2=seq, d3=0. */
		WebViewGuestChunk one_chunk{argb.data(), 0, static_cast<uint32_t>(argb.size())};
		WebViewReply same_r = broker.acquire_frame(tab_id, 640u * 4u, 640, 480, seq1, &one_chunk, 1);
		WV_CHECK(same_r.d0 == WV_OK && same_r.d1 == 0 && same_r.d2 == seq1 && same_r.d3 == 0,
		         "unchanged seq canonical reply");

		/* Missing coverage in chunk list must fail with WV_ERR_FORBIDDEN_MEM. */
		WebViewGuestChunk short_chunk{argb.data(), 0, static_cast<uint32_t>(argb.size() - 4u)};
		WebViewReply gap_r = broker.acquire_frame(tab_id, 640u * 4u, 640, 480, 0, &short_chunk, 1);
		WV_CHECK(gap_r.d0 == WV_ERR_FORBIDDEN_MEM, "short chunk returns WV_ERR_FORBIDDEN_MEM");
		std::printf("[test] PASS: SHM frame delivery + canonical replies + BE ARGB32 + coverage guard\n");

		/* Synthetic click on #btn (center ~80, 230). */
		WV_CHECK(send_click(broker, tab_id, 80, 230), "click button IPC");
		WV_CHECK(wait_for_state_contains(broker, tab_id, "clicked=1", 5000, state, flags),
		         "button click reflected in DOM title");
		std::printf("[test] PASS: synthetic click (%s)\n", state.c_str());

		/* Hover over #lnk (center ~220, 230) -> hand cursor + hover href. */
		WV_CHECK(broker.mouse(tab_id, WV_MOUSE_MOVE, 0, 220, 230).d0 == WV_OK, "hover link IPC");
		WV_CHECK(wait_for_state_contains(broker, tab_id, "example.com/target", 5000, state, flags),
		         "hover href reported");
		uint32_t cur = (flags >> WV_ST_CURSOR_SHIFT) & WV_ST_CURSOR_MASK;
		WV_CHECK(cur == WV_CURSOR_HAND, "hover link cursor is HAND");
		std::printf("[test] PASS: hover link cursor=HAND (%s)\n", state.c_str());

		/* Hover over #txt (center ~400, 230) -> ibeam cursor. */
		WV_CHECK(broker.mouse(tab_id, WV_MOUSE_MOVE, 0, 400, 230).d0 == WV_OK, "hover input IPC");
		auto cur_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		while (std::chrono::steady_clock::now() < cur_deadline) {
			uint32_t seq = 0;
			state = get_state_json(broker, tab_id, flags, seq);
			if (((flags >> WV_ST_CURSOR_SHIFT) & WV_ST_CURSOR_MASK) == WV_CURSOR_IBEAM) break;
			::usleep(40000);
		}
		cur = (flags >> WV_ST_CURSOR_SHIFT) & WV_ST_CURSOR_MASK;
		WV_CHECK(cur == WV_CURSOR_IBEAM, "hover input cursor is IBEAM");
		std::printf("[test] PASS: hover input cursor=IBEAM\n");

		/* Click #txt and type "hi" + Return. */
		WV_CHECK(send_click(broker, tab_id, 400, 230), "focus input click");
		WV_CHECK(send_char(broker, tab_id, 0x04, 'h'), "type h");
		WV_CHECK(send_char(broker, tab_id, 0x22, 'i'), "type i");
		WV_CHECK(wait_for_state_contains(broker, tab_id, "typed=hi", 5000, state, flags),
		         "typed text reflected in input");
		WV_CHECK(send_char(broker, tab_id, 0x24, '\r'), "press return");
		WV_CHECK(wait_for_state_contains(broker, tab_id, "enter=hi", 5000, state, flags),
		         "return key reflected in input");
		std::printf("[test] PASS: synthetic typing + Return (%s)\n", state.c_str());

		/* Scroll down. */
		WV_CHECK(broker.scroll(tab_id, 300, 300, 0, -250).d0 == WV_OK, "scroll IPC");
		WV_CHECK(wait_for_state_contains(broker, tab_id, "scroll=", 5000, state, flags),
		         "scroll reflected in window.scrollY");
		std::printf("[test] PASS: synthetic scroll (%s)\n", state.c_str());

		/* Mute toggle. */
		WebViewReply mute1 = broker.nav_action(tab_id, WV_NAV_MUTE_TOGGLE);
		WV_CHECK(mute1.d0 == WV_OK && (mute1.d1 & WV_ST_MUTED) != 0, "mute enabled");
		WebViewReply mute2 = broker.nav_action(tab_id, WV_NAV_MUTE_TOGGLE);
		WV_CHECK(mute2.d0 == WV_OK && (mute2.d1 & WV_ST_MUTED) == 0, "mute disabled");
		std::printf("[test] PASS: mute toggle\n");

		/* Resize tab and verify new SHM dimensions & frame. */
		WebViewReply rsz = broker.resize(tab_id, 480, 320);
		WV_CHECK(rsz.d0 == WV_OK && rsz.d2 == 480 && rsz.d3 == 320, "resize ok");
		std::vector<uint8_t> argb2;
		uint32_t seq2 = 0, bytes2 = 0;
		WV_CHECK(wait_for_frame(broker, tab_id, 480, 320, 0, seq2, bytes2, argb2, 10000),
		         "frame after resize");
		WV_CHECK(bytes2 == 480u * 320u * 4u, "resize bytes_written");
		std::printf("[test] PASS: resize 480x320 seq=%u bytes=%u\n", seq2, bytes2);

		/* Close tab: closing the last active tab must immediately reap helper. */
		WV_CHECK(broker.close_tab(tab_id).d0 == WV_OK, "close_tab ok");
		WV_CHECK(!broker.has_active_tabs(), "has_active_tabs false after close");
		WV_CHECK(broker.helper_pid_for_test() == -1, "helper_pid cleared immediately on last close_tab");
		WV_CHECK(wait_for_pid_gone(first_helper_pid, 3000), "helper exited immediately on last close_tab");
		WV_CHECK(broker.close_tab(tab_id).d0 == WV_ERR_BAD_TAB, "double close returns BAD_TAB");
		std::printf("[test] PASS: close_tab immediately reaped helper pid=%d\n", static_cast<int>(first_helper_pid));

		/* Re-open a tab (lazily respawns helper), open a second tab, verify closing one keeps helper alive,
		 * then test warm-restart reset tears down helper cleanly. */
		WebViewReply open2 = broker.open_tab(320, 240, url.c_str(), static_cast<uint32_t>(url.size()));
		WV_CHECK(open2.d0 == WV_OK, "second open_tab ok");
		pid_t second_pid = broker.helper_pid_for_test();
		WV_CHECK(second_pid > 0 && second_pid != first_helper_pid, "re-opened tab spawned new helper");
		WebViewReply open3 = broker.open_tab(320, 240, url.c_str(), static_cast<uint32_t>(url.size()));
		WV_CHECK(open3.d0 == WV_OK, "third open_tab ok");
		WV_CHECK(broker.close_tab(static_cast<uint16_t>(open2.d1)).d0 == WV_OK, "close first of two tabs");
		WV_CHECK(broker.helper_pid_for_test() == second_pid, "helper stays alive while another tab is open");
		WV_CHECK(broker.has_active_tabs(), "has_active_tabs still true with one remaining tab");
		broker.reset_on_guest_restart();
		WV_CHECK(!broker.has_active_tabs(), "no active tabs after reset");
		WV_CHECK(broker.helper_pid_for_test() == -1, "helper cleared after reset");
		WV_CHECK(wait_for_pid_gone(second_pid, 3000), "helper exited after reset");
		std::printf("[test] PASS: lazy respawn + multi-tab close + reset_on_guest_restart reaped helper pid=%d\n",
		            static_cast<int>(second_pid));

		/* Regression: keep Tab 1 open and open/close 12 additional tabs in a row;
		 * every returned tab_id must be reused within [1..NS_WEBVIEW_MAX_TABS]. */
		WebViewReply keep_open = broker.open_tab(320, 240, url.c_str(), static_cast<uint32_t>(url.size()));
		WV_CHECK(keep_open.d0 == WV_OK && keep_open.d1 >= 1 && keep_open.d1 <= NS_WEBVIEW_MAX_TABS,
		         "tab reuse anchor tab_id in [1..NS_WEBVIEW_MAX_TABS]");
		uint16_t anchor_id = static_cast<uint16_t>(keep_open.d1);
		pid_t reuse_pid = broker.helper_pid_for_test();
		WV_CHECK(reuse_pid > 0, "tab reuse helper running");
		for (int iter = 0; iter < 12; ++iter) {
			WebViewReply extra = broker.open_tab(320, 240, url.c_str(), static_cast<uint32_t>(url.size()));
			WV_CHECK(extra.d0 == WV_OK && extra.d1 >= 1 && extra.d1 <= NS_WEBVIEW_MAX_TABS &&
			         extra.d1 != anchor_id,
			         "reused tab_id in [1..NS_WEBVIEW_MAX_TABS] and distinct from anchor");
			uint16_t extra_id = static_cast<uint16_t>(extra.d1);
			uint32_t st_flags = 0, st_seq = 0;
			std::string st_json = get_state_json(broker, extra_id, st_flags, st_seq);
			WV_CHECK(!st_json.empty() && st_json.find("\"w\":320") != std::string::npos,
			         "reused tab get_state succeeds");
			WV_CHECK(broker.close_tab(extra_id).d0 == WV_OK, "reused tab close_tab succeeds");
		}
		WV_CHECK(broker.close_tab(anchor_id).d0 == WV_OK, "anchor tab close_tab succeeds");
		WV_CHECK(broker.helper_pid_for_test() == -1, "tab reuse helper cleared after anchor close");
		WV_CHECK(wait_for_pid_gone(reuse_pid, 3000), "tab reuse helper exited after anchor close");
		std::printf("[test] PASS: tabId reuse across 12 open/close cycles within [1..%u]\n",
		            static_cast<unsigned>(NS_WEBVIEW_MAX_TABS));
	}

	/* 3. End-to-end cookie persistence: ephemeral (default) vs opt-in persistent profile. */
	{
		std::string cookie_html = R"(<!doctype html>
<html>
<head><meta charset="utf-8"><title>init</title></head>
<body>
<script>
  const q = window.location.search || '';
  if (q.indexOf('setcookie=1') !== -1) {
    document.cookie = 'ss_test=persist123; max-age=3600; path=/; SameSite=Lax';
    document.title = 'set:' + document.cookie;
  } else if (q.indexOf('readcookie=1') !== -1) {
    document.title = 'read:' + document.cookie;
  } else {
    document.title = 'other:' + document.cookie;
  }
</script>
</body>
</html>)";
		LocalHttpServer cookie_srv(cookie_html);
		WV_CHECK(cookie_srv.start(), "cookie HTTP server start");
		std::string set_url = "http://127.0.0.1:" + std::to_string(cookie_srv.port()) + "/?setcookie=1";
		std::string read_url = "http://127.0.0.1:" + std::to_string(cookie_srv.port()) + "/?readcookie=1";
		std::string helper_bin_path = resolved_helper_bin;

		/* 3a. Default ephemeral store must NOT persist cookies across helper restart. */
		{
			struct EnvRestore {
				bool had = false;
				std::string prev;
				EnvRestore() {
					const char *v = std::getenv("NS_WEBVIEW_PROFILE_ID");
					if (v) {
						had = true;
						prev = v;
					}
					::unsetenv("NS_WEBVIEW_PROFILE_ID");
				}
				~EnvRestore() {
					if (had) ::setenv("NS_WEBVIEW_PROFILE_ID", prev.c_str(), 1);
					else ::unsetenv("NS_WEBVIEW_PROFILE_ID");
				}
			} env_restore;

			WebViewBrokerConfig eph_cfg;
			eph_cfg.allow_loopback = true;
			if (!helper_bin_path.empty()) eph_cfg.helper_bin_path = helper_bin_path;
			WebViewBroker broker(eph_cfg);

			WebViewReply r1 = broker.open_tab(320, 240, set_url.c_str(), static_cast<uint32_t>(set_url.size()));
			WV_CHECK(r1.d0 == WV_OK, "ephemeral setcookie open_tab");
			pid_t pid1 = broker.helper_pid_for_test();
			std::string state;
			uint32_t flags = 0;
			WV_CHECK(wait_for_state_contains(broker, static_cast<uint16_t>(r1.d1), "ss_test=persist123", 10000, state, flags),
			         "ephemeral setcookie visible in tab 1");
			WV_CHECK(broker.close_tab(static_cast<uint16_t>(r1.d1)).d0 == WV_OK, "ephemeral close tab 1");
			WV_CHECK(broker.helper_pid_for_test() == -1, "ephemeral helper cleared after tab 1 close");
			WV_CHECK(wait_for_pid_gone(pid1, 3000), "ephemeral helper exited after tab 1 close");

			WebViewReply r2 = broker.open_tab(320, 240, read_url.c_str(), static_cast<uint32_t>(read_url.size()));
			WV_CHECK(r2.d0 == WV_OK, "ephemeral readcookie open_tab");
			pid_t pid2 = broker.helper_pid_for_test();
			WV_CHECK(wait_for_state_contains(broker, static_cast<uint16_t>(r2.d1), "read:", 10000, state, flags),
			         "ephemeral readcookie title loaded");
			WV_CHECK(state.find("ss_test=persist123") == std::string::npos,
			         "ephemeral store must NOT persist cookie across helper exit");
			WV_CHECK(broker.close_tab(static_cast<uint16_t>(r2.d1)).d0 == WV_OK, "ephemeral close tab 2");
			WV_CHECK(broker.helper_pid_for_test() == -1, "ephemeral helper cleared after tab 2 close");
			WV_CHECK(wait_for_pid_gone(pid2, 3000), "ephemeral helper exited after tab 2 close");
			std::printf("[test] PASS: ephemeral store discards cookie on last-tab close\n");
		}

		/* 3b. Opt-in persistent profile MUST persist cookies across helper restart, then delete cleanly. */
		{
			std::string prof_id = "ss-unit-test-" + std::to_string(::getpid());
			struct ProfileCleanupGuard {
				std::string helper_bin;
				std::string profile_id;
				bool cleaned = false;
				~ProfileCleanupGuard() {
					if (!cleaned && !helper_bin.empty() && !profile_id.empty()) {
						(void)run_helper_delete_profile(helper_bin, profile_id);
					}
				}
			} cleanup_guard{helper_bin_path, prof_id, false};

			WebViewBrokerConfig pcfg;
			pcfg.allow_loopback = true;
			pcfg.profile_id = prof_id;
			if (!helper_bin_path.empty()) pcfg.helper_bin_path = helper_bin_path;
			WebViewBroker broker(pcfg);

			WebViewReply r1 = broker.open_tab(320, 240, set_url.c_str(), static_cast<uint32_t>(set_url.size()));
			WV_CHECK(r1.d0 == WV_OK, "persistent setcookie open_tab");
			pid_t pid1 = broker.helper_pid_for_test();
			std::string state;
			uint32_t flags = 0;
			WV_CHECK(wait_for_state_contains(broker, static_cast<uint16_t>(r1.d1), "ss_test=persist123", 10000, state, flags),
			         "persistent setcookie visible in tab 1");
			WV_CHECK(broker.close_tab(static_cast<uint16_t>(r1.d1)).d0 == WV_OK, "persistent close tab 1");
			WV_CHECK(broker.helper_pid_for_test() == -1, "persistent helper cleared after tab 1 close");
			WV_CHECK(wait_for_pid_gone(pid1, 3000), "persistent helper exited after tab 1 close");

			WebViewReply r2 = broker.open_tab(320, 240, read_url.c_str(), static_cast<uint32_t>(read_url.size()));
			WV_CHECK(r2.d0 == WV_OK, "persistent readcookie open_tab");
			pid_t pid2 = broker.helper_pid_for_test();
			WV_CHECK(wait_for_state_contains(broker, static_cast<uint16_t>(r2.d1), "read:", 10000, state, flags),
			         "persistent readcookie title loaded");
			if (state.find("ss_test=persist123") == std::string::npos) {
				std::fprintf(stderr, "FAIL: persistent profile missing cookie; state=%s\n", state.c_str());
				(void)broker.close_tab(static_cast<uint16_t>(r2.d1));
				(void)wait_for_pid_gone(pid2, 3000);
				return 1;
			}
			WV_CHECK(broker.close_tab(static_cast<uint16_t>(r2.d1)).d0 == WV_OK, "persistent close tab 2");
			WV_CHECK(broker.helper_pid_for_test() == -1, "persistent helper cleared after tab 2 close");
			WV_CHECK(wait_for_pid_gone(pid2, 3000), "persistent helper exited after tab 2 close");

			WV_CHECK(!helper_bin_path.empty(), "helper_bin_path required for --delete-profile-id test");
			int del_rc = run_helper_delete_profile(helper_bin_path, prof_id);
			cleanup_guard.cleaned = true;
			if (del_rc != 0) {
				std::fprintf(stderr, "FAIL: --delete-profile-id %s exited with %d\n", prof_id.c_str(), del_rc);
				return 1;
			}
			std::printf("[test] PASS: persistent profile persisted cookie and deleted cleanly (%s)\n", prof_id.c_str());
		}

		cookie_srv.stop();
	}

	WV_CHECK(wait_for_pid_gone(first_helper_pid, 3000), "first helper pid gone");
	int after_helpers = count_helper_pids();
	std::printf("[test] helper pids baseline=%d after=%d\n", baseline_helpers, after_helpers);
	WV_CHECK(after_helpers <= baseline_helpers, "zero orphan sheepstation-web-helper processes");

	server.stop();
	std::printf("[test] ALL WP 1B CHECKS PASSED\n");
	return 0;
}
