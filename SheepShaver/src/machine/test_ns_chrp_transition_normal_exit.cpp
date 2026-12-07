#include "ns_chrp_transition_receipt.h"

#include <assert.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

static NsChrpTransitionReceipt child_receipt;

static void child_normal_exit()
{
	/* This is the same terminal helper used by ppc-cpu's production atexit
	 * owner.  Calling it twice proves a frozen receipt cannot append a row. */
	NsChrpTransitionFinalizeToStream(&child_receipt, stderr);
	NsChrpTransitionFinalizeToStream(&child_receipt, stderr);
}

static unsigned occurrences(const std::string &s, const char *needle)
{
	unsigned n=0;
	for (std::string::size_type at=0; (at=s.find(needle, at)) != std::string::npos; at+=1)
		++n;
	return n;
}

static std::string capture_normal_exit(bool diverges)
{
	int pipefd[2]; assert(pipe(pipefd) == 0);
	const pid_t pid=fork(); assert(pid >= 0);
	if (pid == 0) {
		assert(dup2(pipefd[1], STDERR_FILENO) >= 0);
		close(pipefd[0]); close(pipefd[1]);
		child_receipt.reset(true);
		NsChrpTransitionSnapshot entry={};
		entry.pc=0x0020f078u; entry.msr=0x13579bdfu;
		entry.srr0=0x2468ace0u; entry.srr1=0x11112222u; entry.sdr1=0x33334444u;
		child_receipt.observe_entry(entry);
		if (diverges) {
			NsChrpTransitionSnapshot wrong=entry; wrong.pc=0x0020f0b0u;
			child_receipt.observe_rfi_pre(wrong);
		}
		assert(atexit(child_normal_exit) == 0);
		exit(0);
	}
	close(pipefd[1]);
	std::string packet; char chunk[256]; ssize_t count;
	while ((count=read(pipefd[0], chunk, sizeof chunk)) > 0)
		packet.append(chunk, static_cast<size_t>(count));
	close(pipefd[0]);
	int status=0; assert(waitpid(pid, &status, 0) == pid);
	assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
	return packet;
}

int main()
{
	const std::string incomplete=capture_normal_exit(false);
	assert(occurrences(incomplete, "[CHRP-TRANSITION]") == 1);
	assert(incomplete.find("outcome=INCOMPLETE rows=0 frozen=1") != std::string::npos);
	assert(incomplete.find("observed={entry=1,rfi_pre=0,rfi_post=0,later=0,out_of_phase=0}") != std::string::npos);
	assert(incomplete.find("entry={pc=0020f078,msr=13579bdf,srr0=2468ace0,srr1=11112222,sdr1=33334444,bat=") != std::string::npos);
	assert(incomplete.find("rfi_pre={") == std::string::npos && incomplete.find("later={") == std::string::npos);
	assert(incomplete.find("row0=") == std::string::npos);
	const std::string diverged=capture_normal_exit(true);
	assert(occurrences(diverged, "[CHRP-TRANSITION]") == 1);
	assert(diverged.find("outcome=DIVERGED rows=0 frozen=1") != std::string::npos);
	assert(diverged.find("observed={entry=1,rfi_pre=1,rfi_post=0,later=0,out_of_phase=0}") != std::string::npos);
	puts("PASS chrp transition normal-exit: atexit emits one frozen incomplete packet");
	return 0;
}
