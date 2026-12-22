/*
 *  test_ns_wp4_program_exc.cpp - #3117 WP4 step 4 fixture.
 *
 *  1. Replays the three QEMU 7400 oracle cases (#3117 comment 7066762568) through the
 *     same ExcEnter transition the trap path uses, with the trial's cause swap, and
 *     requires the oracle's SRR0, SRR1 and handler MSR exactly.
 *  2. Pins the NS_WP4_PROGRAM_EXC parser, including its refusals.
 *  3. Pins the production wiring: the privileged gate is the first statement of every
 *     privileged handler (so a faulting instruction has no side effect), the illegal hook
 *     runs before the ignoreillegal NOP skip, the JIT keeps sysreg moves bridged while the
 *     privileged cause is armed, and main() resolves the selector before the CPU starts.
 *
 *  What it does not establish: delivery into the live NanoKernel program handler, or the
 *  guest's response to it. No supported lifecycle produced either cause (#3117 comment
 *  7066823463), so that remains unmeasured live.
 */

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>

#include "exc_core.h"
#include "ns_wp4_program_exc.h"

static unsigned g_checks = 0;

#define CHECK(cond) do { \
	g_checks++; \
	if (!(cond)) { \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		exit(1); \
	} \
} while (0)

static std::string read_file(const char *path)
{
	std::ifstream f(path);
	CHECK(bool(f));
	std::ostringstream ss;
	ss << f.rdbuf();
	return ss.str();
}

/* The oracle's bare-metal image: fault word at 0x2000, handler at physical 0x700. */
static ExcTransition plan(uint32_t msr, NsWp4ProgramCause cause)
{
	ExcEntryTable tbl = {};
	tbl.program_entry = 0x700u;
	const ExcTransition trap = ExcEnter(0x2000u, msr, EXC_PROGRAM, &tbl);
	CHECK(trap.srr1 & EXC_SRR1_PROGRAM_TRAP);   /* the input really is the trap transition */
	return ns_wp4_program_with_cause(trap, cause);
}

static void test_oracle(void)
{
	NsWp4ProgramExcState &s = ns_wp4_program_exc_state();

	/* illegal-supervisor: word 00000000, MSR 8000 -> SRR0 2000, SRR1 00088000, handler MSR 0. */
	ExcTransition t = plan(0x8000u, NS_WP4_PROGRAM_ILLEGAL);
	CHECK(t.srr0 == 0x2000u);
	CHECK(t.srr1 == 0x00088000u);
	CHECK(t.msr == 0u);
	CHECK(t.pc == 0x700u);

	/* privileged-user: mfmsr r7, MSR c000 -> SRR0 2000, SRR1 0004c000, handler MSR 0. */
	s.privileged = true;
	CHECK(ns_wp4_program_privileged_faults(0xC000u));
	t = plan(0xC000u, NS_WP4_PROGRAM_PRIVILEGED);
	CHECK(t.srr0 == 0x2000u);
	CHECK(t.srr1 == 0x0004C000u);
	CHECK(t.msr == 0u);
	CHECK(t.pc == 0x700u);

	/* mfmsr-supervisor control: MSR 8000 executes, no exception. */
	CHECK(!ns_wp4_program_privileged_faults(0x8000u));

	/* Exactly one cause bit, never the trap bit. */
	CHECK((plan(0xC000u, NS_WP4_PROGRAM_ILLEGAL).srr1 & 0x001F0000u) == EXC_SRR1_PROGRAM_ILLEGAL);
	CHECK((plan(0x8000u, NS_WP4_PROGRAM_PRIVILEGED).srr1 & 0x001F0000u) == EXC_SRR1_PROGRAM_PRIVILEGED);

	/* Off by default: PR=1 does not fault unless the privileged cause is selected. */
	s.privileged = false;
	CHECK(!ns_wp4_program_privileged_faults(0xC000u));
}

static void test_parse(void)
{
	bool ill = true, priv = true;
	CHECK(ns_wp4_program_exc_parse(nullptr, &ill, &priv) && !ill && !priv);
	CHECK(ns_wp4_program_exc_parse("", &ill, &priv) && !ill && !priv);
	CHECK(ns_wp4_program_exc_parse("illegal", &ill, &priv) && ill && !priv);
	CHECK(ns_wp4_program_exc_parse("privileged", &ill, &priv) && !ill && priv);
	CHECK(ns_wp4_program_exc_parse("illegal,privileged", &ill, &priv) && ill && priv);
	CHECK(ns_wp4_program_exc_parse("privileged,illegal", &ill, &priv) && ill && priv);
	const char *refused[] = {"bogus", "illegal,", ",illegal", "illegal,illegal", "illegal,,privileged",
	                         "ILLEGAL", "illegal ", "1", "illegalx", "privilege"};
	for (const char *v : refused)
		CHECK(!ns_wp4_program_exc_parse(v, &ill, &priv));
}

static size_t find_once(const std::string &hay, const std::string &needle)
{
	const size_t at = hay.find(needle);
	CHECK(at != std::string::npos);
	CHECK(hay.find(needle, at + 1) == std::string::npos);
	return at;
}

static void test_wiring(void)
{
	const std::string exec = read_file("../kpx_cpu/src/cpu/ppc/ppc-execute.cpp");
	const std::string gate = "\tNS_WP4_PRIVILEGED_GATE(opcode);";
	const char *first_statement[] = {"mfmsr", "mtmsr", "mtsr", "mtsrin", "tlbie", "tlbia",
	                                 "tlbsync", "mfsr", "mfsrin", "rfi"};
	for (const char *name : first_statement)
		find_once(exec, std::string("void powerpc_cpu::execute_") + name +
		                "(uint32 opcode)\n{\n" + gate);
	for (const char *name : {"mfspr", "mtspr"})
		find_once(exec, std::string("void powerpc_cpu::execute_") + name +
		                "(uint32 opcode)\n{\n\tconst uint32 spr = SPR::get(this, opcode);\n"
		                "\tif (spr & 0x10u)   /* supervisor-only SPR (PEM); #3117 privileged gate */\n\t" + gate);

	const size_t census = find_once(exec, "\tns_illegal_generic((uint32)pc(), opcode, (uint32)lr(), regs().msr);\n\t/* #3117");
	const size_t hook = find_once(exec, "wp4_program_exception(opcode, NS_WP4_PROGRAM_ILLEGAL)");
	const size_t nop = exec.find("if (PrefsFindBool(\"ignoreillegal\"))", census);
	CHECK(census < hook && nop != std::string::npos && hook < nop);

	const size_t helper = find_once(exec, "bool powerpc_cpu::wp4_program_exception(uint32 opcode, int cause_index)");
	const size_t helper_end = exec.find("\n}\n", helper);
	const std::string body = exec.substr(helper, helper_end - helper);
	CHECK(body.find("NkSupervisorEnabled()") != std::string::npos);
	/* Both routes need a cause. The foreign handler must be entered and
	 * return from this helper before any NanoKernel delivery hook. */
	const size_t foreign = find_once(body, "if (guest_vector_foreign())");
	const size_t enter = find_once(body, "guest_vector_enter(ns_guest_vec::kProgram,");
	const size_t cause = find_once(body, "ns_wp4_program_with_cause(ExcEnter(");
	const size_t done = body.find("return true;", cause);
	const size_t kernel = find_once(body, "ns_nk_republish_ecb_live(");
	const size_t vector = find_once(body, "SheepExcProgramVectorNk(");
	CHECK(foreign < enter && enter < cause && cause < done && done < kernel);
	CHECK(kernel < vector && vector < find_once(body, "ns_wp4_program_with_cause(trap_entry, cause)"));
	CHECK(body.find("SheepExcProgramShim(") < body.find("apply_exception_entry("));

	/* A delivery moves PC from an ordinary word that does not end a decoded block, so all
	 * three cached-block runners must stop on a PC change while a cause is armed (red-team
	 * finding on #3243: the Duff loop otherwise runs the tail at the handler PC). */
	const std::string cpu = read_file("../kpx_cpu/src/cpu/ppc/ppc-cpu.cpp");
	size_t uses = 0;
	for (size_t at = cpu.find("ns_wp4_program_exc_any()"); at != std::string::npos;
	     at = cpu.find("ns_wp4_program_exc_any()", at + 1))
		uses++;
	CHECK(uses == 3);
	const size_t precise = find_once(cpu, "\t\t\t\t               ns_wp4_program_exc_any() ||\n"
	                                      "\t\t\t\t               (bi->pc <= 0x500f50f4u");
	const size_t duff = cpu.find("const int r = bi->size % 4;", precise);
	CHECK(duff != std::string::npos);

	const std::string jit = read_file("../kpx_cpu/src/cpu/jit/aarch64/ppc-jit-ra.cpp");
	const size_t observed = find_once(jit, "static bool jit_sysreg_priv_observed(void)\n{");
	const size_t armed = jit.find("ns_wp4_program_exc_state().privileged", observed);
	CHECK(armed != std::string::npos && armed < jit.find("\n}\n", observed));

	const std::string main_unix = read_file("../Unix/main_unix.cpp");
	const size_t init = find_once(main_unix, "ns_wp4_program_exc_init(getenv(\"NS_WP4_PROGRAM_EXC\"))");
	CHECK(init < find_once(main_unix, "\tns_contract_tripwire_init();\n"));
}

int main(void)
{
	test_oracle();
	test_parse();
	test_wiring();
	printf("test_ns_wp4_program_exc: ALL PASS (%u checks)\n", g_checks);
	return 0;
}
