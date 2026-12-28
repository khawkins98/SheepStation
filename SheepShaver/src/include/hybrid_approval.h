/*
 * hybrid_approval.h - Host-owned approval store for Hybrid Applications.
 *
 * Security invariants:
 *   - ZERO compiled-in digest or publisher allowlist.
 *   - Reloads automatically on stat (dev/ino/size/mtime) change so approvals,
 *     revocations, and JSON kill_switch changes take effect on the next launch
 *     without rebuild or restart.
 *   - Trust tier grants sandboxed compute instantiation ONLY (never filesystem,
 *     clipboard, or network authority).
 *   - NS_HYBRID_KILL_SWITCH=1 OR JSON "kill_switch": true blocks all new
 *     launches immediately.
 *   - Revocation (revoked_publishers by publisher_id OR pubkey_sha256, or
 *     per-digest status="revoked") ALWAYS overrides approvals.
 */
#ifndef HYBRID_APPROVAL_H
#define HYBRID_APPROVAL_H

#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>

enum class HybridApprovalStatus {
	Approved,
	Revoked,
	Pending,
};

enum class HybridTrustTier {
	Official,
	ThirdParty,
	LocalDev,
};

struct HybridApprovalEntry {
	std::string package_digest; /* lowercase 64-char hex SHA-256 */
	std::string package_id;
	HybridApprovalStatus status = HybridApprovalStatus::Pending;
	HybridTrustTier trust_tier = HybridTrustTier::LocalDev;
	uint32_t max_mem_mib = 256;
	uint32_t max_timeout_ms = 5000;
	bool allow_tiles = false;
};

enum class HybridApprovalLookupState {
	NotFound,
	Approved,
	Revoked,
	Pending,
	KillSwitchActive,
	StoreError,
};

struct HybridApprovalLookup {
	HybridApprovalLookupState state = HybridApprovalLookupState::NotFound;
	HybridApprovalEntry entry;
	std::string detail;
};

struct HybridPublisherPolicy {
	std::string publisher_id;
	std::string pubkey_sha256; /* lowercase 64-char hex SHA-256 of uncompressed 65B pubkey */
	HybridTrustTier trust_tier = HybridTrustTier::LocalDev;
	uint32_t max_mem_mib = 256;
	uint32_t max_timeout_ms = 5000;
	bool allow_tiles = false;
};

struct HybridApprovalDecision {
	HybridApprovalLookupState state = HybridApprovalLookupState::NotFound;
	std::string package_id;
	HybridTrustTier trust_tier = HybridTrustTier::LocalDev;
	uint32_t max_mem_mib = 256;
	uint32_t max_timeout_ms = 5000;
	bool allow_tiles = false;
	std::string detail;
};

class HybridApprovalStore {
public:
	explicit HybridApprovalStore(std::string explicit_path = std::string());

	static std::string resolve_default_path();
	static bool is_kill_switch_active();
	static bool is_valid_package_id(const std::string &id);
	static bool is_valid_publisher_id(const std::string &id);
	static bool is_valid_hex_sha256(const std::string &hex, std::string *out_lower = nullptr);

	const std::string &path() const { return path_; }
	bool is_effective_kill_switch_active();
	HybridApprovalLookup lookup(const std::string &package_digest_hex);
	HybridApprovalDecision evaluate_package(const std::string &package_digest_hex,
	                                        const std::string &package_id,
	                                        bool has_valid_sig,
	                                        const std::string &publisher_id,
	                                        const std::string &pubkey_sha256_hex);

private:
	struct FileStamp {
		uint64_t dev = 0;
		uint64_t ino = 0;
		uint64_t size = 0;
		int64_t mtime_sec = 0;
		int64_t mtime_nsec = 0;
		bool valid = false;

		bool operator==(const FileStamp &o) const {
			return valid == o.valid && dev == o.dev && ino == o.ino &&
			       size == o.size && mtime_sec == o.mtime_sec &&
			       mtime_nsec == o.mtime_nsec;
		}
	};

	bool reload_if_needed_locked(std::string *out_err);
	static std::string make_publisher_key(const std::string &publisher_id,
	                                      const std::string &pubkey_sha256_lower);

	std::string path_;
	mutable std::mutex mu_;
	FileStamp last_stamp_;
	bool last_parse_ok_ = false;
	std::string last_error_;
	bool kill_switch_json_ = false;
	std::unordered_map<std::string, HybridApprovalEntry> entries_;
	std::unordered_map<std::string, HybridPublisherPolicy> trusted_publishers_;
	std::unordered_set<std::string> revoked_publisher_ids_;
	std::unordered_set<std::string> revoked_pubkey_sha256s_;
};

#endif /* HYBRID_APPROVAL_H */
