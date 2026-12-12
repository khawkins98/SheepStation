/*
 *  sc_sprg3_route.h - the NK-supervisor `sc` entry: enter the handler that the
 *  SPRG3-selected vector table names, with the r1/LR the real 0xC00 stub leaves.
 *  DEFAULT ON; NS_EXC_SC_VIA_SPRG3=0 is the escape back to the [KDP+0x390] route.
 *
 *  WHY (technical). The NanoKernel's physical 0xC00 stub (ROM template file 0x300c08,
 *  transcribed in sheepshaver_glue.cpp SheepExcSyscallShim) is
 *      mtsprg1 r1; mflr r1; mtsprg2 r1; mfsprg3 r1; lwz r1,0x30(r1); mtlr r1; blrl
 *  so it enters [SPRG3 + 0x30] ((0xc00 >> 6) & 0xfc). With the NK supervisor on,
 *  execute_syscall used to enter [KDP+0x390] (still the escape and fallback route),
 *  which is slot 0x30 of ONE table, VecBaseSystem (KDP+0x360). The two agree only while SPRG3 = KDP+0x360 and nobody has
 *  re-pointed that table's slot. The NK switches SPRG3 between tables (Alternate,
 *  MemRetry, idle, the PSA tables; NKInit/NKScheduler `mtsprg 3`), and a guest that
 *  hooks `sc` by patching the CURRENT table's slot (suspected for Virtual PC 6.1's
 *  'AltR' calls) is bypassed by the KDP+0x390 route. DEC and EXT were already moved to
 *  the SPRG3 route for the same reason (FALSIFICATION-LEDGER 421-IDLE-DEC-CURRENT-VECTOR).
 *  WHY (plain). The real CPU looks up the system-call handler in whichever table is
 *  active right now; we always used the main table, so a program that installed its own
 *  handler in the active table never got its calls.
 *
 *  THE SPECIAL SELECTORS ARE NOT IN THE STUB. sc r0=-1/-2/-3 fast paths live inside the
 *  NK handler (IntSyscall), so they follow whatever handler this route selects.
 *
 *  Pure: stdint only, no emulator globals; unit-tested in ns_exc_ring_test.cpp.
 *
 *  BOUNDS. The rules mirror vec_unavailable_nk.h prepare(): LE=1 or IP=1 is not the
 *  NK's low-stub route (UnsupportedMsr); a 0/DEADBEEF/~0 SPRG3 is NoTable; an unreadable,
 *  sentinel or misaligned slot is NoHandler. Unlike that module there is NO handler
 *  prefix check: the point is to enter a handler we have not read (the guest's hook).
 *  Every non-Resolved outcome makes the caller keep the KDP+0x390 route.
 *
 *  REGISTER CONTRACT ON ENTRY (routed only). SPRG1 = caller r1, SPRG2 = caller LR, and
 *  SRR0/SRR1/MSR as for every sc; plus what the stub leaves: r1 = the handler (its
 *  `lwz r1,0x30(r1)`) and LR = kStubReturn (its `blrl`). The 0xC00 vector page reads, at
 *  mnemonic level in the v02.27 (9.0.1) and v02.28 (9.2.2) ROM images, ROM 0x50300c00
 *  `b 0xc08`, 0xc04 `b 0xc2c`, 0xc08..0xc20 the seven-word stub above with `blrl` at
 *  0xc20. The template base 0x50300000 corresponds to physical 0 (the 0xF20 and 0x800
 *  stubs in vec_unavailable_nk.h use the same mapping; its kFpStubReturn is 0x824), and
 *  with MSR[IP]=0 (the only MSR this route accepts) the CPU vectors to physical 0xC00, so
 *  LR = 0x00000c24. It is derived, not read at run time: this engine never installs the
 *  stub at 0xC00 (low memory is shared with 68k data), so there is no live word to read.
 *  The fallback (KDP+0x390) route keeps the caller's r1/LR, its historical contract.
 *
 *  WHAT IT DOES NOT ESTABLISH. A resolved route is not evidence that the handler ran,
 *  accepted the call, or returned. The stub's transient use of r1 before the handler is
 *  not observable to the handler and is not reproduced.
 */
#ifndef NS_SC_SPRG3_ROUTE_H
#define NS_SC_SPRG3_ROUTE_H

#include <stdint.h>

namespace ns_sc_sprg3 {

static const uint32_t kVectorOffset = 0x00000c00u;
static const uint32_t kSlotOffset = (kVectorOffset >> 6) & 0xfcu;   /* 0x30 */
/* LR the 0xC00 stub leaves: the word after its blrl at physical 0xc20 (see above). */
static const uint32_t kStubReturn = 0x00000c24u;

enum class Outcome { Resolved, UnsupportedMsr, NoTable, NoHandler };

/* Reader contract: false when addr is not safely readable guest memory; no faults,
 * no side effects. */
typedef bool (*Read32)(uint32_t addr, uint32_t *out, void *ctx);

inline bool sentinel(uint32_t v)
{
	return v == 0u || v == 0xdeadbeefu || v == 0xffffffffu;
}

inline const char *outcome_name(Outcome o)
{
	switch (o) {
	case Outcome::Resolved: return "resolved";
	case Outcome::UnsupportedMsr: return "unsupported-msr";
	case Outcome::NoTable: return "no-table";
	default: return "no-handler";
	}
}

/* msr is the interrupted MSR. On Resolved, *handler is [sprg3 + 0x30]. */
inline Outcome resolve(uint32_t msr, uint32_t sprg3, Read32 rd, void *ctx, uint32_t *handler)
{
	*handler = 0;
	if ((msr & 0x1u) || (msr & 0x40u))
		return Outcome::UnsupportedMsr;
	if (!rd || sentinel(sprg3) || sprg3 > 0xffffffffu - kSlotOffset)
		return Outcome::NoTable;
	uint32_t h = 0;
	if (!rd(sprg3 + kSlotOffset, &h, ctx) || sentinel(h) || (h & 3u))
		return Outcome::NoHandler;
	*handler = h;
	return Outcome::Resolved;
}

} // namespace ns_sc_sprg3

#endif /* NS_SC_SPRG3_ROUTE_H */
