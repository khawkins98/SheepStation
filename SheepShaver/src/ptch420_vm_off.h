// Pure byte-level matchers and mutators for the NewWorld VM-off regime's handling of
// the System's `ptch` 420 resource (the classic VM engine). Header-only and guest-free
// so every refusal path unit-tests offline (see ptch420_vm_off_test.cpp); the caller in
// rsrc_patches.cpp owns the env gates and the log lines.
//
// Offsets below are PAYLOAD-relative and come from the committed, byte-complete disasm
// docs/newworld-boot/I1151-PTCH420-VM-ENGINE-DISASM.txt (StartVM = +0x6b8c). The word
// index `gate` everywhere is the `_OSEventAvail` (A030) word, StartVM + 0x10.
//
// StartVM's startup-override gate, verbatim (payload +0x6b9c..+0x6bc2):
//   a030              _OSEventAvail into a 322-byte EventRecord buffer at -322(a6)
//   5240 7000
//   302e fecc         d0 = modifiers
//   323c 0100 c240    d1 = d0 & cmdKey
//   6716              beq.s  +0x6bc4   Command NOT held -> read the VM config record
//   7000 302e fecc
//   323c 0800 c240    d1 = d0 & optionKey
//   6608              bne.s  +0x6bc4   Command+Option -> read the VM config record
//   3e3c fd8a         move.w #-630,d7  Command alone: vmOffErr ("VM configured off")
//   6000 01d0         bra.w  +0x6d92   the shared failure/off epilogue
// and that epilogue (+0x6d92..+0x6dba) is StartVM's ONLY exit:
//   4a47 660c         tst.w d7 / bne  -> failure arm (success arm: _SetHandleSize)
//   a023              _DisposeHandle(its own ptch 420 handle)     (+0x6da6)
//   4a47 6704         tst.w d7 / beq  (skip on success)
//   31c7 0b78         move.w d7,$0B78  high word of $B78 := the OSErr   (+0x6dac)
//   4cee 1cf8 fe9e    movem restore d3-d7/a2-a4
//   4e5e 4e74 0004    unlk a6 / rtd #4
// The same -630 bail is reached from the saved Memory control panel setting
// ('vm  ' id 0 flags bit 0 clear, +0x6c14..+0x6c56) -- the "VM switched off" boot.
#ifndef PTCH420_VM_OFF_H
#define PTCH420_VM_OFF_H

#include <stddef.h>
#include <stdint.h>

namespace ptch420_vm_off {

static inline uint16_t word_at(const uint8_t *b, size_t w)
{
	return (uint16_t)((b[2 * w] << 8) | b[2 * w + 1]);
}

static inline void put_word(uint8_t *b, size_t w, uint16_t v)
{
	b[2 * w] = (uint8_t)(v >> 8);
	b[2 * w + 1] = (uint8_t)(v & 0xff);
}

// Word index of StartVM's A030 gate word, or -1. Requires BOTH the historical
// capability-gate signature (the one the #1198 stub and the legacy 8.x patches key
// on) AND StartVM's exact prologue 8 words earlier (`link a6,#-322` /
// `movem.l d3-d7/a2-a4,-(a7)`), so a signature hit inside some other routine is
// never treated as StartVM. Bounded exactly like the original stub loop.
static inline long find_startvm_gate(const uint8_t *b, size_t words)
{
	for (size_t i = 8; i + 7 < words; i++) {
		if (word_at(b, i) == 0xa030 && word_at(b, i + 1) == 0x5240 &&
		    word_at(b, i + 2) == 0x7000 && word_at(b, i + 3) == 0x302e &&
		    (word_at(b, i + 4) == 0xfecc || word_at(b, i + 4) == 0xfef6) &&
		    word_at(b, i + 5) == 0x323c && word_at(b, i + 6) == 0x0100) {
			const size_t e = i - 8;
			if (word_at(b, e) == 0x4e56 && word_at(b, e + 1) == 0xfebe &&
			    word_at(b, e + 2) == 0x48e7 && word_at(b, e + 3) == 0x1f38)
				return (long)i;
		}
	}
	return -1;
}

// The #1198 stub (unchanged bytes, moved here verbatim so both regimes share one
// matcher): overwrite StartVM from entry+4, leaving the link in place, with
//   clr.l $0B78 / nop / moveq #0,d0 / unlk a6 / rtd #4
// Post-state: $B78 == 0 and d0 == noErr, the ptch 420 handle NOT disposed.
// Returns the payload BYTE offset of StartVM's entry, or -1 when not applicable.
static inline long apply_stub(uint8_t *b, size_t words, long gate)
{
	if (gate < 8 || (size_t)gate + 7 > words)
		return -1;
	const size_t e = (size_t)gate - 8;
	put_word(b, e + 2, 0x42b8);
	put_word(b, e + 3, 0x0b78);
	put_word(b, e + 4, 0x4e71);
	put_word(b, e + 5, 0x7000);
	put_word(b, e + 6, 0x4e5e);
	put_word(b, e + 7, 0x4e74);
	put_word(b, e + 8, 0x0004);
	return (long)(e * 2);
}

struct VmOffErrRoute {
	long startvm_offset;    // payload byte offset of StartVM's entry
	long beq_offset;        // payload byte offset of the NOPed Command-clear branch
	long bne_offset;        // payload byte offset of the NOPed Option-set branch
	long epilogue_offset;   // payload byte offset of the shared epilogue (tst.w d7)
};

// The vmOffErr route: NOP ONLY the two startup-override branches (+0x6bac, +0x6bba),
// so StartVM falls into its own `move.w #-630,d7 / bra.w epilogue` -- exactly the path a
// Mac takes when the user holds Command at startup, and the same -630 exit a Mac takes
// when VM is switched off in the Memory control panel. Every other StartVM byte runs as
// authored. These are the same two words the legacy 8.5/8.6/9.0 "Disable VM" patch
// NOPs (patch 3 in CheckLoad's non-NewWorld arm).
//
// Fail-closed: every word of the gate, both branch targets, the -630 constant, the
// bra.w displacement and the epilogue it lands on must match the committed disasm, or
// NOTHING is written and false is returned. A partial match must never leave a
// half-patched StartVM.
//
// What this does NOT establish: that the guest's downstream VM-off behaviour is
// healthy on this emulator. It only guarantees StartVM exits through its own
// authentic vmOffErr epilogue; the guest's saved 'vm  ' record is left untouched.
static inline bool apply_vmofferr_route(uint8_t *b, size_t words, long gate,
                                        VmOffErrRoute *out)
{
	if (gate < 8 || (size_t)gate + 20 > words)
		return false;
	const size_t g = (size_t)gate;
	const uint16_t frame = word_at(b, g + 4);
	const bool gate_ok =
		word_at(b, g + 7) == 0xc240 && word_at(b, g + 8) == 0x6716 &&
		word_at(b, g + 9) == 0x7000 && word_at(b, g + 10) == 0x302e &&
		word_at(b, g + 11) == frame && word_at(b, g + 12) == 0x323c &&
		word_at(b, g + 13) == 0x0800 && word_at(b, g + 14) == 0xc240 &&
		word_at(b, g + 15) == 0x6608 && word_at(b, g + 16) == 0x3e3c &&
		word_at(b, g + 17) == 0xfd8a && word_at(b, g + 18) == 0x6000;
	if (!gate_ok)
		return false;
	// Both branches must land on the config-record read (gate + 20 words): beq.s at
	// g+8 targets (g+9)*2 + 0x16 = (g+20)*2; bne.s at g+15 targets (g+16)*2 + 8.
	// Those identities hold by the fixed displacements checked above.
	const int16_t disp = (int16_t)word_at(b, g + 19);
	const long epi_byte = (long)((g + 19) * 2) + disp;
	if (disp <= 0 || (epi_byte & 1) || epi_byte < 0)
		return false;
	const size_t epi = (size_t)epi_byte / 2;
	if (epi + 21 > words)
		return false;
	// +0x6d92 4a47 660c 206e 0008 202e ffd6 a024 6006 206e 0008 a023
	//         4a47 6704 31c7 0b78 4cee 1cf8 fe9e 4e5e 4e74 0004
	// (the two frame-relative displacements, ffd6 and fe9e, are not pinned).
	const bool epilogue_ok =
		word_at(b, epi) == 0x4a47 && word_at(b, epi + 1) == 0x660c &&
		word_at(b, epi + 2) == 0x206e && word_at(b, epi + 3) == 0x0008 &&
		word_at(b, epi + 4) == 0x202e &&
		word_at(b, epi + 6) == 0xa024 && word_at(b, epi + 7) == 0x6006 &&
		word_at(b, epi + 8) == 0x206e && word_at(b, epi + 9) == 0x0008 &&
		word_at(b, epi + 10) == 0xa023 && word_at(b, epi + 11) == 0x4a47 &&
		word_at(b, epi + 12) == 0x6704 && word_at(b, epi + 13) == 0x31c7 &&
		word_at(b, epi + 14) == 0x0b78 && word_at(b, epi + 15) == 0x4cee &&
		word_at(b, epi + 16) == 0x1cf8 && word_at(b, epi + 18) == 0x4e5e &&
		word_at(b, epi + 19) == 0x4e74 && word_at(b, epi + 20) == 0x0004;
	if (!epilogue_ok)
		return false;
	put_word(b, g + 8, 0x4e71);
	put_word(b, g + 15, 0x4e71);
	if (out) {
		out->startvm_offset = (long)((g - 8) * 2);
		out->beq_offset = (long)((g + 8) * 2);
		out->bne_offset = (long)((g + 15) * 2);
		out->epilogue_offset = epi_byte;
	}
	return true;
}

// #1897 HYBRID (the default regime 2026-10-03..11-28; since #3451 the default only outside
// Coherent VM-on's scope, see ns_guest_vm.h): let StartVM run as
// authored, read the disk's own saved VM setting, and only DECLINE the "start VM" outcome.
//
// StartVM reads the 'vm  ' record (+0x6bc4) and tests FLAGS bit 0 at +0x6c14..+0x6c24
// (`bne.s +0x6c5e` = disk says ON -> start VM). Everything else falls into the -630 exit
// at +0x6c56. The hybrid rewrites ONLY the first instructions of the VM-on path at
// +0x6c5e. That path is reached from nowhere else: VERIFIED by scanning every branch in the
// committed disasm, nothing outside +0x6c5e..+0x6cb0 targets inside it. The new stub:
//     487a 000c   pea    (str,pc)            ; DebugStr's argument
//     42a7        clr.l  -(a7)                ; stand-in return address (it reads a7+4)
//     EMUL_OP     OP_DEBUG_STR                ; host prints the receipt
//     508f        addq.l #8,a7
//     6000 ffec   bra.w  +0x6c56              ; StartVM's own `move.w #-630,d7` exit
//     str:        Pascal string               ; the receipt text
// So a disk that says OFF never reaches our bytes (fully authentic), and a disk that says ON
// leaves through the same vmOffErr epilogue a VM-off Mac uses, with a receipt. The
// startup-override gate (Command held) is untouched. NOT entered from the declined case:
// the flags-bit-1 path (+0x6c26..+0x6c54) that can write the record back to the disk.
//
// Fail-closed: the decision test, the -630 exit (and that its bra.w lands on the verified
// epilogue), and the first VM-on words must all match, or nothing is written.
struct HybridDecline {
	long startvm_offset;    // payload byte offset of StartVM's entry
	long decision_offset;   // the `bne.s` that takes the disk's ON setting (+0x6c24)
	long stub_offset;       // where the decline stub was written (+0x6c5e)
	long exit_offset;       // StartVM's own -630 exit the stub branches to (+0x6c56)
};

static inline bool apply_hybrid_decline(uint8_t *b, size_t words, long gate,
                                        uint16_t debugstr_emul_op, const char *receipt,
                                        HybridDecline *out)
{
	if (gate < 8 || receipt == nullptr)
		return false;
	const size_t e = (size_t)gate - 8;  // StartVM entry, word index
	size_t len = 0;
	while (receipt[len] && len < 200)
		len++;
	if (len == 0 || len >= 200)
		return false;
	const size_t str_w = e + 112;                      // +0x6c6c
	const size_t end_w = str_w + (1 + len + 1) / 2;    // Pascal string, word-rounded
	if (end_w > e + 146 || end_w > words)              // stay inside the verified range
		return false;
	// +0x6c14 7000 302c 0002 7201 c240 7000 3001 4a80 6638
	const bool decision_ok =
		word_at(b, e + 68) == 0x7000 && word_at(b, e + 69) == 0x302c &&
		word_at(b, e + 70) == 0x0002 && word_at(b, e + 71) == 0x7201 &&
		word_at(b, e + 72) == 0xc240 && word_at(b, e + 73) == 0x7000 &&
		word_at(b, e + 74) == 0x3001 && word_at(b, e + 75) == 0x4a80 &&
		word_at(b, e + 76) == 0x6638;
	// +0x6c56 3e3c fd8a 6000 <disp to the epilogue>
	const bool exit_ok =
		word_at(b, e + 101) == 0x3e3c && word_at(b, e + 102) == 0xfd8a &&
		word_at(b, e + 103) == 0x6000;
	// +0x6c5e 486e .... 486e .... 4eba 0154  (frame displacements not pinned)
	const bool on_path_ok =
		word_at(b, e + 105) == 0x486e && word_at(b, e + 107) == 0x486e &&
		word_at(b, e + 109) == 0x4eba && word_at(b, e + 110) == 0x0154;
	if (!decision_ok || !exit_ok || !on_path_ok)
		return false;
	// The -630 exit must land on the same epilogue the vmOffErr route verifies.
	const int16_t disp = (int16_t)word_at(b, e + 104);
	const long epi_byte = (long)((e + 104) * 2) + disp;
	if (disp <= 0 || (epi_byte & 1) || (size_t)epi_byte / 2 + 21 > words ||
	    word_at(b, (size_t)epi_byte / 2) != 0x4a47 ||
	    word_at(b, (size_t)epi_byte / 2 + 13) != 0x31c7 ||
	    word_at(b, (size_t)epi_byte / 2 + 14) != 0x0b78)
		return false;
	put_word(b, e + 105, 0x487a);
	put_word(b, e + 106, 0x000c);               // str - (address of this extension word)
	put_word(b, e + 107, 0x42a7);
	put_word(b, e + 108, debugstr_emul_op);
	put_word(b, e + 109, 0x508f);
	put_word(b, e + 110, 0x6000);
	put_word(b, e + 111, 0xffec);               // +0x6c56 - (address of this extension word)
	uint8_t *s = b + str_w * 2;
	s[0] = (uint8_t)len;
	for (size_t i = 0; i < len; i++)
		s[1 + i] = (uint8_t)receipt[i];
	if ((1 + len) & 1)
		s[1 + len] = 0;
	if (out) {
		out->startvm_offset = (long)(e * 2);
		out->decision_offset = (long)((e + 76) * 2);
		out->stub_offset = (long)((e + 105) * 2);
		out->exit_offset = (long)((e + 101) * 2);
	}
	return true;
}

// The receipt the decline stub prints when the disk asked for VM (OP_DEBUG_STR, see
// emul_op.cpp: a "[VM-STATE]" string always goes to stderr). <= 66 chars to fit the verified range (apply_hybrid_decline refuses longer).
static constexpr const char *kHybridDeclineReceipt =
	"[VM-STATE] decision=declined disk-asked-for-VM (#1897)";

// #1897: the three NewWorld Virtual Memory states, named so every boot says which one it ran.
//
// WHY this exists: "VM off" has meant two different things on this project, and mixing them
// up cost weeks more than once (#1198, PR #1206, #1897, #2096, #2058). A real Mac with VM
// switched off still calls StartVM, and leaves it through StartVM's own vmOffErr (-630) exit,
// with $B78 = 0xFD8Axxxx. Our default stub instead writes $B78 = 0. Boot3 tests the SIGN of
// $B78, so it reads 0 as "VM is up". On a System that wants VM (saved setting on, or no saved
// record, where the guest default is on), it then boots like a Mac whose VM FAILED: two
// startup alerts, extensions disabled. That state must never again pass as "VM off".
enum class VmState {
	kForcedZero,        // #1198 stub: $B78 = 0, noErr. The failed-VM look. Opt-in NS_M18_VM_FORCED_ZERO=1.
	kSwitchedOff,       // NS_M18_VM_OFF_VMOFFERR=1: StartVM's own vmOffErr exit, forced (Command-held).
	kHybrid,            // Default OUTSIDE Coherent VM-on's scope, or NS_M18_GUEST_VM_OFF=<not 0>:
	                    // disk's saved setting decides; an ON request is declined (vmOffErr).
	kGuestControlled,   // Default INSIDE Coherent VM-on's scope (#3451: NewWorld, exact v02.28,
	                    // Coherent, 128/256/512 MiB), or NS_M18_GUEST_VM_OFF=0: StartVM
	                    // unmodified; the guest's setting decides. Policy: ns_guest_vm.h.
	kUnpatched,         // VM-off regime asked for, but StartVM was not found: nothing patched.
};

inline const char *vm_state_name(VmState s)
{
	switch (s) {
	case VmState::kForcedZero:       return "forced-zero";
	case VmState::kSwitchedOff:      return "switched-off";
	case VmState::kHybrid:           return "hybrid";
	case VmState::kGuestControlled:  return "guest-controlled";
	case VmState::kUnpatched:        return "unpatched";
	}
	return "unknown";
}

// The loud block printed whenever a boot runs the forced-zero state. Every line carries the
// [VM-STATE] prefix so a grep for the receipt also finds the warning. Keep the claims to what
// is measured: the alerts and extension loss are established for Systems that want VM. The
// authentic route's crash is medium-specific: it passes on the Photoshop disk with the #1882
// split, and crashes before [SYSV] on the imported 9.2.2 medium (2026-10-03).
inline const char *const *forced_zero_warning_lines()
{
	static const char *const lines[] = {
		"[VM-STATE] ************************************************************************",
		"[VM-STATE] WARNING: Virtual Memory is FORCED TO ZERO, which is NOT the same as VM switched off.",
		"[VM-STATE]   StartVM was replaced by the #1198 stub (PR #1206): it writes $B78 = 0.",
		"[VM-STATE]   Boot3 reads $B78 = 0 as \"VM is up\". A System that wants VM then boots like",
		"[VM-STATE]   a Mac whose VM FAILED: \"not enough Virtual Memory\" and \"not enough memory to",
		"[VM-STATE]   load all of your extensions\" alerts, extensions disabled (seen: File Exchange",
		"[VM-STATE]   missing). A real Mac with VM switched off has $B78 = 0xFD8Axxxx (vmOffErr).",
		"[VM-STATE]   This is a diagnostic opt-in (NS_M18_VM_FORCED_ZERO=1); the VM-off default is the hybrid,",
		"[VM-STATE]   which exits StartVM authentically. Do not report this boot as \"VM off\".",
		"[VM-STATE]   History and the three states: #1897, docs/newworld-boot/I1897-VM-OFF-VMOFFERR.md",
		"[VM-STATE] ************************************************************************",
		nullptr,
	};
	return lines;
}

}  // namespace ptch420_vm_off

#endif  // PTCH420_VM_OFF_H
