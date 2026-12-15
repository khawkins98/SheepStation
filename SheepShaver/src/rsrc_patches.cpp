/*
 *  rsrc_patches.cpp - Resource patches
 *
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#include <vector>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <time.h>

#include "sysdeps.h"
#include "ns_lodr_value_journal.h"
#include "rsrc_patches.h"
extern "C" volatile uint32_t ns_xlate_armed;   /* #1621 S3 (ppc-execute.cpp) */
#include "cpu_emulation.h"
#include "emul_op.h"
#include "xlowmem.h"
#include "macos_util.h"
#include "rom_patches.h"
#include "main.h"
#include "ns_bootstack_resource_contract.h"
#include "audio.h"
#include "audio_defs.h"
#include "audio_dispatch_locator.h"
#include "thunks.h"
#include "machine_profile.h"
#include "vm_guest_buffer.h"	// #1691/#1695: guest-supplied buffer pointers
#include "hle_guest_span.h"	// #2017: unbudgeted per-site REPORT counts
#include "ptch420_vm_off.h"	// #1897: StartVM matchers for the VM-off regime
#include "ns_guest_vm.h"	// #3451: the published guest VM policy (StartVM reads it)
#include "rsrc_thng_patch.h"	// #1897: 'thng' sifter patch on host bytes

extern "C" void ns_m18_memsize_legacy_c5_rebase(void);

#define DEBUG 0
#include "debug.h"


// Sound input driver
static const uint8 sound_input_driver[] = {	// .AppleSoundInput driver header
	// Driver header
	0x4d, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x24,			// Open() offset
	0x00, 0x28,			// Prime() offset
	0x00, 0x2c,			// Control() offset
	0x00, 0x38,			// Status() offset
	0x00, 0x5e,			// Close() offset
	0x10, 0x2e, 0x41, 0x70, 0x70, 0x6c, 0x65, 0x53, 0x6f, 0x75, 0x6e, 0x64, 0x49, 0x6e, 0x70, 0x75, 0x74, 0x00,	// ".AppleSoundInput"

	// Open()
	M68K_EMUL_OP_SOUNDIN_OPEN >> 8, M68K_EMUL_OP_SOUNDIN_OPEN & 0xff,
	0x4e, 0x75,							//	rts

	// Prime()
	M68K_EMUL_OP_SOUNDIN_PRIME >> 8, M68K_EMUL_OP_SOUNDIN_PRIME & 0xff,
	0x60, 0x0e,							//	bra		IOReturn

	// Control()
	M68K_EMUL_OP_SOUNDIN_CONTROL >> 8, M68K_EMUL_OP_SOUNDIN_CONTROL & 0xff,
	0x0c, 0x68, 0x00, 0x01, 0x00, 0x1a,	//	cmp.w	#1,$1a(a0)
	0x66, 0x04,							//	bne		IOReturn
	0x4e, 0x75,							//	rts

	// Status()
	M68K_EMUL_OP_SOUNDIN_STATUS >> 8, M68K_EMUL_OP_SOUNDIN_STATUS & 0xff,

	// IOReturn
	0x32, 0x28, 0x00, 0x06,				//  move.w	6(a0),d1
	0x08, 0x01, 0x00, 0x09,				//  btst		#9,d1
	0x67, 0x0c,							//  beq		1
	0x4a, 0x40,							//  tst.w	d0
	0x6f, 0x02,							//  ble		2
	0x42, 0x40,							//  clr.w	d0
	0x31, 0x40, 0x00, 0x10,				//2 move.w	d0,$10(a0)
	0x4e, 0x75,							//  rts
	0x4a, 0x40,							//1 tst.w	d0
	0x6f, 0x04,							//  ble		3
	0x42, 0x40,							//  clr.w	d0
	0x4e, 0x75,							//  rts
	0x2f, 0x38, 0x08, 0xfc,				//3 move.l	$8fc,-(sp)
	0x4e, 0x75,							//  rts

	// Close()
	M68K_EMUL_OP_SOUNDIN_CLOSE >> 8, M68K_EMUL_OP_SOUNDIN_CLOSE & 0xff,
	0x4e, 0x75,							//	rts
};
const void *ns_sound_input_driver_bytes(uint32_t *out_size)
{
	if (out_size)
		*out_size = static_cast<uint32_t>(sizeof(sound_input_driver));
	return sound_input_driver;
}


/*
 *  Search resource for byte string, return offset (or 0)
 */

static uint32 find_rsrc_data(const uint8 *rsrc, uint32 max, const uint8 *search, uint32 search_len, uint32 ofs = 0)
{
	/* The caller owns only max bytes. Check before subtracting: a short
	 * resource must not wrap the unsigned bound and scan adjacent heap data.
	 * Include the last complete pattern; skipping it can omit a valid resource
	 * compatibility patch. Empty patterns are not resource recognizers. This
	 * bounds the search only, not its callers' patch writes or split-view
	 * pointers; offset zero retains the existing ambiguous sentinel contract. */
	if (search_len == 0 || search_len > max)
		return 0;
	while (ofs <= max - search_len) {
		if (!memcmp(rsrc + ofs, search, search_len))
			return ofs;
		ofs++;
	}
	return 0;
}


/*
 *  Resource patches via vCheckLoad
 */

// CheckLoad owns exactly header_size bytes beginning at resource_start. A
// recognizer near the tail must not borrow bytes from the next heap block, and
// a multiword patch must prove its complete write footprint before changing
// anything. This bounds host access only; it does not make a pattern match a
// supported resource version.
static bool rsrc_word_span(const uint16 *start, uint32 byte_size,
	const uint16 *at, int first_word, uint32 word_count)
{
	const uintptr_t begin = (uintptr_t)start;
	const uintptr_t cursor = (uintptr_t)at;
	if (cursor < begin || cursor - begin > byte_size)
		return false;
	uintptr_t offset = cursor - begin;
	if (offset & 1)
		return false;
	if (first_word < 0) {
		const uint64_t back_words = (uint64_t)(-(int64_t)first_word);
		if (back_words > offset / sizeof(uint16))
			return false;
		offset -= (uintptr_t)back_words * sizeof(uint16);
	} else {
		const uint64_t forward_words = (uint64_t)first_word;
		if (forward_words > (byte_size - offset) / sizeof(uint16))
			return false;
		offset += (uintptr_t)forward_words * sizeof(uint16);
	}
	return word_count <= (byte_size - offset) / sizeof(uint16);
}

// 680x0 code pattern matching helpers. PM short-circuits before dereference;
// PS preflights the inclusive mutation span for patches wider than a match.
#define PM(N, V) (rsrc_word_span(resource_start, header_size, p, (N), 1) && p[N] == htons(V))
#define PS(F, L) rsrc_word_span(resource_start, header_size, p, (F), (L) - (F) + 1)

/* #1151 ptch-420 handle-size watch (default-OFF); definition + rationale below. */
static void ns_ptch420_size_watch_arm_from_master(uint32 master);

/* #1897: name the boot's Virtual Memory state once, at the ptch 420 load that decides it.
 * The forced-zero state also prints the loud warning from ptch420_vm_off.h, because it looks
 * like "VM off" and is not: it is the failed-VM state with extensions disabled. Said in plain
 * terms, this line is how a reader of any boot log can tell which of the three states ran
 * without decoding $B78. It reports the route taken, not the guest's eventual VM outcome. */
#include "vm_hybrid_install.h"
#include "checkload_xlate_staging.h"
bool NsVMHybridShortDeferRequested()
{
 // The engine environment is fixed for its lifetime. Share this cached strict
 // opt-in with thunk construction; no getenv belongs in per-resource hooks.
 static const bool enabled=[] {
  const char *e=getenv("NS_DM_END_DEFER_TICKS");
  return e && !strcmp(e,"60");
 }();return enabled;
}
static NSVMHybridInstall ns_vm_hybrid_install;
static CheckLoadXlateStage s_cl_stage;
// One CPU thread owns these host records. Keep the actual guest frame and CPU
// identity: matching type/id alone cannot distinguish nested resource calls.
// Overflow or unexpected order disables authority until reset, never CheckLoad.
struct NSVMHybridThunkFrame { int16 id;uint32 frame;uintptr_t owner;uint64_t attempt,serial; };
static NSVMHybridThunkFrame ns_vm_hybrid_thunks[16];
// Every frame gets its own serial, including unrelated ID loads with cookie0.
// Do not reset it: a guest reset can reuse the exact old CPU/frame/id tuple.
static uint64_t ns_vm_hybrid_thunk_serial=0;
static unsigned ns_vm_hybrid_thunk_depth=0;
static bool ns_vm_hybrid_thunk_poisoned=false;
static void ns_vm_hybrid_receipt(const char *stage,int16 id,uint64_t cookie,
 unsigned before,uint64_t before_token)
{
 // Bounded state transitions only: distinguish a successful byte patch from
 // permission being minted, and retain the first conservative refusal cause.
 fprintf(stderr,"[VM-HYBRID-INSTALL] stage=%s id_or_index=%d cookie=%llu before_state=%u before_token=%llu state=%u pending=%llu token=%llu\n",
  stage,id,(unsigned long long)cookie,before,(unsigned long long)before_token,
  ns_vm_hybrid_install.state(),(unsigned long long)ns_vm_hybrid_install.pending(),
  (unsigned long long)ns_vm_hybrid_install.token());
}
uint64_t NsVMHybridLoadBegin(uint32 type,int16 id)
{
 if(type!=FOURCC('p','t','c','h') || (id!=420 && id!=-1)) return 0;
 const unsigned before=ns_vm_hybrid_install.state();
 const uint64_t token=ns_vm_hybrid_install.token();
 uint64_t cookie=0;
 if(id==-1) ns_vm_hybrid_install.unknown();
 else cookie=ns_vm_hybrid_install.begin();
 if(cookie || (!(before&2) && (ns_vm_hybrid_install.state()&2)))
  ns_vm_hybrid_receipt(id==-1?"indexed":"begin",id,cookie,before,token);
 return cookie;
}
void NsVMHybridLoadUnknown(uint32 type,const char *why,int16 id)
{
 if(type!=FOURCC('p','t','c','h')) return;
 const unsigned before=ns_vm_hybrid_install.state();
 const uint64_t token=ns_vm_hybrid_install.token();
 ns_vm_hybrid_install.unknown();
 if(!(before&2)) ns_vm_hybrid_receipt(why,id,0,before,token);
}
void NsVMHybridLoadAbandon(uint64_t attempt)
{
 const unsigned before=ns_vm_hybrid_install.state();
 const uint64_t token=ns_vm_hybrid_install.token();
 ns_vm_hybrid_install.abandon(attempt);
 if(!(before&2) && (ns_vm_hybrid_install.state()&2))
  ns_vm_hybrid_receipt("abandoned",420,attempt,before,token);
}
void NsVMHybridInstallReset()
{
 const unsigned before=ns_vm_hybrid_install.state();
 const uint64_t token=ns_vm_hybrid_install.token();
 ns_vm_hybrid_install.reset();
 s_cl_stage.reset();
 ns_vm_hybrid_thunk_depth=0;
 ns_vm_hybrid_thunk_poisoned=false;
 ns_vm_hybrid_receipt("reset",0,0,before,token);
}
uint64_t NsVMHybridInstallToken()
{
 // Never expose a provisional installation while its Resource Manager call
 // or post-load patching is still in progress.
 return ns_vm_hybrid_thunk_depth || ns_vm_hybrid_thunk_poisoned ||
  ns_vm_hybrid_thunk_serial==std::numeric_limits<uint64_t>::max()?0:ns_vm_hybrid_install.token();
}

void NsVMHybridThunkBefore(uint32 type,int16 id,uint32 frame,uintptr_t owner,bool indexed)
{
 if(type!=FOURCC('p','t','c','h')) return;
 if(ns_vm_hybrid_thunk_poisoned) return;
 if(!owner || !frame || (frame&3) || ns_vm_hybrid_thunk_depth>=16 ||
    ns_vm_hybrid_thunk_serial==std::numeric_limits<uint64_t>::max()) {
  NsVMHybridLoadUnknown(type,"thunk-frame-or-overflow",id);
  ns_vm_hybrid_thunk_depth=0;ns_vm_hybrid_thunk_poisoned=true;return;
 }
 uint64_t attempt=0;
 if(indexed) NsVMHybridLoadUnknown(type,"indexed-thunk",id);
 else attempt=NsVMHybridLoadBegin(type,id);
 NSVMHybridThunkFrame entry={id,frame,owner,attempt,++ns_vm_hybrid_thunk_serial};
 ns_vm_hybrid_thunks[ns_vm_hybrid_thunk_depth++]=entry;
}

void NsVMHybridThunkAfter(uint32 type,int16 id,uint32 handle,uint32 frame,uintptr_t owner)
{
 const bool ptch=type==FOURCC('p','t','c','h');
 if(!ptch) {
  // Unrelated callbacks may nest without a tracked entry. The SAME frame
  // returning a different type is instead a corrupted/unpaired observation.
  if(ns_vm_hybrid_thunk_depth && ns_vm_hybrid_thunks[ns_vm_hybrid_thunk_depth-1].frame==frame &&
     ns_vm_hybrid_thunks[ns_vm_hybrid_thunk_depth-1].owner==owner) {
   NsVMHybridLoadUnknown(FOURCC('p','t','c','h'),"thunk-type-mismatch",id);
   ns_vm_hybrid_thunk_depth=0;ns_vm_hybrid_thunk_poisoned=true;
  }
  check_load_invoc_with_vm_attempt(type,id,handle,0);return;
 }
 if(ns_vm_hybrid_thunk_poisoned || !ns_vm_hybrid_thunk_depth) {
  NsVMHybridLoadUnknown(type,"unpaired-thunk",id);
  ns_vm_hybrid_thunk_depth=0;ns_vm_hybrid_thunk_poisoned=true;
  check_load_invoc_with_vm_attempt(type,id,handle,0);return;
 }
 const unsigned depth=ns_vm_hybrid_thunk_depth;
 const NSVMHybridThunkFrame entry=ns_vm_hybrid_thunks[depth-1];
 if(entry.id!=id || entry.frame!=frame || entry.owner!=owner) {
  NsVMHybridLoadUnknown(type,"thunk-identity-mismatch",id);
  ns_vm_hybrid_thunk_depth=0;ns_vm_hybrid_thunk_poisoned=true;
  check_load_invoc_with_vm_attempt(type,id,handle,0);return;
 }
 // Keep this frame in progress until ordinary patching returns. No token is
 // published through the getter during a nested callback inside CheckLoad.
 check_load_invoc_with_vm_attempt(type,id,handle,entry.attempt);
 if(ns_vm_hybrid_thunk_depth==depth && !ns_vm_hybrid_thunk_poisoned &&
    ns_vm_hybrid_thunks[depth-1].id==id && ns_vm_hybrid_thunks[depth-1].frame==frame &&
    ns_vm_hybrid_thunks[depth-1].owner==owner && ns_vm_hybrid_thunks[depth-1].attempt==entry.attempt &&
    ns_vm_hybrid_thunks[depth-1].serial==entry.serial)
  --ns_vm_hybrid_thunk_depth;
 else {
  NsVMHybridLoadUnknown(type,"thunk-reset-or-reentry",id);
  ns_vm_hybrid_thunk_depth=0;ns_vm_hybrid_thunk_poisoned=true;
 }
}

static void ns_vm_state_report(ptch420_vm_off::VmState state, const char *source)
{
	fprintf(stderr, "[VM-STATE] state=%s source=%s (#1897)\n",
	        ptch420_vm_off::vm_state_name(state), source);
	if (state == ptch420_vm_off::VmState::kForcedZero)
		for (const char *const *l = ptch420_vm_off::forced_zero_warning_lines(); *l; ++l)
			fprintf(stderr, "%s\n", *l);
}


/* #3451: the StartVM regime reads the policy ns_architecture_finalize() published, never the
 * env var, so it cannot disagree with [ARCHITECTURE], the Stage 6 auto-arm or the WP4 guards.
 * Unresolved (no finalize ran, e.g. a harness that drives CheckLoad directly) falls back to
 * the explicit-only rule the emulator used before the scoped default existed: VM on only for
 * an NS_M18_GUEST_VM_OFF value starting with '0'. Not established: that such a launch is in
 * Coherent VM-on's scope; it is a fail-safe for an unexpected order, not a supported path. */
static bool ns_vm_policy_guest_controlled(const char **source)
{
	if (ns_guest_vm_resolved()) {
		*source = ns_guest_vm_published_source;
		return ns_guest_vm_on();
	}
	const char *e = getenv("NS_M18_GUEST_VM_OFF");
	*source = "unresolved (no published policy; explicit NS_M18_GUEST_VM_OFF only)";
	return ns_architecture_vm_on_requested(e);
}

static void ns_vm_hybrid_publish_installed(int16 id, uint64_t vm_attempt)
{
	checkload_publish_hybrid_install(
		ns_vm_hybrid_install, id, vm_attempt,
		[](int16_t rid, uint64_t cookie, unsigned before, uint64_t before_token) {
			ns_vm_hybrid_receipt("hybrid-patched", rid, cookie, before, before_token);
			/* Source names why the hybrid ran: "default(out-of-scope: <why>)" or the
			 * explicit "NS_M18_GUEST_VM_OFF=<value>". Parsers key on `state=hybrid`. */
			const char *src = NULL;
			(void)ns_vm_policy_guest_controlled(&src);
			char why[160];
			snprintf(why, sizeof why, "%s (disk setting decides; ON is declined)", src);
			ns_vm_state_report(ptch420_vm_off::VmState::kHybrid, why);
		});
}

/* #1621 S3 review gap 3 / #2847 B-prime (NS_M18_XLATE armed only): CheckLoad staging for a
 * resource whose pages the guest maps to non-adjacent frames.  WHY (technical): CheckLoad scans
 * and patches `size` bytes through ONE host pointer; under XLATE that pointer is the first page's
 * frame, so a resource crossing a piece boundary (E1 dev run 5: 130,800 bytes at 00bf7f80,
 * across the +0x4000 / +0x25c000 edge at 00bfc000) would be read and patched partly on another
 * page's frame -- the resolver fail-stops instead.  Here the payload is copied to a host buffer
 * (vm_memcpy splits per page), patched there, and written back by ns_check_load_stage_commit()
 * right after CheckLoad.  Plain terms: patch a copy, then put it back where the Mac sees it.
 * ns_cl_host2mac() maps a pointer into the copy back to the resource's LOGICAL address.
 * #2938: ptch-420 hybrid installation publication is deferred until commit succeeds, and ROM
 * classification evaluates the staged guest span rather than the host staging vector pointer.
 * Deliberate limit: one staged resource at a time (CheckLoad does not nest). */
extern "C" volatile uint32_t ns_xlate_hle_scope;
extern "C" bool ns_xlate_hle_span_discontiguous(uint32_t addr, uint32_t len);
static unsigned s_cl_stage_receipts = 0;
static uint32 ns_cl_host2mac(uint8 *ptr)
{
	uint32 ea = 0;
	if (s_cl_stage.host_to_guest_ea(ptr, &ea))
		return ea;
	return Host2MacAddr(ptr);
}
static uint8 *ns_check_load_stage(uint32 type, uint32 ea, uint32 size)
{
	if (!ns_xlate_armed || !ns_xlate_hle_scope || size < 2 ||
	    !ns_xlate_hle_span_discontiguous(ea, size))
		return NULL;
	uint8 *staged = s_cl_stage.begin_stage(
		ea, size, ROMBase, ROM_SIZE, /*refuse_rom=*/true,
		[](uint8_t *dst, uint32_t guest_ea, uint32_t sz) -> bool {
			Mac2Host_memcpy(dst, guest_ea, sz);
			return true;
		},
		NsVMHybridLoadAbandon);
	if (staged == NULL)
		return NULL;
	if (s_cl_stage_receipts++ < 8)
		fprintf(stderr, "[XLATE] CHECKLOAD-STAGED #%u type=%c%c%c%c ea=%08x size=%u -- resource spans "
		        "non-adjacent frames; patched through a copy\n", s_cl_stage_receipts,
		        (char)(type >> 24), (char)(type >> 16), (char)(type >> 8), (char)type, ea, size);
	return staged;
}
void ns_check_load_stage_commit(void)
{
	if (!s_cl_stage.commit(
		[](uint32_t ea, const uint8_t *src, uint32_t sz) -> bool {
			if (!ns_xlate_armed || !ns_xlate_hle_scope)
				return false;
			Host2Mac_memcpy(ea, src, sz);
			return true;
		},
		ns_vm_hybrid_publish_installed,
		NsVMHybridLoadAbandon)) {
		fprintf(stderr, "[XLATE] CHECKLOAD-STAGE-COMMIT-REFUSED -- staged copy-back refused; "
		        "deferred hybrid install rolled back\n");
	}
}

void CheckLoad(uint32 type, int16 id, uint16 *p, uint32 size, uint32 declared_size,
	uint32 resource_ea, uint32 handle_ea, uint64_t vm_attempt)
{
 // Unpaired direct entry has no proven pre-load scope and must not preserve
 // authority from an earlier installation. Existing resource patching is intact.
 if(type==FOURCC('p','t','c','h') && id==420 && !vm_attempt)
  NsVMHybridLoadUnknown(type,"direct-checkload",id);
	uint16 *p16;
	uint32 base;
	uint16 *resource_start = p;
	const uint32 header_size = size;
	D(bug("vCheckLoad %c%c%c%c (%08x) ID %d, data %p, size %d\n", type >> 24, (type >> 16) & 0xff, (type >> 8) & 0xff, type & 0xff, type, id, p, size));

	/* #1151 GUEST-VM-OFF scaffold (default-OFF diagnostic + intercept).
	 * The classic ptch-420 VM-disable NOPs break NewWorld on v02.28 (they route
	 * StartVM to its own -630 vmOffErr exit, 0xfd8a in $B78's high word -- the
	 * genuine "VM configured off" result a real VM-off Mac has, not a forced or
	 * fatal error; #1897); this hook instead targets the *authentic* VM activation config the
	 * loaded 9.2.1 System reads at 68k PC ~0x2d1b0a via _GetResource('vmuf',0).
	 * Phase-1 (this build): observe whether 'vmuf' flows through vCheckLoad and
	 * dump its bytes so we can name the enable field before neutralizing it.
	 * NOTE: this reads the same NS_M18_GUEST_VM_OFF env var as the StartVM regime
	 * further below, but intentionally keeps its OWN default (dump off when unset) and
	 * does NOT read the #3451 published policy --
	 * this block is a diagnostic byte-dump only, with no guest-visible effect,
	 * so it did not need the #1198 default flip. The two are independent gates
	 * sharing a name; do not assume setting one implies the other. */
	{
		static int s_vmoff = -1;
		if (s_vmoff < 0) {
			const char *e = getenv("NS_M18_GUEST_VM_OFF");
			s_vmoff = (e && *e && *e != '0') ? 1 : 0;
		}
		if (s_vmoff) {
			const uint32 T_vmuf = FOURCC('v','m','u','f');
			const uint32 T_vmui = FOURCC('v','m','u','i');
			if (type == T_vmuf || type == T_vmui) {
				fprintf(stderr, "[VM-OFF] resource %c%c%c%c id=%d size=%u p=%p bytes:",
				        (char)(type>>24),(char)(type>>16),(char)(type>>8),(char)type,
				        id, size, (void*)p);
				const uint8 *b = (const uint8 *)p;
				uint32 n = size < 64 ? size : 64;
				for (uint32 i = 0; i < n; i++) fprintf(stderr, " %02x", b[i]);
				fprintf(stderr, "\n");
			}
		}
	}

	// Don't modify resources in ROM (#2938: when staged, evaluate guest ROM
	// identity rather than the temporary host staging buffer pointer).
	if (s_cl_stage.payload_in_rom(p, size, resource_ea, resource_ea != 0,
	                              ROMBase, ROMBaseHost, ROM_SIZE))
		return;

	if (type == FOURCC('b','o','o','t') && id == 3) {
		D(bug("boot 3 found\n"));
		size >>= 1;
		while (size--) {
			if (PM(0,0x51c9) && PM(2,0x2e49)) {
				// Set boot stack pointer (7.5.2, 7.5.3, 7.5.5, 7.6, 7.6.1, 8.0, 8.1, 8.5, 8.6, 9.0)
				NsBootStackResourceWriter(type, id,
					ns_cl_host2mac((uint8 *)&p[2]), resource_ea, handle_ea,
					(uint32)((uint8 *)&p[2] - (uint8 *)resource_start), header_size,
					ntohs(p[0]), ntohs(p[1]), ntohs(p[2]));
				p[2] = htons(M68K_EMUL_OP_FIX_BOOTSTACK);
				D(bug(" patch 1 applied\n"));
			} else if (PS(0,7) && PM(0,0x4267) && PM(1,0x3f01) && PM(2,0x3f2a) && PM(3,0x0006) && PM(4,0x6100)) {
				// Check when ntrb 17 is installed (for native Resource Manager patch) (7.5.3, 7.5.5)
				p[7] = htons(M68K_EMUL_OP_NTRB_17_PATCH3);
				D(bug(" patch 2 applied\n"));
			} else if (PS(0,7) && PM(0,0x3f2a) && PM(1,0x0006) && PM(2,0x3f2a) && PM(3,0x0002) && PM(4,0x6100)) {
				// Check when ntrb 17 is installed (for native Resource Manager patch) (7.6, 7.6.1, 8.0, 8.1)
				p[7] = htons(M68K_EMUL_OP_NTRB_17_PATCH);
				D(bug(" patch 3 applied\n"));
			} else if (PM(0,0x3f2a) && PM(1,0x0006) && PM(2,0x3f2a) && PM(3,0x0002) && PM(4,0x61ff) && PM(8,0x245f)) {
				// Check when ntrb 17 is installed (for native Resource Manager patch) (8.5, 8.6)
				p[8] = htons(M68K_EMUL_OP_NTRB_17_PATCH);
				D(bug(" patch 4 applied\n"));
			} else if (PS(0,8) && PM(0,0x3f2a) && PM(1,0x0006) && PM(2,0x3f2a) && PM(3,0x0002) && PM(4,0x61ff) && PM(7,0x301f)) {
				// Check when ntrb 17 is installed (for native Resource Manager patch) (9.0)
				p[7] = htons(M68K_EMUL_OP_NTRB_17_PATCH4);
				p[8] = htons(ntohs(p[8]) & 0xf0ff); // bra
				D(bug(" patch 5 applied\n"));
			} else if (PM(0,0x0c39) && PM(1,0x0001) && PM(2,0xf800) && PM(3,0x0008) && PM(4,0x6f00)) {
				// Don't read from 0xf8000008 (8.5 with Zanzibar ROM, 8.6, 9.0)
				p[0] = htons(M68K_NOP);
				p[1] = htons(M68K_NOP);
				p[2] = htons(M68K_NOP);
				p[3] = htons(M68K_NOP);
				p[4] = htons(0x6000);	// bra
				D(bug(" patch 6 applied\n"));
			} else if (PM(0,0x2f3c) && PM(1,0x6b72) && PM(2,0x6e6c) && PM(3,0x4267) && PM(4,0xa9a0) && PM(5,0x265f) && PM(6,0x200b) && PM(7,0x6700)) {
				// Don't replace nanokernel ("krnl" resource) (8.6, 9.0).
				// On the NewWorld profile (Operation NewSheep 9.2.x), ALLOW the disk
				// replacement NanoKernel ("krnl" 0) to load — it is the CGRP producer
				// (docs/archive/2026-06/planning/newsheep/FINDINGS-s4-im-init-cgrp.md). Paravirtual
				// (8.6/9.0) keeps the suppression → byte-identical (gated by profile).
				if (!MachineProfileIsNewWorld()) {
					p[0] = htons(M68K_NOP);
					p[1] = htons(M68K_NOP);
					p[2] = htons(M68K_NOP);
					p[3] = htons(M68K_NOP);
					p[4] = htons(M68K_NOP);
					p[7] = htons(0x6000);	// bra
					D(bug(" patch 7 applied\n"));
				} else {
					D(bug(" patch 7 SKIPPED (NewWorld: allow krnl 0 replacement NK to load)\n"));
				}
			} else if (PM(0,0xa8fe) && PM(1,0x3038) && PM(2,0x017a) && PM(3,0x0c40) && PM(4,0x8805) && PM(5,0x6710)) {
				// No SCSI (calls via 0x205c jump vector which is not initialized in NewWorld ROM 1.6) (8.6)
				if (ROMType == ROMTYPE_NEWWORLD) {
					p[5] = htons(0x6010);	// bra
					D(bug(" patch 8 applied\n"));
				}
			} else if (PM(0,0x2f3c) && PM(1,0x7665) && PM(2,0x7273) && PM(3,0x3f3c) && PM(4,0x0001) && PM(10,0x2041) && PM(11,0x2248) && PM(12,0x2050) && PM(20,0x7066) && PM(21,0xa9c9)) {
				// Check when vers 1 is installed (for safe abort if MacOS < 8.1 is used with a NewWorld ROM)
				p[10] = htons(M68K_EMUL_OP_CHECK_SYSV);
				p[11] = htons(0x4a81);	// tst.l	d1
				p[12] = htons(0x670e);	// beq.s	<SysError #dsOldSystem>
				D(bug(" patch 9 applied\n"));
			}
			p++;
		}

	} else if (type == FOURCC('g','n','l','d') && id == 0) {
		D(bug("gnld 0 found\n"));

		// Patch native Resource Manager after ntrbs are installed (7.5.2)
		static const uint8 dat[] = {0x4e, 0xba, 0x00, 0x9e, 0x3e, 0x00, 0x50, 0x4f, 0x67, 0x04};
		base = find_rsrc_data((uint8 *)p, size, dat, sizeof(dat));
		if (base) {
			p16 = (uint16 *)((uintptr)p + base + 6);
			*p16 = htons(M68K_EMUL_OP_NTRB_17_PATCH2);
			D(bug(" patch 1 applied\n"));
		}

	} else if (type == FOURCC('p','t','c','h') && id == 156) {
		D(bug("ptch 156 found\n"));
		size >>= 1;
		while (size--) {
			if (PM(0,0x4e56) && PM(1,0xfffa) && PM(2,0x48e7) && PM(3,0x1f18) && PM(4,0x7800) && PM(5,0x267c) && PM(6,0x6900) && PM(7,0x0000)) {
				// Don't call FE0A opcode (9.0)
				p[0] = htons(0x7000);		// moveq #0,d0
				p[1] = htons(M68K_RTS);
				D(bug(" patch 1 applied\n"));
				break;
			}
			p++;
		}

	} else if (type == FOURCC('p','t','c','h') && id == 420) {
		D(bug("ptch 420 found\n"));
		/* The legacy profiles cannot implement classic VM, so they deliberately
		 * NOP ptch 420's activation gates below. NewWorld supplies the real VM/MMU
		 * path: applying that compatibility patch changed exact v02.28's BEQ at
		 * payload +0x6bac (0x6716) to 0x4e71, which sends StartVM to its
		 * `move.w #-630,d7` exit before LockRng. Skip the complete mutation
		 * family, not just the observed word, so NewWorld executes the System
		 * resource exactly as authored.
		 * (#1897, I1897-VM-OFF-VMOFFERR.md §1: 0xfd8a is -630 = vmOffErr,
		 * StartVM's authored "VM configured off" exit, which leaves 0xFD8A in the
		 * high word of $B78 -- the value a real VM-off Mac has (QEMU oracle
		 * 0xfd8affff). It is not a forced, fake or fatal error. What breaks after
		 * it on this emulator is downstream (#1882), not the code itself. The
		 * NewWorld VM-off regime can opt into that exact exit with
		 * NS_M18_VM_OFF_VMOFFERR below.) */
		/* #1151: arm the handle-size watch HERE, not only in check_load_invoc.
		 * MEASURED 2026-09-03: on a HEAVY/NewWorld v02.27 park boot the ptch 420
		 * load arrives through the 68k `vCheckLoad` EMUL_OP (emul_op.cpp
		 * OP_CHECKLOAD), NOT through check_load_invoc, so arming only there
		 * produced a silent zero -- the payload dump fired and the watch never
		 * did.  CheckLoad is handed the master-pointer TARGET, so recover the
		 * handle from the relocatable block header (masterAddr-4) and verify it
		 * round-trips before trusting it. */
		ns_ptch420_size_watch_arm_from_master(resource_ea);	/* #1897: not Host2MacAddr(p); see the 'thng' branch */

		if (MachineProfileIsNewWorld()) {
			/* ⛔ #1897 CORRECTION (static, VERIFIED against the committed StartVM
			 * disasm and the photoshop701 disk's Boot3): two claims below are
			 * wrong. (1) "A real VM-off boot never calls StartVM, so $B78 stays
			 * 0": Boot3 calls StartVM on every boot that loads ptch 420, and a
			 * VM-off boot leaves it through the -630 (vmOffErr) exit, which
			 * writes 0xFD8A into $B78's high word. $B78 is three-state
			 * (addresses.tsv row 0x00000b78); 0 means "never attempted", and
			 * Boot3 reads 0 as VM UP (`tst.l $B78; bmi`). (2) The alerts this
			 * stub produces are NOT what a VM-off Mac shows; they follow from
			 * that sign test. And 0xfd8a is not a "fatal error" -- it is
			 * vmOffErr, StartVM's authored VM-off result. See the
			 * NS_M18_VM_OFF_VMOFFERR route below.
			 *
			 * #1198 fix (now the hybrid regime's last fallback; since #3451 the policy
			 * is published by ns_architecture_finalize: NS_M18_GUEST_VM_OFF=0, or the
			 * scoped default inside Coherent VM-on's admission, is guest-controlled): a
			 * faithful VM-off stub for StartVM that does NOT use the classic
			 * ptch-420 NOPs (those hit StartVM's startup-override gate at payload
			 * +0x6b9c -- _OSEventAvail (A030) and the cmdKey/optionKey modifier
			 * bits 0x100/0x800, formerly misread as a hardware-capability gate;
			 * see ptch420_vm_off.h -- and send
			 * StartVM to its -630 exit; the epilogue at +0x6dac then stores 0xfd8a
			 * into $B78's high word; MEASURED regression on this exact ROM/System:
			 * the NOPs make SheepShaver exit within ~5s of reaching the guest).
			 * ⛔ #1897 correction: 0xfd8a is vmOffErr, not a "fatal error", and the
			 * stored $B78 is a negative OSErr, which Boot3 reads as VM OFF -- not a
			 * garbage "VM running" pointer. The ~5 s exit stands as measured; its
			 * cause is not established here. (I1897 §4: the NS_M18_VM_OFF_VMOFFERR
			 * route, which NOPs the same two words and takes the same exit, dies
			 * on the #1882 NanoKernel-window store -- VERIFIED n=1 with the guard.
			 * That run was on a later binary, so it is not claimed as this
			 * measurement's cause.)
			 *
			 * RE (all VERIFIED by offline capstone disasm of the live 9.2.1/9.2.2
			 * payload, dumpable via NS_M18_PTCH420_DUMP): ptch 420 IS the VM
			 * engine. Its top-level entry StartVM (payload +0x6b8c: link a6,#$febe
			 * / movem d3-d7/a2-a4) is invoked (via a trap patch, not pc-relative)
			 * [#1897 correction: on EVERY boot that loads ptch 420, not "only once
			 * the System has DECIDED to enable VM"; StartVM itself reads the saved
			 * 'vm  ' record at +0x6c14 and takes the -630 exit when VM is off]; the
			 * old reading placed the decision upstream/native (the 'vmuf' object-table resource
			 * is loaded through the native Resource Manager, bypassing this 68k
			 * vCheckLoad, and holds only the object-table COUNT 300..1000, not an
			 * enable flag; the PRAM byte 0xaf read at +0x6df8 is the VM
			 * backing-store SIZE, not enable). StartVM runs the startup-override gate,
			 * sizes/allocates VM structures, and publishes VMGlobals into $B78;
			 * its epilogue writes $B78 = status.
			 *
			 * bd598e4c0 ("feat(1148): implement fail-closed VM translation")
			 * stopped applying the classic NOPs on NewWorld on the theory that
			 * "NewWorld owns authentic VM activation" -- but this emulator does
			 * not implement the classic VM engine's real page-fault/backing-store
			 * machinery that a genuine StartVM goes on to drive, so on any guest
			 * whose saved System actually has Virtual Memory turned on (e.g. the
			 * #1198 Photoshop benchmark disk), letting StartVM run for real
			 * crashes with a guest-visible "error type 226" bomb at the Welcome
			 * screen (VNC-screenshot-confirmed; NS_MMIO_SPAN_CENSUS=1 on that
			 * exact boot shows zero straddling MMIO accesses, and the guest never
			 * calls into this emulator's own audio component dispatcher, so this
			 * is NOT the MMIO-span or Sound-Manager mechanism #1198/#1195
			 * originally suspected -- it is StartVM's real body running at all).
			 *
			 * [#1897: the next two sentences are WITHDRAWN (see the correction at
			 * the top of this comment). A real VM-off Mac leaves $B78 = 0xfd8affff
			 * (vmOffErr), and Boot3 reads 0 as VM UP. The stub's mechanics below
			 * are unchanged and accurate; only its claim to faithfulness is not.]
			 * The faithful "VM off" post-state is $B78 == 0 ("VM not running";
			 * OS/MMU/GetReal.a: a non-zero [$B78] is the system's literal is-VM-on
			 * flag). A real VM-off boot never calls StartVM, so $B78 stays 0 from
			 * init and the System continues on its VM-off path. We reproduce
			 * that post-state: stub StartVM to immediately clear $B78 to 0
			 * and return noErr, WITHOUT the capability gate, without allocating VM
			 * structures, and without ever driving the NanoKernel VMDispatch
			 * enable seam (so no [NW-VM-SHADOW] publish). Registers d3-d7/a2-a4
			 * are ALL left untouched (preserved for the caller, matching the
			 * `movem.l d3-d7/a2-a4,-(a7)` entry save this stub sits right after --
			 * an earlier revision incorrectly zeroed d7 too, assuming it was a
			 * second result register; the disasm shows d7 is saved/restored
			 * identically to d3-d6/a2-a4, so clearing it corrupted a live
			 * caller register). Only d0 (the actual OSErr result, per
			 * `moveq #0,d0` in StartVM's own real epilogue) is set. The
			 * link/unlk balance the frame and rtd #4 pops the one 4-byte
			 * argument, matching StartVM's own epilogue (+0x6db8 rtd #4).
			 *
			 * A guest whose saved System actually has VM enabled then shows the
			 * normal, RECOVERABLE "not enough Virtual Memory to continue booting
			 * with extensions enabled" / "not enough memory to load all of your
			 * extensions" warnings that real Mac OS also shows when VM can't
			 * come up (VNC-screenshot-confirmed on the #1198 disk; dismissing
			 * both reaches a settled Finder desktop). [#1897 correction: this is
			 * NOT what a real VM-off Mac shows -- the QEMU oracle with VM switched
			 * off in the Memory control panel reaches the Finder with no alert
			 * and $B78 = 0xfd8affff. The alerts come from Boot3 reading the stub's
			 * $B78 = 0 as VM UP. They are recoverable and harnesses click through
			 * them, but they are a symptom of the stub, not correct behaviour.] */
			{
				/* #3451: the regime is the published policy (ns_guest_vm.h): hybrid
				 * (s_vmoff=1) unless guest-controlled, by explicit NS_M18_GUEST_VM_OFF=0 or
				 * by the scoped default inside Coherent VM-on's admission. Not cached in a
				 * static: the policy is final before any guest code runs, and re-reading it
				 * keeps a value latched before publication from deciding the regime. */
				const char *vm_policy_source = NULL;
				const int s_vmoff = ns_vm_policy_guest_controlled(&vm_policy_source) ? 0 : 1;
				const char *dp = getenv("NS_M18_PTCH420_DUMP");
				if ((s_vmoff || (dp && *dp))) {
					if (dp && *dp) {
						FILE *f = fopen(dp, "wb");
						if (f) { fwrite(p, 1, size, f); fclose(f);
							fprintf(stderr, "[VM-OFF] ptch420 payload dumped size=%u -> %s\n", size, dp); }
					}
				}
				if (s_vmoff) {
					/* Locate StartVM by its capability-gate signature plus its
					 * prologue 8 words earlier (ptch420_vm_off.h), then choose HOW
					 * the VM-off regime keeps VM off.
					 *
					 * #1897 NS_M18_VM_OFF_VMOFFERR (default-OFF): instead of the stub
					 * below, NOP only StartVM's two startup-override branches so it
					 * takes its OWN `move.w #-630,d7` (vmOffErr) bail and exits
					 * through its own epilogue: _DisposeHandle its handle and
					 * `move.w d7,$B78`. That is the post-state of a real Mac booted
					 * with VM switched off (the Memory control panel setting reaches
					 * the same -630 exit at +0x6c56) or with Command held.
					 *
					 * Why it matters (VERIFIED static, Boot3 'boot' 3 of the
					 * photoshop701 disk, 55,226 bytes): Boot3 decides "VM up?" by
					 * the SIGN of $B78 (`tst.l $B78; bmi` at 9 sites). The stub's
					 * $B78 == 0 is non-negative, so Boot3 takes its VM-UP arms: it
					 * sizes the extension budget from _MemoryDispatch selector -3
					 * (+0x2372), which an unstarted VM cannot answer, sets the
					 * extensions-disabled bit ($B21 bit 4) and shows the "not enough
					 * Virtual Memory ... extensions enabled" alert (#1897); and it
					 * skips the VM-off-only 'ptch' -20753 (+0x21e6 `bge`). A
					 * negative (vmOffErr) $B78 takes the VM-off arms instead.
					 *
					 * Limits, deliberately: this does not write the guest's saved
					 * 'vm  ' record (the Memory control panel still shows the user's
					 * setting), does not run on VM-on (a guest-controlled policy, explicit
					 * or the #3451 scoped default, never reaches here), and does not prove the downstream VM-off path is
					 * healthy on this emulator -- only that StartVM exits the way a
					 * VM-off Mac's does. If any pinned byte differs it refuses whole
					 * and falls back to the #1198 stub, so the regime stays VM-off. */
					static int s_vmofferr = -1;
					if (s_vmofferr < 0) {
						const char *e = getenv("NS_M18_VM_OFF_VMOFFERR");
						s_vmofferr = (e && *e && *e != '0') ? 1 : 0;
					}
					/* #1897 regime (maintainer decision 2026-10-03): within the hybrid policy
					 * (since #3451 the default only OUTSIDE Coherent VM-on scope, or with an
					 * explicit non-'0' NS_M18_GUEST_VM_OFF; ns_guest_vm.h owns the decision):
					 * StartVM runs as authored and reads the disk's saved VM setting; only an
					 * ON outcome is declined, through StartVM's own -630 exit, with a receipt.
					 * NS_M18_VM_OFF_VMOFFERR=1 forces switched-off (the Command-held exit,
					 * whatever the disk says). NS_M18_VM_FORCED_ZERO=1 selects the #1198 stub
					 * ($B78 = 0, the failed-VM look) as a diagnostic opt-in. If a pinned
					 * matcher refuses, the next one down is tried, so the regime stays VM-off. */
					static int s_forced_zero = -1;
					if (s_forced_zero < 0) {
						const char *e = getenv("NS_M18_VM_FORCED_ZERO");
						s_forced_zero = (e && *e == '1') ? 1 : 0;
					}
					uint8 *pb = (uint8 *)p;
					const size_t pw = (size_t)(size >> 1);
					const long gate = ptch420_vm_off::find_startvm_gate(pb, pw);
					if (gate < 0) {
						fprintf(stderr, "[VM-OFF] StartVM signature NOT FOUND "
						        "(no patch applied; VM will still activate)\n");
						ns_vm_state_report(ptch420_vm_off::VmState::kUnpatched,
						                   "StartVM signature not found");
					} else {
						bool done = false;
						bool skip_route = false;
						const char *fallback_why = NULL;
						/* #2847 B-prime / #2871 Phase C: hybrid (and switched-off) load extensions,
						 * growing blue's heap; XLATE serves every blue access at the frame the
						 * guest's own map names, so the heap never reaches the NK. Without XLATE
						 * armed, the default keeps the pre-hybrid forced-zero state; an explicit
						 * NS_M18_VM_OFF_VMOFFERR=1 is still honoured as a deliberate request. */
						if (!s_forced_zero && !s_vmofferr && !ns_xlate_armed) {
							fallback_why = "hybrid needs Coherent Memory (XLATE); not armed";
							skip_route = true;
						}
						if (!s_forced_zero && !s_vmofferr && !skip_route) {
							ptch420_vm_off::HybridDecline h;
							if (ptch420_vm_off::apply_hybrid_decline(pb, pw, gate, M68K_EMUL_OP_DEBUG_STR,
							        ptch420_vm_off::kHybridDeclineReceipt, &h)) {
								fprintf(stderr,
								        "[VM-OFF] StartVM hybrid at payload +0x%lx: the disk's saved VM "
								        "setting is read as authored (+0x%lx decides); an ON outcome runs the "
								        "decline stub at +0x%lx and exits via StartVM's own -630 at +0x%lx\n",
								        h.startvm_offset, h.decision_offset, h.stub_offset, h.exit_offset);
								s_cl_stage.note_hybrid_patched(p, id, vm_attempt,
								                               ns_vm_hybrid_publish_installed);
								done = true;
							} else {
								fprintf(stderr, "[VM-OFF] StartVM hybrid REFUSED at gate +0x%lx "
								        "(pinned bytes differ); trying the switched-off route\n", gate * 2);
								fallback_why = "hybrid refused, switched-off fallback";
							}
						}
						if (!done && !s_forced_zero && !skip_route) {
							ptch420_vm_off::VmOffErrRoute r;
							if (ptch420_vm_off::apply_vmofferr_route(pb, pw, gate, &r)) {
								fprintf(stderr,
								        "[VM-OFF] StartVM vmOffErr route at payload +0x%lx: "
								        "startup-override branches +0x%lx/+0x%lx NOPed; StartVM "
								        "exits via its own epilogue +0x%lx (_DisposeHandle, "
								        "move.w #-630 -> $B78); no stub\n",
								        r.startvm_offset, r.beq_offset, r.bne_offset,
								        r.epilogue_offset);
								ns_vm_state_report(ptch420_vm_off::VmState::kSwitchedOff,
								                   fallback_why ? fallback_why : "NS_M18_VM_OFF_VMOFFERR=1");
								done = true;
							} else {
								fprintf(stderr,
								        "[VM-OFF] StartVM vmOffErr route REFUSED at gate +0x%lx "
								        "(pinned bytes differ); falling back to the #1198 stub\n",
								        gate * 2);
								fallback_why = "hybrid and switched-off refused, stub fallback";
							}
						}
						if (!done) {
							/* The #1198 stub (bytes unchanged; see ptch420_vm_off.h):
							 *   42b8 0b78  clr.l  $0b78.w    ; VMGlobals = 0
							 *   4e71       nop                 ; (d7 preserved, not a result reg)
							 *   7000       moveq  #0,d0       ; result = noErr
							 *   4e5e       unlk   a6
							 *   4e74 0004  rtd    #4          ; pop the 4-byte arg */
							const long entry = ptch420_vm_off::apply_stub(pb, pw, gate);
							fprintf(stderr,
							        "[VM-OFF] StartVM stubbed at payload +0x%lx "
							        "(VMGlobals->0, noErr; VM stays off)\n", entry);
							ns_vm_state_report(ptch420_vm_off::VmState::kForcedZero,
							                   fallback_why ? fallback_why : "NS_M18_VM_FORCED_ZERO=1");
						}
					}
				} else {
					/* Explicit =0 keeps the byte-identical pre-#3451 receipt
					 * (source=NS_M18_GUEST_VM_OFF=0); the scoped default says
					 * source=default(scope=exact-v02.28/coherent/<N>MiB). */
					ns_vm_state_report(ptch420_vm_off::VmState::kGuestControlled,
					                   vm_policy_source);
				}
			}
			/* This exact load is the last producer boundary before C5 turns the
			 * relocated legacy RAM tops into a descriptor. Convert them to byte
			 * counts here; doing it at NK publication is too early for startup,
			 * while waiting for idle makes C5 count RAMBase as extra memory. */
			ns_m18_memsize_legacy_c5_rebase();
			/* ptch420's primary node must stay zero-based: later authentic callers
			 * query it from address zero.  Authenticate the complete shared seam in
			 * both geometries, but adapt only relocated RAM.  Physical-zero already
			 * gives the authored `move.l d4,-(sp)` the correct lookup key and page
			 * indices; replacing it there inserts a host boundary into an organic
			 * path and can suspend the immediately following descriptor call. */
			const int words = size >> 1;
			int range_adapters = 0;
			uint16 *range_adapter = NULL;
			for (int i = 0; i + 17 < words; i++) {
				uint16 *q = p + i;
				if (ntohs(q[0]) == 0x2a04 && ntohs(q[1]) == 0xe0ad &&
				    ntohs(q[2]) == 0x2004 && ntohs(q[3]) == 0xd083 &&
				    ntohs(q[4]) == 0x5380 && ntohs(q[5]) == 0x720c &&
				    ntohs(q[6]) == 0x2c00 && ntohs(q[7]) == 0xe2ae &&
				    ntohs(q[8]) == 0x4a83 && ntohs(q[9]) == 0x6704 &&
				    ntohs(q[10]) == 0xba86 && ntohs(q[11]) == 0x6306 &&
				    ntohs(q[12]) == 0x70ce && ntohs(q[13]) == 0x6000 &&
				    ntohs(q[14]) == 0x00c0 && ntohs(q[15]) == 0x2f04 &&
				    ntohs(q[16]) == 0x4eba && ntohs(q[17]) == 0xfb40) {
					range_adapter = q + 15;
					range_adapters++;
				}
			}
			if (range_adapters == 1 && RAMBase != 0) {
				*range_adapter = htons(M68K_EMUL_OP_FIX_MEMTOP);
				ns_nw_vm_range_adapter_arm(ns_cl_host2mac((uint8 *)range_adapter) + 2);
				fprintf(stderr, "[RSRC-PATCH] ptch 420 VM range adapter matches=1 "
				        "mode=relocated opcode=fe4a armed=1\n");
			} else if (range_adapters == 1) {
				fprintf(stderr, "[RSRC-PATCH] ptch 420 VM range adapter matches=1 "
				        "mode=physical-zero-organic opcode=2f04 armed=0\n");
			} else {
				fprintf(stderr, "[RSRC-PATCH] ptch 420 VM range adapter matches=%d "
				        "REJECTED armed=0\n", range_adapters);
			}
			/* #1151 Fable move #1 (default-OFF, DIAGNOSTIC control, NS_M18_CLASSIC_VM_DISABLE):
			 * build a same-disk VM-off arm by applying the classic ptch-420 VM-disable
			 * NOPs on NewWorld. ⚠ The header comment above documents that this BROKE
			 * exact v02.28 (BEQ +0x6bac -> 0x4e71, StartVM takes its -630 vmOffErr
			 * exit before LockRng; #1897: 0xfd8a is the genuine VM-off result, not a
			 * forced error). On the 9.2.1 System the pattern may not match (no-op) or
			 * may break similarly. So interpret the boot result carefully: a CLEAN
			 * VM-off = no [NW-VM-SHADOW] INSTALLED + reaches Finder; a 0xfd8a $B78 is
			 * the expected VM-off state, not by itself a failure; a no-op or a
			 * different failure is confounded, NOT a clean control. This is never a
			 * fix. */
			const char *cvd = getenv("NS_M18_CLASSIC_VM_DISABLE");
			if (cvd && *cvd && *cvd != '0') {
				uint16 *q2 = p;
				int w = (int)(size >> 1);
				int applied = 0;
				while (w >= 16) {
					if (ntohs(q2[0]) == 0xa030 && ntohs(q2[1]) == 0x5240 &&
					    ntohs(q2[2]) == 0x7000 && ntohs(q2[3]) == 0x302e &&
					    (ntohs(q2[4]) == 0xfecc || ntohs(q2[4]) == 0xfef6) &&
					    ntohs(q2[5]) == 0x323c && ntohs(q2[6]) == 0x0100) {
						q2[8] = htons(M68K_NOP);
						q2[15] = htons(M68K_NOP);
						applied = 1;
						break;
					}
					q2++;
					w--;
				}
				fprintf(stderr,
				        "[RSRC-PATCH] ptch 420 NS_M18_CLASSIC_VM_DISABLE applied=%d "
				        "(DIAGNOSTIC control; may no-op or break on NewWorld -- see comment)\n",
				        applied);
			} else
			fprintf(stderr,
			        "[RSRC-PATCH] ptch 420 NS_M18_CLASSIC_VM_DISABLE mutations SKIPPED "
			        "(unset; unrelated to the separate #1198 [VM-OFF] StartVM stub above, "
			        "which is a different, now-default-on gate)\n");
		} else {
			/* #2851 PK-9: newclassic (no NanoKernel, guest VM off by design) takes
			 * the product's hybrid decline (REF: the NewWorld arm above, [VM-STATE]
			 * state=hybrid), not the classic NOPs: StartVM reads the disk's own
			 * 'vm  ' record and an ON answer leaves through StartVM's own -630
			 * exit, so Boot3 sees $B78 < 0 (VM off) and does not size the
			 * extension budget from a VM that never started (the "not enough
			 * Virtual Memory ... extensions disabled" alert, PK-8 run4). The
			 * product gates this on the #1882 NK-window split; newclassic has no
			 * NK window (RAM at 0, no NK), so that gate does not apply here. The
			 * receipt names the arm so a run without it is UNPRINTED, not "no
			 * ptch 420". Fail-closed: a refused match falls to the classic loop. */
			if (MachineProfileIsNewClassic()) {
				uint8 *pb = (uint8 *)p;
				const size_t pw = (size_t)(size >> 1);
				const long gate = ptch420_vm_off::find_startvm_gate(pb, pw);
				ptch420_vm_off::HybridDecline h;
				const bool ok = gate >= 0 && ptch420_vm_off::apply_hybrid_decline(pb, pw, gate,
				        M68K_EMUL_OP_DEBUG_STR, ptch420_vm_off::kHybridDeclineReceipt, &h);
				fprintf(stderr, "[PK-VM] ptch 420 CheckLoad size=%u gate=%ld hybrid=%s", size, gate,
				        ok ? "patched" : "REFUSED (classic NOPs follow)");
				if (ok)
					fprintf(stderr, " startvm=+0x%lx decides=+0x%lx stub=+0x%lx exit=+0x%lx",
					        h.startvm_offset, h.decision_offset, h.stub_offset, h.exit_offset);
				fprintf(stderr, "\n");
				if (ok) {
					ns_vm_state_report(ptch420_vm_off::VmState::kHybrid,
					                   "newclassic (disk setting decides; ON is declined)");
					size = 0;	/* skip the classic loop below */
				}
			}
			size >>= 1;
			while (size--) {
			if (PS(0,11) && PM(0,0xa030) && PM(1,0x5240) && PM(2,0x303c) && PM(3,0x0100) && PM(4,0xc06e) && PM(5,0xfef6)) {
				// Disable VM (7.5.2, 7.5.3, 7.5.5, 7.6, 7.6.1)
				p[1] = htons(M68K_NOP);
				p[2] = htons(M68K_NOP);
				p[3] = htons(M68K_NOP);
				p[4] = htons(M68K_NOP);
				p[5] = htons(M68K_NOP);
				p[6] = htons(M68K_NOP);
				p[7] = htons(M68K_NOP);
				p[8] = htons(M68K_NOP);
				p[9] = htons(M68K_NOP);
				p[10] = htons(M68K_NOP);
				p[11] = htons(M68K_NOP);
				D(bug(" patch 1 applied\n"));
				break;
			} else if (PS(0,15) && PM(0,0xa030) && PM(1,0x5240) && PM(2,0x7000) && PM(3,0x302e) && PM(4,0xfef6) && PM(5,0x323c) && PM(6,0x0100)) {
				// Disable VM (8.0, 8.1)
				p[8] = htons(M68K_NOP);
				p[15] = htons(M68K_NOP);
				D(bug(" patch 2 applied\n"));
				break;
			} else if (PS(0,15) && PM(0,0xa030) && PM(1,0x5240) && PM(2,0x7000) && PM(3,0x302e) && PM(4,0xfecc) && PM(5,0x323c) && PM(6,0x0100)) {
				// Disable VM (8.5, 8.6, 9.0)
				p[8] = htons(M68K_NOP);
				p[15] = htons(M68K_NOP);
				D(bug(" patch 3 applied\n"));
				break;
			}
			p++;
			}
		}

	} else if (type == FOURCC('g','p','c','h') && id == 16) {
		D(bug("gpch 16 found\n"));
		size >>= 1;
		while (size--) {
			if (PM(0,0x6700) && PM(13,0x7013) && PM(14,0xfe0a)) {
				// Don't call FE0A in Shutdown Manager (7.6.1, 8.0, 8.1, 8.5)
				p[0] = htons(0x6000);
				D(bug(" patch 1 applied\n"));
				break;
			}
			p++;
		}

	} else if (type == FOURCC('g','p','c','h') && id == 650) {
		D(bug("gpch 650 found\n"));
		size >>= 1;
		while (size--) {
			if (PM(0,0x6600) && PM(1,0x001a) && PM(2,0x2278) && PM(3,0x0134)) {
				// We don't have SonyVars (7.5.2)
				p[0] = htons(0x6000);
				D(bug(" patch 1 applied\n"));
			} else if (PS(-6,2) && PM(0,0x6618) && PM(1,0x2278) && PM(2,0x0134)) {
				// We don't have SonyVars (7.5.3)
				p[-6] = htons(M68K_NOP);
				p[-3] = htons(M68K_NOP);
				p[0] = htons(0x6018);
				D(bug(" patch 2 applied\n"));
			} else if (PS(-6,2) && PM(0,0x6660) && PM(1,0x2278) && PM(2,0x0134)) {
				// We don't have SonyVars (7.5.3 Revision 2.2)
				p[-6] = htons(M68K_NOP);
				p[-3] = htons(M68K_NOP);
				p[0] = htons(0x6060);
				D(bug(" patch 3 applied\n"));
			} else if (PS(-6,2) && PM(0,0x666e) && PM(1,0x2278) && PM(2,0x0134)) {
				// We don't have SonyVars (7.5.5)
				p[-6] = htons(M68K_NOP);
				p[-3] = htons(M68K_NOP);
				p[0] = htons(0x606e);
				D(bug(" patch 4 applied\n"));
			} else if (PM(0,0x6400) && PM(1,0x011c) && PM(2,0x2278) && PM(3,0x0134)) {
				// We don't have SonyVars (7.6.1, 8.0, 8.1, 8.5, 8.6, 9.0)
				p[0] = htons(0x6000);
				D(bug(" patch 5 applied\n"));
			} else if (PM(0,0x6400) && PM(1,0x00e6) && PM(2,0x2278) && PM(3,0x0134)) {
				// We don't have SonyVars (7.6)
				p[0] = htons(0x6000);
				D(bug(" patch 6 applied\n"));
			}
			p++;
		}

	} else if (type == FOURCC('g','p','c','h') && id == 655) {
		D(bug("gpch 655 found\n"));
		size >>= 1;
		while (size--) {
			if (PM(0,0x83a8) && PM(1,0x0024) && PM(2,0x4e71)) {
				// Don't write to GC interrupt mask (7.6, 7.6.1, 8.0, 8.1 with Zanzibar ROM)
				p[0] = htons(M68K_NOP);
				p[1] = htons(M68K_NOP);
				D(bug(" patch 1 applied\n"));
			} else if (PM(0,0x207c) && PM(1,0xf300) && PM(2,0x0034)) {
				// Don't read PowerMac ID (7.6, 7.6.1, 8.0, 8.1 with Zanzibar ROM)
				p[0] = htons(0x303c);		// move.w #id,d0
				p[1] = htons(0x3020);
				p[2] = htons(M68K_RTS);
				D(bug(" patch 2 applied\n"));
			} else if (PM(0,0x13fc) && PM(1,0x0081) && PM(2,0xf130) && PM(3,0xa030)) {
				// Don't write to hardware (7.6, 7.6.1, 8.0, 8.1 with Zanzibar ROM)
				p[0] = htons(M68K_NOP);
				p[1] = htons(M68K_NOP);
				p[2] = htons(M68K_NOP);
				p[3] = htons(M68K_NOP);
				D(bug(" patch 3 applied\n"));
			} else if (PM(0,0x4e56) && PM(1,0x0000) && PM(2,0x227c) && PM(3,0xf800) && PM(4,0x0000)) {
				// OpenFirmare? (7.6.1, 8.0, 8.1 with Zanzibar ROM)
				p[0] = htons(M68K_RTS);
				D(bug(" patch 4 applied\n"));
			} else if (PM(0,0x4e56) && PM(1,0xfffc) && PM(2,0x48e7) && PM(3,0x0300) && PM(4,0x598f) && PM(5,0x2eb8) && PM(6,0x01dc)) {
				// Don't write to SCC (7.6.1, 8.0, 8.1 with Zanzibar ROM)
				p[0] = htons(M68K_RTS);
				D(bug(" patch 5 applied\n"));
			} else if (PM(0,0x4e56) && PM(1,0x0000) && PM(2,0x227c) && PM(3,0xf300) && PM(4,0x0034)) {
				// Don't write to GC (7.6.1, 8.0, 8.1 with Zanzibar ROM)
				p[0] = htons(M68K_RTS);
				D(bug(" patch 6 applied\n"));
			} else if (PM(0,0x40e7) && PM(1,0x007c) && PM(2,0x0700) && PM(3,0x48e7) && PM(4,0x00c0) && PM(5,0x2078) && PM(6,0x0dd8) && PM(7,0xd1e8) && PM(8,0x0044) && PM(9,0x8005) && PM(11,0x93c8) && PM(12,0x2149) && PM(13,0x0024)) {
				// Don't replace NVRAM routines (7.6, 7.6.1, 8.0, 8.1 with Zanzibar ROM)
				p[0] = htons(M68K_RTS);
				D(bug(" patch 7 applied\n"));
			} else if (PS(0,4) && PM(0,0x207c) && PM(1,0x50f1) && PM(2,0xa101) && (PM(3,0x08d0) || PM(3,0x0890))) {
				// Don't write to 0x50f1a101 (8.1 with Zanzibar ROM)
				p[3] = htons(M68K_NOP);
				p[4] = htons(M68K_NOP);
				D(bug(" patch 8 applied\n"));
			}
			p++;
		}

	} else if (type == FOURCC('g','p','c','h') && id == 750) {
		D(bug("gpch 750 found\n"));
		size >>= 1;
		while (size--) {
			if (PS(0,4) && PM(0,0xf301) && PM(1,0x9100) && PM(2,0x0c11) && PM(3,0x0044)) {
				// Don't read from 0xf3019100 (MACE ENET) (7.6, 7.6.1, 8.0, 8.1)
				p[2] = htons(M68K_NOP);
				p[3] = htons(M68K_NOP);
				p[4] = htons(0x6026);
				D(bug(" patch 1 applied\n"));
			} else if (PM(0,0x41e8) && PM(1,0x0374) && PM(2,0xfc1e)) {
				// Don't call FC1E opcode (7.6, 7.6.1, 8.0, 8.1, 8.5, 8.6)
				p[2] = htons(M68K_NOP);
				D(bug(" patch 2 applied\n"));
			} else if (PM(0,0x700a) && PM(1,0xfe0a)) {
				// Don't call FE0A opcode (7.6, 7.6.1, 8.0, 8.1, 8.5, 8.6, 9.0)
				p[1] = htons(0x2008);	// move.l a0,d0
				D(bug(" patch 3 applied\n"));
			} else if (PS(-4,3) && PM(0,0x6c00) && PM(1,0x016a) && PM(2,0x2278) && PM(3,0x0134)) {
				// We don't have SonyVars (8.6)
				p[-4] = htons(0x21fc);  // move.l $40810000,($0000)
				p[-3] = htons(0x4081);
				p[-2] = htons(0x0000);
				p[-1] = htons(0x0000);
				p[0] = htons(0x6000);
				D(bug(" patch 4 applied\n"));
			}
			p++;
		}

	} else if (type == FOURCC('g','p','c','h') && id == 999) {
		D(bug("gpch 999 found\n"));
		size >>= 1;
		while (size--) {
			if (PS(0,4) && PM(0,0xf301) && PM(1,0x9100) && PM(2,0x0c11) && PM(3,0x0044)) {
				// Don't read from 0xf3019100 (MACE ENET) (8.5, 8.6)
				p[2] = htons(M68K_NOP);
				p[3] = htons(M68K_NOP);
				p[4] = htons(0x6026);
				D(bug(" patch 1 applied\n"));
			}
			p++;
		}

	} else if (type == FOURCC('g','p','c','h') && id == 3000) {
		D(bug("gpch 3000 found\n"));
		size >>= 1;
		while (size--) {
			if (PS(0,4) && PM(0,0xf301) && PM(1,0x9100) && PM(2,0x0c11) && PM(3,0x0044)) {
				// Don't read from 0xf3019100 (MACE ENET) (8.1 with NewWorld ROM)
				p[2] = htons(M68K_NOP);
				p[3] = htons(M68K_NOP);
				p[4] = htons(0x6026);
				D(bug(" patch 1 applied\n"));
			}
			p++;
		}

	} else if (type == FOURCC('l','t','l','k') && id == 0) {
		D(bug("ltlk 0 found\n"));
#if 1
		size >>= 1;
		while (size--) {
			if (PM(0,0xc2fc) && PM(1,0x0fa0) && PM(2,0x82c5)) {
				// Prevent division by 0 in speed test (7.5.2, 7.5.3, 7.5.5, 7.6, 7.6.1, 8.0, 8.1)
				p[2] = htons(0x7200);
				WriteMacInt32(0x1d8, 0x2c00);
				WriteMacInt32(0x1dc, 0x2c00);
				D(bug(" patch 1 applied\n"));
			} else if (PM(0,0x1418) && PM(1,0x84c1)) {
				// Prevent division by 0 (7.5.2, 7.5.3, 7.5.5, 7.6, 7.6.1, 8.0, 8.1)
				p[1] = htons(0x7400);
				D(bug(" patch 2 applied\n"));
			} else if (PM(0,0x2678) && PM(1,0x01dc) && PM(2,0x3018) && PM(3,0x6708) && PM(4,0x1680) && PM(5,0xe058) && PM(6,0x1680)) {
				// Don't write to SCC (7.5.2, 7.5.3, 7.5.5, 7.6, 7.6.1, 8.0, 8.1)
				p[4] = htons(M68K_NOP);
				p[6] = htons(M68K_NOP);
				D(bug(" patch 3 applied\n"));
			} else if (PM(0,0x2278) && PM(1,0x01dc) && PM(2,0x12bc) && PM(3,0x0006) && PM(4,0x4e71) && PM(5,0x1292)) {
				// Don't write to SCC (7.5.2, 7.5.3, 7.5.5, 7.6, 7.6.1, 8.0, 8.1)
				p[2] = htons(M68K_NOP);
				p[3] = htons(M68K_NOP);
				p[5] = htons(M68K_NOP);
				D(bug(" patch 4 applied\n"));
			} else if (PM(0,0x2278) && PM(1,0x01dc) && PM(2,0x12bc) && PM(3,0x0003) && PM(4,0x4e71) && PM(5,0x1281)) {
				// Don't write to SCC (7.5.2, 7.5.3, 7.5.5, 7.6, 7.6.1, 8.0, 8.1)
				p[2] = htons(M68K_NOP);
				p[3] = htons(M68K_NOP);
				p[5] = htons(M68K_NOP);
				D(bug(" patch 5 applied\n"));
			} else if (PM(0,0x0811) && PM(1,0x0000) && PM(2,0x51c8) && PM(3,0xfffa)) {
				// Don't test SCC (7.5.2, 7.5.3, 7.5.5, 7.6, 7.6.1, 8.0, 8.1)
				p[0] = htons(M68K_NOP);
				p[1] = htons(M68K_NOP);
				D(bug(" patch 6 applied\n"));
			} else if (PM(0,0x4a2a) && PM(1,0x063e) && PM(2,0x66fa)) {
				// Don't wait for SCC (7.5.2, 7.5.3, 7.5.5)
				p[2] = htons(M68K_NOP);
				D(bug(" patch 7 applied\n"));
			} else if (PM(0,0x4a2a) && PM(1,0x03a6) && PM(2,0x66fa)) {
				// Don't wait for SCC (7.6, 7.6.1, 8.0, 8.1)
				p[2] = htons(M68K_NOP);
				D(bug(" patch 8 applied\n"));
			}
			p++;
		}
#else
		// Disable LocalTalk
		p[0] = htons(M68K_JMP_A0);
		p[1] = htons(0x7000);		// moveq #0,d0
		p[2] = htons(M68K_RTS);
		D(bug(" patch 1 applied\n"));
#endif

	} else if (type == FOURCC('n','s','r','d') && id == 1) {
		D(bug("nsrd 1 found\n"));
		if (PS(0,(0x37a + 0x460) >> 1) && p[(0x378 + 0x460) >> 1] == htons(0x7c08) && p[(0x37a + 0x460) >> 1] == htons(0x02a6)) {
			// Don't overwrite our serial drivers (7.5.3 Revision 2.2)
			p[(0x378 + 0x460) >> 1] = htons(0x4e80);		// blr
			p[(0x37a + 0x460) >> 1] = htons(0x0020);
			D(bug(" patch 1 applied\n"));
		} else if (PS(0,(0x37a + 0x570) >> 1) && p[(0x378 + 0x570) >> 1] == htons(0x7c08) && p[(0x37a + 0x570) >> 1] == htons(0x02a6)) {
			// Don't overwrite our serial drivers (8.0, 8.1)
			p[(0x378 + 0x570) >> 1] = htons(0x4e80);		// blr
			p[(0x37a + 0x570) >> 1] = htons(0x0020);
			D(bug(" patch 2 applied\n"));
		} else if (PS(0,(0x37a + 0x6c0) >> 1) && p[(0x378 + 0x6c0) >> 1] == htons(0x7c08) && p[(0x37a + 0x6c0) >> 1] == htons(0x02a6)) {
			// Don't overwrite our serial drivers (8.5, 8.6)
			p[(0x378 + 0x6c0) >> 1] = htons(0x4e80);		// blr
			p[(0x37a + 0x6c0) >> 1] = htons(0x0020);
			D(bug(" patch 3 applied\n"));
		} else if (PS(0,(0x376 + 0x510) >> 1) && p[(0x374 + 0x510) >> 1] == htons(0x7c08) && p[(0x376 + 0x510) >> 1] == htons(0x02a6)) {
			// Don't overwrite our serial drivers (9.0)
			p[(0x374 + 0x510) >> 1] = htons(0x4e80);		// blr
			p[(0x376 + 0x510) >> 1] = htons(0x0020);
			D(bug(" patch 4 applied\n"));
		}

	} else if (type == FOURCC('c','i','t','t') && id == 45) {
		D(bug("citt 45 found\n"));
		size >>= 1;
		while (size--) {
			if (PS(0,5) && PM(0,0x203c) && PM(1,0x0100) && PM(2,0x0000) && PM(3,0xc0ae) && PM(4,0xfffc)) {
				// Don't replace SCSI Manager (8.1, 8.5, 8.6, 9.0)
				p[5] = htons((ntohs(p[5]) & 0xff) | 0x6000);		// beq
				D(bug(" patch 1 applied\n"));
				break;
			}
			p++;
		}

	} else if (type == FOURCC('t','h','n','g')) {
		// Collect info about used audio sifters. #1897: patch through `p`, the host pointer
		// check_load_invoc resolved for this resource, never Host2MacAddr(p), which is
		// garbage when the resource sits in the NK window's blue backing. See rsrc_thng_patch.h.
		const rsrc_thng::Result r = rsrc_thng::patch((uint8 *)p, size);
		for (unsigned k = 0; k < r.sifters; k++)
			AddSifter(r.sifter[k].type, r.sifter[k].id);
		if (r.patched && MachineProfileIsNewClassic()) {	/* #2851 PK-11 receipt */
			for (unsigned k = 0; k < r.sifters; k++)
				fprintf(stderr, "[PK-AUDIO] thng sdev/sing -> awgc names sifter %c%c%c%c %d\n",
				        (int)(r.sifter[k].type >> 24), (int)((r.sifter[k].type >> 16) & 0xff),
				        (int)((r.sifter[k].type >> 8) & 0xff), (int)(r.sifter[k].type & 0xff),
				        r.sifter[k].id);
		}

	} else if ((MachineProfileIsNewWorld() || MachineProfileIsNewClassic()) &&
	           type == FOURCC('n','i','f','t') && id == -20489) {
		if (MachineProfileIsNewWorld() && MachineDevAwacsEnabled()) {
			fprintf(stderr, "[AUDIO-AWACS] skipping nift -20489 HLE patch (NS_M18_DEV_AWACS=1)\n");
		} else {
			// #2851 PK-11: newclassic takes the product's bridge too (REF: this branch on
			// the newworld profile). Without it the resource fell to the classic sift/nift
			// branch below, which writes a 68k AudioDispatch stub over the native
			// resource when the 'thng' patch named it as a sifter: the native AWACS code
			// would then start with 68k bytes. Same System, same nift, so the product's
			// semantic locator applies unchanged; a refused match still leaves it alone.
			// Mac OS 9 replaces SheepShaver's HLE component with this native AWACS
			// component (nift -20489). Measured System resources move the dispatcher
			// without changing its ComponentParameters or selector ABI, so a release-name
			// table would confuse code layout with compatibility. Locate the full semantic
			// shape instead: native prologue, selector load from params+2, and the bounded
			// PlaySourceBuffer(0x108) case. The locator also requires exactly one match;
			// zero or multiple candidates leave the unknown resource untouched rather than
			// guessing which native function to replace.
			uint32 dispatch_offset = 0;
			if (newsheep::find_native_audio_dispatcher((const uint8 *)p, size, &dispatch_offset)) {
				*(uint32 *)((uint8 *)p + dispatch_offset) = htonl(NativeOpcode(NATIVE_AUDIO_DISPATCH));
				fprintf(stderr, "[AUDIO-AWACS] native dispatcher bridge offset=0x%x resource-size=%u\n",
				        dispatch_offset, size);
			} else {
				fprintf(stderr, "[AUDIO-AWACS] unsupported native resource: dispatcher match is not unique "
				        "(size=%u); leaving guest code untouched\n", size);
			}
		}

	} else if (type == FOURCC('s','i','f','t') || type == FOURCC('n','i','f','t')) {
		// Patch audio sifters
		const bool sifter = FindSifter(type, id);
		/* The 16-word stub below replaces the resource's start whole, so a resource
		 * shorter than 32 bytes is left alone (same no-op as an unrecognised one)
		 * instead of being overrun into the next heap block's header. */
		const bool sifter_fits = sifter && PS(0,15);
		/* #2851 PK-11: newclassic prints which sifters this branch rewrites, so a
		 * 68k stub over a native resource is visible rather than silent (the
		 * product never reaches here for nift -20489; see the branch above). */
		if (MachineProfileIsNewClassic()) {
			static unsigned n = 0;
			if (n++ < 16)
				fprintf(stderr, "[PK-AUDIO] %c%c%c%c %d size=%u sifter=%s\n", (int)(type >> 24),
				        (int)((type >> 16) & 0xff), (int)((type >> 8) & 0xff), (int)(type & 0xff),
				        id, size, sifter_fits ? "PATCHED (68k AudioDispatch stub)"
				                 : sifter ? "REFUSED (resource shorter than the stub)" : "no");
		}
		if (sifter_fits) {
			D(bug("sifter found\n"));
			p[0] = htons(0x4e56); p[1] = htons(0x0000);		// link a6,#0
			p[2] = htons(0x48e7); p[3] = htons(0x8018);		// movem.l d0/a3-a4,-(a7)
			p[4] = htons(0x266e); p[5] = htons(0x000c);		// movea.l $c(a6),a3
			p[6] = htons(0x286e); p[7] = htons(0x0008);		// movea.l $8(a6),a4
			p[8] = htons(M68K_EMUL_OP_AUDIO_DISPATCH);
			p[9] = htons(0x2d40); p[10] = htons(0x0010);	// move.l d0,$10(a6)
			p[11] = htons(0x4cdf); p[12] = htons(0x1801);	// movem.l (a7)+,d0/a3-a4
			p[13] = htons(0x4e5e);							// unlk a6
			p[14] = htons(0x4e74); p[15] = htons(0x0008);	// rtd #8
			D(bug(" patch applied\n"));
		}

	} else if (type == FOURCC('D','R','V','R') && (id == -16501 || id == -16500)) { // patch over native sound input driver and trap out to code in audio.cpp
		D(bug("DRVR -16501/-16500 found\n"));
		// Install sound input driver
		if (header_size >= sizeof(sound_input_driver)) {
			memcpy(p, sound_input_driver, sizeof(sound_input_driver));
			D(bug(" patch 1 applied\n"));
		}
	} else if (type == FOURCC('D','R','V','R') && SoundInFeatureEnabled() &&
	           header_size >= sizeof(sound_input_driver) &&
	           memcmp((const uint8 *)p + 0x12, "\020.AppleSoundInput", 17) == 0) {
		/* Opt-in .AppleSoundInput replacement (#11, #78; precedent: cat7/macemu-cat7
		 * 2e99ca59a2, GPL-2.0-or-later). Universal Mac OS 9.2.2 loads DRVR id=4
		 * name=".AppleSoundInput", not legacy -16501/-16500; match Pascal name at
		 * +0x12 only when SoundInFeatureEnabled(). */
		D(bug("DRVR %d .AppleSoundInput found\n", id));
		memcpy(p, sound_input_driver, sizeof(sound_input_driver));
		fprintf(stderr, "[SOUNDIN] Patched DRVR .AppleSoundInput (id=%d size=%u)\n",
		        id, (unsigned)header_size);
	/* INIT 1 and CODE 27 are identified by the raw block size that upstream
	 * recorded in 2002 (the old `size` convention), so they compare against
	 * declared_size; every access below them is bounded by the logical `size`.
	 * Whether those constants still identify the shipped resources under the
	 * native 16-byte header is UNMEASURED; this keeps their recognition as it was. */
	} else if (type == FOURCC('I','N','I','T') && id == 1 && declared_size == (2416 >> 1)) {
		D(bug("INIT 1 (size 2416) found\n"));
		size >>= 1;
		while (size--) {
			if (PS(0,22) && PM(0,0x247c) && PM(1,0xf301) && PM(2,0x9000)) {
				// Prevent "MacOS Licensing Extension" from accessing hardware (7.6)
				p[22] = htons(0x6028);
				D(bug(" patch 1 applied\n"));
				break;
			}
			p++;
		}

	} else if (type == FOURCC('s','c','o','d') && id == -16465) {
		D(bug("scod -16465 found\n"));

		// Don't crash in Process Manager on reset/shutdown (8.6, 9.0)
		static const uint8 dat[] = {0x4e, 0x56, 0x00, 0x00, 0x48, 0xe7, 0x03, 0x18, 0x2c, 0x2e, 0x00, 0x10};
		base = find_rsrc_data((uint8 *)p, size, dat, sizeof(dat));
		if (base) {
			p16 = (uint16 *)((uintptr)p + base);
			p16[0] = htons(0x7000);	// moveq #0,d0
			p16[1] = htons(M68K_RTS);
			D(bug(" patch 1 applied\n"));
		}

	} else if (type == FOURCC('N','O','b','j') && id == 100) {
		D(bug("NObj 100 found\n"));

		// Don't access VIA registers in MacBench 5.0
		static const uint8 dat1[] = {0x7c, 0x08, 0x02, 0xa6, 0xbf, 0x01, 0xff, 0xe0, 0x90, 0x01, 0x00, 0x08};
		base = find_rsrc_data((uint8 *)p, size, dat1, sizeof(dat1));
		if (base) {
			p[(base + 0x00) >> 1] = htons(0x3860);		// li r3,0
			p[(base + 0x02) >> 1] = htons(0x0000);
			p[(base + 0x04) >> 1] = htons(0x4e80);		// blr
			p[(base + 0x06) >> 1] = htons(0x0020);
			D(bug(" patch 1 applied\n"));
		}
		static const uint8 dat2[] = {0x7c, 0x6c, 0x1b, 0x78, 0x7c, 0x8b, 0x23, 0x78, 0x38, 0xc0, 0x3f, 0xfd};
		base = find_rsrc_data((uint8 *)p, size, dat2, sizeof(dat2));
		if (base) {
			p[(base + 0x00) >> 1] = htons(0x3860);		// li r3,0
			p[(base + 0x02) >> 1] = htons(0x0000);
			p[(base + 0x04) >> 1] = htons(0x4e80);		// blr
			p[(base + 0x06) >> 1] = htons(0x0020);
			D(bug(" patch 2 applied\n"));
		}

	} else if (type == FOURCC('C','O','D','E') && id == 27 && declared_size == 25024) {
		D(bug("CODE 27 found [Apple Personal Diagnostics]\n"));

		// Don't access FCBs directly in Apple Personal Diagnostics (MacOS 9)
		// FIXME: this should not be called in the first place, use UTResolveFCB?
		static const uint8 dat[] = {0x2d, 0x78, 0x03, 0x4e, 0xff, 0xf8, 0x20, 0x6e, 0xff, 0xf8};
		base = find_rsrc_data((uint8 *)p, size, dat, sizeof(dat));
		if (base
			/* The recognizer reads beyond its ten-byte search pattern. A tail
			 * match must not borrow the next heap block for those extra words. */
			&& base <= size && size - base >= 0x82
			&& ReadMacInt16(0x3f6) == 4 /* FSFCBLen */
			&& p[(base + 0x1a) >> 1] == htons(0x605e)
			&& p[(base + 0x80) >> 1] == htons(0x7000))
		{
			p[(base + 0x1a) >> 1] = htons(0x6064);
			D(bug(" patch1 applied\n"));
		}

	} else if (type == FOURCC('i','n','f','n') && (id == 129 || id == 200)) {
		D(bug("infn %d found\n", id));
		size >>= 1;
		while (size--) {
			if (PM(0,0x203c) && PM(1,0xf800) && PM(2,0x0000) && PM(4,0x2040) && PM(5,0x1028) && PM(6,0x0090)) {
				// Don't read from 0xf8000090 during MacOS (8.5, 9.0) installation
				p[0] = htons(M68K_NOP);
				p[1] = htons(M68K_NOP);
				p[2] = htons(M68K_NOP);
				p[3] = htons(M68K_NOP);
				p[4] = htons(M68K_NOP);
				p[5] = htons(M68K_NOP);
				p[6] = htons(0x7000);	// moveq #0,d0
				D(bug(" patch 1 applied\n"));
				break;
			}
			p++;
		}

	}
}


/*
 *  Resource patches via GetNamedResource() and Get1NamedResource()
 */

void CheckLoad(uint32 type, const char *name, uint8 *p, uint32 size)
{
	uint16 *p16;
	uint32 base;
	D(bug("vCheckLoad %c%c%c%c (%08x) name \"%*s\", data %p, size %d\n", type >> 24, (type >> 16) & 0xff, (type >> 8) & 0xff, type & 0xff, type, name[0], &name[1], p, size));

	// Don't modify resources in ROM
	if ((uintptr)p >= (uintptr)ROMBaseHost && (uintptr)p <= (uintptr)(ROMBaseHost + ROM_SIZE))
		return;

	/* Pascal names must match in full: a zero or prefix length makes
	 * strncmp report equality and can patch an unrelated driver. */
	static const char afp_name[] = ".AFPTranslator";
	if (type == FOURCC('D','R','V','R') && (uint8)name[0] == sizeof(afp_name) - 1 &&
	    memcmp(&name[1], afp_name, sizeof(afp_name) - 1) == 0) {
		D(bug(" DRVR .AFPTranslator found\n"));
		
		// Don't access ROM85 as it it was a pointer to a ROM version number (8.0, 8.1)
		static const uint8 dat[] = {0x3a, 0x2e, 0x00, 0x0a, 0x55, 0x4f, 0x3e, 0xb8, 0x02, 0x8e, 0x30, 0x1f, 0x48, 0xc0, 0x24, 0x40, 0x20, 0x40};
		base = find_rsrc_data(p, size, dat, sizeof(dat));
		if (base) {
			p16 = (uint16 *)(p + base + 4);
			*p16++ = htons(0x303c);		// move.l	#ROM85,%d0
			*p16++ = htons(0x028e);
			*p16++ = htons(M68K_NOP);
			*p16++ = htons(M68K_NOP);
			D(bug("  patch 1 applied\n"));
		}
	} else if (SoundInFeatureEnabled() && type == FOURCC('D','R','V','R') &&
	           (uint8)name[0] == 16 && memcmp(&name[1], ".AppleSoundInput", 16) == 0 &&
	           size >= sizeof(sound_input_driver)) {
		memcpy(p, sound_input_driver, sizeof(sound_input_driver));
		fprintf(stderr, "[SOUNDIN] Patched named DRVR .AppleSoundInput (size=%u)\n", (unsigned)size);
	}
}


/*
 *  Native Resource Manager patches
 */

/*
 *  #1151 -- ptch 420 payload-BLOCK SIZE WATCH (default-OFF, NS_M18_PTCH420_SIZE_WATCH=1).
 *
 *  WHY: `StartVM` (ptch 420 payload +0x6b8c) ends, on its SUCCESS path, with
 *
 *      +0x6d88  jsr %pc@(0x6b82)        ; -> the worker at +0x73de
 *      +0x6d92  tst.w d7 / bne +0x6da2
 *      +0x6d96  moveal %fp@(8),%a0      ; a0 = the ptch 420 resource HANDLE
 *      +0x6d9a  movel  %fp@(-42),%d0    ; d0 = the size the worker computed
 *      +0x6d9e  $A024                   ; _SetHandleSize   <-- SUCCESS
 *      +0x6da2  moveal %fp@(8),%a0
 *      +0x6da6  $A023                   ; _DisposHandle    <-- FAILURE
 *
 *  and the worker computes that size at +0x783e..+0x784a as
 *  `lea %pc@(0x6b82),a0 / suba.l masterPtr,a0 / move.l a0,(outPtr)` -- the
 *  PC-relative distance from the payload base to payload offset +0x6b82, i.e. the
 *  CONSTANT 0x6b82 wherever the payload landed.  So a successful StartVM trims its
 *  own code resource from 0x7c20 to 0x6b82 bytes, discarding StartVM itself, its
 *  +0x73de worker and VM-init +0x7b1a, while keeping the trap patches and the
 *  $AA81 File-Mapping dispatcher (+0x6a6e) / selector table (+0x6a78), all of
 *  which live below +0x6b82.  Several #1151 documents read +0x78xx addresses at
 *  teardown; if the shrink precedes those reads they read freed heap.
 *
 *  WHAT THIS MEASURES, twice over, on a wall clock:
 *    (1) the Memory Manager block header of the payload block.  For a heap block
 *        the header sits 8 bytes below the master-pointer target; bits 23..0 of
 *        the first longword are the PHYSICAL block size (this is the same read
 *        `check_load_invoc` and OP_CHECKLOAD already do to size the payload), and
 *        the tag byte's low nibble is the size correction, so
 *        logical = physical - 8 - correction.  A shrink shows up as physical
 *        falling from 0x7c20 toward 0x6b82.  _SetHandleSize SHRINKING a block does
 *        not relocate it, so the address stays put across the event.
 *    (2) the DURABLE base receipt [0x1804] - 0x6a6e.  0x1804 is the live Toolbox
 *        slot of trap $AA81, whose handler is payload +0x6a6e -- BELOW the cut, so
 *        it must survive the shrink.  Sampling it each tick gives an independent
 *        witness that the payload has not moved and that its low half is still the
 *        installed handler, which a bare header read cannot show.
 *
 *  ALTERNATIVES CONSIDERED:
 *    * NS_M18_REACH on payload_base+0x6d9e would time the _SetHandleSize trap
 *      exactly, but the payload base is RUN-LOCAL, so arming it costs a whole
 *      first boot just to derive the base.  This watch needs no base.
 *    * Arming from `check_load_invoc` (which is handed the handle) FAILED: MEASURED
 *      2026-09-03, on a HEAVY/NewWorld v02.27 park boot the ptch 420 load arrives
 *      through the 68k `vCheckLoad` EMUL_OP (emul_op.cpp OP_CHECKLOAD), not through
 *      check_load_invoc, so arming only there produced a silent zero -- the payload
 *      dump fired and the watch never did.  CheckLoad is therefore the seam.
 *    * Recovering the handle from the block header back-pointer (master-4) also
 *      FAILED and is NOT used: MEASURED on the same boot, master=0x002c9ff0 has
 *      back-ptr 0x00003060, which does not round-trip to the master pointer (this
 *      Memory Manager stores a zone-RELATIVE handle there, not an absolute one).
 *      Both failures are logged loudly rather than degrading to a silent zero.
 *
 *  BLOCKER / LIMIT: this is a host-side OBSERVER on its own thread.  It never
 *  writes guest memory.  Its resolution is the sample interval, so it BRACKETS the
 *  shrink rather than timestamping the trap; the static control flow above is what
 *  attributes the shrink to StartVM's own epilogue.
 *
 *  See docs/newworld-boot/I1151-PTCH420-HANDLE-SHRINK.md and issue #1151.
 */
#define NS_PTCH420_AA81_SLOT   0x1804   /* Toolbox slot of trap $AA81 */
#define NS_PTCH420_AA81_OFFSET 0x6a6e   /* its handler, as a payload offset */

static uint32 s_ptch420_master = 0;

static double ns_ptch420_now(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

extern "C" bool ns_m18_guest_mem_is_gone(void);   /* ppc-cpu.cpp, set by Quit() (#681) */

static void ns_ptch420_sample(double t, const char *why)
{
	const uint32 m = s_ptch420_master;
	/* #2588: the ATEXIT sample runs after Quit() released guest RAM on a normal Shut Down,
	 * where ReadMacInt32(m - 8) faults; m is a handle master pointer latched from the guest. */
	if (ns_m18_guest_mem_is_gone()) {
		fprintf(stderr, "[PTCH420-SIZE] t=%.3f %s master=0x%08x UNMEASURED: guest memory "
		        "already released; not dereferenced (#2588)\n", t, why, m);
		fflush(stderr);
		return;
	}
	const uint32 hdr = ReadMacInt32(m - 8);
	const uint32 phys = hdr & 0xffffff;
	const uint32 tag = hdr >> 24;
	const uint32 corr = tag & 0x0f;
	const long logical = (long)phys - 8 - (long)corr;
	const uint32 slot = ReadMacInt32(NS_PTCH420_AA81_SLOT);
	const uint32 base_now = slot - NS_PTCH420_AA81_OFFSET;
	fprintf(stderr, "[PTCH420-SIZE] t=%.3f %s master=0x%08x tag=0x%02x "
	        "phys=0x%x logical=0x%lx [0x1804]=0x%08x base_now=0x%08x%s\n",
	        t, why, m, tag, phys, logical, slot, base_now,
	        (base_now == m) ? " base_ok" : " *** BASE MOVED/LOST ***");
	fflush(stderr);
}

static void *ns_ptch420_size_watch(void *arg)
{
	const double t0 = *(double *)arg;
	free(arg);
	uint32 last = 0xffffffffu;
	double last_beat = -1e9;
	for (;;) {
		const double t = ns_ptch420_now() - t0;
		/* #2588: this thread is never joined; stop sampling once Quit() releases guest RAM. */
		if (ns_m18_guest_mem_is_gone())
			return NULL;
		const uint32 phys = ReadMacInt32(s_ptch420_master - 8) & 0xffffff;
		if (phys != last) {
			ns_ptch420_sample(t, last == 0xffffffffu ? "FIRST " : "CHANGED");
			last = phys;
			last_beat = t;
		} else if (t - last_beat >= 10.0) {
			ns_ptch420_sample(t, "beat  ");
			last_beat = t;
		}
		struct timespec req = { 0, 50 * 1000 * 1000 };   /* 50 ms */
		nanosleep(&req, NULL);
	}
	return NULL;
}

static void ns_ptch420_size_watch_atexit(void)
{
	if (s_ptch420_master)
		ns_ptch420_sample(-1.0, "ATEXIT");
}

static void ns_ptch420_size_watch_arm_from_master(uint32 master)
{
	static int enabled = -1;
	if (enabled < 0) {
		const char *e = getenv("NS_M18_PTCH420_SIZE_WATCH");
		enabled = (e && *e && *e != '0') ? 1 : 0;
	}
	if (!enabled || master == 0 || s_ptch420_master != 0)
		return;
	s_ptch420_master = master;
	const uint32 slot = ReadMacInt32(NS_PTCH420_AA81_SLOT);
	fprintf(stderr, "[PTCH420-SIZE] ARMED master=0x%08x back-ptr@-4=0x%08x "
	        "[0x1804]=0x%08x (the $AA81 slot is not yet ptch 420's at load time). "
	        "EXPECT: physical 0x7c20 now; ~0x6b8a after a SUCCESSFUL StartVM "
	        "(_SetHandleSize to 0x6b82 at payload +0x6d9e); the block freed/reused "
	        "if StartVM FAILS (_DisposHandle at +0x6da6); unchanged 0x7c20 for the "
	        "whole run if StartVM never runs.\n",
	        master, ReadMacInt32(master - 4), slot);
	fflush(stderr);
	atexit(ns_ptch420_size_watch_atexit);
	double *t0 = (double *)malloc(sizeof(double));
	*t0 = ns_ptch420_now();
	pthread_t th;
	if (pthread_create(&th, NULL, ns_ptch420_size_watch, t0) != 0)
		fprintf(stderr, "[PTCH420-SIZE] pthread_create FAILED -- no samples\n");
	else
		pthread_detach(th);
}

/* ---------------------------------------------------------------------------
 * #1695 CHOKEPOINT.  NS_M18_HLE_GUEST_BUFFER_XLATE (shared with #1691's
 * extfs.cpp site -- deliberately the SAME gate, because this is the same class
 * and a second gate for one class would make the two arms unorderable).
 * DEFAULT ON since #1883; with the =0 opt-out both functions below run the
 * pre-#1695 flat lines.
 *
 * WHY (technical).  check_load_invoc()/named_check_load_invoc() are the single
 * funnel for every native Resource-Manager CheckLoad stub, and all three guest
 * pointers they touch are read with FLAT, untranslated NATMEM accessors:
 * ReadMacInt32(h), ReadMacInt32(p - 8), and Mac2HostAddr(p) which CheckLoad
 * then scans for `size` bytes.  Under guest VM-on a master pointer may legally
 * be a logical address above RAMSize.  MEASURED (#1758, 2026-09-19): a VM-on
 * run died 59.0 s past settle with SIGSEGV ea 0x4000102d64e8 in this TU's own
 * static copy of ReadMacInt32 -- p - 8 == 0x102d64e8 exactly, with r3 = 'icns'
 * -- and an HTAB walk of that run's exit dump gives RPN 0x089a3000, R=1 C=1
 * PP=2: valid, resident, dirty, one physical page past #1691's.  That run
 * carried deviated prefs, so #1760 records it as a COUNTER-INSTANCE, not a
 * rate: one sighting, and the reason this branch also carries a denominator.
 *
 * WHY (plain).  The Resource Manager handed us an address the guest knows how
 * to find, we looked it up the wrong way, and the emulator died instead of
 * patching a resource.
 *
 * ★ WHY THIS SITE IS SAFER TO ADOPT THAN #1691's.  These functions already
 * have bare `return` early-exits (`if (h == 0) return;`, `if (p == 0) return;`)
 * and return void.  A refusal therefore means "skip patching THIS resource" --
 * a path the code already takes, on a resource the guest had already loaded
 * successfully -- and NOT an error the guest must handle.  #1691's site had to
 * manufacture an osErr (-5012) that the Finder then had to cope with; here
 * there is no error to manufacture and no caller to inform.  Refusal is cheap,
 * and that is the point: a cheap refusal is what lets this be fail-closed.
 * The cost of a wrong refusal is one unapplied compatibility patch, which is
 * the same state a build that never recognised that resource type is in.
 *
 * WHAT A REFUSAL DOES NOT ESTABLISH.  NULL says only that we could not PROVE
 * we can serve the whole span; a consult miss and an identity mapping are
 * indistinguishable, so both fail closed (see vm_guest_buffer.h).  It is NOT a
 * finding that the guest pointer is bogus.
 *
 * ⚠ ONE REAL SEMANTIC CAVEAT, ARMED-ONLY.  On the SERVED_TRANSLATED path the
 * host pointer we hand CheckLoad is derived from the PHYSICAL address, so
 * CheckLoad's internal Host2MacAddr(&p[2]) round-trip yields the PHYSICAL
 * address where today it yields the (flat-equal) logical one.  That value
 * reaches NsBootStackResourceWriter for 'boot' 3.  On the fast path (wholly
 * inside a declared host-backed region) the pointer is byte-identical to
 * Mac2HostAddr(p) and nothing changes.  The translated path can only be taken
 * for a pointer that TODAY would have faulted, so this trades a crash for a
 * possibly-mislabelled EA, not a working path for a broken one -- but it is a
 * behaviour difference and it is not measured.
 *
 * MAY WALK, MUST NEVER FAULT: same re-entrancy contract as the helper.  Every
 * uncertainty becomes a return, never an exception.
 * --------------------------------------------------------------------------- */

/* Resolve one guest span for the CheckLoad funnel, with a bounded in-band
 * witness.  TWO budgets on purpose: `first` prints the opening calls whatever
 * they decided, so an armed run that is simply quiet is distinguishable from
 * one that never reached here (an armed instrument that prints nothing is not
 * an instrument); `refusals` keeps a separate reserve so the interesting event
 * is not starved by a hundred boring successes ahead of it.
 *
 * #1954: the budgets are PER SITE.  The 68k OP_CHECKLOAD EmulOp (emul_op.cpp)
 * resolves through this same helper, and on a VM-on boot it runs ~813 times
 * BEFORE the native Resource Manager is installed; with one shared budget it
 * would spend both reserves and the native funnel -- the site that has actually
 * printed REFUSED (#1883 review 4.1) -- would go silent.  `site=` is appended
 * at the END of the line so a reader or grep keyed on the #1772 prefix
 * (`[RSRC-CHECKLOAD] span=...`) still matches.
 *
 * What the reserve does NOT establish: once a site has printed 8 refusals,
 * later refusals are unprinted, not absent.  Below that bound the printed
 * refusal lines for a site ARE its complete refusal count. */
static const char *const ns_check_load_site_name[NS_CHECKLOAD_SITE_COUNT] = {
	"native", "emulop"
};

unsigned char *ns_check_load_span(int site, const char *what, uint32 type, uint32 addr, uint32 len)
{
	int reason = 0;
	uint32 pa = 0;
	int arch = -1;
	uint8 *const host = (uint8 *)vm_guest_buffer_host_ex(addr, len, &reason, &pa, &arch);

	if (site < 0 || site >= NS_CHECKLOAD_SITE_COUNT)
		site = NS_CHECKLOAD_SITE_NATIVE;
	static int witness_first[NS_CHECKLOAD_SITE_COUNT] = { 8, 8 };
	static int witness_refusals[NS_CHECKLOAD_SITE_COUNT] = { 8, 8 };
	bool print = false;
	if (witness_first[site] > 0) {
		witness_first[site]--;
		print = true;
	} else if (host == NULL && witness_refusals[site] > 0) {
		witness_refusals[site]--;
		print = true;
	}
	if (print) {
		fprintf(stderr, "[RSRC-CHECKLOAD] span=%s type=%c%c%c%c addr=%08x len=%u "
		        "verdict=%s reason=%s pa=%08x arch=%d site=%s\n",
		        what,
		        (char)(type >> 24), (char)(type >> 16), (char)(type >> 8), (char)type,
		        (unsigned)addr, (unsigned)len,
		        host != NULL ? "SERVED" : "REFUSED",
		        vm_guest_buffer_reason_name(reason), (unsigned)pa, arch,
		        ns_check_load_site_name[site]);
		fflush(stderr);
	}
	/* #2017: every answer, and so every skipped patch, is COUNTED without a
	 * budget in the [HLE-GUEST-SPAN] REPORT (site=checkload-native|-emulop),
	 * which every run prints at exit and the VM-off e2e runners check.
	 *
	 * And a refusal no guest MMU state can cause (len 0, a wrap, trapped MMIO;
	 * vm_guest_buffer_refusal_is_arm_independent) also prints an UNBUDGETED
	 * SKIPPED-PATCH line.  Every caller returns on NULL, so one refusal is one
	 * resource left unpatched: a skip on those grounds is a silent behaviour change
	 * on any arm, VM-off included, and must not hide behind a spent reserve.
	 * The paged-MMU refusals (no-translation and friends) stay budgeted: a VM-on
	 * Finder produces one per icon resource it loads (8/8 of the reserve on the
	 * i1883 B1 run were ICN#/icl8 handles at 0x100000xx), and an unbudgeted line
	 * there would be a log flood on the scored arm, not a receipt.  Their count is
	 * still in the REPORT.  WHAT THIS DOES NOT DO: print anything for a refusal
	 * inside the paged reserve beyond the existing REFUSED line. */
	ns_hle_guest_span_count(site == NS_CHECKLOAD_SITE_EMULOP
	                        ? NS_HLE_SITE_CHECKLOAD_EMULOP : NS_HLE_SITE_CHECKLOAD_NATIVE,
	                        addr, host != NULL, reason);
	if (host == NULL && vm_guest_buffer_refusal_is_arm_independent(reason)) {
		fprintf(stderr, "[RSRC-CHECKLOAD] SKIPPED-PATCH span=%s type=%c%c%c%c addr=%08x "
		        "len=%u reason=%s site=%s (unbudgeted, #2017)\n",
		        what,
		        (char)(type >> 24), (char)(type >> 16), (char)(type >> 8), (char)type,
		        (unsigned)addr, (unsigned)len, vm_guest_buffer_reason_name(reason),
		        ns_check_load_site_name[site]);
		fflush(stderr);
	}
	return host;
}

/* Big-endian 32-bit load from a host pointer the helper already proved covers
 * all four bytes.  This replaces ReadMacInt32 on the armed path ONLY; it is the
 * same byte order, done against a translated pointer instead of a flat one. */
static inline uint32 ns_checkload_be32(const uint8 *p)
{
	return ((uint32)p[0] << 24) | ((uint32)p[1] << 16) |
	       ((uint32)p[2] << 8)  | (uint32)p[3];
}

/* Logical byte count of the 32-bit-zone heap block whose payload starts at p.
 *
 * WHY (technical).  The word at p-8 is the BLOCK size, header included; the
 * low byte of the word at p-12 (byte p-9) is the size correction.  The native
 * Memory Manager on the 9.2.2 arm defines GetHandleSize/GetPtrSize as
 * [p-8] - [p-9] - 12 (reference routine 00450590..00450624 in the preserved
 * PID63134 image) and writes the flags word as tag | (block - logical - 12)
 * (0044efe0 et al.); the classic 12-byte 32-bit zone header has the same
 * fields at the same payload-relative offsets.  The 16-byte native header adds
 * a back-link at p-16 but moves nothing above it.  CheckLoad used to take the
 * raw block size as its extent, so every bound derived from it ran
 * correction + 12 bytes past the resource and, on the 16-byte layout, covered
 * the entire next block header (back-link, flags, size, free link).
 *
 * WHY (plain).  We were told how big the box is and treated that as how much
 * is in it; the difference is exactly where the next box's label sits.
 *
 * The 24-bit mask is kept from the original code so this never yields more
 * than the old extent did; a block of 16 MiB or more therefore reads as a
 * smaller (or zero) logical size, which can only skip a patch.  A correction
 * larger than the block is inconsistent metadata and returns 0, which skips
 * every patch on that resource -- the same no-op CheckLoad already takes for
 * an empty one.  This establishes host-access extent only.  It does not
 * validate the heap: a corrupt block size that still exceeds 12 + correction
 * is believed, exactly as the guest's own GetHandleSize believes it, and the
 * caller's span resolution remains the backing bound.  *declared_out receives
 * the masked raw size for the upstream recognizers whose identity constants
 * (INIT 1, CODE 27) were recorded in that convention. */
uint32 ns_checkload_logical_size(uint32 flags_word, uint32 size_word, uint32 *declared_out)
{
	const uint32 declared = size_word & 0xffffff;
	const uint32 correction = flags_word & 0xff;
	if (declared_out)
		*declared_out = declared;
	if (declared < 12 + correction)
		return 0;
	return declared - 12 - correction;
}

/* The armed handle -> master pointer -> header words -> payload walk, shared by
 * check_load_invoc() and the 68k OP_CHECKLOAD EmulOp (#1954) so the two twins
 * cannot drift apart.  Returns true with the four outputs (p, logical size,
 * declared block size, payload) set when every span resolved; false means
 * "skip patching this resource", the bare `return` both callers already take
 * for a NULL handle or master pointer.  Caller must have checked h != 0 and
 * the gate.  The `sizeword` span now covers the flags and size words at
 * p-12..p-5 together, because the logical size needs both (see
 * ns_checkload_logical_size); the payload span is the LOGICAL extent, so a
 * resource whose header and data are host-backed is no longer refused merely
 * because the next block's header is not. */
bool ns_check_load_resolve(int site, uint32 type, uint32 h,
                           uint32 *p_out, uint32 *size_out, uint32 *declared_out,
                           unsigned char **payload_out)
{
	const uint8 *const h_host = ns_check_load_span(site, "handle", type, h, 4);
	if (h_host == NULL)
		return false;
	const uint32 p = ns_checkload_be32(h_host);
	if (p == 0)
		return false;
	/* p < 12 would make `p - 3 * 4` wrap the guest space.  Today that wrap is
	 * handed straight to a flat accessor; here it is simply not a resource. */
	if (p < 3 * 4)
		return false;
	const uint8 *const hdr_host = ns_check_load_span(site, "sizeword", type, p - 3 * 4, 8);
	if (hdr_host == NULL)
		return false;
	uint32 declared;
	const uint32 size = ns_checkload_logical_size(ns_checkload_be32(hdr_host),
	                                              ns_checkload_be32(hdr_host + 4), &declared);
	/* The COPY is the dangerous part, not the two word reads: CheckLoad scans
	 * `size` bytes from this pointer, so the whole span must be host-backed.
	 * len == 0 is refused by the helper by contract, so ask for the one byte
	 * the ROM-range test below in CheckLoad needs and let a zero-size resource
	 * take the same no-op path it takes today. */
	uint8 *staged = ns_check_load_stage(type, p, size);   /* NULL unless XLATE needs it */
	uint8 *const payload = staged ? staged
	                              : ns_check_load_span(site, "payload", type, p, size != 0 ? size : 1);
	if (payload == NULL)
		return false;
	*p_out = p;
	*size_out = size;
	*declared_out = declared;
	*payload_out = payload;
	return true;
}

#ifdef __BEOS__
static
#else
extern "C"
#endif
void check_load_invoc(uint32 type, int16 id, uint32 h)
{
 // Legacy/post-load thunks have no pre-load cookie. Keep them conservative.
 NsVMHybridLoadUnknown(type,"legacy-postload",id);
 check_load_invoc_with_vm_attempt(type,id,h,0);
}

void check_load_invoc_with_vm_attempt(uint32 type,int16 id,uint32 h,uint64_t vm_attempt)
{
 struct Abandon { uint64 token;~Abandon(){NsVMHybridLoadAbandon(token);} } abandon{vm_attempt};
	if (h == 0)
		return;

	/* The two branches RESOLVE; they do not call.  There is exactly ONE
	 * CheckLoad(type, id, ...) call site in this file on purpose: it carries the
	 * original resource EA and handle EA that #1575's source-derived control
	 * (tools/test_bootstack_resource_coupling.py, mutation "missing-native-handle")
	 * mutates to prove the coupling is still live.  That control requires its
	 * anchor to be unique, and rightly so -- with two call sites a mutation that
	 * blanked one would leave the other satisfying the control's regex, so the
	 * mutation would survive and the control would silently stop testing
	 * anything.  Do not reintroduce a second call site here; resolve into
	 * p/size/p_host and fall through. */
	uint32 p;
	uint32 size;
	uint32 declared_size;
	uint16 *p_host;

	if (ns_m18_hle_guest_buffer_xlate_on()) {
		uint8 *payload;
		if (!ns_check_load_resolve(NS_CHECKLOAD_SITE_NATIVE, type, h, &p, &size, &declared_size, &payload)) {
			ns_lodr_candidate_view(type,id,h,0,0,NULL,2,false);
			return;
		}
		p_host = (uint16 *)payload;
	} else {
		p = ReadMacInt32(h);
		if (p == 0)
			return;
		size = ns_checkload_logical_size(ReadMacInt32(p - 3 * 4), ReadMacInt32(p - 2 * 4), &declared_size);
		p_host = (uint16 *)Mac2HostAddr(p);
	}

	ns_lodr_candidate_view(type,id,h,p,size,p_host,2,ns_m18_hle_guest_buffer_xlate_on());
	CheckLoad(type, id, p_host, size, declared_size, p, h, vm_attempt);
	ns_check_load_stage_commit();
}

#ifdef __BEOS__
static
#else
extern "C"
#endif
void named_check_load_invoc(uint32 type, uint32 name, uint32 h)
{
 NsVMHybridLoadUnknown(type,"named"); // A name does not prove numeric ptch identity.
	if (h == 0)
		return;

	/* Same shape as check_load_invoc above: the branches resolve, and there is a
	 * single call site at the bottom. */
	uint32 p;
	uint32 size;
	const char *name_host;
	uint8 *p_host;

	if (ns_m18_hle_guest_buffer_xlate_on()) {
		const uint8 *const h_host = ns_check_load_span(NS_CHECKLOAD_SITE_NATIVE, "handle", type, h, 4);
		if (h_host == NULL)
			return;
		p = ns_checkload_be32(h_host);
		if (p == 0)
			return;
		if (p < 3 * 4)
			return;
		const uint8 *const hdr_host = ns_check_load_span(NS_CHECKLOAD_SITE_NATIVE, "sizeword", type, p - 3 * 4, 8);
		if (hdr_host == NULL)
			return;
		size = ns_checkload_logical_size(ns_checkload_be32(hdr_host), ns_checkload_be32(hdr_host + 4), NULL);
		/* `name` is a guest Pascal string that CheckLoad dereferences flat as
		 * well (it reads name[0] as the length and then the body), so it is the
		 * same class and is resolved the same way: one byte for the length, then
		 * the whole 1 + len string.  Two calls, because the length itself lives
		 * in guest memory and we will not read it through a flat accessor to
		 * decide how much to resolve. */
		const uint8 *const name_len_host = ns_check_load_span(NS_CHECKLOAD_SITE_NATIVE, "namelen", type, name, 1);
		if (name_len_host == NULL)
			return;
		uint8 *const name_span =
			ns_check_load_span(NS_CHECKLOAD_SITE_NATIVE, "name", type, name, 1u + (uint32)name_len_host[0]);
		if (name_span == NULL)
			return;
		uint8 *const payload = ns_check_load_span(NS_CHECKLOAD_SITE_NATIVE, "payload", type, p, size != 0 ? size : 1);
		if (payload == NULL)
			return;
		name_host = (const char *)name_span;
		p_host = payload;
	} else {
		p = ReadMacInt32(h);
		if (p == 0)
			return;
		size = ns_checkload_logical_size(ReadMacInt32(p - 3 * 4), ReadMacInt32(p - 2 * 4), NULL);
		name_host = (const char *)Mac2HostAddr(name);
		p_host = Mac2HostAddr(p);
	}

	CheckLoad(type, name_host, p_host, size);
	ns_check_load_stage_commit();   /* #2847 B-prime: no-op unless the payload was staged */
}

#ifdef __BEOS__
static asm void **get_resource(register uint32 type, register int16 id)
{
	// Create stack frame
	mflr	r0
	stw		r0,8(r1)
	stwu	r1,-(56+12)(r1)

	// Save type/ID
	stw		r3,56(r1)
	stw		r4,56+4(r1)

	// Call old routine
	lwz		r0,XLM_GET_RESOURCE
	lwz		r2,XLM_RES_LIB_TOC
	mtctr	r0
	bctrl
	lwz		r2,XLM_TOC		// Get TOC
	stw		r3,56+8(r1)		// Save handle

	// Call CheckLoad
	lwz		r3,56(r1)
	lwz		r4,56+4(r1)
	lwz		r5,56+8(r1)
	bl		check_load_invoc
	lwz		r3,56+8(r1)		// Restore handle

	// Return to caller
	lwz		r0,56+12+8(r1)
	mtlr	r0
	addi	r1,r1,56+12
	blr
}

static asm void **get_1_resource(register uint32 type, register int16 id)
{
	// Create stack frame
	mflr	r0
	stw		r0,8(r1)
	stwu	r1,-(56+12)(r1)

	// Save type/ID
	stw		r3,56(r1)
	stw		r4,56+4(r1)

	// Call old routine
	lwz		r0,XLM_GET_1_RESOURCE
	lwz		r2,XLM_RES_LIB_TOC
	mtctr	r0
	bctrl
	lwz		r2,XLM_TOC		// Get TOC
	stw		r3,56+8(r1)		// Save handle

	// Call CheckLoad
	lwz		r3,56(r1)
	lwz		r4,56+4(r1)
	lwz		r5,56+8(r1)
	bl		check_load_invoc
	lwz		r3,56+8(r1)		// Restore handle

	// Return to caller
	lwz		r0,56+12+8(r1)
	mtlr	r0
	addi	r1,r1,56+12
	blr
}

static asm void **get_ind_resource(register uint32 type, register int16 index)
{
	// Create stack frame
	mflr	r0
	stw		r0,8(r1)
	stwu	r1,-(56+12)(r1)

	// Save type/index
	stw		r3,56(r1)
	stw		r4,56+4(r1)

	// Call old routine
	lwz		r0,XLM_GET_IND_RESOURCE
	lwz		r2,XLM_RES_LIB_TOC
	mtctr	r0
	bctrl
	lwz		r2,XLM_TOC		// Get TOC
	stw		r3,56+8(r1)		// Save handle

	// Call CheckLoad
	lwz		r3,56(r1)
	lwz		r4,56+4(r1)
	lwz		r5,56+8(r1)
	bl		check_load_invoc
	lwz		r3,56+8(r1)		// Restore handle

	// Return to caller
	lwz		r0,56+12+8(r1)
	mtlr	r0
	addi	r1,r1,56+12
	blr
}

static asm void **get_1_ind_resource(register uint32 type, register int16 index)
{
	// Create stack frame
	mflr	r0
	stw		r0,8(r1)
	stwu	r1,-(56+12)(r1)

	// Save type/index
	stw		r3,56(r1)
	stw		r4,56+4(r1)

	// Call old routine
	lwz		r0,XLM_GET_1_IND_RESOURCE
	lwz		r2,XLM_RES_LIB_TOC
	mtctr	r0
	bctrl
	lwz		r2,XLM_TOC		// Get TOC
	stw		r3,56+8(r1)		// Save handle

	// Call CheckLoad
	lwz		r3,56(r1)
	lwz		r4,56+4(r1)
	lwz		r5,56+8(r1)
	bl		check_load_invoc
	lwz		r3,56+8(r1)		// Restore handle

	// Return to caller
	lwz		r0,56+12+8(r1)
	mtlr	r0
	addi	r1,r1,56+12
	blr
}

static asm void **r_get_resource(register uint32 type, register int16 id)
{
	// Create stack frame
	mflr	r0
	stw		r0,8(r1)
	stwu	r1,-(56+12)(r1)

	// Save type/ID
	stw		r3,56(r1)
	stw		r4,56+4(r1)

	// Call old routine
	lwz		r0,XLM_R_GET_RESOURCE
	lwz		r2,XLM_RES_LIB_TOC
	mtctr	r0
	bctrl
	lwz		r2,XLM_TOC		// Get TOC
	stw		r3,56+8(r1)		// Save handle

	// Call CheckLoad
	lwz		r3,56(r1)
	lwz		r4,56+4(r1)
	lwz		r5,56+8(r1)
	bl		check_load_invoc
	lwz		r3,56+8(r1)		// Restore handle

	// Return to caller
	lwz		r0,56+12+8(r1)
	mtlr	r0
	addi	r1,r1,56+12
	blr
}

static asm void **get_named_resource(register uint32 type, register uint32 name)
{
	// Create stack frame
	mflr	r0
	stw		r0,8(r1)
	stwu	r1,-(56+12)(r1)

	// Save type/ID
	stw		r3,56(r1)
	stw		r4,56+4(r1)

	// Call old routine
	lwz		r0,XLM_GET_NAMED_RESOURCE
	lwz		r2,XLM_RES_LIB_TOC
	mtctr	r0
	bctrl
	lwz		r2,XLM_TOC		// Get TOC
	stw		r3,56+8(r1)		// Save handle

	// Call CheckLoad
	lwz		r3,56(r1)
	lwz		r4,56+4(r1)
	lwz		r5,56+8(r1)
	bl		named_check_load_invoc
	lwz		r3,56+8(r1)		// Restore handle

	// Return to caller
	lwz		r0,56+12+8(r1)
	mtlr	r0
	addi	r1,r1,56+12
	blr
}

static asm void **get_1_named_resource(register uint32 type, register uint32 name)
{
	// Create stack frame
	mflr	r0
	stw		r0,8(r1)
	stwu	r1,-(56+12)(r1)

	// Save type/ID
	stw		r3,56(r1)
	stw		r4,56+4(r1)

	// Call old routine
	lwz		r0,XLM_GET_1_NAMED_RESOURCE
	lwz		r2,XLM_RES_LIB_TOC
	mtctr	r0
	bctrl
	lwz		r2,XLM_TOC		// Get TOC
	stw		r3,56+8(r1)		// Save handle

	// Call CheckLoad
	lwz		r3,56(r1)
	lwz		r4,56+4(r1)
	lwz		r5,56+8(r1)
	bl		named_check_load_invoc
	lwz		r3,56+8(r1)		// Restore handle

	// Return to caller
	lwz		r0,56+12+8(r1)
	mtlr	r0
	addi	r1,r1,56+12
	blr
}
#else
// Routines in asm_linux.S
extern "C" void get_resource(void);
extern "C" void get_1_resource(void);
extern "C" void get_ind_resource(void);
extern "C" void get_1_ind_resource(void);
extern "C" void r_get_resource(void);
extern "C" void get_named_resource(void);
extern "C" void get_1_named_resource(void);
#endif

void PatchNativeResourceManager(void)
{
	D(bug("PatchNativeResourceManager\n"));

	// Patch native GetResource()
	uint32 upp = ReadMacInt32(0x1480);
	if ((upp & 0xffc00000) == ROMBase)
		return;
	uint32 tvec = ReadMacInt32(upp + 5 * 4);
	D(bug(" GetResource() entry %08x, TOC %08x\n", ReadMacInt32(tvec), ReadMacInt32(tvec + 4)));
	WriteMacInt32(XLM_RES_LIB_TOC, ReadMacInt32(tvec + 4));
	WriteMacInt32(XLM_GET_RESOURCE, ReadMacInt32(tvec));
#if EMULATED_PPC
	WriteMacInt32(tvec, NativeFunction(NATIVE_GET_RESOURCE));
#else
#ifdef __BEOS__
	uint32 *tvec2 = (uint32 *)get_resource;
	WriteMacInt32(tvec, tvec2[0]);
	WriteMacInt32(tvec + 4, tvec2[1]);
#else
	WriteMacInt32(tvec, (uint32)get_resource);
#endif
#endif

	// Patch native Get1Resource()
	upp = ReadMacInt32(0x0e7c);
	tvec = ReadMacInt32(upp + 5 * 4);
	D(bug(" Get1Resource() entry %08x, TOC %08x\n", ReadMacInt32(tvec), ReadMacInt32(tvec + 4)));
	WriteMacInt32(XLM_GET_1_RESOURCE, ReadMacInt32(tvec));
#if EMULATED_PPC
	WriteMacInt32(tvec, NativeFunction(NATIVE_GET_1_RESOURCE));
#else
#ifdef __BEOS__
	tvec2 = (uint32 *)get_1_resource;
	WriteMacInt32(tvec, tvec2[0]);
	WriteMacInt32(tvec + 4, tvec2[1]);
#else
	WriteMacInt32(tvec, (uint32)get_1_resource);
#endif
#endif

	// Patch native GetIndResource()
	upp = ReadMacInt32(0x1474);
	tvec = ReadMacInt32(upp + 5 * 4);
	D(bug(" GetIndResource() entry %08x, TOC %08x\n", ReadMacInt32(tvec), ReadMacInt32(tvec + 4)));
	WriteMacInt32(XLM_GET_IND_RESOURCE, ReadMacInt32(tvec));
#if EMULATED_PPC
	WriteMacInt32(tvec, NativeFunction(NATIVE_GET_IND_RESOURCE));
#else
#ifdef __BEOS__
	tvec2 = (uint32 *)get_ind_resource;
	WriteMacInt32(tvec, tvec2[0]);
	WriteMacInt32(tvec + 4, tvec2[1]);
#else
	WriteMacInt32(tvec, (uint32)get_ind_resource);
#endif
#endif

	// Patch native Get1IndResource()
	upp = ReadMacInt32(0x0e38);
	tvec = ReadMacInt32(upp + 5 * 4);
	D(bug(" Get1IndResource() entry %08x, TOC %08x\n", ReadMacInt32(tvec), ReadMacInt32(tvec + 4)));
	WriteMacInt32(XLM_GET_1_IND_RESOURCE, ReadMacInt32(tvec));
#if EMULATED_PPC
	WriteMacInt32(tvec, NativeFunction(NATIVE_GET_1_IND_RESOURCE));
#else
#ifdef __BEOS__
	tvec2 = (uint32 *)get_1_ind_resource;
	WriteMacInt32(tvec, tvec2[0]);
	WriteMacInt32(tvec + 4, tvec2[1]);
#else
	WriteMacInt32(tvec, (uint32)get_1_ind_resource);
#endif
#endif

	// Patch native RGetResource()
	upp = ReadMacInt32(0x0e30);
	tvec = ReadMacInt32(upp + 5 * 4);
	D(bug(" RGetResource() entry %08x, TOC %08x\n", ReadMacInt32(tvec), ReadMacInt32(tvec + 4)));
	WriteMacInt32(XLM_R_GET_RESOURCE, ReadMacInt32(tvec));
#if EMULATED_PPC
	WriteMacInt32(tvec, NativeFunction(NATIVE_R_GET_RESOURCE));
#else
#ifdef __BEOS__
	tvec2 = (uint32 *)r_get_resource;
	WriteMacInt32(tvec, tvec2[0]);
	WriteMacInt32(tvec + 4, tvec2[1]);
#else
	WriteMacInt32(tvec, (uint32)r_get_resource);
#endif
#endif

	// GetNamedResource()/Get1NamedResource() are not patched here.
	//
	// Audit note (2026-04-22): Prince of Persia crashes reproducibly while
	// this function is dereferencing the GetNamedResource transition vector.
	// The faulting native PC lands on the ReadMacInt32(tvec) load in this
	// block, so keep the older GetResource/Get1Resource/GetIndResource/
	// Get1IndResource/RGetResource hooks, but leave the named-resource
	// variants untouched until we have a verified Mixed Mode layout for the
	// low-memory globals at 0x1484 and 0x0e80 on this ROM/OS path.
}
