/*
 * webview_broker_iface.h - Abstract backend seam for SHEEP-WEBVIEW v1.0.
 *
 * The bridge validates every guest pointer and 4 KiB page before calling into
 * a backend. Backends operate only on host buffers or validated writable
 * WebViewGuestChunk spans and never dereference raw guest addresses.
 */
#ifndef WEBVIEW_BROKER_IFACE_H
#define WEBVIEW_BROKER_IFACE_H

#include <cstddef>
#include <cstdint>

#include "host_guest_mem.h"

using WebViewGuestChunk = HostGuestChunk;

struct WebViewReply {
	uint32_t d0 = 0;
	uint32_t d1 = 0;
	uint32_t d2 = 0;
	uint32_t d3 = 0;
};

class WebViewBrokerBackend {
public:
	virtual ~WebViewBrokerBackend() = default;
	virtual uint32_t caps() const = 0;
	virtual bool has_active_tabs() const = 0;
	virtual void reset_on_guest_restart() = 0;
	virtual WebViewReply open_tab(uint16_t w, uint16_t h, const char *url, uint32_t url_len) = 0;
	virtual WebViewReply close_tab(uint16_t tab_id) = 0;
	virtual WebViewReply navigate(uint16_t tab_id, const char *url, uint32_t url_len) = 0;
	virtual WebViewReply nav_action(uint16_t tab_id, uint32_t action) = 0;
	virtual WebViewReply resize(uint16_t tab_id, uint16_t w, uint16_t h) = 0;
	virtual WebViewReply set_visible(uint16_t tab_id, bool visible) = 0;
	virtual WebViewReply mouse(uint16_t tab_id, uint16_t kind, uint16_t modifiers, int16_t x, int16_t y) = 0;
	virtual WebViewReply scroll(uint16_t tab_id, int16_t x, int16_t y, int16_t dx, int16_t dy) = 0;
	virtual WebViewReply key(uint16_t tab_id, uint16_t kind, uint16_t modifiers, uint16_t vkey, uint16_t ch) = 0;
	virtual WebViewReply get_state(uint16_t tab_id, uint8_t *out_buf, uint32_t out_cap, uint32_t *out_written) = 0;
	// Bridge calls with validated writable destination chunks covering [0, dst_rowbytes * dst_h).
	virtual WebViewReply acquire_frame(uint16_t tab_id, uint32_t dst_rowbytes, uint16_t dst_w, uint16_t dst_h,
	                                   uint32_t last_seen_seq, const WebViewGuestChunk *chunks, size_t chunk_count) = 0;
};

#endif /* WEBVIEW_BROKER_IFACE_H */
