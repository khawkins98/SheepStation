#ifndef NS_C5_DESCRIPTOR_LOOKUP_RECEIPT_H
#define NS_C5_DESCRIPTOR_LOOKUP_RECEIPT_H

#include <stdint.h>

/* Invocation-owned, read-only receipt for the ptch/420 descriptor lookup.
 * PREPARED means the range adapter was observed immediately before its
 * guest-owned argument push; it is deliberately not evidence that the JSR ran.
 * Only the callee's saved return plus the conserved frame/argument promotes the
 * invocation to ENTERED. This prevents a detour or the later shared-callee user
 * from being counted as progress by the suspended primary transaction. */
struct NsC5DescriptorLookupReceipt {
	enum Stage { IDLE, PREPARED, ENTERED, RETURNED };

	Stage stage;
	uint32_t pre_push_sp, call_sp, caller_a6, caller_d4, argument;
	uint32_t call_pc, return_pc, entry_pc, hidden_successor;
	bool other_active, other_entered;
	uint32_t other_sp, other_a6, other_d4, other_argument, other_return_pc;
	uint64_t preparations, calls, entries, returns, hidden_returns, rejects;
	uint64_t other_calls, other_entries, other_returns, other_rejects;

	NsC5DescriptorLookupReceipt()
		: stage(IDLE), pre_push_sp(0), call_sp(0), caller_a6(0), caller_d4(0),
		  argument(0), call_pc(0), return_pc(0), entry_pc(0), hidden_successor(0),
		  other_active(false), other_entered(false), other_sp(0), other_a6(0),
		  other_d4(0), other_argument(0), other_return_pc(0), preparations(0),
		  calls(0), entries(0), returns(0), hidden_returns(0), rejects(0),
		  other_calls(0), other_entries(0), other_returns(0), other_rejects(0) {}

	bool prepare(uint32_t sp, uint32_t a6, uint32_t d4, uint32_t arg,
	             uint32_t expected_call, uint32_t expected_return,
	             uint32_t expected_entry, uint32_t expected_hidden_successor)
	{
		if (stage != IDLE || sp < 4u) {
			rejects++;
			return false;
		}
		stage = PREPARED;
		pre_push_sp = sp;
		call_sp = sp - 4u;
		caller_a6 = a6;
		caller_d4 = d4;
		argument = arg;
		call_pc = expected_call;
		return_pc = expected_return;
		entry_pc = expected_entry;
		hidden_successor = expected_hidden_successor;
		preparations++;
		return true;
	}

	/* This boundary can prove that the argument push happened, but not that the
	 * following JSR executed. Keep calls at zero until accept_entry(). */
	bool accept_call_boundary(uint32_t pc, uint32_t sp, uint32_t a6,
	                          uint32_t d4, uint32_t stack_argument)
	{
		if (pc != call_pc)
			return false;
		if (stage != PREPARED || sp != call_sp || a6 != caller_a6 ||
		    d4 != caller_d4 || stack_argument != argument) {
			rejects++;
			return false;
		}
		return true;
	}

	/* Keep the known later caller separate. It is a positive callee-liveness
	 * control, never evidence that the suspended primary invocation returned. */
	bool arm_other(uint32_t sp, uint32_t a6, uint32_t d4, uint32_t arg,
	               uint32_t expected_return)
	{
		other_calls++;
		if (other_active) {
			other_rejects++;
			return false;
		}
		other_active = true;
		other_entered = false;
		other_sp = sp;
		other_a6 = a6;
		other_d4 = d4;
		other_argument = arg;
		other_return_pc = expected_return;
		return true;
	}

	bool accept_entry(uint32_t pc, uint32_t sp, uint32_t saved_return,
	                  uint32_t a6, uint32_t d4, uint32_t stack_argument)
	{
		if (pc != entry_pc)
			return false;
		if (saved_return == return_pc) {
			if (stage != PREPARED || sp > 0xfffffff7u ||
			    sp + 4u != call_sp || sp + 8u != pre_push_sp ||
			    a6 != caller_a6 || d4 != caller_d4 || stack_argument != argument) {
				rejects++;
				return false;
			}
			stage = ENTERED;
			calls++;
			entries++;
			return true;
		}
		if (saved_return == other_return_pc) {
			if (!other_active || other_entered || sp > 0xfffffffbu ||
			    sp + 4u != other_sp || a6 != other_a6 || d4 != other_d4 ||
			    stack_argument != other_argument) {
				other_rejects++;
				return false;
			}
			other_entered = true;
			other_entries++;
		}
		return false;
	}

	bool accept_return(uint32_t pc, uint32_t sp, uint32_t a6, uint32_t d4)
	{
		if (stage != ENTERED || pc != return_pc || sp != call_sp ||
		    a6 != caller_a6 || d4 != caller_d4) {
			if (pc == return_pc) rejects++;
			return false;
		}
		stage = RETURNED;
		returns++;
		return true;
	}

	bool accept_hidden_return(uint32_t pc, uint32_t sp, uint32_t a6,
	                          uint32_t d4)
	{
		if (stage != ENTERED || pc != hidden_successor || sp != call_sp ||
		    a6 != caller_a6 || d4 != caller_d4) {
			if (pc == hidden_successor) rejects++;
			return false;
		}
		stage = RETURNED;
		returns++;
		hidden_returns++;
		return true;
	}

	bool accept_other_return(uint32_t pc, uint32_t sp, uint32_t a6, uint32_t d4)
	{
		if (!other_active || !other_entered || pc != other_return_pc ||
		    sp != other_sp || a6 != other_a6 || d4 != other_d4) {
			if (pc == other_return_pc) other_rejects++;
			return false;
		}
		other_active = false;
		other_entered = false;
		other_returns++;
		return true;
	}
};

#endif
