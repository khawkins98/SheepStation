#include "c5_inner_jsr_latch.h"
#include <assert.h>
#include <string>

/* Planted-frame test: no live boot required.  Synthetic body/SP/[SP] values
 * exercise the entry-authentication (SP-4 + pushed-return) and return-detection
 * logic across both arms, with matched PASS and FAIL cases for every guard. */
int main()
{
	const uint32_t kHandle = 0x00043060u; /* S2-observed cell identity */
	const uint32_t kBody   = 0x002c9ff0u;
	const uint32_t kHash   = 0x60e49e8au;

	/* Offset/arm classification is the single source of the two jsr sites. */
	assert(NsC5InnerJsrArmForJsrOffset(0x76ecu) == NS_C5_INNER_ARM_NONNIL);
	assert(NsC5InnerJsrArmForJsrOffset(0x76fcu) == NS_C5_INNER_ARM_NIL);
	assert(NsC5InnerJsrArmForJsrOffset(0x76eeu) == NS_C5_INNER_ARM_NONE);
	assert(NsC5InnerJsrReturnOffset(NS_C5_INNER_ARM_NONNIL) == 0x76eeu);
	assert(NsC5InnerJsrReturnOffset(NS_C5_INNER_ARM_NIL) == 0x76feu);

	/* --- arm guards --- */
	{
		NsC5InnerJsrLatch j;
		assert(!j.jsr_fetch(1, NS_C5_INNER_ARM_NONNIL, 0x8000u)); // not armed
		assert(!j.arm(0, kHandle, kBody, kHash)); // zero generation refused
		assert(j.stage == NS_C5_INNER_REFUSED);
	}
	{
		NsC5InnerJsrLatch j;
		assert(!j.arm(7, 0, kBody, kHash));       // zero handle refused
		NsC5InnerJsrLatch k;
		assert(!k.arm(7, kHandle, 0, kHash));     // zero body refused
	}

	/* --- NON-NIL arm: full ENTRY + RETURN --- */
	{
		NsC5InnerJsrLatch j;
		assert(j.arm(7, kHandle, kBody, kHash));
		assert(j.stage == NS_C5_INNER_ARMED);
		assert(j.owner(7, kHandle, kBody, kHash));
		assert(!j.owner(8, kHandle, kBody, kHash));        // generation-bound
		assert(!j.owner(7, kHandle, kBody + 2u, kHash));   // cell-identity-bound

		const uint32_t pre_sp = 0x68ffe000u;
		// jsr fetch (pre-push): SP still pre_sp, arm selected.
		assert(j.jsr_fetch(7, NS_C5_INNER_ARM_NONNIL, pre_sp));
		assert(j.stage == NS_C5_INNER_PRE_ENTRY);
		assert(j.arm_kind == NS_C5_INNER_ARM_NONNIL);
		assert(j.jsr_offset == 0x76ecu && j.return_offset == 0x76eeu);
		assert(j.saved_return() == kBody + 0x76eeu);
		assert(j.awaiting_entry());

		// FAIL: a fetch at the jsr site itself (SP unchanged) is not entry.
		assert(!j.entry_frame(7, pre_sp, kBody + 0x76eeu));
		// FAIL: SP-4 but WRONG pushed return -> not our call, inert.
		assert(!j.entry_frame(7, pre_sp - 4u, 0xdeadbeefu));
		// FAIL: right pushed return but SP not decremented -> inert.
		assert(!j.entry_frame(7, pre_sp, kBody + 0x76eeu));
		// FAIL: wrong generation.
		assert(!j.entry_frame(8, pre_sp - 4u, kBody + 0x76eeu));
		assert(j.awaiting_entry()); // still pending; no false entry
		assert(j.entry_checks == 3);

		// PASS: SP-4 + pushed return == saved continuation -> ENTERED.
		assert(j.entry_frame(7, pre_sp - 4u, kBody + 0x76eeu));
		assert(j.stage == NS_C5_INNER_ENTERED);
		assert(j.entered());
		assert(j.authed_sp == pre_sp - 4u);
		assert(j.authed_return == kBody + 0x76eeu);
		assert(!j.awaiting_entry());

		// FAIL: return before it can be re-driven from wrong gen.
		assert(!j.return_reached(8, pre_sp));
		// PASS: reaching the saved continuation, SP balanced back to pre_sp.
		assert(j.return_reached(7, pre_sp));
		assert(j.stage == NS_C5_INNER_RETURNED);
		assert(j.returned());
		assert(j.frame_balanced);
		assert(j.return_sp == pre_sp);
		// dedup: identical return is a no-op, stays RETURNED.
		assert(!j.return_reached(7, pre_sp));
		assert(j.returned());
	}

	/* --- NIL arm: distinct offsets, unbalanced-but-REACHED return --- */
	{
		NsC5InnerJsrLatch j;
		assert(j.arm(11, kHandle, kBody, kHash));
		const uint32_t pre_sp = 0x68ffd800u;
		assert(j.jsr_fetch(11, NS_C5_INNER_ARM_NIL, pre_sp));
		assert(j.jsr_offset == 0x76fcu && j.return_offset == 0x76feu);
		assert(j.saved_return() == kBody + 0x76feu);
		// FAIL: pushed return is the NON-NIL continuation, not this arm's.
		assert(!j.entry_frame(11, pre_sp - 4u, kBody + 0x76eeu));
		// PASS: this arm's saved return.
		assert(j.entry_frame(11, pre_sp - 4u, kBody + 0x76feu));
		assert(j.entered());
		// A re-fetch of the jsr after ENTERED is ignored (call already retired).
		assert(!j.jsr_fetch(11, NS_C5_INNER_ARM_NIL, pre_sp));
		assert(j.stage == NS_C5_INNER_ENTERED);
		// RETURN reached but SP not restored -> REACHED, frame not balanced.
		assert(j.return_reached(11, pre_sp - 4u));
		assert(j.returned());
		assert(!j.frame_balanced);
		assert(std::string(j.return_verdict()) == "REACHED");
	}

	/* --- arm must not switch mid-call --- */
	{
		NsC5InnerJsrLatch j;
		assert(j.arm(12, kHandle, kBody, kHash));
		assert(j.jsr_fetch(12, NS_C5_INNER_ARM_NONNIL, 0x9000u));
		assert(!j.jsr_fetch(12, NS_C5_INNER_ARM_NIL, 0x9000u)); // wrong arm rejected
		assert(j.arm_kind == NS_C5_INNER_ARM_NONNIL);
	}

	/* --- verdict strings before any progress --- */
	{
		NsC5InnerJsrLatch j;
		assert(std::string(j.entry_verdict()) == "PENDING");
		assert(std::string(j.return_verdict()) == "PENDING");
		assert(j.arm(13, kHandle, kBody, kHash));
		assert(std::string(j.entry_verdict()) == "PENDING");
		// A refused latch reports REFUSED, not PENDING.
		NsC5InnerJsrLatch k;
		assert(!k.arm(0, kHandle, kBody, kHash));
		assert(std::string(k.entry_verdict()) == "REFUSED");
		assert(std::string(k.return_verdict()) == "REFUSED");
	}

	/* --- entry cannot precede a jsr fetch (stage skip) --- */
	{
		NsC5InnerJsrLatch j;
		assert(j.arm(14, kHandle, kBody, kHash));
		assert(!j.entry_frame(14, 0x8000u - 4u, kBody + 0x76eeu)); // ARMED, not PRE_ENTRY
		assert(!j.return_reached(14, 0x8000u));                    // ENTERED required
		assert(j.stage == NS_C5_INNER_ARMED);
	}

	return 0;
}
