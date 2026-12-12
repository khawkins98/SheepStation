/*
 *  sc_sprg3_route.h - NS_EXC_SC_VIA_SPRG3 (experimental, DEFAULT OFF): enter the `sc`
 *  handler that the SPRG3-selected vector table names, as the real 0xC00 stub does.
 *
 *  WHY (technical). The NanoKernel's physical 0xC00 stub (ROM template file 0x300c08,
 *  transcribed in sheepshaver_glue.cpp SheepExcSyscallShim) is
 *      mtsprg1 r1; mflr r1; mtsprg2 r1; mfsprg3 r1; lwz r1,0x30(r1); mtlr r1; blrl
 *  so it enters [SPRG3 + 0x30] ((0xc00 >> 6) & 0xfc). With the NK supervisor on,
 *  execute_syscall instead enters [KDP+0x390], which is slot 0x30 of ONE table,
 *  VecBaseSystem (KDP+0x360). The two agree only while SPRG3 = KDP+0x360 and nobody has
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
 *  Every non-Resolved outcome makes the caller keep today's KDP+0x390 route.
 *
 *  WHAT IT DOES NOT ESTABLISH. Only the target changes. The register contract stays
 *  today's (SPRG1 = caller r1, SPRG2 = caller LR, the same SRR0/SRR1/MSR); the real stub
 *  additionally leaves r1 = handler and LR = the word after its blrl, which this route
 *  does NOT reproduce (IntSyscall reads neither; a guest hook might). A resolved route is
 *  not evidence that the handler ran, accepted the call, or returned.
 */
#ifndef NS_SC_SPRG3_ROUTE_H
#define NS_SC_SPRG3_ROUTE_H

#include <stdint.h>

namespace ns_sc_sprg3 {

static const uint32_t kVectorOffset = 0x00000c00u;
static const uint32_t kSlotOffset = (kVectorOffset >> 6) & 0xfcu;   /* 0x30 */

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
