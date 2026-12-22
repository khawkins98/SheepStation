#include "ppc-jit-internal.h"

#ifdef __aarch64__
#if defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS)

/* Canonical blocks may span only instructions whose execution cannot change
 * instruction translation, fault, touch guest memory, or redirect control.
 * The current word may be any authenticated opcode; this whitelist decides
 * only whether it is safe to ask the sealed session for its successor.  Keep
 * this deliberately narrower than compile_one(): performance comes after a
 * cache/translation lease, which #1071 explicitly does not provide. */
static bool canonical_successor_is_safe(uint32_t op)
{
	const uint32_t opc = op >> 26;
	switch (opc) {
	case 7:  /* mulli */
	case 8:  /* subfic */
	case 10: /* cmpli */
	case 11: /* cmpi */
	case 12: /* addic */
	case 13: /* addic. */
	case 14: /* addi */
	case 15: /* addis */
	case 20: /* rlwimi */
	case 21: /* rlwinm */
	case 23: /* rlwnm */
	case 24: /* ori */
	case 25: /* oris */
	case 26: /* xori */
	case 27: /* xoris */
	case 28: /* andi. */
	case 29: /* andis. */
		return true;
	case 19: {
		/* CR-only forms. Branches, rfi and isync are intentionally absent. */
		const uint32_t xo = (op >> 1) & 0x3ffu;
		switch (xo) {
		case 0:   /* mcrf */
		case 33:  /* crnor */
		case 129: /* crandc */
		case 193: /* crxor */
		case 225: /* crnand */
		case 257: /* crand */
		case 289: /* creqv */
		case 417: /* crorc */
		case 449: /* cror */
			return true;
		default:
			return false;
		}
	}
	case 31: {
		const uint32_t xo = (op >> 1) & 0x3ffu;
		/* Exact LR/CTR moves are the only SPR accesses admitted.  In
		 * particular, SDR1/BAT/SR/MSR/TLB and time-base forms terminate. */
		if (xo == 339u || xo == 467u) {
			const uint32_t spr = ((op >> 16) & 0x1fu) |
			                     ((op >> 6) & 0x3e0u);
			return spr == 8u || spr == 9u;
		}
		switch (xo) {
		case 0:   /* cmp */
		case 8:   /* subfc */
		case 10:  /* addc */
		case 11:  /* mulhwu */
		case 19:  /* mfcr */
		case 24:  /* slw */
		case 26:  /* cntlzw */
		case 28:  /* and */
		case 32:  /* cmpl */
		case 40:  /* subf */
		case 60:  /* andc */
		case 75:  /* mulhw */
		case 104: /* neg */
		case 124: /* nor */
		case 136: /* subfe */
		case 138: /* adde */
		case 144: /* mtcrf */
		case 200: /* subfze */
		case 202: /* addze */
		case 232: /* subfme */
		case 234: /* addme */
		case 235: /* mullw */
		case 266: /* add */
		case 284: /* eqv */
		case 316: /* xor */
		case 412: /* orc */
		case 444: /* or */
		case 476: /* nand */
		case 512: /* mcrxr */
		case 536: /* srw */
		case 792: /* sraw */
		case 824: /* srawi */
		case 922: /* extsh */
		case 954: /* extsb */
			return true;
		default:
			return false;
		}
	}
	default:
		return false;
	}
}

static_assert(
	static_cast<uint8_t>(PpcJitAarch64CanonicalCompileStatus::Invalid) == 0,
	"zero-initialized canonical outcomes must fail closed");
static_assert(PPC_JIT_AARCH64_MAX_BLOCK_INSNS <= 512,
	"sealed live session and canonical compiler bounds must not drift wider");

#if !defined(PPC_JIT_STANDALONE_HARNESS)
/* The fixture consumes a copy while its lexical scope is live. Keeping only a
 * pointer/size avoids a production-side byte retention buffer; the scope and
 * literal ledger gate make this unobservable in ordinary canonical execution. */
static thread_local const uint8_t *s_canonical_fixture_code = NULL;
static thread_local size_t s_canonical_fixture_code_size = 0;

static void canonical_fixture_clear_code(void)
{
	if (ns_opcode_test_v0227_authority_dispatch_scope_active()) {
		s_canonical_fixture_code = NULL;
		s_canonical_fixture_code_size = 0;
	}
}

static void canonical_fixture_capture_code(const uint8_t *code, size_t size)
{
	if (ns_opcode_test_v0227_authority_dispatch_scope_active() &&
	    newsheep::nkdr::internal::guest_instruction_jit_live_execution_codegen_enabled()) {
		s_canonical_fixture_code = code;
		s_canonical_fixture_code_size = size;
	}
}

bool ppc_jit_aarch64_canonical_fixture_copy_code(
	uint8_t *out, size_t capacity, size_t *out_size)
{
	if (out_size)
		*out_size = 0;
	if (!out || !out_size ||
	    !ns_opcode_test_v0227_authority_dispatch_scope_active() ||
	    !newsheep::nkdr::internal::guest_instruction_jit_live_execution_codegen_enabled() ||
	    !s_canonical_fixture_code || s_canonical_fixture_code_size == 0 ||
	    capacity < s_canonical_fixture_code_size)
		return false;
	memcpy(out, s_canonical_fixture_code, s_canonical_fixture_code_size);
	*out_size = s_canonical_fixture_code_size;
	return true;
}
#else
bool ppc_jit_aarch64_canonical_fixture_copy_code(
	uint8_t *, size_t, size_t *out_size)
{
	if (out_size)
		*out_size = 0;
	return false;
}
#endif

static ppc_jit_aarch64_canonical_compile_result canonical_compile_status(
	PpcJitAarch64CanonicalCompileStatus status)
{
	ppc_jit_aarch64_canonical_compile_result result;
	result.status = status;
	return result;
}

static void canonical_discard_emission(JitCompilerState &jit, 
	newsheep::nkdr::internal::GuestInstructionJitLiveSession *session,
	uint32_t *code_start)
{
	const size_t code_bytes =
		(uint8_t *)jit.emit.code_ptr - (uint8_t *)code_start;
	/* Close a W^X write window even though no pointer to these bytes escapes.
	 * The write pointer deliberately remains at code_start, so the next compile
	 * overwrites the discarded translation. */
	jit_cache_end_write(code_start, code_bytes);
	jit.emit.code_ptr = code_start;
	newsheep::nkdr::internal::guest_instruction_jit_live_discard(session);
}

/* #1653 A1: sized NS_VM_DATA_REALM_KINDS (6), not 5. The old array could not hold
 * LOGICAL_DIRECT, and the increment below dropped it, so that verdict was UNCOUNTED
 * rather than zero. It should stay zero in THIS lane for a different reason -- see the
 * note at the increment -- but the counter must be able to say so. Consumers: the
 * INSTRUCTION-MMU-RAW fixture in sheepshaver_glue.cpp and the [REALM-SPLIT] exit
 * receipt in ppc-execute.cpp. */
extern "C" volatile uint64_t ns_canonical_scalar_realm_counts[NS_VM_DATA_REALM_KINDS] = {};
/* The canonical scalar IJIT calls this classifier at runtime instead of
 * emit_shadow_base. Keep its verdict population separate from emitted native
 * base attempts and from interpreted transactions; none are additive. */
static uint64_t s_shadow_ijit_scalar[2][NS_VM_DATA_REALM_KINDS];
/* BODY-only, postpublish DR=1 classifier population. A realm verdict does not
 * prove its memory operation completed or which host backing it used. The
 * separate checked witness makes a zero overlap meaningful only while this
 * exact scalar lane and translation regime were live. */
static uint64_t s_shadow_ijit_body_checked[2]; /* [read/write] */
static uint64_t s_shadow_ijit_body_overlap[2][NS_VM_DATA_REALM_KINDS];
void ns_shadow_ijit_scalar_summary(void)
{
	for (unsigned phase = 0; phase < 2; ++phase) {
		uint64_t total = 0;
		for (unsigned kind = 0; kind < NS_VM_DATA_REALM_KINDS; ++kind)
			total += s_shadow_ijit_scalar[phase][kind];
		fprintf(stderr, "[SHADOW-ACCESS] lane=ijit-scalar phase=%s mode=%s "
		        "status=%s verdicts=%llu mmio=%llu emu=%llu natmem=%llu "
		        "slow=%llu fatal=%llu logical=%llu "
		        "scope=runtime-classifier-verdicts\n",
		        phase ? "post" : "pre",
		        phase ? (ns_m18_vm_shadow_geometry.mode == NS_VM_SHADOW_ACTIVE_SUBPAGE ? "SUBPAGE" :
		                 ns_m18_vm_shadow_geometry.mode == NS_VM_SHADOW_ACTIVE_HOST_ALIAS ? "HOST_ALIAS" :
		                 "UNKNOWN") : "not-applicable",
		        total ? "LIVE" : "NON-MEASUREMENT", (unsigned long long)total,
		        (unsigned long long)s_shadow_ijit_scalar[phase][VM_DATA_MMIO_SLOW],
		        (unsigned long long)s_shadow_ijit_scalar[phase][VM_DATA_EMU_DIRECT],
		        (unsigned long long)s_shadow_ijit_scalar[phase][VM_DATA_NATMEM_DIRECT],
		        (unsigned long long)s_shadow_ijit_scalar[phase][VM_DATA_CANONICAL_SLOW],
		        (unsigned long long)s_shadow_ijit_scalar[phase][VM_DATA_FATAL],
		        (unsigned long long)s_shadow_ijit_scalar[phase][VM_DATA_LOGICAL_DIRECT]);
	}
	for (unsigned rw = 0; rw < 2; ++rw) {
		uint64_t overlap = 0;
		for (unsigned kind = 0; kind < NS_VM_DATA_REALM_KINDS; ++kind)
			overlap += s_shadow_ijit_body_overlap[rw][kind];
		fprintf(stderr, "[SHADOW-ACCESS] lane=ijit-scalar-body phase=post mode=%s "
		        "access=%s status=%s dr1_checked=%llu body_overlap=%llu "
		        "mmio=%llu emu=%llu natmem=%llu slow=%llu fatal=%llu "
		        "logical=%llu scope=body-intersection-classifier-attempts\n",
		        ns_m18_vm_shadow_geometry.mode == NS_VM_SHADOW_ACTIVE_SUBPAGE ? "SUBPAGE" :
		        ns_m18_vm_shadow_geometry.mode == NS_VM_SHADOW_ACTIVE_HOST_ALIAS ? "HOST_ALIAS" :
		        "UNKNOWN", rw ? "write" : "read",
		        s_shadow_ijit_body_checked[rw] ? "LIVE" : "NON-MEASUREMENT",
		        (unsigned long long)s_shadow_ijit_body_checked[rw],
		        (unsigned long long)overlap,
		        (unsigned long long)s_shadow_ijit_body_overlap[rw][VM_DATA_MMIO_SLOW],
		        (unsigned long long)s_shadow_ijit_body_overlap[rw][VM_DATA_EMU_DIRECT],
		        (unsigned long long)s_shadow_ijit_body_overlap[rw][VM_DATA_NATMEM_DIRECT],
		        (unsigned long long)s_shadow_ijit_body_overlap[rw][VM_DATA_CANONICAL_SLOW],
		        (unsigned long long)s_shadow_ijit_body_overlap[rw][VM_DATA_FATAL],
		        (unsigned long long)s_shadow_ijit_body_overlap[rw][VM_DATA_LOGICAL_DIRECT]);
	}
}
#if !defined(PPC_JIT_STANDALONE_HARNESS)
/* #1621 S0 ijit lane (ppc-execute.cpp ns_fl_ijit_note).  Latched on first use:
 * the census arms at static init, before any block can call the realm. */
extern "C" void ns_fl_ijit_note(uint32_t ea, uint32_t msr, uint32_t kind, uint32_t write_access);
extern "C" uint32_t ns_fl_ijit_armed_flag(void);
static int s_fl_ijit_on = -1;   /* constant-initialised: no static-init order hazard */
#define ns_fl_ijit_lane_on \
	(s_fl_ijit_on < 0 ? (s_fl_ijit_on = (int)ns_fl_ijit_armed_flag()) : s_fl_ijit_on)
/* #1621 Option 1 ijit counters by NsMrtDecision; read weakly by the ppc-execute.cpp report. */
extern "C" uint64_t ns_mrt_ijit_counts[NS_MRT_IJIT_SLOTS] = {};
extern "C" uint8_t ns_mrt_armed_flag;   /* ppc-execute.cpp */
extern "C" NsMrtToken ns_mrt_token;     /* ppc-execute.cpp */
#endif
#if !defined(PPC_JIT_STANDALONE_HARNESS)
/* #2011 NS_M18_RAMTOP_BAND_GUARD (sheepshaver_glue.cpp, default off): the last
 * scalar-realm resolution, read by the guard's SIGSEGV handler on this same CPU
 * thread to name the ijit instruction behind a trapped band store.  Observer
 * only: written after the verdict is final, never read back here. */
#include "ramtop_band_guard.h"
extern "C" volatile uint32_t ns_rtbg_armed_flag;
extern "C" RtbRealmSnap ns_rtbg_realm;
#endif

static_assert(VM_DATA_MMIO_SLOW == 0 && VM_DATA_EMU_DIRECT == 1 &&
	VM_DATA_NATMEM_DIRECT == 2 && VM_DATA_CANONICAL_SLOW == 3 &&
	VM_DATA_FATAL == 4,
	"canonical scalar emitted branch immediates must match shared realm ABI");
#if !defined(PPC_JIT_STANDALONE_HARNESS)
static_assert(RTB_REALM_NATMEM_DIRECT == (uint32_t)VM_DATA_NATMEM_DIRECT,
	"#2011 band guard's NATMEM_DIRECT constant must match the realm ABI");
#endif

#if !defined(PPC_JIT_STANDALONE_HARNESS)
#include "ns_lowmem_write_obs.h"
#include "ns_2337_shutdown_history.h"
/* #1959 NS_LOWMEM_WRITE_OBS hook (default NULL = off; contract in ns_lowmem_write_obs.h). */
ns_lmwo_hook_fn ns_lmwo_hook_jit;
#endif

extern "C" uint32_t ppc_jit_canonical_scalar_realm(
	uint32_t ea, uint32_t width, uint32_t instruction_pc, uint32_t msr,
	uint32_t write_access)
{
	if (ns_core99_native_engine_active()) return VM_DATA_CANONICAL_SLOW;
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	/* B-prime (#2847 E1): with XLATE armed the ijit has no TLB of its own, so every DR=1
	 * scalar goes to the canonical slow path, which re-executes it through the interpreter's
	 * XLATE seam (the ijit's half of "every lane translates", design §3.1).  Speed limit, not
	 * a correctness one; the product arm does not run the ijit. */
	if (__builtin_expect(ns_xlate_armed != 0, 0) && (msr & 0x10u) != 0)
		return VM_DATA_CANONICAL_SLOW;
#endif
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	/* #1959: the ijit asks this realm for every scalar data operand before it chooses a
	 * route, so an MSR[DR]=0 store is seen here even when the verdict is NATMEM_DIRECT (the
	 * emitted arm then stores inline and no later hook sees it).  A CANONICAL_SLOW verdict
	 * re-executes in the interpreter, which reports the same store again as dr0i: the two
	 * agents are counted separately and must not be summed. */
	if (__builtin_expect(ns_lmwo_hook_jit != 0, 0) && write_access && (msr & 0x10u) == 0)
		ns_lmwo_hook_jit(NS_LMWO_AGENT_DR0_IJIT, ea, ea, width, instruction_pc);
#endif
	MMIOResolvedSpan resolved;
	VmDataRealmRequest request = {};
	request.ea = ea;
	request.width = width;
	request.instruction_pc = instruction_pc;
	request.msr = msr;
	request.access = write_access ? VM_DATA_WRITE : VM_DATA_READ;
	request.atomic = false;
	request.mmio = MMIOBusClassifySpan(ea, width, &resolved);
	request.shadow_active = ns_m18_vm_shadow_active_flag != 0;
	request.shadow = ns_m18_vm_shadow_geometry;
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	/* #2041: IRP-alias collateral -> NATMEM_DIRECT (the forge bytes, as the legacy JIT
	 * and host C++ see them).  This lane never sets arena_context, so every request here
	 * is non-arena.  Zero record = inactive. */
	request.irp_collateral = ns_m18_irp_collateral;
#endif
	request.ram_base = RAMBase;
	request.ram_size = RAMSize;
	request.rom_base = ROMBase;
	request.rom_size = ROM_SIZE;
	request.dr0_backing_valid =
		NsVmDirectRamContains(0u, RAMBase, ea, width) ||
		NsVmDirectRamContains(RAMBase, RAMSize, ea, width) ||
		NsVmDirectRamContains(ROMBase, ROM_SIZE, ea, width);
	request.dr1_bat_identity_span =
		request.shadow_active && pml_live_span_is_identity(ea, width) != 0;
	/* #1151 spike (NS_M18_HTAB_FAULT=1): see ppc_data_needs_canonical_dr1. */
	if (__builtin_expect(ns_m18_htab_fault_armed() > 0, 0) && request.shadow_active &&
	    (msr & 0x10u) != 0 && !NsVmArenaInstructionPc(instruction_pc)) {
		ns_m18_htab_fault_note(NS_M18_HTAB_FAULT_CONSULTED);
		const bool bat_identity = pml_live_span_is_bat_identity(ea, width) != 0 ||
			NsVmDirectRamContains(ROMBase, ROM_SIZE, ea, width);
		if (request.dr1_bat_identity_span && !bat_identity)
			ns_m18_htab_fault_note(NS_M18_HTAB_FAULT_REROUTED);
		request.dr1_bat_identity_span = bat_identity;
		ns_m18_htab_fault_trace("consult-jit", instruction_pc, ea, width, msr,
		        bat_identity, write_access, pml_live_get_sdr1());
	}
	/* Compatibility boundary: pml_live_span_is_identity() inherits the legacy
	 * consult API's identity-on-soft-miss result. Inside a bounded direct aperture
	 * that retains the old direct mapping, but it is not proof of an architectural
	 * PTE translation. Replacing the unconditional query is a later optimization. */
	VmDataRealmKind kind = VmDataRealmClassify(request).kind;
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	if (__builtin_expect(request.irp_collateral.hi != 0, 0) &&
	    kind == VM_DATA_NATMEM_DIRECT &&
	    NsVmAliasCollateralContains(request.irp_collateral, ea, width))
		++ns_m18_irp_collateral_routes[1];
#endif
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	/* #1621 Option 1 (NS_MEMRETRY_TOKEN_ROUTE, default ON since #1883): same decision as the interpreter
	 * classifier (ns_memretry_token.h).  Pure here: the token is not advanced or expired, because a
	 * CANONICAL_SLOW verdict re-executes the instruction in the interpreter, which applies the
	 * decision, counts the outcome and owns the route cap.  OFF cost: one byte compare. */
	if (__builtin_expect(ns_mrt_armed_flag != 0, 0) &&
	    instruction_pc - (uint32_t)NS_MRT_LEAF_LO <= (uint32_t)(NS_MRT_LEAF_HI - NS_MRT_LEAF_LO)) {
		NsMrtQuery q = {};
		q.armed = true; q.shadow_published = request.shadow_active;
		q.pc = instruction_pc; q.msr = msr; q.ea = ea; q.width = width;
		q.verdict = kind == VM_DATA_NATMEM_DIRECT ? NS_MRT_VERDICT_NATMEM_DIRECT
			: kind == VM_DATA_CANONICAL_SLOW ? NS_MRT_VERDICT_CANONICAL_SLOW : NS_MRT_VERDICT_OTHER;
		if (ns_mrt_candidate(&q)) {
			if (ns_mrt_token.live) {
				/* Age is judged by the interpreter (its clock origin is private to ppc-execute.cpp):
				 * here the token is treated as young (now = set_ms).  If the interpreter then finds it
				 * expired it keeps the flat verdict, so the two lanes cannot disagree on the result. */
				q.now_ms = ns_mrt_token.set_ms;
				q.dbat_covered = pml_live_span_dbat_translate(ea, width, msr, NULL) != 0;
				q.edp_redirect = ns_edp_redirect_offset(ea, width) != -1;
			}
			const NsMrtDecision d = ns_mrt_decide(&ns_mrt_token, &q);
			++ns_mrt_ijit_counts[d];
			if (d == NS_MRT_ROUTE)
				kind = VM_DATA_CANONICAL_SLOW;
		}
	}
#endif
	/* #1621 S1a (NS_M18_BLUE_VIEW=low, default off): a flat verdict for an EA below
	 * 0x00c00000 is served through the S1 alias when MSR[DR]=1 (the EMU arm, whose
	 * base's low range is the alias) and physically when DR=0 (the NATMEM arm, x19 =
	 * NATMEM for every canonical block).  Slow, MMIO and fatal verdicts stand. */
	if (__builtin_expect(ns_s1_jit_mode != 0, 0) && ea < s1::LOW_END &&
	    (kind == VM_DATA_NATMEM_DIRECT || kind == VM_DATA_EMU_DIRECT))
		kind = (msr & s1::MSR_DR) ? VM_DATA_EMU_DIRECT : VM_DATA_NATMEM_DIRECT;
	/* #1653 A1. This lane leaves request.arena_context false (see the request build
	 * above), so VmDataRealmClassify never takes its arena branch here: LOGICAL_DIRECT
	 * is structurally unreachable in the ijit scalar realm, and a non-zero count in that
	 * column would mean the request shape changed. That is also why this counter CANNOT
	 * answer "how much of the arena is served flat" -- it has no arena population. The
	 * interpreter counters below own that question. */
	if ((unsigned)kind < (unsigned)NS_VM_DATA_REALM_KINDS) {
		++ns_canonical_scalar_realm_counts[(unsigned)kind];
		if (__builtin_expect(ns_shadow_access_census_enabled(), false)) {
			++s_shadow_ijit_scalar[request.shadow_active ? 1 : 0][(unsigned)kind];
			if (request.shadow_active && (msr & 0x10u)) {
				const unsigned rw = write_access ? 1u : 0u;
				++s_shadow_ijit_body_checked[rw];
				const uint64_t body_lo = request.shadow.ea;
				const uint64_t body_hi = body_lo + request.shadow.size;
				const uint64_t access_hi = (uint64_t)ea + width;
				/* A crossing operand intersects the BODY even when neither endpoint
				 * is contained. Use 64-bit ends so a 32-bit wrap cannot fake a hit. */
				if (width && body_hi > body_lo && access_hi > body_lo &&
				    (uint64_t)ea < body_hi)
					++s_shadow_ijit_body_overlap[rw][(unsigned)kind];
			}
		}
#if !defined(PPC_JIT_STANDALONE_HARNESS)
		/* #1621 S0 ijit lane (NS_M18_FLATMAP_CENSUS_LANES=ijit, default off).  Same
		 * condition as the [REALM-SPLIT] increment above, so its census_notes must
		 * equal that receipt's ijit-scalar total exactly.  `kind` by value; the
		 * observer returns void and cannot change the verdict returned below.
		 * Off: one load and a predicted-not-taken branch. */
		if (__builtin_expect(ns_fl_ijit_lane_on, 0))
			ns_fl_ijit_note(ea, msr, (uint32_t)kind, write_access);
#endif
	}
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	/* #1620 T1a W-B (NS_M18_EDP_REDIRECT, default off). The classifier sends every forge
	 * window operand to EMU_DIRECT, whose emitted arm adds a host base to the guest EA. When
	 * the gate was armed at translation time that arm loads ns_edp_redirect_scalar_base
	 * instead of ns_m18_natmem_emu_base, and this call chooses the value: the natmem_emu base
	 * as before, or the redirect base for an operand wholly inside the forge EDP page, so
	 * base + ea lands on the live EDP page. Only an EMU_DIRECT verdict is redirected: a slow
	 * or MMIO verdict re-executes through the interpreter, where W-A redirects it. NOT
	 * established: forms that never call this realm (they fall back to the interpreter, W-A).
	 * The base cell is a process global written here and read by the emitted arm right after
	 * this call returns on the same CPU thread; no other thread runs guest code. */
	if (__builtin_expect(ns_edp_redirect_armed != 0, 0)) {
		ns_edp_redirect_scalar_base = ns_m18_natmem_emu_base;
		const int edp_off = ns_edp_redirect_offset(ea, width);
		if (__builtin_expect(edp_off != -1, 0)) {
			if (edp_off >= 0 && kind == VM_DATA_EMU_DIRECT) {
				ns_edp_redirect_scalar_base = ns_edp_redirect_jit_base;
				ns_edp_redirect_count[NS_EDP_REDIRECT_W_B]
					[ns_m18_vm_shadow_active_flag != 0]++;
			} else if (edp_off < 0) {
				ns_edp_redirect_straddle[NS_EDP_REDIRECT_W_B]++;
			}
		}
	}
#endif
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	/* #2011: snapshot for the band guard.  Off: one load, predicted not taken. */
	if (__builtin_expect(ns_rtbg_armed_flag != 0, 0)) {
		ns_rtbg_realm.pc = instruction_pc;
		ns_rtbg_realm.ea = ea;
		ns_rtbg_realm.width = width;
		ns_rtbg_realm.write = write_access ? 1u : 0u;
		ns_rtbg_realm.kind = (uint32_t)kind;
	}
#endif
	return (uint32_t)kind;
}

extern "C" void ppc_jit_canonical_scalar_fatal(
	uint32_t pc, uint32_t ea, uint32_t width,
	uint32_t msr, uint32_t srr0, uint32_t srr1,
	const void *state, uint32_t opcode)
{
	/* #2337: the rejected EA alone cannot distinguish an unbacked DR=0
	 * access from other realm failures. These are the current CPU registers
	 * passed by the fatal arm, not a guessed mode or a second translation.
	 * SRR0/SRR1 name the saved exception state, not its producer or proof of
	 * a nested DSI; retaining them makes the next abort diagnosable. */
	fprintf(stderr,
	        "[GUEST-IJIT] FATAL scalar realm pc=%08x ea=%08x width=%u "
	        "msr=%08x srr0=%08x srr1=%08x\n",
	        pc, ea, width, msr, srr0, srr1);
	/* The scalar barrier flushed this CPU's RSTATE before classification.
	 * Keep the pointer inputs even with history OFF: enabling counters to
	 * diagnose a rare abort can change the path that produces it. These are
	 * register-image low words and the compiled opcode, not a new guest read
	 * or proof of an input's writer. state_pc can differ from the fault PC. */
	if (state) {
		const uint8_t *bytes = static_cast<const uint8_t *>(state);
		const auto word = [bytes](uint32_t offset) {
			uint32_t value;
			memcpy(&value, bytes + offset, sizeof(value));
			return value;
		};
		fprintf(stderr,
		        "[GUEST-IJIT] FATAL-STATE state=%llx compiled_op=%08x "
		        "state_pc=%08x lr=%08x ctr=%08x "
		        "scope=flushed-RSTATE-low32 producer=UNMEASURED\n",
		        (unsigned long long)(uintptr_t)state, opcode,
		        word(PPCR_PC), word(PPCR_LR), word(PPCR_CTR));
		for (unsigned i = 0; i < 32; ++i)
			fprintf(stderr, "[GUEST-IJIT] FATAL-GPR r%u=%08x\n",
			        i, word(PPCR_GPR(i)));
	} else {
		fprintf(stderr, "[GUEST-IJIT] FATAL-STATE UNAVAILABLE "
		        "reason=null-RSTATE compiled_op=%08x\n", opcode);
	}
	fflush(stderr);
	abort();
}

static bool canonical_scalar_shape(uint32_t op, uint32_t *width,
	                               bool *write, bool *sign_extend)
{
	*write = false;
	*sign_extend = false;
	switch (op >> 26) {
	case 32: *width = 4; return true; /* lwz */
	case 36: *width = 4; *write = true; return true; /* stw */
	case 34: *width = 1; return true; /* lbz */
	case 38: *width = 1; *write = true; return true; /* stb */
	case 40: *width = 2; return true; /* lhz */
	case 42: *width = 2; *sign_extend = true; return true; /* lha */
	case 44: *width = 2; *write = true; return true; /* sth */
	default: return false;
	}
}

static void patch_b_cond(uint32_t *site, uint32_t *target, unsigned cc)
{
	const int32_t off = (int32_t)((uint8_t *)target - (uint8_t *)site);
	*site = 0x54000000u | (((off >> 2) & 0x7ffff) << 5) | (cc & 15u);
}

/* #1166 R1 gate: join the two FAST arms of the scalar transaction to a
 * continuation instead of returning to the dispatcher.  NewWorld default ON;
 * NS_IJIT_JOIN_SCALAR=0 keeps the original block shape for recovery and A/B.
 *
 * WHY: post-publish the canonical lane retires ~1.40 guest instructions per
 * dispatch, so the dispatcher loop, the receipt/ledger seams and the full
 * per-word revalidation are amortised over 1.4 instructions.  Every scalar
 * memory access ends the block, and a static zero-boot estimate
 * (SheepShaver/tools/canonical-block-extent.py) put the seven scalar forms at
 * 49.1% of all terminators.  See docs/newworld-boot/I1166-LANE-DEMOTION-COST.md
 * section 5 (R1) and I1166-SCALAR-JOIN.md for the pre-registered acceptance
 * test.
 *
 * WHY IT CONSUMES NO HAZARD ZERO: this is codegen SHAPE only.  The continuation
 * words are probed through the same sealed guest_instruction_jit_live session,
 * land in the same record set, and are revalidated by the same per-word
 * architectural walk (SR, BAT pair, both PTE words, exact opcode byte compare)
 * on every translation-cache hit.  The routing predicates, the eleven geometry
 * sites and the EA-keyed authority model are untouched.
 *
 * ALTERNATIVE REJECTED: admitting the seven scalar forms in
 * canonical_successor_is_safe() unconditionally.  That would also extend blocks
 * across compile_one()-emitted loads on the PRE-publish path, which is a wider
 * change than was sized and is not the lane under study.  The join is therefore
 * conditioned on the scalar terminator having actually emitted.
 *
 * RISK, NAMED: longer blocks retain more records per cached block.  The
 * 32-record ceiling admits the measured 9-24 word joins, but longer entries
 * still refuse retention and every hit revalidates every retained word.  Hazard H7
 * (cross-page speculative tail decode) also gets more exposure; see the doc.
 *
 * The receipt is printed unconditionally at first evaluation so armed=0 is
 * distinguishable from "never evaluated".  Product builds use the graduated
 * gate so the resolved config and the JIT agree.  The standalone JIT harness
 * has no machine profile, so it keeps the old unjoined baseline. */
static bool canonical_scalar_join_armed(void)
{
	static int armed = -1;
	if (__builtin_expect(armed < 0, 0)) {
#if defined(PPC_JIT_STANDALONE_HARNESS)
		armed = 0;
#else
		armed = MachineFrontierGate("NS_IJIT_JOIN_SCALAR") ? 1 : 0;
#endif
		fprintf(stderr,
		        "[IJIT] scalar continuation join armed=%d"
		        " (NS_IJIT_JOIN_SCALAR)\n", armed);
		fflush(stderr);
	}
	return armed != 0;
}

/* Emit one complete scalar transaction.  Unarmed, every runtime arm terminates
 * and *all_paths_exit is set.  Armed (#1166 R1), the two FAST arms (EMU_DIRECT,
 * NATMEM_DIRECT) fall through to a continuation point after the slow arm; the
 * two SLOW arms and the FATAL arm still exit exactly as today, so the block is
 * only PARTIALLY terminal.  The architectural PC store at pc+4 is kept on the
 * fast path even when joining: a direct host access can still fault, and the
 * host fault path recovers the guest PC from PPCR_PC. */
static bool emit_canonical_scalar_terminator(JitCompilerState &jit, uint32_t op, uint32_t pc,
                                             bool *all_paths_exit)
{
	uint32_t width = 0;
	bool write = false, sign_extend = false;
	if (!canonical_scalar_shape(op, &width, &write, &sign_extend))
		return false;
	const bool join = canonical_scalar_join_armed();
	if (all_paths_exit)
		*all_paths_exit = !join;

	lazy_flush_cr0(jit);
	ra_flush_all(jit);
	if (join) {
		/* MEASURED DEFECT, not a precaution: without this the joined block
		 * emits a wild EA and trips `[GUEST-IJIT] FATAL scalar realm`
		 * (pc=00f23f14 ea=e6cecdb3, run sj-B-4, 2026-09-04).
		 *
		 * `ra_flush_all()` WRITES BACK dirty registers but deliberately does
		 * NOT invalidate the mappings -- `ra_host_to_ppc[]`/`ra_dirty[]` are
		 * untouched. That was harmless while every arm of this terminator
		 * exited immediately. It is not harmless across a continuation join:
		 *   - the GPR pool is x21..x28 and this terminator uses x21 (the EA)
		 *     and x22 (the store datum) as hand-coded scratch, so the
		 *     continuation would read a guest GPR out of a register now
		 *     holding an address;
		 *   - the FP pool is v16..v23, and under AAPCS v16-v31 are CALLER
		 *     saved, so the `blr` to ppc_jit_canonical_scalar_realm destroys
		 *     every one of them.
		 * Everything dirty has just been written back, so invalidating the
		 * whole map is lossless -- the continuation reloads from RSTATE.
		 * ALTERNATIVE (not taken): invalidate only x21/x22 and the FP map,
		 * keeping x23..x28 cached (they are callee-saved and untouched here).
		 * That is a real optimization and is left as follow-up work; taking it
		 * now would trade a provably-correct reset for a second chance at the
		 * same class of wild-EA bug inside the run that is meant to measure
		 * the first one. */
		ra_reset();
		ra_fp_reset(jit);
	}
	const unsigned ra = PPC_RA(op);
	if (ra)
		a64_ldr_w_imm(jit.emit, 21, RSTATE, PPCR_GPR(ra));
	else
		emit_load_imm32(jit, 21, 0);
	const int32_t displacement = (int16_t)(op & 0xffffu);
	if (displacement) {
		emit_load_imm32(jit, 16, displacement);
		emit32(jit, 0x0B000000u | (16u << 16) | (21u << 5) | 21u); /* ADD W21,W21,W16 */
	}
	if (write)
		a64_ldr_w_imm(jit.emit, 22, RSTATE, PPCR_GPR(PPC_RS(op)));

	a64_mov_reg(jit.emit, 0, 21);
	emit_load_imm32(jit, 1, (int32_t)width);
	emit_load_imm32(jit, 2, (int32_t)pc);
	a64_ldr_w_imm(jit.emit, 3, RSTATE, PPCR_MSR);
	emit_load_imm32(jit, 4, write ? 1 : 0);
	emit_load_imm64(jit, 16,
		(uint64_t)(uintptr_t)&ppc_jit_canonical_scalar_realm);
	a64_blr(jit.emit, 16);

	/* CMP W0,#realm followed by patched B.EQ arms. */
	emit32(jit, 0x7100001fu | (VM_DATA_EMU_DIRECT << 10));
	uint32_t *to_emu = jit.emit.code_ptr; emit32(jit, 0);
	emit32(jit, 0x7100001fu | (VM_DATA_NATMEM_DIRECT << 10));
	uint32_t *to_natmem = jit.emit.code_ptr; emit32(jit, 0);
	emit32(jit, 0x7100001fu | (VM_DATA_MMIO_SLOW << 10));
	uint32_t *to_slow0 = jit.emit.code_ptr; emit32(jit, 0);
	emit32(jit, 0x7100001fu | (VM_DATA_CANONICAL_SLOW << 10));
	uint32_t *to_slow3 = jit.emit.code_ptr; emit32(jit, 0);

	/* Fatal/unknown classifier result. */
#if defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS)
	/* #2337: compile this read-only receipt only when its startup gate is on.
	 * The scalar barrier already flushed RSTATE; x21 retains the rejected EA
	 * across this C call. Successful arms branch past all observer work. */
	if (ns_m18_2337_history_on) {
		a64_mov_reg(jit.emit, 0, RSTATE);
		emit_load_imm32(jit, 1, (int32_t)pc);
		emit_load_imm32(jit, 2, (int32_t)op);
		a64_mov_reg(jit.emit, 3, 21);
		emit_load_imm64(jit, 16, (uint64_t)(uintptr_t)&ns_m18_2337_history_fatal);
		a64_blr(jit.emit, 16);
	}
#endif
	emit_load_imm32(jit, 0, (int32_t)pc);
	a64_mov_reg(jit.emit, 1, 21);
	emit_load_imm32(jit, 2, (int32_t)width);
	/* Only the fatal arm reads this snapshot. RSTATE is callee-saved across
	 * the classifier call; the scalar register barrier above has already
	 * written back guest state. Do not add observer work to successful arms. */
	a64_ldr_w_imm(jit.emit, 3, RSTATE, PPCR_MSR);
	a64_ldr_w_imm(jit.emit, 4, RSTATE, PPCR_SRR0);
	a64_ldr_w_imm(jit.emit, 5, RSTATE, PPCR_SRR1);
	a64_mov_reg(jit.emit, 6, RSTATE);
	emit_load_imm32(jit, 7, (int32_t)op);
	emit_load_imm64(jit, 16,
		(uint64_t)(uintptr_t)&ppc_jit_canonical_scalar_fatal);
	a64_blr(jit.emit, 16);
	uint32_t *fatal_spin = jit.emit.code_ptr;
	emit32(jit, 0x14000000u); /* unreachable self-branch */
	(void)fatal_spin;

	uint32_t *emu = jit.emit.code_ptr;
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	/* #1620 T1a W-B: armed at translation time, the EMU arm loads the per-call base the realm
	 * chose (natmem_emu base, or the live-EDP redirect base). Gate off: byte-identical. */
	emit_load_imm64(jit, 16, ns_edp_redirect_armed
		? (uint64_t)(uintptr_t)&ns_edp_redirect_scalar_base
		: (uint64_t)(uintptr_t)&ns_m18_natmem_emu_base);
#else
	emit_load_imm64(jit, 16, (uint64_t)(uintptr_t)&ns_m18_natmem_emu_base);
#endif
	emit32(jit, 0xF9400000u | (16u << 5) | 10u); /* LDR X10,[X16] */
	uint32_t *emu_to_access = jit.emit.code_ptr; emit32(jit, 0);

	uint32_t *natmem = jit.emit.code_ptr;
	emit32(jit, 0xAA0003E0u | (RMEMBASE << 16) | 10u); /* MOV X10,X19 */
	uint32_t *access = jit.emit.code_ptr;
	/* Only the direct EMU/NATMEM arms reach here; slow arms use the interpreter. */
	emit_wp3_arena_attempt(jit, 21, width, write, pc, true);
	{
		jit_mmio_source_scope mmio_pc_scope(pc);
		if (!write) {
			if (width == 4) {
				jit_mmio_site_pc_note(jit.emit.code_ptr);
				a64_ldr_w_reg(jit.emit, 16, 10, 21);
				emit32(jit, 0x5AC00800u | (16u << 5) | 16u); /* REV W16,W16 */
			} else if (width == 2) {
				jit_mmio_site_pc_note(jit.emit.code_ptr);
				a64_ldrh_reg(jit.emit, 16, 10, 21);
				emit32(jit, 0x5AC00400u | (16u << 5) | 16u); /* REV16 W16,W16 */
				if (sign_extend)
					emit32(jit, 0x13003C00u | (16u << 5) | 16u); /* SXTH W16,W16 */
			} else {
				jit_mmio_site_pc_note(jit.emit.code_ptr);
				a64_ldrb_reg(jit.emit, 16, 10, 21);
			}
			a64_str_w_imm(jit.emit, 16, RSTATE, PPCR_GPR(PPC_RD(op)));
		} else {
			if (width == 4) {
				emit32(jit, 0x5AC00800u | (22u << 5) | 22u);
				jit_mmio_site_pc_note(jit.emit.code_ptr);
				a64_str_w_reg(jit.emit, 22, 10, 21);
			} else if (width == 2) {
				emit32(jit, 0x5AC00400u | (22u << 5) | 22u);
				jit_mmio_site_pc_note(jit.emit.code_ptr);
				a64_strh_reg(jit.emit, 22, 10, 21);
			} else {
				jit_mmio_site_pc_note(jit.emit.code_ptr);
				a64_strb_reg(jit.emit, 22, 10, 21);
			}
		}
	}
	emit_load_imm32(jit, 16, (int32_t)(pc + 4u));
	a64_str_w_imm(jit.emit, 16, RSTATE, PPCR_PC);
	uint32_t *fast_to_join = NULL;
	if (join) {
		fast_to_join = jit.emit.code_ptr;
		emit32(jit, 0); /* B -> continuation, patched below */
	} else {
		emit_bare_epilogue(jit);
	}

	uint32_t *slow = jit.emit.code_ptr;
	s_pending_inline_interp_why = JIT_EXIT_WHY_CANONICAL_TERM;
	emit_inline_interp_call(jit, op, pc);

	if (join) {
		/* Continuation point: the next word is emitted here.  Register state
		 * was written back, then both allocator maps were invalidated before
		 * the realm call.  That reset matters because this terminator clobbers
		 * x21/x22 and the call can destroy caller-saved FP registers. */
		uint32_t *cont = jit.emit.code_ptr;
		const int32_t off =
			(int32_t)((uint8_t *)cont - (uint8_t *)fast_to_join);
		*fast_to_join = 0x14000000u | ((off >> 2) & 0x03ffffff);
	}

	patch_b_cond(to_emu, emu, A64_CC_EQ);
	patch_b_cond(to_natmem, natmem, A64_CC_EQ);
	patch_b_cond(to_slow0, slow, A64_CC_EQ);
	patch_b_cond(to_slow3, slow, A64_CC_EQ);
	const int32_t emu_off =
		(int32_t)((uint8_t *)access - (uint8_t *)emu_to_access);
	*emu_to_access = 0x14000000u |
		((emu_off >> 2) & 0x03ffffff);
	return true;
}

#if !defined(PPC_JIT_STANDALONE_HARNESS)
/* Exercise the actual canonical scalar terminator, including its real realm
 * classifier and both emitted direct arms. The fixture provides private host
 * backing and forces only the observer's PC admission; it does not fake the
 * classifier result or establish that a guest reaches this lane. */
bool wp3_canonical_direct_fixture(JitCompilerState &jit, uint8_t *ram, powerpc_registers *regs)
{
	struct Form { uint32_t opcode, width; bool store, sign; };
	const Form forms[] = {{32,4,false,false}, {34,1,false,false}, {40,2,false,false},
	                      {42,2,false,true}, {36,4,true,false}, {38,1,true,false},
	                      {44,2,true,false}};
	const uint32_t pc = 0x6806d000u;
	const uint32_t addresses[] = {jit_ram_guest_base(ram) + 0x00300100u, 0x68fff100u};
	const uint64_t old_emu = ns_m18_natmem_emu_base;
	const uint32_t old_armed = ns_xlate_armed;
	const bool old_drop = s_wp3_arena_fixture_drop;
	const NsWp3ArenaCensus saved = ns_wp3_arena_census();
	const bool mutant = getenv("NS_TEST_JIT_WP3_CANONICAL_DROP") != NULL;
	unsigned checks = 0, failures = 0;
	uint8_t backing[2][16];
	uint32_t snapshots[2][PPCR_MSR / 4 + 1] = {};
	uint8_t memory[2][sizeof backing] = {};
	ns_xlate_armed = 0;
	for (int realm = 0; realm < 2; ++realm) for (const Form &f : forms) {
		const uint32_t ea = addresses[realm];
		const uint32_t op = (f.opcode << 26) | (3u << 21) | (4u << 16);
		const uint32_t want_realm = realm ? VM_DATA_EMU_DIRECT : VM_DATA_NATMEM_DIRECT;
		bool good = true;
		for (int observer = 0; observer < 2; ++observer) {
			memset(backing, 0x5a, sizeof backing);
			backing[realm][0] = 0x92; backing[realm][1] = 0x34;
			backing[realm][2] = 0x56; backing[realm][3] = 0x78;
			uint8_t expected_memory[2][16];
			memcpy(expected_memory, backing, sizeof backing);
			if (f.store) {
				const uint8_t want[] = {0xa1,0xb2,0xc3,0xd4};
				memcpy(expected_memory[realm], want + 4 - f.width, f.width);
			}
			ns_m18_natmem_emu_base = (uint64_t)(uintptr_t)backing[1] - addresses[1];
			memset(regs, 0, PPCR_MSR);
			uint32_t *raw = (uint32_t *)(void *)regs;
			raw[PPCR_GPR(3) / 4] = 0xa1b2c3d4u;
			raw[PPCR_GPR(4) / 4] = ea;
			raw[PPCR_MSR / 4] = 0;
			raw[PPCR_PC / 4] = pc;
			if (ppc_jit_canonical_scalar_realm(ea, f.width, pc, 0, f.store) != want_realm) {
				good = false; break;
			}
			ns_wp3_arena_census() = {};
			s_wp3_arena_fixture_drop = !observer || mutant;
			jit_icount_compile_scope icount_scope(NS_VIRT_TICK_LANE_IJIT);
			jit_cache_begin_write();
			jit.emit.code_ptr = jit_cache_wp;
			uint32_t *entry = jit.emit.code_ptr;
			a64_stp_pre(jit.emit, A64_FP, A64_LR, A64_SP, -16);
			a64_stp_pre(jit.emit, 19, RSTATE, A64_SP, -16);
			a64_stp_pre(jit.emit, 21, 22, A64_SP, -16);
			a64_stp_pre(jit.emit, 23, 24, A64_SP, -16);
			a64_stp_pre(jit.emit, 25, 26, A64_SP, -16);
			a64_stp_pre(jit.emit, 27, 28, A64_SP, -16);
			a64_mov_reg(jit.emit, RSTATE, A64_X0);
			emit_load_imm64(jit, RMEMBASE, (uint64_t)(uintptr_t)backing[0] - addresses[0]);
			s_dr0c_block_base_is_jit_mem = false;   /* x19 is fixture backing, not JIT_MEM_BASE */
			lazy_cr0_valid = false; lazy_cr0_reg = -1; ra_reset(); ra_fp_reset(jit);
			bool all_exit = false;
			good &= emit_canonical_scalar_terminator(jit, op, pc, &all_exit);
			if (!all_exit) emit_bare_epilogue(jit);
			jit_cache_wp = jit.emit.code_ptr;
			const size_t bytes = (jit.emit.code_ptr - entry) * 4u;
			jit_cache_flush(entry, bytes);
			jit_cache_end_write(entry, bytes);
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)entry, regs);
			memcpy(snapshots[observer], raw, sizeof snapshots[observer]);
			memcpy(memory[observer], backing, sizeof backing);
			const NsWp3ArenaCensus &c = ns_wp3_arena_census();
			const unsigned side = f.store ? 1 : 0;
			good &= c.canonical_attempts[side] == (observer ? 1u : 0u);
			good &= c.canonical_attempts[1 - side] == 0 && c.attempts[0] == 0 && c.attempts[1] == 0;
			good &= c.canonical_forge[side] == (observer && realm ? 1u : 0u);
			good &= c.canonical_edp[side] == (observer && realm ? 1u : 0u);
			good &= c.canonical_forge[1 - side] == 0 && c.canonical_edp[1 - side] == 0;
			good &= c.refused_sites == 0 && raw[PPCR_PC / 4] == pc + 4;
			good &= !memcmp(backing, expected_memory, sizeof backing);
			if (!f.store) {
				const uint32_t want = f.width == 4 ? 0x92345678u : f.width == 1 ? 0x92u :
				                      f.sign ? 0xffff9234u : 0x9234u;
				good &= raw[PPCR_GPR(3) / 4] == want;
			}
		}
		good &= !memcmp(snapshots[0], snapshots[1], sizeof snapshots[0]);
		good &= !memcmp(memory[0], memory[1], sizeof memory[0]);
		++checks;
		if (!good) {
			++failures;
			fprintf(stderr, "[JIT-WP3-CANONICAL] FAIL realm=%s opcode=%u\n", realm ? "EMU" : "NATMEM", f.opcode);
		}
	}
	ns_wp3_arena_census() = saved;
	ns_m18_natmem_emu_base = old_emu;
	ns_xlate_armed = old_armed;
	s_wp3_arena_fixture_drop = old_drop;
	fprintf(stderr, "[JIT-WP3-CANONICAL] checks=%u failures=%u mutant=%d\n", checks, failures, mutant ? 1 : 0);
	return checks == 14 && failures == 0;
}
#endif

/* Shape/storage epoch for the #1151 canonical translation cache.  It changes
 * whenever a retained canonical code pointer could stop being the block this
 * PC would compile to today:
 *   - a full code-cache flush recycles the arena under every retained pointer;
 *   - flipping the VM-activation boundary arming changes the block SHAPE
 *     (an armed boundary forces a one-word block at those exact PCs).
 * Range invalidation (icbi/isync) deliberately does NOT participate: a cached
 * canonical entry re-reads and byte-compares every recorded opcode on every
 * hit, which is strictly stronger than the legacy icbi-driven scheme. */
extern "C" uint64_t ppc_jit_aarch64_canonical_shape_epoch(void)
{
	return (jit_cache_generation_load() << 1) |
	       (jit_vm_activation_boundaries_armed
	            ? newsheep::nkdr::internal::kCanonicalShapeEpochActivationArmed
	            : 0ull);
}

ppc_jit_aarch64_canonical_compile_result
ppc_jit_aarch64_compile_canonical(
	uint32_t pc,
	newsheep::nkdr::internal::GuestInstructionJitLiveSession *session)
{ JitCompilerState jit{};
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	canonical_fixture_clear_code();
	s_xl_jit_emit = false;   /* B-prime: the ijit routes DR=1 through its realm, not the overlay */
#endif
	using newsheep::nkdr::internal::GuestInstructionJitLiveProbeStatus;
	using newsheep::nkdr::internal::guest_instruction_jit_live_discard;
	using newsheep::nkdr::internal::guest_instruction_jit_live_probe;

	/* Evaluate (and therefore print) the #1166 R1 arming receipt on the first
	 * canonical compile, so a run that never publishes a VM shadow -- and
	 * therefore never reaches the scalar terminator -- still emits armed=0
	 * rather than no line at all. */
	(void)canonical_scalar_join_armed();

	if (!session || (pc & 3u)) {
		if (session)
			guest_instruction_jit_live_discard(session);
		return canonical_compile_status(
			PpcJitAarch64CanonicalCompileStatus::Rejected);
	}

	uint32_t op = 0;
	if (ppc_jit_routing_bound_canonical) {
		++bound_fixture_probe_calls;
		bound_fixture_last_probe_pc=pc;
	}
	GuestInstructionJitLiveProbeStatus probe =
		guest_instruction_jit_live_probe(session, pc, &op);
	switch (probe) {
	case GuestInstructionJitLiveProbeStatus::ArchitecturalFaultAtEntry:
		return canonical_compile_status(
			PpcJitAarch64CanonicalCompileStatus::ArchitecturalFaultAtEntry);
	case GuestInstructionJitLiveProbeStatus::Rejected:
		guest_instruction_jit_live_discard(session);
		return canonical_compile_status(
			PpcJitAarch64CanonicalCompileStatus::Rejected);
	case GuestInstructionJitLiveProbeStatus::Fatal:
		guest_instruction_jit_live_discard(session);
		return canonical_compile_status(
			PpcJitAarch64CanonicalCompileStatus::Fatal);
	case GuestInstructionJitLiveProbeStatus::Word:
		break;
	case GuestInstructionJitLiveProbeStatus::Invalid:
	case GuestInstructionJitLiveProbeStatus::StopAtCandidate:
	default:
		guest_instruction_jit_live_discard(session);
		return canonical_compile_status(
			PpcJitAarch64CanonicalCompileStatus::Fatal);
	}

	/* Source authority has already been consumed once, so a missing native code
	 * cache is fatal.  Falling through to the interpreter here would fetch the
	 * same PC through a second, unauthenticated route. */
	const JitCompileEmissionPolicy emission_policy=jit_compile_emission_policy();
	const int compile_insn_limit = emission_policy.instructions;
	const size_t compile_reserve = emission_policy.reserve;
#ifdef NS_MMIO_BACKPATCH
	jit_cache_skip_stub_island(compile_reserve + mmio_thunk_bytes);
	mmio_thunk_ensure_near(jit, compile_reserve);   /* #3174: see the legacy compiler */
#else
	jit_cache_skip_stub_island(compile_reserve);
#endif
	size_t compile_available=0;
	if (!jit_compile_cache_available(&compile_available) ||
	    jit_cache_size < compile_reserve) {
		guest_instruction_jit_live_discard(session);
		return canonical_compile_status(
			PpcJitAarch64CanonicalCompileStatus::Fatal);
	}

	/* The immediate-use block shares only code-cache storage with the legacy
	 * compiler.  A rollover may retire legacy blocks, but canonical compilation
	 * never looks one up or publishes its own pointer. */
	if (compile_available < compile_reserve ||
	    (!emission_policy.logging && compile_available == compile_reserve)) {
		jit_cache_full_reset(JIT_CACHE_IJIT_CAPACITY);
		if (!jit_compile_cache_available(&compile_available) ||
		    compile_available < compile_reserve) {
			guest_instruction_jit_live_discard(session);
			return canonical_compile_status(
				PpcJitAarch64CanonicalCompileStatus::Fatal);
		}
	}

	static const jit_compile_policy canonical_policy = {
		true,  /* canonical */
		false, /* allow_chaining */
		false, /* allow_publication */
	};
	jit_compile_policy_scope policy_scope(&canonical_policy);
	/* #1951: the ijit lane's blocks are charged at their exits exactly like legacy blocks. */
	jit_icount_compile_scope icount_scope(NS_VIRT_TICK_LANE_IJIT);
	jit_mmio_site_pc_tx mmio_pc_tx;
	uint32_t *code_start = jit_cache_wp;
	jit.emit.code_ptr = code_start;
	jit_cache_begin_write();

	/* Minimal ABI entry.  Deliberately omit all legacy source-signature,
	 * target-word, profiler, native-map and chain-entry machinery. */
	a64_stp_pre(jit.emit, A64_FP, A64_LR, A64_SP, -16);
	a64_stp_pre(jit.emit, 19, RSTATE, A64_SP, -16);
	a64_stp_pre(jit.emit, 21, 22, A64_SP, -16);
	a64_stp_pre(jit.emit, 23, 24, A64_SP, -16);
	a64_stp_pre(jit.emit, 25, 26, A64_SP, -16);
	a64_stp_pre(jit.emit, 27, 28, A64_SP, -16);
	a64_mov_reg(jit.emit, RSTATE, A64_X0);
	emit_load_mem_base(jit, pc);
	emit_fgap_count(jit, 1);   /* #2967 census only (see emit_fgap_count): ABI entry */
	emit_entry_spcflags_poll(jit, pc);
	emit_fgap_count(jit, 0);   /* #2967 census only: body entry */

	insn_count = 0;
	jit_fatal_pending_count = 0;
	jit_fatal_pending_overflow = false;
	lazy_cr0_valid = false;
	lazy_cr0_reg = -1;
	s_live_nzcv_kind = JIT_NZCV_NONE;
	s_live_nzcv_crd = 0;
	s_live_nzcv_code_ptr = NULL;
	s_live_mftb_code_ptr = NULL;
	s_live_mftb_reuses = 0;
	s_dead_cr_mask = 0;
	s_live_ca = JIT_CA_MEM;
	s_dead_xer_ca = false;
	vfp_spec_reset_state();
#if !defined(PPC_ENABLE_FPU_EXCEPTIONS) || !PPC_ENABLE_FPU_EXCEPTIONS
	s_dead_fprf = false;
	s_fpscr_ni0_proven = false;
	s_fp_ni_cold = {};
#endif
	s_fpr_is_exact_f32_mask = 0;
	jit_prof_compile_vr_q_loads = 0;
	jit_prof_compile_vr_q_stores = 0;
	ra_reset();
	ra_fp_reset(jit);
	pjit_unavail_gate_block_reset();   /* #1286/#2053: one MSR test per block */
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	s_xl_msr_hoisted = false;
#endif

	uint32_t cur_pc = pc;
	int n_compiled = 0;
	const bool activation_exact_entry = jit_vm_activation_boundary(pc);
	PpcJitAarch64CanonicalCompileStatus final_status =
		PpcJitAarch64CanonicalCompileStatus::Complete;

	for (int i = 0; i < compile_insn_limit; i++) {
		/* Authenticated zero is an instruction.  It deliberately follows the
		 * same compile_one/inline-interpreter path as any other unsupported word;
		 * zero is never a host-pointer or end-of-code sentinel here. */
		if (insn_count < PPC_JIT_AARCH64_MAX_BLOCK_INSNS) {
			insn_code_offset[insn_count] = jit.emit.code_ptr;
			insn_ppc_pc[insn_count] = cur_pc;
			insn_count++;
		}
		/* #1951: nothing emitted before this word's translation exits; from the scalar
		 * terminator / compile_one on, an exit follows the word's execution. */
		jit_icount_pos = n_compiled;
		emit_vm_postpublish_producer_receipt(jit, cur_pc);
		emit_vm_postpublish_scheduler_transition(jit, cur_pc);

		/* compile_one() emits no bytes when it declines this authenticated word,
		 * so this single pre-instruction callback is also correct for its inline
		 * bridge. Never rewind it: the barrier may have spilled live guest state. */
		emit_chrp_access_ledger_instruction_enter(jit, cur_pc);
		emit_copy_call_instruction(jit, cur_pc,op);
		emit_loader_read_instruction(jit, cur_pc,op);
		bool all_paths_exit = false;
		/* A canonical instruction mapping alone does not authorize data. The seven
		 * terminating scalar forms below ask the shared runtime realm classifier;
		 * every other DR1 data op crosses the interpreter's canonical transaction. */
		const bool arena_emulator =
			cur_pc >= NS_M18_ARENA_LO && cur_pc < NS_M18_ARENA_HI;
		const bool subpage_shadow =
			__builtin_expect(ns_m18_vm_shadow_active_flag != 0, 0) &&
			ns_m18_vm_shadow_geometry.mode == NS_VM_SHADOW_ACTIVE_SUBPAGE;
		const bool vm_data_access =
			__builtin_expect(ns_m18_vm_shadow_active_flag != 0, 0) &&
			(!arena_emulator || subpage_shadow) &&
			NsPpcOpcodeHasArchitecturalDataAccess(op);
		bool scalar_all_paths_exit = true;
		jit_icount_pos = n_compiled + 1;
		if (vm_data_access)
			emit_flush_live_ca(jit);
		const bool scalar_terminated = !ns_core99_native_engine_active() &&
			vm_data_access && !arena_emulator &&
			emit_canonical_scalar_terminator(jit, op, cur_pc,
			                                 &scalar_all_paths_exit);
		if (scalar_terminated && scalar_all_paths_exit)
			all_paths_exit = true;
		const bool vm_data_deopt = vm_data_access && !scalar_terminated &&
			(subpage_shadow || !session->data_real_mode());
		s_dead_cr_mask = 0;
		s_dead_xer_ca = false;
#if !defined(PPC_ENABLE_FPU_EXCEPTIONS) || !PPC_ENABLE_FPU_EXCEPTIONS
		s_dead_fprf = false;
#endif
		const bool native = scalar_terminated ||
			(!vm_data_deopt && compile_one(jit, op, cur_pc, &all_paths_exit));
		if (!native || scalar_terminated || jit.emit.code_ptr != s_live_nzcv_code_ptr) {
			s_live_nzcv_kind = JIT_NZCV_NONE;
			s_live_nzcv_code_ptr = NULL;
		}
		if (!native || scalar_terminated || jit.emit.code_ptr != s_live_mftb_code_ptr) {
			s_live_mftb_code_ptr = NULL;
			s_live_mftb_reuses = 0;
		}
		/* #1249: same audit as the main block loop -- this canonical-block
		 * compiler is a second acceptance point for a natively compiled word. */
		if (native)
			pjit_vector_pin_audit(cur_pc, op);
		n_compiled++;
		cur_pc += 4u;
		/* #1951: the inline bridge below executes this word before its exit; every later
		 * exit (boundary, prefix, limit) follows it too. */
		jit_icount_pos = n_compiled;

		if (!native) {
			/* Preserve the bridge's original unconditional synchronization: the
			 * IEXEC helper is a no-op with the gate unset. With it enabled this
			 * second flush is harmless; without it, cached state would be stale. */
			lazy_flush_cr0(jit);
			ra_flush_all(jit);
			s_pending_inline_interp_why =
				vm_data_deopt ? JIT_EXIT_WHY_VM_DEOPT : JIT_EXIT_WHY_CANONICAL_TERM;
			emit_inline_interp_call(jit, op, cur_pc - 4u);
			all_paths_exit = true;
		}

		/* Canonical blocks are immediate-use and never chain or publish, but a
		 * multiword block would still hide an admitted interior bridge word from
		 * the dispatcher pre-exec observer. Keep an exact boundary entry to one
		 * native word; branch instructions already own their generated exit. */
		if (activation_exact_entry && n_compiled == 1 && !all_paths_exit) {
			lazy_flush_cr0(jit);
			emit_unchained_epilogue_with_pc(jit, cur_pc);
			break;
		}

		/* #1166 R1: a joined scalar transaction is its own successor
		 * admission -- the seven forms are not in canonical_successor_is_safe()
		 * because on every OTHER path they terminate. */
		const bool successor_safe = (scalar_terminated && !scalar_all_paths_exit)
			? true
			: canonical_successor_is_safe(op);
		if (all_paths_exit || !successor_safe) {
			if (!all_paths_exit) {
				lazy_flush_cr0(jit);
				emit_unchained_epilogue_with_pc(jit, cur_pc);
			}
			break;
		}

		/* Stop before authenticating/fetching an interior admitted word. The
		 * caller executes this prefix and returns through the normal dispatcher,
		 * which starts the target as its own canonical one-word block. */
		if (jit_vm_activation_boundary(cur_pc)) {
			lazy_flush_cr0(jit);
			emit_unchained_epilogue_with_pc(jit, cur_pc);
			final_status =
				PpcJitAarch64CanonicalCompileStatus::AuthenticatedPrefix;
			break;
		}

		const bool byte_limit_reached=
		    (size_t)((uintptr_t)jit.emit.code_ptr-(uintptr_t)code_start) >=
		        jit_compile_byte_limit(compile_reserve);
		if (i + 1 == compile_insn_limit || byte_limit_reached) {
			if (ppc_jit_routing_bound_canonical)
				bound_fixture_byte_stopped=byte_limit_reached;
			lazy_flush_cr0(jit);
			emit_unchained_epilogue_with_pc(jit, cur_pc);
			break;
		}

		op = 0;
		if (ppc_jit_routing_bound_canonical) {
			++bound_fixture_probe_calls;
			bound_fixture_last_probe_pc=cur_pc;
		}
		probe = guest_instruction_jit_live_probe(session, cur_pc, &op);
		if (probe == GuestInstructionJitLiveProbeStatus::Word)
			continue;
		if (probe == GuestInstructionJitLiveProbeStatus::StopAtCandidate) {
			lazy_flush_cr0(jit);
			emit_unchained_epilogue_with_pc(jit, cur_pc);
			final_status =
				PpcJitAarch64CanonicalCompileStatus::AuthenticatedPrefix;
			break;
		}

		/* Entry-only fault authority at an interior PC is malformed, while a
		 * rejected/fatal transaction must discard every already-emitted byte. */
		const PpcJitAarch64CanonicalCompileStatus failure =
			probe == GuestInstructionJitLiveProbeStatus::Rejected
				? PpcJitAarch64CanonicalCompileStatus::Rejected
				: PpcJitAarch64CanonicalCompileStatus::Fatal;
		canonical_discard_emission(jit, session, code_start);
		return canonical_compile_status(failure);
	}

	if (!jit_compile_publication_allowed()) {
		/* Expected canonical policy: retain storage only long enough for the
		 * caller to finalize the sealed session and invoke this exact pointer. */
		const size_t code_bytes =
			(uint8_t *)jit.emit.code_ptr - (uint8_t *)code_start;
		if (code_bytes > compile_reserve) {
			fprintf(stderr,"[JIT] canonical emission bound violated: bytes=%zu reserve=%zu\n",code_bytes,compile_reserve);
			canonical_discard_emission(jit, session,code_start);
			return canonical_compile_status(PpcJitAarch64CanonicalCompileStatus::Fatal);
		}
		jit_emit_digest_block(code_start, jit.emit.code_ptr, pc, n_compiled);
		jit_cache_flush(code_start, code_bytes);
		jit_cache_end_write(code_start, code_bytes);
		jit_cache_wp = jit.emit.code_ptr;
		mmio_pc_tx.commit();
		if (jit_cache_receipt_enabled) {
			jit_cache_receipt_ijit_blocks++;
			jit_cache_receipt_ijit_bytes += code_bytes;
		}

		ppc_jit_aarch64_canonical_compile_result result;
		result.status = final_status;
		result.block.code = code_start;
		result.block.chain_code = NULL;
		result.block.code_size = code_bytes;
		result.block.ppc_start_pc = pc;
		result.block.ppc_end_pc = cur_pc;
		result.block.n_insns = n_compiled;
		result.block.complete = true;
#if !defined(PPC_JIT_STANDALONE_HARNESS)
		canonical_fixture_capture_code((const uint8_t *)result.block.code,
		                              result.block.code_size);
#endif
		return result;
	}

	canonical_discard_emission(jit, session, code_start);
	return canonical_compile_status(
		PpcJitAarch64CanonicalCompileStatus::Fatal);
}

#endif /* SHEEPSHAVER && !PPC_JIT_STANDALONE_HARNESS */

#endif /* __aarch64__ */
