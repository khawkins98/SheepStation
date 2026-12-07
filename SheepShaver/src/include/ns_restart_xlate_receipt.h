#ifndef NS_RESTART_XLATE_RECEIPT_H
#define NS_RESTART_XLATE_RECEIPT_H

#include <stdint.h>

/* #3347: emit one outer Trampoline-entry sample per boot generation. */
struct NsRestartXlateReceipt {
	static constexpr uint32_t trampoline_pc = 0x0020f078u;

	uint32_t generation = 0;
	bool begin(uint32_t gen, uint32_t entry)
	{
		if (entry != trampoline_pc || gen <= generation)
			return false;
		generation = gen;
		return true;
	}

};

#endif
