#ifndef NEWSHEEP_VM_POSTINIT_SEMANTIC_TAIL_H
#define NEWSHEEP_VM_POSTINIT_SEMANTIC_TAIL_H

#include <stdint.h>

/* Pure, read-only receipt state for the provider result's guest-authored
 * consumer chain.  The caller must authenticate the provider invocation before
 * arming stage 3; this type deliberately has no guest-memory or CPU authority. */
struct NsVmPostinitSemanticTail {
	unsigned stage;
	unsigned rejects;
	uint32_t provider_return_sp;
	uint32_t d0;
	bool d0_observed;
	bool success;
	bool failed;

	NsVmPostinitSemanticTail()
	{
		reset();
	}

	void reset()
	{
		stage = 0;
		rejects = 0;
		provider_return_sp = 0;
		d0 = 0;
		d0_observed = false;
		success = false;
		failed = false;
	}

	void arm_provider_entry(uint32_t return_sp)
	{
		stage = 3;
		rejects = 0;
		provider_return_sp = return_sp;
		d0 = 0;
		d0_observed = false;
		success = false;
		failed = false;
	}

	/* Candidate offsets are filtered before opcode/register capture.  Returning
	 * false means no authenticated transition occurred; it never directs guest
	 * execution or reconstructs a value hidden by a generated block. */
	bool poll(uint32_t offset, uint16_t opcode, uint32_t sp,
	          uint32_t current_d0, uint32_t current_d6)
	{
		if (failed) return false;
		if (stage == 3 && offset == 0x76eeu) {
			if (opcode == 0x3c00u && sp == provider_return_sp) {
				d0 = current_d0;
				d0_observed = true;
				stage = 4;
				return true;
			}
			fail();
			return false;
		}
		if ((stage == 3 || stage == 4) && offset == 0x7702u) {
			if (opcode != 0x4a46u) {
				fail();
				return false;
			}
			if (stage == 4) {
				if ((uint16_t)current_d6 != (uint16_t)d0) {
					fail();
					return false;
				}
			} else if (provider_return_sp > 0xfffffffbu ||
			           sp != provider_return_sp + 4u) {
				/* A hidden +76ee is admitted only by the already-authenticated
				 * provider frame and its exact post-argument-pop stack shape. */
				fail();
				return false;
			}
			stage = 5;
			return true;
		}
		if (stage == 5 && offset == 0x7704u) {
			if (opcode == 0x670au) {
				stage = 6;
				return true;
			}
			fail();
			return false;
		}
		if (stage == 6 && (offset == 0x7706u || offset == 0x7710u)) {
			stage = 7;
			success = offset == 0x7710u;
			return true;
		}
		return false;
	}

private:
	void fail()
	{
		++rejects;
		failed = true;
		stage = 8;
		success = false;
	}
};

#endif
