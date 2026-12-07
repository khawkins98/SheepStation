#include "boot3_tail_reach.h"

#include <assert.h>
#include <string.h>

int main()
{
	assert(NsBoot3TailStageAtOffset(0) == kNsBoot3TailClear);
	assert(NsBoot3TailStageAtOffset(4) == kNsBoot3TailGetVol);
	assert(NsBoot3TailStageAtOffset(6) == kNsBoot3TailPreStore);
	assert(NsBoot3TailStageAtOffset(12) == kNsBoot3TailPostStore);
	assert(NsBoot3TailStageAtOffset(2) == kNsBoot3TailNone);
	assert(strcmp(NsBoot3TailStageName(kNsBoot3TailPostStore), "POST-STORE") == 0);

	uint16_t words[] = {0x42a8, 0x0012, 0xa014, 0x31e8, 0x0016, 0x0210};
	assert(NsBoot3TailSignatureMatches(words, 6));
	words[3] ^= 1;
	assert(!NsBoot3TailSignatureMatches(words, 6));
	assert(!NsBoot3TailSignatureMatches(words, 5));
	return 0;
}
