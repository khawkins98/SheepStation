/*
 *  ppc_le_mode.h - 32-bit PowerPC "pseudo little-endian" (MSR[LE]=1) address munging.
 *
 *  Pure module: stdint/string only, no emulator state. Rules, sources and limits:
 *  SheepShaver/docs/PPC-LE-MODE.md.
 *
 *  What a G4 (MPC7400/7450, also the 750) does with MSR[LE]=1, per the 32-bit
 *  Programming Environments Manual (PEM) Rev 2 section 3.1.4.1, Table 3-2, and the
 *  MPC7400 user's manual section 9.3.2: the processor XORs the low three bits of the
 *  effective address by a constant that depends on the access size, inside the core
 *  before translation and the caches, then moves the data big-endian. It does NOT
 *  byte-swap. QEMU byte-swaps instead (QEMU issue 2661), which gives the same values
 *  to code that only ever looks at memory through LE, but a different physical image.
 *  Anything that shares memory between a BE and an LE view (Virtual PC's BE host
 *  side, ILE handlers, DMA) needs the munged image, which is why this module exists.
 *
 *    size 8 -> XOR 0, size 4 -> XOR 4, size 2 -> XOR 6, size 1 -> XOR 7
 *    instruction fetch is a word access: fetch address = PC XOR 4
 *
 *  A misaligned scalar access behaves as if each byte were accessed separately
 *  (PEM section 3.1.4.2). Inside one doubleword that is one contiguous big-endian access
 *  at (EA & ~7) + 8 - (EA & 7) - size (contiguous_ea below). An access that crosses a
 *  doubleword boundary lands non-contiguously and must be split per byte (byte_ea).
 *
 *  The XOR only touches EA bits 29..31, so it never crosses a page: translation of the
 *  munged address is the translation of the architectural one. Architectural values
 *  the program can see (PC, LR, SRR0, DAR for the alignment interrupt, RA updates) stay
 *  unmunged.
 */

#ifndef PPC_LE_MODE_H
#define PPC_LE_MODE_H

#include <stdint.h>
#include <string.h>

namespace ppc_le {

static const uint32_t kMsrLe = 0x00000001u;
static const uint32_t kMsrIle = 0x00010000u;

/* NS_PPC_LE_MODEL. Under stop, the first LE instruction fetch is a loud
 * fail-stop. Previously the interpreter could silently execute a BE word.
 * Munge is this implementation (interpreter only). Any other spelling is Invalid,
 * and the caller must refuse it rather than guess. */
enum class Model : uint8_t { Stop = 0, Munge = 1, Invalid = 2 };

inline Model parse_model(const char *value, uint32_t pvr)
{
	/* main_unix normalizes newer G4s to the product MPC7400. Match the
	 * version, ignoring silicon revision. Unknown CPUs stay fail-closed. */
	if (!value || !*value)
		return (pvr >> 16) == 0x000c ? Model::Munge : Model::Stop;
	if (strcmp(value, "stop") == 0)
		return Model::Stop;
	if (strcmp(value, "munge") == 0)
		return Model::Munge;
	return Model::Invalid;
}

inline const char *model_name(Model m)
{
	return m == Model::Stop ? "stop" : m == Model::Munge ? "munge" : "invalid";
}

/* PEM Table 3-2. Returns 0xffffffff for a size the table does not define, so a
 * caller that forgets to validate cannot silently get an unmunged access. */
inline uint32_t xor_for_size(unsigned size)
{
	switch (size) {
	case 1: return 7u;
	case 2: return 6u;
	case 4: return 4u;
	case 8: return 0u;
	default: return 0xffffffffu;
	}
}

inline bool size_valid(unsigned size)
{
	return size == 1u || size == 2u || size == 4u || size == 8u;
}

/* Naturally aligned access: the Table 3-2 XOR. */
inline uint32_t munge_aligned(uint32_t ea, unsigned size)
{
	return ea ^ xor_for_size(size);
}

/* PEM section 3.1.4.4: instructions are fetched as words, so EA XOR 4. */
inline uint32_t fetch_ea(uint32_t pc)
{
	return pc ^ 4u;
}

/* True when [ea, ea+size) stays inside one aligned doubleword. */
inline bool within_doubleword(uint32_t ea, unsigned size)
{
	return (ea & 7u) + size <= 8u;
}

/* For an access inside one doubleword (aligned or not), the start of the contiguous
 * big-endian range that the per-byte rule selects. For a naturally aligned access this
 * equals munge_aligned(); the unit test pins that identity. */
inline uint32_t contiguous_ea(uint32_t ea, unsigned size)
{
	return (ea & ~7u) + 8u - (ea & 7u) - size;
}

/* One byte of a split access. */
inline uint32_t byte_ea(uint32_t ea)
{
	return ea ^ 7u;
}

}  // namespace ppc_le

#endif
