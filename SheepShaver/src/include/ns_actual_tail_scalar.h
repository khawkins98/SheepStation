#ifndef NS_ACTUAL_TAIL_SCALAR_H
#define NS_ACTUAL_TAIL_SCALAR_H
#include "vm_shadow_map.h"

/* Only successful interpreted SUBPAGE scalar reads are observed. TAIL is an
 * emulator snapshot namespace, not proof of the architectural EA's required
 * backing. Keep original copied bytes and selected pointer identities: a later
 * memory/PTE reread would silently substitute another instant or namespace.
 * Native JIT, full-vector/bulk, stores and non-arena lanes remain unmeasured.
 * Vector-element/other scalar callers can enter without generic LD context. */
struct NsActualTailScalarContext {
	bool valid;
	uint32_t pc, word, r24, r27;
};
struct NsActualTailScalarRow {
	uint64_t sequence, value;
	uint32_t generation, pc, msr, ea, width;
	bool reversed, control;
	NsActualTailScalarContext context;
	NsVmShadowActiveGeometry geometry;
	uint8_t bytes[8];
	NsVmArenaShadowByteRoute route[8];
	uintptr_t host[8];
};
struct NsActualTailScalarObserver {
	enum { Capacity = 256, Controls = 4 };
	bool enabled, changed;
	uint32_t generation, used, next, controls_used;
	uint64_t served[2], tail[2], control_count[2], refused, overwritten, missing_context;
	NsActualTailScalarRow rows[Capacity], controls[Controls];
	NsActualTailScalarObserver() : enabled(false), changed(false), generation(0),
		used(0), next(0), controls_used(0), served{}, tail{}, control_count{}, refused(0),
		overwritten(0), missing_context(0), rows{}, controls{} {}

	void observe(uint32_t active, uint32_t gen, const NsVmShadowActiveGeometry &g,
		uint32_t pc, uint32_t msr, uint32_t ea, uint32_t width, bool reversed,
		uint64_t value, const uint8_t *bytes, const NsVmArenaShadowByteRoute *route,
		uint8_t *const *pointers, const NsActualTailScalarContext &context)
	{
		if (!enabled) return;
		if (!NsVmArenaShadowPlanApplies(g, active, pc)) return;
		if (!gen || !width || width > 8 || !bytes || !route || !pointers ||
		    g.pa < g.ea || g.union_end <= g.ea + g.size ||
		    (uint64_t)ea + width > UINT64_C(0x100000000)) {
			++refused; return;
		}
		for (uint32_t i = 0; i < width; ++i)
			if (!pointers[i]) { ++refused; return; }
		if (!generation) generation = gen;
		if (changed || generation != gen) { changed = true; ++refused; return; }
		const unsigned dr = (msr & 0x10u) ? 1 : 0;
		const uint64_t sequence = ++served[dr];
		const bool touching = ea < g.union_end &&
			(uint64_t)ea + width > (uint64_t)g.ea + g.size;
		NsActualTailScalarRow row = {};
		row.sequence = sequence; row.value = value; row.generation = gen;
		row.pc = pc; row.msr = msr; row.ea = ea; row.width = width;
		row.reversed = reversed; row.control = !touching;
		row.context = context; row.geometry = g;
		if (!context.valid || context.pc != pc) {
			row.context = {}; ++missing_context;
		}
		for (uint32_t i = 0; i < width; ++i) {
			row.bytes[i] = bytes[i]; row.route[i] = route[i];
			row.host[i] = (uintptr_t)pointers[i]; // identity only; never dereference
		}
		if (!touching) {
			const uint32_t slot = dr * 2 + (control_count[dr]++ % 2);
			controls[slot] = row;
			controls_used = (control_count[0] < 2 ? control_count[0] : 2) +
				(control_count[1] < 2 ? control_count[1] : 2);
			return;
		}
		++tail[dr];
		rows[next] = row; next = (next + 1) % Capacity;
		if (used < Capacity) ++used; else ++overwritten;
	}
};
#endif
