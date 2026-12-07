#include "ns_chrp_relocated_entry_receipt.h"

#include <assert.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

static NsChrpRelocatedEntryReceipt child_receipt;
static bool child_emitted;

static void child_terminal()
{
	NsChrpRelocatedEntryWriteOnce(child_receipt,&child_emitted,stderr);
	NsChrpRelocatedEntryWriteOnce(child_receipt,&child_emitted,stderr);
}

static unsigned occurrences(const std::string &s, const char *needle)
{
	unsigned n=0;
	for (std::string::size_type at=0;(at=s.find(needle,at))!=std::string::npos;++at)
		++n;
	return n;
}

static NsChrpRelocatedEntryTuple tuple(uint32_t pc)
{
	NsChrpRelocatedEntryTuple v={};
	v.pc=pc; v.r4=0x123400u; v.r9=0x123500u; v.staging_base=0xc00000u;
	v.expected_pc=0xf10000u; v.lane=2; v.r4_valid=true; v.r9_valid=true;
	return v;
}

static std::string capture(bool duplicate)
{
	int pipefd[2]; assert(pipe(pipefd)==0);
	const pid_t pid=fork(); assert(pid>=0);
	if (pid==0) {
		assert(dup2(pipefd[1],STDERR_FILENO)>=0);
		close(pipefd[0]); close(pipefd[1]);
		child_receipt.reset(false); child_emitted=false;
		if (duplicate) {
			child_receipt.observe(tuple(0xf10000u));
			child_receipt.observe(tuple(0xf10004u));
		}
		assert(atexit(child_terminal)==0);
		exit(0);
	}
	close(pipefd[1]);
	std::string packet; char buf[256]; ssize_t count;
	while ((count=read(pipefd[0],buf,sizeof buf))>0)
		packet.append(buf,static_cast<size_t>(count));
	close(pipefd[0]);
	int status=0; assert(waitpid(pid,&status,0)==pid);
	assert(WIFEXITED(status) && WEXITSTATUS(status)==0);
	return packet;
}

int main()
{
	const std::string incomplete=capture(false);
	assert(occurrences(incomplete,"[CHRP-RELOCATED-ENTRY]")==1);
	assert(incomplete.find("[CHRP-RELOCATED-ENTRY] outcome=INCOMPLETE frozen=1 observed=0")==0);
	assert(incomplete.find("first={observed=0}")!=std::string::npos);
	const std::string diverged=capture(true);
	assert(occurrences(diverged,"[CHRP-RELOCATED-ENTRY]")==1);
	assert(diverged.find("[CHRP-RELOCATED-ENTRY] outcome=DIVERGED frozen=1 observed=1 duplicate_count=1")==0);
	assert(diverged.find("duplicate={observed=1,pc=00f10004")!=std::string::npos);
	puts("PASS CHRP relocated entry normal-exit: one immutable incomplete/diverged packet");
}
