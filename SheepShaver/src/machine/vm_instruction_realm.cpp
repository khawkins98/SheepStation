#include "vm_instruction_realm.h"

namespace {

/* A declared host-owned sub-range, expressed in the receipt's rom_base-relative
 * offset space.  Returns false unless [base,base+size) is non-empty, does not
 * wrap 32 bits and lies at or above rom_base -- an ill-formed declaration
 * declares nothing rather than widening the seal by accident. */
static bool sealed_span_hit(uint32_t rom_base, uint32_t base, uint32_t size,
	                        uint32_t ea, uint32_t width,
	                        uint32_t *out_endpoint, uint32_t *out_limit)
{
	if (!size || base < rom_base)
		return false;
	const uint64_t end = (uint64_t)base + size;
	if (end > UINT64_C(0x100000000))
		return false;
	if (ea < base || (uint64_t)ea + width > end)
		return false;
	*out_endpoint = ea - rom_base;
	*out_limit = (uint32_t)(end - rom_base);
	return true;
}

} // namespace

VmInstructionRealmReceipt VmInstructionRealmClassify(
	const VmInstructionRealmRequest &r)
{
	VmInstructionRealmReceipt out = {
		VM_INSTRUCTION_FATAL, r.ea, 0, r.rom_base, r.rom_size,
		r.ram_base, r.ram_size, r.shadow_active, 0, 0
	};
	if (r.width != 4 || (r.ea & 3u) ||
	    (uint64_t)r.ea + r.width > UINT64_C(0x100000000))
		return out;
	if (r.sealed_v0227 && r.sealed_v0228)
		return out;
	if (!r.sealed_v0227 && !r.sealed_v0228) {
		out.kind = VM_INSTRUCTION_CANONICAL;
		return out;
	}
	/* Both admitted NewWorld families seal the decoded four-megabyte ROM at
	 * 0x50000000. Identity alone must not authorize a different host geometry. */
	if (r.rom_base != 0x50000000u || r.rom_size != 0x00400000u)
		return out;
	out.family = r.sealed_v0227 ? 27u : 28u;
	/* The ROM AREA, when the caller declares one, is the seal; the ROM FILE is
	 * the fallback so an undeclared caller keeps exactly the pre-#1366 extent.
	 * A declared area smaller than the file would shrink the seal, so refuse it. */
	const uint32_t rom_span = r.rom_area_size >= r.rom_size ? r.rom_area_size
	                                                        : r.rom_size;
	if (r.rom_area_size && r.rom_area_size < r.rom_size)
		return out;
	if (r.rom_size && sealed_span_hit(r.rom_base, r.rom_base, rom_span, r.ea,
	                                  r.width, &out.endpoint,
	                                  &out.endpoint_limit)) {
		out.kind = VM_INSTRUCTION_SEALED_ROM_DIRECT;
		return out;
	}
	/* #1366: the SheepMem thunk/proc region.  It must lie wholly ABOVE the ROM
	 * area -- overlapping declarations would make one host offset mean two
	 * things, and the caller's single ROM-relative host pointer could not
	 * express both. */
	if (r.host_thunk_size &&
	    (uint64_t)r.host_thunk_base >= (uint64_t)r.rom_base + rom_span &&
	    sealed_span_hit(r.rom_base, r.host_thunk_base, r.host_thunk_size, r.ea,
	                    r.width, &out.endpoint, &out.endpoint_limit)) {
		out.kind = VM_INSTRUCTION_SEALED_ROM_DIRECT;
		return out;
	}
	out.endpoint = 0;
	out.endpoint_limit = 0;
	const uint64_t end = (uint64_t)r.ea + r.width;
	const uint64_t ram_end = (uint64_t)r.ram_base + r.ram_size;
	if (r.shadow_active && r.stable_translation_miss && r.ram_size &&
	    ram_end <= UINT64_C(0x100000000) && r.ea >= r.ram_base &&
	    end <= ram_end) {
		out.kind = VM_INSTRUCTION_MAIN_RAM_MISS_DIRECT;
		out.endpoint = r.ea;
		return out;
	}
	out.kind = VM_INSTRUCTION_CANONICAL;
	return out;
}
