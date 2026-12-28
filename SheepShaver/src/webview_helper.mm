/*
 * webview_helper.mm - Dedicated out-of-process WKWebView helper for SheepStation.
 *
 * Spawned lazily by WebViewBroker with `--sock <unix_path> --parent-pid <pid>`.
 * Safety invariants:
 *   - NSApplicationActivationPolicyProhibited; never steals focus.
 *   - Borderless non-activating NSWindow (alpha=0.01, orderBack:nil, ignoresMouseEvents=YES).
 *   - Default [WKWebsiteDataStore nonPersistentDataStore] (opt-in --profile-id uses
 *     macOS 14+ dataStoreForIdentifier:), allowsAirPlayForMediaPlayback=NO.
 *   - kqueue EVFILT_PROC NOTE_EXIT on --parent-pid + control socket EOF -> immediate teardown.
 *   - Strict URL scheme + loopback allowlist (defense-in-depth).
 *   - POSIX SHM double buffers unlinked immediately after mmap + SCM_RIGHTS send.
 */
#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>
#import <WebKit/WebKit.h>

#include <CommonCrypto/CommonDigest.h>
#include "webview_broker.h"

#include <atomic>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <poll.h>
#include <signal.h>
#include <sstream>
#include <string>
#include <sys/event.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

inline void wr_u32_le(uint8_t *p, uint32_t v) { std::memcpy(p, &v, sizeof(v)); }
inline uint32_t rd_u32_le(const uint8_t *p) { uint32_t v = 0; std::memcpy(&v, p, sizeof(v)); return v; }
inline int32_t rd_i32_le(const uint8_t *p) { int32_t v = 0; std::memcpy(&v, p, sizeof(v)); return v; }

static std::atomic<bool> g_shutting_down{false};
static std::atomic<int> g_sock_fd{-1};
static std::atomic<int> g_wake_pipe_w{-1};
static pid_t g_parent_pid = -1;
static bool g_allow_loopback = false;
static uint32_t g_next_shm_gen = 1;

static NSUUID *profile_uuid_from_id(const std::string &profileId) {
	std::string input = "sheepstation.webview.profile.v1:" + profileId;
	unsigned char hash[CC_SHA256_DIGEST_LENGTH];
	CC_SHA256(input.data(), static_cast<CC_LONG>(input.size()), hash);
	uint8_t bytes[16];
	std::memcpy(bytes, hash, sizeof(bytes));
	bytes[6] = static_cast<uint8_t>((bytes[6] & 0x0Fu) | 0x50u); // v5-shaped SHA-256 UUID
	bytes[8] = static_cast<uint8_t>((bytes[8] & 0x3Fu) | 0x80u); // RFC 4122 variant 1
	return [[NSUUID alloc] initWithUUIDBytes:bytes];
}

static std::string json_escape(const std::string &in) {
	std::string out;
	out.reserve(in.size() + 8);
	for (unsigned char c : in) {
		switch (c) {
			case '"': out += "\\\""; break;
			case '\\': out += "\\\\"; break;
			case '\b': out += "\\b"; break;
			case '\f': out += "\\f"; break;
			case '\n': out += "\\n"; break;
			case '\r': out += "\\r"; break;
			case '\t': out += "\\t"; break;
			default:
				if (c < 0x20u) {
					char buf[8];
					std::snprintf(buf, sizeof(buf), "\\u%04x", c);
					out += buf;
				} else {
					out.push_back(static_cast<char>(c));
				}
				break;
		}
	}
	return out;
}

static uint32_t map_css_cursor(NSString *cursorStr, NSString *tagStr, BOOL isLink, BOOL isEditable) {
	if (cursorStr) {
		NSString *c = [cursorStr lowercaseString];
		if ([c isEqualToString:@"pointer"]) return WV_CURSOR_HAND;
		if ([c isEqualToString:@"text"] || [c isEqualToString:@"vertical-text"]) return WV_CURSOR_IBEAM;
		if (![c isEqualToString:@"auto"] && ![c isEqualToString:@"default"]) {
			return WV_CURSOR_ARROW;
		}
	}
	if (isLink) return WV_CURSOR_HAND;
	if (isEditable) return WV_CURSOR_IBEAM;
	if (tagStr) {
		NSString *t = [tagStr uppercaseString];
		if ([t isEqualToString:@"INPUT"] || [t isEqualToString:@"TEXTAREA"]) return WV_CURSOR_IBEAM;
		if ([t isEqualToString:@"A"]) return WV_CURSOR_HAND;
	}
	return WV_CURSOR_ARROW;
}

static bool send_msg_fd(int fd, uint32_t msg_type, const void *payload, uint32_t len, int attach_fd) {
	if (fd < 0) return false;
	uint8_t hdr[8];
	wr_u32_le(hdr, len);
	wr_u32_le(hdr + 4, msg_type);

	auto send_chunk = [&](const uint8_t *buf, size_t n, int send_fd) -> bool {
		size_t sent = 0;
		bool fd_sent = false;
		while (sent < n) {
			struct iovec iov {};
			iov.iov_base = const_cast<uint8_t *>(buf + sent);
			iov.iov_len = n - sent;

			alignas(struct cmsghdr) char cmsg_buf[CMSG_SPACE(sizeof(int))];
			struct msghdr msg {};
			msg.msg_iov = &iov;
			msg.msg_iovlen = 1;
			if (send_fd >= 0 && !fd_sent) {
				std::memset(cmsg_buf, 0, sizeof(cmsg_buf));
				msg.msg_control = cmsg_buf;
				msg.msg_controllen = sizeof(cmsg_buf);
				struct cmsghdr *cm = CMSG_FIRSTHDR(&msg);
				cm->cmsg_level = SOL_SOCKET;
				cm->cmsg_type = SCM_RIGHTS;
				cm->cmsg_len = CMSG_LEN(sizeof(int));
				std::memcpy(CMSG_DATA(cm), &send_fd, sizeof(int));
			}

			ssize_t w = ::sendmsg(fd, &msg, 0);
			if (w < 0) {
				if (errno == EINTR) continue;
				return false;
			}
			if (w == 0) return false;
			if (send_fd >= 0 && !fd_sent) fd_sent = true;
			sent += static_cast<size_t>(w);
		}
		return true;
	};

	if (!send_chunk(hdr, sizeof(hdr), attach_fd)) return false;
	if (len > 0 && !send_chunk(static_cast<const uint8_t *>(payload), len, -1)) return false;
	return true;
}

static bool recv_all_cancelable(int fd, uint8_t *buf, size_t len) {
	size_t got = 0;
	while (got < len) {
		if (g_shutting_down.load()) return false;
		struct pollfd pfd {};
		pfd.fd = fd;
		pfd.events = POLLIN;
		int pr = ::poll(&pfd, 1, 100);
		if (pr < 0) {
			if (errno == EINTR) continue;
			return false;
		}
		if (pr == 0) continue;
		ssize_t r = ::recv(fd, buf + got, len - got, 0);
		if (r < 0) {
			if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
			return false;
		}
		if (r == 0) return false;
		got += static_cast<size_t>(r);
	}
	return true;
}

static void trigger_shutdown_from_bg() {
	bool expected = false;
	if (!g_shutting_down.compare_exchange_strong(expected, true)) return;
	int wp = g_wake_pipe_w.load();
	if (wp >= 0) {
		char b = 'Q';
		(void)::write(wp, &b, 1);
	}
}

static void send_simple_status(int fd, uint32_t msg_type, uint32_t status, uint32_t flags = 0) {
	uint8_t rsp[8];
	wr_u32_le(rsp, status);
	wr_u32_le(rsp + 4, flags);
	(void)send_msg_fd(fd, msg_type, rsp, sizeof(rsp), -1);
}

/* Classic Mac ADB virtual keycode -> (macOS CGKeyCode, default string, isSpecial).
 * Mac ADB and macOS HIToolbox share the same physical keycode layout.
 */
struct MappedKey {
	unsigned short mac_vk;
	NSString *chars;
	NSString *chars_ign;
};

static MappedKey map_mac_key(uint32_t vkey, uint32_t ch, NSEventModifierFlags mods) {
	MappedKey mk{static_cast<unsigned short>(vkey & 0x7Fu), @"", @""};
	bool shift = (mods & NSEventModifierFlagShift) != 0;

	switch (vkey) {
		case 0x24: // Return
		case 0x4C: // Keypad Enter
			return {static_cast<unsigned short>(vkey), @"\r", @"\r"};
		case 0x30: // Tab
			return {0x30, @"\t", @"\t"};
		case 0x31: // Space
			return {0x31, @" ", @" "};
		case 0x33: // Backspace / Delete
			return {0x33, @"\x7f", @"\x7f"};
		case 0x35: // Escape
			return {0x35, @"\x1b", @"\x1b"};
		case 0x73: { // Home
			unichar u = NSHomeFunctionKey;
			NSString *s = [NSString stringWithCharacters:&u length:1];
			return {0x73, s, s};
		}
		case 0x74: { // PageUp
			unichar u = NSPageUpFunctionKey;
			NSString *s = [NSString stringWithCharacters:&u length:1];
			return {0x74, s, s};
		}
		case 0x75: { // Forward Delete
			unichar u = NSDeleteFunctionKey;
			NSString *s = [NSString stringWithCharacters:&u length:1];
			return {0x75, s, s};
		}
		case 0x77: { // End
			unichar u = NSEndFunctionKey;
			NSString *s = [NSString stringWithCharacters:&u length:1];
			return {0x77, s, s};
		}
		case 0x79: { // PageDown
			unichar u = NSPageDownFunctionKey;
			NSString *s = [NSString stringWithCharacters:&u length:1];
			return {0x79, s, s};
		}
		case 0x7B: { // Left Arrow
			unichar u = NSLeftArrowFunctionKey;
			NSString *s = [NSString stringWithCharacters:&u length:1];
			return {0x7B, s, s};
		}
		case 0x7C: { // Right Arrow
			unichar u = NSRightArrowFunctionKey;
			NSString *s = [NSString stringWithCharacters:&u length:1];
			return {0x7C, s, s};
		}
		case 0x7D: { // Down Arrow
			unichar u = NSDownArrowFunctionKey;
			NSString *s = [NSString stringWithCharacters:&u length:1];
			return {0x7D, s, s};
		}
		case 0x7E: { // Up Arrow
			unichar u = NSUpArrowFunctionKey;
			NSString *s = [NSString stringWithCharacters:&u length:1];
			return {0x7E, s, s};
		}
		default:
			break;
	}

	if (ch >= 0x20u && ch < 0x110000u && !(ch >= 0xD800u && ch <= 0xDFFFu)) {
		unichar buf[2];
		NSUInteger len = 0;
		if (ch <= 0xFFFFu) {
			buf[0] = static_cast<unichar>(ch);
			len = 1;
		} else {
			uint32_t cp = ch - 0x10000u;
			buf[0] = static_cast<unichar>(0xD800u + (cp >> 10));
			buf[1] = static_cast<unichar>(0xDC00u + (cp & 0x3FFu));
			len = 2;
		}
		NSString *s = [NSString stringWithCharacters:buf length:len];
		mk.chars = s;
		mk.chars_ign = [s lowercaseString];
		return mk;
	}

	// Fallback ASCII mapping from ADB virtual keycode when ch == 0.
	static const struct { uint32_t vk; char base; char shifted; } kTable[] = {
		{0x00,'a','A'},{0x01,'s','S'},{0x02,'d','D'},{0x03,'f','F'},{0x04,'h','H'},
		{0x05,'g','G'},{0x06,'z','Z'},{0x07,'x','X'},{0x08,'c','C'},{0x09,'v','V'},
		{0x0B,'b','B'},{0x0C,'q','Q'},{0x0D,'w','W'},{0x0E,'e','E'},{0x0F,'r','R'},
		{0x10,'y','Y'},{0x11,'t','T'},{0x12,'1','!'},{0x13,'2','@'},{0x14,'3','#'},
		{0x15,'4','$'},{0x16,'6','^'},{0x17,'5','%'},{0x18,'=','+'},{0x19,'9','('},
		{0x1A,'7','&'},{0x1B,'-','_'},{0x1C,'8','*'},{0x1D,'0',')'},{0x1E,']','}'},
		{0x1F,'o','O'},{0x20,'u','U'},{0x21,'[','{'},{0x22,'i','I'},{0x23,'p','P'},
		{0x25,'l','L'},{0x26,'j','J'},{0x27,'\'','"'},{0x28,'k','K'},{0x29,';',':'},
		{0x2A,'\\','|'},{0x2B,',','<'},{0x2C,'/','?'},{0x2D,'n','N'},{0x2E,'m','M'},
		{0x2F,'.','>'},{0x32,'`','~'}
	};
	for (const auto &e : kTable) {
		if (e.vk == vkey) {
			mk.chars = [NSString stringWithFormat:@"%c", shift ? e.shifted : e.base];
			mk.chars_ign = [NSString stringWithFormat:@"%c", e.base];
			return mk;
		}
	}
	return mk;
}

static NSEventModifierFlags map_mac_modifiers(uint32_t m) {
	NSEventModifierFlags f = 0;
	if (m & 0x0100u) f |= NSEventModifierFlagCommand;
	if (m & 0x0200u) f |= NSEventModifierFlagShift;
	if (m & 0x0800u) f |= NSEventModifierFlagOption;
	if (m & 0x1000u) f |= NSEventModifierFlagControl;
	if (m & 0x0400u) f |= NSEventModifierFlagCapsLock;
	return f;
}

} // namespace

@interface WVHostWindow : NSWindow
@end
@implementation WVHostWindow
- (BOOL)canBecomeKeyWindow { return NO; }
- (BOOL)canBecomeMainWindow { return NO; }
@end

@interface WVTab : NSObject <WKNavigationDelegate, WKScriptMessageHandler>
@property (nonatomic, assign) uint32_t tabId;
@property (nonatomic, assign) uint32_t width;
@property (nonatomic, assign) uint32_t height;
@property (nonatomic, assign) BOOL visible;
@property (nonatomic, assign) BOOL muted;
@property (nonatomic, assign) BOOL snapshotInFlight;
@property (nonatomic, assign) BOOL mediaActive;
@property (nonatomic, assign) double lastActivityMs;
@property (nonatomic, assign) double lastSnapshotMs;
@property (nonatomic, assign) uint32_t cursorCode;
@property (nonatomic, assign) double zoomFactor;
@property (nonatomic, copy) NSString *hoverHref;
@property (nonatomic, strong) WVHostWindow *window;
@property (nonatomic, strong) WKWebView *webView;
@property (nonatomic, assign) void *shmMap;
@property (nonatomic, assign) size_t shmSize;
@property (nonatomic, assign) uint32_t lastSeq;
@property (nonatomic, assign) BOOL closed;
- (uint32_t)statusFlags;
- (void)applyMuteJS;
- (void)touchActivity;
- (void)requestSnapshotIfIdle;
- (void)teardown;
@end

static double MonotonicMs() {
	auto now = std::chrono::steady_clock::now().time_since_epoch();
	return std::chrono::duration<double, std::milli>(now).count();
}

@implementation WVTab

- (instancetype)initWithId:(uint32_t)tabId
                     width:(uint32_t)w
                    height:(uint32_t)h
                 dataStore:(WKWebsiteDataStore *)dataStore {
	self = [super init];
	if (!self) return nil;
	_tabId = tabId;
	_width = w;
	_height = h;
	_visible = YES;
	_muted = NO;
	_cursorCode = WV_CURSOR_ARROW;
	_zoomFactor = 1.0;
	_hoverHref = @"";
	_lastActivityMs = MonotonicMs();

	WKWebViewConfiguration *cfg = [[WKWebViewConfiguration alloc] init];
	cfg.websiteDataStore = dataStore ? dataStore : [WKWebsiteDataStore nonPersistentDataStore];
	cfg.mediaTypesRequiringUserActionForPlayback = WKAudiovisualMediaTypeNone;
	cfg.allowsAirPlayForMediaPlayback = NO;

	WKUserContentController *ucc = [[WKUserContentController alloc] init];
	NSString *script = @R"(
	  (function() {
	    window.__ssMuted = false;
	    function applyMute() {
	      if (window.__ssMuted) {
	        var list = document.querySelectorAll('video,audio');
	        for (var i = 0; i < list.length; i++) list[i].muted = true;
	      }
	    }
	    document.addEventListener('play', function(e) {
	      if (window.__ssMuted && e && e.target && 'muted' in e.target) e.target.muted = true;
	    }, true);
	    window.__ssSetMuted = function(m) {
	      window.__ssMuted = !!m;
	      var list = document.querySelectorAll('video,audio');
	      for (var i = 0; i < list.length; i++) list[i].muted = !!m;
	    };
	    window.__ssHasPlayingMedia = function() {
	      var list = document.querySelectorAll('video,audio');
	      for (var i = 0; i < list.length; i++) {
	        if (!list[i].paused && !list[i].ended) return true;
	      }
	      return false;
	    };
	    window.__ssDispatchHover = function(x, y) {
	      var el = document.elementFromPoint(x, y);
	      var cursor = 'default';
	      var href = '';
	      var tag = '';
	      var isLink = false;
	      var isEditable = false;
	      if (el) {
	        try {
	          el.dispatchEvent(new MouseEvent('mousemove', {clientX: x, clientY: y, bubbles: true, cancelable: true}));
	        } catch (_) {}
	        cursor = window.getComputedStyle(el).cursor || 'default';
	        tag = el.tagName || '';
	        isEditable = !!el.isContentEditable;
	        var a = el.closest ? el.closest('a[href]') : null;
	        if (a) {
	          isLink = true;
	          href = a.getAttribute('href') || '';
	        }
	      }
	      if (window.webkit && window.webkit.messageHandlers && window.webkit.messageHandlers.ssHover) {
	        window.webkit.messageHandlers.ssHover.postMessage({
	          cursor: cursor, href: href, tag: tag, isLink: isLink, isEditable: isEditable
	        });
	      }
	    };
	    applyMute();
	  })();
	)";
	WKUserScript *us = [[WKUserScript alloc] initWithSource:script
	                                          injectionTime:WKUserScriptInjectionTimeAtDocumentStart
	                                       forMainFrameOnly:YES];
	[ucc addUserScript:us];
	[ucc addScriptMessageHandler:self name:@"ssHover"];
	cfg.userContentController = ucc;

	_window = [[WVHostWindow alloc] initWithContentRect:NSMakeRect(0, 0, w, h)
	                                          styleMask:NSWindowStyleMaskBorderless
	                                            backing:NSBackingStoreBuffered
	                                              defer:NO];
	_window.releasedWhenClosed = NO;
	_window.ignoresMouseEvents = YES;
	_window.acceptsMouseMovedEvents = YES;
	_window.hasShadow = NO;
	_window.opaque = NO;
	_window.backgroundColor = [NSColor clearColor];
	_window.alphaValue = 0.01;
	_window.level = NSNormalWindowLevel;
	_window.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces |
	                             NSWindowCollectionBehaviorStationary |
	                             NSWindowCollectionBehaviorIgnoresCycle;

	_webView = [[WKWebView alloc] initWithFrame:NSMakeRect(0, 0, w, h) configuration:cfg];
	_webView.navigationDelegate = self;
	[_window.contentView addSubview:_webView];
	[_window orderBack:nil];
	return self;
}

- (BOOL)allocAndMapShmWidth:(uint32_t)w height:(uint32_t)h outFd:(int *)outFd outSize:(size_t *)outSize {
	char name[32];
	int n = std::snprintf(name, sizeof(name), "/sw%x-%x-%x",
	                      static_cast<unsigned>(::getpid()),
	                      static_cast<unsigned>(_tabId),
	                      static_cast<unsigned>(g_next_shm_gen++));
	assert(n > 0 && static_cast<size_t>(n) < 32u);
	if (n <= 0 || static_cast<size_t>(n) >= sizeof(name)) {
		return NO;
	}
	int fd = -1;
	void *map = nullptr;
	size_t total = 0u;
	if (!ns_shm_create_and_map(name, NS_WEBVIEW_WIRE_MAGIC, w, h, &fd, &map, &total)) {
		return NO;
	}

	if (_shmMap && _shmSize > 0) {
		::munmap(_shmMap, _shmSize);
	}
	_shmMap = map;
	_shmSize = total;
	_lastSeq = 0;
	*outFd = fd;
	*outSize = total;
	return YES;
}

- (void)touchActivity {
	_lastActivityMs = MonotonicMs();
}

- (uint32_t)statusFlags {
	uint32_t f = 0;
	if (_webView.isLoading) f |= WV_ST_LOADING;
	if (_webView.canGoBack) f |= WV_ST_CAN_BACK;
	if (_webView.canGoForward) f |= WV_ST_CAN_FWD;
	if (_muted) f |= WV_ST_MUTED;
	if (_shmMap) {
		const WebViewShmHeader *hdr = static_cast<const WebViewShmHeader *>(_shmMap);
		if (__atomic_load_n(&hdr->seq, __ATOMIC_ACQUIRE) > 0) f |= WV_ST_FRAME_READY;
	}
	f |= ((_cursorCode & WV_ST_CURSOR_MASK) << WV_ST_CURSOR_SHIFT);
	return f;
}

- (void)applyMuteJS {
	if (!_webView) return;
	NSString *js = [NSString stringWithFormat:@"window.__ssSetMuted && window.__ssSetMuted(%@);",
	                _muted ? @"true" : @"false"];
	[_webView evaluateJavaScript:js completionHandler:nil];
}

- (void)requestSnapshotIfIdle {
	if (_closed || !_visible || _snapshotInFlight || !_webView || !_shmMap) return;
	_snapshotInFlight = YES;
	_lastSnapshotMs = MonotonicMs();

	uint32_t snapW = _width;
	uint32_t snapH = _height;
	void *expectedMap = _shmMap;
	size_t expectedSize = _shmSize;

	WKSnapshotConfiguration *cfg = [[WKSnapshotConfiguration alloc] init];
	cfg.rect = NSMakeRect(0, 0, snapW, snapH);
	cfg.snapshotWidth = @(snapW);
	cfg.afterScreenUpdates = YES;

	__weak WVTab *weakSelf = self;
	[_webView takeSnapshotWithConfiguration:cfg completionHandler:^(NSImage *img, NSError *err) {
		WVTab *tab = weakSelf;
		if (!tab) return;
		tab.snapshotInFlight = NO;
		if (tab.closed || err || !img || tab.shmMap != expectedMap || tab.shmSize != expectedSize) return;

		NSRect rect = NSMakeRect(0, 0, img.size.width, img.size.height);
		CGImageRef cg = [img CGImageForProposedRect:&rect context:nil hints:nil];
		if (!cg) return;

		WebViewShmHeader *hdr = static_cast<WebViewShmHeader *>(tab.shmMap);
		uint32_t w = hdr->width;
		uint32_t h = hdr->height;
		uint32_t rowbytes = hdr->rowbytes;
		uint32_t buf_bytes = hdr->buf_bytes;
		uint32_t next_idx = (hdr->active_idx ^ 1u) & 1u;
		uint8_t *dst = static_cast<uint8_t *>(tab.shmMap) +
		               sizeof(WebViewShmHeader) + static_cast<size_t>(next_idx) * buf_bytes;

		CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
		CGContextRef ctx = CGBitmapContextCreate(
			dst, w, h, 8, rowbytes, cs,
			kCGBitmapByteOrder32Little | kCGImageAlphaPremultipliedFirst);
		CGColorSpaceRelease(cs);
		if (!ctx) return;

		CGContextSetRGBFillColor(ctx, 1.0, 1.0, 1.0, 1.0);
		CGContextFillRect(ctx, CGRectMake(0, 0, w, h));
		CGContextDrawImage(ctx, CGRectMake(0, 0, w, h), cg);
		CGContextRelease(ctx);

		uint32_t next_seq = __atomic_load_n(&hdr->seq, __ATOMIC_RELAXED) + 1u;
		__atomic_store_n(&hdr->active_idx, next_idx, __ATOMIC_RELEASE);
		__atomic_store_n(&hdr->seq, next_seq, __ATOMIC_RELEASE);
		tab.lastSeq = next_seq;
	}];
}

- (void)teardown {
	if (_closed) return;
	_closed = YES;
	if (_webView) {
		[_webView evaluateJavaScript:
			@"(function(){document.querySelectorAll('video,audio').forEach(function(e){try{e.pause();e.removeAttribute('src');e.load();}catch(_){}});})()"
			completionHandler:nil];
		[_webView stopLoading];
		WKUserContentController *ucc = _webView.configuration.userContentController;
		[ucc removeScriptMessageHandlerForName:@"ssHover"];
		[ucc removeAllUserScripts];
		_webView.navigationDelegate = nil;
		[_webView removeFromSuperview];
		_webView = nil;
	}
	if (_window) {
		[_window orderOut:nil];
		[_window close];
		_window = nil;
	}
	if (_shmMap && _shmSize > 0) {
		::munmap(_shmMap, _shmSize);
		_shmMap = nullptr;
		_shmSize = 0;
	}
}

- (void)webView:(WKWebView *)webView decidePolicyForNavigationAction:(WKNavigationAction *)navigationAction
    decisionHandler:(void (^)(WKNavigationActionPolicy))decisionHandler {
	(void)webView;
	NSURL *url = navigationAction.request.URL;
	if (!url || !url.absoluteString) {
		decisionHandler(WKNavigationActionPolicyCancel);
		return;
	}
	const char *u = url.absoluteString.UTF8String;
	if (!u) {
		decisionHandler(WKNavigationActionPolicyCancel);
		return;
	}
	uint32_t ulen = static_cast<uint32_t>(std::strlen(u));
	BOOL isMain = (!navigationAction.targetFrame || navigationAction.targetFrame.isMainFrame);
	uint32_t vrc = isMain
	    ? wv_validate_url(reinterpret_cast<const uint8_t *>(u), ulen, g_allow_loopback)
	    : wv_validate_subframe_url(reinterpret_cast<const uint8_t *>(u), ulen, g_allow_loopback);
	if (vrc != WV_OK) {
		decisionHandler(WKNavigationActionPolicyCancel);
		return;
	}
	decisionHandler(WKNavigationActionPolicyAllow);
}

- (void)webView:(WKWebView *)webView didStartProvisionalNavigation:(WKNavigation *)navigation {
	(void)webView; (void)navigation;
	[self touchActivity];
}

- (void)webView:(WKWebView *)webView didFinishNavigation:(WKNavigation *)navigation {
	(void)webView; (void)navigation;
	[self touchActivity];
	[self applyMuteJS];
	[self requestSnapshotIfIdle];
}

- (void)webView:(WKWebView *)webView didFailNavigation:(WKNavigation *)navigation withError:(NSError *)error {
	(void)webView; (void)navigation; (void)error;
	[self touchActivity];
}

- (void)webView:(WKWebView *)webView didFailProvisionalNavigation:(WKNavigation *)navigation withError:(NSError *)error {
	(void)webView; (void)navigation; (void)error;
	[self touchActivity];
}

- (void)userContentController:(WKUserContentController *)userContentController
      didReceiveScriptMessage:(WKScriptMessage *)message {
	(void)userContentController;
	if (![message.name isEqualToString:@"ssHover"] || ![message.body isKindOfClass:[NSDictionary class]]) return;
	NSDictionary *d = (NSDictionary *)message.body;
	NSString *cursor = [d[@"cursor"] isKindOfClass:[NSString class]] ? d[@"cursor"] : nil;
	NSString *href = [d[@"href"] isKindOfClass:[NSString class]] ? d[@"href"] : @"";
	NSString *tag = [d[@"tag"] isKindOfClass:[NSString class]] ? d[@"tag"] : nil;
	BOOL isLink = [d[@"isLink"] respondsToSelector:@selector(boolValue)] ? [d[@"isLink"] boolValue] : NO;
	BOOL isEditable = [d[@"isEditable"] respondsToSelector:@selector(boolValue)] ? [d[@"isEditable"] boolValue] : NO;
	_cursorCode = map_css_cursor(cursor, tag, isLink, isEditable);
	if (href && [href lengthOfBytesUsingEncoding:NSUTF8StringEncoding] > NS_WEBVIEW_MAX_URL_LEN) {
		_hoverHref = @"";
	} else {
		_hoverHref = href;
	}
}

@end

@interface WVHelperApp : NSObject
@property (nonatomic, strong) NSMutableDictionary<NSNumber *, WVTab *> *tabs;
@property (nonatomic, strong) WKWebsiteDataStore *websiteDataStore;
@property (nonatomic, assign) BOOL persistentProfile;
@property (nonatomic, assign) BOOL terminating;
@property (nonatomic, assign) BOOL finishedTerminate;
@property (nonatomic, strong) NSTimer *pumpTimer;
@property (nonatomic, assign) double lastMediaCheckMs;
- (instancetype)initWithDataStore:(WKWebsiteDataStore *)dataStore persistent:(BOOL)persistent;
- (void)startTimers;
- (void)finishTerminate;
- (void)shutdownAllAndTerminate;
- (void)handleRequestType:(uint32_t)type payload:(std::vector<uint8_t>)payload sockFd:(int)fd;
@end

@implementation WVHelperApp

- (instancetype)initWithDataStore:(WKWebsiteDataStore *)dataStore persistent:(BOOL)persistent {
	self = [super init];
	if (self) {
		_tabs = [NSMutableDictionary dictionary];
		_websiteDataStore = dataStore ? dataStore : [WKWebsiteDataStore nonPersistentDataStore];
		_persistentProfile = persistent;
	}
	return self;
}

- (void)startTimers {
	__weak WVHelperApp *weakSelf = self;
	_pumpTimer = [NSTimer scheduledTimerWithTimeInterval:0.033 repeats:YES block:^(NSTimer *t) {
		(void)t;
		WVHelperApp *selfRef = weakSelf;
		if (!selfRef || g_shutting_down.load()) return;
		double now = MonotonicMs();
		BOOL checkMedia = (now - selfRef.lastMediaCheckMs) >= 1000.0;
		if (checkMedia) selfRef.lastMediaCheckMs = now;
		for (WVTab *tab in [selfRef.tabs allValues]) {
			if (tab.closed || !tab.visible) continue;
			if (checkMedia && tab.webView) {
				__weak WVTab *wt = tab;
				[tab.webView evaluateJavaScript:@"window.__ssHasPlayingMedia && window.__ssHasPlayingMedia()"
				              completionHandler:^(id res, NSError *err) {
					if (!err && [res respondsToSelector:@selector(boolValue)]) {
						wt.mediaActive = [res boolValue];
					}
				}];
			}
			BOOL active = tab.webView.isLoading || tab.mediaActive || ((now - tab.lastActivityMs) < 2000.0);
			double interval = active ? 30.0 : 250.0;
			if ((now - tab.lastSnapshotMs) >= interval) {
				[tab requestSnapshotIfIdle];
			}
		}
	}];
}

- (void)finishTerminate {
	if (_finishedTerminate) return;
	_finishedTerminate = YES;
	int fd = g_sock_fd.exchange(-1);
	if (fd >= 0) ::close(fd);
	[NSApp terminate:nil];
}

- (void)shutdownAllAndTerminate {
	if (_terminating) return;
	_terminating = YES;
	if (_pumpTimer) {
		[_pumpTimer invalidate];
		_pumpTimer = nil;
	}
	for (WVTab *tab in [_tabs allValues]) {
		[tab teardown];
	}
	[_tabs removeAllObjects];

	if (_persistentProfile && _websiteDataStore) {
		/* Flush cookies via a bounded NetworkProcess round-trip without blocking the main queue. */
		__weak WVHelperApp *weakSelf = self;
		dispatch_after(dispatch_time(DISPATCH_TIME_NOW, static_cast<int64_t>(500 * NSEC_PER_MSEC)),
		               dispatch_get_main_queue(), ^{
			WVHelperApp *selfRef = weakSelf;
			if (selfRef) [selfRef finishTerminate];
		});
		[_websiteDataStore.httpCookieStore getAllCookies:^(NSArray<NSHTTPCookie *> *cookies) {
			(void)cookies;
			dispatch_async(dispatch_get_main_queue(), ^{
				WVHelperApp *selfRef = weakSelf;
				if (selfRef) [selfRef finishTerminate];
			});
		}];
		return;
	}
	[self finishTerminate];
}

- (void)handleRequestType:(uint32_t)type payload:(std::vector<uint8_t>)payload sockFd:(int)fd {
	const uint8_t *p = payload.data();
	uint32_t len = static_cast<uint32_t>(payload.size());

	switch (type) {
		case WV_IPC_PING: {
			send_simple_status(fd, type, WV_OK, 0);
			return;
		}

		case WV_IPC_SHUTDOWN: {
			send_simple_status(fd, type, WV_OK, 0);
			g_shutting_down.store(true);
			dispatch_async(dispatch_get_main_queue(), ^{
				[self shutdownAllAndTerminate];
			});
			return;
		}

		case WV_IPC_OPEN_TAB: {
			if (len < 12) { send_simple_status(fd, type, WV_ERR_BAD_ARG); return; }
			uint32_t w = rd_u32_le(p + 0);
			uint32_t h = rd_u32_le(p + 4);
			uint32_t ulen = rd_u32_le(p + 8);
			if (w < NS_WEBVIEW_MIN_W || w > NS_WEBVIEW_MAX_W ||
			    h < NS_WEBVIEW_MIN_H || h > NS_WEBVIEW_MAX_H ||
			    ulen == 0 || 12u + ulen > len) {
				send_simple_status(fd, type, WV_ERR_BAD_ARG);
				return;
			}
			uint32_t vrc = wv_validate_url(p + 12, ulen, g_allow_loopback);
			if (vrc != WV_OK) { send_simple_status(fd, type, vrc); return; }
			uint32_t tabId = 0;
			for (uint32_t cand = 1; cand <= NS_WEBVIEW_MAX_TABS; ++cand) {
				if (_tabs[@(cand)] == nil) {
					tabId = cand;
					break;
				}
			}
			if (tabId == 0) { send_simple_status(fd, type, WV_ERR_LIMIT); return; }
			WVTab *tab = [[WVTab alloc] initWithId:tabId width:w height:h dataStore:_websiteDataStore];
			int shmFd = -1;
			size_t shmSize = 0;
			if (![tab allocAndMapShmWidth:w height:h outFd:&shmFd outSize:&shmSize]) {
				[tab teardown];
				send_simple_status(fd, type, WV_ERR_INTERNAL);
				return;
			}
			_tabs[@(tabId)] = tab;

			NSString *urlStr = [[NSString alloc] initWithBytes:p + 12 length:ulen encoding:NSUTF8StringEncoding];
			NSURL *url = urlStr ? [NSURL URLWithString:urlStr] : nil;
			if (!url) {
				::close(shmFd);
				[_tabs removeObjectForKey:@(tabId)];
				[tab teardown];
				send_simple_status(fd, type, WV_ERR_BAD_ARG);
				return;
			}
			[tab.webView loadRequest:[NSURLRequest requestWithURL:url]];
			[tab requestSnapshotIfIdle];

			uint8_t rsp[20];
			wr_u32_le(rsp + 0, WV_OK);
			wr_u32_le(rsp + 4, tabId);
			wr_u32_le(rsp + 8, w);
			wr_u32_le(rsp + 12, h);
			wr_u32_le(rsp + 16, static_cast<uint32_t>(shmSize));
			(void)send_msg_fd(fd, type, rsp, sizeof(rsp), shmFd);
			::close(shmFd);
			return;
		}

		case WV_IPC_CLOSE_TAB: {
			if (len < 4) { send_simple_status(fd, type, WV_ERR_BAD_ARG); return; }
			uint32_t tabId = rd_u32_le(p);
			WVTab *tab = _tabs[@(tabId)];
			if (!tab) { send_simple_status(fd, type, WV_ERR_BAD_TAB); return; }
			[_tabs removeObjectForKey:@(tabId)];
			[tab teardown];
			send_simple_status(fd, type, WV_OK, 0);
			return;
		}

		case WV_IPC_NAVIGATE: {
			if (len < 8) { send_simple_status(fd, type, WV_ERR_BAD_ARG); return; }
			uint32_t tabId = rd_u32_le(p + 0);
			uint32_t ulen = rd_u32_le(p + 4);
			if (ulen == 0 || 8u + ulen > len) { send_simple_status(fd, type, WV_ERR_BAD_ARG); return; }
			uint32_t vrc = wv_validate_url(p + 8, ulen, g_allow_loopback);
			if (vrc != WV_OK) { send_simple_status(fd, type, vrc); return; }
			WVTab *tab = _tabs[@(tabId)];
			if (!tab) { send_simple_status(fd, type, WV_ERR_BAD_TAB); return; }
			NSString *urlStr = [[NSString alloc] initWithBytes:p + 8 length:ulen encoding:NSUTF8StringEncoding];
			NSURL *url = urlStr ? [NSURL URLWithString:urlStr] : nil;
			if (!url) { send_simple_status(fd, type, WV_ERR_BAD_ARG); return; }
			[tab touchActivity];
			[tab.webView loadRequest:[NSURLRequest requestWithURL:url]];
			send_simple_status(fd, type, WV_OK, [tab statusFlags]);
			return;
		}

		case WV_IPC_NAV_ACTION: {
			if (len < 8) { send_simple_status(fd, type, WV_ERR_BAD_ARG); return; }
			uint32_t tabId = rd_u32_le(p + 0);
			uint32_t action = rd_u32_le(p + 4);
			WVTab *tab = _tabs[@(tabId)];
			if (!tab) { send_simple_status(fd, type, WV_ERR_BAD_TAB); return; }
			[tab touchActivity];
			switch (action) {
				case WV_NAV_BACK: [tab.webView goBack]; break;
				case WV_NAV_FORWARD: [tab.webView goForward]; break;
				case WV_NAV_RELOAD: [tab.webView reload]; break;
				case WV_NAV_STOP: [tab.webView stopLoading]; break;
				case WV_NAV_MUTE_TOGGLE:
					tab.muted = !tab.muted;
					[tab applyMuteJS];
					break;
				case WV_NAV_ZOOM_IN:
					tab.zoomFactor = std::min(3.0, tab.zoomFactor + 0.1);
					tab.webView.pageZoom = tab.zoomFactor;
					break;
				case WV_NAV_ZOOM_OUT:
					tab.zoomFactor = std::max(0.5, tab.zoomFactor - 0.1);
					tab.webView.pageZoom = tab.zoomFactor;
					break;
				case WV_NAV_ZOOM_RESET:
					tab.zoomFactor = 1.0;
					tab.webView.pageZoom = 1.0;
					break;
				default:
					send_simple_status(fd, type, WV_ERR_BAD_ARG);
					return;
			}
			[tab requestSnapshotIfIdle];
			send_simple_status(fd, type, WV_OK, [tab statusFlags]);
			return;
		}

		case WV_IPC_RESIZE: {
			if (len < 12) { send_simple_status(fd, type, WV_ERR_BAD_ARG); return; }
			uint32_t tabId = rd_u32_le(p + 0);
			uint32_t w = rd_u32_le(p + 4);
			uint32_t h = rd_u32_le(p + 8);
			if (w < NS_WEBVIEW_MIN_W || w > NS_WEBVIEW_MAX_W ||
			    h < NS_WEBVIEW_MIN_H || h > NS_WEBVIEW_MAX_H) {
				send_simple_status(fd, type, WV_ERR_BAD_ARG);
				return;
			}
			WVTab *tab = _tabs[@(tabId)];
			if (!tab) { send_simple_status(fd, type, WV_ERR_BAD_TAB); return; }

			int shmFd = -1;
			size_t shmSize = 0;
			if (![tab allocAndMapShmWidth:w height:h outFd:&shmFd outSize:&shmSize]) {
				send_simple_status(fd, type, WV_ERR_INTERNAL);
				return;
			}
			tab.width = w;
			tab.height = h;
			[tab.window setContentSize:NSMakeSize(w, h)];
			tab.webView.frame = NSMakeRect(0, 0, w, h);
			[tab touchActivity];
			[tab requestSnapshotIfIdle];

			uint8_t rsp[20];
			wr_u32_le(rsp + 0, WV_OK);
			wr_u32_le(rsp + 4, [tab statusFlags]);
			wr_u32_le(rsp + 8, w);
			wr_u32_le(rsp + 12, h);
			wr_u32_le(rsp + 16, static_cast<uint32_t>(shmSize));
			(void)send_msg_fd(fd, type, rsp, sizeof(rsp), shmFd);
			::close(shmFd);
			return;
		}

		case WV_IPC_SET_VISIBLE: {
			if (len < 8) { send_simple_status(fd, type, WV_ERR_BAD_ARG); return; }
			uint32_t tabId = rd_u32_le(p + 0);
			uint32_t vis = rd_u32_le(p + 4);
			WVTab *tab = _tabs[@(tabId)];
			if (!tab) { send_simple_status(fd, type, WV_ERR_BAD_TAB); return; }
			tab.visible = (vis != 0);
			if (tab.visible) {
				[tab touchActivity];
				[tab requestSnapshotIfIdle];
			}
			send_simple_status(fd, type, WV_OK, [tab statusFlags]);
			return;
		}

		case WV_IPC_MOUSE: {
			if (len < 20) { send_simple_status(fd, type, WV_ERR_BAD_ARG); return; }
			uint32_t tabId = rd_u32_le(p + 0);
			uint32_t kind = rd_u32_le(p + 4);
			uint32_t mods = rd_u32_le(p + 8);
			int32_t x = rd_i32_le(p + 12);
			int32_t y = rd_i32_le(p + 16);
			WVTab *tab = _tabs[@(tabId)];
			if (!tab) { send_simple_status(fd, type, WV_ERR_BAD_TAB); return; }

			[tab touchActivity];
			NSEventModifierFlags nf = map_mac_modifiers(mods);
			NSPoint winPt = NSMakePoint(x, static_cast<double>(tab.height) - y);
			NSTimeInterval ts = [[NSProcessInfo processInfo] systemUptime];
			NSInteger wn = tab.window.windowNumber;

			switch (kind) {
				case WV_MOUSE_DOWN: {
					NSEvent *ev = [NSEvent mouseEventWithType:NSEventTypeLeftMouseDown
					                                 location:winPt modifierFlags:nf timestamp:ts
					                             windowNumber:wn context:nil eventNumber:1
					                               clickCount:1 pressure:1.0];
					[tab.webView mouseDown:ev];
					break;
				}
				case WV_MOUSE_UP: {
					NSEvent *ev = [NSEvent mouseEventWithType:NSEventTypeLeftMouseUp
					                                 location:winPt modifierFlags:nf timestamp:ts
					                             windowNumber:wn context:nil eventNumber:1
					                               clickCount:1 pressure:0.0];
					[tab.webView mouseUp:ev];
					break;
				}
				case WV_MOUSE_DRAG: {
					NSEvent *ev = [NSEvent mouseEventWithType:NSEventTypeLeftMouseDragged
					                                 location:winPt modifierFlags:nf timestamp:ts
					                             windowNumber:wn context:nil eventNumber:1
					                               clickCount:1 pressure:1.0];
					[tab.webView mouseDragged:ev];
					break;
				}
				case WV_MOUSE_DBLCLICK: {
					NSEvent *d1 = [NSEvent mouseEventWithType:NSEventTypeLeftMouseDown
					                                 location:winPt modifierFlags:nf timestamp:ts
					                             windowNumber:wn context:nil eventNumber:1
					                               clickCount:2 pressure:1.0];
					NSEvent *u1 = [NSEvent mouseEventWithType:NSEventTypeLeftMouseUp
					                                 location:winPt modifierFlags:nf timestamp:ts + 0.01
					                             windowNumber:wn context:nil eventNumber:1
					                               clickCount:2 pressure:0.0];
					[tab.webView mouseDown:d1];
					[tab.webView mouseUp:u1];
					break;
				}
				case WV_MOUSE_RIGHT_CLICK: {
					NSEvent *d1 = [NSEvent mouseEventWithType:NSEventTypeRightMouseDown
					                                 location:winPt modifierFlags:nf timestamp:ts
					                             windowNumber:wn context:nil eventNumber:1
					                               clickCount:1 pressure:1.0];
					NSEvent *u1 = [NSEvent mouseEventWithType:NSEventTypeRightMouseUp
					                                 location:winPt modifierFlags:nf timestamp:ts + 0.01
					                             windowNumber:wn context:nil eventNumber:1
					                               clickCount:1 pressure:0.0];
					[tab.webView rightMouseDown:d1];
					[tab.webView rightMouseUp:u1];
					break;
				}
				case WV_MOUSE_MOVE:
					break;
				default:
					send_simple_status(fd, type, WV_ERR_BAD_ARG);
					return;
			}

			if (kind == WV_MOUSE_MOVE || kind == WV_MOUSE_DRAG || kind == WV_MOUSE_UP) {
				NSString *js = [NSString stringWithFormat:@"window.__ssDispatchHover && window.__ssDispatchHover(%d,%d);", x, y];
				[tab.webView evaluateJavaScript:js completionHandler:nil];
			}
			send_simple_status(fd, type, WV_OK, [tab statusFlags]);
			return;
		}

		case WV_IPC_SCROLL: {
			if (len < 20) { send_simple_status(fd, type, WV_ERR_BAD_ARG); return; }
			uint32_t tabId = rd_u32_le(p + 0);
			int32_t dx = rd_i32_le(p + 12);
			int32_t dy = rd_i32_le(p + 16);
			WVTab *tab = _tabs[@(tabId)];
			if (!tab) { send_simple_status(fd, type, WV_ERR_BAD_TAB); return; }

			[tab touchActivity];
			CGEventRef cg = CGEventCreateScrollWheelEvent(nullptr, kCGScrollEventUnitPixel, 2, dy, dx);
			if (cg) {
				NSEvent *ev = [NSEvent eventWithCGEvent:cg];
				CFRelease(cg);
				if (ev) [tab.webView scrollWheel:ev];
			}
			send_simple_status(fd, type, WV_OK, [tab statusFlags]);
			return;
		}

		case WV_IPC_KEY: {
			if (len < 20) { send_simple_status(fd, type, WV_ERR_BAD_ARG); return; }
			uint32_t tabId = rd_u32_le(p + 0);
			uint32_t kind = rd_u32_le(p + 4);
			uint32_t mods = rd_u32_le(p + 8);
			uint32_t vkey = rd_u32_le(p + 12);
			uint32_t ch = rd_u32_le(p + 16);
			WVTab *tab = _tabs[@(tabId)];
			if (!tab) { send_simple_status(fd, type, WV_ERR_BAD_TAB); return; }

			[tab touchActivity];
			NSEventModifierFlags nf = map_mac_modifiers(mods);
			MappedKey mk = map_mac_key(vkey, ch, nf);
			NSTimeInterval ts = [[NSProcessInfo processInfo] systemUptime];
			NSInteger wn = tab.window.windowNumber;

			if ((kind == WV_KEY_DOWN || kind == WV_KEY_AUTO) && (nf & NSEventModifierFlagCommand)) {
				if (vkey == 0x08 || ch == 'c' || ch == 'C') {
					[NSApp sendAction:@selector(copy:) to:tab.webView from:nil];
					send_simple_status(fd, type, WV_OK, [tab statusFlags]);
					return;
				}
				if (vkey == 0x09 || ch == 'v' || ch == 'V') {
					[NSApp sendAction:@selector(paste:) to:tab.webView from:nil];
					send_simple_status(fd, type, WV_OK, [tab statusFlags]);
					return;
				}
				if (vkey == 0x07 || ch == 'x' || ch == 'X') {
					[NSApp sendAction:@selector(cut:) to:tab.webView from:nil];
					send_simple_status(fd, type, WV_OK, [tab statusFlags]);
					return;
				}
				if (vkey == 0x00 || ch == 'a' || ch == 'A') {
					[NSApp sendAction:@selector(selectAll:) to:tab.webView from:nil];
					send_simple_status(fd, type, WV_OK, [tab statusFlags]);
					return;
				}
			}

			NSEventType et = (kind == WV_KEY_UP) ? NSEventTypeKeyUp : NSEventTypeKeyDown;
			BOOL repeat = (kind == WV_KEY_AUTO);
			NSEvent *ev = [NSEvent keyEventWithType:et
			                               location:NSZeroPoint
			                          modifierFlags:nf
			                              timestamp:ts
			                           windowNumber:wn
			                                context:nil
			                             characters:mk.chars
			            charactersIgnoringModifiers:mk.chars_ign
			                              isARepeat:repeat
			                                keyCode:mk.mac_vk];
			if (kind == WV_KEY_UP) {
				[tab.webView keyUp:ev];
			} else {
				[tab.webView keyDown:ev];
			}
			send_simple_status(fd, type, WV_OK, [tab statusFlags]);
			return;
		}

		case WV_IPC_GET_STATE: {
			if (len < 4) { send_simple_status(fd, type, WV_ERR_BAD_ARG); return; }
			uint32_t tabId = rd_u32_le(p);
			WVTab *tab = _tabs[@(tabId)];
			if (!tab) { send_simple_status(fd, type, WV_ERR_BAD_TAB); return; }

			std::string url = tab.webView.URL.absoluteString ? tab.webView.URL.absoluteString.UTF8String : "";
			std::string title = tab.webView.title ? tab.webView.title.UTF8String : "";
			std::string hover = tab.hoverHref ? tab.hoverHref.UTF8String : "";
			uint32_t flags = [tab statusFlags];
			uint32_t frameSeq = 0;
			if (tab.shmMap) {
				const WebViewShmHeader *hdr = static_cast<const WebViewShmHeader *>(tab.shmMap);
				frameSeq = __atomic_load_n(&hdr->seq, __ATOMIC_ACQUIRE);
			}
			int progress = static_cast<int>(std::llround(tab.webView.estimatedProgress * 100.0));
			if (progress < 0) progress = 0;
			if (progress > 100) progress = 100;

			std::ostringstream oss;
			oss << "{\"url\":\"" << json_escape(url) << "\""
			    << ",\"title\":\"" << json_escape(title) << "\""
			    << ",\"loading\":" << (tab.webView.isLoading ? "true" : "false")
			    << ",\"progress\":" << progress
			    << ",\"can_back\":" << (tab.webView.canGoBack ? "true" : "false")
			    << ",\"can_fwd\":" << (tab.webView.canGoForward ? "true" : "false")
			    << ",\"muted\":" << (tab.muted ? "true" : "false")
			    << ",\"cursor\":" << tab.cursorCode
			    << ",\"hover\":\"" << json_escape(hover) << "\""
			    << ",\"frame_seq\":" << frameSeq
			    << ",\"w\":" << tab.width
			    << ",\"h\":" << tab.height
			    << "}";
			std::string js = oss.str();
			if (js.size() > NS_WEBVIEW_MAX_STATE_BYTES) {
				/* Trim title/hover gracefully if URL + title exceed 4 KiB budget. */
				std::ostringstream trimmed;
				std::string u_short = url.substr(0, std::min<size_t>(url.size(), 1024));
				std::string t_short = title.substr(0, std::min<size_t>(title.size(), 256));
				std::string h_short = hover.substr(0, std::min<size_t>(hover.size(), 256));
				trimmed << "{\"url\":\"" << json_escape(u_short) << "\""
				        << ",\"title\":\"" << json_escape(t_short) << "\""
				        << ",\"loading\":" << (tab.webView.isLoading ? "true" : "false")
				        << ",\"progress\":" << progress
				        << ",\"can_back\":" << (tab.webView.canGoBack ? "true" : "false")
				        << ",\"can_fwd\":" << (tab.webView.canGoForward ? "true" : "false")
				        << ",\"muted\":" << (tab.muted ? "true" : "false")
				        << ",\"cursor\":" << tab.cursorCode
				        << ",\"hover\":\"" << json_escape(h_short) << "\""
				        << ",\"frame_seq\":" << frameSeq
				        << ",\"w\":" << tab.width
				        << ",\"h\":" << tab.height
				        << "}";
				js = trimmed.str();
				if (js.size() > NS_WEBVIEW_MAX_STATE_BYTES) js.resize(NS_WEBVIEW_MAX_STATE_BYTES);
			}

			std::vector<uint8_t> rsp(16u + js.size());
			wr_u32_le(rsp.data() + 0, WV_OK);
			wr_u32_le(rsp.data() + 4, flags);
			wr_u32_le(rsp.data() + 8, frameSeq);
			wr_u32_le(rsp.data() + 12, static_cast<uint32_t>(js.size()));
			std::memcpy(rsp.data() + 16, js.data(), js.size());
			(void)send_msg_fd(fd, type, rsp.data(), static_cast<uint32_t>(rsp.size()), -1);
			return;
		}

		default:
			send_simple_status(fd, type, WV_ERR_BAD_ARG);
			return;
	}
}

@end

static int connect_unix_socket(const std::string &path) {
	int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0) return -1;
#if defined(SO_NOSIGPIPE)
	int one = 1;
	::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
	struct sockaddr_un addr {};
	addr.sun_family = AF_UNIX;
	if (path.size() >= sizeof(addr.sun_path)) {
		::close(fd);
		return -1;
	}
	std::strncpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path) - 1);
	if (::connect(fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) != 0) {
		::close(fd);
		return -1;
	}
	return fd;
}

int main(int argc, char **argv) {
	@autoreleasepool {
		std::string sockPath;
		std::string profileId;
		bool hasProfileId = false;
		std::string deleteProfileId;
		bool hasDeleteProfileId = false;
		for (int i = 1; i < argc; ++i) {
			if (std::strcmp(argv[i], "--sock") == 0 && i + 1 < argc) {
				sockPath = argv[++i];
			} else if (std::strcmp(argv[i], "--parent-pid") == 0) {
				if (i + 1 >= argc) {
					std::fprintf(stderr, "sheepstation-web-helper: --parent-pid requires a value\n");
					return 2;
				}
				errno = 0;
				char *end = nullptr;
				long v = std::strtol(argv[++i], &end, 10);
				if (errno != 0 || !end || *end != '\0' || v <= 1 || v > INT32_MAX) {
					std::fprintf(stderr, "sheepstation-web-helper: invalid --parent-pid\n");
					return 2;
				}
				g_parent_pid = static_cast<pid_t>(v);
			} else if (std::strcmp(argv[i], "--profile-id") == 0) {
				if (i + 1 >= argc) {
					std::fprintf(stderr, "sheepstation-web-helper: --profile-id requires a value\n");
					return 2;
				}
				profileId = argv[++i];
				hasProfileId = true;
			} else if (std::strcmp(argv[i], "--delete-profile-id") == 0) {
				if (i + 1 >= argc) {
					std::fprintf(stderr, "sheepstation-web-helper: --delete-profile-id requires a value\n");
					return 2;
				}
				deleteProfileId = argv[++i];
				hasDeleteProfileId = true;
			}
		}

		if (hasDeleteProfileId) {
			if (!wv_validate_profile_id(deleteProfileId)) {
				std::fprintf(stderr, "sheepstation-web-helper: invalid --delete-profile-id\n");
				return 2;
			}
			[NSApplication sharedApplication];
			[NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];
			if (@available(macOS 14.0, *)) {
				/* Touching a non-persistent store initializes WTF::RunLoop::main() on macOS;
				 * calling the class method removeDataStoreForIdentifier: cold otherwise crashes
				 * inside WTF::RunLoop::dispatch() with a NULL main runloop lock. */
				(void)[WKWebsiteDataStore nonPersistentDataStore];
				NSUUID *uuid = profile_uuid_from_id(deleteProfileId);
				__block BOOL done = NO;
				__block NSError *removeErr = nil;
				[WKWebsiteDataStore removeDataStoreForIdentifier:uuid completionHandler:^(NSError *error) {
					NSError *captured = error;
					if ([NSThread isMainThread]) {
						removeErr = captured;
						done = YES;
					} else {
						dispatch_async(dispatch_get_main_queue(), ^{
							removeErr = captured;
							done = YES;
						});
					}
				}];
				NSDate *deadline = [NSDate dateWithTimeIntervalSinceNow:5.0];
				while (!done && [deadline timeIntervalSinceNow] > 0) {
					[[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode
					                         beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.05]];
				}
				if (!done) {
					std::fprintf(stderr, "sheepstation-web-helper: timed out removing profile %s\n",
					             deleteProfileId.c_str());
					return 1;
				}
				if (removeErr) {
					std::fprintf(stderr, "sheepstation-web-helper: failed to remove profile %s: %s\n",
					             deleteProfileId.c_str(),
					             removeErr.localizedDescription ? removeErr.localizedDescription.UTF8String : "unknown error");
					return 1;
				}
				return 0;
			}
			std::fprintf(stderr, "sheepstation-web-helper: --delete-profile-id requires macOS 14.0+\n");
			return 1;
		}

		if (sockPath.empty()) {
			std::fprintf(stderr, "sheepstation-web-helper: missing --sock\n");
			return 2;
		}
		if (hasProfileId && !wv_validate_profile_id(profileId)) {
			std::fprintf(stderr,
			             "sheepstation-web-helper: invalid --profile-id; failing closed to ephemeral store\n");
			profileId.clear();
		}
		g_allow_loopback = wv_env_allow_loopback();
		::signal(SIGPIPE, SIG_IGN);

		int sockFd = connect_unix_socket(sockPath);
		if (sockFd < 0) {
			std::fprintf(stderr, "sheepstation-web-helper: failed to connect to %s: %s\n",
			             sockPath.c_str(), std::strerror(errno));
			return 3;
		}
		g_sock_fd.store(sockFd);

		int wakePipe[2] = {-1, -1};
		if (::pipe(wakePipe) != 0) {
			::close(sockFd);
			return 4;
		}
		g_wake_pipe_w.store(wakePipe[1]);

		[NSApplication sharedApplication];
		[NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];

		WKWebsiteDataStore *store = [WKWebsiteDataStore nonPersistentDataStore];
		BOOL persistentProfile = NO;
		if (!profileId.empty()) {
			if (@available(macOS 14.0, *)) {
				NSUUID *uuid = profile_uuid_from_id(profileId);
				store = [WKWebsiteDataStore dataStoreForIdentifier:uuid];
				persistentProfile = YES;
			} else {
				std::fprintf(stderr,
				             "sheepstation-web-helper: --profile-id requires macOS 14.0+; failing closed to ephemeral store\n");
			}
		}

		WVHelperApp *app = [[WVHelperApp alloc] initWithDataStore:store persistent:persistentProfile];
		[app startTimers];

		// kqueue EVFILT_PROC NOTE_EXIT on --parent-pid + self-pipe wake for immediate teardown.
		std::thread watchThread([app, wakeRead = wakePipe[0]]() {
			int kq = ::kqueue();
			if (kq >= 0) {
				struct kevent evs[2];
				int n = 0;
				EV_SET(&evs[n++], static_cast<uintptr_t>(wakeRead), EVFILT_READ, EV_ADD | EV_ENABLE, 0, 0, nullptr);
				if (g_parent_pid > 1) {
					EV_SET(&evs[n++], static_cast<uintptr_t>(g_parent_pid), EVFILT_PROC,
					       EV_ADD | EV_ENABLE | EV_ONESHOT, NOTE_EXIT, 0, nullptr);
				}
				::kevent(kq, evs, n, nullptr, 0, nullptr);

				// Check if parent already exited before kevent armed.
				if (g_parent_pid > 1 && ::kill(g_parent_pid, 0) != 0 && errno == ESRCH) {
					g_shutting_down.store(true);
				} else {
					struct kevent triggered {};
					(void)::kevent(kq, nullptr, 0, &triggered, 1, nullptr);
				}
				::close(kq);
			}
			::close(wakeRead);
			g_shutting_down.store(true);
			dispatch_async(dispatch_get_main_queue(), ^{
				[app shutdownAllAndTerminate];
			});
			// Hard fallback so a wedged WebKit main loop can never orphan helper or WebKit children.
			::usleep(2000000);
			::_exit(0);
		});
		watchThread.detach();

		// Control socket reader thread dispatching commands onto the main runloop.
		std::thread ipcThread([app, sockFd]() {
			uint8_t hdr[8];
			while (!g_shutting_down.load()) {
				if (!recv_all_cancelable(sockFd, hdr, sizeof(hdr))) break;
				uint32_t len = rd_u32_le(hdr);
				uint32_t type = rd_u32_le(hdr + 4);
				if (len > kWebViewIpcMaxPayloadBytes) break;
				std::vector<uint8_t> payload(len);
				if (len > 0 && !recv_all_cancelable(sockFd, payload.data(), len)) break;

				if (type == WV_IPC_SHUTDOWN) {
					send_simple_status(sockFd, type, WV_OK, 0);
					trigger_shutdown_from_bg();
					break;
				}
				const std::vector<uint8_t> *payloadPtr = &payload;
				dispatch_sync(dispatch_get_main_queue(), ^{
					if (!g_shutting_down.load()) {
						[app handleRequestType:type payload:*payloadPtr sockFd:sockFd];
					}
				});
			}
			trigger_shutdown_from_bg();
		});
		ipcThread.detach();

		[NSApp run];
	}
	return 0;
}
