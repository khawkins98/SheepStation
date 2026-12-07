// Offline unit test for ptch420_vm_off.h (#1897). Build/run: make -C SheepShaver ptch420-vm-off-test
//
// The fixture is StartVM's authored bytes at payload +0x6b8c..+0x6bc4 and its epilogue at
// +0x6d92..+0x6dbc, copied from docs/newworld-boot/I1151-PTCH420-VM-ENGINE-DISASM.txt, placed
// at their real payload offsets inside a zero-filled buffer. Optional: set
// PTCH420_VM_OFF_TEST_PAYLOAD=<raw ptch 420 resource> to also run the matchers against a real
// extracted resource (the test then REQUIRES a match, so a stale signature fails loudly).
#include "ptch420_vm_off.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

using namespace ptch420_vm_off;

static const uint16_t kStartVM[] = {      // +0x6b8c
	0x4e56, 0xfebe, 0x48e7, 0x1f38, 0x4247, 0x7000, 0x41ee, 0xfebe,
	0xa030, 0x5240, 0x7000, 0x302e, 0xfecc, 0x323c, 0x0100, 0xc240,
	0x6716, 0x7000, 0x302e, 0xfecc, 0x323c, 0x0800, 0xc240, 0x6608,
	0x3e3c, 0xfd8a, 0x6000, 0x01d0,
	0x41ee, 0xffda, 0x4250, 0x7010, 0xa074,  // +0x6bc4: the config-record read
};
static const uint16_t kEpilogue[] = {     // +0x6d92
	0x4a47, 0x660c, 0x206e, 0x0008, 0x202e, 0xffd6, 0xa024, 0x6006,
	0x206e, 0x0008, 0xa023, 0x4a47, 0x6704, 0x31c7, 0x0b78, 0x4cee,
	0x1cf8, 0xfe9e, 0x4e5e, 0x4e74, 0x0004,
};

static const uint16_t kDecisionToOnPath[] = {  // +0x6c14 .. +0x6c70
	0x7000, 0x302c, 0x0002, 0x7201, 0xc240, 0x7000, 0x3001, 0x4a80, 0x6638,
	0x7000, 0x302c, 0x0002, 0x7202, 0xc240, 0x7000, 0x3001, 0x4a80, 0x671e,
	0x200a, 0x671a, 0x2f0a, 0x4eba, 0x023e, 0x3e00, 0x584f, 0x660e,
	0x026c, 0xfffd, 0x0002, 0x41ee, 0xffda, 0x7011, 0xa074,
	0x3e3c, 0xfd8a, 0x6000, 0x0136,                          // +0x6c56: the -630 exit
	0x486e, 0xfeca, 0x486e, 0xfec6, 0x4eba, 0x0154,          // +0x6c5e: the VM-on path
	0x4aac, 0x0004, 0x504f,
};

static std::vector<uint8_t> fixture()
{
	std::vector<uint8_t> b(0x7c20, 0);
	for (size_t i = 0; i < sizeof(kStartVM) / 2; i++)
		put_word(b.data(), 0x6b8c / 2 + i, kStartVM[i]);
	for (size_t i = 0; i < sizeof(kEpilogue) / 2; i++)
		put_word(b.data(), 0x6d92 / 2 + i, kEpilogue[i]);
	for (size_t i = 0; i < sizeof(kDecisionToOnPath) / 2; i++)
		put_word(b.data(), 0x6c14 / 2 + i, kDecisionToOnPath[i]);
	return b;
}

static void expect_route_refused(std::vector<uint8_t> b, size_t byte_off, uint16_t bad)
{
	put_word(b.data(), byte_off / 2, bad);
	const std::vector<uint8_t> before = b;
	const long gate = find_startvm_gate(b.data(), b.size() / 2);
	VmOffErrRoute r = {-1, -1, -1, -1};
	const bool ok = gate >= 0 && apply_vmofferr_route(b.data(), b.size() / 2, gate, &r);
	assert(!ok);
	// Fail-closed: a refused route writes NOTHING.
	assert(b == before);
	assert(r.startvm_offset == -1);
}

int main()
{
	// 1. The gate is found only with StartVM's prologue, at +0x6b9c.
	{
		std::vector<uint8_t> b = fixture();
		assert(find_startvm_gate(b.data(), b.size() / 2) == 0x6b9c / 2);
		put_word(b.data(), 0x6b8e / 2, 0xfec0);   // a different frame size: not StartVM
		assert(find_startvm_gate(b.data(), b.size() / 2) == -1);
	}
	// 2. The vmOffErr route NOPs exactly +0x6bac and +0x6bba, nothing else.
	{
		std::vector<uint8_t> b = fixture();
		const std::vector<uint8_t> before = b;
		const long gate = find_startvm_gate(b.data(), b.size() / 2);
		VmOffErrRoute r;
		assert(apply_vmofferr_route(b.data(), b.size() / 2, gate, &r));
		assert(r.startvm_offset == 0x6b8c && r.beq_offset == 0x6bac &&
		       r.bne_offset == 0x6bba && r.epilogue_offset == 0x6d92);
		size_t changed = 0;
		for (size_t i = 0; i < b.size(); i++)
			if (b[i] != before[i]) changed++;
		assert(changed == 4);
		assert(word_at(b.data(), 0x6bac / 2) == 0x4e71);
		assert(word_at(b.data(), 0x6bba / 2) == 0x4e71);
		// The -630 bail and its bra.w to the epilogue are left as authored.
		assert(word_at(b.data(), 0x6bbc / 2) == 0x3e3c && word_at(b.data(), 0x6bbe / 2) == 0xfd8a);
		assert(word_at(b.data(), 0x6bc0 / 2) == 0x6000 && word_at(b.data(), 0x6bc2 / 2) == 0x01d0);
		// A second application refuses (the branches are already gone) and writes nothing.
		const std::vector<uint8_t> once = b;
		assert(!apply_vmofferr_route(b.data(), b.size() / 2, gate, NULL));
		assert(b == once);
	}
	// 3. Every pinned word is load-bearing: one wrong word refuses the whole route.
	expect_route_refused(fixture(), 0x6bac, 0x6616);  // beq became bne
	expect_route_refused(fixture(), 0x6bb6, 0x0400);  // not the optionKey test
	expect_route_refused(fixture(), 0x6bbe, 0xfd8b);  // not vmOffErr
	expect_route_refused(fixture(), 0x6bc2, 0x01d1);  // odd displacement
	expect_route_refused(fixture(), 0x6bc2, 0xfe00);  // backwards displacement
	expect_route_refused(fixture(), 0x6d92, 0x4a46);  // epilogue tests a different register
	expect_route_refused(fixture(), 0x6da6, 0xa01f);  // not _DisposeHandle
	expect_route_refused(fixture(), 0x6dac, 0x31c6);  // $B78 store from a different register
	expect_route_refused(fixture(), 0x6dae, 0x0b7c);  // not $B78
	expect_route_refused(fixture(), 0x6db8, 0x4e75);  // rts, not rtd #4
	// 4. A payload truncated before the epilogue refuses instead of reading past the end.
	{
		std::vector<uint8_t> b = fixture();
		b.resize(0x6da0);
		const long gate = find_startvm_gate(b.data(), b.size() / 2);
		assert(gate == 0x6b9c / 2);
		assert(!apply_vmofferr_route(b.data(), b.size() / 2, gate, NULL));
	}
	// 5. The #1198 stub bytes are unchanged by the move into this header.
	{
		std::vector<uint8_t> b = fixture();
		const long gate = find_startvm_gate(b.data(), b.size() / 2);
		assert(apply_stub(b.data(), b.size() / 2, gate) == 0x6b8c);
		static const uint16_t stub[] = {0x4e56, 0xfebe, 0x42b8, 0x0b78, 0x4e71,
		                                0x7000, 0x4e5e, 0x4e74, 0x0004};
		for (size_t i = 0; i < sizeof(stub) / 2; i++)
			assert(word_at(b.data(), 0x6b8c / 2 + i) == stub[i]);
		assert(apply_stub(b.data(), b.size() / 2, -1) == -1);
	}
	// 5b. #1897 VM-state names are a log contract (SiliconSheep and harnesses grep them), and
	// the forced-zero warning must keep naming its consequence, the real alternative, and where
	// the history lives. A rewording that drops any of these fails here.
	{
		assert(strcmp(vm_state_name(VmState::kForcedZero), "forced-zero") == 0);
		assert(strcmp(vm_state_name(VmState::kSwitchedOff), "switched-off") == 0);
		assert(strcmp(vm_state_name(VmState::kGuestControlled), "guest-controlled") == 0);
		assert(strcmp(vm_state_name(VmState::kUnpatched), "unpatched") == 0);
		assert(strcmp(vm_state_name(VmState::kHybrid), "hybrid") == 0);
		std::string all;
		size_t n = 0;
		for (const char *const *l = forced_zero_warning_lines(); *l; ++l, ++n) {
			assert(strncmp(*l, "[VM-STATE] ", 11) == 0);
			all += *l;
			all += '\n';
		}
		assert(n >= 5);
		const char *required[] = {
			"WARNING", "NOT the same as VM switched off", "$B78 = 0", "extensions disabled",
			"0xFD8Axxxx", "NS_M18_VM_FORCED_ZERO=1", "hybrid", "#1897",
			"docs/newworld-boot/I1897-VM-OFF-VMOFFERR.md",
		};
		for (const char *r : required)
			assert(all.find(r) != std::string::npos);
	}
	// 5c. #1897 hybrid: only the VM-on path's first words change; the decision, the -630
	// exit and every earlier byte stay authored. The stub must branch exactly to +0x6c56
	// and point pea at the receipt string, and the string must not leave the verified range.
	{
		std::vector<uint8_t> b = fixture();
		const std::vector<uint8_t> before = b;
		const long gate = find_startvm_gate(b.data(), b.size() / 2);
		HybridDecline h;
		const uint16_t kOp = 0xfe43 + 36;  // any opcode value: the header does not interpret it
		assert(apply_hybrid_decline(b.data(), b.size() / 2, gate, kOp, kHybridDeclineReceipt, &h));
		assert(h.startvm_offset == 0x6b8c && h.decision_offset == 0x6c24 &&
		       h.stub_offset == 0x6c5e && h.exit_offset == 0x6c56);
		// Every byte before the stub is unchanged (the decision and the -630 exit).
		assert(memcmp(b.data(), before.data(), 0x6c5e) == 0);
		const uint16_t stub[] = {0x487a, 0x000c, 0x42a7, kOp, 0x508f, 0x6000, 0xffec};
		for (size_t i = 0; i < 7; i++)
			assert(word_at(b.data(), 0x6c5e / 2 + i) == stub[i]);
		// pea (str,pc): extension word at +0x6c60, +0x0c -> the string at +0x6c6c.
		const uint8_t *str = b.data() + 0x6c6c;
		assert(str[0] == strlen(kHybridDeclineReceipt));
		assert(memcmp(str + 1, kHybridDeclineReceipt, str[0]) == 0);
		// bra.w: extension word at +0x6c6a, -0x14 -> +0x6c56.
		assert(0x6c6a + (int16_t)word_at(b.data(), 0x6c6a / 2) == 0x6c56);
		// The string ends inside the range verified to have no outside entries (< +0x6cb0).
		assert(0x6c6c + 1 + str[0] <= 0x6cb0);
		// Bytes after the string are untouched.
		const size_t tail = 0x6c6c + ((1 + str[0] + 1) & ~1u);
		assert(memcmp(b.data() + tail, before.data() + tail, b.size() - tail) == 0);
	}
	{	// Fail-closed: a changed decision word, a too-long receipt, or no gate writes nothing.
		std::vector<uint8_t> b = fixture();
		const long gate = find_startvm_gate(b.data(), b.size() / 2);
		put_word(b.data(), 0x6c24 / 2, 0x6636);
		const std::vector<uint8_t> before = b;
		assert(!apply_hybrid_decline(b.data(), b.size() / 2, gate, 0xfe67, kHybridDeclineReceipt, nullptr));
		assert(b == before);
		std::vector<uint8_t> c = fixture();
		const std::string longer(80, 'x');
		assert(!apply_hybrid_decline(c.data(), c.size() / 2, gate, 0xfe67, longer.c_str(), nullptr));
		assert(c == fixture());
		assert(!apply_hybrid_decline(c.data(), c.size() / 2, -1, 0xfe67, kHybridDeclineReceipt, nullptr));
	}
	// 6. Optional: a real extracted ptch 420 resource must match both matchers.
	if (const char *path = getenv("PTCH420_VM_OFF_TEST_PAYLOAD")) {
		FILE *f = fopen(path, "rb");
		assert(f);
		std::vector<uint8_t> b;
		uint8_t buf[4096];
		size_t n;
		while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
			b.insert(b.end(), buf, buf + n);
		fclose(f);
		const long gate = find_startvm_gate(b.data(), b.size() / 2);
		assert(gate >= 0);
		VmOffErrRoute r;
		assert(apply_vmofferr_route(b.data(), b.size() / 2, gate, &r));
		printf("ptch420_vm_off_test: real payload %s (%zu bytes): StartVM +0x%lx, "
		       "NOP +0x%lx/+0x%lx, epilogue +0x%lx\n", path, b.size(), r.startvm_offset,
		       r.beq_offset, r.bne_offset, r.epilogue_offset);
	}
	printf("ptch420_vm_off_test: PASS\n");
	return 0;
}
