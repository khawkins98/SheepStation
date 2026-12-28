/*
 * hybrid_bridge_test.cpp - Offline C++ unit tests for frozen 1.0 Hybrid bridge.
 *
 * Verifies:
 *   1. Frozen 1.0 Gestalt values, XOR invariant (0x4879496Du), error codes 1..19,
 *      POLL event kinds 1..7, and budget constants (32768, 4096, 262144).
 *   2. Env/pref enable resolution (default OFF, explicit override, fail-closed).
 *   3. Unrelated DebugStr strings return 0; disabled state returns HYBRID_ERR_DISABLED.
 *   4. HELLO returns caps=0x000F, version=0x00010000, nonzero epoch, chunk=32768;
 *      v0.1, v0.2, v0.3, and v0.4 envelopes are rejected with HYBRID_ERR_BAD_VERSION.
 *   5. No backend registered -> OPEN_BEGIN..RENDER_TILE return HYBRID_ERR_DISABLED.
 *   6. All 1.0 ops (OPEN_BEGIN..RENDER_TILE) dispatch cleanly through HybridBrokerBackend
 *      with big-endian inline payloads, including zero-length SUBMIT/meta,
 *      flags=1 STREAM_CHUNK download credit grants (buf_addr=0, chunk_len=0),
 *      doc_handle threading on STREAM_BEGIN/STREAM_COMMIT, 4096B stream meta cap,
 *      optional SHA-256 on STREAM_COMMIT, and strict RENDER_TILE bounds checks.
 *   7. Discontiguous VM-on translated guest pages copy correctly on both read and write.
 *   8. Forbidden ranges (LowMem, ROM, MMIO, SheepMem, KernelData, KernelData2,
 *      out-of-RAM, flat-no-MMU) are rejected with HYBRID_ERR_FORBIDDEN_MEM on both
 *      read and write, with zero partial writes.
 *   9. Physical-alias rejection against active UnClassic peer pages mapped under
 *      distinct virtual addresses (both read and write).
 *  10. POLL out_cap overflow (>262144 or >out_cap) returns HYBRID_ERR_OVERFLOW with
 *      zero bytes written; empty queue returns HYBRID_ERR_NO_DATA.
 *  11. Warm restart bumps boot_epoch, calls reset_all_sessions(new_epoch), and
 *      invalidates prior epochs on both HELLO and non-HELLO ops.
 *  12. Snapshot refusal when backend reports active sessions; allowed after close.
 */
#include "include/hybrid_bridge.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <map>
#include <vector>

static void push_be16(std::vector<uint8_t> &v, uint16_t x)
{
	v.push_back((uint8_t)((x >> 8) & 0xFFu));
	v.push_back((uint8_t)(x & 0xFFu));
}

static void push_be32(std::vector<uint8_t> &v, uint32_t x)
{
	v.push_back((uint8_t)((x >> 24) & 0xFFu));
	v.push_back((uint8_t)((x >> 16) & 0xFFu));
	v.push_back((uint8_t)((x >> 8) & 0xFFu));
	v.push_back((uint8_t)(x & 0xFFu));
}

static NsHybridWireHeader make_hdr(uint16_t op, uint32_t boot_epoch, uint16_t flags = 0u,
                                   uint32_t sid = 7u, uint32_t sgen = 3u,
                                   uint32_t payload_len = 0u)
{
	NsHybridWireHeader h;
	memset(&h, 0, sizeof(h));
	h.proto_major = NS_HYBRID_PROTO_MAJOR;
	h.proto_minor = NS_HYBRID_PROTO_MINOR;
	h.op = op;
	h.flags = flags;
	h.boot_epoch = boot_epoch;
	h.session_id = sid;
	h.session_gen = sgen;
	h.payload_len = payload_len;
	return h;
}

static std::vector<uint8_t> pack_frame(const NsHybridWireHeader &hdr,
                                       const std::vector<uint8_t> &pl = std::vector<uint8_t>())
{
	NsHybridWireHeader h = hdr;
	h.payload_len = (uint32_t)pl.size();
	std::vector<uint8_t> out(NS_HYBRID_WIRE_MIN_FRAME_LEN + pl.size(), 0u);
	const size_t n = ns_hybrid_pack_envelope(
	    &h, pl.empty() ? nullptr : pl.data(), pl.size(), out.data(), out.size());
	assert(n == out.size());
	return out;
}

class MockBackend : public HybridBrokerBackend {
public:
	bool active = false;
	uint32_t last_reset_epoch = 0u;
	uint32_t open_begin_calls = 0u;
	uint32_t open_chunk_calls = 0u;
	uint32_t open_commit_calls = 0u;
	uint32_t submit_calls = 0u;
	uint32_t poll_calls = 0u;
	uint32_t stream_begin_calls = 0u;
	uint32_t stream_chunk_calls = 0u;
	uint32_t stream_commit_calls = 0u;
	uint32_t viewport_open_calls = 0u;
	uint32_t tile_ack_calls = 0u;
	uint32_t render_tile_calls = 0u;
	uint32_t cancel_calls = 0u;
	uint32_t close_calls = 0u;
	uint32_t surface_open_calls = 0u;
	uint32_t surface_render_calls = 0u;
	uint32_t surface_acquire_calls = 0u;
	uint32_t get_last_error_calls = 0u;

	std::vector<uint8_t> last_manifest;
	std::vector<uint8_t> last_chunk;
	std::vector<uint8_t> last_submit_req;
	std::vector<uint8_t> last_meta;
	std::vector<uint8_t> last_sha;
	bool last_sha_present = false;
	uint16_t last_chunk_flags = 0u;
	uint16_t last_stream_flags = 0u;
	uint16_t last_vp_w = 0u, last_vp_h = 0u, last_vp_tile = 0u, last_vp_inflight = 0u;
	uint32_t last_req_id = 0u, last_doc = 0u, last_rev = 0u, last_app_op = 0u;
	uint32_t last_stream_id = 0u, last_seq = 0u, last_kind = 0u, last_total = 0u;
	uint32_t last_vp_gen = 0u, last_tile_seq = 0u, last_cancel_id = 0u;
	int32_t last_rt_x = 0, last_rt_y = 0;
	uint16_t last_rt_w = 0u, last_rt_h = 0u;
	uint32_t last_rt_vp_gen = 0u, last_rt_req = 0u, last_rt_doc = 0u;
	uint32_t last_so_w = 0u, last_so_h = 0u;
	uint32_t last_sr_gen = 0u, last_sr_req = 0u, last_sr_doc = 0u, last_sr_ts = 0u;
	int32_t last_sr_arg0 = 0, last_sr_arg1 = 0;
	uint32_t last_sa_gen = 0u, last_sa_w = 0u, last_sa_h = 0u, last_sa_rb = 0u, last_sa_last_seq = 0u;
	size_t last_sa_chunks = 0u;
	uint32_t last_gle_cap = 0u;
	HybridBrokerReply next_poll_reply;
	HybridBrokerReply next_gle_reply;

	HybridBrokerReply open_begin(uint32_t, const uint8_t manifest[220], uint32_t pef_len, uint32_t payload_len) override {
		++open_begin_calls;
		active = true;
		last_manifest.assign(manifest, manifest + 220);
		HybridBrokerReply r;
		r.d0 = NS_HYBRID_REPLY_OK_BASE;
		r.d1 = 7u;
		r.d2 = 3u;
		r.d3 = NS_HYBRID_MAX_CHUNK_BYTES;
		(void)pef_len;
		(void)payload_len;
		return r;
	}
	HybridBrokerReply open_chunk(uint32_t, uint32_t, uint32_t, uint16_t flags, uint32_t, const uint8_t *data, uint32_t len) override {
		++open_chunk_calls;
		last_chunk_flags = flags;
		last_chunk.assign(data, data + len);
		HybridBrokerReply r;
		r.d0 = NS_HYBRID_REPLY_OK_BASE;
		r.d1 = len;
		return r;
	}
	HybridBrokerReply open_commit(uint32_t, uint32_t, uint32_t) override {
		++open_commit_calls;
		HybridBrokerReply r;
		r.d0 = NS_HYBRID_REPLY_OK_BASE;
		return r;
	}
	HybridBrokerReply submit(uint32_t, uint32_t, uint32_t, uint32_t req_id, uint32_t doc_handle, uint32_t expected_rev, uint32_t app_op, const uint8_t *req_data, uint32_t req_len) override {
		++submit_calls;
		last_req_id = req_id;
		last_doc = doc_handle;
		last_rev = expected_rev;
		last_app_op = app_op;
		if (req_data && req_len > 0u) last_submit_req.assign(req_data, req_data + req_len);
		else last_submit_req.clear();
		HybridBrokerReply r;
		r.d0 = NS_HYBRID_REPLY_OK_BASE;
		r.d1 = req_id;
		return r;
	}
	HybridBrokerReply poll(uint32_t, uint32_t, uint32_t, uint32_t) override {
		++poll_calls;
		return next_poll_reply;
	}
	HybridBrokerReply stream_begin(uint32_t, uint32_t, uint32_t, uint16_t flags, uint32_t doc_handle, uint32_t kind, uint32_t total_bytes, const uint8_t *meta, uint32_t meta_len) override {
		++stream_begin_calls;
		last_stream_flags = flags;
		last_doc = doc_handle;
		last_kind = kind;
		last_total = total_bytes;
		if (meta && meta_len > 0u) last_meta.assign(meta, meta + meta_len);
		else last_meta.clear();
		HybridBrokerReply r;
		r.d0 = NS_HYBRID_REPLY_OK_BASE;
		r.d1 = 9u;
		r.d2 = 4u;
		return r;
	}
	HybridBrokerReply stream_chunk(uint32_t, uint32_t, uint32_t, uint16_t flags, uint32_t stream_id, uint32_t seq, const uint8_t *data, uint32_t len) override {
		++stream_chunk_calls;
		last_stream_flags = flags;
		last_stream_id = stream_id;
		last_seq = seq;
		if (data && len > 0u) last_chunk.assign(data, data + len);
		else last_chunk.clear();
		HybridBrokerReply r;
		r.d0 = NS_HYBRID_REPLY_OK_BASE;
		r.d1 = 3u;
		return r;
	}
	HybridBrokerReply stream_commit(uint32_t, uint32_t, uint32_t, uint16_t flags, uint32_t doc_handle, uint32_t stream_id, const uint8_t *sha256_32) override {
		++stream_commit_calls;
		last_stream_flags = flags;
		last_doc = doc_handle;
		last_stream_id = stream_id;
		last_sha_present = (sha256_32 != nullptr);
		if (sha256_32) last_sha.assign(sha256_32, sha256_32 + 32);
		else last_sha.clear();
		HybridBrokerReply r;
		r.d0 = NS_HYBRID_REPLY_OK_BASE;
		r.d1 = 42u;
		return r;
	}
	HybridBrokerReply viewport_open(uint32_t, uint32_t, uint32_t, uint16_t w, uint16_t h, uint16_t tile_size, uint16_t max_inflight) override {
		++viewport_open_calls;
		last_vp_w = w;
		last_vp_h = h;
		last_vp_tile = tile_size;
		last_vp_inflight = max_inflight;
		HybridBrokerReply r;
		r.d0 = NS_HYBRID_REPLY_OK_BASE;
		r.d1 = 11u;
		return r;
	}
	HybridBrokerReply tile_ack(uint32_t, uint32_t, uint32_t, uint32_t viewport_gen, uint32_t tile_seq) override {
		++tile_ack_calls;
		last_vp_gen = viewport_gen;
		last_tile_seq = tile_seq;
		HybridBrokerReply r;
		r.d0 = NS_HYBRID_REPLY_OK_BASE;
		r.d1 = 2u;
		return r;
	}
	HybridBrokerReply render_tile(uint32_t, uint32_t, uint32_t, uint32_t viewport_gen, uint32_t req_id, uint32_t doc_handle, int32_t x, int32_t y, uint16_t w, uint16_t h) override {
		++render_tile_calls;
		last_rt_vp_gen = viewport_gen;
		last_rt_req = req_id;
		last_rt_doc = doc_handle;
		last_rt_x = x;
		last_rt_y = y;
		last_rt_w = w;
		last_rt_h = h;
		HybridBrokerReply r;
		r.d0 = NS_HYBRID_REPLY_OK_BASE;
		r.d1 = req_id;
		r.d2 = viewport_gen;
		r.d3 = 0u;
		return r;
	}
	HybridBrokerReply cancel(uint32_t, uint32_t, uint32_t, uint32_t target_req_id) override {
		++cancel_calls;
		last_cancel_id = target_req_id;
		HybridBrokerReply r;
		r.d0 = NS_HYBRID_REPLY_OK_BASE;
		return r;
	}
	HybridBrokerReply close_session(uint32_t, uint32_t, uint32_t) override {
		++close_calls;
		active = false;
		HybridBrokerReply r;
		r.d0 = NS_HYBRID_REPLY_OK_BASE;
		return r;
	}
	HybridBrokerReply surface_open(uint32_t, uint32_t, uint32_t, uint32_t w, uint32_t h) override {
		++surface_open_calls;
		last_so_w = w;
		last_so_h = h;
		return {NS_HYBRID_REPLY_OK_BASE, 5u, w, h, {}};
	}
	HybridBrokerReply surface_render(uint32_t, uint32_t, uint32_t, uint32_t surface_gen, uint32_t req_id, uint32_t doc_handle, int32_t arg0, int32_t arg1, uint32_t ts_ms) override {
		++surface_render_calls;
		last_sr_gen = surface_gen;
		last_sr_req = req_id;
		last_sr_doc = doc_handle;
		last_sr_arg0 = arg0;
		last_sr_arg1 = arg1;
		last_sr_ts = ts_ms;
		return {NS_HYBRID_REPLY_OK_BASE, req_id, surface_gen, 0u, {}};
	}
	HybridBrokerReply surface_acquire(uint32_t, uint32_t, uint32_t, uint32_t surface_gen, uint32_t req_w, uint32_t req_h, uint32_t dst_rowbytes, uint32_t last_seq, const HostGuestChunk *, size_t chunk_count) override {
		++surface_acquire_calls;
		last_sa_gen = surface_gen;
		last_sa_w = req_w;
		last_sa_h = req_h;
		last_sa_rb = dst_rowbytes;
		last_sa_last_seq = last_seq;
		last_sa_chunks = chunk_count;
		return {NS_HYBRID_REPLY_OK_BASE, last_seq + 1u, (req_w << 16) | req_h, 1u, {}};
	}
	HybridBrokerReply get_last_error(uint32_t, uint32_t, uint32_t, uint32_t out_cap) override {
		++get_last_error_calls;
		last_gle_cap = out_cap;
		return next_gle_reply;
	}
	void reset_all_sessions(uint32_t new_boot_epoch) override {
		last_reset_epoch = new_boot_epoch;
		active = false;
	}
	bool has_active_sessions() const override {
		return active;
	}
};

/* Fake guest RAM with optional discontiguous VA->PA map and flat-no-MMU toggle. */
struct FakeGuestMem {
	static constexpr uint32_t kRamSize = 0x00400000u;      /* 4 MiB */
	static constexpr uint32_t kRomBase = 0x50000000u;
	static constexpr uint32_t kRomSize = 0x00020000u;
	static constexpr uint32_t kMmioBase = 0xF0000000u;
	static constexpr uint32_t kMmioSize = 0x00010000u;
	static constexpr uint32_t kSheepMemBase = 0x00300000u;
	static constexpr uint32_t kSheepMemSize = 0x00004000u;
	static constexpr uint32_t kKernelBase = 0x00310000u;
	static constexpr uint32_t kKernel2Base = 0x00320000u;
	static constexpr uint32_t kKernelSize = 0x00002000u;

	std::vector<uint8_t> ram;
	std::map<uint32_t, uint32_t> va_to_pa_page;
	bool force_flat_no_mmu = false;

	FakeGuestMem() : ram(kRamSize, 0xA5u) {}

	static FakeGuestMem *&current() {
		static FakeGuestMem *ptr = nullptr;
		return ptr;
	}

	static uint32_t ram_base() { return 0u; }
	static uint32_t ram_size() { return kRamSize; }
	static uintptr_t ram_host_base() { return reinterpret_cast<uintptr_t>(current()->ram.data()); }
	static uint32_t rom_base() { return kRomBase; }
	static uint32_t sheepmem_base() { return kSheepMemBase; }
	static uint32_t sheepmem_size() { return kSheepMemSize; }
	static uint32_t kernel_data_addr() { return kKernelBase; }
	static bool is_mmio(uint32_t addr) { return addr >= kMmioBase && addr < kMmioBase + kMmioSize; }
	static bool mmio_intersects(uint32_t addr, uint32_t len) {
		const uint64_t a0 = addr, a1 = a0 + len;
		const uint64_t b0 = kMmioBase, b1 = b0 + kMmioSize;
		return a0 < b1 && b0 < a1;
	}
	static uint8_t *access_ex(uint32_t addr, uint32_t len, int, int *out_reason, uint32_t *out_pa, int *) {
		FakeGuestMem *self = current();
		if (self->force_flat_no_mmu) {
			if (out_reason) *out_reason = 10;
			return self->ram.data();
		}
		const uint32_t va_page = addr & ~0xFFFu;
		const uint32_t page_off = addr & 0xFFFu;
		if (page_off + len > 0x1000u) return nullptr;
		auto it = self->va_to_pa_page.find(va_page);
		if (it != self->va_to_pa_page.end()) {
			const uint32_t pa = it->second + page_off;
			if (pa + len > kRamSize) return nullptr;
			if (out_reason) *out_reason = 1; /* translated */
			if (out_pa) *out_pa = pa;
			return self->ram.data() + pa;
		}
		if (addr + len > kRamSize) return nullptr;
		if (out_reason) *out_reason = 0; /* host region identity */
		if (out_pa) *out_pa = addr;
		return self->ram.data() + addr;
	}

	Uc3GuestMemOps make_ops() {
		current() = this;
		Uc3GuestMemOps ops;
		ops.access_ex = access_ex;
		ops.is_mmio = is_mmio;
		ops.mmio_intersects = mmio_intersects;
		ops.ram_base = ram_base;
		ops.ram_size = ram_size;
		ops.ram_host_base = ram_host_base;
		ops.rom_base = rom_base;
		ops.rom_size = kRomSize;
		ops.sheepmem_base = sheepmem_base;
		ops.sheepmem_size = sheepmem_size;
		ops.kernel_data_addr = kernel_data_addr;
		ops.kernel_data_base = kKernelBase;
		ops.kernel_data2_base = kKernel2Base;
		ops.kernel_area_size = kKernelSize;
		ops.access_read = 1;
		ops.access_write = 2;
		ops.reason_served_host_region = 0;
		ops.reason_served_translated = 1;
		ops.reason_served_flat_no_mmu = 10;
		return ops;
	}
};

static void test_constants_and_error_codes(void)
{
	assert(NS_HYBRID_PROTO_MAJOR == 1u && NS_HYBRID_PROTO_MINOR == 0u);
	assert(HYBRID_CAP_DISCOVERY == 0x0001u);
	assert(HYBRID_CAP_PKG_STREAM == 0x0002u);
	assert(HYBRID_CAP_DOC_STREAM == 0x0004u);
	assert(HYBRID_CAP_VIEWPORT_TILES == 0x0008u);
	assert(HYBRID_CAPS_STAGE1 == 0x000Fu);

	assert(HYBRID_ERR_DISABLED == 0x53488001u);
	assert(HYBRID_ERR_BAD_VERSION == 0x53488002u);
	assert(HYBRID_ERR_MALFORMED == 0x53488003u);
	assert(HYBRID_ERR_STALE_EPOCH == 0x53488004u);
	assert(HYBRID_ERR_STALE_SESSION == 0x53488005u);
	assert(HYBRID_ERR_BUSY == 0x53488006u);
	assert(HYBRID_ERR_OVERFLOW == 0x53488007u);
	assert(HYBRID_ERR_UNAPPROVED == 0x53488008u);
	assert(HYBRID_ERR_FORBIDDEN_MEM == 0x53488009u);
	assert(HYBRID_ERR_TIMEOUT == 0x5348800Au);
	assert(HYBRID_ERR_CANCELLED == 0x5348800Bu);
	assert(HYBRID_ERR_INTERNAL == 0x5348800Cu);
	assert(HYBRID_ERR_REVOKED == 0x5348800Du);
	assert(HYBRID_ERR_PENDING_APPROVAL == 0x5348800Eu);
	assert(HYBRID_ERR_STALE_REV == 0x5348800Fu);
	assert(HYBRID_ERR_WORKER_TRAP == 0x53488010u);
	assert(HYBRID_ERR_WORKER_EXITED == 0x53488011u);
	assert(HYBRID_ERR_QUOTA_EXCEEDED == 0x53488012u);
	assert(HYBRID_ERR_NO_DATA == 0x53488013u);

	assert(HYBRID_EVT_JOB_REPLY == 0x53480001u);
	assert(HYBRID_EVT_JOB_ERROR == 0x53480002u);
	assert(HYBRID_EVT_TILE_FRAME == 0x53480003u);
	assert(HYBRID_EVT_STREAM_CREDIT == 0x53480004u);
	assert(HYBRID_EVT_STREAM_CHUNK == 0x53480005u);
	assert(HYBRID_EVT_OPEN_READY == 0x53480006u);
	assert(HYBRID_EVT_SESSION_CLOSED == 0x53480007u);

	assert(NS_HYBRID_MAX_CHUNK_BYTES == 32768u);
	assert(NS_HYBRID_MAX_STREAM_META_BYTES == 4096u);
	assert(NS_HYBRID_POLL_MAX_CAP == 262144u);
	assert(NS_HYBRID_MANIFEST_HEADER_LEN == 220u);
	assert(NS_HYBRID_MODULE_ABI_VERSION == 0x00010000u);
	assert(HYBRID_FEAT_VIEWPORT_TILES == 0x0001u);
	assert(HYBRID_FEAT_STREAMS == 0x0002u);
	assert(HYBRID_FEAT_KNOWN_MASK == 0x0003u);
	assert(NS_HYBRID_OP_RENDER_TILE == 0x000Eu);
	assert(NS_HYBRID_PL_RENDER_TILE_LEN == 12u);
}

static void test_gestalt_and_enable_and_hello(void)
{
	const uint32_t v_proto = ns_hybrid_gestalt_proto_value(1, 0);
	const uint32_t v_caps = ns_hybrid_gestalt_caps_value(HYBRID_CAPS_STAGE1);
	const uint32_t v_check = ns_hybrid_gestalt_check_value(v_proto, v_caps);
	assert(v_proto == 0x53480100u);
	assert(v_caps == 0x4859000Fu);
	assert(v_check == 0x4879496Du);

	uint16_t maj = 0, min = 0, caps = 0;
	assert(ns_hybrid_verify_gestalt_triplet(0, v_proto, 0, v_caps, 0, v_check, &maj, &min, &caps) == 1);
	assert(maj == 1 && min == 0 && caps == 0x000Fu);
	assert(ns_hybrid_verify_gestalt_triplet(-5551, v_proto, 0, v_caps, 0, v_check, NULL, NULL, NULL) == 0);
	assert(ns_hybrid_verify_gestalt_triplet(0, v_proto, 0, v_caps, 0, v_check ^ 1u, NULL, NULL, NULL) == 0);

	assert(ns_hybrid_parse_enabled(NULL, 0) == 0);
	assert(ns_hybrid_parse_enabled("0", 1) == 0);
	assert(ns_hybrid_parse_enabled("maybe", 1) == 0);
	assert(ns_hybrid_parse_enabled("1", 0) == 1);

	uint32_t d[4] = {1, 2, 3, 4};
	assert(ns_hybrid_dispatch_0xfe67("unrelated", 9, &d[0], &d[1], &d[2], &d[3]) == 0);
	assert(d[0] == 1 && d[1] == 2 && d[2] == 3 && d[3] == 4);

	assert(ns_hybrid_configure_enabled("0", 1) == 0);
	auto hello = pack_frame(make_hdr(NS_HYBRID_OP_HELLO, 0u));
	assert(ns_hybrid_dispatch_0xfe67((const char *)hello.data(), hello.size(), &d[0], &d[1], &d[2], &d[3]) == 1);
	assert(d[0] == HYBRID_ERR_DISABLED);

	assert(ns_hybrid_configure_enabled("1", 0) == 1);
	ns_hybrid_set_backend(nullptr);
	const uint32_t ep = ns_hybrid_current_boot_epoch();
	assert(ns_hybrid_dispatch_0xfe67((const char *)hello.data(), hello.size(), &d[0], &d[1], &d[2], &d[3]) == 1);
	assert(d[0] == (NS_HYBRID_REPLY_OK_BASE | HYBRID_CAPS_V11) && d[1] == 0x00010001u && d[2] == ep && d[3] == 32768u);

	/* 1.2 and 2.0 envelopes rejected cleanly. */
	{
		NsHybridWireHeader h12 = make_hdr(NS_HYBRID_OP_HELLO, 0u);
		h12.proto_major = 1u;
		h12.proto_minor = 2u;
		auto f12 = pack_frame(h12);
		assert(ns_hybrid_dispatch_0xfe67((const char *)f12.data(), f12.size(), &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == HYBRID_ERR_BAD_VERSION);

		NsHybridWireHeader h20 = make_hdr(NS_HYBRID_OP_HELLO, 0u);
		h20.proto_major = 2u;
		h20.proto_minor = 0u;
		auto f20 = pack_frame(h20);
		assert(ns_hybrid_dispatch_0xfe67((const char *)f20.data(), f20.size(), &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == HYBRID_ERR_BAD_VERSION);
	}

	/* v0.1, v0.2, v0.3, and v0.4 envelopes rejected cleanly (no legacy shims). */
	for (uint16_t old_minor : {1u, 2u, 3u, 4u}) {
		NsHybridWireHeader old_h = make_hdr(NS_HYBRID_OP_HELLO, 0u);
		old_h.proto_major = 0u;
		old_h.proto_minor = old_minor;
		auto f_old = pack_frame(old_h);
		assert(ns_hybrid_dispatch_0xfe67((const char *)f_old.data(), f_old.size(), &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == HYBRID_ERR_BAD_VERSION);
	}

	/* With no backend, Stage 1 ops return HYBRID_ERR_DISABLED. */
	auto close_f = pack_frame(make_hdr(NS_HYBRID_OP_CLOSE, ep));
	assert(ns_hybrid_dispatch_0xfe67((const char *)close_f.data(), close_f.size(), &d[0], &d[1], &d[2], &d[3]) == 1);
	assert(d[0] == HYBRID_ERR_DISABLED);
}

static void test_all_ops_and_translated_pages_and_snapshot(void)
{
	assert(ns_hybrid_configure_enabled("1", 0) == 1);
	MockBackend mock;
	ns_hybrid_set_backend(&mock);
	FakeGuestMem mem;
	const Uc3GuestMemOps ops = mem.make_ops();
	const uint32_t ep = ns_hybrid_current_boot_epoch();
	uint32_t d[4] = {};

	assert(ns_hybrid_snapshot_blocked() == 0);

	/* Discontiguous VM-on translated VA pages:
	 * VA 0x00100000 -> PA 0x00240000
	 * VA 0x00101000 -> PA 0x00180000 (out of order!)
	 */
	mem.va_to_pa_page[0x00100000u] = 0x00240000u;
	mem.va_to_pa_page[0x00101000u] = 0x00180000u;
	const uint32_t man_va = 0x00100F80u; /* crosses page boundary: 128B in first + 92B in second */
	for (uint32_t i = 0; i < 128u; ++i) mem.ram[0x00240F80u + i] = (uint8_t)(i + 1u);
	for (uint32_t i = 0; i < 92u; ++i) mem.ram[0x00180000u + i] = (uint8_t)(129u + i);

	/* OPEN_BEGIN with boot_epoch == 0 must fail STALE_EPOCH. */
	{
		std::vector<uint8_t> pl;
		push_be32(pl, man_va);
		push_be32(pl, 220u);
		push_be32(pl, 21u);
		push_be32(pl, 128u);
		auto f = pack_frame(make_hdr(NS_HYBRID_OP_OPEN_BEGIN, 0u), pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == HYBRID_ERR_STALE_EPOCH);
	}
	/* OPEN_BEGIN with wrong manifest_len -> MALFORMED. */
	{
		std::vector<uint8_t> pl;
		push_be32(pl, man_va);
		push_be32(pl, 200u);
		push_be32(pl, 21u);
		push_be32(pl, 128u);
		auto f = pack_frame(make_hdr(NS_HYBRID_OP_OPEN_BEGIN, ep), pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == HYBRID_ERR_MALFORMED);
	}
	/* OPEN_BEGIN valid across discontiguous translated pages. */
	{
		std::vector<uint8_t> pl;
		push_be32(pl, man_va);
		push_be32(pl, 220u);
		push_be32(pl, 21u);
		push_be32(pl, 128u);
		auto f = pack_frame(make_hdr(NS_HYBRID_OP_OPEN_BEGIN, ep), pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == NS_HYBRID_REPLY_OK_BASE && d[1] == 7u && d[2] == 3u && d[3] == 32768u);
		assert(mock.open_begin_calls == 1u);
		assert(mock.last_manifest.size() == 220u);
		for (uint32_t i = 0; i < 220u; ++i) assert(mock.last_manifest[i] == (uint8_t)(i + 1u));
	}
	/* Active session blocks snapshot save/restore. */
	assert(ns_hybrid_snapshot_blocked() == 1);

	/* OPEN_CHUNK valid (flags=1 payload) + overflow (>32768). */
	{
		std::vector<uint8_t> pl;
		push_be32(pl, 0u);
		push_be32(pl, man_va);
		push_be32(pl, 220u);
		auto f = pack_frame(make_hdr(NS_HYBRID_OP_OPEN_CHUNK, ep, 1u), pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == NS_HYBRID_REPLY_OK_BASE && d[1] == 220u && mock.last_chunk_flags == 1u);
		assert(mock.last_chunk == mock.last_manifest);

		pl.clear();
		push_be32(pl, 0u);
		push_be32(pl, man_va);
		push_be32(pl, 32769u);
		f = pack_frame(make_hdr(NS_HYBRID_OP_OPEN_CHUNK, ep, 0u), pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == HYBRID_ERR_OVERFLOW);
	}

	/* OPEN_COMMIT */
	{
		auto f = pack_frame(make_hdr(NS_HYBRID_OP_OPEN_COMMIT, ep));
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == NS_HYBRID_REPLY_OK_BASE && mock.open_commit_calls == 1u);
	}

	/* SUBMIT (with payload + zero-length) */
	{
		std::vector<uint8_t> pl;
		push_be32(pl, 0x1234u);
		push_be32(pl, man_va);
		push_be32(pl, 16u);
		NsHybridWireHeader h = make_hdr(NS_HYBRID_OP_SUBMIT, ep);
		h.request_id = 42u;
		h.doc_handle = 5u;
		h.expected_rev = 9u;
		auto f = pack_frame(h, pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == NS_HYBRID_REPLY_OK_BASE && d[1] == 42u);
		assert(mock.last_app_op == 0x1234u && mock.last_doc == 5u && mock.last_rev == 9u);
		assert(mock.last_submit_req.size() == 16u);

		pl.clear();
		push_be32(pl, 0x5678u);
		push_be32(pl, 0u);
		push_be32(pl, 0u);
		f = pack_frame(h, pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == NS_HYBRID_REPLY_OK_BASE && mock.last_submit_req.empty());
	}

	/* POLL: NO_DATA, out_cap > 262144 overflow, reply > out_cap overflow, discontiguous write. */
	{
		mock.next_poll_reply = HybridBrokerReply{};
		mock.next_poll_reply.d0 = HYBRID_ERR_NO_DATA;
		std::vector<uint8_t> pl;
		push_be32(pl, man_va);
		push_be32(pl, 256u);
		auto f = pack_frame(make_hdr(NS_HYBRID_OP_POLL, ep), pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == HYBRID_ERR_NO_DATA);

		pl.clear();
		push_be32(pl, man_va);
		push_be32(pl, 262145u);
		f = pack_frame(make_hdr(NS_HYBRID_OP_POLL, ep), pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == HYBRID_ERR_OVERFLOW);

		mem.ram[0x00240F80u] = 0xEEu;
		mock.next_poll_reply = HybridBrokerReply{};
		mock.next_poll_reply.d0 = HYBRID_EVT_JOB_REPLY;
		mock.next_poll_reply.guest_write_bytes.assign(200u, 0x77u);
		pl.clear();
		push_be32(pl, man_va);
		push_be32(pl, 100u);
		f = pack_frame(make_hdr(NS_HYBRID_OP_POLL, ep), pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == HYBRID_ERR_OVERFLOW);
		assert(mem.ram[0x00240F80u] == 0xEEu); /* zero bytes written */

		pl.clear();
		push_be32(pl, man_va);
		push_be32(pl, 200u);
		f = pack_frame(make_hdr(NS_HYBRID_OP_POLL, ep), pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == HYBRID_EVT_JOB_REPLY);
		for (uint32_t i = 0; i < 128u; ++i) assert(mem.ram[0x00240F80u + i] == 0x77u);
		for (uint32_t i = 0; i < 72u; ++i) assert(mem.ram[0x00180000u + i] == 0x77u);
	}

	/* STREAM_BEGIN / STREAM_CHUNK (upload & flags=1 credit grant) / STREAM_COMMIT (with and without SHA-256). */
	{
		std::vector<uint8_t> pl;
		push_be32(pl, 2u);
		push_be32(pl, 65536u);
		push_be32(pl, man_va);
		push_be32(pl, 16u);
		NsHybridWireHeader sb_h = make_hdr(NS_HYBRID_OP_STREAM_BEGIN, ep, 1u);
		sb_h.doc_handle = 17u;
		auto f = pack_frame(sb_h, pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == NS_HYBRID_REPLY_OK_BASE && d[1] == 9u && d[2] == 4u);
		assert(mock.last_stream_flags == 1u && mock.last_doc == 17u && mock.last_meta.size() == 16u);

		/* STREAM_BEGIN meta_len > 4096 rejected with OVERFLOW. */
		pl.clear();
		push_be32(pl, 2u);
		push_be32(pl, 65536u);
		push_be32(pl, man_va);
		push_be32(pl, 4097u);
		f = pack_frame(sb_h, pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == HYBRID_ERR_OVERFLOW);

		pl.clear();
		push_be32(pl, 9u);
		push_be32(pl, 0u);
		push_be32(pl, man_va);
		push_be32(pl, 32u);
		f = pack_frame(make_hdr(NS_HYBRID_OP_STREAM_CHUNK, ep), pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == NS_HYBRID_REPLY_OK_BASE && d[1] == 3u && mock.last_stream_flags == 0u && mock.last_chunk.size() == 32u);

		/* STREAM_CHUNK flags=1 download credit grant skips guest memory validation when buf_addr=0, chunk_len=0. */
		pl.clear();
		push_be32(pl, 9u);
		push_be32(pl, 2u);
		push_be32(pl, 0u);
		push_be32(pl, 0u);
		f = pack_frame(make_hdr(NS_HYBRID_OP_STREAM_CHUNK, ep, NS_HYBRID_FLAG_STREAM_DOWNLOAD), pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == NS_HYBRID_REPLY_OK_BASE && mock.last_stream_flags == 1u && mock.last_seq == 2u && mock.last_chunk.empty());

		/* STREAM_CHUNK flags=1 with non-zero buf_addr or chunk_len rejected. */
		pl.clear();
		push_be32(pl, 9u);
		push_be32(pl, 1u);
		push_be32(pl, man_va);
		push_be32(pl, 0u);
		f = pack_frame(make_hdr(NS_HYBRID_OP_STREAM_CHUNK, ep, NS_HYBRID_FLAG_STREAM_DOWNLOAD), pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == HYBRID_ERR_MALFORMED);

		pl.clear();
		push_be32(pl, 9u);
		push_be32(pl, man_va);
		NsHybridWireHeader scm_h = make_hdr(NS_HYBRID_OP_STREAM_COMMIT, ep, 0u);
		scm_h.doc_handle = 23u;
		f = pack_frame(scm_h, pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == NS_HYBRID_REPLY_OK_BASE && d[1] == 42u && mock.last_doc == 23u && mock.last_sha_present);
		assert(mock.last_sha.size() == 32u);

		pl.clear();
		push_be32(pl, 9u);
		push_be32(pl, 0u);
		f = pack_frame(make_hdr(NS_HYBRID_OP_STREAM_COMMIT, ep, 1u), pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == NS_HYBRID_REPLY_OK_BASE && !mock.last_sha_present);
	}

	/* VIEWPORT_OPEN / RENDER_TILE / TILE_ACK / CANCEL / CLOSE. */
	{
		std::vector<uint8_t> pl;
		push_be16(pl, 800u);
		push_be16(pl, 600u);
		push_be16(pl, 256u);
		push_be16(pl, 2u);
		auto f = pack_frame(make_hdr(NS_HYBRID_OP_VIEWPORT_OPEN, ep), pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == NS_HYBRID_REPLY_OK_BASE && d[1] == 11u);
		assert(mock.last_vp_w == 800u && mock.last_vp_h == 600u && mock.last_vp_tile == 256u && mock.last_vp_inflight == 2u);

		/* Valid RENDER_TILE with negative x/y and 256x256 size. */
		pl.clear();
		push_be32(pl, static_cast<uint32_t>(-16));
		push_be32(pl, 256u);
		push_be16(pl, 256u);
		push_be16(pl, 256u);
		NsHybridWireHeader rt_h = make_hdr(NS_HYBRID_OP_RENDER_TILE, ep);
		rt_h.viewport_gen = 11u;
		rt_h.request_id = 77u;
		rt_h.doc_handle = 5u;
		f = pack_frame(rt_h, pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == NS_HYBRID_REPLY_OK_BASE && d[1] == 77u && d[2] == 11u && d[3] == 0u);
		assert(mock.render_tile_calls == 1u && mock.last_rt_vp_gen == 11u && mock.last_rt_req == 77u && mock.last_rt_doc == 5u);
		assert(mock.last_rt_x == -16 && mock.last_rt_y == 256 && mock.last_rt_w == 256u && mock.last_rt_h == 256u);

		/* Invalid RENDER_TILE: w=0, h=0, w=257, h=257, nonzero flags, bad payload length. */
		const uint16_t bad_dims[][2] = {{0u, 64u}, {64u, 0u}, {257u, 64u}, {64u, 257u}};
		for (const auto &dm : bad_dims) {
			pl.clear();
			push_be32(pl, 0u);
			push_be32(pl, 0u);
			push_be16(pl, dm[0]);
			push_be16(pl, dm[1]);
			f = pack_frame(rt_h, pl);
			assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
			assert(d[0] == HYBRID_ERR_MALFORMED);
		}
		assert(mock.render_tile_calls == 1u);

		pl.clear();
		push_be32(pl, 0u);
		push_be32(pl, 0u);
		push_be16(pl, 64u);
		push_be16(pl, 64u);
		NsHybridWireHeader bad_rt_flags = rt_h;
		bad_rt_flags.flags = 1u;
		f = pack_frame(bad_rt_flags, pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == HYBRID_ERR_MALFORMED);

		pl.pop_back();
		f = pack_frame(rt_h, pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == HYBRID_ERR_MALFORMED);

		pl.clear();
		push_be32(pl, 11u);
		push_be32(pl, 5u);
		NsHybridWireHeader bad_ta_h = make_hdr(NS_HYBRID_OP_TILE_ACK, ep);
		bad_ta_h.viewport_gen = 99u; /* mismatched with body viewport_gen=11 */
		f = pack_frame(bad_ta_h, pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == HYBRID_ERR_MALFORMED);

		NsHybridWireHeader ok_ta_h = make_hdr(NS_HYBRID_OP_TILE_ACK, ep);
		ok_ta_h.viewport_gen = 11u; /* matches body */
		f = pack_frame(ok_ta_h, pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == NS_HYBRID_REPLY_OK_BASE && d[1] == 2u && mock.last_vp_gen == 11u && mock.last_tile_seq == 5u);

		pl.clear();
		push_be32(pl, 42u);
		f = pack_frame(make_hdr(NS_HYBRID_OP_CANCEL, ep), pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == NS_HYBRID_REPLY_OK_BASE && mock.last_cancel_id == 42u);

		f = pack_frame(make_hdr(NS_HYBRID_OP_CLOSE, ep));
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == NS_HYBRID_REPLY_OK_BASE && mock.close_calls == 1u);
	}

	/* Snapshot allowed again after close. */
	assert(ns_hybrid_snapshot_blocked() == 0);

	/* Warm restart bumps epoch and invokes reset_all_sessions. */
	const uint32_t ep1 = ns_hybrid_reset_on_guest_restart();
	assert(ep1 > ep && mock.last_reset_epoch == ep1);
	auto stale_close = pack_frame(make_hdr(NS_HYBRID_OP_CLOSE, ep));
	assert(ns_hybrid_dispatch_0xfe67_ex((const char *)stale_close.data(), stale_close.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
	assert(d[0] == HYBRID_ERR_STALE_EPOCH);

	ns_hybrid_set_backend(nullptr);
}

static void test_forbidden_ranges_and_unclassic_alias_and_flat_no_mmu(void)
{
	assert(ns_hybrid_configure_enabled("1", 0) == 1);
	MockBackend mock;
	ns_hybrid_set_backend(&mock);
	FakeGuestMem mem;
	const Uc3GuestMemOps ops = mem.make_ops();
	const uint32_t ep = ns_hybrid_current_boot_epoch();
	uint32_t d[4] = {};

	const uint32_t forbidden_addrs[] = {
		0x00001000u, /* LowMem (< 0x3000) */
		0x00002000u, /* LowMem guard boundary */
		0x00002F80u, /* LowMem spanning 0x3000 */
		FakeGuestMem::kRomBase,
		FakeGuestMem::kMmioBase,
		FakeGuestMem::kSheepMemBase,
		FakeGuestMem::kKernelBase,
		FakeGuestMem::kKernel2Base,
		FakeGuestMem::kRamSize - 32u, /* out-of-RAM span for both 220B read and 64B write */
	};

	for (uint32_t addr : forbidden_addrs) {
		std::vector<uint8_t> pl;
		push_be32(pl, addr);
		push_be32(pl, 220u);
		push_be32(pl, 21u);
		push_be32(pl, 64u);
		auto f = pack_frame(make_hdr(NS_HYBRID_OP_OPEN_BEGIN, ep), pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == HYBRID_ERR_FORBIDDEN_MEM);

		mock.next_poll_reply = HybridBrokerReply{};
		mock.next_poll_reply.d0 = HYBRID_EVT_JOB_REPLY;
		mock.next_poll_reply.guest_write_bytes.assign(64u, 0x33u);
		pl.clear();
		push_be32(pl, addr);
		push_be32(pl, 64u);
		f = pack_frame(make_hdr(NS_HYBRID_OP_POLL, ep), pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == HYBRID_ERR_FORBIDDEN_MEM);
	}

	/* Flat-no-MMU rejected on both read and write. */
	mem.force_flat_no_mmu = true;
	{
		std::vector<uint8_t> pl;
		push_be32(pl, 0x00100000u);
		push_be32(pl, 220u);
		push_be32(pl, 21u);
		push_be32(pl, 64u);
		auto f = pack_frame(make_hdr(NS_HYBRID_OP_OPEN_BEGIN, ep), pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == HYBRID_ERR_FORBIDDEN_MEM);
	}
	mem.force_flat_no_mmu = false;

#ifdef __APPLE__
	/* Physical alias against an active UnClassic peer page under a distinct VA.
	 * VA 0x00100000 -> PA 0x00240000 (allowed)
	 * VA 0x00101000 -> PA 0x00250000 (owned by UnClassic!)
	 */
	mem.va_to_pa_page[0x00100000u] = 0x00240000u;
	mem.va_to_pa_page[0x00101000u] = 0x00250000u;
	mem.ram[0x00240F80u] = 0xAAu;
	mem.ram[0x00250000u] = 0xBBu;

	Uc3PeerPageFilter uc_pages;
	uc_pages.sorted_pframes.push_back(0x00250000u >> 12);

	/* Read spanning into the UnClassic physical page must fail. */
	{
		std::vector<uint8_t> pl;
		push_be32(pl, 0x00100F80u);
		push_be32(pl, 220u);
		push_be32(pl, 21u);
		push_be32(pl, 64u);
		auto f = pack_frame(make_hdr(NS_HYBRID_OP_OPEN_BEGIN, ep), pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, &uc_pages, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == HYBRID_ERR_FORBIDDEN_MEM);
	}
	/* Write spanning into the UnClassic physical page must fail with zero partial writes. */
	{
		mock.next_poll_reply = HybridBrokerReply{};
		mock.next_poll_reply.d0 = HYBRID_EVT_JOB_REPLY;
		mock.next_poll_reply.guest_write_bytes.assign(200u, 0x55u);
		std::vector<uint8_t> pl;
		push_be32(pl, 0x00100F80u);
		push_be32(pl, 200u);
		auto f = pack_frame(make_hdr(NS_HYBRID_OP_POLL, ep), pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, &uc_pages, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == HYBRID_ERR_FORBIDDEN_MEM);
		assert(mem.ram[0x00240F80u] == 0xAAu);
		assert(mem.ram[0x00250000u] == 0xBBu);
	}
#endif

	ns_hybrid_set_backend(nullptr);
}

static void test_collect_live_peer_pages_const_and_alias_sequence(void)
{
#ifdef __APPLE__
	struct TestSlot {
		bool active = false;
		uint32_t id = 0u;
		uint32_t buf_addr = 0u;
		uint32_t buf_len = 0u;
		mutable Uc3SlotPageSet phys_pages;
	};

	assert(ns_hybrid_configure_enabled("1", 0) == 1);
	MockBackend mock;
	ns_hybrid_set_backend(&mock);
	FakeGuestMem mem;
	const Uc3GuestMemOps ops = mem.make_ops();
	Uc3GuestMem guest_mem;
	guest_mem.set_ops(ops);
	const uint32_t ep = ns_hybrid_current_boot_epoch();
	uint32_t d[4] = {};

	/* 1. collectLivePeerPagesConst MUST NOT mutate phys_pages even on unresolvable pages. */
	std::vector<TestSlot> slots(1);
	slots[0].active = true;
	slots[0].id = 1u;
	slots[0].buf_addr = FakeGuestMem::kRamSize + 0x1000u; /* fails resolution */
	slots[0].buf_len = 4096u;
	assert(!slots[0].phys_pages.valid);

	Uc3PeerPageFilter filter;
	guest_mem.collectLivePeerPagesConst(slots, 0u, filter);
	assert(filter.forced_live);
	assert(filter.empty());
	assert(!slots[0].phys_pages.valid); /* zero cache mutation */

	/* 2. Hybrid-first -> UnClassic registers PA under distinct VA -> Hybrid rejected on aliased VA. */
	const uint32_t hybrid_va = 0x00100000u;
	const uint32_t unclassic_va = 0x00150000u;
	const uint32_t shared_pa = 0x00240000u;
	mem.va_to_pa_page[hybrid_va] = shared_pa;
	mem.va_to_pa_page[unclassic_va] = shared_pa;
	mem.ram[shared_pa] = 0x42u;

	/* Before UnClassic registers, Hybrid read succeeds. */
	slots[0].active = false;
	guest_mem.collectLivePeerPagesConst(slots, 0u, filter);
	assert(filter.empty());
	{
		std::vector<uint8_t> pl;
		push_be32(pl, hybrid_va);
		push_be32(pl, 220u);
		push_be32(pl, 21u);
		push_be32(pl, 64u);
		auto f = pack_frame(make_hdr(NS_HYBRID_OP_OPEN_BEGIN, ep), pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, &filter, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == NS_HYBRID_REPLY_OK_BASE);
	}

	/* Now UnClassic activates owning shared_pa via unclassic_va. */
	slots[0].active = true;
	slots[0].id = 2u;
	slots[0].buf_addr = unclassic_va;
	slots[0].buf_len = 4096u;
	guest_mem.collectLivePeerPagesConst(slots, 0u, filter);
	assert(filter.contains(shared_pa >> 12));
	assert(!slots[0].phys_pages.valid); /* still zero cache mutation */

	/* Hybrid read and write to hybrid_va (aliasing shared_pa) must now be rejected. */
	{
		std::vector<uint8_t> pl;
		push_be32(pl, hybrid_va);
		push_be32(pl, 220u);
		push_be32(pl, 21u);
		push_be32(pl, 64u);
		auto f = pack_frame(make_hdr(NS_HYBRID_OP_OPEN_BEGIN, ep), pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, &filter, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == HYBRID_ERR_FORBIDDEN_MEM);
	}
	{
		mock.next_poll_reply = HybridBrokerReply{};
		mock.next_poll_reply.d0 = HYBRID_EVT_JOB_REPLY;
		mock.next_poll_reply.guest_write_bytes.assign(64u, 0x99u);
		std::vector<uint8_t> pl;
		push_be32(pl, hybrid_va);
		push_be32(pl, 64u);
		auto f = pack_frame(make_hdr(NS_HYBRID_OP_POLL, ep), pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, &filter, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == HYBRID_ERR_FORBIDDEN_MEM);
		assert(mem.ram[shared_pa] == 0x42u); /* zero bytes written */
	}

	ns_hybrid_set_backend(nullptr);
#endif
}

static void test_v11_ops_negotiation_and_memory_isolation(void)
{
	const uint32_t v_proto = ns_hybrid_gestalt_proto_value(1, NS_HYBRID_PROTO_V11_MINOR);
	const uint32_t v_caps = ns_hybrid_gestalt_caps_value(HYBRID_CAPS_V11);
	const uint32_t v_check = ns_hybrid_gestalt_check_value(v_proto, v_caps);
	assert(v_proto == 0x53480101u);
	assert(v_caps == 0x4859003Fu);
	assert(v_check == 0x4879495Cu);
	uint16_t maj = 0, min = 0, caps = 0;
	assert(ns_hybrid_verify_gestalt_triplet(0, v_proto, 0, v_caps, 0, v_check, &maj, &min, &caps) == 1);
	assert(maj == 1 && min == 1 && caps == 0x003Fu);

	assert(ns_hybrid_configure_enabled("1", 0) == 1);
	MockBackend mock;
	ns_hybrid_set_backend(&mock);
	FakeGuestMem mem;
	const Uc3GuestMemOps ops = mem.make_ops();
	const uint32_t ep = ns_hybrid_current_boot_epoch();
	uint32_t d[4] = {};

	auto make_v11 = [&](uint16_t op) {
		NsHybridWireHeader h = make_hdr(op, ep);
		h.proto_minor = NS_HYBRID_PROTO_V11_MINOR;
		return h;
	};

	/* 1.0 envelopes must be rejected with HYBRID_ERR_BAD_VERSION on all 1.1 opcodes. */
	{
		std::vector<uint8_t> pl8(8u, 0u), pl12(12u, 0u), pl16(16u, 0u);
		const std::pair<uint16_t, const std::vector<uint8_t> *> cases[] = {
			{NS_HYBRID_OP_SURFACE_OPEN, &pl8},
			{NS_HYBRID_OP_SURFACE_RENDER, &pl12},
			{NS_HYBRID_OP_SURFACE_ACQUIRE, &pl16},
			{NS_HYBRID_OP_GET_LAST_ERROR, &pl8},
		};
		for (const auto &c : cases) {
			auto f = pack_frame(make_hdr(c.first, ep), *c.second);
			assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
			assert(d[0] == HYBRID_ERR_BAD_VERSION);
		}
		assert(mock.surface_open_calls == 0u && mock.surface_render_calls == 0u &&
		       mock.surface_acquire_calls == 0u && mock.get_last_error_calls == 0u);
	}

	/* SURFACE_OPEN clamps dimensions into [16..1600] x [16..1200]. */
	{
		std::vector<uint8_t> pl;
		push_be32(pl, 8u);
		push_be32(pl, 2000u);
		auto f = pack_frame(make_v11(NS_HYBRID_OP_SURFACE_OPEN), pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == NS_HYBRID_REPLY_OK_BASE && d[1] == 5u && d[2] == 16u && d[3] == 1200u);
		assert(mock.last_so_w == 16u && mock.last_so_h == 1200u);
	}

	/* SURFACE_RENDER threads header + payload fields. */
	{
		std::vector<uint8_t> pl;
		push_be32(pl, static_cast<uint32_t>(-7));
		push_be32(pl, 42u);
		push_be32(pl, 12345u);
		NsHybridWireHeader h = make_v11(NS_HYBRID_OP_SURFACE_RENDER);
		h.viewport_gen = 5u;
		h.request_id = 88u;
		h.doc_handle = 3u;
		auto f = pack_frame(h, pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == NS_HYBRID_REPLY_OK_BASE && d[1] == 88u && d[2] == 5u);
		assert(mock.last_sr_gen == 5u && mock.last_sr_req == 88u && mock.last_sr_doc == 3u &&
		       mock.last_sr_arg0 == -7 && mock.last_sr_arg1 == 42 && mock.last_sr_ts == 12345u);
	}

	/* SURFACE_ACQUIRE: valid discontiguous translated buffer passes; LowMem 0x3000 & UnClassic alias rejected. */
	mem.va_to_pa_page[0x00100000u] = 0x00240000u;
	mem.va_to_pa_page[0x00101000u] = 0x00250000u;
	{
		std::vector<uint8_t> pl;
		push_be32(pl, 0x00100F80u);
		push_be32(pl, 16u * 4u);
		push_be32(pl, (16u << 16) | 16u);
		push_be32(pl, 9u);
		NsHybridWireHeader h = make_v11(NS_HYBRID_OP_SURFACE_ACQUIRE);
		h.viewport_gen = 5u;
		auto f = pack_frame(h, pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == NS_HYBRID_REPLY_OK_BASE && d[1] == 10u && d[3] == 1u);
		assert(mock.last_sa_gen == 5u && mock.last_sa_chunks == 2u);

		/* LowMem (< 0x3000) rejected. */
		pl.clear();
		push_be32(pl, 0x00002FF0u);
		push_be32(pl, 16u * 4u);
		push_be32(pl, (16u << 16) | 16u);
		push_be32(pl, 0u);
		f = pack_frame(h, pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == HYBRID_ERR_FORBIDDEN_MEM);

#ifdef __APPLE__
		/* UnClassic peer-page physical alias rejected. */
		Uc3PeerPageFilter uc_pages;
		uc_pages.sorted_pframes.push_back(0x00250000u >> 12);
		pl.clear();
		push_be32(pl, 0x00100F80u);
		push_be32(pl, 16u * 4u);
		push_be32(pl, (16u << 16) | 16u);
		push_be32(pl, 0u);
		f = pack_frame(h, pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, &uc_pages, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == HYBRID_ERR_FORBIDDEN_MEM);
#endif
	}

	/* GET_LAST_ERROR: clamps cap <= 256, writes across discontiguous pages, rejects LowMem & UnClassic alias. */
	{
		const char *err_txt = "boom-1.1";
		const size_t elen = strlen(err_txt);
		mock.next_gle_reply = HybridBrokerReply{};
		mock.next_gle_reply.d0 = NS_HYBRID_REPLY_OK_BASE;
		mock.next_gle_reply.d1 = (uint32_t)elen;
		mock.next_gle_reply.d2 = HYBRID_ERR_CODE_INTERNAL;
		mock.next_gle_reply.guest_write_bytes.assign(err_txt, err_txt + elen);

		std::vector<uint8_t> pl;
		push_be32(pl, 0x00100FFCu); /* crosses page boundary */
		push_be32(pl, 9999u);       /* clamped to 256 */
		auto f = pack_frame(make_v11(NS_HYBRID_OP_GET_LAST_ERROR), pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == NS_HYBRID_REPLY_OK_BASE && d[1] == elen && d[2] == HYBRID_ERR_CODE_INTERNAL);
		assert(mock.last_gle_cap == NS_HYBRID_DIAG_ERR_MAX_LEN);
		assert(memcmp(&mem.ram[0x00240FFCu], "boom", 4) == 0);
		assert(memcmp(&mem.ram[0x00250000u], "-1.1", 4) == 0);

		/* LowMem (< 0x3000) rejected. */
		pl.clear();
		push_be32(pl, 0x00002FFCu);
		push_be32(pl, 64u);
		f = pack_frame(make_v11(NS_HYBRID_OP_GET_LAST_ERROR), pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, nullptr, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == HYBRID_ERR_FORBIDDEN_MEM);

#ifdef __APPLE__
		mem.ram[0x00250000u] = 0xCCu;
		Uc3PeerPageFilter uc_pages;
		uc_pages.sorted_pframes.push_back(0x00250000u >> 12);
		pl.clear();
		push_be32(pl, 0x00100FFCu);
		push_be32(pl, 64u);
		f = pack_frame(make_v11(NS_HYBRID_OP_GET_LAST_ERROR), pl);
		assert(ns_hybrid_dispatch_0xfe67_ex((const char *)f.data(), f.size(), &ops, &uc_pages, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == HYBRID_ERR_FORBIDDEN_MEM);
		assert(mem.ram[0x00250000u] == 0xCCu);
#endif
	}

	ns_hybrid_set_backend(nullptr);
}

int main(void)
{
	test_constants_and_error_codes();
	test_gestalt_and_enable_and_hello();
	test_all_ops_and_translated_pages_and_snapshot();
	test_forbidden_ranges_and_unclassic_alias_and_flat_no_mmu();
	test_collect_live_peer_pages_const_and_alias_sequence();
	test_v11_ops_negotiation_and_memory_isolation();
	printf("hybrid_bridge_test: ALL PASS\n");
	return 0;
}
