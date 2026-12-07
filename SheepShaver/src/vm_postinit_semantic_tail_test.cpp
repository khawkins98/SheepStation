#include "Unix/vm_postinit_semantic_tail.h"

#include <assert.h>

int main()
{
	NsVmPostinitSemanticTail tail;
	assert(tail.stage == 0 && !tail.poll(0x76ee, 0x3c00, 0x1000, 0, 0));

	tail.arm_provider_entry(0x1000);
	assert(!tail.poll(0x1234, 0, 0, 0, 0));
	assert(tail.stage == 3 && tail.rejects == 0);
	assert(tail.poll(0x76ee, 0x3c00, 0x1000, 0x12340000, 0));
	assert(tail.stage == 4 && tail.d0_observed && tail.d0 == 0x12340000);
	assert(!tail.poll(0x7702, 0x4a46, 0x1004, 0, 1));
	assert(tail.stage == 8 && tail.failed && tail.rejects == 1);
	assert(!tail.poll(0x7702, 0x4a46, 0x1004, 0, 0));
	assert(!tail.poll(0x7704, 0x670a, 0x1004, 0, 0));
	assert(!tail.poll(0x7710, 0, 0x1004, 0, 0));
	assert(tail.stage == 8 && !tail.success);

	NsVmPostinitSemanticTail success;
	success.arm_provider_entry(0x1800);
	assert(success.poll(0x76ee, 0x3c00, 0x1800, 0, 0));
	assert(success.poll(0x7702, 0x4a46, 0x1804, 0, 0));
	assert(success.poll(0x7704, 0x670a, 0x1804, 0, 0));
	assert(success.poll(0x7710, 0, 0x1804, 0, 0));
	assert(success.stage == 7 && success.success && !success.failed);

	NsVmPostinitSemanticTail hidden;
	hidden.arm_provider_entry(0x2000);
	assert(!hidden.poll(0x7702, 0x4a46, 0x2000, 0, 0));
	assert(hidden.stage == 8 && hidden.failed && hidden.rejects == 1);
	assert(!hidden.poll(0x7702, 0x4a46, 0x2004, 0, 7));

	NsVmPostinitSemanticTail hidden_ok;
	hidden_ok.arm_provider_entry(0x2000);
	assert(hidden_ok.poll(0x7702, 0x4a46, 0x2004, 0, 7));
	assert(hidden_ok.stage == 5 && !hidden_ok.d0_observed);
	assert(hidden_ok.poll(0x7704, 0x670a, 0x2004, 0, 7));
	assert(hidden_ok.poll(0x7706, 0, 0x2004, 0, 7));
	assert(hidden_ok.stage == 7 && !hidden_ok.success && !hidden_ok.failed);

	NsVmPostinitSemanticTail wrong_opcode;
	wrong_opcode.arm_provider_entry(0x3000);
	assert(!wrong_opcode.poll(0x76ee, 0xffff, 0x3000, 0, 0));
	assert(wrong_opcode.stage == 8 && wrong_opcode.failed &&
	       wrong_opcode.rejects == 1);
	wrong_opcode.reset();
	assert(wrong_opcode.stage == 0 && wrong_opcode.rejects == 0);
	return 0;
}
