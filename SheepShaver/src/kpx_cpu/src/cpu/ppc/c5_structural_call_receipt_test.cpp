#include "c5_structural_call_receipt.h"

#include <assert.h>

int main()
{
	NsC5StructuralCallReceipt r;
	r.arm(0x1000, 0x2200, 0x3100);
	assert(!r.accept_return(0x2200, 0x1000));       // no authenticated entry
	assert(!r.accept_entry(0x3200, 0x0ffc, 0x2200));
	assert(!r.accept_entry(0x3100, 0x0ff8, 0x2200));
	assert(!r.accept_entry(0x3100, 0x0ffc, 0x2202));
	assert(r.accept_entry(0x3100, 0x0ffc, 0x2200));
	assert(!r.accept_return(0x4000, 0x1000));       // mere range exit
	assert(!r.accept_return(0x2200, 0x0ffc));       // pre-RTS stack
	assert(r.accept_return(0x2200, 0x1000));
	assert(!r.active);

	r.arm(0, 4, 8);
	assert(!r.accept_entry(8, 0xfffffffeu, 4));      // overflow-safe
	return 0;
}
