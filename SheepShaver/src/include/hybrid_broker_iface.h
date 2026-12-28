#ifndef HYBRID_BROKER_IFACE_H
#define HYBRID_BROKER_IFACE_H

#include "hybrid_abi.h"

#include <cstddef>
#include <cstdint>
#include <vector>

struct HostGuestChunk;

struct HybridBrokerReply {
	uint32_t d0 = 0;
	uint32_t d1 = 0;
	uint32_t d2 = 0;
	uint32_t d3 = 0;
	std::vector<uint8_t> guest_write_bytes;
};

class HybridBrokerBackend {
public:
	virtual ~HybridBrokerBackend() = default;
	virtual HybridBrokerReply open_begin(uint32_t boot_epoch, const uint8_t manifest[220], uint32_t pef_len, uint32_t payload_len) = 0;
	virtual HybridBrokerReply open_chunk(uint32_t boot_epoch, uint32_t session_id, uint32_t session_gen, uint16_t flags, uint32_t offset, const uint8_t *data, uint32_t len) = 0;
	virtual HybridBrokerReply open_commit(uint32_t boot_epoch, uint32_t session_id, uint32_t session_gen) = 0;
	virtual HybridBrokerReply submit(uint32_t boot_epoch, uint32_t session_id, uint32_t session_gen, uint32_t req_id, uint32_t doc_handle, uint32_t expected_rev, uint32_t app_op, const uint8_t *req_data, uint32_t req_len) = 0;
	virtual HybridBrokerReply poll(uint32_t boot_epoch, uint32_t session_id, uint32_t session_gen, uint32_t out_cap) = 0;
	virtual HybridBrokerReply stream_begin(uint32_t boot_epoch, uint32_t session_id, uint32_t session_gen, uint16_t flags, uint32_t doc_handle, uint32_t kind, uint32_t total_bytes, const uint8_t *meta, uint32_t meta_len) = 0;
	virtual HybridBrokerReply stream_chunk(uint32_t boot_epoch, uint32_t session_id, uint32_t session_gen, uint16_t flags, uint32_t stream_id, uint32_t seq, const uint8_t *data, uint32_t len) = 0;
	virtual HybridBrokerReply stream_commit(uint32_t boot_epoch, uint32_t session_id, uint32_t session_gen, uint16_t flags, uint32_t doc_handle, uint32_t stream_id, const uint8_t *sha256_32) = 0;
	virtual HybridBrokerReply viewport_open(uint32_t boot_epoch, uint32_t session_id, uint32_t session_gen, uint16_t w, uint16_t h, uint16_t tile_size, uint16_t max_inflight) = 0;
	virtual HybridBrokerReply tile_ack(uint32_t boot_epoch, uint32_t session_id, uint32_t session_gen, uint32_t viewport_gen, uint32_t tile_seq) = 0;
	virtual HybridBrokerReply render_tile(uint32_t boot_epoch, uint32_t session_id, uint32_t session_gen, uint32_t viewport_gen, uint32_t req_id, uint32_t doc_handle, int32_t x, int32_t y, uint16_t w, uint16_t h) = 0;
	virtual HybridBrokerReply cancel(uint32_t boot_epoch, uint32_t session_id, uint32_t session_gen, uint32_t target_req_id) = 0;
	virtual HybridBrokerReply close_session(uint32_t boot_epoch, uint32_t session_id, uint32_t session_gen) = 0;
	/* Additive 1.1 surface and diagnostics operations. */
	virtual HybridBrokerReply surface_open(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) {
		return {HYBRID_ERR_BAD_VERSION, 0u, 0u, 0u, {}};
	}
	virtual HybridBrokerReply surface_render(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, int32_t, int32_t, uint32_t) {
		return {HYBRID_ERR_BAD_VERSION, 0u, 0u, 0u, {}};
	}
	virtual HybridBrokerReply surface_acquire(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, const HostGuestChunk *, size_t) {
		return {HYBRID_ERR_BAD_VERSION, 0u, 0u, 0u, {}};
	}
	virtual HybridBrokerReply get_last_error(uint32_t, uint32_t, uint32_t, uint32_t) {
		return {HYBRID_ERR_BAD_VERSION, 0u, 0u, 0u, {}};
	}
	virtual void reset_all_sessions(uint32_t new_boot_epoch) = 0;
	virtual bool has_active_sessions() const = 0;
};

#endif /* HYBRID_BROKER_IFACE_H */
