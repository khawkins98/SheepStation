#include "ns_restart_xlate_receipt.h"

#include <cassert>
#include <cstdio>

int main()
{
	NsRestartXlateReceipt receipt;
	const uint32_t entry = NsRestartXlateReceipt::trampoline_pc;

	assert(!receipt.begin(0, entry));
	assert(!receipt.begin(1, entry + 4));
	assert(receipt.begin(1, entry));
	assert(!receipt.begin(1, entry));

	// The new generation permits a fresh scope receipt at the same PC.
	assert(!receipt.begin(2, entry + 4));
	assert(receipt.begin(2, entry));
	assert(!receipt.begin(1, entry));
	assert(!receipt.begin(2, entry));
	assert(receipt.generation == 2);
	std::puts("test_ns_restart_xlate_receipt: per-generation entry receipt passed");
}
