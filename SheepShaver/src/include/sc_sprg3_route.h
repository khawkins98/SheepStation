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
 *  BOUNDS. IP=1 vectors to 0xFFF00C00 (firmware), not the NK's low stub, and ILE=1 would
 *  run the stub and handler little-endian, a mode no NK on this platform uses and this
 *  route has not been measured in: both are UnsupportedMsr. (The interrupted LE bit does
 *  not matter: the stub runs under the handler MSR, whose LE comes from ILE; and an
 *  aligned lwz reads the same word in either mode.) A 0/DEADBEEF/~0 SPRG3, or one whose
 *  +0x30 overflows, is NoTable. An unreadable, sentinel or misaligned slot is NoHandler.
 *  The slot is read PHYSICALLY, as the stub's lwz does with translation off; the caller's
 *  reader enforces alignment, RAM/kernel-window bounds, MMIO refusal and host backing.
 *  There is NO handler prefix check: the point is to enter a handler we have not read
 *  (the guest's hook). Every non-Resolved outcome makes the caller keep the KDP+0x390
 *  route. exc_inject.cpp's ExcResolveNkVector (used by EXT/DEC) is not reused: its reader
 *  cannot report a refused read and it has no overflow check, and both are receipts here.
 *
 *  REGISTER CONTRACT ON ENTRY (routed only). SPRG1 = caller r1, SPRG2 = caller LR, and
 *  SRR0/SRR1/MSR as for every sc; plus what the stub leaves: r1 = the handler (its
 *  `lwz r1,0x30(r1)`) and LR = kStubReturn (its `blrl`). The 0xC00 vector page reads, at
 *  mnemonic level in the v02.27 (9.0.1) and v02.28 (9.2.2) ROM images, ROM 0x50300c00
 *  `b 0xc08`, 0xc04 `b 0xc2c`, 0xc08..0xc20 the seven-word stub above with `blrl` at
 *  0xc20. The template base 0x50300000 corresponds to physical 0 (the 0xF20 and 0x800
 *  stubs in vec_unavailable_nk.h use the same mapping; its kFpStubReturn is 0x824), and
 *  with MSR[IP]=0 (the only MSR this route accepts) the CPU vectors to physical 0xC00, so
 *  LR = 0x00000c24. CORRECTION (vpc15 M-A, 2026-12-12): under Coherent Memory the NK's
 *  stubs ARE installed in guest PHYSICAL memory -- an NS_EXIT_RAMDUMP of a Finder boot
 *  (v02.28, VM on, product medium) holds this full stub at 0xC00 (and 0x300-0x900), the
 *  short stub at 0xF00/0xF20 and the 0x180 dispatcher. The earlier "never installed"
 *  reading (68k low memory shares the LOGICAL page) is stale. This route still checks the
 *  ROM template the NK copies from (ROMBase + 0x300c00) rather than the installed page:
 *  verify_stub() compares it at run time, word by word against the mnemonics below, and
 *  the caller refuses the route (StubMismatch) if a readable template differs. The
 *  foreign-realm physical entry (guest_vec_route.h) is what reads the installed page.
 *  Where the template is unreadable the derived value is used
 *  (fail-open) and the receipt says lr_source=derived-harness on the opcode harness and
 *  lr_source=DERIVED-UNVERIFIED anywhere else, which a stock-boot check treats as a fail.
 *  The fallback (KDP+0x390) route keeps the caller's r1/LR, its historical contract.
 *
 *  BEHAVIOUR CHANGES against the [KDP+0x390] route (each closer to hardware; whether any
 *  occurs on a stock boot is measured by routed_differs= and fallback_*= in the exit
 *  summary, not yet recorded):
 *    1. NS_M18_NK_KDP_LIVE=0 (the forge-KDP A/B switch) and any window before SDR1 is set
 *       no longer steer sc: the target comes from the NK's own SPRG3, not a KDP base.
 *    2. The slot is read as the raw physical (NATMEM) word, not through ReadMacInt32, so
 *       the EDP / inforec-alias / IRP redirects and HLE translation scope that read went
 *       through do not apply (a forge-window SPRG3 would see the unaliased page).
 *    3. An unresolved [KDP+0x390] with a resolved [SPRG3+0x30] now enters the slot's
 *       handler instead of the "[EXC-NK] FATAL ... STOP" abort; a fallback with an
 *       unresolved KDP route still aborts.
 *
 *  WHAT IT DOES NOT ESTABLISH. A resolved route is not evidence that the handler ran,
 *  accepted the call, or returned. The stub's transient use of r1 before the handler is
 *  not observable to the handler and is not reproduced.
 */
#ifndef NS_SC_SPRG3_ROUTE_H
#define NS_SC_SPRG3_ROUTE_H

#include <stdint.h>
#include "ppc_encode.h"

namespace ns_sc_sprg3 {

static const uint32_t kVectorOffset = 0x00000c00u;
static const uint32_t kSlotOffset = (kVectorOffset >> 6) & 0xfcu;   /* 0x30 */
/* LR the 0xC00 stub leaves: the word after its blrl at physical 0xc20 (see above). */
enum : uint32_t { kStubReturnValue = 0x00000c24u };
static const uint32_t kStubReturn = kStubReturnValue;

enum class Outcome { Resolved, UnsupportedMsr, NoTable, NoHandler, StubMismatch };
enum { kOutcomes = 5 };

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
	case Outcome::NoHandler: return "no-handler";
	default: return "stub-mismatch";
	}
}

struct Result {
	Outcome outcome;
	uint32_t handler;   /* Resolved only */
	uint32_t slot;      /* raw [sprg3+0x30] when read_ok, for receipts */
	bool read_ok;
};

static const uint32_t kMsrIp = 0x00000040u, kMsrIle = 0x00010000u;

/* msr is the interrupted MSR. On Resolved, handler is [sprg3 + 0x30]. */
inline Result resolve(uint32_t msr, uint32_t sprg3, Read32 rd, void *ctx)
{
	Result r = { Outcome::NoTable, 0u, 0u, false };
	if (msr & (kMsrIp | kMsrIle)) {
		r.outcome = Outcome::UnsupportedMsr;
		return r;
	}
	if (!rd || sentinel(sprg3) || sprg3 > 0xffffffffu - kSlotOffset)
		return r;   /* NoTable */
	r.read_ok = rd(sprg3 + kSlotOffset, &r.slot, ctx);
	if (!r.read_ok || sentinel(r.slot) || (r.slot & 3u)) {
		r.outcome = Outcome::NoHandler;
		return r;
	}
	r.handler = r.slot;
	r.outcome = Outcome::Resolved;
	return r;
}

/* The 0xC00 vector page as the ROM template holds it: `b +8`, one more `b` (its target
 * differs by ROM), then the seven-word stub. Encoded here from the mnemonics. */
static const uint32_t kStubTemplateRomOffset = 0x00300c00u;
static const unsigned kStubWords = 9;
/* Assembled from mnemonics (ppc_encode.h); see CONTRIBUTING.md "Public safety". */
static const uint32_t kStubBranchPlus8 = ppc_encode::b(8);   /* b .+8 */
static const uint32_t kStubBody[7] = {
	ppc_encode::mtsprg(1, 1),                 /* mtsprg1 r1 */
	ppc_encode::mflr(1),                      /* mflr r1 */
	ppc_encode::mtsprg(2, 1),                 /* mtsprg2 r1 */
	ppc_encode::mfsprg(1, 3),                 /* mfsprg3 r1 */
	ppc_encode::lwz(1, (int32_t)kSlotOffset, 1),   /* lwz r1,0x30(r1) */
	ppc_encode::mtlr(1),                      /* mtlr r1 */
	ppc_encode::blrl(),                       /* blrl (word 8, at vector offset 0xc20) */
};
enum class StubCheck { Verified, Unreadable, Mismatch };

/* template_base = ROMBase + kStubTemplateRomOffset. Verified means the page matches and
 * kStubReturn is the word after its blrl; Unreadable means there is nothing to check.
 * On Mismatch, *bad_word (if given) is the first differing word index (0..8) and
 * *bad_value what was read there, for the receipt. */
inline StubCheck verify_stub(uint32_t template_base, Read32 rd, void *ctx,
                             unsigned *bad_word = nullptr, uint32_t *bad_value = nullptr)
{
	uint32_t w[kStubWords];
	for (unsigned i = 0; i < kStubWords; i++)
		if (!rd || !rd(template_base + 4u * i, &w[i], ctx))
			return StubCheck::Unreadable;
	for (unsigned i = 0; i < kStubWords; i++) {
		const bool ok = i == 0 ? w[0] == kStubBranchPlus8
		              : i == 1 ? ppc_encode::is_plain_b(w[1])
		              : w[i] == kStubBody[i - 2];
		if (!ok) {
			if (bad_word) *bad_word = i;
			if (bad_value) *bad_value = w[i];
			return StubCheck::Mismatch;
		}
	}
	/* blrl is word 8 of the page: LR = 0xc00 + 8*4 + 4. */
	static_assert(0xc00u + 8u * 4u + 4u == kStubReturnValue, "stub LR derivation");
	return StubCheck::Verified;
}

} // namespace ns_sc_sprg3

#endif /* NS_SC_SPRG3_ROUTE_H */
