/*
 * hybrid_broker.h - Host-side broker for Hybrid Applications (frozen 1.0).
 *
 * Implements HybridBrokerBackend using one OS-restricted, hardened-signed
 * JavaScriptCore Wasm worker child per active session.
 */
#ifndef HYBRID_BROKER_H
#define HYBRID_BROKER_H

#include "hybrid_abi.h"
#include "hybrid_approval.h"
#include "hybrid_broker_iface.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

/* Frozen 1.0 protocol constants. */
#define NS_HYBRID_S1_PROTO_MAJOR       1u
#define NS_HYBRID_S1_PROTO_MINOR       0u
#define NS_HYBRID_S1_PROTO_VERSION     0x00010000u
#define NS_HYBRID_S1_MODULE_ABI_MAJOR  1u
#define NS_HYBRID_S1_MODULE_ABI_MINOR  0u
#define NS_HYBRID_S1_MODULE_ABI_VER    0x00010000u

#define NS_HYBRID_S1_MAX_SESSIONS      4u
#define NS_HYBRID_S1_MAX_QUEUE_DEPTH   16u
#define NS_HYBRID_S1_DEDUP_WINDOW      32u
#define NS_HYBRID_S1_INITIAL_CREDITS   4u
#define NS_HYBRID_S1_MAX_STREAMS       4u

/* Guarded so merging with WP 1A-bridge's hybrid_abi.h causes zero conflict. */
#ifndef HYBRID_ERR_REVOKED
enum {
	HYBRID_ERR_CODE_REVOKED          = 13u,
	HYBRID_ERR_CODE_PENDING_APPROVAL = 14u,
	HYBRID_ERR_CODE_STALE_REV        = 15u,
	HYBRID_ERR_CODE_WORKER_TRAP      = 16u,
	HYBRID_ERR_CODE_WORKER_EXITED    = 17u,
	HYBRID_ERR_CODE_QUOTA_EXCEEDED   = 18u,
	HYBRID_ERR_CODE_NO_DATA          = 19u
};

#define HYBRID_ERR_REVOKED          (NS_HYBRID_REPLY_ERR_BASE | HYBRID_ERR_CODE_REVOKED)
#define HYBRID_ERR_PENDING_APPROVAL (NS_HYBRID_REPLY_ERR_BASE | HYBRID_ERR_CODE_PENDING_APPROVAL)
#define HYBRID_ERR_STALE_REV        (NS_HYBRID_REPLY_ERR_BASE | HYBRID_ERR_CODE_STALE_REV)
#define HYBRID_ERR_WORKER_TRAP      (NS_HYBRID_REPLY_ERR_BASE | HYBRID_ERR_CODE_WORKER_TRAP)
#define HYBRID_ERR_WORKER_EXITED    (NS_HYBRID_REPLY_ERR_BASE | HYBRID_ERR_CODE_WORKER_EXITED)
#define HYBRID_ERR_QUOTA_EXCEEDED   (NS_HYBRID_REPLY_ERR_BASE | HYBRID_ERR_CODE_QUOTA_EXCEEDED)
#define HYBRID_ERR_NO_DATA          (NS_HYBRID_REPLY_ERR_BASE | HYBRID_ERR_CODE_NO_DATA)
#endif

#ifndef HYBRID_EVT_JOB_REPLY
enum {
	HYBRID_EVT_CODE_JOB_REPLY      = 1u,
	HYBRID_EVT_CODE_JOB_ERROR      = 2u,
	HYBRID_EVT_CODE_TILE_FRAME     = 3u,
	HYBRID_EVT_CODE_STREAM_CREDIT  = 4u,
	HYBRID_EVT_CODE_STREAM_CHUNK   = 5u,
	HYBRID_EVT_CODE_OPEN_READY     = 6u,
	HYBRID_EVT_CODE_SESSION_CLOSED = 7u
};

#define HYBRID_EVT_JOB_REPLY      (NS_HYBRID_REPLY_OK_BASE | HYBRID_EVT_CODE_JOB_REPLY)
#define HYBRID_EVT_JOB_ERROR      (NS_HYBRID_REPLY_OK_BASE | HYBRID_EVT_CODE_JOB_ERROR)
#define HYBRID_EVT_TILE_FRAME     (NS_HYBRID_REPLY_OK_BASE | HYBRID_EVT_CODE_TILE_FRAME)
#define HYBRID_EVT_STREAM_CREDIT  (NS_HYBRID_REPLY_OK_BASE | HYBRID_EVT_CODE_STREAM_CREDIT)
#define HYBRID_EVT_STREAM_CHUNK   (NS_HYBRID_REPLY_OK_BASE | HYBRID_EVT_CODE_STREAM_CHUNK)
#define HYBRID_EVT_OPEN_READY     (NS_HYBRID_REPLY_OK_BASE | HYBRID_EVT_CODE_OPEN_READY)
#define HYBRID_EVT_SESSION_CLOSED (NS_HYBRID_REPLY_OK_BASE | HYBRID_EVT_CODE_SESSION_CLOSED)
#endif

/* Private socketpair fd 3 IPC frame types (broker <-> sheepstation-hybrid-worker). */
enum {
	HYBRID_WORKER_FD            = 3,
	HYBRID_WMSG_REQ_INIT        = 0x0001u,
	HYBRID_WMSG_REQ_DISPATCH    = 0x0002u,
	HYBRID_WMSG_REQ_RENDER_TILE = 0x0003u,
	HYBRID_WMSG_REQ_STREAM_BEG  = 0x0004u,
	HYBRID_WMSG_REQ_STREAM_CHK  = 0x0005u,
	HYBRID_WMSG_REQ_STREAM_CMT  = 0x0006u,
	HYBRID_WMSG_REQ_STREAM_CNL  = 0x0007u,
	HYBRID_WMSG_REQ_CLOSE_HDL   = 0x0008u,
	HYBRID_WMSG_REQ_PING        = 0x0009u,
	HYBRID_WMSG_REQ_SHUTDOWN    = 0x000Au,
	HYBRID_WMSG_REQ_STREAM_READ   = 0x000Bu,
	HYBRID_WMSG_REQ_SURFACE_OPEN  = 0x000Cu,
	HYBRID_WMSG_REQ_SURFACE_RNDR  = 0x000Du,

	HYBRID_WMSG_RSP_OK            = 0x8001u,
	HYBRID_WMSG_RSP_ERR           = 0x8002u
};

/* Maximum single worker IPC payload: 140 MiB for INIT (covers 128 MiB stress .wasm),
 * tightened to 1 MiB for all post-INIT messages. */
static constexpr uint32_t kHybridWorkerMaxFrameBytes         = 140u * 1024u * 1024u;
static constexpr uint32_t kHybridWorkerMaxPostInitFrameBytes = 1024u * 1024u;
static constexpr uint32_t kHybridMaxDispatchBytes            = 512u * 1024u;
static constexpr uint32_t kHybridMaxPollOutCap               = 262144u;
static constexpr uint32_t kHybridMaxTileDim                  = NS_HYBRID_TILE_WIDTH;
static constexpr uint32_t kHybridMaxStreamMetaBytes          = NS_HYBRID_MAX_STREAM_META_BYTES;
static constexpr uint32_t kHybridMaxPefBytes                 = 64u * 1024u * 1024u;
static constexpr size_t   kHybridMaxEventQueueDepth          = 64u;
static constexpr size_t   kHybridMaxEventQueueBytes          = 2u * 1024u * 1024u;
static constexpr size_t   kHybridMaxDocRevs                  = 1024u;
static constexpr uint64_t kHybridMaxDownloadBytes            = 256ull * 1024ull * 1024ull;

/* Canonical manifest parser result. */
struct HybridParsedManifest {
	uint16_t format_major = 0;
	uint16_t format_minor = 0;
	uint16_t header_len = 0;
	uint16_t flags = 0;
	uint16_t required_features = 0;
	uint16_t optional_features = 0;
	uint16_t min_sdk_major = 0;
	uint16_t min_sdk_minor = 0;
	uint16_t min_rt_major = 0;
	uint16_t min_rt_minor = 0;
	uint16_t mod_abi_major = 0;
	uint16_t mod_abi_minor = 0;
	uint32_t pef_offset = 0;
	uint32_t pef_length = 0;
	uint32_t payload_offset = 0;
	uint32_t payload_length = 0;
	uint32_t requested_mem_mib = 0;
	uint32_t requested_timeout_ms = 0;
	uint8_t pef_sha256[32] = {};
	uint8_t payload_sha256[32] = {};
	std::string package_id;
	std::string app_version;
	uint32_t sig_offset = 0;
	uint32_t sig_length = 0;
};

struct HybridBrokerConfig {
	uint32_t initial_boot_epoch = 1;
	std::string approval_store_path; /* empty => env/default */
	std::string worker_bin_path;     /* empty => env/sibling */
	std::string worker_sb_path;      /* empty => env/sibling */
	uint32_t max_upload_bytes = 0;   /* 0 => resolve from env/default (32 MiB, clamped <= 128 MiB) */
	bool use_interpreter = false;    /* true or NS_HYBRID_WORKER_INTERP=1 => JSC_useJIT=false */
};

class HybridBroker : public HybridBrokerBackend {
public:
	explicit HybridBroker(const HybridBrokerConfig &cfg = HybridBrokerConfig{});
	~HybridBroker() override;

	HybridBroker(const HybridBroker &) = delete;
	HybridBroker &operator=(const HybridBroker &) = delete;

	/* HybridBrokerBackend implementation */
	HybridBrokerReply open_begin(uint32_t boot_epoch, const uint8_t manifest[220],
	                             uint32_t pef_len, uint32_t payload_len) override;
	HybridBrokerReply open_chunk(uint32_t boot_epoch, uint32_t session_id, uint32_t session_gen,
	                             uint16_t flags, uint32_t offset, const uint8_t *data,
	                             uint32_t len) override;
	HybridBrokerReply open_commit(uint32_t boot_epoch, uint32_t session_id,
	                              uint32_t session_gen) override;
	HybridBrokerReply submit(uint32_t boot_epoch, uint32_t session_id, uint32_t session_gen,
	                         uint32_t req_id, uint32_t doc_handle, uint32_t expected_rev,
	                         uint32_t app_op, const uint8_t *req_data, uint32_t req_len) override;
	HybridBrokerReply poll(uint32_t boot_epoch, uint32_t session_id, uint32_t session_gen,
	                       uint32_t out_cap) override;
	HybridBrokerReply stream_begin(uint32_t boot_epoch, uint32_t session_id, uint32_t session_gen,
	                               uint16_t flags, uint32_t doc_handle, uint32_t kind,
	                               uint32_t total_bytes, const uint8_t *meta,
	                               uint32_t meta_len) override;
	HybridBrokerReply stream_chunk(uint32_t boot_epoch, uint32_t session_id, uint32_t session_gen,
	                               uint16_t flags, uint32_t stream_id, uint32_t seq,
	                               const uint8_t *data, uint32_t len) override;
	HybridBrokerReply stream_commit(uint32_t boot_epoch, uint32_t session_id, uint32_t session_gen,
	                                uint16_t flags, uint32_t doc_handle, uint32_t stream_id,
	                                const uint8_t *sha256_32) override;
	HybridBrokerReply viewport_open(uint32_t boot_epoch, uint32_t session_id, uint32_t session_gen,
	                                uint16_t w, uint16_t h, uint16_t tile_size,
	                                uint16_t max_inflight) override;
	HybridBrokerReply tile_ack(uint32_t boot_epoch, uint32_t session_id, uint32_t session_gen,
	                           uint32_t viewport_gen, uint32_t tile_seq) override;
	HybridBrokerReply render_tile(uint32_t boot_epoch, uint32_t session_id, uint32_t session_gen,
	                              uint32_t viewport_gen, uint32_t req_id, uint32_t doc_handle,
	                              int32_t x, int32_t y, uint16_t w, uint16_t h) override;
	HybridBrokerReply cancel(uint32_t boot_epoch, uint32_t session_id, uint32_t session_gen,
	                         uint32_t target_req_id) override;
	HybridBrokerReply close_session(uint32_t boot_epoch, uint32_t session_id,
	                                uint32_t session_gen) override;
	HybridBrokerReply surface_open(uint32_t boot_epoch, uint32_t session_id,
	                               uint32_t session_gen, uint32_t width,
	                               uint32_t height) override;
	HybridBrokerReply surface_render(uint32_t boot_epoch, uint32_t session_id,
	                                 uint32_t session_gen, uint32_t surface_gen,
	                                 uint32_t req_id, uint32_t doc_handle,
	                                 int32_t arg0, int32_t arg1,
	                                 uint32_t ts_ms) override;
	HybridBrokerReply surface_acquire(uint32_t boot_epoch, uint32_t session_id,
	                                  uint32_t session_gen, uint32_t surface_gen,
	                                  uint32_t req_w, uint32_t req_h,
	                                  uint32_t dst_rowbytes, uint32_t last_seq,
	                                  const HostGuestChunk *chunks,
	                                  size_t chunk_count) override;
	HybridBrokerReply get_last_error(uint32_t boot_epoch, uint32_t session_id,
	                                 uint32_t session_gen,
	                                 uint32_t out_cap) override;
	void reset_all_sessions(uint32_t new_boot_epoch) override;
	bool has_active_sessions() const override;

	/* Extra API for diagnostics/tests */
	int32_t worker_pid_for_test(uint32_t session_id, uint32_t session_gen) const;
	uint32_t max_upload_bytes() const { return max_upload_bytes_; }
	uint32_t current_boot_epoch() const;
	std::string resolve_worker_sb() const;

/* Parsed SHSG v1 publisher signature block. */
struct HybridParsedSignature {
	uint16_t version = 0;
	uint16_t alg = 0;
	std::string publisher_id;
	uint8_t pubkey[NS_HYBRID_SIG_PUBKEY_LEN] = {};
	std::vector<uint8_t> der_sig;
};

	/* Static helpers reused by tests */
	static std::string resolve_worker_sb_for_dir(const std::string &override_path,
	                                             const char *env_val,
	                                             const std::string &exec_dir);
	static uint32_t parse_max_upload_bytes_env(const char *env_val);
	static uint32_t parse_manifest_02(const uint8_t manifest[220], HybridParsedManifest &out);
	static uint32_t parse_shsg_v1(const uint8_t *buf, size_t len, HybridParsedSignature &out);
	static bool verify_shsg_v1_signature(const HybridParsedSignature &sig,
	                                     const uint8_t canonical_digest_32[32],
	                                     std::string *out_pubkey_sha256_hex = nullptr);
	static void compute_canonical_digest(const uint8_t manifest[220],
	                                     const uint8_t pef_sha256[32],
	                                     const uint8_t payload_sha256[32],
	                                     uint8_t out_sha256[32]);
	static std::string hex_encode(const uint8_t *bytes, size_t len);
	static std::string escape_json_string(const std::string &in);
	static std::string sanitize_diag_msg(const uint8_t *raw, size_t len);
	static std::string format_pending_approval_event(const std::string &package_digest,
	                                                 const std::string &package_id,
	                                                 bool has_valid_sig,
	                                                 const std::string &publisher_id,
	                                                 const std::string &pubkey_sha256,
	                                                 uint32_t requested_mem_mib,
	                                                 bool allow_tiles);
	/* Test/diagnostic hook: returns true when a pending-approval event should emit now. */
	static bool check_and_record_pending_emit(
	    std::unordered_map<std::string, std::chrono::steady_clock::time_point> &tracker,
	    const std::string &package_digest,
	    std::chrono::steady_clock::time_point now);
	/* Thread-safe emit check using only the leaf pending_emit_mu_ mutex. */
	bool should_emit_pending_approval(const std::string &package_digest,
	                                  std::chrono::steady_clock::time_point now);

private:
	static constexpr size_t kMaxPendingEmitEntries = 64u;
	static constexpr std::chrono::seconds kPendingEmitCooldown{10};

	struct Session;
	uint32_t resolve_upload_cap(uint32_t explicit_cap);
	std::string resolve_worker_bin() const;
	std::shared_ptr<Session> find_session_locked(uint32_t session_id, uint32_t session_gen) const;
	void teardown_session(const std::shared_ptr<Session> &s, bool emit_closed_evt);
	void run_session_worker(std::shared_ptr<Session> s, std::vector<uint8_t> wasm_bytes);
	void emit_pending_approval_if_due(const std::string &package_digest,
	                                  const std::string &package_id,
	                                  bool has_valid_sig,
	                                  const std::string &publisher_id,
	                                  const std::string &pubkey_sha256,
	                                  uint32_t requested_mem_mib,
	                                  bool allow_tiles);

	mutable std::mutex mu_;
	uint32_t current_boot_epoch_ = 1;
	uint32_t next_session_gen_ = 1;
	uint32_t max_upload_bytes_ = NS_HYBRID_UPLOAD_CAP_DEFAULT;
	std::string worker_bin_override_;
	std::string worker_sb_override_;
	bool use_interpreter_ = false;
	HybridApprovalStore approval_store_;
	std::shared_ptr<Session> slots_[NS_HYBRID_S1_MAX_SESSIONS];
	/* Leaf mutex guarding pending_emit_times_ only; never acquired with mu_ inside it. */
	mutable std::mutex pending_emit_mu_;
	std::unordered_map<std::string, std::chrono::steady_clock::time_point> pending_emit_times_;
};

#endif /* HYBRID_BROKER_H */
