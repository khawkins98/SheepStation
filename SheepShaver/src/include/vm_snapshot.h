/*
 * vm_snapshot.h - Versioned immutable VM snapshot bundle format, disk binding,
 *                 canonical TLV state container, and atomic publication helpers.
 *
 * Designed to be host-pointer-free, deterministic across save -> restore -> save
 * round-trips (excluding non-canonical envelope fields snapshot_uuid and
 * created_unix_ms), and dependency-free for both emulator and standalone
 * machine unit tests.
 */

#ifndef VM_SNAPSHOT_H
#define VM_SNAPSHOT_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#if defined(__APPLE__) && !defined(VM_SNAPSHOT_FORCE_PORTABLE_SHA256)
#include <CommonCrypto/CommonDigest.h>
#endif

namespace vm_snapshot {

static const uint32_t kFormatVersion = 1u;
static const uint32_t kEmuLowmemPayloadBytes = 0x3000u;
static const uint32_t kNvramBytes = 8192u;
static const uint32_t kSheepStationDisplayCapabilityVersion = 1u;

static const char *const kManifestFilename = "manifest.json";
static const char *const kStateFilename = "state.bin";
static const char *const kRamFilename = "ram.bin";
static const char *const kEmuLowmemFilename = "emu_lowmem.bin";
static const char *const kNvramFilename = "nvram.bin";
static const char *const kVramFilename = "vram.bin";

// Canonical tagged TLV section identifiers stored in state.bin.
// All multi-byte fields in state.bin use explicit little-endian encoding;
// raw C++ structs and host pointers must never be written into payloads.
enum class SectionId : uint32_t {
	kCpuPpc = 1u,
	kMmuState = 2u,
	kNkPk = 3u,
	kClocks = 4u,
	kDevices = 5u,
	kHleDrivers = 6u,
	kStorageMeta = 7u,
	kNativeNvram = 8u,
};

const char *SectionIdName(SectionId id);
bool IsKnownSectionId(uint32_t raw_id);

enum class ClockPolicyMode : uint32_t {
	kFrozen = 0u,
	kResyncRtc = 1u,
};

const char *ClockPolicyModeName(ClockPolicyMode mode);
bool ParseClockPolicyMode(const std::string &text, ClockPolicyMode *out);

enum class CloneMethod : uint32_t {
	kNone = 0u,
	kApfsClonefile = 1u,
	kByteCopy = 2u,
};

struct RegionDescriptor {
	std::string filename;
	uint64_t size_bytes;
	uint64_t payload_bytes;
	std::string sha256;

	RegionDescriptor() : size_bytes(0), payload_bytes(0) {}
};

struct VramDescriptor {
	std::string filename;
	uint64_t size_bytes;
	std::string sha256;
	uint32_t width;
	uint32_t height;
	uint32_t depth;
	uint32_t bytes_per_row;

	VramDescriptor()
		: size_bytes(0), width(0), height(0), depth(0), bytes_per_row(0) {}
};

struct RamLayout {
	RegionDescriptor ram;
	RegionDescriptor emu_lowmem;
	VramDescriptor vram;
	RegionDescriptor nvram;
	RegionDescriptor state;
};

struct DiskDescriptor {
	std::string role;
	// Host-local path recorded as provenance. Compatibility checks and
	// canonical snapshot_digest bind to {role, size_bytes, sha256, read_only,
	// mounted} so cloning a golden disk to a new instance path remains valid.
	std::string path;
	uint64_t size_bytes;
	std::string sha256;
	bool read_only;
	bool mounted;

	DiskDescriptor() : size_bytes(0), read_only(false), mounted(false) {}
};

struct ClockPolicy {
	ClockPolicyMode mode;
	uint32_t ticks_16a;
	uint32_t mac_time_20c;
	uint64_t tb_raw;

	ClockPolicy()
		: mode(ClockPolicyMode::kFrozen),
		  ticks_16a(0),
		  mac_time_20c(0),
		  tb_raw(0) {}
};

struct NetworkConfig {
	std::array<uint8_t, 6> mac_address;
	std::string mode; // e.g. "none", "slirp", "vde"

	NetworkConfig() : mac_address{{0, 0, 0, 0, 0, 0}}, mode("none") {}
};

struct SnapshotManifest {
	uint32_t format_version;

	// Non-canonical envelope metadata: explicitly excluded from snapshot_digest
	// and canonical bundle equality checks.
	std::string snapshot_uuid;
	uint64_t created_unix_ms;

	// Compatibility and hardware identity metadata.
	std::string build_id;
	std::string profile;
	std::string rom_digest_sha256;
	std::string rom_version;
	std::string machine_form_factor; // "laptop" or "desktop"
	// Optional machine capability profile ("enhanced"; empty on legacy/faithful
	// v1 manifests so pre-existing canonical snapshot_digest values stay identical).
	std::string machine_capability;
	uint32_t pvr;
	// Optional graphics adapter identity ("default", "rage128", "r100",
	// "sheepstation") and capability version. Empty / 0 on legacy v1 manifests
	// so pre-existing canonical snapshot_digest values stay bit-identical.
	std::string graphics_adapter;
	uint32_t graphics_capability_version;
	uint64_t ram_size_bytes;
	uint64_t ram_page_size;
	uint64_t ram_offset;

	RamLayout ram_layout;
	std::vector<DiskDescriptor> disks;
	ClockPolicy clock_policy;
	NetworkConfig network;

	// SHA-256 over canonical metadata + state.bin + ram.bin + emu_lowmem.bin +
	// nvram.bin + vram.bin + canonical disk descriptors (excluding envelope
	// fields snapshot_uuid and created_unix_ms, and host-local disk.path).
	std::string snapshot_digest;

	SnapshotManifest()
		: format_version(kFormatVersion),
		  created_unix_ms(0),
		  pvr(0),
		  graphics_capability_version(0),
		  ram_size_bytes(0),
		  ram_page_size(0),
		  ram_offset(0) {}
};

// Runtime expectations passed to VmSnapshotVerifyCompat() before restoring.
// For each disk in `disks`, if `sha256` is empty and `path` is non-empty,
// VmSnapshotVerifyCompat() hashes and stats `path` on disk before comparing.
struct RuntimeCompatExpectation {
	std::string build_id;
	// build_id is recorded in manifest.json and snapshot_digest as provenance;
	// cross-update compatibility relies on format_version, TLV schema_version,
	// section/device block versions, and ROM/hardware/disk checks. Set true only
	// when exact build identity matching is explicitly required.
	bool require_exact_build_id;
	std::string profile;
	std::string rom_digest_sha256;
	std::string rom_version;
	std::string machine_form_factor;
	std::string machine_capability; // Optional; empty or "faithful" vs "enhanced".
	uint32_t pvr; // Optional; if non-zero, requires exact PVR match (e.g. G3 vs G4).
	uint64_t ram_size_bytes;
	uint64_t ram_offset;
	bool check_ram_offset;
	uint64_t host_page_size; // Optional; if non-zero, requires alignment.
	std::string network_mode; // Optional; if non-empty, requires exact network.mode match.
	std::string graphics_adapter; // Optional; active runtime graphics adapter ("default", "rage128", "r100", "sheepstation").
	uint32_t graphics_capability_version; // Optional; required capability version for graphics_adapter (e.g. 1 for "sheepstation").
	std::vector<DiskDescriptor> disks;

	RuntimeCompatExpectation()
		: require_exact_build_id(false),
		  pvr(0),
		  ram_size_bytes(0),
		  ram_offset(0),
		  check_ram_offset(false),
		  host_page_size(0),
		  graphics_capability_version(0) {}
};

// ---------------------------------------------------------------------------
// Streaming / chunked SHA-256 and IEEE CRC-32 (zero third-party deps)
// ---------------------------------------------------------------------------

class Sha256 {
public:
	Sha256();
	void Reset();
	void Update(const void *data, size_t len);
	void UpdateByte(uint8_t byte);
	void UpdateU32LE(uint32_t v);
	void UpdateU64LE(uint64_t v);
	void UpdateLengthPrefixedString(const std::string &s);
	void FinalRaw(uint8_t out_digest[32]);
	std::string FinalHex();

private:
#if defined(__APPLE__) && !defined(VM_SNAPSHOT_FORCE_PORTABLE_SHA256)
	CC_SHA256_CTX cc_ctx_;
#else
	void CompressBlock(const uint8_t block[64]);

	uint32_t state_[8];
	uint8_t buffer_[64];
	size_t buffer_len_;
	uint64_t total_bytes_;
#endif
};

std::string Sha256Hex(const void *data, size_t len);
bool Sha256File(const std::string &path,
                std::string *hex_out,
                uint64_t *size_out,
                std::string *error_out);

uint32_t Crc32(const void *data, size_t len);

// ---------------------------------------------------------------------------
// Explicit little-endian payload cursor helpers (for TLV section payloads)
// ---------------------------------------------------------------------------

class ByteWriter {
public:
	void WriteU8(uint8_t v);
	void WriteU16LE(uint16_t v);
	void WriteU32LE(uint32_t v);
	void WriteU64LE(uint64_t v);
	void WriteBytes(const void *data, size_t len);
	void WriteString(const std::string &s);

	const std::vector<uint8_t> &Bytes() const { return buf_; }
	std::vector<uint8_t> TakeBytes() { return std::move(buf_); }

private:
	std::vector<uint8_t> buf_;
};

class ByteReader {
public:
	ByteReader(const uint8_t *data, size_t len)
		: data_(data), len_(len), pos_(0) {}
	explicit ByteReader(const std::vector<uint8_t> &buf)
		: data_(buf.data()), len_(buf.size()), pos_(0) {}

	bool ReadU8(uint8_t *out);
	bool ReadU16LE(uint16_t *out);
	bool ReadU32LE(uint32_t *out);
	bool ReadU64LE(uint64_t *out);
	bool ReadBytes(void *dst, size_t len);
	bool ReadString(std::string *out, size_t max_len = 1u << 20);

	size_t Position() const { return pos_; }
	size_t Remaining() const { return len_ - pos_; }
	bool AtEnd() const { return pos_ == len_; }

private:
	const uint8_t *data_;
	size_t len_;
	size_t pos_;
};

// ---------------------------------------------------------------------------
// Canonical TLV state.bin writer and reader
// ---------------------------------------------------------------------------

struct TlvSection {
	SectionId id;
	uint32_t schema_version;
	std::vector<uint8_t> payload;

	TlvSection() : id(SectionId::kCpuPpc), schema_version(1u) {}
	TlvSection(SectionId sec_id, uint32_t ver, std::vector<uint8_t> data)
		: id(sec_id), schema_version(ver), payload(std::move(data)) {}
};

// Wire layout of state.bin (all integers little-endian):
//   Header (24 bytes):
//     [0..7]   "SSVMST01"
//     [8..11]  format_version (uint32 = 1)
//     [12..15] flags          (uint32 = 0)
//     [16..19] section_count  (uint32)
//     [20..23] reserved       (uint32 = 0)
//   Per section (16 + payload_len bytes):
//     [0..3]   section_id     (uint32)
//     [4..7]   schema_version (uint32)
//     [8..11]  payload_len    (uint32)
//     [12..15] payload_crc32  (uint32, IEEE 802.3 CRC32 of payload)
//     [16..]   payload bytes
//   Trailer (32 bytes):
//     [0..31]  raw SHA-256 over all preceding bytes [0 .. size - 32).
class StateTlvWriter {
public:
	bool AddSection(SectionId id,
	                uint32_t schema_version,
	                const uint8_t *payload,
	                size_t payload_len,
	                std::string *error_out = nullptr);
	bool AddSection(SectionId id,
	                uint32_t schema_version,
	                const std::vector<uint8_t> &payload,
	                std::string *error_out = nullptr);

	// Finalizes sections sorted canonically by SectionId so serialization order
	// cannot perturb canonical state.bin bytes.
	bool Finalize(std::vector<uint8_t> *out_bytes,
	              std::string *error_out = nullptr) const;

private:
	std::vector<TlvSection> sections_;
};

class StateTlvReader {
public:
	bool Parse(const uint8_t *data, size_t len, std::string *error_out = nullptr);
	bool Parse(const std::vector<uint8_t> &data, std::string *error_out = nullptr);

	const std::vector<TlvSection> &Sections() const { return sections_; }
	const TlvSection *FindSection(SectionId id) const;

private:
	std::vector<TlvSection> sections_;
};

// ---------------------------------------------------------------------------
// Manifest JSON serialization, canonical digest, and bundle operations
// ---------------------------------------------------------------------------

std::string DefaultBuildId();
std::string GenerateSnapshotUuid();
uint64_t CurrentUnixTimeMs();

bool FormatMacAddress(const std::array<uint8_t, 6> &mac, std::string *out);
bool ParseMacAddress(const std::string &text, std::array<uint8_t, 6> *out);

// Computes deterministic SHA-256 over canonical manifest fields and component
// digests/sizes, explicitly excluding snapshot_uuid, created_unix_ms,
// snapshot_digest, and host-local disk.path.
std::string ComputeCanonicalSnapshotDigest(const SnapshotManifest &manifest);

bool SerializeManifestJson(const SnapshotManifest &manifest,
                           std::string *json_out,
                           std::string *error_out = nullptr);
bool ParseManifestJson(const std::string &json,
                       SnapshotManifest *manifest_out,
                       std::string *error_out = nullptr);

// Compatibility validation (fail-closed with descriptive error_out).
bool VmSnapshotVerifyCompat(const SnapshotManifest &manifest,
                            const RuntimeCompatExpectation &expected,
                            std::string *error_out);

// Crash-safe atomic directory publication: fsyncs all files in staging_dir,
// fsyncs staging_dir, atomically renames staging_dir -> final_dir (refusing to
// overwrite an existing final_dir), and fsyncs the parent directory. On error
// before rename, cleans up staging_dir.
bool VmSnapshotPublishAtomic(const std::string &staging_dir,
                             const std::string &final_dir,
                             std::string *error_out);

// Clones an immutable disk/template image to a new destination path using
// macOS APFS clonefile() when available, falling back cleanly to a chunked
// byte copy across filesystems or on non-Apple hosts. Never opens or modifies
// src_path; refuses to overwrite an existing dst_path.
bool VmSnapshotCloneDiskOrCopy(const std::string &src_path,
                               const std::string &dst_path,
                               CloneMethod *method_out = nullptr,
                               std::string *error_out = nullptr);

// High-level bundle writing, loading, verification, and canonical comparison.
struct DiskCloneSpec {
	std::string src_host_path;
	std::string bundle_rel_path; // e.g. "disks/ata0.img"
	std::string role;
	bool read_only;
	bool mounted;

	DiskCloneSpec() : read_only(false), mounted(true) {}
};

struct BundleWriteInput {
	SnapshotManifest manifest_template;
	std::vector<TlvSection> state_sections;
	std::vector<DiskCloneSpec> disk_clones;

	const uint8_t *ram_data;
	size_t ram_size;
	const uint8_t *emu_lowmem_data;
	size_t emu_lowmem_size; // Typically kEmuLowmemPayloadBytes (0x3000)
	bool pad_emu_lowmem_to_page;
	const uint8_t *nvram_data;
	size_t nvram_size; // Must be kNvramBytes (8192)
	const uint8_t *vram_data;
	size_t vram_size;

	BundleWriteInput()
		: ram_data(nullptr),
		  ram_size(0),
		  emu_lowmem_data(nullptr),
		  emu_lowmem_size(0),
		  pad_emu_lowmem_to_page(false),
		  nvram_data(nullptr),
		  nvram_size(0),
		  vram_data(nullptr),
		  vram_size(0) {}
};

bool VmSnapshotWriteBundle(const std::string &final_bundle_dir,
                           const BundleWriteInput &input,
                           SnapshotManifest *written_manifest_out = nullptr,
                           std::string *error_out = nullptr);

bool VmSnapshotLoadManifest(const std::string &bundle_dir,
                            SnapshotManifest *manifest_out,
                            std::string *error_out = nullptr);

bool VmSnapshotVerifyBundleIntegrity(const std::string &bundle_dir,
                                     SnapshotManifest *manifest_out = nullptr,
                                     std::vector<TlvSection> *sections_out = nullptr,
                                     std::string *error_out = nullptr,
                                     bool verify_bundled_disks = true);

// Verifies both bundles and checks canonical equality (ignoring envelope
// snapshot_uuid, created_unix_ms, and host-local disk.path).
bool VmSnapshotBundlesCanonicallyEqual(const std::string &bundle_dir_a,
                                       const std::string &bundle_dir_b,
                                       std::string *diff_out = nullptr);

} // namespace vm_snapshot

#endif // VM_SNAPSHOT_H
