/*
 *  sigsegv_fault_path.h - which Mach value sigsegv_get_fault_address() trusts
 *
 *  Pure decision and receipt text for the per-process fault-address latch in
 *  sigsegv.cpp, split out so a host-independent fixture can pin it
 *  (SheepShaver/tools/test_sigsegv_fault_path.py, #2042). No Mach headers:
 *  the caller passes in whether the exception codes can hold a full address.
 */

#ifndef SIGSEGV_FAULT_PATH_H
#define SIGSEGV_FAULT_PATH_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum sigsegv_fault_path_t {
	SIGSEGV_FAULT_PATH_SLOW = 0,	// full FAR from thread_get_state(EXCEPTION_STATE)
	SIGSEGV_FAULT_PATH_FAST = 1		// code[1] from the exception message
};

struct sigsegv_fault_path_choice_t {
	int path;			// sigsegv_fault_path_t
	bool env_refused;	// the env asked for "fast" and was ignored
	const char *reason;	// short tag for the receipt
};

/*
 * Decide once, on the first fault, which address source to trust.
 *
 * Why (technical): without HAVE_MACH64_VM the handler is registered without
 * MACH_EXCEPTION_CODES and served by the 32-bit exc_server, so code[] is
 * exception_data_type_t (integer_t). On a 64-bit host code[1] is the fault
 * address truncated to 32 bits and then sign-extended by the cast to a
 * pointer. Upstream's latch compared the first fault's full FAR with code[1]
 * and, if they matched, trusted code[1] for the rest of the process. A first
 * fault below 2^31 (a stray null or small-offset host dereference, which
 * ignoresegv can silently skip) matches, and every later fault at
 * 0x4000_xxxx_xxxx (NATMEM) or 0x4400_xxxx_xxxx (68k arena) would then be
 * reported at its low 32 bits.
 *
 * Why (plain): one harmless early stray access must not make the emulator
 * misplace every later memory fault for the rest of the run.
 *
 * So when the codes cannot carry a full address, the answer is always SLOW,
 * and an explicit "fast" request is refused rather than honoured, because it
 * could never be correct for an arena fault. When the codes are as wide as a
 * pointer (a future 64-bit-codes build), upstream's behaviour is kept.
 *
 * What this does NOT establish: that code[1] is correct when the codes ARE
 * wide (that branch is upstream's unchanged heuristic), or that any caller
 * reading SIP->addr without going through sigsegv_get_fault_address() sees
 * the full address -- handle_badaccess still seeds SIP->addr from code[1].
 */
static inline sigsegv_fault_path_choice_t
sigsegv_choose_fault_path(uint64_t first_far, uint64_t first_code1,
						  const char *env, bool codes_carry_full_address)
{
	sigsegv_fault_path_choice_t c;
	c.path = SIGSEGV_FAULT_PATH_SLOW;
	c.env_refused = false;
	const bool want_fast = env && strcmp(env, "fast") == 0;
	const bool want_slow = env && strcmp(env, "slow") == 0;

	if (!codes_carry_full_address) {
		c.env_refused = want_fast;
		c.reason = want_fast ? "env-fast-refused" : "truncated-codes";
		return c;
	}
	if (want_fast) {
		c.path = SIGSEGV_FAULT_PATH_FAST;
		c.reason = "env-fast";
	} else if (want_slow) {
		c.reason = "env-slow";
	} else {
		c.path = first_far == first_code1 ? SIGSEGV_FAULT_PATH_FAST : SIGSEGV_FAULT_PATH_SLOW;
		c.reason = "first-fault-compare";
	}
	return c;
}

/*
 * One-shot receipt, printed once per process on the first fault.
 *
 * The tag deliberately does not contain the substring "SIGSEGV" (and so
 * does not name the env variable literally): the e2e runners, fleet-boot,
 * the drift-gate fingerprint and several soak scripts treat "SIGSEGV"
 * anywhere in a boot log as an emulator crash, and this line is printed by
 * healthy runs whose first fault is handled. The env override is the one
 * read by sigsegv_get_fault_address() (see DIAGNOSTICS.md).
 *
 * Returns snprintf's result for the whole text (one or two lines).
 */
static inline int
sigsegv_format_fault_path_receipt(char *buf, size_t size,
								  const sigsegv_fault_path_choice_t &c,
								  uint64_t first_far, uint64_t first_code1,
								  const char *env, unsigned codes_bits)
{
	const char *path = c.path == SIGSEGV_FAULT_PATH_FAST ? "fast" : "slow";
	if (c.env_refused)
		return snprintf(buf, size,
			"[MACH-FAULT-LATCH] REFUSED env=fast: %u-bit exception codes truncate "
			"64-bit fault addresses; using the full FAR for every fault\n"
			"[MACH-FAULT-LATCH] path=%s first_far=0x%016llx code1=0x%016llx codes=%u env=%s reason=%s\n",
			codes_bits, path, (unsigned long long)first_far, (unsigned long long)first_code1,
			codes_bits, env ? env : "-", c.reason);
	return snprintf(buf, size,
		"[MACH-FAULT-LATCH] path=%s first_far=0x%016llx code1=0x%016llx codes=%u env=%s reason=%s\n",
		path, (unsigned long long)first_far, (unsigned long long)first_code1,
		codes_bits, env ? env : "-", c.reason);
}

#endif /* SIGSEGV_FAULT_PATH_H */
