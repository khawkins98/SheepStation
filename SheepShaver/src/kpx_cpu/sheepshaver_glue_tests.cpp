/*
 *  sheepshaver_glue_tests.cpp - Opcode equivalence & CPU harness test suites
 *
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#include "sheepshaver_glue_internal.h"
#include "main.h"
#include "../guest_ptr_bounds.h"
#include "prefs.h"
#include "xlowmem.h"
#include "macos_util.h"
#include "machine_profile.h"
#include "vm_shadow_map.h"
#include "rom_patches.h"
#include "cpu_mmu_snapshot.h"
#include "exc_core.h"
#include "ppc_encode.h"
#include "exc_entry_plan.h"
#include "wp4_ext_trial.h"
#include "wp4_context_native.h"
#include "guest_xlate.h"
#include "ns_architecture.h"
#include "ns_kdp_inforec_alias.h"
#include "ns_irp_redirect.h"
#include "ns_wp3.h"
#include "ns_wp3_bridge.h"
#include "ns_wp3_trap_latch.h"
#include "ns_wp3_rfi_latch.h"
#include "paged_mmu.h"
#include "guest_data_mmu_live_platform.h"
#include "guest_data_mmu.hpp"
#include "guest_isi_live.h"
#include "guest_vec_route.h"
#include "opcode_test_authority.h"
#include "guest_instruction_jit_live.h"
#include "ns_exit_dumps.h"
#include "vm_alloc.h"
#include "video.h"
#include "ns_icount.h"
#include "cpu/ppc/ns_exc_ring.h"
#include "cpu/ppc/ns_exc_ring_hook.h"
#include "sc_sprg3_route.h"
#include "virt_clock.h"
#include "exc_inject.h"
#include "ns_chrp_transition_observer.h"
#include "ns_wp3_line_witness.h"
#include <utility>
#include "dev_via6522.h"
#include "vm_snapshot_runtime.h"
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
#include "cpu/jit/aarch64/ppc-jit.h"
#endif

#include <atomic>
#include <ctype.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <string.h>
#include <sys/mman.h>
#include <thread>
#include <unistd.h>

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0
#endif

#ifndef NS_CPU_THREAD_ASSERT
#define NS_CPU_THREAD_ASSERT 0
#endif

#if defined(__aarch64__)
#include "vm_data_realm.h"
extern "C" volatile uint64_t ns_canonical_scalar_realm_counts[NS_VM_DATA_REALM_KINDS];
#endif

extern "C" void NSSetFatalExitCode(int code);
extern "C" uint64 ns_m18_natmem_emu_base;
extern "C" void ns_m18_zone_dump_now(void);
extern "C" int ns_request_cpu_state_snapshot(void);
extern "C" void ns_request_cpu_exec_return(void);
extern "C" void ns_request_cpu_clock_checkpoint(void);
extern "C" void ns_request_cpu_virt_events(void);
extern "C" uint32_t ns_m18_guest_pc_ppc(void);
extern "C" uint32_t ns_m18_guest_pc_68k(void);
extern "C" uint32_t ns_m18_guest_lr_ppc(void);
extern "C" uint32_t ns_m18_guest_msr_ppc(void);
extern "C" void ns_chrp_transition_later_from_glue(void);
extern "C" void ns_dump_registers_json(char *buf, int bufsz);
extern int NsDisplayResizeOuterDepth(void);

/*
 *  NS_TEST_HEX / NS_TEST_DUMP — opcode equivalence test mode
 *
 *  When NS_TEST_HEX is set, SheepShaver injects the given PPC instruction
 *  sequence into RAM, executes it in the normal interpreter, and (if
 *  NS_TEST_DUMP=1) emits a REGDUMP line to stderr with all register state.
 *  This enables the jit-test harness to compare interpreter vs JIT output.
 */

static bool ns_test_dump_enabled()
{
	static int cached = -1;
	if (cached < 0)
		cached = (getenv("NS_TEST_DUMP") && *getenv("NS_TEST_DUMP") &&
		          strcmp(getenv("NS_TEST_DUMP"), "0") != 0) ? 1 : 0;
	return cached != 0;
}

static bool ns_parse_hex_words(const char *hex, uint32 *out, size_t max, size_t *count)
{
	size_t n = 0;
	const char *p = hex;
	while (*p) {
		while (*p && (isspace((unsigned char)*p) || *p == ',' || *p == ';'))
			p++;
		if (!*p) break;
		if (n >= max) return false;
		char *end = NULL;
		unsigned long v = strtoul(p, &end, 16);
		if (end == p || v > 0xFFFFFFFFUL) return false;
		out[n++] = (uint32)v;
		p = end;
	}
	*count = n;
	return n > 0;
}

/* NS_SEED_MEM guest-memory poke knob (defined in ppc-cpu.cpp). */
extern void ns_seed_mem_apply_immediate(void);
extern void ns_seed_mem_check_pc(uint32_t pc);

/* #1317: arms the three JIT block-entry observers (NS_M18_REACH,
 * NS_M18_TRACE_68K, NS_PROBE_PC) from a lane that never calls
 * powerpc_cpu::execute(), so their VOID/LIVENESS verdicts still print here.
 * Defined in ppc-cpu.cpp; returns true iff at least one armed. */
extern bool ns_block_observers_arm_for_harness(void);

/* Batch session state (see ns_run_opcode_test). In batch mode the test RAM, the
 * CPU object, and the JIT code cache are created ONCE and reused across all
 * vectors — reset per vector rather than re-allocated. This is mandatory, not just
 * an optimization: per-vector teardown/setup (new sheepshaver_cpu -> vm_acquire of
 * a fresh decode cache, plus repeated JIT init/exit) accumulates global state
 * (vm_acquire's monotonic next_address bump allocator never reclaims released
 * regions) that crashes the process after a few hundred iterations. Reusing the
 * objects and resetting REGISTER/MEMORY/cache state per vector gives true
 * per-vector isolation (proven by diffing legacy-vs-batch REGDUMPs) without the
 * accumulation. Single-vector mode (s_in_batch == false) keeps allocating and
 * freeing everything per call exactly as before — byte-identical output. */
static bool               s_in_batch          = false;
static sheepshaver_cpu   *s_session_cpu       = NULL;
static uint8             *s_session_ram        = NULL;
static bool               s_session_jit_inited = false;
static const size_t       NS_TEST_RAM_SIZE     = 16 * 1024 * 1024;

/* The data-MMU integration lane runs before PatchROM, so it cannot honestly
 * claim RomCompatIsV0227().  Its synthetic authority is instead lexical,
 * thread-local, and writable only in this translation unit.  A normal boot has
 * no call path that can construct this scope. */
static thread_local bool s_opcode_test_v0227_data_mmu_scope = false;
static thread_local bool s_opcode_test_native_vector_scope = false;
extern "C" bool ns_opcode_test_native_vector_scope_active(void)
{
	return s_opcode_test_native_vector_scope;
}

extern "C" bool ns_opcode_test_v0227_data_mmu_scope_active(void)
{
	return s_opcode_test_v0227_data_mmu_scope;
}

/* Instruction fetch has a separate authority lifetime. Sharing the data bit
 * would let either harness silently authorize a route it did not validate. */
static thread_local bool s_opcode_test_v0227_instruction_mmu_scope = false;
static thread_local bool s_opcode_test_v0227_authority_dispatch_scope = false;

extern "C" bool ns_opcode_test_v0227_instruction_mmu_scope_active(void)
{
	return s_opcode_test_v0227_instruction_mmu_scope;
}

extern "C" bool ns_opcode_test_v0227_authority_dispatch_scope_active(void)
{
	return s_opcode_test_v0227_authority_dispatch_scope;
}

extern "C" void ns_xlate_dcache_counts(uint64_t out[11]);
extern "C" void *ns_xlate_jit_fetch_memo_entry(uint32_t pc);

enum NsTestDataMmuScenario {
	NS_TEST_DATA_MMU_NONE = 0,
	NS_TEST_DATA_MMU_TRANSLATED_RW,
	NS_TEST_DATA_MMU_GATE_OFF,
	NS_TEST_DATA_MMU_LWZ_MISS_DSI,
	NS_TEST_DATA_MMU_STW_PROTECTION_DSI,
	NS_TEST_DATA_MMU_STW_PROTECTION_RFI,
	/* #2210 step 3: the vector-restart and vector-unavailable scenarios armed
	 * the retired NS_M18_VECTOR_LANE research route; their runners went in
	 * step 2 and their setup, observer and sidecar glue went with the route. */
	NS_TEST_DATA_MMU_NATIVE_VECTOR
};

static const uint32 NS_TEST_DATA_MMU_LOW_SIZE = 0x01000000u;
static const uint32 NS_TEST_DATA_MMU_ROM_BASE = 0x50000000u;
static const uint32 NS_TEST_DATA_MMU_ROM_SIZE = 0x1000u;
static const uint32 NS_TEST_DATA_MMU_EA = 0x10012120u;
static const uint32 NS_TEST_DATA_MMU_PA = 0x00200120u;
static const uint32 NS_TEST_DATA_MMU_VSID = 0x00123456u;
static const uint32 NS_TEST_DATA_MMU_SDR1 = 0x00f00000u;
static const uint32 NS_TEST_DATA_MMU_KDP = 0x00efe000u;
static const uint32 NS_TEST_DATA_MMU_TABLE = NS_TEST_DATA_MMU_KDP + 0x360u;
static const uint32 NS_TEST_DATA_MMU_HANDLER = 0x00f132c0u;
static const uint32 NS_TEST_DATA_MMU_STORE = 0xa1b2c3d4u;
/* NS_TEST_MMU_FOREIGN_SDR1=1 (both MMU fixtures): the declared NanoKernel
 * installed SDR1=0x00f00000 (KDP 0x00efe000 == SPRG0), but the CURRENT SDR1 is
 * a foreign context's HTAB at 0x00e00000 holding the tested PTEs -- the shape
 * Virtual PC 6.1 creates (nk_kdp_identity.h).  The fault must still be
 * delivered to the kernel's authenticated handler and its rfi must retry
 * through the FOREIGN HTAB. */
static const uint32 NS_TEST_MMU_FOREIGN_SDR1_VALUE = 0x00e00000u;
static bool ns_test_mmu_foreign_sdr1_requested(void)
{
	const char *v = getenv("NS_TEST_MMU_FOREIGN_SDR1");
	return v && strcmp(v, "1") == 0;
}
static bool ns_test_mmu_foreign_sdr1_value_ok(void)
{
	const char *v = getenv("NS_TEST_MMU_FOREIGN_SDR1");
	return !v || !*v || strcmp(v, "0") == 0 || strcmp(v, "1") == 0;
}
/* Declare the kernel identity the foreign context runs beside.  Called after
 * configure_*_for_test (whose supervisor reset clears the identity). */
static void ns_test_mmu_seed_foreign_identity(uint32 kernel_sdr1, uint32 kdp,
                                              uint32 current_sdr1, const char *who)
{
	NsNkKdpIdentity &id = ns_nk_kdp_identity_state();
	ns_nk_identity_seed(id, kdp, current_sdr1, kdp, NS_NK_ID_SRC_FIXTURE);
	id.kernel_sdr1 = kernel_sdr1;
	ns_nk_publish_kernel(id);
	fprintf(stderr, "[NK-KDP] FIXTURE %s foreign-sdr1 current_sdr1=%08x kernel_sdr1=%08x "
	        "identity_kdp=%08x sprg0=%08x kernel_context=%u mode=%s\n", who, current_sdr1,
	        kernel_sdr1, kdp, kdp, ns_nk_identity_kernel_context(current_sdr1) ? 1u : 0u,
	        ns_nk_kdp_mode(id) == NS_NK_KDP_MODE_FROM_SDR1 ? "from-sdr1" : "identity");
}

/* NS_TEST_MMU_FOREIGN_VECTORS=1 (with NS_TEST_MMU_FOREIGN_SDR1=1 and the *-rfi scenario
 * of either MMU fixture; jit-test/run-guest-vectors.sh): the foreign context ALSO owns
 * SPRG0/SPRG3, as Virtual PC 6.1 does (vpc14 B4: SPRG0=00bdc000, SPRG3=00bdcd50). The
 * fault must then enter physical `vec` (the measured full stub, planted here from
 * mnemonics), which dispatches through [SPRG3+slot] to a foreign handler at 0x00d01000
 * that repairs the faulting PTE, records r1/LR at entry (r16/r17), SRR0/SRR1 (r18/r19)
 * and a count (r15), restores LR/r1 from SPRG2/SPRG1 and rfi's: the retry must complete
 * through the foreign HTAB. No NanoKernel table, handler prefix or EWA is consulted. */
static void ns_test_data_mmu_store_be32(uint8 *p, uint32 value);   /* below */
static bool ns_test_mmu_foreign_vectors_requested(void)
{
	const char *v = getenv("NS_TEST_MMU_FOREIGN_VECTORS");
	return v && strcmp(v, "1") == 0;
}
static void ns_test_mmu_plant_foreign_vectors(uint8 *low, sheepshaver_cpu *cpu, uint32 vec,
                                              uint32 pte1_pa, const char *who)
{
	using namespace ns_guest_vec;
	const uint32 table = 0x00d00000u, handler = 0x00d01000u, sprg0 = 0x00d02000u;
	for (unsigned i = 0; i < kFullWords; ++i)
		ns_test_data_mmu_store_be32(low + vec + 4u * i, i == 1 ? ppc_encode::b(0x20)
		                                                       : full_word(vec, i));
	ns_test_data_mmu_store_be32(low + table + slot_offset(vec), handler);
	const uint32 words[] = {
		ppc_encode::lis(12, pte1_pa >> 16), ppc_encode::ori(12, 12, pte1_pa & 0xffffu),
		ppc_encode::lwz(13, 0, 12), ppc_encode::ori(13, 13, 2), ppc_encode::stw(13, 0, 12),
		ppc_encode::addi(15, 15, 1), ppc_encode::mr(16, 1), ppc_encode::mflr(17),
		ppc_encode::mfspr(18, ppc_encode::SPR_SRR0), ppc_encode::mfspr(19, ppc_encode::SPR_SRR1),
		ppc_encode::mfsprg(14, 2), ppc_encode::mtlr(14), ppc_encode::mfsprg(1, 1),
		ppc_encode::rfi()
	};
	for (unsigned i = 0; i < sizeof words / sizeof words[0]; ++i)
		ns_test_data_mmu_store_be32(low + handler + 4u * i, words[i]);
	cpu->sprg_reg(0) = sprg0;
	cpu->sprg_reg(3) = table;
	ns_s1_low_armed = 1u;   /* the vector page runs uncached, physically (see the fixture above) */
	fprintf(stderr, "[EXC-GUEST-VEC] FIXTURE %s foreign-vectors vec=%04x sprg0=%08x sprg3=%08x "
	        "handler=%08x pte1=%08x realm=%s\n", who, vec, sprg0, table, handler, pte1_pa,
	        classify(cpu->sdr1_reg(), sprg0) == Realm::Foreign ? "foreign" : "kernel");
}

struct NsTestDataMmuFixture {
	NsTestDataMmuFixture()
		: scenario(NS_TEST_DATA_MMU_NONE), name("none"), requested(false),
		  validated(false), geometry_registered(false), low_ram(NULL),
		  rom_ram(NULL), pte0_pa(0), pte1_pa(0), scope_entered(false),
		  romcompat_during(false), vector_case(NULL), rom_size(NS_TEST_DATA_MMU_ROM_SIZE) {}

	NsTestDataMmuScenario scenario;
	const char *name;
	bool requested;
	bool validated;
	bool geometry_registered;
	uint8 *low_ram;
	uint8 *rom_ram;
	uint32 pte0_pa;
	uint32 pte1_pa;
	bool scope_entered;
	bool romcompat_during;
	const char *vector_case;
	size_t rom_size;
	uint32 prior_rom_base = 0;
	uint8 *prior_rom_host = NULL;
};

class NsOpcodeTestV0227DataMmuScope {
public:
	explicit NsOpcodeTestV0227DataMmuScope(
		const NsTestDataMmuFixture &fixture)
		: armed_(fixture.validated &&
		         !s_opcode_test_v0227_data_mmu_scope),
		  instr_armed_(false)
	{
		if (armed_) {
			s_opcode_test_v0227_data_mmu_scope = true;
			s_opcode_test_native_vector_scope = fixture.scenario == NS_TEST_DATA_MMU_NATIVE_VECTOR;
			/* Publication activates canonical instruction fetch as well. This
			 * one fully initialized fixture has registered its synthetic ROM
			 * and current IR=0 CPU/PML state before either lexical lease opens. */
			if (((s_opcode_test_native_vector_scope &&
			      fixture.vector_case &&
			      strcmp(fixture.vector_case, "store-authority") == 0) ||
			     (fixture.vector_case &&
			      (strcmp(fixture.vector_case, "xlate-stwcx") == 0 ||
			       strcmp(fixture.vector_case, "xlate-straddle") == 0 ||
			       strcmp(fixture.vector_case, "sl-sink-cr-mem") == 0 ||
			       strcmp(fixture.vector_case, "bank-swap") == 0 ||
			       strcmp(fixture.vector_case, "xlate-high-va-handoff") == 0))) &&
			    !s_opcode_test_v0227_instruction_mmu_scope) {
				s_opcode_test_v0227_instruction_mmu_scope = true;
				instr_armed_ = true;
			}
		}
	}

	~NsOpcodeTestV0227DataMmuScope()
	{
		if (armed_) {
			s_opcode_test_v0227_data_mmu_scope = false;
			if (instr_armed_)
				s_opcode_test_v0227_instruction_mmu_scope = false;
			s_opcode_test_native_vector_scope = false;
		}
	}

	bool armed() const { return armed_; }

private:
	bool armed_;
	bool instr_armed_;
};

/* Quoted-hex receipt helper for the native-vector fixture sidecar. The name
 * is historical: it was introduced by the vector-restart observer retired
 * with the research vector lane (#2210). */
static void ns_vector_restart_hex(FILE *out, const uint8 *data, size_t size)
{
	fputc('"', out);
	for (size_t i = 0; i < size; ++i) fprintf(out, "%02x", data[i]);
	fputc('"', out);
}

static void ns_test_data_mmu_store_be32(uint8 *p, uint32 value)
{
	p[0] = (uint8)(value >> 24);
	p[1] = (uint8)(value >> 16);
	p[2] = (uint8)(value >> 8);
	p[3] = (uint8)value;
}

static uint32 ns_test_data_mmu_load_be32(const uint8 *p)
{
	return ((uint32)p[0] << 24) | ((uint32)p[1] << 16) |
	       ((uint32)p[2] << 8) | (uint32)p[3];
}

static uint32 ns_test_data_mmu_pteg(uint32 vsid, uint32 page_index,
	                                uint32 sdr1)
{
	const uint32 htaborg = sdr1 & 0xffff0000u;
	const uint32 htabmask = sdr1 & 0x1ffu;
	const uint32 hash = (vsid ^ page_index) & 0x7ffffu;
	return (htaborg & 0xfe000000u) |
	       ((((htaborg & 0x01ff0000u) >> 16) |
	          ((hash >> 10) & htabmask)) << 16) |
	       ((hash & 0x3ffu) << 6);
}

static uint32 ns_test_data_mmu_phys_read32(uint32 pa, void *opaque)
{
	NsTestDataMmuFixture *fixture =
		static_cast<NsTestDataMmuFixture *>(opaque);
	if (!fixture || !fixture->low_ram || pa > NS_TEST_DATA_MMU_LOW_SIZE - 4u)
		return 0;
	return ns_test_data_mmu_load_be32(fixture->low_ram + pa);
}

static bool ns_test_data_mmu_env_present(const char *name)
{
	const char *value = getenv(name);
	return value && *value;
}

static bool ns_test_data_mmu_parse_request(NsTestDataMmuFixture *fixture,
	                                       const uint32 *words,
	                                       size_t n_words)
{
	const char *value = getenv("NS_TEST_DATA_MMU");
	if (!(value && *value) || strcmp(value, "0") == 0)
		return true;
	fixture->requested = true;
	if (strcmp(value, "native-vector") == 0) {
		fixture->scenario = NS_TEST_DATA_MMU_NATIVE_VECTOR;
		fixture->name = "native-vector";
		fixture->vector_case = getenv("NS_TEST_DATA_MMU_CASE");
		static const char *const cases[] = {
			"load", "store", "load-miss", "store-miss", "store-protect", "identity-protect",
			"load-real", "store-real", "store-authority", "load-lowmem", "store-lowmem",
			"load-remap", "store-remap"
		};
		bool known = false;
		for (const char *candidate : cases)
			known |= fixture->vector_case && strcmp(candidate, fixture->vector_case) == 0;
		if (!known) return false;
		fixture->rom_size = 0x00400000u;
		/* This fixture exercises the production admission with every old
		 * authority absent. No ambient force-admission may rescue it. */
		static const char *const absent[] = {
			"NS_M18_NK_COPY_ACCESS", "NS_M18_NK_COPY_DSISR_FORCE_ADMIT",
			"NS_M18_NK_NAMESPACE_EARLY_AUTHORITY", "NS_M18_HTAB_FAULT"
		};
		for (const char *name : absent) {
			const char *setting = getenv(name);
			if (setting && *setting && strcmp(setting, "0") != 0) return false;
		}
		if (ns_m18_vm_shadow_active_flag || ns_m18_natmem_emu_base ||
		    ns_m18_nk_namespace_installed()) return false;
	} else if (strcmp(value, "translated-rw") == 0) {
		fixture->scenario = NS_TEST_DATA_MMU_TRANSLATED_RW;
		fixture->name = "translated-rw";
	} else if (strcmp(value, "gate-off") == 0) {
		fixture->scenario = NS_TEST_DATA_MMU_GATE_OFF;
		fixture->name = "gate-off";
	} else if (strcmp(value, "lwz-miss-dsi") == 0) {
		fixture->scenario = NS_TEST_DATA_MMU_LWZ_MISS_DSI;
		fixture->name = "lwz-miss-dsi";
	} else if (strcmp(value, "stw-protection-dsi") == 0) {
		fixture->scenario = NS_TEST_DATA_MMU_STW_PROTECTION_DSI;
		fixture->name = "stw-protection-dsi";
	} else if (strcmp(value, "stw-protection-rfi") == 0) {
		fixture->scenario = NS_TEST_DATA_MMU_STW_PROTECTION_RFI;
		fixture->name = "stw-protection-rfi";
	} else {
		fprintf(stderr, "[DATA-MMU-TEST] REJECT unknown scenario '%s'\n", value);
		return false;
	}

	if (!ns_test_mmu_foreign_sdr1_value_ok() ||
	    (ns_test_mmu_foreign_sdr1_requested() &&
	     fixture->scenario != NS_TEST_DATA_MMU_STW_PROTECTION_RFI)) {
		fprintf(stderr, "[DATA-MMU-TEST] REJECT scenario=%s NS_TEST_MMU_FOREIGN_SDR1 "
		        "(only =1 with stw-protection-rfi)\n", fixture->name);
		return false;
	}
	const bool fault_scenario =
		fixture->scenario == NS_TEST_DATA_MMU_LWZ_MISS_DSI ||
		fixture->scenario == NS_TEST_DATA_MMU_STW_PROTECTION_DSI;
	const bool rfi_scenario =
		fixture->scenario == NS_TEST_DATA_MMU_STW_PROTECTION_RFI;
	/* Keep the retry source to one stw. ns_run_one_vector appends a terminating
	 * blr and LR points at EXEC_RETURN. A literal adjacent EXEC_RETURN is decoded
	 * in the interpreter's original source block and can unwind before the new
	 * DSI PC dispatches; that would test predecode behavior, not rfi retry. */
	// Native-engine controls are explicitly synthetic programs (at most sixteen
	// words), not witnesses for the older exact-source data-MMU fixture.
	const bool native_guard_program = ns_test_data_mmu_env_present("NS_TEST_NATIVE_GUARD");
	const bool ofci_memory_program = ns_test_data_mmu_env_present("NS_TEST_OFCI_CPU");
	// Opcode entry precedes normal boot's config capture. Resolve the declared
	// synthetic cache policy before first-use queries.
	if (ofci_memory_program || ns_test_data_mmu_env_present("NS_TEST_NATIVE_OWNER"))
		MachineConfigInit();
	const bool words_ok = ofci_memory_program
		? fixture->scenario == NS_TEST_DATA_MMU_GATE_OFF && (n_words == 1 && words[0] == ns_ofci_shim_opcode() ||
		  n_words == 2 && words[0] == 0x39080001u && words[1] == 0x48000ffcu)
		: native_guard_program
		? fixture->scenario == NS_TEST_DATA_MMU_GATE_OFF && n_words > 0 && n_words <= 16
		: fixture->scenario == NS_TEST_DATA_MMU_NATIVE_VECTOR
		? n_words == 1 && words[0] == 0x60000000u
		: rfi_scenario
		? n_words == 1 && words[0] == 0x90830000u
		: fault_scenario
		? n_words == 2 && words[1] == 0x48000000u &&
		  words[0] == (fixture->scenario == NS_TEST_DATA_MMU_LWZ_MISS_DSI
		               ? 0x80a30000u : 0x90830000u)
		: n_words == 2 && words[0] == 0x90830000u &&
		  words[1] == 0x80a30000u;
	if (!words_ok) {
		fprintf(stderr, "[DATA-MMU-TEST] REJECT scenario=%s source mismatch\n",
		        fixture->name);
		return false;
	}

	/* These knobs can replace registers, exception state, or source memory.
	 * Refuse them rather than letting an ordinary opcode test accidentally look
	 * like evidence for the exact fixture. */
	static const char *const forbidden[] = {
		"NS_TEST_INIT", "NS_TEST_MSR", "NS_TEST_DSISR", "NS_TEST_DAR",
		"NS_TEST_DEC_PENDING", "NS_TEST_EXT_PENDING", "NS_TEST_HOST_IRQ",
		"NS_TEST_EXC_STUB", "NS_TEST_JIT_CHAIN_INVALIDATION", "NS_SEED_MEM",
		"NS_TEST_ALIGN_STUB"
	};
	for (unsigned i = 0; i < sizeof(forbidden) / sizeof(forbidden[0]); ++i) {
		if (ns_test_data_mmu_env_present(forbidden[i])) {
			fprintf(stderr, "[DATA-MMU-TEST] REJECT scenario=%s ambient=%s\n",
			        fixture->name, forbidden[i]);
			return false;
		}
	}
	const char *jit_debug_pc = getenv("NS_JIT_DEBUG_PC");
	const char *expected_debug_pc = ofci_memory_program && n_words == 2
		? "10005000"
		: fixture->scenario == NS_TEST_DATA_MMU_NATIVE_VECTOR
		? (strncmp(fixture->vector_case, "load", 4) == 0 ? "500f50e4" : "500f50f8")
		: "10004000";
	if (jit_debug_pc && *jit_debug_pc &&
	    strcmp(jit_debug_pc, expected_debug_pc) != 0) {
		fprintf(stderr,
		        "[DATA-MMU-TEST] REJECT scenario=%s NS_JIT_DEBUG_PC=%s\n",
		        fixture->name, jit_debug_pc);
		return false;
	}

	const char *feature = getenv("NS_GUEST_DATA_MMU");
	const bool feature_on = feature && strcmp(feature, "1") == 0;
	const bool feature_off = !feature || !*feature || strcmp(feature, "0") == 0;
	if ((fixture->scenario == NS_TEST_DATA_MMU_GATE_OFF && !feature_off) ||
	    (fixture->scenario != NS_TEST_DATA_MMU_GATE_OFF && !feature_on)) {
		fprintf(stderr,
		        "[DATA-MMU-TEST] REJECT scenario=%s NS_GUEST_DATA_MMU=%s\n",
		        fixture->name, feature ? feature : "<unset>");
		return false;
	}
	const char *sidecar = getenv("NS_TEST_DATA_MMU_OUT");
	if (!(sidecar && *sidecar)) {
		fprintf(stderr, "[DATA-MMU-TEST] REJECT scenario=%s missing sidecar path\n",
		        fixture->name);
		return false;
	}
	if (RomCompatIsV0227()) {
		fprintf(stderr,
		        "[DATA-MMU-TEST] REJECT scenario=%s committed ROM authority present\n",
		        fixture->name);
		return false;
	}
	return true;
}

// Process-isolated synthetic engine controls; normal boot cannot construct
// this lease. It reuses validated exception fixtures, not invented live state.
#include "native_guard_opcode_fixture.h"
#include "ofci_memory_opcode_fixture.h"

static bool ns_test_data_mmu_setup(NsTestDataMmuFixture *fixture,
	                               sheepshaver_cpu *cpu, uint8 *test_ram,
	                               size_t test_ram_size)
{
	if (!fixture || !fixture->requested || !cpu || !test_ram ||
	    test_ram_size != NS_TEST_RAM_SIZE || s_in_batch)
		return false;
#if REAL_ADDRESSING
	fprintf(stderr,
	        "[DATA-MMU-TEST] REJECT scenario=%s requires disjoint low/direct mappings\n",
	        fixture->name);
	return false;
#else
	uint8 *low_host = Mac2HostAddr(0);
	fixture->low_ram = static_cast<uint8 *>(mmap(
		low_host, NS_TEST_DATA_MMU_LOW_SIZE, PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0));
	if (fixture->low_ram == MAP_FAILED || fixture->low_ram != low_host) {
		fprintf(stderr,
		        "[DATA-MMU-TEST] REJECT scenario=%s low-map host=%p errno=%s\n",
		        fixture->name, (void *)low_host, strerror(errno));
		fixture->low_ram = NULL;
		return false;
	}
#endif
	fixture->rom_ram = static_cast<uint8 *>(mmap(
		fixture->rom_size == 0x00400000u ? Mac2HostAddr(NS_TEST_DATA_MMU_ROM_BASE) : NULL,
		fixture->rom_size, PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANONYMOUS |
		(fixture->rom_size == 0x00400000u ? MAP_FIXED : 0), -1, 0));
	if (fixture->rom_ram == MAP_FAILED) {
		fprintf(stderr, "[DATA-MMU-TEST] REJECT scenario=%s rom-map errno=%s\n",
		        fixture->name, strerror(errno));
		fixture->rom_ram = NULL;
		return false;
	}

	memset(fixture->low_ram, 0, NS_TEST_DATA_MMU_LOW_SIZE);
	memset(fixture->rom_ram, 0, fixture->rom_size);
	using namespace newsheep::nkdr::internal;
	guest_data_mmu_live_reset_geometry();
	GuestDataMmuPhysicalGeometry geometry;
	geometry.ram[geometry.ram_count++] = GuestDataMmuPhysicalExtent(
		0u, NS_TEST_DATA_MMU_LOW_SIZE,
		reinterpret_cast<uintptr_t>(fixture->low_ram));
	// (#2210: the vector-unavailable ip1-backed case's synthetic high extent at
	// 0xfff00000 went with that retired scenario.)
	geometry.ram[geometry.ram_count++] = GuestDataMmuPhysicalExtent(
		RAMBase, (uint32)test_ram_size,
		reinterpret_cast<uintptr_t>(test_ram));
	geometry.rom = GuestDataMmuPhysicalExtent(
		NS_TEST_DATA_MMU_ROM_BASE, (uint32)fixture->rom_size,
		reinterpret_cast<uintptr_t>(fixture->rom_ram));
	if (!guest_data_mmu_live_register_geometry(geometry)) {
		fprintf(stderr, "[DATA-MMU-TEST] REJECT scenario=%s geometry\n",
		        fixture->name);
		return false;
	}
	fixture->geometry_registered = true;

	const bool foreign_sdr1 = ns_test_mmu_foreign_sdr1_requested();
	const uint32 fixture_sdr1 = foreign_sdr1 ? NS_TEST_MMU_FOREIGN_SDR1_VALUE
	                                         : NS_TEST_DATA_MMU_SDR1;
	const uint32 page_index = (NS_TEST_DATA_MMU_EA >> 12) & 0xffffu;
	fixture->pte0_pa = ns_test_data_mmu_pteg(
		NS_TEST_DATA_MMU_VSID, page_index, fixture_sdr1);
	fixture->pte1_pa = fixture->pte0_pa + 4u;
	const uint32 pte0 = 0x80000000u | (NS_TEST_DATA_MMU_VSID << 7) |
	                    ((page_index >> 10) & 0x3fu);
	uint32 pte1 = ((NS_TEST_DATA_MMU_PA >> 12) << 12) | 2u;
	if (fixture->scenario == NS_TEST_DATA_MMU_STW_PROTECTION_DSI ||
	    fixture->scenario == NS_TEST_DATA_MMU_STW_PROTECTION_RFI)
		pte1 &= ~3u;
	if (fixture->scenario != NS_TEST_DATA_MMU_LWZ_MISS_DSI) {
		ns_test_data_mmu_store_be32(fixture->low_ram + fixture->pte0_pa,
		                            pte0);
		ns_test_data_mmu_store_be32(fixture->low_ram + fixture->pte1_pa,
		                            pte1);
	}
	ns_test_data_mmu_store_be32(
		fixture->low_ram + NS_TEST_DATA_MMU_PA, 0x11223344u);
	ns_test_data_mmu_store_be32(
		test_ram + (NS_TEST_DATA_MMU_EA - RAMBase), 0x55667788u);

	/* Exact v02.27 System-table DSI route. The fifth word is a harness-only
	 * return sentinel; the four authenticated prefix words remain byte-exact.
	 * Fault vectors put `b .` after the tested access, so failure to transfer
	 * into this handler hard-times-out instead of falling through green. */
	ns_test_data_mmu_store_be32(
		fixture->low_ram + NS_TEST_DATA_MMU_TABLE + 0x0cu,
		NS_TEST_DATA_MMU_HANDLER);
	static const uint32 stop_handler[] = {
		0x7c3042a6u, 0xbc410008u, 0x7d7142a6u, 0x90010000u,
		POWERPC_EXEC_RETURN
	};
	/* The continuation after the authenticated four-word v02.27 prefix is
	 * harness-only.  Its literal opcodes were assembled and independently
	 * disassembled with LLVM 22's powerpc backend:
	 *   lis r12,0x00f0; ori r12,r12,0x1104; lwz r13,0(r12);
	 *   ori r13,r13,2; stw r13,0(r12)       (make PP0 -> PP2)
	 *   lwz/addi/stw r14,0x100(r1)          (one-entry receipt)
	 *   mfspr r1,SPRG1; rfi.                (retry exact SRR0)
	 * Keeping the decode beside the words prevents an uncertain literal from
	 * turning a host-written PTE into a counterfeit retry test. */
	/* Words 4/5 name pte1_pa (0x00f01104 for the stock HTAB); the foreign-SDR1
	 * arm repairs the PTE in the foreign HTAB it actually faulted through. */
	uint32 rfi_handler[] = {
		0x7c3042a6u, /* mfspr r1,SPRG0 */
		0xbc410008u, /* stmw  r2,8(r1) */
		0x7d7142a6u, /* mfspr r11,SPRG1 */
		0x90010000u, /* stw   r0,0(r1) */
		0x3d8000f0u, /* lis   r12,0x00f0 */
		0x618c1104u, /* ori   r12,r12,0x1104 */
		0x81ac0000u, /* lwz   r13,0(r12) */
		0x61ad0002u, /* ori   r13,r13,2 */
		0x91ac0000u, /* stw   r13,0(r12) */
		0x81c10100u, /* lwz   r14,0x100(r1) */
		0x39ce0001u, /* addi  r14,r14,1 */
		0x91c10100u, /* stw   r14,0x100(r1) */
		0x7c3142a6u, /* mfspr r1,SPRG1 */
		0x4c000064u  /* rfi */
	};
	rfi_handler[4] = ppc_encode::lis(12, fixture->pte1_pa >> 16);
	rfi_handler[5] = ppc_encode::ori(12, 12, fixture->pte1_pa & 0xffffu);
	const uint32 *handler =
		fixture->scenario == NS_TEST_DATA_MMU_STW_PROTECTION_RFI
			? rfi_handler : stop_handler;
	const size_t handler_words =
		fixture->scenario == NS_TEST_DATA_MMU_STW_PROTECTION_RFI
			? sizeof(rfi_handler) / sizeof(rfi_handler[0])
			: sizeof(stop_handler) / sizeof(stop_handler[0]);
	for (size_t i = 0; i < handler_words; ++i)
		ns_test_data_mmu_store_be32(
			fixture->low_ram + NS_TEST_DATA_MMU_HANDLER + i * 4u,
			handler[i]);
	/* This poison proves the real handler prefix executed: stmw r2,8(r1)
	 * overwrites it with the fixture's zero r2. */
	ns_test_data_mmu_store_be32(
		fixture->low_ram + NS_TEST_DATA_MMU_KDP + 8u, 0xfeedfaceu);

	uint32 sr = NS_TEST_DATA_MMU_VSID;
	if (fixture->scenario == NS_TEST_DATA_MMU_STW_PROTECTION_DSI ||
	    fixture->scenario == NS_TEST_DATA_MMU_STW_PROTECTION_RFI)
		sr |= 0x40000000u; /* supervisor key 1 + PP0 => protection */
	cpu->configure_data_mmu_for_test(
		0x00000010u, fixture_sdr1,
		NS_TEST_DATA_MMU_EA >> 28, sr,
		NS_TEST_DATA_MMU_KDP, NS_TEST_DATA_MMU_TABLE);
	if (foreign_sdr1)
		ns_test_mmu_seed_foreign_identity(NS_TEST_DATA_MMU_SDR1, NS_TEST_DATA_MMU_KDP,
		                                  fixture_sdr1, "data");
	if (foreign_sdr1 && ns_test_mmu_foreign_vectors_requested())
		ns_test_mmu_plant_foreign_vectors(fixture->low_ram, cpu, ns_guest_vec::kDsi,
		                                  fixture->pte1_pa, "data");
	cpu->set_register(powerpc_registers::GPR(3),
	                  any_register(NS_TEST_DATA_MMU_EA));
	cpu->set_register(powerpc_registers::GPR(4),
	                  any_register(NS_TEST_DATA_MMU_STORE));

	pml_live_reset();
	pml_live_notify_sr(NS_TEST_DATA_MMU_EA >> 28, sr);
	pml_live_notify_sdr1(fixture_sdr1);
	pml_live_notify_msr(0x00000010u);
	pml_set_phys_reader_flat(1);
	paged_mmu_set_phys_reader(ns_test_data_mmu_phys_read32, fixture);
	if (fixture->scenario == NS_TEST_DATA_MMU_NATIVE_VECTOR) {
		// Opcode harness bypasses system-info initialization; declare the actual
		// 7400 model before execution instead of bypassing the production guard.
		PVR = 0x000c0209u;
		fixture->prior_rom_base = ROMBase;
		fixture->prior_rom_host = ROMBaseHost;
		ROMBase = NS_TEST_DATA_MMU_ROM_BASE;
		ROMBaseHost = fixture->rom_ram;
		const bool load = strncmp(fixture->vector_case, "load", 4) == 0;
		const bool miss = strstr(fixture->vector_case, "miss") != NULL;
		const bool denied = strstr(fixture->vector_case, "protect") != NULL;
		const bool identity = strcmp(fixture->vector_case, "identity-protect") == 0;
		const bool real = strstr(fixture->vector_case, "real") != NULL;
		const bool lowmem = strstr(fixture->vector_case, "lowmem") != NULL;
		const bool remap = strstr(fixture->vector_case, "remap") != NULL;
		const uint32 vector_msr = real ? 0x02000000u : 0x02000010u;
		const uint32 vector_sr = NS_TEST_DATA_MMU_VSID | (denied ? 0x40000000u : 0u);
		cpu->configure_data_mmu_for_test(vector_msr, NS_TEST_DATA_MMU_SDR1,
			1, vector_sr, NS_TEST_DATA_MMU_KDP, NS_TEST_DATA_MMU_TABLE);
		cpu->initialize_native_vector_for_test();
		cpu->set_register(powerpc_registers::GPR(9), any_register((lowmem ? 0x2000u : NS_TEST_DATA_MMU_EA) - 0x31u));
		for (unsigned b = 0; b < 16; ++b) fixture->low_ram[0x2000u + b] = uint8(0x37u + 17u * b);
		cpu->set_register(powerpc_registers::GPR(7), any_register(0x89ab1357u));
		cpu->set_register(powerpc_registers::GPR(8), any_register(RAMBase + 0x600u));
		if (remap) {
			cpu->set_register(powerpc_registers::CTR, any_register(2u));
			cpu->set_register(powerpc_registers::GPR(11), any_register(0x00201002u));
			cpu->set_register(powerpc_registers::GPR(12), any_register(fixture->pte1_pa));
		}
		pml_live_notify_sr(1, vector_sr);
		pml_live_notify_msr(vector_msr);
		if (strcmp(fixture->vector_case, "store-authority") == 0) {
			/* Declared unrelated shadow window: its publication activates the
			 * historical authority while the tested operand remains ordinary. */
			ns_m18_vm_shadow_geometry = {};
			ns_m18_vm_shadow_geometry.mode = NS_VM_SHADOW_ACTIVE_HOST_ALIAS;
			ns_m18_vm_shadow_geometry.ea = RAMBase + 0x00400000u;
			ns_m18_vm_shadow_geometry.pa = RAMBase + 0x00404000u;
			ns_m18_vm_shadow_geometry.size = 0x8000u;
			ns_m18_vm_shadow_geometry.union_end = RAMBase + 0x0040c000u;
			ns_m18_vm_shadow_active_flag = 1;
			// The subsequent poison-marker scalar is ordinary PPC too once
			// shadow publication activates the existing scalar transaction path.
			const uint32 marker_pte = ns_test_data_mmu_pteg(NS_TEST_DATA_MMU_VSID, 0, NS_TEST_DATA_MMU_SDR1);
			ns_test_data_mmu_store_be32(fixture->low_ram + marker_pte,
				0x80000000u | (NS_TEST_DATA_MMU_VSID << 7));
			ns_test_data_mmu_store_be32(fixture->low_ram + marker_pte + 4u, RAMBase | 2u);
		}
		ns_test_data_mmu_store_be32(fixture->low_ram + fixture->pte0_pa, miss ? 0u : pte0);
		ns_test_data_mmu_store_be32(fixture->low_ram + fixture->pte1_pa,
			(identity ? (NS_TEST_DATA_MMU_EA & ~0xfffu) : 0x00200000u) | (denied ? 0u : 2u));
		for (unsigned b = 0; b < 48; ++b) {
			fixture->low_ram[NS_TEST_DATA_MMU_PA - 16u + b] = (uint8)(0x23u + 11u * b);
			fixture->low_ram[NS_TEST_DATA_MMU_PA + 0x1000u - 16u + b] = (uint8)(0x6bu + 7u * b);
			test_ram[NS_TEST_DATA_MMU_EA - RAMBase - 16u + b] = (uint8)(0xd7u - 3u * b);
		}
		/* Entirely declared synthetic source and handler before execute().
		 * Dirty inputs immediately precede the exact pinned word in one JIT
		 * block. The following store is poison on the DSI arm, normal on success. */
		const uint32 pin = load ? 0x500f50f4u : 0x500f5108u;
		const uint32 source[] = {
			0x39290020u, load ? 0x38600014u : 0x38800014u,
			0x70e7ffffu, 0x10410c84u,
			load ? 0x7c4918ceu : 0x7c4921ceu, 0x90e80000u, 0x4e800020u
		};
		for (unsigned i = 0; i < sizeof(source) / sizeof(source[0]); ++i)
			ns_test_data_mmu_store_be32(fixture->rom_ram + pin - NS_TEST_DATA_MMU_ROM_BASE - 16u + i * 4u, source[i]);
		if (remap) {
			/* Two executions of the SAME entry/pin and EA, with no cache flush.
			 * The guest preserves its first load in v3, writes the replacement
			 * PTE1, compensates the prefix's r9 increment, then branches back.
			 * This tests emulator revalidation, not a hardware TLB-maintenance ABI. */
			static const uint32 tail[] = {
				0x42400014u, /* bdz pin+24: CTR2->1 continues; CTR1->0 finishes */
				0x10621484u, /* vor v3,v2,v2: preserve first load in guest state */
				0x916c0000u, /* stw r11,0(r12): replacement PTE1, R/C initially clear */
				0x3929ffe0u, /* addi r9,r9,-32: exact same EA on the next prefix */
				0x4bffffdcu, /* b pin-16: original block ENTRY, never pin-only entry */
				0x90e80000u, /* stw r7,0(r8): terminal success marker */
				0x4e800020u  /* blr */
			};
			for (unsigned i = 0; i < sizeof(tail) / sizeof(tail[0]); ++i)
				ns_test_data_mmu_store_be32(fixture->rom_ram + pin - NS_TEST_DATA_MMU_ROM_BASE + 4u + i * 4u, tail[i]);
		}
	}
	fixture->validated = true;
	return true;
}

static void ns_test_data_mmu_teardown(NsTestDataMmuFixture *fixture)
{
	using namespace newsheep::nkdr::internal;
	if (!fixture)
		return;
	if (fixture->scenario == NS_TEST_DATA_MMU_NATIVE_VECTOR) {
		ROMBase = fixture->prior_rom_base;
		ROMBaseHost = fixture->prior_rom_host;
		ns_m18_vm_shadow_active_flag = 0;
		ns_m18_vm_shadow_geometry = {};
	}
	guest_data_mmu_live_reset_geometry();
	fixture->geometry_registered = false;
	pml_live_reset();
	paged_mmu_set_phys_reader(NULL, NULL);
	pml_set_phys_reader_flat(0);
	if (fixture->rom_ram) {
		munmap(fixture->rom_ram, fixture->rom_size);
		fixture->rom_ram = NULL;
	}
	if (fixture->low_ram) {
		munmap(fixture->low_ram, NS_TEST_DATA_MMU_LOW_SIZE);
		fixture->low_ram = NULL;
	}
	fixture->validated = false;
}

static bool ns_test_data_mmu_write_sidecar(
	const NsTestDataMmuFixture &fixture, sheepshaver_cpu *cpu,
	uint32 low_word, uint32 direct_word, uint32 pte0, uint32 pte1,
	uint32 handler_save, uint32 handler_count)
{
	const char *path = getenv("NS_TEST_DATA_MMU_OUT");
	if (!(path && *path) || !cpu)
		return false;
	FILE *out = fopen(path, "w");
	if (!out) {
		fprintf(stderr, "[DATA-MMU-TEST] sidecar open failed: %s\n",
		        strerror(errno));
		return false;
	}
	const char *jit = getenv("NS_TEST_JIT");
	const bool jit_on = jit && *jit && strcmp(jit, "0") != 0;
	fprintf(out,
	        "DATA-MMU-RAW v=1 scenario=%s engine=%s scope_entered=%u "
	        "scope_after=%u romcompat_during=%u romcompat_after=%u "
	        "ea=%08x pa=%08x pte0_pa=%08x pte1_pa=%08x "
	        "pte0=%08x pte1=%08x low_word=%08x direct_word=%08x "
	        "gpr1=%08x gpr3=%08x gpr4=%08x gpr5=%08x "
	        "gpr13=%08x gpr14=%08x pc=%08x lr=%08x "
	        "msr=%08x dsisr=%08x dar=%08x srr0=%08x srr1=%08x "
	        "sprg0=%08x sprg1=%08x sprg2=%08x sprg3=%08x "
	        "handler_save=%08x handler_count=%08x\n",
	        fixture.name, jit_on ? "jit" : "interp",
	        fixture.scope_entered ? 1u : 0u,
	        ns_opcode_test_v0227_data_mmu_scope_active() ? 1u : 0u,
	        fixture.romcompat_during ? 1u : 0u,
	        RomCompatIsV0227() ? 1u : 0u,
	        NS_TEST_DATA_MMU_EA, NS_TEST_DATA_MMU_PA,
	        fixture.pte0_pa, fixture.pte1_pa, pte0, pte1,
	        low_word, direct_word,
	        (uint32)cpu->get_register(powerpc_registers::GPR(1)).i,
	        (uint32)cpu->get_register(powerpc_registers::GPR(3)).i,
	        (uint32)cpu->get_register(powerpc_registers::GPR(4)).i,
	        (uint32)cpu->get_register(powerpc_registers::GPR(5)).i,
	        (uint32)cpu->get_register(powerpc_registers::GPR(13)).i,
	        (uint32)cpu->get_register(powerpc_registers::GPR(14)).i,
	        cpu->ns_guest_pc_ppc(),
	        (uint32)cpu->get_register(powerpc_registers::LR).i,
	        cpu->test_msr(), cpu->test_dsisr(), cpu->test_dar(),
	        cpu->test_srr0(), cpu->test_srr1(),
	        cpu->test_sprg(0), cpu->test_sprg(1),
	        cpu->test_sprg(2), cpu->test_sprg(3), handler_save,
	        handler_count);
	const bool ok = fclose(out) == 0;
	if (ok)
		fprintf(stderr, "[DATA-MMU-TEST] RAW scenario=%s engine=%s sidecar=%s\n",
		        fixture.name, jit_on ? "jit" : "interp", path);
	return ok;
}

static void ns_test_native_vector_write_sidecar(
	const NsTestDataMmuFixture &fixture, sheepshaver_cpu *cpu, const uint8 *test_ram)
{
	FILE *out = fopen(getenv("NS_TEST_DATA_MMU_OUT"), "w");
	if (!out) return;
	fprintf(out, "pvr=%08x\n", PVR);
	fprintf(out, "case=%s pc=%08x dar=%08x dsisr=%08x srr0=%08x srr1=%08x msr=%08x pte1=%08x poison=%08x gpr7=%08x cr=%08x scope=%u after=%u\n",
		fixture.vector_case, cpu->ns_guest_pc_ppc(), cpu->test_dar(), cpu->test_dsisr(),
		cpu->test_srr0(), cpu->test_srr1(), cpu->test_msr(),
		ns_test_data_mmu_load_be32(fixture.low_ram + fixture.pte1_pa),
		ns_test_data_mmu_load_be32(test_ram + 0x600u),
		(uint32)cpu->get_register(powerpc_registers::GPR(7)).i,
		(uint32)cpu->get_register(powerpc_registers::CR).i,
		fixture.scope_entered, ns_opcode_test_native_vector_scope_active());
	fputs("physical=", out);
	ns_vector_restart_hex(out, fixture.low_ram + NS_TEST_DATA_MMU_PA - 16u, 48);
	fputs("\nidentity=", out);
	ns_vector_restart_hex(out, test_ram + NS_TEST_DATA_MMU_EA - RAMBase - 16u, 48);
	fputs("\nvr=", out);
	for (unsigned b = 0; b < 16; ++b) fprintf(out, "%02x", cpu->native_vector_byte_for_test(b));
	fputs("\nfirst_vr=", out);
	for (unsigned b = 0; b < 16; ++b) fprintf(out, "%02x", cpu->native_vector_byte_for_test(b, 3));
	fputs("\nsecond_physical=", out);
	ns_vector_restart_hex(out, fixture.low_ram + NS_TEST_DATA_MMU_PA + 0x1000u - 16u, 48);
	fprintf(out, "\nctr=%08x gpr9=%08x\n", (uint32)cpu->get_register(powerpc_registers::CTR).i,
		(uint32)cpu->get_register(powerpc_registers::GPR(9)).i);
	if (strstr(fixture.vector_case, "remap")) {
		const uint32 entry = strncmp(fixture.vector_case, "load", 4) == 0 ? 0x500f50e4u : 0x500f50f8u;
		fputs("source=", out);
		ns_vector_restart_hex(out, fixture.rom_ram + entry - NS_TEST_DATA_MMU_ROM_BASE, 48);
	}
	fputs("\nlowmem=", out);
	ns_vector_restart_hex(out, fixture.low_ram + 0x2000u, 16);
	fputs("\n", out);
	fclose(out);
}

/* NS_TEST_FOREIGN_LOWFETCH=fetch|host-read|handler|cpu-scope0|nonresident (opcode
 * harness only, single
 * mode; jit-test/run-host-tail-foreign.sh).  Reproduces the Virtual PC 6.1 state
 * behind host-access-to-alias-tail without a guest: S1a armed, XLATE armed with
 * the static low end at 0x3000 (Coherent VM-on), the NanoKernel identity at
 * kernel SDR1 RAMBase+0x00e0001f / KDP RAMBase+0x00dfe000 == SPRG0, and the LIVE
 * SDR1 a foreign 0x00be0000.  A Mac OS FlatPageList in test RAM maps logical page
 * 0x00800000 to frame RAMBase+0x00b00000; physical 0x00800000 holds IR=0 code
 * (`addi r5,r5,1; blr`) and physical 0x00800abc a different word than the logical
 * frame, so the two answers are distinguishable.
 *   fetch      the vector bctrl's to physical 0x00800000 with IR=0: the raw
 *              interpreter fetch must read physical memory without touching the
 *              host alias tail (the pre-fix discarded read fail-stopped).
 *   host-read  then ReadMacInt32(0x00800abc) on a separate (non-CPU) pthread must
 *              resolve through the kernel identity's page list (logical frame).
 *   handler    the identified-reader entry inside a DR=1 HLE scope must keep the
 *              live (foreign) behaviour and refuse; outside it, resolve.
 *   cpu-scope0 ReadMacInt32 on a thread classified as the CPU thread with no DR=1
 *              scope (ns_xlate_test_cpu_thread_override) must keep the live map,
 *              i.e. still fail-stop host-access-to-alias-tail.
 *   nonresident a host-thread read of a page the kernel list marks non-resident
 *              must resolve -1 and fail-stop as before.
 * Restores every global it sets.  Not a boot and not Virtual PC's own code. */
extern "C" int ns_xlate_host_thread_pa(uint32_t ea, uint32_t *pa);
extern "C" thread_local int ns_xlate_test_cpu_thread_override;
/* Host-thread reader for the fixture below: no CPU state, only ReadMacInt32. */
struct NsTestForeignHostRead { uint32 ea, word; };
static void *ns_test_foreign_host_read_thread(void *arg)
{
	NsTestForeignHostRead *h = static_cast<NsTestForeignHostRead *>(arg);
	h->word = ReadMacInt32(h->ea);
	return NULL;
}
static bool ns_test_foreign_lowfetch_run(sheepshaver_cpu *cpu, uint8 *test_ram,
                                         size_t test_ram_size, uint32 test_addr)
{
	const char *mode = getenv("NS_TEST_FOREIGN_LOWFETCH");
	const bool m_fetch = !strcmp(mode, "fetch"), m_host = !strcmp(mode, "host-read"),
	           m_handler = !strcmp(mode, "handler"), m_cpu0 = !strcmp(mode, "cpu-scope0"),
	           m_nonres = !strcmp(mode, "nonresident");
	if (s_in_batch || !(m_fetch || m_host || m_handler || m_cpu0 || m_nonres) || test_ram_size != NS_TEST_RAM_SIZE ||
	    RAMBase != 0x10000000u) {
		fprintf(stderr, "[NK-KDP] FIXTURE-LOWFETCH REJECT mode=%s (single mode; fetch|host-read|"
		        "handler|cpu-scope0|nonresident; harness RAM at 0x10000000)\n", mode);
		return false;
	}
#if REAL_ADDRESSING
	fprintf(stderr, "[NK-KDP] FIXTURE-LOWFETCH REJECT requires disjoint low/direct mappings\n");
	return false;
#else
	uint8 *low = static_cast<uint8 *>(mmap(Mac2HostAddr(0), NS_TEST_DATA_MMU_LOW_SIZE,
		PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0));
	if (low == MAP_FAILED || low != Mac2HostAddr(0)) {
		fprintf(stderr, "[NK-KDP] FIXTURE-LOWFETCH REJECT low-map errno=%s\n", strerror(errno));
		return false;
	}
	memset(low, 0, NS_TEST_DATA_MMU_LOW_SIZE);
	const uint32 kernel_sdr1 = RAMBase + 0x00e0001fu, kdp = RAMBase + 0x00dfe000u;
	const uint32 foreign_sdr1 = 0x00be0000u, flat = RAMBase + 0x00a00000u;
	const uint32 frame = RAMBase + 0x00b00000u, ea = 0x00800abcu;
	ns_test_data_mmu_store_be32(test_ram + (kdp + 0x6a8u - RAMBase), 0x1000u);
	ns_test_data_mmu_store_be32(test_ram + (kdp + 0x6b0u - RAMBase), flat);
	ns_test_data_mmu_store_be32(test_ram + (flat - RAMBase) + (ea >> 12) * 4u, frame | 1u);
	ns_test_data_mmu_store_be32(test_ram + (frame - RAMBase) + (ea & 0xfffu), 0xc0defaceu);
	ns_test_data_mmu_store_be32(low + ea, 0xbadbadbau);
	ns_test_data_mmu_store_be32(low + 0x00800000u, ppc_encode::addi(5, 5, 1));
	ns_test_data_mmu_store_be32(low + 0x00800004u, ppc_encode::blr());

	cpu->configure_data_mmu_for_test(0u, foreign_sdr1, 16u, 0u, kdp, kdp + 0x360u);
	NsNkKdpIdentity &id = ns_nk_kdp_identity_state();
	ns_nk_identity_seed(id, kdp, foreign_sdr1, kdp, NS_NK_ID_SRC_FIXTURE);
	id.kernel_sdr1 = kernel_sdr1;
	ns_nk_publish_kernel(id);
	pml_live_reset();
	pml_live_notify_sdr1(foreign_sdr1);
	pml_live_notify_msr(0u);
	const uint32 saved_s1 = ns_s1_low_armed, saved_xl = ns_xlate_armed,
	             saved_low_end = ns_xlate_static_low_end;
	ns_s1_low_armed = 1u;
	ns_xlate_armed = 1u;
	ns_xlate_static_low_end = 0x00003000u;
	fprintf(stderr, "[NK-KDP] FIXTURE-LOWFETCH mode=%s live_sdr1=%08x kernel_sdr1=%08x "
	        "identity_kdp=%08x kernel_context=%u s1=1 xlate=1 static_low_end=00003000\n", mode,
	        foreign_sdr1, kernel_sdr1, kdp, ns_nk_identity_kernel_context(foreign_sdr1) ? 1u : 0u);
	fflush(stderr);

	cpu->execute(test_addr);
	int handler_r = 2, outside_r = 2;
	uint32 handler_pa = 0, outside_pa = 0, host_word = 0;
	if (m_host || m_nonres) {
		/* A genuine non-CPU thread, as the Ticks/[APP] pollers are. */
		NsTestForeignHostRead h = { m_nonres ? 0x00801abcu : ea, 0 };
		pthread_t t;
		if (pthread_create(&t, NULL, ns_test_foreign_host_read_thread, &h) != 0 ||
		    pthread_join(t, NULL) != 0) {
			fprintf(stderr, "[NK-KDP] FIXTURE-LOWFETCH REJECT pthread\n");
			return false;
		}
		host_word = h.word;
	}
	if (m_cpu0) {
		ns_xlate_test_cpu_thread_override = 1;
		host_word = ReadMacInt32(ea);   /* expected: live map -> fail-stop */
		ns_xlate_test_cpu_thread_override = 0;
	}
	if (m_handler) {
		const uint32 token = ns_xlate_hle_scope_enter(0x00000010u);   /* DR=1 trap */
		handler_r = ns_xlate_host_thread_pa(ea, &handler_pa);
		ns_xlate_hle_scope_leave(token);
		outside_r = ns_xlate_host_thread_pa(ea, &outside_pa);
	}
	fprintf(stderr, "[NK-KDP] FIXTURE-LOWFETCH RESULT mode=%s gpr5=%08x pc=%08x host_word=%08x "
	        "handler_resolve=%d handler_pa=%08x outside_resolve=%d outside_pa=%08x\n", mode,
	        (unsigned)cpu->get_register(powerpc_registers::GPR(5)).i, cpu->ns_guest_pc_ppc(),
	        host_word, handler_r, handler_pa, outside_r, outside_pa);
	fflush(stderr);

	ns_xlate_static_low_end = saved_low_end;
	ns_xlate_armed = saved_xl;
	ns_s1_low_armed = saved_s1;
	ns_nk_identity_reset_boot(id);
	pml_live_reset();
	munmap(low, NS_TEST_DATA_MMU_LOW_SIZE);
	return true;
#endif
}

/* #1070: process-isolated instruction-MMU adoption fixture. It deliberately
 * uses a different lexical authority from the data lane: source words, low
 * geometry, table/vector/prefix, CPU state and feature polarity are all
 * validated before the scope can become visible to production code. */
enum NsTestInstructionMmuScenario {
	NS_TEST_INSTRUCTION_MMU_NONE = 0,
	NS_TEST_INSTRUCTION_MMU_GATE_OFF,
	NS_TEST_INSTRUCTION_MMU_SUCCESS,
	NS_TEST_INSTRUCTION_MMU_MISS,
	NS_TEST_INSTRUCTION_MMU_PROTECTION,
	NS_TEST_INSTRUCTION_MMU_NO_EXECUTE,
	NS_TEST_INSTRUCTION_MMU_GUARDED,
	NS_TEST_INSTRUCTION_MMU_PROTECTION_RFI,
	NS_TEST_INSTRUCTION_MMU_CHANGE_IR,
	NS_TEST_INSTRUCTION_MMU_CHANGE_SR,
	NS_TEST_INSTRUCTION_MMU_CHANGE_SDR1,
	NS_TEST_INSTRUCTION_MMU_CHANGE_IBAT,
	NS_TEST_INSTRUCTION_MMU_CHANGE_PTE,
	NS_TEST_INSTRUCTION_MMU_NO_SPECULATIVE_TAIL,
	NS_TEST_INSTRUCTION_MMU_PAGE_PREFIX_PROTECTION,
	NS_TEST_INSTRUCTION_MMU_NATIVE_SCALAR,
	NS_TEST_INSTRUCTION_MMU_ARENA_F20,
	NS_TEST_INSTRUCTION_MMU_NATIVE_MMIO,
	NS_TEST_INSTRUCTION_MMU_NATIVE_FAULT,
	NS_TEST_INSTRUCTION_MMU_AUTHORITY_DISPATCH
};

static const uint32 NS_TEST_INSTRUCTION_MMU_LOW_SIZE = 0x01000000u;
static const uint32 NS_TEST_INSTRUCTION_MMU_ROM_BASE = 0x50000000u;
static const uint32 NS_TEST_INSTRUCTION_MMU_ROM_SIZE = 0x1000u;
static const uint32 NS_TEST_INSTRUCTION_MMU_EA = 0x10012120u;
static const uint32 NS_TEST_INSTRUCTION_MMU_PA_A_BASE = 0x00200000u;
static const uint32 NS_TEST_INSTRUCTION_MMU_PA_B_BASE = 0x00300000u;
static const uint32 NS_TEST_INSTRUCTION_MMU_IBAT_BASE = 0x00400000u;
static const uint32 NS_TEST_INSTRUCTION_MMU_PA_A = 0x00200120u;
static const uint32 NS_TEST_INSTRUCTION_MMU_PA_B = 0x00300120u;
static const uint32 NS_TEST_INSTRUCTION_MMU_PAGE_PREFIX_EA = 0x10012ff8u;
static const uint32 NS_TEST_INSTRUCTION_MMU_PAGE_PREFIX_PA = 0x00200ff8u;
static const uint32 NS_TEST_INSTRUCTION_MMU_PAGE_BOUNDARY_EA = 0x10013000u;
static const uint32 NS_TEST_INSTRUCTION_MMU_PAGE_BOUNDARY_PA = 0x00201000u;
static const uint32 NS_TEST_INSTRUCTION_MMU_VSID_A = 0x00123456u;
static const uint32 NS_TEST_INSTRUCTION_MMU_VSID_B = 0x00123457u;
static const uint32 NS_TEST_INSTRUCTION_MMU_SDR1_A = 0x00f00000u;
static const uint32 NS_TEST_INSTRUCTION_MMU_SDR1_B = 0x00f00001u;
static const uint32 NS_TEST_INSTRUCTION_MMU_KDP = 0x00efe000u;
static const uint32 NS_TEST_INSTRUCTION_MMU_TABLE =
	NS_TEST_INSTRUCTION_MMU_KDP + 0x360u;
static const uint32 NS_TEST_INSTRUCTION_MMU_HANDLER = 0x00f13940u;
static const uint32 NS_TEST_INSTRUCTION_MMU_HELPER = 0x00f13d40u;
static const uint32 NS_TEST_INSTRUCTION_MMU_DSI_HANDLER = 0x00f132c0u;
static uint32 s_instruction_mmu_mmio_reads;
static uint64 ns_test_instruction_mmu_mmio_read(
	void *, uint32, unsigned size)
{
	++s_instruction_mmu_mmio_reads;
	return size == 4 ? 0x5aa5c33cu : 0;
}
static void ns_test_instruction_mmu_mmio_write(
	void *, uint32, unsigned, uint64) {}
static const uint32 NS_TEST_INSTRUCTION_MMU_FLAT_MARKER = 0x38a02222u;
static const uint32 NS_TEST_INSTRUCTION_MMU_STEP_MARKER = 0x38a50001u;
static const uint32 NS_TEST_INSTRUCTION_MMU_STEP_R6 = 0x38c60001u;
static const uint32 NS_TEST_INSTRUCTION_MMU_DATA_EA = 0x1f915120u;
static const uint32 NS_TEST_INSTRUCTION_MMU_DATA_PA = 0x00305120u;
static const uint32 NS_TEST_INSTRUCTION_MMU_POISON_R7 = 0x38e70001u;
static const uint32 NS_TEST_INSTRUCTION_MMU_POISON = 0x48000000u;
static const uint32 NS_TEST_INSTRUCTION_MMU_MTMSR_R3 = 0x7c600124u;
static const uint32 NS_TEST_INSTRUCTION_MMU_MTSR1_R3 = 0x7c6101a4u;
static const uint32 NS_TEST_INSTRUCTION_MMU_MTSDR1_R3 = 0x7c7903a6u;
static const uint32 NS_TEST_INSTRUCTION_MMU_MTIBAT0U_R3 = 0x7c7083a6u;
static const uint32 NS_TEST_INSTRUCTION_MMU_STW_R4_R3 = 0x90830000u;
static const size_t NS_TEST_AUTHORITY_CODE_CAPACITY = 4096u;

struct NsTestInstructionMmuFixture {
	NsTestInstructionMmuFixture()
		: scenario(NS_TEST_INSTRUCTION_MMU_NONE), name("none"),
		  requested(false), validated(false), geometry_registered(false),
		  ea(NS_TEST_INSTRUCTION_MMU_EA),
		  pa_a(NS_TEST_INSTRUCTION_MMU_PA_A),
		  pa_b(NS_TEST_INSTRUCTION_MMU_PA_B),
		  low_ram(NULL), arena_code(NULL), rom_ram(NULL), pte_a0(0), pte_a1(0),
		  pte_b0(0), pte_b1(0), pte_boundary0(0), pte_boundary1(0),
		  saved_emu_base(0), emu_ram(NULL), arena_emu_after(0),
		  arena_physical_after(0), ordinary_physical_after(0), ordinary_emu_after(0), ordinary_test_ram_after(0), native3000_physical_after(0),
		  s3_emu_after(0), s3_physical_after(0), arena_span_status(0),
		  arena_span_current(0), arena_span_read(0), arena_span_value(0),
		  arena_producer_executed(false),
		  saved_shadow_flag(0), saved_shadow_geometry(),
		  scope_entered(false),
		  route_requested_during(false), route_authorized_during(false),
		  route_enabled_during(false), romcompat_during(false),
		  authority_observed(false), authority_observation(),
		  authority_code_size(0), authority_code_size_2(0),
		  authority_code_copy_ok(false), authority_code_equal(false),
		  authority_short_copy_refused(false), authority_pair_first_on(false),
		  authority_pair_second_off(false), authority_code(),
		  authority_code_2() {}

	NsTestInstructionMmuScenario scenario;
	const char *name;
	bool requested;
	bool validated;
	bool geometry_registered;
	uint32 ea;
	uint32 pa_a;
	uint32 pa_b;
	uint8 *low_ram;
	uint8 *arena_code;
	uint8 *rom_ram;
	uint32 pte_a0;
	uint32 pte_a1;
	uint32 pte_b0;
	uint32 pte_b1;
	uint32 pte_boundary0;
	uint32 pte_boundary1;
	uint64 saved_emu_base;
	uint8 *emu_ram;
	uint32 arena_emu_after;
	uint32 arena_physical_after;
	uint32 ordinary_physical_after;
	uint32 ordinary_emu_after;
	uint32 ordinary_test_ram_after;
	uint32 native3000_physical_after;
	uint32 s3_emu_after;
	uint32 s3_physical_after;
	unsigned arena_span_status;
	unsigned arena_span_current;
	unsigned arena_span_read;
	uint32 arena_span_value;
	bool arena_producer_executed;
	uint32 saved_shadow_flag;
	NsVmShadowActiveGeometry saved_shadow_geometry;
	bool scope_entered;
	bool route_requested_during;
	bool route_authorized_during;
	bool route_enabled_during;
	bool romcompat_during;
	bool authority_observed;
	newsheep::nkdr::internal::GuestInstructionJitLiveExecutionObservation
		authority_observation;
	size_t authority_code_size;
	size_t authority_code_size_2;
	bool authority_code_copy_ok;
	bool authority_code_equal;
	bool authority_short_copy_refused;
	bool authority_pair_first_on;
	bool authority_pair_second_off;
	uint8 authority_code[NS_TEST_AUTHORITY_CODE_CAPACITY];
	uint8 authority_code_2[NS_TEST_AUTHORITY_CODE_CAPACITY];
};

class NsOpcodeTestV0227InstructionMmuScope {
public:
	explicit NsOpcodeTestV0227InstructionMmuScope(
		const NsTestInstructionMmuFixture &fixture)
		: armed_(fixture.validated &&
		         !s_opcode_test_v0227_instruction_mmu_scope),
		  data_armed_(fixture.scenario >= NS_TEST_INSTRUCTION_MMU_NATIVE_SCALAR &&
		              fixture.scenario <= NS_TEST_INSTRUCTION_MMU_NATIVE_FAULT &&
		              !s_opcode_test_v0227_data_mmu_scope),
		  authority_dispatch_(fixture.scenario ==
		      NS_TEST_INSTRUCTION_MMU_AUTHORITY_DISPATCH)
	{
		if (armed_) {
			s_opcode_test_v0227_instruction_mmu_scope = true;
			s_opcode_test_v0227_authority_dispatch_scope = authority_dispatch_;
		}
		if (armed_ && data_armed_)
			s_opcode_test_v0227_data_mmu_scope = true;
	}

	~NsOpcodeTestV0227InstructionMmuScope()
	{
		if (armed_) {
			s_opcode_test_v0227_authority_dispatch_scope = false;
			s_opcode_test_v0227_instruction_mmu_scope = false;
		}
		if (armed_ && data_armed_)
			s_opcode_test_v0227_data_mmu_scope = false;
	}

	bool armed() const { return armed_; }

private:
	bool armed_;
	bool data_armed_;
	bool authority_dispatch_;
};

static bool ns_test_instruction_mmu_words_equal(
	const uint32 *words, size_t n_words,
	const uint32 *expected, size_t expected_count)
{
	if (!words || !expected || n_words != expected_count)
		return false;
	for (size_t i = 0; i < expected_count; ++i)
		if (words[i] != expected[i])
			return false;
	return true;
}

static bool ns_test_instruction_mmu_parse_request(
	NsTestInstructionMmuFixture *fixture,
	const uint32 *words, size_t n_words)
{
	const char *value = getenv("NS_TEST_INSTRUCTION_MMU");
	if (!(value && *value))
		return true;
	if (!fixture)
		return false;
	fixture->requested = true;
	if (strcmp(value, "gate-off") == 0) {
		fixture->scenario = NS_TEST_INSTRUCTION_MMU_GATE_OFF;
		fixture->name = "gate-off";
	} else if (strcmp(value, "translated-success") == 0) {
		fixture->scenario = NS_TEST_INSTRUCTION_MMU_SUCCESS;
		fixture->name = "translated-success";
	} else if (strcmp(value, "miss-isi") == 0) {
		fixture->scenario = NS_TEST_INSTRUCTION_MMU_MISS;
		fixture->name = "miss-isi";
	} else if (strcmp(value, "protection-isi") == 0) {
		fixture->scenario = NS_TEST_INSTRUCTION_MMU_PROTECTION;
		fixture->name = "protection-isi";
	} else if (strcmp(value, "noexecute-isi") == 0) {
		fixture->scenario = NS_TEST_INSTRUCTION_MMU_NO_EXECUTE;
		fixture->name = "noexecute-isi";
	} else if (strcmp(value, "guarded-isi") == 0) {
		fixture->scenario = NS_TEST_INSTRUCTION_MMU_GUARDED;
		fixture->name = "guarded-isi";
	} else if (strcmp(value, "le-protection-rfi") == 0) {
		fixture->scenario = NS_TEST_INSTRUCTION_MMU_PROTECTION_RFI;
		fixture->name = "le-protection-rfi";
	} else if (strcmp(value, "protection-rfi") == 0) {
		fixture->scenario = NS_TEST_INSTRUCTION_MMU_PROTECTION_RFI;
		fixture->name = "protection-rfi";
	} else if (strcmp(value, "change-ir") == 0) {
		fixture->scenario = NS_TEST_INSTRUCTION_MMU_CHANGE_IR;
		fixture->name = "change-ir";
	} else if (strcmp(value, "change-sr") == 0) {
		fixture->scenario = NS_TEST_INSTRUCTION_MMU_CHANGE_SR;
		fixture->name = "change-sr";
	} else if (strcmp(value, "change-sdr1") == 0) {
		fixture->scenario = NS_TEST_INSTRUCTION_MMU_CHANGE_SDR1;
		fixture->name = "change-sdr1";
	} else if (strcmp(value, "change-ibat") == 0) {
		fixture->scenario = NS_TEST_INSTRUCTION_MMU_CHANGE_IBAT;
		fixture->name = "change-ibat";
	} else if (strcmp(value, "change-pte") == 0) {
		fixture->scenario = NS_TEST_INSTRUCTION_MMU_CHANGE_PTE;
		fixture->name = "change-pte";
	} else if (strcmp(value, "no-speculative-tail") == 0) {
		fixture->scenario = NS_TEST_INSTRUCTION_MMU_NO_SPECULATIVE_TAIL;
		fixture->name = "no-speculative-tail";
	} else if (strcmp(value, "page-prefix-protection-isi") == 0) {
		fixture->scenario = NS_TEST_INSTRUCTION_MMU_PAGE_PREFIX_PROTECTION;
		fixture->name = "page-prefix-protection-isi";
		fixture->ea = NS_TEST_INSTRUCTION_MMU_PAGE_PREFIX_EA;
		fixture->pa_a = NS_TEST_INSTRUCTION_MMU_PAGE_PREFIX_PA;
	} else if (strcmp(value, "native-scalar-realms") == 0) {
		fixture->scenario = NS_TEST_INSTRUCTION_MMU_NATIVE_SCALAR;
		fixture->name = "native-scalar-realms";
	} else if (strcmp(value, "arena-f20-conditional") == 0) {
		fixture->scenario = NS_TEST_INSTRUCTION_MMU_ARENA_F20;
		fixture->name = "arena-f20-conditional";
	} else if (strcmp(value, "native-mmio-lwz") == 0) {
		fixture->scenario = NS_TEST_INSTRUCTION_MMU_NATIVE_MMIO;
		fixture->name = "native-mmio-lwz";
	} else if (strcmp(value, "native-pte-protection-stw") == 0) {
		fixture->scenario = NS_TEST_INSTRUCTION_MMU_NATIVE_FAULT;
		fixture->name = "native-pte-protection-stw";
	} else if (strcmp(value, "authority-dispatch") == 0) {
		fixture->scenario = NS_TEST_INSTRUCTION_MMU_AUTHORITY_DISPATCH;
		fixture->name = "authority-dispatch";
	} else {
		fprintf(stderr, "[INSTRUCTION-MMU-TEST] REJECT unknown scenario '%s'\n",
		        value);
		return false;
	}
	if (!ns_test_mmu_foreign_sdr1_value_ok() ||
	    (ns_test_mmu_foreign_sdr1_requested() &&
	     fixture->scenario != NS_TEST_INSTRUCTION_MMU_PROTECTION_RFI)) {
		fprintf(stderr, "[INSTRUCTION-MMU-TEST] REJECT scenario=%s NS_TEST_MMU_FOREIGN_SDR1 "
		        "(only =1 with protection-rfi or le-protection-rfi)\n", fixture->name);
		return false;
	}

	static const uint32 gate_off[] = {
		NS_TEST_INSTRUCTION_MMU_FLAT_MARKER, POWERPC_EXEC_RETURN
	};
	static const uint32 step[] = {
		NS_TEST_INSTRUCTION_MMU_STEP_MARKER, POWERPC_EXEC_RETURN
	};
	static const uint32 authority_state[] = {
		0x38a50001u, /* addi r5,r5,1 */
		0x7cc63a15u, /* add. r6,r6,r7: record CR0 before callback */
		0x39080001u, /* addi r8,r8,1: keep integer allocator state live */
		0xfc61102au, /* fadd f3,f1,f2 */
		0xfc83102au, /* fadd f4,f3,f2: consume live f3 across callback */
		0x10611000u, /* vaddubm v3,v1,v2 */
		POWERPC_EXEC_RETURN
	};
	/* #1937 NS_FP_TBSTORE_WATCH native-mode lane proof (NS_TEST_AUTHORITY_STFD=<N>, N >= 1): build Q1c's
	 * timestamp double in memory, then N times reload it with lfd and store it back with stfd
	 * and stfdx, all with MSR[DR]=0 at r1-relative addresses in the flat test RAM.  With
	 * NS_GUEST_INSTRUCTION_A64=1 these compile natively in the canonical block compiler (the
	 * `ijit` lane); without it the ISI route runs them in do_interpret (`interp`).  N = 1 is
	 * the lane proof; a large N is the unarmed-cost microbench for those two lanes. */
	static const uint32 authority_stfd[] = {
		0x3c6041ffu, /* lis r3,0x41ff */
		0x6063b0abu, /* ori r3,r3,0xb0ab: hi word of Q1c's 340.27 s stamp */
		0x3c8075a0u, /* lis r4,0x75a0: its lo word */
		0x9061ff00u, /* stw r3,-0x100(r1) */
		0x9081ff04u, /* stw r4,-0xfc(r1) */
		0x7cc903a6u, /* mtctr r6: loop count, seeded from NS_TEST_AUTHORITY_STFD */
		0xc821ff00u, /* lfd f1,-0x100(r1): a stamp LOAD */
		0xd82101a0u, /* stfd f1,0x1a0(r1): a stamp STORE to the stack (#1937 r1+0x1a0) */
		0x38a001a8u, /* li r5,0x1a8 */
		0x7c212daeu, /* stfdx f1,r1,r5: the X-form */
		0x4200fff0u, /* bdnz -> lfd */
		POWERPC_EXEC_RETURN
	};
	static const uint32 fault[] = { NS_TEST_INSTRUCTION_MMU_POISON };
	static const uint32 change_ir[] = {
		NS_TEST_INSTRUCTION_MMU_MTMSR_R3,
		NS_TEST_INSTRUCTION_MMU_STEP_MARKER, POWERPC_EXEC_RETURN
	};
	static const uint32 change_sr[] = {
		NS_TEST_INSTRUCTION_MMU_MTSR1_R3,
		NS_TEST_INSTRUCTION_MMU_STEP_MARKER, POWERPC_EXEC_RETURN
	};
	static const uint32 change_sdr1[] = {
		NS_TEST_INSTRUCTION_MMU_MTSDR1_R3,
		NS_TEST_INSTRUCTION_MMU_STEP_MARKER, POWERPC_EXEC_RETURN
	};
	static const uint32 change_ibat[] = {
		NS_TEST_INSTRUCTION_MMU_MTIBAT0U_R3,
		NS_TEST_INSTRUCTION_MMU_STEP_MARKER, POWERPC_EXEC_RETURN
	};
	static const uint32 change_pte[] = {
		NS_TEST_INSTRUCTION_MMU_STW_R4_R3,
		NS_TEST_INSTRUCTION_MMU_STEP_MARKER, POWERPC_EXEC_RETURN
	};
	static const uint32 no_speculative[] = {
		NS_TEST_INSTRUCTION_MMU_STEP_MARKER,
		NS_TEST_INSTRUCTION_MMU_MTSR1_R3,
		NS_TEST_INSTRUCTION_MMU_POISON
	};
	static const uint32 page_prefix[] = {
		NS_TEST_INSTRUCTION_MMU_STEP_MARKER,
		NS_TEST_INSTRUCTION_MMU_STEP_R6,
		NS_TEST_INSTRUCTION_MMU_POISON_R7
	};
	static const uint32 native_scalar[] = {
		0x80a00100u, /* lwz r5,0x100(0): private NATMEM_EMU */
		0x90830000u, /* stw r4,0(r3): identity NATMEM */
		0xa9060000u, /* lha r8,0(r6): nonidentity PTE */
		0xa9270000u, /* lha r9,0(r7): [0,3000) regime boundary */
		POWERPC_EXEC_RETURN
	};
	static const uint32 arena_f20[] = { 0x90910000u, POWERPC_EXEC_RETURN };
	static const uint32 native_mmio[] = { 0x80a30000u, POWERPC_EXEC_RETURN };
	static const uint32 native_fault[] = { 0x90860000u, POWERPC_EXEC_RETURN };
	const uint32 *expected = fault;
	size_t expected_count = sizeof(fault) / sizeof(fault[0]);
	switch (fixture->scenario) {
	case NS_TEST_INSTRUCTION_MMU_GATE_OFF:
		expected = gate_off; expected_count = sizeof(gate_off) / sizeof(gate_off[0]); break;
	case NS_TEST_INSTRUCTION_MMU_SUCCESS:
	case NS_TEST_INSTRUCTION_MMU_PROTECTION_RFI:
		expected = step; expected_count = sizeof(step) / sizeof(step[0]); break;
	case NS_TEST_INSTRUCTION_MMU_AUTHORITY_DISPATCH:
        if (getenv("NS_TEST_LOADER_READ_NATIVE") && !strcmp(getenv("NS_TEST_LOADER_READ_NATIVE"),"1")) {
            static const uint32 loader_hook[]={0x38630001u,0x7063ffffu,0xfc201090u,0x38830002u,0xfc600850u,POWERPC_EXEC_RETURN};
            expected=loader_hook;expected_count=6;
        } else if (getenv("NS_TEST_COPY_CALL_HOOK") && !strcmp(getenv("NS_TEST_COPY_CALL_HOOK"),"1")) {
            static const uint32 copy_hook[]={0x2c850080u,0x4d820020u,0x4e800020u,POWERPC_EXEC_RETURN};
            expected=copy_hook;expected_count=4;
        } else if (getenv("NS_TEST_AUTHORITY_STATE")) {
			expected = authority_state;
			expected_count = sizeof(authority_state) / sizeof(authority_state[0]);
		} else if (getenv("NS_TEST_AUTHORITY_STFD")) {
			expected = authority_stfd;
			expected_count = sizeof(authority_stfd) / sizeof(authority_stfd[0]);
		} else {
			expected = step;
			expected_count = sizeof(step) / sizeof(step[0]);
		}
		break;
	case NS_TEST_INSTRUCTION_MMU_CHANGE_IR:
		expected = change_ir; expected_count = sizeof(change_ir) / sizeof(change_ir[0]); break;
	case NS_TEST_INSTRUCTION_MMU_CHANGE_SR:
		expected = change_sr; expected_count = sizeof(change_sr) / sizeof(change_sr[0]); break;
	case NS_TEST_INSTRUCTION_MMU_CHANGE_SDR1:
		expected = change_sdr1; expected_count = sizeof(change_sdr1) / sizeof(change_sdr1[0]); break;
	case NS_TEST_INSTRUCTION_MMU_CHANGE_IBAT:
		expected = change_ibat; expected_count = sizeof(change_ibat) / sizeof(change_ibat[0]); break;
	case NS_TEST_INSTRUCTION_MMU_CHANGE_PTE:
		expected = change_pte; expected_count = sizeof(change_pte) / sizeof(change_pte[0]); break;
	case NS_TEST_INSTRUCTION_MMU_NO_SPECULATIVE_TAIL:
		expected = no_speculative;
		expected_count = sizeof(no_speculative) / sizeof(no_speculative[0]);
		break;
	case NS_TEST_INSTRUCTION_MMU_PAGE_PREFIX_PROTECTION:
		expected = page_prefix;
		expected_count = sizeof(page_prefix) / sizeof(page_prefix[0]);
		break;
	case NS_TEST_INSTRUCTION_MMU_NATIVE_SCALAR:
		expected = native_scalar;
		expected_count = sizeof(native_scalar) / sizeof(native_scalar[0]);
		break;
	case NS_TEST_INSTRUCTION_MMU_ARENA_F20:
		expected = arena_f20; expected_count = sizeof(arena_f20) / sizeof(arena_f20[0]); break;
	case NS_TEST_INSTRUCTION_MMU_NATIVE_MMIO:
		expected = native_mmio; expected_count = 2; break;
	case NS_TEST_INSTRUCTION_MMU_NATIVE_FAULT:
		expected = native_fault; expected_count = 2; break;
	default:
		break;
	}
	if (!ns_test_instruction_mmu_words_equal(
	        words, n_words, expected, expected_count)) {
		fprintf(stderr,
		        "[INSTRUCTION-MMU-TEST] REJECT scenario=%s source mismatch\n",
		        fixture->name);
		return false;
	}

	static const char *const forbidden[] = {
		"NS_TEST_HEX_FILE", "NS_TEST_DATA_MMU", "NS_TEST_INIT",
		"NS_TEST_MSR", "NS_TEST_DSISR", "NS_TEST_DAR",
		"NS_TEST_DEC_PENDING", "NS_TEST_EXT_PENDING", "NS_TEST_HOST_IRQ",
		"NS_TEST_EXC_STUB", "NS_TEST_JIT_CHAIN_INVALIDATION", "NS_SEED_MEM",
		"NS_TEST_ALIGN_STUB", "NS_JIT_INTERP_RANGE", "NS_JIT_SKIP_OPC", "NS_JIT_SKIP_XO",
		"NS_JIT_SKIP_XO31", "NS_M18_INTERP_WINDOW"
	};
	for (unsigned i = 0; i < sizeof(forbidden) / sizeof(forbidden[0]); ++i) {
		if (ns_test_data_mmu_env_present(forbidden[i]) &&
            !(fixture->scenario==NS_TEST_INSTRUCTION_MMU_AUTHORITY_DISPATCH &&
              getenv("NS_TEST_COPY_CALL_HOOK") && !strcmp(getenv("NS_TEST_COPY_CALL_HOOK"),"1") &&
              !strcmp(forbidden[i],"NS_JIT_SKIP_OPC") && !strcmp(getenv("NS_JIT_SKIP_OPC"),"11,19"))) {
			fprintf(stderr,
			        "[INSTRUCTION-MMU-TEST] REJECT scenario=%s ambient=%s\n",
			        fixture->name, forbidden[i]);
			return false;
		}
	}
	/* The JIT receipt is keyed to this source word.  Reject an ambient debug-PC
	 * override so a trace from some other compiled block cannot be mistaken for
	 * evidence that the authenticated fixture reached the requested engine. */
	const char *jit_debug_pc = getenv("NS_JIT_DEBUG_PC");
	const char *expected_debug_pc =
		fixture->scenario == NS_TEST_INSTRUCTION_MMU_PAGE_PREFIX_PROTECTION
			? "10012ff8" : "10012120";
	if (jit_debug_pc && *jit_debug_pc &&
	    strcmp(jit_debug_pc, expected_debug_pc) != 0) {
		fprintf(stderr,
		        "[INSTRUCTION-MMU-TEST] REJECT scenario=%s "
		        "NS_JIT_DEBUG_PC=%s\n",
		        fixture->name, jit_debug_pc);
		return false;
	}
	const char *feature = getenv("NS_GUEST_INSTRUCTION_MMU");
	const bool feature_on = feature && strcmp(feature, "1") == 0;
	const bool feature_off = !feature || !*feature || strcmp(feature, "0") == 0;
	if ((fixture->scenario == NS_TEST_INSTRUCTION_MMU_GATE_OFF && !feature_off) ||
	    (fixture->scenario != NS_TEST_INSTRUCTION_MMU_GATE_OFF && !feature_on)) {
		fprintf(stderr,
		        "[INSTRUCTION-MMU-TEST] REJECT scenario=%s "
		        "NS_GUEST_INSTRUCTION_MMU=%s\n",
		        fixture->name, feature ? feature : "<unset>");
		return false;
	}
	const char *jit = getenv("NS_TEST_JIT");
	const bool jit_on = jit && strcmp(jit, "1") == 0;
	const bool jit_off = !jit || !*jit || strcmp(jit, "0") == 0;
	const char *a64 = getenv("NS_GUEST_INSTRUCTION_A64");
	const bool a64_on = a64 && strcmp(a64, "1") == 0;
	const bool a64_off = !a64 || !*a64 || strcmp(a64, "0") == 0;
	const bool expect_a64 =
		fixture->scenario != NS_TEST_INSTRUCTION_MMU_GATE_OFF && jit_on;
	if ((!jit_on && !jit_off) ||
	    (expect_a64 ? !a64_on : !a64_off)) {
		fprintf(stderr,
		        "[INSTRUCTION-MMU-TEST] REJECT scenario=%s "
		        "NS_TEST_JIT=%s NS_GUEST_INSTRUCTION_A64=%s\n",
		        fixture->name, jit ? jit : "<unset>",
		        a64 ? a64 : "<unset>");
		return false;
	}
	const char *sidecar = getenv("NS_TEST_INSTRUCTION_MMU_OUT");
	if (!(sidecar && *sidecar)) {
		fprintf(stderr,
		        "[INSTRUCTION-MMU-TEST] REJECT scenario=%s missing sidecar\n",
		        fixture->name);
		return false;
	}
	if (RomCompatIsV0227()) {
		fprintf(stderr,
		        "[INSTRUCTION-MMU-TEST] REJECT scenario=%s committed ROM "
		        "authority present\n", fixture->name);
		return false;
	}
	return true;
}

static uint32 ns_test_instruction_mmu_pteg(
	uint32 vsid, uint32 ea, uint32 sdr1)
{
	const uint32 page_index = (ea >> 12) & 0xffffu;
	return ns_test_data_mmu_pteg(vsid, page_index, sdr1);
}

static void ns_test_instruction_mmu_install_pte(
	NsTestInstructionMmuFixture *fixture, uint32 vsid, uint32 sdr1,
	uint32 pa_base, uint32 attributes, uint32 *out_pte0_pa,
	uint32 *out_pte1_pa)
{
	const uint32 page_index = (NS_TEST_INSTRUCTION_MMU_EA >> 12) & 0xffffu;
	const uint32 pte0_pa = ns_test_instruction_mmu_pteg(
		vsid, NS_TEST_INSTRUCTION_MMU_EA, sdr1);
	const uint32 pte1_pa = pte0_pa + 4u;
	const uint32 pte0 = 0x80000000u | (vsid << 7) |
	                    ((page_index >> 10) & 0x3fu);
	const uint32 pte1 = (pa_base & 0xfffff000u) | attributes;
	ns_test_data_mmu_store_be32(fixture->low_ram + pte0_pa, pte0);
	ns_test_data_mmu_store_be32(fixture->low_ram + pte1_pa, pte1);
	if (out_pte0_pa)
		*out_pte0_pa = pte0_pa;
	if (out_pte1_pa)
		*out_pte1_pa = pte1_pa;
}

static void ns_test_instruction_mmu_install_pte_at(
	NsTestInstructionMmuFixture *fixture, uint32 ea, uint32 vsid,
	uint32 sdr1, uint32 pa_base, uint32 attributes,
	uint32 *out_pte0_pa, uint32 *out_pte1_pa)
{
	const uint32 page_index = (ea >> 12) & 0xffffu;
	const uint32 pte0_pa = ns_test_instruction_mmu_pteg(vsid, ea, sdr1);
	const uint32 pte1_pa = pte0_pa + 4u;
	const uint32 pte0 = 0x80000000u | (vsid << 7) |
	                    ((page_index >> 10) & 0x3fu);
	const uint32 pte1 = (pa_base & 0xfffff000u) | attributes;
	ns_test_data_mmu_store_be32(fixture->low_ram + pte0_pa, pte0);
	ns_test_data_mmu_store_be32(fixture->low_ram + pte1_pa, pte1);
	if (out_pte0_pa)
		*out_pte0_pa = pte0_pa;
	if (out_pte1_pa)
		*out_pte1_pa = pte1_pa;
}

static void ns_test_instruction_mmu_write_words(
	uint8 *base, uint32 address, const uint32 *words, size_t count)
{
	if (!base || !words)
		return;
	for (size_t i = 0; i < count; ++i)
		ns_test_data_mmu_store_be32(base + address + i * 4u, words[i]);
}

static void ns_test_instruction_mmu_write_direct_words(
	uint8 *test_ram, uint32 ea, const uint32 *words, size_t count)
{
	if (!test_ram || ea < RAMBase || count > UINT32_MAX / 4u ||
	    (uint64)(ea - RAMBase) + count * 4u > NS_TEST_RAM_SIZE)
		return;
	const uint32 offset = ea - RAMBase;
	for (size_t i = 0; i < count; ++i)
		ns_test_data_mmu_store_be32(test_ram + offset + i * 4u, words[i]);
}

static bool ns_test_instruction_mmu_setup(
	NsTestInstructionMmuFixture *fixture, sheepshaver_cpu *cpu,
	uint8 *test_ram, size_t test_ram_size)
{
	using namespace newsheep::nkdr::internal;
	if (!fixture || !fixture->requested || !cpu || !test_ram ||
	    test_ram_size != NS_TEST_RAM_SIZE || s_in_batch)
		return false;
#if REAL_ADDRESSING
	fprintf(stderr,
	        "[INSTRUCTION-MMU-TEST] REJECT scenario=%s requires disjoint "
	        "low/direct mappings\n", fixture->name);
	return false;
#else
	uint8 *low_host = Mac2HostAddr(0);
	fixture->low_ram = static_cast<uint8 *>(mmap(
		low_host, NS_TEST_INSTRUCTION_MMU_LOW_SIZE,
		PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0));
	if (fixture->low_ram == MAP_FAILED || fixture->low_ram != low_host) {
		fprintf(stderr,
		        "[INSTRUCTION-MMU-TEST] REJECT scenario=%s low-map host=%p "
		        "errno=%s\n", fixture->name, (void *)low_host, strerror(errno));
		fixture->low_ram = NULL;
		return false;
	}
#endif
	fixture->rom_ram = static_cast<uint8 *>(mmap(
		NULL, NS_TEST_INSTRUCTION_MMU_ROM_SIZE, PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
	if (fixture->rom_ram == MAP_FAILED) {
		fprintf(stderr,
		        "[INSTRUCTION-MMU-TEST] REJECT scenario=%s rom-map errno=%s\n",
		        fixture->name, strerror(errno));
		fixture->rom_ram = NULL;
		return false;
	}

	memset(fixture->low_ram, 0, NS_TEST_INSTRUCTION_MMU_LOW_SIZE);
	memset(fixture->rom_ram, 0, NS_TEST_INSTRUCTION_MMU_ROM_SIZE);
	if (fixture->scenario >= NS_TEST_INSTRUCTION_MMU_NATIVE_SCALAR &&
	    fixture->scenario <= NS_TEST_INSTRUCTION_MMU_NATIVE_FAULT) {
#if defined(__APPLE__) && defined(__aarch64__)
		/* This fixture must distinguish the private 68k view from ordinary
		 * NATMEM. A sparse anonymous reservation gives NATMEM_EMU its own bytes;
		 * sharing test_ram here would let a misrouted DirectEMU arm pass. */
		fixture->emu_ram = static_cast<uint8 *>(mmap(
			NULL, 0x11000000u, PROT_READ | PROT_WRITE,
			MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
		if (fixture->emu_ram == MAP_FAILED) {
			fixture->emu_ram = NULL;
			return false;
		}
		fixture->saved_emu_base = ns_m18_natmem_emu_base;
		ns_m18_natmem_emu_base = (uint64)(uintptr_t)fixture->emu_ram;
		if (fixture->scenario == NS_TEST_INSTRUCTION_MMU_ARENA_F20) {
			/* The direct arena page is fixture-owned. On this configured macOS
			 * backend vm_acquire_fixed uses Mach vm_allocate(fixed=0), which
			 * refuses an occupied page; do not substitute mmap(MAP_FIXED). */
			const mach_vm_size_t page_size = (mach_vm_size_t)getpagesize();
			uint8 *const arena_page = Mac2HostAddr(0x68061000u);
			if (!page_size || vm_acquire_fixed(arena_page, page_size) != 0) {
				fprintf(stderr,
				        "[INSTRUCTION-MMU-TEST] REJECT scenario=%s arena-page occupied-or-unavailable\n",
				        fixture->name);
				return false;
			}
			fixture->arena_code = arena_page + 0x474u;
			const uintptr_t emu_begin = (uintptr_t)fixture->emu_ram;
			const uintptr_t emu_end = emu_begin + 0x11000000u;
			const uintptr_t code_begin = (uintptr_t)fixture->arena_code;
			if (!(code_begin + 8u <= emu_begin || emu_end <= code_begin)) {
				fprintf(stderr,
				        "[INSTRUCTION-MMU-TEST] REJECT scenario=%s arena/emu overlap\n",
				        fixture->name);
				vm_release(arena_page, page_size);
				fixture->arena_code = NULL;
				return false;
			}
		}
		fixture->saved_shadow_flag = ns_m18_vm_shadow_active_flag;
		fixture->saved_shadow_geometry = ns_m18_vm_shadow_geometry;
		ns_m18_vm_shadow_geometry = {
			0x20000000u, 0x21000000u, 0x1000u, 0x21001000u
		};
		ns_m18_vm_shadow_active_flag = 1;
		for (unsigned i = 0; i < NS_VM_DATA_REALM_KINDS; ++i)
			ns_canonical_scalar_realm_counts[i] = 0;
#else
		fprintf(stderr, "[INSTRUCTION-MMU-TEST] REJECT native scalar requires A64 macOS\n");
		return false;
#endif
	}
	guest_data_mmu_live_reset_geometry();
	GuestDataMmuPhysicalGeometry geometry;
	geometry.ram[geometry.ram_count++] = GuestDataMmuPhysicalExtent(
		0, NS_TEST_INSTRUCTION_MMU_LOW_SIZE,
		reinterpret_cast<uintptr_t>(fixture->low_ram));
	geometry.ram[geometry.ram_count++] = GuestDataMmuPhysicalExtent(
		RAMBase, (uint32)test_ram_size,
		reinterpret_cast<uintptr_t>(test_ram));
	geometry.rom = GuestDataMmuPhysicalExtent(
		NS_TEST_INSTRUCTION_MMU_ROM_BASE,
		NS_TEST_INSTRUCTION_MMU_ROM_SIZE,
		reinterpret_cast<uintptr_t>(fixture->rom_ram));
	if (!guest_data_mmu_live_register_geometry(geometry)) {
		fprintf(stderr,
		        "[INSTRUCTION-MMU-TEST] REJECT scenario=%s geometry\n",
		        fixture->name);
		return false;
	}
	fixture->geometry_registered = true;

	/* Exact v02.27 System-table ISI route. The helper makes the fourth prefix
	 * word reachable without inventing a different prefix: bl returns r11 with
	 * one of the real handler's tested cause bits set, so beq is not taken. */
	ns_test_data_mmu_store_be32(
		fixture->low_ram + NS_TEST_INSTRUCTION_MMU_TABLE + 0x10u,
		NS_TEST_INSTRUCTION_MMU_HANDLER);
	if (fixture->scenario >= NS_TEST_INSTRUCTION_MMU_NATIVE_SCALAR &&
	    fixture->scenario <= NS_TEST_INSTRUCTION_MMU_NATIVE_FAULT) {
		static const uint32 dsi_handler[] = {
			0x7c3042a6u, 0xbc410008u, 0x7d7142a6u, 0x90010000u,
			POWERPC_EXEC_RETURN
		};
		ns_test_data_mmu_store_be32(
			fixture->low_ram + NS_TEST_INSTRUCTION_MMU_TABLE + 0x0cu,
			NS_TEST_INSTRUCTION_MMU_DSI_HANDLER);
		ns_test_instruction_mmu_write_words(
			fixture->low_ram, NS_TEST_INSTRUCTION_MMU_DSI_HANDLER,
			dsi_handler, sizeof(dsi_handler) / sizeof(dsi_handler[0]));
	}
	static const uint32 handler_prefix[] = {
		0x48000401u, 0x75684020u, 0x418200a8u, 0x7d1042a6u
	};
	static const uint32 handler_helper[] = {
		0x3d604000u, /* lis r11,0x4000 */
		0x4e800020u  /* blr */
	};
	static const uint32 stop_tail[] = {
		0x81280100u, /* lwz r9,0x100(r8) */
		0x39290001u, /* addi r9,r9,1 */
		0x91280100u, /* stw r9,0x100(r8) */
		POWERPC_EXEC_RETURN
	};
	static const uint32 repair_tail[] = {
		0x81280100u, /* lwz r9,0x100(r8) */
		0x39290001u, /* addi r9,r9,1 */
		0x91280100u, /* stw r9,0x100(r8) */
		0x3d8000f0u, /* lis r12,0x00f0 */
		0x618c1104u, /* ori r12,r12,0x1104 */
		0x81ac0000u, /* lwz r13,0(r12) */
		0x61ad0002u, /* ori r13,r13,2 */
		0x91ac0000u, /* stw r13,0(r12) */
		0x7c3142a6u, /* mfspr r1,SPRG1 */
		0x4c000064u  /* rfi */
	};
	ns_test_instruction_mmu_write_words(
		fixture->low_ram, NS_TEST_INSTRUCTION_MMU_HANDLER,
		handler_prefix, sizeof(handler_prefix) / sizeof(handler_prefix[0]));
	ns_test_instruction_mmu_write_words(
		fixture->low_ram, NS_TEST_INSTRUCTION_MMU_HELPER,
		handler_helper, sizeof(handler_helper) / sizeof(handler_helper[0]));
	ns_test_instruction_mmu_write_words(
		fixture->low_ram,
		NS_TEST_INSTRUCTION_MMU_HANDLER + sizeof(handler_prefix),
		fixture->scenario == NS_TEST_INSTRUCTION_MMU_PROTECTION_RFI
			? repair_tail : stop_tail,
		fixture->scenario == NS_TEST_INSTRUCTION_MMU_PROTECTION_RFI
			? sizeof(repair_tail) / sizeof(repair_tail[0])
			: sizeof(stop_tail) / sizeof(stop_tail[0]));

	/* Poison both numeric namespaces first. Every scenario below publishes only
	 * the words its selected route may fetch. */
	static const uint32 poison_words[] = {
		NS_TEST_INSTRUCTION_MMU_POISON,
		NS_TEST_INSTRUCTION_MMU_POISON,
		NS_TEST_INSTRUCTION_MMU_POISON,
		NS_TEST_INSTRUCTION_MMU_POISON
	};
	ns_test_instruction_mmu_write_direct_words(
		test_ram, fixture->ea, poison_words,
		sizeof(poison_words) / sizeof(poison_words[0]));
	ns_test_instruction_mmu_write_words(
		fixture->low_ram, fixture->pa_a,
		poison_words, sizeof(poison_words) / sizeof(poison_words[0]));
	ns_test_instruction_mmu_write_words(
		fixture->low_ram, fixture->pa_b,
		poison_words, sizeof(poison_words) / sizeof(poison_words[0]));
	const uint32 ibat_ea_pa = NS_TEST_INSTRUCTION_MMU_IBAT_BASE |
		(fixture->ea & 0x1ffffu);
	ns_test_instruction_mmu_write_words(
		fixture->low_ram, ibat_ea_pa,
		poison_words, sizeof(poison_words) / sizeof(poison_words[0]));

	uint32 msr = 0x00000020u;
	/* NS_TEST_MMU_FOREIGN_SDR1=1 (protection-rfi only): the tested PTE lives in a
	 * foreign HTAB while the kernel identity stays at SDR1_A (see the data
	 * fixture's NS_TEST_MMU_FOREIGN_SDR1_VALUE). */
	const bool foreign_sdr1 = ns_test_mmu_foreign_sdr1_requested();
	uint32 sdr1 = foreign_sdr1 ? NS_TEST_MMU_FOREIGN_SDR1_VALUE
	                           : NS_TEST_INSTRUCTION_MMU_SDR1_A;
	uint32 sr = NS_TEST_INSTRUCTION_MMU_VSID_A;
	uint32 ibat0u = 0;
	uint32 ibat0l = 0;
	uint32 gpr3 = 0;
	uint32 gpr4 = 0;
	static const uint32 flat_program[] = {
		NS_TEST_INSTRUCTION_MMU_FLAT_MARKER, POWERPC_EXEC_RETURN
	};
	static const uint32 step_program[] = {
		NS_TEST_INSTRUCTION_MMU_STEP_MARKER, POWERPC_EXEC_RETURN
	};
	static const uint32 authority_state_program[] = {
		0x38a50001u, 0x7cc63a15u, 0x39080001u, 0xfc61102au, 0xfc83102au,
		0x10611000u,
		POWERPC_EXEC_RETURN
	};
	static const uint32 authority_stfd_program[] = {   /* see authority_stfd above */
		0x3c6041ffu, /* lis r3,0x41ff */
		0x6063b0abu, /* ori r3,r3,0xb0ab: hi word of Q1c's 340.27 s stamp */
		0x3c8075a0u, /* lis r4,0x75a0: its lo word */
		0x9061ff00u, /* stw r3,-0x100(r1) */
		0x9081ff04u, /* stw r4,-0xfc(r1) */
		0x7cc903a6u, /* mtctr r6: loop count, seeded from NS_TEST_AUTHORITY_STFD */
		0xc821ff00u, /* lfd f1,-0x100(r1): a stamp LOAD */
		0xd82101a0u, /* stfd f1,0x1a0(r1): a stamp STORE to the stack (#1937 r1+0x1a0) */
		0x38a001a8u, /* li r5,0x1a8 */
		0x7c212daeu, /* stfdx f1,r1,r5: the X-form */
		0x4200fff0u, /* bdnz -> lfd */
		POWERPC_EXEC_RETURN
	};
	static const uint32 ir_direct[] = {
		NS_TEST_INSTRUCTION_MMU_MTMSR_R3, NS_TEST_INSTRUCTION_MMU_POISON,
		NS_TEST_INSTRUCTION_MMU_POISON
	};
	static const uint32 change_sr_a[] = {
		NS_TEST_INSTRUCTION_MMU_MTSR1_R3, NS_TEST_INSTRUCTION_MMU_POISON,
		NS_TEST_INSTRUCTION_MMU_POISON
	};
	static const uint32 change_sdr1_a[] = {
		NS_TEST_INSTRUCTION_MMU_MTSDR1_R3, NS_TEST_INSTRUCTION_MMU_POISON,
		NS_TEST_INSTRUCTION_MMU_POISON
	};
	static const uint32 change_ibat_a[] = {
		NS_TEST_INSTRUCTION_MMU_MTIBAT0U_R3, NS_TEST_INSTRUCTION_MMU_POISON,
		NS_TEST_INSTRUCTION_MMU_POISON
	};
	static const uint32 change_pte_a[] = {
		NS_TEST_INSTRUCTION_MMU_STW_R4_R3, NS_TEST_INSTRUCTION_MMU_POISON,
		NS_TEST_INSTRUCTION_MMU_POISON
	};
	static const uint32 no_speculative_a[] = {
		NS_TEST_INSTRUCTION_MMU_STEP_MARKER,
		NS_TEST_INSTRUCTION_MMU_MTSR1_R3,
		NS_TEST_INSTRUCTION_MMU_POISON
	};
	static const uint32 page_prefix_a[] = {
		NS_TEST_INSTRUCTION_MMU_STEP_MARKER,
		NS_TEST_INSTRUCTION_MMU_STEP_R6
	};

	switch (fixture->scenario) {
	case NS_TEST_INSTRUCTION_MMU_GATE_OFF:
		ns_test_instruction_mmu_write_direct_words(
			test_ram, fixture->ea, flat_program,
			sizeof(flat_program) / sizeof(flat_program[0]));
		ns_test_instruction_mmu_install_pte(
			fixture, NS_TEST_INSTRUCTION_MMU_VSID_A, sdr1,
			NS_TEST_INSTRUCTION_MMU_PA_A_BASE, 2u,
			&fixture->pte_a0, &fixture->pte_a1);
		ns_test_instruction_mmu_write_words(
			fixture->low_ram, NS_TEST_INSTRUCTION_MMU_PA_A,
			step_program, sizeof(step_program) / sizeof(step_program[0]));
		break;
	case NS_TEST_INSTRUCTION_MMU_SUCCESS:
	case NS_TEST_INSTRUCTION_MMU_AUTHORITY_DISPATCH:
		ns_test_instruction_mmu_install_pte(
			fixture, NS_TEST_INSTRUCTION_MMU_VSID_A, sdr1,
			NS_TEST_INSTRUCTION_MMU_PA_A_BASE, 2u,
			&fixture->pte_a0, &fixture->pte_a1);
        if (fixture->scenario == NS_TEST_INSTRUCTION_MMU_AUTHORITY_DISPATCH &&
            getenv("NS_TEST_LOADER_READ_NATIVE") && !strcmp(getenv("NS_TEST_LOADER_READ_NATIVE"),"1")) {
            // Asset-free canonical barrier fixture: exact declared source and
            // synthetic CPU state only. No ROM, payload, or runtime admission.
            const uint32 program[]={0x38630001u,0x7063ffffu,0xfc201090u,0x38830002u,0xfc600850u,POWERPC_EXEC_RETURN};
            ns_test_instruction_mmu_write_words(fixture->low_ram,NS_TEST_INSTRUCTION_MMU_PA_A,program,6);
            msr |= 0x2000u; // This fixture owns FP-enabled synthetic execution.
        } else if (fixture->scenario == NS_TEST_INSTRUCTION_MMU_AUTHORITY_DISPATCH &&
            getenv("NS_TEST_COPY_CALL_HOOK") && !strcmp(getenv("NS_TEST_COPY_CALL_HOOK"),"1")) {
            const uint32 program[]={0x2c850080u,0x4d820020u,0x4e800020u,POWERPC_EXEC_RETURN};
            ns_test_instruction_mmu_write_words(fixture->low_ram,NS_TEST_INSTRUCTION_MMU_PA_A,program,4);
        } else if (fixture->scenario == NS_TEST_INSTRUCTION_MMU_AUTHORITY_DISPATCH &&
		    getenv("NS_TEST_AUTHORITY_STATE"))
			ns_test_instruction_mmu_write_words(
				fixture->low_ram, NS_TEST_INSTRUCTION_MMU_PA_A,
				authority_state_program,
				sizeof(authority_state_program) /
					sizeof(authority_state_program[0]));
		else if (fixture->scenario == NS_TEST_INSTRUCTION_MMU_AUTHORITY_DISPATCH &&
		         getenv("NS_TEST_AUTHORITY_STFD"))
			ns_test_instruction_mmu_write_words(
				fixture->low_ram, NS_TEST_INSTRUCTION_MMU_PA_A,
				authority_stfd_program,
				sizeof(authority_stfd_program) /
					sizeof(authority_stfd_program[0]));
		else
			ns_test_instruction_mmu_write_words(
				fixture->low_ram, NS_TEST_INSTRUCTION_MMU_PA_A,
				step_program,
				sizeof(step_program) / sizeof(step_program[0]));
		break;
	case NS_TEST_INSTRUCTION_MMU_MISS:
		break;
	case NS_TEST_INSTRUCTION_MMU_PROTECTION:
	case NS_TEST_INSTRUCTION_MMU_PROTECTION_RFI:
		sr |= 0x40000000u;
		ns_test_instruction_mmu_install_pte(
			fixture, NS_TEST_INSTRUCTION_MMU_VSID_A, sdr1,
			NS_TEST_INSTRUCTION_MMU_PA_A_BASE, 0u,
			&fixture->pte_a0, &fixture->pte_a1);
		if (strcmp(fixture->name, "le-protection-rfi") == 0) {
			/* Same logical step program and BE repair handler. Reversing
			 * the pair makes an unmunged retry exit before incrementing r5. */
			msr |= 1u;
			const uint32 le_step[] = { POWERPC_EXEC_RETURN, NS_TEST_INSTRUCTION_MMU_STEP_MARKER };
			ns_test_instruction_mmu_write_words(
				fixture->low_ram, NS_TEST_INSTRUCTION_MMU_PA_A, le_step, 2);
		} else if (fixture->scenario == NS_TEST_INSTRUCTION_MMU_PROTECTION_RFI)
			ns_test_instruction_mmu_write_words(
				fixture->low_ram, NS_TEST_INSTRUCTION_MMU_PA_A,
				step_program, sizeof(step_program) / sizeof(step_program[0]));
		if (foreign_sdr1) {
			/* repair_tail words 3/4 (lis/ori r12) name the stock PTE1 at
			 * 0x00f01104; repair the PTE the fault really went through. */
			const uint32 repair_pte[] = {
				ppc_encode::lis(12, fixture->pte_a1 >> 16),
				ppc_encode::ori(12, 12, fixture->pte_a1 & 0xffffu)
			};
			ns_test_instruction_mmu_write_words(
				fixture->low_ram,
				NS_TEST_INSTRUCTION_MMU_HANDLER + sizeof(handler_prefix) + 12u,
				repair_pte, 2);
		}
		break;
	case NS_TEST_INSTRUCTION_MMU_NO_EXECUTE:
		sr |= 0x10000000u;
		break;
	case NS_TEST_INSTRUCTION_MMU_GUARDED:
		ns_test_instruction_mmu_install_pte(
			fixture, NS_TEST_INSTRUCTION_MMU_VSID_A, sdr1,
			NS_TEST_INSTRUCTION_MMU_PA_A_BASE, 0x0au,
			&fixture->pte_a0, &fixture->pte_a1);
		break;
	case NS_TEST_INSTRUCTION_MMU_CHANGE_IR:
		msr = 0;
		gpr3 = 0x20u;
		ns_test_instruction_mmu_write_direct_words(
			test_ram, fixture->ea, ir_direct,
			sizeof(ir_direct) / sizeof(ir_direct[0]));
		ns_test_instruction_mmu_install_pte(
			fixture, NS_TEST_INSTRUCTION_MMU_VSID_A, sdr1,
			NS_TEST_INSTRUCTION_MMU_PA_A_BASE, 2u,
			&fixture->pte_a0, &fixture->pte_a1);
		ns_test_data_mmu_store_be32(
			fixture->low_ram + NS_TEST_INSTRUCTION_MMU_PA_A + 4u,
			NS_TEST_INSTRUCTION_MMU_STEP_MARKER);
		ns_test_data_mmu_store_be32(
			fixture->low_ram + NS_TEST_INSTRUCTION_MMU_PA_A + 8u,
			POWERPC_EXEC_RETURN);
		break;
	case NS_TEST_INSTRUCTION_MMU_CHANGE_SR:
		gpr3 = NS_TEST_INSTRUCTION_MMU_VSID_B;
		ns_test_instruction_mmu_install_pte(
			fixture, NS_TEST_INSTRUCTION_MMU_VSID_A, sdr1,
			NS_TEST_INSTRUCTION_MMU_PA_A_BASE, 2u,
			&fixture->pte_a0, &fixture->pte_a1);
		ns_test_instruction_mmu_install_pte(
			fixture, NS_TEST_INSTRUCTION_MMU_VSID_B, sdr1,
			NS_TEST_INSTRUCTION_MMU_PA_B_BASE, 2u,
			&fixture->pte_b0, &fixture->pte_b1);
		ns_test_instruction_mmu_write_words(
			fixture->low_ram, NS_TEST_INSTRUCTION_MMU_PA_A,
			change_sr_a, sizeof(change_sr_a) / sizeof(change_sr_a[0]));
		ns_test_data_mmu_store_be32(
			fixture->low_ram + NS_TEST_INSTRUCTION_MMU_PA_B + 4u,
			NS_TEST_INSTRUCTION_MMU_STEP_MARKER);
		ns_test_data_mmu_store_be32(
			fixture->low_ram + NS_TEST_INSTRUCTION_MMU_PA_B + 8u,
			POWERPC_EXEC_RETURN);
		break;
	case NS_TEST_INSTRUCTION_MMU_CHANGE_SDR1:
		gpr3 = NS_TEST_INSTRUCTION_MMU_SDR1_B;
		ns_test_instruction_mmu_install_pte(
			fixture, NS_TEST_INSTRUCTION_MMU_VSID_A,
			NS_TEST_INSTRUCTION_MMU_SDR1_A,
			NS_TEST_INSTRUCTION_MMU_PA_A_BASE, 2u,
			&fixture->pte_a0, &fixture->pte_a1);
		ns_test_instruction_mmu_install_pte(
			fixture, NS_TEST_INSTRUCTION_MMU_VSID_A,
			NS_TEST_INSTRUCTION_MMU_SDR1_B,
			NS_TEST_INSTRUCTION_MMU_PA_B_BASE, 2u,
			&fixture->pte_b0, &fixture->pte_b1);
		ns_test_instruction_mmu_write_words(
			fixture->low_ram, NS_TEST_INSTRUCTION_MMU_PA_A,
			change_sdr1_a,
			sizeof(change_sdr1_a) / sizeof(change_sdr1_a[0]));
		ns_test_data_mmu_store_be32(
			fixture->low_ram + NS_TEST_INSTRUCTION_MMU_PA_B + 4u,
			NS_TEST_INSTRUCTION_MMU_STEP_MARKER);
		ns_test_data_mmu_store_be32(
			fixture->low_ram + NS_TEST_INSTRUCTION_MMU_PA_B + 8u,
			POWERPC_EXEC_RETURN);
		break;
	case NS_TEST_INSTRUCTION_MMU_CHANGE_IBAT:
		gpr3 = 0x10000002u;
		ibat0l = NS_TEST_INSTRUCTION_MMU_IBAT_BASE | 2u;
		ns_test_instruction_mmu_install_pte(
			fixture, NS_TEST_INSTRUCTION_MMU_VSID_A, sdr1,
			NS_TEST_INSTRUCTION_MMU_PA_A_BASE, 2u,
			&fixture->pte_a0, &fixture->pte_a1);
		ns_test_instruction_mmu_write_words(
			fixture->low_ram, NS_TEST_INSTRUCTION_MMU_PA_A,
			change_ibat_a,
			sizeof(change_ibat_a) / sizeof(change_ibat_a[0]));
		ns_test_data_mmu_store_be32(
			fixture->low_ram + ibat_ea_pa + 4u,
			NS_TEST_INSTRUCTION_MMU_STEP_MARKER);
		ns_test_data_mmu_store_be32(
			fixture->low_ram + ibat_ea_pa + 8u,
			POWERPC_EXEC_RETURN);
		break;
	case NS_TEST_INSTRUCTION_MMU_CHANGE_PTE:
		ns_test_instruction_mmu_install_pte(
			fixture, NS_TEST_INSTRUCTION_MMU_VSID_A, sdr1,
			NS_TEST_INSTRUCTION_MMU_PA_A_BASE, 2u,
			&fixture->pte_a0, &fixture->pte_a1);
		gpr3 = fixture->pte_a1;
		gpr4 = NS_TEST_INSTRUCTION_MMU_PA_B_BASE | 2u;
		ns_test_instruction_mmu_write_words(
			fixture->low_ram, NS_TEST_INSTRUCTION_MMU_PA_A,
			change_pte_a, sizeof(change_pte_a) / sizeof(change_pte_a[0]));
		ns_test_data_mmu_store_be32(
			fixture->low_ram + NS_TEST_INSTRUCTION_MMU_PA_B + 4u,
			NS_TEST_INSTRUCTION_MMU_STEP_MARKER);
		ns_test_data_mmu_store_be32(
			fixture->low_ram + NS_TEST_INSTRUCTION_MMU_PA_B + 8u,
			POWERPC_EXEC_RETURN);
		break;
	case NS_TEST_INSTRUCTION_MMU_NO_SPECULATIVE_TAIL:
		gpr3 = NS_TEST_INSTRUCTION_MMU_VSID_A | 0x10000000u;
		ns_test_instruction_mmu_install_pte(
			fixture, NS_TEST_INSTRUCTION_MMU_VSID_A, sdr1,
			NS_TEST_INSTRUCTION_MMU_PA_A_BASE, 2u,
			&fixture->pte_a0, &fixture->pte_a1);
		ns_test_instruction_mmu_write_words(
			fixture->low_ram, NS_TEST_INSTRUCTION_MMU_PA_A,
			no_speculative_a,
			sizeof(no_speculative_a) / sizeof(no_speculative_a[0]));
		break;
	case NS_TEST_INSTRUCTION_MMU_PAGE_PREFIX_PROTECTION:
		/* Entry is the last two words of one page. Only the current entry fetch
		 * may set this PTE's R bit. The distinct next-page PP=0 PTE remains R=0
		 * throughout speculative compile probing; once PC reaches the boundary,
		 * the ordinary current-PC transaction sets R and prepares the ISI. */
		sr |= 0x40000000u;
		ns_test_instruction_mmu_install_pte_at(
			fixture, NS_TEST_INSTRUCTION_MMU_PAGE_PREFIX_EA,
			NS_TEST_INSTRUCTION_MMU_VSID_A, sdr1,
			NS_TEST_INSTRUCTION_MMU_PA_A_BASE, 2u,
			&fixture->pte_a0, &fixture->pte_a1);
		ns_test_instruction_mmu_install_pte_at(
			fixture, NS_TEST_INSTRUCTION_MMU_PAGE_BOUNDARY_EA,
			NS_TEST_INSTRUCTION_MMU_VSID_A, sdr1,
			NS_TEST_INSTRUCTION_MMU_PAGE_BOUNDARY_PA, 0u,
			&fixture->pte_boundary0, &fixture->pte_boundary1);
		ns_test_instruction_mmu_write_words(
			fixture->low_ram, NS_TEST_INSTRUCTION_MMU_PAGE_PREFIX_PA,
			page_prefix_a,
			sizeof(page_prefix_a) / sizeof(page_prefix_a[0]));
		ns_test_data_mmu_store_be32(
			fixture->low_ram + NS_TEST_INSTRUCTION_MMU_PAGE_BOUNDARY_PA,
			NS_TEST_INSTRUCTION_MMU_POISON_R7);
		break;
	case NS_TEST_INSTRUCTION_MMU_NATIVE_SCALAR: {
		msr = 0x30u;
		static const uint32 program[] = {
			0x80a00100u, 0x90830000u, 0xa9060000u, 0xa9270000u,
			POWERPC_EXEC_RETURN
		};
		ns_test_instruction_mmu_install_pte(
			fixture, NS_TEST_INSTRUCTION_MMU_VSID_A, sdr1,
			NS_TEST_INSTRUCTION_MMU_PA_A_BASE, 2u,
			&fixture->pte_a0, &fixture->pte_a1);
		ns_test_instruction_mmu_write_words(
			fixture->low_ram, NS_TEST_INSTRUCTION_MMU_PA_A,
			program, sizeof(program) / sizeof(program[0]));
		ns_test_instruction_mmu_install_pte_at(
			fixture, NS_TEST_INSTRUCTION_MMU_DATA_EA,
			NS_TEST_INSTRUCTION_MMU_VSID_A, sdr1,
			NS_TEST_INSTRUCTION_MMU_DATA_PA & 0xfffff000u, 2u,
			&fixture->pte_b0, &fixture->pte_b1);
		/* Leave the direct RAM operand absent from the hash table. PML's
		 * documented soft-miss compatibility result admits this already-backed
		 * identity aperture; this is compatibility coverage, not PTE evidence. */
		/* Asymmetric values make both host-view selection and BE conversion
		 * observable. The signed halfword additionally rejects lhz semantics. */
		ns_test_data_mmu_store_be32(fixture->emu_ram + 0x100u, 0x11223344u);
		ns_test_data_mmu_store_be32(
			fixture->low_ram + NS_TEST_INSTRUCTION_MMU_DATA_PA, 0x80f17a55u);
		fixture->low_ram[0x2fffu] = 0x81u;
		fixture->low_ram[0x3000u] = 0x23u;
		fixture->emu_ram[0x2fffu] = 0x44u;
		fixture->emu_ram[0x3000u] = 0x55u;
		gpr3 = RAMBase + 0x500u;
		gpr4 = 0xa1b2c3d4u;
		break;
	}
	case NS_TEST_INSTRUCTION_MMU_ARENA_F20: {
		/* #1277: declared, disjoint arena instruction and EMU-data views. */
		if (!fixture->arena_code || fixture->arena_code == fixture->emu_ram) return false;
		ns_test_data_mmu_store_be32(fixture->arena_code, 0x90910000u);
		ns_test_data_mmu_store_be32(fixture->arena_code + 4u, 0x4e800020u); /* blr */
		ns_test_data_mmu_store_be32(fixture->emu_ram + 0x0f20u, 0x11223344u);
		ns_test_data_mmu_store_be32(fixture->low_ram + 0x0f20u, 0x55667788u);
		ns_test_data_mmu_store_be32(fixture->emu_ram + 0x00478u, 0x99aabbccu);
		ns_test_data_mmu_store_be32(fixture->low_ram + 0x00478u, 0xddeeff00u);
		ns_test_data_mmu_store_be32(fixture->emu_ram + 0x03000u, 0x13579bdfu);
		ns_test_data_mmu_store_be32(fixture->low_ram + 0x03000u, 0x2468ace0u);
		msr = 0; gpr3 = 0; gpr4 = 0x5002d808u;
		break;
	}
	case NS_TEST_INSTRUCTION_MMU_NATIVE_MMIO: {
		static const uint32 program[] = { 0x80a30000u, POWERPC_EXEC_RETURN };
		msr = 0x30u;
		ns_test_instruction_mmu_install_pte(
			fixture, NS_TEST_INSTRUCTION_MMU_VSID_A, sdr1,
			NS_TEST_INSTRUCTION_MMU_PA_A_BASE, 2u,
			&fixture->pte_a0, &fixture->pte_a1);
		ns_test_instruction_mmu_write_words(fixture->low_ram,
			NS_TEST_INSTRUCTION_MMU_PA_A, program, 2);
		static const MMIODevice device = {
			"instruction-mmu-native", NULL,
			ns_test_instruction_mmu_mmio_read,
			ns_test_instruction_mmu_mmio_write, NULL
		};
		s_instruction_mmu_mmio_reads = 0;
		if (!MMIOBusRegister(0xe0001000u, 0x100u, MMIO_TRAPPED_SPARSE,
		                     &device))
			return false;
		MMIOBusActivate();
		gpr3 = 0xe0001000u;
		break;
	}
	case NS_TEST_INSTRUCTION_MMU_NATIVE_FAULT: {
		static const uint32 program[] = { 0x90860000u, POWERPC_EXEC_RETURN };
		msr = 0x30u;
		sr |= 0x40000000u;
		ns_test_instruction_mmu_install_pte(
			fixture, NS_TEST_INSTRUCTION_MMU_VSID_A, sdr1,
			NS_TEST_INSTRUCTION_MMU_PA_A_BASE, 2u,
			&fixture->pte_a0, &fixture->pte_a1);
		ns_test_instruction_mmu_write_words(fixture->low_ram,
			NS_TEST_INSTRUCTION_MMU_PA_A, program, 2);
		ns_test_instruction_mmu_install_pte_at(
			fixture, NS_TEST_INSTRUCTION_MMU_DATA_EA,
			NS_TEST_INSTRUCTION_MMU_VSID_A, sdr1,
			NS_TEST_INSTRUCTION_MMU_DATA_PA & 0xfffff000u, 0u,
			&fixture->pte_b0, &fixture->pte_b1);
		ns_test_data_mmu_store_be32(
			fixture->low_ram + NS_TEST_INSTRUCTION_MMU_DATA_PA, 0x13579bdfu);
		gpr4 = 0x2468ace0u;
		break;
	}
	case NS_TEST_INSTRUCTION_MMU_NONE:
		return false;
	}

    if (fixture->scenario==NS_TEST_INSTRUCTION_MMU_AUTHORITY_DISPATCH &&
        getenv("NS_TEST_LOADER_READ_NATIVE") && !strcmp(getenv("NS_TEST_LOADER_READ_NATIVE"),"1")) {
        cpu->set_register(powerpc_registers::GPR(24),any_register((uint32)0x500667a8));
        cpu->set_register(powerpc_registers::GPR(27),any_register((uint32)0x6008));
        cpu->set_register(powerpc_registers::GPR(29),any_register((uint32)0x680d0010));
        cpu->fpr(1)=1.25;cpu->fpr(2)=2.5;
    }
	cpu->configure_instruction_mmu_for_test(
		msr, sdr1, fixture->ea >> 28, sr,
		NS_TEST_INSTRUCTION_MMU_KDP, NS_TEST_INSTRUCTION_MMU_TABLE,
		ibat0u, ibat0l);
	if (foreign_sdr1)
		ns_test_mmu_seed_foreign_identity(NS_TEST_INSTRUCTION_MMU_SDR1_A,
		                                  NS_TEST_INSTRUCTION_MMU_KDP, sdr1, "instruction");
	if (foreign_sdr1 && ns_test_mmu_foreign_vectors_requested())
		ns_test_mmu_plant_foreign_vectors(fixture->low_ram, cpu, ns_guest_vec::kIsi,
		                                  fixture->pte_a1, "instruction");
	cpu->set_register(powerpc_registers::GPR(3), any_register(gpr3));
	cpu->set_register(powerpc_registers::GPR(4), any_register(gpr4));
    if(fixture->scenario==NS_TEST_INSTRUCTION_MMU_AUTHORITY_DISPATCH && getenv("NS_TEST_COPY_CALL_HOOK") && !strcmp(getenv("NS_TEST_COPY_CALL_HOOK"),"1"))
        cpu->set_register(powerpc_registers::LR,any_register(fixture->ea+12));
	if (fixture->scenario == NS_TEST_INSTRUCTION_MMU_AUTHORITY_DISPATCH &&
	    getenv("NS_TEST_AUTHORITY_STFD")) {
		/* The authority_stfd loop count (mtctr r6).  0 would make bdnz run 2^32 times. */
		unsigned long n = strtoul(getenv("NS_TEST_AUTHORITY_STFD"), NULL, 0);
		cpu->set_register(powerpc_registers::GPR(6), any_register((uint32)(n ? n : 1)));
	}
	if (fixture->scenario == NS_TEST_INSTRUCTION_MMU_ARENA_F20)
		cpu->set_register(powerpc_registers::GPR(17), any_register(0x00000f20u));
	if (fixture->scenario == NS_TEST_INSTRUCTION_MMU_NATIVE_SCALAR)
		cpu->set_register(powerpc_registers::GPR(6),
		                  any_register(NS_TEST_INSTRUCTION_MMU_DATA_EA));
	if (fixture->scenario == NS_TEST_INSTRUCTION_MMU_NATIVE_SCALAR)
		cpu->set_register(powerpc_registers::GPR(7), any_register(0x2fffu));
	if (fixture->scenario == NS_TEST_INSTRUCTION_MMU_NATIVE_FAULT)
		cpu->set_register(powerpc_registers::GPR(6),
		                  any_register(NS_TEST_INSTRUCTION_MMU_DATA_EA));

	pml_live_reset();
	pml_live_notify_sr(fixture->ea >> 28, sr);
	pml_live_notify_sdr1(sdr1);
	pml_live_notify_bat(528u, ibat0u);
	pml_live_notify_bat(529u, ibat0l);
	pml_live_notify_msr(msr);
	pml_set_phys_reader_flat(1);
	fixture->validated = true;
	return true;
}

static void ns_test_instruction_mmu_teardown(
	NsTestInstructionMmuFixture *fixture)
{
	using namespace newsheep::nkdr::internal;
	if (!fixture)
		return;
	guest_data_mmu_live_reset_geometry();
	fixture->geometry_registered = false;
	pml_live_reset();
	pml_set_phys_reader_flat(0);
	if (fixture->emu_ram) {
#if defined(__APPLE__) && defined(__aarch64__)
		ns_m18_vm_shadow_active_flag = fixture->saved_shadow_flag;
		ns_m18_vm_shadow_geometry = fixture->saved_shadow_geometry;
		ns_m18_natmem_emu_base = fixture->saved_emu_base;
		if (fixture->arena_code) {
			if (vm_release(fixture->arena_code - 0x474u, getpagesize()) != 0)
				fprintf(stderr,
				        "[INSTRUCTION-MMU-TEST] RESTORE-FAIL scenario=%s arena release\n",
				        fixture->name);
			fixture->arena_code = NULL;
		}
		munmap(fixture->emu_ram, 0x11000000u);
#endif
		fixture->emu_ram = NULL;
	}
	if (fixture->rom_ram) {
		munmap(fixture->rom_ram, NS_TEST_INSTRUCTION_MMU_ROM_SIZE);
		fixture->rom_ram = NULL;
	}
	if (fixture->low_ram) {
		munmap(fixture->low_ram, NS_TEST_INSTRUCTION_MMU_LOW_SIZE);
		fixture->low_ram = NULL;
	}
	fixture->validated = false;
}

static uint32 ns_test_instruction_mmu_load_or_zero(
	const NsTestInstructionMmuFixture &fixture, uint32 pa)
{
	return fixture.low_ram && pa <= NS_TEST_INSTRUCTION_MMU_LOW_SIZE - 4u
		? ns_test_data_mmu_load_be32(fixture.low_ram + pa) : 0;
}

static bool ns_test_instruction_mmu_write_sidecar(
	const NsTestInstructionMmuFixture &fixture, sheepshaver_cpu *cpu,
	uint8 *test_ram)
{
	const char *path = getenv("NS_TEST_INSTRUCTION_MMU_OUT");
	if (!(path && *path) || !cpu || !test_ram || !fixture.low_ram)
		return false;
	FILE *out = fopen(path, "w");
	if (!out) {
		fprintf(stderr,
		        "[INSTRUCTION-MMU-TEST] sidecar open failed: %s\n",
		        strerror(errno));
		return false;
	}
	const char *jit = getenv("NS_TEST_JIT");
	const bool jit_requested = jit && *jit && strcmp(jit, "0") != 0;
	const uint32 direct_offset = fixture.ea - RAMBase;
	const uint32 handler_count = ns_test_instruction_mmu_load_or_zero(
		fixture, NS_TEST_INSTRUCTION_MMU_KDP + 0x100u);
	const uint32 pte_a0 = ns_test_instruction_mmu_load_or_zero(
		fixture, fixture.pte_a0);
	const uint32 pte_a1 = ns_test_instruction_mmu_load_or_zero(
		fixture, fixture.pte_a1);
	const uint32 pte_b0 = ns_test_instruction_mmu_load_or_zero(
		fixture, fixture.pte_b0);
	const uint32 pte_b1 = ns_test_instruction_mmu_load_or_zero(
		fixture, fixture.pte_b1);
	const uint32 pte_boundary0 = ns_test_instruction_mmu_load_or_zero(
		fixture, fixture.pte_boundary0);
	const uint32 pte_boundary1 = ns_test_instruction_mmu_load_or_zero(
		fixture, fixture.pte_boundary1);
	uint64 realm[5] = {};
#if defined(__aarch64__)
	for (unsigned i = 0; i < 5; ++i)
		realm[i] = ns_canonical_scalar_realm_counts[i];
#endif
	const uint32 native_natmem = fixture.scenario == NS_TEST_INSTRUCTION_MMU_NATIVE_SCALAR
		? ns_test_data_mmu_load_be32(test_ram + 0x500u) : 0;
	const uint32 native_emu = fixture.emu_ram
		? ns_test_data_mmu_load_be32(fixture.emu_ram + 0x100u) : 0;
	const uint32 native_data_pa = fixture.scenario == NS_TEST_INSTRUCTION_MMU_NATIVE_SCALAR
		? pml_live_consult_ea(NS_TEST_INSTRUCTION_MMU_DATA_EA) : 0;
	const uint32 native_data_word = fixture.scenario == NS_TEST_INSTRUCTION_MMU_NATIVE_FAULT
		? ns_test_instruction_mmu_load_or_zero(
			fixture, NS_TEST_INSTRUCTION_MMU_DATA_PA) : 0;
	const newsheep::nkdr::internal::GuestInstructionJitLiveExecutionObservation
		&authority =
		fixture.authority_observation;
	fprintf(out,
	        "INSTRUCTION-MMU-RAW v=1 scenario=%s requested_engine=%s "
	        "scope_entered=%u scope_after=%u route_requested=%u "
	        "route_authorized=%u route_enabled=%u route_enabled_after=%u "
	        "romcompat_during=%u romcompat_after=%u "
	        "ea=%08x pa_a=%08x pa_b=%08x "
	        "direct0=%08x direct1=%08x physical_a0=%08x physical_a1=%08x "
	        "physical_b1=%08x physical_boundary0=%08x ibat1=%08x "
	        "pte_a0_pa=%08x pte_a1_pa=%08x pte_a0=%08x pte_a1=%08x "
	        "pte_b0_pa=%08x pte_b1_pa=%08x pte_b0=%08x pte_b1=%08x "
	        "pte_boundary0_pa=%08x pte_boundary1_pa=%08x "
	        "pte_boundary0=%08x pte_boundary1=%08x "
	        "handler_count=%08x gpr1=%08x gpr3=%08x gpr4=%08x gpr5=%08x "
	        "gpr6=%08x gpr7=%08x gpr8=%08x gpr9=%08x "
	        "pc=%08x lr=%08x msr=%08x sdr1=%08x sr1=%08x "
	        "ibat0u=%08x ibat0l=%08x srr0=%08x srr1=%08x "
	        "sprg0=%08x sprg1=%08x sprg2=%08x sprg3=%08x "
	        "realm_mmio=%llu realm_emu=%llu realm_natmem=%llu "
	        "realm_canonical=%llu realm_fatal=%llu native_emu=%08x "
	        "native_natmem=%08x native_data_pa=%08x native_data_word=%08x "
	        "mmio_reads=%u arena_emu_after=%08x arena_physical_after=%08x "
	        "arena_producer_executed=%u "
	        "physical_span_status=%u physical_span_current=%u "
	        "physical_span_read=%u physical_span_value=%08x "
	        "ordinary_dr0_physical_after=%08x ordinary_emu_after=%08x ordinary_test_ram_after=%08x native3000_physical_after=%08x s3_emu_after=%08x "
	        "s3_physical_after=%08x "
	        "authority_observed=%u authority_fresh_stage=%llu "
	        "authority_cache_stage=%llu authority_cache_revalidated=%llu "
	        "authority_bind=%llu authority_enter=%llu authority_emitted_enter=%llu "
	        "authority_leave=%llu authority_postblock=%llu authority_active_failures=%llu "
	        "authority_first_token=%llu authority_last_token=%llu "
	        "authority_first_record=%u authority_last_record=%u "
	        "authority_first_pc=%08x authority_last_pc=%08x "
	        "authority_first_failure=%u authority_code_size=%zu "
	        "authority_code_size_2=%zu authority_code_copy_ok=%u "
	        "authority_code_equal=%u authority_short_copy_refused=%u "
	        "authority_pair_first_on=%u authority_pair_second_off=%u\n",
	        fixture.name, jit_requested ? "jit" : "interp",
	        fixture.scope_entered ? 1u : 0u,
	        ns_opcode_test_v0227_instruction_mmu_scope_active() ? 1u : 0u,
	        fixture.route_requested_during ? 1u : 0u,
	        fixture.route_authorized_during ? 1u : 0u,
	        fixture.route_enabled_during ? 1u : 0u,
	        newsheep::nkdr::internal::guest_isi_live_route_enabled() ? 1u : 0u,
	        fixture.romcompat_during ? 1u : 0u,
	        RomCompatIsV0227() ? 1u : 0u,
	        fixture.ea, fixture.pa_a, fixture.pa_b,
	        ns_test_data_mmu_load_be32(test_ram + direct_offset),
	        ns_test_data_mmu_load_be32(test_ram + direct_offset + 4u),
	        ns_test_instruction_mmu_load_or_zero(
		        fixture, fixture.pa_a),
	        ns_test_instruction_mmu_load_or_zero(
		        fixture, fixture.pa_a + 4u),
	        ns_test_instruction_mmu_load_or_zero(
		        fixture, fixture.pa_b + 4u),
	        ns_test_instruction_mmu_load_or_zero(
		        fixture, NS_TEST_INSTRUCTION_MMU_PAGE_BOUNDARY_PA),
	        ns_test_instruction_mmu_load_or_zero(
		        fixture, (NS_TEST_INSTRUCTION_MMU_IBAT_BASE |
		                  (fixture.ea & 0x1ffffu)) + 4u),
	        fixture.pte_a0, fixture.pte_a1, pte_a0, pte_a1,
	        fixture.pte_b0, fixture.pte_b1, pte_b0, pte_b1,
	        fixture.pte_boundary0, fixture.pte_boundary1,
	        pte_boundary0, pte_boundary1,
	        handler_count,
	        (uint32)cpu->get_register(powerpc_registers::GPR(1)).i,
	        (uint32)cpu->get_register(powerpc_registers::GPR(3)).i,
	        (uint32)cpu->get_register(powerpc_registers::GPR(4)).i,
	        (uint32)cpu->get_register(powerpc_registers::GPR(5)).i,
	        (uint32)cpu->get_register(powerpc_registers::GPR(6)).i,
	        (uint32)cpu->get_register(powerpc_registers::GPR(7)).i,
	        (uint32)cpu->get_register(powerpc_registers::GPR(8)).i,
	        (uint32)cpu->get_register(powerpc_registers::GPR(9)).i,
	        cpu->ns_guest_pc_ppc(),
	        (uint32)cpu->get_register(powerpc_registers::LR).i,
	        cpu->test_msr(), cpu->test_sdr1(), cpu->test_sr(1),
	        cpu->test_bat(0), cpu->test_bat(1),
	        cpu->test_srr0(), cpu->test_srr1(),
	        cpu->test_sprg(0), cpu->test_sprg(1),
	        cpu->test_sprg(2), cpu->test_sprg(3),
	        (unsigned long long)realm[0], (unsigned long long)realm[1],
	        (unsigned long long)realm[2], (unsigned long long)realm[3],
	        (unsigned long long)realm[4], native_emu, native_natmem,
	        native_data_pa, native_data_word, s_instruction_mmu_mmio_reads,
	        fixture.arena_emu_after, fixture.arena_physical_after,
	        fixture.arena_producer_executed ? 1u : 0u,
	        fixture.arena_span_status, fixture.arena_span_current,
	        fixture.arena_span_read, fixture.arena_span_value,
	        fixture.ordinary_physical_after, fixture.ordinary_emu_after, fixture.ordinary_test_ram_after, fixture.native3000_physical_after, fixture.s3_emu_after,
	        fixture.s3_physical_after,
	        fixture.authority_observed ? 1u : 0u,
	        (unsigned long long)authority.fresh_stage_count,
	        (unsigned long long)authority.cache_stage_count,
	        (unsigned long long)authority.cache_revalidated_count,
	        (unsigned long long)authority.bind_count,
	        (unsigned long long)authority.enter_count,
	        (unsigned long long)authority.emitted_instruction_enter_count,
	        (unsigned long long)authority.leave_count,
	        (unsigned long long)authority.postblock_checks,
	        (unsigned long long)authority.active_failures,
	        (unsigned long long)authority.first_token,
	        (unsigned long long)authority.last_token,
	        authority.first_record_index, authority.last_record_index,
	        authority.first_pc, authority.last_pc,
	        (unsigned)authority.first_failure,
	        fixture.authority_code_size, fixture.authority_code_size_2,
	        fixture.authority_code_copy_ok ? 1u : 0u,
	        fixture.authority_code_equal ? 1u : 0u,
	        fixture.authority_short_copy_refused ? 1u : 0u,
	        fixture.authority_pair_first_on ? 1u : 0u,
	        fixture.authority_pair_second_off ? 1u : 0u);
	const bool ok = fclose(out) == 0;
	if (ok)
		fprintf(stderr,
		        "[INSTRUCTION-MMU-TEST] RAW scenario=%s requested_engine=%s "
		        "sidecar=%s\n", fixture.name,
		        jit_requested ? "jit" : "interp", path);
	return ok;
}

/* ---- Wave-2 W2-1: deliverability knobs (harness path ONLY; plan
 * docs/archive/2026-06/superpowers/plans/2026-06-11-wave2-interrupt-chain.md Task W2-1 +
 * rev 2 F1/F2/F11) ----
 *
 * All knobs default OFF; with none set this is one cached-int test per vector
 * and the legacy 353-vector table is byte-unaffected.
 *
 *  NS_TEST_DEC_PENDING=1  arm the DEC latch (dec_pending=1) before EACH vector
 *                         (re-armed per vector, so batch mode stays isolated).
 *                         The harness clock itself is already live (rev 2 F11:
 *                         VirtClockInitHost runs at main_unix's NS_TEST gate
 *                         before ns_run_opcode_test) — only the latch arm is
 *                         missing. Also maps guest lowmem (the F2 fix, below).
 *  NS_TEST_EXT_PENDING=1  assert the level-held EXT source (the W2-3 PIC-
 *                         output flag) — the EXT-branch analogue of
 *                         NS_TEST_DEC_PENDING (re-asserted per vector; the
 *                         hook never clears a level-held source). Also maps
 *                         the F2 lowmem page and configures the EXCSTAT
 *                         7th field (delivered_ext).
 *  NS_TEST_HOST_IRQ=1     (M7 Task A) arm the HOST once-per-assert-edge latch
 *                         before EACH vector (one assert edge per vector) —
 *                         the latch analogue of NS_TEST_EXT_PENDING. The hook
 *                         CONSUMES this source at delivery (unlike the
 *                         level-held PIC seam), so the EXCSTAT host-irq
 *                         counters pin the once-per-edge contract
 *                         (edges=1 consumed=1 pending=0 after one delivery).
 *                         Also maps the F2 lowmem page + the EXCSTAT fields.
 *  NS_TEST_MSR=0xHEX      initial MSR for the vector. Default (unset) is the
 *                         reset_supervisor_for_test value 0xf072 — byte-
 *                         compatible with all legacy vectors; the EE-edge
 *                         vectors start at 0x7072 (EE=0).
 *  NS_TEST_DSISR=0xHEX    seed DSISR for mfspr opcode tests only.
 *  NS_TEST_DAR=0xHEX      seed DAR for mfspr opcode tests only.
 *  NS_TEST_EXC_STUB=1     plant the capture stub at guest 0x1000C000
 *                         (re-planted per vector — the per-vector RAM memset
 *                         would otherwise erase it in batch mode):
 *                           mfmsr r20; mfspr r21,srr0; mfspr r22,srr1; blr
 *                         The REGDUMP has no MSR/SRR0/SRR1 — the stub captures
 *                         them into GPRs the REGDUMP does carry.
 *                  =2     (W2-4 step 0) the EXTENDED stub: two extra rows
 *                         mfspr r23,sprg1; mfspr r24,sprg2 before the blr —
 *                         makes the 2-SPR shim writes REGDUMP-pinnable (the
 *                         H8 published-DEC conformance vector). "1" plants
 *                         the original stub byte-identically.
 *  NS_TEST_EXC_STATS=1    print one EXCSTAT line (the exc= 6-tuple) after the
 *                         vector — the H4 deferral-telemetry observable.
 *                         Counters are cumulative per process (the exc lane
 *                         runs one process per vector, so absolute == delta).
 *  NS_EXC_ENTRY=...       applied HERE via the shared boot-parse helper
 *                         (rev 2 F1: the boot parse lives in init_emul_ppc,
 *                         which the harness gate exits main() before reaching
 *                         — without this the env var silently never parsed).
 *  NS_MACHINE=newworld    additionally resolves the machine profile here:
 *                         every link in the delivery chain (check_spcflags
 *                         hook, mtmsr/rfi EE edges, execute_syscall) is gated
 *                         on MachineProfileIsNewWorld(), whose resolver
 *                         MachineConfigInit() is boot-path-only. Prefs are
 *                         not initialized on the harness path; PrefsFindString
 *                         returns NULL and the NS_MACHINE env wins (precedence
 *                         rule 1). Unset => no call, no [MACHINE] stderr line,
 *                         legacy behavior untouched.
 *
 * F2 — the lowmem fix. DECISION: MAP a real zero page (not zero-substitute in
 * the hook). The delivery hook's two-phase run-mode sampling reads guest
 * [0x2810] (XLM_RUN_MODE) on a provisional DELIVER — exactly these vectors'
 * case, so the read is LIVE here — and the harness maps only test RAM at
 * 0x10000000. We mmap zero-filled guest [0x0, 0x4000) (host NATMEM_OFFSET+0;
 * fixed length 0x4000 so XLM_RUN_MODE 0x2810 / XLM_IRQ_NEST 0x2818 / Ticks
 * 0x16a are covered regardless of host page size). Rationale for mapping over
 * substitution: the hook's code path stays IDENTICAL to the boot path (zero =
 * MODE_68K = deliverable); a harness-only zero-substitute branch inside the
 * hook would un-test the very guest read W2-2/W2-3 depend on. The page also
 * keeps the legacy HandleInterrupt fall-through (deferral case) read-safe
 * (XLM_IRQ_NEST=0, run_mode=MODE_68K). REAL_ADDRESSING cannot map guest page
 * 0 (it is the host NULL page) — the knob refuses loudly there. */
/* ---- NS_TEST_GUEST_VECTORS=foreign|kernel|badstub|noslot (opcode harness, single mode;
 * jit-test/run-guest-vectors.sh): the foreign-realm physical vector lanes of
 * guest_vec_route.h without a guest.
 *   Low page: harness RAM starts at 0x10000000, so physical [0, 0x10000) is mapped here and
 *   admitted to the guest-vector reader (s_guest_vec_test_low_size). It holds the measured
 *   stub shapes (vpc15 M-A), assembled from mnemonics with the same ppc_encode words the
 *   checker expects: the full stub at 0x300/0x400/0x500/0x700/0x800/0x900/0xC00, the short
 *   stub at 0xF00/0xF20, and a 0x180 dispatcher whose first four words are the measured
 *   prefix and whose tail (fixture-only, F00/F20 slot 0x3c) leaves the vec_unavailable_nk.h
 *   contract: SPRG2 = interrupted LR, LR = handler, r1 = 0xf20, r2 restored.
 *   Foreign table at RAMBase+0x100000 (RAM, so the sc [SPRG3+0x30] reader admits it), one
 *   handler per vector at RAMBase+0x101000+0x80*i. Each handler records r1/LR at entry
 *   (r29/r28), SPRG1/SPRG2 (r27/r26), SRR0/SRR1 (r21/r22), its MSR (r23), DAR (r24), its
 *   vector (r25) and a delivery count (r20); restores LR and r1 from SPRG2/SPRG1 and rfi's
 *   to r30 (the program's continuation).
 *   Identity: kernel KDP RAMBase+0xdfe000, kernel SDR1 RAMBase+0xe0001f. foreign: SDR1
 *   0x00be0000 and SPRG0 RAMBase+0x102000 (both off the identity: Foreign realm). kernel:
 *   SDR1/SPRG0 the kernel's (Kernel realm). badstub: foreign, with the DEC and sc stubs' lwz
 *   word altered. noslot: foreign, with [SPRG3+0x24] and [SPRG3+0x30] = 0.
 * Not a boot, not Virtual PC's code, and not evidence about real G4 timing. */
static bool ns_test_guest_vectors_setup(sheepshaver_cpu *cpu, uint8 *test_ram,
                                        size_t test_ram_size)
{
	using namespace ns_guest_vec;
	const char *mode = getenv("NS_TEST_GUEST_VECTORS");
	const bool m_foreign = !strcmp(mode, "foreign"), m_kernel = !strcmp(mode, "kernel"),
	           m_bad = !strcmp(mode, "badstub"), m_noslot = !strcmp(mode, "noslot");
	if (s_in_batch || !(m_foreign || m_kernel || m_bad || m_noslot) ||
	    test_ram_size != NS_TEST_RAM_SIZE || RAMBase != 0x10000000u) {
		fprintf(stderr, "[EXC-GUEST-VEC] FIXTURE REJECT mode=%s (single mode; "
		        "foreign|kernel|badstub|noslot; harness RAM at 0x10000000)\n", mode);
		return false;
	}
#if REAL_ADDRESSING
	fprintf(stderr, "[EXC-GUEST-VEC] FIXTURE REJECT requires disjoint low/direct mappings\n");
	return false;
#else
	const uint32 low_size = 0x10000u;
	uint8 *low = static_cast<uint8 *>(mmap(Mac2HostAddr(0), low_size, PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0));
	if (low == MAP_FAILED || low != Mac2HostAddr(0)) {
		fprintf(stderr, "[EXC-GUEST-VEC] FIXTURE REJECT low-map errno=%s\n", strerror(errno));
		return false;
	}
	memset(low, 0, low_size);
	s_guest_vec_test_low_size = low_size;
	auto put = [](uint8 *at, uint32 w) { ns_test_data_mmu_store_be32(at, w); };
	static const uint32 full_vecs[] = { kDsi, kIsi, kExt, kAlign, kProgram, kFpUnavail, kDec, kSc };
	for (uint32 v : full_vecs)
		for (unsigned i = 0; i < kFullWords; ++i)
			put(low + v + 4u * i, i == 1 ? ppc_encode::b(0x20) : full_word(v, i));
	static const uint32 dispatch_vecs[] = { kPerfMon, kVecUnavail };
	for (uint32 v : dispatch_vecs)
		for (unsigned i = 0; i < kDispatchWords; ++i)
			put(low + v + 4u * i, dispatch_word(v, i));
	const uint32 dispatcher[] = {
		dispatcher_word(0), dispatcher_word(1), dispatcher_word(2), dispatcher_word(3),
		ppc_encode::lwz(1, 0x3c, 1),        /* fixture tail: r1 = [table+0x3c] */
		ppc_encode::mflr(2), ppc_encode::mtsprg(2, 2),   /* SPRG2 = interrupted LR */
		ppc_encode::mtlr(1),                /* LR = handler */
		ppc_encode::mfsprg(1, 3), ppc_encode::lwz(2, 0, 1),   /* restore r2 */
		ppc_encode::addi(1, 0, (int32_t)kVecUnavail),   /* r1 = vector offset */
		ppc_encode::blr()
	};
	for (unsigned i = 0; i < sizeof dispatcher / sizeof dispatcher[0]; ++i)
		put(low + kDispatcher + 4u * i, dispatcher[i]);
	if (m_bad)   /* Either stub loading the next slot must be refused before dispatch. */
		for (uint32 v : full_vecs)
			if (v == kDec || v == kSc)
				put(low + v + 24u, ppc_encode::lwz(1, (int32_t)slot_offset(v) + 4, 1));


	const uint32 table = RAMBase + 0x00100000u, handlers = RAMBase + 0x00101000u;
	static const uint32 all_vecs[] = { kDsi, kIsi, kExt, kAlign, kProgram, kFpUnavail, kDec, kSc,
	                                   kPerfMon, kVecUnavail };
	for (uint32 v : all_vecs) {
		const uint32 h = handlers + 0x80u * vec_index(v);
		if (!(v == kPerfMon))   /* F00 and F20 share slot 0x3c: F20's handler owns it */
			put(test_ram + (table - RAMBase) + slot_offset(v), (m_noslot && (v == kDec || v == kSc)) ? 0u : h);
		const uint32 words[] = {
			ppc_encode::mr(29, 1), ppc_encode::mflr(28),
			ppc_encode::mfsprg(27, 1), ppc_encode::mfsprg(26, 2),
			ppc_encode::mfspr(21, ppc_encode::SPR_SRR0), ppc_encode::mfspr(22, ppc_encode::SPR_SRR1),
			ppc_encode::mfmsr(23), ppc_encode::mfspr(24, ppc_encode::SPR_DAR),
			ppc_encode::addi(20, 20, 1), ppc_encode::addi(25, 0, (int32_t)v),
			ppc_encode::mtlr(26), ppc_encode::mr(1, 27),
			ppc_encode::mtspr(ppc_encode::SPR_SRR0, 30), ppc_encode::rfi()
		};
		for (unsigned i = 0; i < sizeof words / sizeof words[0]; ++i)
			put(test_ram + (h - RAMBase) + 4u * i, words[i]);
	}

	const uint32 kdp = RAMBase + 0x00dfe000u, kernel_sdr1 = RAMBase + 0x00e0001fu;
	const bool foreign = !m_kernel;
	const uint32 sdr1 = foreign ? 0x00be0000u : kernel_sdr1;
	const uint32 sprg0 = foreign ? RAMBase + 0x00102000u : kdp;
	NsNkKdpIdentity &id = ns_nk_kdp_identity_state();
	ns_nk_identity_seed(id, kdp, sdr1, sprg0, NS_NK_ID_SRC_FIXTURE);
	id.kernel_sdr1 = kernel_sdr1;
	ns_nk_publish_kernel(id);
	cpu->sdr1_reg() = sdr1;
	cpu->sprg_reg(0) = sprg0;
	cpu->sprg_reg(3) = table;
	/* S1a armed, as on the Coherent VM-on arm Virtual PC runs on: IR=0 code below
	 * 0x00c00000 (the vector page) runs uncached with a PHYSICAL fetch and never enters
	 * a PC-keyed cache or the JIT (whose harness ROM range would cover physical 0). */
	ns_s1_low_armed = 1u;
	fprintf(stderr, "[EXC-GUEST-VEC] FIXTURE mode=%s realm=%s sdr1=%08x sprg0=%08x sprg3=%08x "
	        "identity_kdp=%08x low=%08x\n", mode,
	        classify(sdr1, sprg0) == Realm::Foreign ? "foreign" : "kernel", sdr1, sprg0, table,
	        kdp, low_size);
	return true;
#endif
}

static int s_batch_msr_override_set = 0;
static uint32 s_batch_msr_override = 0;

static void ns_test_exc_knobs_apply(sheepshaver_cpu *cpu, uint8 *test_ram)
{
	static int parsed = 0;
	static int knob_dec_pending = 0;
	static int knob_ext_pending = 0;
	static int knob_host_irq = 0;	/* M7 Task A: the once-per-edge latch knob */
	static int knob_msr_set = 0;
	static uint32 knob_msr = 0;
	static uint32 knob_dsisr = 0;
	static uint32 knob_dar = 0;
	static int knob_stub = 0;
	static int knob_align_stub = 0;
	static int knob_tau_stub = 0;
	if (!parsed) {
		parsed = 1;
		const char *e;
		/* #323: NS_TEST_TAU_STUB=1 maps [0, 0x4000) and plants the thermal capture/clear
		 * handler at 0x01700 (IP=0); =2 maps [0xFFF00000, 0xFFF04000) and plants it at
		 * 0xFFF01700 (IP=1). Captures MSR->r20, SRR0->r21, SRR1->r22, THRM1(pre)->r23,
		 * clears THRM1:=0, THRM1(post)->r25, rfi. */
		e = getenv("NS_TEST_TAU_STUB");
		knob_tau_stub = (e && strcmp(e, "2") == 0) ? 2 :
		                ((e && e[0] && e[0] != '0') ? 1 : 0);
		if (knob_tau_stub) {
#if REAL_ADDRESSING
			fprintf(stderr, "NS_TEST_TAU_STUB: unsupported under REAL_ADDRESSING\n");
			knob_tau_stub = 0;
#else
			const uint32 stub_page = (knob_tau_stub == 2) ? 0xFFF00000u : 0u;
			uint8 *lm_host = Mac2HostAddr(stub_page);
			void *lm = mmap((void *)lm_host, 0x4000, PROT_READ | PROT_WRITE,
			                MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
			if (lm == MAP_FAILED || lm != (void *)lm_host) {
				fprintf(stderr, "NS_TEST_TAU_STUB: cannot map guest stub page 0x%08x: %s\n",
				        stub_page, strerror(errno));
				exit(1);
			}
			fprintf(stderr, "[EXC-TEST] thermal capture stub at physical 0x%08x\n",
			        stub_page + 0x1700u);
#endif
		}
		/* PPC-LE (docs/PPC-LE-MODE.md): NS_TEST_ALIGN_STUB=1 maps the zero lowmem page
		 * and plants a big-endian capture handler at the physical alignment vector
		 * 0x600 (IP=0): DAR->r20, DSISR->r21, SRR0->r22, SRR1->r23, MSR->r24, then
		 * SRR0+=4 and rfi, so the interrupted (little-endian) code resumes after the
		 * trapping instruction. Harness only. */
		e = getenv("NS_TEST_ALIGN_STUB");
		knob_align_stub = (e && e[0] && e[0] != '0') ? 1 : 0;
		if (knob_align_stub) {
#if REAL_ADDRESSING
			fprintf(stderr, "NS_TEST_ALIGN_STUB: unsupported under REAL_ADDRESSING\n");
			knob_align_stub = 0;
#else
			uint8 *lm_host = Mac2HostAddr(0);
			void *lm = mmap((void *)lm_host, 0x4000, PROT_READ | PROT_WRITE,
			                MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
			if (lm == MAP_FAILED || lm != (void *)lm_host) {
				fprintf(stderr, "NS_TEST_ALIGN_STUB: cannot map guest lowmem: %s\n",
				        strerror(errno));
				exit(1);
			}
			fprintf(stderr, "[EXC-TEST] alignment capture stub at physical 0x600\n");
#endif
		}
		e = getenv("NS_TEST_DEC_PENDING");
		knob_dec_pending = (e && e[0] && e[0] != '0') ? 1 : 0;
		/* W2-3: NS_TEST_EXT_PENDING=1 — assert the level-held EXT source (the
		 * PIC-output flag) directly at the seam the delivery hook samples.
		 * This is the harness-level EXT delivery exerciser: no PIC/SCC model
		 * runs here; the knob tests the hook's EXT branch + entry-point
		 * discrimination + the 2-SPR shim, exactly as NS_TEST_DEC_PENDING
		 * tests the DEC branch. Needs the same F2 lowmem page. */
		e = getenv("NS_TEST_EXT_PENDING");
		knob_ext_pending = (e && e[0] && e[0] != '0') ? 1 : 0;
		/* M7 Task A: NS_TEST_HOST_IRQ=1 — the host-latch analogue (one assert
		 * edge per vector; the hook consumes it at delivery). */
		e = getenv("NS_TEST_HOST_IRQ");
		knob_host_irq = (e && e[0] && e[0] != '0') ? 1 : 0;
		e = getenv("NS_TEST_MSR");
		if (e && e[0]) {
			knob_msr = (uint32)strtoul(e, NULL, 0);
			knob_msr_set = 1;
		}
		e = getenv("NS_TEST_DSISR");
		if (e && e[0])
			knob_dsisr = (uint32)strtoul(e, NULL, 0);
		e = getenv("NS_TEST_DAR");
		if (e && e[0])
			knob_dar = (uint32)strtoul(e, NULL, 0);
		e = getenv("NS_TEST_EXC_STUB");
		/* W2-4 step 0: "2" plants the EXTENDED stub (adds mfspr r23,sprg1 /
		 * mfspr r24,sprg2) so the 2-SPR shim rows land in REGDUMP-visible
		 * GPRs — the H8 conformance observable. "1" stays byte-identical. */
		knob_stub = (e && e[0] && e[0] != '0') ? (e[0] == '2' ? 2 : 1) : 0;
		/* F1: harness-side entry-table setup via the shared parse. */
		exc_entry_table_apply_env_override();
		/* M7 Task C pre-flip item 1 (W2-4 step-0 review P2), the gate-site
		 * half of the guard: NS_NW_DEC_PUBLISHED selects the 2-SPR shim
		 * shape, and on the harness path NO ROM is mapped — gate-on without
		 * an NS_EXC_ENTRY override aims deliveries at the unmapped
		 * entry-table default. run-exc.sh pins the gate per lane and aborts
		 * on mis-wiring; warn loudly here for ad-hoc NS_TEST_HEX runs. */
		/* Profile resolution -- MUST PRECEDE the first frontier-gate read below.
		 * exc_dec_published_enabled() memoises MachineFrontierGate() in a
		 * function-static on first call, and since 331f79c33 (#929, "resolve
		 * immutable configuration") MachineFrontierGate() answers from the
		 * pre-resolved g_config bits instead of consulting the environment at
		 * read time. Before MachineConfigInit() that struct is still the
		 * file-scope paravirtual default with graduated_gate_bits == 0, so a
		 * read here froze NS_NW_DEC_PUBLISHED to false FOR THE WHOLE PROCESS --
		 * silently, because the memo hides it from every later caller.
		 *
		 * What that cost: the DEC delivery hook then took the legacy KDP shim
		 * even with the gate on, so H8 delivered (BARE) with SPRG1/SPRG2 never
		 * written, and with NS_EXC_BARE=0 the shim's first WriteMacInt32 to
		 * KERNEL_DATA_BASE+4 hit unmapped guest memory -- a SIGSEGV with no
		 * diagnostic, read for months as an exception-contract failure. The
		 * boot path was never affected: main_unix.cpp initialises the config
		 * long before init_emul_ppc. This is the harness path only.
		 *
		 * ns_test_data_mmu_fixture's native-cache case already carries this
		 * rule ("Resolve gates before their first-use caches can freeze the
		 * uninitialized OFF state"); it simply was never applied here. #1233. */
		e = getenv("NS_MACHINE");
		if (e && e[0])
			MachineConfigInit();
		if (exc_dec_published_enabled() && !getenv("NS_EXC_ENTRY"))
			fprintf(stderr, "[EXC-TEST] WARNING: NS_NW_DEC_PUBLISHED is ON with no "
			        "NS_EXC_ENTRY override - DEC deliveries aim the 2-SPR shim at "
			        "entry 0x%08x, which is NOT mapped on the harness path "
			        "(expect an unmapped-entry crash)\n",
			        g_exc_entry_table.interrupt_entry);
		if (knob_dec_pending || knob_ext_pending || knob_host_irq) {
#if REAL_ADDRESSING
			fprintf(stderr, "NS_TEST_DEC_PENDING/NS_TEST_EXT_PENDING: unsupported "
			        "under REAL_ADDRESSING (guest lowmem page 0 is the host NULL "
			        "page) — knobs ignored\n");
			knob_dec_pending = 0;
			knob_ext_pending = 0;
			knob_host_irq = 0;
#else
			uint8 *lm_host = Mac2HostAddr(0);
			void *lm = mmap((void *)lm_host, 0x4000, PROT_READ | PROT_WRITE,
			                MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
			if (lm == MAP_FAILED || lm != (void *)lm_host) {
				fprintf(stderr, "NS_TEST_DEC_PENDING: cannot map guest lowmem page "
				        "at %p: %s\n", (void *)lm_host, strerror(errno));
				exit(1);
			}
			fprintf(stderr, "[EXC-TEST] guest lowmem [0x0,0x4000) mapped zero (F2); "
			        "%s armed per vector%s%s%s\n",
			        knob_dec_pending && knob_ext_pending ? "DEC latch + EXT level"
			        : knob_ext_pending ? "EXT level"
			        : knob_dec_pending ? "DEC latch" : "host-irq latch",
			        knob_host_irq && (knob_dec_pending || knob_ext_pending)
			            ? " + host-irq latch" : "",
			        knob_msr_set ? "; NS_TEST_MSR set" : "",
			        knob_stub ? "; capture stub at 0x1000C000" : "");
#endif
		}
	}
	/* Per-vector application (batch mode re-arms/replants every vector). */
	if (knob_dec_pending) {
		/* The latch word is cross-thread atomic on the boot path; the harness
		 * is single-threaded, but use the module's idiom anyway. */
		__atomic_store_n(&g_virt_clock.dec_pending, 1u, __ATOMIC_RELEASE);
	}
	if (knob_ext_pending) {
		/* Level-held: assert (and re-assert per vector); the hook never clears
		 * it — process teardown is the deassert. Configure first so the
		 * EXCSTAT line carries the 7th field. */
		SheepExcExtConfigure();
		SheepExcExtSetPending(1);
	}
	if (knob_host_irq) {
		/* M7 Task A: one assert edge per vector. The hook CONSUMES this latch
		 * at delivery (once-per-edge) — the EXCSTAT host-irq counters are the
		 * observable (edges=1 consumed=1 pending=0 after one delivery). */
		SheepExcHostIrqConfigure();
		SheepExcHostIrqAssert();
	}
	if (knob_tau_stub) {
		using namespace ppc_encode;
		static const uint32 tau_stub[] = {
			mfmsr(20),
			mfspr(21, SPR_SRR0),
			mfsrr1(22),
			mfspr(23, 1020), /* THRM1 before clear */
			addi(24, 0, 0),  /* li r24, 0 */
			mtspr(1020, 24), /* clear THRM1[V/TIE/TIV/TIN] */
			mfspr(25, 1020), /* THRM1 after clear */
			rfi()
		};
		uint8 *p = Mac2HostAddr(((knob_tau_stub == 2) ? 0xFFF00000u : 0u) + 0x1700u);
		for (size_t i = 0; i < sizeof(tau_stub) / sizeof(tau_stub[0]); i++) {
			const uint32 w = tau_stub[i];
			p[4*i + 0] = (w >> 24) & 0xFF;
			p[4*i + 1] = (w >> 16) & 0xFF;
			p[4*i + 2] = (w >> 8)  & 0xFF;
			p[4*i + 3] =  w        & 0xFF;
		}
	}
	if (knob_align_stub) {
		using namespace ppc_encode;
		static const uint32 align_stub[] = {
			mfspr(20, 19), /* DAR */
			mfspr(21, 18), /* DSISR */
			mfspr(22, SPR_SRR0),
			mfsrr1(23),
			mfmsr(24),
			addi(25, 22, 4),
			mtspr(SPR_SRR0, 25),
			rfi()
		};
		uint8 *p = Mac2HostAddr(0x600);
		for (size_t i = 0; i < sizeof(align_stub) / sizeof(align_stub[0]); i++) {
			const uint32 w = align_stub[i];
			p[4*i + 0] = (w >> 24) & 0xFF;
			p[4*i + 1] = (w >> 16) & 0xFF;
			p[4*i + 2] = (w >> 8)  & 0xFF;
			p[4*i + 3] =  w        & 0xFF;
		}
	}
	if (s_batch_msr_override_set)
		cpu->set_msr_for_test(s_batch_msr_override);
	else if (knob_msr_set)
		cpu->set_msr_for_test(knob_msr);
	cpu->set_fault_registers_for_test(knob_dsisr, knob_dar);
	if (knob_stub) {
		/* NS_TEST_EXC_STUB=1: the W2-1 capture stub, byte-identical to the
		 * original. =2 (W2-4 step 0): the extended stub — the two extra mfspr
		 * rows capture SPRG1/SPRG2 into r23/r24, making the 2-SPR shim writes
		 * (SPRG1:=caller r1, SPRG2:=caller LR) REGDUMP-pinnable (H8). */
		static const uint32 stub[] = {
			0x7E8000A6,	/* mfmsr r20      */
			0x7EBA02A6,	/* mfspr r21,srr0 */
			0x7EDB02A6,	/* mfspr r22,srr1 */
			0x7EF142A6,	/* mfspr r23,sprg1  (stub=2 only) */
			0x7F1242A6,	/* mfspr r24,sprg2  (stub=2 only) */
			0x4E800020,	/* blr            */
		};
		uint8 *p = test_ram + 0xC000;
		size_t n = sizeof(stub) / sizeof(stub[0]);
		size_t i_blr = n - 1;
		for (size_t i = 0; i < n; i++) {
			uint32 w = stub[i];
			if (knob_stub == 1) {
				if (i == 3) w = stub[i_blr];	/* short stub: blr right after srr1 */
				else if (i > 3) w = 0;			/* clear the tail (batch replant) */
			}
			p[4*i + 0] = (w >> 24) & 0xFF;
			p[4*i + 1] = (w >> 16) & 0xFF;
			p[4*i + 2] = (w >> 8)  & 0xFF;
			p[4*i + 3] =  w        & 0xFF;
		}
	}
}

/* W2-1 H4 observable: the exc= 6-tuple as one greppable line. Cached gate —
 * zero output (and zero cost beyond one int test) when the knob is unset. */
static bool ns_test_exc_stats_enabled()
{
	static int cached = -1;
	if (cached < 0) {
		const char *e = getenv("NS_TEST_EXC_STATS");
		cached = (e && e[0] && e[0] != '0') ? 1 : 0;
	}
	return cached != 0;
}

/* Tear down whatever the batch session allocated. Called once after the batch
 * loop finishes. No-op outside batch mode. */
static void ns_test_session_end(void)
{
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	if (s_session_jit_inited || ppc_jit_aarch64_is_inited()) {
		ppc_jit_aarch64_exit();
		s_session_jit_inited = false;
	}
#endif
	if (s_session_cpu) { ns_cpu_retire_and_delete(s_session_cpu); s_session_cpu = NULL; ns_cpu_clear_plain_for_test(); }
	if (s_session_ram) { munmap(s_session_ram, NS_TEST_RAM_SIZE); s_session_ram = NULL; }
}

#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
static bool ns_test_jit_chrp_chain_entry(sheepshaver_cpu *cpu,
	uint8 *test_ram,size_t test_ram_size)
{
	const uint32 target=RAMBase+0x2000u;
	if(0x2008u>test_ram_size)return false;
	const uint32 source=target-0x1000u;
	auto put=[test_ram](uint32 off,uint32 word){uint8 *p=test_ram+off;
		p[0]=word>>24;p[1]=word>>16;p[2]=word>>8;p[3]=word;};
	put(target-RAMBase,0x4e800020u); /* blr */
	put(source-RAMBase,0x48000000u|((target-source)&0x03fffffcu));
	ppc_jit_aarch64_flush(); ppc_jit_aarch64_chrp_test_reset();
	ppc_jit_block tb={},sb={};
	if(!ppc_jit_aarch64_compile(target,test_ram,test_ram_size,&tb) || !tb.complete ||
	   !ppc_jit_aarch64_compile(source,test_ram,test_ram_size,&sb) || !sb.complete)
		{fprintf(stderr,"[JIT-CHRP-CHAIN-SELFTEST] detail=compile target=%d/%d source=%d/%d\n",!!tb.code,tb.complete,!!sb.code,sb.complete);return false;}
	powerpc_registers *r=(powerpc_registers *)cpu->regs_for_jit();
	const char *receipt=getenv("NS_CHRP_TRANSITION_RECEIPT");
	const bool active=receipt && (strcmp(receipt,"1")==0 || strcmp(receipt,"0")==0);
	auto seed=[&](){
		for(unsigned i=0;i<32;i++)r->gpr[i]=0x11000000u+i;
		r->gpr[4]=0x44444444u;r->gpr[9]=0x99999999u;
		r->cr.set(0x89abcdefu);r->xer.set(0xe000007fu);
		r->lr=RAMBase+0x8000u;r->ctr=0x12345678u;r->pc=target;
		r->msr=0x2030u;r->srr0=0x87654320u;r->srr1=0x3000u;
		for(unsigned i=0;i<16;i++)r->bat[i]=0x22000000u+i;
	};
	auto preserved=[&](){
		for(unsigned i=0;i<32;i++){
			const uint32 expected=i==4?0x44444444u:i==9?0x99999999u:0x11000000u+i;
			if(r->gpr[i]!=expected)return false;
		}
		for(unsigned i=0;i<16;i++)if(r->bat[i]!=0x22000000u+i)return false;
		return r->cr.get()==0x89abcdefu && r->xer.get()==0xe000007fu &&
			r->lr==RAMBase+0x8000u && r->ctr==0x12345678u &&
			r->msr==0x2030u && r->srr0==0x87654320u && r->srr1==0x3000u;
	};
	seed(); ppc_jit_invoke((ppc_jit_entry_fn)(void *)tb.code, r);
	uint32 pc=0,r4=0,r9=0,lane=0;
	if(ppc_jit_aarch64_chrp_test_hits(&pc,&r4,&r9,&lane)!=(active?1u:0u) ||
	   (active && (
	   pc!=target || r4!=0x44444444u || r9!=0x99999999u ||
	   lane!=NS_CHRP_RELOCATED_LEGACY_NATIVE_JIT)) || !preserved())
		{fprintf(stderr,"[JIT-CHRP-CHAIN-SELFTEST] detail=abi hits=%u pc=%08x r4=%08x r9=%08x lane=%u preserved=%u\n",ppc_jit_aarch64_chrp_test_hits(NULL,NULL,NULL,NULL),pc,r4,r9,lane,preserved());return false;}
	seed();r->spcflags.set(SPCFLAG_CPU_EXEC_RETURN);
	ppc_jit_invoke((ppc_jit_entry_fn)(void *)tb.code, r);
	if(ppc_jit_aarch64_chrp_test_hits(NULL,NULL,NULL,NULL)!=(active?1u:0u) || r->pc!=target || !preserved()){
		fprintf(stderr,"[JIT-CHRP-CHAIN-SELFTEST] detail=pending-spcflags hits=%u pc=%08x preserved=%u\n",ppc_jit_aarch64_chrp_test_hits(NULL,NULL,NULL,NULL),r->pc,preserved());return false;}
	r->spcflags.clear(SPCFLAG_CPU_EXEC_RETURN);
	seed();r->pc=source;ppc_jit_invoke((ppc_jit_entry_fn)(void *)sb.code, r);
	if(ppc_jit_aarch64_chrp_test_hits(&pc,&r4,&r9,&lane)!=(active?2u:0u) ||
	   (active && (pc!=target || r4!=0x44444444u || r9!=0x99999999u)) || !preserved())
		{fprintf(stderr,"[JIT-CHRP-CHAIN-SELFTEST] detail=chain hits=%u pc=%08x r4=%08x r9=%08x preserved=%u\n",ppc_jit_aarch64_chrp_test_hits(NULL,NULL,NULL,NULL),pc,r4,r9,preserved());return false;}
	return true;
}

/* NS_TEST_JIT_GUEST_CODEGEN (jit-test/run-jit-guest-codegen.py): a guest
 * program that generates code at runtime, run through powerpc_cpu::execute()
 * with the AArch64 JIT active.
 *
 * WHY execute() and not the NS_TEST_JIT loop below: that loop hands any block
 * the JIT cannot complete to the interpreter, and icbi/isync are interpreter-
 * bridge instructions, so a generator driven that way would never put the
 * production dispatcher, the bridge or execute_icbi's cache_range coalescing
 * under test.  Here the runner's NS_TEST_HEX program (already written at
 * test_addr by the caller) is the code under test; this fixture adds only:
 *   - an in-band survivor witness: a far-away block S is compiled, rewritten by
 *     the host WITHOUT any invalidation, and re-run after the program with the
 *     interpreter's decode cache cleared, so its old value can come only from
 *     the AArch64 JIT's cache.  That proves the JIT is live for S only;
 *   - a per-buffer witness: whether the generated buffers B1 (+0x300000) and
 *     B2 (+0x302000) hold a native JIT block after the program.  Without it a
 *     stale result could equally come from the interpreter's decode cache,
 *     which also keeps stale blocks when no icbi arrives; the runner treats a
 *     missing native block as a harness failure, not a pass;
 *   - counters (native blocks, compile attempts, forced and total flushes and,
 *     when NS_JIT_PHASE_LEDGER is set, the phase ledger's invalidation work);
 *   - a dump of the program's output array, judged by the runner.
 * Not covered: XLATE.  Merely setting ns_xlate_armed here FAIL-STOPs the
 * first guest store (served-without-grant), because this harness has no page
 * table or grant; the >1 MiB icbi full-flush fail-safe in
 * ns_xlate_icbi_cross_alias therefore stays UNMEASURED by this fixture.
 * Bounds: test RAM only (mapped at guest 0), single-vector mode only, and the
 * survivor, buffer and output addresses are fixed so the runner's programs can
 * name them. */
static const uint32 NS_TEST_GUEST_CODEGEN_SURVIVOR_OFF = 0x00a00000u;
static const uint32 NS_TEST_GUEST_CODEGEN_OUT_OFF = 0x00100000u;
static const uint32 NS_TEST_GUEST_CODEGEN_MAX_WORDS = 0x10000u;
static const uint32 NS_TEST_GUEST_CODEGEN_B1_OFF = 0x00300000u;
static const uint32 NS_TEST_GUEST_CODEGEN_B2_OFF = 0x00302000u;

static bool ns_test_jit_guest_codegen(sheepshaver_cpu *cpu, uint8 *test_ram,
	size_t test_ram_size, uint32 test_addr, unsigned out_words)
{
	const uint32 sentinel = RAMBase + 0x8000u;
	const uint32 surv_pc = RAMBase + NS_TEST_GUEST_CODEGEN_SURVIVOR_OFF;
	if (test_ram_size < NS_TEST_GUEST_CODEGEN_SURVIVOR_OFF + 0x1000u ||
	    out_words == 0 || out_words > NS_TEST_GUEST_CODEGEN_MAX_WORDS)
		return false;
	/* The runner's programs hard-code absolute guest addresses with RAM at 0.
	 * Any other base (e.g. a REAL_ADDRESSING map that fell back elsewhere)
	 * would turn their stores into wild guest writes, so refuse it. */
	if (RAMBase != 0) {
		fprintf(stderr, "[JIT-GUEST-CODEGEN] REJECT RAMBase=%08x (programs assume 0)\n", RAMBase);
		return false;
	}
	auto put = [test_ram](uint32 off, uint32 w) {
		uint8 *p = test_ram + off;
		p[0] = (uint8)(w >> 24); p[1] = (uint8)(w >> 16);
		p[2] = (uint8)(w >> 8);  p[3] = (uint8)w;
	};
	auto get = [test_ram](uint32 off) {
		const uint8 *p = test_ram + off;
		return ((uint32)p[0] << 24) | ((uint32)p[1] << 16) |
		       ((uint32)p[2] << 8) | (uint32)p[3];
	};
	auto run = [cpu, sentinel](uint32 pc) {
		cpu->set_register(powerpc_registers::GPR(3), any_register((uint32)0));
		cpu->set_register(powerpc_registers::LR, any_register(sentinel));
		cpu->execute(pc);
		return (uint32)cpu->get_register(powerpc_registers::GPR(3)).i;
	};

	/* Survivor, first run: compiles S natively and lazily initialises the JIT
	 * exactly as a boot does (execute() reads NS_JIT_CACHE_KB there). */
	put(NS_TEST_GUEST_CODEGEN_SURVIVOR_OFF + 0, 0x3860005au); /* li r3,0x5a */
	put(NS_TEST_GUEST_CODEGEN_SURVIVOR_OFF + 4, 0x4e800020u); /* blr */
	const uint32 surv_first = run(surv_pc);
	const bool surv_native = ppc_jit_aarch64_has_block(surv_pc);
	/* Host write with no icbi/isync/FlushCodeCache: nothing tells the JIT. */
	put(NS_TEST_GUEST_CODEGEN_SURVIVOR_OFF + 0, 0x386000a5u); /* li r3,0xa5 */

	int blocks_before = 0, pool = 0;
	size_t used = 0, total = 0;
	ppc_jit_aarch64_get_stats(&blocks_before, &pool, &used, &total);
	unsigned long long forced_before = 0, forced_after = 0, gen_before = 0, gen_after = 0;
	ppc_jit_aarch64_code_cache_occupancy(NULL, NULL, NULL, &forced_before, NULL);
	ppc_jit_aarch64_saturation(NULL, NULL, NULL, NULL, NULL, &gen_before);
	const uint32 compiles_before = ppc_jit_aarch64_blocks_compiled();

	/* Phase ledger brackets only the generator program, so its invalidation
	 * counters exclude the survivor runs.  This thread is the emulation thread,
	 * so it applies its own request at once. */
	const bool ledger = ppc_jit_aarch64_profile_phase_request(PPC_JIT_PROFILE_PHASE_START, NULL);
	if (ledger)
		ppc_jit_aarch64_profile_phase_apply_pending();

	cpu->set_register(powerpc_registers::LR, any_register(sentinel));
	cpu->execute(test_addr);
	const uint32 end_pc = (uint32)cpu->get_register(powerpc_registers::PC).i;

	char json[2048] = "";
	if (ledger && ppc_jit_aarch64_profile_phase_request(PPC_JIT_PROFILE_PHASE_STOP, NULL)) {
		ppc_jit_aarch64_profile_phase_apply_pending();
		ppc_jit_aarch64_profile_phase_get_json(json, sizeof(json), 0);
	}
	auto json_u64 = [&json](const char *key) -> long long {
		const char *p = strstr(json, key);
		return p ? strtoll(p + strlen(key), NULL, 10) : -1;
	};

	int blocks_after = 0;
	ppc_jit_aarch64_get_stats(&blocks_after, &pool, &used, &total);
	ppc_jit_aarch64_code_cache_occupancy(NULL, NULL, NULL, &forced_after, NULL);
	ppc_jit_aarch64_saturation(NULL, NULL, NULL, NULL, NULL, &gen_after);
	const uint32 compiles_after = ppc_jit_aarch64_blocks_compiled();

	/* Survivor, second run.  Clearing the interpreter's decode cache first
	 * means an old (0x5a) result can come only from the AArch64 JIT's cache;
	 * the decode cache would otherwise also hold the stale word. */
	const bool b1_native = ppc_jit_aarch64_has_block(RAMBase + NS_TEST_GUEST_CODEGEN_B1_OFF);
	const bool b2_native = ppc_jit_aarch64_has_block(RAMBase + NS_TEST_GUEST_CODEGEN_B2_OFF);
	cpu->invalidate_cache();
	const bool surv_cached = ppc_jit_aarch64_has_block(surv_pc);
	const uint32 surv_second = run(surv_pc);

	fprintf(stderr,
	        "[JIT-GUEST-CODEGEN] end_pc=%08x sentinel=%08x ledger=%d "
	        "blocks_before=%d blocks_after=%d compiles=%u forced_flushes=%llu "
	        "cache_flushes=%llu cache_kb=%zu\n",
	        end_pc, sentinel, ledger ? 1 : 0, blocks_before, blocks_after,
	        compiles_after - compiles_before, forced_after - forced_before,
	        gen_after - gen_before, total / 1024);
	fprintf(stderr, "[JIT-GUEST-CODEGEN] buffers b1_native=%d b2_native=%d\n",
	        b1_native ? 1 : 0, b2_native ? 1 : 0);
	fprintf(stderr,
	        "[JIT-GUEST-CODEGEN] survivor first=%08x native=%d cached_after=%d second=%08x verdict=%s\n",
	        surv_first, surv_native ? 1 : 0, surv_cached ? 1 : 0, surv_second,
	        surv_second == 0x5au ? "stale" : surv_second == 0xa5u ? "fresh" : "other");
	if (ledger)
		fprintf(stderr,
		        "[JIT-GUEST-CODEGEN] ledger invalidation_calls=%lld blocks_invalidated=%lld "
		        "chains_reverted=%lld compile_attempts=%lld compile_complete=%lld\n",
		        json_u64("\"invalidationCalls\":"), json_u64("\"blocksInvalidated\":"),
		        json_u64("\"chainsReverted\":"), json_u64("\"compileAttempts\":"),
		        json_u64("\"compileComplete\":"));
	/* Output words, 8 per line, judged by the runner against its own
	 * pre-registered expectations. */
	for (unsigned i = 0; i < out_words; i += 8) {
		fprintf(stderr, "[JIT-GUEST-CODEGEN-OUT] %u", i);
		for (unsigned j = i; j < i + 8 && j < out_words; ++j)
			fprintf(stderr, " %08x", get(NS_TEST_GUEST_CODEGEN_OUT_OFF + 4u * j));
		fprintf(stderr, "\n");
	}
	return end_pc == sentinel && surv_first == 0x5au && surv_native;
}

/* Behavioral regression for the AArch64 JIT's reversible chain sites and
 * translated-span invalidation.  This deliberately places a target block at
 * page_end-4 so its second instruction lies on the next page, then invalidates
 * only that interior word.  It exercises both compile-time chaining and later
 * runtime back-patching against real generated AArch64 code. */
extern "C" const volatile uint64_t *ns_dispatch_observe_mask_addr(void);

static bool ns_test_jit_chain_invalidation(sheepshaver_cpu *cpu,
	uint8 *test_ram, size_t test_ram_size)
{
	const uint32 target_off = 0x4ffcu;
	const uint32 source_off = 0x6000u;
	const uint32 target_pc = RAMBase + target_off;
	const uint32 source_pc = RAMBase + source_off;
	const uint32 sentinel = RAMBase + 0x8000u;
	if (test_ram_size <= 0xc800u)
		return false;

	auto put_word = [test_ram](uint32 off, uint32 word) {
		uint8 *p = test_ram + off;
		p[0] = (uint8)(word >> 24);
		p[1] = (uint8)(word >> 16);
		p[2] = (uint8)(word >> 8);
		p[3] = (uint8)word;
	};
	auto compile_block = [test_ram, test_ram_size](uint32 pc, ppc_jit_block *block) {
		return ppc_jit_aarch64_compile(pc, test_ram, test_ram_size, block) &&
		       block->complete && block->code;
	};
	auto reset_state = [cpu](uint32 pc, uint32 lr) {
		cpu->set_register(powerpc_registers::GPR(3), any_register((uint32)0));
		cpu->set_register(powerpc_registers::GPR(4), any_register((uint32)0));
		cpu->set_register(powerpc_registers::PC, any_register(pc));
		cpu->set_register(powerpc_registers::LR, any_register(lr));
	};
	auto reg32 = [cpu](int reg) {
		return (uint32)cpu->get_register(reg).i;
	};

	/* b source_pc,target_pc; displacement is signed but stored in LI[0:23]. */
	const uint32 source_branch = 0x48000000u |
		((target_pc - source_pc) & 0x03fffffcu);

	for (int target_first = 1; target_first >= 0; target_first--) {
		ppc_jit_aarch64_flush();
		put_word(target_off + 0, 0x38600001u); /* li r3,1 */
		put_word(target_off + 4, 0x38800002u); /* li r4,2 -- next page */
		put_word(target_off + 8, 0x4e800020u); /* blr */
		put_word(source_off, source_branch);

		ppc_jit_block target_block = {}, source_block = {};
		bool compiled = target_first
			? (compile_block(target_pc, &target_block) &&
			   compile_block(source_pc, &source_block))
			: (compile_block(source_pc, &source_block) &&
			   compile_block(target_pc, &target_block));
		if (!compiled) {
			fprintf(stderr, "[JIT-CHAIN-SELFTEST] FAIL phase=%s reason=compile\n",
			        target_first ? "compile-time" : "backpatch");
			return false;
		}

		/* Warm the direct chain and prove it reaches the target translation. */
		reset_state(source_pc, sentinel);
		ppc_jit_invoke((ppc_jit_entry_fn)(void *)source_block.code, cpu->regs_for_jit());
		if (reg32(powerpc_registers::PC) != sentinel ||
		    reg32(powerpc_registers::GPR(3)) != 1 ||
		    reg32(powerpc_registers::GPR(4)) != 2) {
			fprintf(stderr, "[JIT-CHAIN-SELFTEST] FAIL phase=%s reason=warm pc=%08x r3=%08x r4=%08x\n",
			        target_first ? "compile-time" : "backpatch",
			        reg32(powerpc_registers::PC), reg32(powerpc_registers::GPR(3)),
			        reg32(powerpc_registers::GPR(4)));
			return false;
		}

		/* Mutate only the interior word on the next page, then invalidate that
		 * exact word.  The target leader itself is outside the raw range. */
		put_word(target_off + 4, 0x38800009u); /* li r4,9 */
		ppc_jit_aarch64_invalidate_range(target_pc + 4, target_pc + 8);
		if (ppc_jit_aarch64_has_block(target_pc) ||
		    !ppc_jit_aarch64_has_block(source_pc)) {
			fprintf(stderr, "[JIT-CHAIN-SELFTEST] FAIL phase=%s reason=span-victim target=%d source=%d\n",
			        target_first ? "compile-time" : "backpatch",
			        ppc_jit_aarch64_has_block(target_pc),
			        ppc_jit_aarch64_has_block(source_pc));
			return false;
		}

		/* The caller must now execute its restored LDP+RET epilogue, returning
		 * target_pc to C without running any stale target instruction. */
		reset_state(source_pc, sentinel);
		ppc_jit_invoke((ppc_jit_entry_fn)(void *)source_block.code, cpu->regs_for_jit());
		if (reg32(powerpc_registers::PC) != target_pc ||
		    reg32(powerpc_registers::GPR(3)) != 0 ||
		    reg32(powerpc_registers::GPR(4)) != 0) {
			fprintf(stderr, "[JIT-CHAIN-SELFTEST] FAIL phase=%s reason=revert pc=%08x r3=%08x r4=%08x\n",
			        target_first ? "compile-time" : "backpatch",
			        reg32(powerpc_registers::PC), reg32(powerpc_registers::GPR(3)),
			        reg32(powerpc_registers::GPR(4)));
			return false;
		}

		/* Recompile from the changed source word and prove the mutation, rather
		 * than the invalidated translation, is now executed. */
		if (!compile_block(target_pc, &target_block)) {
			fprintf(stderr, "[JIT-CHAIN-SELFTEST] FAIL phase=%s reason=recompile\n",
			        target_first ? "compile-time" : "backpatch");
			return false;
		}
		/* Target insertion must re-patch the same inbound caller to the fresh
		 * translation, so validate through the caller rather than invoking the
		 * target block directly. */
		reset_state(source_pc, sentinel);
		ppc_jit_invoke((ppc_jit_entry_fn)(void *)source_block.code, cpu->regs_for_jit());
		if (reg32(powerpc_registers::PC) != sentinel ||
		    reg32(powerpc_registers::GPR(3)) != 1 ||
		    reg32(powerpc_registers::GPR(4)) != 9) {
			fprintf(stderr, "[JIT-CHAIN-SELFTEST] FAIL phase=%s reason=fresh pc=%08x r3=%08x r4=%08x\n",
			        target_first ? "compile-time" : "backpatch",
			        reg32(powerpc_registers::PC), reg32(powerpc_registers::GPR(3)),
			        reg32(powerpc_registers::GPR(4)));
			return false;
		}
	}

	/* Owner-incarnation treatment control. Once the source translation is
	 * invalidated, its outbound site remains registered. Reverting the target
	 * restores that stale source epilogue; recompiling the target must re-patch
	 * it in the legacy arm and leave it restored in the treatment arm. Calling
	 * the retained test pointer is safe here because the cache is append-only and
	 * proves the generated word directly without making it dispatcher-reachable. */
	{
		ppc_jit_aarch64_flush();
		put_word(target_off + 0, 0x38600001u); /* li r3,1 */
		put_word(target_off + 4, 0x38800002u); /* li r4,2 */
		put_word(target_off + 8, 0x4e800020u); /* blr */
		put_word(source_off, source_branch);
		ppc_jit_block target_block = {}, source_block = {};
		if (!compile_block(target_pc, &target_block) ||
		    !compile_block(source_pc, &source_block)) {
			fprintf(stderr, "[JIT-CHAIN-SELFTEST] FAIL phase=stale-owner reason=compile\n");
			return false;
		}
		ppc_jit_aarch64_invalidate_range(source_pc, source_pc + 4);
		ppc_jit_aarch64_invalidate_range(target_pc, target_pc + 4);
		if (ppc_jit_aarch64_has_block(source_pc) ||
		    ppc_jit_aarch64_has_block(target_pc) ||
		    !compile_block(target_pc, &target_block)) {
			fprintf(stderr, "[JIT-CHAIN-SELFTEST] FAIL phase=stale-owner reason=lifecycle\n");
			return false;
		}
		reset_state(source_pc, sentinel);
		ppc_jit_invoke((ppc_jit_entry_fn)(void *)source_block.code, cpu->regs_for_jit());
		const char *skip_env = getenv("NS_JIT_CHAIN_SKIP_STALE_OWNER");
		const bool skip_stale = !skip_env || !skip_env[0] || strcmp(skip_env, "0") != 0;
		const bool treatment_ok =
			reg32(powerpc_registers::PC) == target_pc &&
			reg32(powerpc_registers::GPR(3)) == 0 &&
			reg32(powerpc_registers::GPR(4)) == 0;
		const bool control_ok =
			reg32(powerpc_registers::PC) == sentinel &&
			reg32(powerpc_registers::GPR(3)) == 1 &&
			reg32(powerpc_registers::GPR(4)) == 2;
		if ((skip_stale && !treatment_ok) || (!skip_stale && !control_ok)) {
			fprintf(stderr,
			        "[JIT-CHAIN-SELFTEST] FAIL phase=stale-owner arm=%s pc=%08x r3=%08x r4=%08x\n",
			        skip_stale ? "treatment" : "control",
			        reg32(powerpc_registers::PC), reg32(powerpc_registers::GPR(3)),
			        reg32(powerpc_registers::GPR(4)));
			return false;
		}
		const bool recycle_stale = ppc_jit_aarch64_chain_recycle_stale_owner_enabled();
		if (recycle_stale) {
			/* The stale slot was unlinked only after its epilogue was restored. A
			 * fresh source registration must reuse that metadata and still produce a
			 * valid direct chain, while the retained old code remains untouched. */
			ppc_jit_block fresh_source = {};
			if (!compile_block(source_pc, &fresh_source)) {
				fprintf(stderr, "[JIT-CHAIN-SELFTEST] FAIL phase=stale-owner-recycle reason=fresh-compile\n");
				return false;
			}
			reset_state(source_pc, sentinel);
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)fresh_source.code, cpu->regs_for_jit());
			ppc_jit_chain_owner_stats owner_stats = {};
			ppc_jit_aarch64_get_chain_owner_stats(&owner_stats);
			if (reg32(powerpc_registers::PC) != sentinel ||
			    reg32(powerpc_registers::GPR(3)) != 1 ||
			    reg32(powerpc_registers::GPR(4)) != 2 ||
			    owner_stats.sites_stale_recycled == 0 ||
			    owner_stats.sites_reused == 0) {
				fprintf(stderr,
				        "[JIT-CHAIN-SELFTEST] FAIL phase=stale-owner-recycle reason=reuse pc=%08x r3=%08x r4=%08x recycled=%llu reused=%llu\n",
				        reg32(powerpc_registers::PC), reg32(powerpc_registers::GPR(3)),
				        reg32(powerpc_registers::GPR(4)),
				        (unsigned long long)owner_stats.sites_stale_recycled,
				        (unsigned long long)owner_stats.sites_reused);
				return false;
			}
		}
	}

	/* Recycling must return the exact slot that record_chain_site() allocated.
	 * Two stale sites are required here: recycling walks the target bucket from
	 * newest to oldest, so the resulting free-list head is deliberately not
	 * chain_site_pool_next-1. A fresh compile-time chain then reuses that head.
	 * If the direct-chain path marks pool_next-1 instead of the returned record,
	 * target invalidation misses the live B and the retained caller executes stale
	 * target code below. Run this under both invalidation modes from the Makefile. */
	{
		const bool recycle_stale = ppc_jit_aarch64_chain_recycle_stale_owner_enabled();
		if (recycle_stale) {
			const uint32 source2_off = 0x6100u;
			const uint32 source3_off = 0x6200u;
			const uint32 source2_pc = RAMBase + source2_off;
			const uint32 source3_pc = RAMBase + source3_off;
			const uint32 source2_branch = 0x48000000u |
				((target_pc - source2_pc) & 0x03fffffcu);
			const uint32 source3_branch = 0x48000000u |
				((target_pc - source3_pc) & 0x03fffffcu);

			ppc_jit_aarch64_flush();
			put_word(target_off + 0, 0x38600001u); /* li r3,1 */
			put_word(target_off + 4, 0x38800002u); /* li r4,2 */
			put_word(target_off + 8, 0x4e800020u); /* blr */
			put_word(source_off, source_branch);
			put_word(source2_off, source2_branch);
			put_word(source3_off, source3_branch);

			ppc_jit_block target = {}, stale1 = {}, stale2 = {}, fresh = {};
			if (!compile_block(target_pc, &target) ||
			    !compile_block(source_pc, &stale1) ||
			    !compile_block(source2_pc, &stale2)) {
				fprintf(stderr,
				        "[JIT-CHAIN-SELFTEST] FAIL phase=recycle-slot reason=initial-compile\n");
				return false;
			}

			/* Retire both source incarnations, restore their branches by evicting
			 * the target, then recompile the target so patch_chain_sites() recycles
			 * both stale records onto the free list. */
			ppc_jit_aarch64_invalidate_range(source_pc, source_pc + 4);
			ppc_jit_aarch64_invalidate_range(source2_pc, source2_pc + 4);
			ppc_jit_aarch64_invalidate_range(target_pc, target_pc + 4);
			if (!compile_block(target_pc, &target)) {
				fprintf(stderr,
				        "[JIT-CHAIN-SELFTEST] FAIL phase=recycle-slot reason=target-recompile\n");
				return false;
			}
			ppc_jit_chain_owner_stats before = {};
			ppc_jit_aarch64_get_chain_owner_stats(&before);
			if (before.sites_stale_recycled < 2 ||
			    !compile_block(source3_pc, &fresh)) {
				fprintf(stderr,
				        "[JIT-CHAIN-SELFTEST] FAIL phase=recycle-slot reason=fresh-compile recycled=%llu\n",
				        (unsigned long long)before.sites_stale_recycled);
				return false;
			}

			/* First prove that source3 contains a live direct chain to the current
			 * target. Then invalidate the target and call the retained source code:
			 * only a correctly tracked reused site restores its LDP+RET epilogue. */
			reset_state(source3_pc, sentinel);
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)fresh.code, cpu->regs_for_jit());
			if (reg32(powerpc_registers::PC) != sentinel ||
			    reg32(powerpc_registers::GPR(3)) != 1 ||
			    reg32(powerpc_registers::GPR(4)) != 2) {
				fprintf(stderr,
				        "[JIT-CHAIN-SELFTEST] FAIL phase=recycle-slot reason=warm pc=%08x r3=%08x r4=%08x\n",
				        reg32(powerpc_registers::PC), reg32(powerpc_registers::GPR(3)),
				        reg32(powerpc_registers::GPR(4)));
				return false;
			}

			ppc_jit_invalidation_effect effect = {};
			ppc_jit_aarch64_invalidate_range_profiled(
				target_pc, target_pc + 4, &effect);
			reset_state(source3_pc, sentinel);
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)fresh.code, cpu->regs_for_jit());
			ppc_jit_chain_owner_stats after = {};
			ppc_jit_aarch64_get_chain_owner_stats(&after);
			if (ppc_jit_aarch64_has_block(target_pc) ||
			    !ppc_jit_aarch64_has_block(source3_pc) ||
			    effect.blocks_invalidated != 1 || effect.chains_reverted != 1 ||
			    reg32(powerpc_registers::PC) != target_pc ||
			    reg32(powerpc_registers::GPR(3)) != 0 ||
			    reg32(powerpc_registers::GPR(4)) != 0 ||
			    after.sites_reused <= before.sites_reused) {
				fprintf(stderr,
				        "[JIT-CHAIN-SELFTEST] FAIL phase=recycle-slot reason=revert target=%d source=%d victims=%u reversions=%u pc=%08x r3=%08x r4=%08x reused=%llu->%llu\n",
				        ppc_jit_aarch64_has_block(target_pc),
				        ppc_jit_aarch64_has_block(source3_pc),
				        effect.blocks_invalidated, effect.chains_reverted,
				        reg32(powerpc_registers::PC), reg32(powerpc_registers::GPR(3)),
				        reg32(powerpc_registers::GPR(4)),
				        (unsigned long long)before.sites_reused,
				        (unsigned long long)after.sites_reused);
				return false;
			}
		}
	}

	/* Permanent mode-0/mode-2 parity at the maximum translated span. The ordinary
	 * three-word case above has too few live block records: mode 2 correctly picks
	 * its exhaustive fallback because probing the predecessor window would cost
	 * more. This lane creates more records than that window, plus a same-hash
	 * decoy, so mode 2 must execute the indexed bucket traversal itself. */
	{
		const char *parity_env = getenv("NS_TEST_JIT_INDEX_PARITY");
		const bool run_parity = parity_env && parity_env[0] &&
			strcmp(parity_env, "0") != 0;
		if (run_parity) {
			const uint32 max_target_off = 0x200000u;
			const uint32 max_target_pc = RAMBase + max_target_off;
			const uint32 last_off = max_target_off +
				(PPC_JIT_AARCH64_MAX_BLOCK_INSNS - 1u) * 4u;
			const uint32 last_pc = RAMBase + last_off;
			const uint32 decoy_off = max_target_off + 0x40000u;
			const uint32 decoy_pc = RAMBase + decoy_off;
			const uint32 max_source_off = 0x281000u;
			const uint32 max_source_pc = RAMBase + max_source_off;
			const uint32 tail_pc = RAMBase + 0x290000u;
			const uint32 filler_off = 0x320000u;
			const uint32 filler_count = 520u;
			const uint32 max_source_branch = 0x48000000u |
				((max_target_pc - max_source_pc) & 0x03fffffcu);
			const uint32 last_to_tail_branch = 0x48000000u |
				((tail_pc - last_pc) & 0x03fffffcu);
			/* #2017 (e): ask the production selector instead of re-parsing the env.
			 * The earlier atoi() mirror diverged on unrecognised values ("abc" -> 0
			 * here, mode 1 in ppc-jit.cpp; "02" -> 2 here, mode 1 there), so this
			 * fixture could judge scan_path_ok against a mode the invalidation path
			 * was not running. */
			const int indexed_mode = ppc_jit_aarch64_invalidation_mode();

			ppc_jit_aarch64_flush();
			for (uint32 i = 0; i + 1u < PPC_JIT_AARCH64_MAX_BLOCK_INSNS; i++)
				put_word(max_target_off + i * 4u, 0x60000000u); /* nop */
			put_word(last_off, 0x4e800020u); /* blr: complete at the exact maximum */
			put_word(decoy_off, 0x4e800020u); /* same JIT hash bucket (+0x40000) */
			put_word(max_source_off, max_source_branch);
			for (uint32 i = 0; i < filler_count; i++)
				put_word(filler_off + i * 4u, 0x4e800020u);

			ppc_jit_block target = {}, decoy = {}, source = {}, filler = {};
			if (!compile_block(max_target_pc, &target) ||
			    target.n_insns != PPC_JIT_AARCH64_MAX_BLOCK_INSNS ||
			    !compile_block(decoy_pc, &decoy)) {
				fprintf(stderr,
				        "[JIT-CHAIN-SELFTEST] FAIL phase=index-max mode=%d reason=target-decoy target_n=%d\n",
				        indexed_mode, target.n_insns);
				return false;
			}
			for (uint32 i = 0; i < filler_count; i++) {
				if (!compile_block(RAMBase + filler_off + i * 4u, &filler)) {
					fprintf(stderr,
					        "[JIT-CHAIN-SELFTEST] FAIL phase=index-max mode=%d reason=filler index=%u\n",
					        indexed_mode, i);
					return false;
				}
			}
			if (!compile_block(max_source_pc, &source)) {
				fprintf(stderr,
				        "[JIT-CHAIN-SELFTEST] FAIL phase=index-max mode=%d reason=source\n",
				        indexed_mode);
				return false;
			}

			reset_state(max_source_pc, sentinel);
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)source.code, cpu->regs_for_jit());
			if (reg32(powerpc_registers::PC) != sentinel ||
			    reg32(powerpc_registers::GPR(3)) != 0 ||
			    reg32(powerpc_registers::GPR(4)) != 0) {
				fprintf(stderr,
				        "[JIT-CHAIN-SELFTEST] FAIL phase=index-max mode=%d reason=warm pc=%08x r3=%08x r4=%08x\n",
				        indexed_mode, reg32(powerpc_registers::PC),
				        reg32(powerpc_registers::GPR(3)),
				        reg32(powerpc_registers::GPR(4)));
				return false;
			}

			/* Only the last word changes. Its leader is 2044 bytes earlier, the
			 * farthest possible overlap for a complete block. */
			put_word(last_off, last_to_tail_branch);
			ppc_jit_invalidation_effect effect = {};
			ppc_jit_aarch64_invalidate_range_profiled(last_pc, last_pc + 4u, &effect);
			const bool scan_path_ok = indexed_mode == 2
				? (effect.blocks_scanned >= 1u && effect.blocks_scanned <= 2u) /* page-index: 1; word-hash: decoy + target = 2 */
				: effect.blocks_scanned >= filler_count;
			if (ppc_jit_aarch64_has_block(max_target_pc) ||
			    !ppc_jit_aarch64_has_block(max_source_pc) ||
			    !ppc_jit_aarch64_has_block(decoy_pc) ||
			    !ppc_jit_aarch64_has_block(RAMBase + filler_off) ||
			    !ppc_jit_aarch64_has_block(
				    RAMBase + filler_off + (filler_count - 1u) * 4u) ||
			    effect.blocks_invalidated != 1 || effect.chains_reverted != 1 ||
			    !scan_path_ok) {
				fprintf(stderr,
				        "[JIT-CHAIN-SELFTEST] FAIL phase=index-max mode=%d reason=invalidate target=%d source=%d decoy=%d victims=%u reversions=%u scanned=%u\n",
				        indexed_mode, ppc_jit_aarch64_has_block(max_target_pc),
				        ppc_jit_aarch64_has_block(max_source_pc),
				        ppc_jit_aarch64_has_block(decoy_pc),
				        effect.blocks_invalidated, effect.chains_reverted,
				        effect.blocks_scanned);
				return false;
			}

			/* The retained caller must first return to C without executing the stale
			 * maximum block, then be repatched to a fresh translation whose changed
			 * last word reaches tail_pc. */
			reset_state(max_source_pc, sentinel);
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)source.code, cpu->regs_for_jit());
			if (reg32(powerpc_registers::PC) != max_target_pc ||
			    reg32(powerpc_registers::GPR(3)) != 0 ||
			    reg32(powerpc_registers::GPR(4)) != 0 ||
			    !compile_block(max_target_pc, &target)) {
				fprintf(stderr,
				        "[JIT-CHAIN-SELFTEST] FAIL phase=index-max mode=%d reason=stale pc=%08x r3=%08x r4=%08x\n",
				        indexed_mode, reg32(powerpc_registers::PC),
				        reg32(powerpc_registers::GPR(3)),
				        reg32(powerpc_registers::GPR(4)));
				return false;
			}
			reset_state(max_source_pc, sentinel);
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)source.code, cpu->regs_for_jit());
			if (reg32(powerpc_registers::PC) != tail_pc) {
				fprintf(stderr,
				        "[JIT-CHAIN-SELFTEST] FAIL phase=index-max mode=%d reason=fresh pc=%08x expected=%08x\n",
				        indexed_mode, reg32(powerpc_registers::PC), tail_pc);
				return false;
			}
			fprintf(stderr,
			        "[JIT-INDEX-SELFTEST] PASS mode=%d scanned=%u victims=%u reversions=%u\n",
			        indexed_mode, effect.blocks_scanned,
			        effect.blocks_invalidated, effect.chains_reverted);
		}
	}

	/* An incomplete block (a NULL-fetch run-off at the end of RAM; clean
	 * max-instruction splits are complete under NS_JIT_COMPLETE_SPLIT_BLOCKS=1)
	 * is cached for diagnostics/fallback but is not a dispatcher-executable
	 * complete block.  It must likewise never be published as a direct-chain
	 * target, or a caller could bypass the dispatcher's complete gate and
	 * execute the partial translation. */
	{
		const uint32 incomplete_target_off = 0x9000u;
		const uint32 incomplete_source_off = 0xa000u;
		const uint32 incomplete_target_pc = RAMBase + incomplete_target_off;
		const uint32 incomplete_source_pc = RAMBase + incomplete_source_off;
		const uint32 incomplete_branch = 0x48000000u |
			((incomplete_target_pc - incomplete_source_pc) & 0x03fffffcu);
		for (int target_first = 1; target_first >= 0; target_first--) {
			ppc_jit_aarch64_flush();
			put_word(incomplete_target_off, 0x60000000u); /* nop: emits no body word; next word hits NULL fetch */
			put_word(incomplete_source_off, incomplete_branch);

			ppc_jit_block partial = {}, caller = {};
			bool compiled = target_first
				? (ppc_jit_aarch64_compile(incomplete_target_pc, test_ram, incomplete_target_off + 4u, &partial) &&
				   compile_block(incomplete_source_pc, &caller))
				: (compile_block(incomplete_source_pc, &caller) &&
				   ppc_jit_aarch64_compile(incomplete_target_pc, test_ram, incomplete_target_off + 4u, &partial));
			if (!compiled || partial.complete || !partial.code || partial.chain_code) {
				fprintf(stderr, "[JIT-CHAIN-SELFTEST] FAIL phase=incomplete-%s reason=compile complete=%d chain=%p\n",
				        target_first ? "target-first" : "caller-first",
				        partial.complete, (void *)partial.chain_code);
				return false;
			}
			reset_state(incomplete_source_pc, sentinel);
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)caller.code, cpu->regs_for_jit());
			if (reg32(powerpc_registers::PC) != incomplete_target_pc) {
				fprintf(stderr, "[JIT-CHAIN-SELFTEST] FAIL phase=incomplete-%s reason=containment pc=%08x\n",
				        target_first ? "target-first" : "caller-first",
				        reg32(powerpc_registers::PC));
				return false;
			}
		}
	}

	/* compile_one must report opcode-16 paths that already emitted a terminal
	 * exit.  Otherwise a following zero-codegen nop run can make the outer loop
	 * append a dead epilogue and incorrectly mark the block incomplete. */
	{
		const uint32 branch_off = 0xc000u;
		const uint32 branch_pc = RAMBase + branch_off;
		ppc_jit_aarch64_flush();
		put_word(branch_off, 0x42800004u); /* bc 20,0,+4: unconditional exit */
		for (uint32 i = 1; i < PPC_JIT_AARCH64_MAX_BLOCK_INSNS; i++)
			put_word(branch_off + i * 4, 0x60000000u);
		ppc_jit_block branch = {};
		if (!compile_block(branch_pc, &branch) || branch.n_insns != 1) {
			fprintf(stderr, "[JIT-CHAIN-SELFTEST] FAIL phase=bc-all-path-exit complete=%d n=%d\n",
			        branch.complete, branch.n_insns);
			return false;
		}
		reset_state(branch_pc, sentinel);
		ppc_jit_invoke((ppc_jit_entry_fn)(void *)branch.code, cpu->regs_for_jit());
		if (reg32(powerpc_registers::PC) != branch_pc + 4) {
			fprintf(stderr, "[JIT-CHAIN-SELFTEST] FAIL phase=bc-all-path-exit pc=%08x\n",
			        reg32(powerpc_registers::PC));
			return false;
		}
	}

	/* VM publication consumes its pending transition with this same full flush.
	 * Prove both dispatcher-visible translations disappear together: the source
	 * owns an inbound direct chain to target, so retaining either lookup would let
	 * pre-publication native memory code bypass the VM-active interpreter tier. */
	{
		ppc_jit_aarch64_flush();
		put_word(target_off + 0, 0x38600001u); /* li r3,1 */
		put_word(target_off + 4, 0x4e800020u); /* blr */
		put_word(source_off, source_branch);
		ppc_jit_block target = {}, source = {};
		if (!compile_block(target_pc, &target) ||
		    !compile_block(source_pc, &source) ||
		    !ppc_jit_aarch64_lookup_fast(target_pc) ||
		    !ppc_jit_aarch64_lookup_fast(source_pc)) {
			fprintf(stderr, "[JIT-CHAIN-SELFTEST] FAIL phase=vm-publication-flush reason=preflight\n");
			return false;
		}
		ppc_jit_aarch64_flush();
		if (ppc_jit_aarch64_lookup_fast(target_pc) ||
		    ppc_jit_aarch64_lookup_fast(source_pc) ||
		    ppc_jit_aarch64_has_block(target_pc) ||
		    ppc_jit_aarch64_has_block(source_pc)) {
			fprintf(stderr, "[JIT-CHAIN-SELFTEST] FAIL phase=vm-publication-flush reason=retained\n");
			return false;
		}
		fprintf(stderr, "[JIT-CHAIN-SELFTEST] vm-publication-flush PASS cached=0 inbound=0\n");
	}

	/* Drive metadata exhaustion behaviorally with a reduced effective limit.
	 * The third distinct block must cause a pre-emission flush; a zero limit then
	 * forces insertion to fail closed after emission. */
	{
		const uint32 pool_off[] = { 0xb000u, 0xb100u, 0xb200u, 0xb300u };
		for (unsigned i = 0; i < sizeof(pool_off) / sizeof(pool_off[0]); i++)
			put_word(pool_off[i], 0x4e800020u); /* blr */
		ppc_jit_aarch64_flush();
		ppc_jit_aarch64_test_set_block_pool_limit(2);
		ppc_jit_block first = {}, second = {}, third = {};
		bool preflight_ok =
			compile_block(RAMBase + pool_off[0], &first) &&
			compile_block(RAMBase + pool_off[1], &second) &&
			compile_block(RAMBase + pool_off[2], &third) &&
			!ppc_jit_aarch64_has_block(RAMBase + pool_off[0]) &&
			!ppc_jit_aarch64_has_block(RAMBase + pool_off[1]) &&
			ppc_jit_aarch64_has_block(RAMBase + pool_off[2]);

		ppc_jit_aarch64_test_set_block_pool_limit(-1);
		ppc_jit_aarch64_flush();
		ppc_jit_block target = {}, rejected = {};
		bool target_ok = compile_block(RAMBase + pool_off[0], &target);
		const uint32 rejected_branch = 0x48000000u |
			(((RAMBase + pool_off[0]) - (RAMBase + pool_off[3])) & 0x03fffffcu);
		put_word(pool_off[3], rejected_branch);
		ppc_jit_aarch64_test_fail_next_insert();
		bool fail_closed_ok = target_ok &&
			!ppc_jit_aarch64_compile(RAMBase + pool_off[3], test_ram, test_ram_size, &rejected) &&
			!rejected.code &&
			!ppc_jit_aarch64_has_block(RAMBase + pool_off[0]) &&
			!ppc_jit_aarch64_has_block(RAMBase + pool_off[3]);
		ppc_jit_aarch64_flush();
		if (!preflight_ok || !fail_closed_ok) {
			fprintf(stderr, "[JIT-CHAIN-SELFTEST] FAIL phase=pool-exhaustion preflight=%d fail_closed=%d\n",
			        preflight_ok, fail_closed_ok);
			return false;
		}
	}
    const char *line_test = getenv("NS_TEST_JIT_RETRY_LINE_INDEX");
    if (line_test && strcmp(line_test, "1") == 0) {
        /* Authentic generated blocks over a private native-fetch registration,
         * never a guest disk/ROM modification. Exercise the actual selector and
         * chain epilogues, not a copied implementation of the predicate. */
        const uint32 base = 0x00f15000u, line = 0x00f15920u;
        uint8 fixture[4096] = {};
        auto word = [&](uint32 pc, uint32 op) {
            uint8 *p = fixture + pc - base;
            p[0]=op>>24; p[1]=op>>16; p[2]=op>>8; p[3]=op;
        };
        auto build = [&](uint32 pc, ppc_jit_block *b) {
            return compile_block(pc,b);
        };
        auto fresh = [&]() {
            ppc_jit_aarch64_flush();
            ppc_jit_aarch64_set_rom_range(base, sizeof(fixture), fixture);
        };
        auto check = [&](bool ok, const char *phase) {
            if (!ok) fprintf(stderr,"[JIT-RETRY-LINE-SELFTEST] FAIL phase=%s\n",phase);
            return ok;
        };
        const char *incoming_env = getenv("NS_JIT_RETRY_SC_INCOMING_DISPATCH");
        const bool incoming_dispatch = !incoming_env || !strcmp(incoming_env,"1");
        // The exact SC incoming boundary returns to dispatch even for this
        // synthetic non-SC body. Test that boundary before dispatching the
        // target explicitly; OFF must still exercise the reversible chain.
        auto execute_target = [&](ppc_jit_block &target_block, const char *phase) {
            if (!incoming_dispatch) return true;
            if (!check(reg32(powerpc_registers::PC)==line-4 &&
                       reg32(powerpc_registers::GPR(3))==0 &&
                       reg32(powerpc_registers::GPR(4))==0,phase)) return false;
            ppc_jit_invoke((ppc_jit_entry_fn)(void *)target_block.code, cpu->regs_for_jit());
            return true;
        };
        fresh();
        const uint32 target = line-4, caller = base;
        word(target,0x38600001); word(target+4,0x38800002); word(target+8,0x4e800020);
        word(caller,0x48000000 | ((target-caller)&0x03fffffc));
        ppc_jit_block t={},c={},b={};
        if (!check(build(target,&t)&&build(caller,&c),"compile")) return false;
        reset_state(caller,sentinel);
        ppc_jit_invoke((ppc_jit_entry_fn)(void *)c.code, cpu->regs_for_jit());
        if (!execute_target(t,"warm-dispatch")) return false;
        if (!check(reg32(powerpc_registers::PC)==sentinel&&reg32(powerpc_registers::GPR(3))==1&&reg32(powerpc_registers::GPR(4))==2,"warm")) return false;
        word(target+4,0x38800009);
        ppc_jit_invalidation_effect eff={};
        ppc_jit_aarch64_invalidate_range_profiled(line,line+32,&eff);
        const char *line_option = getenv("NS_JIT_RETRY_LINE_INDEX");
        bool opt = !line_option || !strcmp(line_option,"1");
        if (!check(eff.blocks_invalidated==1&&eff.chains_reverted==(incoming_dispatch?0u:1u)&&(!opt||eff.blocks_scanned==1)&&!ppc_jit_aarch64_has_block(target),"victim-chain")) return false;
        reset_state(caller,sentinel);
        ppc_jit_invoke((ppc_jit_entry_fn)(void *)c.code, cpu->regs_for_jit());
        if (!check(reg32(powerpc_registers::PC)==target&&reg32(powerpc_registers::GPR(3))==0&&reg32(powerpc_registers::GPR(4))==0&&!ppc_jit_aarch64_has_block(target),"revoked-dispatch")) return false;
        if (!check(build(target,&t),"revoked-reactivate")) return false;
        reset_state(caller,sentinel);
        ppc_jit_invoke((ppc_jit_entry_fn)(void *)c.code, cpu->regs_for_jit());
        if (!execute_target(t,"fresh-dispatch")) return false;
        if (!check(reg32(powerpc_registers::PC)==sentinel&&reg32(powerpc_registers::GPR(3))==1&&reg32(powerpc_registers::GPR(4))==9,"fresh-body")) return false;
        /* Exact aliases and nonexact ranges still use the original selector. */
        eff={};ppc_jit_aarch64_invalidate_range_profiled(line+0x50000000,line+0x50000020,&eff);
        if (!check(ppc_jit_aarch64_has_block(target),"alias")) return false;
        /* Replacement span first shrinks out of the line then grows back in. */
        ppc_jit_aarch64_invalidate_range(target,target+4);
        word(target,0x4e800020);if(!build(target,&t))return false;
        eff={};ppc_jit_aarch64_invalidate_range_profiled(line,line+32,&eff);
        if(!check(eff.blocks_invalidated==0&&ppc_jit_aarch64_has_block(target),"span-shrink"))return false;
        ppc_jit_aarch64_invalidate_range(target,target+4);
        word(target,0x60000000);word(target+4,0x4e800020);if(!build(target,&t))return false;
        eff={};ppc_jit_aarch64_invalidate_range_profiled(line,line+32,&eff);
        if(!check(eff.blocks_invalidated==1,"span-grow"))return false;
        /* Missing target metadata must still revoke the raw exact-PC chain. */
        fresh(); word(line,0x38600001);word(line+4,0x4e800020);
        word(caller,0x48000000|((line-caller)&0x03fffffc));
        if(!build(line,&t)||!build(caller,&c)||!ppc_jit_aarch64_test_retry_line_unlink(line))return false;
        eff={};ppc_jit_aarch64_invalidate_range_profiled(line,line+32,&eff);
        if(!check(eff.blocks_invalidated==0&&eff.chains_reverted==1,"raw-pc-chain"))return false;
        /* Thirty-three full-source overlaps poison the bounded owner index,
         * requiring normal selection for the entire metadata lifetime. */
        fresh();
        for(uint32 pc=line-128;pc<line;pc+=4)word(pc,0x60000000);
        word(line,0x4e800020);
        for(uint32 pc=line-128;pc<=line;pc+=4)if(!build(pc,&b))return false;
        for(uint32 pc=base;pc<base+256;pc+=4){word(pc,0x4e800020);if(!build(pc,&b))return false;}
        eff={};ppc_jit_aarch64_invalidate_range_profiled(line,line+32,&eff);
        if(!check(eff.blocks_invalidated==33&&eff.blocks_scanned>=33,"capacity-fallback"))return false;
        /* Full metadata reuse cannot inherit old pool-slot owners. */
        fresh();word(base,0x4e800020);if(!build(base,&b))return false;
        eff={};ppc_jit_aarch64_invalidate_range_profiled(line,line+32,&eff);
        if(!check(eff.blocks_invalidated==0&&(!opt||eff.blocks_scanned==0)&&ppc_jit_aarch64_has_block(base),"flush-reuse"))return false;
        /* Pool-limit rollover drops metadata without requiring old owner PCs
         * to be overwritten. Exercise the actual rollover seam as well. */
        fresh();ppc_jit_aarch64_test_set_block_pool_limit(2);
        word(line,0x4e800020);word(base,0x4e800020);word(base+4,0x4e800020);
        bool rolled=build(line,&t)&&build(base,&b)&&build(base+4,&b);
        ppc_jit_aarch64_test_set_block_pool_limit(-1);
        eff={};ppc_jit_aarch64_invalidate_range_profiled(line,line+32,&eff);
        if(!check(rolled&&!ppc_jit_aarch64_has_block(line)&&eff.blocks_invalidated==0&&(!opt||eff.blocks_scanned==0),"metadata-rollover"))return false;
        ppc_jit_aarch64_flush();ppc_jit_aarch64_set_rom_range(0,0,NULL);
        fprintf(stderr,"[JIT-RETRY-LINE-SELFTEST] PASS opt=%u native=1 overlap=1 chain=1 replacement=1 overflow=1 flush=1\n",opt);
    }

	/*
	 * Clean-room JIT SMC edge matrix, IRQ-sleep jump-cache check, and crash-resilient
	 * guest-testbench pre-commit journal (WA-5).
	 *
	 * Behavioral/contract inspiration (Tier 2, zero code copied): Ptolemy v1.0-gold
	 * (dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
	 * guest/antiochus/cpu/smc.py, tests/jit-irq-flush.c, guest/antiochus/os9/main.c,
	 * GPL-2.0-or-later):
	 *   - Immediate post-IRQ-flush jump-cache zeroing check on first re-entry.
	 */
	{
		const uint32 rom_base = 0x50000000u;
		const uint32 rom_sz = 0x00400000u;
		uint8 *rom = (uint8 *)calloc(1, rom_sz);
		if (!rom) {
			fprintf(stderr, "[JIT-CHAIN-SELFTEST] FAIL phase=irq-sleep-flush reason=oom\n");
			return false;
		}
		auto put_rom = [rom, rom_base](uint32 pc, uint32 word) {
			uint8 *p = rom + (pc - rom_base);
			p[0] = (uint8)(word >> 24);
			p[1] = (uint8)(word >> 16);
			p[2] = (uint8)(word >> 8);
			p[3] = (uint8)word;
		};

		const uint32 rom_tgt = rom_base + 0x00200000u;
		const uint32 rom_w = rom_tgt + 0x100u;
		const uint32 ram_src = RAMBase + 0x7000u;
		const uint32 ram_tgt = RAMBase + 0x7100u;
		const uint32 ram_w = RAMBase + 0x7300u;
		const uint32 ram_call = RAMBase + 0x7200u;
		const char *fc_env = getenv("NS_JIT_BLOCK_FRONT_CACHE");
		const bool front_on = !fc_env || strcmp(fc_env, "0") != 0;

		/* Clear forced diagnostic observer mask and arm physical (IR=0) XLATE + ROM aperture
		 * so both g_direct_rom and s_jit_bc_front_flat_block (IR=0 RAM indirect blr) are live;
		 * restore all globals on every return path. */
		volatile uint64_t *obs_mask = const_cast<volatile uint64_t *>(ns_dispatch_observe_mask_addr());
		const uint64_t saved_obs_mask = *obs_mask;
		const uint32 saved_armed = ns_xlate_armed;
		const uint32 saved_req = ns_xlate_requested;
		const uint32 saved_ap_base = ns_xlate_rom_area_base;
		const uint32 saved_ap_size = ns_xlate_rom_area_size;
		auto *irq_regs = static_cast<powerpc_registers *>(cpu->regs_for_jit());
		const uint32 saved_msr = irq_regs->msr;
		*obs_mask = 0;
		ns_xlate_armed = 1;
		ns_xlate_requested = 1;
		ns_xlate_rom_area_base = rom_base;
		ns_xlate_rom_area_size = rom_sz;
		cpu->set_msr_for_test(saved_msr & ~0x20u); /* MSR[IR] = 0 */
		auto cleanup = [cpu, rom, obs_mask, saved_obs_mask, saved_armed, saved_req,
		                saved_ap_base, saved_ap_size, saved_msr]() {
			ppc_jit_aarch64_set_rom_range(0, 0, NULL);
			ns_xlate_armed = saved_armed;
			ns_xlate_requested = saved_req;
			ns_xlate_rom_area_base = saved_ap_base;
			ns_xlate_rom_area_size = saved_ap_size;
			cpu->set_msr_for_test(saved_msr);
			*obs_mask = saved_obs_mask;
			ppc_jit_aarch64_flush();
			free(rom);
		};
		auto kcompile = [test_ram, &compile_block](uint32 pc, ppc_jit_block *block) {
			const uint32 k0 = pc & 0xfffff000u;
			ppc_jit_aarch64_xlate_prepare(pc, k0, test_ram + (k0 - RAMBase));
			const bool ok = compile_block(pc, block);
			ppc_jit_aarch64_xlate_done(pc, k0);
			return ok;
		};

		ppc_jit_aarch64_flush();
		ppc_jit_aarch64_set_rom_range(rom_base, rom_sz, rom);
		put_word(0x7000u, 0x4e800020u); /* blr (indirect lookup for ROM target) */
		put_rom(rom_tgt + 0u, 0x38600011u); /* li r3, 0x11 */
		put_rom(rom_tgt + 4u, 0x48000000u | ((rom_w - (rom_tgt + 4u)) & 0x03fffffcu));
		put_word(0x7100u, 0x38600033u); /* li r3, 0x33 */
		put_word(0x7104u, 0x48000000u | ((ram_w - ram_tgt - 4u) & 0x03fffffcu));
		put_word(0x7200u, 0x4e800020u); /* blr (indirect lookup for RAM target) */

		ppc_jit_block rom_tgt_blk = {}, ram_src_blk = {};
		ppc_jit_block ram_tgt_blk = {}, ram_call_blk = {};
		if (!compile_block(rom_tgt, &rom_tgt_blk) ||
		    !kcompile(ram_tgt, &ram_tgt_blk) ||
		    !kcompile(ram_src, &ram_src_blk) ||
		    !kcompile(ram_call, &ram_call_blk)) {
			fprintf(stderr, "[JIT-CHAIN-SELFTEST] FAIL phase=irq-sleep-flush reason=compile\n");
			cleanup();
			return false;
		}

		/* Warm g_direct_rom and s_jit_bc_front_flat_block via real indirect blr probes. */
		cpu->reset_spcflags_for_test();
		reset_state(ram_src, rom_tgt);
		ppc_jit_invoke((ppc_jit_entry_fn)(void *)ram_src_blk.code, cpu->regs_for_jit());
		if (reg32(powerpc_registers::PC) != rom_w || reg32(powerpc_registers::GPR(3)) != 0x11u) {
			fprintf(stderr, "[JIT-CHAIN-SELFTEST] FAIL phase=irq-sleep-flush reason=warm-rom pc=%08x r3=%08x\n",
			        reg32(powerpc_registers::PC), reg32(powerpc_registers::GPR(3)));
			cleanup();
			return false;
		}

		cpu->reset_spcflags_for_test();
		reset_state(ram_call, ram_tgt);
		ppc_jit_invoke((ppc_jit_entry_fn)(void *)ram_call_blk.code, cpu->regs_for_jit());
		if (front_on) {
			if (reg32(powerpc_registers::PC) != ram_w ||
			    reg32(powerpc_registers::GPR(3)) != 0x33u ||
			    ppc_jit_aarch64_lookup_fast(ram_tgt) == NULL) {
				fprintf(stderr, "[JIT-CHAIN-SELFTEST] FAIL phase=irq-sleep-flush reason=warm-ram pc=%08x r3=%08x fast=%p\n",
				        reg32(powerpc_registers::PC), reg32(powerpc_registers::GPR(3)),
				        (void *)ppc_jit_aarch64_lookup_fast(ram_tgt));
				cleanup();
				return false;
			}
		} else if (reg32(powerpc_registers::PC) != ram_tgt ||
		           ppc_jit_aarch64_lookup_fast(ram_tgt) == NULL) {
			fprintf(stderr, "[JIT-CHAIN-SELFTEST] FAIL phase=irq-sleep-flush reason=warm-ram-frontoff pc=%08x fast=%p\n",
			        reg32(powerpc_registers::PC), (void *)ppc_jit_aarch64_lookup_fast(ram_tgt));
			cleanup();
			return false;
		}

		/* Mutate both targets in-place (no icbi) and flush inside a nested IRQ scope. */
		put_rom(rom_tgt + 0u, 0x38600022u); /* li r3, 0x22 */
		put_word(0x7100u, 0x38600044u);     /* li r3, 0x44 */
		int nested_depth = 0;
		cpu->test_run_at_depth(1, [&]() {
			cpu->test_run_at_depth(2, [&]() {
				nested_depth = cpu->current_execute_depth();
				ppc_jit_aarch64_flush();
				cpu->invalidate_cache();
			});
		});

		/* Immediately after IRQ return (before any recompile): block & front lookups must be zeroed. */
		if (nested_depth != 2 ||
		    ppc_jit_aarch64_has_block(rom_tgt) ||
		    ppc_jit_aarch64_has_block(ram_tgt) ||
		    ppc_jit_aarch64_has_block(ram_src) ||
		    ppc_jit_aarch64_has_block(ram_call) ||
		    ppc_jit_aarch64_lookup_fast(rom_tgt) != NULL ||
		    ppc_jit_aarch64_lookup_fast(ram_tgt) != NULL ||
		    ppc_jit_aarch64_lookup_fast(ram_call) != NULL) {
			fprintf(stderr, "[JIT-CHAIN-SELFTEST] FAIL phase=irq-sleep-flush reason=not-zeroed depth=%d\n",
			        nested_depth);
			cleanup();
			return false;
		}

		/* Recompile ONLY callers (ram_src, ram_call); targets remain uncompiled so both indirect
		 * jump-caches (g_direct_rom and s_jit_bc_front_flat_block) MUST miss (no stale 0x11/0x33). */
		if (!kcompile(ram_src, &ram_src_blk) ||
		    !kcompile(ram_call, &ram_call_blk)) {
			fprintf(stderr, "[JIT-CHAIN-SELFTEST] FAIL phase=irq-sleep-flush reason=recompile-callers\n");
			cleanup();
			return false;
		}
		cpu->reset_spcflags_for_test();
		reset_state(ram_src, rom_tgt);
		ppc_jit_invoke((ppc_jit_entry_fn)(void *)ram_src_blk.code, cpu->regs_for_jit());
		if (reg32(powerpc_registers::PC) != rom_tgt || reg32(powerpc_registers::GPR(3)) != 0u) {
			fprintf(stderr, "[JIT-CHAIN-SELFTEST] FAIL phase=irq-sleep-flush reason=stale-rom-jc pc=%08x r3=%08x\n",
			        reg32(powerpc_registers::PC), reg32(powerpc_registers::GPR(3)));
			cleanup();
			return false;
		}
		cpu->reset_spcflags_for_test();
		reset_state(ram_call, ram_tgt);
		ppc_jit_invoke((ppc_jit_entry_fn)(void *)ram_call_blk.code, cpu->regs_for_jit());
		if (reg32(powerpc_registers::PC) != ram_tgt || reg32(powerpc_registers::GPR(3)) != 0u) {
			fprintf(stderr, "[JIT-CHAIN-SELFTEST] FAIL phase=irq-sleep-flush reason=stale-ram-jc pc=%08x r3=%08x\n",
			        reg32(powerpc_registers::PC), reg32(powerpc_registers::GPR(3)));
			cleanup();
			return false;
		}

		/* Recompile fresh targets (0x22 / 0x44) and callers cleanly; verify first post-IRQ indirect
		 * blr execution hits both fresh targets rather than stale pre-flush code. */
		if (!compile_block(rom_tgt, &rom_tgt_blk) ||
		    !kcompile(ram_tgt, &ram_tgt_blk) ||
		    !kcompile(ram_src, &ram_src_blk) ||
		    !kcompile(ram_call, &ram_call_blk)) {
			fprintf(stderr, "[JIT-CHAIN-SELFTEST] FAIL phase=irq-sleep-flush reason=recompile-fresh\n");
			cleanup();
			return false;
		}
		cpu->reset_spcflags_for_test();
		reset_state(ram_src, rom_tgt);
		ppc_jit_invoke((ppc_jit_entry_fn)(void *)ram_src_blk.code, cpu->regs_for_jit());
		if (reg32(powerpc_registers::PC) != rom_w || reg32(powerpc_registers::GPR(3)) != 0x22u) {
			fprintf(stderr, "[JIT-CHAIN-SELFTEST] FAIL phase=irq-sleep-flush reason=fresh-rom pc=%08x r3=%08x\n",
			        reg32(powerpc_registers::PC), reg32(powerpc_registers::GPR(3)));
			cleanup();
			return false;
		}

		cpu->reset_spcflags_for_test();
		reset_state(ram_call, ram_tgt);
		ppc_jit_invoke((ppc_jit_entry_fn)(void *)ram_call_blk.code, cpu->regs_for_jit());
		if (front_on) {
			if (reg32(powerpc_registers::PC) != ram_w || reg32(powerpc_registers::GPR(3)) != 0x44u) {
				fprintf(stderr, "[JIT-CHAIN-SELFTEST] FAIL phase=irq-sleep-flush reason=fresh-ram pc=%08x r3=%08x\n",
				        reg32(powerpc_registers::PC), reg32(powerpc_registers::GPR(3)));
				cleanup();
				return false;
			}
		} else {
			if (reg32(powerpc_registers::PC) != ram_tgt) {
				fprintf(stderr, "[JIT-CHAIN-SELFTEST] FAIL phase=irq-sleep-flush reason=fresh-ram-frontoff-miss pc=%08x\n",
				        reg32(powerpc_registers::PC));
				cleanup();
				return false;
			}
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)ram_tgt_blk.code, cpu->regs_for_jit());
			if (reg32(powerpc_registers::PC) != ram_w || reg32(powerpc_registers::GPR(3)) != 0x44u) {
				fprintf(stderr, "[JIT-CHAIN-SELFTEST] FAIL phase=irq-sleep-flush reason=fresh-ram-frontoff pc=%08x r3=%08x\n",
				        reg32(powerpc_registers::PC), reg32(powerpc_registers::GPR(3)));
				cleanup();
				return false;
			}
		}

		cleanup();
		fprintf(stderr, "[JIT-CHAIN-SELFTEST] irq-sleep-flush PASS\n");
	}
	return true;
}
#endif

/* Run a single opcode test vector (hex = space/comma/semicolon-separated 32-bit
 * PPC words). In single-vector mode this is fully self-contained: maps fresh test
 * RAM at a fixed guest address, creates a fresh CPU, executes (interp or JIT per
 * NS_TEST_JIT), emits the REGDUMP, then tears everything down. In batch mode
 * (s_in_batch) it reuses the persistent session resources and resets per-vector
 * state instead — see ns_test_session_end and the batch note in jit-test/run.sh. */
/* #2975 NS_TEST_HOST_QUIT_DEPTH fixture: a host quit (or a Cuda POWERDOWN) requested while a
 * nested execute() runs must not cut the nested routine short, and must still unwind the
 * outermost level once the nested routine has returned.  No guest, ROM or media.
 *
 * What runs for real: execute_macos_code() and execute_ppc() (their r1 frame, TVector, LR
 * trampoline and result handling), execute() one level deeper with its interpreter loop and
 * check_spcflags(), the depth decrement, RequestHostForceQuit() and the Cuda system-control
 * path (ns_pk_cuda_system_control, the same adapter the Cuda device calls).
 * Stand-ins (test-only, and why): the outer level is test_run_at_depth(1), because the
 * harness cannot run an EmulOp that calls back into the guest; "the outer level's next poll"
 * is test_check_spcflags_at_depth(1), the same function its loop calls; SheepMem's thunk
 * window is pointed into test RAM, because the opcode harness never runs SheepMem::Init.
 * execute_68k() is not run (it needs the ROM's 68k emulator); it wraps the same execute()
 * call with the same "restore r1 by arithmetic" shape.
 *
 * Routine R (nested, at depth 2): stwu r1,-32(r1); [handshake]; 65536-iteration bdnz loop
 * counting r4; li r3,0x1234; addi r1,r1,32; blr.  Completion means r3 == 0x1234 (the result),
 * r4 == 65536 (it ran to the end) and r1 equal to its value before the call.
 *   pre:    the request lands at depth 1 just before the nested entry (deterministic)
 *   thread: another thread requests while R spins on a handshake cell (mid-routine), then
 *           releases it; R still has 65536 polled iterations to run after that
 * Expected (fixed): R completes, then the depth-1 poll unwinds.  On origin/main the
 * nested level consumes the request: R is cut short and the depth-1 poll keeps running. */
struct NsHostQuitDepthSheepMemWindow : SheepMem {
	/* SheepMem's cursors are protected; a derived type may set them.  Test-only. */
	static void swap(uintptr &p, uintptr &d) { std::swap(proc, p); std::swap(data, d); }
};
extern void ns_pk_cuda_system_control(uint8 command);   /* main_unix.cpp */
extern "C" void ns_terminal_unwind_test_state(uint64_t *parked, uint64_t *reraised,
                                              uint64_t *honoured, int *park);   /* ppc-cpu.cpp */
extern "C" uint64_t ns_terminal_unwind_test_escalated(void);   /* ppc-cpu.cpp */
static bool ns_test_host_quit_depth(sheepshaver_cpu *cpu, uint8 *test_ram, size_t size)
{
	if (size < 0x00400000u) return false;
	const uint32 R = RAMBase + 0x00300000u;          /* routine */
	const uint32 CELL = RAMBase + 0x00310000u;       /* +0 ready, +4 ack */
	const uint32 TV = RAMBase + 0x00310100u;         /* TVector {R, toc 0} */
	const uint32 STACK = RAMBase + 0x00340000u;
	auto host = [&](uint32 a) { return test_ram + (a - RAMBase); };
	auto put = [&](uint32 a, uint32 w) {
		uint8 *p = host(a);
		p[0] = w >> 24; p[1] = w >> 16; p[2] = w >> 8; p[3] = w;
	};
	auto get = [&](uint32 a) {
		const uint32 v = __atomic_load_n((uint32 *)(void *)host(a), __ATOMIC_ACQUIRE);
		return __builtin_bswap32(v);
	};
	auto set_cell = [&](uint32 a, uint32 w) {
		__atomic_store_n((uint32 *)(void *)host(a), __builtin_bswap32(w), __ATOMIC_RELEASE);
	};
	auto seed = [&](bool handshake) {
		uint32 a = R;
		put(a, 0x9421ffe0u); a += 4;                          /* stwu r1,-32(r1) */
		put(a, 0x38800000u); a += 4;                          /* li r4,0 */
		if (handshake) {
			put(a, 0x3ca00000u | (CELL >> 16)); a += 4;      /* lis r5,CELL@h */
			put(a, 0x60a50000u | (CELL & 0xffffu)); a += 4;  /* ori r5,r5,CELL@l */
			put(a, 0x38c00001u); a += 4;                      /* li r6,1 */
			put(a, 0x90c50000u); a += 4;                      /* stw r6,0(r5): ready */
			put(a, 0x80e50004u); a += 4;                      /* wait: lwz r7,4(r5) */
			put(a, 0x2c070000u); a += 4;                      /* cmpwi r7,0 */
			put(a, 0x4182fff8u); a += 4;                      /* beq wait */
		}
		put(a, 0x3d000001u); a += 4;                          /* lis r8,1 (65536) */
		put(a, 0x7d0903a6u); a += 4;                          /* mtctr r8 */
		put(a, 0x38840001u); a += 4;                          /* loop: addi r4,r4,1 */
		put(a, 0x4200fffcu); a += 4;                          /* bdnz loop */
		put(a, 0x38601234u); a += 4;                          /* li r3,0x1234 */
		put(a, 0x38210020u); a += 4;                          /* addi r1,r1,32 */
		put(a, 0x4e800020u);                                  /* blr */
		put(TV, R); put(TV + 4, 0);
		set_cell(CELL, 0); set_cell(CELL + 4, 0);
	};
	bool ok = true;
	auto require = [&](bool c, const char *cs, const char *step) {
		if (!c) fprintf(stderr, "[HOST-QUIT-DEPTH-SELFTEST] FAIL case=%s step=%s\n", cs, step);
		ok = ok && c;
		return c;
	};
	uintptr win_proc = RAMBase + 0x00320000u, win_data = RAMBase + 0x00330000u;
	NsHostQuitDepthSheepMemWindow::swap(win_proc, win_data);
	enum Request { NONE, HOST_PRE, CUDA_PRE, HOST_THREAD };
	enum Entry { MACOS_CODE, PPC };
	struct Case { const char *name; Request req; Entry entry; };
	const Case cases[] = {
		{ "control-no-request",   NONE,        MACOS_CODE },
		{ "host-pre-macos-code",  HOST_PRE,    MACOS_CODE },
		{ "host-pre-ppc",         HOST_PRE,    PPC },
		{ "cuda-pre-macos-code",  CUDA_PRE,    MACOS_CODE },
		{ "host-thread-mid-routine", HOST_THREAD, MACOS_CODE },
	};
	uint64_t loop_parked0, loop_reraised0, loop_honoured0;
	int loop_park = 0;
	ns_terminal_unwind_test_state(&loop_parked0, &loop_reraised0, &loop_honoured0, &loop_park);
	for (const Case &c : cases) {
		const char *n = c.name;
		cpu->reset_spcflags_for_test();
		seed(c.req == HOST_THREAD);
		cpu->set_register(powerpc_registers::GPR(1), any_register(STACK));
		cpu->set_register(powerpc_registers::GPR(3), any_register(0u));
		cpu->set_register(powerpc_registers::GPR(4), any_register(0u));
		uint32 retval = 0;
		bool helper_saw_ready = true;
		std::thread helper;
		if (c.req == HOST_THREAD) {
			helper_saw_ready = false;
			helper = std::thread([&] {
				for (unsigned spin = 0; spin < 50000000u && !get(CELL); ++spin) { }
				helper_saw_ready = get(CELL) != 0;
				RequestHostForceQuit();
				set_cell(CELL + 4, 1);   /* after the request: R is still mid-routine */
			});
		}
		cpu->test_run_at_depth(1, [&] {
			if (c.req == HOST_PRE) RequestHostForceQuit();
			if (c.req == CUDA_PRE) ns_pk_cuda_system_control(0x0a);   /* CUDA_CMD_POWERDOWN */
			if (c.entry == MACOS_CODE) retval = cpu->execute_macos_code(TV, 0, NULL);
			else { cpu->execute_ppc(R); retval = cpu->ns_guest_gpr(3); }
		});
		if (helper.joinable()) helper.join();
		fprintf(stderr, "[HOST-QUIT-DEPTH-SELFTEST] case=%s result=%08x r4=%u r1_delta=%d\n", n,
		        retval, cpu->ns_guest_gpr(4), (int)(cpu->ns_guest_gpr(1) - STACK));
		require(helper_saw_ready, n, "helper-saw-routine-start");
		require(retval == 0x1234u, n, "nested-result-written");
		require(cpu->ns_guest_gpr(4) == 0x10000u, n, "nested-ran-to-end");
		require(cpu->ns_guest_gpr(1) == STACK, n, "r1-restored");
		/* The outermost level's next poll: unwind exactly when a request was made. */
		const bool keeps_running = cpu->test_check_spcflags_at_depth(1);
		require(keeps_running == (c.req == NONE), n,
		        c.req == NONE ? "depth1-keeps-running" : "depth1-unwinds-after-nested-return");
		if (ok) fprintf(stderr, "[HOST-QUIT-DEPTH-SELFTEST] case=%s PASS\n", n);
	}
	/* The flag rule itself (#2975), on the real check_spcflags and the real depth decrement. */
	auto *regs = static_cast<powerpc_registers *>(cpu->regs_for_jit());
	const uint32 TERM = SPCFLAG_CPU_TERMINAL_UNWIND, EXEC = SPCFLAG_CPU_EXEC_RETURN;
	uint64_t parked0, reraised0, honoured0, parked1, reraised1, honoured1;
	int park = 0;
	ns_terminal_unwind_test_state(&parked0, &reraised0, &honoured0, &park);
	/* each of the 4 request cases above: parked once, re-raised once, honoured once */
	require(parked0 - loop_parked0 == 4 && reraised0 - loop_reraised0 == 4 &&
	        honoured0 - loop_honoured0 == 4 && park == 0, "nested-counters", "park-reraise-honour-once-each");
	/* a trivial nested execute (R without the handshake) to return through the decrement */
	auto nested_return = [&] {
		seed(false);
		cpu->set_register(powerpc_registers::GPR(1), any_register(STACK));
		cpu->test_run_at_depth(1, [&] { (void)cpu->execute_macos_code(TV, 0, NULL); });
	};
	{
		const char *n = "rule-producers-set-terminal-bit";
		cpu->reset_spcflags_for_test();
		RequestHostForceQuit();
		require((regs->spcflags.get() & (TERM | EXEC)) == TERM, n, "host-quit-sets-terminal-not-exec-return");
		cpu->reset_spcflags_for_test();
		ns_pk_cuda_system_control(0x0a);
		require((regs->spcflags.get() & (TERM | EXEC)) == TERM, n, "cuda-powerdown-sets-terminal-not-exec-return");
		if (ok) fprintf(stderr, "[HOST-QUIT-DEPTH-SELFTEST] case=%s PASS\n", n);
	}
	{
		const char *n = "rule-depth1-honours-once";
		cpu->reset_spcflags_for_test();
		RequestHostForceQuit();
		require(cpu->test_check_spcflags_at_depth(1) == false, n, "depth1-unwinds");
		require((regs->spcflags.get() & TERM) == 0, n, "bit-cleared-when-honoured");
		require(cpu->test_check_spcflags_at_depth(1) == true, n, "not-honoured-twice");
		if (ok) fprintf(stderr, "[HOST-QUIT-DEPTH-SELFTEST] case=%s PASS\n", n);
	}
	{
		const char *n = "rule-deeper-parks-then-reraises";
		cpu->reset_spcflags_for_test();
		RequestHostForceQuit();
		require(cpu->test_check_spcflags_at_depth(2) == true, n, "depth2-keeps-running");
		ns_terminal_unwind_test_state(&parked1, &reraised1, &honoured1, &park);
		require((regs->spcflags.get() & TERM) == 0 && park == 1, n, "depth2-parks");
		require(cpu->test_check_spcflags_at_depth(3) == true, n, "depth3-keeps-running");
		require(cpu->test_check_spcflags_at_depth(1) == true, n, "parked-is-not-a-poll-wake");
		/* a deeper return (3 -> 2) leaves the request parked: re-raise only on reaching 1 */
		seed(false);
		cpu->set_register(powerpc_registers::GPR(1), any_register(STACK));
		cpu->test_run_at_depth(2, [&] { (void)cpu->execute_macos_code(TV, 0, NULL); });
		ns_terminal_unwind_test_state(&parked1, &reraised1, &honoured1, &park);
		require((regs->spcflags.get() & TERM) == 0 && park == 1, n, "still-parked-after-3-to-2");
		nested_return();   /* depth 2 -> 1 through execute()'s decrement */
		ns_terminal_unwind_test_state(&parked1, &reraised1, &honoured1, &park);
		require((regs->spcflags.get() & TERM) != 0 && park == 0, n, "reraised-on-return-to-depth1");
		require(cpu->test_check_spcflags_at_depth(1) == false, n, "depth1-unwinds");
		if (ok) fprintf(stderr, "[HOST-QUIT-DEPTH-SELFTEST] case=%s PASS\n", n);
	}
	{
		const char *n = "rule-deeper-exec-return-still-returns";
		cpu->reset_spcflags_for_test();
		regs->spcflags.set(TERM | EXEC);   /* the nested routine's own EXEC_RETURN + a quit */
		require(cpu->test_check_spcflags_at_depth(2) == false, n, "nested-level-returns");
		ns_terminal_unwind_test_state(&parked1, &reraised1, &honoured1, &park);
		require(park == 1 && (regs->spcflags.get() & (TERM | EXEC)) == 0, n, "quit-parked-exec-consumed");
		nested_return();
		require(cpu->test_check_spcflags_at_depth(1) == false, n, "depth1-unwinds");
		if (ok) fprintf(stderr, "[HOST-QUIT-DEPTH-SELFTEST] case=%s PASS\n", n);
	}
	{
		/* The rule cases: 2 parks, 2 re-raises, 3 honours (one per depth-1 unwind). */
		ns_terminal_unwind_test_state(&parked1, &reraised1, &honoured1, &park);
		fprintf(stderr, "[HOST-QUIT-DEPTH-SELFTEST] counters parked=%llu reraised=%llu honoured=%llu\n",
		        (unsigned long long)parked1, (unsigned long long)reraised1, (unsigned long long)honoured1);
		require(parked1 - parked0 == 2 && reraised1 - reraised0 == 2 && honoured1 - honoured0 == 3 &&
		        park == 0, "rule-counters", "rule-cases");
	}
	/* #2975 review M1: a nested routine that never returns.  R with the handshake spins on
	 * its ack cell, which only the watchdog below ever sets.  The first request parks; a
	 * further one ends one nested level (the old main behaviour for that level); the request
	 * stays parked and is re-raised when depth returns to 1.  `levels` = nested levels the
	 * stops must end: 1 runs R at depth 2 (requests 1-2 from another thread); 2 runs R at
	 * depth 3 (requests 1-2 from another thread end depth 3), then request 3 is seen by the
	 * real check_spcflags at depth 2, which stands in for the level-2 routine's next poll. */
	auto never_returns = [&](const char *n, int levels) {
		cpu->reset_spcflags_for_test();
		seed(true);
		cpu->set_register(powerpc_registers::GPR(1), any_register(STACK));
		cpu->set_register(powerpc_registers::GPR(3), any_register(0u));
		uint64_t p0, r0, h0, p1, r1, h1; int pk = 0;
		ns_terminal_unwind_test_state(&p0, &r0, &h0, &pk);
		const uint64_t e0 = ns_terminal_unwind_test_escalated();
		std::atomic<bool> returned(false), watchdog(false), parked_seen(false);
		std::thread helper([&] {
			auto wait = [&](auto pred) {
				for (unsigned i = 0; i < 500; ++i) { if (pred()) return true; usleep(10000); }
				return false;
			};
			wait([&] { return get(CELL) != 0; });
			RequestHostForceQuit();
			parked_seen = wait([&] { uint64_t a, b, c; int k; ns_terminal_unwind_test_state(&a, &b, &c, &k);
			                         return a > p0; });
			RequestHostForceQuit();
			if (!wait([&] { return returned.load(); })) {
				watchdog = true;            /* the second request did not end the level */
				set_cell(CELL + 4, 1);      /* release R so the fixture fails instead of hanging */
			}
		});
		uint32 retval = 0;
		cpu->test_run_at_depth(levels, [&] { retval = cpu->execute_macos_code(TV, 0, NULL); });
		returned = true;
		helper.join();
		require(parked_seen.load(), n, "first-request-parked");
		require(!watchdog.load(), n, "second-request-ended-the-level");
		require(retval != 0x1234u, n, "never-returning-routine-was-cut-short");
		require(ns_terminal_unwind_test_escalated() - e0 == 1, n, "one-escalation");
		ns_terminal_unwind_test_state(&p1, &r1, &h1, &pk);
		if (levels == 2) {
			require(pk == 1 && (regs->spcflags.get() & TERM) == 0 && r1 == r0, n, "3-to-2-keeps-it-parked");
			RequestHostForceQuit();      /* request 3, seen at depth 2 */
			require(cpu->test_check_spcflags_at_depth(2) == false, n, "third-request-ends-depth2");
			require(ns_terminal_unwind_test_escalated() - e0 == 2, n, "two-escalations");
			ns_terminal_unwind_test_state(&p1, &r1, &h1, &pk);
			require(pk == 1, n, "still-parked-for-depth1");
			nested_return();             /* the level-2 routine's return: 2 -> 1 */
			ns_terminal_unwind_test_state(&p1, &r1, &h1, &pk);
		}
		require(pk == 0 && r1 - r0 == 1 && (regs->spcflags.get() & TERM) != 0, n, "reraised-at-depth1");
		require(cpu->test_check_spcflags_at_depth(1) == false, n, "top-level-quits");
		require(p1 - p0 == 1, n, "parked-once");
		if (ok) fprintf(stderr, "[HOST-QUIT-DEPTH-SELFTEST] case=%s PASS\n", n);
	};
	never_returns("never-returns-two-requests", 1);
	never_returns("never-returns-three-deep-three-requests", 2);
	{
		const char *n = "jit-entry-poll";
		require(ppc_jit_aarch64_test_entry_poll_flag(test_ram, size, regs, TERM) == 1, n, "returns-for-terminal-bit");
		require(ppc_jit_aarch64_test_entry_poll_flag(test_ram, size, regs, EXEC) == 1, n, "returns-for-exec-return");
		require(ppc_jit_aarch64_test_entry_poll_flag(test_ram, size, regs, 1u << 11) == 0, n, "body-for-bit11");
		require(ppc_jit_aarch64_test_entry_poll_flag(test_ram, size, regs, 0) == 0, n, "body-for-no-flag");
		if (ok) fprintf(stderr, "[HOST-QUIT-DEPTH-SELFTEST] case=%s PASS\n", n);
	}
	NsHostQuitDepthSheepMemWindow::swap(win_proc, win_data);
	cpu->reset_spcflags_for_test();
	return ok;
}

/* Issue #205 Wave 1 NS_TEST_MIXEDMODE_CONTRACT: verify thunks.cpp routine
 * descriptors and sheepshaver_cpu::execute_macos_code(tvect, 2, args) across
 * interpreter (NS_USE_JIT=0) and AArch64 JIT (NS_USE_JIT=1) with a guest-owned
 * transition vector carrying a nonzero TOC and distinct caller TOC/r1. */
static bool ns_test_mixedmode_contract(sheepshaver_cpu *cpu, uint8 *test_ram, size_t size, const char *mode)
{
	if (size < 0x00400000u || !mode || !*mode)
		return false;
	const bool is_normal = strcmp(mode, "1") == 0;
	const bool is_mutate_toc = strcmp(mode, "mutate_toc") == 0;
	const bool is_swap_args = strcmp(mode, "swap_args") == 0;
	if (!is_normal && !is_mutate_toc && !is_swap_args) {
		fprintf(stderr, "[MIXEDMODE-CONTRACT-SELFTEST] REJECT unknown mode=%s\n", mode);
		return false;
	}

	const uint32 CALLEE = RAMBase + 0x00300000u;
	const uint32 OBS = RAMBase + 0x00310000u;
	const uint32 TV = RAMBase + 0x00310100u;
	const uint32 STACK = RAMBase + 0x00340000u;
	auto host = [&](uint32 a) { return test_ram + (a - RAMBase); };
	auto put = [&](uint32 a, uint32 w) {
		uint8 *p = host(a);
		p[0] = (w >> 24) & 0xffu; p[1] = (w >> 16) & 0xffu;
		p[2] = (w >> 8) & 0xffu; p[3] = w & 0xffu;
	};
	auto get = [&](uint32 a) {
		const uint8 *p = host(a);
		return (uint32(p[0]) << 24) | (uint32(p[1]) << 16) | (uint32(p[2]) << 8) | uint32(p[3]);
	};

	uintptr win_proc = RAMBase + 0x00320000u, win_data = RAMBase + 0x00330000u;
	NsHostQuitDepthSheepMemWindow::swap(win_proc, win_data);

	bool thunks_ok = false;
	bool rd_ok = false;
	if (ThunksInit()) {
		const uint32 ntvect = NativeTVECT(NATIVE_PATCH_NAME_REGISTRY);
		const uint32 nfunc = NativeFunction(NATIVE_PATCH_NAME_REGISTRY);
		const uint32 nrd = NativeRoutineDescriptor(NATIVE_PATCH_NAME_REGISTRY);
		thunks_ok = ntvect != 0 && nfunc != 0 && nrd != 0 &&
		            ReadMacInt32(ntvect) == nfunc &&
		            ReadMacInt32(ntvect + 4) == 0 &&
		            ReadMacInt16(nrd + offsetof(RoutineDescriptor, goMixedModeTrap)) == 0xAAFEu &&
		            ReadMacInt8(nrd + offsetof(RoutineDescriptor, version)) == 7 &&
		            ReadMacInt8(nrd + offsetof(RoutineDescriptor, routineRecords) + offsetof(RoutineRecord, ISA)) == 1 &&
		            ReadMacInt16(nrd + offsetof(RoutineDescriptor, routineRecords) + offsetof(RoutineRecord, routineFlags)) == 4 &&
		            ReadMacInt32(nrd + offsetof(RoutineDescriptor, routineRecords) + offsetof(RoutineRecord, procDescriptor)) == ntvect;
	}

	constexpr uint32 kTwoArgProcInfo = 0x000003F1u;
	{
		SheepRoutineDescriptor guest_rd(kTwoArgProcInfo, TV);
		const uint32 rd = guest_rd.addr();
		rd_ok = ReadMacInt16(rd + offsetof(RoutineDescriptor, goMixedModeTrap)) == 0xAAFEu &&
		        ReadMacInt8(rd + offsetof(RoutineDescriptor, version)) == 7 &&
		        ReadMacInt32(rd + offsetof(RoutineDescriptor, routineRecords) + offsetof(RoutineRecord, procInfo)) == kTwoArgProcInfo &&
		        ReadMacInt8(rd + offsetof(RoutineDescriptor, routineRecords) + offsetof(RoutineRecord, ISA)) == 1 &&
		        ReadMacInt16(rd + offsetof(RoutineDescriptor, routineRecords) + offsetof(RoutineRecord, routineFlags)) == 4 &&
		        ReadMacInt32(rd + offsetof(RoutineDescriptor, routineRecords) + offsetof(RoutineRecord, procDescriptor)) == TV;
	}

	// Build guest PPC callee: records r2, r3 (arg0), r4 (arg1), r1 into OBS,
	// computes retval = (arg0 ^ arg1) + (r2 & 0xffff), clobbers r2/r4/r5, returns.
	uint32 a = CALLEE;
	put(a, 0x3d400000u | (OBS >> 16)); a += 4;       // lis r10, OBS@h
	put(a, 0x614a0000u | (OBS & 0xffffu)); a += 4;   // ori r10, r10, OBS@l
	put(a, 0x904a0000u); a += 4;                     // stw r2, 0(r10)
	put(a, 0x906a0004u); a += 4;                     // stw r3, 4(r10)
	put(a, 0x908a0008u); a += 4;                     // stw r4, 8(r10)
	put(a, 0x902a000cu); a += 4;                     // stw r1, 12(r10)
	put(a, 0x7c6b2278u); a += 4;                     // xor r11, r3, r4
	put(a, 0x704cffffu); a += 4;                     // andi. r12, r2, 0xffff
	put(a, 0x7c6b6214u); a += 4;                     // add r3, r11, r12
	put(a, 0x3c40deadu); a += 4;                     // lis r2, 0xDEAD
	put(a, 0x6042beefu); a += 4;                     // ori r2, r2, 0xBEEF
	put(a, 0x3c80bad0u); a += 4;                     // lis r4, 0xBAD0
	put(a, 0x60840004u); a += 4;                     // ori r4, r4, 0x0004
	put(a, 0x38a05555u); a += 4;                     // li r5, 0x5555
	put(a, 0x4e800020u);                             // blr

	constexpr uint32 kCalleeToc = 0xCAFEBABEu;
	constexpr uint32 kCallerToc = 0x11223344u;
	constexpr uint32 kArg0 = 0x13572468u;
	constexpr uint32 kArg1 = 0x24681357u;
	constexpr uint32 kCallerR3 = 0xAAAA0003u;
	constexpr uint32 kCallerR4 = 0xBBBB0004u;

	const uint32 tv_toc = is_mutate_toc ? (kCalleeToc ^ 0x00000001u) : kCalleeToc;
	put(TV, CALLEE);
	put(TV + 4, tv_toc);
	for (uint32 off = 0; off < 16; off += 4)
		put(OBS + off, 0);

	uint32 call_args[2] = { kArg0, kArg1 };
	if (is_swap_args)
		std::swap(call_args[0], call_args[1]);

	cpu->reset_spcflags_for_test();
	cpu->set_register(powerpc_registers::GPR(1), any_register(STACK));
	cpu->set_register(powerpc_registers::GPR(2), any_register(kCallerToc));
	cpu->set_register(powerpc_registers::GPR(3), any_register(kCallerR3));
	cpu->set_register(powerpc_registers::GPR(4), any_register(kCallerR4));

	uint32 retval = cpu->execute_macos_code(TV, 2, call_args);

	const uint32 obs_r2 = get(OBS + 0);
	const uint32 obs_arg0 = get(OBS + 4);
	const uint32 obs_arg1 = get(OBS + 8);
	const uint32 obs_r1 = get(OBS + 12);
	const uint32 caller_r1 = cpu->ns_guest_gpr(1);
	const uint32 caller_r2 = cpu->ns_guest_gpr(2);
	const uint32 caller_r3 = cpu->ns_guest_gpr(3);
	const uint32 caller_r4 = cpu->ns_guest_gpr(4);
	const uint32 expected_ret = (kArg0 ^ kArg1) + (kCalleeToc & 0xffffu);

	const char *uj = getenv("NS_USE_JIT");
	const bool jit_expected = !(uj && strcmp(uj, "0") == 0);
	bool native_block = false;
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	native_block = ppc_jit_aarch64_has_block(CALLEE);
	const bool jit_lane_ok = (native_block == jit_expected);
#else
	const bool jit_lane_ok = true;
#endif

	const bool contract_ok = thunks_ok && rd_ok && jit_lane_ok &&
	                         obs_r2 == kCalleeToc &&
	                         obs_arg0 == kArg0 &&
	                         obs_arg1 == kArg1 &&
	                         obs_r1 == STACK - 64u &&
	                         retval == expected_ret &&
	                         caller_r2 == kCallerToc &&
	                         caller_r1 == STACK &&
	                         caller_r3 == kCallerR3 &&
	                         caller_r4 == kCallerR4;

	fprintf(stderr,
	        "[MIXEDMODE-CONTRACT] mode=%s jit=%d native_block=%d thunks_ok=%d rd_ok=%d "
	        "callee_r2=%08x arg0=%08x arg1=%08x callee_r1=%08x retval=%08x "
	        "caller_r2=%08x caller_r1=%08x caller_r3=%08x caller_r4=%08x\n",
	        mode, jit_expected ? 1 : 0, native_block ? 1 : 0,
	        thunks_ok ? 1 : 0, rd_ok ? 1 : 0,
	        obs_r2, obs_arg0, obs_arg1, obs_r1, retval,
	        caller_r2, caller_r1, caller_r3, caller_r4);

	ThunksExit();
	NsHostQuitDepthSheepMemWindow::swap(win_proc, win_data);
	cpu->reset_spcflags_for_test();
	return contract_ok;
}

/* #2985 NS_TEST_CPU_LIFETIME fixture: a stop request or interrupt kick from another thread
 * while exit_emul_ppc() deletes the CPU object.  No guest, ROM or media.
 *
 * What runs for real: exit_emul_ppc() (the same function Quit() calls) on the harness CPU,
 * and every cross-thread entry point that reaches the CPU object, called from a second
 * thread: the stop requests (ns_request_cpu_exec_return, RequestHostForceQuit), the
 * interrupt kick (TriggerInterrupt), the other request seams and the read-only accessors
 * that device models call.
 * Deterministic interleaving (test-only): exit_emul_ppc() calls s_cpu_teardown_test_hook at
 * a fixed point, and the hook makes the main thread wait there until the second thread has
 * made every call.  "window" puts that point after the delete: every entry point must then
 * see no CPU.  "hold" has the second thread take NsCpuRef BEFORE teardown starts and keep it:
 * teardown must withdraw the CPU from new callers at once, yet must not delete the object
 * until the holder lets go (the holder then still calls into a live object).  ns_request_cpu_state_snapshot() and the accessors report in their return
 * value whether they reached the object, which is the in-band witness; the runner also
 * runs this under libgmalloc, where touching the freed object faults.
 * Says nothing about how often a request lands in the window during a boot. */
extern void exit_emul_ppc(void);
extern void exit_emul_ppc_fatal(void);
extern "C" unsigned ns_m18_cpu_execute_depth(void);
extern "C" uint32_t ns_m18_usb_guest_gpr(unsigned index);
extern "C" void SheepJitFlushRequest(void);
static std::atomic<int> s_cpu_lifetime_go(0), s_cpu_lifetime_done(0);
static std::atomic<unsigned> s_cpu_lifetime_reached(0);
static std::atomic<int> s_cpu_lifetime_hook_hits(0);
static void ns_cpu_lifetime_requests_once(void)
{
	unsigned reached = 0;
	/* Return-value witnesses: each is nonzero only when the call read a CPU object. */
	reached += ns_request_cpu_state_snapshot() != 0;
	reached += ns_m18_cpu_execute_depth() != 0;
	reached += ns_m18_usb_guest_gpr(32) != 0;
	reached += NsDisplayResizeOuterDepth() != 0;
	{
		char regs[4096];
		ns_dump_registers_json(regs, sizeof regs);   /* RPC dump-registers (#2985 follow-up) */
		reached += strstr(regs, "CPU not initialized") == NULL;
	}
	/* Void producers: under libgmalloc a call through the freed object faults. */
	ns_request_cpu_exec_return();
	RequestHostForceQuit();
	TriggerInterrupt();
	SheepJitFlushRequest();
	ns_request_cpu_clock_checkpoint();
	ns_request_cpu_virt_events();
	(void)ns_m18_guest_pc_ppc();
	(void)ns_m18_guest_pc_68k();
	(void)ns_m18_guest_lr_ppc();
	(void)ns_m18_guest_msr_ppc();
	s_cpu_lifetime_reached.store(reached);
}
static std::atomic<int> s_cpu_lifetime_unpublished(0), s_cpu_lifetime_deleted(0);
static std::atomic<int> s_cpu_lifetime_leaked(0);   /* the LEAKED hook point fired */
static std::atomic<int> s_cpu_lifetime_new_caller_reached(-1);
static void ns_cpu_lifetime_hold_hook(int point)
{
	if (point == NS_CPU_TEARDOWN_UNPUBLISHED) {
		/* A caller arriving now (this thread stands in for one) must already see no CPU. */
		s_cpu_lifetime_new_caller_reached.store(ns_request_cpu_state_snapshot());
		s_cpu_lifetime_unpublished.store(1);
	}
	if (point == NS_CPU_TEARDOWN_AFTER_DELETE)
		s_cpu_lifetime_deleted.store(1);
	if (point == NS_CPU_TEARDOWN_LEAKED)
		s_cpu_lifetime_leaked.store(1);
}
/* #2985 follow-up "ordering": a guard paused between counting itself and reading the pointer.
 * The pause lasts until teardown has unpublished and then either deleted (which the correct
 * order makes impossible while we are counted) or 300 ms passed. */
static std::atomic<int> s_cpu_lifetime_paused(0);
static void ns_cpu_lifetime_ordering_pause(void)
{
	s_cpu_lifetime_paused.store(1);
	for (unsigned i = 0; i < 5000 && !s_cpu_lifetime_unpublished.load(); ++i)
		usleep(1000);
	for (unsigned i = 0; i < 300 && !s_cpu_lifetime_deleted.load(); ++i)
		usleep(1000);
}
extern "C" void ns_dump_registers_json(char *buf, int bufsz);
static void ns_cpu_lifetime_window_hook(int point)
{
	if (point != NS_CPU_TEARDOWN_AFTER_DELETE) return;
	s_cpu_lifetime_hook_hits.fetch_add(1);
	s_cpu_lifetime_go.store(1);
	/* Bounded: the requester makes a fixed list of calls; 5 s covers a loaded host. */
	for (unsigned i = 0; i < 5000 && !s_cpu_lifetime_done.load(); ++i)
		usleep(1000);
}
static bool ns_test_cpu_lifetime(sheepshaver_cpu *cpu, const char *mode)
{
	bool ok = true;
	auto require = [&](bool cond, const char *what) {
		if (!cond) { ok = false; fprintf(stderr, "[CPU-LIFETIME-SELFTEST] case=%s FAIL %s\n", mode, what); }
	};
	if (strcmp(mode, "window") != 0 && strcmp(mode, "hold") != 0 && strcmp(mode, "ordering") != 0 &&
	    strcmp(mode, "bound") != 0 && strcmp(mode, "cycle") != 0 && strcmp(mode, "fatal") != 0) {
		require(false, "unknown-mode");
		return false;
	}
	/* Liveness control: before teardown the same calls must reach the CPU. */
	require(ns_request_cpu_state_snapshot() == 1, "control-snapshot-reaches-live-cpu");
	require(ns_cpu_fault_snapshot_for_test() == cpu, "control-fault-snapshot-reaches-live-cpu");
	/* #3018 item 3: exercise additional CPU-thread-owned entry points on the owner
	 * thread so -DNS_CPU_THREAD_ASSERT=1 exercises more than exit_emul_ppc alone. */
	FlushCodeCache(RAMBase, RAMBase + 64);
	(void)SheepExcDeliverPending();
	(void)SheepExcDeliverExtInjection();
	(void)SheepExcDeliverDecInjection();
	ns_chrp_transition_later_from_glue();
	{
		uint32 dummy_vec = 0;
		(void)SheepExcProgramTrapLatched(0, 0, 0, 0, &dummy_vec);
	}
#if NS_CPU_THREAD_ASSERT
	{
		/* Positive control for the thread-identity check: it must call this thread the owner
		 * and a fresh thread not, or a "violations=0" from it would mean nothing. */
		bool foreign_is_owner = true;
		std::thread other([&] { foreign_is_owner = ns_cpu_thread_is_owner_for_test(); });
		other.join();
		const bool detects = ns_cpu_thread_is_owner_for_test() && !foreign_is_owner;
		fprintf(stderr, "[CPU-THREAD-ASSERT] positive-control owner=%d foreign=%d\n",
		        ns_cpu_thread_is_owner_for_test() ? 1 : 0, foreign_is_owner ? 1 : 0);
		require(detects, "thread-assert-tells-owner-from-foreign-thread");
	}
#endif
	cpu->reset_spcflags_for_test();
	if (strcmp(mode, "fatal") == 0) {
		/* #3018 item 1: fatal guest-fault teardown runs on a non-owner (crash-handling)
		 * thread while the CPU thread is suspended and an NsCpuRef holder may be active.
		 * exit_emul_ppc_fatal() must unpublish s_cpu_shared immediately, skip the 5 s
		 * quiesce wait and the cross-thread delete, and emit 0 NS_CPU_THREAD_ASSERT
		 * violations. */
		std::atomic<int> holding(0), release(0);
		int used_after_teardown = 0;
		std::thread holder([&] {
			struct Ctx { std::atomic<int> *holding, *release; int *used; } ctx = { &holding, &release, &used_after_teardown };
			ns_cpu_test_with_ref(false, [](sheepshaver_cpu *r, void *p) {
				Ctx *c = (Ctx *)p;
				c->holding->store(1);
				for (unsigned i = 0; i < 2000 && !c->release->load(); ++i) usleep(1000);
				if (r) { r->request_exec_return(); *c->used = 1; }
			}, &ctx);
		});
		while (!holding.load()) usleep(100);
		const unsigned leaked0 = ns_cpu_leaked_total_for_test();
		uint64_t waited = 0;
		sheepshaver_cpu *snap_after = cpu;
		int req_after = -1;
		std::thread crash_thread([&] {
			ns_cpu_set_teardown_test_hook(ns_cpu_lifetime_hold_hook);
			const uint64_t t0 = ns_cpu_monotonic_ms_for_test();
			exit_emul_ppc_fatal();
			waited = ns_cpu_monotonic_ms_for_test() - t0;
			ns_cpu_set_teardown_test_hook(NULL);
			snap_after = ns_cpu_fault_snapshot_for_test();
			req_after = ns_request_cpu_state_snapshot();
		});
		crash_thread.join();
		const bool snap_null = (snap_after == NULL && ns_cpu_fault_snapshot_for_test() == NULL);
		release.store(1);
		holder.join();
		/* Object stayed allocated for the suspended owner thread as well (under
		 * libgmalloc a freed object faults here). */
		cpu->reset_spcflags_for_test();
		fprintf(stderr, "[CPU-LIFETIME-SELFTEST] case=%s waited_ms=%llu snap_null=%d "
		        "unpublished=%d deleted_hook=%d leaked_hook=%d new_caller_reached=%d "
		        "req_after=%d used_after_teardown=%d\n", mode,
		        (unsigned long long)waited, snap_null ? 1 : 0,
		        s_cpu_lifetime_unpublished.load(), s_cpu_lifetime_deleted.load(),
		        s_cpu_lifetime_leaked.load(), s_cpu_lifetime_new_caller_reached.load(),
		        req_after, used_after_teardown);
		require(waited < 500, "fatal-teardown-returns-without-quiesce-stall");
		require(snap_null, "fatal-teardown-unpublishes-fault-snapshot");
		require(s_cpu_lifetime_unpublished.load() == 1, "fatal-teardown-unpublished-hook");
		require(s_cpu_lifetime_new_caller_reached.load() == 0, "new-caller-sees-no-cpu-after-fatal-unpublish");
		require(req_after == 0, "cross-thread-request-sees-no-cpu-after-fatal-unpublish");
		require(s_cpu_lifetime_deleted.load() == 0, "fatal-teardown-skips-delete");
		require(s_cpu_lifetime_leaked.load() == 0, "fatal-teardown-does-not-hit-quiesce-refusal");
		require(ns_cpu_leaked_total_for_test() == leaked0, "fatal-teardown-does-not-count-quiesce-leak");
		require(used_after_teardown == 1, "held-ref-still-reaches-live-cpu-object");
#if NS_CPU_THREAD_ASSERT
		require(ns_cpu_thread_violations_for_test() == 0, "fatal-teardown-zero-thread-assert-violations");
#endif
		if (ok) fprintf(stderr, "[CPU-LIFETIME-SELFTEST] case=%s PASS\n", mode);
		return ok;
	}
	if (strcmp(mode, "ordering") == 0) {
		/* The guard counts itself BEFORE it reads the pointer.  The holder pauses between the
		 * two steps while the main thread tears down: teardown must wait for it (it is
		 * counted) and the holder must then read NULL.  With the steps swapped the holder
		 * reads the live CPU, teardown sees a zero count and deletes it under the holder. */
		sheepshaver_cpu *got = (sheepshaver_cpu *)1;
		int deleted_when_resumed = -1;
		ns_cpu_set_ordering_pause_hook(ns_cpu_lifetime_ordering_pause);
		std::thread holder([&] {
			struct Ctx { sheepshaver_cpu **got; int *deleted_when_resumed; } ctx = { &got, &deleted_when_resumed };
			ns_cpu_test_with_ref(true, [](sheepshaver_cpu *r, void *p) {
				Ctx *c = (Ctx *)p;
				*c->got = r;
				*c->deleted_when_resumed = s_cpu_lifetime_deleted.load();
				if (r)
					r->request_exec_return();   /* under libgmalloc: faults if deleted */
			}, &ctx);
		});
		while (!s_cpu_lifetime_paused.load()) usleep(100);
		ns_cpu_set_teardown_test_hook(ns_cpu_lifetime_hold_hook);
		exit_emul_ppc();
		ns_cpu_set_teardown_test_hook(NULL);
		holder.join();
		fprintf(stderr, "[CPU-LIFETIME-SELFTEST] case=%s holder_got_cpu=%d deleted_when_resumed=%d "
		        "deleted=%d\n", mode, got != NULL, deleted_when_resumed, s_cpu_lifetime_deleted.load());
		require(deleted_when_resumed == 0, "no-delete-while-a-counted-caller-is-paused");
		require(got == NULL, "counted-caller-reads-null-after-unpublish");
		require(s_cpu_lifetime_deleted.load() == 1, "deleted-after-release");
		if (ok) fprintf(stderr, "[CPU-LIFETIME-SELFTEST] case=%s PASS\n", mode);
		return ok;
	}
	if (strcmp(mode, "bound") == 0) {
		/* A caller that does not leave the guard during teardown: the wait must end at the
		 * bound with one refusal line, and the object must NOT be deleted (the holder still
		 * uses it afterwards; under libgmalloc that faults if it was freed).
		 * #2985 residue (4): the delete and leak branches now fire distinct hook points, so the
		 * plain arm sees a delete too (deleted_hook=1), not only the libgmalloc arm.
		 * #2985 residue (5): the wait must back off into sleeps (sleeps > 0, and few enough
		 * iterations that it cannot have spun on sched_yield for the whole bound).
		 * The holder lets go by itself after 2 s, so a teardown with no bound finishes (and is
		 * scored by assertion: waited >= 2 s, deleted) instead of hanging the runner. */
		std::atomic<int> holding(0), release(0);
		int used_after_teardown = 0;
		std::thread holder([&] {
			struct Ctx { std::atomic<int> *holding, *release; int *used; } ctx = { &holding, &release, &used_after_teardown };
			ns_cpu_test_with_ref(false, [](sheepshaver_cpu *r, void *p) {
				Ctx *c = (Ctx *)p;
				c->holding->store(1);
				for (unsigned i = 0; i < 2000 && !c->release->load(); ++i) usleep(1000);
				if (r) { r->request_exec_return(); *c->used = 1; }
			}, &ctx);
		});
		while (!holding.load()) usleep(100);
		const unsigned leaked0 = ns_cpu_leaked_total_for_test();
		ns_cpu_set_quiesce_bound_ms_for_test(300);
		ns_cpu_set_teardown_test_hook(ns_cpu_lifetime_hold_hook);
		const uint64_t t0 = ns_cpu_monotonic_ms_for_test();
		exit_emul_ppc();
		const uint64_t waited = ns_cpu_monotonic_ms_for_test() - t0;
		ns_cpu_set_teardown_test_hook(NULL);
		ns_cpu_set_quiesce_bound_ms_for_test(5000);
		const unsigned iters = ns_cpu_quiesce_last_iters_for_test(), sleeps = ns_cpu_quiesce_last_sleeps_for_test();
		const bool hidden = ns_cpu_both_views_null_for_test() &&
		                    ns_request_cpu_state_snapshot() == 0;
		release.store(1);
		holder.join();
		fprintf(stderr, "[CPU-LIFETIME-SELFTEST] case=%s waited_ms=%llu leaked=%u deleted_hook=%d "
		        "leaked_hook=%d used_after_teardown=%d wait_iters=%u wait_sleeps=%u\n", mode,
		        (unsigned long long)waited, ns_cpu_leaked_total_for_test() - leaked0,
		        s_cpu_lifetime_deleted.load(), s_cpu_lifetime_leaked.load(), used_after_teardown,
		        iters, sleeps);
		require(waited >= 300 && waited < 1500, "wait-ends-at-the-bound");
		require(ns_cpu_leaked_total_for_test() - leaked0 == 1, "one-refusal-counted");
		require(s_cpu_lifetime_deleted.load() == 0, "refused-teardown-does-not-delete");
		require(s_cpu_lifetime_leaked.load() == 1, "refused-teardown-reports-the-leak");
		require(hidden, "cpu-hidden-from-new-callers-after-refusal");
		require(used_after_teardown == 1, "holder-still-has-a-live-object");
		/* 300 ms at <= 1 ms per sleep is ~300 sleeps plus 16 yields; a spin on sched_yield
		 * alone runs tens of thousands of iterations in the same time. */
		require(sleeps > 0, "wait-backs-off-into-sleeps");
		require(iters < 2000, "wait-does-not-spin-for-the-whole-bound");
		if (ok) fprintf(stderr, "[CPU-LIFETIME-SELFTEST] case=%s PASS\n", mode);
		return ok;
	}
	if (strcmp(mode, "cycle") == 0) {
		/* The warm-restart shape without a ROM: exit_emul_ppc, then the same construction
		 * step init_emul_ppc uses, twice.  Each new CPU must be published to other threads. */
		for (int round = 1; round <= 2; ++round) {
			exit_emul_ppc();
			require(ns_cpu_both_views_null_for_test(), "exit-clears-both-views");
			sheepshaver_cpu *fresh = ns_cpu_create_and_install();
			const bool published = ns_cpu_is_published_for_test(fresh);
			const int reached = ns_request_cpu_state_snapshot();
			fprintf(stderr, "[CPU-LIFETIME-SELFTEST] case=%s round=%d published=%d "
			        "request_reached=%d\n", mode, round, published, reached);
			require(published, "create-publishes-the-new-cpu");
			require(reached == 1, "cross-thread-request-reaches-the-new-cpu");
		}
		exit_emul_ppc();
		if (ok) fprintf(stderr, "[CPU-LIFETIME-SELFTEST] case=%s PASS\n", mode);
		return ok;
	}
	if (strcmp(mode, "hold") == 0) {
		std::atomic<int> holding(0);
		int saw_cpu = 0, deleted_while_held = -1, waited_for_unpublish = 0;
		std::thread holder([&] {
			struct Ctx { sheepshaver_cpu *cpu; std::atomic<int> *holding; int *saw_cpu, *waited, *deleted; }
			ctx = { cpu, &holding, &saw_cpu, &waited_for_unpublish, &deleted_while_held };
			ns_cpu_test_with_ref(false, [](sheepshaver_cpu *r, void *p) {
				Ctx *c = (Ctx *)p;
				*c->saw_cpu = r == c->cpu;
				c->holding->store(1);
				for (unsigned i = 0; i < 5000 && !s_cpu_lifetime_unpublished.load(); ++i)
					usleep(1000);
				*c->waited = s_cpu_lifetime_unpublished.load();
				usleep(200000);   /* give a teardown that does not wait 200 ms to delete */
				*c->deleted = s_cpu_lifetime_deleted.load();
				if (r)
					r->request_exec_return();   /* must still be a live object */
			}, &ctx);
		});
		while (!holding.load()) usleep(100);
		ns_cpu_set_teardown_test_hook(ns_cpu_lifetime_hold_hook);
		exit_emul_ppc();
		ns_cpu_set_teardown_test_hook(NULL);
		holder.join();
		fprintf(stderr, "[CPU-LIFETIME-SELFTEST] case=%s saw_cpu=%d unpublished=%d "
		        "new_caller_reached=%d deleted_while_held=%d deleted=%d\n", mode, saw_cpu,
		        waited_for_unpublish, s_cpu_lifetime_new_caller_reached.load(),
		        deleted_while_held, s_cpu_lifetime_deleted.load());
		require(saw_cpu == 1, "holder-saw-live-cpu");
		require(waited_for_unpublish == 1, "teardown-unpublished-while-held");
		require(s_cpu_lifetime_new_caller_reached.load() == 0, "new-caller-sees-no-cpu-after-unpublish");
		require(deleted_while_held == 0, "no-delete-while-a-caller-holds-the-cpu");
		require(s_cpu_lifetime_deleted.load() == 1, "deleted-after-release");
		require(ns_cpu_plain_is_null_for_test(), "pointer-null-after-teardown");
		if (ok) fprintf(stderr, "[CPU-LIFETIME-SELFTEST] case=%s PASS\n", mode);
		return ok;
	}
	std::thread requester([] {
		while (!s_cpu_lifetime_go.load()) usleep(100);
		ns_cpu_lifetime_requests_once();
		s_cpu_lifetime_done.store(1);
	});
	ns_cpu_set_teardown_test_hook(ns_cpu_lifetime_window_hook);
	exit_emul_ppc();
	ns_cpu_set_teardown_test_hook(NULL);
	if (!s_cpu_lifetime_go.load()) s_cpu_lifetime_go.store(1);   /* hook never ran: release */
	requester.join();
	fprintf(stderr, "[CPU-LIFETIME-SELFTEST] case=%s hook_hits=%d done=%d reached_deleted_cpu=%u\n",
	        mode, s_cpu_lifetime_hook_hits.load(), s_cpu_lifetime_done.load(),
	        s_cpu_lifetime_reached.load());
	require(s_cpu_lifetime_hook_hits.load() == 1, "teardown-hook-ran-once");
	require(s_cpu_lifetime_done.load() == 1, "requester-finished-inside-window");
	require(s_cpu_lifetime_reached.load() == 0, "no-call-reached-the-deleted-cpu");
	require(ns_cpu_plain_is_null_for_test(), "pointer-null-after-teardown");
	if (ok) fprintf(stderr, "[CPU-LIFETIME-SELFTEST] case=%s PASS\n", mode);
	return ok;
}

extern "C" void ns_test_copy_call_ring_init();
extern "C" void ns_test_exercise_all_device_diagnostics(
	uint32_t load_pc, uint32_t store_pc, const char *kind);
#include "pragmatic_cpu_fixture.h"

#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
#include "wp3-line-fixture.inc"
#include "register-bank-swap-fixture.inc"
#endif

// Private asset-free fixture adapter. Reuse the production guard and its
// real Mach-handler release/retry, rather than simulating a fault witness.
// This owns only one synthetic RAM page and never arms on a product boot.
extern "C" uint64_t ns_wp4_native_test_guard(uint32 ea,bool arm,bool read)
{
    static uint64_t before;
    if (!arm) {
        const uint64_t traps=__atomic_load_n(&g_rtbg_traps,__ATOMIC_ACQUIRE)-before;
        __atomic_store_n(&g_wp4_native_read_guard,0u,__ATOMIC_RELEASE);
        ns_rtbg_disarm("wp4-native-fixture-complete");
        return traps;
    }
    const char *fixture=getenv("NS_TEST_JIT_WP4_CONTEXT_NATIVE");
    const char *hex=getenv("NS_TEST_HEX");
    const char *handler=getenv("NS_TEST_FAULT_HANDLER");
    if (!fixture || strcmp(fixture,"1") || !hex || strcmp(hex,"60000000") ||
        RAMBase!=0 || RAMSize!=0x01000000u || !handler || strcmp(handler,"1") ||
        s_in_batch || g_rtbg_armed || g_rtbg_plan.valid ||
        !guest_range_ok(ea,RAMBase,RAMSize) || ea>RAMSize-4u) return UINT64_MAX;
    // Each private case owns a fresh guard admission, including the arm-time
    // positive control. Do not carry the prior fixture's first-trap identity
    // into this one; no production boot calls this adapter.
    __atomic_store_n(&g_rtbg_traps,0ull,__ATOMIC_RELEASE);
    __atomic_store_n(&g_rtbg_first_trap_ea,0u,__ATOMIC_RELEASE);
    const uint32 page=(uint32)getpagesize();
    const RtbPlan plan=RtbPlanForRange(ea,ea+4u,page,ea);
    if (!plan.valid || !ns_rtbg_arm_plan(plan)) return UINT64_MAX;
    if (read) {
        if (ns_rtbg_protect((uintptr)ns_rtbg_natmem(plan.lo),plan.hi-plan.lo,PROT_NONE)!=0) {
            ns_rtbg_disarm("wp4-native-read-fixture-refused");return UINT64_MAX;
        }
        __atomic_store_n(&g_wp4_native_read_guard,1u,__ATOMIC_RELEASE);
    }
    before=__atomic_load_n(&g_rtbg_traps,__ATOMIC_ACQUIRE);
    return before;
}

static bool ns_run_one_vector(const char *hex)
{
	if (!(hex && *hex))
		return false;
	/* #1951 NS_ICOUNT_EXACT: the REGDUMP carries this vector's own instruction count, so the
	 * harness's interp-vs-JIT REGDUMP diff also requires the two engines to count the same
	 * instructions.  The JIT arm stops at the EXEC_RETURN sentinel without executing it,
	 * while the interpreter arm executes it; icount_sentinel_skipped adds that one word back
	 * so both arms count the same stream (vector words, appended blr, sentinel). */
	ns_test_copy_call_ring_init();
	const uint64_t icount_vector_start = ns_icount_state()->total;
	bool icount_sentinel_skipped = false;
	/* NS_TEST_MACHINE_CONFIG=1 (single mode only): ordinary vectors skip boot-time
	 * machine config capture, so every graduated gate (MachineFrontierGate) reads OFF here
	 * regardless of env.  The KDP identity lanes (jit-test/run-nk-kdp-identity.sh)
	 * need an explicit NS_M18_NK_KDP_LIVE=1 honoured to assert what consumers read,
	 * so they ask for the boot's own config capture, resolved through MachineConfig
	 * like every other fixture capture in this function.  Unset: byte-identical. */
	if (const char *mc = getenv("NS_TEST_MACHINE_CONFIG")) {
		if (s_in_batch || strcmp(mc, "1") != 0) {
			fprintf(stderr, "[HARNESS] REJECT NS_TEST_MACHINE_CONFIG=%s (single mode, exactly 1)\n", mc);
			return false;
		}
		MachineConfigInit();
	}

	uint32 words[1024];
	size_t n_words = 0;
	if (!ns_parse_hex_words(hex, words, sizeof(words)/sizeof(words[0]), &n_words)) {
		fprintf(stderr, "NS_TEST_HEX parse failed\n");
		return true;
	}
	NsTestDataMmuFixture data_mmu_fixture;
	if (!ns_test_data_mmu_parse_request(
	        &data_mmu_fixture, words, n_words))
		return true;
	NsTestInstructionMmuFixture instruction_mmu_fixture;
	if (!ns_test_instruction_mmu_parse_request(
	        &instruction_mmu_fixture, words, n_words))
		return true;
	if (data_mmu_fixture.requested && instruction_mmu_fixture.requested) {
		fprintf(stderr,
		        "[INSTRUCTION-MMU-TEST] REJECT data and instruction fixtures "
		        "are mutually exclusive\n");
		return true;
	}
	if (data_mmu_fixture.requested && s_in_batch) {
		fprintf(stderr,
		        "[DATA-MMU-TEST] REJECT scenario=%s batch/file mode\n",
		        data_mmu_fixture.name);
		return true;
	}
	if (instruction_mmu_fixture.requested && s_in_batch) {
		fprintf(stderr,
		        "[INSTRUCTION-MMU-TEST] REJECT scenario=%s batch/file mode\n",
		        instruction_mmu_fixture.name);
		return true;
	}

	const size_t test_ram_size = NS_TEST_RAM_SIZE;

	/* Guest (Mac) base address of the test RAM. The interpreter translates
	   guest -> host via vm_do_get_real_address(); see how the two addressing
	   models differ below. We use 0x10000000, the historical PARAVIRTUAL_RAM_BASE
	   from main_unix.cpp (this fixture's own synthetic test PTEs, independent of
	   the live guest_main_ram_base() — #1163: NewWorld's RAMBase is now 0, but this
	   test base does not need to track it). */
    const char *retry_tail_test_env=getenv("NS_TEST_JIT_RETRY_TAIL_REUSE");
    const bool retry_tail_test=retry_tail_test_env && !strcmp(retry_tail_test_env,"1");
    if (retry_tail_test && (s_in_batch || data_mmu_fixture.requested || instruction_mmu_fixture.requested)) {
        fprintf(stderr,"[JIT-RETRY-TAIL-SELFTEST] REJECT conflicting fixture\n");
        return true;
    }
    // The real phase START/STOP hook reads low-memory Ticks. Only this private
    // asset-free fixture maps address zero; ordinary opcode tests keep their base.
	const char *retry_sc_test_env = getenv("NS_TEST_JIT_RETRY_SC_REUSE");
    const bool retry_sc_test = retry_sc_test_env && strcmp(retry_sc_test_env,"1") == 0;
    if (retry_sc_test && (s_in_batch || data_mmu_fixture.requested ||
                          instruction_mmu_fixture.requested)) {
        fprintf(stderr,"[JIT-RETRY-SC-SELFTEST] REJECT conflicting fixture\n");
        return true;
    }
    if (retry_tail_test && retry_sc_test) return true;
    const char *wp4_context_fixture_env=getenv("NS_TEST_JIT_WP4_CONTEXT_NATIVE");
    const bool wp4_context_fixture=wp4_context_fixture_env && !strcmp(wp4_context_fixture_env,"1");
    if (wp4_context_fixture && (s_in_batch || data_mmu_fixture.requested ||
        instruction_mmu_fixture.requested || retry_tail_test || retry_sc_test)) {
        fprintf(stderr,"[JIT-WP4-CONTEXT-SELFTEST] REJECT conflicting fixture\n");
        return true;
    }
    // Only these explicit asset-free fixtures map guest address zero (pinned
    // 00f2xxxx code; the guest-codegen fixture because its phase-ledger START
    // hook reads low-memory Ticks); normal opcode tests retain their historical
    // nonzero synthetic RAM base.
    const char *guest_codegen_env=getenv("NS_TEST_JIT_GUEST_CODEGEN");
    const bool guest_codegen_fixture=guest_codegen_env && *guest_codegen_env;
    const uint32 test_base = (retry_tail_test || retry_sc_test || wp4_context_fixture ||
                              guest_codegen_fixture) ? 0u : 0x10000000UL;
	uint8 *test_ram = NULL;

	/* Batch: reuse the session RAM mapping (zeroed below) instead of remapping. */
	if (s_in_batch && s_session_ram) {
		test_ram = s_session_ram;
#if REAL_ADDRESSING
		RAMBase = (uint32)(uintptr_t)test_ram;
#else
		RAMBase = test_base;
#endif
		RAMBaseHost = test_ram;
		RAMSize = test_ram_size;
		goto have_ram;
	}

#if REAL_ADDRESSING
	/* REAL_ADDRESSING: guest address == host address (as uint32), so the
	   backing store MUST live in the low 32-bit host address space. This is
	   the original Linux/x86 path and is left exactly as it was. */
	test_ram = (uint8 *)mmap(
		(void *)(uintptr_t)test_base, test_ram_size,
		PROT_READ | PROT_WRITE | PROT_EXEC,
		MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE,
		-1, 0);
	if (test_ram == MAP_FAILED) {
		/* Retry without FIXED hint */
		test_ram = (uint8 *)mmap(NULL, test_ram_size,
			PROT_READ | PROT_WRITE | PROT_EXEC,
			MAP_PRIVATE | MAP_ANONYMOUS,
			-1, 0);
	}
	if (test_ram == MAP_FAILED || (uintptr_t)test_ram > 0xFFFFFFFFUL) {
		fprintf(stderr, "NS_TEST: cannot allocate RAM in low 4GB\n");
		if (test_ram != MAP_FAILED) munmap(test_ram, test_ram_size);
		return true;
	}
	/* For REAL_ADDRESSING the host pointer is the guest address itself, so
	   RAMBase must reflect where the buffer actually landed. */
	RAMBase = (uint32)(uintptr_t)test_ram;
#else
	/* DIRECT_ADDRESSING (macOS arm64): host = NATMEM_OFFSET + guest (see
	   vm_do_get_real_address in vm.hpp). The guest address stays a small
	   32-bit value (test_base); the backing store lives at the corresponding
	   high host address NATMEM_OFFSET + test_base, exactly like the working
	   main boot path (main_unix.cpp: vm_mac_acquire_fixed(RAM_BASE, ...)).
	   No PROT_EXEC: the interpreter never executes from guest RAM directly,
	   and the JIT uses its own MAP_JIT code cache.
	   (Braced so test_host's scope ends before the have_ram label — a goto may
	   not jump over a variable initialization that is still in scope.) */
	{
		uint8 *test_host = Mac2HostAddr(test_base);
		test_ram = (uint8 *)mmap(
			(void *)test_host, test_ram_size,
			PROT_READ | PROT_WRITE,
			MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED,
			-1, 0);
		if (test_ram == MAP_FAILED || test_ram != test_host) {
			fprintf(stderr, "NS_TEST: cannot map test RAM at %p (guest 0x%08x): %s\n",
				(void *)test_host, test_base, strerror(errno));
			if (test_ram != MAP_FAILED) munmap(test_ram, test_ram_size);
			return true;
		}
	}
	/* RAMBase is the guest address; RAMBaseHost is the host pointer. */
	RAMBase = test_base;
#endif

	RAMBaseHost = test_ram;
	RAMSize = test_ram_size;
	if (s_in_batch)
		s_session_ram = test_ram;   /* first batch vector: remember for reuse */

have_ram:
	/* Always start each vector from zeroed RAM (fresh mapping is already zero;
	   a reused session mapping must be re-cleared so prior vectors don't bleed). */
	memset(test_ram, 0, test_ram_size);

	const uint32 code_offset = getenv("NS_TEST_PRAGMATIC") ? 0x4fc0 : 0x4000;
	const uint32 stack_offset = test_ram_size - 0x4000;

	/* Write PPC instructions directly to host buffer (big-endian) */
	for (size_t i = 0; i < n_words; i++) {
		uint8 *p = test_ram + code_offset + i * 4;
		p[0] = (words[i] >> 24) & 0xFF;
		p[1] = (words[i] >> 16) & 0xFF;
		p[2] = (words[i] >> 8)  & 0xFF;
		p[3] =  words[i]        & 0xFF;
	}
	/* Append blr (0x4E800020) */
	{
		uint8 *p = test_ram + code_offset + n_words * 4;
		p[0] = 0x4E; p[1] = 0x80; p[2] = 0x00; p[3] = 0x20;
	}
	/* Place the POWERPC_EXEC_RETURN sentinel at offset 0x8000 so that when the
	   appended blr returns to LR the interpreter's execute loop terminates
	   cleanly. (Big-endian.) */
	{
		const uint32 ret_offset = 0x8000;
		uint8 *p = test_ram + ret_offset;
		p[0] = (POWERPC_EXEC_RETURN >> 24) & 0xFF;
		p[1] = (POWERPC_EXEC_RETURN >> 16) & 0xFF;
		p[2] = (POWERPC_EXEC_RETURN >> 8)  & 0xFF;
		p[3] =  POWERPC_EXEC_RETURN        & 0xFF;
	}

	/* Guest (Mac) addresses handed to the CPU. In REAL these equal the host
	   pointers (RAMBase == host base); in DIRECT they are test_base-relative
	   guest addresses that vm_do_get_real_address() maps back to test_ram. */
	uint32 test_addr = RAMBase + code_offset;
	uint32 stack_addr = RAMBase + stack_offset;
	uint32 blr_addr = RAMBase + code_offset + (n_words + 1) * 4;

	/* Default test execution goes through the interpreter (cpu->execute below).
	   On aarch64 powerpc_cpu::execute() otherwise re-enters the aarch64 JIT by
	   default (gated only by NS_USE_JIT), and that JIT still emits REAL-style
	   memory accesses — it treats the 32-bit guest address as a host pointer,
	   which faults under DIRECT_ADDRESSING (Task 2c will port the codegen).
	   So unless the caller explicitly opted into JIT mode via NS_TEST_JIT, pin
	   the test CPU to the interpreter by forcing NS_USE_JIT=0 before the first
	   execute() reads it (the gate caches the value in a static). The explicit
	   NS_TEST_JIT path below is unaffected; it drives the JIT directly. */
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	{
		const char *want_jit = getenv("NS_TEST_JIT");
		if (!(want_jit && *want_jit && strcmp(want_jit, "0") != 0) && !getenv("NS_USE_JIT"))
			setenv("NS_USE_JIT", "0", 1);
	}
#endif

	if ((getenv("NS_TEST_JIT_XLATE_STWCX") && strcmp(getenv("NS_TEST_JIT_XLATE_STWCX"), "1") == 0) ||
	    (getenv("NS_TEST_JIT_XLATE_STRADDLE") && strcmp(getenv("NS_TEST_JIT_XLATE_STRADDLE"), "1") == 0) ||
	    (getenv("NS_TEST_JIT_SELF_LOOP_SINK_CR_MEM") && strcmp(getenv("NS_TEST_JIT_SELF_LOOP_SINK_CR_MEM"), "1") == 0) ||
	    (getenv("NS_TEST_BANK_SWAP") && strcmp(getenv("NS_TEST_BANK_SWAP"), "1") == 0) ||
	    (getenv("NS_TEST_JIT_XL_HIGH_VA_HANDOFF") && *getenv("NS_TEST_JIT_XL_HIGH_VA_HANDOFF")))
		MachineConfigInit();

	/* Create CPU (batch: reuse the session CPU, resetting its caches + spcflags so
	   the same guest PC recompiles fresh and no execute-return flag bleeds over).
	   If a per-vector directive enabled a gate that was off when the decoder was
	   first built, rebuild the session CPU so vec_gate_real is populated. */
	if (s_in_batch && s_session_cpu && ns_vec_gate::any_enabled() &&
	    !s_session_cpu->vec_gate_decoder_ready()) {
		ns_cpu_retire_and_delete(s_session_cpu);
		s_session_cpu = NULL;
		ns_cpu_clear_plain_for_test();
	}
	sheepshaver_cpu *cpu;
	if (s_in_batch && s_session_cpu) {
		cpu = s_session_cpu;
		cpu->invalidate_cache();          /* clear interp block + decode cache */
		cpu->reset_fp_vec_for_test();       /* FPR/VR/FPSCR/vrsave back to fresh-CPU state */
		cpu->reset_spcflags_for_test();     /* AFTER invalidate_cache (which sets a flag) */
		cpu->reset_supervisor_for_test();   /* Wave 0: sprg/sdr1/bat/srr0/srr1/sr/msr */
		cpu->reset_reservation_for_test();  /* lwarx/stwcx. + hid0 per batch vector */
	} else {
		cpu = new sheepshaver_cpu();
		if (s_in_batch)
			s_session_cpu = cpu;
	}
	ns_cpu_install(cpu);
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	/* Flush any JIT block cache created by a prior batch vector (whether via
	   NS_TEST_JIT=1 or NS_USE_JIT=1) while keeping the persistent JIT arena. */
	if (s_in_batch && ppc_jit_aarch64_is_inited()) {
		s_session_jit_inited = true;
		ppc_jit_aarch64_flush();
	}
#endif

	/* #1884: NS_TEST_FAULT_HANDLER=1 installs the production SIGSEGV handler for a
	 * single-vector run, so a vector that branches to an unbacked PC exercises the real
	 * handler's fetch attribution (cpu->pc(), VMBaseDiff, JIT-cache test) end to end
	 * without a boot. WHY a knob: this harness bypasses main()'s handler install on purpose,
	 * and without the handler such a vector just dies as a raw host signal. It is refused
	 * in batch mode, because the handler ends the process and would silently drop every
	 * later vector. It proves the attribution line only: the handler's remaining dumps run
	 * against harness state that main() never initialised, so nothing after that line is
	 * a claim about a booted emulator. */
	{
		const char *fh = getenv("NS_TEST_FAULT_HANDLER");
		if (fh && *fh && strcmp(fh, "0") != 0) {
			if (s_in_batch) {
				fprintf(stderr, "[FAULT-HANDLER-TEST] REJECT batch/file mode\n");
				return true;
			}
			const bool installed = sigsegv_install_handler(sigsegv_handler);
			fprintf(stderr, "[FAULT-HANDLER-TEST] production SIGSEGV handler %s\n",
			        installed ? "installed" : "NOT installed");
			if (!installed)
				return true;
		}
	}

	/* #2985: the CPU-lifetime fixture tears this CPU down through exit_emul_ppc(), so it
	 * owns the rest of this vector: no REGDUMP, and single mode only (batch would reuse the
	 * deleted session CPU). */
	{
		const char *lt = getenv("NS_TEST_CPU_LIFETIME");
		if (lt && *lt) {
			if (s_in_batch) {
				fprintf(stderr, "[CPU-LIFETIME-SELFTEST] REJECT batch/file mode\n");
				return true;
			}
			const bool ok = ns_test_cpu_lifetime(cpu, lt);
			fprintf(stderr, "[CPU-LIFETIME-SELFTEST] %s\n", ok ? "PASS" : "FAIL");
			munmap(test_ram, test_ram_size);
			return true;
		}
	}

	for (int i = 0; i < 32; i++)
		cpu->set_register(powerpc_registers::GPR(i), any_register((uint32)0));
	cpu->set_register(powerpc_registers::GPR(1), any_register(stack_addr));
	cpu->set_register(powerpc_registers::LR, any_register(RAMBase + 0x8000));
	cpu->set_register(powerpc_registers::CTR, any_register((uint32)0));
	cpu->set_register(powerpc_registers::CR, any_register((uint32)0));
	cpu->set_register(powerpc_registers::XER, any_register((uint32)0));

	/* Optional: seed registers */
	const char *init = getenv("NS_TEST_INIT");
	if (init && *init) {
		uint32 init_vals[33];
		size_t init_count = 0;
		if (ns_parse_hex_words(init, init_vals, 33, &init_count) && init_count >= 32) {
			for (int i = 0; i < 32; i++)
				cpu->set_register(powerpc_registers::GPR(i), any_register(init_vals[i]));
			if (init_count >= 33)
				cpu->set_register(powerpc_registers::CR, any_register(init_vals[32]));
		}
	}

    // Explicit host-only barrier fixture. Seed nonzero FP/vector sentinels so
    // an ABI clobber cannot pass by comparing two all-zero architectural views.
    const char *loader_test=getenv("NS_TEST_LOADER_READ_NATIVE");
    if (loader_test && !strcmp(loader_test,"1") && getenv("NS_TEST_JIT") &&
        !strcmp(getenv("NS_TEST_JIT"),"1") && getenv("NS_TEST_HEX") &&
        (!strcmp(getenv("NS_TEST_HEX"),"38630001 7063ffff fc201090 38830002 fc600850") ||
         !strcmp(getenv("NS_TEST_HEX"),"38630001 7063ffff fc201090 38830002 fc600850 18000001"))) {
        cpu->fpr(1)=-1.25;cpu->fpr(2)=2.5;
        for(unsigned i=0;i<4;++i) { cpu->vr(1).w[i]=0x12345678u+i;cpu->vr(2).w[i]=0xabcdef00u+i; }
        cpu->set_msr_for_test(cpu->test_msr()|0x2000u);
    }

#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	{
		const char *mmio_st = getenv("NS_MMIO_THUNK_SELFTEST");
		if (mmio_st && strcmp(mmio_st, "access_pc_interp") == 0 && !s_in_batch) {
			/* #3161 interpreter route: run the real PowerPC interpreter
			 * (ppc-execute.cpp, NS_USE_JIT=0) over a block with MMIO accesses at
			 * non-zero offsets (+8, +12) and invoke VIAWrite inside the write
			 * callback so NS_VIA_TRACE=1 fires live with exact guest PC. */
			struct InterpApcState {
				uint32_t read_pc, write_pc;
				const char *read_kind, *write_kind;
				VIA6522 via;
			} apc = {};
			auto zero_ticks = [](void *) -> uint64_t { return 0; };
			VIAReset(&apc.via, 0xF3050000u, zero_ticks, NULL);
			auto apc_read = [](void *op, uint32_t, unsigned) -> uint64_t {
				InterpApcState *s = static_cast<InterpApcState *>(op);
				s->read_pc = ns_device_access_guest_pc(&s->read_kind);
				return 0x1234u;
			};
			auto apc_write = [](void *op, uint32_t, unsigned, uint64_t) {
				InterpApcState *s = static_cast<InterpApcState *>(op);
				s->write_pc = ns_device_access_guest_pc(&s->write_kind);
				VIAWrite(&s->via, 0xF3050000u + (0xEu << 9), 1u, 0xC0u);
			};
			MMIODevice dev = { "access-pc-interp", &apc, apc_read, apc_write, NULL };
			if (!MMIOBusRegister(0xF3050000u, 0x1000u, MMIO_TRAPPED, &dev)) {
				fprintf(stderr, "ACCESS-PC-SELFTEST: FAIL (interp MMIOBusRegister)\n");
				exit(1);
			}
			MMIOBusActivate();
			const uint32 interp_prog[5] = {
				0x60000000u, /* +0:  nop */
				0x60000000u, /* +4:  nop */
				0xA0640000u, /* +8:  lhz r3, 0(r4) */
				0xB0640002u, /* +12: sth r3, 2(r4) */
				0x4E800020u, /* +16: blr -> RAMBase + 0x8000 */
			};
			uint8 *dst = test_ram + (test_addr - RAMBase);
			for (unsigned i = 0; i < 5; i++) {
				dst[i * 4 + 0] = (uint8)(interp_prog[i] >> 24);
				dst[i * 4 + 1] = (uint8)(interp_prog[i] >> 16);
				dst[i * 4 + 2] = (uint8)(interp_prog[i] >> 8);
				dst[i * 4 + 3] = (uint8)(interp_prog[i]);
			}
			cpu->set_register(powerpc_registers::GPR(4), any_register(0xF3050000u));
			cpu->execute(test_addr);
			(void)MMIOBusUnregisterLast(&dev);
			const uint32 want_load = test_addr + 8u;
			const uint32 want_store = test_addr + 12u;
			const char *outside_kind = NULL;
			(void)ns_device_access_guest_pc(&outside_kind);
			if (apc.read_pc != want_load || !apc.read_kind ||
			    strcmp(apc.read_kind, "interp") != 0 ||
			    apc.write_pc != want_store || !apc.write_kind ||
			    strcmp(apc.write_kind, "interp") != 0 ||
			    (outside_kind && strcmp(outside_kind, "interp") == 0)) {
				fprintf(stderr,
				        "ACCESS-PC-SELFTEST: FAIL (interp load=%08x/%s store=%08x/%s outside=%s)\n",
				        apc.read_pc, apc.read_kind ? apc.read_kind : "null",
				        apc.write_pc, apc.write_kind ? apc.write_kind : "null",
				        outside_kind ? outside_kind : "null");
				exit(1);
			}
			fprintf(stderr, "ACCESS-PC-SELFTEST: interp load=%08x/%s store=%08x/%s PASS\n",
			        apc.read_pc, apc.read_kind, apc.write_pc, apc.write_kind);
			goto regdump;
		}
		if (mmio_st && strcmp(mmio_st, "access_pc") == 0 && !s_in_batch) {
			/* #3161 JIT + [JIT-FASTPATH] LIVE selftest:
			 * (1) Resolve machine profile so NS_JIT_MMIO_SITE_DIRECT=1 genuinely
			 *     arms the guarded direct route under NS_MACHINE=newworld.
			 * (2) Genuinely parse and exercise all 5 production device diagnostics
			 *     (NS_PIC_TRACE, NS_M18_ATA_TRACE, NS_M18_ATA_CMD_RING,
			 *     NS_M18_ATA_ACCESS_RING, NS_VIA_TRACE) through their real
			 *     callbacks BEFORE the JIT dispatcher runs and settles
			 *     g_dispatch_observe_mask, making state=LIVE non-vacuous.
			 * (3) Run a 1-block warmup through powerpc_cpu::execute() with JIT
			 *     enabled (NS_TEST_JIT=1) so the real C dispatcher initializes the
			 *     JIT, resolves every lazy observer latch against the live env,
			 *     and settles g_dispatch_observe_mask.
			 * (4) Run ppc_jit_aarch64_test_access_pc() (fault, direct=direct,
			 *     thunk, cache-flush reset, post-flush recompile, plus >1M real
			 *     inline-lookup probes so exit [JIT-FASTPATH] reports LIVE). */
			MachineConfigInit();
			ns_test_exercise_all_device_diagnostics(0x00F10008u, 0x00F1000Cu, "direct");
			uint8 *dst = test_ram + (test_addr - RAMBase);
			const uint32 blr_insn = 0x4E800020u;
			dst[0] = (uint8)(blr_insn >> 24);
			dst[1] = (uint8)(blr_insn >> 16);
			dst[2] = (uint8)(blr_insn >> 8);
			dst[3] = (uint8)(blr_insn);
			cpu->execute(test_addr);
			auto *apc_regs = static_cast<powerpc_registers *>(cpu->regs_for_jit());
			const bool jit_ok = ppc_jit_aarch64_test_access_pc(test_ram, test_ram_size, apc_regs);
			ppc_jit_aarch64_exit();
			if (!jit_ok)
				exit(1);
			fprintf(stderr, "ACCESS-PC-SELFTEST: PASS\n");
			goto regdump;
		}
	}
#endif

	/* Wave-2 W2-1: deliverability knobs (default-off; see ns_test_exc_knobs_apply).
	 * AFTER all register setup (so NS_TEST_MSR overrides the reset value) and
	 * AFTER the RAM memset above (so the capture stub survives into this vector). */
	if (!data_mmu_fixture.requested && !instruction_mmu_fixture.requested) {
		ns_test_exc_knobs_apply(cpu, test_ram);
		/* After the knobs (NS_TEST_MSR, the F2 low page): the foreign-realm fixture. */
		if (ns_test_data_mmu_env_present("NS_TEST_GUEST_VECTORS") &&
		    !ns_test_guest_vectors_setup(cpu, test_ram, test_ram_size)) {
			ns_cpu_retire_and_delete(cpu);
			ns_cpu_clear_plain_for_test();
			munmap(test_ram, test_ram_size);
			return true;
		}
	} else if (data_mmu_fixture.requested) {
		if (!ns_test_data_mmu_setup(
		        &data_mmu_fixture, cpu, test_ram, test_ram_size)) {
			ns_test_data_mmu_teardown(&data_mmu_fixture);
			ns_cpu_retire_and_delete(cpu);
			ns_cpu_clear_plain_for_test();
			munmap(test_ram, test_ram_size);
			return true;
		}
	} else if (instruction_mmu_fixture.requested) {
		if (!ns_test_instruction_mmu_setup(
		        &instruction_mmu_fixture, cpu, test_ram, test_ram_size)) {
			ns_test_instruction_mmu_teardown(&instruction_mmu_fixture);
			ns_cpu_retire_and_delete(cpu);
			ns_cpu_clear_plain_for_test();
			munmap(test_ram, test_ram_size);
			return true;
		}
	}

#if !REAL_ADDRESSING
	{
		const char *fp_round = getenv("NS_TEST_EMULOP_FP_ROUND");
		if (fp_round && *fp_round && strcmp(fp_round, "0") != 0) {
			static bool lowmem_mapped = false;
			uint8 *lm_host = Mac2HostAddr(0);
			if (!lowmem_mapped) {
				void *lm = mmap((void *)lm_host, 0x4000, PROT_READ | PROT_WRITE,
				                MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
				if (lm == MAP_FAILED || lm != (void *)lm_host) {
					fprintf(stderr, "NS_TEST_EMULOP_FP_ROUND: cannot map guest lowmem at %p: %s\n",
					        (void *)lm_host, strerror(errno));
					exit(1);
				}
				lowmem_mapped = true;
			}
			memset(lm_host, 0, 0x4000);
		}
	}
#endif

	/* Compile-only capacity fixture: declared source, no generated execution. */
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	{
		const int routing_bound_mode=ppc_jit_routing_bound_mode();
		if(routing_bound_mode){
			uint32 words[512];for(unsigned i=0;i<512;++i)words[i]=ppc_jit_routing_bound_word();
			if(routing_bound_mode==2){
				if(!instruction_mmu_fixture.requested || !instruction_mmu_fixture.validated)_exit(4);
				ns_test_instruction_mmu_write_words(instruction_mmu_fixture.low_ram,
				    instruction_mmu_fixture.pa_a,words,512);
			}else{
				ns_test_instruction_mmu_write_direct_words(test_ram,test_addr,words,512);
				if(!ppc_jit_aarch64_init(1024))_exit(4);
				ppc_jit_routing_bound_run(test_addr,test_ram,test_ram_size,NULL);
				_exit(4);
			}
		}
	}
#endif
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	if (MachineEnvFlag("NS_TEST_WP3_LINE") && !s_in_batch) {
		const bool edges = ns_test_wp3_line_edges(cpu, test_ram, test_ram_size);
		const bool returns = ns_test_wp3_line_returns(cpu, test_ram);
		ns_wp3_line_witness::emit("fixture");
		const bool ok = edges && returns;
		fprintf(stderr, "[WP3-LINE-SELFTEST] %s\n", ok ? "PASS" : "FAIL");
		goto regdump;
	}
    if (ns_pragmatic_cpu_fixture(cpu, test_ram, test_ram_size, test_addr, words, n_words))
        goto regdump;
#endif
	/* Execute */
	/* Execute — either via JIT or interpreter */
	if (instruction_mmu_fixture.requested) {
		/* The opcode entry precedes boot's MachineConfigInit.  Every
		 * instruction-MMU fixture can compile canonical blocks, whose scalar
		 * join now reads a graduated gate. Resolve the fixture's explicit
		 * profile before the JIT memoizes that gate; otherwise =1 looks off
		 * even though the runner expects the joined block shape. */
		MachineConfigInit();
		if (instruction_mmu_fixture.scenario ==
		        NS_TEST_INSTRUCTION_MMU_AUTHORITY_DISPATCH &&
		    getenv("NS_TEST_AUTHORITY_STATE"))
			cpu->seed_authority_preservation_for_test();
		{
			NsOpcodeTestV0227InstructionMmuScope scope(
				instruction_mmu_fixture);
			instruction_mmu_fixture.scope_entered = scope.armed() &&
				ns_opcode_test_v0227_instruction_mmu_scope_active();
			instruction_mmu_fixture.route_requested_during =
				newsheep::nkdr::internal::guest_isi_live_route_requested();
			instruction_mmu_fixture.route_authorized_during =
				newsheep::nkdr::internal::guest_isi_live_route_authorized();
			instruction_mmu_fixture.route_enabled_during =
				newsheep::nkdr::internal::guest_isi_live_route_enabled();
			instruction_mmu_fixture.romcompat_during = RomCompatIsV0227();
			const bool expect_enabled =
				instruction_mmu_fixture.scenario !=
				NS_TEST_INSTRUCTION_MMU_GATE_OFF;
			const bool route_ready = instruction_mmu_fixture.scope_entered &&
			    !instruction_mmu_fixture.romcompat_during &&
			    instruction_mmu_fixture.route_authorized_during &&
			    instruction_mmu_fixture.route_requested_during == expect_enabled &&
			    instruction_mmu_fixture.route_enabled_during == expect_enabled;
			if (route_ready) {
				cpu->execute(instruction_mmu_fixture.scenario == NS_TEST_INSTRUCTION_MMU_ARENA_F20 ? 0x68061474u : instruction_mmu_fixture.ea);
				const char *byte_pair = getenv("NS_TEST_AUTHORITY_BYTE_PAIR");
				const bool compare_bytes =
					instruction_mmu_fixture.scenario ==
						NS_TEST_INSTRUCTION_MMU_AUTHORITY_DISPATCH &&
					byte_pair && strcmp(byte_pair, "1") == 0;
				if (compare_bytes) {
					newsheep::nkdr::internal::
						GuestInstructionJitLiveExecutionObservation first_observation;
					instruction_mmu_fixture.authority_pair_first_on =
						newsheep::nkdr::internal::
						guest_instruction_jit_live_execution_observe(
							&first_observation) &&
						first_observation.first_token != 0 &&
						first_observation.first_pc != 0;
					const bool first_ok =
						ppc_jit_aarch64_canonical_fixture_copy_code(
							instruction_mmu_fixture.authority_code,
							NS_TEST_AUTHORITY_CODE_CAPACITY,
							&instruction_mmu_fixture.authority_code_size);
					size_t refused_size = 1;
					uint8 refused_scratch[NS_TEST_AUTHORITY_CODE_CAPACITY];
					memset(refused_scratch, 0xa5, sizeof(refused_scratch));
					const size_t short_capacity =
						instruction_mmu_fixture.authority_code_size == 0 ? 0 :
						instruction_mmu_fixture.authority_code_size - 1;
					instruction_mmu_fixture.authority_short_copy_refused =
						!ppc_jit_aarch64_canonical_fixture_copy_code(
							refused_scratch,
							short_capacity,
							&refused_size) && refused_size == 0;
					ppc_jit_aarch64_flush();
					const bool mode_changed =
						setenv("NS_CHRP_ACCESS_LEDGER", "0", 1) == 0;
					/* #1634: the ledger mode is cached; a runtime
					 * setenv is invisible until reloaded. */
					newsheep::nkdr::internal::
						ns_chrp_access_ledger_mode_reload();
					cpu->execute(instruction_mmu_fixture.ea);
					newsheep::nkdr::internal::
						GuestInstructionJitLiveExecutionObservation second_observation;
					instruction_mmu_fixture.authority_pair_second_off =
						mode_changed && newsheep::nkdr::internal::
						guest_instruction_jit_live_execution_observe(
							&second_observation) &&
						second_observation.first_token == 0 &&
						second_observation.last_token == 0 &&
						second_observation.first_pc == 0 &&
						second_observation.last_pc == 0;
					const bool second_ok =
						ppc_jit_aarch64_canonical_fixture_copy_code(
							instruction_mmu_fixture.authority_code_2,
							NS_TEST_AUTHORITY_CODE_CAPACITY,
							&instruction_mmu_fixture.authority_code_size_2);
					instruction_mmu_fixture.authority_code_copy_ok =
						first_ok && second_ok;
					instruction_mmu_fixture.authority_code_equal =
						first_ok && second_ok &&
						instruction_mmu_fixture.authority_code_size ==
							instruction_mmu_fixture.authority_code_size_2 &&
						memcmp(instruction_mmu_fixture.authority_code,
						       instruction_mmu_fixture.authority_code_2,
						       instruction_mmu_fixture.authority_code_size) == 0;
				}
				/* POWERPC_EXEC_RETURN unwinds the first real execute call. Re-enter
				 * the same CPU and lexical scope so NS_IJIT_CACHE=1 must take the
				 * production cache-hit dispatch rather than a facade-only test. */
				if (instruction_mmu_fixture.scenario ==
				    NS_TEST_INSTRUCTION_MMU_AUTHORITY_DISPATCH)
					if (!compare_bytes)
						cpu->execute(instruction_mmu_fixture.ea);
				if (instruction_mmu_fixture.scenario ==
				    NS_TEST_INSTRUCTION_MMU_AUTHORITY_DISPATCH)
					instruction_mmu_fixture.authority_observed =
						newsheep::nkdr::internal::
						guest_instruction_jit_live_execution_observe(
							&instruction_mmu_fixture.authority_observation);
				if (instruction_mmu_fixture.scenario == NS_TEST_INSTRUCTION_MMU_ARENA_F20)
					instruction_mmu_fixture.arena_producer_executed = true;
			if (instruction_mmu_fixture.scenario == NS_TEST_INSTRUCTION_MMU_ARENA_F20) {
				using namespace newsheep::nkdr::internal;
				/* The arena execution above is the producer.  This separately
				 * stages the existing physical-span consumer at f20; it does not
				 * claim that the guest naturally dispatches from arena PC to f20. */
				instruction_mmu_fixture.arena_emu_after =
					ns_test_data_mmu_load_be32(instruction_mmu_fixture.emu_ram + 0x0f20u);
				instruction_mmu_fixture.arena_physical_after =
					ns_test_data_mmu_load_be32(instruction_mmu_fixture.low_ram + 0x0f20u);
				GuestDataMmuReadableMemorySpanReceipt span =
					GuestDataMmuReadableMemorySpanReceipt();
				const GuestDataMmuMemorySpanStatus span_status =
					guest_data_mmu_live_capture_readable_memory_span(0x00000f20u, 4, &span);
				instruction_mmu_fixture.arena_span_status = unsigned(span_status);
				instruction_mmu_fixture.arena_span_current =
					guest_data_mmu_live_readable_memory_span_current(&span) ? 1u : 0u;
				uint32 fetched = 0;
				instruction_mmu_fixture.arena_span_read =
					guest_data_mmu_live_read_be32_memory_span(&span, &fetched) ? 1u : 0u;
				instruction_mmu_fixture.arena_span_value = fetched;

				/* PC outside the arena still sees the [0,3000) EMU-lowmem realm
				 * before ordinary DR=0 identity. Record both views. */
				static const uint32 ordinary_control[] = { 0x90910000u, 0x4e800020u };
				ns_test_instruction_mmu_write_direct_words(test_ram,
					RAMBase + 0x700u, ordinary_control, 2);
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
				ppc_jit_aarch64_flush();
#endif
				cpu->set_msr_for_test(0);
				cpu->set_register(powerpc_registers::GPR(4), any_register(0x3c4d5e6fu));
				cpu->set_register(powerpc_registers::GPR(17), any_register(0x00000f20u));
				cpu->execute(RAMBase + 0x700u);
				instruction_mmu_fixture.ordinary_physical_after =
					ns_test_data_mmu_load_be32(instruction_mmu_fixture.low_ram + 0x0f20u);
				instruction_mmu_fixture.ordinary_emu_after =
					ns_test_data_mmu_load_be32(instruction_mmu_fixture.emu_ram + 0x0f20u);
				instruction_mmu_fixture.ordinary_test_ram_after =
					ns_test_data_mmu_load_be32(test_ram + 0x0f20u);

				/* 0x3000 is the explicit boundary outside EMU lowmem: same opcode,
				 * ordinary PC and DR=0 must select the registered physical backing. */
				cpu->set_register(powerpc_registers::GPR(4), any_register(0xc001d00du));
				cpu->set_register(powerpc_registers::GPR(17), any_register(0x00003000u));
				cpu->execute(RAMBase + 0x700u);
				instruction_mmu_fixture.native3000_physical_after =
					ns_test_data_mmu_load_be32(instruction_mmu_fixture.low_ram + 0x03000u);

				/* Address control: repeat actual arena scalar access at its distinct
				 * low-memory address and retain both declared backing observations. */
				cpu->set_register(powerpc_registers::GPR(4), any_register(0x0badf00du));
				cpu->set_register(powerpc_registers::GPR(17), any_register(0x00000478u));
				cpu->execute(0x68061474u);
				instruction_mmu_fixture.s3_emu_after =
					ns_test_data_mmu_load_be32(instruction_mmu_fixture.emu_ram + 0x00478u);
				instruction_mmu_fixture.s3_physical_after =
					ns_test_data_mmu_load_be32(instruction_mmu_fixture.low_ram + 0x00478u);
			}
			}
		}
		(void)ns_test_instruction_mmu_write_sidecar(
			instruction_mmu_fixture, cpu, test_ram);
		ns_test_instruction_mmu_teardown(&instruction_mmu_fixture);
		goto regdump;
	}
	if (data_mmu_fixture.requested) {
		{
			NsOpcodeTestV0227DataMmuScope scope(data_mmu_fixture);
			data_mmu_fixture.scope_entered = scope.armed() &&
				ns_opcode_test_v0227_data_mmu_scope_active();
			data_mmu_fixture.romcompat_during = RomCompatIsV0227();
			NsNativeGuardOpcodeFixture native_guard_fixture(data_mmu_fixture, cpu);
			NsOfciMemoryOpcodeFixture ofci_memory_fixture(data_mmu_fixture, cpu);
			if (data_mmu_fixture.scope_entered &&
			    !data_mmu_fixture.romcompat_during)
				cpu->execute(data_mmu_fixture.scenario == NS_TEST_DATA_MMU_NATIVE_VECTOR
					? (strncmp(data_mmu_fixture.vector_case, "load", 4) == 0 ? 0x500f50e4u : 0x500f50f8u)
					: test_addr);
		}
		if (data_mmu_fixture.scenario == NS_TEST_DATA_MMU_NATIVE_VECTOR)
			ns_test_native_vector_write_sidecar(data_mmu_fixture, cpu, test_ram);
		const uint32 low_word = ns_test_data_mmu_load_be32(
			data_mmu_fixture.low_ram + NS_TEST_DATA_MMU_PA);
		const uint32 direct_word = ns_test_data_mmu_load_be32(
			test_ram + (NS_TEST_DATA_MMU_EA - RAMBase));
		const uint32 pte0 = ns_test_data_mmu_load_be32(
			data_mmu_fixture.low_ram + data_mmu_fixture.pte0_pa);
		const uint32 pte1 = ns_test_data_mmu_load_be32(
			data_mmu_fixture.low_ram + data_mmu_fixture.pte1_pa);
		const uint32 handler_save = ns_test_data_mmu_load_be32(
			data_mmu_fixture.low_ram + NS_TEST_DATA_MMU_KDP + 8u);
		const uint32 handler_count = ns_test_data_mmu_load_be32(
			data_mmu_fixture.low_ram + NS_TEST_DATA_MMU_KDP + 0x100u);
		ns_test_data_mmu_teardown(&data_mmu_fixture);
		if (data_mmu_fixture.scenario != NS_TEST_DATA_MMU_NATIVE_VECTOR)
		(void)ns_test_data_mmu_write_sidecar(
			data_mmu_fixture, cpu, low_word, direct_word,
			pte0, pte1, handler_save, handler_count);
		goto regdump;
	}
	if (ns_test_data_mmu_env_present("NS_TEST_FOREIGN_LOWFETCH")) {
		if (!ns_test_foreign_lowfetch_run(cpu, test_ram, test_ram_size, test_addr))
			return true;
		goto regdump;
	}
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	{
		const char *xlstwcx = getenv("NS_TEST_JIT_XLATE_STWCX");
		const char *xl_straddle = getenv("NS_TEST_JIT_XLATE_STRADDLE");
		const char *sl_sink_cr_mem = getenv("NS_TEST_JIT_SELF_LOOP_SINK_CR_MEM");
		const bool run_xlstwcx = (xlstwcx && strcmp(xlstwcx, "1") == 0);
		const bool run_xl_straddle = (!run_xlstwcx && xl_straddle && strcmp(xl_straddle, "1") == 0);
		const bool run_sl_sink_cr_mem = (!run_xlstwcx && !run_xl_straddle &&
		                                 sl_sink_cr_mem && strcmp(sl_sink_cr_mem, "1") == 0);
		const char *bank_swap = getenv("NS_TEST_BANK_SWAP");
		const bool run_bank_swap = (!run_xlstwcx && !run_xl_straddle && !run_sl_sink_cr_mem &&
		                            bank_swap && strcmp(bank_swap, "1") == 0);
		if (run_xlstwcx || run_xl_straddle || run_sl_sink_cr_mem || run_bank_swap) {
			const char *tag = run_bank_swap ? "BANK-SWAP"
			                : run_xl_straddle ? "JIT-XL-STRADDLE-SELFTEST"
			                : (run_sl_sink_cr_mem ? "JIT-SL-SINK-CR-MEM" : "JIT-XLSTWCX-SELFTEST");
			if (s_in_batch || test_ram_size != NS_TEST_RAM_SIZE) {
				fprintf(stderr, "[%s] REJECT requires single mode\n", tag);
				return true;
			}
#if REAL_ADDRESSING
			fprintf(stderr, "[%s] REJECT requires disjoint low/direct mappings\n", tag);
			return true;
#else
			uint8 *low_host = Mac2HostAddr(0);
			uint8 *low_ram = static_cast<uint8 *>(mmap(
				low_host, NS_TEST_DATA_MMU_LOW_SIZE, PROT_READ | PROT_WRITE,
				MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0));
			if (low_ram == MAP_FAILED || low_ram != low_host) {
				fprintf(stderr, "[JIT-XLSTWCX-SELFTEST] REJECT low-map errno=%s\n", strerror(errno));
				return true;
			}
			const size_t rom_sz = 0x00400000u;
			uint8 *rom_ram = static_cast<uint8 *>(mmap(
				Mac2HostAddr(NS_TEST_DATA_MMU_ROM_BASE), rom_sz, PROT_READ | PROT_WRITE,
				MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0));
			if (rom_ram == MAP_FAILED) {
				munmap(low_ram, NS_TEST_DATA_MMU_LOW_SIZE);
				fprintf(stderr, "[JIT-XLSTWCX-SELFTEST] REJECT rom-map errno=%s\n", strerror(errno));
				return true;
			}
			memset(low_ram, 0, NS_TEST_DATA_MMU_LOW_SIZE);
			memset(rom_ram, 0, rom_sz);

			struct XlStwcxCtx {
				sheepshaver_cpu *cpu;
				uint8 *low_ram;
				uint32 pte0_pa, pte1_pa, pte0_base, sr;
			} stwcx_ctx = {
				cpu, low_ram, 0u, 0u, 0u, NS_TEST_DATA_MMU_VSID | 0x40000000u
			};
			const uint32 page_idx = (NS_TEST_DATA_MMU_EA >> 12) & 0xffffu;
			stwcx_ctx.pte0_pa = ns_test_data_mmu_pteg(
				NS_TEST_DATA_MMU_VSID, page_idx, NS_TEST_DATA_MMU_SDR1);
			stwcx_ctx.pte1_pa = stwcx_ctx.pte0_pa + 4u;
			stwcx_ctx.pte0_base = 0x80000000u | (NS_TEST_DATA_MMU_VSID << 7) |
			                      ((page_idx >> 10) & 0x3fu);

			const uint32 saved_rom_base = ROMBase;
			uint8 *const saved_rom_host = ROMBaseHost;
			const uint32 saved_pvr = PVR;
			ROMBase = NS_TEST_DATA_MMU_ROM_BASE;
			ROMBaseHost = rom_ram;
			PVR = 0x000c0209u;

			using namespace newsheep::nkdr::internal;
			guest_data_mmu_live_reset_geometry();
			GuestDataMmuPhysicalGeometry geometry;
			geometry.ram[geometry.ram_count++] = GuestDataMmuPhysicalExtent(
				0u, NS_TEST_DATA_MMU_LOW_SIZE, reinterpret_cast<uintptr_t>(low_ram));
			geometry.ram[geometry.ram_count++] = GuestDataMmuPhysicalExtent(
				RAMBase, (uint32)test_ram_size, reinterpret_cast<uintptr_t>(test_ram));
			geometry.rom = GuestDataMmuPhysicalExtent(
				NS_TEST_DATA_MMU_ROM_BASE, (uint32)rom_sz, reinterpret_cast<uintptr_t>(rom_ram));

			bool ok = false;
			if (guest_data_mmu_live_register_geometry(geometry)) {
				ns_test_data_mmu_store_be32(
					low_ram + NS_TEST_DATA_MMU_TABLE + 0x0cu,
					NS_TEST_DATA_MMU_HANDLER);
				static const uint32 stop_handler[] = {
					0x7c3042a6u, 0xbc410008u, 0x7d7142a6u, 0x90010000u,
					POWERPC_EXEC_RETURN
				};
				for (size_t i = 0; i < sizeof(stop_handler) / sizeof(stop_handler[0]); ++i)
					ns_test_data_mmu_store_be32(
						low_ram + NS_TEST_DATA_MMU_HANDLER + i * 4u,
						stop_handler[i]);

				NsTestDataMmuFixture xl_scope_fixture;
				xl_scope_fixture.validated = true;
				xl_scope_fixture.vector_case = run_bank_swap ? "bank-swap"
				                             : run_xl_straddle ? "xlate-straddle"
				                             : (run_sl_sink_cr_mem ? "sl-sink-cr-mem" : "xlate-stwcx");
				NsOpcodeTestV0227DataMmuScope scope_guard(xl_scope_fixture);

				auto phys_rd32 = [](uint32 pa, void *opaque) -> uint32 {
					const XlStwcxCtx *c = static_cast<const XlStwcxCtx *>(opaque);
					if (!c || !c->low_ram || pa > NS_TEST_DATA_MMU_LOW_SIZE - 4u)
						return 0u;
					return ns_test_data_mmu_load_be32(c->low_ram + pa);
				};
				auto set_pte_rw = [](void *opaque, bool rw) {
					const XlStwcxCtx *c = static_cast<const XlStwcxCtx *>(opaque);
					ns_test_data_mmu_store_be32(c->low_ram + c->pte0_pa, c->pte0_base);
					ns_test_data_mmu_store_be32(
						c->low_ram + c->pte1_pa,
						((NS_TEST_DATA_MMU_PA >> 12) << 12) | (rw ? 2u : 3u));
				};
				auto clear_fault_regs = [](void *opaque) {
					const XlStwcxCtx *c = static_cast<const XlStwcxCtx *>(opaque);
					c->cpu->configure_data_mmu_for_test(
						0x00000010u, NS_TEST_DATA_MMU_SDR1,
						NS_TEST_DATA_MMU_EA >> 28, c->sr,
						NS_TEST_DATA_MMU_KDP, NS_TEST_DATA_MMU_TABLE);
					pml_live_notify_sr(NS_TEST_DATA_MMU_EA >> 28, c->sr);
					pml_live_notify_sdr1(NS_TEST_DATA_MMU_SDR1);
					pml_live_notify_msr(0x00000010u);
				};
				auto exec_fn = [](void *opaque, uint32_t pc) {
					static_cast<XlStwcxCtx *>(opaque)->cpu->execute(pc);
				};
				auto inv_cache_fn = [](void *opaque) {
					static_cast<XlStwcxCtx *>(opaque)->cpu->invalidate_cache();
				};
				auto read_fault_regs = [](void *opaque, uint32_t *dsisr, uint32_t *dar,
				                          uint32_t *srr0, uint32_t *srr1) {
					sheepshaver_cpu *sc = static_cast<XlStwcxCtx *>(opaque)->cpu;
					*dsisr = sc->test_dsisr();
					*dar = sc->test_dar();
					*srr0 = sc->test_srr0();
					*srr1 = sc->test_srr1();
				};

				set_pte_rw(&stwcx_ctx, false);
				pml_live_reset();
				pml_set_phys_reader_flat(1);
				paged_mmu_set_phys_reader(phys_rd32, &stwcx_ctx);
				clear_fault_regs(&stwcx_ctx);

				/* Warm up lazy JIT init via a trivial blr at RAMBase+0x8004 before arming XLATE. */
				ns_test_data_mmu_store_be32(test_ram + 0x8004u, 0x4e800020u);
				cpu->set_register(powerpc_registers::LR, any_register(RAMBase + 0x8000u));
				cpu->execute(RAMBase + 0x8004u);

				ns_xlate_requested = 1u;
				if (!RomCompatIsV0227() &&
				    ns_xlate_try_arm(0x00000010u, test_addr,
				        run_xl_straddle ? "xlate-straddle-fixture"
				                        : (run_sl_sink_cr_mem ? "sl-sink-cr-mem-fixture" : "xlate-stwcx-fixture")) &&
				    ns_xlate_armed != 0u) {
					ppc_jit_xlate_stwcx_host host_cb = {
						&stwcx_ctx, low_ram, NS_TEST_DATA_MMU_LOW_SIZE,
						NS_TEST_DATA_MMU_EA, NS_TEST_DATA_MMU_PA,
						NS_TEST_DATA_MMU_KDP, stwcx_ctx.pte0_pa, stwcx_ctx.pte1_pa,
						stwcx_ctx.pte0_base, exec_fn, inv_cache_fn, set_pte_rw,
						clear_fault_regs, read_fault_regs
					};
					auto *xl_regs = static_cast<powerpc_registers *>(cpu->regs_for_jit());
					ok = run_bank_swap
						? ns_bank_swap::run(cpu, xl_regs, test_ram, low_ram)
						: run_xl_straddle
						? ppc_jit_aarch64_test_xlate_straddle(test_ram, test_ram_size, xl_regs, &host_cb)
						: (run_sl_sink_cr_mem
							? ppc_jit_aarch64_test_self_loop_sink_cr_mem(test_ram, test_ram_size, xl_regs, &host_cb)
							: ppc_jit_aarch64_test_xlate_stwcx(test_ram, test_ram_size, xl_regs, &host_cb));
				} else {
					fprintf(stderr, "[%s] REJECT xlate arm failed\n", tag);
				}
				paged_mmu_set_phys_reader(NULL, NULL);
				pml_set_phys_reader_flat(0);
				pml_live_reset();
			}

			guest_data_mmu_live_reset_geometry();
			ROMBase = saved_rom_base;
			ROMBaseHost = saved_rom_host;
			PVR = saved_pvr;
			munmap(rom_ram, rom_sz);
			munmap(low_ram, NS_TEST_DATA_MMU_LOW_SIZE);
			fprintf(stderr, "[%s] %s\n", tag, ok ? "PASS" : "FAIL");
			cpu->set_register(powerpc_registers::GPR(3), any_register((uint32)(ok ? 1 : 0)));
			ppc_jit_aarch64_exit();
			goto regdump;
#endif
		}
	}
	{
		const char *xl_handoff = getenv("NS_TEST_JIT_XL_HIGH_VA_HANDOFF");
		if (xl_handoff && (strcmp(xl_handoff, "1") == 0 || strcmp(xl_handoff, "interp_range") == 0)) {
			const bool interp_range_mode = strcmp(xl_handoff, "interp_range") == 0;
			if (s_in_batch || test_ram_size != NS_TEST_RAM_SIZE) {
				fprintf(stderr, "[JIT-XL-HIGH-VA-SELFTEST] REJECT requires single mode\n");
				return true;
			}
#if REAL_ADDRESSING
			fprintf(stderr, "[JIT-XL-HIGH-VA-SELFTEST] REJECT requires disjoint low/direct mappings\n");
			return true;
#else
			uint8 *low_host = Mac2HostAddr(0);
			uint8 *low_ram = static_cast<uint8 *>(mmap(
				low_host, NS_TEST_DATA_MMU_LOW_SIZE, PROT_READ | PROT_WRITE,
				MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0));
			if (low_ram == MAP_FAILED || low_ram != low_host) {
				fprintf(stderr, "[JIT-XL-HIGH-VA-SELFTEST] REJECT low-map errno=%s\n", strerror(errno));
				return true;
			}
			const size_t rom_sz = 0x00500000u;
			uint8 *rom_ram = static_cast<uint8 *>(mmap(
				Mac2HostAddr(NS_TEST_DATA_MMU_ROM_BASE), rom_sz, PROT_READ | PROT_WRITE,
				MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0));
			if (rom_ram == MAP_FAILED) {
				munmap(low_ram, NS_TEST_DATA_MMU_LOW_SIZE);
				fprintf(stderr, "[JIT-XL-HIGH-VA-SELFTEST] REJECT rom-map errno=%s\n", strerror(errno));
				return true;
			}
			const uint32 sheepmem_ea = 0x50510000u; /* above ROMBase + 0x500000 JIT ROM window */
			const size_t sheepmem_sz = 0x00001000u;
			uint8 *sheepmem_ram = static_cast<uint8 *>(mmap(
				Mac2HostAddr(sheepmem_ea), sheepmem_sz, PROT_READ | PROT_WRITE,
				MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0));
			if (sheepmem_ram == MAP_FAILED) {
				munmap(rom_ram, rom_sz);
				munmap(low_ram, NS_TEST_DATA_MMU_LOW_SIZE);
				fprintf(stderr, "[JIT-XL-HIGH-VA-SELFTEST] REJECT sheepmem-map errno=%s\n", strerror(errno));
				return true;
			}
			memset(low_ram, 0, NS_TEST_DATA_MMU_LOW_SIZE);
			memset(rom_ram, 0, rom_sz);
			memset(sheepmem_ram, 0, sheepmem_sz);

			const uint32 saved_rom_base = ROMBase;
			uint8 *const saved_rom_host = ROMBaseHost;
			const uint32 saved_pvr = PVR;
			ROMBase = NS_TEST_DATA_MMU_ROM_BASE;
			ROMBaseHost = rom_ram;
			PVR = 0x000c0209u;

			const char *orig_switch_ptr = getenv("NS_JIT_XLATE_HIGH_VA_HANDOFF");
			char orig_switch_buf[64] = {};
			const bool had_orig_switch = (orig_switch_ptr != NULL);
			if (had_orig_switch)
				snprintf(orig_switch_buf, sizeof orig_switch_buf, "%s", orig_switch_ptr);
			/* Sample the startup env latch before any subcase mutates NS_JIT_XLATE_HIGH_VA_HANDOFF. */
			const int startup_armed = ppc_jit_aarch64_xlate_handoff_enabled() ? 1 : 0;
			fprintf(stderr, "[JIT-XL-HIGH-VA-SELFTEST] startup_armed=%d\n", startup_armed);

			using namespace newsheep::nkdr::internal;
			guest_data_mmu_live_reset_geometry();
			GuestDataMmuPhysicalGeometry geometry;
			geometry.ram[geometry.ram_count++] = GuestDataMmuPhysicalExtent(
				0u, NS_TEST_DATA_MMU_LOW_SIZE, reinterpret_cast<uintptr_t>(low_ram));
			geometry.ram[geometry.ram_count++] = GuestDataMmuPhysicalExtent(
				RAMBase, (uint32)test_ram_size, reinterpret_cast<uintptr_t>(test_ram));
			geometry.rom = GuestDataMmuPhysicalExtent(
				NS_TEST_DATA_MMU_ROM_BASE, (uint32)rom_sz, reinterpret_cast<uintptr_t>(rom_ram));

			bool ok = false;
			if (guest_data_mmu_live_register_geometry(geometry)) {
				struct XlHiCtx { uint8 *low_ram; } hi_ctx = { low_ram };
				auto phys_rd32 = [](uint32 pa, void *opaque) -> uint32 {
					const XlHiCtx *c = static_cast<const XlHiCtx *>(opaque);
					if (!c || !c->low_ram || pa > NS_TEST_DATA_MMU_LOW_SIZE - 4u)
						return 0u;
					return ns_test_data_mmu_load_be32(c->low_ram + pa);
				};

				/* Map high-VA code page EA_HI = 0x3e500000 (>= RAMBase+RAMSize) to physical
				 * frame PA_HI = RAMBase + 0x00220000 in segment 3 (N=0 executable). */
				const uint32 ea_hi = 0x3e500000u;
				const uint32 pa_hi = RAMBase + 0x00220000u;
				const uint32 vsid_hi = 0x0013e5u; /* N=0, Ks=0, Kp=0 */
				const uint32 page_idx_hi = (ea_hi >> 12) & 0xffffu;
				const uint32 pte0_pa = ns_test_data_mmu_pteg(vsid_hi, page_idx_hi, NS_TEST_DATA_MMU_SDR1);
				const uint32 pte0_val = 0x80000000u | (vsid_hi << 7) | ((page_idx_hi >> 10) & 0x3fu);
				const uint32 pte1_val = (pa_hi & 0xfffff000u) | 0x102u; /* R=1, PP=2 */
				ns_test_data_mmu_store_be32(low_ram + pte0_pa, pte0_val);
				ns_test_data_mmu_store_be32(low_ram + pte0_pa + 4u, pte1_val);

				NsTestDataMmuFixture xl_scope_fixture;
				xl_scope_fixture.validated = true;
				xl_scope_fixture.vector_case = "xlate-high-va-handoff";
				NsOpcodeTestV0227DataMmuScope scope_guard(xl_scope_fixture);

				pml_live_reset();
				pml_set_phys_reader_flat(1);
				paged_mmu_set_phys_reader(phys_rd32, &hi_ctx);
				cpu->configure_data_mmu_for_test(
					0x00000000u, NS_TEST_DATA_MMU_SDR1,
					ea_hi >> 28, vsid_hi,
					NS_TEST_DATA_MMU_KDP, NS_TEST_DATA_MMU_TABLE);
				pml_live_notify_sr(ea_hi >> 28, vsid_hi);
				pml_live_notify_sdr1(NS_TEST_DATA_MMU_SDR1);
				pml_live_notify_msr(0x00000000u);

				/* Warm up lazy JIT init in real mode before arming XLATE. */
				const uint32 ret_stub_pc = RAMBase + 0x8000u;
				ns_test_data_mmu_store_be32(test_ram + 0x8000u, POWERPC_EXEC_RETURN);
				ns_test_data_mmu_store_be32(test_ram + 0x8004u, 0x4e800020u); /* blr */
				cpu->set_register(powerpc_registers::LR, any_register(ret_stub_pc));
				cpu->execute(RAMBase + 0x8004u);

				ns_xlate_requested = 1u;
				if (!RomCompatIsV0227() &&
				    ns_xlate_try_arm(0x00000020u, ea_hi, "xlate-high-va-handoff-fixture") &&
				    ns_xlate_armed != 0u &&
				    guest_xlate_add_aperture("sheepmem-thunk-fixture", sheepmem_ea, sheepmem_sz) >= 0 &&
				    guest_xlate_add_aperture("exec-return-fixture", ret_stub_pc, 0x1000u) >= 0) {
					auto *xl_regs = static_cast<powerpc_registers *>(cpu->regs_for_jit());

					/* Part A: 16 boundary/mutant-killing unit cases on the real compiler state. */
					const bool unit_ok = interp_range_mode
						? true
						: ppc_jit_aarch64_test_xl_high_va_handoff(test_ram, test_ram_size, xl_regs);

					/* Part B: live cpu->execute() loop calling uncompilable SheepMem thunk
					 * (0x50510000, >32 MiB away so called via bctrl like CFM TVector glue,
					 * executed in skip_jit) and blr-returning to high-VA 0x3e500014.
					 *   +0x00: li r6, 32           (loop trip count in r6; CTR holds thunk target)
					 *   +0x04: li r3, 0
					 *   +0x08: mflr r5
					 *   +0x0c: mtctr r7            (r7 = 0x50510000 SheepMem thunk)
					 *   +0x10: bctrl               (-> 0x50510000: addi r3,r3,1 ; blr)
					 *   +0x14: addi r3, r3, 10     (high-VA return block after skip_jit!)
					 *   +0x18: addic. r6, r6, -1
					 *   +0x1c: bne 0x3e50000c      (-16)
					 *   +0x20: mtlr r5
					 *   +0x24: blr                 (-> ret_stub_pc POWERPC_EXEC_RETURN) */
					uint8 *hi_host = test_ram + (pa_hi - RAMBase);
					ns_test_data_mmu_store_be32(hi_host + 0x00u, 0x38c00020u); /* li r6, 32 */
					ns_test_data_mmu_store_be32(hi_host + 0x04u, 0x38600000u); /* li r3, 0 */
					ns_test_data_mmu_store_be32(hi_host + 0x08u, 0x7ca802a6u); /* mflr r5 */
					ns_test_data_mmu_store_be32(hi_host + 0x0cu, 0x7ce903a6u); /* mtctr r7 */
					ns_test_data_mmu_store_be32(hi_host + 0x10u, 0x4e800421u); /* bctrl */
					ns_test_data_mmu_store_be32(hi_host + 0x14u, 0x3863000au); /* addi r3, r3, 10 */
					ns_test_data_mmu_store_be32(hi_host + 0x18u, 0x34c6ffffu); /* addic. r6, r6, -1 */
					ns_test_data_mmu_store_be32(hi_host + 0x1cu, 0x4082fff0u); /* bne -16 -> +0x0c */
					ns_test_data_mmu_store_be32(hi_host + 0x20u, 0x7ca803a6u); /* mtlr r5 */
					ns_test_data_mmu_store_be32(hi_host + 0x24u, 0x4e800020u); /* blr */

					ns_test_data_mmu_store_be32(sheepmem_ram + 0x00u, 0x38630001u); /* addi r3, r3, 1 */
					ns_test_data_mmu_store_be32(sheepmem_ram + 0x04u, 0x4e800020u); /* blr */

					auto prep_cpu_ir1 = [&]() {
						cpu->configure_data_mmu_for_test(
							0x00000020u, NS_TEST_DATA_MMU_SDR1,
							ea_hi >> 28, vsid_hi,
							NS_TEST_DATA_MMU_KDP, NS_TEST_DATA_MMU_TABLE);
						pml_live_notify_sr(ea_hi >> 28, vsid_hi);
						pml_live_notify_sdr1(NS_TEST_DATA_MMU_SDR1);
						pml_live_notify_msr(0x00000020u);
						cpu->set_register(powerpc_registers::LR, any_register(ret_stub_pc));
						cpu->set_register(powerpc_registers::GPR(3), any_register(0u));
						cpu->set_register(powerpc_registers::GPR(7), any_register(sheepmem_ea));
					};

					auto require_live = [](bool cond, const char *why) {
						if (!cond)
							fprintf(stderr, "[JIT-XL-HIGH-VA-SELFTEST] FAIL reason=%s\n", why);
						return cond;
					};
					bool live_ok = unit_ok;

					if (interp_range_mode) {
						/* Dedicated NS_JIT_INTERP_RANGE=3e50000c-3e500028,10100000-10100008,20100000-20100008
						 * trial: entry 0x3e500000 compiles in the JIT while the excluded loop/return
						 * range [0x3e50000c, 0x3e500028) and low-RAM RAMBase+0x100000 stay uncompiled
						 * and zero handoff counters fire on excluded PCs. */
						setenv("NS_JIT_XLATE_HIGH_VA_HANDOFF", "1", 1);
						ppc_jit_aarch64_xlate_handoff_reload();
						ppc_jit_aarch64_flush();
						cpu->invalidate_cache();
						cpu->reset_spcflags_for_test();
						guest_xlate_flush_all("fixture-interp-range");
						uint64_t m0 = 0, g0 = 0, r0 = 0;
						ppc_jit_aarch64_xlate_handoff_counts(&m0, &g0, &r0);
						prep_cpu_ir1();
						cpu->execute(ea_hi);
						const uint32 r3_ir = (uint32)cpu->get_register(powerpc_registers::GPR(3)).i;
						uint64_t m1 = 0, g1 = 0, r1 = 0;
						ppc_jit_aarch64_xlate_handoff_counts(&m1, &g1, &r1);
						live_ok = live_ok &&
							require_live(r3_ir == 352u, "interp-range-r3") &&
							require_live(ppc_jit_aarch64_has_block(ea_hi), "interp-range-entry-compiled") &&
							require_live(!ppc_jit_aarch64_has_block(ea_hi + 0x14u),
							             "interp-range-return-excluded") &&
							require_live(!ppc_jit_aarch64_is_compilable_at(RAMBase + 0x00100000u, 0x20u),
							             "interp-range-low-ram-excluded") &&
							require_live(m1 == m0 && g1 == g0 && (r1 - r0) == 1u,
							             "interp-range-no-handoff-bounce");
						if (live_ok)
							fprintf(stderr, "[JIT-XL-HIGH-VA-SELFTEST] case=live-exec-interp-range PASS\n");
					}

					/* 17. live-exec-warm-and-no-dup-decode: with handoff=1, returning from
					 * SheepMem thunk 0x50510000 to high-VA 0x3e500014 compiles 0x3e500014 in
					 * the native JIT, and a second 32-call run decodes ZERO new IR=1 blocks
					 * (reusing existing decode-cache entries via goto pdi_execute). */
					if (!interp_range_mode && live_ok) {
						setenv("NS_JIT_XLATE_HIGH_VA_HANDOFF", "1", 1);
						ppc_jit_aarch64_xlate_handoff_reload();
						ppc_jit_aarch64_flush();
						cpu->invalidate_cache();
						cpu->reset_spcflags_for_test();
						guest_xlate_flush_all("fixture-warm");

						uint64_t m0 = 0, g0 = 0, r0 = 0;
						ppc_jit_aarch64_xlate_handoff_counts(&m0, &g0, &r0);
						prep_cpu_ir1();
						cpu->execute(ea_hi);
						const uint32 r3_run1 = (uint32)cpu->get_register(powerpc_registers::GPR(3)).i;
						uint64_t m1 = 0, g1 = 0, r1 = 0;
						ppc_jit_aarch64_xlate_handoff_counts(&m1, &g1, &r1);
						live_ok = live_ok &&
							require_live(r3_run1 == 352u, "live-run1-r3") &&
							require_live(ppc_jit_aarch64_has_block(ea_hi + 0x14u), "live-return-compiled") &&
							require_live((m1 - m0) >= 31u, "live-memo-hits");

						uint64_t dc_before[11] = {};
						ns_xlate_dcache_counts(dc_before);
						prep_cpu_ir1();
						cpu->execute(ea_hi);
						const uint32 r3_run2 = (uint32)cpu->get_register(powerpc_registers::GPR(3)).i;
						uint64_t dc_after[11] = {};
						ns_xlate_dcache_counts(dc_after);
						uint64_t m2 = 0, g2 = 0, r2 = 0;
						ppc_jit_aarch64_xlate_handoff_counts(&m2, &g2, &r2);
						live_ok = live_ok &&
							require_live(r3_run2 == 352u, "live-run2-r3") &&
							require_live(dc_after[2] == dc_before[2], "live-zero-duplicate-ir1-decodes");
						if (live_ok)
							fprintf(stderr, "[JIT-XL-HIGH-VA-SELFTEST] case=live-exec-warm PASS\n");
					}

					/* 18. live-exec-gate-fallback: warm 0x3e500014 into my_block_cache (deferred
					 * handoff in Case 17 intentionally avoided decoding 0x3e500014 into
					 * my_block_cache at all), then flush the JIT code cache while keeping
					 * my_block_cache warm. With handoff=0, a full 32-iteration run stays trapped
					 * in skip_jit and leaves 0x3e500014 uncompiled. With handoff=1 and a cold
					 * fetch-class memo slot, skip_jit's ns_xlate_dcache_gate fallback hands
					 * 0x3e500014 to pdi_execute (gate_hits +1, dcache_reused +1, compiled). */
					if (!interp_range_mode && live_ok) {
						setenv("NS_JIT_XLATE_HIGH_VA_HANDOFF", "0", 1);
						ppc_jit_aarch64_xlate_handoff_reload();
						ppc_jit_aarch64_flush();
						cpu->reset_spcflags_for_test();
						prep_cpu_ir1();
						cpu->execute(ea_hi); /* decodes 0x3e500014 into my_block_cache on iter 1 */

						ppc_jit_aarch64_flush(); /* keeps my_block_cache warm, clears jit_bc */
						cpu->reset_spcflags_for_test();
						prep_cpu_ir1();
						cpu->execute(ea_hi);
						const uint32 r3_trapped = (uint32)cpu->get_register(powerpc_registers::GPR(3)).i;
						live_ok = live_ok &&
							require_live(r3_trapped == 352u, "rollback-warm-dcache-r3") &&
							require_live(!ppc_jit_aarch64_has_block(ea_hi + 0x14u),
							             "rollback-leaves-warm-dcache-return-uncompiled");

						/* Now arm handoff=1, evict s_xl_fc slot for ea_hi+0x14 while keeping
						 * 0x3e500014 cached in my_block_cache, and enter directly at sheepmem_ea
						 * with LR=ea_hi+0x14 so ea_hi does not warm s_xl_fc first. */
						setenv("NS_JIT_XLATE_HIGH_VA_HANDOFF", "1", 1);
						ppc_jit_aarch64_xlate_handoff_reload();
						void *memo_slot = ns_xlate_jit_fetch_memo_entry(ea_hi + 0x14u);
						if (memo_slot)
							memset(memo_slot, 0, 16);
						uint64_t m0 = 0, g0 = 0, r0 = 0;
						ppc_jit_aarch64_xlate_handoff_counts(&m0, &g0, &r0);

						prep_cpu_ir1();
						cpu->set_register(powerpc_registers::GPR(6), any_register(1u));
						cpu->set_register(powerpc_registers::GPR(5), any_register(ret_stub_pc));
						cpu->set_register(powerpc_registers::LR, any_register(ea_hi + 0x14u));
						cpu->execute(sheepmem_ea);
						const uint32 r3_gate = (uint32)cpu->get_register(powerpc_registers::GPR(3)).i;
						uint64_t m1 = 0, g1 = 0, r1 = 0;
						ppc_jit_aarch64_xlate_handoff_counts(&m1, &g1, &r1);
						live_ok = live_ok &&
							require_live(r3_gate == 11u, "live-gate-r3") &&
							require_live((g1 - g0) == 1u, "live-gate-hit-once") &&
							require_live((r1 - r0) >= 1u, "live-gate-dcache-reused") &&
							require_live(ppc_jit_aarch64_has_block(ea_hi + 0x14u),
							             "live-gate-compiled-return");
						if (live_ok)
							fprintf(stderr, "[JIT-XL-HIGH-VA-SELFTEST] case=live-exec-gate-fallback PASS\n");
					}

					/* 19. live-exec-rollback: even when native JIT blocks ALREADY exist for
					 * 0x3e50000c and 0x3e500014, setting handoff=0 traps both blocks inside
					 * skip_jit once they are in my_block_cache (zero memo_hits/gate_hits and
					 * +31 extra decode-cache ir1_hits from 0x3e50000c running interpreted
					 * instead of chaining natively from 0x3e500014). */
					if (!interp_range_mode && live_ok) {
						setenv("NS_JIT_XLATE_HIGH_VA_HANDOFF", "1", 1);
						ppc_jit_aarch64_xlate_handoff_reload();
						prep_cpu_ir1();
						cpu->execute(ea_hi); /* ensure both 0x3e50000c and 0x3e500014 are JIT-compiled */

						setenv("NS_JIT_XLATE_HIGH_VA_HANDOFF", "0", 1);
						ppc_jit_aarch64_xlate_handoff_reload();
						prep_cpu_ir1();
						cpu->execute(ea_hi); /* warm 0x3e50000c into my_block_cache as well */

						uint64_t dc_off0[11] = {}, dc_off1[11] = {};
						uint64_t m_off0 = 0, g_off0 = 0, r_off0 = 0, m_off1 = 0, g_off1 = 0, r_off1 = 0;
						ns_xlate_dcache_counts(dc_off0);
						ppc_jit_aarch64_xlate_handoff_counts(&m_off0, &g_off0, &r_off0);
						prep_cpu_ir1();
						cpu->execute(ea_hi);
						ns_xlate_dcache_counts(dc_off1);
						ppc_jit_aarch64_xlate_handoff_counts(&m_off1, &g_off1, &r_off1);
						const uint64_t hits_off = dc_off1[0] - dc_off0[0];
						const uint32 r3_off = (uint32)cpu->get_register(powerpc_registers::GPR(3)).i;

						setenv("NS_JIT_XLATE_HIGH_VA_HANDOFF", "1", 1);
						ppc_jit_aarch64_xlate_handoff_reload();
						uint64_t dc_on0[11] = {}, dc_on1[11] = {};
						uint64_t m_on0 = 0, g_on0 = 0, r_on0 = 0, m_on1 = 0, g_on1 = 0, r_on1 = 0;
						ns_xlate_dcache_counts(dc_on0);
						ppc_jit_aarch64_xlate_handoff_counts(&m_on0, &g_on0, &r_on0);
						prep_cpu_ir1();
						cpu->execute(ea_hi);
						ns_xlate_dcache_counts(dc_on1);
						ppc_jit_aarch64_xlate_handoff_counts(&m_on1, &g_on1, &r_on1);
						const uint64_t hits_on = dc_on1[0] - dc_on0[0];
						const uint32 r3_on = (uint32)cpu->get_register(powerpc_registers::GPR(3)).i;

						live_ok = live_ok &&
							require_live(r3_off == 352u && r3_on == 352u, "live-rollback-r3") &&
							require_live(m_off1 == m_off0 && g_off1 == g_off0 && r_off1 == r_off0,
							             "live-rollback-zero-handoffs") &&
							require_live((m_on1 - m_on0) == 32u && (r_on1 - r_on0) >= 32u,
							             "live-armed-32-handoffs") &&
							require_live(hits_on <= 35u, "live-deferred-dcache-zero-phantom-hits") &&
							require_live(hits_off >= hits_on + 60u,
							             "live-rollback-traps-even-compiled-blocks");
						if (live_ok)
							fprintf(stderr,
							        "[JIT-XL-HIGH-VA-SELFTEST] case=live-exec-rollback PASS "
							        "(ir1_hits_on=%llu ir1_hits_off=%llu)\n",
							        (unsigned long long)hits_on, (unsigned long long)hits_off);
					}

					/* 20. live-exec-deferred-dcache-decline: exercise the rare path where Site A
					 * jumps to pdi_execute with deferred_dcache=true, and Site 1 declines back
					 * into skip_jit: (fn == NULL because the real PTE frame maps to an incomplete
					 * cached block), verifying both cold (!bi -> decode) and warm (bi != NULL ->
					 * ns_xlate_dcache_gate) recovery at skip_jit:. */
					if (!interp_range_mode && live_ok) {
						setenv("NS_JIT_XLATE_HIGH_VA_HANDOFF", "1", 1);
						ppc_jit_aarch64_xlate_handoff_reload();
						ppc_jit_aarch64_flush();
						cpu->invalidate_cache();
						cpu->reset_spcflags_for_test();

						/* Sub-run A: my_block_cache is cold (!bi at skip_jit:). */
						live_ok = live_ok &&
							require_live(ppc_jit_aarch64_test_seed_xl_deferred_decline(
							                 ea_hi + 0x14u, pa_hi, pa_hi + 0x1000u),
							             "seed-deferred-decline-cold");
						prep_cpu_ir1();
						cpu->set_register(powerpc_registers::GPR(6), any_register(1u));
						cpu->set_register(powerpc_registers::GPR(5), any_register(ret_stub_pc));
						cpu->set_register(powerpc_registers::LR, any_register(ea_hi + 0x14u));
						cpu->execute(sheepmem_ea);
						const uint32 r3_cold_dec = (uint32)cpu->get_register(powerpc_registers::GPR(3)).i;

						/* Sub-run B: my_block_cache is warm (bi != NULL at skip_jit:). */
						uint64_t dc_w0[11] = {}, dc_w1[11] = {};
						ns_xlate_dcache_counts(dc_w0);
						live_ok = live_ok &&
							require_live(ppc_jit_aarch64_test_seed_xl_deferred_decline(
							                 ea_hi + 0x14u, pa_hi, pa_hi + 0x1000u),
							             "seed-deferred-decline-warm");
						prep_cpu_ir1();
						cpu->set_register(powerpc_registers::GPR(6), any_register(1u));
						cpu->set_register(powerpc_registers::GPR(5), any_register(ret_stub_pc));
						cpu->set_register(powerpc_registers::LR, any_register(ea_hi + 0x14u));
						cpu->execute(sheepmem_ea);
						ns_xlate_dcache_counts(dc_w1);
						const uint32 r3_warm_dec = (uint32)cpu->get_register(powerpc_registers::GPR(3)).i;

						live_ok = live_ok &&
							require_live(r3_cold_dec == 11u, "deferred-decline-cold-r3") &&
							require_live(r3_warm_dec == 11u, "deferred-decline-warm-r3") &&
							require_live(dc_w1[2] == dc_w0[2], "deferred-decline-warm-no-redecode");
						ppc_jit_aarch64_flush();
						if (live_ok)
							fprintf(stderr,
							        "[JIT-XL-HIGH-VA-SELFTEST] case=live-exec-deferred-dcache-decline PASS\n");
					}

					/* Restore original NS_JIT_XLATE_HIGH_VA_HANDOFF env and latch; atexit
					 * ns_xlate_report() emits the final [XLATE] REPORT high_va_handoff{...}. */
					if (had_orig_switch)
						setenv("NS_JIT_XLATE_HIGH_VA_HANDOFF", orig_switch_buf, 1);
					else
						unsetenv("NS_JIT_XLATE_HIGH_VA_HANDOFF");
					ppc_jit_aarch64_xlate_handoff_reload();
					ok = live_ok;
				} else {
					fprintf(stderr, "[JIT-XL-HIGH-VA-SELFTEST] REJECT xlate arm failed\n");
				}
				paged_mmu_set_phys_reader(NULL, NULL);
				pml_set_phys_reader_flat(0);
				pml_live_reset();
			}

			guest_data_mmu_live_reset_geometry();
			ROMBase = saved_rom_base;
			ROMBaseHost = saved_rom_host;
			PVR = saved_pvr;
			munmap(sheepmem_ram, sheepmem_sz);
			munmap(rom_ram, rom_sz);
			munmap(low_ram, NS_TEST_DATA_MMU_LOW_SIZE);
			fprintf(stderr, "[JIT-XL-HIGH-VA-SELFTEST] %s\n", ok ? "PASS" : "FAIL");
			cpu->set_register(powerpc_registers::GPR(3), any_register((uint32)(ok ? 1 : 0)));
			ppc_jit_aarch64_exit();
			goto regdump;
#endif
		}
	}
	{
		/* Guest-generated-code fixture (see ns_test_jit_guest_codegen).  It
		 * must run before the NS_TEST_JIT block below, which initialises the
		 * JIT itself with a fixed 1 MiB cache and bypasses execute(); here
		 * execute() owns JIT initialisation, so NS_JIT_CACHE_KB applies. */
		const char *gc = getenv("NS_TEST_JIT_GUEST_CODEGEN");
		const char *gc_jit = getenv("NS_TEST_JIT");
		if (gc && *gc) {
			const unsigned long gc_words = strtoul(gc, NULL, 0);
			if (s_in_batch || !gc_jit || strcmp(gc_jit, "1") != 0 ||
			    gc_words == 0 || gc_words > NS_TEST_GUEST_CODEGEN_MAX_WORDS) {
				fprintf(stderr, "[JIT-GUEST-CODEGEN-SELFTEST] REJECT needs single mode, "
				        "NS_TEST_JIT=1 and 1..%u output words\n",
				        NS_TEST_GUEST_CODEGEN_MAX_WORDS);
				return true;
			}
			const bool ok = ns_test_jit_guest_codegen(cpu, test_ram, test_ram_size,
			                                          test_addr, (unsigned)gc_words);
			fprintf(stderr, "[JIT-GUEST-CODEGEN-SELFTEST] %s\n", ok ? "PASS" : "FAIL");
			ppc_jit_aarch64_exit();
			goto regdump;
		}
	}
	{
		const char *use_jit = getenv("NS_TEST_JIT");
		if (use_jit && *use_jit && strcmp(use_jit, "0") != 0) {
			/* #1317: arm the three block-entry observers HERE, because the
			 * success path below never calls cpu->execute() and therefore never
			 * reaches the `execute_depth == 1` bank that #1256 arms them from.
			 * Before this, an instrument armed under NS_TEST_JIT=1 printed
			 * nothing at all -- not even its armed receipt -- so "armed and the
			 * lane is dead" and "never armed" were the same empty log, in the
			 * lane used for interpreter-vs-JIT differentials. Arming makes the
			 * run state a verdict (VOID here, since the observer bank is not on
			 * this path; LIVENESS if a compile failure hands control to
			 * execute() and the bank does run). The banner names the reason so
			 * the operator does not read VOID as "the target was not reached".
			 * Silent when nothing is armed, so the 422-vector test-jit gate is
			 * byte-identical. */
			if (ns_block_observers_arm_for_harness())
				fprintf(stderr,
					"[HARNESS] NS_TEST_JIT=1 drives compiled blocks directly and "
					"bypasses powerpc_cpu::execute(), so the JIT block-entry observer "
					"bank that hosts NS_M18_REACH / NS_M18_TRACE_68K / NS_PROBE_PC is "
					"NOT on this path. The armed instruments below report their own "
					"verdict (VOID = unmeasured, not a zero). See issue #1317.\n");
			/* Batch: init the JIT once for the session (earlier vectors already flushed
			   ppc_jit_aarch64_flush() above); Single: init/exit around this vector. */
			bool jit_ready;
			if (s_in_batch) {
				if (!s_session_jit_inited && !ppc_jit_aarch64_is_inited())
					s_session_jit_inited = ppc_jit_aarch64_init(1024);
				else
					s_session_jit_inited = ppc_jit_aarch64_is_inited();
				jit_ready = s_session_jit_inited;
			} else {
				jit_ready = ppc_jit_aarch64_init(retry_tail_test?65536:1024);
			}
			if (jit_ready) {
                    if(retry_tail_test) {
                        cpu->jit_set_active();
                        auto *retry_regs=static_cast<powerpc_registers *>(cpu->regs_for_jit());
                        ppc_jit_block bodies[4]={};
                        bool ok=ppc_jit_aarch64_test_retry_tail_reuse(test_ram,test_ram_size,retry_regs,bodies);
                        // #2927: the leader table depends on NS_JIT_NATIVE_SYSREG; read it.
                        uint32_t pcs[4]={},ops[4][6]={};unsigned n[4]={};
                        const unsigned leaders=ppc_jit_aarch64_retry_tail_leader_count();
                        for(unsigned i=0;i<leaders&&i<4;++i)ppc_jit_aarch64_retry_tail_leader(i,&pcs[i],&n[i],ops[i]);
                        constexpr size_t fb=offsetof(powerpc_registers,spcflags),fe=fb+sizeof(retry_regs->spcflags);
                        constexpr size_t arch_end=offsetof(powerpc_registers,ras_top);
                        uint8_t saved[arch_end],expected[arch_end];
                        for(unsigned i=0;i<leaders&&i<4&&ok;++i)for(unsigned variant=0;variant<2&&ok;++variant) {
                            for(unsigned g=0;g<32;++g)retry_regs->gpr[g]=0x13579bdfu^(g*0x10204081u)^variant;
                            // #2927: with native SPRG the 00f15928 body runs mtlr r25 ... beqlr in one
                            // block. An odd r25 would make LR a Mixed Mode request, which native bclr
                            // deliberately hands back to the dispatcher unexecuted; seed an even code
                            // address (as the fixture's own r25 does) so both CR variants compare the
                            // executed branch.
                            retry_regs->gpr[25]=0x00f15ae0u+variant*8u;
                            retry_regs->pc=pcs[i];retry_regs->lr=0x00f15aa0u+variant*4u;retry_regs->cr.set(variant?0xffffffffu:0u);
                            memcpy(saved,retry_regs,fb);memcpy(saved+fe,(uint8_t*)retry_regs+fe,sizeof(saved)-fe);
                            for(unsigned w=0;w<n[i];++w)cpu->jit_interp_one(ops[i][w],pcs[i]+w*4u);
                            memcpy(expected,retry_regs,fb);memcpy(expected+fe,(uint8_t*)retry_regs+fe,sizeof(expected)-fe);
                            memcpy(retry_regs,saved,fb);memcpy((uint8_t*)retry_regs+fe,saved+fe,sizeof(saved)-fe);
                            const uint64_t before_count=ns_icount_state()->total;
                            ppc_jit_invoke((ppc_jit_entry_fn)(void *)bodies[i].code, retry_regs);
                            const uint64_t executed=ns_icount_state()->total-before_count;
                            ok=(!ns_icount_armed() || executed==n[i]) && memcmp(expected,retry_regs,fb)==0 && memcmp(expected+fe,(uint8_t*)retry_regs+fe,sizeof(expected)-fe)==0;
                            fprintf(stderr,"[JIT-RETRY-TAIL-SELFTEST] leader=%08x variant=%u full-state=%s\n",pcs[i],variant,ok?"PASS":"FAIL");
                        }
                        fprintf(stderr,"[JIT-RETRY-TAIL-SELFTEST] %s\n",ok?"PASS":"FAIL");
                        cpu->set_register(powerpc_registers::GPR(3),any_register((uint32)(ok?1:0)));
                        if(!s_in_batch)ppc_jit_aarch64_exit();goto regdump;
                    }

                if (retry_sc_test) {
                    cpu->jit_set_active();
                    auto *retry_regs = static_cast<powerpc_registers *>(cpu->regs_for_jit());
                    ppc_jit_block revived = {}, retry_caller = {};
                    bool ok = ppc_jit_aarch64_test_retry_sc_reuse(
                        test_ram,test_ram_size,retry_regs,&revived,&retry_caller);
                    // Actual native body versus the existing interpreter, with
                    // full architectural-state equality after SC. Entry/handler
                    // configuration comes from the ordinary exception fixture.
                    if (ok) {
                        // spcflags is an atomic host-control field, not guest
                        // architectural state: neither copy nor overwrite it.
                        constexpr size_t flags_begin=offsetof(powerpc_registers,spcflags);
                        constexpr size_t flags_end=flags_begin+sizeof(retry_regs->spcflags);
                        constexpr size_t arch_end=offsetof(powerpc_registers,ras_top);
                        uint8 initial[arch_end], expected[arch_end];
                        for (unsigned i=0;i<32;++i) retry_regs->gpr[i]=0x13579bdfu ^ (i*0x10204081u);
                        for(unsigned i=0;i<32;++i)retry_regs->fpr[i].j=UINT64_C(0x3ff0010203040506)+(UINT64_C(0x102030405)*i);
                        for(unsigned i=0;i<sizeof(retry_regs->vr);++i)((uint8*)retry_regs->vr)[i]=(uint8)(i*37u+11u);
                        retry_regs->lr=0x12345678u;retry_regs->ctr=0xfedcba98u;
                        retry_regs->reserve_valid=1;retry_regs->reserve_addr=0x00f1b040u;
                        for(unsigned i=0;i<64;++i)test_ram[0x00f1b000u+i]=(uint8)(i*29u+7u);
                        std::vector<uint8> initial_memory(test_ram,test_ram+test_ram_size);
                        retry_regs->pc=0x00f158dcu; retry_regs->cr.set(0x91234567u);
                        const uint32 initial_msr=retry_regs->msr;
                        memcpy(initial,retry_regs,flags_begin);
                        memcpy(initial+flags_end,(uint8 *)retry_regs+flags_end,sizeof(initial)-flags_end);
                        cpu->jit_interp_one(0x48000040u,0x00f158dcu);
                        cpu->jit_interp_one(0x3800fffdu,0x00f1591cu);
                        cpu->jit_interp_one(0x44000002u,0x00f15920u);
                        std::vector<uint8> expected_memory(test_ram,test_ram+test_ram_size);
                        memcpy(expected,retry_regs,flags_begin);
                        memcpy(expected+flags_end,(uint8 *)retry_regs+flags_end,sizeof(expected)-flags_end);
                        memcpy(retry_regs,initial,flags_begin);
                        memcpy((uint8 *)retry_regs+flags_end,initial+flags_end,sizeof(initial)-flags_end);
                        memcpy(test_ram,initial_memory.data(),test_ram_size);
                        cpu->set_msr_for_test(initial_msr);
                        const uint64_t native_icount_before=ns_icount_state()->total;
                        const uint64_t native_lane_before=ns_icount_state()->lane[NS_VIRT_TICK_LANE_JIT];
                        ppc_jit_invoke((ppc_jit_entry_fn)(void *)retry_caller.code, retry_regs);
                        if (retry_regs->pc == 0x00f1591cu)
                            ppc_jit_invoke((ppc_jit_entry_fn)(void *)revived.code, retry_regs);
                        const uint64_t native_icount=ns_icount_state()->total-native_icount_before;
                        const uint64_t native_lane=ns_icount_state()->lane[NS_VIRT_TICK_LANE_JIT]-native_lane_before;
                        const bool memory_ok=memcmp(test_ram,expected_memory.data(),test_ram_size)==0;
                        const bool count_ok=!ns_icount_armed() || (native_icount==3 && native_lane==3);
                        fprintf(stderr,"[JIT-RETRY-SC-STATE] memory=%s reserve_valid=%u reserve_addr=%08x native_lane=%llu full_asymmetric_bank=1\n",
                            memory_ok?"PASS":"FAIL",retry_regs->reserve_valid,retry_regs->reserve_addr,(unsigned long long)native_lane);
                        fprintf(stderr,"[JIT-RETRY-SC-INCOMING-SELFTEST] native_icount=%llu armed=%u expected=3\n",
                            (unsigned long long)native_icount,ns_icount_armed());
                        ok=count_ok && memory_ok && memcmp(expected,retry_regs,flags_begin)==0 &&
                           memcmp(expected+flags_end,(uint8 *)retry_regs+flags_end,sizeof(expected)-flags_end)==0;
                        fprintf(stderr,"[JIT-RETRY-SC-SELFTEST] full-state=%s pc=%08x srr0=%08x srr1=%08x\n",
                            ok?"PASS":"FAIL",retry_regs->pc,
                            retry_regs->srr0,retry_regs->srr1);
                    }
                    fprintf(stderr,"[JIT-RETRY-SC-SELFTEST] %s\n",ok?"PASS":"FAIL");
                    cpu->set_register(powerpc_registers::GPR(3),any_register((uint32)(ok?1:0)));
                    if(!s_in_batch)ppc_jit_aarch64_exit();
                    goto regdump;
                }
				const char *content_reuse_selftest=getenv("NS_TEST_JIT_CONTENT_REUSE");
				if(content_reuse_selftest && strcmp(content_reuse_selftest,"1")==0){
					/* #2601 asset-free lifecycle fixture for NS_JIT_CONTENT_REUSE. */
					cpu->jit_set_active();
					auto *reuse_regs=static_cast<powerpc_registers *>(cpu->regs_for_jit());
					bool ok=ppc_jit_aarch64_test_content_reuse(test_ram,test_ram_size,reuse_regs);
					fprintf(stderr,"[JIT-CONTENT-REUSE-SELFTEST] %s\n",ok?"PASS":"FAIL");
					cpu->set_register(powerpc_registers::GPR(3),any_register((uint32)(ok?1:0)));
					if(!s_in_batch)ppc_jit_aarch64_exit();
					goto regdump;
				}
				const char *xl_cross_selftest=getenv("NS_TEST_JIT_XL_CROSS_CHAIN");
				if(xl_cross_selftest && strcmp(xl_cross_selftest,"1")==0){
					/* #2871 perf3: cross-page RAM chain guard fixture (ppc-jit xl-cross-chain-fixture.inc). */
					auto *xl_regs=static_cast<powerpc_registers *>(cpu->regs_for_jit());
					bool ok=ppc_jit_aarch64_test_xl_cross_chain(test_ram,test_ram_size,xl_regs);
					fprintf(stderr,"[JIT-XL-CROSS-SELFTEST] %s\n",ok?"PASS":"FAIL");
					cpu->set_register(powerpc_registers::GPR(3),any_register((uint32)(ok?1:0)));
					if(!s_in_batch)ppc_jit_aarch64_exit();
					goto regdump;
				}
				const char *veneer_selftest=getenv("NS_TEST_JIT_CHAIN_VENEER");
				if(veneer_selftest && strcmp(veneer_selftest,"1")==0){
					/* #275: far-link veneer fixture (ppc-jit chain-veneer-fixture.inc). */
					auto *v_regs=static_cast<powerpc_registers *>(cpu->regs_for_jit());
					bool ok=ppc_jit_aarch64_test_chain_veneer(test_ram,test_ram_size,v_regs);
					fprintf(stderr,"[JIT-CHAIN-VENEER-SELFTEST] %s\n",ok?"PASS":"FAIL");
					cpu->set_register(powerpc_registers::GPR(3),any_register((uint32)(ok?1:0)));
					if(!s_in_batch)ppc_jit_aarch64_exit();
					goto regdump;
				}
                const char *wp4_native_test=getenv("NS_TEST_JIT_WP4_CONTEXT_NATIVE");
                if (wp4_native_test && strcmp(wp4_native_test,"1")==0) {
                    cpu->jit_set_active();
                    auto *test_regs=static_cast<powerpc_registers *>(cpu->regs_for_jit());
                    const bool ok=ppc_jit_aarch64_test_wp4_context_native(test_ram,test_ram_size,test_regs);
                    fprintf(stderr,"[JIT-WP4-CONTEXT-SELFTEST] %s\n",ok?"PASS":"FAIL");
                    cpu->set_register(powerpc_registers::GPR(3),any_register((uint32)(ok?1:0)));
                    if (!s_in_batch) ppc_jit_aarch64_exit();
                    goto regdump;
                }
				const char *xlfh_selftest=getenv("NS_TEST_JIT_XLATE_FAST_HIT");
				if(xlfh_selftest && (strcmp(xlfh_selftest,"1")==0 || strcmp(xlfh_selftest,"switch")==0)){
					/* #3174 WP6: translated-access fast hit path fixture (ppc-jit xlate-fast-hit-fixture.inc). */
					cpu->jit_set_active();   /* slow exits call the interpreter bridge */
					auto *xlfh_regs=static_cast<powerpc_registers *>(cpu->regs_for_jit());
					bool ok=ppc_jit_aarch64_test_xlate_fast_hit(test_ram,test_ram_size,xlfh_regs);
					fprintf(stderr,"[JIT-XLFH-SELFTEST] %s\n",ok?"PASS":"FAIL");
					cpu->set_register(powerpc_registers::GPR(3),any_register((uint32)(ok?1:0)));
					if(!s_in_batch)ppc_jit_aarch64_exit();
					goto regdump;
				}
				const char *ea_wrap_selftest=getenv("NS_TEST_JIT_EA_WRAP");
				if(ea_wrap_selftest && *ea_wrap_selftest){
					/* #3730: 32-bit guest EA wrap past 2^32 fixture (ppc-jit ea-wrap-fixture.inc). */
					cpu->jit_set_active();
					auto *ew_regs=static_cast<powerpc_registers *>(cpu->regs_for_jit());
					auto interp_cb=[](void *ctx,uint32_t op,uint32_t pc)->void{
						static_cast<sheepshaver_cpu *>(ctx)->jit_interp_one(op,pc);
					};
					bool ok=ppc_jit_aarch64_test_ea_wrap(test_ram,test_ram_size,ew_regs,interp_cb,cpu);
					fprintf(stderr,"[JIT-EA-WRAP-SELFTEST] %s\n",ok?"PASS":"FAIL");
					cpu->set_register(powerpc_registers::GPR(3),any_register((uint32)(ok?1:0)));
					if(!s_in_batch)ppc_jit_aarch64_exit();
					goto regdump;
				}
				const char *rev_cancel_selftest=getenv("NS_TEST_JIT_REV_CANCEL");
				if(rev_cancel_selftest && *rev_cancel_selftest){
					/* Track B3: scalar lwz/lwzu + stw/stwu REV cancellation fixture & microbenchmark. */
					cpu->jit_set_active();
					auto *rc_regs=static_cast<powerpc_registers *>(cpu->regs_for_jit());
					auto interp_cb=[](void *ctx,uint32_t op,uint32_t pc)->void{
						static_cast<sheepshaver_cpu *>(ctx)->jit_interp_one(op,pc);
					};
					bool ok=ppc_jit_aarch64_test_rev_cancel(test_ram,test_ram_size,rc_regs,interp_cb,cpu);
					fprintf(stderr,"[JIT-REV-CANCEL-SELFTEST] %s\n",ok?"PASS":"FAIL");
					cpu->set_register(powerpc_registers::GPR(3),any_register((uint32)(ok?1:0)));
					if(!s_in_batch)ppc_jit_aarch64_exit();
					goto regdump;
				}
				const char *same_page_ebb_selftest=getenv("NS_TEST_JIT_SAME_PAGE_EBB");
				if(same_page_ebb_selftest && *same_page_ebb_selftest){
					/* Track 3.3: Same-Page EBB differential parity & barrier fixture. */
					cpu->jit_set_active();
					auto *ebb_regs=static_cast<powerpc_registers *>(cpu->regs_for_jit());
					auto interp_cb=[](void *ctx,uint32_t op,uint32_t pc)->void{
						static_cast<sheepshaver_cpu *>(ctx)->jit_interp_one(op,pc);
					};
					bool ok=ppc_jit_aarch64_test_same_page_ebb(test_ram,test_ram_size,ebb_regs,interp_cb,cpu);
					fprintf(stderr,"[JIT-EBB-SELFTEST] %s\n",ok?"PASS":"FAIL");
					cpu->set_register(powerpc_registers::GPR(3),any_register((uint32)(ok?1:0)));
					if(!s_in_batch)ppc_jit_aarch64_exit();
					goto regdump;
				}
				const char *ift_selftest=getenv("NS_TEST_JIT_INDIRECT_FALLTHROUGH");
				if(ift_selftest && strcmp(ift_selftest,"1")==0){
					/* #2927 C4 stage 1: not-taken conditional bclr/bcctr exit choice fixture. */
					cpu->jit_set_active();   /* the taken bcctr arm calls the interpreter bridge */
					auto *ift_regs=static_cast<powerpc_registers *>(cpu->regs_for_jit());
					bool ok=ppc_jit_aarch64_test_indirect_fallthrough(test_ram,test_ram_size,ift_regs);
					fprintf(stderr,"[JIT-NOTTAKEN-FT-SELFTEST] %s\n",ok?"PASS":"FAIL");
					cpu->set_register(powerpc_registers::GPR(3),any_register((uint32)(ok?1:0)));
					if(!s_in_batch)ppc_jit_aarch64_exit();
					goto regdump;
				}
				const char *ilk_selftest=getenv("NS_TEST_JIT_INDIRECT_LOOKUP");
				if(ilk_selftest && strcmp(ilk_selftest,"1")==0){
					/* #2927 C4 stage 2: taken bclr/bcctr inline lookup exit choice fixture. */
					cpu->jit_set_active();   /* a bcctr miss calls the interpreter bridge */
					auto *ilk_regs=static_cast<powerpc_registers *>(cpu->regs_for_jit());
					bool ok=ppc_jit_aarch64_test_indirect_lookup(test_ram,test_ram_size,ilk_regs);
					fprintf(stderr,"[JIT-ILOOKUP-SELFTEST] %s\n",ok?"PASS":"FAIL");
					cpu->set_register(powerpc_registers::GPR(3),any_register((uint32)(ok?1:0)));
					if(!s_in_batch)ppc_jit_aarch64_exit();
					goto regdump;
				}
				const char *ras_edge_selftest=getenv("NS_TEST_JIT_RAS_EDGE");
				if(ras_edge_selftest && strcmp(ras_edge_selftest,"1")==0){
					/* #36 Wave 2: Ptolemy ras-jit.c edge tests + RAS census fixture. */
					cpu->jit_set_active();
					auto *ras_regs=static_cast<powerpc_registers *>(cpu->regs_for_jit());
					bool ok=ppc_jit_aarch64_test_ras_edge(test_ram,test_ram_size,ras_regs);
					fprintf(stderr,"[JIT-RAS-EDGE-SELFTEST] %s\n",ok?"PASS":"FAIL");
					cpu->set_register(powerpc_registers::GPR(3),any_register((uint32)(ok?1:0)));
					if(!s_in_batch)ppc_jit_aarch64_exit();
					goto regdump;
				}
				const char *gcl_selftest=getenv("NS_TEST_JIT_GUEST_CLOCK_LATCH");
				if(gcl_selftest && strcmp(gcl_selftest,"1")==0){
					/* #2927 C4 step 3a: Ticks producer latch vs inline-hit routes (fixture). */
					cpu->jit_set_active();   /* a bcctr miss calls the interpreter bridge */
					auto *gcl_regs=static_cast<powerpc_registers *>(cpu->regs_for_jit());
					bool ok=ppc_jit_aarch64_test_guest_clock_latch(test_ram,test_ram_size,gcl_regs);
					fprintf(stderr,"[GUEST-CLOCK-LATCH-SELFTEST] %s\n",ok?"PASS":"FAIL");
					cpu->set_register(powerpc_registers::GPR(3),any_register((uint32)(ok?1:0)));
					if(!s_in_batch)ppc_jit_aarch64_exit();
					goto regdump;
				}
				const char *arena_selftest=getenv("NS_TEST_JIT_ARENA_LOOKUP");
				if(arena_selftest && strcmp(arena_selftest,"1")==0){
					/* #2927 C4 stage 3b: arena taken-bclr inline lookup fixture (arena-lookup-fixture.inc). */
					cpu->jit_set_active();
					static sheepshaver_cpu *al_cpu; al_cpu=cpu;
					auto *al_regs=static_cast<powerpc_registers *>(cpu->regs_for_jit());
					bool ok=ppc_jit_aarch64_test_arena_lookup(test_ram,test_ram_size,al_regs,
						[](int depth){ return al_cpu->test_check_spcflags_at_depth(depth); });
					fprintf(stderr,"[JIT-ILOOKUP-ARENA-SELFTEST] %s\n",ok?"PASS":"FAIL");
					cpu->set_register(powerpc_registers::GPR(3),any_register((uint32)(ok?1:0)));
					if(!s_in_batch)ppc_jit_aarch64_exit();
					goto regdump;
				}
				const char *fw_selftest=getenv("NS_TEST_JIT_FLUSH_WAKE");
				if(fw_selftest && strcmp(fw_selftest,"1")==0){
					/* #2967: deferred JIT flush requests wake the dispatcher (fixture). */
					cpu->jit_set_active();
					static sheepshaver_cpu *fw_cpu; fw_cpu=cpu;
					auto *fw_regs=static_cast<powerpc_registers *>(cpu->regs_for_jit());
					bool ok=ppc_jit_aarch64_test_flush_wake(test_ram,test_ram_size,fw_regs,
						[](int depth){ return fw_cpu->test_check_spcflags_at_depth(depth); });
					fprintf(stderr,"[JIT-FLUSH-WAKE-SELFTEST] %s\n",ok?"PASS":"FAIL");
					cpu->set_register(powerpc_registers::GPR(3),any_register((uint32)(ok?1:0)));
					if(!s_in_batch)ppc_jit_aarch64_exit();
					goto regdump;
				}
				const char *fg_selftest=getenv("NS_TEST_JIT_FLUSH_GAP");
				if(fg_selftest && strcmp(fg_selftest,"1")==0){
					/* #2967: NS_JIT_FLUSH_GAP_CENSUS counting fixture (flush-gap-fixture.inc). */
					cpu->jit_set_active();   /* the mtsdr1 block calls the interpreter bridge */
					auto *fg_regs=static_cast<powerpc_registers *>(cpu->regs_for_jit());
					bool ok=ppc_jit_aarch64_test_flush_gap(test_ram,test_ram_size,fg_regs);
					fprintf(stderr,"[JIT-FLUSH-GAP-SELFTEST] %s\n",ok?"PASS":"FAIL");
					cpu->set_register(powerpc_registers::GPR(3),any_register((uint32)(ok?1:0)));
					if(!s_in_batch)ppc_jit_aarch64_exit();
					goto regdump;
				}
				const char *psn_selftest=getenv("NS_TEST_JIT_INSTALLER_PSN_FIX");
				if(psn_selftest && strcmp(psn_selftest,"1")==0){
					/* #3245: installer PSN-publish compile hook on real generated code
					 * (installer-psn-fix-fixture.inc); the switch is the process's own
					 * NS_NW_INSTALLER_PSN_FIX, so a runner runs it once per state. */
					cpu->jit_set_active();
					auto *psn_regs=static_cast<powerpc_registers *>(cpu->regs_for_jit());
					bool ok=ppc_jit_aarch64_test_installer_psn_fix(test_ram,test_ram_size,psn_regs);
					fprintf(stderr,"[INSTALL-PSN-FIX-SELFTEST] %s\n",ok?"PASS":"FAIL");
					cpu->set_register(powerpc_registers::GPR(3),any_register((uint32)(ok?1:0)));
					if(!s_in_batch)ppc_jit_aarch64_exit();
					goto regdump;
				}
				const char *hq_selftest=getenv("NS_TEST_HOST_QUIT_DEPTH");
				if(hq_selftest && strcmp(hq_selftest,"1")==0){
					/* #2975: a host quit during a nested execute() (fixture above). */
					cpu->jit_set_active();
					bool ok=ns_test_host_quit_depth(cpu,test_ram,test_ram_size);
					fprintf(stderr,"[HOST-QUIT-DEPTH-SELFTEST] %s\n",ok?"PASS":"FAIL");
					cpu->set_register(powerpc_registers::GPR(3),any_register((uint32)(ok?1:0)));
					if(!s_in_batch)ppc_jit_aarch64_exit();
					goto regdump;
				}
				const char *chrp_chain_selftest=getenv("NS_TEST_JIT_CHRP_CHAIN_ENTRY");
				if(chrp_chain_selftest && strcmp(chrp_chain_selftest,"1")==0){
					bool ok=ns_test_jit_chrp_chain_entry(cpu,test_ram,test_ram_size);
					fprintf(stderr,"[JIT-CHRP-CHAIN-SELFTEST] %s\n",ok?"PASS":"FAIL");
					cpu->set_register(powerpc_registers::GPR(3),any_register((uint32)(ok?1:0)));
					if(!s_in_batch)ppc_jit_aarch64_exit();
					goto regdump;
				}
				const char *chain_selftest = getenv("NS_TEST_JIT_CHAIN_INVALIDATION");
				if (chain_selftest && *chain_selftest && strcmp(chain_selftest, "0") != 0) {
					bool ok = ns_test_jit_chain_invalidation(cpu, test_ram, test_ram_size);
					fprintf(stderr, "[JIT-CHAIN-SELFTEST] %s\n", ok ? "PASS" : "FAIL");
					cpu->set_register(powerpc_registers::GPR(3),
					                  any_register((uint32)(ok ? 1 : 0)));
					if (!s_in_batch) ppc_jit_aarch64_exit();
					goto regdump;
				}
				const char *gs_selftest = getenv("NS_TEST_JIT_GUEST_SAMPLER");
				if (gs_selftest && (strcmp(gs_selftest, "1") == 0 || strcmp(gs_selftest, "loop") == 0)) {
					/* #3040: passive Mach cycle sampler + GsR24Span selftest (guest-cycle-sampler-fixture.inc). */
					cpu->jit_set_active();
					auto *gs_regs = static_cast<powerpc_registers *>(cpu->regs_for_jit());
					bool ok = ppc_jit_aarch64_test_guest_cycle_sampler(test_ram, test_ram_size, gs_regs);
					fprintf(stderr, "[GUEST-SAMPLER-SELFTEST] %s\n", ok ? "PASS" : "FAIL");
					cpu->set_register(powerpc_registers::GPR(3), any_register((uint32)(ok ? 1 : 0)));
					if (!s_in_batch) ppc_jit_aarch64_exit();
					goto regdump;
				}
				const char *spc_selftest = getenv("NS_TEST_JIT_SKIP_POLL_CYCLE");
				if (spc_selftest && strcmp(spc_selftest, "1") == 0) {
					cpu->jit_set_active();
					auto *spc_regs = static_cast<powerpc_registers *>(cpu->regs_for_jit());
					bool ok = ppc_jit_aarch64_test_skip_poll_cycle(test_ram, test_ram_size, spc_regs);
					fprintf(stderr, "[JIT-SKIP-POLL-CYCLE-SELFTEST] %s\n", ok ? "PASS" : "FAIL");
					cpu->set_register(powerpc_registers::GPR(3), any_register((uint32)(ok ? 1 : 0)));
					if (!s_in_batch) ppc_jit_aarch64_exit();
					goto regdump;
				}
				/* Wave 2 GO #5 (inspired by FEX-Emu InstCountCI / Sonicadvance1 and
				 * contributors, MIT): compile-only codegen gate harness mode so
				 * tools/check_jit_codegen.py can inspect both flat (=1) and XLATE
				 * (=xlate) emitted ARM64 blocks via NS_JIT_DUMP_ARM64 without executing
				 * unmapped guest pages or looping. Harness-only; zero production effect. */
				const char *codegen_only = getenv("NS_TEST_JIT_CODEGEN_ONLY");
				if (codegen_only && *codegen_only && strcmp(codegen_only, "0") != 0) {
					const bool want_xlate = (strcmp(codegen_only, "xlate") == 0);
					const uint32_t saved_xlate = ns_xlate_armed;
					if (want_xlate)
						ns_xlate_armed = 1;
					ppc_jit_block cblk = {};
					const bool ok = ppc_jit_aarch64_compile(test_addr, test_ram, test_ram_size, &cblk);
					ns_xlate_armed = saved_xlate;
					fprintf(stderr, "NS_TEST_JIT_CODEGEN: compiled %d PPC insns -> %zu bytes native (complete=%d xlate=%d ok=%d)\n",
					        cblk.n_insns, cblk.code_size, cblk.complete ? 1 : 0, want_xlate ? 1 : 0, ok ? 1 : 0);
					if (!s_in_batch) ppc_jit_aarch64_exit();
					goto regdump;
				}
				ppc_jit_block jblk;
				if (ppc_jit_aarch64_compile(test_addr, test_ram, test_ram_size, &jblk)) {
					fprintf(stderr, "NS_TEST_JIT: compiled %d PPC insns -> %zu bytes native (complete=%d)\n",
						jblk.n_insns, jblk.code_size, jblk.complete);
					/* Dispatch loop: a single compiled block ends at a block
					 * terminator (taken branch / blr / illegal) and writes the
					 * next guest PC to regs->pc. To match the interpreter, keep
					 * compiling and running the block at the current PC until we
					 * reach the return sentinel (LR target RAMBase+0x8000) or hit
					 * an instruction the JIT cannot compile (then hand off to the
					 * interpreter for the remainder). A bounded iteration guard
					 * prevents runaway loops in pathological test vectors. */
					const uint32 sentinel = RAMBase + 0x8000;
					/* Register this cpu for the inline-interpreter-call bridge:
					 * the JIT is driven below without going through execute(),
					 * so the bridge's s_active_cpu would otherwise be NULL. */
					cpu->jit_set_active();
					cpu->set_register(powerpc_registers::PC, any_register(test_addr));
					int guard = 0;
					unsigned native_blocks = 0;
					bool jit_ok = true;
					{
						powerpc_cpu::ScopedHostFpRoundingGuard fp_round_guard(
							*cpu, powerpc_cpu::ScopedHostFpRoundingGuard::GuestEntry{});
						for (;;) {
							uint32 cur = (uint32)cpu->get_register(powerpc_registers::PC).i;
							if (cur == sentinel) {
								icount_sentinel_skipped = true;   /* #1951, see vector start */
								break;
							}
							/* PPC-LE: like every production dispatch edge, this direct
							 * driver never runs MSR[LE]=1 code natively; the interpreter
							 * finishes the vector (docs/PPC-LE-MODE.md). */
							if (static_cast<powerpc_registers *>(cpu->regs_for_jit())->msr & 1u) {
								jit_ok = false;
								break;
							}
							if (++guard > 100000) { jit_ok = false; break; }
							/* NS_TEST_GUEST_VECTORS: the planted physical vector page is outside
							 * test RAM; execute() runs it (S1a: uncached, physical fetch). */
							if (s_guest_vec_test_low_size && cur < s_guest_vec_test_low_size) {
								jit_ok = false;
								break;
							}
							if (!ppc_jit_aarch64_compile(cur, test_ram, test_ram_size, &jblk)
							    || !jblk.complete) {
								/* Can't JIT this point — let the interpreter finish. */
								jit_ok = false;
								break;
							}
							/* NS_SEED_MEM (PC-triggered): mirror the execute()-loop JIT
							 * block-entry hook here, since the harness drives the JIT
							 * directly (bypassing execute()). Fires seeds at this block PC. */
							ns_seed_mem_check_pc(cur);
							ppc_jit_entry_fn fn = (ppc_jit_entry_fn)(void *)jblk.code;
							ppc_jit_invoke(fn, cpu->regs_for_jit());
							++native_blocks;
						}
					}
					/* #1279: the historical completion line is also emitted on
					 * fallback, even before any native call. Count actual returns
					 * so the harness can reject a both-interpreter false pass. */
					fprintf(stderr, "NS_TEST_JIT: native blocks executed=%u reached_sentinel=%d\n",
					        native_blocks, jit_ok ? 1 : 0);
					fprintf(stderr, "NS_TEST_JIT: native execution complete\n");
					if (!s_in_batch) ppc_jit_aarch64_exit();
					if (jit_ok)
						goto regdump;
					/* Fall through to interpreter to complete from current PC. */
					cpu->execute((uint32)cpu->get_register(powerpc_registers::PC).i);
					goto regdump;
				}
				if (!s_in_batch) ppc_jit_aarch64_exit();
			}
			fprintf(stderr, "NS_TEST_JIT: fallback to interpreter\n");
		}
	}
#endif
	{
		const char *mm_contract = getenv("NS_TEST_MIXEDMODE_CONTRACT");
		if (mm_contract && *mm_contract && strcmp(mm_contract, "0") != 0) {
			if (s_in_batch) {
				fprintf(stderr, "[MIXEDMODE-CONTRACT-SELFTEST] REJECT batch/file mode\n");
				return true;
			}
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
			cpu->jit_set_active();
#endif
			const bool ok = ns_test_mixedmode_contract(cpu, test_ram, test_ram_size, mm_contract);
			fprintf(stderr, "[MIXEDMODE-CONTRACT-SELFTEST] %s\n", ok ? "PASS" : "FAIL");
			cpu->set_register(powerpc_registers::GPR(3), any_register((uint32)(ok ? 1 : 0)));
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
			if (!s_in_batch)
				ppc_jit_aarch64_exit();
#endif
			goto regdump;
		}
	}
	if (const char *tau_save_dir = getenv("NS_TEST_TAU_SNAPSHOT_SAVE")) {
		if (!s_in_batch && tau_save_dir[0]) {
			char json_buf[512] = "";
			const bool save_ok = ss_snapshot_save_to_bundle(tau_save_dir, 0, json_buf, sizeof(json_buf));
			fprintf(stderr, "[TAU-SNAP-SAVE] ok=%d json=%s\n", save_ok ? 1 : 0, json_buf);
		}
	}
	cpu->execute(test_addr);
	if (const char *tau_reset_env = getenv("NS_TEST_TAU_RESET")) {
		if (!s_in_batch && strcmp(tau_reset_env, "1") == 0) {
			const auto *r = static_cast<const powerpc_registers *>(cpu->regs_for_jit());
			const bool pre_nonzero = (r->thrm1 != 0u) && (r->thrm2 != 0u) &&
			                         (r->thrm3 != 0u) && (r->tau_irq_pending != 0u);
			cpu->tau_reset();
			const bool post_zero = (r->thrm1 == 0u) && (r->thrm2 == 0u) &&
			                       (r->thrm3 == 0u) && (r->tau_irq_pending == 0u) &&
			                       (r->tau_sample_armed[0] == 0u) &&
			                       (r->tau_sample_armed[1] == 0u) &&
			                       (r->tau_sample_start_tb[0] == 0ull) &&
			                       (r->tau_sample_start_tb[1] == 0ull);
			// Also execute guest mfspr THRM1..3 after reset to prove guest readback is 0.
			cpu->jit_interp_one(ppc_encode::mfspr(10, 1020), test_addr);
			cpu->jit_interp_one(ppc_encode::mfspr(11, 1021), test_addr + 4u);
			cpu->jit_interp_one(ppc_encode::mfspr(12, 1022), test_addr + 8u);
			fprintf(stderr, "[TAU-RESET] pre_nonzero=%d post_zero=%d\n",
			        pre_nonzero ? 1 : 0, post_zero ? 1 : 0);
		}
	}

regdump:

	{
		const char *fp_round = getenv("NS_TEST_EMULOP_FP_ROUND");
		if (fp_round && *fp_round && strcmp(fp_round, "0") != 0) {
			const int rmode = fegetround();
			fprintf(stderr, "[HOST-FP-ROUND] round=%d nearest=%d match=%d\n",
			        rmode, FE_TONEAREST, rmode == FE_TONEAREST ? 1 : 0);
		}
	}

	/* Dump registers */
	if (ns_test_dump_enabled()) {
		fprintf(stderr, "REGDUMP:");
		for (int i = 0; i < 32; i++)
			fprintf(stderr, " GPR%d=%08x", i, (unsigned)cpu->get_register(powerpc_registers::GPR(i)).i);
		fprintf(stderr, " CR=%08x", (unsigned)cpu->get_register(powerpc_registers::CR).i);
		fprintf(stderr, " LR=%08x", (unsigned)cpu->get_register(powerpc_registers::LR).i);
		fprintf(stderr, " CTR=%08x", (unsigned)cpu->get_register(powerpc_registers::CTR).i);
		fprintf(stderr, " XER=%08x", (unsigned)cpu->get_register(powerpc_registers::XER).i);
		/* FPR/VR raw bits: dumped so the harness (which raw-diffs the REGDUMP line, interp vs
		 * JIT) actually compares floating-point and AltiVec results. Without these, any result
		 * that lands only in an FPR/VR was invisible — the root cause of the vsel/ev_mixed/
		 * vacuous-FP bugs slipping through. Bits are dumped raw (consistent both modes), so the
		 * differential is valid regardless of the interpreter's ev_mixed VR byte order. */
		for (int i = 0; i < 32; i++) {
			double fd = cpu->fpr(i);
			uint64 fbits; memcpy(&fbits, &fd, sizeof(fbits));
			fprintf(stderr, " FPR%d=%016llx", i, (unsigned long long)fbits);
		}
		for (int i = 0; i < 32; i++) {
			const powerpc_vr &v = cpu->vr(i);
			fprintf(stderr, " VR%d=%08x%08x%08x%08x", i,
			        (unsigned)v.w[0], (unsigned)v.w[1], (unsigned)v.w[2], (unsigned)v.w[3]);
		}
		/* #1951: armed only, so the unarmed REGDUMP line is byte-identical. */
		if (ns_icount_armed())
			fprintf(stderr, " ICOUNT=%llu",
			        (unsigned long long)(ns_icount_state()->total - icount_vector_start +
			                             (icount_sentinel_skipped ? 1u : 0u)));
		fprintf(stderr, "\n");
	}

	/* Wave-2 W2-1 (H4 observable): the exc= tuple, one line, knob-gated —
	 * NS_TEST_EXC_STATS unset => no output, legacy REGDUMP stream unchanged.
	 * W2-3: the 7th field (delivered_ext) appends only when the EXT source is
	 * configured (the NS_TEST_EXT_PENDING knob) — pre-W2-3 lane greps intact. */
	if (ns_test_exc_stats_enabled()) {
		uint64_t exc[7];
		SheepExcStats(exc);
		char extbuf[40];
		extbuf[0] = 0;
		if (SheepExcExtConfigured())
			snprintf(extbuf, sizeof extbuf, " delivered_ext=%llu",
			         (unsigned long long)exc[6]);
		/* M7 Task A: host-irq latch counters append only under the
		 * NS_TEST_HOST_IRQ knob (the 7th-field byte-identical idiom). */
		char hirqbuf[176];
		hirqbuf[0] = 0;
		if (SheepExcHostIrqEnabled()) {
			char inner[160];
			SheepExcHostIrqFormatStats(inner, sizeof inner);
			snprintf(hirqbuf, sizeof hirqbuf, " host_irq[%s]", inner);
		}
		fprintf(stderr, "EXCSTAT: delivered_dec=%llu deferred_ee=%llu "
		        "deferred_depth=%llu deferred_native=%llu delivered_sc=%llu "
		        "delivered_program=%llu%s%s\n",
		        (unsigned long long)exc[0], (unsigned long long)exc[1],
		        (unsigned long long)exc[2], (unsigned long long)exc[3],
		        (unsigned long long)exc[4], (unsigned long long)exc[5], extbuf,
		        hirqbuf);
	}

	/* Batch keeps the CPU + RAM alive for the next vector (torn down once by
	   ns_test_session_end). Flush per-vector bridge/JIT receipts before the
	   next frame begins. Single mode frees everything here, as before. */
	if (s_in_batch) {
		if (ns_wp3_bridge::enabled) {
			ns_wp3_bridge::emit(ns_wp3_bridge::Event::opcode_test);
			ns_wp3_bridge::reset_for_test();
		}
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
		ppc_jit_aarch64_batch_vector_end_for_test();
#endif
	} else {
		ns_cpu_retire_and_delete(cpu);
		ns_cpu_clear_plain_for_test();
		munmap(test_ram, test_ram_size);
	}
	return true;
}

/*
 *  Opcode test entry point. Two modes:
 *
 *   - Single (NS_TEST_HEX=...): runs one vector. Output is byte-identical to the
 *     historical path (just the REGDUMP line).
 *
 *   - Batch (NS_TEST_HEX_FILE=/path): runs ALL vectors in ONE process. The file
 *     is one vector per line, "name<TAB>hexwords[<TAB>key=val...]". Each vector
 *     is preceded by a "=== VECTOR name ===" frame marker on stderr so the
 *     harness can split the combined output, then runs through ns_run_one_vector()
 *     against the persistent session resources (one CPU, one RAM mapping, one
 *     JIT cache), with per-vector RAM zero + register reset + cache invalidate/
 *     flush + directive/latch resets giving full per-vector isolation.
 */
extern void ns_unavail_gate_reset_for_test(int vec_override, int fp_override);

bool ns_run_opcode_test(void)
{
	const char *require_fpu_exceptions = getenv("NS_TEST_REQUIRE_FPU_EXCEPTIONS");
	if (require_fpu_exceptions && *require_fpu_exceptions &&
	    strcmp(require_fpu_exceptions, "0") != 0) {
#if PPC_ENABLE_FPU_EXCEPTIONS
		fprintf(stderr, "NS_TEST_FPU_EXCEPTIONS: enabled\n");
#else
		// The exception vectors otherwise look like ordinary tests and can produce
		// a misleading differential result on a default binary. Refuse before any
		// REGDUMP so the scored harness fails closed on a configuration mistake.
		fprintf(stderr, "NS_TEST_FPU_EXCEPTIONS: required but binary is disabled\n");
		return true;
#endif
	}
	const char *file = getenv("NS_TEST_HEX_FILE");
	if (ns_test_data_mmu_env_present("NS_TEST_DATA_MMU") && file && *file) {
		fprintf(stderr,
		        "[DATA-MMU-TEST] REJECT NS_TEST_HEX_FILE/batch is not isolated\n");
		return true;
	}
	if (ns_test_data_mmu_env_present("NS_TEST_INSTRUCTION_MMU") &&
	    file && *file) {
		fprintf(stderr,
		        "[INSTRUCTION-MMU-TEST] REJECT NS_TEST_HEX_FILE/batch is "
		        "not isolated\n");
		return true;
	}
	if (file && *file) {
		FILE *f = fopen(file, "r");
		if (!f) {
			fprintf(stderr, "NS_TEST_HEX_FILE: cannot open %s: %s\n", file, strerror(errno));
			return true;
		}
		s_in_batch = true;
		bool batch_oversized = false;
		/* 64 KiB line buffer accommodates long vector sequences + per-vector metadata. */
		static char line[65536];
		while (fgets(line, sizeof(line), f)) {
			/* Fail closed if a line fills the buffer without reaching '\n' or EOF,
			 * and drain up to '\n' so the tail is never parsed as a second vector. */
			size_t len = strlen(line);
			if (len == sizeof(line) - 1 && line[len - 1] != '\n') {
				int next_ch = fgetc(f);
				if (next_ch != EOF && next_ch != '\n') {
					char *tab = strchr(line, '\t');
					if (tab) *tab = '\0';
					fprintf(stderr,
					        "NS_TEST_HEX_FILE: FATAL line exceeds %zu bytes for '%s'\n",
					        sizeof(line) - 1, tab ? line : "<unknown>");
					fflush(stderr);
					while (next_ch != EOF && next_ch != '\n')
						next_ch = fgetc(f);
					batch_oversized = true;
					continue;
				}
			}
			/* Strip trailing newline / CR */
			while (len > 0 && (line[len-1] == '\n' || line[len-1] == '\r'))
				line[--len] = '\0';
			if (len == 0) continue;
			/* Split "name<TAB>hex[<TAB>key=val...]". Tolerate spaces around tabs. */
			char *tab = strchr(line, '\t');
			if (!tab) continue;        /* malformed line: skip */
			*tab = '\0';
			char *name = line;
			char *hex = tab + 1;
			char *meta = strchr(hex, '\t');
			if (meta) {
				*meta++ = '\0';
				while (*meta == ' ' || *meta == '\t') meta++;
			}
			while (*name == ' ') name++;
			while (*hex == ' ' || *hex == '\t') hex++;

			s_batch_msr_override_set = 0;
			s_batch_msr_override = 0;
			int vec_gate_ov = -1;
			int fp_gate_ov = -1;
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
			ppc_jit_aarch64_reset_debug_pc_for_test();
			ppc_jit_aarch64_reset_dump_arm64_for_test();
			ppc_jit_aarch64_reset_skips_for_test();
			ppc_jit_aarch64_reset_batch_flags_for_test();
#endif
			fprintf(stderr, "=== VECTOR %s ===\n", name);
			fflush(stderr);
			if (meta && *meta) {
				char *p = meta;
				while (*p) {
					while (*p == ' ' || *p == '\t') p++;
					if (!*p) break;
					char *tok = p;
					while (*p && *p != '\t' && *p != ' ') p++;
					if (*p) *p++ = '\0';
					char *eq = strchr(tok, '=');
					if (!eq) continue;
					*eq = '\0';
					const char *key = tok;
					const char *val = eq + 1;
					if (strcmp(key, "msr") == 0 && *val) {
						char *endp = NULL;
						unsigned long msr_v = strtoul(val, &endp, 16);
						if (endp != val) {
							s_batch_msr_override = (uint32)msr_v;
							s_batch_msr_override_set = 1;
						}
					} else if (strcmp(key, "vec_gate") == 0 && *val) {
						vec_gate_ov = (*val != '0') ? 1 : 0;
					} else if (strcmp(key, "fp_gate") == 0 && *val) {
						fp_gate_ov = (*val != '0') ? 1 : 0;
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
					} else if (strcmp(key, "debug_pc") == 0 && *val) {
						char *endp = NULL;
						unsigned long dpc = strtoul(val, &endp, 16);
						if (endp != val)
							ppc_jit_aarch64_set_debug_pc_for_test((uint32_t)dpc);
					} else if (strcmp(key, "dump_arm64") == 0) {
						ppc_jit_aarch64_set_dump_arm64_for_test(val);
					} else if (ppc_jit_aarch64_set_skip_for_test(key, val)) {
						/* applied + banner emitted inside this vector's frame */
					} else if (ppc_jit_aarch64_set_batch_flag_for_test(key, val)) {
						/* applied */
#endif
					}
				}
			}
			ns_unavail_gate_reset_for_test(vec_gate_ov, fp_gate_ov);
			ns_run_one_vector(hex);
			fflush(stderr);
		}
		fclose(f);
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
		ppc_jit_aarch64_reset_debug_pc_for_test();
		ppc_jit_aarch64_reset_dump_arm64_for_test();
		ppc_jit_aarch64_reset_skips_for_test();
		ppc_jit_aarch64_reset_batch_flags_for_test();
#endif
		ns_unavail_gate_reset_for_test(-1, -1);
		s_batch_msr_override_set = 0;
		s_batch_msr_override = 0;
		ns_test_session_end();
		s_in_batch = false;
		if (batch_oversized)
			exit(2);
		return true;
	}

	const char *hex = getenv("NS_TEST_HEX");
	if (!(hex && *hex))
		return false;
	return ns_run_one_vector(hex);
}
