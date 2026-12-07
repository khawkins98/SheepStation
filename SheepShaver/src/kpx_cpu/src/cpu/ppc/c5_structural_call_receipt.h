#ifndef NS_C5_STRUCTURAL_CALL_RECEIPT_H
#define NS_C5_STRUCTURAL_CALL_RECEIPT_H

#include <stdint.h>

/* A read-only 68k call receipt. Merely leaving a code range is never a return:
 * entry must consume the exact pushed continuation, and completion must restore
 * the caller's pre-call A7 at that same continuation. */
struct NsC5StructuralCallReceipt {
	bool active;
	bool entered;
	uint32_t call_sp;
	uint32_t expected_return;
	uint32_t expected_entry;

	NsC5StructuralCallReceipt()
		: active(false), entered(false), call_sp(0), expected_return(0),
		  expected_entry(0) {}

	void reset()
	{
		active = entered = false;
		call_sp = expected_return = expected_entry = 0;
	}

	void arm(uint32_t pre_call_sp, uint32_t return_pc, uint32_t entry_pc)
	{
		active = true;
		entered = false;
		call_sp = pre_call_sp;
		expected_return = return_pc;
		expected_entry = entry_pc;
	}

	bool accept_entry(uint32_t pc, uint32_t sp, uint32_t stack_return)
	{
		if (!active || entered || pc != expected_entry || sp > 0xfffffffbu ||
		    sp + 4u != call_sp || stack_return != expected_return)
			return false;
		entered = true;
		return true;
	}

	bool accept_return(uint32_t pc, uint32_t sp)
	{
		if (!active || !entered || pc != expected_return || sp != call_sp)
			return false;
		active = false;
		return true;
	}
};

#endif
