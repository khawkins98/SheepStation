/*
 *  rpc_server.cpp - Emulator control-plane RPC server & VM-safe memory reader
 *
 *  Extracted from main_unix.cpp (#3732). Handlers run on a dedicated
 *  non-blocking poll() RPC server thread (#3812), NOT on the redraw thread,
 *  NOT on the PPC CPU thread, and NOT inside ns_xlate_hle_scope.
 */

#include "sysdeps.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "main.h"
#ifdef __has_include
#if __has_include("ns_diagnostics_gate.h")
#include "ns_diagnostics_gate.h"
#endif
#endif
#ifndef NS_ENABLE_DIAGNOSTICS
#define NS_ENABLE_DIAGNOSTICS 1
#endif
#include "cpu_emulation.h"
#include "rpc.h"
#include "rpc_server.h"
#include "cpu_pace.h"
#include "input_gesture.h"
#include "guest_settings_bridge.h"
#include "../guest_agent_bridge.h"
#include "rpc_mem_guard.h"
#include "audio.h"
#include "webcam.h"
#include "video.h"
#include "adb.h"
#include "disk.h"
#include "extfs.h"
#include "rom_patches.h"
#include "timer.h"
#include "machine_profile.h"
#include "pseudo_kernel.h"
#include "mmio_bus.h"
#include "vm_sleep.h"
#include "host_mapping_probe.h"
#include "paged_mmu.h"
#include "paged_mmu_live.h"
#include "../ui_introspect.h"

#ifdef USE_SDL
#include "my_sdl.h"
#endif

// C2.0: bidirectional RPC server — dedicated non-blocking poll() loop
// supporting up to NS_RPC_MAX_PEERS concurrent control and event-subscriber peers.
rpc_connection_t *ns_rpc_server = NULL;
static char ns_rpc_socket_path[256] = "";
static char ns_rpc_discovery_path[1024] = "rpc_socket";

static constexpr size_t NS_RPC_MAX_PEERS = 8;
static constexpr size_t NS_RPC_MAX_EVENT_QUEUE = 64;

enum class NsRpcPeerRole {
	Control,
	EventSubscriber,
};

struct NsRpcPeer {
	rpc_connection_t *conn = nullptr;
	NsRpcPeerRole role = NsRpcPeerRole::Control;
};

static pthread_t ns_rpc_poll_thread;
static bool ns_rpc_poll_thread_active = false;
static int ns_rpc_wake_pipe[2] = {-1, -1};
static std::atomic<bool> ns_rpc_running{false};
static std::atomic<bool> ns_rpc_stop_requested{false};
static std::atomic<int> ns_rpc_subscriber_count{0};

static std::mutex ns_rpc_event_mutex;
static int ns_rpc_wake_write_fd = -1;
static std::deque<std::string> ns_rpc_event_queue;
static uint64_t ns_rpc_event_seq = 0;

// Set only on the poll thread during rpc_dispatch() on a Control peer.
static NsRpcPeer *ns_rpc_dispatch_peer = nullptr;

// Bounded worker pool for blocking guest-agent RPCs so a slow/absent guest reply
// never stalls the single poll() thread or delays user_input_observed events.
static constexpr int NS_RPC_MAX_AGENT_WORKERS = 4;
struct NsRpcPendingAgentHandoff {
	rpc_connection_t *conn = nullptr;
	std::string req_json;
};
struct NsRpcPendingGestureHandoff {
	rpc_connection_t *conn = nullptr;
	InputGesturePlan plan;
	bool active = false;
};
struct NsRpcAgentWorker {
	std::thread thread;
	std::shared_ptr<std::atomic<bool>> done;
};
static NsRpcPendingAgentHandoff ns_rpc_pending_agent_handoff;
static NsRpcPendingGestureHandoff ns_rpc_pending_gesture_handoff;
static std::mutex ns_rpc_agent_workers_mu;
static std::vector<NsRpcAgentWorker> ns_rpc_agent_workers;
static std::vector<NsRpcPeer> ns_rpc_reattach_peers;
static std::atomic<int> ns_rpc_agent_inflight{0};

static std::atomic<uint64_t> ns_gesture_session_epoch{1};
static std::atomic<uint64_t> ns_gesture_takeover_seq{0};
static std::atomic<uint64_t> ns_gesture_cancel_seq{0};
static std::atomic<bool> ns_gesture_active{false};
static std::atomic<ns_rpc_usb_gesture_obs_fn> ns_gesture_usb_obs_hook{nullptr};

// Relative mode set by RPC (see ns_rpc_handle_mouse_rel_mode) rather than by capture.
static std::atomic<bool> ns_rpc_mouse_rel_mode{false};

extern "C" void ns_rpc_gesture_notify_restart(void) {
	ns_gesture_session_epoch.fetch_add(1, std::memory_order_acq_rel);
	ns_gesture_cancel_seq.fetch_add(1, std::memory_order_acq_rel);
	// VideoPlatformResetForRestart() puts the transport back to the window's capture
	// state later in the same reset, so an RPC-owned relative mode ends here.
	ns_rpc_mouse_rel_mode.store(false, std::memory_order_release);
}

extern "C" void ns_rpc_register_usb_gesture_obs_hook(ns_rpc_usb_gesture_obs_fn fn) {
	ns_gesture_usb_obs_hook.store(fn, std::memory_order_release);
}

static std::atomic<uint64_t> ns_rpc_hibernate_due_ms{0};
static std::atomic<bool> ns_rpc_guest_ready{false};
static std::atomic<uint64_t> ns_rpc_last_user_input_ms{0};

static uint64_t ns_rpc_monotonic_ms(void)
{
	const uint64_t now = (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count();
	return now == 0u ? 1u : now;
}

static void ns_rpc_wake_poll_locked(void)
{
	if (ns_rpc_wake_write_fd < 0)
		return;
	const char byte = 1;
	(void)write(ns_rpc_wake_write_fd, &byte, 1);
}

// Fail closed unless the Unix-domain peer matches our EUID and, when
// NS_CONSOLE_OWNER_PID is configured, matches that exact local process PID.
// Unset/empty NS_CONSOLE_OWNER_PID falls back to same-UID local peers so
// standalone/test callers still work without exposing input to other UIDs.
static bool ns_rpc_authorize_console_peer(rpc_connection_t *conn)
{
	if (rpc_peer_is_same_uid(conn) <= 0)
		return false;
	const char *owner_text = getenv("NS_CONSOLE_OWNER_PID");
	if (!owner_text || !owner_text[0])
		return true;
	char *end = nullptr;
	const long owner = strtol(owner_text, &end, 10);
	if (owner <= 0 || owner > INT32_MAX || !end || *end)
		return false;
	return rpc_peer_is_local_process(conn, static_cast<int>(owner)) > 0;
}

static int ns_rpc_authorize_peer_callback(rpc_connection_t *conn)
{
	return ns_rpc_authorize_console_peer(conn) ? 1 : 0;
}

extern "C" uint32 ns_sheepmem_data_base;
extern "C" uint32 ns_sheepmem_data_size;
extern uint32 ROMEnd;

#if defined(EMULATED_PPC) && EMULATED_PPC
extern bool PagedMmuEnabled(void);
extern "C" int ns_xlate_host_thread_pa(uint32_t ea, uint32_t *pa);
extern "C" uint32_t ns_m18_bootstate_read32(uint32_t ea);
#endif

// These are defined in video_sdl3.cpp (non-static for C2.0 RPC access).
#if defined(USE_SDL_VIDEO) && SDL_VERSION_ATLEAST(3, 0, 0)
#include "../SDL/input_lockout.h"
extern uint32 frame_skip;
extern bool SDLVideoRequestMouseGrab(bool want);
extern bool SDLVideoIsMouseGrabbed(void);
extern bool SDLVideoIsWindowFocused(void);
extern bool SDLVideoEnsureMouseUngrabbedSync(void);
extern bool SDLVideoGetPublishedHostExtent(int *out_width, int *out_height);
extern void SDLVideoConvertHostPointToGuest(int *x, int *y);
extern void SDLVideoRecordAbsoluteMotionTrace(int target_x, int target_y);
extern uint64_t ns_sdl3_present_frame_count(void);
extern bool SDLVideoRequestWindowVisible(bool visible);
extern bool SDLVideoSetManagedTitle(const char *title);
extern bool SDLVideoGetWindowFrame(int *x, int *y, int *w, int *h, bool *position_valid, bool *fullscreen, int *display_w, int *display_h);
extern bool SDLVideoSetWindowFrame(int x, int y, int w, int h, bool set_pos);
extern bool SDLVideoSetFullscreen(int want);
extern bool SDLVideoSetSeamless(int want);
extern bool SDLVideoGetSeamless(void);
extern bool SDLVideoSyncChrome(const char *json);
extern bool SDLVideoRaiseWindow(const char *activation_token);
extern bool SDLVideoYieldActivationToPid(int32_t target_pid);
#endif

#if defined(USE_SDL_VIDEO) && SDL_VERSION_ATLEAST(3, 0, 0)
#include "console_frame.h"
#include <sys/mman.h>
#include <sys/un.h>

static std::mutex ns_console_channel_mutex;
static std::atomic<int> ns_console_peer{-1};
static std::chrono::steady_clock::time_point ns_console_peer_deadline;

static void close_console_frame_channel_locked()
{
	const int peer = ns_console_peer.exchange(-1, std::memory_order_relaxed);
	if (peer >= 0)
		close(peer);
}

void expire_console_frame_channel()
{
	if (ns_console_peer.load(std::memory_order_relaxed) < 0)
		return;
	std::lock_guard<std::mutex> lock(ns_console_channel_mutex);
	const int peer = ns_console_peer.load(std::memory_order_relaxed);
	if (peer < 0)
		return;
	char unused;
	const ssize_t state = recv(peer, &unused, sizeof(unused), MSG_DONTWAIT | MSG_PEEK);
	if (state >= 0 || (errno != EAGAIN && errno != EWOULDBLOCK) ||
	    std::chrono::steady_clock::now() >= ns_console_peer_deadline)
		close_console_frame_channel_locked();
}

static int readonly_console_snapshot(const ConsoleFrame &frame)
{
	char name[31];
#if defined(__APPLE__)
	snprintf(name, sizeof(name), "/ss%08x%08x%08x", arc4random(), arc4random(), arc4random());
#else
	static std::atomic<uint64_t> s_shm_seq{0};
	uint32_t r1 = 0, r2 = 0;
	const int urand = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
	if (urand >= 0) {
		if (read(urand, &r1, sizeof(r1)) != static_cast<ssize_t>(sizeof(r1)))
			r1 = 0;
		if (read(urand, &r2, sizeof(r2)) != static_cast<ssize_t>(sizeof(r2)))
			r2 = 0;
		close(urand);
	}
	const uint64_t seq = s_shm_seq.fetch_add(1, std::memory_order_relaxed);
	snprintf(name, sizeof(name), "/ss%08x%08x%08llx",
	    static_cast<unsigned>(getpid()), r1 ^ r2, static_cast<unsigned long long>(seq & 0xffffffffULL));
#endif
	const int writer = shm_open(name, O_CREAT | O_EXCL | O_RDWR, 0600);
	if (writer < 0)
		return -1;
	const int reader = shm_open(name, O_RDONLY, 0);
	const int unlinked = shm_unlink(name);
	const size_t size = frame.bgra.size() * sizeof(frame.bgra[0]);
	void *mapping = MAP_FAILED;
	if (reader >= 0 && unlinked == 0 && ftruncate(writer, size) == 0)
		mapping = mmap(nullptr, size, PROT_WRITE, MAP_SHARED, writer, 0);
	close(writer);
	if (mapping == MAP_FAILED) {
		if (reader >= 0)
			close(reader);
		return -1;
	}
	memcpy(mapping, frame.bgra.data(), size);
	munmap(mapping, size);
	return reader;
}

static bool send_console_snapshot(const char *path, pid_t owner, uint32_t session,
    const ConsoleFrame &frame)
{
	sockaddr_un addr = {};
	const size_t path_len = strlen(path);
	if (path_len == 0 || path_len >= sizeof(addr.sun_path))
		return false;
	addr.sun_family = AF_UNIX;
	memcpy(addr.sun_path, path, path_len + 1);
#ifdef __APPLE__
	addr.sun_len = SUN_LEN(&addr);
	const socklen_t addr_len = addr.sun_len;
#else
	const socklen_t addr_len = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + path_len + 1);
#endif
	const int channel = socket(AF_UNIX, SOCK_STREAM, 0);
	if (channel < 0)
		return false;
	bool sock_ok = fcntl(channel, F_SETFD, FD_CLOEXEC) == 0 &&
	    fcntl(channel, F_SETFL, O_NONBLOCK) == 0;
#ifdef SO_NOSIGPIPE
	const int yes = 1;
	sock_ok = sock_ok && setsockopt(channel, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes)) == 0;
#endif
	bool peer_ok = false;
	if (sock_ok && connect(channel, reinterpret_cast<sockaddr *>(&addr), addr_len) == 0) {
#if defined(__APPLE__)
		pid_t peer = 0;
		socklen_t peer_size = sizeof(peer);
		uid_t uid = 0;
		gid_t gid = 0;
		peer_ok = getsockopt(channel, SOL_LOCAL, LOCAL_PEERPID, &peer, &peer_size) == 0 &&
		    peer_size == sizeof(peer) && peer == owner &&
		    getpeereid(channel, &uid, &gid) == 0 && uid == geteuid();
#elif defined(__linux__) && defined(SO_PEERCRED)
		struct ucred cred = {};
		socklen_t cred_size = sizeof(cred);
		peer_ok = getsockopt(channel, SOL_SOCKET, SO_PEERCRED, &cred, &cred_size) == 0 &&
		    cred_size == sizeof(cred) && cred.uid == geteuid() && cred.pid == owner;
#endif
	}
	bool sent = false;
	if (peer_ok) {
		const int fd = readonly_console_snapshot(frame);
		if (fd >= 0) {
			ConsoleFrameHeader header = {CONSOLE_FRAME_VERSION, session, frame.generation, frame.sequence, frame.width,
			    frame.height, frame.width * 4u, frame.bgra.size() * 4u};
			iovec iov = {&header, sizeof(header)};
			alignas(cmsghdr) char control[CMSG_SPACE(sizeof(fd))] = {};
			msghdr message = {};
			message.msg_iov = &iov;
			message.msg_iovlen = 1;
			message.msg_control = control;
			message.msg_controllen = sizeof(control);
			cmsghdr *rights = CMSG_FIRSTHDR(&message);
			rights->cmsg_level = SOL_SOCKET;
			rights->cmsg_type = SCM_RIGHTS;
			rights->cmsg_len = CMSG_LEN(sizeof(fd));
			memcpy(CMSG_DATA(rights), &fd, sizeof(fd));
#ifdef MSG_NOSIGNAL
			const int send_flags = MSG_NOSIGNAL;
#else
			const int send_flags = 0;
#endif
			sent = sendmsg(channel, &message, send_flags) == static_cast<ssize_t>(sizeof(header));
			close(fd);
		}
	}
	if (sent) {
		// Darwin can no longer identify LOCAL_PEERPID after the sender
		// disconnects. Keep exactly one peer alive until the app reads and
		// closes its end, or the redraw loop observes the deadline.
		std::lock_guard<std::mutex> lock(ns_console_channel_mutex);
		close_console_frame_channel_locked();
		ns_console_peer_deadline = std::chrono::steady_clock::now() +
		    std::chrono::milliseconds(750);
		ns_console_peer.store(channel, std::memory_order_relaxed);
	} else {
		close(channel);
	}
	return sent;
}

static int console_owner_pid(rpc_connection_t *conn)
{
	const char *owner_text = getenv("NS_CONSOLE_OWNER_PID");
	char *end = nullptr;
	const long owner = owner_text ? strtol(owner_text, &end, 10) : 0;
	if (owner <= 0 || owner > INT32_MAX || !end || *end ||
	    !rpc_peer_is_local_process(conn, static_cast<int>(owner)))
		return 0;
	return static_cast<int>(owner);
}

static int ns_rpc_handle_console_frame(rpc_connection_t *conn)
{
	const long owner = console_frame_enabled() ? console_owner_pid(conn) : 0;
	if (!owner)
		return RPC_ERROR_GENERIC;

	char *path = nullptr;
	uint32_t session = 0;
	if (rpc_method_get_args(conn, RPC_TYPE_UINT32, &session, RPC_TYPE_STRING, &path,
	    RPC_TYPE_INVALID) < 0) {
		free(path);
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	}
	int32_t status = -1;
	ConsoleFrame frame;
	if (session && !take_console_frame(session, frame))
		status = 0;
	else if (session && path && send_console_snapshot(path, static_cast<pid_t>(owner), session, frame)) {
		status = 1;
		static uint64_t reported_generation = 0;
		static uint32_t reported_session = 0;
		if (reported_generation != frame.generation || reported_session != session) {
			reported_generation = frame.generation;
			reported_session = session;
			fprintf(stderr, "[CONSOLE-FRAME] source=sdl3-ati pid=%d owner=%ld session=%u generation=%llu sequence=%llu width=%u height=%u\n",
			    getpid(), owner, session, static_cast<unsigned long long>(frame.generation),
			    static_cast<unsigned long long>(frame.sequence), frame.width, frame.height);
		}
	}
	free(path);
	return rpc_method_send_reply(conn, RPC_TYPE_INT32, status, RPC_TYPE_INVALID);
}
#endif

#if defined(USE_SDL_VIDEO) && SDL_VERSION_ATLEAST(3, 0, 0)
static int ns_rpc_handle_input_lockout(rpc_connection_t *conn) {
	int32_t val;
	if (rpc_method_get_args(conn, RPC_TYPE_INT32, &val, RPC_TYPE_INVALID) < 0)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	ns_input_lockout_set(val != 0);
	fprintf(stderr, "[RPC] input_lockout → %s\n", ns_input_lockout_enabled() ? "ON" : "OFF");
	return rpc_method_send_reply(conn, RPC_TYPE_INVALID);
}

static int ns_rpc_handle_frameskip(rpc_connection_t *conn) {
	int32_t val;
	if (rpc_method_get_args(conn, RPC_TYPE_INT32, &val, RPC_TYPE_INVALID) < 0)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	__atomic_store_n(&frame_skip, (uint32)val, __ATOMIC_RELAXED);
	fprintf(stderr, "[RPC] frameskip → %u\n", (unsigned)val);
	return rpc_method_send_reply(conn, RPC_TYPE_INVALID);
}

static int ns_rpc_handle_mouse_grab(rpc_connection_t *conn) {
	int32_t val;
	if (rpc_method_get_args(conn, RPC_TYPE_INT32, &val, RPC_TYPE_INVALID) < 0)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	if (!SDLVideoRequestMouseGrab(val != 0))
		return RPC_ERROR_GENERIC;
	fprintf(stderr, "[RPC] mouse_grab request → %s\n", val ? "ON" : "OFF");
	// A void method is completed by rpc_dispatch()'s ACK. Do not send a
	// separate empty reply frame: invoke_int32 clients correctly wait for ACK.
	return RPC_ERROR_NO_ERROR;
}

/* #1128: deliver RELATIVE pointer deltas at the same seam a grabbed SDL window feeds.
 *
 * Why this exists rather than a unit test: VNC carries ABSOLUTE targets, so before this
 * no headless harness could exercise the relative transport at all -- and that is exactly
 * the path on which host motion stops reaching the guest. A gate that can only drive the
 * working path is not coverage. Going through HostMouseMoved keeps the test on the real
 * transport (accumulator, over-cap policy, autopoll drain, ADB Talk) rather than a mock.
 *
 * The caller must grab first (RPC_METHOD_MOUSE_GRAB): grabbing is what puts adb.cpp into
 * relative mode, and deltas injected while absolute would be read as targets.
 *
 * Host-side input only. It moves the mouse exactly as a hand would; it writes no guest
 * cursor state and must never be used to make a pointer appear to move. */
static int ns_rpc_handle_mouse_motion_rel(rpc_connection_t *conn) {
	int32_t dx = 0, dy = 0;
	if (rpc_method_get_args(conn, RPC_TYPE_INT32, &dx,
	                        RPC_TYPE_INT32, &dy, RPC_TYPE_INVALID) < 0)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	/* Bound each delta: a real mouse cannot report an arbitrary jump, and an unbounded
	 * value would exercise the over-cap discard path instead of ordinary motion. */
	const int32_t LIMIT = 512;
	if (dx > LIMIT) dx = LIMIT; else if (dx < -LIMIT) dx = -LIMIT;
	if (dy > LIMIT) dy = LIMIT; else if (dy < -LIMIT) dy = -LIMIT;
	HostMouseMoved((int)dx, (int)dy);
	return RPC_ERROR_NO_ERROR;
}

/* #1128: enter/leave RELATIVE pointer mode without a window.
 *
 * A grab is what normally turns relative mode on, and a grab needs an SDL window --
 * so a headless run could not enter the relative transport at all. Measured
 * 2026-08-23: after RPC_METHOD_MOUSE_GRAB the motion trace still reported "no
 * grabbed-path motion recorded (ungrabbed motion events seen: 35)" and the injected
 * deltas were consumed as ABSOLUTE targets. So `[input] mouse capture=ON source=rpc`
 * certifies that a capture was REQUESTED, not that the relative transport is live --
 * a marker meaning less than it looks like, which is worth stating where it is used.
 *
 * This performs the same call driver_base::adapt_to_video_mode() makes on grab, so a
 * test drives the real mode switch rather than simulating its effects. */
static int ns_rpc_handle_mouse_rel_mode(rpc_connection_t *conn) {
	int32_t val;
	if (rpc_method_get_args(conn, RPC_TYPE_INT32, &val, RPC_TYPE_INVALID) < 0)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	ns_rpc_mouse_rel_mode.store(val != 0, std::memory_order_release);
	HostMouseSetRelMode(val != 0);
	fprintf(stderr, "[input] mouse relative mode → %s (source=rpc)\n",
	        val ? "ON" : "OFF");
	return RPC_ERROR_NO_ERROR;
}

#if NS_ENABLE_DIAGNOSTICS
static int ns_rpc_handle_input_trace_phase(rpc_connection_t *conn) {
	int32_t phase = 0;
	if (rpc_method_get_args(conn, RPC_TYPE_INT32, &phase, RPC_TYPE_INVALID) < 0 ||
	    phase < 0)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	ns_dr_input_trace_phase_arm((uint32)phase);
	fprintf(stderr, "[INPUT-TRACE] phase=%d armed by RPC (observer-only)\n", phase);
	return RPC_ERROR_NO_ERROR;
}

#endif
static int ns_rpc_handle_input_cursor_point(rpc_connection_t *conn) {
#if defined(EMULATED_PPC) && EMULATED_PPC
	const uint32_t mtemp = ns_m18_bootstate_read32(0x0828u);
#else
	const uint32_t mtemp = 0xffffffffu;
#endif
	char point[48];
	if (mtemp == 0xffffffffu)
		snprintf(point, sizeof(point), "unreadable");
	else
		snprintf(point, sizeof(point), "%d,%d",
		         (int)(int16_t)(mtemp & 0xffffu),
		         (int)(int16_t)(mtemp >> 16));
	return rpc_method_send_reply(conn, RPC_TYPE_STRING, point, RPC_TYPE_INVALID);
}

static bool ns_rpc_input_trace_enabled(void) {
	const char *host_trace = getenv("NS_HOST_INPUT_TRACE");
	if (host_trace && host_trace[0] && host_trace[0] != '0')
		return true;
	const char *vnc_trace = getenv("NS_VNC_INPUT_TRACE");
	return vnc_trace && vnc_trace[0] && vnc_trace[0] != '0';
}

// Console input RPCs (56-58). Like ns_rpc_handle_mouse_motion_rel(), these are
// authenticated console-owner channels and intentionally pass through when
// NS_INPUT_LOCKOUT blocks physical SDL window events.
static int ns_rpc_handle_input_pointer(rpc_connection_t *conn) {
	if (!ns_rpc_authorize_console_peer(conn))
		return RPC_ERROR_GENERIC;
	int32_t x = 0, y = 0;
	if (rpc_method_get_args(conn, RPC_TYPE_INT32, &x,
	                        RPC_TYPE_INT32, &y, RPC_TYPE_INVALID) < 0)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	if (x < 0 || x > 4096 || y < 0 || y > 4096)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;

	bool leave_rel = ns_rpc_mouse_rel_mode.exchange(false, std::memory_order_acq_rel);
#if defined(USE_SDL_VIDEO) && SDL_VERSION_ATLEAST(3, 0, 0)
	if (SDLVideoIsMouseGrabbed()) {
		// Un-grab synchronously on the SDL main thread so drv->ungrab_mouse()
		// completes HostMouseSetRelMode(false) BEFORE HostMouseMoved(); an async
		// ungrab would fire later and reset absolute_valid/guest_valid (#3815).
		if (!SDLVideoEnsureMouseUngrabbedSync())
			leave_rel = true;
	}
#endif
	// Only switch out of relative mode when active without an already-completed
	// synchronous ungrab; unconditional calls reset USB HID absolute state.
	if (leave_rel)
		HostMouseSetRelMode(false);

	int target_x = static_cast<int>(x);
	int target_y = static_cast<int>(y);
#if defined(USE_SDL_VIDEO) && SDL_VERSION_ATLEAST(3, 0, 0)
	SDLVideoConvertHostPointToGuest(&target_x, &target_y);
#endif
	HostMouseMoved(target_x, target_y);
#if defined(USE_SDL_VIDEO) && SDL_VERSION_ATLEAST(3, 0, 0)
	SDLVideoRecordAbsoluteMotionTrace(target_x, target_y);
#endif
	return RPC_ERROR_NO_ERROR;
}

static int ns_rpc_handle_input_button(rpc_connection_t *conn) {
	if (!ns_rpc_authorize_console_peer(conn))
		return RPC_ERROR_GENERIC;
	int32_t button = -1, down = -1;
	if (rpc_method_get_args(conn, RPC_TYPE_INT32, &button,
	                        RPC_TYPE_INT32, &down, RPC_TYPE_INVALID) < 0)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	if (button < 0 || button > 2 || (down != 0 && down != 1))
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;

	NSATIRepaintLedgerMarkAction(down ? "mouse-down" : "mouse-up",
	                             static_cast<uint32>(button));
	if (ns_rpc_input_trace_enabled()) {
		const int sdl_button = button == 0 ? 1 : (button == 1 ? 3 : 2);
		fprintf(stderr, "[input] RPC mouse %s sdl=%d mac=%d\n",
		        down ? "down" : "up", sdl_button, static_cast<int>(button));
	}
	(down ? HostMouseDown : HostMouseUp)(static_cast<int>(button));
	return RPC_ERROR_NO_ERROR;
}

static int ns_rpc_handle_input_key(rpc_connection_t *conn) {
	if (!ns_rpc_authorize_console_peer(conn))
		return RPC_ERROR_GENERIC;
	int32_t mac_keycode = -1, down = -1;
	if (rpc_method_get_args(conn, RPC_TYPE_INT32, &mac_keycode,
	                        RPC_TYPE_INT32, &down, RPC_TYPE_INVALID) < 0)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	if (mac_keycode < 0 || mac_keycode > 0x7f || (down != 0 && down != 1))
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;

	NSATIRepaintLedgerMarkAction(down ? "key-down" : "key-up",
	                             static_cast<uint32>(mac_keycode));
	if (ns_rpc_input_trace_enabled())
		fprintf(stderr, "[input] RPC key %s mac=0x%02x\n",
		        down ? "down" : "up", static_cast<unsigned>(mac_keycode));
	(down ? ADBKeyDown : ADBKeyUp)(static_cast<int>(mac_keycode));
	return RPC_ERROR_NO_ERROR;
}

static int ns_rpc_handle_window_visible(rpc_connection_t *conn) {
	int32_t val;
	if (rpc_method_get_args(conn, RPC_TYPE_INT32, &val, RPC_TYPE_INVALID) < 0)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	if (!SDLVideoRequestWindowVisible(val != 0))
		return RPC_ERROR_GENERIC;
	fprintf(stderr, "[RPC] native fallback visibility request → %s\n",
	        val ? "shown" : "hidden");
	return RPC_ERROR_NO_ERROR;
}

static int ns_rpc_handle_display_size(rpc_connection_t *conn) {
	int32_t width, height;
	if (rpc_method_get_args(conn,
	                        RPC_TYPE_INT32, &width,
	                        RPC_TYPE_INT32, &height,
	                        RPC_TYPE_INVALID) < 0)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	if (width < 320 || height < 240 || width > 8192 || height > 8192)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	const int diagnostic = VideoArmDiagnosticDMTransaction();
	if (diagnostic == 0)
		VideoRequestDynamicMode((int)width, (int)height);
	fprintf(stderr, "[RPC] settled Console viewport -> %dx%d (%s)\n",
	        (int)width, (int)height,
	        diagnostic > 0 ? "diagnostic DM one-shot armed" :
	        diagnostic < 0 ? "diagnostic DM one-shot refused" :
	        VideoDynamicModeEnabled() ? "queued" : "resize following disabled");
	return RPC_ERROR_NO_ERROR;
}

static int ns_rpc_handle_display_resize(rpc_connection_t *conn) {
	int32_t action, width, height;
	uint32_t ticket;
	if (rpc_method_get_args(conn, RPC_TYPE_INT32, &action, RPC_TYPE_UINT32, &ticket,
	                        RPC_TYPE_INT32, &width, RPC_TYPE_INT32, &height, RPC_TYPE_INVALID) < 0 ||
	    action < 0 || action > 4 ||
	    ((action == 1 || action == 4) && (width < 320 || width > 8192 || height < 240 || height > 8192)))
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	// This thread publishes host intent only. Guest Status and Display Manager
	// stay on the existing CPU task seam, so a preview cannot change the screen.
	char reply[8192];
	VideoDisplayResizeCommand(action, ticket, width, height, reply, sizeof reply);
	return rpc_method_send_reply(conn, RPC_TYPE_STRING, reply, RPC_TYPE_INVALID);
}

static int ns_rpc_handle_set_window_title(rpc_connection_t *conn) {
	char *title = nullptr;
	if (rpc_method_get_args(conn, RPC_TYPE_STRING, &title, RPC_TYPE_INVALID) < 0) {
		free(title);
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	}
	const bool ok = title && SDLVideoSetManagedTitle(title);
	free(title);
	return ok ? RPC_ERROR_NO_ERROR : RPC_ERROR_GENERIC;
}

static int ns_rpc_handle_get_window_frame(rpc_connection_t *conn) {
	if (rpc_method_get_args(conn, RPC_TYPE_INVALID) < 0)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	int x = 0, y = 0, w = 0, h = 0, dw = 0, dh = 0;
	bool position_valid = false, fullscreen = false;
	if (!SDLVideoGetWindowFrame(&x, &y, &w, &h, &position_valid, &fullscreen, &dw, &dh))
		return RPC_ERROR_GENERIC;
	char buf[320];
	snprintf(buf, sizeof(buf),
	         "{\"x\":%d,\"y\":%d,\"width\":%d,\"height\":%d,"
	         "\"position_valid\":%s,\"fullscreen\":%s,"
	         "\"display_width\":%d,\"display_height\":%d}",
	         x, y, w, h,
	         position_valid ? "true" : "false",
	         fullscreen ? "true" : "false",
	         dw, dh);
	return rpc_method_send_reply(conn, RPC_TYPE_STRING, buf, RPC_TYPE_INVALID);
}

static int ns_rpc_handle_set_window_frame(rpc_connection_t *conn) {
	int32_t x = 0, y = 0, w = 0, h = 0, set_pos = 0;
	if (rpc_method_get_args(conn,
	                        RPC_TYPE_INT32, &x,
	                        RPC_TYPE_INT32, &y,
	                        RPC_TYPE_INT32, &w,
	                        RPC_TYPE_INT32, &h,
	                        RPC_TYPE_INT32, &set_pos,
	                        RPC_TYPE_INVALID) < 0)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	if (!SDLVideoSetWindowFrame(x, y, w, h, set_pos != 0))
		return RPC_ERROR_GENERIC;
	return RPC_ERROR_NO_ERROR;
}

static int ns_rpc_handle_set_fullscreen(rpc_connection_t *conn) {
	int32_t want = 0;
	if (rpc_method_get_args(conn, RPC_TYPE_INT32, &want, RPC_TYPE_INVALID) < 0 ||
	    want < -1 || want > 1)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	if (!SDLVideoSetFullscreen(want))
		return RPC_ERROR_GENERIC;
	return RPC_ERROR_NO_ERROR;
}

static int ns_rpc_handle_set_seamless(rpc_connection_t *conn) {
	int32_t want = 0;
	if (rpc_method_get_args(conn, RPC_TYPE_INT32, &want, RPC_TYPE_INVALID) < 0 ||
	    want < -1 || want > 1)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	const bool ok = SDLVideoSetSeamless(want);
	char reply[64];
	snprintf(reply, sizeof(reply), "{\"ok\":%s,\"seamless\":%s}",
	         ok ? "true" : "false",
	         SDLVideoGetSeamless() ? "true" : "false");
	return rpc_method_send_reply(conn, RPC_TYPE_STRING, reply, RPC_TYPE_INVALID);
}

static int ns_rpc_handle_get_seamless(rpc_connection_t *conn) {
	if (rpc_method_get_args(conn, RPC_TYPE_INVALID) < 0)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	char reply[48];
	snprintf(reply, sizeof(reply), "{\"seamless\":%s}",
	         SDLVideoGetSeamless() ? "true" : "false");
	return rpc_method_send_reply(conn, RPC_TYPE_STRING, reply, RPC_TYPE_INVALID);
}

static int ns_rpc_handle_sync_chrome(rpc_connection_t *conn) {
	char *json = nullptr;
	if (rpc_method_get_args(conn, RPC_TYPE_STRING, &json, RPC_TYPE_INVALID) < 0) {
		free(json);
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	}
	const bool ok = SDLVideoSyncChrome(json ? json : "{}");
	free(json);
	return ok ? RPC_ERROR_NO_ERROR : RPC_ERROR_GENERIC;
}

static int ns_rpc_handle_raise_window(rpc_connection_t *conn) {
	char *token = nullptr;
	if (rpc_method_get_optional_string_arg(conn, &token) < 0) {
		free(token);
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	}
	const bool ok = SDLVideoRaiseWindow(token ? token : "");
	free(token);
	return ok ? RPC_ERROR_NO_ERROR : RPC_ERROR_GENERIC;
}
#endif

static std::atomic<int> s_process_cpu_pct{0};
static std::mutex s_cpu_sample_mutex;
static bool s_cpu_sample_init = false;
static std::chrono::steady_clock::time_point s_cpu_last_wall;
static uint64_t s_cpu_last_us = 0;

int ns_process_cpu_percent(void) {
	return s_process_cpu_pct.load(std::memory_order_relaxed);
}

int ns_sample_process_cpu_percent(void) {
	std::lock_guard<std::mutex> lock(s_cpu_sample_mutex);
	struct rusage ru = {};
	if (getrusage(RUSAGE_SELF, &ru) != 0)
		return s_process_cpu_pct.load(std::memory_order_relaxed);
	const uint64_t cpu_us =
	    static_cast<uint64_t>(ru.ru_utime.tv_sec) * 1000000ULL +
	    static_cast<uint64_t>(ru.ru_utime.tv_usec) +
	    static_cast<uint64_t>(ru.ru_stime.tv_sec) * 1000000ULL +
	    static_cast<uint64_t>(ru.ru_stime.tv_usec);
	const auto now = std::chrono::steady_clock::now();
	if (!s_cpu_sample_init) {
		s_cpu_sample_init = true;
		s_cpu_last_wall = now;
		s_cpu_last_us = cpu_us;
		return 0;
	}
	const auto wall_us =
	    std::chrono::duration_cast<std::chrono::microseconds>(now - s_cpu_last_wall).count();
	if (wall_us < 500000)
		return s_process_cpu_pct.load(std::memory_order_relaxed);
	const uint64_t d_cpu = cpu_us >= s_cpu_last_us ? (cpu_us - s_cpu_last_us) : 0;
	int pct = static_cast<int>((d_cpu * 100ULL) / static_cast<uint64_t>(wall_us));
	if (pct < 0)
		pct = 0;
	if (pct > 999)
		pct = 999;
	s_cpu_last_wall = now;
	s_cpu_last_us = cpu_us;
	s_process_cpu_pct.store(pct, std::memory_order_relaxed);
	return pct;
}

// #1041: SDL2/SDL3 audio journey harness support -- see RPC_METHOD_AUDIO_MUTE's
// contract comment in rpc.h for why this is a host injection rather than a
// guest-UI click, and what it does and does not certify.
#if NS_ENABLE_DIAGNOSTICS
static int ns_rpc_handle_audio_mute(rpc_connection_t *conn) {
	int32_t val;
	if (rpc_method_get_args(conn, RPC_TYPE_INT32, &val, RPC_TYPE_INVALID) < 0)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	audio_set_main_mute(val != 0);
	fprintf(stderr, "[RPC] audio_mute request → %s (mute_source=rpc-hle-seam)\n",
	        val ? "ON" : "OFF");
	// A void method is completed by rpc_dispatch()'s ACK. Do not send a
	// separate empty reply frame: invoke_int32 clients correctly wait for ACK.
	return RPC_ERROR_NO_ERROR;
}

#endif
static int ns_rpc_handle_host_audio_quiet(rpc_connection_t *conn) {
	int32_t val = 0;
	if (rpc_method_get_args(conn, RPC_TYPE_INT32, &val, RPC_TYPE_INVALID) < 0)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	audio_set_host_rpc_quiet(val != 0);
	ns_guest_settings_set_live_flag(NS_GS_FLAG_HOST_AUDIO_MUTED, val != 0 ? 1 : 0);
	fprintf(stderr, "[RPC] host_audio_quiet → %s\n", val ? "ON" : "OFF");
	return RPC_ERROR_NO_ERROR;
}

static void append_json_escaped(std::string &out, const char *s) {
	if (!s)
		return;
	for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
		switch (*p) {
			case '\\': out += "\\\\"; break;
			case '"':  out += "\\\""; break;
			case '\b': out += "\\b"; break;
			case '\f': out += "\\f"; break;
			case '\n': out += "\\n"; break;
			case '\r': out += "\\r"; break;
			case '\t': out += "\\t"; break;
			default:
				if (*p < 0x20) {
					char hex[8];
					snprintf(hex, sizeof(hex), "\\u%04x", (unsigned)*p);
					out += hex;
				} else {
					out.push_back((char)*p);
				}
		}
	}
}

static std::string ns_rpc_build_media_capture_json(bool include_ok, bool ok) {
	bool mic_enabled = false;
	bool mic_active = false;
	bool camera_enabled = false;
	bool camera_active = false;
	char mic_device[256] = "";
	char camera_device[256] = "";
	bool unused_audio_cam = false;
	char unused_audio_cam_dev[16] = "";
	audio_in_get_runtime_capture(&mic_enabled, &mic_active, mic_device, sizeof(mic_device),
	                             &unused_audio_cam, unused_audio_cam_dev, sizeof(unused_audio_cam_dev));
	webcam_get_runtime_capture(&camera_enabled, &camera_active,
	                           camera_device, sizeof(camera_device));
	const bool restart_required = mic_enabled && !SoundInFeatureEnabled();
	std::string reply = "{";
	if (include_ok) {
		reply += "\"ok\":";
		reply += ok ? "true," : "false,";
	}
	reply += "\"mic_enabled\":";
	reply += mic_enabled ? "true" : "false";
	reply += ",\"mic_active\":";
	reply += mic_active ? "true" : "false";
	reply += ",\"mic_device\":\"";
	append_json_escaped(reply, mic_device);
	reply += "\",\"camera_enabled\":";
	reply += camera_enabled ? "true" : "false";
	reply += ",\"camera_active\":";
	reply += camera_active ? "true" : "false";
	reply += ",\"camera_device\":\"";
	append_json_escaped(reply, camera_device);
	reply += "\",\"restart_required\":";
	reply += restart_required ? "true}" : "false}";
	return reply;
}

static int ns_rpc_handle_set_media_capture(rpc_connection_t *conn) {
	int32_t mic_enabled = 0;
	char *mic_device = nullptr;
	int32_t camera_enabled = 0;
	char *camera_device = nullptr;
	if (rpc_method_get_args(conn,
	                        RPC_TYPE_INT32, &mic_enabled,
	                        RPC_TYPE_STRING, &mic_device,
	                        RPC_TYPE_INT32, &camera_enabled,
	                        RPC_TYPE_STRING, &camera_device,
	                        RPC_TYPE_INVALID) < 0) {
		free(mic_device);
		free(camera_device);
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	}
	const bool mic_ok = audio_in_set_runtime_capture(
	    mic_enabled != 0, mic_device ? mic_device : "",
	    camera_enabled != 0, camera_device ? camera_device : "");
	const bool cam_ok = webcam_set_runtime_capture(
	    camera_enabled != 0, camera_device ? camera_device : "");
	const bool ok = mic_ok && cam_ok;
	free(mic_device);
	free(camera_device);
	std::string reply = ns_rpc_build_media_capture_json(true, ok);
	return rpc_method_send_reply(conn, RPC_TYPE_STRING, reply.c_str(), RPC_TYPE_INVALID);
}

static int ns_rpc_handle_get_media_capture(rpc_connection_t *conn) {
	if (rpc_method_get_args(conn, RPC_TYPE_INVALID) < 0)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	std::string reply = ns_rpc_build_media_capture_json(false, true);
	return rpc_method_send_reply(conn, RPC_TYPE_STRING, reply.c_str(), RPC_TYPE_INVALID);
}

static int ns_rpc_handle_set_vm_sleep(rpc_connection_t *conn) {
	int32_t sleeping_val = 0;
	char *reason = nullptr;
	if (rpc_method_get_args(conn, RPC_TYPE_INT32, &sleeping_val,
	                        RPC_TYPE_STRING, &reason, RPC_TYPE_INVALID) < 0) {
		free(reason);
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	}
	const bool ok = ns_vm_sleep_set(sleeping_val != 0,
	                                (reason && reason[0]) ? reason : "rpc", 5000u);
	free(reason);
	char reply[96];
	snprintf(reply, sizeof(reply), "{\"ok\":%s,\"sleeping\":%s}",
	         ok ? "true" : "false",
	         ns_vm_sleep_is_active() ? "true" : "false");
	return rpc_method_send_reply(conn, RPC_TYPE_STRING, reply, RPC_TYPE_INVALID);
}

static int ns_rpc_handle_get_vm_sleep(rpc_connection_t *conn) {
	rpc_method_get_args(conn, RPC_TYPE_INVALID);
	char reply[64];
	snprintf(reply, sizeof(reply), "{\"sleeping\":%s}",
	         ns_vm_sleep_is_active() ? "true" : "false");
	return rpc_method_send_reply(conn, RPC_TYPE_STRING, reply, RPC_TYPE_INVALID);
}

static int ns_rpc_handle_sync_guest_status(rpc_connection_t *conn) {
	if (!ns_rpc_authorize_console_peer(conn))
		return RPC_ERROR_GENERIC;
	int32_t word0 = 0;
	int32_t word1 = 0;
	int32_t word2 = 0;
	if (rpc_method_get_args(conn, RPC_TYPE_INT32, &word0, RPC_TYPE_INT32, &word1,
	                        RPC_TYPE_INT32, &word2, RPC_TYPE_INVALID) < 0)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	ns_guest_settings_set_snapshot(static_cast<uint32_t>(word0),
	                               static_cast<uint32_t>(word1),
	                               static_cast<uint32_t>(word2));
	return RPC_ERROR_NO_ERROR;
}

static int ns_rpc_handle_sync_guest_name(rpc_connection_t *conn) {
	if (!ns_rpc_authorize_console_peer(conn))
		return RPC_ERROR_GENERIC;
	char *name = nullptr;
	if (rpc_method_get_args(conn, RPC_TYPE_STRING, &name, RPC_TYPE_INVALID) < 0) {
		free(name);
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	}
	ns_guest_settings_set_vm_name(name ? name : "");
	free(name);
	return RPC_ERROR_NO_ERROR;
}

static int ns_rpc_handle_yield_activation(rpc_connection_t *conn) {
	if (!ns_rpc_authorize_console_peer(conn))
		return RPC_ERROR_GENERIC;
	int32_t target_pid = 0;
	if (rpc_method_get_args(conn, RPC_TYPE_INT32, &target_pid, RPC_TYPE_INVALID) < 0 ||
	    target_pid <= 0)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	const char *owner_text = getenv("NS_CONSOLE_OWNER_PID");
	if (owner_text && owner_text[0]) {
		char *end = nullptr;
		const long owner = strtol(owner_text, &end, 10);
		if (owner <= 0 || owner > INT32_MAX || !end || *end || target_pid != owner)
			return RPC_ERROR_GENERIC;
	}
#if defined(USE_SDL_VIDEO) && SDL_VERSION_ATLEAST(3, 0, 0)
	(void)SDLVideoYieldActivationToPid(target_pid);
#else
	(void)target_pid;
#endif
	return RPC_ERROR_NO_ERROR;
}

static int ns_rpc_handle_save_snapshot(rpc_connection_t *conn) {
	char *output_dir = nullptr;
	int32_t clock_policy_mode = 0;
	if (rpc_method_get_args(conn, RPC_TYPE_STRING, &output_dir,
	                        RPC_TYPE_INT32, &clock_policy_mode,
	                        RPC_TYPE_INVALID) < 0) {
		free(output_dir);
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	}
	char reply[4096];
	reply[0] = '\0';
	if (!output_dir || !output_dir[0]) {
		snprintf(reply, sizeof(reply),
		         "{\"ok\":false,\"error\":\"output_dir must be non-empty\"}");
	} else if ((clock_policy_mode & ~3) != 0) {
		snprintf(reply, sizeof(reply),
		         "{\"ok\":false,\"error\":\"invalid clock_policy_mode (expected bit0=resync_rtc, bit1=keep_quiesced)\"}");
	} else {
		(void)ns_guest_agent_prepare_snapshot_quiesce();
		(void)ss_vm_snapshot_save(output_dir, (int)clock_policy_mode,
		                          reply, sizeof(reply));
		if (!reply[0]) {
			snprintf(reply, sizeof(reply),
			         "{\"ok\":false,\"error\":\"snapshot save failed\"}");
		}
	}
	free(output_dir);
	return rpc_method_send_reply(conn, RPC_TYPE_STRING, reply, RPC_TYPE_INVALID);
}

static int ns_rpc_handle_get_snapshot_status(rpc_connection_t *conn) {
	rpc_method_get_args(conn, RPC_TYPE_INVALID);
	bool restoring = false;
	bool restore_completed = false;
	ss_vm_snapshot_restore_status(&restoring, &restore_completed);
	char reply[96];
	snprintf(reply, sizeof(reply),
	         "{\"restoring\":%s,\"restore_completed\":%s}",
	         restoring ? "true" : "false",
	         restore_completed ? "true" : "false");
	return rpc_method_send_reply(conn, RPC_TYPE_STRING, reply, RPC_TYPE_INVALID);
}

static int ns_rpc_handle_get_stats(rpc_connection_t *conn) {
	rpc_method_get_args(conn, RPC_TYPE_INVALID);
	const int cpu_pct = ns_sample_process_cpu_percent();
	NSConsoleStatsSnapshot console_stats = {};
	ns_console_get_stats_snapshot(&console_stats);
	const uint64_t optical_reads =
	    console_stats.shared_optical_reads + console_stats.standalone_optical_reads;
	const uint64_t guest_ejects =
	    console_stats.shared_guest_ejects + console_stats.standalone_guest_ejects;
#if defined(USE_SDL_VIDEO) && SDL_VERSION_ATLEAST(3, 0, 0)
	const uint64_t present_frames = ns_sdl3_present_frame_count();
#else
	const uint64_t present_frames = 0;
#endif
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	int blocks = 0, pool_size = 0;
	size_t cache_used = 0, cache_total = 0;
	extern void ppc_jit_aarch64_get_stats(int*, int*, size_t*, size_t*);
	ppc_jit_aarch64_get_stats(&blocks, &pool_size, &cache_used, &cache_total);
	uint64 requested_epoch = 0, applied_epoch = 0, generation = 0;
	int phase_state = 0;
	extern void ppc_jit_aarch64_profile_phase_status(uint64 *, uint64 *, int *, uint64 *);
	ppc_jit_aarch64_profile_phase_status(&requested_epoch, &applied_epoch,
	                                      &phase_state, &generation);
	const char *phase = phase_state == 1 ? "active" :
	                    phase_state == 2 ? "frozen" : "idle";
	uint64_t ati_hostdata_default_observed = 0;
	uint64_t ati_hostdata_default_invalid = 0;
	NSAtiHostdataRpcSnapshot ati_hostdata = {};
	ns_ati_hostdata_rpc_snapshot(&ati_hostdata);
	ati_hostdata_default_observed = ati_hostdata.observed;
	ati_hostdata_default_invalid = ati_hostdata.invalid;
	// This line grows every time a counter is added to it (most recently
	// present_frames); a too-small buffer would truncate silently and drop
	// trailing fields from what SiliconSheep parses as a key=value stream,
	// so keep generous headroom rather than sizing to the current field set.
	char buf[1536];
	snprintf(buf, sizeof buf,
	         "blocks=%d pool=%d cache=%zu/%zuK profile_requested_epoch=%llu "
	         "profile_applied_epoch=%llu profile_state=%s cache_generation=%llu "
	         "system_reads=%llu system_writes=%llu exchange_reads=%llu "
	         "exchange_writes=%llu optical_reads=%llu guest_ejects=%llu "
	         "present_frames=%llu "
	         "ati_hostdata_default_observed=%llu "
	         "ati_hostdata_default_invalid=%llu "
	         "ati_hostdata_default_considered=%llu "
	         "ati_hostdata_default_accepted=%llu "
	         "ati_hostdata_default_rejected=%llu "
	         "ati_hostdata_default_sink_rejected=%llu "
	         "ati_hostdata_default_readback=%llu "
	         "ati_hostdata_default_readback_mismatch=%llu "
	         "ati_hostdata_default_bytes_changed=%llu "
	         "ati_hostdata_default_mismatched_bytes=%llu "
	         "ready=%s "
	         "machine_capability=%s "
	         "cpu_pct=%d",
	         blocks, pool_size, cache_used/1024, cache_total/1024,
	         (unsigned long long)requested_epoch,
	         (unsigned long long)applied_epoch, phase,
	         (unsigned long long)generation,
	         (unsigned long long)console_stats.system_reads,
	         (unsigned long long)console_stats.system_writes,
	         (unsigned long long)console_stats.exchange_reads,
	         (unsigned long long)console_stats.exchange_writes,
	         (unsigned long long)optical_reads,
	         (unsigned long long)guest_ejects,
	         (unsigned long long)present_frames,
	         (unsigned long long)ati_hostdata_default_observed,
	         (unsigned long long)ati_hostdata_default_invalid,
	         (unsigned long long)ati_hostdata.considered,
	         (unsigned long long)ati_hostdata.accepted,
	         (unsigned long long)ati_hostdata.rejected,
	         (unsigned long long)ati_hostdata.sink_rejected,
	         (unsigned long long)ati_hostdata.readback,
	         (unsigned long long)ati_hostdata.readback_mismatch,
	         (unsigned long long)ati_hostdata.bytes_changed,
	         (unsigned long long)ati_hostdata.mismatched_bytes,
	         ns_rpc_guest_ready.load(std::memory_order_acquire) ? "true" : "false",
	         MachineCapabilityName(CurrentMachineCapability()),
	         cpu_pct);
	return rpc_method_send_reply(conn, RPC_TYPE_STRING, buf, RPC_TYPE_INVALID);
#else
	char buf[512];
	snprintf(buf, sizeof buf,
	         "no-jit system_reads=%llu system_writes=%llu exchange_reads=%llu "
	         "exchange_writes=%llu optical_reads=%llu guest_ejects=%llu "
	         "present_frames=%llu ready=%s machine_capability=%s cpu_pct=%d",
	         (unsigned long long)console_stats.system_reads,
	         (unsigned long long)console_stats.system_writes,
	         (unsigned long long)console_stats.exchange_reads,
	         (unsigned long long)console_stats.exchange_writes,
	         (unsigned long long)optical_reads,
	         (unsigned long long)guest_ejects,
	         (unsigned long long)present_frames,
	         ns_rpc_guest_ready.load(std::memory_order_acquire) ? "true" : "false",
	         MachineCapabilityName(CurrentMachineCapability()),
	         cpu_pct);
	return rpc_method_send_reply(conn, RPC_TYPE_STRING, buf, RPC_TYPE_INVALID);
#endif
}

extern "C" int ns_request_jit_profile_phase(int action, uint64 *epoch);

#if NS_ENABLE_DIAGNOSTICS
// Optional read-only callback registered by gfxaccel.cpp so standalone
// rpc_server.cpp unit-test harnesses do not need to include gfxaccel.h or link
// gfxaccel.cpp.
static std::atomic<void (*)(int, uint64_t)> ns_rpc_qd_profile_phase_hook{nullptr};
extern "C" void ns_rpc_register_qd_profile_phase_hook(void (*fn)(int, uint64_t)) {
	ns_rpc_qd_profile_phase_hook.store(fn, std::memory_order_release);
}

static int ns_rpc_handle_profile_phase(rpc_connection_t *conn) {
	int32_t action;
	if (rpc_method_get_args(conn, RPC_TYPE_INT32, &action, RPC_TYPE_INVALID) < 0)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	uint64 epoch = 0;
	if (!ns_request_jit_profile_phase(action, &epoch))
		return RPC_ERROR_GENERIC;
	if (auto *qd_hook = ns_rpc_qd_profile_phase_hook.load(std::memory_order_acquire))
		qd_hook(action, static_cast<uint64_t>(epoch));
	fprintf(stderr, "[RPC] profile phase action=%d queued epoch=%llu\n",
	        (int)action, (unsigned long long)epoch);
	return RPC_ERROR_NO_ERROR;
}

static int ns_rpc_handle_get_phase_profile(rpc_connection_t *conn) {
	rpc_method_get_args(conn, RPC_TYPE_INVALID);
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	extern void ppc_jit_aarch64_profile_phase_get_json(char *, int, int);
	std::vector<char> buf(262144);
	ppc_jit_aarch64_profile_phase_get_json(buf.data(), (int)buf.size(), 100);
	return rpc_method_send_reply(conn, RPC_TYPE_STRING, buf.data(), RPC_TYPE_INVALID);
#else
	return rpc_method_send_reply(conn, RPC_TYPE_STRING,
	                             "{\"enabled\":false,\"state\":\"no-jit\",\"blocks\":[]}",
	                             RPC_TYPE_INVALID);
#endif
}

extern "C" int ns_request_jit_sfx_capsule(int action, uint64 *epoch);
extern "C" int ppc_jit_aarch64_sfx_capsule_get_json(char *buf, int bufsz);

static int ns_rpc_handle_sfx_capsule_control(rpc_connection_t *conn) {
	int32_t action;
	if (rpc_method_get_args(conn, RPC_TYPE_INT32, &action, RPC_TYPE_INVALID) < 0)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	uint64 epoch = 0;
	if (!ns_request_jit_sfx_capsule(action, &epoch)) {
		fprintf(stderr, "[RPC] SFX capsule action=%d rejected (invalid, busy, or unavailable)\n",
		        (int)action);
		return RPC_ERROR_GENERIC;
	}
	fprintf(stderr, "[RPC] SFX capsule action=%d queued epoch=%llu\n",
	        (int)action, (unsigned long long)epoch);
	return RPC_ERROR_NO_ERROR;
}

static int ns_rpc_handle_get_sfx_capsule(rpc_connection_t *conn) {
	rpc_method_get_args(conn, RPC_TYPE_INVALID);
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	/* The fixed 350-entry queue needs roughly 31 KiB as compact hex before
	 * registers and provenance. Keep the reply bounded but do not silently
	 * truncate the artifact that is supposed to make a failed run queryable. */
	std::vector<char> buf(65536);
	if (ppc_jit_aarch64_sfx_capsule_get_json(buf.data(), (int)buf.size()) <= 0)
		snprintf(buf.data(), buf.size(),
		         "{\"enabled\":false,\"state\":\"unavailable\","
		         "\"error\":\"SFX capsule is not initialized\"}");
	return rpc_method_send_reply(conn, RPC_TYPE_STRING, buf.data(), RPC_TYPE_INVALID);
#else
	return rpc_method_send_reply(conn, RPC_TYPE_STRING,
	                             "{\"enabled\":false,\"state\":\"no-jit\","
	                             "\"error\":\"SFX capsule requires the AArch64 JIT\"}",
	                             RPC_TYPE_INVALID);
#endif
}

#endif
static int ns_rpc_handle_optical_insert(rpc_connection_t *conn) {
	char *path = NULL;
	if (rpc_method_get_args(conn, RPC_TYPE_STRING, &path, RPC_TYPE_INVALID) < 0)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	char status[512];
	ns_runtime_optical_insert(path, status, sizeof status);
	free(path);
	return rpc_method_send_reply(conn, RPC_TYPE_STRING, status, RPC_TYPE_INVALID);
}

static int ns_rpc_handle_optical_eject(rpc_connection_t *conn) {
	rpc_method_get_args(conn, RPC_TYPE_INVALID);
	char status[512];
	ns_runtime_optical_eject(status, sizeof status);
	return rpc_method_send_reply(conn, RPC_TYPE_STRING, status, RPC_TYPE_INVALID);
}

// --- #1012 writable volumes -------------------------------------------------
//
// Five verbs beside the optical pair above, following the same shape: a string
// reply carrying one JSON object. They do NOT enter the guest here -- these
// handlers run on the video refresh thread, and every File Manager call the
// mechanism needs belongs on the Process Manager idle seam. They post a request
// and wait (NsVolumeRequest*), so a wedged guest yields "timeout" rather than a
// hung UI.
//
// `outcome` is the contract. In particular "refused-busy" means an application
// holds a file open on the volume, PBUnmountVol answered -47, and the host write
// was refused. It is an ordinary, expected state (the Finder's own Desktop
// Manager writes to the volume constantly), not an error the user did anything
// to cause -- and it must never be worked around by forcing the unmount.

// Escape a host path for embedding in a JSON string. Paths come from the UI and
// can contain quotes and backslashes; a malformed reply would be indistinguishable
// from a transport failure at the client.
static void ns_json_escape(const char *in, char *out, size_t out_size) {
	size_t o = 0;
	for (size_t i = 0; in && in[i] && o + 7 < out_size; i++) {
		const unsigned char c = (unsigned char)in[i];
		if (c == '"' || c == '\\') {
			out[o++] = '\\';
			out[o++] = (char)c;
		} else if (c < 0x20) {
			o += (size_t)snprintf(out + o, out_size - o, "\\u%04x", c);
		} else
			out[o++] = (char)c;
	}
	out[o < out_size ? o : out_size - 1] = 0;
}

static std::string ns_json_escape_str(const char *in) {
	std::string out;
	if (!in)
		return out;
	out.reserve(strlen(in));
	for (size_t i = 0; in[i]; ++i) {
		const unsigned char c = (unsigned char)in[i];
		if (c == '"' || c == '\\') {
			out.push_back('\\');
			out.push_back((char)c);
		} else if (c < 0x20) {
			char esc[8];
			snprintf(esc, sizeof(esc), "\\u%04x", c);
			out.append(esc);
		} else {
			out.push_back((char)c);
		}
	}
	return out;
}

static void ns_volume_status_json(const char *path, const NsVolumeResult &result,
                                  const char *human_error, char *out, size_t out_size) {
	char escaped_path[2100];
	ns_json_escape(path, escaped_path, sizeof escaped_path);
	char escaped_error[512];
	ns_json_escape(human_error ? human_error : "", escaped_error, sizeof escaped_error);
	const bool ok = (result.outcome == NS_VOL_OK || result.outcome == NS_VOL_ALREADY);
	snprintf(out, out_size,
	         "{\"ok\":%s,\"outcome\":\"%s\",\"path\":\"%s\",\"drive\":%d,"
	         "\"os_err\":%d,\"was_mounted\":%s,\"blocks\":%u,\"volume_name\":\"%s\","
	         "\"elapsed_ms\":%u,\"request_id\":%llu,\"mailbox_slot\":%d,"
	         "\"enqueue_idle\":%llu,\"dequeue_idle\":%llu,"
	         "\"mailbox_completed\":%s,\"mailbox_cleaned\":%s,"
	         "\"loss_boundary\":\"%s\"%s%s%s}",
	         ok ? "true" : "false", NsVolumeOutcomeName(result.outcome), escaped_path,
	         (int)result.drive, (int)result.os_err, result.was_mounted ? "true" : "false",
	         (unsigned)result.num_blocks, result.volume_name, (unsigned)result.elapsed_ms,
	         (unsigned long long)result.request_id, (int)result.mailbox_slot,
	         (unsigned long long)result.enqueue_idle,
	         (unsigned long long)result.dequeue_idle,
	         result.mailbox_completed ? "true" : "false",
	         result.mailbox_cleaned ? "true" : "false",
	         result.loss_boundary ? result.loss_boundary : "none",
	         escaped_error[0] ? ",\"error\":\"" : "", escaped_error[0] ? escaped_error : "",
	         escaped_error[0] ? "\"" : "");
}

// One human sentence per outcome, so the UI never has to invent one and the two
// halves cannot drift apart.
static const char *ns_volume_explain(NsVolumeOutcome outcome, bool window) {
	switch (outcome) {
		case NS_VOL_OK:
		case NS_VOL_ALREADY:
			return "";
		case NS_VOL_NOT_ATTACHED:
			return "That volume is not attached to this virtual machine.";
		case NS_VOL_OPEN_FAILED:
			return "The disk image could not be opened for the virtual machine.";
		case NS_VOL_BAD_PATH:
			return "No disk image path was given.";
		case NS_VOL_NOT_INSTALLED:
			return "Mac OS is not ready for a new disk yet. Wait for the desktop, then try again.";
		case NS_VOL_BUSY:
			return window
				? "Mac OS is using a file on this disk, so it cannot be handed to the host right now. Close the file or quit the application, then try again."
				: "Mac OS is using a file on this disk, so it cannot be removed right now. Close the file or quit the application, then try again.";
		case NS_VOL_UNMOUNT_FAILED:
			return "Mac OS refused to put this disk away.";
		case NS_VOL_NO_DRIVE:
			return "The disk was opened but Mac OS never received it.";
		case NS_VOL_WINDOW_NOT_OPEN:
			return "No host access was in progress on this disk.";
		case NS_VOL_TIMEOUT:
			return "Mac OS did not respond in time. The disk was left as it was.";
		case NS_VOL_QUEUE_FULL:
			return "Too many disk operations are already in progress.";
	}
	return "";
}

// Deadline for the idle seam to pick a request up and run it. The mechanism
// itself costs ~35 ms; this is slack for a guest that is busy, not a poll
// interval, and nothing here sleeps or retries.
static const unsigned NS_VOLUME_RPC_TIMEOUT_MS = 15000;

static int ns_rpc_reply_volume(rpc_connection_t *conn, const char *path,
                               const NsVolumeResult &result, bool window) {
	char status[3072];
	ns_volume_status_json(path, result, ns_volume_explain(result.outcome, window),
	                      status, sizeof status);
	fprintf(stderr, "[DISK-VOL-RPC] request=%llu phase=frame-ready outcome=%s "
	        "drive=%d bytes=%u\n", (unsigned long long)result.request_id,
	        NsVolumeOutcomeName(result.outcome), (int)result.drive,
	        (unsigned)strlen(status));
	errno = 0;
	const int rc = rpc_method_send_reply(conn, RPC_TYPE_STRING, status, RPC_TYPE_INVALID);
	const int send_errno = errno;
	fprintf(stderr, "[DISK-VOL-RPC] request=%llu phase=frame-send rc=%d errno=%d\n",
	        (unsigned long long)result.request_id, rc, send_errno);
	fflush(stderr);
	return rc;
}

static int ns_rpc_handle_volume_attach(rpc_connection_t *conn) {
	char *path = NULL;
	int32_t read_only = 0;
	int32_t request_id = 0;
	if (rpc_method_get_args(conn, RPC_TYPE_STRING, &path,
	                        RPC_TYPE_INT32, &read_only, RPC_TYPE_INT32, &request_id,
	                        RPC_TYPE_INVALID) < 0)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	// The wire contract assigns only positive signed IDs.  Reject before the
	// uint64 mailbox API can turn a negative peer value into a valid-looking
	// request and execute disk work; path was allocated by the decoder.
	if (request_id <= 0) {
		free(path);
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	}
	NsVolumeResult result;
	NsVolumeRequestAttach((uint64)request_id, path ? path : "", read_only != 0,
	                      NS_VOLUME_RPC_TIMEOUT_MS, &result);
	const int rc = ns_rpc_reply_volume(conn, path ? path : "", result, false);
	free(path);
	return rc;
}

static int ns_rpc_handle_volume_detach(rpc_connection_t *conn) {
	char *path = NULL;
	int32_t request_id = 0;
	if (rpc_method_get_args(conn, RPC_TYPE_STRING, &path, RPC_TYPE_INT32, &request_id,
	                        RPC_TYPE_INVALID) < 0)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	if (request_id <= 0) {
		free(path);
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	}
	NsVolumeResult result;
	NsVolumeRequestDetach((uint64)request_id, path ? path : "", NS_VOLUME_RPC_TIMEOUT_MS, &result);
	const int rc = ns_rpc_reply_volume(conn, path ? path : "", result, false);
	free(path);
	return rc;
}

static int ns_rpc_handle_volume_window_open(rpc_connection_t *conn) {
	char *path = NULL;
	int32_t request_id = 0;
	if (rpc_method_get_args(conn, RPC_TYPE_STRING, &path, RPC_TYPE_INT32, &request_id,
	                        RPC_TYPE_INVALID) < 0)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	if (request_id <= 0) {
		free(path);
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	}
	NsVolumeResult result;
	NsVolumeRequestWindowOpen((uint64)request_id, path ? path : "", NS_VOLUME_RPC_TIMEOUT_MS, &result);
	const int rc = ns_rpc_reply_volume(conn, path ? path : "", result, true);
	free(path);
	return rc;
}

static int ns_rpc_handle_volume_window_close(rpc_connection_t *conn) {
	char *path = NULL;
	int32_t request_id = 0;
	if (rpc_method_get_args(conn, RPC_TYPE_STRING, &path, RPC_TYPE_INT32, &request_id,
	                        RPC_TYPE_INVALID) < 0)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	if (request_id <= 0) {
		free(path);
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	}
	NsVolumeResult result;
	NsVolumeRequestWindowClose((uint64)request_id, path ? path : "", NS_VOLUME_RPC_TIMEOUT_MS, &result);
	const int rc = ns_rpc_reply_volume(conn, path ? path : "", result, true);
	free(path);
	return rc;
}

static RpcVcbWalkStatus ns_rpc_find_vcb_for_drive(int16_t drive, char *name, unsigned name_size);

// Report, WITHOUT entering the guest: this is a read of our own drive list plus
// the same bounded, VM-translated VCB queue walk so it answers accurately under
// Coherent VM-on while the guest is busy. `mount_state` is three-valued --
// "mounted" / "not-mounted" / "cannot-measure" -- because an unreadable VCB queue
// head or unmapped node is not a measured absence, and the UI must not report an
// attached volume as mounted on the strength of having attached it.
struct RpcVolumeListEntry {
	std::string path;
	int drive;
	bool read_only;
	bool installed;
	bool host_window;
	uint32_t num_blocks;
	std::string mount_state;
	std::string volume_name;
};

static std::string ns_rpc_format_volume_list_json(
	bool driver_open, int refnum, unsigned long long window_refusals,
	const std::vector<RpcVolumeListEntry> &entries)
{
	std::string json;
	json.reserve(128 + entries.size() * 192);
	char hdr[160];
	snprintf(hdr, sizeof(hdr),
	         "{\"ok\":true,\"driver_open\":%s,\"refnum\":%d,"
	         "\"window_refusals\":%llu,\"volumes\":[",
	         driver_open ? "true" : "false", refnum, window_refusals);
	json.append(hdr);
	for (size_t i = 0; i < entries.size(); ++i) {
		const RpcVolumeListEntry &e = entries[i];
		if (i > 0)
			json.push_back(',');
		json.append("{\"path\":\"");
		json.append(ns_json_escape_str(e.path.c_str()));
		char mid[192];
		snprintf(mid, sizeof(mid),
		         "\",\"drive\":%d,\"read_only\":%s,"
		         "\"installed\":%s,\"host_window\":%s,\"blocks\":%u,"
		         "\"mount_state\":\"",
		         e.drive,
		         e.read_only ? "true" : "false",
		         e.installed ? "true" : "false",
		         e.host_window ? "true" : "false",
		         (unsigned)e.num_blocks);
		json.append(mid);
		json.append(ns_json_escape_str(e.mount_state.c_str()));
		json.append("\",\"volume_name\":\"");
		json.append(ns_json_escape_str(e.volume_name.c_str()));
		json.append("\"}");
	}
	char tail[64];
	snprintf(tail, sizeof(tail), "],\"count\":%zu}", entries.size());
	json.append(tail);
	return json;
}

static int ns_rpc_handle_volume_list(rpc_connection_t *conn) {
	rpc_method_get_args(conn, RPC_TYPE_INVALID);
	std::vector<RpcVolumeListEntry> entries;
	const int count = DiskVolumeCount();
	for (int i = 0; i < count; i++) {
		DiskVolumeState state;
		if (!DiskVolumeStateAt(i, &state))
			continue;
		if (state.path[0] == 0)
			continue;		// a prefs-configured drive, not runtime-managed
		char name[32] = "";
		const char *mount_state = "not-mounted";
		if (!state.installed) {
			mount_state = "not-mounted";
		} else {
			const RpcVcbWalkStatus vcb_status =
				ns_rpc_find_vcb_for_drive((int16_t)state.drive, name, sizeof name);
			if (vcb_status == RPC_VCB_FOUND)
				mount_state = "mounted";
			else if (vcb_status == RPC_VCB_UNREADABLE)
				mount_state = "cannot-measure";
		}
		RpcVolumeListEntry entry;
		entry.path = state.path;
		entry.drive = (int)state.drive;
		entry.read_only = state.read_only;
		entry.installed = state.installed;
		entry.host_window = state.host_window;
		entry.num_blocks = (uint32_t)state.num_blocks;
		entry.mount_state = mount_state;
		entry.volume_name = name;
		entries.push_back(std::move(entry));
	}
	const std::string json = ns_rpc_format_volume_list_json(
		DiskDriverIsOpen(), (int)DiskDrvrRefNum,
		(unsigned long long)DiskHostWindowRefusals(), entries);
	return rpc_method_send_reply(conn, RPC_TYPE_STRING, json.c_str(), RPC_TYPE_INVALID);
}

// --- VM-safe guest memory readers for RPC handlers (#3732) ------------------

static bool ns_rpc_is_mmio_span(uint32_t addr, uint32_t len) {
	if (len == 0)
		return false;
#if defined(EMULATED_PPC) && EMULATED_PPC
	if (mmio_bus_active && MMIOBusSpanIntersects(addr, len))
		return true;
	const uint64_t end = (uint64_t)addr + len;
	for (uint64_t cur = addr; cur < end; ++cur) {
		if (vm_is_mmio((uint32_t)cur))
			return true;
	}
#else
	(void)addr;
#endif
	return false;
}

static bool ns_rpc_pk_range_mapped(uint32_t addr, uint32_t len) {
	return PkGuestRangeMapped(addr, len);
}

static int ns_rpc_xlate_host_thread_pa_cb(uint32_t ea, uint32_t *pa) {
#if defined(EMULATED_PPC) && EMULATED_PPC
	return ns_xlate_host_thread_pa(ea, pa);
#else
	(void)ea;
	(void)pa;
	return -1;
#endif
}

static bool ns_rpc_translate_arch_data_cb(uint32_t ea, uint32_t *pa) {
#if defined(EMULATED_PPC) && EMULATED_PPC
	return pml_live_translate_arch_data(ea, pa) != 0;
#else
	(void)ea;
	(void)pa;
	return false;
#endif
}

static bool ns_rpc_try_arch_state_cb(void *arch_state) {
#if defined(EMULATED_PPC) && EMULATED_PPC
	return pml_live_try_arch_state((paged_mmu_arch_state_t *)arch_state) != 0;
#else
	(void)arch_state;
	return false;
#endif
}

static bool ns_rpc_arch_state_matches_cb(const void *arch_state) {
#if defined(EMULATED_PPC) && EMULATED_PPC
	return pml_live_arch_state_matches((const paged_mmu_arch_state_t *)arch_state) != 0;
#else
	(void)arch_state;
	return false;
#endif
}

static bool ns_rpc_read_phys_bytes_cb(uint32_t pa, uint32_t len, uint8_t *out) {
	if (len == 0)
		return true;
	if ((uint64_t)pa + (uint64_t)len > 0x100000000ULL)
		return false;
#if defined(EMULATED_PPC) && EMULATED_PPC
	const uintptr_t host = (uintptr_t)(VMBaseDiff + vm_wrap_address(pa));
	if (!ns_host_span_readable(host, len))
		return false;
	for (uint32_t i = 0; i < len; ++i)
		out[i] = (uint8_t)vm_phys_read_memory_1(pa + i);
	return true;
#else
	if (!ns_host_span_readable((uintptr_t)pa, len))
		return false;
	memcpy(out, (const void *)(uintptr_t)pa, len);
	return true;
#endif
}

static bool ns_rpc_read_low_bytes_cb(uint32_t ea, uint32_t len, uint8_t *out) {
	if (len == 0)
		return true;
	if ((uint64_t)ea + (uint64_t)len > 0x100000000ULL)
		return false;
#if defined(EMULATED_PPC) && EMULATED_PPC
	const uintptr_t host = (ns_s1_low_armed != 0 && ns_m18_natmem_emu_base != 0)
		? (uintptr_t)(ns_m18_natmem_emu_base + ea)
		: (uintptr_t)(VMBaseDiff + vm_wrap_address(ea));
	if (!ns_host_span_readable(host, len))
		return false;
	for (uint32_t i = 0; i < len; ++i)
		out[i] = *(const uint8_t *)(host + i);
	return true;
#else
	if (!ns_host_span_readable((uintptr_t)ea, len))
		return false;
	memcpy(out, (const void *)(uintptr_t)ea, len);
	return true;
#endif
}

static RpcMemGuardState ns_rpc_build_mem_guard_state(void) {
	RpcMemGuardState st = {};
	st.ram_base = RAMBase;
	st.ram_size = RAMSize;
	st.rom_base = ROMBase;
	st.rom_area_size = (ROMBase != 0 && ROMEnd > ROMBase)
		? (ROMEnd - ROMBase)
		: (ROMBase != 0 ? ROM_AREA_SIZE : 0u);
	st.sheepmem_base = ns_sheepmem_data_base;
	st.sheepmem_size = ns_sheepmem_data_size;
	st.kernel_data_base = (uint32_t)KERNEL_DATA_BASE;
	st.kernel_data2_base = (uint32_t)KERNEL_DATA2_BASE;
	st.kernel_area_size = KERNEL_AREA_SIZE;
	st.lowmem_aperture_size = ns_rpc_guest_lowmem_aperture_size();
	st.dr_alias_24bit_mapped = ns_rpc_wave1_dr_alias_mapped();
	st.is_newworld = MachineProfileIsNewWorld();
	st.is_newclassic = MachineProfileIsNewClassic();
	if (st.is_newworld)
		rpc_compute_nw_kmem_range(KernelDataAddr, RAMSize, &st.nw_kmem_base, &st.nw_kmem_end);
#if defined(EMULATED_PPC) && EMULATED_PPC
	st.paged_mmu_enabled = PagedMmuEnabled();
	st.xlate_armed = (ns_xlate_armed != 0);
	st.data_translation_on = (pml_live_data_translation_on() != 0);
#endif
	return st;
}

static RpcMemGuardOps ns_rpc_build_mem_guard_ops(void) {
	RpcMemGuardOps ops = {};
	ops.is_mmio = ns_rpc_is_mmio_span;
	ops.pk_range_mapped = ns_rpc_pk_range_mapped;
	ops.xlate_host_thread_pa = ns_rpc_xlate_host_thread_pa_cb;
	ops.translate_arch_data = ns_rpc_translate_arch_data_cb;
	ops.try_arch_state = ns_rpc_try_arch_state_cb;
	ops.arch_state_matches = ns_rpc_arch_state_matches_cb;
	ops.read_phys_bytes = ns_rpc_read_phys_bytes_cb;
	ops.read_low_bytes = ns_rpc_read_low_bytes_cb;
	return ops;
}

#if NS_ENABLE_DIAGNOSTICS
static bool ns_rpc_read_guest_bytes(uint32_t addr, uint32_t len, uint8_t *out) {
	const RpcMemGuardState st = ns_rpc_build_mem_guard_state();
	const RpcMemGuardOps ops = ns_rpc_build_mem_guard_ops();
	return rpc_guard_read_bytes<paged_mmu_arch_state_t>(st, ops, addr, len, out);
}

static bool ns_rpc_read_guest_u32(uint32_t addr, uint32_t *out_word) {
	const RpcMemGuardState st = ns_rpc_build_mem_guard_state();
	const RpcMemGuardOps ops = ns_rpc_build_mem_guard_ops();
	return rpc_guard_read_u32<paged_mmu_arch_state_t>(st, ops, addr, out_word);
}

static bool ns_rpc_is_mapped(uint32_t addr, uint32_t len) {
	const RpcMemGuardState st = ns_rpc_build_mem_guard_state();
	const RpcMemGuardOps ops = ns_rpc_build_mem_guard_ops();
	return rpc_guard_is_mapped<paged_mmu_arch_state_t>(st, ops, addr, len);
}

#endif
static RpcVcbWalkStatus ns_rpc_find_vcb_for_drive(int16_t drive, char *name, unsigned name_size) {
	const RpcMemGuardState st = ns_rpc_build_mem_guard_state();
	const RpcMemGuardOps ops = ns_rpc_build_mem_guard_ops();
	return rpc_guard_find_vcb_for_drive<paged_mmu_arch_state_t>(st, ops, drive, name, name_size);
}

#if NS_ENABLE_DIAGNOSTICS
static int ns_rpc_handle_read_memory(rpc_connection_t *conn) {
	uint32_t addr, len;
	if (rpc_method_get_args(conn, RPC_TYPE_UINT32, &addr, RPC_TYPE_UINT32, &len, RPC_TYPE_INVALID) < 0)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	if (len > 65536u)
		len = 65536u;  // cap at 64K per read
	if (len == 0u)
		return rpc_method_send_reply(conn, RPC_TYPE_ARRAY, RPC_TYPE_CHAR, 0, nullptr, RPC_TYPE_INVALID);

	std::vector<uint8_t> staging(len);
	if (!ns_rpc_read_guest_bytes(addr, len, staging.data())) {
		static std::atomic<uint32_t> s_read_mem_refusal_logs{0};
		if (s_read_mem_refusal_logs.load(std::memory_order_relaxed) < 32u) {
			s_read_mem_refusal_logs.fetch_add(1, std::memory_order_relaxed);
			fprintf(stderr, "[RPC] read_memory refused addr=0x%08x len=%u (unmapped or VM-refused)\n",
			        (unsigned)addr, (unsigned)len);
		}
		// Never return RPC_ERROR_GENERIC on guest-memory refusal: the poll loop
		// closes a peer on any rpc_dispatch() return < 0.
		(void)rpc_method_send_reply(conn, RPC_TYPE_INVALID);
		return RPC_ERROR_NO_ERROR;
	}
	return rpc_method_send_reply(conn, RPC_TYPE_ARRAY, RPC_TYPE_CHAR, (int)len, staging.data(), RPC_TYPE_INVALID);
}

// Defined in sheepshaver_glue.cpp — dumps PPC registers to a JSON string
extern "C" void ns_dump_registers_json(char *buf, int bufsz);
extern "C" int ns_runtime_pc_publish(uint32_t pc, uint32_t nonce);

static int ns_rpc_handle_runtime_pc_probe(rpc_connection_t *conn) {
	uint32_t pc, nonce;
	if (rpc_method_get_args(conn, RPC_TYPE_UINT32, &pc, RPC_TYPE_UINT32, &nonce, RPC_TYPE_INVALID) < 0)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	const int result = ns_runtime_pc_publish(pc, nonce);
	const char *names[] = {"disabled", "invalid", "accepted", "already-registered"};
	char buf[256];
	snprintf(buf, sizeof(buf), "{\"status\":\"%s\",\"pc\":\"%08x\",\"nonce\":\"%08x\",\"cap\":16}",
		result >= 0 && result < 4 ? names[result] : "internal-error", pc, nonce);
	return rpc_method_send_reply(conn, RPC_TYPE_STRING, buf, RPC_TYPE_INVALID);
}

extern "C" void ns_cpu_state_snapshot_json(char *, int);
static int ns_rpc_handle_cpu_state_snapshot(rpc_connection_t *conn) {
	// An argument-bearing frame must not consume the optional diagnostic one-shot
	// before dispatch performs its trailing-END check.
	if (rpc_method_get_no_args(conn) < 0)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	char buf[4096];
	ns_cpu_state_snapshot_json(buf, sizeof(buf));
	return rpc_method_send_reply(conn, RPC_TYPE_STRING, buf, RPC_TYPE_INVALID);
}

static int ns_rpc_handle_dump_registers(rpc_connection_t *conn) {
	rpc_method_get_args(conn, RPC_TYPE_INVALID);
	char buf[2048];
	ns_dump_registers_json(buf, sizeof(buf));
	return rpc_method_send_reply(conn, RPC_TYPE_STRING, buf, RPC_TYPE_INVALID);
}

#endif

// C2.0: defined in ui_introspect.cpp (#3537: CPU-thread atomic mailbox + optional caller nonce)
extern "C" unsigned ns_m18_cpu_execute_depth(void);

static bool ns_ui_snapshot_wake_cpu(void) {
	if (ns_m18_cpu_execute_depth() == 0) {
		return false;
	}
	idle_resume();
	return true;
}

// Accepts 0-arg, a plain caller nonce string (1000 ms default timeout, read-only
// Backend A walk at check_spcflags), or a flat JSON options string such as
// {"nonce":"...","ownership":"foreground-v1"} or {"nonce":"...","processes":"census-v1"}
// (3500 ms default timeout, serviced at OP_IDLE_TIME post-READY, default-off
// unless explicitly env-armed via NS_UI_FOREGROUND_SNAPSHOT / NS_UI_PROCESS_CENSUS).
static int ns_rpc_handle_ui_snapshot(rpc_connection_t *conn) {
	char *caller_arg = NULL;
	int err = rpc_method_get_optional_string_arg(conn, &caller_arg);
	if (err != RPC_ERROR_NO_ERROR) {
		free(caller_arg);
		return err;
	}
	std::string arg = caller_arg ? caller_arg : "";
	free(caller_arg);
	std::string json = ns_ui_snapshot_rpc(arg);
	return rpc_method_send_reply(conn, RPC_TYPE_STRING, json.c_str(), RPC_TYPE_INVALID);
}

extern "C" void jit_profile_get_json(char *buf, int bufsz, int top_n);
extern "C" void jit_fallback_get_json(char *buf, int bufsz, int top_n);
extern "C" void jit_profile_time_get_json(char *buf, int bufsz, int top_n);
extern "C" void jit_profile_opcode_mix_json(char *buf, int bufsz);
extern "C" void jit_profile_heatmap_json(char *buf, int bufsz);

#if NS_ENABLE_DIAGNOSTICS
static int ns_rpc_handle_get_profile(rpc_connection_t *conn) {
	rpc_method_get_args(conn, RPC_TYPE_INVALID);
	std::vector<char> buf(32768);
	jit_profile_get_json(buf.data(), (int)buf.size(), 50);
	return rpc_method_send_reply(conn, RPC_TYPE_STRING, buf.data(), RPC_TYPE_INVALID);
}

static int ns_rpc_handle_get_fallbacks(rpc_connection_t *conn) {
	rpc_method_get_args(conn, RPC_TYPE_INVALID);
	std::vector<char> buf(32768);
	jit_fallback_get_json(buf.data(), (int)buf.size(), 50);
	return rpc_method_send_reply(conn, RPC_TYPE_STRING, buf.data(), RPC_TYPE_INVALID);
}

static int ns_rpc_handle_get_timing(rpc_connection_t *conn) {
	rpc_method_get_args(conn, RPC_TYPE_INVALID);
	std::vector<char> buf(32768);
	jit_profile_time_get_json(buf.data(), (int)buf.size(), 50);
	return rpc_method_send_reply(conn, RPC_TYPE_STRING, buf.data(), RPC_TYPE_INVALID);
}

static int ns_rpc_handle_opcode_mix(rpc_connection_t *conn) {
	rpc_method_get_args(conn, RPC_TYPE_INVALID);
	std::vector<char> buf(8192);
	jit_profile_opcode_mix_json(buf.data(), (int)buf.size());
	return rpc_method_send_reply(conn, RPC_TYPE_STRING, buf.data(), RPC_TYPE_INVALID);
}

static int ns_rpc_handle_heatmap(rpc_connection_t *conn) {
	rpc_method_get_args(conn, RPC_TYPE_INVALID);
	std::vector<char> buf(8192);
	jit_profile_heatmap_json(buf.data(), (int)buf.size());
	return rpc_method_send_reply(conn, RPC_TYPE_STRING, buf.data(), RPC_TYPE_INVALID);
}

// mem_search: search guest memory for a 4-byte big-endian value.
// Request args: (uint32 value, uint32 start, uint32 end)
//   start=0 and end=0 → default to [RAMBase, RAMBase+RAMSize)
// Reply: JSON string {"matches":["0x..."],"count":N,"truncated":bool}
static int ns_rpc_handle_mem_search(rpc_connection_t *conn) {
	uint32_t value, start, end_addr;
	if (rpc_method_get_args(conn, RPC_TYPE_UINT32, &value,
	                        RPC_TYPE_UINT32, &start,
	                        RPC_TYPE_UINT32, &end_addr,
	                        RPC_TYPE_INVALID) < 0)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;

	uint64_t start64 = 0, end64 = 0;
	rpc_mem_search_bounds(start, end_addr, RAMBase, RAMSize, &start64, &end64);

	const int MAX_MATCHES = 1000;
	std::vector<char> buf_vec(24576);  // ~24KB: 1000 matches × ~14 chars + overhead
	char *const buf = buf_vec.data();
	const size_t buf_cap = buf_vec.size();
	int count = 0;
	bool truncated = false;

	char *p = buf;
	char *buf_end = buf + buf_cap - 2;  // leave room for final "}
	int wrote = snprintf(p, buf_end - p, "{\"matches\":[");
	if (wrote < 0 || p + wrote >= buf_end) goto finish;
	p += wrote;

	if (start64 < end64) {
		uint64_t addr = start64;
		uint8_t page_buf[4096];
		while (addr + 4ULL <= end64) {
			const uint64_t next_page = (addr & ~0xFFFULL) + 0x1000ULL;
			const uint64_t page_limit = end64 < next_page ? end64 : next_page;
			const uint32_t span_bytes = (uint32_t)((page_limit - addr) & ~3ULL);
			if (span_bytes == 0) {
				addr = next_page;
				continue;
			}
			// Read each 4 KiB page through the VM-aware reader once; skip straight
			// to the next 4 KiB boundary on any unmapped or VM-refused page.
			if (!ns_rpc_read_guest_bytes((uint32_t)addr, span_bytes, page_buf)) {
				addr = next_page;
				continue;
			}
			for (uint32_t off = 0; off < span_bytes; off += 4u) {
				const uint32_t word = ((uint32_t)page_buf[off] << 24) |
				                      ((uint32_t)page_buf[off + 1] << 16) |
				                      ((uint32_t)page_buf[off + 2] << 8) |
				                      (uint32_t)page_buf[off + 3];
				if (word == value) {
					if (count >= MAX_MATCHES) {
						truncated = true;
						goto finish;
					}
					wrote = snprintf(p, buf_end - p, "%s\"0x%08x\"",
					                 count > 0 ? "," : "", (unsigned)(addr + off));
					if (wrote < 0 || p + wrote >= buf_end) {
						truncated = true;
						goto finish;
					}
					p += wrote;
					count++;
				}
			}
			addr = next_page;
		}
	}

finish:
	snprintf(p, buf + buf_cap - p, "],\"count\":%d,\"truncated\":%s}",
	         count, truncated ? "true" : "false");

	fprintf(stderr, "[RPC] mem_search: found %d matches for 0x%08x in [0x%08llx..0x%08llx)\n",
	        count, (unsigned)value, (unsigned long long)start64, (unsigned long long)end64);
	return rpc_method_send_reply(conn, RPC_TYPE_STRING, buf, RPC_TYPE_INVALID);
}

// mem_read_json: read count bytes from guest address, return as hex words.
// Request args: (uint32 addr, uint32 count)
//   count=0 → default 64; capped at 4096
// Reply: JSON string {"addr":"0x...","hex":"word0 word1 ..."}
static int ns_rpc_handle_mem_read_json(rpc_connection_t *conn) {
	uint32_t addr, count;
	if (rpc_method_get_args(conn, RPC_TYPE_UINT32, &addr,
	                        RPC_TYPE_UINT32, &count,
	                        RPC_TYPE_INVALID) < 0)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;

	if (count == 0) count = 64;
	if (count > 4096) count = 4096;

	// round down to 4-byte boundary, round up count to multiple of 4
	addr  = addr & ~(uint32_t)3;
	count = (count + 3) & ~(uint32_t)3;

	// buf: "{"addr":"0x12345678","hex":"" + up to 1024 words × 9 chars + "\"}"
	std::vector<char> buf_vec(12288);  // ~12KB: 1024 words × 9 + small overhead
	char *const buf = buf_vec.data();
	const size_t buf_cap = buf_vec.size();
	char *p = buf;
	char *buf_end = buf + buf_cap - 4;

	int wrote = snprintf(p, buf_end - p, "{\"addr\":\"0x%08x\",\"hex\":\"", (unsigned)addr);
	if (wrote >= 0) p += wrote;

	bool first = true;
	for (uint32_t off = 0; off < count; off += 4) {
		uint32_t word = 0xDEADC0DEu;
		if ((uint64_t)addr + (uint64_t)off + 4ULL <= 0x100000000ULL) {
			uint32_t tmp = 0;
			if (ns_rpc_read_guest_u32((uint32_t)((uint64_t)addr + (uint64_t)off), &tmp))
				word = tmp;
		}
		wrote = snprintf(p, buf_end - p, "%s%08x", first ? "" : " ", (unsigned)word);
		if (wrote < 0 || p + wrote >= buf_end) break;
		p += wrote;
		first = false;
	}

	snprintf(p, buf + buf_cap - p, "\"}");
	return rpc_method_send_reply(conn, RPC_TYPE_STRING, buf, RPC_TYPE_INVALID);
}

// Host-only one-shot arm: the client must bind the owned lease and peer PID.
// rpc_dispatch retains its ordinary reply+ACK framing; no guest execution here.
static int ns_rpc_handle_extfs_save_trace(rpc_connection_t *conn) {
    char request[64];
    // Validate exact wire bytes and END before either authorization or state
    // publication. Refusals leave this persistent connection frame-synchronized.
    const int error = rpc_method_get_ascii_arg(conn, request, sizeof(request));
    if (error != RPC_ERROR_NO_ERROR) return error;
    if (!rpc_peer_is_same_uid(conn)) return RPC_ERROR_GENERIC;
    int action = 0;
    const char *digits = "";
    if (strncmp(request, "arm:", 4) == 0) { action = 1; digits = request + 4; }
    else if (strncmp(request, "status:", 7) == 0) { action = 2; digits = request + 7; }
    else if (strncmp(request, "stop:", 5) == 0) { action = 3; digits = request + 5; }
    uint64 token = 0;
    bool valid = action && *digits >= '0' && *digits <= '9';
    while (valid && *digits >= '0' && *digits <= '9') {
        token = token * 10 + (*digits++ - '0');
        if (token > UINT32_MAX) valid = false;
    }
    const char *leaf = "";
    if (action == 1 && *digits == ':') leaf = digits + 1;
    else if (action == 1 || *digits) valid = false;
    char reply[512];
    if (valid && token)
        ExtFSSaveTraceControl(action, (uint32)token, leaf, reply, sizeof(reply));
    else snprintf(reply, sizeof(reply), "{\"status\":\"invalid\"}");
    return rpc_method_send_reply(conn, RPC_TYPE_STRING, reply, RPC_TYPE_INVALID);
}

#endif
static int ns_rpc_handle_subscribe_events(rpc_connection_t *conn) {
	if (rpc_method_get_no_args(conn) < 0)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	if (!ns_rpc_authorize_console_peer(conn))
		return RPC_ERROR_GENERIC;
	if (!ns_rpc_dispatch_peer)
		return RPC_ERROR_GENERIC;
	// Publish eligibility before rpc_dispatch sends the subscription ACK. Only
	// this poll thread flushes queued events, so the ACK still precedes every
	// event frame; failed dispatch/disconnect uses the normal role-based cleanup.
	ns_rpc_dispatch_peer->role = NsRpcPeerRole::EventSubscriber;
	ns_rpc_last_user_input_ms.store(0, std::memory_order_release);
	ns_rpc_subscriber_count.fetch_add(1, std::memory_order_acq_rel);
#if defined(USE_SDL_VIDEO) && SDL_VERSION_ATLEAST(3, 0, 0)
	// Seed initial focus state for newly connected subscribers (the first
	// SDL_EVENT_WINDOW_FOCUS_GAINED often fired before subscribe_events()).
	if (SDLVideoIsWindowFocused())
		ns_rpc_emit_focus_changed(true);
#endif
	return RPC_ERROR_NO_ERROR;
}

template <typename Builder>
static bool ns_rpc_enqueue_event(Builder &&build_json) {
	if (!ns_rpc_running.load(std::memory_order_acquire) ||
	    ns_rpc_subscriber_count.load(std::memory_order_acquire) <= 0)
		return false;
	std::lock_guard<std::mutex> lock(ns_rpc_event_mutex);
	if (!ns_rpc_running.load(std::memory_order_acquire) ||
	    ns_rpc_subscriber_count.load(std::memory_order_acquire) <= 0)
		return false;
	const uint64_t seq = ++ns_rpc_event_seq;
	std::string json = build_json(seq);
	if (ns_rpc_event_queue.size() >= NS_RPC_MAX_EVENT_QUEUE)
		ns_rpc_event_queue.pop_front();
	ns_rpc_event_queue.push_back(std::move(json));
	ns_rpc_wake_poll_locked();
	return true;
}

bool ns_rpc_emit_close_requested(void) {
	return ns_rpc_enqueue_event([](uint64_t seq) {
		return "{\"event\":\"close_requested\",\"seq\":" + std::to_string(seq) + "}";
	});
}

void ns_rpc_emit_resize_requested(int width, int height) {
	ns_rpc_enqueue_event([width, height](uint64_t seq) {
		return "{\"event\":\"resize_requested\",\"seq\":" + std::to_string(seq) +
		       ",\"width\":" + std::to_string(width) +
		       ",\"height\":" + std::to_string(height) + "}";
	});
}

void ns_rpc_emit_files_dropped(const char *const *paths, size_t count) {
	if (!ns_rpc_running.load(std::memory_order_acquire) ||
	    ns_rpc_subscriber_count.load(std::memory_order_acquire) <= 0)
		return;
	std::vector<std::string> copy;
	copy.reserve(count);
	for (size_t i = 0; i < count; ++i) {
		if (paths && paths[i])
			copy.emplace_back(paths[i]);
	}
	ns_rpc_enqueue_event([&copy](uint64_t seq) {
		std::string json = "{\"event\":\"files_dropped\",\"seq\":" + std::to_string(seq) +
		                   ",\"paths\":[";
		for (size_t i = 0; i < copy.size(); ++i) {
			if (i > 0)
				json.push_back(',');
			json.push_back('"');
			json.append(ns_json_escape_str(copy[i].c_str()));
			json.push_back('"');
		}
		json.append("]}");
		return json;
	});
}

void ns_rpc_emit_focus_changed(bool focused) {
	ns_rpc_enqueue_event([focused](uint64_t seq) {
		return std::string("{\"event\":\"focus_changed\",\"seq\":") + std::to_string(seq) +
		       ",\"focused\":" + (focused ? "true" : "false") + "}";
	});
}

bool ns_rpc_emit_guest_menu_action(const char *action) {
	if (!ns_rpc_running.load(std::memory_order_acquire) ||
	    ns_rpc_subscriber_count.load(std::memory_order_acquire) <= 0)
		return false;
	const std::string escaped = ns_json_escape_str(action ? action : "");
	return ns_rpc_enqueue_event([&escaped](uint64_t seq) {
		return "{\"event\":\"menu_action\",\"seq\":" + std::to_string(seq) +
		       ",\"action\":\"" + escaped + "\"}";
	});
}

void ns_rpc_emit_menu_action(const char *action) {
	(void)ns_rpc_emit_guest_menu_action(action);
}

void ns_rpc_emit_user_input_observed(const char *kind) {
	// Physical user input cancels any active native gesture immediately (#228),
	// even when no event subscriber is attached and without the 75 ms event coalesce.
	ns_gesture_takeover_seq.fetch_add(1, std::memory_order_acq_rel);
	if (!ns_rpc_has_event_subscriber())
		return;
	// Coalesce high-rate mouse-motion bursts (75 ms monotonic window) so the
	// first physical input in any gesture emits with zero delay without
	// flooding ns_rpc_event_queue (#160 D1 §7).
	static constexpr uint64_t kCoalesceMs = 75;
	const uint64_t now_ms = ns_rpc_monotonic_ms();
	uint64_t prev_ms = ns_rpc_last_user_input_ms.load(std::memory_order_relaxed);
	while (true) {
		if (prev_ms != 0 && now_ms >= prev_ms && (now_ms - prev_ms) < kCoalesceMs)
			return;
		if (ns_rpc_last_user_input_ms.compare_exchange_weak(
		        prev_ms, now_ms, std::memory_order_acq_rel, std::memory_order_relaxed)) {
			break;
		}
	}
	const std::string escaped = ns_json_escape_str((kind && kind[0]) ? kind : "unknown");
	if (!ns_rpc_enqueue_event([&escaped](uint64_t seq) {
		    return "{\"event\":\"user_input_observed\",\"seq\":" + std::to_string(seq) +
		           ",\"kind\":\"" + escaped + "\"}";
	    })) {
		uint64_t expected = now_ms;
		(void)ns_rpc_last_user_input_ms.compare_exchange_strong(
		    expected, prev_ms, std::memory_order_release, std::memory_order_relaxed);
	}
}

void ns_rpc_emit_sleep_state(bool sleeping) {
	ns_rpc_enqueue_event([sleeping](uint64_t seq) {
		return std::string("{\"event\":\"sleep_state\",\"seq\":") + std::to_string(seq) +
		       ",\"sleeping\":" + (sleeping ? "true" : "false") + "}";
	});
}

/*
 * CPU duty-cycle pacer and masked-DEC hang watchdog (cpu_pace.h, classic_watch.h).
 * Adapted from Ptolemy v1.0-gold
 * (dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
 * include/cpu_pace.h, include/classic_watch.h, src/firmware.c, GPL-2.0-or-later):
 *   - 4 ms duty-cycle slice with clamped late-wakeup / catch-up credit,
 *     zero-cost 100% bypass, reset on guest idle, and unscaled TB/DEC;
 *   - >=250 ms masked-DEC sampler (dec_pending && !MSR[EE]) with >1 s sleep-gap
 *     reset and 10 s sustained trigger + auto-clear on recovery.
 */
void ns_rpc_emit_hang_state(bool hanging, const char *reason) {
	const std::string escaped = ns_json_escape_str(reason ? reason : "masked_dec_10s");
	ns_rpc_enqueue_event([hanging, &escaped](uint64_t seq) {
		return std::string("{\"event\":\"hang_state\",\"seq\":") + std::to_string(seq) +
		       ",\"hanging\":" + (hanging ? "true" : "false") +
		       ",\"reason\":\"" + escaped + "\"}";
	});
}

void ns_rpc_set_guest_ready(bool ready) {
	ns_rpc_guest_ready.store(ready, std::memory_order_release);
}

void ns_rpc_emit_guest_ready(uint32_t ticks) {
	ns_rpc_guest_ready.store(true, std::memory_order_release);
	ns_rpc_enqueue_event([ticks](uint64_t seq) {
		return std::string("{\"event\":\"guest_ready\",\"seq\":") + std::to_string(seq) +
		       ",\"ticks\":" + std::to_string(ticks) + "}";
	});
}

bool ns_rpc_has_event_subscriber(void) {
	return ns_rpc_running.load(std::memory_order_acquire) &&
	       ns_rpc_subscriber_count.load(std::memory_order_acquire) > 0;
}

static bool ns_parse_guest_tools_installed_summary(const char *s,
                                                   unsigned *out_disc,
                                                   int *out_cert,
                                                   int *out_tz) {
	if (!s || !out_disc || !out_cert || !out_tz)
		return false;
	unsigned long disc = 0;
	int cert = -1;
	int tz = -1;
	int consumed = 0;
	if (sscanf(s, "disc=%lu cert=%d tz=%d%n", &disc, &cert, &tz, &consumed) != 3)
		return false;
	if (consumed <= 0 || s[consumed] != '\0')
		return false;
	if (disc > 65535ul || (cert != 0 && cert != 1) || (tz != 0 && tz != 1))
		return false;
	*out_disc = static_cast<unsigned>(disc);
	*out_cert = cert;
	*out_tz = tz;
	return true;
}

bool ns_rpc_emit_guest_settings_action(const char *kind,
                                       const char *target,
                                       int value_tristate,
                                       const char *value_str) {
	if (!ns_rpc_has_event_subscriber())
		return false;
	if (kind && strcmp(kind, "guest_tools_installed") == 0) {
		unsigned disc = 0;
		int cert = 0;
		int tz = 0;
		if (!ns_parse_guest_tools_installed_summary(value_str, &disc, &cert, &tz))
			return false;
		return ns_rpc_enqueue_event([disc, cert, tz](uint64_t seq) {
			return std::string("{\"event\":\"guest_tools_installed\",\"seq\":") +
			       std::to_string(seq) +
			       ",\"disc\":" + std::to_string(disc) +
			       ",\"cert\":" + (cert ? "true" : "false") +
			       ",\"tz\":" + (tz ? "true" : "false") + "}";
		});
	}
	const std::string kind_esc = ns_json_escape_str(kind ? kind : "");
	const std::string target_esc = ns_json_escape_str(target ? target : "");
	const bool has_str = value_str != nullptr;
	const std::string str_esc = has_str ? ns_json_escape_str(value_str) : std::string();
	return ns_rpc_enqueue_event([&kind_esc, &target_esc, value_tristate, has_str, &str_esc](uint64_t seq) {
		std::string json = "{\"event\":\"guest_settings_action\",\"seq\":" + std::to_string(seq) +
		                   ",\"kind\":\"" + kind_esc +
		                   "\",\"target\":\"" + target_esc + "\"";
		if (value_tristate == 0 || value_tristate == 1) {
			json.append(",\"value\":");
			json.append(value_tristate ? "true" : "false");
		}
		if (has_str) {
			json.append(",\"value_str\":\"");
			json.append(str_esc);
			json.push_back('"');
		}
		json.push_back('}');
		return json;
	});
}

static bool ns_rpc_emit_hibernate_requested(void) {
	uint64_t emitted_seq = 0;
	const bool queued = ns_rpc_enqueue_event([&emitted_seq](uint64_t seq) {
		emitted_seq = seq;
		return "{\"event\":\"hibernate_requested\",\"seq\":" + std::to_string(seq) + "}";
	});
	if (queued) {
		fprintf(stderr, "[HIBERNATE] emitted hibernate_requested seq=%llu\n",
		        (unsigned long long)emitted_seq);
	} else {
		fprintf(stderr, "[HIBERNATE] hibernate_requested dropped (no event subscriber)\n");
	}
	fflush(stderr);
	return queued;
}

extern "C" void ns_rpc_schedule_guest_hibernate(uint32_t delay_ms) {
	if (!ns_rpc_running.load(std::memory_order_acquire))
		return;
	const uint64_t now_ms = ns_rpc_monotonic_ms();
	uint64_t due_ms = now_ms + (uint64_t)delay_ms;
	if (due_ms == 0u)
		due_ms = 1u;
	uint64_t expected = 0u;
	if (!ns_rpc_hibernate_due_ms.compare_exchange_strong(
			expected, due_ms, std::memory_order_acq_rel)) {
		return;
	}
	/* The Mac still runs until then, and goes on if hibernating fails: no request has stopped. */
	ns_guest_agent_prepare_snapshot_quiesce();
	std::lock_guard<std::mutex> lock(ns_rpc_event_mutex);
	ns_rpc_wake_poll_locked();
}

static int ns_rpc_handle_extfs_list_roots(rpc_connection_t *conn) {
	if (rpc_method_get_no_args(conn) < 0)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	if (!ns_rpc_authorize_console_peer(conn))
		return RPC_ERROR_GENERIC;
	bool mounted = false;
	bool virtual_root = false;
	char primary[1024] = {};
	const size_t count = ss_extfs_get_snapshot(&mounted, &virtual_root,
	                                           primary, sizeof(primary),
	                                           nullptr, 0);
	std::vector<ExtFSMountRootInfo> items(count);
	const size_t got = ss_extfs_get_snapshot(&mounted, &virtual_root,
	                                         primary, sizeof(primary),
	                                         items.data(), count);
	std::string json = std::string("{\"mounted\":") +
	                   (mounted ? "true" : "false") +
	                   ",\"virtual_root\":" +
	                   (virtual_root ? "true" : "false") +
	                   ",\"primary\":\"" + ns_json_escape_str(primary) +
	                   "\",\"roots\":[";
	for (size_t i = 0; i < got; ++i) {
		if (i > 0)
			json.push_back(',');
		json += "{\"cnid\":" + std::to_string(items[i].cnid) +
		        ",\"name\":\"" + ns_json_escape_str(items[i].name) +
		        "\",\"path\":\"" + ns_json_escape_str(items[i].path) +
		        "\",\"read_only\":" + (items[i].read_only ? "true" : "false") +
		        ",\"open_handles\":" + std::to_string(items[i].open_handles) + "}";
	}
	json += "]}";
	return rpc_method_send_reply(conn, RPC_TYPE_STRING, json.c_str(), RPC_TYPE_INVALID);
}

static int ns_rpc_handle_extfs_add_root(rpc_connection_t *conn) {
	char *path = nullptr;
	char *label = nullptr;
	int32_t read_only = 0;
	if (rpc_method_get_args(conn,
	                        RPC_TYPE_STRING, &path,
	                        RPC_TYPE_STRING, &label,
	                        RPC_TYPE_INT32, &read_only,
	                        RPC_TYPE_INVALID) < 0) {
		free(path);
		free(label);
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	}
	if (!ns_rpc_authorize_console_peer(conn)) {
		free(path);
		free(label);
		return RPC_ERROR_GENERIC;
	}
	ExtFSMountRootInfo info = {};
	char err_buf[256] = {};
	const bool ok = ss_extfs_add_root(path ? path : "",
	                                  (label && label[0]) ? label : nullptr,
	                                  read_only != 0,
	                                  &info,
	                                  err_buf,
	                                  sizeof(err_buf));
	fprintf(stderr, "[EXTFS-LIVE] add ok=%d cnid=%u ro=%d err=%s\n",
	        ok ? 1 : 0, (unsigned)info.cnid, read_only ? 1 : 0,
	        ok ? "none" : err_buf);
	free(path);
	free(label);
	std::string json;
	if (ok) {
		json = std::string("{\"ok\":true,\"cnid\":") + std::to_string(info.cnid) +
		       ",\"name\":\"" + ns_json_escape_str(info.name) +
		       "\",\"path\":\"" + ns_json_escape_str(info.path) +
		       "\",\"read_only\":" + (info.read_only ? "true" : "false") +
		       ",\"mounted\":" + (ss_extfs_is_mounted() ? "true" : "false") +
		       ",\"error\":\"\"}";
	} else {
		json = std::string("{\"ok\":false,\"cnid\":0,\"name\":\"\",\"path\":\"\",\"read_only\":") +
		       (read_only ? "true" : "false") +
		       ",\"error\":\"" + ns_json_escape_str(err_buf) + "\"}";
	}
	return rpc_method_send_reply(conn, RPC_TYPE_STRING, json.c_str(), RPC_TYPE_INVALID);
}

static int ns_rpc_handle_extfs_remove_root(rpc_connection_t *conn) {
	char *path = nullptr;
	if (rpc_method_get_args(conn, RPC_TYPE_STRING, &path, RPC_TYPE_INVALID) < 0) {
		free(path);
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	}
	if (!ns_rpc_authorize_console_peer(conn)) {
		free(path);
		return RPC_ERROR_GENERIC;
	}
	uint32_t cnid = 0;
	char err_buf[256] = {};
	const bool ok = ss_extfs_remove_root(path ? path : "", &cnid, err_buf, sizeof(err_buf));
	fprintf(stderr, "[EXTFS-LIVE] remove ok=%d cnid=%u err=%s\n",
	        ok ? 1 : 0, (unsigned)cnid, ok ? "none" : err_buf);
	free(path);
	std::string json = std::string("{\"ok\":") + (ok ? "true" : "false") +
	                   ",\"cnid\":" + std::to_string(cnid) +
	                   ",\"error\":\"" + ns_json_escape_str(ok ? "" : err_buf) + "\"}";
	return rpc_method_send_reply(conn, RPC_TYPE_STRING, json.c_str(), RPC_TYPE_INVALID);
}

static int ns_rpc_handle_set_cpu_speed(rpc_connection_t *conn) {
	int32_t val = 0;
	if (rpc_method_get_args(conn, RPC_TYPE_INT32, &val, RPC_TYPE_INVALID) < 0)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	if (!ns_rpc_authorize_console_peer(conn))
		return RPC_ERROR_GENERIC;
	if (val < 1 || val > 100) {
		fprintf(stderr, "[RPC] set_cpu_speed REFUSED out-of-range value=%d (valid 1..100)\n",
		        (int)val);
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	}
	if (!ns_cpu_pace_set_percent((int)val))
		return RPC_ERROR_GENERIC;
	fprintf(stderr, "[RPC] cpu_speed → %d%%\n", (int)val);
	return RPC_ERROR_NO_ERROR;
}

static bool ns_guest_agent_wake_cpu_cb(void *) {
	return ns_ui_snapshot_wake_cpu();
}

#if defined(EXTFS_H) && defined(GUEST_AGENT_BRIDGE_H)
static bool ns_rpc_extfs_has_writable_root_cb(void *) {
	return ss_extfs_has_writable_root();
}

static bool ns_rpc_extfs_writable_add_guard_cb(ExtFSWritableCommitFn commit, void *opaque,
                                               char *err_buf, size_t err_cap) {
	return ns_guest_agent_commit_writable_share(commit, opaque, err_buf, err_cap);
}
#endif

struct NsRpcGestureExecCtx {
	rpc_connection_t *conn = nullptr;
};

static uint64_t ns_rpc_gesture_now_ms(void *) {
	return ns_rpc_monotonic_ms();
}

static void ns_rpc_gesture_sleep_ms(void *, uint32_t ms) {
	struct timespec ts = {};
	ts.tv_sec = static_cast<time_t>(ms / 1000u);
	ts.tv_nsec = static_cast<long>((ms % 1000u) * 1000000u);
	nanosleep(&ts, nullptr);
}

static bool ns_rpc_gesture_peer_disconnected(rpc_connection_t *conn) {
	if (!conn)
		return false;
	const int fd = rpc_connection_fd(conn);
	if (fd < 0)
		return true;
	char peek = 0;
	const ssize_t n = recv(fd, &peek, 1, MSG_PEEK | MSG_DONTWAIT);
	if (n == 0)
		return true;
	if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
		return true;
	return false;
}

static bool ns_rpc_gesture_read_obs(void *opaque, InputGestureGuestObs *out) {
	if (!out)
		return false;
	*out = InputGestureGuestObs{};
	const NsRpcGestureExecCtx *ctx = static_cast<const NsRpcGestureExecCtx *>(opaque);
	out->session_epoch = ns_gesture_session_epoch.load(std::memory_order_acquire);
	out->takeover_seq = ns_gesture_takeover_seq.load(std::memory_order_acquire);
	out->cancel_seq = ns_gesture_cancel_seq.load(std::memory_order_acquire);
	out->vm_sleeping = ns_vm_sleep_is_active();
	out->stop_requested = ns_rpc_stop_requested.load(std::memory_order_acquire);
	out->peer_disconnected = ctx ? ns_rpc_gesture_peer_disconnected(ctx->conn) : false;

	if (auto *usb_hook = ns_gesture_usb_obs_hook.load(std::memory_order_acquire)) {
		usb_hook(&out->usb_configured, &out->usb_reports_sent,
		         &out->usb_has_pending, &out->direct_pointer_active);
	}

#if defined(EMULATED_PPC) && EMULATED_PPC
	const uint32_t mtemp = ns_m18_bootstate_read32(0x0828u);
	const uint32_t raw   = ns_m18_bootstate_read32(0x082cu);
	const uint32_t mouse = ns_m18_bootstate_read32(0x0830u);
	const uint32_t ticks = ns_m18_bootstate_read32(0x016au);
	if (mtemp != 0xffffffffu && raw != 0xffffffffu && mouse != 0xffffffffu && ticks != 0xffffffffu) {
		const int32_t mt_y = static_cast<int32_t>(static_cast<int16_t>(mtemp >> 16));
		const int32_t mt_x = static_cast<int32_t>(static_cast<int16_t>(mtemp & 0xffffu));
		const int32_t rm_y = static_cast<int32_t>(static_cast<int16_t>(raw >> 16));
		const int32_t rm_x = static_cast<int32_t>(static_cast<int16_t>(raw & 0xffffu));
		const int32_t mo_y = static_cast<int32_t>(static_cast<int16_t>(mouse >> 16));
		const int32_t mo_x = static_cast<int32_t>(static_cast<int16_t>(mouse & 0xffffu));
		static constexpr int32_t kLo = -64, kHi = 4096;
		if (mt_x >= kLo && mt_x <= kHi && mt_y >= kLo && mt_y <= kHi &&
		    rm_x >= kLo && rm_x <= kHi && rm_y >= kLo && rm_y <= kHi &&
		    mo_x >= kLo && mo_x <= kHi && mo_y >= kLo && mo_y <= kHi) {
			out->guest_readable = true;
			out->mtemp_x = mt_x;
			out->mtemp_y = mt_y;
			out->raw_mouse_x = rm_x;
			out->raw_mouse_y = rm_y;
			out->mouse_x = mo_x;
			out->mouse_y = mo_y;
			out->guest_ticks = ticks;
		}
	}
	const uint32_t mb_word = ns_m18_bootstate_read32(0x0170u);
	if (mb_word != 0xffffffffu) {
		out->mb_readable = true;
		// Mac OS Inside Macintosh: bit 7 of MBState ($0172) is 0 when the mouse button
		// is down and 1 (0x80) when up; low bits may be non-zero on some ROMs.
		out->mb_down = (((mb_word >> 8) & 0x80u) == 0u);
	}
#endif
	return true;
}

static void ns_rpc_gesture_move_pointer(void *, int32_t x, int32_t y) {
#if defined(USE_SDL_VIDEO) && SDL_VERSION_ATLEAST(3, 0, 0)
	HostMouseMoved(static_cast<int>(x), static_cast<int>(y));
	SDLVideoRecordAbsoluteMotionTrace(static_cast<int>(x), static_cast<int>(y));
#else
	(void)x;
	(void)y;
#endif
}

static void ns_rpc_gesture_set_button(void *, int32_t button, bool down) {
#if defined(USE_SDL_VIDEO) && SDL_VERSION_ATLEAST(3, 0, 0)
	NSATIRepaintLedgerMarkAction(down ? "mouse-down" : "mouse-up",
	                             static_cast<uint32>(button));
	(down ? HostMouseDown : HostMouseUp)(static_cast<int>(button));
#else
	(void)button;
	(void)down;
#endif
}

static void ns_rpc_gesture_set_rel_mode(void *, bool relative) {
#if defined(USE_SDL_VIDEO) && SDL_VERSION_ATLEAST(3, 0, 0)
	ns_rpc_mouse_rel_mode.store(relative, std::memory_order_release);
	HostMouseSetRelMode(relative);
#else
	(void)relative;
#endif
}

static void ns_rpc_gesture_move_rel(void *, int32_t dx, int32_t dy) {
#if defined(USE_SDL_VIDEO) && SDL_VERSION_ATLEAST(3, 0, 0)
	HostMouseMoved(static_cast<int>(dx), static_cast<int>(dy));
#else
	(void)dx;
	(void)dy;
#endif
}

static void ns_rpc_gesture_convert_host_point(void *, int32_t *x, int32_t *y) {
#if defined(USE_SDL_VIDEO) && SDL_VERSION_ATLEAST(3, 0, 0)
	int tx = static_cast<int>(*x);
	int ty = static_cast<int>(*y);
	SDLVideoConvertHostPointToGuest(&tx, &ty);
	*x = static_cast<int32_t>(tx);
	*y = static_cast<int32_t>(ty);
#else
	(void)x;
	(void)y;
#endif
}

static std::string ns_rpc_run_input_gesture(rpc_connection_t *conn, const InputGesturePlan &guest_plan) {
#if defined(USE_SDL_VIDEO) && SDL_VERSION_ATLEAST(3, 0, 0)
	bool leave_rel = ns_rpc_mouse_rel_mode.exchange(false, std::memory_order_acq_rel);
	if (SDLVideoIsMouseGrabbed()) {
		if (!SDLVideoEnsureMouseUngrabbedSync())
			leave_rel = true;
	}
	if (leave_rel)
		HostMouseSetRelMode(false);
#endif
	NsRpcGestureExecCtx ctx{conn};
	InputGestureOps ops{};
	ops.opaque = &ctx;
	ops.now_ms = ns_rpc_gesture_now_ms;
	ops.sleep_ms = ns_rpc_gesture_sleep_ms;
	ops.read_obs = ns_rpc_gesture_read_obs;
	ops.move_pointer = ns_rpc_gesture_move_pointer;
	ops.set_button = ns_rpc_gesture_set_button;
	ops.set_rel_mode = ns_rpc_gesture_set_rel_mode;
	ops.move_rel = ns_rpc_gesture_move_rel;

	InputGestureResult result{};
	input_gesture_execute(guest_plan, ops, result);
	return input_gesture_result_to_json(result);
}

// #228: Bounded guest-timed native pointer gesture RPC (shipping in both
// NS_ENABLE_DIAGNOSTICS=1 and =0; zero guest software; usb_hid_mouse.h unchanged).
static int ns_rpc_handle_input_gesture(rpc_connection_t *conn) {
	char *plan_str = nullptr;
	if (rpc_method_get_args(conn, RPC_TYPE_STRING, &plan_str, RPC_TYPE_INVALID) < 0) {
		free(plan_str);
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	}
	if (!ns_rpc_authorize_console_peer(conn)) {
		free(plan_str);
		return RPC_ERROR_GENERIC;
	}
	const std::string raw_json = plan_str ? plan_str : "";
	free(plan_str);

	int32_t guest_w = 0, guest_h = 0;
#if defined(EMULATED_PPC) && EMULATED_PPC
	{
		// Read live guest CrsrPin bottom/right ($0838) so out-of-screen coordinates
		// are rejected before pressing even in headless managed console runs.
		const uint32_t pin_br = ns_m18_bootstate_read32(0x0838u);
		if (pin_br != 0xffffffffu) {
			const int32_t pb = static_cast<int32_t>(static_cast<int16_t>(pin_br >> 16));
			const int32_t pr = static_cast<int32_t>(static_cast<int16_t>(pin_br & 0xffffu));
			if (pr >= 320 && pr <= INPUT_GESTURE_MAX_COORD &&
			    pb >= 240 && pb <= INPUT_GESTURE_MAX_COORD) {
				guest_w = pr;
				guest_h = pb;
			}
		}
	}
#endif
	int32_t host_w = 0, host_h = 0;
#if defined(USE_SDL_VIDEO) && SDL_VERSION_ATLEAST(3, 0, 0)
	{
		int hw = 0, hh = 0;
		if (SDLVideoGetPublishedHostExtent(&hw, &hh) && hw > 0 && hh > 0) {
			host_w = static_cast<int32_t>(hw);
			host_h = static_cast<int32_t>(hh);
		}
	}
	if (guest_w == 0 || guest_h == 0) {
		int wx = 0, wy = 0, ww = 0, wh = 0, dw = 0, dh = 0;
		bool pos_valid = false, fs = false;
		if (SDLVideoGetWindowFrame(&wx, &wy, &ww, &wh, &pos_valid, &fs, &dw, &dh) &&
		    ww > 0 && wh > 0) {
			guest_w = static_cast<int32_t>(ww);
			guest_h = static_cast<int32_t>(wh);
		}
	}
#endif

	InputGesturePlan plan{};
	std::string parse_err;
	if (!input_gesture_prepare_guest_plan(
	        raw_json, host_w, host_h, guest_w, guest_h,
	        ns_rpc_gesture_convert_host_point, nullptr, plan, parse_err)) {
		InputGestureResult rej{};
		rej.ok = false;
		rej.status = "rejected";
		rej.reason = parse_err;
		rej.session_epoch = ns_gesture_session_epoch.load(std::memory_order_acquire);
		const std::string reply = input_gesture_result_to_json(rej);
		return rpc_method_send_reply(conn, RPC_TYPE_STRING, reply.c_str(), RPC_TYPE_INVALID);
	}

	if (plan.action == INPUT_GESTURE_ACTION_CAPABILITIES) {
		InputGestureResult cap{};
		cap.ok = true;
		cap.status = "completed";
		cap.reason = "capabilities";
#if defined(EMULATED_PPC) && EMULATED_PPC
		cap.supported = true;
#else
		cap.supported = false;
#endif
		cap.session_epoch = ns_gesture_session_epoch.load(std::memory_order_acquire);
		const std::string reply = input_gesture_result_to_json(cap);
		return rpc_method_send_reply(conn, RPC_TYPE_STRING, reply.c_str(), RPC_TYPE_INVALID);
	}

	if (plan.action == INPUT_GESTURE_ACTION_CANCEL) {
		const bool was_active = ns_gesture_active.load(std::memory_order_acquire);
		ns_gesture_cancel_seq.fetch_add(1, std::memory_order_acq_rel);
		InputGestureResult can{};
		can.ok = true;
		can.status = "cancelled";
		can.reason = was_active ? "cancel_requested" : "no_active_gesture";
		can.session_epoch = ns_gesture_session_epoch.load(std::memory_order_acquire);
		const std::string reply = input_gesture_result_to_json(can);
		return rpc_method_send_reply(conn, RPC_TYPE_STRING, reply.c_str(), RPC_TYPE_INVALID);
	}

	// Capture monotonic cancel sequence BEFORE claiming ns_gesture_active so any
	// concurrent cancel bump (including between CAS and worker thread start) is never lost.
	const uint64_t baseline_cancel_seq = ns_gesture_cancel_seq.load(std::memory_order_acquire);
	bool expected = false;
	if (!ns_gesture_active.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
		InputGestureResult busy{};
		busy.ok = false;
		busy.status = "busy";
		busy.reason = "gesture_already_active";
		busy.steps_requested = static_cast<int32_t>(plan.steps.size());
		busy.session_epoch = ns_gesture_session_epoch.load(std::memory_order_acquire);
		const std::string reply = input_gesture_result_to_json(busy);
		return rpc_method_send_reply(conn, RPC_TYPE_STRING, reply.c_str(), RPC_TYPE_INVALID);
	}
	plan.has_baseline_cancel_seq = true;
	plan.baseline_cancel_seq = baseline_cancel_seq;

	if (ns_rpc_dispatch_peer && ns_rpc_dispatch_peer->conn == conn) {
		ns_rpc_pending_gesture_handoff.conn = conn;
		ns_rpc_pending_gesture_handoff.plan = std::move(plan);
		ns_rpc_pending_gesture_handoff.active = true;
		return RPC_DEFERRED_REPLY;
	}

	const std::string reply = ns_rpc_run_input_gesture(conn, plan);
	ns_gesture_active.store(false, std::memory_order_release);
	return rpc_method_send_reply(conn, RPC_TYPE_STRING, reply.c_str(), RPC_TYPE_INVALID);
}

// #159 C2: Cooperative Guest Agent RPC (active in both NS_ENABLE_DIAGNOSTICS=1 and =0).
// Replies always carry "trust":"guest-cooperative" and are never a gate verdict.
static int ns_rpc_handle_guest_agent_request(rpc_connection_t *conn) {
	char *req_str = nullptr;
	if (rpc_method_get_args(conn, RPC_TYPE_STRING, &req_str, RPC_TYPE_INVALID) < 0) {
		free(req_str);
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	}
	if (!ns_rpc_authorize_console_peer(conn)) {
		free(req_str);
		return RPC_ERROR_GENERIC;
	}
	const std::string req_json = req_str ? req_str : "";
	free(req_str);
	if (ns_rpc_dispatch_peer && ns_rpc_dispatch_peer->conn == conn) {
		if (ns_rpc_agent_inflight.load(std::memory_order_acquire) >= NS_RPC_MAX_AGENT_WORKERS) {
			const std::string busy = ns_guest_agent_rpc_busy(req_json);
			return rpc_method_send_reply(conn, RPC_TYPE_STRING, busy.c_str(), RPC_TYPE_INVALID);
		}
		ns_rpc_pending_agent_handoff.conn = conn;
		ns_rpc_pending_agent_handoff.req_json = req_json;
		return RPC_DEFERRED_REPLY;
	}
	const std::string reply = ns_guest_agent_rpc_request(
	    req_json, ns_guest_agent_wake_cpu_cb, nullptr);
	return rpc_method_send_reply(conn, RPC_TYPE_STRING, reply.c_str(), RPC_TYPE_INVALID);
}

#if !NS_ENABLE_DIAGNOSTICS
static int ns_rpc_handle_dev_only_disabled(rpc_connection_t *conn) {
	(void)conn;
	return RPC_ERROR_GENERIC;
}
#endif

static rpc_method_descriptor_t ns_rpc_methods[] = {
#if defined(USE_SDL_VIDEO) && SDL_VERSION_ATLEAST(3, 0, 0)
	{ RPC_METHOD_INPUT_LOCKOUT,  ns_rpc_handle_input_lockout },
	{ RPC_METHOD_FRAMESKIP,      ns_rpc_handle_frameskip },
	{ RPC_METHOD_MOUSE_GRAB,     ns_rpc_handle_mouse_grab },
	{ RPC_METHOD_MOUSE_MOTION_REL, ns_rpc_handle_mouse_motion_rel },
	{ RPC_METHOD_MOUSE_REL_MODE, ns_rpc_handle_mouse_rel_mode },
#if NS_ENABLE_DIAGNOSTICS
	{ RPC_METHOD_INPUT_TRACE_PHASE, ns_rpc_handle_input_trace_phase },
	{ RPC_METHOD_EXTFS_SAVE_TRACE, ns_rpc_handle_extfs_save_trace },
#else
	{ RPC_METHOD_INPUT_TRACE_PHASE, ns_rpc_handle_dev_only_disabled },
	{ RPC_METHOD_EXTFS_SAVE_TRACE, ns_rpc_handle_dev_only_disabled },
#endif
	{ RPC_METHOD_INPUT_CURSOR_POINT, ns_rpc_handle_input_cursor_point },
	{ RPC_METHOD_WINDOW_VISIBLE, ns_rpc_handle_window_visible },
	{ RPC_METHOD_DISPLAY_SIZE,   ns_rpc_handle_display_size },
	{ RPC_METHOD_DISPLAY_RESIZE, ns_rpc_handle_display_resize },
	{ RPC_METHOD_CONSOLE_FRAME,  ns_rpc_handle_console_frame },
	{ RPC_METHOD_SET_WINDOW_TITLE, ns_rpc_handle_set_window_title },
	{ RPC_METHOD_GET_WINDOW_FRAME, ns_rpc_handle_get_window_frame },
	{ RPC_METHOD_SET_WINDOW_FRAME, ns_rpc_handle_set_window_frame },
	{ RPC_METHOD_SET_FULLSCREEN, ns_rpc_handle_set_fullscreen },
	{ RPC_METHOD_SET_SEAMLESS,   ns_rpc_handle_set_seamless },
	{ RPC_METHOD_GET_SEAMLESS,   ns_rpc_handle_get_seamless },
	{ RPC_METHOD_SYNC_CHROME,    ns_rpc_handle_sync_chrome },
	{ RPC_METHOD_RAISE_WINDOW,   ns_rpc_handle_raise_window },
	{ RPC_METHOD_INPUT_POINTER,  ns_rpc_handle_input_pointer },
	{ RPC_METHOD_INPUT_BUTTON,   ns_rpc_handle_input_button },
	{ RPC_METHOD_INPUT_KEY,      ns_rpc_handle_input_key },
#endif
	{ RPC_METHOD_GET_STATS,      ns_rpc_handle_get_stats },
#if NS_ENABLE_DIAGNOSTICS
	{ RPC_METHOD_READ_MEMORY,    ns_rpc_handle_read_memory },
	{ RPC_METHOD_DUMP_REGISTERS, ns_rpc_handle_dump_registers },
	{ RPC_METHOD_CPU_STATE_SNAPSHOT, ns_rpc_handle_cpu_state_snapshot },
	{ RPC_METHOD_RUNTIME_PC_PROBE, ns_rpc_handle_runtime_pc_probe },
#else
	{ RPC_METHOD_READ_MEMORY,    ns_rpc_handle_dev_only_disabled },
	{ RPC_METHOD_DUMP_REGISTERS, ns_rpc_handle_dev_only_disabled },
	{ RPC_METHOD_CPU_STATE_SNAPSHOT, ns_rpc_handle_dev_only_disabled },
	{ RPC_METHOD_RUNTIME_PC_PROBE, ns_rpc_handle_dev_only_disabled },
#endif
	{ RPC_METHOD_UI_SNAPSHOT,    ns_rpc_handle_ui_snapshot },
#if NS_ENABLE_DIAGNOSTICS
	{ RPC_METHOD_GET_PROFILE,    ns_rpc_handle_get_profile },
	{ RPC_METHOD_GET_FALLBACKS,  ns_rpc_handle_get_fallbacks },
	{ RPC_METHOD_GET_TIMING,     ns_rpc_handle_get_timing },
	{ RPC_METHOD_GET_OPCODE_MIX, ns_rpc_handle_opcode_mix },
	{ RPC_METHOD_GET_HEATMAP,    ns_rpc_handle_heatmap },
	{ RPC_METHOD_MEM_SEARCH,     ns_rpc_handle_mem_search },
	{ RPC_METHOD_MEM_READ_JSON,  ns_rpc_handle_mem_read_json },
	{ RPC_METHOD_PROFILE_PHASE,  ns_rpc_handle_profile_phase },
	{ RPC_METHOD_GET_PHASE_PROFILE, ns_rpc_handle_get_phase_profile },
#else
	{ RPC_METHOD_GET_PROFILE,    ns_rpc_handle_dev_only_disabled },
	{ RPC_METHOD_GET_FALLBACKS,  ns_rpc_handle_dev_only_disabled },
	{ RPC_METHOD_GET_TIMING,     ns_rpc_handle_dev_only_disabled },
	{ RPC_METHOD_GET_OPCODE_MIX, ns_rpc_handle_dev_only_disabled },
	{ RPC_METHOD_GET_HEATMAP,    ns_rpc_handle_dev_only_disabled },
	{ RPC_METHOD_MEM_SEARCH,     ns_rpc_handle_dev_only_disabled },
	{ RPC_METHOD_MEM_READ_JSON,  ns_rpc_handle_dev_only_disabled },
	{ RPC_METHOD_PROFILE_PHASE,  ns_rpc_handle_dev_only_disabled },
	{ RPC_METHOD_GET_PHASE_PROFILE, ns_rpc_handle_dev_only_disabled },
#endif
	{ RPC_METHOD_OPTICAL_INSERT, ns_rpc_handle_optical_insert },
	{ RPC_METHOD_OPTICAL_EJECT, ns_rpc_handle_optical_eject },
	{ RPC_METHOD_VOLUME_ATTACH, ns_rpc_handle_volume_attach },
	{ RPC_METHOD_VOLUME_DETACH, ns_rpc_handle_volume_detach },
	{ RPC_METHOD_VOLUME_WINDOW_OPEN, ns_rpc_handle_volume_window_open },
	{ RPC_METHOD_VOLUME_WINDOW_CLOSE, ns_rpc_handle_volume_window_close },
	{ RPC_METHOD_VOLUME_LIST, ns_rpc_handle_volume_list },
#if NS_ENABLE_DIAGNOSTICS
	{ RPC_METHOD_SFX_CAPSULE_CONTROL, ns_rpc_handle_sfx_capsule_control },
	{ RPC_METHOD_GET_SFX_CAPSULE, ns_rpc_handle_get_sfx_capsule },
	// Unconditional (not gated on SDL_VERSION_ATLEAST(3,0,0) above): #1041's
	// audio journey needs this on the SDL2 build too.
	{ RPC_METHOD_AUDIO_MUTE, ns_rpc_handle_audio_mute },
#else
	{ RPC_METHOD_SFX_CAPSULE_CONTROL, ns_rpc_handle_dev_only_disabled },
	{ RPC_METHOD_GET_SFX_CAPSULE, ns_rpc_handle_dev_only_disabled },
	{ RPC_METHOD_AUDIO_MUTE, ns_rpc_handle_dev_only_disabled },
#endif
	{ RPC_METHOD_HOST_AUDIO_QUIET, ns_rpc_handle_host_audio_quiet },
	{ RPC_METHOD_SET_MEDIA_CAPTURE, ns_rpc_handle_set_media_capture },
	{ RPC_METHOD_GET_MEDIA_CAPTURE, ns_rpc_handle_get_media_capture },
	{ RPC_METHOD_EXTFS_LIST_ROOTS,  ns_rpc_handle_extfs_list_roots },
	{ RPC_METHOD_EXTFS_ADD_ROOT,    ns_rpc_handle_extfs_add_root },
	{ RPC_METHOD_EXTFS_REMOVE_ROOT, ns_rpc_handle_extfs_remove_root },
	{ RPC_METHOD_SET_VM_SLEEP,   ns_rpc_handle_set_vm_sleep },
	{ RPC_METHOD_GET_VM_SLEEP,   ns_rpc_handle_get_vm_sleep },
	{ RPC_METHOD_SAVE_SNAPSHOT,  ns_rpc_handle_save_snapshot },
	{ RPC_METHOD_GET_SNAPSHOT_STATUS, ns_rpc_handle_get_snapshot_status },
	{ RPC_METHOD_SUBSCRIBE_EVENTS, ns_rpc_handle_subscribe_events },
	{ RPC_METHOD_SYNC_GUEST_STATUS, ns_rpc_handle_sync_guest_status },
	{ RPC_METHOD_YIELD_ACTIVATION, ns_rpc_handle_yield_activation },
	{ RPC_METHOD_SYNC_GUEST_NAME, ns_rpc_handle_sync_guest_name },
	{ RPC_METHOD_SET_CPU_SPEED,  ns_rpc_handle_set_cpu_speed },
	{ RPC_METHOD_GUEST_AGENT_REQUEST, ns_rpc_handle_guest_agent_request },
	{ RPC_METHOD_INPUT_GESTURE,  ns_rpc_handle_input_gesture },
};

static void ns_rpc_close_peer_entry(NsRpcPeer &peer) {
	if (!peer.conn)
		return;
	if (peer.role == NsRpcPeerRole::EventSubscriber)
		ns_rpc_subscriber_count.fetch_sub(1, std::memory_order_acq_rel);
	rpc_close_peer(peer.conn);
	peer.conn = nullptr;
}

static void ns_rpc_set_peer_timeouts(int fd) {
	if (fd < 0)
		return;
	// Bound blocking send/recv on accepted peers to 2s so a stalled or slowloris
	// peer cannot wedge the poll thread across concurrent clients.
	struct timeval tv;
	tv.tv_sec = 2;
	tv.tv_usec = 0;
	(void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	(void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

static void ns_rpc_flush_queued_events(std::vector<NsRpcPeer> &peers) {
	std::vector<std::string> batch;
	{
		std::lock_guard<std::mutex> lock(ns_rpc_event_mutex);
		if (ns_rpc_event_queue.empty())
			return;
		batch.reserve(ns_rpc_event_queue.size());
		while (!ns_rpc_event_queue.empty()) {
			batch.push_back(std::move(ns_rpc_event_queue.front()));
			ns_rpc_event_queue.pop_front();
		}
	}
	for (const std::string &json : batch) {
		for (size_t i = 0; i < peers.size();) {
			if (peers[i].role != NsRpcPeerRole::EventSubscriber) {
				++i;
				continue;
			}
			const int r1 = rpc_method_send_reply(
				peers[i].conn, RPC_TYPE_STRING, json.c_str(), RPC_TYPE_INVALID);
			const int r2 = (r1 == RPC_ERROR_NO_ERROR)
				? rpc_method_send_ack(peers[i].conn)
				: r1;
			if (r2 != RPC_ERROR_NO_ERROR) {
				ns_rpc_close_peer_entry(peers[i]);
				peers.erase(peers.begin() + (ptrdiff_t)i);
			} else {
				++i;
			}
		}
	}
}

static void ns_rpc_reap_and_reattach_agent_peers(std::vector<NsRpcPeer> &peers) {
	std::vector<NsRpcAgentWorker> finished;
	std::vector<NsRpcPeer> reattach;
	{
		std::lock_guard<std::mutex> lock(ns_rpc_agent_workers_mu);
		for (size_t i = 0; i < ns_rpc_agent_workers.size();) {
			if (ns_rpc_agent_workers[i].done &&
			    ns_rpc_agent_workers[i].done->load(std::memory_order_acquire)) {
				finished.push_back(std::move(ns_rpc_agent_workers[i]));
				ns_rpc_agent_workers.erase(ns_rpc_agent_workers.begin() + (ptrdiff_t)i);
			} else {
				++i;
			}
		}
		reattach.swap(ns_rpc_reattach_peers);
	}
	for (NsRpcAgentWorker &w : finished) {
		if (w.thread.joinable())
			w.thread.join();
	}
	for (NsRpcPeer &p : reattach) {
		if (p.conn)
			peers.push_back(p);
	}
}

static void ns_rpc_spawn_agent_worker(rpc_connection_t *conn, std::string req_json) {
	auto done = std::make_shared<std::atomic<bool>>(false);
	ns_rpc_agent_inflight.fetch_add(1, std::memory_order_acq_rel);
	try {
		std::thread worker([conn, req_json = std::move(req_json), done]() {
			const std::string reply = ns_guest_agent_rpc_request(
			    req_json, ns_guest_agent_wake_cpu_cb, nullptr);
			const bool ok = !ns_rpc_stop_requested.load(std::memory_order_acquire) &&
			                rpc_method_send_reply(conn, RPC_TYPE_STRING, reply.c_str(), RPC_TYPE_INVALID) == RPC_ERROR_NO_ERROR &&
			                rpc_method_send_ack(conn) == RPC_ERROR_NO_ERROR;
			if (ok && !ns_rpc_stop_requested.load(std::memory_order_acquire)) {
				{
					std::lock_guard<std::mutex> lock(ns_rpc_agent_workers_mu);
					ns_rpc_reattach_peers.push_back(NsRpcPeer{conn, NsRpcPeerRole::Control});
				}
				std::lock_guard<std::mutex> elock(ns_rpc_event_mutex);
				ns_rpc_wake_poll_locked();
			} else {
				rpc_close_peer(conn);
			}
			ns_rpc_agent_inflight.fetch_sub(1, std::memory_order_acq_rel);
			done->store(true, std::memory_order_release);
		});
		try {
			std::lock_guard<std::mutex> lock(ns_rpc_agent_workers_mu);
			ns_rpc_agent_workers.push_back(NsRpcAgentWorker{std::move(worker), std::move(done)});
		} catch (...) {
			if (worker.joinable())
				worker.join();
			return;
		}
	} catch (...) {
		ns_rpc_agent_inflight.fetch_sub(1, std::memory_order_acq_rel);
		rpc_close_peer(conn);
	}
}

static void ns_rpc_spawn_gesture_worker(rpc_connection_t *conn, InputGesturePlan plan) {
	auto done = std::make_shared<std::atomic<bool>>(false);
	try {
		std::thread worker([conn, plan = std::move(plan), done]() {
			const std::string reply = ns_rpc_run_input_gesture(conn, plan);
			ns_gesture_active.store(false, std::memory_order_release);
			const bool ok = !ns_rpc_stop_requested.load(std::memory_order_acquire) &&
			                rpc_method_send_reply(conn, RPC_TYPE_STRING, reply.c_str(), RPC_TYPE_INVALID) == RPC_ERROR_NO_ERROR &&
			                rpc_method_send_ack(conn) == RPC_ERROR_NO_ERROR;
			if (ok && !ns_rpc_stop_requested.load(std::memory_order_acquire)) {
				{
					std::lock_guard<std::mutex> lock(ns_rpc_agent_workers_mu);
					ns_rpc_reattach_peers.push_back(NsRpcPeer{conn, NsRpcPeerRole::Control});
				}
				std::lock_guard<std::mutex> elock(ns_rpc_event_mutex);
				ns_rpc_wake_poll_locked();
			} else {
				rpc_close_peer(conn);
			}
			done->store(true, std::memory_order_release);
		});
		try {
			std::lock_guard<std::mutex> lock(ns_rpc_agent_workers_mu);
			ns_rpc_agent_workers.push_back(NsRpcAgentWorker{std::move(worker), std::move(done)});
		} catch (...) {
			if (worker.joinable())
				worker.join();
			return;
		}
	} catch (...) {
		ns_gesture_active.store(false, std::memory_order_release);
		rpc_close_peer(conn);
	}
}

static void *ns_rpc_poll_main(void *) {
	std::vector<NsRpcPeer> peers;
	peers.reserve(NS_RPC_MAX_PEERS);

	while (!ns_rpc_stop_requested.load(std::memory_order_acquire)) {
		ns_rpc_reap_and_reattach_agent_peers(peers);
#if defined(USE_SDL_VIDEO) && SDL_VERSION_ATLEAST(3, 0, 0)
		expire_console_frame_channel();
#endif
		const uint64_t hib_due = ns_rpc_hibernate_due_ms.load(std::memory_order_acquire);
		if (hib_due != 0u && ns_rpc_monotonic_ms() >= hib_due) {
			if (ns_rpc_hibernate_due_ms.exchange(0u, std::memory_order_acq_rel) != 0u)
				(void)ns_rpc_emit_hibernate_requested();
		}
		ns_rpc_flush_queued_events(peers);
		if (ns_rpc_stop_requested.load(std::memory_order_acquire))
			break;

		std::vector<struct pollfd> pfds;
		pfds.reserve(2 + peers.size());

		struct pollfd wake_pfd = {};
		wake_pfd.fd = ns_rpc_wake_pipe[0];
		wake_pfd.events = POLLIN;
		pfds.push_back(wake_pfd);

		const int server_fd = rpc_server_fd(ns_rpc_server);
		const bool poll_accept = (server_fd >= 0 && peers.size() < NS_RPC_MAX_PEERS);
		size_t accept_idx = SIZE_MAX;
		if (poll_accept) {
			accept_idx = pfds.size();
			struct pollfd srv_pfd = {};
			srv_pfd.fd = server_fd;
			srv_pfd.events = POLLIN;
			pfds.push_back(srv_pfd);
		}

		const size_t peers_start_idx = pfds.size();
		for (const NsRpcPeer &peer : peers) {
			struct pollfd pfd = {};
			pfd.fd = rpc_connection_fd(peer.conn);
			pfd.events = POLLIN;
			pfds.push_back(pfd);
		}

		int timeout_ms = -1;
#if defined(USE_SDL_VIDEO) && SDL_VERSION_ATLEAST(3, 0, 0)
		if (ns_console_peer.load(std::memory_order_relaxed) >= 0)
			timeout_ms = 100;
#endif
		const uint64_t hib_due_wait = ns_rpc_hibernate_due_ms.load(std::memory_order_acquire);
		if (hib_due_wait != 0u) {
			const uint64_t now_ms = ns_rpc_monotonic_ms();
			const int rem_ms = (now_ms >= hib_due_wait)
				? 0
				: (int)std::min<uint64_t>(hib_due_wait - now_ms, 1000u);
			if (timeout_ms < 0 || rem_ms < timeout_ms)
				timeout_ms = rem_ms;
		}
		const int ready = poll(pfds.data(), (nfds_t)pfds.size(), timeout_ms);
		if (ready < 0) {
			if (errno == EINTR)
				continue;
			break;
		}

		if (pfds[0].revents & POLLIN) {
			char drain[64];
			while (read(ns_rpc_wake_pipe[0], drain, sizeof(drain)) > 0) {}
		}
		if (ns_rpc_stop_requested.load(std::memory_order_acquire))
			break;

		std::vector<bool> drop_peer(peers.size(), false);
		for (size_t i = 0; i < peers.size(); ++i) {
			const short revents = pfds[peers_start_idx + i].revents;
			if (revents == 0)
				continue;
			if (revents & (POLLERR | POLLNVAL)) {
				drop_peer[i] = true;
				continue;
			}
			const int pfd = rpc_connection_fd(peers[i].conn);
			if (revents & POLLIN) {
				char peek = 0;
				const ssize_t n = recv(pfd, &peek, 1, MSG_PEEK | MSG_DONTWAIT);
				if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
					drop_peer[i] = true;
					continue;
				}
				if (peers[i].role == NsRpcPeerRole::EventSubscriber) {
					// Subscriber streams are server-push only after subscribe_events;
					// refuse further method dispatch cleanly by closing the stream.
					if (n > 0)
						drop_peer[i] = true;
					continue;
				}
				ns_rpc_pending_agent_handoff.conn = nullptr;
				ns_rpc_pending_agent_handoff.req_json.clear();
				ns_rpc_pending_gesture_handoff.conn = nullptr;
				ns_rpc_pending_gesture_handoff.active = false;
				ns_rpc_dispatch_peer = &peers[i];
				const int ret = rpc_dispatch(peers[i].conn);
				ns_rpc_dispatch_peer = nullptr;
				if (ns_rpc_pending_agent_handoff.conn == peers[i].conn) {
					rpc_connection_t *handed_conn = peers[i].conn;
					std::string req_json = std::move(ns_rpc_pending_agent_handoff.req_json);
					ns_rpc_pending_agent_handoff.conn = nullptr;
					ns_rpc_pending_agent_handoff.req_json.clear();
					peers[i].conn = nullptr;
					drop_peer[i] = true;
					if (ret < 0 || ns_rpc_stop_requested.load(std::memory_order_acquire)) {
						rpc_close_peer(handed_conn);
					} else {
						ns_rpc_spawn_agent_worker(handed_conn, std::move(req_json));
					}
				} else if (ns_rpc_pending_gesture_handoff.active &&
				           ns_rpc_pending_gesture_handoff.conn == peers[i].conn) {
					rpc_connection_t *handed_conn = peers[i].conn;
					InputGesturePlan plan = std::move(ns_rpc_pending_gesture_handoff.plan);
					ns_rpc_pending_gesture_handoff.conn = nullptr;
					ns_rpc_pending_gesture_handoff.active = false;
					peers[i].conn = nullptr;
					drop_peer[i] = true;
					if (ret < 0 || ns_rpc_stop_requested.load(std::memory_order_acquire)) {
						ns_gesture_active.store(false, std::memory_order_release);
						rpc_close_peer(handed_conn);
					} else {
						ns_rpc_spawn_gesture_worker(handed_conn, std::move(plan));
					}
				} else if (ret < 0) {
					drop_peer[i] = true;
				}
			} else if (revents & POLLHUP) {
				drop_peer[i] = true;
			}
		}

		for (size_t i = peers.size(); i > 0; --i) {
			const size_t idx = i - 1;
			if (drop_peer[idx]) {
				ns_rpc_close_peer_entry(peers[idx]);
				peers.erase(peers.begin() + (ptrdiff_t)idx);
			}
		}

		if (accept_idx != SIZE_MAX && (pfds[accept_idx].revents & POLLIN)) {
			while (peers.size() < NS_RPC_MAX_PEERS) {
				rpc_connection_t *peer_conn = rpc_accept_peer_nb(ns_rpc_server);
				if (!peer_conn)
					break;
				// Fail closed at accept() before consuming a peer slot if the
				// kernel peer credentials do not match our EUID (same rule as
				// `console_frame.rs`).
				if (rpc_peer_is_same_uid(peer_conn) <= 0) {
					rpc_close_peer(peer_conn);
					continue;
				}
				ns_rpc_set_peer_timeouts(rpc_connection_fd(peer_conn));
				peers.push_back(NsRpcPeer{peer_conn, NsRpcPeerRole::Control});
			}
		}
	}

	for (NsRpcPeer &peer : peers)
		ns_rpc_close_peer_entry(peer);
	peers.clear();
	return nullptr;
}

void ns_rpc_init_server(void) {
	char socket_ident[64];
	snprintf(socket_ident, sizeof socket_ident,
	         "sheepshaver-%d", (int)getpid());
	ns_rpc_socket_path[0] = '\0';
	// Resolve and clear discovery before binding. A process killed before
	// ns_rpc_exit_server() can leave the discovery file behind; publishing that
	// old endpoint makes a client contact an unrelated dead run after the next
	// launch instead of failing closed while this server initializes.
	const char *discovery = getenv("NS_RPC_DISCOVERY_FILE");
	if (discovery && discovery[0])
		snprintf(ns_rpc_discovery_path, sizeof ns_rpc_discovery_path, "%s", discovery);
	unlink(ns_rpc_discovery_path);

	// rpc_init_server() resolves and verifies the per-user 0700 socket
	// directory before unlinking any stale socket inode or binding, so a bare
	// identifier keeps the bound and published paths identical across Darwin
	// and Linux.
	ns_rpc_server = rpc_init_server(socket_ident);
	if (!ns_rpc_server) {
		fprintf(stderr, "[RPC] Failed to init server for %s\n", socket_ident);
		return;
	}
	const char *bound_path = rpc_connection_socket_path(ns_rpc_server);
	if (!bound_path || !bound_path[0] ||
	    snprintf(ns_rpc_socket_path, sizeof ns_rpc_socket_path, "%s", bound_path) >= (int)sizeof ns_rpc_socket_path) {
		fprintf(stderr, "[RPC] Failed to record bound socket path\n");
		rpc_exit(ns_rpc_server);
		ns_rpc_server = NULL;
		ns_rpc_socket_path[0] = '\0';
		return;
	}
	// Gate every method in `ns_rpc_methods` centrally via rpc_dispatch() so
	// mismatched `NS_CONSOLE_OWNER_PID` peers fail closed before any handler
	// executes (preserving handler-specific stricter checks like CONSOLE_FRAME).
	if (rpc_set_peer_authorize_callback(ns_rpc_server,
	                                    ns_rpc_authorize_peer_callback) != RPC_ERROR_NO_ERROR) {
		fprintf(stderr, "[RPC] Failed to register peer authorization callback\n");
		rpc_exit(ns_rpc_server);
		ns_rpc_server = NULL;
		return;
	}
	rpc_method_add_callbacks(ns_rpc_server, ns_rpc_methods,
	                         sizeof(ns_rpc_methods) / sizeof(ns_rpc_methods[0]));
	ns_guest_agent_configure(MachineGuestAgentArmed(), MachineGuestAgentNonce());
#if defined(EXTFS_H) && defined(GUEST_AGENT_BRIDGE_H)
	ns_guest_agent_set_writable_share_hook(ns_rpc_extfs_has_writable_root_cb, nullptr);
	ss_extfs_writable_add_guard_slot() = ns_rpc_extfs_writable_add_guard_cb;
#endif
	ns_ui_snapshot_set_wake_hook(ns_ui_snapshot_wake_cpu);

	if (pipe(ns_rpc_wake_pipe) != 0) {
		fprintf(stderr, "[RPC] Failed to create wake pipe (%s)\n", strerror(errno));
		rpc_exit(ns_rpc_server);
		ns_rpc_server = NULL;
		return;
	}
	for (int i = 0; i < 2; ++i) {
		(void)fcntl(ns_rpc_wake_pipe[i], F_SETFD, FD_CLOEXEC);
		const int flags = fcntl(ns_rpc_wake_pipe[i], F_GETFL, 0);
		if (flags >= 0)
			(void)fcntl(ns_rpc_wake_pipe[i], F_SETFL, flags | O_NONBLOCK);
	}
	{
		std::lock_guard<std::mutex> lock(ns_rpc_event_mutex);
		ns_rpc_event_queue.clear();
		ns_rpc_event_seq = 0;
		ns_rpc_wake_write_fd = ns_rpc_wake_pipe[1];
	}
	ns_rpc_subscriber_count.store(0, std::memory_order_release);
	ns_rpc_hibernate_due_ms.store(0u, std::memory_order_release);
	ns_rpc_guest_ready.store(false, std::memory_order_release);
	ns_rpc_stop_requested.store(false, std::memory_order_release);
	ns_rpc_running.store(true, std::memory_order_release);
	if (pthread_create(&ns_rpc_poll_thread, nullptr, ns_rpc_poll_main, nullptr) != 0) {
		fprintf(stderr, "[RPC] Failed to start poll thread (%s)\n", strerror(errno));
		ns_rpc_running.store(false, std::memory_order_release);
		{
			std::lock_guard<std::mutex> lock(ns_rpc_event_mutex);
			ns_rpc_wake_write_fd = -1;
		}
		close(ns_rpc_wake_pipe[0]);
		close(ns_rpc_wake_pipe[1]);
		ns_rpc_wake_pipe[0] = ns_rpc_wake_pipe[1] = -1;
		rpc_exit(ns_rpc_server);
		ns_rpc_server = NULL;
		return;
	}
	ns_rpc_poll_thread_active = true;
	fprintf(stderr, "[RPC] C2.0 server listening at %s\n", ns_rpc_socket_path);

	// The product launcher supplies a VM-owned discovery path because macOS SheepShaver resets
	// cwd to its executable directory during startup. Standalone launches retain the historical
	// relative rpc_socket fallback.
	const int disc_fd = open(ns_rpc_discovery_path,
	                         O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC,
	                         0600);
	FILE *f = (disc_fd >= 0) ? fdopen(disc_fd, "w") : nullptr;
	if (f) {
		fprintf(f, "%s\n", ns_rpc_socket_path);
		fclose(f);
	} else {
		if (disc_fd >= 0)
			close(disc_fd);
		fprintf(stderr, "[RPC] warning: could not publish discovery file %s\n",
		        ns_rpc_discovery_path);
	}
}

void ns_rpc_exit_server(void) {
#if defined(EXTFS_H) && defined(GUEST_AGENT_BRIDGE_H)
	ns_guest_agent_set_writable_share_hook(nullptr, nullptr);
	ss_extfs_writable_add_guard_slot() = nullptr;
#endif
	ns_ui_snapshot_set_wake_hook(nullptr);
	if (!ns_rpc_server)
		return;
	ns_rpc_hibernate_due_ms.store(0u, std::memory_order_release);
	ns_gesture_cancel_seq.fetch_add(1, std::memory_order_acq_rel);
	ns_rpc_stop_requested.store(true, std::memory_order_release);
	// Wake any guest-agent worker blocked inside ns_guest_agent_rpc_request() before joining.
	ns_guest_agent_reset_guest_session();
	{
		std::lock_guard<std::mutex> lock(ns_rpc_event_mutex);
		ns_rpc_running.store(false, std::memory_order_release);
		ns_rpc_wake_poll_locked();
		// Clear the wake fd while holding the mutex after waking so concurrent
		// emitters cannot write to a closed descriptor below.
		ns_rpc_wake_write_fd = -1;
	}
	if (ns_rpc_poll_thread_active) {
		pthread_join(ns_rpc_poll_thread, nullptr);
		ns_rpc_poll_thread_active = false;
	}
	// Reset again after poll thread exits in case a worker was spawned right as stop began.
	ns_guest_agent_reset_guest_session();
	std::vector<NsRpcAgentWorker> workers;
	std::vector<NsRpcPeer> leftover_peers;
	{
		std::lock_guard<std::mutex> lock(ns_rpc_agent_workers_mu);
		workers.swap(ns_rpc_agent_workers);
		leftover_peers.swap(ns_rpc_reattach_peers);
	}
	for (NsRpcAgentWorker &w : workers) {
		if (w.thread.joinable())
			w.thread.join();
	}
	// Re-drain peers queued right as workers exited above.
	{
		std::lock_guard<std::mutex> lock(ns_rpc_agent_workers_mu);
		for (NsRpcPeer &p : ns_rpc_reattach_peers)
			leftover_peers.push_back(p);
		ns_rpc_reattach_peers.clear();
	}
	for (NsRpcPeer &p : leftover_peers)
		ns_rpc_close_peer_entry(p);
	if (ns_rpc_wake_pipe[0] >= 0) {
		close(ns_rpc_wake_pipe[0]);
		ns_rpc_wake_pipe[0] = -1;
	}
	if (ns_rpc_wake_pipe[1] >= 0) {
		close(ns_rpc_wake_pipe[1]);
		ns_rpc_wake_pipe[1] = -1;
	}
	{
		std::lock_guard<std::mutex> lock(ns_rpc_event_mutex);
		ns_rpc_event_queue.clear();
	}
	ns_rpc_subscriber_count.store(0, std::memory_order_release);
	rpc_exit(ns_rpc_server);
#if defined(USE_SDL_VIDEO) && SDL_VERSION_ATLEAST(3, 0, 0)
	{
		std::lock_guard<std::mutex> lock(ns_console_channel_mutex);
		close_console_frame_channel_locked();
	}
#endif
	ns_rpc_server = NULL;
	if (ns_rpc_socket_path[0])
		unlink(ns_rpc_socket_path);
	unlink(ns_rpc_discovery_path);
}
