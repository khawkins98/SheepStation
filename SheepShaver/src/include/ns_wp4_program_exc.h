#ifndef NS_WP4_PROGRAM_EXC_H
#define NS_WP4_PROGRAM_EXC_H

/*
 * WP4 step 4 (#3117): opt-in architectural program exceptions for the two causes main
 * handles leniently.
 *
 * Technical: on a 7400 an undecodable word raises a program interrupt (vector 0x700) with
 * SRR1 bit 12 (0x00080000), and a privileged instruction executed at MSR[PR]=1 raises one
 * with SRR1 bit 13 (0x00040000). In both, SRR0 is the faulting instruction itself and the
 * instruction has no other effect. Main instead skips illegal words as NOPs
 * (prefs `ignoreillegal`, default true) and runs privileged instructions regardless of PR.
 * Taken tw/twi already enter through EXC_PROGRAM with the trap bit (0x00020000); this
 * header only swaps that one cause bit, so the rest of the transition (SRR0, the kept SRR1
 * MSR bits, the handler MSR and the resolved NanoKernel vector) stays the trap path's.
 * Oracle: QEMU 7400 bare-metal receipts on #3117 (comment 7066762568).
 *
 * Plain: with NS_WP4_PROGRAM_EXC set, a bad or forbidden instruction is reported to the
 * guest the way real hardware reports it, instead of being silently skipped or allowed.
 *
 * Deliberate limits (do not widen without new evidence):
 *  - Default off. On the supported 9.2.2 arm the census found no traffic on either lenient
 *    path in a boot/Shut Down lifecycle (#3117 comment 7066823463), so the delivery into the
 *    NanoKernel handler is not exercised by a normal boot; it is unmeasured live.
 *  - Delivery is attempted only where a taken trap would go to the live NanoKernel program
 *    vector (NkSupervisorEnabled()). Elsewhere, or with an unresolved vector, the old
 *    lenient behaviour runs and the refusal is counted. This does not establish anything
 *    about the old-world or newclassic arms.
 *  - "Illegal" means "reached execute_illegal's generic tail". A word that a real 7400
 *    implements but kpx_cpu does not decode would also raise here; that is why the first
 *    deliveries are logged with their opcode.
 *  - Main's legacy MSR 0xf072 value claims PR=1 (exc_core.h). Under a regime that still
 *    runs supervisor code with that MSR, the privileged cause would fault real kernel code.
 *    The census measured zero PR=1 privileged executions on the supported arm only.
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "exc_core.h"

#define EXC_SRR1_PROGRAM_ILLEGAL    0x00080000u
#define EXC_SRR1_PROGRAM_PRIVILEGED 0x00040000u
#define NS_WP4_PROGRAM_MSR_PR       0x00004000u

enum NsWp4ProgramCause { NS_WP4_PROGRAM_ILLEGAL = 0, NS_WP4_PROGRAM_PRIVILEGED = 1 };

struct NsWp4ProgramExcState {
	bool illegal = false;
	bool privileged = false;
	uint64_t delivered[2] = {0, 0};
	uint64_t refused_scope[2] = {0, 0};   /* not the NanoKernel-supervisor arm */
	uint64_t unresolved[2] = {0, 0};      /* program vector not published yet */
	unsigned logged = 0;
};

/* One process-wide instance (an inline function's local static is shared across TUs).
 * Constant-initialised, so the hot-path read has no init guard. */
inline NsWp4ProgramExcState &ns_wp4_program_exc_state()
{
	static NsWp4ProgramExcState s;
	return s;
}

static inline const char *ns_wp4_program_cause_name(NsWp4ProgramCause cause)
{
	return cause == NS_WP4_PROGRAM_ILLEGAL ? "illegal" : "privileged";
}

static inline uint32_t ns_wp4_program_cause_bit(NsWp4ProgramCause cause)
{
	return cause == NS_WP4_PROGRAM_ILLEGAL ? EXC_SRR1_PROGRAM_ILLEGAL
	                                       : EXC_SRR1_PROGRAM_PRIVILEGED;
}

/* Comma list of "illegal" and "privileged". Unset or empty selects nothing. An unknown,
 * empty or repeated element is a refusal, so a typo cannot run the stock arm silently. */
static inline bool ns_wp4_program_exc_parse(const char *value, bool *illegal, bool *privileged)
{
	*illegal = *privileged = false;
	if (!value || !*value)
		return true;
	const char *p = value;
	for (;;) {
		const char *end = strchr(p, ',');
		const size_t n = end ? (size_t)(end - p) : strlen(p);
		bool *slot = nullptr;
		if (n == 7 && !strncmp(p, "illegal", 7))
			slot = illegal;
		else if (n == 10 && !strncmp(p, "privileged", 10))
			slot = privileged;
		if (!slot || *slot)
			return false;
		*slot = true;
		if (!end)
			return true;
		p = end + 1;
	}
}

/* The trap-path transition with its cause replaced. Only the trap bit is removed: ExcEnter
 * sets no other cause, and the kept MSR bits (EXC_SRR1_KEEP_MASK) sit below 0x00010000. */
static inline ExcTransition ns_wp4_program_with_cause(ExcTransition trap_entry,
                                                      NsWp4ProgramCause cause)
{
	trap_entry.srr1 = (trap_entry.srr1 & ~EXC_SRR1_PROGRAM_TRAP) | ns_wp4_program_cause_bit(cause);
	return trap_entry;
}

/* Either cause armed. A delivery moves PC from an ordinary word that does not end a
 * decoded block, so the interpreter's block runner must check PC after every word while
 * this is true (ppc-cpu.cpp), exactly as it does for NS_VEC_GATE. */
static inline bool ns_wp4_program_exc_any(void)
{
	const NsWp4ProgramExcState &s = ns_wp4_program_exc_state();
	return s.illegal || s.privileged;
}

/* Whether a privileged instruction at this MSR must fault under the trial. */
static inline bool ns_wp4_program_privileged_faults(uint32_t msr)
{
	return ns_wp4_program_exc_state().privileged && (msr & NS_WP4_PROGRAM_MSR_PR) != 0;
}

/* Resolved once in main() before the CPU starts. Returns false on a refusal. */
static inline bool ns_wp4_program_exc_init(const char *value)
{
	NsWp4ProgramExcState &s = ns_wp4_program_exc_state();
	if (!ns_wp4_program_exc_parse(value, &s.illegal, &s.privileged)) {
		fprintf(stderr, "[WP4-PROGRAM] REFUSED NS_WP4_PROGRAM_EXC=%s "
		        "(expected a comma list of illegal,privileged)\n", value);
		return false;
	}
	if (s.illegal || s.privileged)
		fprintf(stderr, "[WP4-PROGRAM] causes=%s%s%s default_on=0\n",
		        s.illegal ? "illegal" : "", s.illegal && s.privileged ? "," : "",
		        s.privileged ? "privileged" : "");
	return true;
}

static inline void ns_wp4_program_exc_report_exit(void)
{
	const NsWp4ProgramExcState &s = ns_wp4_program_exc_state();
	for (int c = 0; c < 2; ++c) {
		const bool on = c == NS_WP4_PROGRAM_ILLEGAL ? s.illegal : s.privileged;
		if (!on)
			continue;
		fprintf(stderr, "[WP4-PROGRAM] when=exit cause=%s delivered=%llu refused_scope=%llu "
		        "unresolved=%llu\n", ns_wp4_program_cause_name((NsWp4ProgramCause)c),
		        (unsigned long long)s.delivered[c], (unsigned long long)s.refused_scope[c],
		        (unsigned long long)s.unresolved[c]);
	}
	fflush(stderr);
}

#endif
