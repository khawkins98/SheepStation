/*
 *  ppc-le-mode.inc - the MSR[LE]=1 ("pseudo little-endian") interpreter model.
 *  Included once by ppc-execute.cpp, after the vector load/store templates, so it can
 *  use that file's static data-access helpers. Rules, sources and limits:
 *  SheepShaver/docs/PPC-LE-MODE.md; the pure address math is include/ppc_le_mode.h.
 *
 *  SHAPE. LE code only ever executes in the uncached interpreter loop (do_interpret):
 *  every dispatcher edge diverts MSR[LE]=1 there before any decode-cache, legacy-JIT or
 *  canonical-A64 lookup (ppc-cpu.cpp, "PPC-LE"). do_interpret fetches LE words at PC^4
 *  and, for each one, offers the decoded instruction to execute_le_memory() before the
 *  ordinary handler. That function owns EVERY data-memory instruction class:
 *    - it computes the architectural EA exactly as the template would;
 *    - raises the alignment interrupt (0x600) for the LE-trapping cases BEFORE any
 *      register or memory effect;
 *    - otherwise moves the data through le_access(), which applies the munge and then
 *      reuses the same canonical-DR1 / flat routing as the BE templates, with MSR[LE]
 *      masked so that routing sees a plain big-endian access.
 *  Non-memory instructions (and lvsl/lvsr, cache-block ops, everything else) run their
 *  normal handlers: none of them depends on byte order.
 *
 *  FAIL-CLOSED. A data access that reaches ppc_data_needs_canonical_dr1() with MSR[LE]=1
 *  under munge, other than a cache-block-sized (>= 32 byte) access by the instruction
 *  do_interpret just fetched in LE, did not come through this model and would silently
 *  be big-endian; it stops (ppc_le_stray_data_access). Under the `stop` model
 *  the first LE fetch stops, and data accesses keep their pre-model behaviour.
 *
 *  LE=0. Dispatch, uncached fetch and canonical-DR1 admission check LE. Cached
 *  blocks containing mtmsr use the precise loop to catch LE changes. The cost of
 *  these checks and the MSR edge receipt is unmeasured.
 */

#include "ppc_le_mode.h"

/* The PC of the instruction do_interpret is executing right now if (and only if) it
 * was fetched under MSR[LE]=1. Odd = none. Written only on the LE path. */
extern "C" { uint32 ns_ppc_le_fetch_pc = 1u; }
/* Dispatcher edges that sent MSR[LE]=1 code to do_interpret instead of a cache or the
 * JIT (ppc-cpu.cpp NS_PPC_LE_DIVERT). */
extern "C" { uint64_t ns_ppc_le_diverts = 0; }

namespace {
struct PpcLeStats {
	uint64 fetches, memops, aligned, misaligned_contiguous, split, align_irq, dsi,
	       mmio, edges, stray_allowed_block;
};
PpcLeStats s_ppc_le;
ppc_le::Model s_ppc_le_model = ppc_le::Model::Stop;
bool s_ppc_le_summary_registered = false;
}

extern "C" volatile uint32 ns_ppc_le_munge = 0;   /* 1 iff the effective model is munge */

static void ppc_le_summary(void)
{
	fprintf(stderr, "[PPC-LE] SUMMARY model=%s fetches=%llu memops=%llu aligned=%llu "
	        "misaligned_contiguous=%llu split=%llu align_irq=%llu dsi=%llu mmio=%llu "
	        "edges=%llu block_ops=%llu diverts=%llu\n",
	        ppc_le::model_name(s_ppc_le_model),
	        (unsigned long long)s_ppc_le.fetches, (unsigned long long)s_ppc_le.memops,
	        (unsigned long long)s_ppc_le.aligned,
	        (unsigned long long)s_ppc_le.misaligned_contiguous,
	        (unsigned long long)s_ppc_le.split, (unsigned long long)s_ppc_le.align_irq,
	        (unsigned long long)s_ppc_le.dsi, (unsigned long long)s_ppc_le.mmio,
	        (unsigned long long)s_ppc_le.edges,
	        (unsigned long long)s_ppc_le.stray_allowed_block,
	        (unsigned long long)ns_ppc_le_diverts);
}

/* Registered on the first LE event, so a run that never sees LE prints nothing and a run
 * that does always ends with the counts (fetches=0 with edges>0 is then readable). */
static void ppc_le_register_summary(void)
{
	if (!s_ppc_le_summary_registered) {
		s_ppc_le_summary_registered = true;
		NS_EXIT_DUMP(ppc_le_summary);
	}
}

void ppc_le_model_arm(uint32 pvr)
{
	const char *v = getenv("NS_PPC_LE_MODEL");
	const ppc_le::Model m = ppc_le::parse_model(v, pvr);
	if (m == ppc_le::Model::Invalid) {
		/* An invalid override must never inherit the G4 default. */
		fprintf(stderr, "[PPC-LE] REFUSED NS_PPC_LE_MODEL=%s (valid: stop, munge); "
		        "model=stop\n", v);
		s_ppc_le_model = ppc_le::Model::Stop;
		ns_ppc_le_munge = 0;
		return;
	}
	s_ppc_le_model = m;
	ns_ppc_le_munge = (m == ppc_le::Model::Munge) ? 1u : 0u;
	if (v && *v)
		fprintf(stderr, "[PPC-LE] ARMED model=%s (interpreter only; JIT never runs "
		        "MSR[LE]=1 code)\n", ppc_le::model_name(m));
}

[[noreturn]] static void ppc_le_stop(const char *reason, uint32 pc, uint32 opcode,
                                     uint32 msr, uint32 ea)
{
	fprintf(stderr, "[PPC-LE] STOP reason=%s model=%s pc=%08x op=%08x msr=%08x ea=%08x\n",
	        reason, ppc_le::model_name(s_ppc_le_model), pc, opcode, msr, ea);
	if (s_ppc_le_summary_registered)
		ppc_le_summary();
	fflush(stderr);
	ns_fatal_exit_dumps("ppc-le");
	abort();
}

/* do_interpret, first LE fetch under `stop`: the pre-model engine would have fetched the
 * BE word at PC and executed garbage without a word of warning. */
extern "C" void ns_ppc_le_fetch_stop(uint32 pc, uint32 msr)
{
	ppc_le_stop("le-fetch-under-stop-model", pc, 0u, msr, pc);
}

extern "C" void ns_ppc_le_fetch_note(uint32 pc, uint32 msr, uint32 opcode)
{
	ppc_le_register_summary();
	const uint64 n = ++s_ppc_le.fetches;
	if (n <= 4)
		fprintf(stderr, "[PPC-LE] FETCH #%llu pc=%08x fetch_ea=%08x op=%08x msr=%08x\n",
		        (unsigned long long)n, pc, ppc_le::fetch_ea(pc), opcode, msr);
}

/* Every architectural MSR write whose LE bit changes (mtmsr, rfi, exception entry,
 * snapshot restore). Observation only. */
static void ppc_le_edge_note(uint32 old_msr, uint32 new_msr, const char *caller, uint32 pc)
{
	ppc_le_register_summary();
	const uint64 n = ++s_ppc_le.edges;
	if (n <= 16)
		fprintf(stderr, "[PPC-LE] EDGE #%llu %s pc=%08x old=%08x new=%08x site=%s model=%s\n",
		        (unsigned long long)n, (new_msr & 1u) ? "be->le" : "le->be", pc,
		        old_msr, new_msr, caller ? caller : "?", ppc_le::model_name(s_ppc_le_model));
}

/* See ppc_data_needs_canonical_dr1. */
static void ppc_le_stray_data_access(uint32 instruction_pc, uint32 msr, uint32 ea,
                                     uint32 width)
{
	if (s_ppc_le_model != ppc_le::Model::Munge)
		return;   /* `stop`: pre-model behaviour (big-endian) until the fetch stop */
	/* dcbz (32 bytes) from an LE-fetched instruction: a whole cache block, so the
	 * munge (EA bits 29..31) cannot change which bytes it touches. */
	if (width >= 32u && instruction_pc == ns_ppc_le_fetch_pc) {
		++s_ppc_le.stray_allowed_block;
		return;
	}
	ppc_le_stop(instruction_pc == ns_ppc_le_fetch_pc
	                ? "le-data-access-outside-le-executor"
	                : "le-data-access-without-le-fetch",
	            instruction_pc, 0u, msr, ea);
}

/* One contiguous, page-internal data access of `width` bytes at the already-munged
 * address `aea`. `arch_ea` is the instruction's (unmunged) EA for this access, used
 * only for DAR. Returns false iff a DSI was delivered (the caller must then return
 * without any further effect). Loads return the big-endian value read at aea. */
bool powerpc_cpu::le_access(uint32 opcode, uint32 arch_ea, uint32 aea, unsigned width,
                            bool store, uint64 &value, bool atomic)
{
	using namespace newsheep::nkdr;
	using namespace newsheep::nkdr::internal;
	if ((aea >> 12) != ((static_cast<uint64>(aea) + width - 1u) >> 12))
		ppc_le_stop("le-contiguous-access-crosses-page", pc(), opcode, regs().msr, arch_ea);
	/* The munge is already applied, so the routing below must see a plain BE access:
	 * LE is masked from the msr it is handed (it consults DR/IR, never LE). This is the
	 * one admitted LE caller of ppc_data_needs_canonical_dr1. */
	const uint32 msr = regs().msr & ~ppc_le::kMsrLe;
	if (ppc_data_needs_canonical_dr1(regs_ptr(), pc(), msr, aea, width,
	        store ? VM_DATA_WRITE : VM_DATA_READ, atomic, opcode)) {
		const GuestDsiLiveOutcome outcome = ppc_data_canonical_dr1(
			aea, static_cast<uint8>(width), GuestByteOrder::BigEndian,
			store ? AccessKind::DataWrite : AccessKind::DataRead, pc(), store ? value : 0u);
		if (outcome.status() == GuestDsiLiveOutcomeStatus::FaultPrepared &&
		    outcome.has_delivery_plan()) {
			const GuestDsiLiveDeliveryPlan &plan = outcome.delivery_plan();
			ExcEntryPlan entry = dsi_exception_entry_plan(plan);
			/* DAR names the instruction's EA, not the munged one. The 7450 manual's
			 * software table-walk example de-munges (xori 7) before writing DAR, which
			 * is the documented intent; the hardware-walk DSI value is UNVERIFIED on
			 * silicon (PPC-LE-MODE.md). Translation, SRR0/SRR1 and DSISR are unchanged:
			 * the XOR never leaves the page. */
			entry.dar = arch_ea;
			const uint64 n = ++s_ppc_le.dsi;
			if (n <= 16)
				fprintf(stderr, "[PPC-LE] DSI #%llu pc=%08x op=%08x dar=%08x munged=%08x "
				        "dsisr=%08x handler=%08x\n", (unsigned long long)n, pc(), opcode,
				        arch_ea, aea, plan.dsisr(), plan.handler_pc());
			apply_exception_entry(entry, "HOST_DSI_LE", "le_access");
			return false;
		}
		if (outcome.status() != GuestDsiLiveOutcomeStatus::Completed ||
		    !outcome.has_transaction_result() ||
		    outcome.transaction_result().status != DataTransactionStatus::Completed ||
		    !outcome.transaction_result().witness.authenticated())
			ppc_le_stop("le-canonical-access-not-completed", pc(), opcode, regs().msr, arch_ea);
		if (!store)
			value = outcome.transaction_result().load_value;
		return true;
	}
	/* Flat route. MMIO is dispatched at the munged address, which is where the bus
	 * sees an LE access (the XOR happens before the bus interface; MPC7400UM 9.3.2).
	 * Receipt, because no LE device access has been observed yet. */
	MMIOResolvedSpan span;
	if (ppc_data_mmio_span(aea, width, &span) != MMIO_SPAN_ABSENT || vm_is_mmio(aea)) {
		const uint64 n = ++s_ppc_le.mmio;
		if (n <= 16)
			fprintf(stderr, "[PPC-LE] MMIO #%llu pc=%08x op=%08x ea=%08x munged=%08x "
			        "width=%u %s\n", (unsigned long long)n, pc(), opcode, arch_ea, aea,
			        width, store ? "store" : "load");
	}
	switch (width) {
	case 1:
		if (store) ppc_data_write_1(pc(), msr, aea, uint32(value));
		else value = ppc_data_read_1(pc(), msr, aea);
		break;
	case 2:
		if (store) ppc_data_write_2(pc(), msr, aea, uint32(value));
		else value = ppc_data_read_2(pc(), msr, aea);
		break;
	case 4:
		if (store) ppc_data_write_4(pc(), msr, aea, uint32(value));
		else value = ppc_data_read_4(pc(), msr, aea);
		break;
	case 8:
		if (store) ppc_data_write_8(pc(), msr, aea, value);
		else value = ppc_data_read_8(pc(), msr, aea);
		break;
	default:
		ppc_le_stop("le-access-width", pc(), opcode, regs().msr, arch_ea);
	}
	return true;
}

/* A scalar LE access of `size` bytes at architectural EA `ea`. `value` is the
 * register-side value: its least significant byte is the byte at EA (that is what LE
 * means to the program). Inside one doubleword this is ONE big-endian access at
 * contiguous_ea(); across a doubleword boundary every byte goes to EA^7 separately
 * (PEM 3.1.4.2), so the bytes are not contiguous and cannot be one access. */
bool powerpc_cpu::le_scalar(uint32 opcode, uint32 ea, unsigned size, bool store,
                            uint64 &value, bool atomic)
{
	if (ppc_le::within_doubleword(ea, size)) {
		if (ea & (size - 1u))
			++s_ppc_le.misaligned_contiguous;
		else
			++s_ppc_le.aligned;
		return le_access(opcode, ea, ppc_le::contiguous_ea(ea, size), size, store, value,
		                 atomic);
	}
	if (atomic)   /* callers trap misaligned lwarx/stwcx. first; never split one */
		ppc_le_stop("le-atomic-split", pc(), opcode, regs().msr, ea);
	++s_ppc_le.split;
	/* A split access to a device would turn one guest access into several bus cycles
	 * in an order the manuals do not pin for devices: refuse. This sees EA-classified
	 * MMIO only; a canonical-route endpoint is resolved inside the transaction. */
	for (unsigned i = 0; i < size; ++i) {
		MMIOResolvedSpan span;
		const uint32 b = ppc_le::byte_ea(ea + i);
		if (ppc_data_mmio_span(b, 1, &span) != MMIO_SPAN_ABSENT || vm_is_mmio(b))
			ppc_le_stop("le-split-access-to-mmio", pc(), opcode, regs().msr, ea);
	}
	if (store) {
		/* Bytes in ascending EA order. A DSI on a later byte (the split crosses a page)
		 * leaves the earlier bytes stored; the restarted instruction stores them again.
		 * Recorded as a limit in PPC-LE-MODE.md. */
		for (unsigned i = 0; i < size; ++i) {
			uint64 b = (value >> (8u * i)) & 0xffu;
			if (!le_access(opcode, ea + i, ppc_le::byte_ea(ea + i), 1, true, b))
				return false;
		}
		return true;
	}
	uint64 v = 0;
	for (unsigned i = 0; i < size; ++i) {
		uint64 b = 0;
		if (!le_access(opcode, ea + i, ppc_le::byte_ea(ea + i), 1, false, b))
			return false;
		v |= (b & 0xffu) << (8u * i);
	}
	value = v;
	return true;
}

/* Shared Alignment interrupt delivery, vector 0x600: SRR0 = this instruction,
 * SRR1 = masked MSR (keeps LE so rfi returns to LE), handler MSR from ILE,
 * DAR = the instruction's EA (unmunged), DSISR per PEM Table 6-14. Raised before
 * any register or memory effect. Foreign delivery validates the installed stub
 * before publishing the frame. */
void powerpc_cpu::deliver_alignment_interrupt(uint32 opcode, uint32 ea, const char *site)
{
	ExcEntryTable table = {};
	table.alignment_entry = ExcAlignmentVectorPC(regs().msr);
	ExcTransition t = ExcEnter(pc(), regs().msr, EXC_ALIGNMENT, &table);
	if (guest_vector_foreign())
		t = guest_vector_route(ns_guest_vec::kAlign, t, "alignment");
	NS_EXC_RING_HINT(ns_guest_vec::kAlign);
	ExcEntryPlan entry(t, ExcEntryPlan::WriteDarDsisr);
	entry.dar = ea;
	entry.dsisr = ExcAlignmentSyndrome(opcode);
	apply_exception_entry(entry, "HOST_ALIGN", site);
}

void powerpc_cpu::le_alignment_interrupt(uint32 opcode, uint32 ea, const char *why)
{
	const uint32 faulting_pc = pc();
	deliver_alignment_interrupt(opcode, ea, "le_alignment");
	const uint64 n = ++s_ppc_le.align_irq;
	if (n <= 16)
		fprintf(stderr, "[PPC-LE] ALIGN #%llu pc=%08x op=%08x dar=%08x dsisr=%08x "
		        "vector=%08x srr1=%08x why=%s\n", (unsigned long long)n, faulting_pc, opcode,
		        regs().dar, regs().dsisr, pc(), regs().srr1, why);
}

static inline uint64 ppc_le_bswap(uint64 v, unsigned size)
{
	switch (size) {
	case 2: return __builtin_bswap16(uint16(v));
	case 4: return __builtin_bswap32(uint32(v));
	default: return v;
	}
}

/* Returns false when the instruction is not a data-memory instruction this model owns
 * (the caller then runs the decoded handler). Returns true when it retired here or an
 * exception (alignment / DSI) was delivered here. */
bool powerpc_cpu::execute_le_memory(uint32 opcode, unsigned mnemo)
{
	enum Class { NONE, INT, FPS, FPD, FPIW, LWARX, STWCX, MULTI, VELEM, VQUAD, EXTCTL };
	Class cls = NONE;
	unsigned size = 0;
	bool load = false, update = false, indexed = false, sign = false, reverse = false;
#define LE_INT(M, SZ, LD, UP, IX, SG, RV) \
	case PPC_I(M): cls = INT; size = SZ; load = LD; update = UP; indexed = IX; \
		sign = SG; reverse = RV; break
#define LE_CLS(M, C, SZ, LD, UP, IX) \
	case PPC_I(M): cls = C; size = SZ; load = LD; update = UP; indexed = IX; break
	switch (mnemo) {
	LE_INT(LBZ,   1, true,  false, false, false, false);
	LE_INT(LBZU,  1, true,  true,  false, false, false);
	LE_INT(LBZX,  1, true,  false, true,  false, false);
	LE_INT(LBZUX, 1, true,  true,  true,  false, false);
	LE_INT(LHZ,   2, true,  false, false, false, false);
	LE_INT(LHZU,  2, true,  true,  false, false, false);
	LE_INT(LHZX,  2, true,  false, true,  false, false);
	LE_INT(LHZUX, 2, true,  true,  true,  false, false);
	LE_INT(LHA,   2, true,  false, false, true,  false);
	LE_INT(LHAU,  2, true,  true,  false, true,  false);
	LE_INT(LHAX,  2, true,  false, true,  true,  false);
	LE_INT(LHAUX, 2, true,  true,  true,  true,  false);
	LE_INT(LWZ,   4, true,  false, false, false, false);
	LE_INT(LWZU,  4, true,  true,  false, false, false);
	LE_INT(LWZX,  4, true,  false, true,  false, false);
	LE_INT(LWZUX, 4, true,  true,  true,  false, false);
	LE_INT(STB,   1, false, false, false, false, false);
	LE_INT(STBU,  1, false, true,  false, false, false);
	LE_INT(STBX,  1, false, false, true,  false, false);
	LE_INT(STBUX, 1, false, true,  true,  false, false);
	LE_INT(STH,   2, false, false, false, false, false);
	LE_INT(STHU,  2, false, true,  false, false, false);
	LE_INT(STHX,  2, false, false, true,  false, false);
	LE_INT(STHUX, 2, false, true,  true,  false, false);
	LE_INT(STW,   4, false, false, false, false, false);
	LE_INT(STWU,  4, false, true,  false, false, false);
	LE_INT(STWX,  4, false, false, true,  false, false);
	LE_INT(STWUX, 4, false, true,  true,  false, false);
	LE_INT(LHBRX, 2, true,  false, true,  false, true);
	LE_INT(LWBRX, 4, true,  false, true,  false, true);
	LE_INT(STHBRX, 2, false, false, true, false, true);
	LE_INT(STWBRX, 4, false, false, true, false, true);
	LE_CLS(LFS,    FPS, 4, true,  false, false);
	LE_CLS(LFSU,   FPS, 4, true,  true,  false);
	LE_CLS(LFSX,   FPS, 4, true,  false, true);
	LE_CLS(LFSUX,  FPS, 4, true,  true,  true);
	LE_CLS(STFS,   FPS, 4, false, false, false);
	LE_CLS(STFSU,  FPS, 4, false, true,  false);
	LE_CLS(STFSX,  FPS, 4, false, false, true);
	LE_CLS(STFSUX, FPS, 4, false, true,  true);
	LE_CLS(LFD,    FPD, 8, true,  false, false);
	LE_CLS(LFDU,   FPD, 8, true,  true,  false);
	LE_CLS(LFDX,   FPD, 8, true,  false, true);
	LE_CLS(LFDUX,  FPD, 8, true,  true,  true);
	LE_CLS(STFD,   FPD, 8, false, false, false);
	LE_CLS(STFDU,  FPD, 8, false, true,  false);
	LE_CLS(STFDX,  FPD, 8, false, false, true);
	LE_CLS(STFDUX, FPD, 8, false, true,  true);
	LE_CLS(STFIWX, FPIW, 4, false, false, true);
	LE_CLS(LWARX,  LWARX, 4, true,  false, true);
	LE_CLS(STWCX,  STWCX, 4, false, false, true);
	LE_CLS(LMW,    MULTI, 4, true,  false, false);
	LE_CLS(STMW,   MULTI, 4, false, false, false);
	LE_CLS(LSWI,   MULTI, 1, true,  false, false);
	LE_CLS(LSWX,   MULTI, 1, true,  false, true);
	LE_CLS(STSWI,  MULTI, 1, false, false, false);
	LE_CLS(STSWX,  MULTI, 1, false, false, true);
	LE_CLS(LVEBX,  VELEM, 1, true,  false, true);
	LE_CLS(LVEHX,  VELEM, 2, true,  false, true);
	LE_CLS(LVEWX,  VELEM, 4, true,  false, true);
	LE_CLS(STVEBX, VELEM, 1, false, false, true);
	LE_CLS(STVEHX, VELEM, 2, false, false, true);
	LE_CLS(STVEWX, VELEM, 4, false, false, true);
	LE_CLS(LVX,    VQUAD, 16, true,  false, true);
	LE_CLS(LVXL,   VQUAD, 16, true,  false, true);
	LE_CLS(STVX,   VQUAD, 16, false, false, true);
	LE_CLS(STVXL,  VQUAD, 16, false, false, true);
	LE_CLS(ECIWX,  EXTCTL, 4, true,  false, true);
	LE_CLS(ECOWX,  EXTCTL, 4, false, false, true);
	default:
		return false;   /* not a data-memory instruction (or munge-invariant) */
	}
#undef LE_INT
#undef LE_CLS

	/* Unavailable gates (NS_FP_GATE / NS_VEC_GATE) and the G3 AltiVec-illegal decode
	 * are decided by the decoded handler, exactly as in BE. If that handler then runs
	 * an access anyway (a permissive gate outcome), the stray check refuses it. */
	if (cls == FPS || cls == FPD || cls == FPIW || cls == VELEM || cls == VQUAD) {
		if (le_unavailable_gate_owns(opcode))
			return false;
		if ((cls == VELEM || cls == VQUAD) && ns_cpu_model_is_g3_pvr((uint32_t)PVR))
			return false;
	}

	++s_ppc_le.memops;
	const uint32 rd = rD_field::extract(opcode);
	const uint32 ra = rA_field::extract(opcode);
	const uint32 rb = rB_field::extract(opcode);
	/* Base exactly as the decode table's templates: update forms use GPR(rA) even for
	 * rA=0 (an invalid form there and here alike); others use (rA|0). */
	const uint32 base = update ? gpr(ra) : (ra ? gpr(ra) : 0u);
	uint32 ea;
	if (cls == MULTI && !indexed && size == 1)          /* lswi / stswi: EA = (rA|0) */
		ea = base;
	else
		ea = base + (indexed ? gpr(rb)
		                     : uint32(int32(int16(opcode & 0xffffu))));

	switch (cls) {
	case MULTI:
		/* 7400UM 4.6.6 / 7450UM 4.6.6: lmw, stmw, lswi, lswx, stswi, stswx always take
		 * an alignment interrupt in LE, whatever the EA or byte count. */
		le_alignment_interrupt(opcode, ea, "multiple-or-string");
		return true;
	case EXTCTL:
		ppc_le_stop("le-eciwx-ecowx-unsupported", pc(), opcode, regs().msr, ea);
	case INT: {
		uint64 v = 0;
		if (!load) {
			v = uint64(gpr(rd)) & (size == 4 ? 0xffffffffull : size == 2 ? 0xffffull : 0xffull);
			if (reverse)
				v = ppc_le_bswap(v, size);
		}
		/* Misaligned integer accesses do not trap on the 7400/7450/750 (PPC-LE-MODE.md
		 * section 2); le_scalar splits a doubleword-crossing one per byte. */
		if (!le_scalar(opcode, ea, size, !load, v))
			return true;
		if (load) {
			if (reverse)
				v = ppc_le_bswap(v, size);
			uint32 r = uint32(v);
			if (sign)
				r = uint32(int32(int16(uint16(r))));
			gpr(rd) = r;
		}
		if (update)
			gpr(ra) = ea;
		increment_pc(4);
		return true;
	}
	case FPS:
	case FPD:
	case FPIW: {
		/* FP accesses trap only when not word-aligned; a word-aligned double that is
		 * not doubleword-aligned is split per byte (7400UM/7450UM Table 6-1). */
		if (ea & 3u) {
			le_alignment_interrupt(opcode, ea, "fp-not-word-aligned");
			return true;
		}
		uint64 v = 0;
		if (!load) {
			const uint64 raw = fpr_dw(rd);
			v = cls == FPD ? raw : cls == FPIW ? uint64(uint32(raw))
			                                     : uint64(fp_store_single_convert(raw));
		}
		if (!le_scalar(opcode, ea, size, !load, v))
			return true;
		if (load)
			fpr_dw(rd) = cls == FPD ? v : fp_load_single_convert(uint32(v));
		if (update)
			gpr(ra) = ea;
		increment_pc(4);
		return true;
	}
	case LWARX: {
		if (ea & 3u) {   /* any endianness on these parts; trapped here only in LE */
			le_alignment_interrupt(opcode, ea, "lwarx-misaligned");
			return true;
		}
		uint64 v = 0;
		if (!le_scalar(opcode, ea, 4, false, v, true))
			return true;
		/* Reservation identity stays the architectural EA, as in execute_lwarx. Both
		 * lwarx and stwcx. are word accesses with the same XOR 4, so comparing munged
		 * or unmunged EAs gives the same answer. */
		regs().reserve_valid = 1;
		regs().reserve_addr = ea;
#if KPX_MAX_CPUS != 1
		regs().reserve_data = uint32(v);
#endif
		gpr(rd) = uint32(v);
		increment_pc(4);
		return true;
	}
	case STWCX: {
		if (ea & 3u) {
			le_alignment_interrupt(opcode, ea, "stwcx-misaligned");
			return true;
		}
		ppc_native_data_guard(pc(), regs().msr & ~ppc_le::kMsrLe,
		                      ppc_le::munge_aligned(ea, 4), 4, true, false);
		bool stored = false;
		if (regs().reserve_valid) {
			if (NsVmShadowReservationMatches(regs().reserve_addr, ea)) {
				uint64 v = gpr(rd);
				if (!le_scalar(opcode, ea, 4, true, v, true))
					return true;   /* DSI: CR0 and the reservation untouched */
				stored = true;
			}
			regs().reserve_valid = 0;
		}
		cr().clear(0);
		if (stored)
			cr().set(0, standalone_CR_EQ_field::mask());
		cr().set_so(0, xer().get_so());
		increment_pc(4);
		return true;
	}
	case VELEM: {
		/* AltiVec PEM 3.1.4: element accesses munge by size like scalars and the element
		 * lands in the mirrored slot (byte 15-m, halfword 7-m, word 3-m). No alignment
		 * interrupt: the EA is truncated to the element size, as in BE. */
		powerpc_vr &v_reg = vr(rd);
		ea &= ~(size - 1u);
		const unsigned m = (ea & 15u) / size;
		const unsigned slot = (16u / size) - 1u - m;
		uint64 v = 0;
		if (!load) {
			v = size == 1 ? operand_vD_V16QIm::get_element(v_reg, slot)
			  : size == 2 ? operand_vD_V8HIm::get_element(v_reg, slot)
			              : operand_vD_V4SI::get_element(v_reg, slot);
		}
		if (!le_scalar(opcode, ea, size, !load, v))
			return true;
		if (load) {
			if (size == 1) operand_vD_V16QIm::set_element(v_reg, slot, uint8(v));
			else if (size == 2) operand_vD_V8HIm::set_element(v_reg, slot, uint16(v));
			else operand_vD_V4SI::set_element(v_reg, slot, uint32(v));
		}
		increment_pc(4);
		return true;
	}
	case VQUAD: {
		/* AltiVec PEM 3.1.4: EA &= ~15, then vD <- MEM(EA+8,8) || MEM(EA,8): two
		 * doubleword accesses (XOR 0) with the halves swapped. Both lie in one page, so
		 * the first access's DSI precedes any effect and the second cannot fault
		 * differently. */
		powerpc_vr &v_reg = vr(rd);
		ea &= ~15u;
		if (load) {
			uint64 hi = 0, lo = 0;
			if (!le_access(opcode, ea + 8u, ea + 8u, 8, false, hi))
				return true;
			if (!le_access(opcode, ea, ea, 8, false, lo))
				return true;
			v_reg.w[0] = uint32(hi >> 32);
			v_reg.w[1] = uint32(hi);
			v_reg.w[2] = uint32(lo >> 32);
			v_reg.w[3] = uint32(lo);
		} else {
			uint64 hi = (uint64(v_reg.w[0]) << 32) | v_reg.w[1];
			uint64 lo = (uint64(v_reg.w[2]) << 32) | v_reg.w[3];
			if (!le_access(opcode, ea + 8u, ea + 8u, 8, true, hi))
				return true;
			if (!le_access(opcode, ea, ea, 8, true, lo))
				return true;
		}
		++s_ppc_le.aligned;
		increment_pc(4);
		return true;
	}
	case NONE:
		break;
	}
	return false;
}
