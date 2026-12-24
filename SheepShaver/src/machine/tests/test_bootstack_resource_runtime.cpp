#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

typedef uint32_t uint32;
typedef uint16_t uint16;
typedef int16_t int16;
#include "rsrc_patches.h"

int main(int argc, char **argv)
{
	if (argc != 1 && argc != 3) return 2;
	if (argc == 1) {
		static const char *const cases[][2] = {
			{"0", "positive"}, {"1", "positive"}, {"invalid", "positive"},
			{"1", "missing-writer"}, {"1", "mismatch"}
		};
		for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
			const pid_t child = fork();
			if (child < 0) return 2;
			if (child == 0) {
				execl(argv[0], argv[0], cases[i][0], cases[i][1], (char *)NULL);
				_exit(127);
			}
			int child_status = 0;
			if (waitpid(child, &child_status, 0) != child ||
			    !WIFEXITED(child_status) || WEXITSTATUS(child_status) != 0)
				return 1;
		}
		return 0;
	}
	const char *mode = argv[1];
	const char *scenario = argv[2];
	if (setenv("NS_M18_BOOTSTACK_RESOURCE_MODE", mode, 1) != 0) return 2;
	uint32 a1 = 0x103ffe60u, a7 = 0x103ffdf2u;
	if (strcmp(scenario, "missing-writer") != 0)
		NsBootStackResourceWriter(0x626f6f74u, 3, 0x002aa3e2u,
		                          0x07e11b66u, 0x00123400u, 4u, 6u,
		                          0x51c9u, 0xfffau, 0x2e49u);
	const uint32 fault_pc = strcmp(scenario, "mismatch") == 0 ?
	                      0x07e11b68u : 0x07e11b6au;
	if (NsBootStackResourceObserve(fault_pc, 0xfe4cu, true))
		NsBootStackResourceHandleSlot(true, 0x07e11b66u, fault_pc);
	NsBootStackResourceHandle(0x07e11b6cu, 0, 0x10000000u, &a1, &a7);

	const bool ok = a1 == 0x0c000000u && a7 == a1;
	if (!ok) {
		fprintf(stderr, "FAIL scenario=%s mode=%s a1=%08x a7=%08x\n",
		        scenario, mode, a1, a7);
		return 1;
	}
	fprintf(stderr, "PASS scenario=%s mode=%s a1=%08x a7=%08x\n",
	        scenario, mode, a1, a7);
	return 0;
}
