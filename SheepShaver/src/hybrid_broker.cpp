/*
 * hybrid_broker.cpp - Host broker for Hybrid Applications (frozen 1.0).
 *
 * Manages up to 4 concurrent sessions, each backed by its own hardened-signed,
 * Seatbelt-sandboxed sheepstation-hybrid-worker child over a private socketpair.
 */
#include "hybrid_broker.h"
#include "host_helper_supervisor.h"
#include "host_shm_surface.h"

#if defined(__APPLE__)
#include <CommonCrypto/CommonDigest.h>
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#endif

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <climits>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <unordered_set>

namespace {

std::atomic<uint32_t> g_shm_name_seq{1u};

uint16_t rd_u16_be(const uint8_t *p) {
	return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint32_t rd_u32_be(const uint8_t *p) {
	return (static_cast<uint32_t>(p[0]) << 24) |
	       (static_cast<uint32_t>(p[1]) << 16) |
	       (static_cast<uint32_t>(p[2]) << 8) |
	       static_cast<uint32_t>(p[3]);
}

void wr_u16_be(uint8_t *p, uint16_t v) {
	p[0] = static_cast<uint8_t>((v >> 8) & 0xFFu);
	p[1] = static_cast<uint8_t>(v & 0xFFu);
}

void wr_u32_be(uint8_t *p, uint32_t v) {
	p[0] = static_cast<uint8_t>((v >> 24) & 0xFFu);
	p[1] = static_cast<uint8_t>((v >> 16) & 0xFFu);
	p[2] = static_cast<uint8_t>((v >> 8) & 0xFFu);
	p[3] = static_cast<uint8_t>(v & 0xFFu);
}

void append_u32_be(std::vector<uint8_t> &out, uint32_t v) {
	uint8_t b[4];
	wr_u32_be(b, v);
	out.insert(out.end(), b, b + 4);
}

HybridBrokerReply make_err(uint32_t err_d0, uint32_t d1 = 0, uint32_t d2 = 0, uint32_t d3 = 0) {
	HybridBrokerReply r;
	r.d0 = err_d0;
	r.d1 = d1;
	r.d2 = d2;
	r.d3 = d3;
	return r;
}

bool parse_bool_env_on(const char *val) {
	if (!val || !*val) return false;
	std::string s(val);
	for (char &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return s == "1" || s == "true" || s == "yes";
}

#if defined(__APPLE__)
void sha256_bytes(const uint8_t *data, size_t len, uint8_t out[32]) {
	CC_SHA256(data, static_cast<CC_LONG>(len), out);
}

void sha256_digest_concat(const uint8_t *a, size_t alen,
                          const uint8_t *b, size_t blen,
                          const uint8_t *c, size_t clen,
                          uint8_t out[32]) {
	CC_SHA256_CTX ctx;
	CC_SHA256_Init(&ctx);
	if (alen) CC_SHA256_Update(&ctx, a, static_cast<CC_LONG>(alen));
	if (blen) CC_SHA256_Update(&ctx, b, static_cast<CC_LONG>(blen));
	if (clen) CC_SHA256_Update(&ctx, c, static_cast<CC_LONG>(clen));
	CC_SHA256_Final(out, &ctx);
}
#else
void sha256_bytes(const uint8_t *, size_t, uint8_t out[32]) {
	std::memset(out, 0, 32);
}

void sha256_digest_concat(const uint8_t *, size_t,
                          const uint8_t *, size_t,
                          const uint8_t *, size_t,
                          uint8_t out[32]) {
	std::memset(out, 0, 32);
}
#endif

bool parse_nul_padded_str(const uint8_t *buf, size_t max_len, std::string &out) {
	size_t end = max_len;
	bool saw_nul = false;
	for (size_t i = 0; i < max_len; ++i) {
		if (!saw_nul) {
			if (buf[i] == 0) {
				end = i;
				saw_nul = true;
			}
		} else {
			if (buf[i] != 0) return false; /* non-zero byte after first NUL */
		}
	}
	if (end == 0) return false;
	out.assign(reinterpret_cast<const char *>(buf), end);
	return true;
}

bool is_valid_app_version(const std::string &v) {
	if (v.empty() || v.size() > NS_HYBRID_MANIFEST_APP_VER_LEN) return false;
	for (unsigned char c : v) {
		if (c < 0x21u || c > 0x7Eu) return false;
	}
	return true;
}

bool send_frame_deadline(int fd, uint16_t type, const uint8_t *payload, uint32_t len,
                         std::chrono::steady_clock::time_point deadline,
                         std::atomic<bool> &abort_flag) {
	uint8_t hdr[6];
	wr_u16_be(hdr, type);
	wr_u32_be(hdr + 2, len);

	auto send_buf = [&](const uint8_t *buf, size_t n) -> bool {
		size_t sent = 0;
		while (sent < n) {
			if (abort_flag.load()) return false;
			auto now = std::chrono::steady_clock::now();
			if (now >= deadline) return false;
			auto rem_ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
			int wait_ms = static_cast<int>(std::min<int64_t>(std::max<int64_t>(rem_ms, 1), 25));
			struct pollfd pfd {};
			pfd.fd = fd;
			pfd.events = POLLOUT;
			int pr = ::poll(&pfd, 1, wait_ms);
			if (pr < 0) {
				if (errno == EINTR) continue;
				return false;
			}
			if (pr == 0) continue;
			ssize_t w = ::write(fd, buf + sent, n - sent);
			if (w < 0) {
				if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
				return false;
			}
			if (w == 0) return false;
			sent += static_cast<size_t>(w);
		}
		return true;
	};

	if (!send_buf(hdr, sizeof(hdr))) return false;
	if (len > 0 && !send_buf(payload, len)) return false;
	return true;
}

bool send_frame_with_fd_deadline(int fd, uint16_t type, const uint8_t *payload, uint32_t len,
                                 int send_fd,
                                 std::chrono::steady_clock::time_point deadline,
                                 std::atomic<bool> &abort_flag) {
	std::vector<uint8_t> frame(6u + len);
	wr_u16_be(frame.data(), type);
	wr_u32_be(frame.data() + 2, len);
	if (len > 0 && payload) std::memcpy(frame.data() + 6, payload, len);

	size_t sent = 0;
	bool fd_sent = false;
	while (sent < frame.size()) {
		if (abort_flag.load()) return false;
		auto now = std::chrono::steady_clock::now();
		if (now >= deadline) return false;
		auto rem_ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
		int wait_ms = static_cast<int>(std::min<int64_t>(std::max<int64_t>(rem_ms, 1), 25));
		struct pollfd pfd {};
		pfd.fd = fd;
		pfd.events = POLLOUT;
		int pr = ::poll(&pfd, 1, wait_ms);
		if (pr < 0) {
			if (errno == EINTR) continue;
			return false;
		}
		if (pr == 0) continue;

		ssize_t w = -1;
		if (!fd_sent && send_fd >= 0) {
			struct iovec iov {};
			iov.iov_base = frame.data() + sent;
			iov.iov_len = frame.size() - sent;
			alignas(struct cmsghdr) char cmsg_buf[CMSG_SPACE(sizeof(int))] = {};
			struct msghdr msg {};
			msg.msg_iov = &iov;
			msg.msg_iovlen = 1;
			msg.msg_control = cmsg_buf;
			msg.msg_controllen = sizeof(cmsg_buf);
			struct cmsghdr *cm = CMSG_FIRSTHDR(&msg);
			cm->cmsg_level = SOL_SOCKET;
			cm->cmsg_type = SCM_RIGHTS;
			cm->cmsg_len = CMSG_LEN(sizeof(int));
			std::memcpy(CMSG_DATA(cm), &send_fd, sizeof(int));
			w = ::sendmsg(fd, &msg, 0);
			if (w > 0) fd_sent = true;
		} else {
			w = ::write(fd, frame.data() + sent, frame.size() - sent);
		}
		if (w < 0) {
			if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
			return false;
		}
		if (w == 0) return false;
		sent += static_cast<size_t>(w);
	}
	return true;
}

enum class RecvStatus { Ok, Eof, Timeout, Aborted, Malformed };

RecvStatus recv_frame_deadline(int fd, uint16_t &out_type, std::vector<uint8_t> &out_payload,
                               uint32_t max_frame_bytes,
                               std::chrono::steady_clock::time_point deadline,
                               std::atomic<bool> &abort_flag) {
	auto recv_buf = [&](uint8_t *buf, size_t n) -> RecvStatus {
		size_t got = 0;
		while (got < n) {
			if (abort_flag.load()) return RecvStatus::Aborted;
			auto now = std::chrono::steady_clock::now();
			if (now >= deadline) return RecvStatus::Timeout;
			auto rem_ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
			int wait_ms = static_cast<int>(std::min<int64_t>(std::max<int64_t>(rem_ms, 1), 25));
			struct pollfd pfd {};
			pfd.fd = fd;
			pfd.events = POLLIN;
			int pr = ::poll(&pfd, 1, wait_ms);
			if (pr < 0) {
				if (errno == EINTR) continue;
				return RecvStatus::Eof;
			}
			if (pr == 0) continue;
			ssize_t r = ::read(fd, buf + got, n - got);
			if (r < 0) {
				if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
				return RecvStatus::Eof;
			}
			if (r == 0) return RecvStatus::Eof;
			got += static_cast<size_t>(r);
		}
		return RecvStatus::Ok;
	};

	uint8_t hdr[6];
	RecvStatus st = recv_buf(hdr, sizeof(hdr));
	if (st != RecvStatus::Ok) return st;
	out_type = rd_u16_be(hdr);
	uint32_t len = rd_u32_be(hdr + 2);
	if (len > max_frame_bytes) return RecvStatus::Malformed;
	out_payload.resize(len);
	if (len > 0) {
		st = recv_buf(out_payload.data(), len);
		if (st != RecvStatus::Ok) return st;
	}
	return RecvStatus::Ok;
}

bool parse_worker_err(const std::vector<uint8_t> &body, uint32_t &out_code,
                      std::string *out_detail = nullptr) {
	if (out_detail) out_detail->clear();
	if (body.size() < 6) {
		out_code = HYBRID_ERR_CODE_INTERNAL;
		return false;
	}
	uint32_t code = rd_u32_be(body.data());
	uint16_t dlen = rd_u16_be(body.data() + 4);
	if (static_cast<size_t>(6u + dlen) != body.size()) {
		out_code = HYBRID_ERR_CODE_INTERNAL;
		return false;
	}
	if (code == 0 || code > 19u) code = HYBRID_ERR_CODE_INTERNAL;
	out_code = code;
	if (out_detail && dlen > 0) {
		*out_detail = HybridBroker::sanitize_diag_msg(body.data() + 6, dlen);
	}
	return true;
}

} // namespace

/* ---- Per-session state ---- */
struct HybridBroker::Session {
	enum class State { Uploading, Opening, Ready, Failed, Closing, Closed };

	enum class JobKind {
		Dispatch,
		RenderTile,
		StreamBegin,
		StreamChunk,
		StreamRead,
		StreamCommit,
		StreamCancel,
		SurfaceOpen,
		SurfaceRender,
	};

	struct SurfaceOpenSync {
		std::mutex mu;
		std::condition_variable cv;
		bool done = false;
		uint32_t err_code = 0;
		std::atomic<bool> cancelled {false};
	};

	struct Event {
		uint32_t kind = 0;
		uint32_t id = 0;
		uint32_t aux = 0;
		std::vector<uint8_t> payload;
	};

	struct DedupEntry {
		uint32_t req_id = 0;
		uint8_t fingerprint[32] = {};
		bool finalized = false;
		Event recorded_evt;
	};

	struct WorkItem {
		JobKind kind = JobKind::Dispatch;
		uint32_t req_id = 0;
		uint32_t doc_handle = 0;
		uint32_t expected_rev = 0;
		uint32_t app_op = 0;
		uint32_t viewport_gen = 0;
		int32_t tile_x = 0;
		int32_t tile_y = 0;
		uint16_t tile_w = 0;
		uint16_t tile_h = 0;
		uint32_t stream_id = 0;
		uint32_t stream_seq = 0;
		uint32_t stream_kind = 0;
		uint32_t stream_total = 0;
		uint32_t expected_stream_received = 0;
		uint32_t read_offset = 0;
		uint32_t expected_read_len = 0;
		uint16_t flags = 0;
		bool has_sha = false;
		uint8_t sha256[32] = {};
		uint32_t surface_gen = 0;
		uint32_t surface_w = 0;
		uint32_t surface_h = 0;
		uint32_t surface_shm_size = 0;
		int surface_fd = -1;
		int32_t surface_arg0 = 0;
		int32_t surface_arg1 = 0;
		uint32_t surface_ts_ms = 0;
		std::shared_ptr<SurfaceOpenSync> surface_sync;
		std::vector<uint8_t> data;
	};

	struct BrokerStream {
		uint32_t stream_id = 0;
		bool is_download = false;
		bool ready = false;
		uint32_t doc_handle = 0;
		uint32_t total_bytes = 0;
		uint32_t received = 0;      /* upload: bytes sent to worker */
		uint32_t requested = 0;     /* download: bytes requested via StreamRead */
		uint32_t produced = 0;      /* download: bytes received from worker */
		uint32_t delivered = 0;     /* download: bytes popped by guest via poll() */
		uint32_t next_seq = 0;
		uint32_t credit = NS_HYBRID_S1_INITIAL_CREDITS;
		uint32_t outstanding = 0;   /* download: unacked reads + events (<= 4) */
		uint32_t polled_unacked = 0;/* download: polled chunks awaiting credit grant */
		uint8_t sha256[32] = {};
		bool commit_sent = false;
		bool cancelled = false;
	};

	uint32_t session_id = 0;
	uint32_t session_gen = 0;
	uint32_t boot_epoch = 0;

	mutable std::mutex mu;
	std::condition_variable cv;
	State state = State::Uploading;

	HybridParsedManifest manifest;
	uint32_t pef_written = 0;
	uint32_t payload_written = 0;
	std::vector<uint8_t> pef_buf;
	std::vector<uint8_t> payload_buf;

	uint32_t effective_mem_mib = 0;
	uint32_t effective_timeout_ms = 5000;
	bool allow_tiles = false;
	bool allow_streams = false;
	bool allow_surface = false;
	uint32_t viewport_gen = 0;
	uint16_t viewport_w = 0;
	uint16_t viewport_h = 0;
	uint16_t viewport_tile_size = 0;
	uint16_t viewport_max_inflight = 0;
	uint32_t tile_inflight = 0;
	std::unordered_set<uint32_t> unacked_tile_seqs;
	uint32_t next_tile_seq = 1;
	uint32_t next_stream_id = 1;
	uint32_t next_surface_gen = 1;
	uint32_t surface_gen = 0; /* latest committed gen, mirrored under surface_mu */

	/* Leaf mutex guarding SHM surface mapping so synchronous surface_acquire()
	 * never contends with s->mu or waits on the worker thread. */
	mutable std::mutex surface_mu;
	void *shm_map = nullptr;
	size_t shm_size = 0;
	uint32_t shm_w = 0;
	uint32_t shm_h = 0;
	uint32_t shm_gen = 0;

	/* Last sanitized worker diagnostic error (guarded by s->mu). */
	uint32_t last_err_code = 0;
	std::string last_err_msg;
	std::chrono::steady_clock::time_point last_err_log_at{};
	bool last_err_logged = false;

	~Session() {
		for (auto &wi : control_queue) {
			if (wi.surface_fd >= 0) { ::close(wi.surface_fd); wi.surface_fd = -1; }
		}
		for (auto &wi : work_queue) {
			if (wi.surface_fd >= 0) { ::close(wi.surface_fd); wi.surface_fd = -1; }
		}
		if (shm_map && shm_size > 0) {
			::munmap(shm_map, shm_size);
			shm_map = nullptr;
			shm_size = 0;
		}
	}

	void record_err_locked(uint32_t op, uint32_t code, const std::vector<uint8_t> &rsp_body) {
		std::string detail;
		uint32_t parsed_code = code;
		parse_worker_err(rsp_body, parsed_code, &detail);
		if (code == 0u) code = parsed_code;
		last_err_code = code;
		last_err_msg = detail;

		auto now = std::chrono::steady_clock::now();
		if (!last_err_logged || now - last_err_log_at >= std::chrono::seconds(1)) {
			last_err_logged = true;
			last_err_log_at = now;
			std::fprintf(stderr, "[HYBRID-ERR] session=%u op=0x%04x code=%u msg=%s\n",
			             static_cast<unsigned>(session_id),
			             static_cast<unsigned>(op),
			             static_cast<unsigned>(code),
			             last_err_msg.c_str());
			std::fflush(stderr);
		}
	}

	std::atomic<bool> stop_requested {false};
	std::atomic<bool> cancel_inflight {false};
	uint32_t inflight_req_id = 0;
	uint32_t inflight_stream_id = 0;

	std::mutex reap_mu;
	pid_t worker_pid = -1;
	int sock_fd = -1;
	std::thread worker_thread;
	bool thread_started = false;
	bool closed_evt_emitted = false;

	std::deque<WorkItem> work_queue;
	std::deque<WorkItem> control_queue; /* priority cancel path, bypasses 16-item cap */
	std::deque<Event> event_queue;
	size_t event_queue_bytes = 0;
	std::deque<DedupEntry> dedup_ring;
	std::unordered_map<uint32_t, uint32_t> doc_revs;
	std::unordered_map<uint32_t, BrokerStream> streams;

	void schedule_download_reads_locked(BrokerStream &bs) {
		while (bs.is_download && bs.ready && !bs.cancelled && !bs.commit_sent &&
		       bs.outstanding < NS_HYBRID_S1_INITIAL_CREDITS &&
		       bs.requested < bs.total_bytes &&
		       work_queue.size() < NS_HYBRID_S1_MAX_QUEUE_DEPTH) {
			uint32_t rem = bs.total_bytes - bs.requested;
			uint32_t slice = std::min<uint32_t>(NS_HYBRID_MAX_CHUNK_BYTES, rem);
			WorkItem wi;
			wi.kind = JobKind::StreamRead;
			wi.stream_id = bs.stream_id;
			wi.stream_seq = bs.next_seq++;
			wi.read_offset = bs.requested;
			wi.expected_read_len = slice;
			bs.requested += slice;
			++bs.outstanding;
			work_queue.push_back(std::move(wi));
		}
	}

	void purge_stream_events_locked(uint32_t stream_id) {
		for (auto it = event_queue.begin(); it != event_queue.end(); ) {
			if ((it->kind == HYBRID_EVT_STREAM_CHUNK || it->kind == HYBRID_EVT_STREAM_CREDIT) &&
			    it->id == stream_id) {
				event_queue_bytes -= std::min(event_queue_bytes, it->payload.size());
				it = event_queue.erase(it);
			} else {
				++it;
			}
		}
	}

	void abort_stream_locked(uint32_t stream_id, bool send_worker_cancel) {
		purge_stream_events_locked(stream_id);
		for (auto it = work_queue.begin(); it != work_queue.end(); ) {
			if (it->stream_id == stream_id && stream_id != 0) {
				it = work_queue.erase(it);
			} else {
				++it;
			}
		}
		if (send_worker_cancel) {
			WorkItem cwi;
			cwi.kind = JobKind::StreamCancel;
			cwi.stream_id = stream_id;
			control_queue.push_back(std::move(cwi));
			cv.notify_one();
		}
		streams.erase(stream_id);
	}

	bool push_event_locked(Event ev) {
		event_queue_bytes += ev.payload.size();
		event_queue.push_back(std::move(ev));
		return true;
	}

	bool try_push_replay_event_locked(const Event &ev) {
		if (event_queue.size() >= kHybridMaxEventQueueDepth ||
		    ev.payload.size() > kHybridMaxEventQueueBytes - std::min(event_queue_bytes, kHybridMaxEventQueueBytes)) {
			return false;
		}
		event_queue_bytes += ev.payload.size();
		event_queue.push_back(ev);
		return true;
	}

	void emit_closed_once_locked(uint32_t err_code) {
		if (closed_evt_emitted) return;
		closed_evt_emitted = true;
		Event ev;
		ev.kind = HYBRID_EVT_SESSION_CLOSED;
		ev.id = session_id;
		ev.aux = err_code;
		event_queue.push_back(std::move(ev));
	}

	DedupEntry *find_dedup_locked(uint32_t req_id) {
		for (auto &d : dedup_ring) {
			if (d.req_id == req_id) return &d;
		}
		return nullptr;
	}

	void record_dedup_start_locked(uint32_t req_id, const uint8_t fp[32]) {
		if (dedup_ring.size() >= NS_HYBRID_S1_DEDUP_WINDOW) {
			dedup_ring.pop_front();
		}
		DedupEntry d;
		d.req_id = req_id;
		std::memcpy(d.fingerprint, fp, 32);
		dedup_ring.push_back(std::move(d));
	}

	void finalize_dedup_locked(uint32_t req_id, const Event &ev) {
		DedupEntry *d = find_dedup_locked(req_id);
		if (!d) return;
		d->finalized = true;
		d->recorded_evt = ev;
	}
};

/* ---- Static helpers ---- */
uint32_t HybridBroker::parse_max_upload_bytes_env(const char *env_val) {
	if (!env_val || !*env_val) return NS_HYBRID_UPLOAD_CAP_DEFAULT;
	/* Strict decimal digits only: reject '-', '+', whitespace, or trailing chars. */
	for (const unsigned char *p = reinterpret_cast<const unsigned char *>(env_val); *p; ++p) {
		if (*p < '0' || *p > '9') return NS_HYBRID_UPLOAD_CAP_DEFAULT;
	}
	char *end = nullptr;
	errno = 0;
	unsigned long long v = std::strtoull(env_val, &end, 10);
	if (errno != 0 || end == env_val || *end != '\0' || v == 0) {
		return NS_HYBRID_UPLOAD_CAP_DEFAULT;
	}
	if (v > NS_HYBRID_UPLOAD_CAP_STRESS) return NS_HYBRID_UPLOAD_CAP_STRESS;
	return static_cast<uint32_t>(v);
}

uint32_t HybridBroker::resolve_upload_cap(uint32_t explicit_cap) {
	if (explicit_cap > 0) {
		return std::min(explicit_cap, NS_HYBRID_UPLOAD_CAP_STRESS);
	}
	return parse_max_upload_bytes_env(std::getenv("NS_HYBRID_MAX_UPLOAD_BYTES"));
}

std::string HybridBroker::hex_encode(const uint8_t *bytes, size_t len) {
	static const char kHex[] = "0123456789abcdef";
	std::string s;
	s.reserve(len * 2);
	for (size_t i = 0; i < len; ++i) {
		s.push_back(kHex[(bytes[i] >> 4) & 0xFu]);
		s.push_back(kHex[bytes[i] & 0xFu]);
	}
	return s;
}

std::string HybridBroker::escape_json_string(const std::string &in) {
	static const char kHex[] = "0123456789abcdef";
	std::string out;
	out.reserve(in.size() + 8);
	for (unsigned char c : in) {
		switch (c) {
		case '"':  out.append("\\\""); break;
		case '\\': out.append("\\\\"); break;
		case '\b': out.append("\\b"); break;
		case '\f': out.append("\\f"); break;
		case '\n': out.append("\\n"); break;
		case '\r': out.append("\\r"); break;
		case '\t': out.append("\\t"); break;
		default:
			if (c < 0x20u || c == 0x7Fu) {
				char esc[7] = {'\\', 'u', '0', '0', kHex[(c >> 4) & 0xFu], kHex[c & 0xFu], '\0'};
				out.append(esc, 6);
			} else {
				out.push_back(static_cast<char>(c));
			}
			break;
		}
	}
	return out;
}

std::string HybridBroker::sanitize_diag_msg(const uint8_t *raw, size_t len) {
	if (!raw || len == 0u) return std::string();
	const size_t n = std::min<size_t>(len, NS_HYBRID_DIAG_ERR_MAX_LEN);
	std::string out;
	out.resize(n);
	for (size_t i = 0; i < n; ++i) {
		const unsigned char c = raw[i];
		out[i] = (c < 0x20u || c >= 0x7Fu) ? ' ' : static_cast<char>(c);
	}
	return out;
}

std::string HybridBroker::format_pending_approval_event(const std::string &package_digest,
                                                        const std::string &package_id,
                                                        bool has_valid_sig,
                                                        const std::string &publisher_id,
                                                        const std::string &pubkey_sha256,
                                                        uint32_t requested_mem_mib,
                                                        bool allow_tiles) {
	const uint32_t clamped_mem_mib = std::max(1u, std::min(4096u, requested_mem_mib));
	std::string out;
	out.reserve(256);
	out.append("[HYBRID-PENDING-APPROVAL] {\"package_digest\":\"");
	out.append(escape_json_string(package_digest));
	out.append("\",\"package_id\":\"");
	out.append(escape_json_string(package_id));
	out.append("\",\"has_valid_sig\":");
	out.append(has_valid_sig ? "true" : "false");
	out.append(",\"publisher_id\":\"");
	out.append(escape_json_string(has_valid_sig ? publisher_id : std::string()));
	out.append("\",\"pubkey_sha256\":\"");
	out.append(escape_json_string(has_valid_sig ? pubkey_sha256 : std::string()));
	out.append("\",\"requested_mem_mib\":");
	out.append(std::to_string(clamped_mem_mib));
	out.append(",\"allow_tiles\":");
	out.append(allow_tiles ? "true" : "false");
	out.push_back('}');
	return out;
}

bool HybridBroker::should_emit_pending_approval(const std::string &package_digest,
                                                std::chrono::steady_clock::time_point now) {
	std::lock_guard<std::mutex> lock(pending_emit_mu_);
	return check_and_record_pending_emit(pending_emit_times_, package_digest, now);
}

void HybridBroker::emit_pending_approval_if_due(const std::string &package_digest,
                                                const std::string &package_id,
                                                bool has_valid_sig,
                                                const std::string &publisher_id,
                                                const std::string &pubkey_sha256,
                                                uint32_t requested_mem_mib,
                                                bool allow_tiles) {
	if (!should_emit_pending_approval(package_digest, std::chrono::steady_clock::now())) {
		return;
	}
	std::string line = format_pending_approval_event(
	    package_digest, package_id, has_valid_sig,
	    has_valid_sig ? publisher_id : std::string(),
	    has_valid_sig ? pubkey_sha256 : std::string(),
	    requested_mem_mib, allow_tiles);
	line.push_back('\n');
	std::fwrite(line.data(), 1, line.size(), stderr);
	std::fflush(stderr);
}

bool HybridBroker::check_and_record_pending_emit(
    std::unordered_map<std::string, std::chrono::steady_clock::time_point> &tracker,
    const std::string &package_digest,
    std::chrono::steady_clock::time_point now) {
	auto it = tracker.find(package_digest);
	if (it != tracker.end()) {
		if (now - it->second < kPendingEmitCooldown) {
			return false;
		}
		it->second = now;
		return true;
	}
	for (auto cur = tracker.begin(); cur != tracker.end(); ) {
		if (now - cur->second >= kPendingEmitCooldown) {
			cur = tracker.erase(cur);
		} else {
			++cur;
		}
	}
	/* Refuse new keys while all 64 slots remain inside the cooldown window so
	 * a guest rotating fake digests cannot flood stderr or grow memory. */
	if (tracker.size() >= kMaxPendingEmitEntries) {
		return false;
	}
	tracker.emplace(package_digest, now);
	return true;
}

void HybridBroker::compute_canonical_digest(const uint8_t manifest[220],
                                            const uint8_t pef_sha256[32],
                                            const uint8_t payload_sha256[32],
                                            uint8_t out_sha256[32]) {
	sha256_digest_concat(manifest, NS_HYBRID_MANIFEST_DIGEST_LEN,
	                     pef_sha256, 32,
	                     payload_sha256, 32,
	                     out_sha256);
}

uint32_t HybridBroker::parse_manifest_02(const uint8_t manifest[220], HybridParsedManifest &out) {
	if (!manifest) return HYBRID_ERR_MALFORMED;
	if (std::memcmp(manifest + NS_HYBRID_MAN_OFF_MAGIC, NS_HYBRID_MANIFEST_MAGIC,
	                NS_HYBRID_MANIFEST_MAGIC_LEN) != 0) {
		return HYBRID_ERR_MALFORMED;
	}
	out.format_major = rd_u16_be(manifest + NS_HYBRID_MAN_OFF_FORMAT_MAJOR);
	out.format_minor = rd_u16_be(manifest + NS_HYBRID_MAN_OFF_FORMAT_MINOR);
	if (out.format_major != NS_HYBRID_S1_PROTO_MAJOR ||
	    out.format_minor > NS_HYBRID_PROTO_V11_MINOR) {
		return HYBRID_ERR_BAD_VERSION;
	}
	out.header_len = rd_u16_be(manifest + NS_HYBRID_MAN_OFF_HEADER_LEN);
	if (out.header_len != NS_HYBRID_MANIFEST_HEADER_LEN) return HYBRID_ERR_MALFORMED;

	out.flags = rd_u16_be(manifest + NS_HYBRID_MAN_OFF_FLAGS);
	if (out.flags != 0) return HYBRID_ERR_MALFORMED;

	out.required_features = rd_u16_be(manifest + NS_HYBRID_MAN_OFF_REQ_FEATURES);
	out.optional_features = rd_u16_be(manifest + NS_HYBRID_MAN_OFF_OPT_FEATURES);
	if (out.format_minor == 0u) {
		if (out.required_features != 0u) return HYBRID_ERR_MALFORMED;
		if ((out.optional_features & ~HYBRID_FEAT_KNOWN_MASK) != 0u) {
			return HYBRID_ERR_MALFORMED;
		}
	} else {
		if ((out.required_features & ~HYBRID_FEAT_KNOWN_MASK_V11) != 0u) {
			return HYBRID_ERR_MALFORMED;
		}
		if ((out.optional_features & ~HYBRID_FEAT_KNOWN_MASK_V11) != 0u) {
			return HYBRID_ERR_MALFORMED;
		}
	}

	out.min_sdk_major = rd_u16_be(manifest + NS_HYBRID_MAN_OFF_MIN_SDK_MAJ);
	out.min_sdk_minor = rd_u16_be(manifest + NS_HYBRID_MAN_OFF_MIN_SDK_MIN);
	out.min_rt_major  = rd_u16_be(manifest + NS_HYBRID_MAN_OFF_MIN_RT_MAJ);
	out.min_rt_minor  = rd_u16_be(manifest + NS_HYBRID_MAN_OFF_MIN_RT_MIN);
	out.mod_abi_major = rd_u16_be(manifest + NS_HYBRID_MAN_OFF_MOD_ABI_MAJ);
	out.mod_abi_minor = rd_u16_be(manifest + NS_HYBRID_MAN_OFF_MOD_ABI_MIN);
	if (out.mod_abi_major != NS_HYBRID_S1_MODULE_ABI_MAJOR ||
	    out.mod_abi_minor > NS_HYBRID_MODULE_ABI_V11_MINOR) {
		return HYBRID_ERR_BAD_VERSION;
	}

	out.pef_offset = rd_u32_be(manifest + NS_HYBRID_MAN_OFF_PEF_OFFSET);
	out.pef_length = rd_u32_be(manifest + NS_HYBRID_MAN_OFF_PEF_LENGTH);
	out.payload_offset = rd_u32_be(manifest + NS_HYBRID_MAN_OFF_PAYLOAD_OFFSET);
	out.payload_length = rd_u32_be(manifest + NS_HYBRID_MAN_OFF_PAYLOAD_LENGTH);
	out.requested_mem_mib = rd_u32_be(manifest + NS_HYBRID_MAN_OFF_REQ_MEM_MIB);
	out.requested_timeout_ms = rd_u32_be(manifest + NS_HYBRID_MAN_OFF_REQ_TIMEOUT_MS);

	if (out.pef_offset != 0 || out.pef_length == 0 || out.payload_length == 0) {
		return HYBRID_ERR_MALFORMED;
	}
	uint64_t expected_payload_off = (static_cast<uint64_t>(out.pef_length) + 7ull) & ~7ull;
	if (out.payload_offset != expected_payload_off) return HYBRID_ERR_MALFORMED;
	uint64_t total_end = static_cast<uint64_t>(out.payload_offset) +
	                     static_cast<uint64_t>(out.payload_length);
	if (total_end > 0x7FFFFFFFull) return HYBRID_ERR_MALFORMED;

	if (out.requested_mem_mib == 0 || out.requested_timeout_ms == 0) {
		return HYBRID_ERR_MALFORMED;
	}

	std::memcpy(out.pef_sha256, manifest + NS_HYBRID_MAN_OFF_PEF_SHA256, 32);
	std::memcpy(out.payload_sha256, manifest + NS_HYBRID_MAN_OFF_PAYLOAD_SHA256, 32);

	if (!parse_nul_padded_str(manifest + NS_HYBRID_MAN_OFF_PACKAGE_ID,
	                          NS_HYBRID_MANIFEST_PKG_ID_LEN, out.package_id) ||
	    !HybridApprovalStore::is_valid_package_id(out.package_id)) {
		return HYBRID_ERR_MALFORMED;
	}
	if (!parse_nul_padded_str(manifest + NS_HYBRID_MAN_OFF_APP_VERSION,
	                          NS_HYBRID_MANIFEST_APP_VER_LEN, out.app_version) ||
	    !is_valid_app_version(out.app_version)) {
		return HYBRID_ERR_MALFORMED;
	}

	out.sig_offset = rd_u32_be(manifest + NS_HYBRID_MAN_OFF_SIG_OFFSET);
	out.sig_length = rd_u32_be(manifest + NS_HYBRID_MAN_OFF_SIG_LENGTH);
	if (out.sig_length == 0) {
		if (out.sig_offset != 0) return HYBRID_ERR_MALFORMED;
	} else {
		if (out.sig_length < NS_HYBRID_SIG_MIN_TOTAL_LEN ||
		    out.sig_length > NS_HYBRID_SIG_MAX_TOTAL_LEN) {
			return HYBRID_ERR_MALFORMED;
		}
		if (out.sig_offset <= out.payload_offset) {
			return HYBRID_ERR_MALFORMED;
		}
		uint64_t sig_end = static_cast<uint64_t>(out.sig_offset) +
		                   static_cast<uint64_t>(out.sig_length);
		if (sig_end != total_end) {
			return HYBRID_ERR_MALFORMED;
		}
	}

	return NS_HYBRID_REPLY_OK_BASE;
}

uint32_t HybridBroker::parse_shsg_v1(const uint8_t *buf, size_t len, HybridParsedSignature &out) {
	if (!buf || len < NS_HYBRID_SIG_MIN_TOTAL_LEN || len > NS_HYBRID_SIG_MAX_TOTAL_LEN) {
		return HYBRID_ERR_MALFORMED;
	}
	if (std::memcmp(buf, NS_HYBRID_SIG_MAGIC, 4) != 0) {
		return HYBRID_ERR_MALFORMED;
	}
	uint16_t version = rd_u16_be(buf + 4);
	uint16_t alg = rd_u16_be(buf + 6);
	uint16_t pub_id_len = rd_u16_be(buf + 8);
	uint16_t pubkey_len = rd_u16_be(buf + 10);
	uint16_t sig_len = rd_u16_be(buf + 12);
	uint16_t reserved = rd_u16_be(buf + 14);
	if (version != NS_HYBRID_SIG_VERSION_1 ||
	    alg != NS_HYBRID_SIG_ALG_P256_SHA256 ||
	    reserved != 0u) {
		return HYBRID_ERR_MALFORMED;
	}
	if (pub_id_len < NS_HYBRID_SIG_MIN_PUB_ID_LEN ||
	    pub_id_len > NS_HYBRID_SIG_MAX_PUB_ID_LEN ||
	    pubkey_len != NS_HYBRID_SIG_PUBKEY_LEN ||
	    sig_len < NS_HYBRID_SIG_MIN_DER_LEN ||
	    sig_len > NS_HYBRID_SIG_MAX_DER_LEN) {
		return HYBRID_ERR_MALFORMED;
	}
	size_t expected_len = static_cast<size_t>(NS_HYBRID_SIG_HEADER_LEN) +
	                      pub_id_len + pubkey_len + sig_len;
	if (expected_len != len) {
		return HYBRID_ERR_MALFORMED;
	}

	const uint8_t *pub_id_ptr = buf + NS_HYBRID_SIG_HEADER_LEN;
	const uint8_t *pubkey_ptr = pub_id_ptr + pub_id_len;
	const uint8_t *sig_ptr = pubkey_ptr + pubkey_len;

	std::string pub_id(reinterpret_cast<const char *>(pub_id_ptr), pub_id_len);
	if (!HybridApprovalStore::is_valid_publisher_id(pub_id)) {
		return HYBRID_ERR_MALFORMED;
	}
	if (pubkey_ptr[0] != 0x04u) {
		return HYBRID_ERR_MALFORMED;
	}

	out.version = version;
	out.alg = alg;
	out.publisher_id = std::move(pub_id);
	std::memcpy(out.pubkey, pubkey_ptr, NS_HYBRID_SIG_PUBKEY_LEN);
	out.der_sig.assign(sig_ptr, sig_ptr + sig_len);
	return NS_HYBRID_REPLY_OK_BASE;
}

bool HybridBroker::verify_shsg_v1_signature(const HybridParsedSignature &sig,
                                            const uint8_t canonical_digest_32[32],
                                            std::string *out_pubkey_sha256_hex) {
	if (!canonical_digest_32 || sig.der_sig.empty()) return false;
	if (out_pubkey_sha256_hex) {
		uint8_t pk_sha[32] = {};
		sha256_bytes(sig.pubkey, NS_HYBRID_SIG_PUBKEY_LEN, pk_sha);
		*out_pubkey_sha256_hex = hex_encode(pk_sha, 32);
	}
#if defined(__APPLE__)
	CFDataRef key_data = CFDataCreate(kCFAllocatorDefault, sig.pubkey, NS_HYBRID_SIG_PUBKEY_LEN);
	if (!key_data) return false;
	int key_bits = 256;
	CFNumberRef bits_num = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &key_bits);
	if (!bits_num) {
		CFRelease(key_data);
		return false;
	}
	const void *attr_keys[] = { kSecAttrKeyType, kSecAttrKeyClass, kSecAttrKeySizeInBits };
	const void *attr_vals[] = { kSecAttrKeyTypeECSECPrimeRandom, kSecAttrKeyClassPublic, bits_num };
	CFDictionaryRef attrs = CFDictionaryCreate(
	    kCFAllocatorDefault, attr_keys, attr_vals, 3,
	    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	CFErrorRef cf_err = nullptr;
	SecKeyRef pubkey = attrs ? SecKeyCreateWithData(key_data, attrs, &cf_err) : nullptr;
	if (cf_err) { CFRelease(cf_err); cf_err = nullptr; }
	if (attrs) CFRelease(attrs);
	CFRelease(bits_num);
	CFRelease(key_data);
	if (!pubkey) return false;

	CFDataRef digest_data = CFDataCreate(kCFAllocatorDefault, canonical_digest_32, 32);
	CFDataRef sig_data = CFDataCreate(
	    kCFAllocatorDefault, sig.der_sig.data(), static_cast<CFIndex>(sig.der_sig.size()));
	bool ok = false;
	if (digest_data && sig_data) {
		Boolean vr = SecKeyVerifySignature(
		    pubkey, kSecKeyAlgorithmECDSASignatureDigestX962SHA256,
		    digest_data, sig_data, &cf_err);
		ok = (vr == true);
	}
	if (cf_err) CFRelease(cf_err);
	if (sig_data) CFRelease(sig_data);
	if (digest_data) CFRelease(digest_data);
	CFRelease(pubkey);
	return ok;
#else
	(void)sig;
	(void)canonical_digest_32;
	return false;
#endif
}

/* ---- Constructor / Destructor ---- */
HybridBroker::HybridBroker(const HybridBrokerConfig &cfg)
	: current_boot_epoch_(cfg.initial_boot_epoch ? cfg.initial_boot_epoch : 1u),
	  max_upload_bytes_(resolve_upload_cap(cfg.max_upload_bytes)),
	  worker_bin_override_(cfg.worker_bin_path),
	  worker_sb_override_(cfg.worker_sb_path),
	  use_interpreter_(cfg.use_interpreter || parse_bool_env_on(std::getenv("NS_HYBRID_WORKER_INTERP"))),
	  approval_store_(cfg.approval_store_path) {}

HybridBroker::~HybridBroker() {
	reset_all_sessions(0);
}

std::string HybridBroker::resolve_worker_bin() const {
	if (!worker_bin_override_.empty()) return worker_bin_override_;
	const char *env = std::getenv("NS_HYBRID_WORKER_BIN");
	if (env && *env) return std::string(env);
	std::string dir = ns_host_executable_dir();
	if (!dir.empty()) return dir + "/sheepstation-hybrid-worker";
	return std::string();
}

std::string HybridBroker::resolve_worker_sb_for_dir(const std::string &override_path,
                                                    const char *env_val,
                                                    const std::string &exec_dir) {
	if (!override_path.empty()) return override_path;
	if (env_val && *env_val) return std::string(env_val);
	if (exec_dir.empty()) return std::string();
	auto is_regular_file = [](const std::string &path) {
		struct stat st {};
		return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
	};
	// Prefer sibling hybrid_worker.sb in dev/build trees; fall back to
	// Contents/Resources/hybrid_worker.sb in packaged macOS helper bundles.
	const std::string sibling = exec_dir + "/hybrid_worker.sb";
	if (is_regular_file(sibling)) return sibling;
	const std::string resources = exec_dir + "/../Resources/hybrid_worker.sb";
	if (is_regular_file(resources)) return resources;
	return std::string();
}

std::string HybridBroker::resolve_worker_sb() const {
	return resolve_worker_sb_for_dir(
	    worker_sb_override_, std::getenv("NS_HYBRID_WORKER_SB"), ns_host_executable_dir());
}

uint32_t HybridBroker::current_boot_epoch() const {
	std::lock_guard<std::mutex> lock(mu_);
	return current_boot_epoch_;
}

std::shared_ptr<HybridBroker::Session> HybridBroker::find_session_locked(
		uint32_t session_id, uint32_t session_gen) const {
	if (session_id == 0 || session_id > NS_HYBRID_S1_MAX_SESSIONS || session_gen == 0) {
		return nullptr;
	}
	const auto &s = slots_[session_id - 1];
	if (!s || s->session_gen != session_gen) return nullptr;
	return s;
}

bool HybridBroker::has_active_sessions() const {
	std::lock_guard<std::mutex> lock(mu_);
	for (const auto &s : slots_) {
		if (!s) continue;
		std::lock_guard<std::mutex> sl(s->mu);
		if (s->state == Session::State::Uploading ||
		    s->state == Session::State::Opening ||
		    s->state == Session::State::Ready) {
			return true;
		}
	}
	return false;
}

int32_t HybridBroker::worker_pid_for_test(uint32_t session_id, uint32_t session_gen) const {
	std::shared_ptr<Session> s;
	{
		std::lock_guard<std::mutex> lock(mu_);
		s = find_session_locked(session_id, session_gen);
	}
	if (!s) return -1;
	std::lock_guard<std::mutex> rl(s->reap_mu);
	return static_cast<int32_t>(s->worker_pid);
}

/* ---- Session teardown (outside mu_) ---- */
void HybridBroker::teardown_session(const std::shared_ptr<Session> &s, bool emit_closed_evt) {
	if (!s) return;
	std::thread to_join;
	std::vector<std::shared_ptr<Session::SurfaceOpenSync>> aborted_opens;
	{
		std::lock_guard<std::mutex> sl(s->mu);
		s->stop_requested.store(true);
		s->cancel_inflight.store(true);
		if (s->state != Session::State::Closed) {
			s->state = Session::State::Closing;
		}
		/* Abort any pending SurfaceOpen control items immediately. */
		while (!s->control_queue.empty()) {
			Session::WorkItem wi = std::move(s->control_queue.front());
			s->control_queue.pop_front();
			if (wi.surface_fd >= 0) { ::close(wi.surface_fd); wi.surface_fd = -1; }
			if (wi.surface_sync) aborted_opens.push_back(std::move(wi.surface_sync));
		}
		/* Cancel any queued jobs immediately. */
		while (!s->work_queue.empty()) {
			Session::WorkItem wi = std::move(s->work_queue.front());
			s->work_queue.pop_front();
			if (wi.surface_fd >= 0) { ::close(wi.surface_fd); wi.surface_fd = -1; }
			if (wi.surface_sync) aborted_opens.push_back(std::move(wi.surface_sync));
			if (wi.req_id != 0 && wi.kind != Session::JobKind::SurfaceRender) {
				Session::Event ev;
				ev.kind = HYBRID_EVT_JOB_ERROR;
				ev.id = wi.req_id;
				ev.aux = HYBRID_ERR_CODE_CANCELLED;
				s->finalize_dedup_locked(wi.req_id, ev);
				s->push_event_locked(std::move(ev));
			}
		}
		s->cv.notify_all();
		if (s->thread_started && s->worker_thread.joinable()) {
			to_join = std::move(s->worker_thread);
			s->thread_started = false;
		}
	}
	for (auto &sync : aborted_opens) {
		std::lock_guard<std::mutex> sy(sync->mu);
		if (!sync->done) {
			sync->done = true;
			sync->err_code = HYBRID_ERR_CODE_CANCELLED;
		}
		sync->cv.notify_all();
	}

	/* Hold reap_mu around kill so PID cannot be reused between check and kill. */
	{
		std::lock_guard<std::mutex> rl(s->reap_mu);
		if (s->worker_pid > 0) {
			::kill(s->worker_pid, SIGKILL);
		}
	}
	if (to_join.joinable()) {
		to_join.join();
	}

	/* Belt-and-suspenders reap if thread exited before reaping or wasn't started. */
	{
		std::lock_guard<std::mutex> rl(s->reap_mu);
		if (s->worker_pid > 0) {
			ns_host_wait_pid_reap_bounded(s->worker_pid, 150, true);
			s->worker_pid = -1;
		}
	}
	void *old_map = nullptr;
	size_t old_size = 0;
	{
		std::lock_guard<std::mutex> sf(s->surface_mu);
		old_map = s->shm_map;
		old_size = s->shm_size;
		s->shm_map = nullptr;
		s->shm_size = 0;
		s->shm_w = 0;
		s->shm_h = 0;
		s->shm_gen = 0;
	}
	if (old_map && old_size > 0) {
		::munmap(old_map, old_size);
	}
	{
		std::lock_guard<std::mutex> sl(s->mu);
		if (s->sock_fd >= 0) {
			::close(s->sock_fd);
			s->sock_fd = -1;
		}
		s->surface_gen = 0;
		std::vector<uint8_t>().swap(s->pef_buf);
		std::vector<uint8_t>().swap(s->payload_buf);
		s->streams.clear();
		s->state = Session::State::Closed;
		if (emit_closed_evt) {
			s->emit_closed_once_locked(0);
		}
	}
}

void HybridBroker::reset_all_sessions(uint32_t new_boot_epoch) {
	std::vector<std::shared_ptr<Session>> active;
	{
		std::lock_guard<std::mutex> lock(mu_);
		for (auto &slot : slots_) {
			if (slot) {
				active.push_back(std::move(slot));
				slot.reset();
			}
		}
		if (new_boot_epoch != 0) current_boot_epoch_ = new_boot_epoch;
	}
	for (const auto &s : active) {
		teardown_session(s, false);
	}
}

/* ---- Background worker supervisor thread (one per session) ---- */
void HybridBroker::run_session_worker(std::shared_ptr<Session> s,
                                      std::vector<uint8_t> wasm_bytes) {
	std::string worker_bin = resolve_worker_bin();
	std::string worker_sb = resolve_worker_sb();

	auto fail_open = [&](uint32_t err_code) {
		std::lock_guard<std::mutex> sl(s->mu);
		s->state = Session::State::Failed;
		Session::Event ev;
		ev.kind = HYBRID_EVT_JOB_ERROR;
		ev.id = s->session_gen;
		ev.aux = err_code;
		s->push_event_locked(std::move(ev));
		s->emit_closed_once_locked(err_code);
	};

#if !defined(__APPLE__)
	(void)wasm_bytes;
	(void)worker_bin;
	(void)worker_sb;
	fail_open(HYBRID_ERR_CODE_DISABLED);
	return;
#else
	char real_bin[PATH_MAX];
	char real_sb[PATH_MAX];
	if (worker_bin.empty() || !::realpath(worker_bin.c_str(), real_bin)) {
		fail_open(HYBRID_ERR_CODE_INTERNAL);
		return;
	}
	if (worker_sb.empty() || !::realpath(worker_sb.c_str(), real_sb)) {
		fail_open(HYBRID_ERR_CODE_INTERNAL);
		return;
	}

	int sv[2] = {-1, -1};
	if (::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
		fail_open(HYBRID_ERR_CODE_INTERNAL);
		return;
	}
	/* Set FD_CLOEXEC on both ends before fork so unrelated execs never inherit them,
	 * and SO_NOSIGPIPE on parent end so a dead worker mid-write returns EPIPE instead of
	 * killing SheepShaver with SIGPIPE. */
	int nosigpipe = 1;
	::fcntl(sv[0], F_SETFD, FD_CLOEXEC);
	::fcntl(sv[1], F_SETFD, FD_CLOEXEC);
	if (::setsockopt(sv[0], SOL_SOCKET, SO_NOSIGPIPE, &nosigpipe, sizeof(nosigpipe)) != 0) {
		::close(sv[0]);
		::close(sv[1]);
		fail_open(HYBRID_ERR_CODE_INTERNAL);
		return;
	}

	std::string worker_param = std::string("WORKER_BIN=") + real_bin;
	bool use_interp = use_interpreter_;

	/* Avoid mutating or overwriting sv[1] under POSIX_SPAWN_CLOEXEC_DEFAULT:
	 * if socketpair landed on 0..HYBRID_WORKER_FD (e.g. a GUI app with closed
	 * stdio, or fd 3 directly), duplicate it above HYBRID_WORKER_FD first so
	 * addopen("/dev/null") cannot clobber it and adddup2 has distinct src/dst
	 * while clearing FD_CLOEXEC on fd 3. */
	if (sv[1] <= HYBRID_WORKER_FD) {
		int moved = ::fcntl(sv[1], F_DUPFD_CLOEXEC, HYBRID_WORKER_FD + 1);
		if (moved < 0) {
			::close(sv[0]);
			::close(sv[1]);
			fail_open(HYBRID_ERR_CODE_INTERNAL);
			return;
		}
		::close(sv[1]);
		sv[1] = moved;
	}

	posix_spawn_file_actions_t fa;
	if (::posix_spawn_file_actions_init(&fa) != 0) {
		::close(sv[0]);
		::close(sv[1]);
		fail_open(HYBRID_ERR_CODE_INTERNAL);
		return;
	}

	posix_spawnattr_t attr;
	bool attr_inited = (::posix_spawnattr_init(&attr) == 0);
	bool spawn_setup_ok = attr_inited;
	if (spawn_setup_ok) {
		spawn_setup_ok =
		    (::posix_spawn_file_actions_addopen(&fa, STDIN_FILENO, "/dev/null", O_RDWR, 0) == 0) &&
		    (::posix_spawn_file_actions_addopen(&fa, STDOUT_FILENO, "/dev/null", O_RDWR, 0) == 0) &&
		    (::posix_spawn_file_actions_addopen(&fa, STDERR_FILENO, "/dev/null", O_RDWR, 0) == 0) &&
		    (::posix_spawn_file_actions_adddup2(&fa, sv[1], HYBRID_WORKER_FD) == 0);
	}
	if (spawn_setup_ok) {
		/* ns_term_route.h blocks SIGTERM process-wide on macOS; posix_spawn does
		 * not run pthread_atfork handlers. Unmask all signals in the child so
		 * spawned workers terminate promptly on SIGTERM instead of waiting for SIGKILL. */
		sigset_t empty_mask;
		sigemptyset(&empty_mask);
		short spawn_flags = POSIX_SPAWN_SETSIGMASK;
#if defined(POSIX_SPAWN_CLOEXEC_DEFAULT)
		spawn_flags = static_cast<short>(spawn_flags | POSIX_SPAWN_CLOEXEC_DEFAULT);
#endif
		spawn_setup_ok =
		    (::posix_spawnattr_setsigmask(&attr, &empty_mask) == 0) &&
		    (::posix_spawnattr_setflags(&attr, spawn_flags) == 0);
	}

	char *argv[] = {
		const_cast<char *>("/usr/bin/sandbox-exec"),
		const_cast<char *>("-D"),
		const_cast<char *>(worker_param.c_str()),
		const_cast<char *>("-f"),
		real_sb,
		real_bin,
		nullptr
	};
	char *envp_jit[] = { nullptr };
	char *envp_interp[] = { const_cast<char *>("JSC_useJIT=false"), nullptr };

	pid_t pid = -1;
	int sp_rc = EINVAL;
	if (spawn_setup_ok) {
		sp_rc = ::posix_spawn(
		    &pid,
		    "/usr/bin/sandbox-exec",
		    &fa,
		    &attr,
		    argv,
		    use_interp ? envp_interp : envp_jit);
	}
	if (attr_inited) ::posix_spawnattr_destroy(&attr);
	::posix_spawn_file_actions_destroy(&fa);
	::close(sv[1]);

	if (!spawn_setup_ok || sp_rc != 0 || pid <= 0) {
		::close(sv[0]);
		fail_open(HYBRID_ERR_CODE_INTERNAL);
		return;
	}

	/* Parent */
	int fd = sv[0];
	ns_host_set_nonblock(fd);
	{
		std::lock_guard<std::mutex> rl(s->reap_mu);
		s->worker_pid = pid;
	}
	{
		std::lock_guard<std::mutex> sl(s->mu);
		s->sock_fd = fd;
	}

	auto kill_and_reap = [&](bool immediate_kill) {
		/* Close socketpair first so an idle worker sees EOF and exits immediately. */
		{
			std::lock_guard<std::mutex> sl(s->mu);
			if (s->sock_fd >= 0) {
				::close(s->sock_fd);
				s->sock_fd = -1;
			}
		}
		std::lock_guard<std::mutex> rl(s->reap_mu);
		if (s->worker_pid > 0) {
			ns_host_wait_pid_reap_bounded(s->worker_pid, 150, immediate_kill);
			s->worker_pid = -1;
		}
	};

	/* Send INIT frame. */
	const uint16_t init_feats =
	    (s->allow_tiles ? HYBRID_FEAT_VIEWPORT_TILES : 0u) |
	    (s->allow_streams ? HYBRID_FEAT_STREAMS : 0u) |
	    (s->allow_surface ? NS_HYBRID_FEAT_SURFACE : 0u);
	std::vector<uint8_t> init_payload;
	init_payload.reserve(10 + wasm_bytes.size());
	init_payload.push_back(static_cast<uint8_t>((init_feats >> 8) & 0xFFu));
	init_payload.push_back(static_cast<uint8_t>(init_feats & 0xFFu));
	append_u32_be(init_payload, s->effective_mem_mib);
	append_u32_be(init_payload, static_cast<uint32_t>(wasm_bytes.size()));
	init_payload.insert(init_payload.end(), wasm_bytes.begin(), wasm_bytes.end());
	std::vector<uint8_t>().swap(wasm_bytes); /* Free duplicate immediately. */

	/* Allow generous cold compile/instantiate timeout for up to 128 MiB stress .wasm. */
	uint32_t init_timeout_ms = std::max(s->effective_timeout_ms, 15000u);
	auto init_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(init_timeout_ms);
	std::atomic<bool> &stop_flag = s->stop_requested;
	if (!send_frame_deadline(fd, HYBRID_WMSG_REQ_INIT, init_payload.data(),
	                         static_cast<uint32_t>(init_payload.size()), init_deadline, stop_flag)) {
		kill_and_reap(true);
		fail_open(stop_flag.load() ? HYBRID_ERR_CODE_CANCELLED : HYBRID_ERR_CODE_WORKER_EXITED);
		return;
	}
	std::vector<uint8_t>().swap(init_payload);

	uint16_t rsp_type = 0;
	std::vector<uint8_t> rsp_body;
	RecvStatus rst = recv_frame_deadline(fd, rsp_type, rsp_body,
	                                     kHybridWorkerMaxPostInitFrameBytes, init_deadline, stop_flag);
	if (rst != RecvStatus::Ok) {
		kill_and_reap(true);
		uint32_t ec = HYBRID_ERR_CODE_WORKER_EXITED;
		if (rst == RecvStatus::Timeout) ec = HYBRID_ERR_CODE_TIMEOUT;
		else if (rst == RecvStatus::Aborted) ec = HYBRID_ERR_CODE_CANCELLED;
		else if (rst == RecvStatus::Malformed) ec = HYBRID_ERR_CODE_MALFORMED;
		fail_open(ec);
		return;
	}
	if (rsp_type == HYBRID_WMSG_RSP_ERR) {
		uint32_t ec = HYBRID_ERR_CODE_INTERNAL;
		parse_worker_err(rsp_body, ec);
		{
			std::lock_guard<std::mutex> sl(s->mu);
			s->record_err_locked(HYBRID_WMSG_REQ_INIT, ec, rsp_body);
		}
		kill_and_reap(false);
		fail_open(ec);
		return;
	}
	if (rsp_type != HYBRID_WMSG_RSP_OK || rsp_body.size() != 13) {
		kill_and_reap(true);
		fail_open(HYBRID_ERR_CODE_MALFORMED);
		return;
	}
	uint32_t abi_ver = rd_u32_be(rsp_body.data());
	uint32_t cur_pages = rd_u32_be(rsp_body.data() + 4);
	uint32_t max_pages = rd_u32_be(rsp_body.data() + 8);
	uint8_t has_feats = rsp_body[12];
	const bool abi_ok = (abi_ver == NS_HYBRID_MODULE_ABI_VERSION ||
	                     abi_ver == NS_HYBRID_MODULE_ABI_V11_VERSION);
	if (!abi_ok ||
	    max_pages == 0 || cur_pages > max_pages || max_pages > s->effective_mem_mib * 16u ||
	    has_feats != static_cast<uint8_t>(init_feats)) {
		kill_and_reap(true);
		fail_open(HYBRID_ERR_CODE_BAD_VERSION);
		return;
	}

	bool stopped_before_ready = false;
	{
		std::lock_guard<std::mutex> sl(s->mu);
		if (s->stop_requested.load()) {
			stopped_before_ready = true;
		} else {
			s->state = Session::State::Ready;
			Session::Event ev;
			ev.kind = HYBRID_EVT_OPEN_READY;
			ev.id = s->session_id;
			ev.aux = abi_ver;
			/* v1.0 POLL contract pins D1=session_id, D2=module_abi_ver, D3=0. */
			s->push_event_locked(std::move(ev));
		}
	}
	if (stopped_before_ready) {
		kill_and_reap(true);
		return;
	}

	/* Main worker supervision loop. */
	uint32_t fatal_err = 0;
	while (true) {
		Session::WorkItem wi;
		bool is_control = false;
		{
			std::unique_lock<std::mutex> sl(s->mu);
			s->cv.wait(sl, [&]() {
				return s->stop_requested.load() ||
				       !s->control_queue.empty() ||
				       !s->work_queue.empty();
			});
			if (s->stop_requested.load()) break;
			if (!s->control_queue.empty()) {
				wi = std::move(s->control_queue.front());
				s->control_queue.pop_front();
				is_control = true;
			} else {
				wi = std::move(s->work_queue.front());
				s->work_queue.pop_front();
				for (auto &kv : s->streams) {
					if (s->work_queue.size() >= NS_HYBRID_S1_MAX_QUEUE_DEPTH) break;
					s->schedule_download_reads_locked(kv.second);
				}
			}
			s->inflight_req_id = wi.req_id;
			s->inflight_stream_id = wi.stream_id;
			s->cancel_inflight.store(false);
		}

		/* Re-check expected_rev at worker execution time (earlier queued jobs may have bumped rev). */
		if (wi.kind == Session::JobKind::Dispatch && wi.expected_rev != 0) {
			std::lock_guard<std::mutex> sl(s->mu);
			auto rit = s->doc_revs.find(wi.doc_handle);
			uint32_t cur_rev = rit != s->doc_revs.end() ? rit->second : 0u;
			if (wi.expected_rev != cur_rev) {
				s->inflight_req_id = 0;
				s->inflight_stream_id = 0;
				Session::Event ev{HYBRID_EVT_JOB_ERROR, wi.req_id, HYBRID_ERR_CODE_STALE_REV, {}};
				s->finalize_dedup_locked(wi.req_id, ev);
				s->push_event_locked(std::move(ev));
				continue;
			}
		}

		/* Skip cancelled SurfaceOpen before sending IPC and release its SHM fd. */
		if (wi.kind == Session::JobKind::SurfaceOpen && wi.surface_sync &&
		    wi.surface_sync->cancelled.load(std::memory_order_acquire)) {
			if (wi.surface_fd >= 0) {
				::close(wi.surface_fd);
				wi.surface_fd = -1;
			}
			std::lock_guard<std::mutex> sl(s->mu);
			s->inflight_req_id = 0;
			s->inflight_stream_id = 0;
			continue;
		}

		/* Skip stale-generation SurfaceRender before sending IPC. */
		if (wi.kind == Session::JobKind::SurfaceRender) {
			std::lock_guard<std::mutex> sl(s->mu);
			if (wi.surface_gen == 0u || wi.surface_gen != s->surface_gen) {
				s->inflight_req_id = 0;
				s->inflight_stream_id = 0;
				continue;
			}
		}

		uint16_t wtype = 0;
		std::vector<uint8_t> req_body;
		switch (wi.kind) {
		case Session::JobKind::Dispatch:
			wtype = HYBRID_WMSG_REQ_DISPATCH;
			append_u32_be(req_body, wi.doc_handle);
			append_u32_be(req_body, wi.app_op);
			append_u32_be(req_body, 65536u); /* bounded resp_cap */
			append_u32_be(req_body, static_cast<uint32_t>(wi.data.size()));
			req_body.insert(req_body.end(), wi.data.begin(), wi.data.end());
			break;
		case Session::JobKind::RenderTile:
			wtype = HYBRID_WMSG_REQ_RENDER_TILE;
			append_u32_be(req_body, wi.doc_handle);
			append_u32_be(req_body, static_cast<uint32_t>(wi.tile_x));
			append_u32_be(req_body, static_cast<uint32_t>(wi.tile_y));
			append_u32_be(req_body, wi.tile_w);
			append_u32_be(req_body, wi.tile_h);
			break;
		case Session::JobKind::StreamBegin:
			wtype = HYBRID_WMSG_REQ_STREAM_BEG;
			append_u32_be(req_body, wi.stream_id);
			append_u32_be(req_body, wi.stream_kind);
			append_u32_be(req_body, wi.stream_total);
			append_u32_be(req_body, static_cast<uint32_t>(wi.data.size()));
			req_body.push_back(static_cast<uint8_t>((wi.flags >> 8) & 0xFFu));
			req_body.push_back(static_cast<uint8_t>(wi.flags & 0xFFu));
			req_body.push_back(0u);
			req_body.push_back(0u);
			append_u32_be(req_body, wi.doc_handle);
			req_body.insert(req_body.end(), wi.data.begin(), wi.data.end());
			break;
		case Session::JobKind::StreamChunk:
			wtype = HYBRID_WMSG_REQ_STREAM_CHK;
			append_u32_be(req_body, wi.stream_id);
			append_u32_be(req_body, wi.stream_seq);
			append_u32_be(req_body, static_cast<uint32_t>(wi.data.size()));
			req_body.insert(req_body.end(), wi.data.begin(), wi.data.end());
			break;
		case Session::JobKind::StreamRead:
			wtype = HYBRID_WMSG_REQ_STREAM_READ;
			append_u32_be(req_body, wi.stream_id);
			append_u32_be(req_body, wi.stream_seq);
			append_u32_be(req_body, wi.read_offset);
			append_u32_be(req_body, wi.expected_read_len);
			break;
		case Session::JobKind::StreamCommit:
			wtype = HYBRID_WMSG_REQ_STREAM_CMT;
			append_u32_be(req_body, wi.stream_id);
			req_body.push_back(static_cast<uint8_t>((wi.flags >> 8) & 0xFFu));
			req_body.push_back(static_cast<uint8_t>(wi.flags & 0xFFu));
			req_body.push_back(wi.has_sha ? 1u : 0u);
			req_body.push_back(0u);
			append_u32_be(req_body, wi.doc_handle);
			if (wi.has_sha) req_body.insert(req_body.end(), wi.sha256, wi.sha256 + 32);
			break;
		case Session::JobKind::StreamCancel:
			wtype = HYBRID_WMSG_REQ_STREAM_CNL;
			append_u32_be(req_body, wi.stream_id);
			break;
		case Session::JobKind::SurfaceOpen:
			wtype = HYBRID_WMSG_REQ_SURFACE_OPEN;
			append_u32_be(req_body, wi.surface_gen);
			append_u32_be(req_body, wi.surface_w);
			append_u32_be(req_body, wi.surface_h);
			append_u32_be(req_body, wi.surface_shm_size);
			break;
		case Session::JobKind::SurfaceRender:
			wtype = HYBRID_WMSG_REQ_SURFACE_RNDR;
			append_u32_be(req_body, wi.surface_gen);
			append_u32_be(req_body, wi.doc_handle);
			append_u32_be(req_body, static_cast<uint32_t>(wi.surface_arg0));
			append_u32_be(req_body, static_cast<uint32_t>(wi.surface_arg1));
			append_u32_be(req_body, wi.surface_ts_ms);
			break;
		}
		(void)is_control;

		auto deadline = std::chrono::steady_clock::now() +
		                std::chrono::milliseconds(s->effective_timeout_ms);
		bool sent = false;
		if (wi.kind == Session::JobKind::SurfaceOpen) {
			sent = send_frame_with_fd_deadline(fd, wtype, req_body.data(),
			                                   static_cast<uint32_t>(req_body.size()),
			                                   wi.surface_fd, deadline, s->cancel_inflight);
			if (wi.surface_fd >= 0) {
				::close(wi.surface_fd);
				wi.surface_fd = -1;
			}
		} else {
			sent = send_frame_deadline(fd, wtype, req_body.data(),
			                           static_cast<uint32_t>(req_body.size()),
			                           deadline, s->cancel_inflight);
		}
		RecvStatus rst2 = RecvStatus::Eof;
		if (sent) {
			rst2 = recv_frame_deadline(fd, rsp_type, rsp_body,
			                           kHybridWorkerMaxPostInitFrameBytes, deadline, s->cancel_inflight);
		}

		bool aborted = s->cancel_inflight.load() && !s->stop_requested.load();
		if (s->stop_requested.load()) {
			if (wi.surface_sync) {
				std::lock_guard<std::mutex> sy(wi.surface_sync->mu);
				if (!wi.surface_sync->done) {
					wi.surface_sync->done = true;
					wi.surface_sync->err_code = HYBRID_ERR_CODE_CANCELLED;
				}
				wi.surface_sync->cv.notify_all();
			}
			break;
		}

		if (!sent || rst2 != RecvStatus::Ok) {
			uint32_t ec = HYBRID_ERR_CODE_WORKER_EXITED;
			if (rst2 == RecvStatus::Timeout) ec = HYBRID_ERR_CODE_TIMEOUT;
			else if (aborted || rst2 == RecvStatus::Aborted) ec = HYBRID_ERR_CODE_CANCELLED;
			else if (rst2 == RecvStatus::Malformed) ec = HYBRID_ERR_CODE_MALFORMED;

			if (wi.surface_sync) {
				std::lock_guard<std::mutex> sy(wi.surface_sync->mu);
				if (!wi.surface_sync->done) {
					wi.surface_sync->done = true;
					wi.surface_sync->err_code = ec;
				}
				wi.surface_sync->cv.notify_all();
			}

			std::lock_guard<std::mutex> sl(s->mu);
			if (wi.kind != Session::JobKind::SurfaceRender) {
				uint32_t ev_id = wi.req_id ? wi.req_id : wi.stream_id;
				Session::Event ev;
				ev.kind = HYBRID_EVT_JOB_ERROR;
				ev.id = ev_id;
				ev.aux = ec;
				if (wi.req_id) s->finalize_dedup_locked(wi.req_id, ev);
				s->push_event_locked(std::move(ev));
			}
			s->inflight_req_id = 0;
			s->inflight_stream_id = 0;
			fatal_err = ec;
			break;
		}

		/* Validate worker response strictly as untrusted input. */
		std::lock_guard<std::mutex> sl(s->mu);
		s->inflight_req_id = 0;
		s->inflight_stream_id = 0;

		if (rsp_type == HYBRID_WMSG_RSP_ERR) {
			uint32_t ec = HYBRID_ERR_CODE_INTERNAL;
			parse_worker_err(rsp_body, ec);
			s->record_err_locked(wtype, ec, rsp_body);
			if (wi.kind == Session::JobKind::SurfaceOpen) {
				if (wi.surface_sync) {
					std::lock_guard<std::mutex> sy(wi.surface_sync->mu);
					wi.surface_sync->done = true;
					wi.surface_sync->err_code = ec;
					wi.surface_sync->cv.notify_all();
				}
				continue;
			}
			if (wi.kind == Session::JobKind::SurfaceRender) {
				/* Recorded in last_err_msg + rate-limited stderr; do not flood event_queue. */
				continue;
			}
			Session::Event ev;
			ev.kind = HYBRID_EVT_JOB_ERROR;
			ev.id = wi.req_id ? wi.req_id : wi.stream_id;
			ev.aux = ec;
			if (wi.req_id) s->finalize_dedup_locked(wi.req_id, ev);
			if (wi.kind == Session::JobKind::RenderTile) {
				if (wi.viewport_gen != s->viewport_gen) {
					continue; /* Drop stale-generation tile error without touching new gen credits. */
				}
				if (s->tile_inflight > 0) --s->tile_inflight;
			}
			if (wi.kind == Session::JobKind::StreamCommit ||
			    wi.kind == Session::JobKind::StreamBegin ||
			    wi.kind == Session::JobKind::StreamChunk ||
			    wi.kind == Session::JobKind::StreamRead) {
				s->abort_stream_locked(wi.stream_id, wi.kind == Session::JobKind::StreamRead);
			}
			s->push_event_locked(std::move(ev));
			continue;
		}
		if (rsp_type != HYBRID_WMSG_RSP_OK) {
			if (wi.surface_sync) {
				std::lock_guard<std::mutex> sy(wi.surface_sync->mu);
				if (!wi.surface_sync->done) {
					wi.surface_sync->done = true;
					wi.surface_sync->err_code = HYBRID_ERR_CODE_MALFORMED;
				}
				wi.surface_sync->cv.notify_all();
			}
			fatal_err = HYBRID_ERR_CODE_MALFORMED;
			break;
		}

		switch (wi.kind) {
		case Session::JobKind::Dispatch: {
			if (rsp_body.size() < 4) {
				Session::Event ev{HYBRID_EVT_JOB_ERROR, wi.req_id, HYBRID_ERR_CODE_MALFORMED, {}};
				s->finalize_dedup_locked(wi.req_id, ev);
				s->push_event_locked(std::move(ev));
				break;
			}
			int32_t rc = static_cast<int32_t>(rd_u32_be(rsp_body.data()));
			if (rc >= 0) {
				uint32_t rlen = static_cast<uint32_t>(rc);
				if (rlen != rsp_body.size() - 4 || rlen > 65536u) {
					Session::Event ev{HYBRID_EVT_JOB_ERROR, wi.req_id, HYBRID_ERR_CODE_OVERFLOW, {}};
					s->finalize_dedup_locked(wi.req_id, ev);
					s->push_event_locked(std::move(ev));
					break;
				}
				auto rit = s->doc_revs.find(wi.doc_handle);
				if (rit == s->doc_revs.end() && s->doc_revs.size() >= kHybridMaxDocRevs) {
					Session::Event ev{HYBRID_EVT_JOB_ERROR, wi.req_id, HYBRID_ERR_CODE_BUSY, {}};
					s->finalize_dedup_locked(wi.req_id, ev);
					s->push_event_locked(std::move(ev));
					break;
				}
				uint32_t new_rev = ++s->doc_revs[wi.doc_handle];
				Session::Event ev;
				ev.kind = HYBRID_EVT_JOB_REPLY;
				ev.id = wi.req_id;
				ev.aux = new_rev;
				ev.payload.assign(rsp_body.begin() + 4, rsp_body.end());
				s->finalize_dedup_locked(wi.req_id, ev);
				s->push_event_locked(std::move(ev));
			} else {
				if (rsp_body.size() != 4) {
					Session::Event ev{HYBRID_EVT_JOB_ERROR, wi.req_id, HYBRID_ERR_CODE_MALFORMED, {}};
					s->finalize_dedup_locked(wi.req_id, ev);
					s->push_event_locked(std::move(ev));
					break;
				}
				Session::Event ev;
				ev.kind = HYBRID_EVT_JOB_ERROR;
				ev.id = wi.req_id;
				ev.aux = static_cast<uint32_t>(rc);
				s->finalize_dedup_locked(wi.req_id, ev);
				s->push_event_locked(std::move(ev));
			}
			break;
		}
		case Session::JobKind::RenderTile: {
			if (wi.viewport_gen != s->viewport_gen) {
				/* Viewport resized/reopened while worker was rendering: drop stale tile
				 * cleanly without touching the new generation's inflight credits or unacked set. */
				break;
			}
			if (rsp_body.size() < 8) {
				if (s->tile_inflight > 0) --s->tile_inflight;
				s->push_event_locked({HYBRID_EVT_JOB_ERROR, wi.req_id, HYBRID_ERR_CODE_MALFORMED, {}});
				break;
			}
			uint32_t rw = rd_u32_be(rsp_body.data());
			uint32_t rh = rd_u32_be(rsp_body.data() + 4);
			uint64_t expected_rgba = static_cast<uint64_t>(wi.tile_w) * static_cast<uint64_t>(wi.tile_h) * 4ull;
			if (rw != wi.tile_w || rh != wi.tile_h || rsp_body.size() != 8u + expected_rgba) {
				if (s->tile_inflight > 0) --s->tile_inflight;
				s->push_event_locked({HYBRID_EVT_JOB_ERROR, wi.req_id, HYBRID_ERR_CODE_MALFORMED, {}});
				break;
			}
			uint32_t seq = s->next_tile_seq++;
			s->unacked_tile_seqs.insert(seq);
			Session::Event ev;
			ev.kind = HYBRID_EVT_TILE_FRAME;
			ev.id = wi.viewport_gen;
			ev.aux = seq;
			ev.payload.assign(rsp_body.begin() + 8, rsp_body.end());
			s->push_event_locked(std::move(ev));
			break;
		}
		case Session::JobKind::StreamBegin: {
			if ((wi.flags & NS_HYBRID_FLAG_STREAM_DOWNLOAD) != 0u) {
				if (rsp_body.size() != 40 || rd_u32_be(rsp_body.data()) != wi.stream_id) {
					s->abort_stream_locked(wi.stream_id, true);
					s->push_event_locked({HYBRID_EVT_JOB_ERROR, wi.stream_id, HYBRID_ERR_CODE_MALFORMED, {}});
					break;
				}
				auto sit = s->streams.find(wi.stream_id);
				if (sit == s->streams.end() || sit->second.cancelled) {
					/* Cancelled while sh_stream_export was running: clean up worker state. */
					s->abort_stream_locked(wi.stream_id, true);
					break;
				}
				uint32_t total = rd_u32_be(rsp_body.data() + 4);
				const uint64_t max_download_bytes = std::min<uint64_t>(
				    static_cast<uint64_t>(s->effective_mem_mib) * 1024ull * 1024ull,
				    kHybridMaxDownloadBytes);
				if (total > max_download_bytes) {
					s->abort_stream_locked(wi.stream_id, true);
					s->push_event_locked({HYBRID_EVT_JOB_ERROR, wi.stream_id, HYBRID_ERR_CODE_QUOTA_EXCEEDED, {}});
					break;
				}
				sit->second.total_bytes = total;
				std::memcpy(sit->second.sha256, rsp_body.data() + 8, 32);
				sit->second.ready = true;
				/* Report exact total_bytes to guest via HYBRID_EVT_STREAM_CREDIT (d2=total_bytes). */
				s->push_event_locked({HYBRID_EVT_STREAM_CREDIT, wi.stream_id, total, {}});
				s->schedule_download_reads_locked(sit->second);
				break;
			}
			if (rsp_body.size() != 4 || rd_u32_be(rsp_body.data()) != wi.stream_id) {
				s->streams.erase(wi.stream_id);
				s->push_event_locked({HYBRID_EVT_JOB_ERROR, wi.stream_id, HYBRID_ERR_CODE_MALFORMED, {}});
				break;
			}
			auto sit = s->streams.find(wi.stream_id);
			uint32_t credits = sit != s->streams.end() ? sit->second.credit : 0u;
			s->push_event_locked({HYBRID_EVT_STREAM_CREDIT, wi.stream_id, credits, {}});
			break;
		}
		case Session::JobKind::StreamChunk: {
			if (rsp_body.size() != 12 || rd_u32_be(rsp_body.data()) != wi.stream_id ||
			    rd_u32_be(rsp_body.data() + 4) != wi.stream_seq ||
			    rd_u32_be(rsp_body.data() + 8) != wi.expected_stream_received) {
				s->streams.erase(wi.stream_id);
				s->push_event_locked({HYBRID_EVT_JOB_ERROR, wi.stream_id, HYBRID_ERR_CODE_MALFORMED, {}});
				break;
			}
			auto sit = s->streams.find(wi.stream_id);
			if (sit != s->streams.end() && !sit->second.cancelled) {
				if (sit->second.credit < NS_HYBRID_S1_INITIAL_CREDITS) ++sit->second.credit;
				s->push_event_locked({HYBRID_EVT_STREAM_CREDIT, wi.stream_id, sit->second.credit, {}});
			}
			break;
		}
		case Session::JobKind::StreamRead: {
			auto sit = s->streams.find(wi.stream_id);
			if (sit == s->streams.end() || sit->second.cancelled || !sit->second.is_download) {
				break; /* Dropped cleanly after cancel/close. */
			}
			if (rsp_body.size() < 12 ||
			    rd_u32_be(rsp_body.data()) != wi.stream_id ||
			    rd_u32_be(rsp_body.data() + 4) != wi.stream_seq) {
				s->abort_stream_locked(wi.stream_id, true);
				s->push_event_locked({HYBRID_EVT_JOB_ERROR, wi.stream_id, HYBRID_ERR_CODE_MALFORMED, {}});
				break;
			}
			uint32_t clen = rd_u32_be(rsp_body.data() + 8);
			if (clen != wi.expected_read_len || clen != rsp_body.size() - 12 ||
			    clen > NS_HYBRID_MAX_CHUNK_BYTES) {
				s->abort_stream_locked(wi.stream_id, true);
				s->push_event_locked({HYBRID_EVT_JOB_ERROR, wi.stream_id, HYBRID_ERR_CODE_MALFORMED, {}});
				break;
			}
			sit->second.produced += clen;
			Session::Event ev;
			ev.kind = HYBRID_EVT_STREAM_CHUNK;
			ev.id = wi.stream_id;
			ev.aux = wi.stream_seq;
			ev.payload.assign(rsp_body.begin() + 12, rsp_body.end());
			s->push_event_locked(std::move(ev));
			break;
		}
		case Session::JobKind::StreamCommit: {
			if ((wi.flags & NS_HYBRID_FLAG_STREAM_DOWNLOAD) != 0u) {
				if (rsp_body.size() != 40 || rd_u32_be(rsp_body.data()) != wi.stream_id) {
					s->streams.erase(wi.stream_id);
					s->push_event_locked({HYBRID_EVT_JOB_ERROR, wi.stream_id, HYBRID_ERR_CODE_MALFORMED, {}});
					break;
				}
				uint32_t total = rd_u32_be(rsp_body.data() + 4);
				auto sit = s->streams.find(wi.stream_id);
				if (sit == s->streams.end() || total != sit->second.total_bytes ||
				    std::memcmp(rsp_body.data() + 8, sit->second.sha256, 32) != 0) {
					s->streams.erase(wi.stream_id);
					s->push_event_locked({HYBRID_EVT_JOB_ERROR, wi.stream_id, HYBRID_ERR_CODE_MALFORMED, {}});
					break;
				}
				Session::Event ev;
				ev.kind = HYBRID_EVT_JOB_REPLY;
				ev.id = wi.stream_id;
				ev.aux = total;
				ev.payload.assign(rsp_body.begin() + 8, rsp_body.begin() + 40);
				s->streams.erase(wi.stream_id);
				s->push_event_locked(std::move(ev));
				break;
			}
			if (rsp_body.size() < 41 || rd_u32_be(rsp_body.data()) != wi.stream_id) {
				s->streams.erase(wi.stream_id);
				s->push_event_locked({HYBRID_EVT_JOB_ERROR, wi.stream_id, HYBRID_ERR_CODE_MALFORMED, {}});
				break;
			}
			uint32_t total = rd_u32_be(rsp_body.data() + 4);
			uint8_t has_module_rc = rsp_body[40];
			auto sit = s->streams.find(wi.stream_id);
			if (sit == s->streams.end() || total != sit->second.total_bytes ||
			    (wi.has_sha && std::memcmp(rsp_body.data() + 8, wi.sha256, 32) != 0)) {
				s->streams.erase(wi.stream_id);
				s->push_event_locked({HYBRID_EVT_JOB_ERROR, wi.stream_id, HYBRID_ERR_CODE_MALFORMED, {}});
				break;
			}
			/* Intentionally do not bump doc_revs_ here: StreamCommit's JOB_REPLY reports
			 * total_bytes in D2 (not doc_rev), so bumping silently would desync SUBMIT. */
			if (has_module_rc == 0) {
				if (rsp_body.size() != 41) {
					s->streams.erase(wi.stream_id);
					s->push_event_locked({HYBRID_EVT_JOB_ERROR, wi.stream_id, HYBRID_ERR_CODE_MALFORMED, {}});
					break;
				}
				Session::Event ev;
				ev.kind = HYBRID_EVT_JOB_REPLY;
				ev.id = wi.stream_id;
				ev.aux = total;
				ev.payload.assign(rsp_body.begin() + 8, rsp_body.begin() + 40);
				s->streams.erase(wi.stream_id);
				s->push_event_locked(std::move(ev));
				break;
			}
			if (has_module_rc != 1 || rsp_body.size() < 45) {
				s->streams.erase(wi.stream_id);
				s->push_event_locked({HYBRID_EVT_JOB_ERROR, wi.stream_id, HYBRID_ERR_CODE_MALFORMED, {}});
				break;
			}
			int32_t mod_rc = static_cast<int32_t>(rd_u32_be(rsp_body.data() + 41));
			if (mod_rc < 0) {
				if (rsp_body.size() != 45) {
					s->streams.erase(wi.stream_id);
					s->push_event_locked({HYBRID_EVT_JOB_ERROR, wi.stream_id, HYBRID_ERR_CODE_MALFORMED, {}});
					break;
				}
				s->streams.erase(wi.stream_id);
				s->push_event_locked({HYBRID_EVT_JOB_ERROR, wi.stream_id, HYBRID_ERR_CODE_INTERNAL, {}});
				break;
			}
			uint32_t resp_len = static_cast<uint32_t>(mod_rc);
			if (resp_len > 65536u || rsp_body.size() - 45u != resp_len) {
				s->streams.erase(wi.stream_id);
				s->push_event_locked({HYBRID_EVT_JOB_ERROR, wi.stream_id, HYBRID_ERR_CODE_OVERFLOW, {}});
				break;
			}
			Session::Event ev;
			ev.kind = HYBRID_EVT_JOB_REPLY;
			ev.id = wi.stream_id;
			ev.aux = total;
			ev.payload.assign(rsp_body.begin() + 45, rsp_body.end());
			s->streams.erase(wi.stream_id);
			s->push_event_locked(std::move(ev));
			break;
		}
		case Session::JobKind::StreamCancel: {
			s->purge_stream_events_locked(wi.stream_id);
			s->streams.erase(wi.stream_id);
			break;
		}
		case Session::JobKind::SurfaceOpen: {
			uint32_t err = 0u;
			if (rsp_body.size() != 12u ||
			    rd_u32_be(rsp_body.data()) != wi.surface_gen ||
			    rd_u32_be(rsp_body.data() + 4) != wi.surface_w ||
			    rd_u32_be(rsp_body.data() + 8) != wi.surface_h) {
				err = HYBRID_ERR_CODE_MALFORMED;
			}
			if (wi.surface_sync) {
				std::lock_guard<std::mutex> sy(wi.surface_sync->mu);
				wi.surface_sync->done = true;
				wi.surface_sync->err_code = err;
				wi.surface_sync->cv.notify_all();
			}
			break;
		}
		case Session::JobKind::SurfaceRender: {
			/* Worker published frame directly to SHM; nothing queued on event_queue. */
			break;
		}
		}
	}

	/* Graceful shutdown if not aborted/fatal, else immediate SIGKILL. */
	if (fatal_err == 0 && !s->cancel_inflight.load()) {
		auto dl = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
		std::atomic<bool> no_abort{false};
		send_frame_deadline(fd, HYBRID_WMSG_REQ_SHUTDOWN, nullptr, 0, dl, no_abort);
		kill_and_reap(false);
	} else {
		kill_and_reap(true);
	}

	std::vector<std::shared_ptr<Session::SurfaceOpenSync>> aborted_opens;
	{
		std::lock_guard<std::mutex> sl(s->mu);
		while (!s->control_queue.empty()) {
			Session::WorkItem wi = std::move(s->control_queue.front());
			s->control_queue.pop_front();
			if (wi.surface_fd >= 0) { ::close(wi.surface_fd); wi.surface_fd = -1; }
			if (wi.surface_sync) aborted_opens.push_back(std::move(wi.surface_sync));
		}
		while (!s->work_queue.empty()) {
			Session::WorkItem wi = std::move(s->work_queue.front());
			s->work_queue.pop_front();
			if (wi.surface_fd >= 0) { ::close(wi.surface_fd); wi.surface_fd = -1; }
			if (wi.surface_sync) aborted_opens.push_back(std::move(wi.surface_sync));
			if (wi.req_id != 0 && wi.kind != Session::JobKind::SurfaceRender) {
				Session::Event ev;
				ev.kind = HYBRID_EVT_JOB_ERROR;
				ev.id = wi.req_id;
				ev.aux = fatal_err ? fatal_err : HYBRID_ERR_CODE_CANCELLED;
				s->finalize_dedup_locked(wi.req_id, ev);
				s->push_event_locked(std::move(ev));
			}
		}
		s->state = fatal_err ? Session::State::Failed : Session::State::Closed;
		s->emit_closed_once_locked(fatal_err);
	}
	for (auto &sync : aborted_opens) {
		std::lock_guard<std::mutex> sy(sync->mu);
		if (!sync->done) {
			sync->done = true;
			sync->err_code = fatal_err ? fatal_err : HYBRID_ERR_CODE_CANCELLED;
		}
		sync->cv.notify_all();
	}
#endif
}

/* ---- HybridBrokerBackend methods ---- */
HybridBrokerReply HybridBroker::open_begin(uint32_t boot_epoch, const uint8_t manifest[220],
                                           uint32_t pef_len, uint32_t payload_len) {
	if (approval_store_.is_effective_kill_switch_active()) {
		return make_err(HYBRID_ERR_DISABLED);
	}

	HybridParsedManifest parsed;
	uint32_t m_rc = parse_manifest_02(manifest, parsed);
	if (m_rc != NS_HYBRID_REPLY_OK_BASE) {
		return make_err(m_rc);
	}
	if (parsed.pef_length != pef_len || parsed.payload_length != payload_len) {
		return make_err(HYBRID_ERR_MALFORMED);
	}
	if (pef_len > kHybridMaxPefBytes || payload_len > max_upload_bytes_) {
		return make_err(HYBRID_ERR_QUOTA_EXCEEDED, payload_len, max_upload_bytes_);
	}

	uint64_t expected_total = static_cast<uint64_t>(parsed.payload_offset) +
	                          static_cast<uint64_t>(parsed.payload_length);
	if (expected_total > 0x7FFFFFFFull) {
		return make_err(HYBRID_ERR_OVERFLOW);
	}
	/* Intentionally check payload_len against max_upload_bytes_ separately from
	 * pef_len (bounded by kHybridMaxPefBytes above) so a 128 MiB stress .wasm
	 * plus its Classic PEF container is accepted when max_upload_bytes_ == 128 MiB. */

	std::lock_guard<std::mutex> lock(mu_);
	if (boot_epoch != current_boot_epoch_) {
		return make_err(HYBRID_ERR_STALE_EPOCH, current_boot_epoch_);
	}

	/* Reclaim any Closed/Failed slot whose events are drained? No: explicit close or Failed-slot reuse. */
	int free_idx = -1;
	for (int i = 0; i < static_cast<int>(NS_HYBRID_S1_MAX_SESSIONS); ++i) {
		if (!slots_[i]) {
			free_idx = i;
			break;
		}
		std::lock_guard<std::mutex> sl(slots_[i]->mu);
		if (slots_[i]->state == Session::State::Closed) {
			free_idx = i;
			break;
		}
	}
	if (free_idx < 0) return make_err(HYBRID_ERR_BUSY);

	auto s = std::make_shared<Session>();
	s->session_id = static_cast<uint32_t>(free_idx + 1);
	s->session_gen = next_session_gen_++;
	if (next_session_gen_ == 0) next_session_gen_ = 1;
	s->boot_epoch = current_boot_epoch_;
	s->state = Session::State::Uploading;
	s->manifest = parsed;
	s->pef_written = 0;
	s->payload_written = 0;
	s->pef_buf.reserve(parsed.pef_length);
	s->payload_buf.reserve(parsed.payload_length);
	slots_[free_idx] = s;

	HybridBrokerReply r;
	r.d0 = NS_HYBRID_REPLY_OK_BASE;
	r.d1 = s->session_id;
	r.d2 = s->session_gen;
	r.d3 = NS_HYBRID_MAX_CHUNK_BYTES;
	return r;
}

HybridBrokerReply HybridBroker::open_chunk(uint32_t boot_epoch, uint32_t session_id,
                                           uint32_t session_gen, uint16_t flags, uint32_t offset,
                                           const uint8_t *data, uint32_t len) {
	std::shared_ptr<Session> s;
	{
		std::lock_guard<std::mutex> lock(mu_);
		if (boot_epoch != current_boot_epoch_) return make_err(HYBRID_ERR_STALE_EPOCH);
		s = find_session_locked(session_id, session_gen);
	}
	if (!s) return make_err(HYBRID_ERR_STALE_SESSION);
	if ((flags & ~1u) != 0 || (len > 0 && !data) || len > NS_HYBRID_MAX_CHUNK_BYTES) {
		return make_err(HYBRID_ERR_MALFORMED);
	}

	std::lock_guard<std::mutex> sl(s->mu);
	if (s->state != Session::State::Uploading) return make_err(HYBRID_ERR_STALE_SESSION);

	/* flags == 0: PEF container bytes (0..pef_length); flags == 1: Wasm payload bytes (0..payload_length). */
	const bool is_payload = (flags & 1u) != 0;
	std::vector<uint8_t> &dst = is_payload ? s->payload_buf : s->pef_buf;
	uint32_t &written = is_payload ? s->payload_written : s->pef_written;
	const uint32_t limit = is_payload ? s->manifest.payload_length : s->manifest.pef_length;

	if (offset != written) return make_err(HYBRID_ERR_MALFORMED);
	if (len > limit - written) return make_err(HYBRID_ERR_OVERFLOW);

	if (len > 0) {
		dst.insert(dst.end(), data, data + len);
		written += len;
	}

	HybridBrokerReply r;
	r.d0 = NS_HYBRID_REPLY_OK_BASE;
	r.d1 = written;
	r.d2 = limit - written;
	return r;
}

HybridBrokerReply HybridBroker::open_commit(uint32_t boot_epoch, uint32_t session_id,
                                            uint32_t session_gen) {
	std::shared_ptr<Session> s;
	{
		std::lock_guard<std::mutex> lock(mu_);
		if (boot_epoch != current_boot_epoch_) return make_err(HYBRID_ERR_STALE_EPOCH);
		s = find_session_locked(session_id, session_gen);
	}
	if (!s) return make_err(HYBRID_ERR_STALE_SESSION);

	std::vector<uint8_t> wasm_bytes;
	uint32_t reject_err = 0;

	{
		std::lock_guard<std::mutex> sl(s->mu);
		if (s->state != Session::State::Uploading) return make_err(HYBRID_ERR_STALE_SESSION);
		if (s->pef_written != s->manifest.pef_length ||
		    s->payload_written != s->manifest.payload_length) {
			s->streams.clear();
		s->state = Session::State::Closed;
			std::vector<uint8_t>().swap(s->pef_buf);
			std::vector<uint8_t>().swap(s->payload_buf);
			return make_err(HYBRID_ERR_MALFORMED);
		}

		/* Kill-switch check before hashing or spawning (covers live JSON reload). */
		if (approval_store_.is_effective_kill_switch_active()) {
			s->streams.clear();
			s->state = Session::State::Closed;
			std::vector<uint8_t>().swap(s->pef_buf);
			std::vector<uint8_t>().swap(s->payload_buf);
			return make_err(HYBRID_ERR_DISABLED);
		}

		const uint32_t wasm_len = (s->manifest.sig_length == 0)
		    ? s->manifest.payload_length
		    : (s->manifest.sig_offset - s->manifest.payload_offset);

		/* Verify PEF SHA-256 and Wasm payload SHA-256 BEFORE signature/approval lookup. */
		uint8_t pef_sha[32] = {};
		uint8_t pay_sha[32] = {};
		sha256_bytes(s->pef_buf.data(), s->manifest.pef_length, pef_sha);
		sha256_bytes(s->payload_buf.data(), wasm_len, pay_sha);
		if (std::memcmp(pef_sha, s->manifest.pef_sha256, 32) != 0 ||
		    std::memcmp(pay_sha, s->manifest.payload_sha256, 32) != 0) {
			s->streams.clear();
			s->state = Session::State::Closed;
			std::vector<uint8_t>().swap(s->pef_buf);
			std::vector<uint8_t>().swap(s->payload_buf);
			return make_err(HYBRID_ERR_MALFORMED);
		}

		/* Reconstruct canonical manifest[0..212] from parsed fields (using wasm_len at
		 * payload_length so SHSG v1 signing is non-circular and digest matches unsigned). */
		uint8_t m212[NS_HYBRID_MANIFEST_DIGEST_LEN] = {};
		std::memcpy(m212 + NS_HYBRID_MAN_OFF_MAGIC, NS_HYBRID_MANIFEST_MAGIC, 4);
		wr_u16_be(m212 + NS_HYBRID_MAN_OFF_FORMAT_MAJOR, s->manifest.format_major);
		wr_u16_be(m212 + NS_HYBRID_MAN_OFF_FORMAT_MINOR, s->manifest.format_minor);
		wr_u16_be(m212 + NS_HYBRID_MAN_OFF_HEADER_LEN, s->manifest.header_len);
		wr_u16_be(m212 + NS_HYBRID_MAN_OFF_FLAGS, s->manifest.flags);
		wr_u16_be(m212 + NS_HYBRID_MAN_OFF_REQ_FEATURES, s->manifest.required_features);
		wr_u16_be(m212 + NS_HYBRID_MAN_OFF_OPT_FEATURES, s->manifest.optional_features);
		wr_u16_be(m212 + NS_HYBRID_MAN_OFF_MIN_SDK_MAJ, s->manifest.min_sdk_major);
		wr_u16_be(m212 + NS_HYBRID_MAN_OFF_MIN_SDK_MIN, s->manifest.min_sdk_minor);
		wr_u16_be(m212 + NS_HYBRID_MAN_OFF_MIN_RT_MAJ, s->manifest.min_rt_major);
		wr_u16_be(m212 + NS_HYBRID_MAN_OFF_MIN_RT_MIN, s->manifest.min_rt_minor);
		wr_u16_be(m212 + NS_HYBRID_MAN_OFF_MOD_ABI_MAJ, s->manifest.mod_abi_major);
		wr_u16_be(m212 + NS_HYBRID_MAN_OFF_MOD_ABI_MIN, s->manifest.mod_abi_minor);
		wr_u32_be(m212 + NS_HYBRID_MAN_OFF_PEF_OFFSET, s->manifest.pef_offset);
		wr_u32_be(m212 + NS_HYBRID_MAN_OFF_PEF_LENGTH, s->manifest.pef_length);
		wr_u32_be(m212 + NS_HYBRID_MAN_OFF_PAYLOAD_OFFSET, s->manifest.payload_offset);
		wr_u32_be(m212 + NS_HYBRID_MAN_OFF_PAYLOAD_LENGTH, wasm_len);
		wr_u32_be(m212 + NS_HYBRID_MAN_OFF_REQ_MEM_MIB, s->manifest.requested_mem_mib);
		wr_u32_be(m212 + NS_HYBRID_MAN_OFF_REQ_TIMEOUT_MS, s->manifest.requested_timeout_ms);
		std::memcpy(m212 + NS_HYBRID_MAN_OFF_PEF_SHA256, pef_sha, 32);
		std::memcpy(m212 + NS_HYBRID_MAN_OFF_PAYLOAD_SHA256, pay_sha, 32);
		std::memcpy(m212 + NS_HYBRID_MAN_OFF_PACKAGE_ID, s->manifest.package_id.data(),
		            s->manifest.package_id.size());
		std::memcpy(m212 + NS_HYBRID_MAN_OFF_APP_VERSION, s->manifest.app_version.data(),
		            s->manifest.app_version.size());

		uint8_t canonical[32] = {};
		compute_canonical_digest(m212, pef_sha, pay_sha, canonical);
		std::string digest_hex = hex_encode(canonical, 32);

		/* Optional SHSG v1 signature block: validate structure and ECDSA P-256 signature. */
		bool has_valid_sig = false;
		std::string sig_pub_id;
		std::string sig_pubkey_sha256_hex;
		if (s->manifest.sig_length > 0) {
			HybridParsedSignature parsed_sig;
			uint32_t s_rc = parse_shsg_v1(
			    s->payload_buf.data() + wasm_len, s->manifest.sig_length, parsed_sig);
			if (s_rc != NS_HYBRID_REPLY_OK_BASE) {
				s->streams.clear();
				s->state = Session::State::Closed;
				std::vector<uint8_t>().swap(s->pef_buf);
				std::vector<uint8_t>().swap(s->payload_buf);
				return make_err(HYBRID_ERR_MALFORMED);
			}
			if (!verify_shsg_v1_signature(parsed_sig, canonical, &sig_pubkey_sha256_hex)) {
				s->streams.clear();
				s->state = Session::State::Closed;
				std::vector<uint8_t>().swap(s->pef_buf);
				std::vector<uint8_t>().swap(s->payload_buf);
				return make_err(HYBRID_ERR_UNAPPROVED);
			}
			has_valid_sig = true;
			sig_pub_id = std::move(parsed_sig.publisher_id);
		}

		const uint16_t eff_feats = static_cast<uint16_t>(
		    s->manifest.required_features | s->manifest.optional_features);
		bool wants_tiles = (eff_feats & NS_HYBRID_MANIFEST_OPT_TILES) != 0;
		bool wants_streams = (eff_feats & HYBRID_FEAT_STREAMS) != 0;
		bool wants_surface = (eff_feats & NS_HYBRID_FEAT_SURFACE) != 0;
		HybridApprovalDecision dec = approval_store_.evaluate_package(
		    digest_hex, s->manifest.package_id, has_valid_sig, sig_pub_id, sig_pubkey_sha256_hex);
		switch (dec.state) {
		case HybridApprovalLookupState::KillSwitchActive:
			reject_err = HYBRID_ERR_DISABLED;
			break;
		case HybridApprovalLookupState::Revoked:
			reject_err = HYBRID_ERR_REVOKED;
			break;
		case HybridApprovalLookupState::Pending:
			reject_err = HYBRID_ERR_PENDING_APPROVAL;
			emit_pending_approval_if_due(
			    digest_hex, s->manifest.package_id, has_valid_sig,
			    sig_pub_id, sig_pubkey_sha256_hex,
			    s->manifest.requested_mem_mib, wants_tiles);
			break;
		case HybridApprovalLookupState::NotFound:
			reject_err = HYBRID_ERR_UNAPPROVED;
			emit_pending_approval_if_due(
			    digest_hex, s->manifest.package_id, has_valid_sig,
			    sig_pub_id, sig_pubkey_sha256_hex,
			    s->manifest.requested_mem_mib, wants_tiles);
			break;
		case HybridApprovalLookupState::StoreError:
			reject_err = HYBRID_ERR_UNAPPROVED;
			break;
		case HybridApprovalLookupState::Approved: {
			if (wants_tiles && !dec.allow_tiles) {
				reject_err = HYBRID_ERR_QUOTA_EXCEEDED;
				break;
			}
			s->allow_tiles = wants_tiles;
			s->allow_streams = wants_streams;
			s->allow_surface = wants_surface;
			s->effective_mem_mib = std::min(s->manifest.requested_mem_mib, dec.max_mem_mib);
			s->effective_timeout_ms = std::min(s->manifest.requested_timeout_ms, dec.max_timeout_ms);
			break;
		}
		}

		if (reject_err != 0) {
			s->streams.clear();
			s->state = Session::State::Closed;
			std::vector<uint8_t>().swap(s->pef_buf);
			std::vector<uint8_t>().swap(s->payload_buf);
			return make_err(reject_err);
		}

		std::vector<uint8_t>().swap(s->pef_buf);
		wasm_bytes.assign(s->payload_buf.begin(), s->payload_buf.begin() + wasm_len);
		std::vector<uint8_t>().swap(s->payload_buf);
		s->state = Session::State::Opening;
		s->thread_started = true;
		s->worker_thread = std::thread(&HybridBroker::run_session_worker, this, s,
		                               std::move(wasm_bytes));
	}

	HybridBrokerReply r;
	r.d0 = NS_HYBRID_REPLY_OK_BASE;
	r.d1 = s->session_id;
	r.d2 = s->session_gen;
	return r;
}

HybridBrokerReply HybridBroker::submit(uint32_t boot_epoch, uint32_t session_id,
                                       uint32_t session_gen, uint32_t req_id, uint32_t doc_handle,
                                       uint32_t expected_rev, uint32_t app_op,
                                       const uint8_t *req_data, uint32_t req_len) {
	std::shared_ptr<Session> s;
	{
		std::lock_guard<std::mutex> lock(mu_);
		if (boot_epoch != current_boot_epoch_) return make_err(HYBRID_ERR_STALE_EPOCH);
		s = find_session_locked(session_id, session_gen);
	}
	if (!s) return make_err(HYBRID_ERR_STALE_SESSION);
	if (req_id == 0 || (req_len > 0 && !req_data) || req_len > kHybridMaxDispatchBytes) {
		return make_err(HYBRID_ERR_MALFORMED);
	}

	uint8_t hdr_fp[16];
	wr_u32_be(hdr_fp, doc_handle);
	wr_u32_be(hdr_fp + 4, expected_rev);
	wr_u32_be(hdr_fp + 8, app_op);
	wr_u32_be(hdr_fp + 12, req_len);
	uint8_t fp[32] = {};
	sha256_digest_concat(hdr_fp, sizeof(hdr_fp), req_data, req_len, nullptr, 0, fp);

	std::lock_guard<std::mutex> sl(s->mu);
	if (s->state != Session::State::Ready) {
		return make_err(s->state == Session::State::Opening ? HYBRID_ERR_BUSY : HYBRID_ERR_STALE_SESSION);
	}

	if (auto *existing = s->find_dedup_locked(req_id)) {
		if (std::memcmp(existing->fingerprint, fp, 32) != 0) {
			return make_err(HYBRID_ERR_MALFORMED);
		}
		if (existing->finalized) {
			if (!s->try_push_replay_event_locked(existing->recorded_evt)) {
				return make_err(HYBRID_ERR_BUSY);
			}
			return {NS_HYBRID_REPLY_OK_BASE, req_id, 1u, existing->recorded_evt.kind, {}};
		}
		return {NS_HYBRID_REPLY_OK_BASE, req_id, 1u, 0u, {}};
	}

	if (expected_rev != 0) {
		auto rit = s->doc_revs.find(doc_handle);
		uint32_t cur_rev = rit != s->doc_revs.end() ? rit->second : 0u;
		if (expected_rev != cur_rev) return make_err(HYBRID_ERR_STALE_REV, cur_rev);
	}

	if (s->doc_revs.find(doc_handle) == s->doc_revs.end() &&
	    s->doc_revs.size() >= kHybridMaxDocRevs) {
		return make_err(HYBRID_ERR_BUSY);
	}
	if (s->work_queue.size() >= NS_HYBRID_S1_MAX_QUEUE_DEPTH ||
	    s->event_queue.size() + s->work_queue.size() >= kHybridMaxEventQueueDepth ||
	    s->event_queue_bytes >= kHybridMaxEventQueueBytes) {
		return make_err(HYBRID_ERR_BUSY);
	}

	Session::WorkItem wi;
	wi.kind = Session::JobKind::Dispatch;
	wi.req_id = req_id;
	wi.doc_handle = doc_handle;
	wi.expected_rev = expected_rev;
	wi.app_op = app_op;
	if (req_len > 0) wi.data.assign(req_data, req_data + req_len);
	s->record_dedup_start_locked(req_id, fp);
	s->work_queue.push_back(std::move(wi));
	uint32_t depth = static_cast<uint32_t>(s->work_queue.size());
	s->cv.notify_one();

	return {NS_HYBRID_REPLY_OK_BASE, req_id, 0u, depth, {}};
}

HybridBrokerReply HybridBroker::render_tile(uint32_t boot_epoch, uint32_t session_id,
                                            uint32_t session_gen, uint32_t viewport_gen,
                                            uint32_t req_id, uint32_t doc_handle,
                                            int32_t x, int32_t y, uint16_t w, uint16_t h) {
	std::shared_ptr<Session> s;
	{
		std::lock_guard<std::mutex> lock(mu_);
		if (boot_epoch != current_boot_epoch_) return make_err(HYBRID_ERR_STALE_EPOCH);
		s = find_session_locked(session_id, session_gen);
	}
	if (!s) return make_err(HYBRID_ERR_STALE_SESSION);
	if (w == 0 || h == 0 || w > kHybridMaxTileDim || h > kHybridMaxTileDim) {
		return make_err(HYBRID_ERR_MALFORMED);
	}

	std::lock_guard<std::mutex> sl(s->mu);
	if (s->state != Session::State::Ready) return make_err(HYBRID_ERR_STALE_SESSION);
	if (!s->allow_tiles) return make_err(HYBRID_ERR_UNAPPROVED);
	if (s->viewport_gen == 0 || viewport_gen != s->viewport_gen) {
		return make_err(HYBRID_ERR_STALE_SESSION);
	}
	if (s->viewport_max_inflight > 0 && s->tile_inflight >= s->viewport_max_inflight) {
		return make_err(HYBRID_ERR_BUSY);
	}
	if (s->work_queue.size() >= NS_HYBRID_S1_MAX_QUEUE_DEPTH ||
	    s->event_queue.size() + s->work_queue.size() >= kHybridMaxEventQueueDepth ||
	    s->event_queue_bytes >= kHybridMaxEventQueueBytes) {
		return make_err(HYBRID_ERR_BUSY);
	}

	++s->tile_inflight;
	Session::WorkItem wi;
	wi.kind = Session::JobKind::RenderTile;
	wi.req_id = req_id;
	wi.doc_handle = doc_handle;
	wi.viewport_gen = viewport_gen;
	wi.tile_x = x;
	wi.tile_y = y;
	wi.tile_w = w;
	wi.tile_h = h;
	s->work_queue.push_back(std::move(wi));
	s->cv.notify_one();
	return {NS_HYBRID_REPLY_OK_BASE, req_id, viewport_gen, 0u, {}};
}

HybridBrokerReply HybridBroker::poll(uint32_t boot_epoch, uint32_t session_id,
                                     uint32_t session_gen, uint32_t out_cap) {
	std::shared_ptr<Session> s;
	{
		std::lock_guard<std::mutex> lock(mu_);
		if (boot_epoch != current_boot_epoch_) return make_err(HYBRID_ERR_STALE_EPOCH);
		s = find_session_locked(session_id, session_gen);
	}
	if (!s) return make_err(HYBRID_ERR_STALE_SESSION);
	if (out_cap > kHybridMaxPollOutCap) return make_err(HYBRID_ERR_MALFORMED);

	std::lock_guard<std::mutex> sl(s->mu);
	if (s->event_queue.empty()) {
		uint32_t st_code = 0;
		if (s->state == Session::State::Ready) st_code = 1;
		else if (s->state == Session::State::Closed || s->state == Session::State::Failed) st_code = 2;
		return make_err(HYBRID_ERR_NO_DATA, st_code,
		                static_cast<uint32_t>(s->work_queue.size()), 0u);
	}
	const Session::Event &front = s->event_queue.front();
	if (front.payload.size() > out_cap) {
		return make_err(HYBRID_ERR_OVERFLOW, static_cast<uint32_t>(front.payload.size()));
	}
	Session::Event ev = std::move(s->event_queue.front());
	s->event_queue.pop_front();
	s->event_queue_bytes -= std::min(s->event_queue_bytes, ev.payload.size());
	if (ev.kind == HYBRID_EVT_STREAM_CHUNK) {
		auto sit = s->streams.find(ev.id);
		if (sit != s->streams.end() && sit->second.is_download && !sit->second.cancelled) {
			sit->second.delivered += static_cast<uint32_t>(ev.payload.size());
			++sit->second.polled_unacked;
		}
	}

	HybridBrokerReply r;
	r.d0 = ev.kind;
	r.d1 = ev.id;
	r.d2 = ev.aux;
	r.d3 = static_cast<uint32_t>(ev.payload.size());
	r.guest_write_bytes = std::move(ev.payload);
	return r;
}

HybridBrokerReply HybridBroker::stream_begin(uint32_t boot_epoch, uint32_t session_id,
                                             uint32_t session_gen, uint16_t flags,
                                             uint32_t doc_handle, uint32_t kind,
                                             uint32_t total_bytes, const uint8_t *meta,
                                             uint32_t meta_len) {
	std::shared_ptr<Session> s;
	{
		std::lock_guard<std::mutex> lock(mu_);
		if (boot_epoch != current_boot_epoch_) return make_err(HYBRID_ERR_STALE_EPOCH);
		s = find_session_locked(session_id, session_gen);
	}
	if (!s) return make_err(HYBRID_ERR_STALE_SESSION);
	if ((flags & ~NS_HYBRID_FLAG_STREAM_DOWNLOAD) != 0 ||
	    (meta_len > 0 && !meta) || meta_len > kHybridMaxStreamMetaBytes) {
		return make_err(HYBRID_ERR_MALFORMED);
	}
	const bool is_download = (flags & NS_HYBRID_FLAG_STREAM_DOWNLOAD) != 0;
	if (is_download) {
		if (total_bytes != 0) return make_err(HYBRID_ERR_MALFORMED);
	} else {
		if (total_bytes > max_upload_bytes_) {
			return make_err(HYBRID_ERR_QUOTA_EXCEEDED, total_bytes, max_upload_bytes_);
		}
	}

	std::lock_guard<std::mutex> sl(s->mu);
	if (s->state != Session::State::Ready) return make_err(HYBRID_ERR_STALE_SESSION);
	if (is_download && !s->allow_streams) return make_err(HYBRID_ERR_UNAPPROVED);
	if (s->streams.size() >= NS_HYBRID_S1_MAX_STREAMS ||
	    s->work_queue.size() >= NS_HYBRID_S1_MAX_QUEUE_DEPTH ||
	    s->event_queue.size() + s->work_queue.size() >= kHybridMaxEventQueueDepth ||
	    s->event_queue_bytes >= kHybridMaxEventQueueBytes) {
		return make_err(HYBRID_ERR_BUSY);
	}

	uint32_t sid = s->next_stream_id++;
	Session::BrokerStream bs;
	bs.stream_id = sid;
	bs.is_download = is_download;
	bs.doc_handle = doc_handle;
	bs.total_bytes = total_bytes;
	bs.credit = NS_HYBRID_S1_INITIAL_CREDITS;
	s->streams.emplace(sid, bs);

	Session::WorkItem wi;
	wi.kind = Session::JobKind::StreamBegin;
	wi.stream_id = sid;
	wi.flags = flags;
	wi.doc_handle = doc_handle;
	wi.stream_kind = kind;
	wi.stream_total = total_bytes;
	if (meta_len > 0) wi.data.assign(meta, meta + meta_len);
	s->work_queue.push_back(std::move(wi));
	s->cv.notify_one();

	return {NS_HYBRID_REPLY_OK_BASE, sid, NS_HYBRID_S1_INITIAL_CREDITS,
	        NS_HYBRID_MAX_CHUNK_BYTES, {}};
}

HybridBrokerReply HybridBroker::stream_chunk(uint32_t boot_epoch, uint32_t session_id,
                                             uint32_t session_gen, uint16_t flags,
                                             uint32_t stream_id, uint32_t seq,
                                             const uint8_t *data, uint32_t len) {
	std::shared_ptr<Session> s;
	{
		std::lock_guard<std::mutex> lock(mu_);
		if (boot_epoch != current_boot_epoch_) return make_err(HYBRID_ERR_STALE_EPOCH);
		s = find_session_locked(session_id, session_gen);
	}
	if (!s) return make_err(HYBRID_ERR_STALE_SESSION);
	if ((flags & ~NS_HYBRID_FLAG_STREAM_DOWNLOAD) != 0) {
		return make_err(HYBRID_ERR_MALFORMED);
	}
	const bool is_download = (flags & NS_HYBRID_FLAG_STREAM_DOWNLOAD) != 0;
	if (is_download) {
		if (data != nullptr || len != 0) return make_err(HYBRID_ERR_MALFORMED);
	} else {
		if ((len > 0 && !data) || len > NS_HYBRID_MAX_CHUNK_BYTES) {
			return make_err(HYBRID_ERR_MALFORMED);
		}
	}

	std::lock_guard<std::mutex> sl(s->mu);
	if (s->state != Session::State::Ready) return make_err(HYBRID_ERR_STALE_SESSION);
	auto sit = s->streams.find(stream_id);
	if (sit == s->streams.end() || sit->second.cancelled || sit->second.commit_sent) {
		return make_err(HYBRID_ERR_MALFORMED);
	}
	Session::BrokerStream &bs = sit->second;
	if (is_download) {
		if (!bs.is_download || !bs.ready) return make_err(HYBRID_ERR_MALFORMED);
		const uint32_t grant = seq;
		if (grant == 0 || grant > NS_HYBRID_S1_INITIAL_CREDITS) {
			return make_err(HYBRID_ERR_MALFORMED);
		}
		if (grant > bs.polled_unacked) {
			return make_err(HYBRID_ERR_BUSY);
		}
		const uint64_t rem_bytes = bs.total_bytes >= bs.requested
		    ? static_cast<uint64_t>(bs.total_bytes - bs.requested)
		    : 0ull;
		const uint64_t rem_chunks =
		    (rem_bytes + NS_HYBRID_MAX_CHUNK_BYTES - 1ull) / NS_HYBRID_MAX_CHUNK_BYTES;
		const uint32_t need_reads = static_cast<uint32_t>(
		    std::min<uint64_t>(rem_chunks, grant));
		if (s->work_queue.size() + need_reads > NS_HYBRID_S1_MAX_QUEUE_DEPTH ||
		    s->event_queue.size() >= kHybridMaxEventQueueDepth ||
		    s->event_queue_bytes >= kHybridMaxEventQueueBytes) {
			return make_err(HYBRID_ERR_BUSY);
		}
		bs.polled_unacked -= grant;
		bs.outstanding -= grant;
		s->schedule_download_reads_locked(bs);
		s->cv.notify_one();
		const uint32_t credits_avail = bs.outstanding < NS_HYBRID_S1_INITIAL_CREDITS
		    ? (NS_HYBRID_S1_INITIAL_CREDITS - bs.outstanding)
		    : 0u;
		return {NS_HYBRID_REPLY_OK_BASE, stream_id, credits_avail, bs.delivered, {}};
	}

	if (bs.is_download) return make_err(HYBRID_ERR_MALFORMED);
	if (seq != bs.next_seq) return make_err(HYBRID_ERR_MALFORMED);
	if (len > bs.total_bytes - bs.received) return make_err(HYBRID_ERR_OVERFLOW);
	if (bs.credit == 0 || s->work_queue.size() >= NS_HYBRID_S1_MAX_QUEUE_DEPTH ||
	    s->event_queue.size() >= kHybridMaxEventQueueDepth ||
	    s->event_queue_bytes >= kHybridMaxEventQueueBytes) {
		return make_err(HYBRID_ERR_BUSY);
	}

	--bs.credit;
	++bs.next_seq;
	bs.received += len;

	Session::WorkItem wi;
	wi.kind = Session::JobKind::StreamChunk;
	wi.stream_id = stream_id;
	wi.stream_seq = seq;
	wi.expected_stream_received = bs.received;
	if (len > 0) wi.data.assign(data, data + len);
	s->work_queue.push_back(std::move(wi));
	s->cv.notify_one();

	return {NS_HYBRID_REPLY_OK_BASE, stream_id, bs.credit, bs.received, {}};
}

HybridBrokerReply HybridBroker::stream_commit(uint32_t boot_epoch, uint32_t session_id,
                                              uint32_t session_gen, uint16_t flags,
                                              uint32_t doc_handle, uint32_t stream_id,
                                              const uint8_t *sha256_32) {
	std::shared_ptr<Session> s;
	{
		std::lock_guard<std::mutex> lock(mu_);
		if (boot_epoch != current_boot_epoch_) return make_err(HYBRID_ERR_STALE_EPOCH);
		s = find_session_locked(session_id, session_gen);
	}
	if (!s) return make_err(HYBRID_ERR_STALE_SESSION);
	if ((flags & ~NS_HYBRID_FLAG_STREAM_DOWNLOAD) != 0) return make_err(HYBRID_ERR_MALFORMED);
	const bool is_download = (flags & NS_HYBRID_FLAG_STREAM_DOWNLOAD) != 0;

	std::lock_guard<std::mutex> sl(s->mu);
	if (s->state != Session::State::Ready) return make_err(HYBRID_ERR_STALE_SESSION);
	auto sit = s->streams.find(stream_id);
	if (sit == s->streams.end() || sit->second.cancelled || sit->second.commit_sent) {
		return make_err(HYBRID_ERR_MALFORMED);
	}
	Session::BrokerStream &bs = sit->second;
	if (bs.is_download != is_download) return make_err(HYBRID_ERR_MALFORMED);
	if (is_download) {
		if (!bs.ready || bs.delivered != bs.total_bytes) {
			return make_err(HYBRID_ERR_MALFORMED);
		}
		if (sha256_32 && std::memcmp(sha256_32, bs.sha256, 32) != 0) {
			/* Immediately release both broker and worker download state on mismatch. */
			bs.cancelled = true;
			s->purge_stream_events_locked(stream_id);
			Session::WorkItem cwi;
			cwi.kind = Session::JobKind::StreamCancel;
			cwi.stream_id = stream_id;
			s->control_queue.push_back(std::move(cwi));
			s->cv.notify_one();
			return make_err(HYBRID_ERR_MALFORMED);
		}
	} else {
		if (bs.received != bs.total_bytes) return make_err(HYBRID_ERR_MALFORMED);
	}
	if (s->work_queue.size() >= NS_HYBRID_S1_MAX_QUEUE_DEPTH ||
	    s->event_queue.size() >= kHybridMaxEventQueueDepth ||
	    s->event_queue_bytes >= kHybridMaxEventQueueBytes) {
		return make_err(HYBRID_ERR_BUSY);
	}

	bs.commit_sent = true;
	Session::WorkItem wi;
	wi.kind = Session::JobKind::StreamCommit;
	wi.stream_id = stream_id;
	wi.flags = flags;
	wi.doc_handle = doc_handle;
	if (sha256_32) {
		wi.has_sha = true;
		std::memcpy(wi.sha256, sha256_32, 32);
	}
	s->work_queue.push_back(std::move(wi));
	s->cv.notify_one();

	return {NS_HYBRID_REPLY_OK_BASE, stream_id, bs.total_bytes, 0u, {}};
}

HybridBrokerReply HybridBroker::viewport_open(uint32_t boot_epoch, uint32_t session_id,
                                              uint32_t session_gen, uint16_t w, uint16_t h,
                                              uint16_t tile_size, uint16_t max_inflight) {
	std::shared_ptr<Session> s;
	{
		std::lock_guard<std::mutex> lock(mu_);
		if (boot_epoch != current_boot_epoch_) return make_err(HYBRID_ERR_STALE_EPOCH);
		s = find_session_locked(session_id, session_gen);
	}
	if (!s) return make_err(HYBRID_ERR_STALE_SESSION);
	if (w == 0 || h == 0 || w > 4096 || h > 4096 ||
	    tile_size != NS_HYBRID_TILE_WIDTH ||
	    max_inflight == 0 || max_inflight > NS_HYBRID_TILE_MAX_IN_FLIGHT) {
		return make_err(HYBRID_ERR_MALFORMED);
	}

	std::lock_guard<std::mutex> sl(s->mu);
	if (s->state != Session::State::Ready) return make_err(HYBRID_ERR_STALE_SESSION);
	if (!s->allow_tiles) return make_err(HYBRID_ERR_UNAPPROVED);

	++s->viewport_gen;
	if (s->viewport_gen == 0) ++s->viewport_gen;
	s->viewport_w = w;
	s->viewport_h = h;
	s->viewport_tile_size = tile_size;
	s->viewport_max_inflight = max_inflight;
	s->tile_inflight = 0;
	s->unacked_tile_seqs.clear();
	/* Drop any already-queued TILE_FRAME events from prior viewport generations
	 * so poll() can never hand back a stale-generation frame after resize. */
	for (auto it = s->event_queue.begin(); it != s->event_queue.end(); ) {
		if (it->kind == HYBRID_EVT_TILE_FRAME && it->id != s->viewport_gen) {
			s->event_queue_bytes -= std::min(s->event_queue_bytes, it->payload.size());
			it = s->event_queue.erase(it);
		} else {
			++it;
		}
	}

	return {NS_HYBRID_REPLY_OK_BASE, s->viewport_gen, max_inflight, 0u, {}};
}

HybridBrokerReply HybridBroker::tile_ack(uint32_t boot_epoch, uint32_t session_id,
                                         uint32_t session_gen, uint32_t viewport_gen,
                                         uint32_t tile_seq) {
	std::shared_ptr<Session> s;
	{
		std::lock_guard<std::mutex> lock(mu_);
		if (boot_epoch != current_boot_epoch_) return make_err(HYBRID_ERR_STALE_EPOCH);
		s = find_session_locked(session_id, session_gen);
	}
	if (!s) return make_err(HYBRID_ERR_STALE_SESSION);

	std::lock_guard<std::mutex> sl(s->mu);
	if (s->state != Session::State::Ready) return make_err(HYBRID_ERR_STALE_SESSION);
	if (viewport_gen != s->viewport_gen || viewport_gen == 0) return make_err(HYBRID_ERR_STALE_SESSION);
	auto it = s->unacked_tile_seqs.find(tile_seq);
	if (it == s->unacked_tile_seqs.end()) {
		return make_err(HYBRID_ERR_MALFORMED);
	}
	s->unacked_tile_seqs.erase(it);
	if (s->tile_inflight > 0) --s->tile_inflight;
	const uint32_t credits_avail = (s->viewport_max_inflight > s->tile_inflight)
	    ? static_cast<uint32_t>(s->viewport_max_inflight - s->tile_inflight)
	    : 0u;
	return {NS_HYBRID_REPLY_OK_BASE, credits_avail, tile_seq, s->tile_inflight, {}};
}

HybridBrokerReply HybridBroker::cancel(uint32_t boot_epoch, uint32_t session_id,
                                       uint32_t session_gen, uint32_t target_req_id) {
	/* Reserved control path: succeeds even when work_queue is full (16/16). */
	std::shared_ptr<Session> s;
	{
		std::lock_guard<std::mutex> lock(mu_);
		if (boot_epoch != current_boot_epoch_) return make_err(HYBRID_ERR_STALE_EPOCH);
		s = find_session_locked(session_id, session_gen);
	}
	if (!s) return make_err(HYBRID_ERR_STALE_SESSION);

	std::lock_guard<std::mutex> sl(s->mu);
	uint32_t found = 0;

	/* 1. Remove pending job from work_queue if present. */
	for (auto it = s->work_queue.begin(); it != s->work_queue.end(); ) {
		if (it->req_id == target_req_id && target_req_id != 0) {
			if (it->kind == Session::JobKind::RenderTile &&
			    it->viewport_gen == s->viewport_gen &&
			    s->tile_inflight > 0) {
				--s->tile_inflight;
			}
			it = s->work_queue.erase(it);
			Session::Event ev{HYBRID_EVT_JOB_ERROR, target_req_id, HYBRID_ERR_CODE_CANCELLED, {}};
			s->finalize_dedup_locked(target_req_id, ev);
			s->push_event_locked(std::move(ev));
			found = 1;
		} else {
			++it;
		}
	}

	/* 2. Cancel matching stream via priority control queue (dedup repeated cancels). */
	auto sit = s->streams.find(target_req_id);
	if (sit != s->streams.end() && !sit->second.cancelled) {
		sit->second.cancelled = true;
		s->purge_stream_events_locked(target_req_id);
		for (auto it = s->work_queue.begin(); it != s->work_queue.end(); ) {
			if (it->stream_id == target_req_id && target_req_id != 0) {
				it = s->work_queue.erase(it);
			} else {
				++it;
			}
		}
		Session::WorkItem wi;
		wi.kind = Session::JobKind::StreamCancel;
		wi.stream_id = target_req_id;
		s->control_queue.push_back(std::move(wi));
		s->cv.notify_one();
		found = 1;
	}

	/* 3. Cancel in-flight worker execution (kills worker immediately if stuck). */
	if (target_req_id != 0 && !s->cancel_inflight.load() &&
	    (s->inflight_req_id == target_req_id || s->inflight_stream_id == target_req_id)) {
		s->cancel_inflight.store(true);
		std::lock_guard<std::mutex> rl(s->reap_mu);
		if (s->worker_pid > 0) ::kill(s->worker_pid, SIGKILL);
		found = 1;
	}

	return {NS_HYBRID_REPLY_OK_BASE, target_req_id, found, 0u, {}};
}

HybridBrokerReply HybridBroker::close_session(uint32_t boot_epoch, uint32_t session_id,
                                              uint32_t session_gen) {
	/* Reserved control path: succeeds even when work_queue is full (16/16). */
	std::shared_ptr<Session> s;
	{
		std::lock_guard<std::mutex> lock(mu_);
		if (boot_epoch != current_boot_epoch_) return make_err(HYBRID_ERR_STALE_EPOCH);
		s = find_session_locked(session_id, session_gen);
		if (!s) return make_err(HYBRID_ERR_STALE_SESSION);
		slots_[session_id - 1].reset();
	}
	teardown_session(s, true);
	return {NS_HYBRID_REPLY_OK_BASE, session_id, 0u, 0u, {}};
}

HybridBrokerReply HybridBroker::surface_open(uint32_t boot_epoch, uint32_t session_id,
                                             uint32_t session_gen, uint32_t width,
                                             uint32_t height) {
	std::shared_ptr<Session> s;
	{
		std::lock_guard<std::mutex> lock(mu_);
		if (boot_epoch != current_boot_epoch_) return make_err(HYBRID_ERR_STALE_EPOCH);
		s = find_session_locked(session_id, session_gen);
	}
	if (!s) return make_err(HYBRID_ERR_STALE_SESSION);

	if (width < NS_HYBRID_SURFACE_MIN_W) width = NS_HYBRID_SURFACE_MIN_W;
	if (width > NS_HYBRID_SURFACE_MAX_W) width = NS_HYBRID_SURFACE_MAX_W;
	if (height < NS_HYBRID_SURFACE_MIN_H) height = NS_HYBRID_SURFACE_MIN_H;
	if (height > NS_HYBRID_SURFACE_MAX_H) height = NS_HYBRID_SURFACE_MAX_H;

	uint32_t new_gen = 0u;
	uint32_t timeout_ms = 5000u;
	{
		std::lock_guard<std::mutex> sl(s->mu);
		if (s->state != Session::State::Ready) return make_err(HYBRID_ERR_STALE_SESSION);
		if (!s->allow_surface) return make_err(HYBRID_ERR_UNAPPROVED);
		new_gen = s->next_surface_gen++;
		if (s->next_surface_gen == 0u) s->next_surface_gen = 1u;
		timeout_ms = std::max<uint32_t>(1000u, std::min<uint32_t>(s->effective_timeout_ms, 5000u));
	}

	const uint32_t shm_seq = g_shm_name_seq.fetch_add(1u, std::memory_order_relaxed);
	char shm_name[32];
	std::snprintf(shm_name, sizeof(shm_name), "/sh%x-%x-%x",
	              static_cast<unsigned>(::getpid() & 0xFFFFu),
	              static_cast<unsigned>(shm_seq & 0xFFFFFu),
	              static_cast<unsigned>(new_gen & 0xFFFFu));

	int shm_fd = -1;
	void *shm_map = nullptr;
	size_t shm_size = 0u;
	if (!ns_shm_create_and_map(shm_name, NS_HYBRID_SHM_SURFACE_MAGIC,
	                           width, height, &shm_fd, &shm_map, &shm_size)) {
		return make_err(HYBRID_ERR_INTERNAL);
	}

	auto sync = std::make_shared<Session::SurfaceOpenSync>();
	{
		std::lock_guard<std::mutex> sl(s->mu);
		if (s->state != Session::State::Ready) {
			::close(shm_fd);
			::munmap(shm_map, shm_size);
			return make_err(HYBRID_ERR_STALE_SESSION);
		}
		Session::WorkItem wi;
		wi.kind = Session::JobKind::SurfaceOpen;
		wi.surface_gen = new_gen;
		wi.surface_w = width;
		wi.surface_h = height;
		wi.surface_shm_size = static_cast<uint32_t>(shm_size);
		wi.surface_fd = shm_fd;
		wi.surface_sync = sync;
		s->control_queue.push_back(std::move(wi));
		s->cv.notify_one();
	}

	uint32_t err_code = 0u;
	{
		std::unique_lock<std::mutex> sy(sync->mu);
		const bool finished = sync->cv.wait_for(
		    sy, std::chrono::milliseconds(timeout_ms), [&]() { return sync->done; });
		if (!finished) {
			sync->cancelled.store(true, std::memory_order_release);
			err_code = HYBRID_ERR_CODE_TIMEOUT;
		} else {
			err_code = sync->err_code;
		}
	}
	if (err_code != 0u) {
		::munmap(shm_map, shm_size);
		return make_err(NS_HYBRID_REPLY_ERR_BASE | err_code);
	}

	void *old_map = nullptr;
	size_t old_size = 0u;
	{
		std::lock_guard<std::mutex> sl(s->mu);
		if (s->state != Session::State::Ready) {
			::munmap(shm_map, shm_size);
			return make_err(HYBRID_ERR_STALE_SESSION);
		}
		s->surface_gen = new_gen;
		std::lock_guard<std::mutex> sf(s->surface_mu);
		old_map = s->shm_map;
		old_size = s->shm_size;
		s->shm_map = shm_map;
		s->shm_size = shm_size;
		s->shm_w = width;
		s->shm_h = height;
		s->shm_gen = new_gen;
	}
	if (old_map && old_size > 0u) {
		::munmap(old_map, old_size);
	}

	return {NS_HYBRID_REPLY_OK_BASE, new_gen, width, height, {}};
}

HybridBrokerReply HybridBroker::surface_render(uint32_t boot_epoch, uint32_t session_id,
                                               uint32_t session_gen, uint32_t surface_gen,
                                               uint32_t req_id, uint32_t doc_handle,
                                               int32_t arg0, int32_t arg1,
                                               uint32_t ts_ms) {
	std::shared_ptr<Session> s;
	{
		std::lock_guard<std::mutex> lock(mu_);
		if (boot_epoch != current_boot_epoch_) return make_err(HYBRID_ERR_STALE_EPOCH);
		s = find_session_locked(session_id, session_gen);
	}
	if (!s) return make_err(HYBRID_ERR_STALE_SESSION);

	std::lock_guard<std::mutex> sl(s->mu);
	if (s->state != Session::State::Ready) return make_err(HYBRID_ERR_STALE_SESSION);
	if (!s->allow_surface) return make_err(HYBRID_ERR_UNAPPROVED);
	if (s->surface_gen == 0u || surface_gen != s->surface_gen) {
		return make_err(HYBRID_ERR_STALE_SESSION);
	}

	/* Latest-frame coalescing: replace any pending SurfaceRender for the same
	 * surface_gen in place so 60+ Hz callers never build a queue backlog. */
	for (auto &wi : s->work_queue) {
		if (wi.kind == Session::JobKind::SurfaceRender && wi.surface_gen == surface_gen) {
			wi.req_id = req_id;
			wi.doc_handle = doc_handle;
			wi.surface_arg0 = arg0;
			wi.surface_arg1 = arg1;
			wi.surface_ts_ms = ts_ms;
			return {NS_HYBRID_REPLY_OK_BASE, req_id, surface_gen, 1u, {}};
		}
	}

	if (s->work_queue.size() >= NS_HYBRID_S1_MAX_QUEUE_DEPTH) {
		return make_err(HYBRID_ERR_BUSY);
	}
	Session::WorkItem wi;
	wi.kind = Session::JobKind::SurfaceRender;
	wi.req_id = req_id;
	wi.doc_handle = doc_handle;
	wi.surface_gen = surface_gen;
	wi.surface_arg0 = arg0;
	wi.surface_arg1 = arg1;
	wi.surface_ts_ms = ts_ms;
	s->work_queue.push_back(std::move(wi));
	s->cv.notify_one();
	return {NS_HYBRID_REPLY_OK_BASE, req_id, surface_gen, 0u, {}};
}

HybridBrokerReply HybridBroker::surface_acquire(uint32_t boot_epoch, uint32_t session_id,
                                                uint32_t session_gen, uint32_t surface_gen,
                                                uint32_t req_w, uint32_t req_h,
                                                uint32_t dst_rowbytes, uint32_t last_seq,
                                                const HostGuestChunk *chunks,
                                                size_t chunk_count) {
	/* Synchronous, zero-IPC fast path: never blocks on s->mu or worker thread. */
	std::shared_ptr<Session> s;
	{
		std::lock_guard<std::mutex> lock(mu_);
		if (boot_epoch != current_boot_epoch_) return make_err(HYBRID_ERR_STALE_EPOCH);
		s = find_session_locked(session_id, session_gen);
	}
	if (!s) return make_err(HYBRID_ERR_STALE_SESSION);

	std::lock_guard<std::mutex> sf(s->surface_mu);
	if (!s->shm_map || s->shm_gen == 0u || surface_gen != s->shm_gen) {
		return make_err(HYBRID_ERR_STALE_SESSION);
	}
	const auto *hdr = static_cast<const HostShmSurfaceHeader *>(s->shm_map);
	const uint32_t seq = __atomic_load_n(&hdr->seq, __ATOMIC_ACQUIRE);
	if (seq == 0u || seq == last_seq) {
		return {NS_HYBRID_REPLY_OK_BASE, seq, 0u, 0u, {}};
	}
	const uint32_t active_idx = __atomic_load_n(&hdr->active_idx, __ATOMIC_ACQUIRE);
	if (active_idx >= 2u) {
		return make_err(HYBRID_ERR_INTERNAL);
	}
	const uint32_t surf_w = s->shm_w;
	const uint32_t surf_h = s->shm_h;
	const uint32_t copy_w = std::min(surf_w, req_w);
	const uint32_t copy_h = std::min(surf_h, req_h);
	if (copy_w == 0u || copy_h == 0u) {
		return {NS_HYBRID_REPLY_OK_BASE, seq, 0u, 0u, {}};
	}
	if (static_cast<uint64_t>(dst_rowbytes) < static_cast<uint64_t>(copy_w) * 4ull) {
		return make_err(HYBRID_ERR_MALFORMED);
	}

	/* Use broker-private geometry (never trust worker-writable header stride fields). */
	const uint32_t src_rowbytes = surf_w * 4u;
	const size_t src_buf_bytes = static_cast<size_t>(src_rowbytes) * static_cast<size_t>(surf_h);
	const uint8_t *src = static_cast<const uint8_t *>(s->shm_map) +
	                     sizeof(HostShmSurfaceHeader) +
	                     static_cast<size_t>(active_idx) * src_buf_bytes;
	const HostShmScatterStatus st = ns_shm_scatter_rgba_to_beargb(
	    src, src_rowbytes, copy_w, copy_h, dst_rowbytes, chunks, chunk_count);
	if (st == HostShmScatterStatus::ForbiddenMem) {
		return make_err(HYBRID_ERR_FORBIDDEN_MEM);
	}
	if (st != HostShmScatterStatus::Ok) {
		return make_err(HYBRID_ERR_MALFORMED);
	}
	return {NS_HYBRID_REPLY_OK_BASE, seq, (copy_w << 16) | copy_h, 1u, {}};
}

HybridBrokerReply HybridBroker::get_last_error(uint32_t boot_epoch, uint32_t session_id,
                                               uint32_t session_gen,
                                               uint32_t out_cap) {
	std::shared_ptr<Session> s;
	{
		std::lock_guard<std::mutex> lock(mu_);
		if (boot_epoch != current_boot_epoch_) return make_err(HYBRID_ERR_STALE_EPOCH);
		s = find_session_locked(session_id, session_gen);
	}
	if (!s) return make_err(HYBRID_ERR_STALE_SESSION);

	const uint32_t clamped_cap = std::min<uint32_t>(out_cap, NS_HYBRID_DIAG_ERR_MAX_LEN);
	std::lock_guard<std::mutex> sl(s->mu);
	const size_t n = std::min<size_t>(s->last_err_msg.size(), clamped_cap);
	HybridBrokerReply r;
	r.d0 = NS_HYBRID_REPLY_OK_BASE;
	r.d1 = static_cast<uint32_t>(n);
	r.d2 = s->last_err_code;
	r.d3 = 0u;
	if (n > 0u) {
		r.guest_write_bytes.assign(
		    s->last_err_msg.data(), s->last_err_msg.data() + n);
	}
	return r;
}
