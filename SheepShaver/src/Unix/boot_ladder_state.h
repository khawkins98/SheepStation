#ifndef NEWSHEEP_BOOT_LADDER_STATE_H
#define NEWSHEEP_BOOT_LADDER_STATE_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

enum NsBootLadderField {
	NS_BOOT_LADDER_TICKS = 1u << 0,
	NS_BOOT_LADDER_BOOT_DRIVE = 1u << 1,
	NS_BOOT_LADDER_DEF_VCB = 1u << 2,
	NS_BOOT_LADDER_VECTOR_64 = 1u << 3,
	NS_BOOT_LADDER_VBL_6E4 = 1u << 4,
	NS_BOOT_LADDER_CUR_AP_NAME = 1u << 5,
	NS_BOOT_LADDER_ALL = (1u << 6) - 1u
};

static const uint64_t NS_BOOT_LADDER_LINE_CAP = 256u;

struct NsBootLadderSnapshot {
	uint32_t ticks;
	uint16_t boot_drive;
	uint32_t def_vcb_ptr;
	uint32_t vector_64;
	uint32_t vbl_6e4;
	char cur_ap_name[32];
};

struct NsBootLadderState {
	NsBootLadderSnapshot last;
	uint64_t samples;
	uint64_t changes;
	uint64_t unreadable;
	uint64_t emitted;
	uint64_t suppressed;
	double last_sample_elapsed;
	bool have_last;
	bool have_sample_time;

	NsBootLadderState() { memset(this, 0, sizeof(*this)); }

	uint32_t observe(const NsBootLadderSnapshot &next, bool readable)
	{
		++samples;
		if (!readable) {
			++unreadable;
			return 0;
		}
		uint32_t changed = have_last ? 0u : NS_BOOT_LADDER_ALL;
		if (have_last) {
			if (next.ticks != last.ticks) changed |= NS_BOOT_LADDER_TICKS;
			if (next.boot_drive != last.boot_drive) changed |= NS_BOOT_LADDER_BOOT_DRIVE;
			if (next.def_vcb_ptr != last.def_vcb_ptr) changed |= NS_BOOT_LADDER_DEF_VCB;
			if (next.vector_64 != last.vector_64) changed |= NS_BOOT_LADDER_VECTOR_64;
			if (next.vbl_6e4 != last.vbl_6e4) changed |= NS_BOOT_LADDER_VBL_6E4;
			if (strcmp(next.cur_ap_name, last.cur_ap_name))
				changed |= NS_BOOT_LADDER_CUR_AP_NAME;
		}
		last = next;
		have_last = true;
		if (changed) ++changes;
		return changed;
	}

	bool cadence_due(double elapsed, double interval = 1.0)
	{
		if (have_sample_time && elapsed >= last_sample_elapsed &&
		    elapsed - last_sample_elapsed < interval)
			return false;
		last_sample_elapsed = elapsed;
		have_sample_time = true;
		return true;
	}

	bool admit_line(uint32_t changed)
	{
		if (!changed) return false;
		if (emitted < NS_BOOT_LADDER_LINE_CAP) {
			++emitted;
			return true;
		}
		++suppressed;
		return false;
	}
};

static inline uint16_t ns_boot_ladder_be16(const uint8_t bytes[2])
{
	return (uint16_t)((uint16_t)bytes[0] << 8) | bytes[1];
}

static inline uint32_t ns_boot_ladder_be32(const uint8_t bytes[4])
{
	return ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) |
	       ((uint32_t)bytes[2] << 8) | bytes[3];
}

static inline void ns_boot_ladder_sanitize_pascal(const uint8_t raw[32],
	                                               char out[32])
{
	const size_t n = raw[0] <= 31u ? raw[0] : 0u;
	for (size_t i = 0; i < n; ++i) {
		const uint8_t c = raw[i + 1u];
		/* CurApName is guest data, not trusted log text. Preserve printable
		 * ASCII and make controls/high MacRoman bytes visibly inert. */
		out[i] = (c >= 0x20u && c <= 0x7eu && c != '"' && c != '\\')
		             ? (char)c : '?';
	}
	out[n] = '\0';
}

#endif
