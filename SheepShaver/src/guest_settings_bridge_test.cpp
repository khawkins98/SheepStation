/*
 * guest_settings_bridge_test.cpp — Offline C++ unit tests for Issue #35.
 *
 * Verifies:
 * 1. Exact allowlist enforcement for sections, toggles, RAM tiers, and VM
 *    renames; unknown keys, invalid sections, out-of-range values, control
 *    bytes, and embedded NULs are rejected and consumed (never leak to nogui
 *    WarningAlert).
 * 2. Pre-queue rate limiting: open_section enforces >=1500 ms cooldown and
 *    toggles/rename/ram share the token bucket (cap 4, refill 1/500 ms).
 * 3. Status reads return packed d0..d3 (including running RAM, ram_allowed_mask,
 *    and name_gen), clamp bounds, apply engine live overlays, and disable
 *    interactive capability flags when no Tauri subscriber is connected.
 * 4. Chunked VM name reads return exact MacRoman bytes in d1..d3 with zero
 *    guest RAM writes, and MacRoman <-> UTF-8 conversion roundtrips cleanly.
 */
#include "include/guest_settings_bridge.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

struct EmittedEvent {
	std::string kind;
	std::string target;
	int value;
	std::string value_str;
};

static std::vector<EmittedEvent> g_emitted;

static int mock_emit(const char *kind, const char *target, int value, const char *value_str) {
	g_emitted.push_back(EmittedEvent{
		kind ? kind : "",
		target ? target : "",
		value,
		value_str ? value_str : ""
	});
	return 1;
}

static std::string read_full_name_via_chunks(void) {
	std::string out;
	for (unsigned chunk = 0; chunk < NS_GS_NAME_MAX_CHUNKS; ++chunk) {
		uint32_t regs[4] = {0, 0, 0, 0};
		char cmd[48];
		snprintf(cmd, sizeof(cmd), "[SHEEPSTATION-SETTINGS]name:%u", chunk);
		assert(ns_guest_settings_dispatch(cmd, strlen(cmd), 1, nullptr, 1000, mock_emit,
		                                  &regs[0], &regs[1], &regs[2], &regs[3]) == 1);
		assert((regs[0] & 0xffff0000u) == NS_GS_NAME_HEADER);
		const unsigned total_len = (regs[0] >> 8) & 0xffu;
		const unsigned chunk_len = regs[0] & 0xffu;
		for (unsigned i = 0; i < chunk_len; ++i) {
			const uint32_t word = regs[1 + (i / 4)];
			const unsigned shift = 24u - 8u * (i % 4u);
			out.push_back(static_cast<char>((word >> shift) & 0xffu));
		}
		if (out.size() >= total_len)
			break;
	}
	return out;
}

static void test_parser_allowlists(void) {
	NsGuestSettingsRequest req;

	/* Unrelated DebugStr strings are NOT ours. */
	assert(ns_guest_settings_parse_request("hello", 5, &req) == 0);
	assert(req.kind == NS_GS_REQ_NOT_OURS);
	assert(ns_guest_settings_parse_request("[VM-STATE]foo", 13, &req) == 0);
	assert(ns_guest_settings_parse_request("[SHEEPSTATION-ACTION]devices.classicsoftware", 44, &req) == 0);

	/* Valid status and name chunk reads */
	const char *s = "[SHEEPSTATION-SETTINGS]status";
	assert(ns_guest_settings_parse_request(s, strlen(s), &req) == 1);
	assert(req.kind == NS_GS_REQ_STATUS);

	for (int c = 0; c < (int)NS_GS_NAME_MAX_CHUNKS; ++c) {
		std::string msg = std::string("[SHEEPSTATION-SETTINGS]name:") + std::to_string(c);
		assert(ns_guest_settings_parse_request(msg.c_str(), msg.size(), &req) == 1);
		assert(req.kind == NS_GS_REQ_READ_NAME);
		assert(req.value == c);
	}
	assert(ns_guest_settings_parse_request("[SHEEPSTATION-SETTINGS]name:6", 29, &req) == 1);
	assert(req.kind == NS_GS_REQ_REJECTED);

	/* All 10 allowlisted ALL_SETTINGS_SECTIONS keys */
	const char *sections[] = {
		"general", "display", "input", "network", "sound",
		"shared-folder", "memory", "system-disk", "work-disk", "optical"
	};
	for (size_t i = 0; i < sizeof(sections) / sizeof(sections[0]); ++i) {
		std::string msg = std::string("[SHEEPSTATION-SETTINGS]open:") + sections[i];
		assert(ns_guest_settings_parse_request(msg.c_str(), msg.size(), &req) == 1);
		assert(req.kind == NS_GS_REQ_OPEN_SECTION);
		assert(strcmp(req.target, sections[i]) == 0);
		assert(req.value == -1);
	}

	/* Rejected sections (must still return 1 so OP_DEBUG_STR consumes them!) */
	const char *bad_sections[] = {
		"[SHEEPSTATION-SETTINGS]open:",
		"[SHEEPSTATION-SETTINGS]open:printer",
		"[SHEEPSTATION-SETTINGS]open:debug",
		"[SHEEPSTATION-SETTINGS]open:advanced",
		"[SHEEPSTATION-SETTINGS]open:compatibility",
		"[SHEEPSTATION-SETTINGS]open:NETWORK",
		"[SHEEPSTATION-SETTINGS]open:network ",
		"[SHEEPSTATION-SETTINGS]open:../network",
		"[SHEEPSTATION-SETTINGS]open:network?vm=other",
		"[SHEEPSTATION-SETTINGS]open:https://example.com",
		"[SHEEPSTATION-SETTINGS]unknown",
		"[SHEEPSTATION-SETTINGS]",
	};
	for (size_t i = 0; i < sizeof(bad_sections) / sizeof(bad_sections[0]); ++i) {
		assert(ns_guest_settings_parse_request(bad_sections[i], strlen(bad_sections[i]), &req) == 1);
		assert(req.kind == NS_GS_REQ_REJECTED);
	}

	/* Embedded NUL rejected and consumed */
	const char nul_msg[] = "[SHEEPSTATION-SETTINGS]open:network\0extra";
	assert(ns_guest_settings_parse_request(nul_msg, sizeof(nul_msg) - 1, &req) == 1);
	assert(req.kind == NS_GS_REQ_REJECTED);

	/* Valid toggles */
	const char *toggles[] = {"audio_mute", "resolution_lock", "printer_open_preview"};
	for (size_t i = 0; i < sizeof(toggles) / sizeof(toggles[0]); ++i) {
		for (int v = 0; v <= 1; ++v) {
			std::string msg = std::string("[SHEEPSTATION-SETTINGS]toggle:") + toggles[i] + (v ? ":1" : ":0");
			assert(ns_guest_settings_parse_request(msg.c_str(), msg.size(), &req) == 1);
			assert(req.kind == NS_GS_REQ_SET_TOGGLE);
			assert(strcmp(req.target, toggles[i]) == 0);
			assert(req.value == v);
		}
	}

	/* Rejected toggles */
	const char *bad_toggles[] = {
		"[SHEEPSTATION-SETTINGS]toggle:noclipboard:1",
		"[SHEEPSTATION-SETTINGS]toggle:mousegrabscale:1",
		"[SHEEPSTATION-SETTINGS]toggle:dynamic_resize:1",
		"[SHEEPSTATION-SETTINGS]toggle:audio_mute:2",
		"[SHEEPSTATION-SETTINGS]toggle:audio_mute:true",
		"[SHEEPSTATION-SETTINGS]toggle:audio_mute:",
		"[SHEEPSTATION-SETTINGS]toggle:audio_mute",
		"[SHEEPSTATION-SETTINGS]toggle::1",
		"[SHEEPSTATION-SETTINGS]toggle:audio_mute:0:1",
	};
	for (size_t i = 0; i < sizeof(bad_toggles) / sizeof(bad_toggles[0]); ++i) {
		assert(ns_guest_settings_parse_request(bad_toggles[i], strlen(bad_toggles[i]), &req) == 1);
		assert(req.kind == NS_GS_REQ_REJECTED);
	}

	/* Valid RAM sizes */
	const int valid_ram[] = {64, 128, 256, 512};
	for (int mb : valid_ram) {
		std::string msg = std::string("[SHEEPSTATION-SETTINGS]ram:") + std::to_string(mb);
		assert(ns_guest_settings_parse_request(msg.c_str(), msg.size(), &req) == 1);
		assert(req.kind == NS_GS_REQ_SET_RAM_MB);
		assert(req.value == mb);
	}
	const char *bad_ram[] = {
		"[SHEEPSTATION-SETTINGS]ram:",
		"[SHEEPSTATION-SETTINGS]ram:32",
		"[SHEEPSTATION-SETTINGS]ram:192",
		"[SHEEPSTATION-SETTINGS]ram:1024",
		"[SHEEPSTATION-SETTINGS]ram:256M",
		"[SHEEPSTATION-SETTINGS]ram:0256",
	};
	for (const char *m : bad_ram) {
		assert(ns_guest_settings_parse_request(m, strlen(m), &req) == 1);
		assert(req.kind == NS_GS_REQ_REJECTED);
	}

	/* Valid VM rename (trims spaces, converts MacRoman 0xD5 -> UTF-8 right single quote) */
	std::string mac_rename = std::string("[SHEEPSTATION-SETTINGS]rename:  Ken") + "\xd5" + "s Power Mac  ";
	assert(ns_guest_settings_parse_request(mac_rename.data(), mac_rename.size(), &req) == 1);
	assert(req.kind == NS_GS_REQ_SET_VM_NAME);
	assert(std::string(req.text) == "Ken\xe2\x80\x99s Power Mac");

	/* Rejected VM renames: empty, whitespace-only, >63 chars, control chars */
	std::string too_long = std::string("[SHEEPSTATION-SETTINGS]rename:") + std::string(64, 'A');
	const char *bad_renames[] = {
		"[SHEEPSTATION-SETTINGS]rename:",
		"[SHEEPSTATION-SETTINGS]rename:    ",
		"[SHEEPSTATION-SETTINGS]rename:\xca\xca",
		"[SHEEPSTATION-SETTINGS]rename:Bad\nName",
		"[SHEEPSTATION-SETTINGS]rename:Bad\tName",
		"[SHEEPSTATION-SETTINGS]rename:Bad\x7fName",
	};
	for (const char *m : bad_renames) {
		assert(ns_guest_settings_parse_request(m, strlen(m), &req) == 1);
		assert(req.kind == NS_GS_REQ_REJECTED);
	}
	assert(ns_guest_settings_parse_request(too_long.c_str(), too_long.size(), &req) == 1);
	assert(req.kind == NS_GS_REQ_REJECTED);

	/* Valid guest-tools-installed status reports */
	const char *gt_full = "[SHEEPSTATION-SETTINGS]guest-tools-installed disc=7 cert=1 tz=1";
	assert(ns_guest_settings_parse_request(gt_full, strlen(gt_full), &req) == 1);
	assert(req.kind == NS_GS_REQ_GUEST_TOOLS_INSTALLED);
	assert(strcmp(req.target, "guest_tools") == 0);
	assert(req.value == -1);
	assert(strcmp(req.text, "disc=7 cert=1 tz=1") == 0);

	const char *gt_reordered = "[SHEEPSTATION-SETTINGS]guest-tools-installed tz=0 cert=1 disc=0";
	assert(ns_guest_settings_parse_request(gt_reordered, strlen(gt_reordered), &req) == 1);
	assert(req.kind == NS_GS_REQ_GUEST_TOOLS_INSTALLED);
	assert(strcmp(req.text, "disc=0 cert=1 tz=0") == 0);

	/* Rejected guest-tools-installed payloads (unknown keys, malformed versions/bools, oversized) */
	std::string gt_oversized = std::string("[SHEEPSTATION-SETTINGS]guest-tools-installed disc=7 cert=1 tz=1 ") +
	                           std::string(80, 'x');
	const char *bad_gt[] = {
		"[SHEEPSTATION-SETTINGS]guest-tools-installed",
		"[SHEEPSTATION-SETTINGS]guest-tools-installed ",
		"[SHEEPSTATION-SETTINGS]guest-tools-installed disc=7 cert=1",
		"[SHEEPSTATION-SETTINGS]guest-tools-installed disc=7 cert=1 tz=1 extra=1",
		"[SHEEPSTATION-SETTINGS]guest-tools-installed disc=7 disc=8 cert=1 tz=1",
		"[SHEEPSTATION-SETTINGS]guest-tools-installed disc= cert=1 tz=1",
		"[SHEEPSTATION-SETTINGS]guest-tools-installed disc=-1 cert=1 tz=1",
		"[SHEEPSTATION-SETTINGS]guest-tools-installed disc=07 cert=1 tz=1",
		"[SHEEPSTATION-SETTINGS]guest-tools-installed disc=abc cert=1 tz=1",
		"[SHEEPSTATION-SETTINGS]guest-tools-installed disc=65536 cert=1 tz=1",
		"[SHEEPSTATION-SETTINGS]guest-tools-installed disc=1.2 cert=1 tz=1",
		"[SHEEPSTATION-SETTINGS]guest-tools-installed disc=7 cert=2 tz=1",
		"[SHEEPSTATION-SETTINGS]guest-tools-installed disc=7 cert=1 tz=true",
		"[SHEEPSTATION-SETTINGS]guest-tools-installed disc=7  cert=1 tz=1",
		"[SHEEPSTATION-SETTINGS]guest-tools-installed disc=7 cert=1 tz=1 ",
	};
	for (const char *m : bad_gt) {
		assert(ns_guest_settings_parse_request(m, strlen(m), &req) == 1);
		assert(req.kind == NS_GS_REQ_REJECTED);
	}
	assert(ns_guest_settings_parse_request(gt_oversized.c_str(), gt_oversized.size(), &req) == 1);
	assert(req.kind == NS_GS_REQ_REJECTED);

	/* Capability and timezone / tzname queries */
	assert(ns_guest_settings_parse_request("[SHEEPSTATION-SETTINGS]capability", 33, &req) == 1);
	assert(req.kind == NS_GS_REQ_CAPABILITY);

	const char *bad_cap[] = {
		"[SHEEPSTATION-SETTINGS]capability:1",
		"[SHEEPSTATION-SETTINGS]capability ",
		"[SHEEPSTATION-SETTINGS]capabilities",
	};
	for (const char *m : bad_cap) {
		assert(ns_guest_settings_parse_request(m, strlen(m), &req) == 1);
		assert(req.kind == NS_GS_REQ_REJECTED);
	}

	assert(ns_guest_settings_parse_request("[SHEEPSTATION-SETTINGS]timezone", 31, &req) == 1);
	assert(req.kind == NS_GS_REQ_TIMEZONE);

	for (int c = 0; c < (int)NS_GS_TZNAME_MAX_CHUNKS; ++c) {
		std::string msg = std::string("[SHEEPSTATION-SETTINGS]tzname:") + std::to_string(c);
		assert(ns_guest_settings_parse_request(msg.c_str(), msg.size(), &req) == 1);
		assert(req.kind == NS_GS_REQ_TZNAME);
		assert(req.value == c);
	}

	const char *bad_tz[] = {
		"[SHEEPSTATION-SETTINGS]timezone:1",
		"[SHEEPSTATION-SETTINGS]timezone ",
		"[SHEEPSTATION-SETTINGS]tzname:",
		"[SHEEPSTATION-SETTINGS]tzname:3",
		"[SHEEPSTATION-SETTINGS]tzname:-1",
		"[SHEEPSTATION-SETTINGS]tzname:00",
		"[SHEEPSTATION-SETTINGS]tzname:a",
	};
	for (const char *m : bad_tz) {
		assert(ns_guest_settings_parse_request(m, strlen(m), &req) == 1);
		assert(req.kind == NS_GS_REQ_REJECTED);
	}
}

static void test_pre_queue_rate_limits(void) {
	ns_guest_settings_reset_for_test();
	g_emitted.clear();

	uint32_t d0 = 99, d1 = 99, d2 = 99, d3 = 99;
	const char *open_net = "[SHEEPSTATION-SETTINGS]open:network";

	/* Without subscriber, rejected and never emitted. */
	assert(ns_guest_settings_dispatch(open_net, strlen(open_net), 0, nullptr, 1000, mock_emit, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == NS_GS_RESULT_REJECTED);
	assert(g_emitted.empty());

	/* First open accepted at t=1000. */
	assert(ns_guest_settings_dispatch(open_net, strlen(open_net), 1, nullptr, 1000, mock_emit, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == NS_GS_RESULT_ACCEPTED);
	assert(g_emitted.size() == 1);
	assert(g_emitted[0].kind == "open_section" && g_emitted[0].target == "network" && g_emitted[0].value == -1);

	/* Rapid 500x flood within 1499 ms must NOT reach mock_emit / ns_rpc_event_queue! */
	for (int i = 1; i <= 500; ++i) {
		assert(ns_guest_settings_dispatch(open_net, strlen(open_net), 1, nullptr, 1000 + i, mock_emit, &d0, &d1, &d2, &d3) == 1);
		assert(d0 == NS_GS_RESULT_RATE_LIMITED);
	}
	assert(g_emitted.size() == 1);

	/* At t=2499 still rate-limited; at t=2500 (>= 1500 ms later) accepted again. */
	assert(ns_guest_settings_dispatch(open_net, strlen(open_net), 1, nullptr, 2499, mock_emit, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == NS_GS_RESULT_RATE_LIMITED);
	assert(ns_guest_settings_dispatch(open_net, strlen(open_net), 1, nullptr, 2500, mock_emit, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == NS_GS_RESULT_ACCEPTED);
	assert(g_emitted.size() == 2);

	/* Toggle token bucket is independent of open cooldown: burst of 4 succeeds, 5th throttled. */
	ns_guest_settings_set_snapshot(NS_GS_FLAG_HOST_APP_CONNECTED, NS_GS_NET_OFF, NS_GS_RAM_BIT_128 | NS_GS_RAM_BIT_256);
	const char *tog = "[SHEEPSTATION-SETTINGS]toggle:audio_mute:1";
	for (int i = 0; i < NS_GS_TOGGLE_BUCKET_CAP; ++i) {
		assert(ns_guest_settings_dispatch(tog, strlen(tog), 1, nullptr, 2500, mock_emit, &d0, &d1, &d2, &d3) == 1);
		assert(d0 == NS_GS_RESULT_ACCEPTED);
	}
	assert(g_emitted.size() == 2 + NS_GS_TOGGLE_BUCKET_CAP);

	/* Capability-gated toggles & disallowed RAM sizes must be rejected before consuming tokens. */
	const char *res_tog = "[SHEEPSTATION-SETTINGS]toggle:resolution_lock:1";
	const char *prn_tog = "[SHEEPSTATION-SETTINGS]toggle:printer_open_preview:1";
	const char *bad_ram = "[SHEEPSTATION-SETTINGS]ram:512";
	assert(ns_guest_settings_dispatch(res_tog, strlen(res_tog), 1, nullptr, 5000, mock_emit, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == NS_GS_RESULT_REJECTED);
	assert(ns_guest_settings_dispatch(prn_tog, strlen(prn_tog), 1, nullptr, 5000, mock_emit, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == NS_GS_RESULT_REJECTED);
	assert(ns_guest_settings_dispatch(bad_ram, strlen(bad_ram), 1, nullptr, 5000, mock_emit, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == NS_GS_RESULT_REJECTED);
	assert(g_emitted.size() == 2 + NS_GS_TOGGLE_BUCKET_CAP);

	for (int i = 0; i < 100; ++i) {
		assert(ns_guest_settings_dispatch(tog, strlen(tog), 1, nullptr, 2500 + 499, mock_emit, &d0, &d1, &d2, &d3) == 1);
		assert(d0 == NS_GS_RESULT_RATE_LIMITED);
	}
	assert(g_emitted.size() == 2 + NS_GS_TOGGLE_BUCKET_CAP);

	/* After 500 ms, exactly 1 token refills — verify RAM and rename also work and consume tokens. */
	const char *ok_ram = "[SHEEPSTATION-SETTINGS]ram:128";
	assert(ns_guest_settings_dispatch(ok_ram, strlen(ok_ram), 1, nullptr, 3000, mock_emit, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == NS_GS_RESULT_ACCEPTED);
	assert(g_emitted.back().kind == "set_ram_mb" && g_emitted.back().value_str == "128");
	assert(ns_guest_settings_dispatch(tog, strlen(tog), 1, nullptr, 3000, mock_emit, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == NS_GS_RESULT_RATE_LIMITED);

	const char *ok_ren = "[SHEEPSTATION-SETTINGS]rename:My Classic Mac";
	assert(ns_guest_settings_dispatch(ok_ren, strlen(ok_ren), 1, nullptr, 3500, mock_emit, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == NS_GS_RESULT_ACCEPTED);
	assert(g_emitted.back().kind == "set_vm_name" && g_emitted.back().value_str == "My Classic Mac");

	/* Guest tools installed handshake: reject no-op all-zero report, reject without subscriber, rate-limit flood, accept with subscriber. */
	const char *gt_noop = "[SHEEPSTATION-SETTINGS]guest-tools-installed disc=0 cert=0 tz=0";
	assert(ns_guest_settings_dispatch(gt_noop, strlen(gt_noop), 1, nullptr, 6000, mock_emit, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == NS_GS_RESULT_REJECTED);

	const char *gt_msg = "[SHEEPSTATION-SETTINGS]guest-tools-installed disc=7 cert=1 tz=1";
	assert(ns_guest_settings_dispatch(gt_msg, strlen(gt_msg), 0, nullptr, 6000, mock_emit, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == NS_GS_RESULT_REJECTED);

	size_t before_gt = g_emitted.size();
	for (int i = 0; i < NS_GS_TOGGLE_BUCKET_CAP; ++i) {
		assert(ns_guest_settings_dispatch(gt_msg, strlen(gt_msg), 1, nullptr, 6000, mock_emit, &d0, &d1, &d2, &d3) == 1);
		assert(d0 == NS_GS_RESULT_ACCEPTED);
	}
	assert(g_emitted.size() == before_gt + NS_GS_TOGGLE_BUCKET_CAP);
	assert(g_emitted.back().kind == "guest_tools_installed");
	assert(g_emitted.back().target == "guest_tools");
	assert(g_emitted.back().value == -1);
	assert(g_emitted.back().value_str == "disc=7 cert=1 tz=1");

	assert(ns_guest_settings_dispatch(gt_msg, strlen(gt_msg), 1, nullptr, 6000, mock_emit, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == NS_GS_RESULT_RATE_LIMITED);
	assert(g_emitted.size() == before_gt + NS_GS_TOGGLE_BUCKET_CAP);
}

static void test_status_snapshot_name_and_live_overlays(void) {
	ns_guest_settings_reset_for_test();

	uint32_t d0 = 0, d1 = 0, d2 = 0, d3 = 99;
	const char *status_req = "[SHEEPSTATION-SETTINGS]status";

	/* Standalone fallback when no host snapshot has been pushed. */
	NsGuestSettingsFallback fb = {
		NS_GS_FLAG_SHEEPSSL_EFFECTIVE | NS_GS_FLAG_PRINTER_EFFECTIVE | NS_GS_FLAG_CLIPBOARD_ENABLED,
		NS_GS_NET_SLIRP | (NS_GS_VM_AUTO << 2) | (100u << 8) | (256u << 16),
		256u
	};
	assert(ns_guest_settings_dispatch(status_req, strlen(status_req), 0, &fb, 1000, mock_emit, &d0, &d1, &d2, &d3) == 1);
	assert((d0 & 0xffff0000u) == NS_GS_HEADER);
	assert((d0 & NS_GS_FLAG_HOST_APP_CONNECTED) == 0);
	assert((d0 & NS_GS_FLAG_CAN_OPEN_HOST_SETTINGS) == 0);
	assert((d0 & NS_GS_FLAG_SHEEPSSL_EFFECTIVE) != 0);
	assert((d1 & 0x3u) == NS_GS_NET_SLIRP);
	assert(((d1 >> 16) & 0xffffu) == 256u);
	assert((d3 & 0xffffu) == 256u);
	assert(((d3 >> 16) & 0xfu) == 0u);

	/* Push host snapshot with staged 512 MB (while running 256 MB) + ram_allowed_mask. */
	const uint32_t pushed_d0 =
		NS_GS_FLAG_SHEEPSSL_EFFECTIVE |
		NS_GS_FLAG_PRINTER_EFFECTIVE |
		NS_GS_FLAG_GHOSTSCRIPT_AVAILABLE |
		NS_GS_FLAG_PRINTER_OPEN_PREVIEW |
		NS_GS_FLAG_SHARED_FOLDER_CONFIGURED |
		NS_GS_FLAG_DYNAMIC_RESIZE_ENABLED;
	const uint32_t pushed_d1 =
		NS_GS_NET_SLIRP | (NS_GS_VM_ON << 2) | (NS_GS_GS_MANAGED << 4) | (255u << 8) | (512u << 16);
	const uint32_t ram_mask = NS_GS_RAM_BIT_128 | NS_GS_RAM_BIT_256 | NS_GS_RAM_BIT_512;
	ns_guest_settings_set_snapshot(pushed_d0, pushed_d1, ram_mask);

	assert(ns_guest_settings_dispatch(status_req, strlen(status_req), 1, &fb, 1000, mock_emit, &d0, &d1, &d2, &d3) == 1);
	assert((d0 & NS_GS_FLAG_HOST_APP_CONNECTED) != 0);
	assert((d0 & NS_GS_FLAG_CAN_OPEN_HOST_SETTINGS) != 0);
	assert((d0 & NS_GS_FLAG_CAN_TOGGLE_AUDIO_MUTED) != 0);
	assert((d0 & NS_GS_FLAG_CAN_TOGGLE_RES_LOCK) != 0);
	assert((d0 & NS_GS_FLAG_CAN_TOGGLE_OPEN_PREVIEW) != 0);
	assert(((d1 >> 8) & 0xffu) == 80u); /* 400% / 5 == 80 */
	assert(((d1 >> 16) & 0xffffu) == 512u); /* next-start RAM */
	assert((d3 & 0xffffu) == 256u);         /* running RAM */
	assert(((d3 >> 16) & 0xfu) == ram_mask);
	const uint32_t gen1 = d2;
	const uint32_t name_gen1 = (d3 >> 24) & 0xffu;

	/* Sync UTF-8 VM name with curly apostrophe + em-dash, verify chunked MacRoman read & name_gen bump. */
	ns_guest_settings_set_vm_name("Ken\xe2\x80\x99s Power Mac \xe2\x80\x94 9.2.2");
	assert(ns_guest_settings_dispatch(status_req, strlen(status_req), 1, &fb, 1000, mock_emit, &d0, &d1, &d2, &d3) == 1);
	assert(((d3 >> 24) & 0xffu) == ((name_gen1 + 1u) & 0xffu));
	std::string read_back = read_full_name_via_chunks();
	std::string expected_mac = std::string("Ken") + "\xd5" + "s Power Mac " + "\xd1" + " 9.2.2";
	assert(read_back == expected_mac);

	/* Overlong UTF-8 (0xC0 0xAF = overlong '/') and UTF-16 surrogate (0xED 0xA0 0x80) must be discarded. */
	ns_guest_settings_set_vm_name("A\xc0\xaf""B\xed\xa0\x80""C");
	assert(read_full_name_via_chunks() == "ABC");

	/* Live engine overlay flips audio_mute and fullscreen; subsequent snapshot must NOT clobber engine live bits. */
	ns_guest_settings_set_live_flag(NS_GS_FLAG_HOST_AUDIO_MUTED, 1);
	ns_guest_settings_set_live_flag(NS_GS_FLAG_FULLSCREEN, 1);
	ns_guest_settings_set_snapshot(pushed_d0, pushed_d1, ram_mask);
	assert(ns_guest_settings_dispatch(status_req, strlen(status_req), 1, &fb, 1000, mock_emit, &d0, &d1, &d2, &d3) == 1);
	assert((d0 & NS_GS_FLAG_HOST_AUDIO_MUTED) != 0);
	assert((d0 & NS_GS_FLAG_FULLSCREEN) != 0);
	assert(d2 > gen1);

	/* If subscriber disconnects, interactive capability bits and ram_allowed_mask clear cleanly. */
	assert(ns_guest_settings_dispatch(status_req, strlen(status_req), 0, &fb, 1000, mock_emit, &d0, &d1, &d2, &d3) == 1);
	assert((d0 & NS_GS_FLAG_HOST_APP_CONNECTED) == 0);
	assert((d0 & NS_GS_FLAG_CAN_TOGGLE_OPEN_PREVIEW) == 0);
	assert(((d3 >> 16) & 0xfu) == 0u);
}

static std::string read_full_tzname_via_chunks(int subscriber_connected) {
	std::string out;
	for (unsigned chunk = 0; chunk < NS_GS_TZNAME_MAX_CHUNKS; ++chunk) {
		uint32_t regs[4] = {0, 0, 0, 0};
		char cmd[48];
		snprintf(cmd, sizeof(cmd), "[SHEEPSTATION-SETTINGS]tzname:%u", chunk);
		assert(ns_guest_settings_dispatch(cmd, strlen(cmd), subscriber_connected, nullptr, 1000, mock_emit,
		                                  &regs[0], &regs[1], &regs[2], &regs[3]) == 1);
		assert((regs[0] & 0xffff0000u) == NS_GS_TZNAME_HEADER);
		const unsigned total_len = (regs[0] >> 8) & 0xffu;
		const unsigned chunk_len = regs[0] & 0xffu;
		assert(total_len <= NS_GS_TZNAME_MAX_LEN);
		assert(chunk_len <= NS_GS_TZNAME_CHUNK_BYTES);
		for (unsigned i = 0; i < chunk_len; ++i) {
			const uint32_t word = regs[1 + (i / 4)];
			const unsigned shift = 24u - 8u * (i % 4u);
			out.push_back(static_cast<char>((word >> shift) & 0xffu));
		}
		if (out.size() >= total_len)
			break;
	}
	return out;
}

static void test_capability_wire(void) {
	ns_guest_settings_reset_for_test();
	g_emitted.clear();

	const char *cap_req = "[SHEEPSTATION-SETTINGS]capability";
	uint32_t d0 = 99, d1 = 99, d2 = 99, d3 = 99;

	/* Default faithful (0): distinct from NS_GS_RESULT_REJECTED (0), works without subscriber and without snapshot. */
	assert(ns_guest_settings_dispatch(cap_req, strlen(cap_req), 0, nullptr, 1000, mock_emit, &d0, &d1, &d2, &d3) == 1);
	assert(d0 == NS_GS_CAP_HEADER);
	assert(d0 != NS_GS_RESULT_REJECTED);
	assert((d0 & NS_GS_CAP_FLAG_ENHANCED) == 0u);
	assert(d1 == 0u && d2 == 0u && d3 == 0u);

	/* Enhanced (1) with has_snap == true and subscriber_connected == 0 or 1. */
	ns_guest_settings_set_snapshot(NS_GS_FLAG_SHEEPSSL_EFFECTIVE, NS_GS_NET_SLIRP, NS_GS_RAM_BIT_256);
	ns_guest_settings_set_machine_capability_enhanced(1);
	for (int sub = 0; sub <= 1; ++sub) {
		assert(ns_guest_settings_dispatch(cap_req, strlen(cap_req), sub, nullptr, 1000, mock_emit, &d0, &d1, &d2, &d3) == 1);
		assert(d0 == (NS_GS_CAP_HEADER | NS_GS_CAP_FLAG_ENHANCED));
		assert(d1 == 0u && d2 == 0u && d3 == 0u);
	}

	/* Faithful (0) with has_snap == true still reports faithful. */
	ns_guest_settings_set_machine_capability_enhanced(0);
	for (int sub = 0; sub <= 1; ++sub) {
		assert(ns_guest_settings_dispatch(cap_req, strlen(cap_req), sub, nullptr, 1000, mock_emit, &d0, &d1, &d2, &d3) == 1);
		assert(d0 == NS_GS_CAP_HEADER);
		assert((d0 & NS_GS_CAP_FLAG_ENHANCED) == 0u);
	}

	/* Rapid-fire flood bypasses rate limiting and never calls emit_fn. */
	for (int i = 0; i < 1000; ++i) {
		assert(ns_guest_settings_dispatch(cap_req, strlen(cap_req), 1, nullptr, 1000, mock_emit, &d0, &d1, &d2, &d3) == 1);
		assert(d0 == NS_GS_CAP_HEADER);
	}
	assert(g_emitted.empty());
}

static void test_timezone_wire(void) {
	ns_guest_settings_reset_for_test();
	g_emitted.clear();

	uint32_t regs[4] = {0, 0, 0, 0};

	/* Pure encoder: positive/negative/zero GMT offsets, DST=0/1, boundary +/-86400. */
	ns_guest_settings_encode_timezone(3600, 0, "CET", 1, regs);
	assert(regs[0] == (NS_GS_TZ_HEADER | NS_GS_TZ_FLAG_VALID | (3u << 8)));
	assert(static_cast<int32_t>(regs[1]) == 3600);
	assert(regs[2] == 0u && regs[3] == 0u);

	ns_guest_settings_encode_timezone(7200, 1, "CEST", 1, regs);
	assert(regs[0] == (NS_GS_TZ_HEADER | NS_GS_TZ_FLAG_VALID | NS_GS_TZ_FLAG_DST | (4u << 8)));
	assert(static_cast<int32_t>(regs[1]) == 7200);
	assert(regs[2] == 1u && regs[3] == 0u);

	ns_guest_settings_encode_timezone(-28800, 0, "PST", 1, regs);
	assert(regs[0] == (NS_GS_TZ_HEADER | NS_GS_TZ_FLAG_VALID | (3u << 8)));
	assert(static_cast<int32_t>(regs[1]) == -28800);
	assert(regs[2] == 0u && regs[3] == 0u);

	ns_guest_settings_encode_timezone(-25200, 1, "PDT", 1, regs);
	assert(regs[0] == (NS_GS_TZ_HEADER | NS_GS_TZ_FLAG_VALID | NS_GS_TZ_FLAG_DST | (3u << 8)));
	assert(static_cast<int32_t>(regs[1]) == -25200);
	assert(regs[2] == 1u && regs[3] == 0u);

	ns_guest_settings_encode_timezone(0, 0, "UTC", 1, regs);
	assert(regs[0] == (NS_GS_TZ_HEADER | NS_GS_TZ_FLAG_VALID | (3u << 8)));
	assert(regs[1] == 0u && regs[2] == 0u && regs[3] == 0u);

	ns_guest_settings_encode_timezone(86400, 0, "MAX", 1, regs);
	assert((regs[0] & NS_GS_TZ_FLAG_VALID) != 0u && static_cast<int32_t>(regs[1]) == 86400);
	ns_guest_settings_encode_timezone(-86400, 0, "MIN", 1, regs);
	assert((regs[0] & NS_GS_TZ_FLAG_VALID) != 0u && static_cast<int32_t>(regs[1]) == -86400);

	/* Out-of-range offsets (> +/-86400) or valid==0 clear NS_GS_TZ_FLAG_VALID. */
	ns_guest_settings_encode_timezone(86401, 1, "BAD", 1, regs);
	assert(regs[0] == NS_GS_TZ_HEADER && (regs[0] & NS_GS_TZ_FLAG_VALID) == 0u);
	assert(regs[1] == 0u && regs[2] == 0u && regs[3] == 0u);

	ns_guest_settings_encode_timezone(-86401, 1, "BAD", 1, regs);
	assert(regs[0] == NS_GS_TZ_HEADER && (regs[0] & NS_GS_TZ_FLAG_VALID) == 0u);

	ns_guest_settings_encode_timezone(3600, 1, "CET", 0, regs);
	assert(regs[0] == NS_GS_TZ_HEADER && (regs[0] & NS_GS_TZ_FLAG_VALID) == 0u);

	/* Sanitization & truncation: null/empty/non-ASCII -> "UTC", >35 chars truncated to 35. */
	ns_guest_settings_encode_timezone(0, 0, nullptr, 1, regs);
	assert(((regs[0] >> 8) & 0xffu) == 3u);
	ns_guest_settings_encode_tzname_chunk(nullptr, 0, regs);
	assert(regs[0] == (NS_GS_TZNAME_HEADER | (3u << 8) | 3u));
	assert(regs[1] == 0x55544300u && regs[2] == 0u && regs[3] == 0u);

	ns_guest_settings_encode_tzname_chunk(" \x01\x7f\xff   ", 0, regs);
	assert(regs[0] == (NS_GS_TZNAME_HEADER | (3u << 8) | 3u));
	assert(regs[1] == 0x55544300u);

	std::string long_tz = "America/Argentina/Comodoro_Rivadavia_Extra";
	ns_guest_settings_encode_timezone(-10800, 0, long_tz.c_str(), 1, regs);
	assert(((regs[0] >> 8) & 0xffu) == NS_GS_TZNAME_MAX_LEN);
	std::string rebuilt;
	for (unsigned c = 0; c < NS_GS_TZNAME_MAX_CHUNKS; ++c) {
		ns_guest_settings_encode_tzname_chunk(long_tz.c_str(), c, regs);
		assert((regs[0] & 0xffff0000u) == NS_GS_TZNAME_HEADER);
		assert(((regs[0] >> 8) & 0xffu) == NS_GS_TZNAME_MAX_LEN);
		unsigned clen = regs[0] & 0xffu;
		for (unsigned i = 0; i < clen; ++i) {
			uint32_t w = regs[1 + (i / 4)];
			rebuilt.push_back(static_cast<char>((w >> (24u - 8u * (i % 4u))) & 0xffu));
		}
	}
	assert(rebuilt == long_tz.substr(0, NS_GS_TZNAME_MAX_LEN));
	/* Chunk index >= 3 returns zeros. */
	ns_guest_settings_encode_tzname_chunk("PST", 3, regs);
	assert(regs[0] == 0u && regs[1] == 0u && regs[2] == 0u && regs[3] == 0u);

	/* Dispatch with test override + has_snap == true + subscriber 0/1, no rate limit, no emit_fn. */
	ns_guest_settings_set_snapshot(NS_GS_FLAG_SHEEPSSL_EFFECTIVE, NS_GS_NET_SLIRP, NS_GS_RAM_BIT_256);
	ns_guest_settings_set_tz_override_for_test(1, -25200, 1, "PDT", 1);
	const char *tz_req = "[SHEEPSTATION-SETTINGS]timezone";
	for (int sub = 0; sub <= 1; ++sub) {
		uint32_t d0 = 0, d1 = 0, d2 = 0, d3 = 0;
		for (int i = 0; i < 50; ++i) {
			assert(ns_guest_settings_dispatch(tz_req, strlen(tz_req), sub, nullptr, 1000, mock_emit, &d0, &d1, &d2, &d3) == 1);
			assert((d0 & 0xffff0000u) == NS_GS_TZ_HEADER);
			assert((d0 & NS_GS_TZ_FLAG_VALID) != 0u);
			assert((d0 & NS_GS_TZ_FLAG_DST) != 0u);
			assert(static_cast<int32_t>(d1) == -25200);
			assert(d2 == 1u && d3 == 0u);
		}
		assert(read_full_tzname_via_chunks(sub) == "PDT");
	}
	assert(g_emitted.empty());

	/* Live host localtime_r path (override disabled). */
	ns_guest_settings_set_tz_override_for_test(0, 0, 0, nullptr, 0);
	uint32_t ld0 = 0, ld1 = 0, ld2 = 0, ld3 = 0;
	assert(ns_guest_settings_dispatch(tz_req, strlen(tz_req), 0, nullptr, 1000, mock_emit, &ld0, &ld1, &ld2, &ld3) == 1);
	assert((ld0 & 0xffff0000u) == NS_GS_TZ_HEADER);
	assert((ld0 & NS_GS_TZ_FLAG_VALID) != 0u);
	assert(static_cast<int32_t>(ld1) >= -NS_GS_TZ_MAX_GMT_OFFSET_SEC &&
	       static_cast<int32_t>(ld1) <= NS_GS_TZ_MAX_GMT_OFFSET_SEC);
	assert(ld2 == 0u || ld2 == 1u);
	assert(ld3 == 0u);
	std::string live_name = read_full_tzname_via_chunks(0);
	assert(!live_name.empty() && live_name.size() <= NS_GS_TZNAME_MAX_LEN);
	assert(g_emitted.empty());
}

int main(void) {
	test_parser_allowlists();
	test_pre_queue_rate_limits();
	test_status_snapshot_name_and_live_overlays();
	test_capability_wire();
	test_timezone_wire();
	printf("guest_settings_bridge_test: ALL PASS\n");
	return 0;
}
