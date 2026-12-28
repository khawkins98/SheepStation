/*
 * hybrid_bridge.cpp - Frozen 1.0 opt-in discovery and page-validated 0xfe67 bridge.
 *
 * Handles opt-in Gestalt value construction, v1.0 envelope parsing, disabled
 * refusal, monotonic boot_epoch reset, snapshot gating, and page-validated
 * guest buffer marshaling into a registered HybridBrokerBackend.
 *
 * Security boundary: no guest pointer is ever retained past return. Every
 * guest read/write validates all 4 KiB pages through Uc3GuestMem and rejects
 * LowMem, ROM, MMIO, SheepMem, KernelData/KernelData2, flat-no-MMU spans,
 * out-of-RAM spans, and physical aliases overlapping active UnClassic pages.
 */
#include "hybrid_bridge.h"

#include "host_guest_mem.h"
#include "host_policy.h"
#include "host_service.h"

#include <atomic>
#include <mutex>
#include <string.h>
#include <vector>

static std::atomic<int> g_hybrid_enabled(0);
static std::mutex g_hybrid_backend_mu;
static HybridBrokerBackend *g_hybrid_backend = nullptr;

static constexpr uint32_t kHybridLowMemGuard = 0x3000u;

static inline HostGuestMemPolicy hybrid_mem_policy(void)
{
	/* Match webview_bridge.cpp LowMem guard (0x3000) on both virtual and
	 * backing physical addresses while keeping UnClassic peer-page isolation. */
	return HostGuestMemPolicy(kHybridLowMemGuard, kHybridLowMemGuard, true);
}

static bool hybrid_read_guest(
	const Uc3GuestMemOps *mem_ops,
	const Uc3PeerPageFilter *unclassic_pages,
	uint32_t guest_addr,
	uint32_t len,
	std::vector<uint8_t> *out)
{
	return ns_host_guest_read(mem_ops, unclassic_pages, guest_addr, len, hybrid_mem_policy(), out);
}

static bool hybrid_write_guest(
	const Uc3GuestMemOps *mem_ops,
	const Uc3PeerPageFilter *unclassic_pages,
	uint32_t guest_addr,
	const uint8_t *data,
	uint32_t len)
{
	return ns_host_guest_write(mem_ops, unclassic_pages, guest_addr, data, len, hybrid_mem_policy());
}

static void assign_reply(
	const HybridBrokerReply &reply,
	uint32_t *out_d0,
	uint32_t *out_d1,
	uint32_t *out_d2,
	uint32_t *out_d3)
{
	if (out_d0) *out_d0 = reply.d0;
	if (out_d1) *out_d1 = reply.d1;
	if (out_d2) *out_d2 = reply.d2;
	if (out_d3) *out_d3 = reply.d3;
}

extern "C" int ns_hybrid_parse_enabled(const char *env_val, int pref_val)
{
	return ns_host_parse_bool_env(env_val, pref_val);
}

extern "C" int ns_hybrid_configure_enabled(const char *env_val, int pref_val)
{
	const int enabled = ns_hybrid_parse_enabled(env_val, pref_val);
	g_hybrid_enabled.store(enabled, std::memory_order_release);
	return enabled;
}

extern "C" int ns_hybrid_is_enabled(void)
{
	return g_hybrid_enabled.load(std::memory_order_acquire);
}

void ns_hybrid_set_backend(HybridBrokerBackend *backend)
{
	std::lock_guard<std::mutex> lock(g_hybrid_backend_mu);
	g_hybrid_backend = backend;
}

extern "C" int ns_hybrid_snapshot_blocked(void)
{
	std::lock_guard<std::mutex> lock(g_hybrid_backend_mu);
	return (g_hybrid_backend && g_hybrid_backend->has_active_sessions()) ? 1 : 0;
}

extern "C" uint32_t ns_hybrid_gestalt_proto_value(uint16_t proto_major, uint16_t proto_minor)
{
	return ((uint32_t)NS_HYBRID_GESTALT_PROTO_MAGIC << 16) |
	       (((uint32_t)proto_major & 0xFFu) << 8) |
	       ((uint32_t)proto_minor & 0xFFu);
}

extern "C" uint32_t ns_hybrid_gestalt_caps_value(uint16_t cap_bits)
{
	return ((uint32_t)NS_HYBRID_GESTALT_CAPS_MAGIC << 16) |
	       ((uint32_t)cap_bits & 0xFFFFu);
}

extern "C" uint32_t ns_hybrid_gestalt_check_value(uint32_t proto_val, uint32_t caps_val)
{
	return proto_val ^ caps_val ^ NS_HYBRID_GESTALT_CHECK_SALT;
}

extern "C" int ns_hybrid_verify_gestalt_triplet(
	int32_t err_proto, uint32_t val_proto,
	int32_t err_caps,  uint32_t val_caps,
	int32_t err_check, uint32_t val_check,
	uint16_t *out_major, uint16_t *out_minor, uint16_t *out_caps)
{
	if (err_proto != 0 || err_caps != 0 || err_check != 0)
		return 0;
	if ((val_proto >> 16) != NS_HYBRID_GESTALT_PROTO_MAGIC)
		return 0;
	if ((val_caps >> 16) != NS_HYBRID_GESTALT_CAPS_MAGIC)
		return 0;
	if (val_check != ns_hybrid_gestalt_check_value(val_proto, val_caps))
		return 0;
	if (out_major)
		*out_major = (uint16_t)((val_proto >> 8) & 0xFFu);
	if (out_minor)
		*out_minor = (uint16_t)(val_proto & 0xFFu);
	if (out_caps)
		*out_caps = (uint16_t)(val_caps & 0xFFFFu);
	return 1;
}

extern "C" uint32_t ns_hybrid_current_boot_epoch(void)
{
	return ns_host_boot_epoch();
}

extern "C" uint32_t ns_hybrid_reset_on_guest_restart(void)
{
	/* Route through HostServiceRegistry's lifecycle barrier so epoch advance
	 * and backend teardown are atomic against dispatches and any registered
	 * sibling service stays in sync. Standalone unit tests without a registered
	 * HybridHostService still run the fallback reset under the same barrier. */
	return ns_host_services().reset_on_guest_restart_or_fallback(
	    NS_HYBRID_WIRE_PREFIX,
	    [](uint32_t new_epoch) { ns_hybrid_reset_backend_only(new_epoch); });
}

extern "C" void ns_hybrid_reset_backend_only(uint32_t new_epoch)
{
	/* g_hybrid_backend_mu serializes backend pointer access; HostServiceRegistry's
	 * lifecycle barrier guarantees no dispatch runs concurrently with restart. */
	std::lock_guard<std::mutex> lock(g_hybrid_backend_mu);
	if (g_hybrid_backend)
		g_hybrid_backend->reset_all_sessions(new_epoch);
}

extern "C" size_t ns_hybrid_pack_envelope(
	const NsHybridWireHeader *hdr,
	const uint8_t *payload,
	size_t payload_len,
	uint8_t *out_buf,
	size_t out_cap)
{
	if (!hdr || !out_buf)
		return 0u;
	if (payload_len > 0u && !payload)
		return 0u;
	if (hdr->payload_len != payload_len)
		return 0u;
	if (payload_len > SIZE_MAX - NS_HYBRID_WIRE_MIN_FRAME_LEN)
		return 0u;
	const size_t total = NS_HYBRID_WIRE_MIN_FRAME_LEN + payload_len;
	if (out_cap < total)
		return 0u;

	memcpy(out_buf, NS_HYBRID_WIRE_PREFIX, NS_HYBRID_WIRE_PREFIX_LEN);
	uint8_t *h = out_buf + NS_HYBRID_WIRE_PREFIX_LEN;
	ns_host_write_be16(h + NS_HYBRID_HDR_OFF_PROTO_MAJOR,  hdr->proto_major);
	ns_host_write_be16(h + NS_HYBRID_HDR_OFF_PROTO_MINOR,  hdr->proto_minor);
	ns_host_write_be16(h + NS_HYBRID_HDR_OFF_OP,           hdr->op);
	ns_host_write_be16(h + NS_HYBRID_HDR_OFF_FLAGS,        hdr->flags);
	ns_host_write_be32(h + NS_HYBRID_HDR_OFF_BOOT_EPOCH,   hdr->boot_epoch);
	ns_host_write_be32(h + NS_HYBRID_HDR_OFF_SESSION_ID,   hdr->session_id);
	ns_host_write_be32(h + NS_HYBRID_HDR_OFF_SESSION_GEN,  hdr->session_gen);
	ns_host_write_be32(h + NS_HYBRID_HDR_OFF_VIEWPORT_GEN, hdr->viewport_gen);
	ns_host_write_be32(h + NS_HYBRID_HDR_OFF_REQUEST_ID,   hdr->request_id);
	ns_host_write_be32(h + NS_HYBRID_HDR_OFF_DOC_HANDLE,   hdr->doc_handle);
	ns_host_write_be32(h + NS_HYBRID_HDR_OFF_EXPECTED_REV, hdr->expected_rev);
	ns_host_write_be32(h + NS_HYBRID_HDR_OFF_PAYLOAD_LEN,  hdr->payload_len);
	if (payload_len > 0u)
		memcpy(out_buf + NS_HYBRID_WIRE_MIN_FRAME_LEN, payload, payload_len);
	return total;
}

extern "C" int ns_hybrid_parse_envelope(
	const char *buf,
	size_t len,
	NsHybridWireHeader *out_hdr,
	const uint8_t **out_payload,
	size_t *out_payload_len)
{
	if (!buf || len < NS_HYBRID_WIRE_PREFIX_LEN)
		return 0;
	if (memcmp(buf, NS_HYBRID_WIRE_PREFIX, NS_HYBRID_WIRE_PREFIX_LEN) != 0)
		return 0;
	if (len < NS_HYBRID_WIRE_MIN_FRAME_LEN)
		return -1;

	const uint8_t *h = reinterpret_cast<const uint8_t *>(buf) + NS_HYBRID_WIRE_PREFIX_LEN;
	NsHybridWireHeader hdr;
	hdr.proto_major  = ns_host_read_be16(h + NS_HYBRID_HDR_OFF_PROTO_MAJOR);
	hdr.proto_minor  = ns_host_read_be16(h + NS_HYBRID_HDR_OFF_PROTO_MINOR);
	hdr.op           = ns_host_read_be16(h + NS_HYBRID_HDR_OFF_OP);
	hdr.flags        = ns_host_read_be16(h + NS_HYBRID_HDR_OFF_FLAGS);
	hdr.boot_epoch   = ns_host_read_be32(h + NS_HYBRID_HDR_OFF_BOOT_EPOCH);
	hdr.session_id   = ns_host_read_be32(h + NS_HYBRID_HDR_OFF_SESSION_ID);
	hdr.session_gen  = ns_host_read_be32(h + NS_HYBRID_HDR_OFF_SESSION_GEN);
	hdr.viewport_gen = ns_host_read_be32(h + NS_HYBRID_HDR_OFF_VIEWPORT_GEN);
	hdr.request_id   = ns_host_read_be32(h + NS_HYBRID_HDR_OFF_REQUEST_ID);
	hdr.doc_handle   = ns_host_read_be32(h + NS_HYBRID_HDR_OFF_DOC_HANDLE);
	hdr.expected_rev = ns_host_read_be32(h + NS_HYBRID_HDR_OFF_EXPECTED_REV);
	hdr.payload_len  = ns_host_read_be32(h + NS_HYBRID_HDR_OFF_PAYLOAD_LEN);

	const size_t avail = len - NS_HYBRID_WIRE_MIN_FRAME_LEN;
	if ((size_t)hdr.payload_len != avail)
		return -1;

	if (out_hdr)
		*out_hdr = hdr;
	if (out_payload)
		*out_payload = avail > 0u ? (reinterpret_cast<const uint8_t *>(buf) + NS_HYBRID_WIRE_MIN_FRAME_LEN) : nullptr;
	if (out_payload_len)
		*out_payload_len = avail;
	return 1;
}

int ns_hybrid_dispatch_0xfe67_ex(
	const char *buf,
	size_t len,
	const Uc3GuestMemOps *mem_ops,
	const Uc3PeerPageFilter *unclassic_pages,
	uint32_t *out_d0,
	uint32_t *out_d1,
	uint32_t *out_d2,
	uint32_t *out_d3)
{
	if (!buf || len < NS_HYBRID_WIRE_PREFIX_LEN)
		return 0;
	if (memcmp(buf, NS_HYBRID_WIRE_PREFIX, NS_HYBRID_WIRE_PREFIX_LEN) != 0)
		return 0;

	if (out_d0) *out_d0 = 0u;
	if (out_d1) *out_d1 = 0u;
	if (out_d2) *out_d2 = 0u;
	if (out_d3) *out_d3 = 0u;

	if (!ns_hybrid_is_enabled()) {
		if (out_d0) *out_d0 = HYBRID_ERR_DISABLED;
		return 1;
	}

	NsHybridWireHeader hdr;
	const uint8_t *pl = nullptr;
	size_t pl_len = 0u;
	if (ns_hybrid_parse_envelope(buf, len, &hdr, &pl, &pl_len) != 1) {
		if (out_d0) *out_d0 = HYBRID_ERR_MALFORMED;
		return 1;
	}

	if (hdr.proto_major != NS_HYBRID_PROTO_MAJOR ||
	    hdr.proto_minor > NS_HYBRID_PROTO_V11_MINOR) {
		if (out_d0) *out_d0 = HYBRID_ERR_BAD_VERSION;
		return 1;
	}

	const uint32_t epoch = ns_hybrid_current_boot_epoch();
	if (hdr.op == NS_HYBRID_OP_HELLO) {
		if (hdr.boot_epoch != 0u && hdr.boot_epoch != epoch) {
			if (out_d0) *out_d0 = HYBRID_ERR_STALE_EPOCH;
			return 1;
		}
		if (hdr.flags != 0u || pl_len != NS_HYBRID_PL_HELLO_LEN) {
			if (out_d0) *out_d0 = HYBRID_ERR_MALFORMED;
			return 1;
		}
		if (out_d0) *out_d0 = NS_HYBRID_REPLY_OK_BASE | (HYBRID_CAPS_V11 & 0x7FFFu);
		if (out_d1) *out_d1 = ((uint32_t)NS_HYBRID_PROTO_MAJOR << 16) | NS_HYBRID_PROTO_V11_MINOR;
		if (out_d2) *out_d2 = epoch;
		if (out_d3) *out_d3 = NS_HYBRID_MAX_CHUNK_BYTES;
		return 1;
	}

	if (hdr.op < NS_HYBRID_OP_OPEN_BEGIN || hdr.op > NS_HYBRID_OP_GET_LAST_ERROR) {
		if (out_d0) *out_d0 = HYBRID_ERR_MALFORMED;
		return 1;
	}
	if (hdr.op >= NS_HYBRID_OP_SURFACE_OPEN && hdr.proto_minor < NS_HYBRID_PROTO_V11_MINOR) {
		if (out_d0) *out_d0 = HYBRID_ERR_BAD_VERSION;
		return 1;
	}

	std::lock_guard<std::mutex> lock(g_hybrid_backend_mu);
	/* Re-check boot_epoch under g_hybrid_backend_mu (covers direct callers outside
	 * HostServiceRegistry's lifecycle barrier). */
	const uint32_t locked_epoch = ns_hybrid_current_boot_epoch();
	if (hdr.boot_epoch != locked_epoch) {
		if (out_d0) *out_d0 = HYBRID_ERR_STALE_EPOCH;
		return 1;
	}
	if (!g_hybrid_backend) {
		if (out_d0) *out_d0 = HYBRID_ERR_DISABLED;
		return 1;
	}

	switch (hdr.op) {
	case NS_HYBRID_OP_OPEN_BEGIN: {
		if (hdr.flags != 0u || pl_len != NS_HYBRID_PL_OPEN_BEGIN_LEN || !pl) {
			if (out_d0) *out_d0 = HYBRID_ERR_MALFORMED;
			return 1;
		}
		const uint32_t man_addr = ns_host_read_be32(pl + NS_HYBRID_OB_OFF_MANIFEST_ADDR);
		const uint32_t man_len = ns_host_read_be32(pl + NS_HYBRID_OB_OFF_MANIFEST_LEN);
		const uint32_t pef_len = ns_host_read_be32(pl + NS_HYBRID_OB_OFF_PEF_LEN);
		const uint32_t payload_len = ns_host_read_be32(pl + NS_HYBRID_OB_OFF_PAYLOAD_LEN);
		if (man_len != NS_HYBRID_MANIFEST_HEADER_LEN) {
			if (out_d0) *out_d0 = HYBRID_ERR_MALFORMED;
			return 1;
		}
		std::vector<uint8_t> manifest;
		if (!hybrid_read_guest(mem_ops, unclassic_pages, man_addr, man_len, &manifest) ||
		    manifest.size() != NS_HYBRID_MANIFEST_HEADER_LEN) {
			if (out_d0) *out_d0 = HYBRID_ERR_FORBIDDEN_MEM;
			return 1;
		}
		assign_reply(
		    g_hybrid_backend->open_begin(locked_epoch, manifest.data(), pef_len, payload_len),
		    out_d0, out_d1, out_d2, out_d3);
		return 1;
	}
	case NS_HYBRID_OP_OPEN_CHUNK: {
		if ((hdr.flags & ~NS_HYBRID_FLAG_OPEN_CHUNK_PAYLOAD) != 0u ||
		    pl_len != NS_HYBRID_PL_OPEN_CHUNK_LEN || !pl) {
			if (out_d0) *out_d0 = HYBRID_ERR_MALFORMED;
			return 1;
		}
		const uint32_t offset = ns_host_read_be32(pl + NS_HYBRID_OC_OFF_OFFSET);
		const uint32_t buf_addr = ns_host_read_be32(pl + NS_HYBRID_OC_OFF_BUF_ADDR);
		const uint32_t chunk_len = ns_host_read_be32(pl + NS_HYBRID_OC_OFF_CHUNK_LEN);
		if (chunk_len > NS_HYBRID_MAX_CHUNK_BYTES) {
			if (out_d0) *out_d0 = HYBRID_ERR_OVERFLOW;
			return 1;
		}
		if (chunk_len == 0u) {
			if (out_d0) *out_d0 = HYBRID_ERR_MALFORMED;
			return 1;
		}
		std::vector<uint8_t> data;
		if (!hybrid_read_guest(mem_ops, unclassic_pages, buf_addr, chunk_len, &data)) {
			if (out_d0) *out_d0 = HYBRID_ERR_FORBIDDEN_MEM;
			return 1;
		}
		assign_reply(
		    g_hybrid_backend->open_chunk(
		        locked_epoch, hdr.session_id, hdr.session_gen, hdr.flags, offset, data.data(), chunk_len),
		    out_d0, out_d1, out_d2, out_d3);
		return 1;
	}
	case NS_HYBRID_OP_OPEN_COMMIT: {
		if (hdr.flags != 0u || pl_len != NS_HYBRID_PL_OPEN_COMMIT_LEN) {
			if (out_d0) *out_d0 = HYBRID_ERR_MALFORMED;
			return 1;
		}
		assign_reply(
		    g_hybrid_backend->open_commit(locked_epoch, hdr.session_id, hdr.session_gen),
		    out_d0, out_d1, out_d2, out_d3);
		return 1;
	}
	case NS_HYBRID_OP_SUBMIT: {
		if (hdr.flags != 0u || pl_len != NS_HYBRID_PL_SUBMIT_LEN || !pl) {
			if (out_d0) *out_d0 = HYBRID_ERR_MALFORMED;
			return 1;
		}
		const uint32_t app_op = ns_host_read_be32(pl + NS_HYBRID_SUB_OFF_APP_OP);
		const uint32_t req_addr = ns_host_read_be32(pl + NS_HYBRID_SUB_OFF_REQ_ADDR);
		const uint32_t req_len = ns_host_read_be32(pl + NS_HYBRID_SUB_OFF_REQ_LEN);
		if (req_len > NS_HYBRID_MAX_CHUNK_BYTES) {
			if (out_d0) *out_d0 = HYBRID_ERR_OVERFLOW;
			return 1;
		}
		std::vector<uint8_t> req_data;
		if (req_len > 0u &&
		    !hybrid_read_guest(mem_ops, unclassic_pages, req_addr, req_len, &req_data)) {
			if (out_d0) *out_d0 = HYBRID_ERR_FORBIDDEN_MEM;
			return 1;
		}
		assign_reply(
		    g_hybrid_backend->submit(
		        locked_epoch, hdr.session_id, hdr.session_gen,
		        hdr.request_id, hdr.doc_handle, hdr.expected_rev,
		        app_op, req_len > 0u ? req_data.data() : nullptr, req_len),
		    out_d0, out_d1, out_d2, out_d3);
		return 1;
	}
	case NS_HYBRID_OP_POLL: {
		if (hdr.flags != 0u || pl_len != NS_HYBRID_PL_POLL_LEN || !pl) {
			if (out_d0) *out_d0 = HYBRID_ERR_MALFORMED;
			return 1;
		}
		const uint32_t out_addr = ns_host_read_be32(pl + NS_HYBRID_POLL_OFF_OUT_ADDR);
		const uint32_t out_cap = ns_host_read_be32(pl + NS_HYBRID_POLL_OFF_OUT_CAP);
		if (out_cap > NS_HYBRID_POLL_MAX_CAP) {
			if (out_d0) *out_d0 = HYBRID_ERR_OVERFLOW;
			return 1;
		}
		const HybridBrokerReply reply =
		    g_hybrid_backend->poll(locked_epoch, hdr.session_id, hdr.session_gen, out_cap);
		if (!reply.guest_write_bytes.empty()) {
			if ((reply.d0 & NS_HYBRID_REPLY_STATUS_MASK) != NS_HYBRID_REPLY_OK_BASE) {
				if (out_d0) *out_d0 = HYBRID_ERR_INTERNAL;
				return 1;
			}
			if (reply.guest_write_bytes.size() > (size_t)out_cap) {
				if (out_d0) *out_d0 = HYBRID_ERR_OVERFLOW;
				return 1;
			}
			if (!hybrid_write_guest(
			        mem_ops, unclassic_pages, out_addr,
			        reply.guest_write_bytes.data(),
			        (uint32_t)reply.guest_write_bytes.size())) {
				if (out_d0) *out_d0 = HYBRID_ERR_FORBIDDEN_MEM;
				return 1;
			}
		}
		assign_reply(reply, out_d0, out_d1, out_d2, out_d3);
		return 1;
	}
	case NS_HYBRID_OP_STREAM_BEGIN: {
		if ((hdr.flags & ~NS_HYBRID_FLAG_STREAM_DOWNLOAD) != 0u ||
		    pl_len != NS_HYBRID_PL_STREAM_BEGIN_LEN || !pl) {
			if (out_d0) *out_d0 = HYBRID_ERR_MALFORMED;
			return 1;
		}
		const uint32_t kind = ns_host_read_be32(pl + NS_HYBRID_SB_OFF_KIND);
		const uint32_t total_bytes = ns_host_read_be32(pl + NS_HYBRID_SB_OFF_TOTAL_BYTES);
		const uint32_t meta_addr = ns_host_read_be32(pl + NS_HYBRID_SB_OFF_META_ADDR);
		const uint32_t meta_len = ns_host_read_be32(pl + NS_HYBRID_SB_OFF_META_LEN);
		if (meta_len > NS_HYBRID_MAX_STREAM_META_BYTES) {
			if (out_d0) *out_d0 = HYBRID_ERR_OVERFLOW;
			return 1;
		}
		std::vector<uint8_t> meta;
		if (meta_len > 0u &&
		    !hybrid_read_guest(mem_ops, unclassic_pages, meta_addr, meta_len, &meta)) {
			if (out_d0) *out_d0 = HYBRID_ERR_FORBIDDEN_MEM;
			return 1;
		}
		assign_reply(
		    g_hybrid_backend->stream_begin(
		        locked_epoch, hdr.session_id, hdr.session_gen, hdr.flags, hdr.doc_handle,
		        kind, total_bytes, meta_len > 0u ? meta.data() : nullptr, meta_len),
		    out_d0, out_d1, out_d2, out_d3);
		return 1;
	}
	case NS_HYBRID_OP_STREAM_CHUNK: {
		if ((hdr.flags & ~NS_HYBRID_FLAG_STREAM_DOWNLOAD) != 0u ||
		    pl_len != NS_HYBRID_PL_STREAM_CHUNK_LEN || !pl) {
			if (out_d0) *out_d0 = HYBRID_ERR_MALFORMED;
			return 1;
		}
		const uint32_t stream_id = ns_host_read_be32(pl + NS_HYBRID_SC_OFF_STREAM_ID);
		const uint32_t seq = ns_host_read_be32(pl + NS_HYBRID_SC_OFF_SEQ);
		const uint32_t buf_addr = ns_host_read_be32(pl + NS_HYBRID_SC_OFF_BUF_ADDR);
		const uint32_t chunk_len = ns_host_read_be32(pl + NS_HYBRID_SC_OFF_CHUNK_LEN);
		if ((hdr.flags & NS_HYBRID_FLAG_STREAM_DOWNLOAD) != 0u) {
			/* Download credit grant: seq carries grant_credits (1..4); no guest buffer. */
			if (buf_addr != 0u || chunk_len != 0u) {
				if (out_d0) *out_d0 = HYBRID_ERR_MALFORMED;
				return 1;
			}
			assign_reply(
			    g_hybrid_backend->stream_chunk(
			        locked_epoch, hdr.session_id, hdr.session_gen, hdr.flags,
			        stream_id, seq, nullptr, 0u),
			    out_d0, out_d1, out_d2, out_d3);
			return 1;
		}
		if (chunk_len > NS_HYBRID_MAX_CHUNK_BYTES) {
			if (out_d0) *out_d0 = HYBRID_ERR_OVERFLOW;
			return 1;
		}
		if (chunk_len == 0u) {
			if (out_d0) *out_d0 = HYBRID_ERR_MALFORMED;
			return 1;
		}
		std::vector<uint8_t> data;
		if (!hybrid_read_guest(mem_ops, unclassic_pages, buf_addr, chunk_len, &data)) {
			if (out_d0) *out_d0 = HYBRID_ERR_FORBIDDEN_MEM;
			return 1;
		}
		assign_reply(
		    g_hybrid_backend->stream_chunk(
		        locked_epoch, hdr.session_id, hdr.session_gen, hdr.flags,
		        stream_id, seq, data.data(), chunk_len),
		    out_d0, out_d1, out_d2, out_d3);
		return 1;
	}
	case NS_HYBRID_OP_STREAM_COMMIT: {
		if ((hdr.flags & ~NS_HYBRID_FLAG_STREAM_DOWNLOAD) != 0u ||
		    pl_len != NS_HYBRID_PL_STREAM_COMMIT_LEN || !pl) {
			if (out_d0) *out_d0 = HYBRID_ERR_MALFORMED;
			return 1;
		}
		const uint32_t stream_id = ns_host_read_be32(pl + NS_HYBRID_SCM_OFF_STREAM_ID);
		const uint32_t sha_addr = ns_host_read_be32(pl + NS_HYBRID_SCM_OFF_SHA256_ADDR);
		std::vector<uint8_t> sha;
		if (sha_addr != 0u &&
		    !hybrid_read_guest(mem_ops, unclassic_pages, sha_addr, NS_HYBRID_SHA256_LEN, &sha)) {
			if (out_d0) *out_d0 = HYBRID_ERR_FORBIDDEN_MEM;
			return 1;
		}
		assign_reply(
		    g_hybrid_backend->stream_commit(
		        locked_epoch, hdr.session_id, hdr.session_gen, hdr.flags, hdr.doc_handle,
		        stream_id, sha_addr != 0u ? sha.data() : nullptr),
		    out_d0, out_d1, out_d2, out_d3);
		return 1;
	}
	case NS_HYBRID_OP_VIEWPORT_OPEN: {
		if (hdr.flags != 0u || pl_len != NS_HYBRID_PL_VIEWPORT_OPEN_LEN || !pl) {
			if (out_d0) *out_d0 = HYBRID_ERR_MALFORMED;
			return 1;
		}
		const uint16_t w = ns_host_read_be16(pl + NS_HYBRID_VP_OFF_WIDTH);
		const uint16_t h = ns_host_read_be16(pl + NS_HYBRID_VP_OFF_HEIGHT);
		const uint16_t tile_size = ns_host_read_be16(pl + NS_HYBRID_VP_OFF_TILE_SIZE);
		const uint16_t max_inflight = ns_host_read_be16(pl + NS_HYBRID_VP_OFF_MAX_INFLIGHT);
		if (w == 0u || h == 0u || tile_size != NS_HYBRID_TILE_WIDTH ||
		    max_inflight == 0u || max_inflight > NS_HYBRID_TILE_MAX_IN_FLIGHT) {
			if (out_d0) *out_d0 = HYBRID_ERR_MALFORMED;
			return 1;
		}
		assign_reply(
		    g_hybrid_backend->viewport_open(
		        locked_epoch, hdr.session_id, hdr.session_gen, w, h, tile_size, max_inflight),
		    out_d0, out_d1, out_d2, out_d3);
		return 1;
	}
	case NS_HYBRID_OP_TILE_ACK: {
		if (hdr.flags != 0u || pl_len != NS_HYBRID_PL_TILE_ACK_LEN || !pl) {
			if (out_d0) *out_d0 = HYBRID_ERR_MALFORMED;
			return 1;
		}
		const uint32_t viewport_gen = ns_host_read_be32(pl + NS_HYBRID_TA_OFF_VIEWPORT_GEN);
		const uint32_t tile_seq = ns_host_read_be32(pl + NS_HYBRID_TA_OFF_TILE_SEQ);
		if (hdr.viewport_gen != 0u && hdr.viewport_gen != viewport_gen) {
			if (out_d0) *out_d0 = HYBRID_ERR_MALFORMED;
			return 1;
		}
		assign_reply(
		    g_hybrid_backend->tile_ack(
		        locked_epoch, hdr.session_id, hdr.session_gen, viewport_gen, tile_seq),
		    out_d0, out_d1, out_d2, out_d3);
		return 1;
	}
	case NS_HYBRID_OP_CANCEL: {
		if (hdr.flags != 0u || pl_len != NS_HYBRID_PL_CANCEL_LEN || !pl) {
			if (out_d0) *out_d0 = HYBRID_ERR_MALFORMED;
			return 1;
		}
		const uint32_t target_req_id = ns_host_read_be32(pl + NS_HYBRID_CAN_OFF_TARGET_REQ);
		assign_reply(
		    g_hybrid_backend->cancel(
		        locked_epoch, hdr.session_id, hdr.session_gen, target_req_id),
		    out_d0, out_d1, out_d2, out_d3);
		return 1;
	}
	case NS_HYBRID_OP_CLOSE: {
		if (hdr.flags != 0u || pl_len != NS_HYBRID_PL_CLOSE_LEN) {
			if (out_d0) *out_d0 = HYBRID_ERR_MALFORMED;
			return 1;
		}
		assign_reply(
		    g_hybrid_backend->close_session(locked_epoch, hdr.session_id, hdr.session_gen),
		    out_d0, out_d1, out_d2, out_d3);
		return 1;
	}
	case NS_HYBRID_OP_RENDER_TILE: {
		if (hdr.flags != 0u || pl_len != NS_HYBRID_PL_RENDER_TILE_LEN || !pl) {
			if (out_d0) *out_d0 = HYBRID_ERR_MALFORMED;
			return 1;
		}
		const int32_t x = (int32_t)ns_host_read_be32(pl + NS_HYBRID_RT_OFF_X);
		const int32_t y = (int32_t)ns_host_read_be32(pl + NS_HYBRID_RT_OFF_Y);
		const uint16_t w = ns_host_read_be16(pl + NS_HYBRID_RT_OFF_WIDTH);
		const uint16_t h = ns_host_read_be16(pl + NS_HYBRID_RT_OFF_HEIGHT);
		if (w == 0u || w > NS_HYBRID_TILE_WIDTH ||
		    h == 0u || h > NS_HYBRID_TILE_HEIGHT) {
			if (out_d0) *out_d0 = HYBRID_ERR_MALFORMED;
			return 1;
		}
		assign_reply(
		    g_hybrid_backend->render_tile(
		        locked_epoch, hdr.session_id, hdr.session_gen, hdr.viewport_gen,
		        hdr.request_id, hdr.doc_handle, x, y, w, h),
		    out_d0, out_d1, out_d2, out_d3);
		return 1;
	}
	case NS_HYBRID_OP_SURFACE_OPEN: {
		if (hdr.flags != 0u || pl_len != NS_HYBRID_PL_SURFACE_OPEN_LEN || !pl) {
			if (out_d0) *out_d0 = HYBRID_ERR_MALFORMED;
			return 1;
		}
		uint32_t w = ns_host_read_be32(pl + NS_HYBRID_SO_OFF_WIDTH);
		uint32_t h = ns_host_read_be32(pl + NS_HYBRID_SO_OFF_HEIGHT);
		if (w < NS_HYBRID_SURFACE_MIN_W) w = NS_HYBRID_SURFACE_MIN_W;
		if (w > NS_HYBRID_SURFACE_MAX_W) w = NS_HYBRID_SURFACE_MAX_W;
		if (h < NS_HYBRID_SURFACE_MIN_H) h = NS_HYBRID_SURFACE_MIN_H;
		if (h > NS_HYBRID_SURFACE_MAX_H) h = NS_HYBRID_SURFACE_MAX_H;
		assign_reply(
		    g_hybrid_backend->surface_open(
		        locked_epoch, hdr.session_id, hdr.session_gen, w, h),
		    out_d0, out_d1, out_d2, out_d3);
		return 1;
	}
	case NS_HYBRID_OP_SURFACE_RENDER: {
		if (hdr.flags != 0u || pl_len != NS_HYBRID_PL_SURFACE_RENDER_LEN || !pl) {
			if (out_d0) *out_d0 = HYBRID_ERR_MALFORMED;
			return 1;
		}
		const int32_t arg0 = (int32_t)ns_host_read_be32(pl + NS_HYBRID_SR_OFF_ARG0);
		const int32_t arg1 = (int32_t)ns_host_read_be32(pl + NS_HYBRID_SR_OFF_ARG1);
		const uint32_t ts_ms = ns_host_read_be32(pl + NS_HYBRID_SR_OFF_TS_MS);
		assign_reply(
		    g_hybrid_backend->surface_render(
		        locked_epoch, hdr.session_id, hdr.session_gen, hdr.viewport_gen,
		        hdr.request_id, hdr.doc_handle, arg0, arg1, ts_ms),
		    out_d0, out_d1, out_d2, out_d3);
		return 1;
	}
	case NS_HYBRID_OP_SURFACE_ACQUIRE: {
		if (hdr.flags != 0u || pl_len != NS_HYBRID_PL_SURFACE_ACQUIRE_LEN || !pl) {
			if (out_d0) *out_d0 = HYBRID_ERR_MALFORMED;
			return 1;
		}
		const uint32_t dst_addr = ns_host_read_be32(pl + NS_HYBRID_SA_OFF_DST_ADDR);
		const uint32_t dst_rowbytes = ns_host_read_be32(pl + NS_HYBRID_SA_OFF_DST_ROWBYTES);
		const uint32_t packed_wh = ns_host_read_be32(pl + NS_HYBRID_SA_OFF_PACKED_WH);
		const uint32_t last_seq = ns_host_read_be32(pl + NS_HYBRID_SA_OFF_LAST_SEQ);
		const uint32_t req_w = packed_wh >> 16;
		const uint32_t req_h = packed_wh & 0xFFFFu;
		if (req_w == 0u || req_h == 0u ||
		    req_w > NS_HYBRID_SURFACE_MAX_W || req_h > NS_HYBRID_SURFACE_MAX_H) {
			if (out_d0) *out_d0 = HYBRID_ERR_MALFORMED;
			return 1;
		}
		const uint64_t row_bytes = (uint64_t)req_w * 4ull;
		if ((uint64_t)dst_rowbytes < row_bytes) {
			if (out_d0) *out_d0 = HYBRID_ERR_MALFORMED;
			return 1;
		}
		const uint64_t total_span = (uint64_t)(req_h - 1u) * (uint64_t)dst_rowbytes + row_bytes;
		if (total_span == 0u || total_span > UINT32_MAX) {
			if (out_d0) *out_d0 = HYBRID_ERR_FORBIDDEN_MEM;
			return 1;
		}
		std::vector<HostGuestChunk> chunks;
		if (!ns_host_guest_collect_write_chunks(
		        mem_ops, unclassic_pages, dst_addr, (uint32_t)total_span,
		        hybrid_mem_policy(), &chunks)) {
			if (out_d0) *out_d0 = HYBRID_ERR_FORBIDDEN_MEM;
			return 1;
		}
		assign_reply(
		    g_hybrid_backend->surface_acquire(
		        locked_epoch, hdr.session_id, hdr.session_gen, hdr.viewport_gen,
		        req_w, req_h, dst_rowbytes, last_seq,
		        chunks.empty() ? nullptr : chunks.data(), chunks.size()),
		    out_d0, out_d1, out_d2, out_d3);
		return 1;
	}
	case NS_HYBRID_OP_GET_LAST_ERROR: {
		if (hdr.flags != 0u || pl_len != NS_HYBRID_PL_GET_LAST_ERROR_LEN || !pl) {
			if (out_d0) *out_d0 = HYBRID_ERR_MALFORMED;
			return 1;
		}
		const uint32_t out_addr = ns_host_read_be32(pl + NS_HYBRID_GLE_OFF_OUT_ADDR);
		const uint32_t raw_cap = ns_host_read_be32(pl + NS_HYBRID_GLE_OFF_OUT_CAP);
		const uint32_t out_cap = raw_cap > NS_HYBRID_DIAG_ERR_MAX_LEN
		    ? NS_HYBRID_DIAG_ERR_MAX_LEN : raw_cap;
		const HybridBrokerReply reply =
		    g_hybrid_backend->get_last_error(
		        locked_epoch, hdr.session_id, hdr.session_gen, out_cap);
		if (!reply.guest_write_bytes.empty()) {
			if ((reply.d0 & NS_HYBRID_REPLY_STATUS_MASK) != NS_HYBRID_REPLY_OK_BASE) {
				if (out_d0) *out_d0 = HYBRID_ERR_INTERNAL;
				return 1;
			}
			if (reply.guest_write_bytes.size() > (size_t)out_cap) {
				if (out_d0) *out_d0 = HYBRID_ERR_OVERFLOW;
				return 1;
			}
			if (!hybrid_write_guest(
			        mem_ops, unclassic_pages, out_addr,
			        reply.guest_write_bytes.data(),
			        (uint32_t)reply.guest_write_bytes.size())) {
				if (out_d0) *out_d0 = HYBRID_ERR_FORBIDDEN_MEM;
				return 1;
			}
		}
		assign_reply(reply, out_d0, out_d1, out_d2, out_d3);
		return 1;
	}
	default:
		if (out_d0) *out_d0 = HYBRID_ERR_MALFORMED;
		return 1;
	}
}

extern "C" int ns_hybrid_dispatch_0xfe67(
	const char *buf,
	size_t len,
	uint32_t *out_d0,
	uint32_t *out_d1,
	uint32_t *out_d2,
	uint32_t *out_d3)
{
	return ns_hybrid_dispatch_0xfe67_ex(buf, len, nullptr, nullptr, out_d0, out_d1, out_d2, out_d3);
}
