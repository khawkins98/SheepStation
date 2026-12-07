#ifndef NS_BOOTSTACK_HANDLE_SLOT_READ_H
#define NS_BOOTSTACK_HANDLE_SLOT_READ_H

#include <stddef.h>
#include <stdint.h>

typedef bool (*NsBootStackIsMmioFn)(void *, uint32_t);
typedef uintptr_t (*NsBootStackResolveHostFn)(void *, uint32_t);
typedef bool (*NsBootStackCopyHostFn)(void *, uintptr_t, uint8_t *, size_t);

/* #1586: preserve vm_read_memory_4's original-EA MMIO ordering, then make the
 * selected host read fail closed. This helper is observer-specific: success
 * means one sampled big-endian slot value, never mapping or handle authority.
 * Resource handles are 32-bit aligned; refusing other addresses keeps this
 * diagnostic narrower than the legacy getter rather than guessing at a slot. */
static inline bool NsBootStackReadHandleSlotBounded(
	uint32_t ea, uint32_t *out, void *opaque,
	NsBootStackIsMmioFn is_mmio, NsBootStackResolveHostFn resolve,
	NsBootStackCopyHostFn copy)
{
	if (!out || !is_mmio || !resolve || !copy || ea == 0 || (ea & 3u) ||
	    is_mmio(opaque, ea))
		return false;
	const uintptr_t host = resolve(opaque, ea);
	uint8_t bytes[4];
	if (!host || host > UINTPTR_MAX - (sizeof(bytes) - 1u) ||
	    !copy(opaque, host, bytes, sizeof(bytes))) return false;
	*out = ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) |
	       ((uint32_t)bytes[2] << 8) | (uint32_t)bytes[3];
	return true;
}

#endif
