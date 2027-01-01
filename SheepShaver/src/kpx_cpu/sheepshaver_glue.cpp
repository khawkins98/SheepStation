/*
 *  sheepshaver_glue.cpp - Glue Kheperix CPU to SheepShaver CPU engine interface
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

#include "sysdeps.h"
#include "cpu_emulation.h"
#include "process_census_entry_diag.h"
#include "main.h"
#include "../guest_ptr_bounds.h"   // #1179: guest_ptr_ok/guest_range_ok floor the RAMBase==0 null gap
#include "guest_fetch_fault.h"     // #1884: name a fatal fault that is the interpreter fetch of pc
#include "past_ram_unassigned.h"   // #2620: unbacked past-RAM JIT access -> unassigned (read 0)

// #82: non-perturbing system-zone/free-block-tree dump (defined in ppc-cpu.cpp),
// called from the SIGSEGV crash path here (atexit is skipped on a signal).
extern "C" void ns_m18_zone_dump_now(void);
#include "prefs.h"
#include "xlowmem.h"
#include "emul_op.h"
#include "vm_shadow_map.h"
#include "rom_patches.h"
#include "rsrc_patches.h"
#include "nw_vm_page_coord_recipe.h"	// #1151: family-pinned NK VM page-coordination windows
#include "nw_vm_provider_page_policy.h"	// #1947 F2: provider-page seam skip at RAMBase 0
#include "macos_util.h"
#include "machine_profile.h"
#include "vm_sleep.h"
#include "cpu_mmu_snapshot.h"
#include "vm_snapshot_runtime.h"
#include "ns_sysinfo_prefix.h"
#include "newworld_ram_capacity.h"
#include "pseudo_kernel.h"   /* #2847 PK-0 */
#include "mmio_bus.h"
#include "dev_via6522.h"
#include "dev_cuda.h"
#include "dev_openpic.h"   // W2-3: crash-path [PIC] stats (registered-instance formatters)
#include "virt_clock.h"
#include "event_sched.h"
#include "exc_core.h"
#include "ppc_encode.h"
#include "exc_entry_plan.h"
#include "wp4_ext_trial.h"
#include "wp4_dec_frame.h"
#include "wp4_context_native.h"
#include "ns_saverec_return.h"
#include "exc_inject.h"	// NS_M18 S3 T2: host->NK EXT-injection shim
#include "nk_phys_read.h"	// Checked physical SPRG3 slot reader for sc/DEC/EXT
#include "host_ext_input.hpp"
#include "nk_dr_boundary_observer.h"
#include "nk_kdp.h"	// NS_M18 S3: ns_nk_live_kdp_base (used by the DEC re-point + EXT/SC/PROGRAM)
#include "ns_contract_tripwire.h"	// #2927 WP2: NS_CONTRACT_TRIPWIRE counters
#include "ns_wp3_phase.h"
#include "ns_wp3_line_witness.h"
#include "ns_wp3.h"	// #2927 WP3 DEC copy and exception-entry selectors
#include "guest_xlate.h"
#include "opengl_spike.h"
#include "gfxaccel.h"
#include "ns_architecture.h"
#include "ns_kdp_inforec_alias.h"
#include "ns_irp_redirect.h"
#include "ns_wp3_trap_latch.h"	// #3116/#3220 WP3 change-driven program-trap arm
#include "ns_wp3_rfi_latch.h"	// #3116/#3220 WP3 opt-in latched real-mode RFI fast path
#include "paged_mmu_live.h"	// #436: diagnostic PPC logical-low translation census
#include "host_mapping_probe.h"	// #2927: NS_SAVEREC_DEPTH vets the host page before reading
#include "paged_mmu.h"
#include "guest_data_mmu_live_platform.h"
#include "guest_data_mmu.hpp"
#include "guest_isi_live.h"
#include "guest_vec_route.h"	// foreign-realm physical vector entry (NS_EXC_GUEST_VECTORS)
#include "opcode_test_authority.h"
#include "guest_instruction_jit_live.h"
#include "rom_identity_digest.hpp"
#include "fresh_placement_history.hpp"
#include "trampoline_loader.h"	// NS_M18 S2b T1: staged-asset MacOS.elf loader
#include "core99_native_execution_live.hpp"
#include "nvram_native_wire.h"
#include "trampoline_ofci_shim.h"	// NS_M18 S2b T2: guest-callable r5 OF-CI marshalling shim
#include "openfirmware_ci.h"	// NS_M18 S2b T4: OF-CI callback + Core99 DT context

extern "C" void ns_rpc_schedule_guest_hibernate(uint32_t delay_ms);
static constexpr uint16 M68K_GUEST_HIBERNATE_OPCODE = 0xfe7fu;
static constexpr uint32 NS_GUEST_HIBERNATE_MAGIC = 0x4e534842u;    /* 'NSHB' */
static constexpr uint32 NS_GUEST_HIBERNATE_REPLY_OK = 0x4e534f4bu; /* 'NSOK' */
#include "ofci_claim_epoch_observer.h"
#include "nk_integrity_observer.h"
#include "nk_window_guard.h"          // #1882: NS_M18_NK_WINDOW_GUARD planning/classification
#include "ramtop_band_guard.h"        // #2011: NS_M18_RAMTOP_BAND_GUARD planning/classification
#include "ns_jit_flush_gap.h"         // #2967: NS_JIT_FLUSH_GAP_CENSUS (default off)
extern "C" void ns_ofci_ata_epoch_reset(void);
#include "trampoline_ofci_backends.h"	// NS_M18 S2b T4: pinned call-method backends
#include "ns_exit_dumps.h"           // #1366: native-op thunk-entry census
#include "ns_ram_handoff.h"
#include "ns_ram_producer.h"
#include "ns_boot_phase.h"            // #536: gated host-monotonic semantic timeline
#include "ns_chrp_transition_observer.h" // #1516 later authenticated phase witness
#include "ns_detlog.h"                // #1953: ns_detlog_cpu_here (NS_DETLOG, default off)
#include "phase_ledger_widths.h"
#include "block-alloc.hpp"
#include "sigsegv.h"
#include "vm_alloc.h"
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
#include "cpu/jit/aarch64/ppc-jit.h"
#endif
#include "cpu/ppc/ppc-cpu.hpp"
#include "cpu/ppc/ns_exc_ring.h"        /* NS_EXC_RING core (default off) */
#include "cpu/ppc/ns_exc_ring_hook.h"   /* NS_EXC_RING call-site hooks */
#include "sc_sprg3_route.h"   /* NK sc entry via [SPRG3+0x30] (default on; NS_EXC_SC_VIA_SPRG3=0 escapes) */
#include <new>
#include "cpu/ppc/ppc-operations.hpp"
#include "cpu/ppc/ppc-instructions.hpp"
#include "cpu/jit/jit_sfx_queue_capsule_state.h"
#include "thunks.h"
#include "audio.h"
#include "audio_defs.h"
#include "webcam.h"
#include "audio_awacs_dispatch.h"
#include "vm_guest_buffer.h"
#include "ns_bootstack_handle_slot_read.h"

// CPU-thread only; one RTS plus at most 131 explicitly requested query windows.
// This is observer state, outside the JIT's architectural register layout.
static NSProcessCensusEntryDiagState ns_pcdiag;
static unsigned ns_pcdiag_kind, ns_pcdiag_sequence, ns_pcdiag_selector;
static unsigned ns_pcdiag_result_stack_bytes = 2;
static void ns_pcdiag_fault_prepare(uint32 sp);

// Used for NativeOp trampolines
#include "video.h"
#include "name_registry.h"
#include "serial.h"
#include "ether.h"
#include "ether_defs.h"
#include "timer.h"
#include "ns_icount.h"   /* #1951: per-vector ICOUNT= field in the opcode-harness REGDUMP */

#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <string.h>
#include <atomic>
#include <sched.h>   /* #2985 sched_yield in ns_cpu_unpublish_and_quiesce */
#include <pthread.h> /* #2985 residue: NS_CPU_THREAD_ASSERT owner thread (debug builds) */
#include <time.h>    /* #2985 residue: nanosleep backoff in ns_cpu_unpublish_and_quiesce */
#include <mutex>
#include <string>
#include <thread>    /* #2975 NS_TEST_HOST_QUIT_DEPTH fixture's requester thread */
#include <utility>
#include <sys/mman.h>
#if !defined(_WIN32)
#include <sys/shm.h>
#endif
#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>

#if defined(__aarch64__)
#include "vm_data_realm.h"
/* Sized NS_VM_DATA_REALM_KINDS (6) since #2871 retired dead VM_DATA_IRP_DIRECT; the
 * fixture below still reports only the five verdicts this lane can produce. */
extern "C" volatile uint64_t ns_canonical_scalar_realm_counts[NS_VM_DATA_REALM_KINDS];
#endif
/* Fatal guest faults must remain non-zero on every Unix host; the definition
 * lives in main_unix.cpp and is not a Mach-specific facility. */
extern "C" void NSSetFatalExitCode(int code);
#if defined(__APPLE__)
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <mach/thread_status.h>
#include <mach-o/dyld.h>
#include "a64_mmio_decode.h"   /* NS_M18_EDP_FASTMEM: decode the faulting arm64 arena load/store */
#endif
/* NS_M18 D2 (#112): the 68k emulator's NATMEM_EMU base (main_unix.cpp). When
 * non-zero (HEAVY arena), 68k memory reads go through this aliased view; a
 * region mapped after ns_m18_build_natmem_emu() must be explicitly aliased
 * into it or the 68k DR faults dereferencing it. */
extern "C" uint64 ns_m18_natmem_emu_base;
/* #1621 S1a witnesses (ppc-execute.cpp; NS_M18_BLUE_VIEW set, either value). */
extern "C" volatile uint32_t ns_s1_receipts;
extern "C" volatile uint32_t ns_s1_requested;
extern "C" void ns_s1_try_activate(void);
extern "C" void ns_s1_note_resume_write(void);
extern "C" void ns_s1_note_exec_return(uint32_t fault_pc);
extern "C" uint32_t ns_nk_usable_top;   /* #1621 T14, ppc-execute.cpp */

/* #1586: production adapters for the bounded, fail-closed slot reader. */
static bool ns_bootstack_slot_is_mmio(void *, uint32 ea) { return vm_is_mmio(ea); }
static uintptr_t ns_bootstack_slot_resolve(void *, uint32 ea)
{
	return (uintptr_t)vm_do_get_real_address(ea);
}
static bool ns_bootstack_slot_copy(void *, uintptr_t host, uint8 *out, size_t size)
{
#if defined(__APPLE__) && defined(__MACH__)
	mach_vm_size_t copied = 0;
	return mach_vm_read_overwrite(mach_task_self(), (mach_vm_address_t)host, size,
	        (mach_vm_address_t)(uintptr_t)out, &copied) == KERN_SUCCESS && copied == size;
#else
	(void)host; (void)out; (void)size;
	return false;
#endif
}
static bool ns_bootstack_read_handle_slot(uint32 ea, uint32 *out)
{
	return NsBootStackReadHandleSlotBounded(ea, out, 0,
	        ns_bootstack_slot_is_mmio, ns_bootstack_slot_resolve,
	        ns_bootstack_slot_copy);
}
#ifdef HAVE_MALLOC_H
#include <malloc.h>
#endif

/* MAP_FIXED_NOREPLACE is a Linux-only mmap flag (Linux >= 4.17). macOS and
   other BSDs lack it. Define it as a no-op (0) so the fixed-address hint is
   simply ignored; without MAP_FIXED the address hint becomes advisory-only
   and the kernel may place the mapping elsewhere.  The caller's retry-and-
   validate logic (low-4GB check) handles any mismatch, so behaviour is
   unchanged. */
#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0
#endif

#ifdef USE_SDL_VIDEO
#include "my_sdl.h"
#endif

#if ENABLE_MON
#include "mon.h"
#include "mon_disass.h"
#endif

#define DEBUG 0
#include "debug.h"

extern "C" {
#include "dis-asm.h"
}

/* The native AWACS bridge replaces only the PlaySourceBuffer leaf and lets the
 * original dispatcher handle every other selector.  Count that exact boundary
 * under the shared audio census: a silent SDL mixer does not tell us whether
 * the guest never submitted native audio or whether our replacement rejected
 * its descriptor.  Keep a bounded selector table rather than logging each call,
 * because game audio dispatch is frequent enough for tracing to change timing. */
static bool g_audio_awacs_census_registered = false;
static uint64 g_audio_awacs_dispatches = 0;
static uint64 g_audio_awacs_selectors[0x220] = {};
static uint64 g_audio_awacs_selector_overflow = 0;
static uint64 g_audio_awacs_play_accepted = 0;
static uint64 g_audio_awacs_play_rejected = 0;
static uint64 g_audio_awacs_play_passthrough = 0;
static uint64 g_audio_awacs_hle_dispatches = 0;
static uint64 g_audio_awacs_callback_probe_calls = 0;
static uint32 g_audio_awacs_callback_probe_code = 0;
static uint32 g_audio_awacs_callback_probe_toc = 0;
static uint32 g_audio_awacs_callback_probe_return = 0;
static uint32 g_audio_awacs_callback_probe_pb = 0;
static uint32 g_audio_awacs_callback_probe_frames = 0;
static uint32 g_audio_awacs_callback_probe_buffer = 0;
static bool g_audio_awacs_callback_probe_enqueued = false;
/* AWACS moreRtn / completionRtn wrappers (#992, #3573). The native driver
 * remains responsible for clocking the guest's callback chain; bounded 68k or
 * PPC wrappers mirror callback-produced PCM to SDL from a legal context and
 * witness completionRtn without double-enqueueing stale buffers. */
static_assert(AUDIO_AWACS_SCD_SAMPLE_COUNT == scd_sampleCount,
              "audio_awacs_dispatch.h scd_sampleCount mismatch");
static_assert(AUDIO_AWACS_SCD_BUFFER == scd_buffer,
              "audio_awacs_dispatch.h scd_buffer mismatch");
extern "C" uint32 ns_sheepmem_data_base;
extern "C" uint32 ns_sheepmem_data_size;

struct AudioAwacsRefillWrapper {
	uint32 original;
	uint32 wrapper;
	bool is_refill;
};
static AudioAwacsRefillWrapper
	g_audio_awacs_refill_wrappers[AUDIO_AWACS_REFILL_WRAPPER_MAX] = {};
static unsigned g_audio_awacs_refill_wrapper_count = 0;
static uint64 g_audio_awacs_refill_wrapped = 0;
static uint64 g_audio_awacs_refill_wrapper_dropped = 0;
static uint64 g_audio_awacs_completion_wrapped = 0;
static AudioAwacsCallbackStats g_audio_awacs_callback_stats = {};
static bool audio_awacs_guest_word_readable(uint32 address, uint32 length);

static bool audio_awacs_mem_readable(void *, uint32_t addr, uint32_t len)
{
	return vm_guest_buffer_host_access_ex(
		addr, len, VMGB_ACCESS_READ, nullptr, nullptr, nullptr) != nullptr;
}

static bool audio_awacs_mem_writable(void *, uint32_t addr, uint32_t len)
{
	return vm_guest_buffer_host_access_ex(
		addr, len, VMGB_ACCESS_WRITE, nullptr, nullptr, nullptr) != nullptr;
}

static bool audio_awacs_mem_read_bytes(void *, uint32_t addr, void *out, uint32_t len)
{
	const uint8_t *host = vm_guest_buffer_host_access_ex(
		addr, len, VMGB_ACCESS_READ, nullptr, nullptr, nullptr);
	if (!host)
		return false;
	memcpy(out, host, len);
	return true;
}

static AudioAwacsMemoryOps audio_awacs_mem_ops(void)
{
	AudioAwacsMemoryOps ops;
	ops.paged_mmu_active = g_paged_mmu_active;
	ops.min_valid_addr = 0x100u;
	ops.ram_base = RAMBase;
	ops.ram_size = RAMSize;
	ops.rom_base = ROMBase;
	ops.rom_area_size = ROMBase ? ROM_AREA_SIZE : 0u;
	ops.sheepmem_base = ns_sheepmem_data_base;
	ops.sheepmem_size = ns_sheepmem_data_size;
	ops.is_readable_page = audio_awacs_mem_readable;
	ops.is_writable_page = audio_awacs_mem_writable;
	ops.read_bytes = audio_awacs_mem_read_bytes;
	return ops;
}

static bool audio_awacs_refill_enabled(void)
{
	/* NewWorld default ON after the timescale-1 lifecycle gate and a human-audible
	 * CoreAudio arm. Exact "0" remains a recovery opt-out for an uncharacterized
	 * guest callback; legacy profiles retain their historical default unless the
	 * treatment is explicitly requested. */
	static const bool enabled = [] {
		const char *value = getenv("NS_M18_AUDIO_REFILL");
		return value && *value ? strcmp(value, "0") != 0
		                       : MachineProfileIsNewWorld();
	}();
	return enabled;
}

static void audio_awacs_put_be32(uint8 *p, uint32 value)
{
	audio_awacs_store_be32(static_cast<uint8_t *>(p), static_cast<uint32_t>(value));
}

static uint32 audio_awacs_wrap_callback(uint32 original, bool is_refill)
{
	for (unsigned i = 0; i < g_audio_awacs_refill_wrapper_count; ++i) {
		if (g_audio_awacs_refill_wrappers[i].wrapper == original)
			return g_audio_awacs_refill_wrappers[i].wrapper;
		if (g_audio_awacs_refill_wrappers[i].original == original &&
		    g_audio_awacs_refill_wrappers[i].is_refill == is_refill)
			return g_audio_awacs_refill_wrappers[i].wrapper;
	}
	if (g_audio_awacs_refill_wrapper_count >= AUDIO_AWACS_REFILL_WRAPPER_MAX)
		return 0;

	const AudioAwacsMemoryOps ops = audio_awacs_mem_ops();
	AudioAwacsCallbackInfo info;
	const AudioAwacsCallbackKind kind =
		audio_awacs_classify_callback(original, ops, &info);
	if (kind == AudioAwacsCallbackKind::None ||
	    kind == AudioAwacsCallbackKind::Invalid)
		return 0;

	const uint32 tag_true = is_refill
		? AUDIO_AWACS_REFILL_EMUL_TAG
		: AUDIO_AWACS_COMPLETION_EMUL_TAG;
	const uint32 tag_false = is_refill
		? AUDIO_AWACS_REFILL_EMPTY_TAG
		: AUDIO_AWACS_COMPLETION_EMPTY_TAG;

	uint32 wrapper = 0;
	if (kind == AudioAwacsCallbackKind::PpcTVector) {
		uint32 words[AUDIO_AWACS_PPC_WRAPPER_WORDS];
		audio_awacs_encode_ppc_wrapper(
			words, info.ppc_code, info.ppc_toc, tag_true,
			NativeOpcode(NATIVE_AUDIO_REFILL));
		uint8 be_code[AUDIO_AWACS_PPC_WRAPPER_WORDS * 4];
		for (size_t i = 0; i < AUDIO_AWACS_PPC_WRAPPER_WORDS; ++i)
			audio_awacs_put_be32(be_code + i * 4, words[i]);
		const uint32 base = SheepMem::ReserveProc(sizeof(be_code) + 8);
		const uint32 tvect = base + sizeof(be_code);
		Host2Mac_memcpy(base, be_code, sizeof(be_code));
		WriteMacInt32(tvect + 0, base);
		WriteMacInt32(tvect + 4, 0);
		FlushCodeCache(base, base + sizeof(be_code) + 8);
		wrapper = tvect;
	} else if (kind == AudioAwacsCallbackKind::MixedModeRD &&
	           info.rd_has_simple_ppc_tvector) {
		uint8 rd[32];
		if (!audio_awacs_read_bytes(original, rd, sizeof(rd), ops))
			return 0;
		uint32 words[AUDIO_AWACS_PPC_WRAPPER_WORDS];
		audio_awacs_encode_ppc_wrapper(
			words, info.ppc_code, info.ppc_toc, tag_true,
			NativeOpcode(NATIVE_AUDIO_REFILL));
		uint8 be_code[AUDIO_AWACS_PPC_WRAPPER_WORDS * 4];
		for (size_t i = 0; i < AUDIO_AWACS_PPC_WRAPPER_WORDS; ++i)
			audio_awacs_put_be32(be_code + i * 4, words[i]);
		const uint32 base = SheepMem::ReserveProc(sizeof(be_code) + 8 + sizeof(rd));
		const uint32 tvect = base + sizeof(be_code);
		const uint32 rd_addr = tvect + 8;
		Host2Mac_memcpy(base, be_code, sizeof(be_code));
		WriteMacInt32(tvect + 0, base);
		WriteMacInt32(tvect + 4, 0);
		audio_awacs_put_be32(rd + 20, tvect);
		Host2Mac_memcpy(rd_addr, rd, sizeof(rd));
		FlushCodeCache(base, base + sizeof(be_code) + 8 + sizeof(rd));
		wrapper = rd_addr;
	} else {
		// Raw 68k callbacks (and non-simple Mixed Mode RDs, which 68k jsr
		// dispatches through the 0xAAFE trap) use the 68k Pascal wrapper.
		uint8 code[AUDIO_AWACS_68K_WRAPPER_BYTES];
		audio_awacs_encode_68k_wrapper(
			code, original, tag_true, tag_false,
			M68K_EMUL_OP_AUDIO_DISPATCH);
		wrapper = SheepMem::ReserveProc(sizeof(code));
		Host2Mac_memcpy(wrapper, code, sizeof(code));
		FlushCodeCache(wrapper, wrapper + sizeof(code));
	}

	g_audio_awacs_refill_wrappers[g_audio_awacs_refill_wrapper_count++] =
		{original, wrapper, is_refill};
	return wrapper;
}

[[maybe_unused]] static uint32 audio_awacs_refill_wrapper(uint32 original)
{
	return audio_awacs_wrap_callback(original, true);
}

static bool audio_awacs_enqueue_cb(void *, uint32_t sound_data)
{
	return audio_enqueue_native_buffer(sound_data);
}

static uint32_t audio_awacs_rewrap_resolve_cb(void *, uint32_t original, bool is_refill)
{
	return audio_awacs_wrap_callback(original, is_refill);
}

static bool audio_awacs_rewrap_write_cb(void *, uint32_t addr, uint32_t value)
{
	WriteMacInt32(addr, value);
	return true;
}

static bool audio_awacs_handle_callback_op(
    uint32 tag, uint32 pb_cell, bool bool_result_known, bool bool_result)
{
	if (!audio_awacs_refill_enabled())
		return false;
	const AudioAwacsCallbackRewrapOps rewrap = {
		nullptr, audio_awacs_rewrap_resolve_cb, audio_awacs_rewrap_write_cb
	};
	return audio_awacs_dispatch_callback_op(
		tag, pb_cell, bool_result_known, bool_result,
		audio_awacs_mem_ops(), audio_awacs_enqueue_cb, nullptr,
		&g_audio_awacs_callback_stats, &rewrap);
}

bool AudioNativeRefillEmulOp(uint32 tag, uint32 pb_cell)
{
	return audio_awacs_handle_callback_op(tag, pb_cell, false, false);
}

/* Guest-range guard for AWACS dispatch and census reads. Uses page-wise MMU
 * translation under VM-on (including valid logical addresses >= RAMSize) and
 * explicit RAM/ROM/SheepMem bounds when MMU is inactive. */
static bool audio_awacs_guest_word_readable(uint32 address, uint32 length)
{
	return audio_awacs_span_ok(address, length, false, audio_awacs_mem_ops());
}

static bool audio_awacs_guest_word_writable(uint32 address, uint32 length)
{
	return audio_awacs_span_ok(address, length, true, audio_awacs_mem_ops());
}

/* Render the two words at a callback pointer, or say plainly that they could not
 * be read. Printing 00000000 for an unreadable address would be indistinguishable
 * from a genuine zero, and that ambiguity already cost one wrong conclusion. */
static const char *audio_awacs_head_text(bool readable, const uint32 *head,
                                         char *out, size_t size)
{
	if (!readable)
		snprintf(out, size, "unreadable");
	else
		snprintf(out, size, "%08x,%08x", head[0], head[1]);
	return out;
}

struct AudioAwacsPlaySample {
	uint32 word0, param_block, word2;
	uint32 record_size, flags, format, rate, frames, buffer;
	uint32 more_rtn, completion_rtn, ref_con;
	uint16 channels, sample_size;
	int16 result;
	/* The first words AT moreRtn/completionRtn, not the pointers themselves
	 * (#992). The existing one-shot probe assumes moreRtn is a PowerPC TVector
	 * {code,toc} and declined to call it after reading {0,0}, so that assumption
	 * is unverified. These bytes discriminate the candidates without calling
	 * anything: a Mixed Mode RoutineDescriptor opens 0xAAFE, a TVector's first
	 * word is a plausible code pointer, and raw 68k is neither. */
	uint32 more_head[2], completion_head[2];
	bool more_readable, completion_readable;
};
static AudioAwacsPlaySample g_audio_awacs_play_samples[16] = {};
static unsigned g_audio_awacs_play_sample_count = 0;
static uint64 g_audio_awacs_play_sample_overflow = 0;

static void audio_awacs_census_dump(void)
{
	fprintf(stderr,
	        "[AUDIO-AWACS-CENSUS] dispatches=%llu play_accepted=%llu "
	        "play_rejected=%llu play_passthrough=%llu hle_dispatches=%llu "
	        "selector_overflow=%llu selectors=",
	        (unsigned long long)g_audio_awacs_dispatches,
	        (unsigned long long)g_audio_awacs_play_accepted,
	        (unsigned long long)g_audio_awacs_play_rejected,
	        (unsigned long long)g_audio_awacs_play_passthrough,
	        (unsigned long long)g_audio_awacs_hle_dispatches,
	        (unsigned long long)g_audio_awacs_selector_overflow);
	bool first = true;
	for (unsigned index = 0; index < 0x220; ++index) {
		if (!g_audio_awacs_selectors[index])
			continue;
		const int selector = int(index) - 0x20;
		fprintf(stderr, "%s%d:%llu", first ? "" : ",", selector,
		        (unsigned long long)g_audio_awacs_selectors[index]);
		first = false;
	}
	fprintf(stderr, "%s\n", first ? "none" : "");
	for (unsigned i = 0; i < g_audio_awacs_play_sample_count; ++i) {
		const AudioAwacsPlaySample &s = g_audio_awacs_play_samples[i];
		char more_text[40], completion_text[40];
		fprintf(stderr,
		        "[AUDIO-AWACS-PLAY] index=%u words={%08x,%08x,%08x} record=%u "
		        "desc={flags:%08x,format:%08x,channels:%u,size:%u,rate:%u,frames:%u,buffer:%08x} "
		        "callbacks={more:%08x,completion:%08x,refcon:%08x,result:%d} "
		        "heads={more:%s,completion:%s}\n",
		        i, s.word0, s.param_block, s.word2, s.record_size, s.flags, s.format,
		        unsigned(s.channels), unsigned(s.sample_size), s.rate, s.frames, s.buffer,
		        s.more_rtn, s.completion_rtn, s.ref_con, int(s.result),
		        audio_awacs_head_text(s.more_readable, s.more_head, more_text,
		                              sizeof(more_text)),
		        audio_awacs_head_text(s.completion_readable, s.completion_head,
		                              completion_text, sizeof(completion_text)));
	}
	if (g_audio_awacs_play_sample_overflow)
		fprintf(stderr, "[AUDIO-AWACS-PLAY] overflow=%llu\n",
		        (unsigned long long)g_audio_awacs_play_sample_overflow);
	fprintf(stderr,
	        "[AUDIO-AWACS-REFILL] wrappers=%u wrapped=%llu dropped=%llu "
	        "callbacks=%llu yielded=%llu empty=%llu "
	        "completion_wrapped=%llu completion_calls=%llu\n",
	        g_audio_awacs_refill_wrapper_count,
	        (unsigned long long)g_audio_awacs_refill_wrapped,
	        (unsigned long long)g_audio_awacs_refill_wrapper_dropped,
	        (unsigned long long)g_audio_awacs_callback_stats.refill_calls,
	        (unsigned long long)g_audio_awacs_callback_stats.yielded_calls,
	        (unsigned long long)g_audio_awacs_callback_stats.empty_calls,
	        (unsigned long long)g_audio_awacs_completion_wrapped,
	        (unsigned long long)g_audio_awacs_callback_stats.completion_calls);
	fprintf(stderr,
	        "[AUDIO-AWACS-CALLBACK] calls=%llu tvect={code:%08x,toc:%08x} "
	        "return=%u pb=%08x frames=%u buffer=%08x enqueued=%d\n",
	        (unsigned long long)g_audio_awacs_callback_probe_calls,
	        g_audio_awacs_callback_probe_code, g_audio_awacs_callback_probe_toc,
	        g_audio_awacs_callback_probe_return, g_audio_awacs_callback_probe_pb,
	        g_audio_awacs_callback_probe_frames, g_audio_awacs_callback_probe_buffer,
	        g_audio_awacs_callback_probe_enqueued ? 1 : 0);
}

static bool audio_awacs_census_enabled(void)
{
	static const bool enabled = [] {
		const char *value = getenv("NS_M18_AUDIO_CENSUS");
		return value && *value && *value != '0';
	}();
	return enabled;
}

static bool audio_awacs_native_passthrough_enabled(void)
{
	static const bool enabled = [] {
		const char *value = getenv("NS_M18_AUDIO_NATIVE_PASSTHROUGH");
		return value && *value && *value != '0';
	}();
	return enabled;
}

static bool audio_awacs_callback_probe_enabled(void)
{
	static const bool enabled = [] {
		const char *value = getenv("NS_M18_AUDIO_CALLBACK_PROBE");
		return value && *value && *value != '0';
	}();
	return enabled;
}

static bool audio_awacs_full_hle_bridge_enabled(void)
{
	static const bool enabled = [] {
		const char *value = getenv("NS_M18_AUDIO_FULL_HLE_BRIDGE");
		return value && *value && *value != '0';
	}();
	return enabled;
}

static bool audio_awacs_hle_selector(int16 selector)
{
	switch (selector) {
	case kComponentOpenSelect:
	case kComponentCloseSelect:
	case kComponentCanDoSelect:
	case kComponentVersionSelect:
	case kComponentRegisterSelect:
	case kSoundComponentInitOutputDeviceSelect:
	case kSoundComponentGetSourceSelect:
	case kSoundComponentAddSourceSelect:
	case kSoundComponentRemoveSourceSelect:
	case kSoundComponentGetInfoSelect:
	case kSoundComponentSetInfoSelect:
	case kSoundComponentStartSourceSelect:
	case kSoundComponentStopSourceSelect:
	case kSoundComponentPauseSourceSelect:
	case kSoundComponentPlaySourceBufferSelect:
		return true;
	default:
		return false;
	}
}

static void audio_awacs_census_dispatch(int16 selector)
{
	if (!audio_awacs_census_enabled())
		return;
	if (!g_audio_awacs_census_registered) {
		g_audio_awacs_census_registered = true;
		atexit(audio_awacs_census_dump);
	}
	++g_audio_awacs_dispatches;
	if (selector >= -0x20 && selector < 0x200)
		++g_audio_awacs_selectors[unsigned(selector + 0x20)];
	else
		++g_audio_awacs_selector_overflow;
}

/* M3a Task 3: interrupt entry table — newworld profile only.
 * Default interrupt_entry = 0x50412b1c (probe-verified in M3A-ENTRY-TABLE.md).
 * syscall_entry default (NK-syscall-surface Task A; newworld DEFAULT since
 * Task C) = 0x50314ac0 — opt-out with NS_NW_SC_SURFACE=0 (polarity mirrors
 * NS_NW_MM_SWITCH; applied at table finalization in init_emul_ppc; the static
 * initializer below stays {intr, 0} so the opted-out abort-with-capture
 * baseline is byte-identical).
 * Override via NS_EXC_ENTRY=0xINT[,0xSC] for no-rebuild iteration.
 * Paravirtual never reads this table.
 *
 * CROSS-COPY ASYMMETRY (deliberate, recorded per plan rev 2 P-m5 +
 * M3A-ENTRY-TABLE.md "Syscall entry resolution" Q-S1): interrupt_entry points
 * at the STAGED copy (0x50412b1c = static 0x312b1c + 0x100000; Task-7-proven
 * delivery target), while syscall_entry points at the PRIMARY copy
 * (0x50314ac0 = static file 0x314ac0 + ROMBase, NO +0x100000) — because the
 * live syscall entry follows what the NK itself publishes: [KDP+0x390] =
 * 0x50314ac0 [PROBE✓], and the NK relocation base [KDP+0x64c] = 0x50310000.
 * Both copies are byte-identical at their probed anchors; reconciling the two
 * interrupt targets is explicitly out of this milestone's scope. */
#define NW_INTERRUPT_ENTRY_DEFAULT 0x50412b1cu  /* M3A-ENTRY-TABLE.md probe-verified */
/* Wave-2 W2-4 step 0 (EE-CHAIN-RECON.md D-3/D-4; coordinator sign-off item 2
 * GRANTED): the NK-PUBLISHED DEC (0x900) handler, [KDP+0x384] = 0x50313200
 * [PROBE✓ 2026-06-11 w2-4-step0 boot 1: [0x68ffe384]=0x50313200, siblings
 * [KDP+0x390]=0x50314ac0 / [KDP+0x374]=0x50314880 and [KDP+0x64c]=0x50310000
 * re-confirmed in the same probe]. PRIMARY copy per the publication precedent
 * (the sc/program/EXT rule: the live value follows what the NK publishes; the
 * old default's staged-copy asymmetry is retired on this path). Gated by
 * NS_NW_DEC_PUBLISHED — NEWWORLD DEFAULT since the M7 Task C cluster flip
 * (opt-out =0): gate ON re-points interrupt_entry here AND switches the DEC shim
 * to the 2-SPR shape (see the delivery hook) — 0x50313200 opens with the
 * SHARED save prologue 0x313d40 like sc/program/EXT (W2S-2 verdict: same
 * prologue, same EE-punch-through guard, same bounce exit; self-contained,
 * r9-free — retires the W2S-R1 r9 hazard and the cr6/cr7 flag-composition
 * hazards instead of probing them). NS_EXC_ENTRY precedence unchanged. */
#define NW_INTERRUPT_PUBLISHED_DEFAULT 0x50313200u  /* primary copy, NK-published [KDP+0x384] [PROBE✓] */
#define NW_SYSCALL_ENTRY_DEFAULT   0x50314ac0u  /* primary copy, NK-published [KDP+0x390] [PROBE✓] */
/* FE1F-service-surface Task A (plan rev 3): the program-interrupt (0x700) entry —
 * the NK's published 0x700 handler. PRIMARY copy like the syscall entry (the same
 * cross-copy note applies: the live value follows what the NK publishes,
 * [KDP+0x37c] = 0x50314700 [PROBE✓], = static file 0x314700 + ROMBase, NO
 * +0x100000; the interrupt entry's staged-copy asymmetry is recorded above).
 * NEWWORLD DEFAULT since Task C (acceptance battery green pre/post-flip);
 * opt-out with NS_NW_FE1F_SURFACE=0 (explicit-"0"-only, the NS_NW_SC_SURFACE
 * polarity precedent). */
#define NW_PROGRAM_ENTRY_DEFAULT   0x50314700u  /* primary copy, NK-published [KDP+0x37c] [PROBE✓] */
/* Wave-2 W2-3 (rev 2 F6 + Q-W2): the EXT (0x500) entry — the NK-published
 * external-interrupt handler, [KDP+0x374] = 0x50314880 [PROBE✓ syscall
 * milestone], primary copy (the same publication-precedent rule as syscall/
 * program). CONSUMED by ExcEnter(EXC_EXTERNAL) since W2-3 (the sanctioned
 * U12 flip); inert until an EXT source exists — the only live caller is the
 * delivery hook's EXT branch, reachable only when the NS_NW_PIC-gated PIC
 * output is wired AND asserted. Its shim is the sc/program 2-SPR shim
 * (EE-CHAIN-RECON.md §W2S-2 verdict), NOT the DEC KDP save shim. */
#define NW_EXTERNAL_ENTRY_DEFAULT  0x50314880u  /* primary copy, NK-published [KDP+0x374] [PROBE✓] */
ExcEntryTable g_exc_entry_table = { NW_INTERRUPT_ENTRY_DEFAULT, 0u, 0u,
                                    NW_EXTERNAL_ENTRY_DEFAULT };

/* Wave-2 W2-1 (plan rev 2 F1): the NS_EXC_ENTRY=0xINT[,0xSC[,0xEXT]] override
 * parse, SHARED between the boot path (init_emul_ppc table finalization below)
 * and the NS_TEST harness path (main_unix's harness gate returns before the
 * boot parse ever runs — the F1 fix is calling this from the harness knob
 * block in ns_run_one_vector). The no-comma form PRESERVES syscall_entry (the
 * P-M1 trap fix, carried verbatim — only an explicit ",0xSC" field overrides
 * it). W2-3: optional THIRD field overrides external_entry the same way (an
 * absent field preserves the default; an explicit ",...,0" clears it, which
 * restores the pre-W2-3 shared-entry fallback — used by the harness EXT
 * vectors to discriminate which entry a delivery consumed).
 * Returns true iff the env var was present and applied (the caller decides
 * what to log in the no-override case). */
bool exc_entry_table_apply_env_override(void)
{
	const char *exc_env = getenv("NS_EXC_ENTRY");
	if (!(exc_env && exc_env[0]))
		return false;
	char *endp = NULL;
	uint32_t ie = (uint32_t)strtoul(exc_env, &endp, 0);
	if (endp && *endp == ',') {
		char *endp2 = NULL;
		g_exc_entry_table.syscall_entry =
			(uint32_t)strtoul(endp + 1, &endp2, 0);
		if (endp2 && *endp2 == ',')
			g_exc_entry_table.external_entry =
				(uint32_t)strtoul(endp2 + 1, NULL, 0);
	}
	g_exc_entry_table.interrupt_entry = ie;
	fprintf(stderr, "[EXC] entry table override (NS_EXC_ENTRY): "
	        "interrupt=0x%08x syscall=0x%08x external=0x%08x\n",
	        g_exc_entry_table.interrupt_entry,
	        g_exc_entry_table.syscall_entry,
	        g_exc_entry_table.external_entry);
	return true;
}

/* W2-4 step 0: the NS_NW_DEC_PUBLISHED gate, resolved once. DEFAULT ON since
 * the M7 Task C cluster flip (with NS_NW_EE_RISER + NS_NW_HOST_IRQ; battery
 * green pre/post-flip); opt-out with NS_NW_DEC_PUBLISHED=0 (explicit-"0"-only,
 * the NS_NW_SC_SURFACE polarity — restores the legacy KDP-shim route and the
 * 0x50412b1c entry default). Shared between the boot finalization (entry-table
 * default) and the delivery hook (shim shape) — the hook is also reachable on
 * the NS_TEST harness path, which never runs init_emul_ppc, so the gate must
 * not live only in the boot parse; run-exc.sh PINS the gate per lane
 * (BASE_ENV=0, H8=1) so lane contracts do not float with this default, and
 * ns_test_exc_knobs_apply warns on gate-on-without-override (pre-flip item 1).
 * CONTRACT: the gate selects the SHIM SHAPE as well as the entry default;
 * NS_EXC_ENTRY overrides the ENTRY VALUE only (precedence unchanged). An
 * override pointing back at the save-and-switch body 0x50412b1c therefore
 * needs the gate OFF to get its KDP shim. */
bool exc_dec_published_enabled(void)
{
	static int cached = -1;
	if (cached < 0)
		cached = MachineFrontierGate("NS_NW_DEC_PUBLISHED") ? 1 : 0;
	return cached != 0;
}

/* M3a Task 4 telemetry: DEC delivery counters (newworld only — paravirtual never
 * runs the hook). CPU-thread-only writers (check_spcflags context, plan §2g), so
 * plain uint64_t is fine; readers (heartbeat, crash dump) run on the same thread
 * or post-mortem. Exposed via SheepExcStats(). */
static uint64_t exc_stat_delivered_dec  = 0;
static uint64_t exc_stat_deferred_ee    = 0;
static uint64_t exc_stat_deferred_depth = 0;
static uint64_t exc_stat_deferred_native = 0;	// M6a W2: deferred during native excursion ([XLM_RUN_MODE]!=0)
static uint64_t exc_stat_delivered_sc   = 0;	// NK-syscall-surface Task A (plan rev 2 P-M4): delivered sc count
static uint64_t exc_stat_delivered_program = 0;	// FE1F-service-surface Task A: delivered 0x700 (trap) count
static uint32_t exc_stat_max_program_slot  = 0;	// highest NK slot# seen (slot 5 = Start68k = 68k world up)
static uint64_t exc_stat_delivered_ext  = 0;	// Wave-2 W2-3: delivered EXC_EXTERNAL count (7th field, appended LAST)

/* #447: the "first few deliveries to stderr" triage lines below budget off the
 * CUMULATIVE counters, so on a same-PID restart generation 1 consumes every slot
 * and generation 2 emits nothing. That made generation-2 EXC absence unreadable:
 * marker-absent, not measured-zero. These baselines are re-armed to the current
 * counts at each restart boundary so each generation gets its own 5-line window.
 * The cumulative counters themselves are untouched — the heartbeat and atexit
 * dumps keep reporting process totals. */
static uint64_t exc_logbase_delivered_dec     = 0;
static uint64_t exc_logbase_delivered_sc      = 0;
static uint64_t exc_logbase_delivered_program = 0;
static uint64_t exc_logbase_delivered_ext     = 0;
#define EXC_LOG_WINDOW 5

/* The 5-line default is a triage budget, not a measurement. A boot that takes
 * millions of one exception class shows only its opening five, so "is the storm
 * all one slot, or a mixture?" cannot be answered without a rebuild. Widen it
 * per-run instead: NS_EXC_LOG_WINDOW=N (0 keeps the default). Deliberately
 * capped -- an unbounded window would turn a stuck boot's log into gigabytes
 * and perturb the timing it is meant to describe. */
static uint64_t exc_log_window(void)
{
	static const uint64_t window = [] {
		const char *value = getenv("NS_EXC_LOG_WINDOW");
		if (value == NULL || *value == 0)
			return (uint64_t)EXC_LOG_WINDOW;
		const long parsed = strtol(value, NULL, 0);
		if (parsed <= 0)
			return (uint64_t)EXC_LOG_WINDOW;
		return (uint64_t)(parsed > 100000 ? 100000 : parsed);
	}();
	return window;
}

/* Placed before the #2927 census/SAVEREC block on purpose: tools/test_saverec_return.py
 * and tools/test_qemu_ladder922.py compile that block's text verbatim, and the ring
 * must not land inside either extracted range. */
/* NS_EXC_RING (default off): the production half of ns_exc_ring.h; contract, bound and
 * coverage are in that header and ns_exc_ring_hook.h. Armed lazily at the first delivery
 * because the NS_TEST_HEX harness never runs init_emul_ppc. Observation only: the word
 * and walk below use paged_mmu_walk_instruction (pure; never fills a TLB or sets R/C) and
 * a reader that refuses MMIO and unmapped host pages, so a diagnostic cannot poke a
 * device or fault the host. walk=/word= report what the architectural instruction-side
 * walk of SRR0 under the interrupted MSR gives NOW (at delivery); they do not establish
 * which translation the emulator itself used for the faulting access. */
extern "C" int ns_exc_ring_state = -1;
extern "C" uint32_t ns_exc_ring_vector_hint = 0;
static ns_exc_ring::Ring *s_exc_ring = nullptr;
/* Defined with NS_EXC_SC_VIA_SPRG3 below: main RAM or the kernel-data window, else false. */
static bool ns_sc_route_read32(uint32_t a, uint32_t *out, void *);

/* t_ns= epoch. CLOCK_UPTIME_RAW is the clock [EXC-RATE] and the guest-clock reports use, so
 * rows line up with them; it is captured at this TU's static initialisation (process start,
 * before main) so t_ns means "since emulator start" whether or not the ring is armed later.
 * The ARMED line prints this epoch together with CLOCK_REALTIME read at the same moment,
 * which is what aligning rows to a wall-clock log (a click epoch) needs. */
static uint64_t exc_ring_mono_ns(void)
{
	return ns_uptime_nsec();
}
static const uint64_t s_exc_ring_t0_ns = exc_ring_mono_ns();
static const struct timespec s_exc_ring_t0_wall = [] {
	struct timespec ts;
	clock_gettime(CLOCK_REALTIME, &ts);
	return ts;
}();

static void exc_ring_report(void)
{
	if (s_exc_ring) s_exc_ring->dump(stderr);
}

static bool exc_ring_arm(void)
{
	ns_exc_ring::Config cfg;
	char err[192];
	if (!ns_exc_ring::parse(getenv("NS_EXC_RING"), getenv("NS_EXC_RING_PC"),
	                        getenv("NS_EXC_RING_VEC"), &cfg, err, sizeof err) ||
	    !ns_exc_ring::parse_freeze(getenv("NS_EXC_RING_FREEZE_AFTER_PC"),
	                               getenv("NS_EXC_RING_FREEZE_AFTER_NS"), &cfg, err, sizeof err)) {
		if (err[0]) fprintf(stderr, "[EXC-RING] REFUSED: %s; nothing will be recorded\n", err);
		ns_exc_ring_state = 0;
		return false;
	}
	/* Static storage, never destroyed: the exit dump may run from atexit after other
	 * static destructors, or from the NS_TERM_DUMP drain thread while the CPU still runs. */
	alignas(ns_exc_ring::Ring) static unsigned char storage[sizeof(ns_exc_ring::Ring)];
	s_exc_ring = new (storage) ns_exc_ring::Ring;
	s_exc_ring->configure(cfg);
	char pc[40] = "all", vec[16 * 6 + 8] = "all";
	if (cfg.pc_filter) snprintf(pc, sizeof pc, "%08x-%08x", cfg.pc_lo, cfg.pc_hi);
	if (cfg.nvec) {
		size_t o = 0;
		for (unsigned i = 0; i < cfg.nvec; i++)
			o += snprintf(vec + o, sizeof vec - o, "%s%04x", i ? "," : "", cfg.vectors[i]);
	}
	char freeze[96] = "off";
	if (cfg.freeze_pc_set && cfg.freeze_ns_set)
		snprintf(freeze, sizeof freeze, "pc:%08x+%u,ns:%llu", cfg.freeze_pc, cfg.freeze_after,
		         (unsigned long long)cfg.freeze_ns);
	else if (cfg.freeze_pc_set)
		snprintf(freeze, sizeof freeze, "pc:%08x+%u", cfg.freeze_pc, cfg.freeze_after);
	else if (cfg.freeze_ns_set)
		snprintf(freeze, sizeof freeze, "ns:%llu", (unsigned long long)cfg.freeze_ns);
	/* Fields before report=exit are unchanged; the M1 fields are appended. */
	fprintf(stderr, "[EXC-RING] ARMED n=%u pc=%s vec=%s keeps=first-n+last-n "
	        "observation-only report=exit freeze=%s t0_mono_ns=%llu t0_realtime=%lld.%09ld "
	        "icount=%s\n", cfg.n, pc, vec, freeze, (unsigned long long)s_exc_ring_t0_ns,
	        (long long)s_exc_ring_t0_wall.tv_sec, (long)s_exc_ring_t0_wall.tv_nsec,
	        ns_icount_armed() ? "NS_ICOUNT_EXACT" : "off");
	if (!MachineEnvFlag("NS_TERM_DUMP") && !ns_nvram::native_wire_enabled())
		fprintf(stderr, "[EXC-RING] NOTE: NS_TERM_DUMP=1 is required to emit the exit report "
		        "on SIGTERM (#2958)\n");
	NSExitDumpRegisterNamed("exc_ring_report", exc_ring_report);
	ns_exc_ring_state = 1;
	return true;
}

/* The kinds come from the applier call sites (ppc-execute.cpp, ppc-cpu.cpp). */
static uint32_t exc_ring_vector_for(const char *kind, uint32_t hint)
{
	if (kind) {
		if (!strcmp(kind, "HOST_ISI")) return 0x400;
		if (!strncmp(kind, "HOST_DSI", 8)) return 0x300;
		if (!strcmp(kind, "HOST_PROGRAM")) return 0x700;
		if (!strcmp(kind, "HOST_SC")) return 0xc00;
		if (!strcmp(kind, "HOST_ALIGN")) return 0x600;   /* MSR[LE] model */
	}
	return hint;   /* 0 = unknown: an uncovered caller, visible as vec=0000 */
}

static const char *exc_ring_walk_name(const paged_mmu_instruction_walk_t &w)
{
	switch (w.status) {
	case PAGED_MMU_INSTRUCTION_RESOLVED_REAL: return "real";
	case PAGED_MMU_INSTRUCTION_RESOLVED_BAT: return "ibat";
	case PAGED_MMU_INSTRUCTION_RESOLVED_PTE: return "pte";
	case PAGED_MMU_INSTRUCTION_DIRECT_STORE: return "direct-store";
	case PAGED_MMU_INSTRUCTION_NO_EXECUTE: return "no-execute";
	case PAGED_MMU_INSTRUCTION_TRANSLATION_MISS: return "miss";
	case PAGED_MMU_INSTRUCTION_PROTECTION: return w.guarded ? "protection+guarded" : "protection";
	case PAGED_MMU_INSTRUCTION_GUARDED: return "guarded";
	case PAGED_MMU_INSTRUCTION_BACKEND_FAILURE: return "pteg-unreadable";   /* the reader refused a PTEG word */
	default: return "invalid";
	}
}

/* Physical word for the walk (PTEGs) and the SRR0 word. Refuses MMIO by address (a device
 * read can change device state) and any host page that is not mapped readable (the read
 * must not be able to fault the host). One mach_vm_region per read: acceptable only
 * because this runs when NS_EXC_RING is armed. */
static bool exc_ring_read_phys_be32(void *, uint32_t pa, uint32_t *out)
{
	if (!out || (pa & 3u) || vm_is_mmio(pa) || vm_is_mmio(pa + 3u))
		return false;
	if (!ns_host_span_readable((uintptr_t)(VMBaseDiff + vm_wrap_address(pa)), 4))
		return false;
	*out = vm_phys_read_memory_4(pa);
	return true;
}

void ns_exc_ring_note_entry(const powerpc_registers &r, const ExcEntryPlan &plan,
                            uint32_t vector, const char *kind, const char *site)
{
	const uint32_t hint = ns_exc_ring_vector_hint;
	ns_exc_ring_vector_hint = 0;
	if (ns_exc_ring_state < 0 && !exc_ring_arm())
		return;
	if (ns_exc_ring_state != 1)
		return;
	if (!vector) vector = exc_ring_vector_for(kind, hint);
	const uint64_t now = exc_ring_mono_ns();
	const uint64_t t_ns = now > s_exc_ring_t0_ns ? now - s_exc_ring_t0_ns : 0;
	s_exc_ring->note_seen();
	if (!s_exc_ring->pre_admit(plan.entry.srr0, t_ns))
		return;   /* frozen: no walk, no record */
	if (!s_exc_ring->admits(vector, plan.entry.srr0)) {
		s_exc_ring->not_admitted(t_ns);
		return;
	}
	ns_exc_ring::Event ev;
	ev.vector = vector;
	ev.t_ns = t_ns;
	/* NS_ICOUNT_EXACT total at the hook, APPROXIMATE per row on every lane: the counter is
	 * charged per handler call only on do_interpret, and at block end/exit on the cached
	 * lane and the JIT, so a delivery raised inside a block reads that block's earlier
	 * instructions (and itself) not yet charged. Measured on the opcode harness (three sc,
	 * run-exc-ring.sh multi-icount): 2/11/19 on both engines where an instruction-exact
	 * count before each sc is 5/15/21. It never decreases: use it as an ordering and
	 * coarse-distance aid, not a per-row retirement count. */
	if (ns_icount_armed()) {
		ev.has_icount = true;
		ev.icount = ns_icount_state()->total;
	}
	if (vector == 0xc00u) {
		/* The applier runs before any register write, so these are the caller's values. */
		ev.has_sc_args = true;
		ev.r0 = r.gpr[0];
		ev.r3 = r.gpr[3];
		ev.r4 = r.gpr[4];
		ev.r5 = r.gpr[5];
		ev.r6 = r.gpr[6];
		/* Which handler the real 0xC00 stub would enter ([SPRG3+0x30]) beside the one the
		 * NK-supervisor route reads ([KDP+0x390], live KDP from the kernel identity or its configured fallback).
		 * handler= above is what this delivery actually entered. Read-only, refused off
		 * main RAM and the kernel-data window (sc_sprg3_route.h, NS_EXC_SC_VIA_SPRG3). */
		ev.has_sc_route = true;
		ev.sprg3 = r.sprg[3];
		ev.kdp = ns_nk_live_kdp_base(r.sdr1);
		ev.slot30_ok = ev.sprg3 <= 0xffffffffu - 0x30u &&
		               ns_sc_route_read32(ev.sprg3 + 0x30u, &ev.slot30, nullptr);
		ev.kdp390_ok = ns_sc_route_read32(ev.kdp + 0x390u, &ev.kdp390, nullptr);
	}
	ev.kind = kind;
	ev.site = site;
	ev.srr0 = plan.entry.srr0;
	ev.srr1 = plan.entry.srr1;
	ev.msr_before = r.msr;
	ev.msr_after = plan.entry.msr;
	ev.handler = plan.entry.pc;
	if (plan.writes & ExcEntryPlan::WriteDarDsisr) {
		ev.has_dar = true;
		ev.dar = plan.dar;
		ev.dsisr = plan.dsisr;
	}
	const uint32_t h = plan.entry.pc;
	ev.target = h == EXC_PC_UNRESOLVED ? ns_exc_ring::TargetUnresolved
	          : (h >= ROMBase && h - ROMBase < ROM_AREA_SIZE) ? ns_exc_ring::TargetRom
	          : h < 0x3000u ? ns_exc_ring::TargetLow : ns_exc_ring::TargetRam;
	paged_mmu_arch_state_t st;
	memcpy(st.sr, r.sr, sizeof st.sr);
	memcpy(st.bat, r.bat, sizeof st.bat);
	st.sdr1 = r.sdr1;
	st.msr = r.msr;   /* IR/PR for a literal SRR0 walk, without LE lane selection */
	st.mapping_generation = 0;
	paged_mmu_instruction_walk_t w;
	memset(&w, 0, sizeof w);
	w.pte_slot = 0xffu;
	paged_mmu_walk_instruction(&st, ev.srr0 & ~3u, exc_ring_read_phys_be32, nullptr, &w);
	ev.walk = exc_ring_walk_name(w);
	if (w.pte_slot != 0xffu) {
		ev.has_pte1 = true;
		ev.pte1 = w.pte1;
	}
	if (w.status == PAGED_MMU_INSTRUCTION_RESOLVED_REAL ||
	    w.status == PAGED_MMU_INSTRUCTION_RESOLVED_BAT ||
	    w.status == PAGED_MMU_INSTRUCTION_RESOLVED_PTE) {
		ev.pa = w.pa;
		ev.word_state = exc_ring_read_phys_be32(nullptr, w.pa & ~3u, &ev.word)
			? ns_exc_ring::WordRead : ns_exc_ring::WordUnreadable;
	} else {
		ev.word_state = ns_exc_ring::WordNoRoute;
	}
	s_exc_ring->record(ev);
}

/* #2927 WP1: [EXC-CENSUS] and [SAVEREC-DEPTH], both DEFAULT-OFF.
 * Technical: the QEMU 9.2.2 ladder (qemu-ladder922-plugin.c) counts every
 * exception per vector and the 68k emulator's save-record depth (popcount of the
 * in-use word [ECB+0xEC], healthy max 2). Main has no instruction counter on the
 * JIT, so NS_EXC_CENSUS buckets the four classes main delivers through this file
 * (DEC, EXT, sc, 0x700 with its KCall slot) by 10 s of host monotonic time.
 * NS_SAVEREC_DEPTH=1 (ECB 0x68fff000) or =0xECB samples [ECB+0xE8]/[ECB+0xEC]
 * at those same four delivery seams; it adds no JIT or arena hook. WHAT IS READ
 * (srd_resolve): pml_translate() classifies ECB+0xE8; the sample is taken only
 * when that is an identity mapping (pa == ea) or translates into guest RAM, no
 * byte of the 8-byte span is an MMIO window (by EA or PA), and the host page at
 * NATMEM+pa is mapped readable. The words are then read with
 * vm_phys_read_memory_4(pa): the plain NATMEM view at that PA, never
 * vm_read_memory_4(), whose EA path can dispatch MMIOBusRead() (a device read
 * with side effects) or be redirected by the EDP / NK-split / XLATE-HLE routes.
 * Anything else is refused and counted with its reason, never read. It is
 * armed only on the exact admitted v02.28 ROM, whose emulator layout the ECB
 * offsets come from; on any other ROM it reports NOT-LIVE (refused). Plain
 * terms: it answers "how many emulator save records were held whenever an
 * exception arrived" without touching the hot path, and a wrong address can
 * only produce a refusal, never a device poke or a confident wrong number.
 * NOT established: depth between deliveries (a sampled lower bound on the
 * true max), DSI/ISI/FP/AltiVec traps (main does not deliver those here; use
 * NS_DSI_BAND_CENSUS for DSIs), or that the ECB is the emulator's live one --
 * the receipt prints the existence word and the number of in-use changes seen,
 * and zero changes is NOT-LIVE, not "depth 0". Both reports register via
 * NSExitDumpRegisterNamed("excc_report", excc_report) with an atomic once-guard
 * so they print once across normal Quit(), NS_TERM_DUMP=1 / native-wire drains,
 * pre-barrier rescues, and controlled fatal rescues (NSExitDumpRunFatalRegistered).
 * Plain SIGTERM without NS_TERM_DUMP=1 (and without NS_NVRAM_NATIVE_WIRE=1)
 * intentionally terminates by SIGTERM without running atexit/exit dumps (#2958
 * NS_TERM_ROUTE/SIG_DFL contract), which loses both reports (ARMED-NO-REPORT);
 * excc_arm() prints a stderr NOTE when NS_TERM_DUMP is off so agents see it. */
enum { EXCC_DEC = 0, EXCC_EXT, EXCC_SC, EXCC_PROGRAM, EXCC_N };
#define EXCC_WIN_S 10u
#define EXCC_NWIN 91u		/* 90 x 10 s windows + one overflow bucket */
static const uint64_t EXCC_FIRST_UNSET = ~0ull;
static int s_excc_on = -1, s_srd_on = -1;
static uint32 s_srd_ecb = 0x68fff000u;
static uint64_t s_excc_t0_ns = 0;
static uint64_t s_excc_first_ns[EXCC_N] = {
	EXCC_FIRST_UNSET, EXCC_FIRST_UNSET, EXCC_FIRST_UNSET, EXCC_FIRST_UNSET
};
static unsigned char s_excc_reported = 0;
static uint64_t s_excc_win[EXCC_NWIN][EXCC_N];
static uint64_t s_excc_slot[17];	/* KCall slots 0..15, [16] = non-slot trap word */
static uint64_t s_srd_samples, s_srd_xlate_fail, s_srd_changes, s_srd_hist[33];
static uint32 s_srd_max, s_srd_last_inuse = 0xffffffffu, s_srd_exist, s_srd_first_gt2_class = EXCC_N;
static double s_srd_max_t, s_srd_first_gt2_t = -1.0;
static uint64_t s_srd_refused;			/* samples refused by srd_resolve(), never read */
static const char *s_srd_refuse_why = "none";	/* first refusal reason (static string) */
static bool s_srd_rom_ok = false;		/* exact admitted v02.28 ROM, decided at arm time */
static bool s_srd_memo_ok = false;		/* srd_resolve() memo: the last admitted (pa, regime) */
static uint32 s_srd_memo_pa;
static pml_regime_t s_srd_memo_reg;
static const char *const s_excc_name[EXCC_N] = {"dec", "ext", "sc", "program"};

static uint64_t excc_now_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void excc_report(void)
{
	if (__atomic_test_and_set(&s_excc_reported, __ATOMIC_SEQ_CST))
		return;
	if (s_excc_on == 1) {
		uint64_t first_ns[EXCC_N];
		for (unsigned c = 0; c < EXCC_N; c++)
			first_ns[c] = __atomic_load_n(&s_excc_first_ns[c], __ATOMIC_ACQUIRE);
		uint64_t tot[EXCC_N] = {};
		for (unsigned w = 0; w < EXCC_NWIN; w++)
			for (unsigned c = 0; c < EXCC_N; c++) tot[c] += s_excc_win[w][c];
		fprintf(stderr, "[EXC-CENSUS] total dec=%llu ext=%llu sc=%llu program=%llu window_s=%u "
		        "clock=host-monotonic-since-first-delivery (no instruction count on this path)\n",
		        (unsigned long long)tot[0], (unsigned long long)tot[1],
		        (unsigned long long)tot[2], (unsigned long long)tot[3], EXCC_WIN_S);
		fprintf(stderr, "[EXC-CENSUS] first_t");
		for (unsigned c = 0; c < EXCC_N; c++) {
			if (first_ns[c] == EXCC_FIRST_UNSET)
				fprintf(stderr, " %s=none", s_excc_name[c]);
			else
				fprintf(stderr, " %s=%.6f", s_excc_name[c], (double)first_ns[c] / 1e9);
		}
		fprintf(stderr, " clock=host-monotonic-since-first-delivery\n");
		fprintf(stderr, "[EXC-CENSUS] program_slot");
		for (unsigned s = 0; s < 16; s++)
			if (s_excc_slot[s]) fprintf(stderr, " kcall%u=%llu", s, (unsigned long long)s_excc_slot[s]);
		fprintf(stderr, " nonslot=%llu\n", (unsigned long long)s_excc_slot[16]);
		for (unsigned w = 0; w < EXCC_NWIN; w++) {
			const uint64_t *v = s_excc_win[w];
			if (!(v[0] | v[1] | v[2] | v[3])) continue;
			fprintf(stderr, "[EXC-CENSUS] window t=%u%s dec=%llu ext=%llu sc=%llu program=%llu\n",
			        w * EXCC_WIN_S, w == EXCC_NWIN - 1 ? "+" : "", (unsigned long long)v[0],
			        (unsigned long long)v[1], (unsigned long long)v[2], (unsigned long long)v[3]);
		}
	}
	if (s_srd_on == 1) {
		const char *verdict =
			!s_srd_rom_ok ? "NOT-LIVE (refused: ROM is not the exact admitted v02.28 image; depth UNMEASURED)"
			: s_srd_changes > 1 ? "LIVE (sampled lower bound)"
			: (s_srd_refused && !s_srd_samples) ? "NOT-LIVE (every sample refused; depth UNMEASURED)"
			: "NOT-LIVE (in-use word never moved; depth UNMEASURED)";
		fprintf(stderr, "[SAVEREC-DEPTH] ecb=0x%08x samples=%llu translate_fail=%llu exist=0x%08x "
		        "pool_records=%d inuse_changes=%llu max_depth=%u at_t=%.3f first_depth_gt2_t=%.3f "
		        "first_gt2_class=%s refused=%llu refuse_reason=%s read=phys-natmem verdict=%s hist:",
		        s_srd_ecb, (unsigned long long)s_srd_samples, (unsigned long long)s_srd_xlate_fail,
		        s_srd_exist, __builtin_popcount(s_srd_exist), (unsigned long long)s_srd_changes,
		        s_srd_max, s_srd_max_t, s_srd_first_gt2_t,
		        s_srd_first_gt2_class < EXCC_N ? s_excc_name[s_srd_first_gt2_class] : "none",
		        (unsigned long long)s_srd_refused, s_srd_refuse_why, verdict);
		for (unsigned d = 0; d <= 32; d++)
			if (s_srd_hist[d]) fprintf(stderr, " d%u=%llu", d, (unsigned long long)s_srd_hist[d]);
		fprintf(stderr, "\n");
	}
	fflush(stderr);
}

static void excc_arm(void)
{
	const char *e = getenv("NS_EXC_CENSUS");
	s_excc_on = (e && e[0] == '1' && e[1] == 0) ? 1 : 0;
	e = getenv("NS_SAVEREC_DEPTH");
	s_srd_on = 0;
	if (e && *e && strcmp(e, "0") != 0) {
		if (strcmp(e, "1") != 0) {
			char *end = NULL;
			const unsigned long v = strtoul(e, &end, 16);
			if (!end || *end || v == 0 || v > 0xfffff000ul) {
				fprintf(stderr, "[SAVEREC-DEPTH] REFUSED: NS_SAVEREC_DEPTH=%s is not 1 or a hex ECB address\n", e);
			} else s_srd_ecb = (uint32)v, s_srd_on = 1;
		} else s_srd_on = 1;
	}
	/* The ECB offsets (+0xE8 existence, +0xEC in-use) are the v02.28 emulator's layout (trap-15
	 * analysis, #2927). On any other ROM the same words mean something else, so refuse rather
	 * than print a plausible histogram. Decided once: the loader admitted the ROM before the
	 * first exception delivery, which is when this runs. */
	if (s_srd_on == 1) {
		s_srd_rom_ok = TrampolineLoaderActiveRomIsExactV0228();
		if (!s_srd_rom_ok)
			fprintf(stderr, "[SAVEREC-DEPTH] REFUSED: ROM is not the exact admitted v02.28 image "
			        "(ECB layout is v02.28-only); no guest word will be read\n");
		/* The 8-byte span must sit in one page so one classification covers both words. */
		if (((s_srd_ecb + 0xe8u) >> 12) != ((s_srd_ecb + 0xefu) >> 12)) {
			fprintf(stderr, "[SAVEREC-DEPTH] REFUSED: ECB 0x%08x puts [ECB+0xE8..0xEF] across a page\n",
			        s_srd_ecb);
			s_srd_rom_ok = false;
		}
	}
	if (s_excc_on == 1) fprintf(stderr, "[EXC-CENSUS] ARMED classes=dec,ext,sc,program window_s=%u\n", EXCC_WIN_S);
	if (s_srd_on == 1) fprintf(stderr, "[SAVEREC-DEPTH] ARMED ecb=0x%08x reads [ECB+0xE8]/[ECB+0xEC] at "
	                          "dec/ext/sc/program delivery\n", s_srd_ecb);
	if (s_excc_on == 1 || s_srd_on == 1) {
		if (!MachineEnvFlag("NS_TERM_DUMP") && !ns_nvram::native_wire_enabled()) {
			fprintf(stderr, "%s NOTE: NS_TERM_DUMP=1 is required to emit exit reports on SIGTERM "
			        "(plain SIGTERM under NS_TERM_ROUTE/SIG_DFL skips atexit/exit dumps per #2958)\n",
			        s_excc_on == 1 ? "[EXC-CENSUS]" : "[SAVEREC-DEPTH]");
		}
		s_excc_t0_ns = excc_now_ns();
		NSExitDumpRegisterNamed("excc_report", excc_report);
	}
}

/* May the observer read [ECB+0xE8..0xEF]? Returns the PA to read with vm_phys_*, or
 * false with a static reason. Admits only an identity mapping (pa == ea) or a
 * translation into guest RAM, with no MMIO byte (by EA or PA) and a readable host
 * page. Technical: vm_read_memory_4(ea) would dispatch MMIOBusRead() for a device
 * window and follow the EDP / NK-split / XLATE-HLE redirects, so a user-supplied
 * address could change device state or read a different view than the one checked.
 * Plain: a diagnostic must never poke a device or report a word it did not vet.
 * The checks depend only on (pa, regime), so they are memoised on that pair; the
 * pml_translate() itself runs every sample, because the guest may remap the page.
 * NOT established: that the NATMEM view at pa is the one the guest's 68k emulator
 * loads through on every lane (it was on the 2026-11-12 supported-arm boot, where
 * NS_M18_PAGED_READ showed 0x68fff0e8 IDENTITY); a lane that serves the ECB elsewhere
 * would show here as an in-use word that never moves (NOT-LIVE). */
static bool srd_resolve(uint32 *out_pa, const char **why)
{
	const uint32 ea = s_srd_ecb + 0xe8u;
	uint32 pa = ea;
	pml_regime_t reg = PML_IDENTITY;
	if (!pml_translate(pml_live(), ea, &pa, &reg)) { *why = "translate-fail"; return false; }
	if (s_srd_memo_ok && pa == s_srd_memo_pa && reg == s_srd_memo_reg) { *out_pa = pa; return true; }
	const bool identity = reg == PML_IDENTITY && pa == ea;
	const bool in_ram = (uint64)pa >= (uint64)RAMBase && (uint64)pa + 8 <= (uint64)RAMBase + RAMSize;
	if (!identity && !in_ram) { *why = "not-identity-or-ram"; return false; }
	for (uint32 o = 0; o < 8; o++)
		if (vm_is_mmio(ea + o) || vm_is_mmio(pa + o)) { *why = "mmio"; return false; }
	if (!ns_host_span_readable((uintptr_t)(VMBaseDiff + vm_wrap_address(pa)), 8)) {
		*why = "host-unmapped";
		return false;
	}
	s_srd_memo_ok = true;
	s_srd_memo_pa = pa;
	s_srd_memo_reg = reg;
	*out_pa = pa;
	return true;
}

// Follow the selected v02.28 native release using the depth sampler's
// physical view. The result covers the observed bitmap and arena
// continuation. Allocation ownership and alias identity require their own
// witnesses.
namespace {
std::atomic<bool> s_save_return_armed{false};
std::atomic<uint64_t> s_save_return_epoch{1};
static_assert(ATOMIC_BOOL_LOCK_FREE == 2 && ATOMIC_LLONG_LOCK_FREE == 2,
              "save-record interruption witness must remain signal-safe");
saverec_return::Tracker s_save_return;
bool s_save_return_control_logged = false;
saverec_return::Bitmap s_save_return_warning{};
uint32_t s_save_return_remaining = 0;

bool saverec_return_requested()
{
    static const bool requested = [] {
        const char *depth = getenv("NS_SAVEREC_DEPTH");
        const char *probe = getenv("NS_SAVEREC_RETURN");
        return probe && !strcmp(probe, "1") && depth && !strcmp(depth, "1");
    }();
    return requested;
}

void saverec_return_warn(uint32_t depth, saverec_return::Bitmap bitmap)
{
    if (depth != 3 || (bitmap.inuse & ~bitmap.exists) || !saverec_return_requested())
        return;
    // Called once with the depth sampler's first warning. A later allocation
    // may reuse a warned bit, so this bounds the search by bit and physical
    // word without attributing a release to the original frame generation.
    s_save_return_warning = bitmap;
    s_save_return_remaining = bitmap.inuse;
}

void saverec_return_gap()
{
    // A Mach fault may recover and reach the successor with matching
    // bytes. Cancel the interval so that recovery cannot count as a
    // locally uninterrupted store/return.
    if (!s_save_return_armed.load(std::memory_order_relaxed)) return;
    uint64_t old = s_save_return_epoch.load(std::memory_order_relaxed);
    while (old != UINT64_MAX &&
           !s_save_return_epoch.compare_exchange_weak(
               old, old + 1, std::memory_order_release, std::memory_order_relaxed)) {}
}

bool saverec_return_bitmap(saverec_return::Bitmap &out)
{
    uint32 pa = 0;
    const char *why = nullptr;
    if (!srd_resolve(&pa, &why) || !ns_host_span_readable(
            (uintptr_t)(VMBaseDiff + vm_wrap_address(pa)), 8))
        return false;
    out = {pa + 4u, vm_phys_read_memory_4(pa), vm_phys_read_memory_4(pa + 4u)};
    return true;
}
}

extern "C" bool ns_saverec_return_site(uint32_t pc, uint32_t word)
{
    switch (pc) {
    case 0x6806e474u: if (word != 0x90ff00ecu) return false; break;
    case 0x6806e478u: if (word != 0x80a1000cu) return false; break;
    case 0x6806e488u: if (word != 0x4bffdf64u) return false; break;
    case 0x6806c40cu: if (word != 0x4e800420u) return false; break;
    case 0x6806c410u: if (word != 0x7c0006acu) return false; break;
    default: return false;
    }
    return saverec_return_requested() && TrampolineLoaderActiveRomIsExactV0228();
}

extern "C" void ns_saverec_return_instruction(const powerpc_registers *regs, uint32_t pc)
{
    if (s_srd_on != 1 || !s_srd_rom_ok || s_srd_ecb != 0x68fff000u) return;
    // The CPU thread owns the join. Bail at saturation so scoped stamps
    // can never appear equivalent after separate events.
    const bool after_warning = s_srd_first_gt2_t >= 0;
    if (after_warning ? !s_save_return_remaining : s_save_return_control_logged) return;
    if (!s_save_return_armed.load(std::memory_order_relaxed)) {
        s_save_return_armed.store(true, std::memory_order_release);
        fprintf(stderr, "[SAVEREC-RETURN] ARMED ecb=%08x\n", s_srd_ecb);
    }
    const uint64_t epoch = s_save_return_epoch.load(std::memory_order_acquire);
    if (epoch == UINT64_MAX) {
        s_save_return.reset();
        return;
    }
    const saverec_return::Stamp stamp{(uintptr_t)regs, epoch, regs->gpr[1]};
    if (pc == 0x6806e474u || pc == 0x6806e478u) {
        saverec_return::Bitmap bitmap{};
        if (regs->gpr[31] != s_srd_ecb || !saverec_return_bitmap(bitmap)) {
            s_save_return.reset();
            return;
        }
        if (after_warning &&
            (bitmap.physical != s_save_return_warning.physical ||
             bitmap.exists != s_save_return_warning.exists ||
             !(regs->gpr[6] & s_save_return_remaining))) {
            s_save_return.reset();
            return;
        }
        if (pc == 0x6806e474u)
            s_save_return.begin(stamp, bitmap, regs->gpr[6], regs->gpr[7]);
        else
            s_save_return.readback(stamp, bitmap);
        return;
    }
    if (pc == 0x6806e488u) {
        s_save_return.tail(stamp, regs->lr);
    } else if (pc == 0x6806c40cu) {
        s_save_return.branch(stamp, regs->lr, regs->ctr);
    } else {
        saverec_return::Join row{};
        if (!s_save_return.entered(stamp, pc, regs->lr, row)) return;
        if (after_warning)
            s_save_return_remaining &= ~row.bit;
        else
            s_save_return_control_logged = true;
        fprintf(stderr, "[SAVEREC-RETURN] phase=%s pa=%08x before=%08x after=%08x"
                        " bit=%08x unwind_sp=%08x restored_sp=%08x lr=%08x next=%08x"
                        " warning_inuse=%08x\n",
                after_warning ? "after-warning" : "control", row.before.physical,
                row.before.inuse, row.after, row.bit, row.unwind.sp,
                row.restored_sp, row.lr, row.next_pc,
                after_warning ? s_save_return_warning.inuse : 0);
    }
}

/* One call per delivered exception at the four counter sites below; with both
 * variables unset it is a cached compare. trap_word is the 0x700 word (else 0). */
static void excc_note(unsigned cls, uint32 trap_word)
{
	saverec_return_gap();
	if (__builtin_expect(s_excc_on < 0, 0)) excc_arm();
	if (!(s_excc_on | s_srd_on)) return;
	if (__builtin_expect(cls >= EXCC_N, 0)) return;
	const uint64_t now_ns = excc_now_ns();
	const uint64_t dt_ns = now_ns >= s_excc_t0_ns ? (now_ns - s_excc_t0_ns) : 0;
	const double t = (double)dt_ns / 1e9;
	if (s_excc_on) {
		unsigned w = (unsigned)(t / EXCC_WIN_S);
		s_excc_win[w < EXCC_NWIN ? w : EXCC_NWIN - 1][cls]++;
		if (cls == EXCC_PROGRAM)
			s_excc_slot[(trap_word & 0xffff0000u) == 0x0fff0000u && (trap_word & 0xffffu) < 16
			            ? (trap_word & 0xffffu) : 16]++;
		if (__builtin_expect(__atomic_load_n(&s_excc_first_ns[cls], __ATOMIC_RELAXED) == EXCC_FIRST_UNSET, 0)) {
			uint64_t expected = EXCC_FIRST_UNSET;
			__atomic_compare_exchange_n(&s_excc_first_ns[cls], &expected, dt_ns, false,
			                            __ATOMIC_RELEASE, __ATOMIC_RELAXED);
		}
	}
	if (!s_srd_on || !s_srd_rom_ok) return;
	uint32 pa = 0;
	const char *why = NULL;
	if (!srd_resolve(&pa, &why)) {
		if (strcmp(why, "translate-fail") == 0) s_srd_xlate_fail++;	/* kept as its own counter */
		else {
			if (!s_srd_refused) s_srd_refuse_why = why;
			s_srd_refused++;
		}
		return;
	}
	s_srd_samples++;
	s_srd_exist = vm_phys_read_memory_4(pa);
	const uint32 inuse = vm_phys_read_memory_4(pa + 4u);
	if (inuse != s_srd_last_inuse) {
		s_srd_changes++;
		s_srd_last_inuse = inuse;
	}
	const uint32 depth = (uint32)__builtin_popcount(inuse);
	s_srd_hist[depth]++;
	if (depth > s_srd_max) { s_srd_max = depth; s_srd_max_t = t; }
	if (depth > 2 && s_srd_first_gt2_t < 0) {
		/* Healthy QEMU never holds more than 2 records (r1/r2, ~9.3k allocations). */
		s_srd_first_gt2_t = t;
		s_srd_first_gt2_class = cls;
		saverec_return_warn(depth, {pa + 4u, s_srd_exist, inuse});
		fprintf(stderr, "[SAVEREC-DEPTH] WARN depth=%u > 2 at t=%.3f class=%s inuse=0x%08x exist=0x%08x\n",
		        depth, t, s_excc_name[cls], inuse, s_srd_exist);
	}
}

/* #284: "the NK has published its EXT vector at the LIVE KDP" — set once, from the
 * DEC seam (the one seam that reliably runs with a valid SDR1). Read by the 60Hz
 * host tick (SheepNkExtVectorLive) to hold the EXT drive until the NK can actually
 * RECEIVE an external interrupt. Written on the CPU thread, read on the 60Hz
 * thread: a monotonic 0->1 latch, so a stale read is benign (worst case: the drive
 * arms one tick late). Full rationale at the write site (the DEC resolve). */
static volatile uint32 g_nk_ext_vector_live = 0;
extern "C" int SheepNkExtVectorLive(void) { return g_nk_ext_vector_live ? 1 : 0; }

/* #1882 NS_M18_NK_WINDOW_GUARD (DEFAULT-OFF). Definitions sit beside
 * sigsegv_handler, which consumes them; rationale in nk_window_guard.h. */
static volatile uint32 g_nkwg_armed = 0;
static void ns_nk_window_guard_arm(uint32 live_kdp, uint32 live_ext);
static void ns_nk_window_guard_tick(void);
static void ns_nk_window_guard_disarm(const char *why);
/* #2011 NS_M18_RAMTOP_BAND_GUARD (DEFAULT-OFF). Definitions follow the NK guard's;
 * rationale in ramtop_band_guard.h. */
volatile uint32 g_rtbg_armed = 0;
// Private native observer fixture only: a read fault needs PROT_NONE. The
// ordinary band guard remains read-only and keeps its normal writer semantics.
uint32 g_wp4_native_read_guard;
static void ns_rtbg_arm(uint32 sdr1);
static void ns_rtbg_tick(void);
void ns_rtbg_disarm(const char *why);

/* CGRP-INJECT-TEST diagnostic (NS_M18_CGRP_INJECT_TEST, default-OFF): the LIVE
 * SDR1-derived KDP base, captured on the CPU thread at the same seam that latches
 * g_nk_ext_vector_live (where sdr1_reg() is valid). The 60Hz tick thread has no
 * SDR1 access, so it reads this snapshot to derive the CoherenceGroup base
 * (CGRP = *(live_kdp - 0x338)) without racing the CPU's supervisor state.
 * Monotonic 0->live latch (write-once from the CPU thread); a stale read is
 * benign. Read-only observability — set here, never consumed by any boot path. */
static volatile uint32 g_nw_live_kdp = 0;
extern "C" uint32_t SheepGetLiveKDPBase(void) { return g_nw_live_kdp; }
// Live IRP base -- captured from deliver_ext_injection_nk() on first EXT delivery,
// where ns_nk_live_kdp_base(sdr1) gives the real KDP page the NK wrote to.
// The forge KDP page (0x68ffe000) is a DIFFERENT host page from the live KDP, so
// ReadMacInt32(g_nw_kdp - 0x20) reads the stale forge value, not the NK's update.
static uint32_t g_nw_live_irp = 0;
static bool g_nw_ecb_republish_done = false;
static bool g_nw_hwinfo_publish_done = false;
static bool g_nw_dtbase_done = false;
static bool g_nw_uit_done = false;
static bool g_nw_native_driver_bridge_published = false;
static bool g_ns_lowmem_alias_done = false;
static bool g_ns_irp_alias_done = false;
static bool g_ns_legacy_inforecord_not_applicable = false;
static bool g_ns_processor_info_not_applicable = false;
static bool g_ns_context_alias_topup_done = false;
static bool g_ns_forge_topup_done = false;
static int g_ns_vm_page_coord_state = -1;
/* #1858 NS_LOWMEM_ZERO_CANONICAL latch and its receipt counter (consumer: the HEAVY
 * resume seam).  File scope so a same-PID guest Restart can clear them below.  Once
 * latched, the seam stops re-seeding the 68k reset PC at [$4]; that is safe only while
 * the one-per-boot reset continuation cannot run again.  A guest Restart re-runs it, and
 * by then the cold Trampoline's PPC vector copy has put a PPC instruction word
 * (0x7c3342a6, mtsprg 3,r1) at [$4].  A latch kept from generation 1 left it there, and
 * the 68k emulator jumped to NATMEM_EMU+0x7c3342a6: a host SIGSEGV on every second boot
 * of `make e2e-newworld-restart`.  Clearing it makes generation 2 re-seed [$4] like a
 * cold boot until the ROM's own [$0]/[$4] producer runs again and re-latches.
 * Not reset here: ns_lowmem_zero_suspended (unit-62 refusal).  That flag only selects
 * the historical reseed path, which is restart-safe, and whether a later generation
 * may lift it is unit 62's decision, not this seam's. */
static bool g_ns_lowmem_zero_latched = false;
static uint64_t g_ns_lowmem_zero_rewrites = 0;
static bool g_ss_nk_identity_seeded = false;
extern "C" void SheepResetNewWorldBootLatches(void)
{
	if (ns_edp_redirect_reset_stage6())
		ns_xlate_edp_route_changed();
	if (ns_kdp_inforec_alias_live_kdp != 0) {
		ns_kdp_inforec_alias_live_kdp = 0;
		ns_xlate_edp_route_changed();
	}
	/* WP3-K Stage 8 (#2927/#2871): clear the 4 KiB XLATE IRP redirect and its
	 * one-shot latch across same-PID Restart so the next NanoKernel generation
	 * re-validates live_irp and flushes any cached JIT TLB entry for 0x68ff4000.
	 * Default/Routed (irp-one-page off) keeps its historical latch reuse. */
	if (ns_irp_redirect_live_irp != 0 || (ns_wp3_irp_one_page_effective(ns_xlate_armed != 0) && g_ns_irp_alias_done)) {
		ns_irp_redirect_live_irp = 0;
		ns_irp_redirect_note_reset();
		g_ns_irp_alias_done = false;
		ns_xlate_edp_route_changed();
	}
	g_ns_lowmem_zero_latched = false;
	g_ns_lowmem_zero_rewrites = 0;
	/* The guard is keyed to one NanoKernel install; a reboot re-installs it, so
	 * the old protection must not outlive the generation that justified it. */
	if (g_nkwg_armed)
		ns_nk_window_guard_disarm("newworld-boot-latch-reset");
	if (g_rtbg_armed)
		ns_rtbg_disarm("newworld-boot-latch-reset");
	g_nk_ext_vector_live = 0;
	g_nw_live_kdp = 0;
	// Warm Restart resets g_nw_irp_staged and re-runs NK cold init, which
	// allocates a fresh IRP; clear g_nw_live_irp so SheepGetLiveIRPBase()
	// never hands Gen-2's stager Gen-1's stale IRP address.
	__atomic_store_n(&g_nw_live_irp, 0u, __ATOMIC_RELEASE);
	/* Restart re-runs the NanoKernel's cold init, which installs SDR1 (and so
	 * the KDP identity) afresh; RAM size or geometry may differ, so the next
	 * generation must establish its own identity rather than inherit this one. */
	ns_nk_identity_reset_boot(ns_nk_kdp_identity_state());
	g_ss_nk_identity_seeded = false;
	g_nw_ecb_republish_done = false;
	g_nw_hwinfo_publish_done = false;
	g_nw_dtbase_done = false;
	g_nw_uit_done = false;
	g_nw_native_driver_bridge_published = false;
	NQDResetForRestart();
	g_ns_legacy_inforecord_not_applicable = false;
	g_ns_processor_info_not_applicable = false;
	ns_wp3_trap_latch_reset_boot(ns_wp3_trap_latch_state());
	ns_wp3_rfi_latch_reset_boot(ns_wp3_rfi_latch_state());
	/* #447: re-arm the per-generation EXC triage windows (see EXC_LOG_WINDOW).
	 * Diagnostic budgets only -- the cumulative counters are deliberately kept
	 * so the heartbeat and atexit dumps still report process totals. */
	exc_logbase_delivered_dec     = exc_stat_delivered_dec;
	exc_logbase_delivered_sc      = exc_stat_delivered_sc;
	exc_logbase_delivered_program = exc_stat_delivered_program;
	exc_logbase_delivered_ext     = exc_stat_delivered_ext;
}

/* #284: one-shot repoint of the NK's PA_EmulatorIplValue at the DR's real EDP.
 * Default-OFF. Full rationale at the use site (the DEC resolve). */
/* #284: NS_CR2_TRACE — watch the ONE BIT the 68k-interrupt handoff rides on.
 * Arms the AT-THE-RFI trace in ppc-execute.cpp (see ns_cr2_rfi_trace there): my
 * earlier "CR at rfi-return" sampling was NOT at the rfi and its conclusion was
 * retracted. */
extern "C" int      ns_cr2_rfi_trace;
extern "C" int      ns_ext_gen_active;
extern "C" uint32_t ns_ext_origin_pc;
extern "C" uint32_t ns_ext_origin_cr;
static bool ns_cr2_trace_enabled()
{
	static int cached = -1;
	if (cached < 0) {
		const char *e = getenv("NS_CR2_TRACE");
		cached = (e && *e && *e != '0') ? 1 : 0;
		ns_cr2_rfi_trace = cached;
	}
	return cached != 0;
}
/* #317: NS_M18_DR_CR2_INJECT — ⚠ DIAGNOSTIC POKE (default-OFF). Un-fence the MODE_68K
 * paravirtual level-1 injection on newworld so a host VBL posts the DR level cell
 * (forge EDP+0x70=0x8001) + sets cr2 in `r->cr` during the boot-screen spin.
 *
 * RESULT (s422, 2026-07-23, FALSIFIED-INERT): does NOT advance the boot (clearer
 * 0x500086a4 = 0 hits, level-1 handler 0x5000ef20 = 0 hits, park unchanged 0x50004d64).
 * WHY (measured): HandleInterrupt's MODE_68K arm fires only ~47x in a 45s boot (ticks_
 * keepset=47), NOT at 60Hz, and never while the DR is executing the boot-screen loop --
 * the real 60Hz driver is the tick_func host keep-set (main_unix.cpp:4835), which runs on
 * a HOST thread with no DR PPC context, so it cannot set cr2. Additionally, the DR's cr2
 * lives in a live JIT register mid-block; an external write to the saved `r->cr` that
 * returns mid-block can be discarded when the JIT reloads CR. CONCLUSION: cr2 can only be
 * injected cleanly the way the NK does it -- OR'd into the interrupted context's SAVED CR
 * at an exception boundary and restored by rfi. The faithful fix is the NK EXTERNAL ->
 * CommonPIHPath cr2-post path (see the CR2 trace at deliver_ext_injection_nk), not this.
 * Kept env-gated as a documented negative control. See HandleInterrupt MODE_68K use site. */
static bool ns_m18_dr_cr2_inject_enabled()
{
	static int cached = -1;
	if (cached < 0) {
		const char *e = getenv("NS_M18_DR_CR2_INJECT");
		cached = (e && *e && *e != '0') ? 1 : 0;
		if (cached)
			fprintf(stderr, "[DR-CR2] ⚠⚠ NS_M18_DR_CR2_INJECT=1 — DIAGNOSTIC POKE ARMED. "
			        "Un-fences the newworld MODE_68K level-1 injection (forges cr2 into the "
			        "live DR context). MODEL CHECK for #317, must NEVER land default-ON.\n");
	}
	return cached != 0;
}
/* #284: NS_M18_EDP_RELOC — point the emulator's callback vectors at the arena copy
 * it actually executes from. Confirmation intervention; see the use site. */
static uint32 g_edp_reloc_done = 0;
static bool ns_m18_edp_reloc_enabled()
{
	static int cached = -1;
	if (cached < 0) {
		const char *e = getenv("NS_M18_EDP_RELOC");
		cached = (e && *e && *e != '0') ? 1 : 0;
	}
	return cached != 0;
}
/* M7 item 2 (DEFER_NATIVE wake-up edge, INTERRUPT-INJECTION-RECON.md Q4 +
 * re-pin addendum): per-episode re-arm budget. Reset on any non-native
 * decision; spent budget = polling falls back to kick-driven. CPU-thread-only
 * like the stats above. The cap is sized >> the observed transient-window
 * length (~10^2-10^3 records) so window-exit delivery is unaffected. */
#define EXC_NATIVE_REARM_CAP 65536u
static uint32_t exc_native_rearm_used = 0;

/* --- Wave-2 W2-3: the EXC_EXTERNAL pending source (the OpenPIC output) -----
 *
 * F5 atomicity contract: the PIC's bound-output callback (main_unix) runs
 * under the PIC bus-region lock on WHATEVER thread mutated the PIC (the CPU
 * thread via guest MMIO faults, or the scheduler-pump thread via the
 * NS_SCC_RX_INJECT one-shot -> SCC lock -> PIC lock). The flag is therefore a
 * single-copy-atomic 32-bit word (never a plain bool), written with release
 * and read lock-free with acquire at the CPU-thread poll. The CPU kick on the
 * ASSERT edge (TriggerInterrupt — the DEC-expiry idiom) lives with the
 * callback in main_unix; a spurious kick is safe (the hook re-gates on real
 * machine state), a missed kick is not (no 60 Hz safety net on newworld).
 *
 * LEVEL-HELD semantics (rev 2 C1, BINDING): the hook never clears this —
 * only the PIC's deassert edge does (guest IACK/EOI/mask retiring the line,
 * or the source dropping). Mirrors OpenPICOutputAsserted exactly: main_unix
 * forwards BOTH edges.
 *
 * exc_ext_configured: set once at PIC bring-up (NS_NW_PIC on) or by the
 * NS_TEST_EXT_PENDING harness knob. Gates the exc= tuple's 7th field so
 * gated-off boots stay BYTE-IDENTICAL to the pre-W2-3 baseline class. */
static volatile uint32 exc_ext_pending_flag = 0;
static volatile uint32 exc_ext_configured = 0;
/* Tripwire counters (CPU-thread writers in the hook; the SetPending resets
 * run on the asserting thread — benign telemetry races, counts only). */
static uint64_t exc_ext_delivs_this_assert = 0;   // EXT deliveries since the last edge
static uint64_t exc_dec_delivs_while_ext  = 0;    // DEC deliveries with EXT pending, since last EXT delivery/edge
#define EXC_EXT_RUNAWAY_N    16   /* re-delivery runaway guard (rev 2 C1) */
#define EXC_EXT_STARVATION_N 64   /* U13 starvation tripwire (rev 2 tension 2) */

extern "C" int SheepExcExtPending(void)
{
	return __atomic_load_n(&exc_ext_pending_flag, __ATOMIC_ACQUIRE) != 0;
}

extern "C" int SheepExcExtConfigured(void)
{
	return __atomic_load_n(&exc_ext_configured, __ATOMIC_ACQUIRE) != 0;
}

extern "C" void SheepExcExtConfigure(void)
{
	__atomic_store_n(&exc_ext_configured, 1u, __ATOMIC_RELEASE);
}

extern "C" void SheepExcExtSetPending(int asserted)
{
	__atomic_store_n(&exc_ext_pending_flag, asserted ? 1u : 0u, __ATOMIC_RELEASE);
	/* Edge bookkeeping for the tripwires (telemetry-only, racy-benign). */
	exc_ext_delivs_this_assert = 0;
	exc_dec_delivs_while_ext = 0;
	/* First few edges to stderr for live triage (the DEC-delivery idiom).
	 * stdio caveat: the PIC callback path runs under bus locks but never on
	 * the Mach exception-handler thread for the SCC-inject lever (pump
	 * thread) and is bounded (<=6 lines) on the fault path — the macio-stub
	 * first-touch precedent. */
	static uint64_t edge_count = 0;
	if (++edge_count <= 6)
		fprintf(stderr, "[EXC] EXT pending %s (edge #%llu)\n",
		        asserted ? "ASSERTED" : "deasserted",
		        (unsigned long long)edge_count);
}

/* --- M7 Task A (interrupt-injection plan rev 2 A1 + Task 0 Q-I4(c)): the HOST
 * interrupt source — a DEDICATED deliver-once-per-assert-edge latch.
 *
 * THIRD semantics, deliberately beside the two existing ones:
 *   - DEC latch:        one-shot, cleared by the hook on delivery.
 *   - PIC EXT level:    LEVEL-HELD (rev 2 C1, BINDING) — the hook never clears
 *                       exc_ext_pending_flag; only the PIC deassert edge does.
 *                       C1 is UNTOUCHED by this latch: real PIC sources keep
 *                       level-held semantics on their own word.
 *   - HOST irq latch:   deliver-ONCE-per-assert-edge (this word). Armed by a
 *                       0->1 assert edge (SetInterruptFlag's newworld arm),
 *                       CONSUMED at EXT delivery (atomic exchange-0 on the CPU
 *                       thread), re-armed only by the next assert edge.
 *
 * Why not a level: a bare level-held host source is a CLOSED LIVELOCK at this
 * frontier — restart PC = block start (no progress across a delivery), all six
 * EE re-raise compose sites re-deliver on every rfi/mtmsr EE rise, and the
 * retirement site (OP_IRQ's ClearInterruptFlag, emul_op.cpp:841) is
 * HasMacStarted()-gated and unreachable pre-warm-start. Proven in vivo by
 * Task 0: 68,657,433 deliveries/40 s, runaway tripwire, guest frozen
 * (INTERRUPT-INJECTION-RECON.md "A1 livelock proven in vivo").
 *
 * A5 source composition: OR at the POLL site (deliver_pending_dec_exception +
 * the six EE re-raise compose sites) — this latch NEVER writes
 * exc_ext_pending_flag and the PIC path never writes this word, so the two
 * sources cannot clobber each other's edges.
 *
 * F5 atomicity: single-copy-atomic uint32; release store on the asserting
 * thread (host timer / tick threads via SetInterruptFlag), acquire load at the
 * CPU-thread poll, exchange for the edge/consume transitions. The
 * TriggerInterrupt kick on the assert edge lives with the caller (main_unix) —
 * a spurious kick is safe, a missed kick is not (no 60 Hz net on newworld).
 *
 * Counters are racy-benign telemetry (edges on asserting threads, consumed on
 * the CPU thread); exactly-once-per-edge acceptance compares edges vs consumed.
 * exc_host_irq_enabled gates ALL new output (the exc-tuple 7th-field idiom) so
 * gated-off boots stay byte-identical to the E4 baseline class. */
/* S37 Instrument B (NS_M18_IRQ_TRACE) chain tracer — defined in mmio_bus.cpp. */
extern "C" void ns_m18_irq_trace(const char *stage, uint32_t val, uint32_t aux);

static newsheep::HostExtInputLatch exc_host_irq_input;
static volatile uint32 exc_host_irq_enabled = 0;
static uint64_t exc_host_irq_edges = 0;      /* 0->1 assert edges */
static uint64_t exc_host_irq_consumed = 0;   /* latch consumptions at EXT delivery */
static uint64_t exc_host_irq_deasserts = 0;  /* level retired with latch still armed */
/* #3258 (WP3 stage 4 part one): split of exc_host_irq_consumed by whether the
 * OpenPIC output level was also pending when the delivering poll acquired the
 * latch receipt. host_only + with_pic == consumed. Count only: nothing reads
 * these but the formatter, so delivery is unchanged.
 * What it does NOT establish: with_pic says the PIC level was set at that poll,
 * not that the PIC level came from the same SetInterruptFlag event as the latch
 * edge (another source on the PIC could hold it), and not that the PIC alone
 * would have delivered at the same boundary. host_only counts deliveries the
 * latch alone made possible at that poll; it does not say whether the PIC would
 * have raised the same EXT a little later. Kicks the latch caused through
 * ExcAsyncPending() without a delivery are not counted here at all. */
static uint64_t exc_host_irq_consumed_host_only = 0;
static uint64_t exc_host_irq_consumed_with_pic = 0;

struct ExtEoiChainEvent {
	uint64_t seq;
	uint32_t stage;
	uint32_t a;
	uint32_t b;
};
static ExtEoiChainEvent g_ext_eoi_chain[512] = {};
static uint64_t g_ext_eoi_chain_seq = 0;
static uint64_t g_ext_eoi_chain_stage_counts[16] = {};
static int g_ext_eoi_ring_registered = 0;

/*
 * Preserve the first guest-return events after the most recent display IACK.
 * The ordinary rolling ring is deliberately small; on the one-short failure
 * unrelated 68k work continues for tens of seconds and overwrites the missing
 * transaction. This capture resets only on a new source-0x1d IACK and remains
 * open until that same source is EOI'd, so an unretired transaction survives
 * to the terminal dump without stopping or changing the guest.
 */
struct ExtEoiDisplayTxn {
	bool open;
	uint64_t serial;
	uint64_t events;
	uint64_t stage_counts[16];
	ExtEoiChainEvent first[96];
	uint32_t first_n;
};
static ExtEoiDisplayTxn g_ext_eoi_display_txn = {};
struct ExtEoiAdbopSample {
	uint64_t calls;
	bool capturing;
	bool complete;
	uint32_t entry_pc;
	uint32_t entry_cr;
	uint32_t saved_pc;
	uint32_t saved_cr;
	uint32_t return_pc;
	uint32_t return_cr;
};
static ExtEoiAdbopSample g_ext_eoi_adbop_sample = {};
extern "C" volatile uint32_t g_ext_eoi_display_txn_open = 0;
extern "C" volatile uint32_t g_ext_eoi_dr_sample_budget = 0;
extern "C" volatile uint32_t g_ext_eoi_frame_sample_budget = 0;
extern "C" volatile uint32_t g_ext_eoi_rfi_sample_budget = 0;

static int ns_ext_eoi_audit_enabled()
{
	static int s = -1;
	if (__builtin_expect(s < 0, false)) {
		const char *e = getenv("NS_M18_EXT_EOI_AUDIT");
		s = (e && *e && strcmp(e, "0")) ? 1 : 0;
	}
	return s;
}

static int ns_ext_eoi_ring_enabled()
{
	static int s = -1;
	if (__builtin_expect(s < 0, false)) {
		const char *e = getenv("NS_M18_EXT_EOI_RING");
		s = (e && *e && strcmp(e, "0")) ? 1 : 0;
	}
	return s;
}

static void ns_ext_eoi_ring_dump()
{
	if (!g_ext_eoi_chain_seq)
		return;
	fprintf(stderr,
	        "[EXT-EOI-CHAIN] events=%llu slot4=%llu iack=%llu eoi=%llu "
	        "ext-rfi=%llu priority-gate=%llu priority-operands=%llu "
	        "(last up to 64)\n",
	        (unsigned long long)g_ext_eoi_chain_seq,
	        (unsigned long long)g_ext_eoi_chain_stage_counts[1],
	        (unsigned long long)g_ext_eoi_chain_stage_counts[2],
	        (unsigned long long)g_ext_eoi_chain_stage_counts[3],
	        (unsigned long long)g_ext_eoi_chain_stage_counts[5],
	        (unsigned long long)g_ext_eoi_chain_stage_counts[13],
	        (unsigned long long)g_ext_eoi_chain_stage_counts[12]);
	const uint64_t first = g_ext_eoi_chain_seq > 64 ? g_ext_eoi_chain_seq - 64 : 0;
	for (uint64_t seq = first; seq < g_ext_eoi_chain_seq; seq++) {
		const ExtEoiChainEvent &event = g_ext_eoi_chain[seq % 512];
		if (event.seq != seq + 1)
			continue;
		fprintf(stderr,
		        "[EXT-EOI-CHAIN]   seq=%llu stage=%u a=%08x b=%08x\n",
		        (unsigned long long)event.seq, event.stage, event.a, event.b);
	}
	fprintf(stderr,
	        "[EXT-EOI-TXN] serial=%llu open=%d events=%llu "
	        "slot4=%llu iack=%llu eoi=%llu ext-rfi=%llu "
	        "priority-gate=%llu priority-operands=%llu\n",
	        (unsigned long long)g_ext_eoi_display_txn.serial,
	        g_ext_eoi_display_txn.open ? 1 : 0,
	        (unsigned long long)g_ext_eoi_display_txn.events,
	        (unsigned long long)g_ext_eoi_display_txn.stage_counts[1],
	        (unsigned long long)g_ext_eoi_display_txn.stage_counts[2],
	        (unsigned long long)g_ext_eoi_display_txn.stage_counts[3],
	        (unsigned long long)g_ext_eoi_display_txn.stage_counts[5],
	        (unsigned long long)g_ext_eoi_display_txn.stage_counts[13],
	        (unsigned long long)g_ext_eoi_display_txn.stage_counts[12]);
	fprintf(stderr,
	        "[EXT-EOI-ADBOP] calls-while-display-open=%llu "
	        "first-gt={complete=%d entry-pc=%08x entry-cr=%08x "
	        "saved-pc=%08x saved-cr=%08x return-pc=%08x return-cr=%08x}\n",
	        (unsigned long long)g_ext_eoi_adbop_sample.calls,
	        g_ext_eoi_adbop_sample.complete ? 1 : 0,
	        g_ext_eoi_adbop_sample.entry_pc,
	        g_ext_eoi_adbop_sample.entry_cr,
	        g_ext_eoi_adbop_sample.saved_pc,
	        g_ext_eoi_adbop_sample.saved_cr,
	        g_ext_eoi_adbop_sample.return_pc,
	        g_ext_eoi_adbop_sample.return_cr);
	for (uint32_t i = 0; i < g_ext_eoi_display_txn.first_n; i++) {
		const ExtEoiChainEvent &event = g_ext_eoi_display_txn.first[i];
		fprintf(stderr,
		        "[EXT-EOI-TXN]   event=%llu stage=%u a=%08x b=%08x\n",
		        (unsigned long long)event.seq, event.stage, event.a, event.b);
	}
}

extern "C" void ns_ext_eoi_chain_event(uint32_t stage, uint32_t a, uint32_t b)
{
	if (!ns_ext_eoi_ring_enabled() || stage == 0 || stage >= 16)
		return;
	if (!g_ext_eoi_ring_registered) {
		atexit(ns_ext_eoi_ring_dump);
		g_ext_eoi_ring_registered = 1;
	}
	const uint64_t seq = g_ext_eoi_chain_seq++;
	ExtEoiChainEvent &event = g_ext_eoi_chain[seq % 512];
	event.seq = seq + 1;
	event.stage = stage;
	event.a = a;
	event.b = b;
	g_ext_eoi_chain_stage_counts[stage]++;
	if (stage == 6) {
		g_ext_eoi_adbop_sample.calls++;
		if (!g_ext_eoi_adbop_sample.complete &&
		    !g_ext_eoi_adbop_sample.capturing &&
		    (b & 0x00400000u)) {
			g_ext_eoi_adbop_sample.capturing = true;
			g_ext_eoi_adbop_sample.entry_pc = a;
			g_ext_eoi_adbop_sample.entry_cr = b;
		}
	} else if (stage == 7 && g_ext_eoi_adbop_sample.capturing) {
		g_ext_eoi_adbop_sample.saved_pc = a;
		g_ext_eoi_adbop_sample.saved_cr = b;
	} else if (stage == 8 && g_ext_eoi_adbop_sample.capturing) {
		g_ext_eoi_adbop_sample.return_pc = a;
		g_ext_eoi_adbop_sample.return_cr = b;
		g_ext_eoi_adbop_sample.capturing = false;
		g_ext_eoi_adbop_sample.complete = true;
	}

	if (stage == 2 && a == 0x1d) {
		const uint64_t serial = g_ext_eoi_display_txn.serial + 1;
		memset(&g_ext_eoi_display_txn, 0, sizeof(g_ext_eoi_display_txn));
		g_ext_eoi_display_txn.open = true;
		g_ext_eoi_display_txn_open = 1;
		g_ext_eoi_dr_sample_budget = 16;
		g_ext_eoi_frame_sample_budget = 8;
		g_ext_eoi_rfi_sample_budget = 8;
		g_ext_eoi_display_txn.serial = serial;
	}
	if (g_ext_eoi_display_txn.open) {
		g_ext_eoi_display_txn.events++;
		g_ext_eoi_display_txn.stage_counts[stage]++;
		if (g_ext_eoi_display_txn.first_n <
		    sizeof(g_ext_eoi_display_txn.first) /
		        sizeof(g_ext_eoi_display_txn.first[0])) {
			ExtEoiChainEvent &txn_event =
			    g_ext_eoi_display_txn.first[g_ext_eoi_display_txn.first_n++];
			txn_event.seq = g_ext_eoi_display_txn.events;
			txn_event.stage = stage;
			txn_event.a = a;
			txn_event.b = b;
		}
		if (stage == 3 && a == 0x1d) {
			g_ext_eoi_display_txn.open = false;
			g_ext_eoi_display_txn_open = 0;
			g_ext_eoi_dr_sample_budget = 0;
			g_ext_eoi_frame_sample_budget = 0;
			g_ext_eoi_rfi_sample_budget = 0;
		}
	}
}

/*
 * One-shot source-0x1d retirement observers. The JIT call is emitted only at
 * 0x6806c44c, after the DR has computed every operand of its priority gate.
 * Stage 13 records {pending level r7, new IPL r6, CR}; stage 12 records the
 * posted EDP+0x70 word and EDP identity; stages 14/15 record {new SR, LR} and
 * {68k fetch pointer, packed emulator state}. At the RTE frame load,
 * stages 10/11 record {saved SR, format/vector, saved PC} and {frame address,
 * 68k fetch pointer}. Stage 5 records {ExternalInt6 SRR0, CR} at the exact
 * family-derived ExternalInt6 terminal instruction. Stages 6/7/8 record
 * `_ADBOp` EmulOp {entry PC, entry CR},
 * {return PC, selected saved CR}, and {written-back PC, written-back CR}.
 * Sixteen priority samples, eight RTE frames, and eight ExternalInt6 returns
 * per display transaction preserve the full masked-entry to IPL-lower sequence
 * while remaining bounded.
 */
extern "C" void ns_ext_eoi_dr_stage(uint32_t r6, uint32_t r7,
                                    uint32_t r31, uint32_t cr, uint32_t r4,
                                    uint32_t lr, uint32_t r24, uint32_t r25)
{
	if (!g_ext_eoi_dr_sample_budget)
		return;
	g_ext_eoi_dr_sample_budget--;
	uint32_t edp_word = 0xffffffffu;
	if (r31 >= 0x68000000u && r31 < 0x69000000u)
		edp_word = vm_read_memory_4(r31 + 0x70u);
	ns_ext_eoi_chain_event(13, (r7 << 8) | (r6 & 0xffu), cr);
	ns_ext_eoi_chain_event(12, edp_word, r31);
	ns_ext_eoi_chain_event(14, r4, lr);
	ns_ext_eoi_chain_event(15, r24, r25);
}

extern "C" void ns_ext_eoi_frame_stage(uint32_t r1, uint32_t r24)
{
	if (!g_ext_eoi_frame_sample_budget)
		return;
	g_ext_eoi_frame_sample_budget--;
	const uint32_t sr = vm_read_memory_2(r1);
	const uint32_t pc = vm_read_memory_4(r1 + 2u);
	const uint32_t format = vm_read_memory_2(r1 + 6u);
	ns_ext_eoi_chain_event(10, (sr << 16) | format, pc);
	ns_ext_eoi_chain_event(11, r1, r24);
}

extern "C" void ns_ext_eoi_rfi_stage(uint32_t srr0, uint32_t cr)
{
	if (!g_ext_eoi_rfi_sample_budget)
		return;
	g_ext_eoi_rfi_sample_budget--;
	ns_ext_eoi_chain_event(5, srr0, cr);
}

static uint64_t g_ext_slot4_audit_count = 0;
extern "C" uint64_t ns_ext_slot4_audit_count()
{
	return g_ext_slot4_audit_count;
}
// Legacy #269 DR-context classifiers retained only for default-off EXT/CR2
// diagnostics and the capture-only rfi audit. They no longer authorize a host
// register writeback: the retired S61 intervention corrupted guest register state.
// NW trampoline KDP address — set once when the trampoline block runs.
static uint32_t g_nw_kdp = 0;

extern "C" int SheepExcHostIrqPending(void)
{
	return exc_host_irq_input.acquire_pending().valid();
}

bool ExcAsyncPending()
{
	return VirtClockDECPending(&g_virt_clock) || SheepExcExtPending() || SheepExcHostIrqPending();
}


extern "C" int SheepExcHostIrqEnabled(void)
{
	return __atomic_load_n(&exc_host_irq_enabled, __ATOMIC_ACQUIRE) != 0;
}

extern "C" void SheepExcHostIrqConfigure(void)
{
	__atomic_store_n(&exc_host_irq_enabled, 1u, __ATOMIC_RELEASE);
	SheepExcExtConfigure();		/* exc= tuple gains the 7th field */
}

/* Assert edge. Returns 1 iff this call armed the latch (a true 0->1 edge —
 * the caller kicks the CPU thread on exactly those); an already-armed latch
 * is NOT a new edge (the pending delivery will service it). */
extern "C" int SheepExcHostIrqAssert(void)
{
	// #61 EDGE-PRODUCTION TRACE (NS_NW_HOSTIRQ_EDGE_TRACE=1, default-off): count
	// every Assert CALL and its outcome (fresh 0->1 edge vs already-armed), to
	// learn WHY edges cap at 2 — is Assert even called >2x late in boot, and if
	// so does the latch stay armed (consume not running) so no fresh edge arms?
	// Log-sampled at powers of two so it can't flood the race-sensitive boot.
	static int s_edge_trace = -1;
	if (__builtin_expect(s_edge_trace < 0, false)) {
		const char *e = getenv("NS_NW_HOSTIRQ_EDGE_TRACE");
		s_edge_trace = (e && *e && *e != '0') ? 1 : 0;
	}
	if (s_edge_trace) {
		static uint64_t calls = 0, armed_hits = 0;
		bool was_armed = exc_host_irq_input.acquire_pending().valid();
		calls++; if (was_armed) armed_hits++;
		if ((calls & (calls - 1)) == 0)
			fprintf(stderr, "[EDGE-TRACE] Assert calls=%llu edges=%llu consumed=%llu armed_at_call=%llu (latch_now=%d)\n",
			        (unsigned long long)calls, (unsigned long long)exc_host_irq_edges,
			        (unsigned long long)exc_host_irq_consumed, (unsigned long long)armed_hits, (int)was_armed);
	}
	const newsheep::HostExtInputReceipt receipt = exc_host_irq_input.assert_edge();
	if (!receipt.valid()) {
		ns_m18_irq_trace("HOSTIRQ-armed", 0, 1);   // S37 Instr B (iii) — already armed
		return 0;
	}
	exc_host_irq_edges++;
	ns_m18_irq_trace("HOSTIRQ-assert", 1, (uint32_t)exc_host_irq_edges);  // S37 Instr B (iii)
	/* Tripwire edge bookkeeping — same idiom as SheepExcExtSetPending
	 * (telemetry-only, racy-benign).
	 * M7 Task C pre-flip item 4 (Task-A review P3) — ACCEPTED-WITH-NOTE:
	 * these episode counters are SHARED with the PIC level source, so a host
	 * assert edge resets the PIC's runaway/starvation episode arithmetic and
	 * could mask a PIC re-delivery runaway. Accepted for the host-only
	 * default state (NS_NW_PIC's default stays HELD; in the co-armed TEST
	 * cluster the PIC's only live source IS this host line, so there is no
	 * independent PIC episode to mask). Before any DEFAULT state co-arms
	 * NS_NW_PIC with independent device sources (SCC 0x25 / VIA 0x19), split
	 * the episode counters per source — recorded in the M7 plan Task C
	 * dispositions. */
	exc_ext_delivs_this_assert = 0;
	exc_dec_delivs_while_ext = 0;
	static uint64_t hedge_count = 0;
	if (++hedge_count <= 6)
		fprintf(stderr, "[EXC] EXT pending ASSERTED (host-irq latch, edge #%llu)\n",
		        (unsigned long long)hedge_count);
	return 1;
}

/* Deassert edge: the level predicate (InterruptFlags != 0, Q-I4(a)) went
 * false with the latch still armed — retire it un-delivered. Pre-warm-start
 * this never fires (no route clears InterruptFlags before [0xcfc]=='WLSC'). */
extern "C" void SheepExcHostIrqDeassert(void)
{
	if (exc_host_irq_input.deassert())
		exc_host_irq_deasserts++;
}

/* CPU-thread exact-receipt consume after architectural EXT application. */
static void exc_host_irq_consume(newsheep::HostExtInputReceipt receipt, bool pic_pending)
{
	if (exc_host_irq_input.consume(receipt)) {
		exc_host_irq_consumed++;
		++(pic_pending ? exc_host_irq_consumed_with_pic : exc_host_irq_consumed_host_only);
		ns_m18_irq_trace("CONSUME", 1, (uint32_t)exc_host_irq_consumed);  // S37 Instr B (iv)
	}
}

/* Telemetry formatter for the term-dump/crash paths. Returns 0 (no output)
 * unless the NS_NW_HOST_IRQ bring-up (or the harness knob) enabled the
 * source — gated-off boots stay byte-identical. */
extern "C" int SheepExcHostIrqFormatStats(char *buf, int len)
{
	if (!SheepExcHostIrqEnabled())
		return 0;
	snprintf(buf, len, "edges=%llu consumed=%llu host_only=%llu with_pic=%llu deasserts=%llu pending=%u",
	         (unsigned long long)exc_host_irq_edges,
	         (unsigned long long)exc_host_irq_consumed,
	         (unsigned long long)exc_host_irq_consumed_host_only,
	         (unsigned long long)exc_host_irq_consumed_with_pic,
	         (unsigned long long)exc_host_irq_deasserts,
	         exc_host_irq_input.acquire_pending().valid() ? 1u : 0u);
	return 1;
}

// Return the live IRP base. Captured on first EXT delivery from the live
// KDP page (ns_nk_live_kdp_base(sdr1) in deliver_ext_injection_nk).
// The forge KDP page at 0x68ffe000 is a different host page from the live
// KDP — ReadMacInt32(forge_kdp - 0x20) reads the stale forge value, not
// the NK's update. Returns 0 until the first EXT delivery fires.

extern "C" uint32_t SheepGetLiveIRPBase(void)
{
	return __atomic_load_n(&g_nw_live_irp, __ATOMIC_ACQUIRE);
}

/* FE1F-service-surface Task C (the authorized fix-budget item, Task B record):
 * the SC delivered-print caps at 5 (live-triage idiom), which left selectors
 * #6+ unenumerated once the FE1F surface pushed delivered_sc past 5 (13 on the
 * Task-A/B boots, only #1-5 printed). Counters-for-counts (plan rev 2 P-m6):
 * per-selector delivery counts, first 16 DISTINCT selectors in arrival order
 * (NK gateway bounds-checks selectors vs 0x86; the boot path uses a handful).
 * Dumped once at exit (atexit, armed on first delivery — newworld-only by
 * construction: the shim is only called on the resolved newworld sc path) and
 * explicitly on the crash path (atexit does not fire there). The cap-5 triage
 * prints stay unchanged. */
/* #2847 PK step 0: the 16-entry cap left 46,573 deliveries per boot unnamed (S-K
 * addendum). The array holds 160; the default cap stays 16 so every existing log
 * line is unchanged, and only NS_PK_REF_DUMP=1 widens it (exc_sc_sel_cap()). */
static struct { uint32 sel; uint64_t n; } exc_sc_sel_counts[160];
static unsigned exc_sc_sel_distinct = 0;
static uint64_t exc_sc_sel_overflow = 0;	// deliveries beyond 16 distinct selectors
static bool exc_sc_sel_dumped = false;
static unsigned exc_sc_sel_cap(void)
{
	return (PkRefDumpArmed() || PkKtraceArmed()) ? 160u : 16u;
}

/* #3218 review: the delivered-exception totals for the NS_EXC_RATE_SAMPLE sampler (main_unix.cpp):
 * dec, sc, program, ext, in that order.  CPU-thread reads of CPU-thread counters. */
extern "C" void SheepExcDeliveredCounts(uint64_t out[4])
{
	out[0] = exc_stat_delivered_dec;
	out[1] = exc_stat_delivered_sc;
	out[2] = exc_stat_delivered_program;
	out[3] = exc_stat_delivered_ext;
}

static void exc_dump_sc_selectors(void)
{
	if (exc_sc_sel_dumped || exc_sc_sel_distinct == 0)
		return;
	exc_sc_sel_dumped = true;
	fprintf(stderr, "[EXC] sc selectors (arrival order, distinct=%u):", exc_sc_sel_distinct);
	for (unsigned i = 0; i < exc_sc_sel_distinct; i++)
		fprintf(stderr, " 0x%02x x%llu", exc_sc_sel_counts[i].sel,
		        (unsigned long long)exc_sc_sel_counts[i].n);
	if (exc_sc_sel_overflow)
		fprintf(stderr, " (+%llu deliveries beyond %u distinct)",
		        (unsigned long long)exc_sc_sel_overflow, exc_sc_sel_cap());
	fprintf(stderr, "\n");
}

// Emulation time statistics
#ifndef EMUL_TIME_STATS
#define EMUL_TIME_STATS 0
#endif

#if EMUL_TIME_STATS
static clock_t emul_start_time;
static uint32 interrupt_count = 0, ppc_interrupt_count = 0;
static clock_t interrupt_time = 0;
static uint32 exec68k_count = 0;
static clock_t exec68k_time = 0;
static uint32 native_exec_count = 0;
static clock_t native_exec_time = 0;
static uint32 macos_exec_count = 0;
static clock_t macos_exec_time = 0;
#endif

static void enter_mon(void)
{
	// Start up mon in real-mode
#if ENABLE_MON
	const char *arg[4] = {"mon", "-m", "-r", NULL};
	mon(3, arg);
#endif
}

// From main_*.cpp
extern uintptr SignalStackBase();

// From rsrc_patches.cpp
extern "C" void check_load_invoc(uint32 type, int16 id, uint32 h);
extern "C" void named_check_load_invoc(uint32 type, uint32 name, uint32 h);

#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
// From ppc-cpu.cpp: dump the NS_JIT_TRACE_RING execution history (crash diagnosis)
extern "C" void ppc_jit_dump_trace_ring(void);
// From ppc-cpu.cpp: once-guarded crash flush of the NS_DR_R24_RING 68k-PC ring.
// Called EARLY in the SIGSEGV handler (before the re-fault-prone register/disasm
// dumps) so the ring survives a re-fault; no-op unless NS_DR_R24_RING=1.
extern "C" void ppc_jit_r24ring_crash_flush(void);
/* #1126/#1128: NS_JIT_A0_WATCH table, flushed here because atexit never runs
 * on the signal-death path and the crashing run is the one whose evidence matters. */
extern "C" void ppc_jit_a0_watch_crash_flush(void);
// From ppc-cpu.cpp: once-guarded crash flush of NS_M18_REACH latch results.
// No-op unless NS_M18_REACH is set; called alongside the r24ring flush.
extern "C" void ppc_jit_reach_crash_flush(void);
// From ppc-cpu.cpp: once-guarded crash flush of the NS_M18_TRACE_68K window ring.
// No-op unless NS_M18_TRACE_68K is set; called alongside the r24ring flush.
extern "C" void ns_m18_t68k_crash_flush(void);
// #205: async-signal-safe crash drains of the L3 guest-store trace DB (arena JIT-inline
// seam in ppc-jit.cpp; interp seam in ppc-cpu.cpp). atexit is bypassed on EXIT 133, so a
// crash-terminated boot otherwise yields ZERO offline queries -- blind to exactly the crash
// walls that matter. Both drain via write(2) to a fd pre-opened at arm time (no fopen/malloc
// in the handler); no-op unless NS_M18_TRACEDB_JIT / NS_M18_TRACEDB is armed. Called EARLY,
// alongside the r24ring flush, before the re-fault-prone register/disasm dumps.
extern "C" void ppc_jit_tracedb_crash_flush(void);   // arena JIT-inline seam
extern "C" void store_tracedb_crash_flush(void);     // interpreter seam
// From ppc-cpu.cpp: record an EMUL_OP entry ('E') / return ('R') into the trace ring.
// a_regs points at gpr[16] (8 consecutive uint32s = 68k A0-A7).
extern "C" void ppc_jit_ring_record_emulop(char type, uint32 pc68k, uint32 op,
                                           uint32 d0, uint32 d1, uint32 sp, const uint32 *a_regs);
#endif

// PowerPC EmulOp to exit from emulation loop: declared in sheepshaver_glue_internal.h

// Enable Execute68k() safety checks?
#define SAFE_EXEC_68K 1

// Save FP state in Execute68k()?
#define SAVE_FP_EXEC_68K 1

// Interrupts in EMUL_OP mode?
#define INTERRUPTS_IN_EMUL_OP_MODE 1

// Interrupts in native mode?
#define INTERRUPTS_IN_NATIVE_MODE 1

// Pointer to Kernel Data
static KernelData * kernel_data;

// SIGSEGV handler
sigsegv_return_t sigsegv_handler(sigsegv_address_t, sigsegv_address_t);

#if PPC_ENABLE_JIT && PPC_REENTRANT_JIT
// Special trampolines for EmulOp and NativeOp
static uint8 *emul_op_trampoline;
static uint8 *native_op_trampoline;
#endif


/**
 *		PowerPC emulator glue with special 'sheep' opcodes
 **/

enum {
	PPC_I(SHEEP) = PPC_I(MAX),
	PPC_I(SHEEP_MAX)
};

#include "sheepshaver_glue_internal.h"


sheepshaver_cpu::sheepshaver_cpu()
	: host_reentry_exec_return_witness_(false),
	  host_reentry_active_token_(0),
	  emul_op_from_dr_68k_(false),
	  emul_op_68k_vbr_(0)
{
	init_decoder();

#if PPC_ENABLE_JIT
	if (PrefsFindBool("jit"))
		enable_jit();
#endif
}

void sheepshaver_cpu::init_decoder()
{
	static const instr_info_t sheep_ii_table[] = {
		{ "sheep",
		  (execute_pmf)&sheepshaver_cpu::execute_sheep,
		  PPC_I(SHEEP),
		  D_form, 6, 0, CFLOW_JUMP | CFLOW_TRAP
		}
	};

	const int ii_count = sizeof(sheep_ii_table)/sizeof(sheep_ii_table[0]);
	D(bug("SheepShaver extra decode table has %d entries\n", ii_count));

	for (int i = 0; i < ii_count; i++) {
		const instr_info_t * ii = &sheep_ii_table[i];
		init_decoder_entry(ii);
	}
}

/*		NativeOp instruction format:
		+------------+-------------------------+--+-----------+------------+
		|      6     |                         |FN|    OP     |      2     |
		+------------+-------------------------+--+-----------+------------+
		 0         5 |6                      18 19 20      25 26        31
*/

typedef bit_field< 19, 19 > FN_field;
typedef bit_field< 20, 25 > NATIVE_OP_field;
typedef bit_field< 26, 31 > EMUL_OP_field;

// Wp3NestedReturnFixture declared in sheepshaver_glue_internal.h.
static_assert(wp3_fixture_native_selector >= NATIVE_OP_MAX, "fixture selector out of range");
Wp3NestedReturnFixture *s_wp3_nested_return_fixture = NULL;

extern "C" bool ns_m18_memsize_legacy_c5_restore(void);

static int ns_nw_vm_provider_page_install_state;
static uint32 ns_nw_vm_provider_page_applied_receipts;

extern "C" void ns_nw_vm_provider_page_install_reset(void)
{
	ns_nw_vm_provider_page_install_state = 0;
	ns_nw_vm_provider_page_applied_receipts = 0;
}

/* #1947 F2 control switch.  Literal "1" restores the pre-#1947 behaviour of
 * writing the provider-page fe4a even when RAMBase == 0, so the change can be
 * measured as a within-binary matched pair.  Anything else (unset, "0",
 * malformed) takes the default skip.  Read once; the install runs once per boot. */
static bool ns_nw_vm_provider_page_force_seam(void)
{
	static int cached = -1;
	if (cached < 0) {
		const char *e = getenv("NS_NW_VM_PROVIDER_PAGE_PHYS_ZERO_SEAM");
		cached = (e && e[0] == '1' && e[1] == '\0') ? 1 : 0;
	}
	return cached != 0;
}

static bool ns_nw_vm_provider_page_install(void)
{
	if (ns_nw_vm_provider_page_install_state == 1)
		return true;
	if (ns_nw_vm_provider_page_install_state < 0 || !MachineProfileIsNewWorld())
		return false;

	/* Selector 0 has now installed the provider in the authenticated CF0
	 * service table.  Its code is a separately allocated live block, so it
	 * cannot be patched while ptch420's resource Handle is loaded.  Search only
	 * the bounded provider body and require both the helper prologue and its
	 * complete caller continuation before replacing the single D7 push.  This
	 * prevents a coincidental move/jsr pair from acquiring page-coordinate
	 * semantics. */
	const uint32 services = ReadMacInt32(0x0cf0u);
	const uint64 ram_end = uint64(RAMBase) + RAMSize;
	if (services < RAMBase || uint64(services) + 0x50u > ram_end) {
		ns_nw_vm_provider_page_install_state = -1;
		return false;
	}
	const uint32 provider = ReadMacInt32(services + 0x4cu);
	const uint32 extent = 0x600u;
	if (provider < RAMBase || uint64(provider) + extent > ram_end) {
		ns_nw_vm_provider_page_install_state = -1;
		return false;
	}

	uint32 match = 0;
	unsigned matches = 0;
	for (uint32 q = provider; q + 34u <= provider + extent; q += 2u) {
		if (ReadMacInt16(q) != 0x2f07u || ReadMacInt16(q + 2u) != 0x4ebau)
			continue;
		const int16 disp = (int16)ReadMacInt16(q + 4u);
		/* 68k d16(PC) uses the extension-word address (q+4) as its PC base. */
		const int64 helper64 = int64(q) + 4 + disp;
		if (helper64 < provider || helper64 + 16 > uint64(provider) + extent)
			continue;
		const uint32 h = (uint32)helper64;
		static const uint16 helper_words[8] = {
			0x4e56, 0x0000, 0x48e7, 0x0318, 0x2e2e, 0x0008, 0x2078, 0x0b78
		};
		static const uint16 caller_words[14] = {
			0x2840, 0x2007, 0x9094, 0x2c00, 0xdcac, 0x0008, 0x206b,
			0x0024, 0x21ae, 0x0008, 0x6c00, 0x4cee, 0x18c0, 0xfff0
		};
		bool exact = true;
		for (unsigned i = 0; i < 8; ++i)
			exact &= ReadMacInt16(h + i * 2u) == helper_words[i];
		for (unsigned i = 0; i < 14; ++i)
			exact &= ReadMacInt16(q + 6u + i * 2u) == caller_words[i];
		if (exact) {
			match = q;
			++matches;
		}
	}
	/* #1947 F2: authentication above runs in both geometries; the decision of
	 * whether to WRITE the seam, and what to return to the shadow publish, is
	 * the pure rule in nw_vm_provider_page_policy.h (offline-tested by
	 * src/machine/test_nw_vm_provider_page_policy.cpp).  The caller aborts on
	 * false, so the RAMBase==0 skip must return true -- see the header. */
	const NsProviderPageVerdict verdict = ns_nw_vm_provider_page_verdict(
		true, matches == 1, RAMBase, ns_nw_vm_provider_page_force_seam());
	if (verdict == NS_PROVIDER_PAGE_REFUSED) {
		fprintf(stderr,
		        "[NW-VM-PROVIDER-PAGE] INSTALL REFUSED services=%08x provider=%08x matches=%u\n",
		        services, provider, matches);
		ns_nw_vm_provider_page_install_state = -1;
		return ns_nw_vm_provider_page_install_ok(verdict);
	}
	if (!ns_nw_vm_provider_page_writes_seam(verdict)) {
		/* Physical-zero RAM: the authored `move.l d7,-(sp)` already pushes a
		 * zero-based page number, so the seam would only re-implement it through
		 * a host round trip (4.8k-7.9k times per VM-on boot, each printing a
		 * `REFUSED` line; #1883 review F2).  Leave the guest's code untouched
		 * and arm nothing.  Printed ONCE (state 1 short-circuits later calls)
		 * with the same services/provider/site fields as INSTALLED, so run-local
		 * checks keyed on those still work and the absence of INSTALLED/REFUSED
		 * lines is not misread as "the provider was never authenticated". */
		ns_nw_vm_provider_page_install_state = 1;
		fprintf(stderr,
		        "[NW-VM-PROVIDER-PAGE] SKIPPED services=%08x provider=%08x site=%08x matches=1 "
		        "mode=physical-zero-organic opcode=2f07 armed=0 (RAMBase=0: authored "
		        "move.l d7,-(sp) runs; no fe4a, no REFUSED lines follow)\n",
		        services, provider, match);
		return ns_nw_vm_provider_page_install_ok(verdict);
	}

	WriteMacInt16(match, M68K_EMUL_OP_FIX_MEMTOP);
	ns_nw_vm_provider_page_arm(match + 2u);
	FlushCodeCache(match, match + 2u);
	ns_nw_vm_provider_page_install_state = 1;
	fprintf(stderr,
	        "[NW-VM-PROVIDER-PAGE] INSTALLED services=%08x provider=%08x site=%08x continuation=%08x matches=1%s\n",
	        services, provider, match, match + 2u,
	        RAMBase == 0 ? " (NS_NW_VM_PROVIDER_PAGE_PHYS_ZERO_SEAM=1: pre-#1947 control)" : "");
	return ns_nw_vm_provider_page_install_ok(verdict);
}

void sheepshaver_cpu::call_execute_emul_op(powerpc_cpu * cpu, uint32 emul_op) {
	static_cast<sheepshaver_cpu *>(cpu)->execute_emul_op(emul_op);
}

// Execute EMUL_OP routine
/* #1621 S0 HLE lane scope (ppc-execute.cpp, NS_M18_FLATMAP_CENSUS_LANES). */
extern "C" uint32_t ns_fl_hle_scope_enter(uint32_t trapping_msr);
extern "C" void ns_fl_hle_scope_leave(uint32_t token);

void sheepshaver_cpu::execute_emul_op(uint32 emul_op, bool preserve_entry_cr)
{
	ScopedHostFpRoundingGuard fp_round_guard(*this);
	if (emul_op == OP_FIX_MEMTOP &&
	    ns_nw_vm_provider_page_consume(gpr(24))) {
		/* Exact ptch420 provider seam replacing `move.l d7,-(sp)`.  Apple's
		 * zero-based RAM makes D7 directly comparable with the provider's
		 * zero-based 12-byte range nodes.  NewSheep's relocated page coordinate
		 * carries RAMBase>>12; retain the normalized value through the helper and
		 * the caller's subsequent D6 index arithmetic, then the authored MOVEM
		 * restores D7.  Plainly: adapt this bounded page lookup, never its pointer
		 * or the shared range list.  The helper immediately overwrites CCR while
		 * scanning, so preserving entry CCR is equivalent at its return boundary. */
		const uint32 page_base = RAMBase >> 12;
		const uint64 page_end = ((uint64)RAMBase + (uint64)RAMSize + 0xfffu) >> 12;
		const uint32 before = gpr(15); // 68k D7
		const bool shape = MachineProfileIsNewWorld() && RAMBase != 0 &&
		        (RAMBase & 0xfffu) == 0 && before >= page_base &&
		        (uint64)before < page_end;
		if (shape) {
			gpr(15) = before - page_base;
			if (ns_nw_vm_provider_page_applied_receipts++ == 0)
				fprintf(stderr,
				        "[NW-VM-PROVIDER-PAGE] applied D7=%08x->%08x "
				        "(later matches suppressed)\n",
				        before, (uint32)gpr(15));
		} else {
			fprintf(stderr, "[NW-VM-PROVIDER-PAGE] REFUSED D7=%08x base=%08x size=%08x\n",
			        before, RAMBase, RAMSize);
		}
		gpr(1) -= 4;
		vm_write_memory_4(gpr(1), gpr(15));
		return;
	}
	if (emul_op == OP_FIX_MEMTOP &&
	    ns_nw_vm_range_adapter_consume(gpr(24))) {
		/* Exact ptch420 +0x127e replaces `move.l d4,-(sp)` after TST/CMP have
		 * already made their decisions. Push the zero-based lookup key and
		 * normalize only the already-derived D5/D6 page coordinates. D4 remains
		 * the relocated pointer because +0x132a later accesses memory through it.
		 * Keeping the shared descriptor zero-based also preserves the authentic
		 * later [0,SysZone) query. This op does not touch CR/XER. */
		const uint32 count = gpr(11); // 68k D3
		const uint32 base = gpr(12);  // 68k D4
		const uint32 end = gpr(8);    // 68k D0, inclusive
		const uint32 page_base = RAMBase >> 12;
		const uint64 ram_end = (uint64)RAMBase + (uint64)RAMSize;
		const bool canonical_shape = MachineProfileIsNewWorld() &&
		        RAMBase != 0 && (RAMBase & 0xfffu) == 0 && count != 0 &&
		        end >= base && base >= RAMBase && (uint64)end < ram_end &&
		        gpr(13) == (base >> 12) && gpr(14) == (end >> 12) &&
		        gpr(13) >= page_base && gpr(14) >= page_base;
		/* A second authentic caller asks [0, SysZone+0x20).  On NewSheep the
		 * SysZone pointer is relocated although the interval deliberately starts
		 * at low memory zero.  Normalize only its derived last-page coordinate;
		 * D4=0 must remain zero because the later page-touch loop really walks the
		 * coherent low-memory aperture. */
		const bool zero_to_relocated_shape = MachineProfileIsNewWorld() &&
		        RAMBase != 0 && (RAMBase & 0xfffu) == 0 && base == 0 &&
		        count != 0 && end == count - 1 && end >= RAMBase &&
		        (uint64)(end - RAMBase) < (uint64)RAMSize &&
		        gpr(13) == 0 && gpr(14) == (end >> 12) &&
		        gpr(14) >= page_base;
		const bool tops_restored = ns_nw_vm_range_adapter_restore_once();
		static uint32 range_receipts;
		uint32 lookup_base = base;
		if (canonical_shape && tops_restored) {
			const uint32 first = gpr(13), last = gpr(14);
			lookup_base = base - RAMBase;
			gpr(13) = first - page_base;
			gpr(14) = last - page_base;
			if (range_receipts++ < 16) fprintf(stderr,
			        "[NW-VM-RANGE-COORD] applied bytes=%08x..%08x "
			        "pages=%08x..%08x->%08x..%08x count=%08x\n",
			        base, end, first, last, (uint32)gpr(13),
			        (uint32)gpr(14), count);
		} else if (zero_to_relocated_shape && tops_restored) {
			const uint32 last = gpr(14);
			gpr(14) = last - page_base;
			if (range_receipts++ < 16) fprintf(stderr,
			        "[NW-VM-RANGE-COORD] applied zero-span end=%08x "
			        "last-page=%08x->%08x count=%08x\n",
			        end, last, (uint32)gpr(14), count);
		} else {
			if (range_receipts++ < 16) fprintf(stderr,
			        "[NW-VM-RANGE-COORD] canonical bytes=%08x..%08x "
			        "pages=%08x..%08x count=%08x restored=%u\n",
			        base, end, (uint32)gpr(13), (uint32)gpr(14), count,
			        tops_restored ? 1u : 0u);
		}
		gpr(1) -= 4;
		vm_write_memory_4(gpr(1), lookup_base); // reproduce move.l d4,-(sp)
		return;
	}
	if (emul_op == PPC_OP_NW_VM_PAGE_COORD) {
		/* Exact copied-NanoKernel VMDispatch selector-0 seam.  The authentic
		 * instruction is lwz r9,0x6ac(r1); reproduce that load unconditionally.
		 * Its immediately preceding arithmetic made r8 an end-page coordinate by
		 * shifting a relocated NewSheep pointer.  Apple's zero-based machine makes
		 * that numerically comparable with the page count in r9; NewSheep's RAMBase
		 * does not.  Normalize only this dead-after-compare temporary.
		 *
		 * KDP+0x6ac is `TotalPhysicalPages` (upstream elliotnunn/OldKern KDP.h; see
		 * docs/planning/sheepshaver-research/KDP-FIELD-MAP.md).  In THIS window it is
		 * a BOUND and nothing else: the two compares it feeds are `cmplw r8,r9` ->
		 * `li r3,4; bgt` and `cmplw r4,r9` -> `li r3,5; blt`, i.e. VMInit's fail-4 /
		 * fail-5 admission checks.  It does NOT size or index VM's page arrays --
		 * that count is KDP+0x6a8 `VMLogicalPages`, loaded in the separate array
		 * window (`lwz r5,0x6a8(r1)`, kNwVmPageCoordArrayWords*), and the array base
		 * is KDP+0x6b0.  An earlier revision of this comment credited 0x6ac with the
		 * sizing role; that was wrong and is corrected here (#1665 F5).
		 *
		 * Writing KDP+0x6ac would therefore corrupt the guest's admission bound (and
		 * aliasing the corresponding low interval would overwrite live physical RAM),
		 * which is why we adapt only r8.  In plain terms: adapt the one comparison,
		 * not VM's bound, its pointer, or its tables. */
		const uint32 kdp = gpr(1);
		const uint32 count = vm_read_memory_4(kdp + 0x6acu);
		gpr(9) = count;
		const bool shape_ok = MachineProfileIsNewWorld() && RAMBase != 0 &&
		        (RAMBase & 0xfffu) == 0 && gpr(8) >= (RAMBase >> 12);
		if (shape_ok) {
			const uint32 before = gpr(8);
			gpr(8) = before - (RAMBase >> 12);
			fprintf(stderr,
			        "[NW-VM-PAGE-COORD] applied end-page %08x->%08x "
			        "count=%08x kdp=%08x\n",
			        before, (uint32)gpr(8), count, kdp);
		} else {
			fprintf(stderr,
			        "[NW-VM-PAGE-COORD] REFUSED profile=%u rambase=%08x "
			        "end-page=%08x count=%08x; original lwz preserved\n",
			        MachineProfileIsNewWorld() ? 1u : 0u, RAMBase,
			        (uint32)gpr(8), count);
		}
		return;
	}
	if (emul_op == PPC_OP_NW_VM_LOOKUP_COORD) {
		/* The two selector-0 descriptor lookups immediately following the bound
		 * check derive a page index from the same relocated buffer pointer.  Each
		 * original instruction is srwi r7,r5,12; reproduce it, then normalize only
		 * that transient lookup coordinate.  The first r7 dies before the second;
		 * the second is consumed as an array index and is overwritten later.  Do
		 * not patch their shared lookup helper: later callers already pass native
		 * zero-based indices. */
		const uint32 shifted = gpr(5) >> 12;
		gpr(7) = shifted;
		const bool shape_ok = MachineProfileIsNewWorld() && RAMBase != 0 &&
		        (RAMBase & 0xfffu) == 0 && shifted >= (RAMBase >> 12);
		if (shape_ok) {
			gpr(7) = shifted - (RAMBase >> 12);
			fprintf(stderr,
			        "[NW-VM-LOOKUP-COORD] applied page %08x->%08x\n",
			        shifted, (uint32)gpr(7));
		} else {
			fprintf(stderr,
			        "[NW-VM-LOOKUP-COORD] REFUSED profile=%u rambase=%08x "
			        "page=%08x; original srwi preserved\n",
			        MachineProfileIsNewWorld() ? 1u : 0u, RAMBase, shifted);
		}
		return;
	}
	if (emul_op == PPC_OP_NW_VM_ARRAY_COORD) {
		/* VM's descriptor array is indexed by four bytes per 4 KiB page, so
		 * the authentic srwi r7,r5,10 yields a byte offset on RAM-at-zero.
		 * Remove only NewSheep's RAMBase contribution before the sole array-base
		 * add; r7 is overwritten by the following descriptor-bit test. */
		const uint32 shifted = gpr(5) >> 10;
		gpr(7) = shifted;
		const bool shape_ok = MachineProfileIsNewWorld() && RAMBase != 0 &&
		        (RAMBase & 0x3ffu) == 0 && shifted >= (RAMBase >> 10);
		if (shape_ok) {
			gpr(7) = shifted - (RAMBase >> 10);
			fprintf(stderr,
			        "[NW-VM-ARRAY-COORD] applied offset %08x->%08x\n",
			        shifted, (uint32)gpr(7));
		} else {
			fprintf(stderr,
			        "[NW-VM-ARRAY-COORD] REFUSED profile=%u rambase=%08x "
			        "offset=%08x; original srwi preserved\n",
			        MachineProfileIsNewWorld() ? 1u : 0u, RAMBase, shifted);
		}
		return;
	}
	if (emul_op == PPC_OP_NW_VM_SHADOW_PUBLISH) {
		/* Reproduce `stw r9,0x6b0(r1)` before publishing the exact selector-4
		 * mapping.  Failure leaves execution fail-closed on the old shared view;
		 * no register, flag, or guest-memory result is forged. */
		const uint64 bytes = uint64((uint32)gpr(6)) << 12;
		const uint64 ram_end = uint64(RAMBase) + RAMSize;
		const bool exact = MachineProfileIsNewWorld() && gpr(1) >= RAMBase &&
		        ram_end >= 0x6b4u && gpr(1) <= ram_end - 0x6b4u && gpr(6) == 0x100u &&
		        bytes == 0x100000u && gpr(9) - gpr(5) == 0x4000u;
		vm_write_memory_4(gpr(1) + 0x6b0u, gpr(9));
		/* #2847 B-prime E2 (NS_M18_XLATE armed): publish NO host shadow.  WHY (technical):
		 * the shadow exists because flat serving puts logical `ea` and physical `ea+0x4000`
		 * on one host frame, so it re-aliases the 68k arena's view of [ea, ea+1 MiB) onto
		 * the physical backing and copies the physical-only tail aside.  Under XLATE every
		 * lane (interp, JIT, arena, HLE-in-handler) resolves `ea` through the guest's own
		 * map to `ea+0x4000` already, so the shadow would be a second, competing partial
		 * translator (design §3.1) -- which is why ns_m18_vm_shadow_publish fail-stops while
		 * XLATE is requested.  The authentic `stw r9,0x6b0(r1)` above is kept.
		 * The ptch 420 provider-page seam is skipped too, but ONLY with RAM at physical
		 * zero, where nw_vm_provider_page_policy.h already says the authored instruction is
		 * correct and the seam is never written; its authentication reads the provider
		 * through flat host accessors, which under XLATE do not see blue's heap frames.
		 * Plain terms: with a real TLB the Mac's own page table already sends the VM heap
		 * to the right memory, so we stop building the host-side copy that used to do it.
		 * NOT ESTABLISHED by this branch: that every later VM-on access resolves correctly
		 * (the XLATE receipts and the guest outcome measure that), or anything about a
		 * relocated-RAM geometry, which still takes the publish path (and fail-stops). */
		if (ns_xlate_armed && ns_xlate_requested && exact && RAMBase == 0) {
			static unsigned declined;
			if (declined++ < 4)
				fprintf(stderr, "[XLATE] VM-SHADOW DECLINED ea=%08x pa=%08x pages=%08x -- "
				        "guest map serves the VM heap; no host alias, no tail copy, "
				        "provider seam skipped (RAM at physical zero) (#2847 B-prime E2)\n",
				        (uint32)gpr(5), (uint32)gpr(9), (uint32)gpr(6));
			return;
		}
		if (!exact || !ns_m18_vm_shadow_publish(gpr(5), gpr(9), (uint32)bytes) ||
		    !ns_nw_vm_provider_page_install()) {
			/* pc() is the guest PPC dispatch PC; execute_sheep calls
			 * execute_emul_op before advancing pc. */
			fprintf(stderr, "[NW-VM-SHADOW] REFUSED ea=%08x pa=%08x pages=%08x pc=%08x\n",
			        (uint32)gpr(5), (uint32)gpr(9), (uint32)gpr(6), (uint32)pc());
			abort(); // continuing would let physical page-table writes corrupt the logical heap
		}
		return;
	}
	if (emul_op == PPC_OP_NW_VM_SELECTOR17_COORD) {
		/* VMDispatch selector 17 consumes r4 as a zero-based physical page
		 * number. Authentic RAM-at-zero needs no conversion, while NewSheep's
		 * caller derives it from a relocated main-RAM pointer. Normalize only
		 * this typed selector-local value; r4 remains a page coordinate through
		 * every alternate selector-17 path and is never dereferenced as a byte
		 * pointer. The replaced bne cr1,+4 targets its own fallthrough, so it has
		 * no architectural effect to reproduce and neither CR nor XER changes. */
		const uint32 page = gpr(4);
		const uint32 page_base = RAMBase >> 12;
		const uint64 page_limit = (uint64(RAMBase) + uint64(RAMSize) + 0xfffu) >> 12;
		const bool shape_ok = MachineProfileIsNewWorld() && RAMBase != 0 &&
		        (RAMBase & 0xfffu) == 0 && page >= page_base &&
		        uint64(page) < page_limit;
		if (shape_ok) {
			gpr(4) = page - page_base;
			fprintf(stderr,
			        "[NW-VM-SELECTOR17-COORD] applied page %08x->%08x\n",
			        page, (uint32)gpr(4));
		} else {
			fprintf(stderr,
			        "[NW-VM-SELECTOR17-COORD] REFUSED profile=%u rambase=%08x "
			        "ramsize=%08x page=%08x; no-op branch preserved\n",
			        MachineProfileIsNewWorld() ? 1u : 0u, RAMBase, RAMSize, page);
		}
		return;
	}
	M68kRegisters r68;
	WriteMacInt32(XLM_68K_R25, gpr(25));
	WriteMacInt32(XLM_RUN_MODE, MODE_EMUL_OP);
	for (int i = 0; i < 8; i++)
		r68.d[i] = gpr(8 + i);
	for (int i = 0; i < 7; i++)
		r68.a[i] = gpr(16 + i);
	r68.a[7] = gpr(1);
	r68.pc = gpr(24);
	const uint32 entry_cr = get_cr();
	uint32 saved_cr = preserve_entry_cr
	                      ? entry_cr
	                      : entry_cr & 0xff9fffff; // mask_operand::compute(11, 8)
	uint32 saved_xer = get_xer();
	if (emul_op == OP_ADBOP && g_ext_eoi_display_txn_open)
		ns_ext_eoi_chain_event(6, gpr(24), entry_cr);
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	/* Trace-ring EMUL_OP entry record ('E'): from_pc = 68k PC, to_pc/op = the
	 * EMUL_OP number, r27/r29 fields carry 68k D0/D1, a[] = A0-A7.  Runs in
	 * BOTH interpreter and JIT mode — this is the comparison point for
	 * working-vs-broken boot analysis. */
	ppc_jit_ring_record_emulop('E', gpr(24), emul_op, gpr(8), gpr(9), gpr(1), &gpr(16));
	/* NS_EMULOP_COUNTS=1: per-op execution counters dumped to stderr every 5s.
	 * Settles "does OP_IRQ (op 40) ever fire" decisively — the bug-#2 premise. */
	{
		static int counts_enabled = -1;
		static uint32 op_counts[64];
		static time_t last_dump = 0;
		if (counts_enabled < 0) {
			const char *e = getenv("NS_EMULOP_COUNTS");
			counts_enabled = (e && *e == '1') ? 1 : 0;
		}
		if (counts_enabled) {
			if (emul_op < 64) op_counts[emul_op]++;
			time_t now = time(NULL);
			if (now - last_dump >= 5) {
				last_dump = now;
				fprintf(stderr, "EMULOP-COUNTS:");
				for (int i = 0; i < 64; i++)
					if (op_counts[i]) fprintf(stderr, " %d=%u", i, op_counts[i]);
				fprintf(stderr, "\n");
				fflush(stderr);
			}
		}
	}
#endif
	{
		/* #1621 S0 HLE lane (NS_M18_FLATMAP_CENSUS_LANES=hle, default off): the
		 * handler's host accesses are counted as HLE accesses, classified under
		 * the trapping context's MSR.  Unarmed: returns 0 at once. */
		const uint32 fl_scope = ns_fl_hle_scope_enter(ns_guest_msr_ppc());
		/* #1621 S3 PR1 (NS_M18_XLATE): the handler's host accesses are made with the
		 * trapping code's logical pointers; under a DR=1 caller they resolve through
		 * the guest's map (§2.3).  Unarmed: returns 0 at once. */
		const uint32 xl_scope = ns_xlate_hle_scope_enter(ns_guest_msr_ppc());
		const bool outer_from_dr_68k = emul_op_from_dr_68k_;
		const uint32 outer_68k_vbr = emul_op_68k_vbr_;
		emul_op_from_dr_68k_ = preserve_entry_cr;
		emul_op_68k_vbr_ = preserve_entry_cr ? gpr(28) : 0u;
		EmulOp(&r68, gpr(24), emul_op);
		emul_op_from_dr_68k_ = outer_from_dr_68k;
		emul_op_68k_vbr_ = outer_68k_vbr;
		ns_xlate_hle_scope_leave(xl_scope);
		ns_fl_hle_scope_leave(fl_scope);
	}
	if (emul_op == OP_ADBOP && g_ext_eoi_display_txn_open)
		ns_ext_eoi_chain_event(7, r68.pc, saved_cr);
	set_cr(saved_cr);
	set_xer(saved_xer);
	for (int i = 0; i < 8; i++)
		gpr(8 + i) = r68.d[i];
	for (int i = 0; i < 7; i++)
		gpr(16 + i) = r68.a[i];
	gpr(1) = r68.a[7];
	gpr(24) = r68.pc;
	if (emul_op == OP_ADBOP && g_ext_eoi_display_txn_open)
		ns_ext_eoi_chain_event(8, gpr(24), get_cr());
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	/* EMUL_OP return record ('R'): registers now hold the results (D0 = result code). */
	ppc_jit_ring_record_emulop('R', gpr(24), emul_op, gpr(8), gpr(9), gpr(1), &gpr(16));

	/* NS_EMULOP_TRACE=1: log SCSI-related EMUL_OP results to /tmp/emulop_trace.log
	 * for differential comparison between interpreter and JIT modes. */
	{
		static int trace_enabled = -1;
		static FILE *trace_fp = NULL;
		static int trace_count = 0;
		if (trace_enabled < 0) {
			const char *e = getenv("NS_EMULOP_TRACE");
			trace_enabled = (e && *e == '1') ? 1 : 0;
			if (trace_enabled) {
				trace_fp = fopen("/tmp/emulop_trace.log", "w");
				if (!trace_fp) trace_enabled = 0;
			}
		}
		if (trace_enabled && trace_count < 500 &&
		    (emul_op == 41 || emul_op == 42)) { /* OP_SCSI_DISPATCH=41, OP_SCSI_ATOMIC=42 */
			fprintf(trace_fp, "EMULOP op=%d D0=%08X D1=%08X A0=%08X PC=%08X\n",
				emul_op, gpr(8), gpr(9), gpr(16), gpr(24));
			fflush(trace_fp);
			trace_count++;
		}
	}
#endif
	WriteMacInt32(XLM_RUN_MODE, MODE_68K);

	/* If the guest requested power-off or restart, break out of the CPU loop. */
	if (power_off_requested || restart_requested)
		spcflags().set(SPCFLAG_CPU_EXEC_RETURN);
}

// NS_M18 (HEAVY) EmulOp F-line bridge (Operation NewSheep).
//
// The real relocated-arena 68LC040 emulator has no SheepShaver EMUL_OP awareness:
// a 68k EMUL_OP (an F-line opcode 0xfe43+OP_*, installed by rom_patches over the
// genuine ROM routine) is seen as an unimplemented F-line and trapped to the 68k
// exception manager -> SysError 10 -> halt. The ppc-jit codegen hook
// (emit_emulop_fline_bridge, ppc-jit.cpp) intercepts the arena emulator's F-line
// raise stub at PPC 0x6806d764 ("li r6,0x2c", vector 11) BEFORE the 68k
// exception frame-builder runs, and calls this.
//
// Register state here is fault-time (architect recon, docs/HANDOFF.md): the
// emulator's threaded `lhau r27,2(r24)` prefetch already advanced gpr(24) past
// the F-line word, so gpr(24) = faultPC+2 and the faulting opcode is at
// [gpr(24)-2]. The -2 undo + frame push happen later (0x6806d788/0x6806d7cc), in
// the builder we are skipping.
//
// If the opcode is a SheepShaver EMUL_OP, dispatch it through the standard
// execute_emul_op() marshalling (gpr(8..15)=D0-7, gpr(16..22)=A0-6, gpr(1)=A7,
// gpr(24)=68k PC -> EmulOp() -> writeback) and return 1. execute_emul_op leaves
// gpr(24)=faultPC+2 for a self-contained op (e.g. CHECKLOAD), so the JIT resumes
// the 68k at the instruction after the EMUL_OP by exiting to the emulator's
// dispatch loop-top 0x6806e9d8 (which re-fetches [gpr(24)]). A genuine F-line
// FPU op (not in the EMUL_OP range) returns 0 -> the normal frame-builder runs,
// so real FPU/FPSP handling is undisturbed.
//
// Re-entrancy: CHECKLOAD is self-contained (safe). EMUL_OPs that re-enter the 68k
// via Execute68k need per-op review (feedback_emulop_retire_runs_vs_correct).
int sheepshaver_cpu::try_fline_emulop_bridge()
{
	uint32 fault_pc = gpr(24) - 2;
	uint16 opc = ReadMacInt16(fault_pc);
	if (MachineEnvFlag("NS_M18_FLINE_TRACE")) {
		struct fline_trace_entry { uint32 pc; uint16 opcode; };
		static fline_trace_entry ring[256];
		static uint32 n = 0;
		static uint32 last_fault_pc = 0xffffffffu;
		static bool registered = false;
		if (!registered) {
			registered = true;
			atexit([] {
				uint32 count = n < 256 ? n : 256;
				uint32 start = n < 256 ? 0 : n % 256;
				fprintf(stderr, "[FLINE-TRACE] %u distinct transitions; last %u (oldest->newest):\n",
					(unsigned)n, (unsigned)count);
				for (uint32 i = 0; i < count; ++i) {
					const fline_trace_entry &e = ring[(start + i) % 256];
					fprintf(stderr, "[FLINE-TRACE] fault_pc=%08x opc=%04x\n",
						(unsigned)e.pc, (unsigned)e.opcode);
				}
			});
		}
		if (fault_pc != last_fault_pc) {
			ring[n % 256].pc = fault_pc;
			ring[n % 256].opcode = opc;
			n++;
			last_fault_pc = fault_pc;
		}
		/* FE06 is the ROM's VMDispatch surface, not a SheepShaver EmulOp. If it
		 * reaches this generic F-line bridge, the arena front end already failed
		 * to route it to EDP+0x968. Keep a tiny raw receipt so repeated FE06 calls
		 * cannot disappear from the distinct-PC ring and masquerade as absence. */
		if (opc == 0xfe06u) {
			static uint32 fe06_hits;
			if (fe06_hits++ < 8u)
				fprintf(stderr,
				        "[FLINE-TRACE FE06] hit=%u fault_pc=%08x d0=%08x a0=%08x "
				        "r24=%08x r31=%08x slot968=%08x lr=%08x cr=%08x\n",
				        (unsigned)fe06_hits, (unsigned)fault_pc,
				        (unsigned)gpr(8), (unsigned)gpr(16), (unsigned)gpr(24),
				        (unsigned)gpr(31),
				        (unsigned)ReadMacInt32(gpr(31) + 0x968u),
				        (unsigned)lr(), (unsigned)cr().get());
		}
	}

	// #50 EXEC_RETURN sentinel fix (Operation NewSheep). A host-nested
	// Execute68k pushes the guest return address XLM_EXEC_RETURN_OPCODE
	// (guest 0x284c), which holds the F-line word M68K_EXEC_RETURN (0xfe41,
	// seeded main.cpp). When the nested 68k proc's rts lands there, the
	// real arena 68LC040 emulator fetches 0xfe41 and raises an F-line — it
	// has NO SheepShaver sentinel awareness (the legacy SheepShaver-built
	// emulator translated 0xfe40/41/42 into the "sheep" opcode handled by
	// execute_sheep; the relocated-arena emulator does not). The three
	// sentinels are all < M68K_EMUL_BREAK (0xfe43), so the EMUL_OP range
	// check below DROPS them into the 68k frame-builder and the return is
	// delivered as a 68k F-line exception into the NK supervisor instead of
	// unwinding execute() back to the EMUL_OP caller (the #42/#37/#48 freeze:
	// nested Execute68k never returns). Mirror execute_sheep's handling of
	// these three opcodes here so the HEAVY emulator honors the documented
	// SheepShaver return convention. Faithful: no guest-memory forge — we
	// only teach the bridge that the host-pushed sentinel at fault_pc is the
	// host return, exactly as the legacy emulator did.
	//
	// NewWorld/HEAVY-only (this bridge is reached only from the arena F-line
	// raise stub, which exists only under HEAVY). Paravirtual/OldWorld is byte-identical (never reaches
	// here). The +2 prefetch model matches the EMUL_OP path below: gpr(24)=fault_pc+2
	// and [fault_pc]==sentinel word.
	if ((opc == M68K_EMUL_RETURN || opc == M68K_EXEC_RETURN || opc == M68K_EXEC_NATIVE)
	    && MachineProfileIsNewWorld()) {
		switch (opc) {
		case M68K_EMUL_RETURN:   // 0xfe40 — mirror execute_sheep case 0
			QuitEmulator();
			return 1;
		case M68K_EXEC_RETURN:   // 0xfe41 — mirror execute_sheep case 1
			ns_pcdiag.observe_return(fault_pc, current_execute_depth());
			// SPCFLAG_CPU_EXEC_RETURN makes execute(gpr(29)) unwind back to
			// execute_68k, which restores PPC state and returns to the EMUL_OP
			// caller — the host round-trip the nested Execute68k waits on.
			/* Preserve the legacy unwind for every 0xfe41, but authenticate an
			 * observer exit only for the exact host-pushed sentinel belonging to
			 * an active committed HostReentry lifetime. */
			if (fault_pc == XLM_EXEC_RETURN_OPCODE && host_reentry_active_token_)
				host_reentry_exec_return_witness_ = true;
			/* #1621 S1a witness: the 68k fetched 0x284c and it decoded as fe41. */
			if (__builtin_expect(ns_s1_receipts != 0, 0))
				ns_s1_note_exec_return(fault_pc);
			spcflags().set(SPCFLAG_CPU_EXEC_RETURN);
			return 1;
		case M68K_EXEC_NATIVE:   // 0xfe42 — mirror execute_sheep case 2 dispatch
			// EXEC_NATIVE encodes its native-op selector in the following 16-bit
			// word (the SheepShaver "sheep" opcode packs it inline). The arena
			// emulator never emits EXEC_NATIVE itself, so this is defensive
			// completeness; route it through the native-op dispatcher.
			execute_native_op(ReadMacInt16(fault_pc + 2));
			return 1;
		}
	}

	if (opc == M68K_GUEST_HIBERNATE_OPCODE &&
	    gpr(8) == NS_GUEST_HIBERNATE_MAGIC &&
	    MachineProfileIsNewWorld()) {
		const uint32 op = gpr(9);
		if (op == 0u) {
			gpr(8) = NS_GUEST_HIBERNATE_REPLY_OK;
		} else if (op == 1u) {
			ns_rpc_schedule_guest_hibernate(150u);
			fprintf(stderr, "[HIBERNATE] guest-request accepted (deferred_ms=150)\n");
			fflush(stderr);
			gpr(8) = NS_GUEST_HIBERNATE_REPLY_OK;
		} else {
			gpr(8) = 0u;
		}
		return 1;
	}

	if (opc == NS_GUEST_WEBCAM_OPCODE &&
	    gpr(8) == NS_GUEST_WEBCAM_MAGIC &&
	    MachineProfileIsNewWorld()) {
		uint32 d0 = 0, d1 = 0, d2 = 0, d3 = 0;
		if (webcam_handle_guest_fline(gpr(9), gpr(16), &d0, &d1, &d2, &d3)) {
			gpr(8) = d0;
			gpr(9) = d1;
			gpr(10) = d2;
			gpr(11) = d3;
			return 1;
		}
	}

	if (opc < M68K_EMUL_BREAK || opc >= (uint16)(M68K_EMUL_BREAK + OP_MAX))
		return 0;                              // genuine F-line (e.g. FPU) -> run the builder
	const uint32 emul_op = opc - M68K_EMUL_BREAK;
	if (emul_op == OP_FIX_BOOTSTACK &&
	    NsBootStackResourceObserve(fault_pc, opc, ns_m18_vm_shadow_active_flag != 0)) {
		uint32 value = 0;
		const bool measured = ns_bootstack_read_handle_slot(
			NsBootStackResourceHandleAddress(), &value);
		NsBootStackResourceHandleSlot(measured, value, fault_pc);
	}
	/*
	 * #336: the NewWorld arena's CR2.GT/EQ bits can contain guest
	 * NanoKernel-owned persistent-interrupt hints. A real 68k HLE does not
	 * consume them, but execute_emul_op's legacy SHEEP-op ABI applies ClearIntMask
	 * (0xff9fffff), which can erase a masked interrupt before the dispatcher
	 * restores SR and performs its priority self-check. The arena F-line
	 * bridge is a helper barrier, not that guest consume point, so restore
	 * its exact entry CR. Do not synthesize a bit, alter the 68k IPL, or
	 * change the legacy/paravirtual SHEEP-op ABI.
	 */
	execute_emul_op(emul_op, true);             // marshal + EmulOp + writeback (gpr(24)=r68.pc)
	return 1;                                  // handled -> JIT resumes at the 68k dispatch loop-top
}

// Execute SheepShaver instruction
void sheepshaver_cpu::execute_sheep(uint32 opcode)
{
//	D(bug("Extended opcode %08x at %08x (68k pc %08x)\n", opcode, pc(), gpr(24)));
	assert((((opcode >> 26) & 0x3f) == 6) && OP_MAX <= 64 + 3);

	switch (opcode & 0x3f) {
	case 0:		// EMUL_RETURN
		QuitEmulator();
		break;

	case 1:		// EXEC_RETURN
		spcflags().set(SPCFLAG_CPU_EXEC_RETURN);
		break;

	case 2:		// EXEC_NATIVE
		execute_native_op(NATIVE_OP_field::extract(opcode));
		if (FN_field::test(opcode))
			pc() = lr();
		else
			pc() += 4;
		break;

	default:	// EMUL_OP
	{
		const uint32 emul_op = EMUL_OP_field::extract(opcode) - 3;
		/* #1148 diagnostic only: the selector-0 publication seam is a synthetic
		 * EMUL_OP.  Record its local return and architectural PC advance so a
		 * missing next guest PC is not incorrectly attributed to this handler.
		 * This is explicitly opt-in and observes no guest state. */
		static int ns_vm_shadow_handoff_trace = -1;
		if (__builtin_expect(ns_vm_shadow_handoff_trace < 0, false)) {
			const char *e = getenv("NS_M18_VM_SHADOW_HANDOFF_TRACE");
			ns_vm_shadow_handoff_trace = (e && *e && *e != '0') ? 1 : 0;
		}
		const bool trace_handoff = ns_vm_shadow_handoff_trace != 0 &&
		        emul_op == PPC_OP_NW_VM_SHADOW_PUBLISH;
		if (trace_handoff)
			fprintf(stderr, "[NW-VM-SHADOW-HANDOFF] ENTER pc=%08x flags=%08x\n",
			        (uint32)pc(), spcflags().get());
		execute_emul_op(emul_op);
		if (trace_handoff)
			fprintf(stderr, "[NW-VM-SHADOW-HANDOFF] RETURN pc=%08x flags=%08x pending=%u\n",
			        (uint32)pc(), spcflags().get(), ns_m18_vm_shadow_jit_flush_pending);
		pc() += 4;
		if (emul_op == PPC_OP_NW_VM_SHADOW_PUBLISH) {
			ofci_claim_epoch_take(OFCI_CLAIM_PUBLISH);
			ns_nk_integrity_publish();
			ns_m18_vm_postpublish_receipt_arm((uint32)pc());
		}
		if (trace_handoff)
			fprintf(stderr, "[NW-VM-SHADOW-HANDOFF] NEXT pc=%08x flags=%08x pending=%u\n",
			        (uint32)pc(), spcflags().get(), ns_m18_vm_shadow_jit_flush_pending);
		break;
	}
	}
}

// Compile one instruction
#if PPC_ENABLE_JIT
int sheepshaver_cpu::compile1(codegen_context_t & cg_context)
{
	const instr_info_t *ii = cg_context.instr_info;
	if (ii->mnemo != PPC_I(SHEEP))
		return COMPILE_FAILURE;

	int status = COMPILE_FAILURE;
	powerpc_dyngen & dg = cg_context.codegen;
	uint32 opcode = cg_context.opcode;

	switch (opcode & 0x3f) {
	case 0:		// EMUL_RETURN
		dg.gen_invoke(QuitEmulator);
		status = COMPILE_CODE_OK;
		break;

	case 1:		// EXEC_RETURN
		dg.gen_spcflags_set(SPCFLAG_CPU_EXEC_RETURN);
		// Don't check for pending interrupts, we do know we have to
		// get out of this block ASAP
		dg.gen_exec_return();
		status = COMPILE_EPILOGUE_OK;
		break;

	case 2: {	// EXEC_NATIVE
		uint32 selector = NATIVE_OP_field::extract(opcode);
		switch (selector) {
#if !PPC_REENTRANT_JIT
		// Filter out functions that may invoke Execute68k() or
		// CallMacOS(), this would break reentrancy as they could
		// invalidate the translation cache and even overwrite
		// continuation code when we are done with them.
		case NATIVE_PATCH_NAME_REGISTRY:
			dg.gen_invoke(DoPatchNameRegistry);
			status = COMPILE_CODE_OK;
			break;
		case NATIVE_VIDEO_INSTALL_ACCEL:
			dg.gen_invoke(VideoInstallAccel);
			status = COMPILE_CODE_OK;
			break;
		case NATIVE_VIDEO_VBL:
			dg.gen_invoke(VideoVBL);
			status = COMPILE_CODE_OK;
			break;
		case NATIVE_GET_RESOURCE:
		case NATIVE_GET_1_RESOURCE:
		case NATIVE_GET_IND_RESOURCE:
		case NATIVE_GET_1_IND_RESOURCE:
		case NATIVE_R_GET_RESOURCE: {
            static const uint32 get_resource_ptr[]={XLM_GET_RESOURCE,XLM_GET_1_RESOURCE,
             XLM_GET_IND_RESOURCE,XLM_GET_1_IND_RESOURCE,XLM_R_GET_RESOURCE};
            const uint32 old_get_resource=ReadMacInt32(get_resource_ptr[selector-NATIVE_GET_RESOURCE]);
            // Retain the existing routine binding. Only carry whether argument
            // four is an index, which cannot establish numeric ptch identity.
			typedef void (*func_t)(dyngen_cpu_base, uint32, uint32);
			func_t func = &sheepshaver_cpu::call_get_resource;
			dg.gen_invoke_CPU_im_im(func,old_get_resource,
             selector==NATIVE_GET_IND_RESOURCE || selector==NATIVE_GET_1_IND_RESOURCE);
			status = COMPILE_CODE_OK;
			break;
		}
#endif
        case NATIVE_VM_HYBRID_BEFORE_ID:
        case NATIVE_VM_HYBRID_BEFORE_INDEX: {
            typedef void (*func_t)(dyngen_cpu_base,uint32);
            func_t func=&sheepshaver_cpu::call_vm_hybrid_thunk_before;
            dg.gen_invoke_CPU_im(func,selector==NATIVE_VM_HYBRID_BEFORE_INDEX);
            status=COMPILE_CODE_OK;break;
        }
        case NATIVE_VM_HYBRID_CHECK_LOAD: {
            typedef void (*func_t)(dyngen_cpu_base);
            func_t func=&sheepshaver_cpu::call_vm_hybrid_thunk_after;
            dg.gen_invoke_CPU(func);status=COMPILE_CODE_OK;break;
        }
		case NATIVE_CHECK_LOAD_INVOC:
			dg.gen_load_T0_GPR(3);
			dg.gen_load_T1_GPR(4);
			dg.gen_se_16_32_T1();
			dg.gen_load_T2_GPR(5);
			dg.gen_invoke_T0_T1_T2((void (*)(uint32, uint32, uint32))check_load_invoc);
			status = COMPILE_CODE_OK;
			break;
		case NATIVE_NAMED_CHECK_LOAD_INVOC:
			dg.gen_load_T0_GPR(3);
			dg.gen_load_T1_GPR(4);
			dg.gen_load_T2_GPR(5);
			dg.gen_invoke_T0_T1_T2((void (*)(uint32, uint32, uint32))named_check_load_invoc);
			status = COMPILE_CODE_OK;
			break;
		case NATIVE_NQD_SYNC_HOOK:
		case NATIVE_NQD_BITBLT_HOOK:
		case NATIVE_NQD_FILLRECT_HOOK:
		case NATIVE_NQD_UNKNOWN_HOOK:
		case NATIVE_NQD_BITBLT:
		case NATIVE_NQD_INVRECT:
		case NATIVE_NQD_FILLRECT: {
			// Route through execute_native_op with dyngen_cpu_base so NQD hooks and
			// replacement draw procs always receive NksNativeOpScope and live MSR.
			typedef void (*func_t)(dyngen_cpu_base, uint32);
			func_t func = &sheepshaver_cpu::call_execute_native_op;
			dg.gen_invoke_CPU_im(func, selector);
			status = COMPILE_CODE_OK;
			break;
		}
		}
		// Could we fully translate this NativeOp?
		if (status == COMPILE_CODE_OK) {
			if (!FN_field::test(opcode))
				cg_context.done_compile = false;
			else {
				dg.gen_load_T0_LR_aligned();
				dg.gen_set_PC_T0();
				cg_context.done_compile = true;
			}
			break;
		}
#if PPC_REENTRANT_JIT
		// Try to execute NativeOp trampoline
		if (!FN_field::test(opcode))
			dg.gen_set_PC_im(cg_context.pc + 4);
		else {
			dg.gen_load_T0_LR_aligned();
			dg.gen_set_PC_T0();
		}
		dg.gen_mov_32_T0_im(selector);
		dg.gen_jmp(native_op_trampoline);
		cg_context.done_compile = true;
		status = COMPILE_EPILOGUE_OK;
		break;
#else
		// Invoke NativeOp handler
		if (!FN_field::test(opcode)) {
			typedef void (*func_t)(dyngen_cpu_base, uint32);
			func_t func = &sheepshaver_cpu::call_execute_native_op;
			dg.gen_invoke_CPU_im(func, selector);
			cg_context.done_compile = false;
			status = COMPILE_CODE_OK;
		}
		// Otherwise, let it generate a call to execute_sheep() which
		// will cause necessary updates to the program counter
		break;
#endif
	}

	default: {	// EMUL_OP
		uint32 emul_op = EMUL_OP_field::extract(opcode) - 3;
#if PPC_REENTRANT_JIT
		// Try to execute EmulOp trampoline
		dg.gen_set_PC_im(cg_context.pc + 4);
		dg.gen_mov_32_T0_im(emul_op);
		dg.gen_jmp(emul_op_trampoline);
		cg_context.done_compile = true;
		status = COMPILE_EPILOGUE_OK;
		break;
#else
		// Invoke EmulOp handler
		typedef void (*func_t)(dyngen_cpu_base, uint32);
		func_t func = &sheepshaver_cpu::call_execute_emul_op;
		dg.gen_invoke_CPU_im(func, emul_op);
		cg_context.done_compile = false;
		status = COMPILE_CODE_OK;
		break;
#endif
	}
	}
	return status;
}
#endif

// Handle MacOS interrupt
void sheepshaver_cpu::interrupt(uint32 entry)
{
	/* NS_M18 S3 T3: MUTE the SS-side nested-execute NK-interrupt entry under the
	 * master gate. The NK owns interrupt delivery via its own real vectors (EXT
	 * injected by T2 at the spcflag poll; DEC by 0x50313200) — driving a synthetic
	 * nested-execute enter here would double-deliver and corrupt the NK's own
	 * save/restore. Gate OFF (default) / paravirtual: NkSupervisorEnabled() is
	 * false, the full legacy body runs => byte-identical. (On newworld the sole
	 * caller HandleInterrupt's MODE_NATIVE arm is already !newworld-guarded, so
	 * this is also defense-in-depth.) */
	if (NkSupervisorEnabled())
		return;
#if EMUL_TIME_STATS
	ppc_interrupt_count++;
	const clock_t interrupt_start = clock();
#endif

	// Save program counters and branch registers
	uint32 saved_pc = pc();
	uint32 saved_lr = lr();
	uint32 saved_ctr= ctr();
	uint32 saved_sp = gpr(1);

	// Initialize stack pointer to SheepShaver alternate stack base. NB: the uint32
	// truncation of SignalStackBase() (a uintptr) is LOSSLESS and faithful — NOT a
	// host-pointer leak (#278, closed as a false alarm). sig_stack = ROMEnd (a guest
	// Mac address; main_unix.cpp), so SignalStackBase() = ROMEnd + SIG_STACK_SIZE is a
	// guest address < 4 GB. (Even read as host+NATMEM, the low 32 bits are identical,
	// since NATMEM_OFFSET's low 32 bits are zero.) The guest uses gpr(1) as its
	// interrupt-stack base; the shipping 8.6 paravirtual boot runs exactly this path.
	gpr(1) = SignalStackBase() - 64;

	// Build trampoline to return from interrupt
	SheepVar32 trampoline = POWERPC_EXEC_RETURN;

	// Prepare registers for nanokernel interrupt routine
	WriteMacInt32(KERNEL_DATA_BASE + 0x004, gpr(1));
	WriteMacInt32(KERNEL_DATA_BASE + 0x018, gpr(6));

	gpr(6) = ReadMacInt32(KERNEL_DATA_BASE + 0x65c);
	assert(gpr(6) != 0);
	WriteMacInt32(gpr(6) + 0x13c, gpr(7));
	WriteMacInt32(gpr(6) + 0x144, gpr(8));
	WriteMacInt32(gpr(6) + 0x14c, gpr(9));
	WriteMacInt32(gpr(6) + 0x154, gpr(10));
	WriteMacInt32(gpr(6) + 0x15c, gpr(11));
	WriteMacInt32(gpr(6) + 0x164, gpr(12));
	WriteMacInt32(gpr(6) + 0x16c, gpr(13));

	gpr(1)  = KernelDataAddr;
	gpr(7)  = ReadMacInt32(KERNEL_DATA_BASE + 0x660);
	gpr(8)  = 0;
	gpr(10) = trampoline.addr();
	gpr(12) = trampoline.addr();
	gpr(13) = get_cr();

	// rlwimi. r7,r7,8,0,0
	uint32 result = op_ppc_rlwimi::apply(gpr(7), 8, 0x80000000, gpr(7));
	record_cr0(result);
	gpr(7) = result;

	gpr(11) = 0xf072; // MSR (SRR1)
	cr().set((gpr(11) & 0x0fff0000) | (get_cr() & ~0x0fff0000));

	// Enter nanokernel
	if (ROMType == ROMTYPE_NEWWORLD) {
		static int nw_int_count = 0;
		if (nw_int_count < 5)
			// (retagged from [NW-INT] in M3a - that mechanism is deleted; this is the
			// legacy nested-execute interrupt() entry, paravirtual-reachable via MODE_NATIVE)
			fprintf(stderr, "[NK-ENTER] enter handler @%08x, r1=%08x r6=%08x r10(ret)=%08x\n",
			        entry, (uint32)gpr(1), (uint32)gpr(6), (uint32)gpr(10));
		nw_int_count++;
	}
	execute(entry);
	if (ROMType == ROMTYPE_NEWWORLD) {
		static int nw_ret_count = 0;
		if (nw_ret_count < 5)
			fprintf(stderr, "[NK-ENTER] returned from handler, resuming pc=%08x\n", saved_pc);
		nw_ret_count++;
	}

	// Restore program counters and branch registers
	pc() = saved_pc;
	lr() = saved_lr;
	ctr()= saved_ctr;
	gpr(1) = saved_sp;

#if EMUL_TIME_STATS
	interrupt_time += (clock() - interrupt_start);
#endif
}

/*
 *  M3a Task 4: real DEC exception delivery at the block-boundary poll
 *  (docs/archive/2026-06/superpowers/plans/2026-06-10-machine-layer-m3a.md, KDP-SHIM mode per
 *  docs/archive/2026-06/machine/M3A-ENTRY-TABLE.md).
 *
 *  Called from check_spcflags' HANDLE arm (ppc-cpu.cpp), newworld profile only,
 *  on the CPU thread (§2g — no locking beyond the VirtClock atomics).
 *
 *  Contract notes:
 *   - Source discrimination (rev 2 M3): this hook consumes ONLY the VirtClock
 *     DEC latch. InterruptFlags/VIA pending stays with HandleInterrupt (fenced
 *     for newworld in Task 2) until M3b's PIC.
 *   - restart PC = block-start: the JIT chain-entry poll stores the block-start
 *     PC into pc() before any body code runs, so pc() here is always a
 *     not-yet-executed instruction => a valid SRR0. DR-emulator blocks have no
 *     entry poll (rev 2 F8) — delivery inside chained DR loops waits for the
 *     between-block dispatcher check (acceptable; irrelevant to the diagnostic
 *     boot).
 *   - XLM_IRQ_NEST is deliberately IGNORED in favor of the real MSR[EE] gate:
 *     the staged NK parks it at 0xFFFFFFFF (M3A-ENTRY-TABLE.md finding 3).
 *     Revisit if Task 7 shows the NK manipulating it as its interrupt mask.
 *   - Deferral (EE off or execute_depth > 1) leaves the latch SET and returns
 *     false (legacy fall-through unchanged). The re-raise comes from the Task 3
 *     EE-edge hooks (mtmsr/rfi) and the Task 4.4 nested-execute-return rechecks.
 *     The LAZY latch path (VirtClockReadDEC -> dec_fire on the CPU thread,
 *     virt_clock.cpp — pure module, deliberately not modified) needs no kick of
 *     its own: its latch is picked up by those same EE-edge re-raises and by the
 *     next scheduler-expiry kick (main_unix.cpp vclk_dec_arm).
 */
/* Forward decls for the S3 DEC live-vector re-point (defs below): the
 * ReadMacInt32 KDP adapter + a bounded sentinel-report counter (mirrors the EXT
 * one at g_nk_ext_sentinel_reports). */
static uint32_t nk_kdp_read32(uint32_t guest_addr, void *ctx);
static bool ns_nk_phys_read32(uint32_t pa, uint32_t *out, void *ctx);

/* #290: reconcile the GUEST-produced interrupt-table pointers into the Hnfo record
 * read by the relocated 68k HardwareInit path.
 *
 * THE BUG: the Trampoline builds a COMPLETE 'Hnfo'/NKHWInfo (OpenPICBaseAddr,
 * VectorLookupTable, VectorMaskTable, tag 'Hnfo', machine id) in claimed low memory.
 * We hand-build an EMPTY one at IRP+0xf00 and publish OURS at [KDP+0xfd0]
 * (= NKHWInfoPtr, powermac-rom InfoRecords.a:416). Every consumer follows our pointer
 * into a record with nothing in it. The producer works; we shadow it.
 *
 * The exact current consumer is ROM 0x5000e71e: it follows [KDP+0xfd0], loads
 * Hnfo+0x10, and copies 64 source halfwords into DriverServices' ordinary interrupt
 * members. Hnfo+0x14 is the paired mask-table pointer. Both point into the logical-low
 * window supplied by ns_m18_lowmem_alias().
 *
 * NOT A POKE: both pointer values were computed by the guest's own Trampoline; no table
 * byte or consumer output is authored here. This is deliberately NOT called a complete
 * NKHWInfo publication. A measured whole-record copy was falsified on 2026-07-22:
 * SheepShaver's live record is not yet oracle-equivalent (+0x78=08000800 vs QEMU's
 * 00250024, with further +0x3c/+0x80 differences) and regressed hwm 30492->1059 before
 * .ATALoad. Whole-record publication therefore remains upstream producer work.
 *
 * TIMING IS LOAD-BEARING. Polling this from the DEC seam publishes TOO LATE: measured,
 * the first (and only) EXT is injected at log line 162 and the DEC-seam publish lands at
 * 170. The NK then services its one interrupt with NO PIC base, fails to EOI, and the
 * PIC masks every subsequent raise (svc_masked=3501) -- so there is never a second
 * chance. Hence this is also called from the EXT delivery path BEFORE injection.
 *
 * The source is derived from the live KDP/IRP relationship, never a remembered address.
 * Override NS_M18_HWINFO_AT remains diagnostic-only. */
/* #290 NS_M18_LOWMEM_ALIAS (default-OFF): install the 68k emulator context's logical
 * view of guest low memory without occupying guest physical page-descriptor storage.
 *
 * The Trampoline writes the interrupt lookup/mask tables at physical 0x3f80/0x3f40 and
 * publishes logical pointers 0x68feff80/0x68feff40 in NKHWInfo (MacOS.elf
 * 0x00205a6c..0x00205ae8). The exact consumer is now measured: ROM HardwareInit
 * 0x5000e71e loads Hnfo+0x10, then copies 64 halfwords into DriverServices' ordinary
 * interrupt-member records. With no logical mapping it reads unrelated arena storage.
 *
 * The old implementation remapped BOTH NATMEM and NATMEM_EMU at 0x68fec000 and was
 * destructive: NATMEM's range is real guest physical storage holding the tail of the NK
 * page-descriptor array. This replacement maps ONLY NATMEM_EMU, the context-specific host
 * view selected exclusively for relocated 68LC040-emulator blocks. Thus:
 *
 *   arena DR access 0x68fec000+off -> NATMEM_EMU alias -> guest phys off
 *   NK/PPC access  0x68fec000+off -> NATMEM identity  -> page descriptors unchanged
 *
 * This is the per-context translation the real PPC MMU supplies. It writes no guest bytes
 * and shares backing (copy=FALSE), so later guest updates remain coherent. */
static bool ns_m18_lowmem_alias_enabled()
{
	/* This gate is fixed in the process environment before emulation starts.
	 * Cache it because the arena resume seam calls this helper hundreds of
	 * thousands of times; repeatedly taking libc's getenv lock was a measured
	 * ordinary-boot hot zone, not useful dynamic configurability. */
	static const bool enabled = MachineEnvFlag("NS_M18_LOWMEM_ALIAS");
	return enabled;
}

#if defined(__APPLE__)
/* #2041 SUB-HOST-PAGE ALIAS GUARD (default ON; NS_M18_ALIAS_SUBPAGE_GUARD=0 restores
 * the pre-#2041 behaviour at every call site below, for A/B only).
 *
 * WHY (technical): mach_vm_remap cannot share less than one host page.  On a 16 KiB
 * host a 4 KiB request is silently widened to the whole 16 KiB granule, and when the
 * source and destination sit at different offsets in their granules the requested page
 * lands on the wrong sibling (host_subpage_alias.h; probe in test_host_subpage_alias).
 * WHY (plain): four alias sites asked to share one guest page and were sharing four,
 * possibly the wrong one.
 *
 * Every shared-backing alias of guest memory that can be smaller than a host page goes
 * through ns_alias_remap_guarded().  It issues the remap only for an EXACT plan, or for
 * a WIDEN plan the caller admitted AND whose widened destination stays inside the
 * caller's admitted guest window.  Anything else is REFUSED: no mach_vm_remap is issued
 * and a one-shot receipt names the site, sizes and reason.  Each call site decides what a
 * refusal means for it; all current ones fail closed (their feature is simply not
 * installed).  NOT covered: mach_vm_map/mmap callers and the aligned remap sites (the
 * 16 KiB low-memory alias, the VM-shadow publish), which #2041's census found aligned. */
#include "host_subpage_alias.h"
#include "vm_irp_aperture.h"   /* ns_m18_irp_collateral */

static bool ns_alias_subpage_guard_enabled()
{
	/* Immutable launch selector; resolved once. */
	static const bool enabled = []() {
		const char *v = getenv("NS_M18_ALIAS_SUBPAGE_GUARD");
		return !(v != NULL && strcmp(v, "0") == 0);
	}();
	return enabled;
}

/* Thin production wrapper: receipts to stderr, one process-wide receipt log, and the
 * launch-resolved guard.  The planner, the remap and the receipt text live in
 * host_subpage_alias.h so test_host_subpage_alias pins them without a boot. */
static NsAliasRemapOutcome ns_alias_remap_guarded(const char *site,
	uint32 guest_dst, mach_vm_address_t dst, uint32 guest_src, mach_vm_address_t src,
	mach_vm_size_t size, bool allow_widen, uint32 win_lo, uint32 win_hi,
	NsSubpageAliasPlan *plan_out, kern_return_t *kr_out)
{
	static NsAliasReceiptLog log;
	return NsAliasRemapGuarded(stderr, &log, ns_alias_subpage_guard_enabled(),
		(uint64)getpagesize(), site, guest_dst, dst, guest_src, src, size,
		allow_widen, win_lo, win_hi, plan_out, kr_out);
}

#endif

static void ns_m18_lowmem_alias(bool reinstall = false)
{
#if defined(__APPLE__)
	if (!ns_m18_lowmem_alias_enabled()) return;
	if (!ns_m18_natmem_emu_base) return;             // retry once the DR context exists
	if (g_ns_lowmem_alias_done && !reinstall) {
		/* The mapping is process-lifetime, but the Trampoline overwrites these
		 * producer-owned XLM inputs on every boot.  Publish them at this same
		 * post-copy seam once per lifecycle generation. */
		if (!g_nw_native_driver_bridge_published && MachineNativeDisplayEnabled()) {
			RepublishNativeDriverBridge();
			g_nw_native_driver_bridge_published = true;
		}
		return;
	}

	const uint32 LOGICAL = 0x68FEC000u;      /* the NK's logical window   */
	const uint32 PHYS    = 0x00000000u;      /* guest low memory          */
	const mach_vm_size_t LEN = 0x4000u;      /* 4 pages: 0x0000..0x4000   */

	/* #1621 S1a: this alias names the PHYSICAL page the Trampoline's NKHWInfo
	 * pointers use; under the alias Mac2HostAddr(0) is the logical cell, so the
	 * source is spelled physically there.  Unarmed: unchanged. */
	mach_vm_address_t src = ns_s1_low_armed
		? (mach_vm_address_t)(VMBaseDiff + PHYS)
		: (mach_vm_address_t)(uintptr_t)Mac2HostAddr(PHYS);
	const volatile uint32 *descriptor =
	        (const volatile uint32 *)(uintptr_t)Mac2HostAddr(LOGICAL);
	const uint32 descriptor_before = *descriptor;
	mach_vm_address_t dst = (mach_vm_address_t)(ns_m18_natmem_emu_base + LOGICAL);
	vm_prot_t cur = 0, mx = 0;
	kern_return_t kr = mach_vm_remap(
		mach_task_self(), &dst, LEN, 0,
		VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(),
		src, FALSE /* share backing */, &cur, &mx, VM_INHERIT_NONE);
	if (kr != KERN_SUCCESS) {
		fprintf(stderr, "[LOWMEM-ALIAS] NATMEM_EMU context map FAILED: %08x <- %08x "
		        "(%llu B, kr=%d) -- NATMEM untouched\n", LOGICAL, PHYS,
		        (unsigned long long)LEN, kr);
		return;
	}
	const uint32 descriptor_after = *descriptor;
	const uint32 source_raw = *(const volatile uint32 *)(uintptr_t)(src + 0x3f80u);
	const uint32 alias_raw = *(const volatile uint32 *)(uintptr_t)
	        (ns_m18_natmem_emu_base + LOGICAL + 0x3f80u);
	const uint32 source_guest = ReadMacInt32(PHYS + 0x3f80u);
	g_ns_lowmem_alias_done = true;
	fprintf(stderr, "[LOWMEM-ALIAS] SAFE context map: NATMEM_EMU %08x <- phys %08x "
	        "(%llu B, shared); guest lookup[3f80]=%08x raw-source=%08x raw-alias=%08x; "
	        "NATMEM descriptor[%08x] %08x->%08x %s\n",
	        LOGICAL, PHYS, (unsigned long long)LEN, source_guest, source_raw, alias_raw,
	        LOGICAL, descriptor_before, descriptor_after,
	        (descriptor_before == descriptor_after && source_raw == alias_raw)
	            ? "PASS (descriptor backing untouched)" : "FAIL");
	/*
	 * The Trampoline's preceding physical-low-memory copy overwrote the
	 * emulator-private XLM words initialized before boot. This is the first
	 * safe one-shot seam after that copy and before a native display NDRV can
	 * execute its DoDriverIO thunk.
	 */
	if (!g_nw_native_driver_bridge_published && MachineNativeDisplayEnabled()) {
		RepublishNativeDriverBridge();
		g_nw_native_driver_bridge_published = true;
	}
#endif
}

/* #314 NS_M18_IRP_ALIAS (env default-OFF, but ARMED by the boot profiles
 * heavy-ata-aim-addbus and newworld-product-base, so it fires on every VM-on recipe
 * run -- #2041 census, 349/349): restore the 68k context's real Info
 * Record Page mapping instead of copying another requested Hnfo field.
 *
 * THE MEASURED SPLIT (2026-07-22): NewWorldPIH updates PendingInts in the live
 * Hnfo at liveIRP+0xf00 (+0x28=0x50000000 after ATA source 0x0d IACK), while
 * the 9.0.1 secondary 68k level-2 handler follows [KDP+0xfd0]=0x68ff4f00 and
 * sees +0x28=0.  Its level-2 mask is 0xd8000000, so the live state is
 * dispatchable; only the relocated consumer's backing is stale.  QEMU's
 * working handler follows one dynamic Hnfo record and proceeds to source
 * dispatch after the same level-2 take.
 *
 * ROOT: on the real layout, logical IRP 0x68ff4000 is mapped to the NK's live
 * physical IRP.  Our arena-relocated 68k emulator direct-addresses through
 * NATMEM_EMU and bypasses that PageMap translation, so it reads the bootstrap
 * forge backing instead.  Map ONLY the 68k context's logical IRP page to the
 * live IRP backing.  NATMEM (the PPC/NK view) is untouched.  This is the same
 * translation-aware, copy=FALSE mechanism as NS_M18_LOWMEM_ALIAS, but for the
 * IRP page.  It writes no guest value and keeps runtime fields coherent in both
 * directions.  Unlike the EDP page, IRP contains copied Info Records and their
 * NK-owned runtime state; it has no measured arena-control-block fields that
 * legitimately diverge.
 *
 * This is installed after the broad NATMEM_EMU forge top-up, which would
 * otherwise overwrite it.  The source and both record bases are derived from
 * the live KDP/IRP relationship; no remembered live address is accepted.
 * [POKE-LEDGER: diagnostic A/B pending end-to-end validation; mapping, not poke.]
 */
static bool ns_m18_irp_alias_enabled()
{
	/* Four resume helpers share this immutable launch selector. Resolve it once
	 * so inactive ROM/layout paths do not re-enter getenv on every PROGRAM trap. */
	static const bool enabled = MachineEnvFlag("NS_M18_IRP_ALIAS");
	return enabled;
}

static void ns_m18_irp_alias(uint32 sdr1)
{
#if defined(__APPLE__)
	if (g_ns_irp_alias_done || !ns_m18_irp_alias_enabled()) return;
	if (!ns_m18_natmem_emu_base) return;

	const uint32 forge_hnfo = ReadMacInt32(0x68ffefd0u);
	const uint32 forge_irp = forge_hnfo & ~0xfffu;
	const uint32 live_kdp = ns_nk_live_kdp_base(sdr1);
	if (!forge_hnfo || forge_hnfo - forge_irp != 0xf00u ||
	    !live_kdp || live_kdp == (uint32)KernelDataAddr)
		return;
	const uint32 live_irp = ReadMacInt32(live_kdp - 0x20u);
	const uint32 live_hnfo = live_irp + 0xf00u;
	if (!live_irp || live_hnfo != live_kdp - 0x9100u ||
	    ReadMacInt32(live_hnfo + 0x70u) != 0x486e666fu)
		return;

	const uint32 forge_pending_before = ReadMacInt32(forge_hnfo + 0x28u);
	const uint32 live_pending_before = ReadMacInt32(live_hnfo + 0x28u);
	const uint32 forge_sig_before = ReadMacInt32(forge_hnfo + 0x70u);

	/* #2041: under Coherent Memory, irp-one-page defaults ON unless explicitly
	 * omitted via NS_WP3=... (see ns_wp3_irp_one_page_effective). */
	if (ns_wp3_irp_one_page_effective(ns_xlate_armed != 0)) {
		if (forge_irp != NS_IRP_REDIRECT_FORGE_BASE ||
		    !ns_irp_redirect_live_pa_valid(live_irp, (uint32_t)RAMBase, (uint32_t)RAMSize)) {
			fprintf(stderr, "[IRP-ALIAS] XLATE-APERTURE REFUSED: forge_irp=%08x live_irp=%08x "
			        "(requires %08x and 4 KiB-aligned live_irp in [%08x,%08x))\n",
			        forge_irp, live_irp, (uint32)NS_IRP_REDIRECT_FORGE_BASE,
			        (uint32)RAMBase, (uint32)(RAMBase + RAMSize));
			return;
		}
		ns_irp_redirect_live_irp = live_irp;
		ns_irp_redirect_note_arm(live_irp);
		ns_xlate_edp_route_changed();
		g_ns_irp_alias_done = true;
		const uint32 alias_sig = ReadMacInt32(forge_hnfo + 0x70u);
		const uint32 alias_pending = ReadMacInt32(forge_hnfo + 0x28u);
		fprintf(stderr, "[IRP-ALIAS] XLATE-APERTURE 68ff4000 -> %08x "
		        "(mach_vm_remap skipped, collateral=%u); Hnfo %08x -> %08x "
		        "sig=%08x pending=%08x (forge_before sig=%08x pending=%08x, "
		        "live_pending=%08x) %s\n",
		        live_irp, (unsigned)(ns_m18_irp_collateral.hi != 0),
		        forge_hnfo, live_hnfo, alias_sig, alias_pending,
		        forge_sig_before, forge_pending_before, live_pending_before,
		        (alias_sig == 0x486e666fu && ns_m18_irp_collateral.hi == 0)
		            ? "PASS" : "FAIL");
		return;
	}

	mach_vm_address_t src = (mach_vm_address_t)(uintptr_t)Mac2HostAddr(live_irp);
	mach_vm_address_t dst = (mach_vm_address_t)(ns_m18_natmem_emu_base + forge_irp);
	/* #2041: on a 16 KiB host this 4 KiB alias can only be a whole granule.
	 * CHOICE (b) of #2041, keep the widened alias and account for its collateral:
	 * - Refusing it would undo #314.  The 68k level-2 handler reads PendingInts
	 *   through this page; without it the arena sees the stale forge Hnfo and the
	 *   ATA interrupt is never dispatched.
	 * - Routing only this page in software (choice (a)) is not bounded.  The arena's
	 *   A64 JIT adds NATMEM_EMU to the guest EA directly, and no host protection can
	 *   isolate a 4 KiB part of a 16 KiB page, so there is no per-access hook to use.
	 * - So the widened map is admitted only when source and destination share the
	 *   in-granule offset (no wrong sibling), and only inside the sub-KDP forge
	 *   window [0x68ff4000,0x68ffc000) the occupancy map owns.  The pages beyond the
	 *   IRP are published as collateral below.  The interpreter and ijit then serve
	 *   non-arena operands there from NATMEM, which is what host C++ and the legacy
	 *   JIT already see.  That closes the table[0] cold/warm hazard at 0x68ff6080
	 *   (#2041 split-view analysis): every lane that runs the discriminator reads
	 *   one word.  The arena keeps the live pages, which is the NK PageMap's own
	 *   translation of those logical addresses (SUSPECTED, NK CreateArea log).
	 * What this does NOT establish: that no arena-lane access to the collateral
	 * exists.  The analysis found none (Hnfo scratch bypassed; pool unused under
	 * NS_M18_EDP_REDIRECT, UNMEASURED without it); [ALIAS-SUBPAGE] COLLATERAL-ROUTE
	 * at exit counts only the non-arena reroutes. */
	NsSubpageAliasPlan plan;
	kern_return_t kr = KERN_SUCCESS;
	const NsAliasRemapOutcome outcome = ns_alias_remap_guarded("irp-emu",
		forge_irp, dst, live_irp, src, 0x1000u, true /* widen admitted, see above */,
		0x68ff4000u, 0x68ffc000u, &plan, &kr);
	if (outcome == NS_ALIAS_REFUSED) {
		g_ns_irp_alias_done = true;   /* fail closed, one-shot: the IRP stays on the forge backing */
		fprintf(stderr, "[IRP-ALIAS] NATMEM_EMU context map REFUSED: %08x <- live IRP %08x "
		        "(see [ALIAS-SUBPAGE]); NATMEM untouched, 68k IRP stays on the forge\n",
		        forge_irp, live_irp);
		return;
	}
	if (outcome != NS_ALIAS_REMAPPED) {
		fprintf(stderr, "[IRP-ALIAS] NATMEM_EMU context map FAILED: %08x <- live IRP %08x "
		        "(kr=%d); NATMEM untouched\n", forge_irp, live_irp, kr);
		return;
	}
	if (plan.verdict == NS_SUBPAGE_ALIAS_WIDEN && ns_alias_subpage_guard_enabled()) {
		const uint32 map_lo = forge_irp - (uint32)(dst - plan.dst);
		ns_m18_irp_collateral.req_lo = forge_irp;
		ns_m18_irp_collateral.req_hi = forge_irp + 0x1000u;
		ns_m18_irp_collateral.lo = map_lo;
		ns_m18_irp_collateral.hi = map_lo + (uint32)plan.size;   /* publish last */
	}

	const volatile uint32 *alias_hnfo = (const volatile uint32 *)(uintptr_t)
	        (ns_m18_natmem_emu_base + forge_hnfo);
	const uint32 alias_sig = __builtin_bswap32(alias_hnfo[0x70u / 4u]);
	const uint32 alias_pending = __builtin_bswap32(alias_hnfo[0x28u / 4u]);
	const uint32 forge_sig_after = ReadMacInt32(forge_hnfo + 0x70u);
	g_ns_irp_alias_done = true;
	fprintf(stderr, "[IRP-ALIAS] SAFE context map: NATMEM_EMU logical IRP %08x <- live IRP %08x "
	        "(shared); Hnfo %08x -> %08x sig=%08x pending=%08x; "
	        "forge NATMEM sig %08x->%08x pending=%08x, live pending=%08x %s\n",
	        forge_irp, live_irp, forge_hnfo, live_hnfo, alias_sig, alias_pending,
	        forge_sig_before, forge_sig_after, forge_pending_before, live_pending_before,
	        (alias_sig == 0x486e666fu && forge_sig_before == forge_sig_after)
	            ? "PASS (PPC/NK backing untouched)" : "FAIL");
#else
	(void)sdr1;
#endif
}

/* #397: publish the completed NKSystemInfo record to the public InfoRecord
 * address used by the relocated 68k context.
 *
 * VERIFIED producer/consumer split (256 MB, 9.0.1 ROM + 9.2.1 System):
 *   live IRP+0xdc0 = { phys 0x0fffc000, usable/logical 0x0fd7f000 }
 *   KDP+0xff0      = NKSystemInfoPtr 0x5fffedc0
 *   68k 0x5fffedc0 = zero (while QEMU reads 0x0fffc000 there)
 * The pointer is correct and the authentic NK producer is correct; only the
 * public record publication is missing because the arena DR bypasses the
 * guest's PageMap and sees the stale gKernelData alias.
 *
 * Apple's NKBuiltinInit.s publishes NKSystemInfo into IRP.SystemInfo.  Propagate
 * the three verified size fields after their live producer has completed into
 * the coherent public record visible through NATMEM and NATMEM_EMU. This is
 * deliberately NOT a
 * whole-page alias: an early alias made the still-running 68k bootstrap
 * initialization share unrelated IRP/KDP words and regressed the boot.  No RAM
 * value is synthesized, no Gestalt/Finder result is patched, and the 4 MB bank
 * carve remains owned by
 * NewWorldMemoryBounds/NKSystemInfo upstream. */
#if defined(__APPLE__)
static bool ns_m18_sysinfo_published = false;
static bool ns_m18_sysinfo_idle_confirmed = false;
static uint32 ns_m18_sysinfo_live_addr = 0;
static uint32 ns_m18_sysinfo_public_addr = 0;
static bool ns_m18_legacy_inforecord_aliased = false;
static bool ns_m18_memsize_legacy_rebased = false;
static uint32 ns_m18_memsize_legacy_logical_top = 0;
static uint32 ns_m18_memsize_legacy_physical_top = 0;
static uint32 ns_m18_memsize_legacy_logical_size = 0;
static uint32 ns_m18_memsize_legacy_physical_size = 0;
#endif
static uint32_t g_ns_trampoline_processor_info = 0;
static uint32_t g_ns_trampoline_hwinfo = 0;
static bool g_ns_processor_info_published = false;

extern "C" void ns_m18_guest_memory_accounting_reset(void)
{
#if defined(__APPLE__)
	if (ns_m18_sysinfo_published || ns_m18_sysinfo_idle_confirmed ||
	    ns_m18_memsize_legacy_rebased)
		fprintf(stderr, "[MEMACCOUNT-RESET] guest reset clears publication=%d "
		        "idle-confirm=%d legacy-rebase=%d [#397]\n",
		        ns_m18_sysinfo_published, ns_m18_sysinfo_idle_confirmed,
		        ns_m18_memsize_legacy_rebased);
	ns_m18_sysinfo_published = false;
	ns_m18_sysinfo_idle_confirmed = false;
	ns_m18_sysinfo_live_addr = 0;
	ns_m18_sysinfo_public_addr = 0;
	ns_m18_legacy_inforecord_aliased = false;
	ns_m18_memsize_legacy_rebased = false;
	ns_m18_memsize_legacy_logical_top = 0;
	ns_m18_memsize_legacy_physical_top = 0;
	ns_m18_memsize_legacy_logical_size = 0;
	ns_m18_memsize_legacy_physical_size = 0;
#endif
	g_ns_trampoline_processor_info = 0;
	g_ns_trampoline_hwinfo = 0;
	g_ns_processor_info_published = false;
	g_ns_legacy_inforecord_not_applicable = false;
	g_ns_processor_info_not_applicable = false;
	ns_wp3_trap_latch_reset_boot(ns_wp3_trap_latch_state());
	ns_wp3_rfi_latch_reset_boot(ns_wp3_rfi_latch_state());
}

/* #436/#974: v02.13 and v02.21 use a one-page logical InfoRecord mapping
 * rather than the later separate IRP layout. Their exact NKBuiltinInit sequences take the
 * RTAS-present branch and copy r9's completed Hnfo to live KDP+0xc20. They also
 * build NanoKernelInfo at live KDP+0xe20, ProcessorInfo at +0xf60, SystemInfo
 * at +0xce0, and publishes pointers to the corresponding offsets below
 * ConfigInfo.LA_InfoRecord=0x5fffe000. The relocated 68k direct-addresses the
 * latter page and therefore sees stale bootstrap backing instead of the live
 * KDP page that the guest PageMap aliases there.
 *
 * Restore that exact context mapping with shared backing. This is deliberately
 * limited to the two measured legacy layouts: require an exact admitted staged NK word, all four
 * measured InfoRecord descriptors, completed Hnfo/SystemInfo/ProcessorInfo
 * producers, and the three NK-created blue IDs before remapping anything.
 * Unknown or incomplete shapes remain untouched. The live physical KDP remains
 * the NanoKernel's home; the guest-created public logical page is shared onto
 * that backing in both NATMEM (native PPC clients) and NATMEM_EMU (the relocated
 * 68k context), matching the one PageMap contract both contexts consume.
 *
 * The legacy 68k interrupt handler follows the bootstrap KDP's Hnfo pointer at
 * 0x68ffefd0. Publish the guest-authored Hnfo descriptor (0x5fffec20) there only
 * after proving that the forge and NATMEM_EMU slot views are the same backing.
 * This keeps PendingInts and handler retirement on the guest's one shared Hnfo;
 * no runtime field or scalar is copied. */
static void ns_m18_legacy_inforecord_alias(uint32 sdr1)
{
#if defined(__APPLE__)
	if (ns_m18_legacy_inforecord_aliased ||
	    !ns_m18_irp_alias_enabled() || !ns_m18_natmem_emu_base)
		return;

	const uint32 rom_virt = TrampolineRomVirt();
	const uint32 live_kdp = ns_nk_live_kdp_base(sdr1);
	const uint32 public_page = 0x5fffe000u;
	const uint32 public_hnfo = public_page + 0xc20u;
	const uint32 nk_version = rom_virt ? ReadMacInt32(rom_virt + 0x310004u) : 0;
	const bool v0213_layout = nk_version == 0x02130009u;
	const bool v0221_layout = nk_version == 0x0221000bu;
	const uint32 system_info_descriptor = v0213_layout ? 0x02130140u : 0x02210140u;
	const char *layout_name = v0213_layout ? "v02.13" : "v02.21";
	if (TrampolineLoaderRan() && rom_virt != 0 &&
	    (!TrampolineToolboxUsesLzssProperty() || (!v0213_layout && !v0221_layout))) {
		g_ns_legacy_inforecord_not_applicable = true;
		return;
	}
	if (!TrampolineLoaderRan() || !TrampolineToolboxUsesLzssProperty() || !rom_virt ||
	    (!v0213_layout && !v0221_layout) ||
	    !live_kdp || live_kdp == (uint32)KernelDataAddr ||
	    ReadMacInt32(live_kdp - 0x20u) != 0)
		return;

	const bool descriptors_valid =
	        ReadMacInt32(live_kdp + 0xfd0u) == public_hnfo &&
	        ReadMacInt32(live_kdp + 0xfd4u) == 0x010700c0u &&
	        ReadMacInt32(live_kdp + 0xfe0u) == public_page + 0xe20u &&
	        ReadMacInt32(live_kdp + 0xfe4u) == system_info_descriptor &&
	        ReadMacInt32(live_kdp + 0xfd8u) == public_page + 0xf60u &&
	        ReadMacInt32(live_kdp + 0xfdcu) == 0x01010060u &&
	        ReadMacInt32(live_kdp + 0xff0u) == public_page + 0xce0u &&
	        ReadMacInt32(live_kdp + 0xff4u) == 0x01070140u;
	const uint32 physical = ReadMacInt32(live_kdp + 0xce0u);
	const uint32 usable = ReadMacInt32(live_kdp + 0xce4u);
	const uint32 logical = ReadMacInt32(live_kdp + 0xce8u);
	const uint32 pvr = ReadMacInt32(live_kdp + 0xf60u);
	const uint32 page_size = ReadMacInt32(live_kdp + 0xf70u);
	const uint32 blue_process = ReadMacInt32(live_kdp + 0xf20u);
	const uint32 blue_task = ReadMacInt32(live_kdp + 0xf24u);
	const uint32 page_queue = ReadMacInt32(live_kdp + 0xf28u);
	const uint32 live_hnfo = live_kdp + 0xc20u;
	const uint32 hnfo_lookup = ReadMacInt32(live_hnfo + 0x10u);
	const uint32 hnfo_mask = ReadMacInt32(live_hnfo + 0x14u);
	const uint32 bootstrap_hnfo = ReadMacInt32(NK_KDP_FORGE_BASE + 0xfd0u);
	const volatile uint32 *emu_hnfo_slot = (const volatile uint32 *)(uintptr_t)
	        (ns_m18_natmem_emu_base + NK_KDP_FORGE_BASE + 0xfd0u);
	const uint32 emu_bootstrap_hnfo = __builtin_bswap32(*emu_hnfo_slot);
	if (!descriptors_valid ||
	    !NewWorldSystemInfoPrefixValidFor(RAMSize, physical, usable, logical) ||
	    !pvr || page_size < 0x1000u || page_size > 0x10000u ||
	    (page_size & (page_size - 1u)) != 0 ||
	    !blue_process || !blue_task || !page_queue ||
	    ReadMacInt32(live_hnfo + 0x00u) != rom_virt ||
	    ReadMacInt32(live_hnfo + 0x70u) != 0x486e666fu ||
	    !hnfo_lookup || !hnfo_mask ||
	    bootstrap_hnfo != 0x68ff4f00u ||
	    ReadMacInt32(bootstrap_hnfo + 0x70u) != 0x486e666fu ||
	    emu_bootstrap_hnfo != bootstrap_hnfo)
		return;

	mach_vm_address_t src =
	        (mach_vm_address_t)(uintptr_t)Mac2HostAddr(live_kdp);
	mach_vm_address_t ppc_dst =
	        (mach_vm_address_t)(uintptr_t)Mac2HostAddr(public_page);
	mach_vm_address_t emu_dst =
	        (mach_vm_address_t)(ns_m18_natmem_emu_base + public_page);
	/* #2041: a 4 KiB alias on a 16 KiB host can only be the whole 16 KiB granule.
	 * Refusing it is NOT an option: measured 2026-09-25 (i2041-v0213-smoke, n=1 per
	 * arm), the refused arm published no Hnfo pointer and the arena 68k at 0x68065ec8
	 * dereferenced a junk Hnfo-derived pointer (host SIGSEGV ea 0x440048007f00 at
	 * 4.9 s); the pre-#2041 arm ran to the wall cap without a fault.
	 * So the site admits WIDEN, bounded exactly to the one granule holding the public
	 * page, [public_page & ~0x3fff, +0x4000) = [0x5fffc000,0x60000000), and only when
	 * source and destination share their in-granule offset (v02.13: 0x5fffe000 <-
	 * live KDP 0x0fefe000, both at +0x2000; no wrong sibling).  This is the mapping the
	 * kernel was already installing silently before #2041, now explicit and receipted.
	 * WHY no collateral routing (unlike the IRP site): BOTH views -- NATMEM and
	 * NATMEM_EMU -- receive the same widened map, so every lane (host C++, legacy JIT,
	 * interpreter, ijit, arena) reads the same bytes in the collateral.  There is no
	 * split view to route around.
	 * Collateral (guest logical -> live physical): 0x5fffc000..0x5fffdfff -> live
	 * KDP-0x2000..-1, and 0x5ffff000..0x5fffffff -> live KDP+0x1000 (the live EDP page).
	 * On the NK's own layout these logical pages translate to exactly those frames
	 * (SUSPECTED: the NK publishes KDP-relative logical pointers at a uniform offset).
	 * WHAT THIS DOES NOT ESTABLISH: that nothing reads the pre-alias backing of those
	 * two collateral ranges afterwards; it only reproduces the pre-#2041 behaviour. */
	static bool s_subpage_refused = false;
	if (s_subpage_refused)
		return;
	const uint32 granule_lo = public_page & ~0x3fffu;
	const uint32 granule_hi = granule_lo + 0x4000u;
	if (ns_alias_subpage_guard_enabled()) {
		/* Preflight both views so a refusal never leaves one of them remapped. */
		const uint64 host_page = (uint64)getpagesize();
		const NsSubpageAliasPlan pp = NsSubpageAliasPlanFor(src, ppc_dst, 0x1000u, host_page, true);
		const NsSubpageAliasPlan ep = NsSubpageAliasPlanFor(src, emu_dst, 0x1000u, host_page, true);
		const bool ppc_ok = NsSubpageAliasPlanFitsGuestWindow(pp, public_page, ppc_dst,
		                                                      granule_lo, granule_hi);
		const bool emu_ok = NsSubpageAliasPlanFitsGuestWindow(ep, public_page, emu_dst,
		                                                      granule_lo, granule_hi);
		if (!ppc_ok || !emu_ok) {
			s_subpage_refused = true;   /* one-shot: the plan cannot change */
			(void)ns_alias_remap_guarded(ppc_ok ? "inforecord-emu" : "inforecord-ppc",
				public_page, ppc_ok ? emu_dst : ppc_dst, live_kdp, src, 0x1000u,
				true, granule_lo, granule_hi, NULL, NULL);
			fprintf(stderr, "[INFORECORD-ALIAS] %s context map REFUSED: %08x <- live KDP "
			        "%08x (see [ALIAS-SUBPAGE]); no pointer published\n",
			        layout_name, public_page, live_kdp);
			return;
		}
	}
	kern_return_t ppc_kr = KERN_SUCCESS;
	if (ns_alias_remap_guarded("inforecord-ppc", public_page, ppc_dst, live_kdp, src,
	        0x1000u, true, granule_lo, granule_hi, NULL, &ppc_kr) != NS_ALIAS_REMAPPED) {
		fprintf(stderr, "[INFORECORD-ALIAS] NATMEM PPC context map FAILED: "
		        "%08x <- %s live KDP %08x (kr=%d); no pointer published\n",
		        public_page, layout_name, live_kdp, ppc_kr);
		return;
	}

	kern_return_t emu_kr = KERN_SUCCESS;
	if (ns_alias_remap_guarded("inforecord-emu", public_page, emu_dst, live_kdp, src,
	        0x1000u, true, granule_lo, granule_hi, NULL, &emu_kr) != NS_ALIAS_REMAPPED) {
		fprintf(stderr, "[INFORECORD-ALIAS] NATMEM_EMU 68k context map FAILED: "
		        "%08x <- %s live KDP %08x (kr=%d); no pointer published\n",
		        public_page, layout_name, live_kdp, emu_kr);
		return;
	}

	const volatile uint32 *alias = (const volatile uint32 *)(uintptr_t)
	        (ns_m18_natmem_emu_base + public_page);
	const bool ppc_matches =
	        ReadMacInt32(public_page + 0xfd0u) == public_hnfo &&
	        ReadMacInt32(public_page + 0xfd4u) == 0x010700c0u &&
	        ReadMacInt32(public_hnfo + 0x00u) == rom_virt &&
	        ReadMacInt32(public_hnfo + 0x10u) == hnfo_lookup &&
	        ReadMacInt32(public_hnfo + 0x14u) == hnfo_mask &&
	        ReadMacInt32(public_hnfo + 0x70u) == 0x486e666fu;
	const bool emu_matches =
	        __builtin_bswap32(alias[0xfd0u / 4u]) == public_hnfo &&
	        __builtin_bswap32(alias[0xfd4u / 4u]) == 0x010700c0u &&
	        __builtin_bswap32(alias[0xc20u / 4u]) == rom_virt &&
	        __builtin_bswap32(alias[(0xc20u + 0x10u) / 4u]) == hnfo_lookup &&
	        __builtin_bswap32(alias[(0xc20u + 0x14u) / 4u]) == hnfo_mask &&
	        __builtin_bswap32(alias[(0xc20u + 0x70u) / 4u]) == 0x486e666fu &&
	        __builtin_bswap32(alias[0xfe0u / 4u]) == public_page + 0xe20u &&
	        __builtin_bswap32(alias[0xce0u / 4u]) == physical &&
	        __builtin_bswap32(alias[0xf60u / 4u]) == pvr &&
	        __builtin_bswap32(alias[0xf20u / 4u]) == blue_process &&
	        __builtin_bswap32(alias[0xf24u / 4u]) == blue_task &&
	        __builtin_bswap32(alias[0xf28u / 4u]) == page_queue;
	if (!ppc_matches || !emu_matches) {
		fprintf(stderr, "[INFORECORD-ALIAS] %s context-map validation FAIL: "
		        "public=%08x live=%08x PPC=%d 68k=%d\n",
		        layout_name, public_page, live_kdp, ppc_matches, emu_matches);
		return;
	}

	WriteMacInt32(NK_KDP_FORGE_BASE + 0xfd0u, public_hnfo);
	const uint32 forge_published_hnfo =
	        ReadMacInt32(NK_KDP_FORGE_BASE + 0xfd0u);
	const uint32 emu_published_hnfo = __builtin_bswap32(*emu_hnfo_slot);
	if (forge_published_hnfo != public_hnfo || emu_published_hnfo != public_hnfo) {
		WriteMacInt32(NK_KDP_FORGE_BASE + 0xfd0u, bootstrap_hnfo);
		fprintf(stderr, "[INFORECORD-ALIAS] %s Hnfo pointer publication FAIL: "
		        "forge=%08x NATMEM_EMU=%08x expected=%08x; restored bootstrap=%08x\n",
		        layout_name, forge_published_hnfo, emu_published_hnfo, public_hnfo,
		        bootstrap_hnfo);
		return;
	}

	ns_m18_legacy_inforecord_aliased = true;
	fprintf(stderr, "[INFORECORD-ALIAS] SAFE context map: PPC+68k logical "
	        "InfoRecord %08x <- %s live KDP %08x (shared): "
	        "Hnfo=%08x lookup/mask=%08x/%08x pointer %08x->%08x; "
	        "SystemInfo=%08x/%08x/%08x Processor=%08x/%08x "
	        "blue IDs=%08x/%08x/%08x PASS [guest descriptors/shared backing, no copied scalar]\n",
	        public_page, layout_name, live_kdp, public_hnfo, hnfo_lookup, hnfo_mask,
	        bootstrap_hnfo, public_hnfo, physical, usable, logical, pvr, page_size,
	        blue_process, blue_task, page_queue);
#else
	(void)sdr1;
#endif
}

#if defined(__APPLE__)
struct NsSystemInfoPublication {
	NsSystemInfoPrefix live;
	NsSystemInfoPrefix arena;
	bool arena_copied;
	bool matches;
};

static bool ns_m18_sysinfo_ram_span(uint32 address, uint32 bytes)
{
	return address >= (uint32)RAMBase &&
	        (uint64_t)address + bytes <= (uint64_t)RAMBase + RAMSize;
}

static bool ns_m18_sysinfo_source_context(uint32 sdr1, uint32 &kdp, uint32 &irp)
{
	kdp = ns_nk_live_kdp_base(sdr1);
	if (!kdp || kdp == (uint32)KernelDataAddr || kdp < 0x20u ||
	    !ns_m18_sysinfo_ram_span(kdp - 0x20u, 4u))
		return false;
	irp = vm_phys_read_memory_4(kdp - 0x20u);
	return true;
}

static bool ns_m18_sysinfo_physical_source(uint32 source)
{
	uint32 kdp = 0, irp = 0;
	// On the CPU lane the mtspr-SDR1 mirror is updated before this seam.
	// A stale source from another NK layout must fail this current-owner match.
	if (!ns_m18_sysinfo_source_context(pml_live_get_sdr1(), kdp, irp) ||
	    !ns_m18_sysinfo_ram_span(source, 12u))
		return false;
	if (irp)
		return kdp >= 0xa000u && irp == kdp - 0xa000u &&
		        ns_irp_redirect_live_pa_valid(irp, (uint32)RAMBase, (uint32)RAMSize) &&
		        source == irp + 0xdc0u;
	const uint32 rom_virt = TrampolineRomVirt();
	return TrampolineLoaderRan() && rom_virt != 0 &&
	        ReadMacInt32(rom_virt + 0x310004u) == 0x02130009u &&
	        (uint64_t)kdp + 0xce0u == source;
}

static bool ns_m18_publish_sysinfo_prefix(uint32 source, uint32 destination,
                                         NsSystemInfoPublication &publication)
{
	// The admitted live IRP/KDP record is physical. After StartVM, its numeric
	// address is also paged logical RAM and may be nonresident or map elsewhere,
	// regardless of configured RAM capacity.
	// Requalify against the current NK on every use, including first idle; this
	// does not admit arbitrary physical reads or relax the logical HLE fail-stop.
	if (!ns_m18_sysinfo_physical_source(source))
		return false;
	const NsSystemInfoPrefix live = {
		vm_phys_read_memory_4(source), vm_phys_read_memory_4(source + 4u),
		vm_phys_read_memory_4(source + 8u)
	};
	if (!NewWorldSystemInfoPrefixValidFor(RAMSize, live.physical, live.usable, live.logical))
		return false;

	WriteMacInt32(destination, live.physical);
	WriteMacInt32(destination + 4u, live.usable);
	WriteMacInt32(destination + 8u, live.logical);
	auto *arena = (uint32 *)(uintptr_t)(ns_m18_natmem_emu_base + destination);
	const bool arena_copied = NsRepairSystemInfoArenaPrefix(arena, live);

	// Keep both postchecks. The host accessor can resolve to a different frame
	// after the guest enters the first-idle HLE path.
	const auto seen = NsReadSystemInfoArenaPrefix(arena);
	const bool matches = seen == live && ReadMacInt32(destination) == live.physical &&
	        ReadMacInt32(destination + 4u) == live.usable &&
	        ReadMacInt32(destination + 8u) == live.logical;
	publication = {live, seen, arena_copied, matches};
	return true;
}
#endif

static void ns_m18_sysinfo_publish(uint32 sdr1)
{
#if defined(__APPLE__)
	if (ns_m18_sysinfo_published || !ns_m18_irp_alias_enabled()) return;
	if (!ns_m18_natmem_emu_base) return;

	uint32 live_kdp = 0, live_irp = 0;
	if (!ns_m18_sysinfo_source_context(sdr1, live_kdp, live_irp)) return;

	/* Later ROMs publish the completed record at live IRP+0xdc0. v02.13 uses
	 * the older 0x7000-byte KDP layout and leaves [live KDP-0x20] zero; its
	 * NKBuiltinInit copies the complete 0x140-byte r5 input directly to
	 * live KDP+0xce0 (0x00f10524..0x00f10538 in the exact v02.13 kernel).
	 * Select that layout only from the admitted staged NK version word. */
	uint32 source_sysinfo = 0;
	uint32 descriptor_kdp = 0;
	const char *source_kind = NULL;
	const uint32 rom_virt = TrampolineRomVirt();
	const bool v0213_layout = TrampolineLoaderRan() && rom_virt != 0 &&
	        ReadMacInt32(rom_virt + 0x310004u) == 0x02130009u;
	const bool v0213_source = !live_irp && v0213_layout;
	if (live_irp) {
		source_sysinfo = live_irp + 0xdc0u;
		descriptor_kdp = live_kdp;
		source_kind = "live IRP+dc0";
	} else if (v0213_source) {
		source_sysinfo = live_kdp + 0xce0u;
		descriptor_kdp = (uint32)KernelDataAddr;
		source_kind = "v02.13 live KDP+ce0";
	} else {
		return;
	}

	/* InfoRecords.a: KDP.InfoRecord+0x30 = NKSystemInfoPtr. Publish only the
	 * verified physical/usable/logical prefix: later bank-table fields are not
	 * complete at this seam. Descriptor shapes remain exact measured contracts,
	 * so an unknown ROM cannot turn an arbitrary high-memory pointer into a copy
	 * destination. */
	const uint32 public_sysinfo = ReadMacInt32(descriptor_kdp + 0xff0u);
	const uint16 sysinfo_version = ReadMacInt16(descriptor_kdp + 0xff4u);
	const uint16 sysinfo_length = ReadMacInt16(descriptor_kdp + 0xff6u);
	const bool descriptor_valid = !v0213_source
	        ? public_sysinfo == 0x5fffedc0u && sysinfo_version != 0 &&
	          sysinfo_length == 320u
	        : public_sysinfo == 0x5fffece0u && sysinfo_version == 0x0107u &&
	          sysinfo_length == 320u;
	if (!descriptor_valid)
		return;
	NsSystemInfoPublication publication;
	if (!ns_m18_publish_sysinfo_prefix(source_sysinfo, public_sysinfo, publication))
		return;  // producer incomplete or inconsistent with configured RAM

	if (publication.matches) {
		ns_m18_sysinfo_live_addr = source_sysinfo;
		ns_m18_sysinfo_public_addr = public_sysinfo;
		ns_m18_sysinfo_published = true;
	}
	fprintf(stderr, "[SYSINFO-PUB] %s %08x -> public NKSystemInfo %08x "
	        "(v=%04x len=%u, 12-byte size prefix): phys=%08x usable=%08x "
	        "logical=%08x NATMEM/NATMEM_EMU-shared=%d arena-copy=%d %s "
	        "[#397, no forged scalar]\n",
	        source_kind, source_sysinfo, public_sysinfo, sysinfo_version,
	        sysinfo_length,
	        publication.arena.physical, publication.arena.usable, publication.arena.logical,
	        !publication.arena_copied, publication.arena_copied,
	        publication.matches ? "PASS" : "FAIL");
	/* #1665 F3 in-band check: the top we handed the 68k side (BootGlobs MemTop, $1EF8,
	 * forge Bank0) against the top the live NK computed for itself.  WHY: the published
	 * value is fixed before the NK runs (a measured constant under
	 * NS_NW_NK_CONSISTENT_TOP=1, a 4 MiB guess otherwise), so this is the only place a
	 * run can show whether the two agree.  It only reads; a mismatch is reported, never
	 * corrected, because BootGlobs has already been consumed by now on some paths.
	 * NOT established by match=1: anything about a RAM size other than this run's. */
	static bool s_nk_top_checked = false;
	if (publication.matches && !s_nk_top_checked) {
		s_nk_top_checked = true;
		const NewWorldMemoryBounds published_bounds = NewWorldMemoryBoundsFor(
			RAMBase, RAMSize, MachineFrontierGate("NS_M18_NK_MEM_CARVE"));
		const uint32 nk_top = (uint32)RAMBase + publication.live.usable;
		fprintf(stderr, "[NK-CONSISTENT-TOP] check: published usable_top=%08x live NK "
		        "usable_top=%08x (RAMBase+IRP UsableMemorySize) gap=%08x match=%d mode=%s\n",
		        published_bounds.usable_top, nk_top,
		        published_bounds.usable_top - nk_top,
		        published_bounds.usable_top == nk_top,
		        NewWorldNkConsistentTopEnabled() ? "nk-consistent" : "fixed-4MiB");
	}
#else
	(void)sdr1;
#endif
}

static void ns_m18_sysinfo_idle_confirm(void)
{
#if defined(__APPLE__)
	if (ns_m18_sysinfo_idle_confirmed || !ns_m18_sysinfo_published ||
	    !ns_m18_sysinfo_live_addr || !ns_m18_sysinfo_public_addr)
		return;

	NsSystemInfoPublication publication;
	if (!ns_m18_publish_sysinfo_prefix(ns_m18_sysinfo_live_addr,
	                                  ns_m18_sysinfo_public_addr, publication))
		return;
	if (!publication.matches) {
		fprintf(stderr, "[SYSINFO-PUB-IDLE] final size-prefix confirmation FAIL "
		        "phys=%08x usable=%08x logical=%08x [#397]\n",
		        publication.arena.physical, publication.arena.usable, publication.arena.logical);
		return;
	}
	ns_m18_sysinfo_idle_confirmed = true;
	fprintf(stderr, "[SYSINFO-PUB-IDLE] final size-prefix confirmation "
	        "phys=%08x usable=%08x logical=%08x "
	        "NATMEM/NATMEM_EMU-shared=%d arena-copy=%d PASS "
	        "[#397, first guest idle]\n",
	        publication.arena.physical, publication.arena.usable, publication.arena.logical,
	        !publication.arena_copied, publication.arena_copied);
#endif
}

/* #397: the real 68k ROM publishes MemTop/BufPtr as absolute addresses in the
 * relocated arena's legacy PhysicalRAMSize/LogicalRAMSize cells. Those cells
 * are byte counts on a physical-zero machine, so About This Computer reads an
 * extra RAMBase and rounds the 256 MB configuration to 512 MB. NewWorld's
 * default coherent low-memory mapping deliberately shares these cells between
 * NATMEM and NATMEM_EMU. At the mandatory post-startup SynchIdleTime service,
 * convert the producer-owned legacy globals in both views. The high-RAM
 * Gestalt/NanoKernel bounds remain unchanged. */
static void ns_m18_memsize_legacy_rebase(bool confirm_idle)
{
#if defined(__APPLE__)
	if (!MachineProfileIsNewWorld() || !MachineHeavy68kEnabled() ||
	    !ns_m18_natmem_emu_base)
		return;
	if (confirm_idle)
		ns_m18_sysinfo_idle_confirm();
	if (ns_m18_memsize_legacy_rebased)
		return;

	volatile uint32 *emu_logical_cell = (volatile uint32 *)(uintptr_t)
	        (ns_m18_natmem_emu_base + 0x1ef4u);
	volatile uint32 *emu_physical_cell = (volatile uint32 *)(uintptr_t)
	        (ns_m18_natmem_emu_base + 0x1ef8u);
	const uint32 logical_top = __builtin_bswap32(*emu_logical_cell);
	const uint32 physical_top = __builtin_bswap32(*emu_physical_cell);
	const uint32 canonical_logical_top = ReadMacInt32(0x1ef4u);
	const uint32 canonical_physical_top = ReadMacInt32(0x1ef8u);
	if (canonical_logical_top != logical_top ||
	    canonical_physical_top != physical_top)
		return;

	const NewWorldLegacyMemorySizes sizes = NewWorldLegacyMemorySizesFor(
	        (uint32)RAMBase, RAMSize,
	        MachineFrontierGate("NS_M18_NK_MEM_CARVE"), logical_top,
	        physical_top);
	if (!sizes.valid)
		return;

	WriteMacInt32(0x1ef4u, sizes.logical_size);
	WriteMacInt32(0x1ef8u, sizes.physical_size);
	const bool shared_backing =
	        __builtin_bswap32(*emu_logical_cell) == sizes.logical_size &&
	        __builtin_bswap32(*emu_physical_cell) == sizes.physical_size;
	*emu_logical_cell = __builtin_bswap32(sizes.logical_size);
	*emu_physical_cell = __builtin_bswap32(sizes.physical_size);
	const bool verified = ReadMacInt32(0x1ef4u) == sizes.logical_size &&
	        ReadMacInt32(0x1ef8u) == sizes.physical_size &&
	        __builtin_bswap32(*emu_logical_cell) == sizes.logical_size &&
	        __builtin_bswap32(*emu_physical_cell) == sizes.physical_size;
	if (!verified)
		return;
	ns_m18_memsize_legacy_rebased = true;
	ns_m18_memsize_legacy_logical_top = logical_top;
	ns_m18_memsize_legacy_physical_top = physical_top;
	ns_m18_memsize_legacy_logical_size = sizes.logical_size;
	ns_m18_memsize_legacy_physical_size = sizes.physical_size;
	/* THE TRIPWIRE (#397 decision, owner-approved 2026-09-03).
	 * This receipt used to print an unconditional PASS for a transform that is
	 * the IDENTITY in every reachable configuration -- a stable green that looks
	 * like coverage. It now asserts the two REACHABILITY facts that make it
	 * inert, so that if either ever stops holding, the log says so instead of
	 * continuing to print PASS for a path that has newly come alive and been
	 * tested by nobody.
	 *
	 * inert  == the rebase changed nothing (input bytes == output bytes).
	 * live   == RAMBase != 0, i.e. the conversion is doing real work. On the
	 *           NewWorld profile static_assert(guest_main_ram_base(true) == 0)
	 *           in main_unix.cpp makes that unreachable TODAY; if a future
	 *           profile change reaches it, this line flips to LIVE and the
	 *           restore half (which has no caller while RAMBase == 0) becomes
	 *           reachable too. That is the case worth catching. */
	const bool ns_m18_memsize_legacy_inert =
	        sizes.logical_size == logical_top &&
	        sizes.physical_size == physical_top;
	const bool ns_m18_memsize_legacy_live = ((uint32)RAMBase != 0);

	/* WHAT THIS "PASS" DOES AND DOES NOT CERTIFY (#1151, 2026-09-03).
	 * On the NewWorld profile this conversion is the IDENTITY: it subtracts
	 * RAMBase from the size tops, and static_assert(guest_main_ram_base(true)
	 * == 0) in main_unix.cpp pins RAMBase to 0 -- so input and output are the
	 * same bytes, every run. Its restore half,
	 * ns_m18_memsize_legacy_c5_restore(), additionally has NO CALLER on any
	 * NewWorld boot (its arming arm needs RAMBase != 0, which the same
	 * static_assert makes unreachable; measured [RSRC-PATCH] ... armed=0, 3/3).
	 *
	 * So this line prints PASS for a NO-OP. That is the mirror image of this
	 * project's commonest instrument defect: not a zero that proves nothing,
	 * but a STABLE GREEN that looks like coverage. Do NOT read it as evidence
	 * that the conversion is exercised or correct -- it is neither exercised
	 * nor incorrect; it never runs.
	 *
	 * Whether to narrow this receipt into a tripwire on that assumption is an
	 * OPEN DECISION for the project owner, with options and a recommendation
	 * in docs/planning/newsheep/2026-09-03-397-memsize-legacy-decision.md.
	 * The tag below says INERT so the log itself cannot mislead a reader who
	 * never opens that file. */
	fprintf(stderr, "[MEMSIZE-LEGACY] coherent lowmem tops phys=%08x logical=%08x "
	        "-> sizes phys=%08x logical=%08x (RAMBase=%08x, "
	        "NATMEM/NATMEM_EMU shared=%d) PASS "
	        "[#397, high-RAM NK/Gestalt bounds untouched] %s "
	        "[see docs/planning/newsheep/2026-09-03-397-memsize-legacy-decision.md]\n",
	        physical_top, logical_top, sizes.physical_size, sizes.logical_size,
	        (uint32)RAMBase, shared_backing,
	        /* The state word is the tripwire. INERT is the expected NewWorld
	         * steady state and certifies only that the transform did nothing.
	         * LIVE means RAMBase != 0 became reachable -- the conversion is now
	         * doing real work AND its restore half can now be called, neither of
	         * which has ever been exercised. UNEXPECTED means the two predicates
	         * disagree (a non-identity result on RAMBase == 0), which should be
	         * impossible and is the reason this is a three-state word, not a
	         * boolean: a two-state receipt cannot report its own contradiction. */
	        ns_m18_memsize_legacy_live
	                ? (ns_m18_memsize_legacy_inert ? "STATE=UNEXPECTED-live-but-inert"
	                                               : "STATE=LIVE-RAMBase-nonzero-UNEXERCISED-PATH")
	                : (ns_m18_memsize_legacy_inert ? "STATE=INERT-identity-transform"
	                                               : "STATE=UNEXPECTED-nonidentity-on-RAMBase-0"));
#endif
}

/* C5 consumes these legacy cells before SynchIdleTime.  Invoke this only from
 * the authenticated NewWorld ptch420 load seam: converting at the earlier NK
 * publication seam changes values still used as absolute tops by startup.
 * The idle entry remains an idempotent fallback for boots which never load C5. */
extern "C" void ns_m18_memsize_legacy_c5_rebase(void)
{
	ns_m18_memsize_legacy_rebase(false);
}

/* ptch420's early descriptor census interprets these legacy cells as byte
 * counts, but its installed MemoryDispatch immediately returns to their ROM
 * contract: absolute relocated tops.  Restore only at the authenticated
 * post-construction range seam and only from the exact values we wrote.  This
 * prevents LockMemoryContiguous from comparing a relocated endpoint against a
 * temporary byte count while leaving both views coherent. */
extern "C" bool ns_m18_memsize_legacy_c5_restore(void)
{
#if defined(__APPLE__)
	if (!MachineProfileIsNewWorld() || !ns_m18_natmem_emu_base ||
	    !ns_m18_memsize_legacy_rebased ||
	    !ns_m18_memsize_legacy_logical_top || !ns_m18_memsize_legacy_physical_top)
		return false;
	volatile uint32 *emu_logical_cell = (volatile uint32 *)(uintptr_t)
	        (ns_m18_natmem_emu_base + 0x1ef4u);
	volatile uint32 *emu_physical_cell = (volatile uint32 *)(uintptr_t)
	        (ns_m18_natmem_emu_base + 0x1ef8u);
	if (ReadMacInt32(0x1ef4u) == ns_m18_memsize_legacy_logical_top &&
	    ReadMacInt32(0x1ef8u) == ns_m18_memsize_legacy_physical_top &&
	    __builtin_bswap32(*emu_logical_cell) == ns_m18_memsize_legacy_logical_top &&
	    __builtin_bswap32(*emu_physical_cell) == ns_m18_memsize_legacy_physical_top)
		return true; // exact idempotent post-bracket state
	if (ReadMacInt32(0x1ef4u) != ns_m18_memsize_legacy_logical_size ||
	    ReadMacInt32(0x1ef8u) != ns_m18_memsize_legacy_physical_size ||
	    __builtin_bswap32(*emu_logical_cell) != ns_m18_memsize_legacy_logical_size ||
	    __builtin_bswap32(*emu_physical_cell) != ns_m18_memsize_legacy_physical_size)
		return false;
	WriteMacInt32(0x1ef4u, ns_m18_memsize_legacy_logical_top);
	WriteMacInt32(0x1ef8u, ns_m18_memsize_legacy_physical_top);
	*emu_logical_cell = __builtin_bswap32(ns_m18_memsize_legacy_logical_top);
	*emu_physical_cell = __builtin_bswap32(ns_m18_memsize_legacy_physical_top);
	const bool verified =
	        ReadMacInt32(0x1ef4u) == ns_m18_memsize_legacy_logical_top &&
	        ReadMacInt32(0x1ef8u) == ns_m18_memsize_legacy_physical_top &&
	        __builtin_bswap32(*emu_logical_cell) == ns_m18_memsize_legacy_logical_top &&
	        __builtin_bswap32(*emu_physical_cell) == ns_m18_memsize_legacy_physical_top;
	if (!verified) {
		/* Keep the bracket atomic: a failed dual-view restoration must not
		 * leave one consumer seeing tops while the other still sees sizes. */
		WriteMacInt32(0x1ef4u, ns_m18_memsize_legacy_logical_size);
		WriteMacInt32(0x1ef8u, ns_m18_memsize_legacy_physical_size);
		*emu_logical_cell = __builtin_bswap32(ns_m18_memsize_legacy_logical_size);
		*emu_physical_cell = __builtin_bswap32(ns_m18_memsize_legacy_physical_size);
	}
	fprintf(stderr,
	        "[MEMSIZE-LEGACY] C5 %s sizes logical=%08x physical=%08x "
	        "-> tops logical=%08x physical=%08x\n",
	        verified ? "RESTORED" : "REJECTED",
	        ns_m18_memsize_legacy_logical_size, ns_m18_memsize_legacy_physical_size,
	        ns_m18_memsize_legacy_logical_top, ns_m18_memsize_legacy_physical_top);
	return verified;
#else
	return false;
#endif
}

extern "C" void ns_m18_memsize_legacy_idle_rebase(void)
{
	ns_m18_memsize_legacy_rebase(true);
}

/* ============================================================================
 * NS_M18_EDP_FASTMEM (default-OFF) — BOXED FEASIBILITY PROBE for "deep Option B".
 *
 * QUESTION: is a Dolphin-style fastmem + fault-backpatch alias on JUST the
 * EmulatorData window a TRACTABLE way to un-relocate the 68k emulator (honor the
 * NK's MMU mapping per-access), or PROHIBITIVE? Whole-page mach_vm_remap alias is a
 * MEASURED NO-GO (delivered_ext 15->0 — it collapses the load-bearing CB divergence
 * at EDP+0x100..+0x200). See ns_m18_edp_pagemap_alias() and the IPL_MIRROR comment.
 *
 * MECHANISM: mach_vm_protect the DR emulator's NATMEM_EMU view of the forge EDP page
 * (0x68fff000) to VM_PROT_NONE so the emulator's DIRECT reads (lbz r7,0x71(r31) @
 * 0x6806d248, etc.) FAULT. The NK/PPC NATMEM view of 0x68fff000 stays untouched
 * (unprotected), so InitEmulator, OP_IRQ, and the NK are unaffected. In the Mach
 * fault handler we decode the arm64 load/store and route BY OFFSET:
 *   - offset 0x70/0x71 (the address-INDEPENDENT IPL handoff cell): serve from the
 *     LIVE EDP (live_kdp+0x1000+0x70) — this is the per-access equivalent of the NK
 *     PageMap PTE the un-relocated layout would have. Lazy retirement bridge: if the
 *     forge cell shows OP_IRQ's zero but live still holds the post, clear live.
 *   - EVERYTHING ELSE (the CB FaultSrcPC etc.): pass through to the FORGE page
 *     (0x68fff0xx via NATMEM) — its arena values are LOAD-BEARING; redirecting them to
 *     live is exactly the whole-page NO-GO. This per-offset routing is what a page
 *     alias cannot express and is the whole point of the probe.
 *
 * COST MEASUREMENT (the decisive output): every fault is counted + bucketed by page
 * offset. The DR's EDP+0x71 read is on the interrupt-hot dispatch path; if it faults
 * at high frequency, deep-B (extending this to the whole arena) is PROHIBITIVE; if
 * rare / one-shot, TRACTABLE. Totals are printed from the DEC seam (survives EXIT 133,
 * which bypasses atexit) and at atexit.
 * [POKE-LEDGER: DIAGNOSTIC PROBE, default-OFF, never land. Measurement scaffold.]
 * ==========================================================================*/
#if defined(__APPLE__) && defined(_STRUCT_ARM_THREAD_STATE64)
static bool     g_edp_fm_active   = false;
static uintptr  g_edp_fm_host_lo  = 0;     // host [lo,hi) of the protected NATMEM_EMU EDP page
static uintptr  g_edp_fm_host_hi  = 0;
static uint32   g_edp_fm_forge    = 0;      // guest forge EDP base (0x68fff000)
static uint32   g_edp_fm_live     = 0;      // guest live  EDP base (live_kdp+0x1000)
// #194 s417: the NS_M18_DT_BLOB flattened device-tree region [base, base+size).
static uint32   g_m18_dt_blob_base = 0;     // guest base of the DT blob region
static uint32   g_m18_dt_blob_end  = 0;     // guest end of the serialized tree (DeviceTreeEnd)
static uint32   g_m18_dt_blob_size = 0;     // mapped region size (headroom bound)
static uint64_t g_edp_fm_faults   = 0;      // total faults serviced
static uint64_t g_edp_fm_loads    = 0;
static uint64_t g_edp_fm_stores   = 0;
static uint64_t g_edp_fm_ipl_faults = 0;    // faults at offset 0x70/0x71 (the interrupt cell)
static uint64_t g_edp_fm_undecode = 0;
static uint32_t g_edp_fm_hist[0x1000 / 4]; // per-word-offset fault histogram over the page

static void ns_m18_edp_fastmem_report(const char *tag)
{
	fprintf(stderr, "[EDP-FASTMEM] ===== COST REPORT (%s) =====\n", tag);
	fprintf(stderr, "[EDP-FASTMEM] total faults=%llu  loads=%llu  stores=%llu  IPL(+0x70/71)=%llu  undecodable=%llu\n",
	        (unsigned long long)g_edp_fm_faults, (unsigned long long)g_edp_fm_loads,
	        (unsigned long long)g_edp_fm_stores, (unsigned long long)g_edp_fm_ipl_faults,
	        (unsigned long long)g_edp_fm_undecode);
	fprintf(stderr, "[EDP-FASTMEM] per-offset histogram (nonzero word buckets, forge base 0x%08x):\n", g_edp_fm_forge);
	for (unsigned w = 0; w < 0x1000 / 4; w++)
		if (g_edp_fm_hist[w])
			fprintf(stderr, "[EDP-FASTMEM]   +0x%03x : %u\n", w * 4, g_edp_fm_hist[w]);
}

static void ns_m18_edp_fastmem_atexit(void)
{
	if (!g_edp_fm_faults) { fprintf(stderr, "[EDP-FASTMEM] atexit: 0 faults (setup fired=%d)\n", g_edp_fm_active); return; }
	ns_m18_edp_fastmem_report("atexit");
}

// Runs on the Mach exception thread with the CPU thread suspended (no malloc; memcpy
// and Read/WriteMacInt are plain memory ops; fprintf only on the capped first-fault log).
static bool ns_m18_edp_fastmem_dispatch(uintptr fault_addr, void *thread_state64)
{
	_STRUCT_ARM_THREAD_STATE64 *ts = (_STRUCT_ARM_THREAD_STATE64 *)thread_state64;
	if (!ts) return false;
	uintptr pc = (uintptr)arm_thread_state64_get_pc(*ts);   // PAC-safe
	if (!pc) return false;
	uint32 insn = *(const uint32 *)pc;                       // same-task read

	A64MemAccess acc;
	if (!A64DecodeMMIOAccess(insn, &acc)) {
		// Not the JIT's register-offset UXTW form. Rare EDP addressing we don't model.
		if (g_edp_fm_undecode++ < 8)
			fprintf(stderr, "[EDP-FASTMEM] undecodable access at host pc %p insn 0x%08x fault 0x%lx\n",
			        (void *)pc, insn, (unsigned long)fault_addr);
		return false;   // -> RETURN_FAILURE (loud), so we learn about the gap
	}

	const uint32 off = (uint32)(fault_addr - g_edp_fm_host_lo);   // page-relative 0..0xfff
	const unsigned bytes = 1u << acc.size_log2;
	const bool ipl = (off == 0x70 || off == 0x71);
	// Route: IPL cell -> LIVE EDP; everything else -> FORGE EDP (both via the
	// unprotected NATMEM view, so no re-fault and CB stays coherent with the PPC side).
	const uint32 guest_src = (ipl ? g_edp_fm_live : g_edp_fm_forge) + off;
	uint8 *src = (uint8 *)Mac2HostAddr(guest_src);

	g_edp_fm_faults++;
	g_edp_fm_hist[(off & 0xfff) >> 2]++;
	if (ipl) g_edp_fm_ipl_faults++;

	if (acc.is_load) {
		g_edp_fm_loads++;
		// Lazy forge->live retirement bridge: OP_IRQ (PPC view) zeroes forge+0x70; the
		// emulator reads live. If forge retired but live still posted, clear live so the
		// emulator's next read sees 0 (re-arms the NK). Mirrors IPL_MIRROR's retire half.
		if (ipl) {
			uint16 f = (uint16)ReadMacInt16(g_edp_fm_forge + 0x70);
			uint16 lv = (uint16)ReadMacInt16(g_edp_fm_live + 0x70);
			if (f == 0 && lv != 0) { WriteMacInt16(g_edp_fm_live + 0x70, 0); }
		}
		uint64_t raw = 0;
		memcpy(&raw, src, bytes);              // native LE typed load = exactly what the ldr would return
		if (acc.rt != 31) ts->__x[acc.rt] = raw;  // JIT's paired REV (if any) runs at pc+4
	} else {
		g_edp_fm_stores++;
		uint64_t raw = (acc.rt == 31) ? 0 : ts->__x[acc.rt];
		memcpy(src, &raw, bytes);              // write-through to forge/live via NATMEM
	}
	arm_thread_state64_set_pc_fptr(*ts, (void *)(pc + 4));   // PAC-safe PC advance
	return true;
}

// One-shot: protect the DR emulator's NATMEM_EMU view of the forge EDP page. Called
// from the DEC seam (post-forge, live-KDP valid) under NS_M18_EDP_FASTMEM.
static void ns_m18_edp_fastmem_setup(uint32 sdr1)
{
	if (g_edp_fm_active) return;
	if (!ns_m18_natmem_emu_base) return;
	const uint32 live_kdp = ns_nk_live_kdp_base(sdr1);
	if (!live_kdp || live_kdp == 0x68ffe000u) return;   // wait for the LIVE KDP (not the forge KDP)

	const uint32 forge_edp = (uint32)KernelDataAddr + 0x1000;   // 0x68fff000
	const uint32 live_edp  = live_kdp + 0x1000;
	const uint32 page = forge_edp & ~0xfffu;                    // 4KB-aligned (arena maps at 0x1000 granularity)
	uintptr host_page = (uintptr)(ns_m18_natmem_emu_base + page);

	kern_return_t kr = mach_vm_protect(mach_task_self(), (mach_vm_address_t)host_page,
	                                   0x1000, FALSE, VM_PROT_NONE);
	fprintf(stderr, "[EDP-FASTMEM] protect NATMEM_EMU EDP page: guest 0x%08x host 0x%lx (0x1000, NONE) %s (kr=%d)  "
	        "forge=0x%08x live=0x%08x  ipl-cell +0x70/71 -> live\n",
	        page, (unsigned long)host_page, (kr == KERN_SUCCESS) ? "ok" : "FAILED", kr, forge_edp, live_edp);
	if (kr != KERN_SUCCESS) {
		fprintf(stderr, "[EDP-FASTMEM] BLOCKING: cannot selectively protect the NATMEM_EMU EDP view -> mechanism unbuildable\n");
		g_edp_fm_active = true;   // don't retry every DEC
		return;
	}
	g_edp_fm_host_lo = host_page;
	g_edp_fm_host_hi = host_page + 0x1000;
	g_edp_fm_forge   = forge_edp;
	g_edp_fm_live    = live_edp;
	g_edp_fm_active  = true;
	atexit(ns_m18_edp_fastmem_atexit);
}
#endif /* __APPLE__ && _STRUCT_ARM_THREAD_STATE64 */

static bool ns_m18_hwinfo_publish(const char *why, uint32 sdr1)
{
	if (ns_ct_on()) ns_ct_hit(NS_CT_K9_VISIT, 0);
	static const bool s_enabled = MachineEnvFlag("NS_M18_HWINFO_PUBLISH");
	if (g_nw_hwinfo_publish_done || !s_enabled)
		return g_nw_hwinfo_publish_done;

	/* Prefer the already-published live IRP Hnfo as the canonical guest source.
	 * v02.13 does not make that later-ROM copy (the Trampoline r9 record remains
	 * the completed producer-owned Hnfo), so fall back to the structurally
	 * validated pointer captured at the Trampoline->NKBuiltinInit ABI seam. This
	 * bridge is intentionally limited to the two measured interrupt-table pointer
	 * consumers; it does not claim to reproduce NKBuiltinInit's wholesale copy. */
	const uint32 forge_rec = ReadMacInt32(0x68ffefd0u);
	const uint32 live_kdp = ns_nk_live_kdp_base(sdr1);
	if (!forge_rec || !live_kdp || live_kdp == (uint32)KernelDataAddr)
		return false;
	uint32 live_irp = ReadMacInt32(live_kdp - 0x20u);
	const uint32 live_hnfo = live_kdp - 0x9100u;
	uint32 src = 0;
	const char *source_kind = NULL;
	if (live_irp && live_irp + 0xf00u == live_hnfo &&
	    ReadMacInt32(live_hnfo + 0x70u) == 0x486e666fu) {
		src = live_hnfo;
		source_kind = "live IRP copy";
	} else if (g_ns_trampoline_hwinfo &&
	           ReadMacInt32(g_ns_trampoline_hwinfo + 0x70u) == 0x486e666fu) {
		/* The older NK did not publish an IRP at [live KDP-0x20].  Treat zero
		 * as an absent optional copy, never as an address to repair. */
		live_irp = 0;
		src = g_ns_trampoline_hwinfo;
		source_kind = "captured Trampoline r9";
	} else {
		return false;                                  /* neither producer form is complete yet */
	}
	const char *at = getenv("NS_M18_HWINFO_AT");
	if (at && *at) {
		src = (uint32)strtoul(at, NULL, 0);
		source_kind = "NS_M18_HWINFO_AT diagnostic override";
	}
	if (!src || ReadMacInt32(src + 0x70u) != 0x486e666fu ||
	    ReadMacInt16(src + 0x76u) != 0x3035u)
		return false;                              /* producer has not run yet */

	const uint32 lookup = ReadMacInt32(src + 0x10u);
	const uint32 mask = ReadMacInt32(src + 0x14u);
	if (lookup < 0x68fec000u || lookup >= 0x68ff0000u ||
	    mask < 0x68fec000u || mask >= 0x68ff0000u) {
		fprintf(stderr, "[HWINFO-PUB] waiting: guest Hnfo %08x table pointers "
		        "lookup=%08x mask=%08x are outside logical-low window\n",
		        src, lookup, mask);
		return false;
	}

	const uint32 old_lookup = ReadMacInt32(forge_rec + 0x10u);
	const uint32 old_mask = ReadMacInt32(forge_rec + 0x14u);
	/* Compare both target fields, not just the first pointer: either matters. */
	if (ns_ct_on()) {
		const bool lookup_differs = old_lookup != lookup;
		ns_ct_cmp(NS_CT_K9_COPY, 0, forge_rec + (lookup_differs ? 0x10u : 0x14u),
		          !lookup_differs && old_mask == mask,
		          lookup_differs ? old_lookup : old_mask, lookup_differs ? lookup : mask);
	}
	WriteMacInt32(forge_rec + 0x10u, lookup);
	WriteMacInt32(forge_rec + 0x14u, mask);

	/* The existing synthetic host-PIC rail stages these same two live-IRP fields
	 * from SetInterruptFlag(), but its first assert edge precedes live-IRP
	 * publication, so the one-shot misses and source 0x3f IACKs without an EOI.
	 * Reproduce that already-documented staging at the first seam where live_irp is
	 * known. This configures only SheepShaver's synthetic source; it does not alter
	 * ATA source 0x0d, its IACK, or any device result. NS_M18_HWINFO_PUBLISH keeps
	 * the timing correction experimental with the table-pointer bridge. */
	const char *pic_env = getenv("NS_NW_PIC");
	const bool host_irq_on = MachineFrontierGate("NS_NW_HOST_IRQ");
	const bool pic_on = pic_env && pic_env[0] && pic_env[0] != '0';
	uint32 old_pic_base = 0;
	uint16 old_eoi_gate = 0;
	if (host_irq_on && pic_on) {
		/* Both source forms name the same Hnfo fields: live IRP +0xf18/+0xf88
		 * is live_hnfo +0x18/+0x88, while v02.13's source is already Hnfo. */
		old_pic_base = ReadMacInt32(src + 0x18u);
		old_eoi_gate = ReadMacInt16(src + 0x88u);
		WriteMacInt32(src + 0x18u, OPENPIC_CORE99_BASE);
		WriteMacInt16(src + 0x88u, OPENPIC_HOST_VECTOR);
	}

	g_nw_hwinfo_publish_done = true;
	fprintf(stderr, "[HWINFO-PUB] guest interrupt-table pointers %08x (%s) -> forge Hnfo %08x "
	        "(liveIRP=%08x): lookup %08x->%08x mask %08x->%08x (at: %s) [#290; "
	        "targeted coherence bridge, NOT wholesale]\n",
	        src, source_kind, forge_rec, live_irp, old_lookup, lookup, old_mask, mask, why);
	if (host_irq_on && pic_on)
		fprintf(stderr, "[HWINFO-PUB] synthetic host-PIC Hnfo timing repair (%s): "
		        "PIC base %08x->%08x EOI gate %04x->%04x (existing source 0x%02x "
		        "vector 0x%02x staging; ATA untouched)\n",
		        source_kind, old_pic_base, OPENPIC_CORE99_BASE, old_eoi_gate,
		        (unsigned)OPENPIC_HOST_VECTOR, (unsigned)OPENPIC_IRQ_HOST,
		        (unsigned)OPENPIC_HOST_VECTOR);
	return true;
}

static uint16 g_ns_ipl_mirror_last_live = 0;
static uint16 g_ns_ipl_mirror_last_forge = 0;

/* Fix 1 (s384/s385; the #290-publication / #137-#138-routing PAIR) — NS_M18_VIAINTVECT_PUBLISH,
 * DEFAULT-OFF, independently gated one-shot.
 *
 * The table-pointer-only ns_m18_hwinfo_publish path above deliberately does NOT include
 * these fields. This gate remains a separate diagnostic arm.
 * HardwareInit (68k
 * 0x5000e70a) reads the forge record's VIAIntVect at 0x5000e7ae (`move.w ([$68ffefd0],$80),d0`),
 * does `lsl.l #5` = 0x320, and unmasks the OpenPIC source at IVPR off 0x10320. With forge +0x80=0
 * it computes src 0 and unmasks the WRONG source; with the guest's real +0x80=0x00190002 it
 * computes src 0x19 (VIA/Cuda) and unmasks the RIGHT one (off 0x10320, IVPR 0xa0000000 MASKED ->
 * 0x40000000 ENABLED). The direct 68k->model IVPR write is already trapped and reaches the model
 * (s384): the ONLY defect is the missing +0x80 input.
 *
 * s385 VALIDATED this by an NS_SEED_MEM poke of forge +0x80 (2-method, byte-exact PIC-TRACE:
 * writes moved off=0x10000 src0 -> off=0x10320 src0x19; model src0x19 IVPR 0xa0000000->0x40000000).
 * This function is the FAITHFUL code form of that poke: propagate the PRODUCER's OWN computed
 * VIAIntVect (never fabricated), same class as NS_M18_DTBASE_PROPAGATE(+0x04) /
 * NS_M18_UNIVTABLE_PROPAGATE(+0x08). OFCI (NS_NW_HOST_IRQ / interrupt provisioning) fills the
 * guest record +0x80 = 0x00190002 (s314/s319); the guard below publishes ONLY once that real
 * value is present (skip = retry later while +0x80 is still 0).
 *
 * NECESSARY-NOT-SUFFICIENT — hence DEFAULT-OFF until Fix 2 lands. Unmasking src 0x19's IVPR is
 * step 1 of a pair: the model still DROPS every raise (dev_openpic.cpp:158) because src 0x19's IDR
 * (CPU target) is 0 — that is programmed via the guest's virt-0x10000 OpenPIC config write, which
 * our MMIO traps never see (the #137/#138 JIT-MMU routing gap = Fix 2, s385). Do NOT flip
 * default-on until Fix 2 completes the pair, or the boot advances no further and the gate looks
 * inert. When Fix 2 lands, verify order-of-operations vs the virt-0x10000 IVPR (0x02004180 ->
 * bswap -> 0x80410002 = MASK SET; HardwareInit's unmask must win — s321 F16).
 *
 * POKE-LEDGER: Faithful propagation (producer's own value across the forge/live Hnfo split).
 * Retires when the forge and live Hnfo records are unified (same retire-plan as the siblings).
 */
static bool ns_m18_viaintvect_publish(const char *why, uint32 sdr1)
{
	static bool done = false;
	static const bool s_enabled = MachineEnvFlag("NS_M18_VIAINTVECT_PUBLISH");
	if (done || !s_enabled)
		return done;

	const uint32 forge_rec = 0x68FF4F00u;          /* IRP+0xf00 = what [KDP+0xfd0] names */
	uint32 src = 0;
	const char *at = getenv("NS_M18_HWINFO_AT");
	if (at && *at) {
		src = (uint32)strtoul(at, NULL, 0);
	} else {
		for (uint32 a = 0x01000000u; a < 0x01800000u; a += 0x1000u) {
			if (ReadMacInt32(a + 0x70) == 0x486e666fu /* 'Hnfo' */ &&
			    ReadMacInt16(a + 0x76) == 0x3035u && a != forge_rec) { src = a; break; }
		}
	}
	if (!src)
		return false;                              /* producer has not run yet */

	/* FAITHFUL guard: publish only the producer's OWN computed VIAIntVect. Skip (retry later)
	 * until OFCI has filled the guest record +0x80 with the real source word (0x00190002). */
	const uint32 gv_viaintvect = (uint32)ReadMacInt32(src + 0x80);
	if (gv_viaintvect == 0)
		return false;

	/* Publish ONLY the VIAIntVect (+0x80) into the FORGE record (0x68ff4f00) -- the record
	 * HardwareInit reads via [$68ffefd0]. This EXACTLY matches the s385-validated poke
	 * (NS_SEED_MEM forge 0x68ff4f80=0x00190002), which held program_max=8 while unmasking
	 * src 0x19.
	 *
	 * Deliberately NOT the live IRP: HardwareInit's src-selection reads the FORGE VIAIntVect,
	 * not the NK's live in-use record; writing the live record regressed the boot
	 * (program_max 8->3, MEASURED 2026-07-18).
	 *
	 * Deliberately NOT +0x78 (SCC pair): the guest record's +0x78 = 0x08000800 is a SKIP
	 * sentinel (high half-word 0x0800), which makes HardwareInit SKIP the SCC-A source slot it
	 * would otherwise process. s385 left forge +0x78 = 0 and kept program_max=8; writing the
	 * skip sentinel suppresses HardwareInit's src-0 unmasks (PIC-TRACE off=0x10000 x3 vanish)
	 * and regresses program_max 8->3 (MEASURED 2026-07-18). Only +0x80 is s385-validated;
	 * propagating +0x78 is beyond the validated set and is NOT done. */
	(void)sdr1;
	WriteMacInt32(forge_rec + 0x80, gv_viaintvect);              /* VIAIntVect (OpenPIC src 0x19) */

	done = true;
	fprintf(stderr, "[VIAINTVECT-PUB] published the GUEST's VIAIntVect %08x (+0x80) -> "
	        "forge %08x (at: %s) [Fix1/#290; HardwareInit now unmasks OpenPIC src 0x19]\n",
	        gv_viaintvect, forge_rec, why);
	return true;
}


#include "ns_nested_stuck.h"            /* NS_NESTED_STUCK_MS */
/* ---- NS_NESTED_STUCK_MS (#2067): stuck nested-execute watchdog (observation only) ----
 * Decision: ns_nested_stuck.h (pure, unit-tested by test_ns_nested_stuck).
 * WHY: DEFER_DEPTH holds every DEC/EXT while execute() is nested, so a nested
 * Execute68k that never reaches its EXEC_RETURN sentinel freezes the guest with
 * no error line (#1858: ExtFS PBSetCatInfo -> Execute68k(fsDetermineVol) after
 * the guest trashed its own 68k vectors).  Armed, this names that state instead
 * of leaving a downstream [CUDA-STALL] as the only trace.  In plain terms: when
 * the Mac's clock stops because a helper call never came back, say so.
 * LIMITS: it never delivers, clears or re-arms anything; it reads the level
 * records below plus four guest low-memory words, only when armed.  The level
 * records are written by powerpc_cpu::execute() only while armed; a level entered
 * before arming has serial 0 and is ignored, not aged from zero. */
uint32_t ns_nested_stuck_ms = 0;          /* read by powerpc_cpu::execute() */
static const int NS_NSTUCK_LEVELS = 8;    /* depths 2..7 recorded; deeper levels are counted only */
struct NsNestedLevelRec {
	uint64_t serial;       /* nonzero once written */
	uint64_t start_ns;     /* host monotonic at entry */
	uint32 caller_pc;      /* pc() of the enclosing level at the moment of nesting */
	uint32 entry_pc;       /* PPC entry of the nested execute() */
	uint32 entry_r24;      /* r24 at entry: 68k PC (+2 past the opcode) for an Execute68k frame */
	uint32 ticks;          /* guest Ticks [$16A] at entry, depth 2 only */
};
static NsNestedLevelRec g_nstuck_level[NS_NSTUCK_LEVELS];
static uint64_t g_nstuck_serial = 0;
static uint64_t g_nstuck_entries = 0;     /* witness: the execute() hook ran */
static uint64_t g_nstuck_polls = 0;       /* witness: DEFER_DEPTH polls seen while armed */
static bool g_nstuck_cap_logged = false;
static NsNestedStuckState g_nstuck_state = { 0, 0, 0 };

static uint64_t ns_nstuck_now_ns()
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
}

static void ns_nested_stuck_summary()
{
	fprintf(stderr, "[NESTED-STUCK] SUMMARY threshold_ms=%u nested_entries=%llu "
	        "deferred_depth_polls=%llu max_nested_ms_at_pending_poll=%llu fired=%u "
	        "(entries/polls are the liveness witnesses; polls=0 means the detector "
	        "was never consulted, NOT that no nested call stalled)\n",
	        ns_nested_stuck_ms, (unsigned long long)g_nstuck_entries,
	        (unsigned long long)g_nstuck_polls,
	        (unsigned long long)g_nstuck_state.max_elapsed_ms, g_nstuck_state.fired);
}

/* Resolve once at static-init time so execute()'s hook costs one load of a
 * zero word when unarmed.  The environment is complete before main(). */
static struct NsNestedStuckArm {
	NsNestedStuckArm()
	{
		ns_nested_stuck_ms = NsNestedStuckParseMs(getenv("NS_NESTED_STUCK_MS"));
		if (ns_nested_stuck_ms) {
			fprintf(stderr, "[NESTED-STUCK] ARMED threshold_ms=%u cap=%u (observation "
			        "only: interrupt delivery at depth>1 stays deferred)\n",
			        ns_nested_stuck_ms, NS_NESTED_STUCK_CAP);
			atexit(ns_nested_stuck_summary);
		}
	}
} s_ns_nested_stuck_arm;

/* Called by powerpc_cpu::execute() before it overwrites pc(), only while armed
 * and only for a nested level (new_depth >= 2). */
void ns_nested_stuck_enter(int new_depth, uint32 caller_pc, uint32 entry_pc, uint32 r24)
{
	g_nstuck_entries++;
	if (new_depth < 2 || new_depth >= NS_NSTUCK_LEVELS)
		return;
	NsNestedLevelRec &L = g_nstuck_level[new_depth];
	L.serial = ++g_nstuck_serial;
	L.start_ns = ns_nstuck_now_ns();
	L.caller_pc = caller_pc;
	L.entry_pc = entry_pc;
	L.entry_r24 = r24;
	L.ticks = new_depth == 2 ? ReadMacInt32(0x16a) : 0;
}

/* At a DEFER_DEPTH poll: decide, and print the one-shot receipt. */
/* ext_pending is the same combined PIC|host value the decision used; host_pending
 * says whether the host-input latch contributed to it. */
static void ns_nested_stuck_poll(int depth, uint32 cur_pc, uint32 cur_r24, uint32 msr,
                                 int dec_pending, int ext_pending, int host_pending)
{
	g_nstuck_polls++;
	const NsNestedLevelRec &L2 = g_nstuck_level[2];
	uint64_t elapsed_ms = 0;
	const NsNestedStuckVerdict v = NsNestedStuckCheck(&g_nstuck_state, ns_nested_stuck_ms,
		depth, dec_pending | ext_pending, L2.serial, L2.start_ns,
		ns_nstuck_now_ns(), &elapsed_ms);
	if (v == NS_NSTUCK_CAPPED && !g_nstuck_cap_logged) {
		g_nstuck_cap_logged = true;
		fprintf(stderr, "[NESTED-STUCK] cap %u reached; further episodes counted in SUMMARY only\n",
		        NS_NESTED_STUCK_CAP);
	}
	if (v != NS_NSTUCK_FIRE)
		return;
	fprintf(stderr, "[NESTED-STUCK] #%u depth=%d elapsed_ms=%llu threshold_ms=%u "
	        "pending dec=%d ext=%d (host=%d) deferred_depth_total=%llu "
	        "ticks=%08x ticks_at_nest=%08x pc=%08x r24=%08x msr=%08x run_mode=%08x "
	        "vec28=%08x vec2c=%08x (#1858: delivery deferred while nested; observation only)\n",
	        g_nstuck_state.fired, depth, (unsigned long long)elapsed_ms, ns_nested_stuck_ms,
	        dec_pending, ext_pending, host_pending, (unsigned long long)exc_stat_deferred_depth,
	        ReadMacInt32(0x16a), L2.ticks, cur_pc, cur_r24, msr,
	        ReadMacInt32(XLM_RUN_MODE), ReadMacInt32(0x28), ReadMacInt32(0x2c));
	const uint64_t now = ns_nstuck_now_ns();
	for (int d = 2; d <= depth && d < NS_NSTUCK_LEVELS; d++) {
		const NsNestedLevelRec &L = g_nstuck_level[d];
		if (!L.serial) {
			fprintf(stderr, "[NESTED-STUCK]   L%d unrecorded (entered before arming)\n", d);
			continue;
		}
		fprintf(stderr, "[NESTED-STUCK]   L%d caller_pc=%08x entry_pc=%08x r24_at_entry=%08x "
		        "age_ms=%llu\n", d, L.caller_pc, L.entry_pc, L.entry_r24,
		        (unsigned long long)(now > L.start_ns ? (now - L.start_ns) / 1000000u : 0u));
	}
	if (depth >= NS_NSTUCK_LEVELS)
		fprintf(stderr, "[NESTED-STUCK]   levels >= %d not recorded\n", NS_NSTUCK_LEVELS);
}

static uint64_t g_nk_dec_sentinel_reports = 0;
// The resolved DEC seam gives the NK its low-memory alias, hardware-info
// record and VIA data before dispatch. Keep these guest-memory effects outside
// register commit so an uninstalled vector can defer without publishing them.
static void publish_before_dec_delivery(uint32 sdr1)
{
	ns_m18_lowmem_alias();                       /* #290: NK low-memory window */
	ns_m18_hwinfo_publish("DEC seam", sdr1);      /* #290: waits for producer and NK IRP */
	ns_m18_viaintvect_publish("DEC seam", sdr1);  /* Fix1: optional +0x78/+0x80 */
}

bool sheepshaver_cpu::deliver_pending_dec_exception()
{
	// Wave-2 W2-0: the gate COMPOSITION lives in exc_core (ExcDeliveryDecision,
	// pure, law-tested by test_exc_chain). Gate order pending -> depth -> EE ->
	// native is CONTRACT (the exc= tuple counts per-gate). This caller keeps the
	// stateful obligations (header doc-comment): sample guest memory, increment
	// exactly the counter matching the decision, leave the latch SET on any
	// deferral, clear it EXACTLY ONCE on DELIVER.
	//
	// Two-phase run-mode sampling (the sanctioned lazy idiom): [XLM_RUN_MODE]
	// (0x2810) is guest lowmem — unmapped on the NS_TEST harness path — and the
	// pre-extraction code only read it after the pending/depth/EE gates passed.
	// Pass 0 first; only a provisional DELIVER pays the guest read and re-asks.
	// Decision-identical to a single sampled call (the first three gates never
	// consult the word).
	//
	// The native fence itself (M6a rung-2 W2, plan rev 3.1 item 3): defer while
	// a MixedMode NATIVE EXCURSION is in flight — [XLM_RUN_MODE] is maintained
	// 1-forward/0-backward by the NK on exactly the FE01/FE02 switch pair
	// (MODE_NATIVE=1 during PPC-native windows, MODE_68K=0 while the 68k world
	// runs). Under the W2 [KDP+0x65c] world-flip discipline the word holds the
	// MMCB during a native window; the KDP register-save shim below saves
	// r7-r13 through r6=[KDP+0x65c] — a DEC delivered mid-excursion would save
	// into the MMCB whose slots the NK switch-back save is about to rewrite.
	// Latch stays set; EE-edge re-raises + the block-boundary poll pick it up
	// once [0x2810] returns to 0. Newworld-gated by construction.
	// Wave-2 W2-3: SECOND pending source — the OpenPIC output (level-held,
	// rev 2 C1). The gates are evaluated ONCE on the combined pending (per-poll
	// deferral counts keep their pre-W2-3 tuple semantics; with the PIC gated
	// off ext_pending is constant 0 and this is byte-identical to the DEC-only
	// hook). Source selection happens after DELIVER.
	// M7 Task A (Q-I4(c)/A5): the host once-per-edge latch OR-composes with the
	// PIC level AT THE POLL — neither source writes the other's word.
	const int dec_pending = VirtClockDECPending(&g_virt_clock) ? 1 : 0;
	const newsheep::HostExtInputReceipt host_input =
		exc_host_irq_input.acquire_pending();
	const bool pic_pending = SheepExcExtPending() != 0;   /* #3258 consume split */
	const int ext_pending = (pic_pending ? 1 : 0) | host_input.valid();
	const int pending = dec_pending | ext_pending;
	// M7 Task A (Task 0 Q-I6 verdict (ii)): the DEFER_NATIVE fence is NARROWED
	// route-aware — the run_mode defer is SKIPPED when the delivery would route
	// to a PUBLISHED handler, KEPT for the legacy KDP-shim DEC route.
	//   - The fence's original rationale (exc_core.cpp:70-73) is the legacy KDP
	//     register-save shim: it writes guest memory (the ECB save slots below)
	//     that a mid-native-excursion NK switch-back is about to rewrite. The
	//     published routes use the 2-SPR shim ONLY (SPRG1:=r1, SPRG2:=LR — two
	//     SPR writes, no guest memory), and the NK bodies do their own complete
	//     save/restore (shared prologue 0x313d40 r0,r7-r13; the EXT fallback's
	//     bl 0x3238d4/0x323944 pair is offset-matched to its r20-r31 clobber
	//     set — re-verified [STATIC], Task 0 Q-I6 row). restart PC = JIT block
	//     start is a clean boundary either way.
	//   - Kept fence + the parked frontier ([0x2810]=1 indefinitely) would make
	//     every published-route delivery undeliverable by design (kicks re-poll
	//     but never deliver) — Task A's acceptance would be unfalsifiable.
	// Route resolution mirrors the source selection below: DEC-before-EXT, so
	// dec_pending decides the route. Gated-off boots are decision-identical:
	// ext_pending==0 without a configured EXT source, and the DEC route is
	// published only under NS_NW_DEC_PUBLISHED (newworld default ON since the
	// M7 Task C cluster flip; opt-out =0 restores the legacy KDP route).
	const bool route_published = dec_pending
	                ? exc_dec_published_enabled()
	                : (g_exc_entry_table.external_entry != 0);
	int delivery_depth = current_execute_depth();
	/* A synchronous native ATI mode set waits for real device/timer work
	 * while the host-only nesting fence would otherwise hold that work.
	 * Published NK handlers use their own complete save/restore, unlike the
	 * legacy shim. Admit only depth 2 inside the catalogue-validated ATI Set call
	 * (or its separately validated End scope);
	 * retain the real pending source, EE check and normal published delivery.
	 * Success here would not establish safety for arbitrary nested callbacks. */
	if (pending && route_published && delivery_depth == 2 &&
	    VideoNativeDMNestedInterrupts()) {
		static bool reported = false;
		if (!reported && (!ns_dm_end_call_active || ns_dm_end_irq_active)) {
			fprintf(stderr, "[ATI-DM-NESTED-IRQ] native DM admission stage=%s depth=2 published=1 dec=%d ext=%d pc=%08x msr=%08x\n",
			        ns_dm_end_call_active?"end":"set",dec_pending, ext_pending, (unsigned)pc(), (unsigned)msr_reg());
			fflush(stderr);
			reported = true;
		}
		delivery_depth = 1;
	}
	ExcDecision decision = ExcDeliveryDecision(pending, delivery_depth,
	                                           msr_reg(), 0);
	if (decision == EXC_DECIDE_DELIVER && !route_published)
		decision = ExcDeliveryDecision(pending, current_execute_depth(),
		                               msr_reg(), ReadMacInt32(XLM_RUN_MODE));
    if(ns_dm_end_irq_active)
     VideoNativeDMEndIRQPoll(current_execute_depth(),pc(),msr_reg(),route_published,
       dec_pending,ext_pending,decision==EXC_DECIDE_DEFER_DEPTH);
	switch (decision) {
	case EXC_DECIDE_NONE:
		exc_native_rearm_used = 0;	// M7 item 2: non-native decision resets the re-arm budget
		return false;
	case EXC_DECIDE_DEFER_DEPTH:
		exc_stat_deferred_depth++;
		exc_native_rearm_used = 0;
		if (__builtin_expect(ns_nested_stuck_ms != 0, 0))
			ns_nested_stuck_poll(current_execute_depth(), pc(), gpr(24), msr_reg(),
			                     dec_pending, ext_pending, host_input.valid());
		return false;
	case EXC_DECIDE_DEFER_EE:
		exc_stat_deferred_ee++;
		exc_native_rearm_used = 0;
		return false;
	case EXC_DECIDE_DEFER_NATIVE:
		exc_stat_deferred_native++;
		/* M7 item 2 / W2-4 item 1b — the post-DEFER_NATIVE wake-up edge
		 * (INTERRUPT-INJECTION-RECON.md Q4, option (c)): a native-window
		 * deferral consumed the HANDLE spcflag, and between windows EE in the
		 * 68k world is 0, so no EE-edge ever re-raises — the latched DEC slept
		 * through every subsequent native->68k window (97 deferrals,
		 * delivered_dec=0, D-7 acceptance boot). Re-arm the poll: check_spcflags
		 * re-asks at every subsequent block boundary until the window exits.
		 * For a TRANSIENT window (the recon's 151 balanced set/clear pairs,
		 * ~10^2-10^3 records) the first run_mode==0 boundary delivers.
		 *
		 * RE-PIN (2026-06-12, recon addendum "wake-up edge re-pin"): the recon's
		 * "self-terminating, bounded by window length" claim is FALSIFIED at the
		 * post-P-M5-fix frontier — the riser-on boot now PARKS inside a native
		 * window that never exits (deferred_native == executed blocks == 5.3e9
		 * over 50s, ~107M re-polls/s, frontier regressed). Unbounded re-arm is
		 * therefore capped per pending episode: budget EXC_NATIVE_REARM_CAP
		 * (>> window length, so transient-window delivery is unaffected); the
		 * budget resets whenever the decision leaves the native regime (DELIVER /
		 * NONE / DEFER_EE / DEFER_DEPTH). Cap exhaustion leaves the latch SET and
		 * stops re-arming (one stderr line) — the pre-fix kick-driven behavior:
		 * any later TriggerInterrupt/EE-edge re-raise polls again (single-shot,
		 * the budget stays spent until the regime changes).
		 * Tuple-semantics note: deferred_native now counts every re-poll inside
		 * a window (the honest re-poll cost meter), not one count per window.
		 * Newworld-gated by construction (sole caller is check_spcflags'
		 * MachineProfileIsNewWorld() branch). The consumption-side guard in
		 * check_spcflags keeps the re-armed flag from re-entering the legacy
		 * HandleInterrupt fall-through per block boundary. */
		if (exc_native_rearm_used < EXC_NATIVE_REARM_CAP) {
			exc_native_rearm_used++;
			spcflags().set(SPCFLAG_CPU_HANDLE_INTERRUPT);
		}
		else if (exc_native_rearm_used == EXC_NATIVE_REARM_CAP) {
			exc_native_rearm_used++;	/* log once per episode */
			fprintf(stderr, "[EXC] DEFER_NATIVE re-arm budget exhausted (%u) — "
			        "parked native window; latch stays set, polling returns to "
			        "kick-driven\n", EXC_NATIVE_REARM_CAP);
		}
		return false;
	case EXC_DECIDE_DELIVER:
		exc_native_rearm_used = 0;	// M7 item 2: delivery resets the re-arm budget
		break;
	}

	/* Foreign supervisor realm (guest_vec_route.h): DEC enters physical 0x900 and EXT
	 * physical 0x500, the foreign system's own stubs, with the architectural frame only.
	 * Ahead of every NanoKernel step below: the SPRG3/KDP vector resolution, the KDP
	 * register-save shim, the EXT-vector publication, the IPL mirror and the late
	 * reconciliation all read or write kernel data that is not this context's. Source
	 * order (DEC before EXT) and the latch/level contract are the ones below. */
	if (guest_vector_foreign()) {
		ExcEntryTable none = {};
		const uint32 restart = pc();
		if (dec_pending) {
			guest_vector_enter(ns_guest_vec::kDec,
			                   ExcEnter(restart, msr_reg(), EXC_DECREMENTER, &none), "dec");
			VirtClockClearDECPending(&g_virt_clock);
			exc_stat_delivered_dec++;
		} else {
			guest_vector_enter(ns_guest_vec::kExt,
			                   ExcEnter(restart, msr_reg(), EXC_EXTERNAL, &none), "ext");
			exc_stat_delivered_ext++;
			// LEVEL-HELD PIC source stays set (the guest retires it); the host edge
			// latch is consumed by this delivery, as on the kernel path.
			exc_host_irq_consume(host_input, pic_pending);
		}
		return true;
	}

	// --- Source selection: DEC before EXT (M3b rev 2 m11/C1, justified
	// locally as required): OEA ranks External ABOVE Decrementer, but our DEC
	// latch is ONE-SHOT-clear-on-delivery while PIC pending is LEVEL-HELD —
	// an EXT line safely waits one poll (it stays asserted until the guest
	// retires it), whereas inverting the order would let a stuck-asserted EXT
	// line starve the one-shot DEC forever. The U13 starvation tripwire below
	// bounds the residual risk in the chosen order. ---
	if (!dec_pending) {
		// EXT-only delivery (the DEC path below is the pre-W2-3 body, unchanged).
		const uint32 restart_pc_ext = pc();
		ExcTransition te = ExcEnter(restart_pc_ext, msr_reg(), EXC_EXTERNAL,
		                            &g_exc_entry_table);
		if (te.pc == EXC_PC_UNRESOLVED) {
			fprintf(stderr, "[EXC] FATAL: EXT delivery with unresolved entry "
			        "(restart=%08x msr=%08x) - check NS_EXC_ENTRY\n",
			        restart_pc_ext, msr_reg());
			abort();
		}
		// LEVEL-HELD (rev 2 C1, BINDING): do NOT clear the PIC pending — the
		// guest's handler retires it (IACK/EOI/mask -> output deassert edge).
		// At today's frontier that handler is the [KDP+0x5b0] fallback
		// (0x50325f00, registered-handler table NOT installed — W2L-1);
		// observe what it does, record honestly.
		//
		// M16 (2026-06-14) pinned WHY it dead-ends, live, at the EXT body
		// 0x50314880 (SPRG0 = KDP = 0x68ffe000):
		//   r9 = *(KDP-0x338) = 0x68ffc1c0   ; the "CGRP" interrupt-group desc
		//                                    ; (+0x04 == 'CGRP', +0x00 == 0x00010001)
		//   r9 = [r9+0x20]   = 1             ; 0x50314894 cmpwi r9,2 ; blt 0x50314660
		//                                    ; 1 < 2 -> early-return -> EXT UNSERVICED
		// Forging that gate field ([0x68ffc1e0] >= 2) is SAFE but INERT: the
		// service routine 0x503148e0 self-guards on the CGRP handler table,
		// which is entirely empty here -- [r22+0x38]=0 (guard) -> beqlr, and
		// [r22+0x44]=0 (entry count) -> bgelr. So passing the gate just reaches
		// a clean return, not a dispatch to the 68k L1 handler 0x5000ec50. To
		// actually route, the CGRP handler table (guard/base/count + descriptor
		// entries) must be populated -- the work IM init never does. Full RE +
		// verdict: docs/archive/2026-06/planning/M16-FINDINGS-oracle-forge.md (Q5/Q6).
		// NOTE: NS_PROBE_PC DID fire at the vector-entry PC 0x50314880 in M16
		// (the M15 "vector dispatch bypasses the block-entry hook" caveat did
		// not bite); the block is genuinely JIT-entered. Re-verify per use.
		//
		// The 2-SPR shim (Q-W2 verdict, EE-CHAIN-RECON §W2S-2; the sc/program
		// precedent): the EXT body 0x50314880 opens with the SHARED save
		// prologue 0x313d40, which consumes exactly SPRG1 := caller r1 and
		// SPRG2 := caller LR. Everything else it reads is NK-maintained staged
		// state. The DEC KDP save shim does NOT transfer (same verdict as sc
		// Q-S2) — deliberately absent here. Unconditional like the sc/program
		// shims (no NS_EXC_BARE gate: two register writes, no guest memory).
		// NS_EXC_RING: this branch publishes SRR0/SRR1/MSR itself rather than through
		// apply_exception_entry, so it records here, before any write (observation only).
		NS_EXC_RING_DIRECT(*static_cast<const powerpc_registers *>(regs_for_jit()),
		                   ExcEntryPlan(te), 0x500u, "ext_static");
		sprg_reg(1) = gpr(1);
		sprg_reg(2) = lr();
		// SRR1.EE=1 mandatory (the NK EXT body's punch-through guard PANICS on
		// EE=0): structurally guaranteed — the EE gate above admits only EE=1
		// MSRs and ExcEnter keeps the low 16 bits (test_exc_chain pins it).
		srr0_reg() = te.srr0;
		srr1_reg() = te.srr1;
		set_msr_architectural(te.msr);
		pc()       = te.pc;
		exc_stat_delivered_ext++;
		excc_note(EXCC_EXT, 0);
        if(ns_dm_end_irq_active) VideoNativeDMEndIRQDelivered(2,current_execute_depth(),te.srr0,te.pc,te.srr1);
		// M7 Task A: CONSUME the host once-per-edge latch — this delivery
		// services its assert edge; re-armed only by the next edge. The PIC
		// level (C1, level-held) is deliberately NOT cleared here. If both
		// sources were pending, this one delivery services the latch's edge
		// and the still-held PIC level re-delivers on its own.
		exc_host_irq_consume(host_input, pic_pending);
		// Re-delivery runaway guard (rev 2 C1): EXT is level-held, so each
		// handler round-trip that fails to retire the line re-delivers on the
		// next EE rise. N deliveries with no intervening deassert edge = the
		// guest is not retiring the source — loud once per assert episode.
		if (++exc_ext_delivs_this_assert == EXC_EXT_RUNAWAY_N)
			fprintf(stderr, "[EXC] TRIPWIRE: EXT re-delivery runaway - %u "
			        "deliveries with no PIC retirement (IACK/EOI/mask); the "
			        "guest handler is not servicing the line\n",
			        (unsigned)EXC_EXT_RUNAWAY_N);
		exc_dec_delivs_while_ext = 0;   // EXT got through: starvation reset
		ns_m18_irq_trace("INJECT-EXT", te.srr0, (uint32_t)exc_stat_delivered_ext); // S37 Instr B (v)
		PK_KT_FROM_CPU("EXT", (uint32)exc_stat_delivered_ext, te.srr0);   /* #2847 item 6 */
		if (exc_stat_delivered_ext - exc_logbase_delivered_ext <= exc_log_window())
			fprintf(stderr, "[EXC] EXT delivered #%llu: restart=%08x srr1=%08x "
			        "msr=%08x -> entry=%08x\n",
			        (unsigned long long)exc_stat_delivered_ext, te.srr0, te.srr1,
			        te.msr, te.pc);
		return true;
	}

	const uint32 restart_pc = pc();
	// Snapshot before accepted DEC publications; never reconstruct the interrupted bank later.
	if (wp4_dec_frame::enabled.load()) wp4_dec_frame::begin(static_cast<const powerpc_registers *>(regs_for_jit()));

	/* NS_M18 S3 (reviewer MSG-40, the A1 pattern on the DEC vector): the NK
	 * self-publishes its DEC (0x900) handler at the LIVE KDP+0x384
	 * (=0x00f13200 loaded-NK, watchpoint-confirmed), NOT the stale ROM hardcode
	 * 0x50313200 (NW_INTERRUPT_PUBLISHED_DEFAULT, whose [PROBE✓] was at the FORGE
	 * base 0x68ffe384). Resolve the live vector at DELIVERY (post-publish) and
	 * re-point a LOCAL table copy — the global g_exc_entry_table stays the
	 * gate-off fallback. Non-zero guard: if the live slot is 0 (NK not yet
	 * published — not expected at the scheduler-loop frontier), DEFER (latch
	 * stays set), never deliver to the stale ROM constant (Stop-rule #6).
	 * Gated newworld+NK-supervisor; paravirtual keeps the static table.
	 *
	 * PERF (future reassessment): the live vector is re-resolved (one KDP-word
	 * guest read) on EVERY DEC delivery. Deliberate for now: the read is a single
	 * word on the interrupt slow path. EXT also resolves on every delivery because
	 * its target must follow the current SPRG3-selected System/Alternate table. */
	ExcEntryTable dec_tbl = g_exc_entry_table;
	const ExcEntryTable *dec_tbl_p = &g_exc_entry_table;
	if (NkSupervisorEnabled()) {
		/* The physical 0x900 stub loads [SPRG3+0x24], not an unconditional
		 * [System KDP+0x384]. Most of the time those are the same address. They
		 * deliberately differ inside kcPowerDispatch: VecBaseIdle points reset,
		 * EXT, and DEC at IntReturnToFullOn. Bypassing that table made a DEC wake
		 * enter the System scheduler while r31 temporarily held the saved SPRG3;
		 * the full-context save then persisted that pointer into the idle task's
		 * r31 slot and its countdown burned hundreds of millions of dispatches. */
		const uint32 dec_vec_base = sprg_reg(3);
		uint32 live_dec = ExcResolveNkVector(dec_vec_base,
		                                     NK_VECTOR_DEC_SLOT_OFFSET,
		                                     ns_nk_phys_read32, NULL);
		if (wp4_dec_frame::active.load()) wp4_dec_frame::core().resolved(dec_vec_base, live_dec);
		if (live_dec == 0) {
			if (g_nk_dec_sentinel_reports++ < 6)
				fprintf(stderr, "[EXC-NK] DEC-injection STOP: current SPRG3=%08x "
				        "+0x%x unresolved — deferring, latch stays set\n",
				        dec_vec_base, (unsigned)NK_VECTOR_DEC_SLOT_OFFSET);
			/* Do NOT set SPCFLAG_CPU_HANDLE_INTERRUPT or SPCFLAG_CPU_TRIGGER_INTERRUPT:
			 * the AArch64 JIT polls PPCR_SPCFLAGS_POLL_MASK (0x8000000F) at block entry
			 * before executing any guest instruction, so re-arming either flag while
			 * EE=1 and SPRG3/slot is unresolved livelocks with zero forward progress.
			 * Leaving VirtClockDECPending set preserves the latch for retry on the next
			 * EE 0->1 edge, nested return, mtdec, or timer kick (matching EXT). */
			return false;
		}
		/* Late-reconciliation seam (nk_kdp_identity.h): every DEC delivery checks,
		 * in O(1) when no foreign SDR1 is active, whether SPRG0 has followed an
		 * Init.s-order kernel install that was first classified foreign. Apply
		 * before publication or IPL mirroring can write through the old EDP. */
		{
			NsNkKdpIdentity &nk_id = ns_nk_kdp_identity_state();
			if (ns_nk_identity_reconcile(nk_id, sdr1_reg(), sprg_reg(0), (uint32_t)RAMBase,
			                             (uint32_t)RAMSize) &&
			    ns_nk_identity_receipt(stderr, nk_id, NS_NK_SDR1_RELOCATED_LATE, pc(),
			                           sdr1_reg(), sdr1_reg(), sprg_reg(0), (uint32_t)RAMSize,
			                           ns_nk_live_kdp_base(sdr1_reg())))
				fflush(stderr);
			ns_nk_identity_apply_late_relocation();   /* this seam or an ISI/DSI seam */
		}
		dec_tbl.interrupt_entry = live_dec;
		dec_tbl_p = &dec_tbl;
		/* #756: the first-three delivery log above is exhausted during boot setup,
		 * before the scheduler selects its idle vector table.  This default-off
		 * observer reports only resolved-entry transitions, bounded to keep a cycling
		 * guest from flooding stderr.  The pair is resolved from the guest's current
		 * SPRG3 table; no vector, latch, register, or delivery decision is changed. */
		static const bool s_dec_route_trace = MachineEnvFlag("NS_NW_DEC_ROUTE_TRACE");
		static uint32 s_dec_route_last_entry = 0xffffffffu;
		static uint32 s_dec_route_reports = 0;
		if (s_dec_route_trace && s_dec_route_reports < 256 &&
		    live_dec != s_dec_route_last_entry) {
			fprintf(stderr, "[DEC-ROUTE] transition #%u delivery=%llu restart=%08x "
			        "SPRG3=%08x entry=%08x\n",
			        ++s_dec_route_reports,
			        (unsigned long long)(exc_stat_delivered_dec + 1), restart_pc,
			        dec_vec_base, live_dec);
			s_dec_route_last_entry = live_dec;
		}
		if (exc_stat_delivered_dec < 3)
			fprintf(stderr, "[EXC-NK] DEC vector resolved from current SPRG3=%08x "
			        "+0x%x = %08x\n", dec_vec_base,
			        (unsigned)NK_VECTOR_DEC_SLOT_OFFSET, live_dec);

		/* #284: publish "the NK's EXT vector is LIVE" from the one seam that
		 * demonstrably works.
		 *
		 * THE BUG THIS SERVES (all MEASURED): every EXT delivery attempt happens
		 * with sdr1==0 -- i.e. BEFORE the NK sets SDR1 -- so ns_nk_live_kdp_base()
		 * falls back to the FORGE base 0x68ffe000, whose whole vector table is
		 * zeros. The resolver correctly calls that "uninstalled" and STOPs. The NK
		 * later publishes the real EXT vector at the LIVE KDP (measured:
		 * [0x1fdfe374] = 0x00f14880, the relocated 0x50314880) -- and nobody ever
		 * looks again, because the once-per-edge host latch only re-arms via
		 * ClearInterruptFlag(), which only OP_IRQ calls, which only runs if the EXT
		 * was delivered. A self-sustaining deadlock, entirely ours:
		 *
		 *   EXT edge fires EARLY (sdr1=0) -> forge KDP -> zeros -> STOP
		 *     -> edge consumed, InterruptFlags never cleared
		 *       -> latch never re-arms -> NO further EXT edge, ever
		 *         -> the vector is never re-resolved, though the NK published it.
		 *
		 * DEC never hits this because DEC DEFERS on an unresolved vector (above:
		 * "latch stays set" + re-poll) and retries until the NK publishes. EXT gives
		 * up. That asymmetry is the whole bug.
		 *
		 * Rather than reorder the delicate injection path, we gate the 60Hz DRIVE:
		 * don't ring the doorbell before the house is built. This flag is the real
		 * machine condition "the NK's external-interrupt path is live" -- not a
		 * forged value; it is READ from the NK's own published table. */
		publish_before_dec_delivery(sdr1_reg());

		/* #284 NS_M18_IPL_MIRROR (default-OFF) -- THE FAITHFUL +0x70 CELL-COHERENCE BRIDGE.
		 *
		 * ★ RECLASSIFIED 2026-07-16: this is NOT a poke. It is the structurally correct
		 * faithful fix for the EmulatorData IPL tick split, given OUR arena-relocated
		 * architecture. The earlier "DIAGNOSTIC, MUST NEVER LAND" verdict was WRONG and
		 * is retracted. Reasoning below.
		 *
		 * THE ARCHITECTURE (why there legitimately are two EmulatorData pages):
		 * We run the 68k DR emulator RELOCATED into the arena (its code+CB live at
		 * 0x6806xxxx); the NanoKernel is NOT relocated. So the FORGE EDP page (logical
		 * 0x68fff000, where InitEmulator built blue's control block, r31-based) and the
		 * LIVE EDP page (physical live_kdp+0x1000, e.g. 0x1fdff000, where the NK reads/
		 * writes) legitimately hold DIFFERENT address-bearing CB fields at the SAME
		 * offsets. MEASURED (control log lines 164/165/175, gate OFF):
		 *   [ECB-REPUB] forge->live verbatim copy: FaultSrcPC=0x6806e8b0 (emulator ARENA
		 *               entry, r3=arena EDP 0x68fff000).
		 *   [HEAVY-68K] launch-CB propagate: live FaultSrcPC 0x6806e8b0 -> 0x6806e964
		 *               (the producer CONTINUATION, so RFE resumes the loop-break).
		 * The arena-relocation machinery DELIBERATELY diverges the live CB (+0x100..+0x200)
		 * from the forge CB. The two pages are NOT meant to be byte-identical -- that
		 * divergence is LOAD-BEARING for EXT delivery.
		 *
		 * WHY A PAGE-GRANULAR ALIAS IS A MEASURED NO-GO (do not resurrect it):
		 * A whole-page mach_vm_remap alias (NS_M18_EDP_ALIAS post-launch, or
		 * NS_M18_EDP_PAGEMAP at the correct pre-launch mtsdr1 seam) forces forge==live at
		 * ALL offsets, collapsing the deliberate FaultSrcPC divergence -> EXT delivery
		 * BREAKS. MEASURED 2026-07-16 (HEAVY #52+DTBASE+EXT):
		 *     control (gate OFF, two pages)      : delivered_ext=15
		 *     whole-page alias (EDP_PAGEMAP)     : delivered_ext=0, SIGTRAP, NO hwm
		 *     THIS gate (surgical +0x70)         : delivered_ext=2483, [PROGRESS hwm=2863]
		 * A page-granular MMU-style alias CANNOT express "share ONE halfword, keep the
		 * rest divergent." See ns_m18_edp_pagemap_alias() below for the full NO-GO record.
		 *
		 * WHY +0x70 CELL COHERENCE IS THE CORRECT FAITHFUL MECHANISM:
		 * The ONLY cell that must cohere between the two pages is the IPL handoff halfword
		 * at EDP+0x70. It carries ADDRESS-INDEPENDENT signal data (a level, not a pointer),
		 * so sharing it does NOT collapse any address-bearing divergence:
		 *   - the NK posts (level|0x8000) at the LIVE ECB (0x1fdff070). MEASURED; the QEMU
		 *     oracle confirms a real NK posts to the same place.
		 *   - the 68k emulator reads the level as a BYTE at its FORGE EDP+0x71
		 *     (0x68fff071), because that is where its r31 points.
		 * This mirrors JUST that halfword, both ways, leaving both control blocks (and
		 * their deliberate divergence) intact:
		 *   live -> forge : deliver the NK's post to where the emulator reads it
		 *   forge -> live : transport a guest change to the forge cell back to the NK.
		 *                   Classic OP_IRQ can clear it; current OP_IRQ_NW explicitly
		 *                   does not. NewWorld suppresses the classic VIA patches, but
		 *                   that does not exclude an application-side reverse producer.
		 * Polled at the DEC seam (runs constantly). Every byte it writes was PRODUCED BY
		 * THE GUEST (the NK's own post; OP_IRQ's own retirement) -- it forges no value, it
		 * only bridges the one signal cell across the two pages our arena relocation split.
		 * On a machine that did NOT relocate the emulator the two views would already be
		 * one page and this bridge would be a no-op; because WE relocated it, the bridge is
		 * the faithful stand-in for the coherence the un-relocated layout would have had.
		 *
		 * MEASURED END-TO-END (with the mirror on): the emulator finally SEES level=1, the
		 * EXT-induced SIGSEGV count goes 15 -> 0 as delivery succeeds, delivered_ext rises
		 * to 2483, and [PROGRESS hwm] reaches 2863 -- vs the two-page control's ~280 log
		 * lines with no hwm. The chain runs end to end:
		 *     NK stores 0x8001 -> DR byte load at EDP+0x71 sees 1 -> level-1 vector
		 *     -> 0x5000ed08 -> OP_IRQ -> both views read 0 (retired).
		 *
		 * NOTE ON THE OLD "starved builder" re-test premise: the #284/PR#285 hypothesis
		 * that ConfigInfo starvation would DISSOLVE the split was NOT borne out -- the
		 * split is a direct consequence of arena relocation (address-bearing CB fields),
		 * independent of OF-tree provisioning, and the EDP_PAGEMAP NO-GO proves the two
		 * pages must stay divergent. The faithful fix is this cell bridge, not a full
		 * one-page model (which would require running the emulator UN-relocated -- an
		 * S1/S2 arena-architecture change, tracked separately).
		 *
		 * DEFAULT: OFF. The NewWorld default-ON flip is a flip-last decision reserved for
		 * the coordinator/I (gated on understanding the next wall, root #2).
		 *
		 * [POKE-LEDGER: FAITHFUL -- cell-coherence bridge for the arena-relocated
		 * EmulatorData IPL cell. Writes no forged value (only guest-produced NK posts /
		 * OP_IRQ retirements). Landable; kept default-OFF pending the flip-last decision.
		 * Retire only if the emulator is run UN-relocated (S1/S2), which would make the two
		 * views one page natively and this bridge a no-op.] */
		static const bool s_ipl_mirror = MachineEnvFlag("NS_M18_IPL_MIRROR");
		if (s_ipl_mirror) {
			const uint32 live_edp  = ns_nk_live_kdp_base(sdr1_reg()) + 0x1000;
			const uint32 forge_edp = (uint32)KernelDataAddr + 0x1000;
			static int s_n = 0;
			const uint16 l = (uint16)ReadMacInt16(live_edp  + 0x70);
			const uint16 f = (uint16)ReadMacInt16(forge_edp + 0x70);
			if (ns_ct_on())   /* #2927: is this copy load-bearing or a no-op? */
				ns_wp3_phase::compare(NS_CT_FORGE_COPY_IPL_DEC, pc(), live_edp + 0x70,
				                      forge_edp + 0x70, l, f);
			/* #1620 T4: count this visit and which copy (if any) it takes, split by redirect
			 * phase, with a self-copy flag. No-op unless NS_M18_EDP_REDIRECT is armed. */
			const int ipl_site =
				(l != g_ns_ipl_mirror_last_live && l != f) ? NS_EDP_IPL_MIRROR_DEC_LIVE_TO_FORGE :
				(f != g_ns_ipl_mirror_last_forge && f != l) ? NS_EDP_IPL_MIRROR_DEC_FORGE_TO_LIVE : -1;
			ns_edp_redirect_note_ipl_mirror(0, ipl_site, live_edp + 0x70, forge_edp + 0x70);
			/* WP3 stage 1 tests only these two writes. Keep the comparison and
			 * direction above and the actual-read history below, even when skipped.
			 * RFI still transports NK posts. This does not establish redundancy
			 * beyond the measured arm, and any observed difference falsifies removal. */
			if (!ns_wp3_no_dec_ipl_copy()) {
				if (l != g_ns_ipl_mirror_last_live && l != f) {              /* the NK posted */
					WriteMacInt16(forge_edp + 0x70, l);
					if (s_n++ < 8)
						fprintf(stderr, "[IPL-MIRROR] NK post %04x: live(%08x) -> forge(%08x) "
						        "(the emulator can now SEE the level)\n", l, live_edp + 0x70, forge_edp + 0x70);
					g_ns_ipl_mirror_last_forge = l;
				} else if (f != g_ns_ipl_mirror_last_forge && f != l) {      /* the 68k side retired it */
					WriteMacInt16(live_edp + 0x70, f);
					if (s_n++ < 8)
						fprintf(stderr, "[IPL-MIRROR] 68k retire %04x: forge(%08x) -> live(%08x) "
						        "(OP_IRQ cleared the post)\n", f, forge_edp + 0x70, live_edp + 0x70);
					g_ns_ipl_mirror_last_live = f;
				}
			}
			g_ns_ipl_mirror_last_live = (uint16)ReadMacInt16(live_edp  + 0x70);
			g_ns_ipl_mirror_last_forge = (uint16)ReadMacInt16(forge_edp + 0x70);
		}
		/* Paired observation: propagate only post-baseline guest changes in the
		 * eight-byte CompletedInts array; never normalize its initial sentinels. */

#if defined(__APPLE__) && defined(_STRUCT_ARM_THREAD_STATE64)
		/* NS_M18_EDP_FASTMEM probe (default-OFF): one-shot setup of the fault-redirect
		 * on the DR emulator's forge-EDP view, then a throttled running fault total so the
		 * decisive cost number lands in the log even on EXIT 133 (atexit is bypassed). */
		static const bool s_edp_fastmem = MachineEnvFlag("NS_M18_EDP_FASTMEM");
		if (s_edp_fastmem) {
			ns_m18_edp_fastmem_setup(sdr1_reg());
			// Emit a full report whenever the fault count CHANGES (throttled by the DEC
			// poll). Guarantees the final count + offset histogram survive EXIT 133, which
			// bypasses atexit. Cheap: the count plateaus, so this fires only a few times.
			static uint64_t s_fm_last = ~0ull;
			if (g_edp_fm_active && g_edp_fm_faults != s_fm_last) {
				s_fm_last = g_edp_fm_faults;
				ns_m18_edp_fastmem_report("dec-seam");
			}
		}
#endif

		if (!g_nk_ext_vector_live) {
			uint32 live_ext = ExcResolveNkVector(ns_nk_live_kdp_base(sdr1_reg()),
			                                     NK_KDP_EXT_VECTOR_OFFSET,
			                                     nk_kdp_read32, NULL);
			if (live_ext != 0) {
				g_nk_ext_vector_live = 1;
				/* CGRP-INJECT-TEST: publish the live KDP base for the 60Hz thread's
				 * CoherenceGroup read (see SheepGetLiveKDPBase). Same seam, valid SDR1. */
				g_nw_live_kdp = ns_nk_live_kdp_base(sdr1_reg());
				fprintf(stderr, "[EXC-NK] EXT vector is now LIVE: KDP+0x%x=%08x "
				        "(60Hz EXT drive may now be armed)\n",
				        (unsigned)NK_KDP_EXT_VECTOR_OFFSET, live_ext);
				/* #1882: the NanoKernel has published a code vector, so its window
				 * and the Trampoline's live bank table both exist now. The env
				 * check is inside; unset costs one getenv, once. */
				ns_nk_window_guard_arm(g_nw_live_kdp, live_ext);
			}
		}
		if (g_nkwg_armed)
			ns_nk_window_guard_tick();
		/* #2011: arm once the VM shadow is published (the band is only a misserve
		 * after publish); the env check is inside and runs once. */
		if (!g_rtbg_armed && ns_m18_vm_shadow_active_flag != 0)
			ns_rtbg_arm(sdr1_reg());
		if (g_rtbg_armed)
			ns_rtbg_tick();

		/* #284 NS_M18_EDP_RELOC (default-OFF): relocate the EDP's emulator-callback
		 * vectors from the ROM copy to the ARENA copy the emulator actually runs from.
		 *
		 * MEASURED: on a cr2 trip the emulator asks the NK what happened by calling
		 * [EDP+0x814] (disasm at arena 0x6806d114: lwz r5,0x814(r31); mtlr r5; blrl,
		 * then branches on the answer). We read [EDP+0x814] = 0x5036f130 -- the ROM
		 * copy of the emulator blob (ROM+0x36f130), NOT the arena copy it executes from
		 * (0x68060000 = ROM+0x360000). The target is a 500-nop sled falling into
		 * 0x5036f900, which is exactly the emulator's NK-call slot-0 seam (its own
		 * vector table branches there: 6806e8c0 -> b 0x6806f900). So the callback is a
		 * sled into the NK-call TRAP -- and that trap NEVER FIRES: every PROGRAM trap
		 * in the boot has srr0=0x6806e8c0 (arena); ZERO have srr0 in 0x5036xxxx.
		 *
		 * The vectors are COMPUTED at runtime (neither 0x5036f130 nor 0x6806f130 exists
		 * as a literal anywhere in the ROM), from an emulator base. Whoever computed
		 * them used the ROM base while ConfigInfo.LA_EmulatorCode says the emulator
		 * lives at 0x68060000. That mismatch is OURS -- we are the ones who relocated
		 * the emulator into the arena.
		 *
		 * THIS IS A CONFIRMATION INTERVENTION, NOT THE FIX. The fix is to make the
		 * PRODUCER compute these from the arena base. This proves the model first:
		 * if OP_IRQ starts running with this on, the diagnosis is right.
		 * FALSIFIABLE: if OP_IRQ still never runs, the callback is NOT the blocker and
		 * this must be re-rooted -- worth knowing cheaply either way.
		 * [POKE-LEDGER: diagnostic; retire = fix the producer of EDP+0x810..0x81c.] */
		if (!g_edp_reloc_done && ns_m18_edp_reloc_enabled()) {
			const uint32 EMU_ROM = 0x50360000u;   /* emulator blob in ROM  */
			const uint32 EMU_ARENA = 0x68060000u; /* ...and where it RUNS  */
			const uint32 edp = KERNEL_DATA_BASE + 0x1000;   /* 0x68fff000, probe-confirmed */
			int n = 0;
			for (uint32 off = 0x810; off <= 0x81c; off += 4) {
				const uint32 v = ReadMacInt32(edp + off);
				if (v >= EMU_ROM && v < EMU_ROM + 0x40000u) {
					const uint32 nv = EMU_ARENA + (v - EMU_ROM);
					WriteMacInt32(edp + off, nv);
					fprintf(stderr, "[EDP-RELOC] [EDP+0x%03x]: %08x (ROM copy) -> %08x (arena copy)\n",
					        off, v, nv);
					n++;
				}
			}
			if (n) {
				g_edp_reloc_done = 1;
				fprintf(stderr, "[EDP-RELOC] relocated %d emulator callback vector(s) — "
				        "CONFIRMATION INTERVENTION, not the fix\n", n);
			}
		}

	}

	// Compute the architectural transition from the PRE-exception MSR (the shim
	// below never touches msr, so ordering vs the KDP writes is free).
	ExcTransition t = ExcEnter(restart_pc, msr_reg(), EXC_DECREMENTER, dec_tbl_p);
	if (t.pc == EXC_PC_UNRESOLVED) {
		// (quality-review I1) Misuse hardening: NS_EXC_ENTRY=0 / unparsable would
		// otherwise wild-jump after KDP mutation. Symmetric with
		// the sc path's guard.
		fprintf(stderr, "[EXC] FATAL: DEC delivery with unresolved interrupt entry "
		        "(restart=%08x msr=%08x) - check NS_EXC_ENTRY\n", restart_pc, msr_reg());
		abort();
	}

	/* Every delivery prerequisite, including the live SPRG3-selected vector,
	 * has now resolved. Clear the one-shot only here: an unresolved early-startup
	 * table must leave it pending so the re-poll can deliver after installation. */
	VirtClockClearDECPending(&g_virt_clock);

	// U13 starvation tripwire (rev 2 tension 2): EXT pending across >N actual
	// DEC deliveries with no EXT delivery means DEC-before-EXT is starving the
	// level-held source. Deferred DEC attempts are deliberately not counted.
	if (ext_pending && ++exc_dec_delivs_while_ext == EXC_EXT_STARVATION_N)
		fprintf(stderr, "[EXC] TRIPWIRE: EXT starvation - %u consecutive DEC "
		        "deliveries with EXT pending and no EXT delivery (U13; "
		        "DEC-before-EXT order under sustained dual-pending)\n",
		        (unsigned)EXC_EXT_STARVATION_N);

	// NS_EXC_BARE=1: the bounded direct-entry experiment — skip the KDP ABI shim
	// entirely, apply only the architectural transition. Resolved once.
	static const bool exc_bare = []() {
		const char *e = getenv("NS_EXC_BARE");
		return e && e[0] && e[0] != '0';
	}();

	/* W2-4 step 0 (NS_NW_DEC_PUBLISHED — newworld DEFAULT since the M7 Task C
	 * cluster flip; opt-out =0): the published-handler
	 * route — interrupt_entry defaults to 0x50313200 (the NK-published DEC
	 * handler) and the shim is the sc/program/EXT 2-SPR shim, NOT the KDP
	 * register-save shim below. Rationale (EE-CHAIN-RECON.md W2S-2 Q-W2
	 * verdict #2/#3): 0x50313200 opens with the SHARED save prologue 0x313d40,
	 * which consumes exactly SPRG1 := caller r1 and SPRG2 := caller LR;
	 * everything else it reads is NK-maintained ([KDP-0x10] flags, [KDP-0x14]
	 * save target — NOT the [KDP+0x65c]/[KDP+0x660] emulator-interface pair,
	 * and NOT r9/cr6/cr7, the W2S-R1 hazards this re-point retires). The
	 * DEC-shim's ECB/[KDP+0x65c] register-save logic does NOT transfer (same
	 * verdict as sc Q-S2). Unconditional like the sc/program/EXT shims —
	 * NS_EXC_BARE is moot here (two SPR writes, no guest memory) and is
	 * deliberately ignored, matching the EXT-branch precedent above.
	 * The KDP-shim block below STAYS as the gate-off fallback: it is the
	 * proven delivery shape for the save-and-switch body 0x50412b1c (the
	 * pre-step-0 default, still reachable via gate-off and/or NS_EXC_ENTRY
	 * pointed back at it). */
	const bool dec_published = exc_dec_published_enabled();
	// For dec_published, SRR1.EE=1 is structurally guaranteed by the EE delivery
	// gate + ExcEnter's low-16 keep mask, and apply_exception_entry publishes
	// the SPRG1/SPRG2 saves atomically with SRR0/SRR1/MSR/PC below.
	if (!dec_published && !exc_bare) {
		/* --- KDP register-save shim (KDP-SHIM mode, M3A-ENTRY-TABLE.md) ---
		 * Transcribed EXACTLY from sheepshaver_cpu::interrupt() above (same
		 * offsets, same order, same rlwimi/record_cr0/CR-splice), with THREE
		 * honest upgrades:
		 *   1. gpr(10)/gpr(12) = the REAL restart PC (was: trampoline address)
		 *   2. gpr(11)         = the REAL composed SRR1 (was: 0xf072 literal;
		 *                        byte-equal on the boot-real 0xf072 case —
		 *                        exc_core Task 1 test 3)
		 *   3. SRR0/SRR1/MSR/PC = the real ExcEnter transition (below)
		 * and FOUR omissions (we are not nesting — the guest handler runs on the
		 * live CPU and returns via real rfi, Task 3):
		 *   1. NO stack swap to SignalStackBase (so KDP+0x004 saves the LIVE
		 *      guest r1, not a host signal-stack pointer — strictly more honest)
		 *   2. NO trampoline allocation
		 *   3. NO nested execute()
		 *   4. NO saved/restored host PC/LR/CTR/SP around the handler. */

		/* #1240 — mapped-KDP precondition, deliberately hoisted ABOVE the shim's
		 * FIRST guest access.
		 *
		 * Contract: every address this shim touches lives in the Kernel Data page
		 * at KERNEL_DATA_BASE, which exists only after the full emulator init has
		 * mapped it (kernel_data_init()) and recorded that receipt by setting
		 * KernelDataAddr := KERNEL_DATA_BASE on the very next statement. The shim
		 * already depends on that same receipt further down (`gpr(1) =
		 * KernelDataAddr`), so this is the page's own existing liveness signal, not
		 * a new mechanism. The NS_TEST_* opcode harness returns from main() long
		 * before that point — it maps only its test RAM and the lowmem page — so
		 * KernelDataAddr is still its zero-initialised value and the page is absent.
		 *
		 * Plainly: Mac2HostAddr is a bare offset with no bounds check, so without
		 * this check the store below dies as a bare SIGSEGV (rc=139) having printed
		 * NOTHING — no delivery line, no FATAL, the log simply ends. A gate lane
		 * that dies silently is indistinguishable from a genuine exception-contract
		 * failure, which is what made #1233 expensive to diagnose. The [KDP+0x65c]
		 * ECB guard below has the same instinct but sits two writes too late to be
		 * reached in this case; it is kept, unchanged, for the mapped-but-empty case.
		 *
		 * Boot-path inert BY CONSTRUCTION: on any boot KernelDataAddr ==
		 * KERNEL_DATA_BASE before the CPU runs a single instruction (init quits
		 * before starting the emulator if the mapping fails), so this branch is
		 * never taken and the delivered code path stays byte-identical. Deliberately
		 * NOT widened into a general guest-address validity test: this states only
		 * "the Kernel Data area was never created", the one condition the shim
		 * cannot survive and cannot otherwise report. */
		if (KernelDataAddr == 0) {
			fprintf(stderr, "[EXC] FATAL: KDP shim at DEC delivery with Kernel Data "
			        "UNMAPPED — about to write %08x ([KDP+0x004]) but KernelDataAddr "
			        "is 0, i.e. kernel_data_init() never ran (the NS_TEST_* harness "
			        "path maps no Kernel Data page) (restart_pc=%08x) — use "
			        "NS_EXC_BARE=1 or the published-DEC route on a harness lane\n",
			        (uint32)(KERNEL_DATA_BASE + 0x004), restart_pc);
			abort();
		}

		WriteMacInt32(KERNEL_DATA_BASE + 0x004, gpr(1));
		WriteMacInt32(KERNEL_DATA_BASE + 0x018, gpr(6));

		gpr(6) = ReadMacInt32(KERNEL_DATA_BASE + 0x65c);
		if (gpr(6) == 0) {
			// The NK handler prologue stores through r6 in its first instructions
			// (rev 2 #1) — a zero ECB means silent guest-memory corruption. Abort
			// loudly instead. (Probe-verified live value: 0x68fff000.)
			fprintf(stderr, "[EXC] FATAL: [KDP+0x65c] (ECB) is 0 at DEC delivery "
			        "(restart_pc=%08x) — KDP shim has no save area\n", restart_pc);
			abort();
		}
		WriteMacInt32(gpr(6) + 0x13c, gpr(7));
		WriteMacInt32(gpr(6) + 0x144, gpr(8));
		WriteMacInt32(gpr(6) + 0x14c, gpr(9));
		WriteMacInt32(gpr(6) + 0x154, gpr(10));
		WriteMacInt32(gpr(6) + 0x15c, gpr(11));
		WriteMacInt32(gpr(6) + 0x164, gpr(12));
		WriteMacInt32(gpr(6) + 0x16c, gpr(13));

		gpr(1)  = KernelDataAddr;
		gpr(7)  = ReadMacInt32(KERNEL_DATA_BASE + 0x660);
		gpr(8)  = 0;
		gpr(10) = t.srr0;		// honest upgrade: real restart PC (was: trampoline)
		gpr(12) = t.srr0;		// honest upgrade: real restart PC (was: trampoline)
		gpr(13) = get_cr();		// captured BEFORE the rlwimi's record_cr0 — interrupt()'s exact order

		// rlwimi. r7,r7,8,0,0  (the Rc form mutates CR0 via record_cr0, AFTER r13
		// captured the pre-rlwimi CR — replicating interrupt() exactly)
		uint32 result = op_ppc_rlwimi::apply(gpr(7), 8, 0x80000000, gpr(7));
		record_cr0(result);
		gpr(7) = result;

		gpr(11) = t.srr1;		// honest upgrade: real composed SRR1 (was: 0xf072 literal)
		// CR splice: interrupt() injects SRR1 bits into CR fields 1-3
		// (mask 0x0fff0000) AFTER setting gpr(11). A 7400 SRR1 also retains
		// MSR[VEC], so VEC=1 deliberately appears in this legacy shim ABI; the
		// pure helper/test pins that effect instead of preserving the old false
		// assumption that every SRR1 was at most 16 bits.
		cr().set(ExcKdpShimCrSplice(gpr(11), get_cr()));
	}

	// Apply the architectural transition to the LIVE registers. The dispatcher
	// re-derives the next block from pc() after check_spcflags returns true
	// (rev 2 code-verified) — in-place delivery, no nested execute.
	// Only the published handler consumes the two SPRG saves. The legacy
	// shim above owns its KDP writes and bare entry leaves SPRGs intact.
	const ExcEntryPlan dec_plan = dec_published
		? ExcEntryPlan::with_sprg_save(t, gpr(1), lr()) : ExcEntryPlan(t);
	if (wp4_dec_frame::active.load())
		wp4_dec_frame::core().permit(dec_plan, wp4_dec_frame::identity(static_cast<const powerpc_registers *>(regs_for_jit())), dec_published);
	NS_EXC_RING_HINT(0x900u);   /* this applier call passes no srr_kind */
	apply_exception_entry(dec_plan);
	if (wp4_dec_frame::active.load()) wp4_dec_frame::applied(static_cast<const powerpc_registers *>(regs_for_jit()));
	exc_stat_delivered_dec++;
	excc_note(EXCC_DEC, 0);
	PK_KT_FROM_CPU("DEC", (uint32)exc_stat_delivered_dec, t.srr0);   /* #2847 item 6 */
    if(ns_dm_end_irq_active && dec_published) VideoNativeDMEndIRQDelivered(1,current_execute_depth(),t.srr0,t.pc,t.srr1);

	// First few deliveries to stderr for live-boot triage (Task 7); the running
	// totals ride the [HB] heartbeat (rev 2 M5: SIGALRM skips atexit dumps).
	if (exc_stat_delivered_dec - exc_logbase_delivered_dec <= exc_log_window())
		fprintf(stderr, "[EXC] DEC delivered #%llu: restart=%08x srr1=%08x msr=%08x -> entry=%08x%s\n",
		        (unsigned long long)exc_stat_delivered_dec, t.srr0, t.srr1, t.msr, t.pc,
		        dec_published ? " (2-SPR)" : exc_bare ? " (BARE)" : "");
	return true;
}

/* NS_M18 S3 (Operation NewSheep) T2: the host->NK EXT-injection shim
 * (LOAD-BEARING). The async device-IRQ -> NK-EXT seam under the master gate.
 *
 * The seam contradiction it resolves (plan §"The seam contradiction..."): pure
 * REPLACE retires deliver_pending_dec_exception() + g_exc_entry_table (T3),
 * which severs the ONLY device-IRQ -> CPU-EXT path. T2 re-routes EXACTLY that
 * async seam: poll the KEPT host-IRQ pending flag (the device-model latch),
 * resolve the NK's REAL EXT vector from the CURRENT SPRG3-selected vector table
 * (System or Alternate — never hardcoded), and inject via the KEPT
 * ExcEnter(EXC_EXTERNAL) RE-POINTED at that vector. PEM mask math (exc_core) is
 * LAW and UNTOUCHED — we CONSUME ExcEnter only, through the pure exc_inject
 * module (planted-table micro-test: G(T2) C1).
 *
 * Gated behind NkSupervisorEnabled() at the call site (ppc-cpu.cpp spcflag
 * poll), default OFF => structurally inert (never called paravirtual; gated-OFF
 * newworld never calls it). Returns true iff an EXT was injected (live regs
 * mutated; the dispatcher re-derives the handler block from pc()).
 *
 * Do NOT cache the target: SPRG3 changes on every System<->Alternate context
 * switch. The one guest-word read is on the interrupt slow path.
 */
static uint64_t g_nk_ext_sentinel_reports = 0;

// Reader adapter: the pure exc_inject module reads guest memory through this
// callback (ReadMacInt32 = big-endian 32-bit guest fetch). ctx is unused.
static uint32_t nk_kdp_read32(uint32_t guest_addr, void * /*ctx*/)
{
	return ReadMacInt32(guest_addr);
}

/* S3 A1 (KDP-base reconciliation): follow the NK's LIVE kernel-data base. Shared
 * mechanism (also used by the CPU core, reused at S4) lives in nk_kdp.h. Its forge
 * fallback NK_KDP_FORGE_BASE == KERNEL_DATA_BASE (0x68ffe000), so gate-OFF / htab-unset
 * is byte-identical to the legacy path. */
#include "nk_kdp.h"
#include "ns_chrp_relocated_entry_receipt.h"
#include "ns_lowmem_zero_canonical.h"   /* #1858 NS_LOWMEM_ZERO_CANONICAL */
/* Set once by the unit-62 tick (rom_patches.cpp) when it refuses the install on VM on. */
extern "C" { volatile uint32_t ns_lowmem_zero_suspended = 0; }

/* S3 ECB re-publish (reviewer MSG-34, arm A) — the producer-write twin of A1.
 *
 * The Trampoline builds the NK→68k handoff ECB at the FORGE KDP (0x68ffe000) at
 * trampoline time (see the ECB pre-population below, ~line 3322), writing the ECB ptr to
 * forge KDP+0x65c. But that runs BEFORE the NK sets SDR1 — so the NK's LIVE KDP
 * ((SDR1 HTAB)−0x2000) isn't derivable yet. The NK later self-publishes its own KDP
 * fields at the live base but leaves +0x65c (the producer's ECB field) = 0 → its slot-0
 * service reads ECB=0 → low-memory garbage → the ~20M-trap livelock.
 *
 * Fix: re-publish the ECB at the LIVE KDP. Called from the PROGRAM-trap seam (the NK's
 * slot-0 service trap) — post-NK-KDP-init (the NK has already self-published +0x37c) yet
 * before the slot-0 handler consumes the ECB on the same invocation → publish-before-
 * consume, no livelock-then-recover. (First-SDR1-set was too early: the NK's own KDP
 * self-publish runs after SDR1 and clobbers an early write.) Contents are byte-identical:
 * T0 (FINDINGS-s1-new-wall-kdp-program.md) classified every ECB ref ROM-resident
 * (dispatch 0x5046f900 = 68k-DR-emul entry, r29 0x50480000 = LA_DispatchTable, table
 * 0x5036xxxx = opcode handlers, r24 0x5000002a = 68k reset) — they stay valid; only the
 * BASE was forge. So we COPY the forge ECB verbatim (don't recompute) and repoint the two
 * KDP back-references (+0x65c ECB ptr, +0x654 ctx ref) at the live block.
 *
 * Gated newworld+NK-supervisor (paravirtual byte-identical); one-shot; opt-out
 * NS_M18_ECB_REPUBLISH_OFF=1 for A/B. Stop-rule#6: the live base is read from the NK's
 * SDR1, never hardcoded. */

/* #284: page-integrity instrument for the EDP alias (NS_M18_EDP_ALIAS_VERIFY=1).
 * A remap at the same virtual address, seeded with identical bytes, SHOULD be
 * transparent. If it is not, something reads a stale derived pointer -- and that must
 * be MEASURED, not guessed. So: hash both pages at every step, and prove the sharing
 * is BIDIRECTIONAL, not just readable at +0x70. */
static uint32 ns_edp_page_hash(uint32 guest)
{
	const uint8 *p = (const uint8 *)Mac2HostAddr(guest);
	uint32 h = 2166136261u;                       /* FNV-1a */
	for (int i = 0; i < 0x1000; i++) { h ^= p[i]; h *= 16777619u; }
	return h;
}
static void ns_edp_snap(const char *when, uint32 forge, uint32 live)
{
	if (!MachineEnvFlag("NS_M18_EDP_ALIAS_VERIFY")) return;
	fprintf(stderr, "[EDP-VERIFY] %-22s forge(%08x)=%08x  live(%08x)=%08x  %s\n",
	        when, forge, ns_edp_page_hash(forge), live, ns_edp_page_hash(live),
	        (ns_edp_page_hash(forge) == ns_edp_page_hash(live)) ? "IDENTICAL" : "DIFFER");
}

/* #1286 NS_VEC_GATE (default off): hand the NK's vector save area to the MixedMode
 * context on the two-page EmulatorData layout.
 *
 * WHY (technical). The NK allocates the blue task's vector save area (VSA) at task
 * creation (ROM 0x5031e3dc: 0x214 bytes when the task's vector flag is set, stored at
 * task+0x1d8) and NK init publishes it in the emulator context: `lwz r16,0x1d8(r31);
 * stw r16,0xd8(r6)` at ROM 0x50311d84 with r6 = [KDP+0x658] = EDP+0x100, so the VSA
 * sits at EDP+0x1d8. The emulator's MixedMode setup (ROM 0x5036dde8..0x5036ddf8, run
 * from the arena copy at 0x6806dde8 with r31 = EDP) then MOVES it: if [EDP+0x1d8] != 0
 * it stores it at [EDP+0x4d8] (MixedMode context 0x68fff400 + 0xd8) and zeroes
 * [EDP+0x1d8]. The NK's AltiVec Unavailable handler reads ctx+0xd8 (ROM 0x50314190) and
 * with 0 takes the no-save-area path (0x5031421c: exception code 4 to the task).
 * On this two-page layout the NK wrote the VSA into the LIVE EDP (live_ecb+0x1d8), but
 * the emulator runs on the FORGE EDP (0x68fff000), whose +0x1d8 is the forge skeleton's
 * 0. So the MixedMode context never gets a VSA, and the first AltiVec instruction of a
 * native excursion (BlockMove 0x500f509c) is turned into an exception to the task under
 * NS_VEC_GATE=1. Measured 3/3 VM-off hangs (#1858 / PR #2052): [KDP+0xed4] (successful
 * VR restores) = 0. VM-on is unaffected because #1620's EDP redirect makes the two
 * pages one, so the ROM's own move sees the NK's value.
 * WHY (plain). The OS hands its AltiVec save buffer from one bookkeeping page to
 * another; we keep two copies of that page and the buffer was on the one it did not read.
 *
 * WHAT THIS DOES. Once, at the republish seam (after NK init, before the arena
 * continuation at 0x6806e904 that contains the move), it carries the live value over to
 * the forge page and clears the live cell, i.e. it reproduces the one-page state the ROM
 * would reach, and the ROM's own code then performs the move into the MixedMode context.
 * It writes nothing when the forge cell is already non-zero or the live cell is zero.
 *
 * LIMITS. Gated on NS_VEC_GATE=1 only: unarmed, nothing is written and behaviour is
 * byte-identical (without the gate no AltiVec Unavailable is ever delivered, so the VSA
 * is only read for VRSAVE on switch-in). It does not establish that the move ran; the
 * [VEC-GATE] F20 receipts print ctx+0xd8 (vsave=) for that. It does not reconcile any
 * other EDP field and is not a substitute for making EmulatorData one page (#284/#1620).
 * The VSA is an NK-allocated physical address; it is not validated beyond non-zero and
 * 16-byte alignment (stvx/lvx ignore the low four bits, the NK allocates it aligned). */
static void ns_vec_gate_vsa_handoff(uint32 forge_ecb, uint32 live_ecb)
{
	if (ns_ct_on()) ns_ct_hit(NS_CT_K4_VISIT, 0);
	if (!ns_vec_gate::enabled())
		return;
	const uint32 live_vsa = ReadMacInt32(live_ecb + 0x1d8);
	const uint32 forge_vsa = ReadMacInt32(forge_ecb + 0x1d8);
	const uint32 forge_mm_vsa = ReadMacInt32(forge_ecb + 0x4d8);
	const bool act = forge_vsa == 0 && live_vsa != 0 && (live_vsa & 0xfu) == 0;
	if (ns_ct_on()) ns_ct_cmp(NS_CT_K4_HANDOFF, 0, forge_ecb + 0x1d8u,
	                           !act, forge_vsa, act ? live_vsa : forge_vsa);
	if (act) {
		WriteMacInt32(forge_ecb + 0x1d8, live_vsa);
		WriteMacInt32(live_ecb + 0x1d8, 0);
	}
	fprintf(stderr, "[VEC-GATE] VSA-HANDOFF live[%08x+0x1d8]=%08x forge[%08x+0x1d8]=%08x "
	        "forge_mmcb_vsa[+0x4d8]=%08x -> %s\n", live_ecb, live_vsa, forge_ecb, forge_vsa,
	        forge_mm_vsa, act ? "moved live->forge (ROM 0x6806dde8 will move it to the MixedMode ctx)"
	                          : "no change");
}

void ns_nk_republish_ecb_live(uint32_t sdr1)
{
	if (ns_ct_on()) ns_ct_hit(NS_CT_K3_VISIT, 0);
	if (g_nw_ecb_republish_done) return;
	if (!NkSupervisorEnabled()) return;            // newworld + NS_M18_NK_SUPERVISOR
	if (MachineEnvFlag("NS_M18_ECB_REPUBLISH_OFF")) { g_nw_ecb_republish_done = true; return; }

	const uint32 live_kdp  = ns_nk_live_kdp_base(sdr1);
	const uint32 forge_kdp = (uint32)KernelDataAddr;     // NK_KDP_FORGE_BASE (0x68ffe000)
	if (live_kdp == forge_kdp) return;             // htab unset / live==forge — nothing to do

	const uint32 forge_ecb = forge_kdp + 0x1000;
	// Only act once the producer actually built the forge ECB (its ptr is present).
	if (ReadMacInt32(forge_kdp + 0x65c) != forge_ecb) return;

	const uint32 live_ecb = live_kdp + 0x1000;

	/* NS_M18 dr68k=0 fix rev-4 (gate NS_M18_LIVE_KDP, default-ON for NewWorld via MachineFrontierGate; `=0` opts out;
	   byte-identical when off) —
	 * PRESERVE InitEmulator's WHOLE live CB across the republish memcpy.
	 * Reframe (FINDINGS-emulatordata-formation + S-1 disasm 2026-06-18): InitEmulator
	 * writes blue's LIVE CB (ECB+0x100..+0x200) with a COHERENT forge-arena launch
	 * context — FaultSrcPC(ECB+0x184)=0x6806e8b0 (a REAL 68LC040 emulator entry: disasm
	 * `addi r1,r3,0x1000; bl 0x5036e904; ... b 0x5036f900`), FaultSrcR3(+0x194)=0x68fff000
	 * (arena EDP), FaultSrcR4(+0x19c)=0x68080000 (dispatch). The memcpy below imports the
	 * FORGE ECB skeleton (zeros) over it = the clobber. The exception-return launch
	 * (0x50313c5c) reads FaultSrcPC(+0x184)/R3(+0x194)/R4(+0x19c) — NOT CB.PC(+0x1fc) — so
	 * preserving InitEmulator's whole CB (incl. +0x1fc=0, which the launch ignores) is the
	 * clean fix. This SUPERSEDES rev-3's single-cell +0x194-only re-assert AND the P1
	 * forge->live redirect (the emulator at 0x6806e8b0 wants r3=arena EDP, not live RAM). */
	const bool m18_live_kdp = MachineFrontierGate("NS_M18_LIVE_KDP");
	/* #1620 T1a (NS_M18_EDP_REDIRECT, default off). This seam is the earliest point the live
	 * EmulatorData page is known, so it is where the one-page redirect ACTIVATES. Under the
	 * gate the verbatim forge->live memcpy and the CB snapshot restore below are replaced by
	 * the word-wise seed in ns_edp_redirect_activate() (live non-zero wins, live zero takes
	 * forge; see edp_redirect.h SEED RULE), and both skips are counted. Host pointers are
	 * taken BEFORE activation: afterwards Mac2HostAddr(forge_ecb) itself redirects to live.
	 * Gate off: this block is the historical code path, unchanged. */
	const bool edp_redirect = ns_edp_redirect_armed != 0;
	uint8 cb_save[0x100];
	if (m18_live_kdp && !edp_redirect)
		memcpy(cb_save, Mac2HostAddr(live_ecb + 0x100), 0x100);   // snapshot InitEmulator's CB

	ns_edp_snap("BEFORE copy", forge_ecb, live_ecb);
	if (!edp_redirect) {
		/* This measures the raw page copy before the later context restore;
		 * it does not claim the final live page equals the forge page. */
		if (ns_ct_on()) {
			const uint8 *dst = Mac2HostAddr(live_ecb), *src = Mac2HostAddr(forge_ecb);
			unsigned off = 0;
			while (off < 0x1000 && dst[off] == src[off]) ++off;
			const bool equal = off == 0x1000;
			/* Report the actual first differing bytes, not two invented zeroes. */
			ns_ct_cmp(NS_CT_K3_COPY, 0, live_ecb + (equal ? 0 : off), equal,
			          equal ? 0 : dst[off], equal ? 0 : src[off]);
		}
		memcpy(Mac2HostAddr(live_ecb), Mac2HostAddr(forge_ecb), 0x1000);
	} else {
		const uint8 *live_consult = Mac2HostAddr(live_ecb);
		uint8 *live_host = (uint8 *)(VMBaseDiff + (uintptr)live_ecb);
		uint8 *forge_host = Mac2HostAddr(forge_ecb);
		uint8 *forge_emu_host = ns_m18_natmem_emu_base
			? (uint8 *)(uintptr_t)(ns_m18_natmem_emu_base + forge_ecb) : NULL;
		if (live_consult != live_host)
			fprintf(stderr, "[EDP-REDIRECT] WARNING live EDP %08x: paged-MMU consult host "
			        "pointer %p != physical NATMEM pointer %p; the redirect targets the "
			        "physical page\n", live_ecb, (void *)live_consult, (void *)live_host);
		if (ns_wp3_edp_one_page() &&
		    (live_ecb < RAMBase || (uint64_t)live_ecb + 0x1000u > (uint64_t)RAMBase + RAMSize ||
		     live_consult != live_host || forge_host == live_host || ns_m18_vm_shadow_active_flag)) {
			fprintf(stderr, "[WP3-EDP] REFUSED republish live=%08x: unexpected backing\n", live_ecb);
			ns_xlate_fail_stop("wp3-edp-unexpected-backing");
		}
		if (!ns_wp3_edp_one_page())
			ns_edp_redirect_copier_skip[NS_EDP_COPIER_REPUBLISH_MEMCPY]++;
		ns_edp_redirect_activate(live_ecb, (uint64_t)VMBaseDiff, live_host, forge_host,
		                         forge_emu_host, ns_m18_vm_shadow_active_flag != 0);
		if (ns_wp3_edp_one_page()) {
			if (ns_edp_redirect_live_edp != live_ecb)
				ns_xlate_fail_stop("wp3-edp-activation-failed");
			ns_xlate_edp_route_changed();
			ns_edp_redirect_copier_skip[NS_EDP_COPIER_REPUBLISH_MEMCPY]++;
		}
	}
	ns_edp_snap("AFTER copy", forge_ecb, live_ecb);
	WriteMacInt32(live_kdp + 0x65c, live_ecb);          // ECB ptr → live ECB
	WriteMacInt32(live_kdp + 0x654, live_ecb + 0x100);  // ctx ref → live ctx (ecb+0x100)


	if (m18_live_kdp) {
		/* #284: with NS_M18_EDP_ALIAS there is ONE page, so there is ONE CB -- and this
		 * restore is exactly what forces two. MEASURED (page hashes): the restore is the
		 * ONLY step that makes forge and live differ (forge=47f23910 vs live=a9fc7076);
		 * everything else converges. It re-installs InitEmulator's CB into the live page
		 * while the forge page keeps e904's continuation CB -- and
		 * ns_m18_heavy_resume_redirect() then propagates forge->live to reconcile them
		 * anyway (+0x184/+0x194/+0x19c). So the two CBs are ALREADY MEANT TO CONVERGE;
		 * the copy/restore dance is just a two-page workaround for a one-page structure.
		 * Under the alias, e904's continuation lands in the shared page directly and the
		 * NK sees it with no propagation at all. Skipping the restore is not a shortcut --
		 * it is the whole point. */
		if (edp_redirect) {
			/* #1620 T1a: nothing was copied over the live CB, so there is nothing to restore;
			 * the seed kept every non-zero live word. */
			ns_edp_redirect_copier_skip[NS_EDP_COPIER_CB_RESTORE]++;
		} else if (!MachineEnvFlag("NS_M18_EDP_ALIAS")) {
			memcpy(Mac2HostAddr(live_ecb + 0x100), cb_save, 0x100);   // restore InitEmulator's CB
			ns_edp_snap("AFTER CB restore", forge_ecb, live_ecb);
			/* #1286: two-page EDP only (this branch). See ns_vec_gate_vsa_handoff. */
			ns_vec_gate_vsa_handoff(forge_ecb, live_ecb);
		} else {
			fprintf(stderr, "[EDP-ALIAS] CB restore SKIPPED (one page => one CB; the restore is "
			        "what forces two)\n");
			ns_edp_snap("AFTER (no restore)", forge_ecb, live_ecb);
		}

	/* #284 NS_M18_EDP_ALIAS (default-OFF): make EmulatorData ONE PAGE, as it is on a
	 * real Mac. This is the foundational fix; the COPY above is what breaks it.
	 *
	 * WHAT THE REAL MACHINE DOES (Apple's ConfigInfo.s + the QEMU oracle):
	 *     dc.l 0x68fff000   ; 0a4 LA_EmulatorData  - LOGICAL addr of the EmulatorData PAGE
	 *     dc.l 0x070        ; 07c IplValueOffset   - the IPL cell, at EDP+0x70
	 *     dc.l 0x100        ; 078 ECBOffset        - the ECB, at EDP+0x100  (a SUB-STRUCTURE!)
	 *   - the 68k EMULATOR reads EmulatorData at LOGICAL 0x68fff000 (its r31).
	 *   - the NANOKERNEL posts the 68k interrupt level through PA_EmulatorIplValue,
	 *     which NKPublic.a:626 defines as a "Physical ptr into EDP" -- the PHYSICAL
	 *     address of THAT SAME PAGE.
	 *   - ONE PAGE, TWO ADDRESSES, joined by the MMU.
	 *   QEMU (working boot to Finder) measured 40 posts, all:
	 *       pc=0x00f25520  addr=0x1f7ff070  val=0x8001   (a REAL-RAM physical address)
	 *   Ours posts to 0x1fdff070 -- the same shape. OUR NANOKERNEL IS CORRECT.
	 *
	 * WHAT WE DO INSTEAD (measured, and it is the bug):
	 *     emulator's view:  logical 0x68fff070 -> pa=0x68fff070   (a FORGE page)
	 *     NanoKernel's:             0x1fdff070 -> pa=0x1fdff070   (a DIFFERENT page)
	 *   TWO SEPARATE PHYSICAL PAGES. Neither component is wrong -- the NK posts where a
	 *   real NK posts, the emulator reads where a real emulator reads -- THEY ARE JUST
	 *   NOT THE SAME MEMORY. The memcpy above copies the CONTENT and leaves the
	 *   emulator's logical view pointing at a page nobody writes. So the NK posts a
	 *   level-1 interrupt 60x/sec into the void, the emulator reads 0, and the whole
	 *   68k tick chain is dead.
	 *
	 *   (The conflation that caused it: ConfigInfo puts the ECB at EDP+0x100 -- the ECB
	 *   is a SUB-STRUCTURE OF the EmulatorData page, not the page. Copying a
	 *   sub-structure to a new page cannot alias the page.)
	 *
	 * THE ATTEMPT: alias, do not copy. Remap the guest page at forge_ecb (in BOTH the
	 * PPC NATMEM view and the 68k NATMEM_EMU view) to SHARE BACKING with live_ecb
	 * (mach_vm_remap copy=FALSE, the same idiom as the DTBASE aperture above).
	 *
	 * ============================ STATUS: DO NOT LAND ============================
	 * REGRESSION, and its PREMISE IS NOW SUSPECT. Two separate reasons -- read both
	 * before touching this (#284, PR #285, 2026-07-14):
	 *
	 * (1) WRONG SEAM (measured): both remaps succeed (kr=0) but the boot executes ZERO
	 *     68k instructions. We swap the EmulatorData page out from under an emulator
	 *     that has ALREADY LAUNCHED holding pointers derived from the old page
	 *     ([DR68K] first-instruction precedes [EDP-ALIAS] in the log). A real machine
	 *     establishes this mapping BEFORE the emulator ever starts. So this is "right
	 *     idea, wrong moment", not "bad idea" -- if the two-page split is real, the fix
	 *     is this mechanism moved to the pre-launch seam.
	 *
	 * (2) THE PREMISE IS SUPERSEDED. This gate was built on the root cause
	 *     "EmulatorData is ONE page and we built TWO". That root has been REPLACED: the
	 *     measured root of #284 is a STARVED TRAMPOLINE BUILDER -- our OF device tree is
	 *     under-provisioned, so the real Trampoline's NKHWInfo builders faithfully SKIP
	 *     every field they cannot getprop (OpenPICBaseAddr, VectorMaskTable, ExtValid1
	 *     bit 58 / USB). ConfigInfo -- which is what decides the EmulatorData mapping --
	 *     is one of the very tables that builder fills. So the two-page split may itself
	 *     be a SYMPTOM of the starvation and may DISSOLVE once #212 provisions the tree.
	 *
	 * REQUIRED RE-TEST (a #212 acceptance criterion, so it cannot be forgotten -- this
	 * is exactly the stale-patch-premise pattern that bit us with #80): after #212
	 * lands, re-run with NS_M18_EDP_ALIAS *and* NS_M18_IPL_MIRROR both OFF and check
	 * whether the EDP coherence failure still exists.
	 *   - dissolves -> DELETE this gate and the mirror.
	 *   - survives  -> it is a real independent bug; move THIS mechanism to the
	 *                  pre-launch seam and land it there.
	 * ============================================================================
	 *
	 * [POKE-LEDGER: not a poke (it removes an incoherence we introduced) -- but NOT a
	 * fix either. Classification: FAILED-EXPERIMENT / recorded negative, default-OFF,
	 * premise pending re-test under #212.]
	 *
	 * ACCEPTANCE (cheap, unambiguous, if ever revived): write [0x68fff070], read
	 * [0x1fdff070] -- must be the SAME cell. */
#if defined(__APPLE__)
	if (MachineEnvFlag("NS_M18_EDP_ALIAS")) {
		mach_vm_address_t src = (mach_vm_address_t)(uintptr_t)Mac2HostAddr(live_ecb);
		int n_ok = 0;
		/* (1) the PPC/NK NATMEM view of the forge EDP page */
		/* #2041: 4 KiB requests; on a 16 KiB host the guard refuses them (the widened
		 * map would also cover the forge KDP page 0x68ffe000).  NS_M18_EDP_REDIRECT is
		 * the software-routed alternative for the same EDP coherence question. */
		{
			mach_vm_address_t dst = (mach_vm_address_t)(uintptr_t)Mac2HostAddr(forge_ecb);
			kern_return_t kr = KERN_SUCCESS;
			const NsAliasRemapOutcome o = ns_alias_remap_guarded("edp-alias-ppc",
				forge_ecb, dst, live_ecb, src, 0x1000, false, 0, 0, NULL, &kr);
			fprintf(stderr, "[EDP-ALIAS] NATMEM     %08x <- %08x (EmulatorData page, shared) %s (kr=%d)\n",
			        forge_ecb, live_ecb, o == NS_ALIAS_REMAPPED ? "ok"
			        : o == NS_ALIAS_REFUSED ? "REFUSED" : "FAILED", kr);
			if (o == NS_ALIAS_REMAPPED) n_ok++;
		}
		/* (2) the 68k NATMEM_EMU view -- the DR emulator reads through this one */
		if (ns_m18_natmem_emu_base) {
			mach_vm_address_t dst = (mach_vm_address_t)(ns_m18_natmem_emu_base + forge_ecb);
			kern_return_t kr = KERN_SUCCESS;
			const NsAliasRemapOutcome o = ns_alias_remap_guarded("edp-alias-emu",
				forge_ecb, dst, live_ecb, src, 0x1000, false, 0, 0, NULL, &kr);
			fprintf(stderr, "[EDP-ALIAS] NATMEM_EMU %08x <- %08x (EmulatorData page, shared) %s (kr=%d)\n",
			        forge_ecb, live_ecb, o == NS_ALIAS_REMAPPED ? "ok"
			        : o == NS_ALIAS_REFUSED ? "REFUSED" : "FAILED", kr);
			if (o == NS_ALIAS_REMAPPED) n_ok++;
		}
		fprintf(stderr, "[EDP-ALIAS] EmulatorData is now ONE page in %d view(s): the NK's "
		        "PA_EmulatorIplValue (%08x) and the emulator's EDP+0x70 (%08x) are the SAME CELL\n",
		        n_ok, live_ecb + 0x70, forge_ecb + 0x70);
		ns_edp_snap("AFTER remaps", forge_ecb, live_ecb);
		/* BIDIRECTIONAL SHARING PROOF (both directions, then restore). */
		if (MachineEnvFlag("NS_M18_EDP_ALIAS_VERIFY")) {
			const uint32 save_l = ReadMacInt32(live_ecb  + 0x070);
			WriteMacInt32(live_ecb + 0x070, 0xA5A5A5A5u);
			const uint32 seen_f = ReadMacInt32(forge_ecb + 0x070);
			WriteMacInt32(forge_ecb + 0x070, 0x5A5A5A5Au);
			const uint32 seen_l = ReadMacInt32(live_ecb  + 0x070);
			WriteMacInt32(live_ecb + 0x070, save_l);
			fprintf(stderr, "[EDP-VERIFY] bidir: live->forge %s | forge->live %s (restored %08x)\n",
			        (seen_f == 0xA5A5A5A5u) ? "OK" : "FAIL",
			        (seen_l == 0x5A5A5A5Au) ? "OK" : "FAIL", save_l);
		}
	}
#endif

		/* ====================================================================
		 * HEAVY / LIGHT 68k-LAUNCH SWITCH  (HEAVY is the NewWorld default)
		 *
		 * VERDICT (2026-06-18, after the B2 arena spike + the launch re-architecture
		 * recons): HEAVY is the real, faithful path and it is NOT a runtime burden;
		 * LIGHT is a FORGING DEAD-END kept only as a pivot/comparison and is probably
		 * removable once HEAVY boots. (See docs/planning/newsheep/
		 * FINDINGS-launch-rearchitect.md + FINDINGS-nk-debugger-poll-wall.md.)
		 *
		 *   LIGHT/HLE  (contingency: NS_M18_HEAVY_68K=0) - redirect blue's launch to the
		 *       host-backed, patch_68k_emul()-PATCHED static-ROM emulator (0x5036xxxx).
		 *       It runs, but it FORGES the launch context cell-by-cell: the real producer
		 *       (InitEmulator/e904) never executes, so the EmulatorData/ECB it should
		 *       build is empty, and the launch cannot be made coherent without re-forging
		 *       each arena output into a static copy (the copy divergence that dead-ended
		 *       this path - charter-violating). Retained only as a fallback/comparison.
		 *   HEAVY/LLE  (the DEFAULT for NewWorld, 2026-06-22) - blue launches the REAL relocated-arena
		 *       68LC040 emulator (FaultSrcPC=0x6806e8b0). The faithful, charter-true path -
		 *       AND, contrary to the original "heavy = multi-quarter" worry, it does NOT
		 *       need per-access paged-MMU JIT integration: the arena emulator code is one
		 *       static, init-only window, host-backed by a single EXECUTABLE named-entry
		 *       alias (ns_m18_map_arena_alias, main_unix.cpp - B2 step 1, landed). So the
		 *       arena runs JIT-native at ~LIGHT runtime cost, and the producer actually RUNS
		 *       (which is why HEAVY progresses where LIGHT structurally cannot). This is the
		 *       path now being driven to boot.
		 * This whole block is gated by NS_M18_LIVE_KDP (default-ON for NewWorld, 2026-06-22) +
		 * NkSupervisorEnabled() (newworld) - so it changes NOTHING for the shipping 8.6 paravirtual
		 * boot or the opcode harness (paravirtual is never frontier-defaulted; byte-identical; make
		 * test-jit=100, make e2e PASS).
		 * See docs/archive/2026-06/newsheep/FINDINGS-light-vs-heavy-68k.md.
		 * ====================================================================
		 *
		 * NS_M18 LIGHT-68k path (now the CONTINGENCY, opt-in via NS_M18_HEAVY_68K=0) —
		 * REDIRECT blue's 68k launch from the relocated arena (0x68xxxxxx, mapped only via
		 * DBAT → phys 0x00f00000; NOT host-backed, so JIT direct-addressing NATMEM|va faults)
		 * to the STATIC, host-backed, patch_68k_emul()-PATCHED emulator in low ROM
		 * (virtual 0x5036xxxx → ROMBaseHost). Verified by disassembling the decompressed
		 * 9.0.1 ROM (2026-06-18):
		 *   - 0x5036e8b0: addi r1,r3,0x1000; bl 0x5036e904; ...; b 0x5036f900  (REAL entry)
		 *   - 0x5036e8c0: b 0x5036f900 (Emulator start) / b 0x5036fa00 (Mixed mode)  ← patched
		 *   - 0x5036f900: mtctr r1; lwz r1,0x2818; ... (REAL prologue)
		 *   - 0x50380000: real opcode/dispatch table (or rX,..; b 0x50360cXX)
		 *   patch_68k_emul ran (0x36e600 holds `b` 0x4bfffxxx, NOT raw twi placeholders).
		 * The MIRROR constants LA_EmulatorCode/LA_DispatchTable = ROMBase+0x460000/0x480000
		 * are BEYOND the 4 MB (0x400000) ROM image → relocation TARGETS in the arena, NOT
		 * host-backed static ROM; they cannot be JIT direct-addressing executed. So the
		 * static 0x360000/0x380000 region is the only host-backed, valid redirect target.
		 * Translation arena→static = va - 0x17d00000 (0x6806e8b0→0x5036e8b0;
		 * 0x68080000→0x50380000). FaultSrcR3(+0x194)=0x68fff000 (forge EDP) is KEPT — it is
		 * host-backed and the static emulator reads EmulatorData from r3, not code, so no
		 * translation. The launch (0x50313c5c) reads +0x184/+0x194/+0x19c only. */
		// HEAVY is the DEFAULT for NewWorld (2026-06-22); opt to the LIGHT contingency with
		// NS_M18_HEAVY_68K=0 (the legacy NS_M18_LIGHT_68K=0 still force-selects HEAVY).
		const bool force_heavy_68k = MachineHeavy68kEnabled();
		const uint32 ARENA_TO_STATIC = 0x17d00000;
		const uint32 old_pc = ReadMacInt32(live_ecb + 0x184);
		const uint32 old_r4 = ReadMacInt32(live_ecb + 0x19c);
		// Validate BEFORE redirecting (code-review HIGH-1/HIGH-2 hardening): the flat
		// −0x17d00000 translation is only known-good for arena code addresses whose
		// static image is the patch_68k_emul()-patched emulator. Require (a) FaultSrcPC
		// is a real arena code address [0x68000000,0x68100000) — NOT a 0/skeleton CB —
		// and (b) the translated target lands inside the patched static-emulator range
		// [0x5036e000,0x50381000) (entry 0x5036e8b0 .. dispatch table 0x50380000). If
		// either fails, an unexpected NK/ROM layout would otherwise launch a GUESSED
		// static address with no signal — so fall through to HEAVY (clean SIGSEGV) and
		// do NOT touch XLM_KERNEL_DATA (avoids publishing a half-wired state). FaultSrcR4
		// is translated only when itself in the arena window (the forge EDP 0x68fff000 is
		// outside it and must be kept).
		const uint32 new_pc = old_pc - ARENA_TO_STATIC;
		const bool light_ok = !force_heavy_68k
		    && old_pc >= 0x68000000 && old_pc < 0x68100000
		    && new_pc >= 0x5036e000 && new_pc < 0x50381000;
		if (light_ok) {
			uint32 new_r4 = old_r4;
			if (old_r4 >= 0x68000000 && old_r4 < 0x68100000) new_r4 = old_r4 - ARENA_TO_STATIC;
			WriteMacInt32(live_ecb + 0x184, new_pc);   // FaultSrcPC  → static-ROM emulator entry
			WriteMacInt32(live_ecb + 0x19c, new_r4);   // FaultSrcR4  → static-ROM dispatch table

			/* S2 attempt-3 — the TRUE scheduler-launch resume PC (disasm-verified 2026-06-18).
			 * The FIRST 68k launch is NOT the exception-return path (CB+0x184); it is the NK
			 * scheduler fresh-launch at 0x50311458, whose entry PC is loaded by
			 *   0x503113fc  lwz r10, 0x648(r1)   (r1 = KDP)
			 * i.e. r10 ← [KDP+0x648], then carried to mtctr r10 @0x503244d8 → bctr @0x50324524.
			 * [KDP+0x648] is computed by the NK at 0x503107f0..fc as
			 *   LA_EmulatorCode (ConfigInfo[0xac]=0x68060000) + VectorOffset (ConfigInfo[0x84]=0xe8c0)
			 *   = 0x6806e8c0  (the arena emulator-start VECTOR, un-relocated twi placeholder).
			 * Live-confirmed [live_kdp+0x648]=0x6806e8c0. The CB-field redirects (+0x15c/+0x184) do
			 * NOT feed this path — that is why attempts 1+2 were falsified. Redirect this cell to the
			 * patch_68k_emul()-patched static twin (0x5036e8c0 = `b 0x5036f900`), same translation +
			 * window guard as FaultSrcPC. Effective only when this republish runs via the EARLY
			 * block-entry hook (after the writer 0x503107fc, before the reader 0x503113fc); the
			 * trap-seam call is too late for this cell (left as graceful fallback). Stop-rule #6:
			 * derived value, never forged. */
			const uint32 v648 = ReadMacInt32(live_kdp + 0x648);
			const uint32 n648 = v648 - ARENA_TO_STATIC;   // 0x6806e8c0 → 0x5036e8c0
			if (v648 >= 0x68000000 && v648 < 0x68100000 &&
			    n648 >= 0x5036e000 && n648 < 0x50381000) {
				WriteMacInt32(live_kdp + 0x648, n648);
				fprintf(stderr, "[LIGHT-68K] scheduler-launch resume-PC [KDP+0x648] %08x->%08x "
				        "(arena vector → patched static; reader lwz r10,0x648 @0x503113fc)\n",
				        v648, n648);
			}

			/* Reconcile XLM_KERNEL_DATA (low-mem 0x2804) to the LIVE KDP. The static
			 * emulator prologue (0x5036f900) does `r1 := [0x2804]` (the Kernel Data
			 * Pointer), then `stw r6,0x18(r1)` and `lwz r6,0x65c(r1)` (=ContextPtr→live
			 * ECB). The forge three-gate path leaves [0x2804] stale (=0x48000028, a bogus
			 * KDP) — the NK never publishes XLM_KERNEL_DATA in this path — so the prologue
			 * faulted at ea=0x48000040 (=0x48000028+0x18). live_kdp is derived from the
			 * live NK SDR1 (ns_nk_live_kdp_base) and is exactly the KDP whose ECB we just
			 * republished at +0x65c — so [0x2804]:=live_kdp makes the prologue read the
			 * live CB we preserved. Stop-rule-#6 clean (live NK state, not a forged const).
			 * [0x2818]=XLM_IRQ_NEST is only an increment-and-store counter (never
			 * dereferenced), so it does not need reconciliation to clear this fault. */
			const uint32 old_xlm_kd = ReadMacInt32(XLM_KERNEL_DATA);
			WriteMacInt32(XLM_KERNEL_DATA, live_kdp);  // [0x2804] = live KDP (Kernel Data Pointer)

			fprintf(stderr, "[LIGHT-68K] LIGHT/HLE contingency: FaultSrcPC %08x->%08x  "
			        "FaultSrcR4 %08x->%08x  (R3 kept=%08x)  XLM_KERNEL_DATA[0x2804] %08x->%08x "
			        "— launch redirected to host-backed static-ROM emulator\n",
			        old_pc, new_pc, old_r4, new_r4, ReadMacInt32(live_ecb + 0x194),
			        old_xlm_kd, live_kdp);
		} else if (force_heavy_68k) {
			fprintf(stderr, "[LIGHT-68K] HEAVY/LLE selected — blue launches "
			        "the real relocated-arena emulator (FaultSrcPC=%08x) through the "
			        "executable arena alias\n", old_pc);
		} else {
			// LIGHT requested explicitly but the CB launch context is NOT the expected
			// arena emulator entry — fall through to HEAVY unchanged rather than launch a
			// guessed static address. CB untouched, XLM_KERNEL_DATA untouched.
			fprintf(stderr, "[LIGHT-68K] LIGHT skipped — FaultSrcPC=%08x (->%08x) not a "
			        "valid arena→patched-static-emulator redirect (window/target check "
			        "failed); falling through to HEAVY (CB + XLM_KERNEL_DATA untouched)\n",
			        old_pc, new_pc);
		}

		fprintf(stderr, "[ECB-REPUB] NS_M18_LIVE_KDP rev-4: preserved InitEmulator's CB "
		        "(ECB+0x100..+0x200): FaultSrcPC=%08x R3=%08x R4=%08x (non-destructive)\n",
		        ReadMacInt32(live_ecb + 0x184), ReadMacInt32(live_ecb + 0x194),
		        ReadMacInt32(live_ecb + 0x19c));
	}

	/* (rev-3's single-cell +0x194-only re-assert + the P1 forge->live redirect removed —
	 * superseded by the rev-4 whole-CB preserve above, per the S-1 reframe: InitEmulator's
	 * native coherent forge-arena context is the correct launch context to keep.) */
	g_nw_ecb_republish_done = true;
	fprintf(stderr, "[ECB-REPUB] live KDP=%08x: ECB republished @%08x (ptr+0x65c, ctx+0x654=%08x); "
	        "copied 0x1000 verbatim from forge ECB %08x (SDR1=%08x)\n",
	        live_kdp, live_ecb, live_ecb + 0x100, forge_ecb, sdr1);

	/* DIAGNOSTIC decider (default-OFF, NOT a shipped fix) — Q5/A1 install-gap test, dr68k
	 * System-context-install Task-0 (2026-06-17). The immediate NS_SEED_MEM form fires at
	 * NW-trampoline-end (too early — the +0x660 write does not persist to the live KDP;
	 * verify-read showed it reads back 0). This reproduces the OTHER HALF of the Init.s
	 * System-context install — Flags(+0x660) |= GlobalFlagSystem (0x00800000) and
	 * ContextPtr(+0x65c)=live ECB — at the CORRECT seam (here, live SDR1, writes persist),
	 * to test whether completing the install dispatches the 68k (gate = PC-reach Start68k
	 * 0x00f244d4 / [DR68K]). Gated NS_DIAG_INSTALL_FLAG=1. If it dispatches → A1 PROVEN and
	 * the shipped fix is exactly these writes made unconditional. Stop-rule-#6-PURE: it
	 * reproduces the NK's OWN deliberate Init.s writes at the live base, never hand-authors. */
	if (MachineEnvFlag("NS_DIAG_INSTALL_FLAG")) {
		const uint32 prev = ReadMacInt32(live_kdp + 0x660);
		WriteMacInt32(live_kdp + 0x65c, live_ecb);                 // ContextPtr = live ECB (Init.s L484-486)
		WriteMacInt32(live_kdp + 0x660, prev | 0x00800000);        // bGlobalFlagSystem (Init.s L546-551)
		fprintf(stderr, "[INSTALL-FLAG] live KDP=%08x: ContextPtr+0x65c=%08x, Flags+0x660 %08x->%08x "
		        "(bGlobalFlagSystem set) — Init.s System-context install reproduced at republish seam\n",
		        live_kdp, live_ecb, prev, prev | 0x00800000);
	}
}

/* NS_M18 S2 attempt-3 — EARLY LIGHT resume-PC redirect. NS_M18_LIVE_KDP is
 * default-on for NewWorld; the redirect itself arms only when the centralized
 * HEAVY-default selector explicitly chooses the LIGHT contingency.
 *
 * The PRIMARY seam for the LIGHT first-launch fix. ns_nk_republish_ecb_live redirects the
 * scheduler-launch resume PC [KDP+0x648] (and the CB launch fields) arena→static, but its
 * existing call site is the twi PROGRAM-trap handler (ppc-execute.cpp:248) — which runs AFTER
 * the NK scheduler already read [KDP+0x648] (lwz r10,0x648 @0x503113fc), launched via bctr into
 * the un-relocated arena vector 0x6806e8c0, and trapped (PROGRAM#1 entry=0 → NK debugger poll).
 * Calling the SAME republish from a decode-cache block-entry hook that spans the NK CB-init seam
 * (0x503109ec / reloc 0x00f109ec) — which executes AFTER the writer 0x503107fc seeds [KDP+0x648]
 * and BEFORE the reader 0x503113fc consumes it — wins the race, so the launch resumes into the
 * patched static twin and never traps.
 *
 * Re-uses ns_nk_republish_ecb_live wholesale; its s_done one-shot + forge-ECB-built guard make
 * the early call monotonic and safe (if its guards are not yet ready it no-ops and the trap-seam
 * call remains a graceful fallback == current behavior). Stop-rule #6: derived, not forged. */
int ns_m18_light_early_armed(void)
{
	if (!MachineFrontierGate("NS_M18_LIVE_KDP")) return 0;
	if (!NkSupervisorEnabled()) return 0;
	if (MachineHeavy68kEnabled()) return 0;
	return 1;
}

void ns_m18_light_early_redirect(uint32_t block_pc, int block_size, uint32_t sdr1)
{
	static bool s_fired = false;
	if (s_fired) return;
	/* Block-SPAN check (the seam may not be a block start) — mirror dtrace_block_has_target.
	 * Match both the static (0x503109ec) and NK-reloc (0x00f109ec) forms; the NK runs reloc. */
	const uint32_t lo = block_pc;
	const uint32_t hi = block_pc + (uint32_t)block_size * 4u;   /* exclusive */
	const bool spans = (0x503109ecu >= lo && 0x503109ecu < hi) ||
	                   (0x00f109ecu >= lo && 0x00f109ecu < hi);
	if (!spans) return;
	s_fired = true;
	ns_nk_republish_ecb_live(sdr1);
	fprintf(stderr, "[LIGHT-68K] early redirect: NK CB-init seam reached "
	        "(block %08x..%08x) — republished/redirected before scheduler reads [KDP+0x648]\n",
	        lo, hi);
}

/* NS_M18 dr68k=0 fix — Part-1 (the EDP VALUE), gated NS_M18_LIVE_KDP (default-ON for NewWorld via MachineFrontierGate; `=0` opts out).
 *
 * The proven root: the launch reads blue's r3 from CB.FaultSrcR3 (ECB+0x194) at
 * `0x50313c5c lwz r3,0x94(r6)`. The guest producer InitEmulator
 * (`0x503109a0 stw r12,0x94(r11)`, r11=blue's LIVE CB 0x1fdff100) writes that cell, but
 * r12 ← ConfigInfo.LA_EmulatorData = guest [0x30a4] = the host-prefilled FORGE EDP
 * (KERNEL_DATA_BASE+0x1000 = 0x68fff000). So the producer builds blue's CB at the LIVE
 * address yet primes it with the FORGE value (= the banked-NO-GO bypass). A whole-ROM
 * scan found NO guest instruction that writes [0x30a4] (FINDINGS-part1-repin.md §Q1), so
 * correcting that host-prefilled input once, before InitEmulator reads it, is honest and
 * survives to the read.
 *
 * Seam: the live mtspr-SDR1 store. The register evidence pins the ordering — at the
 * InitEmulator store r8 already holds the live EDP 0x1fdff000 (= live_kdp+0x1000), which
 * is only derivable once SDR1 is live → the live SDR1-set precedes InitEmulator. Here we
 * repin [0x30a4] = live EDP (derived from this very SDR1), so InitEmulator's own store
 * lands the LIVE EDP in blue's live CB+0x194. The GUEST does its own write — Stop-rule #6
 * clean (derived, never a forged constant). Part-2 (the non-destructive republish) then
 * defends that value from the forge->live memcpy clobber.
 *
 * Gated newworld + NS_M18_LIVE_KDP; one-shot on the first LIVE (non-forge) SDR1; opt-out =
 * default-OFF → byte-identical (no write). */

/* B2 step 2 (HEAVY/LLE) - per-twi-trap launch-CB propagation. Called from the twi-trap
 * handler (ppc-execute.cpp) for every arena-window twi. The arena emulator's slot-0 KCall
 * resumes via ReturnFromException, which reads the LIVE CB (live_ecb+0x100, FaultSrcPC=entry
 * 0x6806e8b0) -> re-resumes the entry -> twi -> loop. The producer e904 RUNS every loop and
 * writes the CONTINUATION (0x6806e964) + R3/R4 into the EDP CB (LA_EmulatorData+0x100 =
 * 0x68fff100), but RFE reads the SEPARATE live copy. Fix: COPY e904's launch fields from the
 * EDP CB into the live CB RFE reads - do NOT repoint [KDP-0x14] (that is the UNIVERSAL
 * exception-save base; repointing it corrupts saves of any DEC/EXT during e904 -> faults).
 * Self-timed via the EDP-populated gate: PROGRAM#1 (idle, pre-e904, EDP=0) -> no copy ->
 * resumes the entry to run e904; PROGRAM#2+ (entry, post-e904) -> copy -> RFE resumes the
 * continuation -> loop breaks. Charter-faithful (propagates the producer's own output).
 * Cited by the step-2 re-ground recon (e904 store 0x6806e938 16.97M hits; RFE r6=[KDP-0x14]
 * @0x50313d50; EDP [+0x184] 0->0x6806e964). Cheap: cached HEAVY gate + arena window + reads;
 * once copied the loop breaks so the storm ends. */
extern "C" uint64_t ns_m18_natmem_emu_topup(uint32_t lo, uint32_t hi); // B2 step 5 (impl: main_unix.cpp)

struct NsChrpRelocatedEntryState {
	bool resolved, requested_on, requested_off, unsupported_lane;
	bool terminal_emitted;
	NsChrpRelocatedEntryController controller;
};
static NsChrpRelocatedEntryState g_ns_chrp_relocated_entry = {};

static void ns_chrp_relocated_entry_terminal(void)
{
	NsChrpRelocatedEntryState &s = g_ns_chrp_relocated_entry;
	if (!s.requested_on)
		return;
	NsChrpRelocatedEntryWriteOnce(s.controller.receipt,&s.terminal_emitted,stderr);
}

void ns_chrp_relocated_entry_arm(int canonical_route)
{
	NsChrpRelocatedEntryState &s = g_ns_chrp_relocated_entry;
	if (s.resolved)
		return;
	s.resolved = true;
	const char *value = getenv("NS_CHRP_TRANSITION_RECEIPT");
	s.requested_on = value && strcmp(value, "1") == 0;
	s.requested_off = value && strcmp(value, "0") == 0;
	s.unsupported_lane = canonical_route != 0;
	s.controller.reset(s.requested_on ? NS_CHRP_RELOCATED_ON :
	        s.requested_off ? NS_CHRP_RELOCATED_OFF : NS_CHRP_RELOCATED_DISABLED,
	        s.unsupported_lane);
	if (s.requested_on) {
		atexit(ns_chrp_relocated_entry_terminal);
		if (s.unsupported_lane) {
			fprintf(stderr, "[CHRP-RELOCATED-ENTRY] state=REFUSED reason=canonical-lane-unsupported\n");
			fflush(stderr);
		}
	} else if (s.requested_off && s.unsupported_lane) {
		fprintf(stderr, "[CHRP-RELOCATED-ENTRY] state=OFF_REFUSED reason=canonical-lane-unsupported\n");
		fflush(stderr);
	}
}

static uint32_t ns_chrp_relocated_read32(uint32_t addr, void *)
{
	return ReadMacInt32(addr);
}

void ns_chrp_relocated_entry_observe(uint32_t block_pc,
                                     uint32_t r4_processor_info,
                                     uint32_t r9_hwinfo,
                                     enum NsChrpRelocatedLane lane)
{
	NsChrpRelocatedEntryState &s = g_ns_chrp_relocated_entry;
	if ((!s.requested_on && !s.requested_off) || s.unsupported_lane ||
	    !TrampolineLoaderRan() || !TrampolineLoaderActiveRomIsExactV0227())
		return;
	const uint32_t base = TrampolineRomVirt();
	const uint32_t expected = base ? base + 0x310000u : 0;
	if (!expected || block_pc != expected)
		return;

	/* OFF performs no reads in this observer. The functional Hnfo publisher may
	 * still read its records on the cached-interpreter path. */
	const bool first_later = s.controller.observe(block_pc,r4_processor_info,r9_hwinfo,
	        base,expected,(unsigned)lane,RAMSize,ns_chrp_relocated_read32,NULL);
	if (first_later && s.requested_on && s.controller.receipt.observed &&
	    (!s.controller.receipt.first.r4_valid || !s.controller.receipt.first.r9_valid)) {
		fprintf(stderr, "[CHRP-RELOCATED-ENTRY] state=REFUSED pc=%08x lane=%s r4=%08x "
		        "r9=%08x r4_refusal=%08x r9_refusal=%08x\n", block_pc,
		        NsChrpRelocatedLaneName(lane), r4_processor_info, r9_hwinfo,
		        s.controller.receipt.first.r4_refusal,s.controller.receipt.first.r9_refusal);
		fflush(stderr);
	}
	/* Exact entry is the primary later fact even when record content diverges. */
	if (first_later)
		ns_chrp_transition_later_from_glue();
}

/* The Trampoline passes a pointer to its completed NKHWInfo record in r9 when
 * it enters NKBuiltinInit. v02.13's measured RTAS-present branch copies that
 * 0xc0-byte record to live KDP+0xc20; later layouts place it in their IRP.
 * Retain the producer's pointer at the only ABI-owned seam for the existing
 * DT/UIT publication path instead of guessing a version-specific claimed-memory
 * address. The exact entry is derived from the staged ROM base, and malformed/
 * out-of-RAM records are refused without publication. */
void ns_m18_capture_trampoline_hwinfo(uint32_t block_pc,
					 uint32_t r3_config_info,
                                     uint32_t r4_processor_info,
					 uint32_t r5_system_info,
                                     uint32_t r9_hwinfo)
{
	// Latch once on the CPU thread; do not turn this existing block-entry hook
	// into a repeated getenv, or let unrelated cached records suppress the stop.
	static const bool producer_only = NewWorldRamProducerProbeRequested();
	ns_ram_producer_capture_trampoline_hwinfo_impl(
	    block_pc, r3_config_info, r4_processor_info, r5_system_info, r9_hwinfo,
	    producer_only, RAMBase, RAMSize, TrampolineLoaderRan(),
	    TrampolineRomVirt(), TrampolineLoaderActiveRomIsExactV0228(),
	    NewWorldRamProducerProbeAllowedFor,
	    [](uint32_t addr) -> uint32_t { return ReadMacInt32(addr); },
	    [](const char *phase) { ns_boot_phase_mark(phase); },
	    &g_ns_trampoline_hwinfo, &g_ns_trampoline_processor_info);
}

/* Publish the Trampoline's completed NKProcessorInfo record to the public
 * address named by the NanoKernel's own InfoRecord header.
 *
 * v02.13 publishes a valid {version=0x0101,length=0x60} pointer at
 * forge-KDP+0xfd8, but only the PVR at that destination is present; the Ovr
 * geometry beginning at +0x10 remains zero.  Its 68k memory initializer reads
 * Ovr.PageSize through that pointer and therefore skips the large SysZone
 * allocation.  Later ROMs point at an already-complete live-KDP record.
 *
 * The source here is not reconstructed: r4 is the NKProcessorInfo pointer in
 * the Trampoline->NKBuiltinInit ABI, captured and structurally validated at the
 * exact NK entry above.  The destination, version, and length all come from
 * the guest-built InfoRecord header.  Refuse incomplete/mismatched records;
 * copy the complete producer-owned record only when the public destination is
 * missing its page geometry. */
static void ns_m18_processor_info_publish(void)
{
	if (g_ns_processor_info_published || !ns_m18_irp_alias_enabled() ||
	    !g_ns_trampoline_processor_info)
		return;

	const uint32 forge_kdp = (uint32)KernelDataAddr;
	const uint32 public_info = ReadMacInt32(forge_kdp + 0xfd8u);
	const uint32 version_length = ReadMacInt32(forge_kdp + 0xfdcu);
	const uint16 version = (uint16)(version_length >> 16);
	const uint16 length = (uint16)version_length;
	/* v02.13's published InfoRecord contract is exact and measured.  Do not
	 * dereference an arbitrary guest-built pointer or silently generalize this
	 * treatment to a different record shape. */
	if (public_info != 0x5fffef60u || version != 0x0101u || length != 0x60u ||
	    g_ns_trampoline_processor_info > RAMSize ||
	    RAMSize - g_ns_trampoline_processor_info < length) {
		if (public_info != 0 &&
		    (public_info != 0x5fffef60u || version != 0x0101u || length != 0x60u))
			g_ns_processor_info_not_applicable = true;
		return;
	}

	const uint32 source_pvr =
	        ReadMacInt32(g_ns_trampoline_processor_info + 0x00u);
	const uint32 source_page =
	        ReadMacInt32(g_ns_trampoline_processor_info + 0x10u);
	const uint32 public_pvr = ReadMacInt32(public_info + 0x00u);
	const uint32 public_page = ReadMacInt32(public_info + 0x10u);
	if (!source_pvr || source_page < 0x1000u || source_page > 0x10000u ||
	    (source_page & (source_page - 1u)) != 0 ||
	    (public_pvr && public_pvr != source_pvr))
		return;
	if (public_page == source_page) {
		g_ns_processor_info_published = true;
		return;
	}
	if (public_page != 0)
		return;

	for (uint32 off = 0; off < length; off += 4u)
		WriteMacInt32(public_info + off,
		              ReadMacInt32(g_ns_trampoline_processor_info + off));
	if (ReadMacInt32(public_info + 0x00u) != source_pvr ||
	    ReadMacInt32(public_info + 0x10u) != source_page)
		return;

	g_ns_processor_info_published = true;
	fprintf(stderr, "[PROCINFO-PUB] Trampoline r4 %08x -> public NKProcessorInfo "
	        "%08x (v=%04x len=%u): PVR=%08x PageSize=%08x PASS "
	        "[producer-owned record, no synthesized fields]\n",
	        g_ns_trampoline_processor_info, public_info, version,
	        (unsigned)length, source_pvr, source_page);
	fflush(stderr);
}

/* R3a Piece 2 (Leg alpha; #201 / #215 / #212 / PR #211) — NS_M18_DTBASE_PROPAGATE, default-ON NewWorld
 * (MachineFrontierGate; opt-out NS_M18_DTBASE_PROPAGATE=0). Flipped 2026-07-17 (I): it is a proven
 * FAITHFUL producer that is NECESSARY on the NewWorld/HEAVY path (unbacked -> SIGSEGV; s352 measured it
 * necessary-not-sufficient for the R1/#201 connect wall), so it should not depend on the boot profile.
 * paravirtual/8.6 is untouched (MachineFrontierGate returns false there). The DTBASE-off reference is the
 * drift-gate heavy-baseline, which now pins NS_M18_DTBASE_PROPAGATE=0 explicitly.
 *
 * Propagate the Trampoline's OWN computed DeviceTreeBase from its Hnfo to
 * the FORGE Hnfo cell the 68k OF->NR importer 0x50044740 actually reads
 * ([0x68ff4f04] via accessor 0x500444b8: movea.l $68ffefd0.l,a4; move.l $4(a4)).
 * See the Piece-1 comment in the NW-TRAMP block (Option A) for the full WHY and the
 * measured coherence split (live [0x1fdf4f04]=0x6400000c vs forge [0x68ff4f04]=NIL).
 *
 * SEAM: called from the arena-emulator twi trap (ns_m18_heavy_resume_redirect),
 * which fires AFTER NK cold-init has published the live DeviceTreeBase and long
 * BEFORE the 68k System's OF->NR importer runs. One-shot on success (guarded on the
 * forge cell already carrying the live value). Cheap: cached gate + two reads per twi
 * until it succeeds, then a no-op.
 *
 * Hnfo sources: prefer the later-ROM copy at live_kdp-0x9100 when it validates.
 * If that copy is absent, use the structurally validated producer pointer
 * captured from NKBuiltinInit r9. The forge destination remains the exact
 * [0x68ffefd0] cell dereferenced by the 68k importer.
 *
 * FAITHFUL (NOT a forge): copies the producer's live output to where the consumer
 * reads it — same CFGINFO-MIRROR / live<->forge reconciliation class as
 * ns_nk_republish_ecb_live. With Piece 1 (Option A) making 0x6400000c resolve to the
 * REAL tree, this hands the importer a valid non-NIL pointer to real node content. No
 * hand-authored NR node, no fabricated tree bytes, no scalar forge. Stop-rule #6 clean
 * (value is DERIVED from the live Hnfo, never a forged constant). */
static void ns_m18_dtbase_propagate(uint32_t sdr1)
{
	/* The arena resume seam calls this hundreds of thousands of times. Preserve
	 * the default-aware frontier semantics, but resolve the immutable gate once. */
	static const bool s_enabled = MachineFrontierGate("NS_M18_DTBASE_PROPAGATE");
	if (!s_enabled) return;   // default-ON NewWorld (opt-out =0); paravirtual/8.6 untouched
	if (g_nw_dtbase_done && g_nw_uit_done) return;
	const uint32 forge_hnfo = ReadMacInt32(0x68ffefd0);      // NKHWInfo ptr slot -> forge Hnfo base
	if (forge_hnfo == 0) return;                             // ptr slot not yet seeded
	const uint32 live_kdp = ns_nk_live_kdp_base(sdr1);
	if (live_kdp == (uint32)KernelDataAddr) return;          // htab unset / live==forge
	uint32 live_hnfo = live_kdp - 0x9100;                    // later-ROM live NKHWInfo copy
	const char *source_kind = "live IRP copy";
	if (ReadMacInt32(live_hnfo + 0x70) != 0x486e666f) {
		live_hnfo = g_ns_trampoline_hwinfo;                    // older-ROM producer record
		source_kind = "captured Trampoline r9";
	}
	if (!live_hnfo || ReadMacInt32(live_hnfo + 0x70) != 0x486e666f)
		return;

	/* Leg beta (#281 part-2a) — UniversalInfoTableBase [+0x08], gated
	 * NS_M18_UNIVTABLE_PROPAGATE (default-OFF), independent one-shot.
	 *
	 * WHY: exactly the same live<->forge coherence split as the +0x04 leg above, one
	 * field over. The Trampoline's own machine-description builder (fn 0x00206358,
	 * runs in the interpreter during NK cold-init) appends its ProductInfo record
	 * right after the flattened device tree and publishes it at the LIVE Hnfo+0x08
	 * (measured 0x6403a7f8). The 68k machine-detect consumer (0x5000ab68) instead
	 * reads the FORGE Hnfo (0x68ff4f00), whose +0x08 still points at a DEAD scratch
	 * (0x68ff5000) that nothing ever fills -- so the merge at 0x5000ac16
	 * (a0 = *(Hnfo+0x08)) reads zeroes and ExtValid1 never gets the producer's word.
	 * This copies the producer's live output pointer to where the consumer reads it.
	 *
	 * FAITHFUL (not a forge): a POINTER propagation, same class as the +0x04 leg and
	 * ns_nk_republish_ecb_live -- the RECORD CONTENT stays whatever the Trampoline
	 * itself built. It fabricates no field. Stop-rule #6 clean.
	 *
	 * NECESSARY BUT NOT SUFFICIENT for #281: with an under-provisioned OF-CI device
	 * tree the live record is still bit-58-CLEAR (the builder is getprop-starved --
	 * see openfirmware_ci.cpp / issue #212), so wiring the consumer to it does not by
	 * itself clear the 0x500047ae park. It is the leg that lets a CORRECT record
	 * reach the consumer once the OF-CI property surface is complete; both are
	 * required. Kept as its own gate so the two legs stay independently A/B-able.
	 *
	 * The record lives at DeviceTreeBase+~0x3a7f8, inside the 0x64000000 aperture the
	 * +0x04 leg mirrors below (256 KB is already enough; 512 KB under DT_MIRROR_FULL),
	 * so the 68k side can actually read it through the NATMEM_EMU view. */
	if (!g_nw_uit_done && MachineEnvFlag("NS_M18_UNIVTABLE_PROPAGATE")) {
		const uint32 live_uit = ReadMacInt32(live_hnfo + 0x08);   // live UniversalInfoTableBase
		if (live_uit != 0) {
			const uint32 old_uit = ReadMacInt32(forge_hnfo + 0x08);
			if (old_uit == live_uit) {
				g_nw_uit_done = true;
			} else {
				WriteMacInt32(forge_hnfo + 0x08, live_uit);
				g_nw_uit_done = true;
				fprintf(stderr, "[UIT-PROP] forge Hnfo %08x: UniversalInfoTableBase[+0x08] "
				        "%08x->%08x (from %s Hnfo %08x; record built by Trampoline)\n",
				        forge_hnfo, old_uit, live_uit, source_kind, live_hnfo);
				fflush(stderr);
			}
		}
	}

	if (g_nw_dtbase_done) return;
	const uint32 live_dtb = ReadMacInt32(live_hnfo + 0x04);  // DeviceTreeBase (published by 0x503106a4)
	if (live_dtb == 0) return;                               // NK hasn't published DeviceTreeBase yet
	if (ReadMacInt32(forge_hnfo + 0x04) == live_dtb) { g_nw_dtbase_done = true; return; }  // already propagated
	const uint32 old_dtb = ReadMacInt32(forge_hnfo + 0x04);
	WriteMacInt32(forge_hnfo + 0x04, live_dtb);             // forge DeviceTreeBase := live (the 68k reader's cell)
	/* Belt-and-suspenders: re-mirror the aliased 0x64000000 region into the 68k
	 * (NATMEM_EMU) view (idempotent with Piece 1's explicit alias; both are
	 * mach_vm_remap copy=FALSE shared, so both point at the real tree pages).
	 * Hnfo+0x08 is UniversalInfoTableBase, not DeviceTreeEnd; never use or overwrite
	 * it for tree sizing. Under NS_M18_DT_MIRROR_FULL (default-OFF), mirror the same
	 * configured 512 KB aperture as Piece 1 so it covers the measured driver-augmented
	 * tree (end 0x6404703c) instead of the fixed
	 * 256 KB that under-sizes it and SIGSEGVs the DR PEF relocation loop at 0x64040000
	 * (see the dtb_size aperture note above + docs/planning/newsheep/2026-07-11-
	 * closure-breadth-fix.md). #201/#212/#194. */
	const uint32 dt_hi = 0x64000000u +
		(MachineEnvFlag("NS_M18_DT_MIRROR_FULL") ? 0x00080000u : 0x00040000u);
	ns_m18_natmem_emu_topup(0x64000000u, dt_hi);
	g_nw_dtbase_done = true;
	fprintf(stderr, "[DTBASE-PROP] forge Hnfo %08x: DeviceTreeBase[+0x04] %08x->%08x  "
	        "(from %s Hnfo %08x; 0x6400000c aliased to real tree "
	        "by Piece 1 Option A; UniversalInfoTableBase[+0x08] now=%08x -- propagated only "
	        "under NS_M18_UNIVTABLE_PROPAGATE, see leg beta above)\n",
	        forge_hnfo, old_dtb, live_dtb, source_kind, live_hnfo,
	        ReadMacInt32(forge_hnfo + 0x08));
	fflush(stderr);
}

/* #336 / Issue #52: bridge the NewWorld software-interrupt mailbox across the
 * split EmulatorData pages created by NewSheep's arena-relocated 68k emulator.
 *
 * VERIFIED ownership and protocol:
 *   - the ROM producer writes ContextBlock.EDPOffsetSWIRelated at forge
 *     EDP+0x1c8 (0x0ae0 on the measured 9.0.1 ROM);
 *   - NK SetEvent uses the live EDP, writes the active priority to +0x1d0,
 *     and writes the EventGroup ID at EDP+[producer offset]+4*priority;
 *   - the relocated DR reads those fields through forge EDP;
 *   - MPWaitForEvent acknowledges and clears the LIVE mailbox itself; that
 *     guest-authored zero level must also reach forge before the DR resumes or
 *     the emulator will replay the stale software interrupt after lowering IPL.
 *   - exact v02.13 has no +0x1c8 table offset: NK SetEvent publishes the full
 *     EventGroup ID directly at live +0x1d0, and the DR tests that whole word.
 *
 * A whole-page alias is a measured no-go because address-bearing CB fields must
 * remain divergent. These helpers transport only the later producer's offset
 * and two active address-independent words, or v02.13's one direct word. No
 * timer, interrupt, callback, priority, or EventGroup ID is synthesized. The
 * bridge is co-gated with the native-display path which requires it; gate-off
 * and paravirtual boots remain untouched. */
static bool ns_m18_swi_mailbox_enabled(void)
{
	static const bool enabled =
		MachineProfileIsNewWorld() && MachineNativeDisplayEnabled();
	/* #331: do not defer mailbox coherence until VideoDriverOwnsVBL(). The
	 * disk ATI PEF enters TimeManagerLib before installing its VSL/ISR. In the
	 * exact gate-off arm an earlier NK-produced SWI remains split from the
	 * relocated DR and the native Time Manager service never executes, so
	 * requiring VSL ownership withholds the coherence needed to reach that
	 * ownership transition. Enabling transport is safe before VSL:
	 * publish_layout() still waits for the ROM-produced, aligned in-page table
	 * offset, and deliver() still copies only the live NK-produced level and
	 * EventGroup ID. No pre-driver event is invented. */
	return enabled;
}

int ns_m18_swi_mailbox_is_enabled(void)
{
	return ns_m18_swi_mailbox_enabled() ? 1 : 0;
}

static bool ns_m18_swi_mailbox_bases(uint32 sdr1, uint32 *forge_edp,
	                                  uint32 *live_edp)
{
	if (!ns_m18_swi_mailbox_enabled())
		return false;
	const uint32 live_kdp = ns_nk_live_kdp_base(sdr1);
	if (!live_kdp || live_kdp == (uint32)KernelDataAddr)
		return false;
	*forge_edp = (uint32)KernelDataAddr + 0x1000u;
	*live_edp = live_kdp + 0x1000u;
	return true;
}

static bool ns_m18_swi_table_offset_valid(uint32 off)
{
	/* MPSetSWIEvent accepts priorities 1..8; index zero is not an active
	 * priority, so the base plus nine words must fit inside EmulatorData. */
	return off >= 0x200u && (off & 3u) == 0 &&
	       off <= 0x1000u - 9u * sizeof(uint32);
}

static bool ns_m18_swi_mailbox_is_v0213(void)
{
	/* The exact admitted v02.13 image has a direct SWI word, not the later
	 * priority/table schema. Keep this identity check beside the transport so
	 * an unknown ROM with a zero +0x1c8 is never silently reinterpreted. */
	return RomCompatIsV0213();
}

void ns_m18_swi_mailbox_publish_layout(uint32 sdr1)
{
	if (ns_ct_on()) ns_ct_hit(NS_CT_K7_VISIT, 0);
	/* #1620 T1a: once the one-page redirect is active the forge and live EDP cells are the
	 * same bytes, so this forge<->live mailbox copier must not run (it would zero-then-
	 * restore the live +0x1d0 level). Skipped and counted. */
	if (ns_edp_redirect_live_edp != 0) {
		ns_edp_redirect_copier_skip[NS_EDP_COPIER_SWI_LAYOUT]++;
		if (__builtin_expect(ns_wp3_trap_latch(), false))
			ns_wp3_trap_latch_mark(ns_wp3_trap_latch_state(), sdr1, NS_TRAP_LATCH_SWI_LAYOUT);
		return;
	}
	uint32 forge_edp, live_edp;
	if (!ns_m18_swi_mailbox_bases(sdr1, &forge_edp, &live_edp)) {
		if (__builtin_expect(ns_wp3_trap_latch() && !ns_m18_swi_mailbox_enabled(), false))
			ns_wp3_trap_latch_mark(ns_wp3_trap_latch_state(), sdr1, NS_TRAP_LATCH_SWI_LAYOUT);
		return;
	}
	if (ns_m18_swi_mailbox_is_v0213()) {
		if (__builtin_expect(ns_wp3_trap_latch(), false))
			ns_wp3_trap_latch_mark(ns_wp3_trap_latch_state(), sdr1, NS_TRAP_LATCH_SWI_LAYOUT);
		return; /* v02.13 has no producer offset or event-slot table */
	}

	const uint32 off = ReadMacInt32(forge_edp + 0x1c8u);
	if (!off)
		return; /* the authentic ROM producer has not run yet */
	if (!ns_m18_swi_table_offset_valid(off)) {
		static bool warned = false;
		if (!warned) {
			warned = true;
			fprintf(stderr, "[SWI-MAILBOX] STOP: producer offset %08x is not an "
			        "aligned eight-slot in-page table\n", off);
		}
		return;
	}

	const uint32 old = ReadMacInt32(live_edp + 0x1c8u);
	if (ns_ct_on()) ns_ct_cmp(NS_CT_K7_COPY, 0, live_edp + 0x1c8u, old == off, old, off);
	if (old == off) {
		if (__builtin_expect(ns_wp3_trap_latch(), false))
			ns_wp3_trap_latch_mark(ns_wp3_trap_latch_state(), sdr1, NS_TRAP_LATCH_SWI_LAYOUT);
		return;
	}
	WriteMacInt32(live_edp + 0x1c8u, off);
	if (__builtin_expect(ns_wp3_trap_latch(), false))
		ns_wp3_trap_latch_mark(ns_wp3_trap_latch_state(), sdr1, NS_TRAP_LATCH_SWI_LAYOUT);
	fprintf(stderr, "[SWI-MAILBOX] layout forge->live: producer offset "
	        "%08x copied from %08x to %08x\n",
	        off, forge_edp + 0x1c8u, live_edp + 0x1c8u);
	fflush(stderr);
}

void ns_m18_swi_mailbox_deliver(uint32 sdr1)
{
	/* #1620 T1a: once the one-page redirect is active the forge and live EDP cells are the
	 * same bytes, so this forge<->live mailbox copier must not run (it would zero-then-
	 * restore the live +0x1d0 level). Skipped and counted. */
	if (ns_edp_redirect_live_edp != 0) {
		ns_edp_redirect_copier_skip[NS_EDP_COPIER_SWI_DELIVER]++;
		return;
	}
	uint32 forge_edp, live_edp;
	if (!ns_m18_swi_mailbox_bases(sdr1, &forge_edp, &live_edp))
		return;
	if (ns_m18_swi_mailbox_is_v0213())
		return;

	const uint32 forge_off = ReadMacInt32(forge_edp + 0x1c8u);
	const uint32 live_off = ReadMacInt32(live_edp + 0x1c8u);
	if (!ns_m18_swi_table_offset_valid(forge_off) || live_off != forge_off)
		return; /* fail closed: never treat the fallback full ID as a level */

	/* #2927: did this delivery change the forge mailbox at all (level word or any of the
	 * eight EventGroupID slots it may retire or publish)?  Snapshot here, compare at every
	 * return below.  Reads only; pc is not in scope (the caller is the ext rfi seam). */
	struct CtMailbox {
		const bool on; const uint32 base, off; uint32 before[9];
		CtMailbox(uint32 b, uint32 o) : on(ns_ct_on()), base(b), off(o) {
			for (int i = 0; on && i < 9; ++i) before[i] = ReadMacInt32(slot(i));
		}
		uint32 slot(int i) const { return i ? base + off + 4u * i : base + 0x1d0u; }
		~CtMailbox() {
			if (!on) return;
			bool same = true;
			for (int i = 0; i < 9; ++i) same = same && ReadMacInt32(slot(i)) == before[i];
			ns_ct_cmp(NS_CT_FORGE_COPY_SWI_MAILBOX, 0, base + 0x1d0u, same, before[0],
			          ReadMacInt32(base + 0x1d0u));
		}
	} ct_mailbox(forge_edp, forge_off);
	const uint32 level = ReadMacInt32(live_edp + 0x1d0u);
	if (level > 8)
		return;
	const uint32 old_level = ReadMacInt32(forge_edp + 0x1d0u);
	/* Publish no active event until the slots below form a self-consistent
	 * snapshot. The DR cannot observe this helper mid-call on the single CPU,
	 * but zero-first also makes unexpected/corrupt live state fail closed. */
	WriteMacInt32(forge_edp + 0x1d0u, 0);
	/* MPWaitForEvent clears the consumed live slot before recomputing +0x1d0.
	 * Retire that one old slot as well as the level. If a lower-priority event
	 * remains pending, the active-slot copy below then publishes that second
	 * guest-authored ID without sweeping the eight-slot table. */
	if (old_level > 0 && old_level <= 8) {
		const uint32 old_slot = forge_off + old_level * sizeof(uint32);
		WriteMacInt32(forge_edp + old_slot,
		              ReadMacInt32(live_edp + old_slot));
	}
	if (level == 0) {
		static unsigned retire_reports = 0;
		if (old_level != 0 && retire_reports++ < 12) {
			fprintf(stderr, "[SWI-MAILBOX] retire live->forge: level=%u->0 "
			        "(guest MPWaitForEvent acknowledgement)\n",
			        (unsigned)old_level);
			fflush(stderr);
		}
		return;
	}
	const uint32 slot = forge_off + level * sizeof(uint32);
	const uint32 event_id = ReadMacInt32(live_edp + slot);
	if (!event_id)
		return;

	WriteMacInt32(forge_edp + slot, event_id);
	WriteMacInt32(forge_edp + 0x1d0u, level);
	static unsigned reports = 0;
	if (reports++ < 12) {
		fprintf(stderr, "[SWI-MAILBOX] deliver live->forge: level=%u "
		        "EventGroupID=%08x slot=+%03x\n",
		        (unsigned)level, event_id, (unsigned)slot);
		fflush(stderr);
	}
}

void ns_m18_swi_mailbox_deliver_v0213(uint32 sdr1)
{
	/* #1620 T1a: once the one-page redirect is active the forge and live EDP cells are the
	 * same bytes, so this forge<->live mailbox copier must not run (it would zero-then-
	 * restore the live +0x1d0 level). Skipped and counted. */
	if (ns_edp_redirect_live_edp != 0) {
		ns_edp_redirect_copier_skip[NS_EDP_COPIER_SWI_DELIVER_V0213]++;
		return;
	}
	uint32 forge_edp, live_edp;
	if (!ns_m18_swi_mailbox_bases(sdr1, &forge_edp, &live_edp) ||
	    !ns_m18_swi_mailbox_is_v0213())
		return;

	const uint32 value = ReadMacInt32(live_edp + 0x1d0u);
	const uint32 old = ReadMacInt32(forge_edp + 0x1d0u);
	if (old == value)
		return;
	WriteMacInt32(forge_edp + 0x1d0u, value);
	static unsigned reports = 0;
	if (reports++ < 12) {
		fprintf(stderr, "[SWI-MAILBOX] v02.13 direct live->forge: %08x->%08x "
		        "(%s)\n", old, value, value ? "guest SetEvent" : "guest retirement");
		fflush(stderr);
	}
}

enum NsResumeLedgerField {
	NS_RESUME_CALLS,
	NS_RESUME_ELIGIBLE,
	NS_RESUME_CONT_ZERO,
	NS_RESUME_CB_ALREADY,
	NS_RESUME_CB_COPIES,
	NS_RESUME_RESET_BOTH_EQUAL,
	NS_RESUME_RESET_WRITES,
	NS_RESUME_LEDGER_FIELDS
};
static_assert(NS_RESUME_LEDGER_FIELDS == NS_PHASE_RESUME_COUNTERS,
	"phase ledger snapshot must cover every named resume counter");
static uint64_t g_ns_resume_ledger[NS_RESUME_LEDGER_FIELDS];

extern "C" void ns_m18_resume_counts(uint64_t out[NS_PHASE_RESUME_COUNTERS])
{
	if (!out) return;
	for (unsigned i = 0; i < NS_RESUME_LEDGER_FIELDS; i++)
		out[i] = g_ns_resume_ledger[i];
}

void ns_m18_heavy_resume_redirect(uint32_t sdr1, uint32_t trap_pc)
{
	if (ns_ct_on()) ns_ct_hit(NS_CT_K10_VISIT, trap_pc);
	static int heavy = -1;
	static int phase_ledger = -1;
	if (heavy < 0) heavy = MachineHeavy68kEnabled() ? 1 : 0;
	if (phase_ledger < 0) {
		const char *e = getenv("NS_JIT_PHASE_LEDGER");
		phase_ledger = (e && *e && strcmp(e, "0") != 0) ? 1 : 0;
	}
	if (phase_ledger) g_ns_resume_ledger[NS_RESUME_CALLS]++;
	if (!heavy) return;
	if (trap_pc < 0x68000000 || trap_pc >= 0x68100000) return;   // arena emulator window only
	const uint32 live_kdp  = ns_nk_live_kdp_base(sdr1);
	const uint32 forge_kdp = (uint32)KernelDataAddr;
	if (live_kdp == forge_kdp) return;                           // htab unset / live==forge
	if (phase_ledger) g_ns_resume_ledger[NS_RESUME_ELIGIBLE]++;
	/* First post-e904 arena ownership handoff: publish the ROM-derived SWI
	 * table offset before a later NK SetEvent uses the live context. */
	ns_m18_swi_mailbox_publish_layout(sdr1);
	/* R3a Piece 2 (Leg alpha): propagate live DeviceTreeBase -> forge Hnfo (one-shot,
	 * gated NS_M18_DTBASE_PROPAGATE default-ON NewWorld, opt-out =0). Placed before the cont==0 idle return
	 * so it runs on every twi once the htab is live, independent of the e904/CB state. */
	ns_m18_dtbase_propagate(sdr1);
	/* #290: once the live IRP exists, reconcile its guest-produced interrupt-table
	 * pointers before the relocated 68k HardwareInit consumer runs. */
	ns_m18_hwinfo_publish("pre-68k launch", sdr1);
	const uint32 live_ecb = live_kdp + 0x1000;                  // live CB base (RFE reads live_ecb+0x184/..)
	const uint32 edp_ecb  = forge_kdp + 0x1000;                 // 0x68fff000 = LA_EmulatorData (EDP CB)
	const uint32 cont = ReadMacInt32(edp_ecb + 0x184);
	if (cont == 0) {
		if (phase_ledger) g_ns_resume_ledger[NS_RESUME_CONT_ZERO]++;
		return;                                                    // e904 hasn't populated yet (idle/PROGRAM#1)
	}
	/* #284 CONFOUND FIX (reviewer catch): this guard used to `return`, which skipped
	 * EVERYTHING BELOW as well -- not just the CB copy.
	 *
	 * That is harmless while forge and live are SEPARATE pages (the values differ, so
	 * we fall through). But under NS_M18_EDP_ALIAS they are THE SAME MEMORY, so
	 * live_ecb+0x184 == edp_ecb+0x184 == cont ALWAYS, the guard fires on the first
	 * twi, and every later reconciliation step (EDP_PROPAGATE, etc.) is silently
	 * skipped. Measured: "[HEAVY-68K] launch-CB propagated" disappears from the alias
	 * run and the boot faults right after PROGRAM #2 -- with NO EXT delivered, i.e. the
	 * crash is INDEPENDENT of the interrupt path.
	 *
	 * So the alias SIGSEGV was NOT "we swapped the page under a running emulator" (my
	 * earlier reading, now retracted as unproven). It was this early return.
	 *
	 * Fix: equality means the three CB writes are REDUNDANT -- skip only those, and let
	 * the rest of the function run exactly as it does at baseline. When the pages are
	 * aliased the copy is a no-op by construction, which is the point. */
	const uint32 old_launch_pc = ReadMacInt32(live_ecb + 0x184);
	const bool cb_already = old_launch_pc == cont;
	/* The copy guard only compares FaultSrcPC. This row measures that guard,
	 * not equality of the other two CB fields when the guard skips the copy. */
	if (ns_ct_on()) ns_ct_cmp(NS_CT_K10_LAUNCH_CB, trap_pc, live_ecb + 0x184,
	                           cb_already, old_launch_pc, cont);
	if (phase_ledger)
		g_ns_resume_ledger[cb_already ? NS_RESUME_CB_ALREADY : NS_RESUME_CB_COPIES]++;
	if (!cb_already && ns_edp_redirect_live_edp != 0) {
		/* #1620 T1a: one page, so there is nothing to propagate. Under the redirect the read
		 * of edp_ecb+0x184 above already returned the live cell, so this branch should be
		 * unreachable; a non-zero skip count means some cell differs between two reads of
		 * the same page and must be investigated, not copied over. */
		ns_edp_redirect_copier_skip[NS_EDP_COPIER_LAUNCH_CB]++;
	} else if (!cb_already) {
		const uint32 old_pc = ReadMacInt32(live_ecb + 0x184);
		WriteMacInt32(live_ecb + 0x184, cont);                                    // FaultSrcPC: entry -> continuation
		WriteMacInt32(live_ecb + 0x194, ReadMacInt32(edp_ecb + 0x194));           // R3 (EmulatorData)
		WriteMacInt32(live_ecb + 0x19c, ReadMacInt32(edp_ecb + 0x19c));           // R4 (dispatch table)
		fprintf(stderr, "[HEAVY-68K] launch-CB propagated: live FaultSrcPC %08x->%08x "
		        "(producer continuation from EDP CB) - RFE resumes the continuation, loop breaks\n",
		        old_pc, cont);
	}
	if (__builtin_expect(ns_wp3_trap_latch(), false))
		ns_wp3_trap_latch_mark(ns_wp3_trap_latch_state(), sdr1, NS_TRAP_LATCH_LAUNCH_CB);

	/* S3 M1-convergence A/B (NS_M18_EDP_PROPAGATE, default-OFF, flip-last, gate-off byte-identical).
	 * The cold-entry e904 writes the EDP body mode-state (+0x140/+0x144/+0x14c/+0x154) at the FORGE
	 * base (0x68fff000); the context cell (+0x400) is populated at forge too. But the NK reads the
	 * LIVE EDP (0x1fdff000), which the one-shot ns_nk_republish_ecb_live copied BEFORE e904 ran
	 * (so the live body stays empty = the measured forge-vs-live split). This propagates those
	 * fields forge->live at the SAME post-e904 seam as the CB propagation above, so the NK's
	 * MixedMode RunAlternateContext (KCall#1) reads a populated live context.
	 * A/B FALSIFIER (the (a)-vs-(b) discriminator): does this CLEAR 0x10066722 — KCall#1 no longer
	 * reject-loops + [task+0xf4] written + boot advances past 0x50319df8? If YES => convergence is
	 * sufficient (a). If NO (wall persists, [task+0xf4] still 0) => the per-task register step is
	 * SEPARATELY owed (b). Faithful: copies the producer's (e904) forge output to where the NK
	 * reads — same pattern as the CB propagation; NO forge-base relocation, no poke. */
	/* This seam runs for every arena-emulator PROGRAM trap (~600k times in a
	 * Finder boot). All environment configuration is fixed before emulation, so
	 * resolve its four experiment/alias gates once rather than taking libc's
	 * getenv lock on every resume. */
	static const bool s_edp_propagate = MachineEnvFlag("NS_M18_EDP_PROPAGATE");
	static const bool s_warm_entry = MachineEnvFlag("NS_M18_WARM_ENTRY");
	static const bool s_lowmem_alias = MachineEnvFlag("NS_M18_LOWMEM_ALIAS");
	static const bool s_irp_alias = MachineEnvFlag("NS_M18_IRP_ALIAS");
	if (s_edp_propagate) {   // pure-env DEFAULT-OFF (flip-last); MachineFrontierGate defaults ON for NewWorld
		static const uint32 edp_off[] = { 0x140u, 0x144u, 0x14cu, 0x154u, 0x400u };
		for (unsigned i = 0; i < sizeof(edp_off)/sizeof(edp_off[0]); i++)
			WriteMacInt32(live_ecb + edp_off[i], ReadMacInt32(edp_ecb + edp_off[i]));
		fprintf(stderr, "[EDP-PROPAGATE] EDP body mode-state+context forge->live: "
		        "+0x140=%08x +0x144=%08x +0x14c=%08x +0x154=%08x +0x400=%08x\n",
		        ReadMacInt32(live_ecb + 0x140), ReadMacInt32(live_ecb + 0x144),
		        ReadMacInt32(live_ecb + 0x14c), ReadMacInt32(live_ecb + 0x154),
		        ReadMacInt32(live_ecb + 0x400));
		fflush(stderr);
	}

	/* B2 step 3 (HEAVY/LLE) - 68k reset-vector RE-SEED at the launch seam.
	 * The RESET continuation (0x6806e9b4/e9b8: li r24,0; lwz r1,0(r24); lwz r24,4(r24))
	 * reads the 68k reset SSP/PC from ABSOLUTE low-mem [0]/[4]. The producer seeds those
	 * early (rom_patches.cpp:777-780: guest[4]=ROMBase+0x2a, guest[0]=0x00100000), but the
	 * PPC exception-vector-table install (guest 0x0159c3b8: copy 0x3000 bytes from arena
	 * phys 0x00f00000 -> low-mem [0..0x3000]) overwrites them before the continuation runs:
	 * low-mem [0]/[4] is shared real estate (PPC vector page at phys 0 vs the 68k reset
	 * vectors). This propagation event fires AFTER that copy and immediately BEFORE the
	 * RESET continuation reads, so re-establish the producer's OWN values here (PC derived
	 * from ROMBase; SSP = the producer's documented 1MB reset SSP). Faithful (producer-owned
	 * values, not fabricated - Stop-rule #6); same one-shot HEAVY gate.
	 * STOPGAP, not the fix: the real Mac's 68k emulator reads low-mem through its own MMU
	 * context (EA 0 -> 68k RAM, not phys 0). Our arena emulator direct-addresses (identity
	 * EA -> phys 0 = the PPC NanoKernel vector page), so this re-seed only patches the [0]/[4]
	 * cells; the systemic fix is the EA-0 -> 68k-RAM regime change (step-4: per-block RMEMBASE
	 * swap to a NATMEM_EMU whose low-mem page is distinct from the PPC vector page; de-risked
	 * by src/machine/test_emu_lowmem_alias.cpp). Once that lands this re-seed becomes a no-op
	 * and should be removed.
	 *
	 * ⚠ STATUS, 2026-09-10 (#1277): step-4 DID land (PR #9, per-block RMEMBASE swap) and was
	 * then UN-LANDED 48 hours later by NS_M18_LOWMEM_COHERENT (PR #33), which shares the page
	 * again to keep [0x478] visible to the PPC reader. So this "stopgap" has been load-bearing
	 * for four months and is not close to becoming a no-op. The two arrangements are the two
	 * poles of a documented oscillation -- each one's failure mode is the other one's reason
	 * for existing -- and NEITHER is correct: real hardware puts 68k low-mem and the PPC vector
	 * page on DIFFERENT PHYSICAL FRAMES (QEMU oracle: x/4wx 0 vs xp/4wx 0 disagree). Do not
	 * "fix" this by flipping the gate; see docs/newworld-boot/LOWMEM-ADDRESSING-GRAVEYARD.md,
	 * especially graveyard entry G1 (any address-range split is physically impossible on this
	 * host -- built and measured, issue #42). Verified-by recon: writer (producer rom_patches + clobber
	 * 0x0159c3b8) AND reader (continuation 0x6806e9b4/e9b8) reconciled. */
	/* S2b.1 (#101 continuation-entry): WARM-ENTRY gate. Default OFF => reset PC =
	 * ROMBase+0x2a (cold in-place StartBoot, byte-identical). NS_M18_WARM_ENTRY=1 =>
	 * ROMBase+0xb4 so the first 68k PC is 0x500000b6 (WARM/post-OF entry). This is the
	 * authoritative last writer of [4] before the RESET continuation reads it. */
	const bool warm_entry = s_warm_entry;
	const uint32 reset_68k_pc  = (uint32)ROMBase + (warm_entry ? 0xb4 : 0x2a); // rom_patches.cpp:792 (cold) / 0xb4 warm
	const uint32 reset_68k_ssp = 0x00100000;               // rom_patches.cpp:794-795 (producer SSP)
	const uint32 old0 = ReadMacInt32(0), old4 = ReadMacInt32(4);
	if (phase_ledger && old0 == reset_68k_ssp && old4 == reset_68k_pc)
		g_ns_resume_ledger[NS_RESUME_RESET_BOTH_EQUAL]++;
	/* A same-binary Photoshop 2+2 tested skipping these stores when both values
	 * were already equal. It removed about 3.8M writes per launch but timing was
	 * flat and pair direction reversed, proving these raw reconciliation stores
	 * do not own the sampled JIT invalidation cost. Keep the required historical
	 * writes unconditional; do not revive a skip without a different mechanism. */
	/* #1621 S1a: activation seam (first HEAVY 68k resume, NK map live). */
	if (__builtin_expect(ns_s1_requested != 0, 0))
		ns_s1_try_activate();
	/* #1858 NS_LOWMEM_ZERO_CANONICAL (NewWorld default-on, =0 off): once the ROM's own post-reset
	 * producer has stored ROMBase+0x10000 at $0/$4, store what hardware holds at $0
	 * (0xFFC10000) and stop re-seeding the reset SSP/PC, which only the one-shot
	 * reset continuation reads; $4 keeps the ROM's ROMBase+0x10000, which reads the
	 * same ROM bytes as hardware's.  Real Macs keep 68k low-mem and the PPC vector
	 * page on different frames, so they have no such reseed; ours exists only
	 * because the two share a page.  Unarmed: the historical stores, byte-identical.
	 * Limits (0xFFC00000 is served by the existing 68k ROM shadow and the guest's
	 * DBAT0 alias, not by anything this adds; the continuation is assumed not to
	 * re-run) and the measured reason for $4: ns_lowmem_zero_canonical.h. */
	/* Requires NS_EXTFS_DISK_UNIT62 (#1909): the System's Shut Down .EDisk drive-queue walk
	 * dereferences the Unit Table entry of every drive with no nil check, and for ExtFS's
	 * drive (refNum -63) an empty unit 62 makes it read through [$0] as a pointer.  With the
	 * hardware word there it crashed at shutdown 3/3 (PR #2062).  The dependency is resolved
	 * in MachineConfig (machine_profile.cpp), so this reader and CONFIG-FP both see the
	 * effective value; the note below only says why it is off.  Plain terms: only give
	 * address 0 the real Mac's value once nothing in the emulator still falls through to it. */
	static const bool s_lowmem_zero_canonical = MachineFrontierGate("NS_LOWMEM_ZERO_CANONICAL");
	static bool s_lowmem_zero_announced = false;
	if (__builtin_expect(!s_lowmem_zero_announced, 0)) {
		s_lowmem_zero_announced = true;
		if (!s_lowmem_zero_canonical && !MachineFrontierGate("NS_EXTFS_DISK_UNIT62"))
			fprintf(stderr, "[LOWMEM-ZERO] off: NS_LOWMEM_ZERO_CANONICAL follows NS_EXTFS_DISK_UNIT62, "
			        "which resolved off (#1909 .EDisk walk reads [0]) (#1858)\n");
	}
	/* Latch and receipt counter are per guest boot: g_ns_lowmem_zero_latched, cleared by
	 * SheepResetNewWorldBootLatches() on a same-PID Restart (why: at its definition).
	 * Suspended by the unit-62 tick when it refuses the install on VM on (rom_patches.cpp):
	 * from then on this seam writes the historical reset SSP/PC again, byte-identical to
	 * the unarmed path. */
	const bool lowmem_zero_armed = s_lowmem_zero_canonical && ns_lowmem_zero_suspended == 0;
	const NsLowmemZeroAction z = NsLowmemZeroDecide(lowmem_zero_armed, &g_ns_lowmem_zero_latched,
	                                                old0, (uint32)ROMBase, reset_68k_ssp);
	/* K10 is broader than these two low-memory reset words. This row only
	 * says whether this pair's prospective values change, not whether the
	 * launch context or any other reconciliation in K10 changed. */
	if (ns_ct_on()) {
		const uint32 next0 = z.write ? z.value : old0;
		const uint32 next4 = z.reseed4 ? reset_68k_pc : old4;
		const bool first_diff = old0 != next0;
		ns_ct_cmp(NS_CT_K10_RESET_WORDS, trap_pc, first_diff ? 0 : 4,
		          !first_diff && old4 == next4, first_diff ? old0 : old4,
		          first_diff ? next0 : next4);
	}
	if (z.write)
		WriteMacInt32(0, z.value);     // 68k initial SSP (or, armed and latched, the canonical word)
	if (z.reseed4)
		WriteMacInt32(4, reset_68k_pc);    // 68k reset PC
	/* Receipt: the first rewrite in full, then each power-of-two count so later
	 * RAM copies of the producer stay visible without a per-trap print. */
	if (__builtin_expect(z.rewrote, 0) &&
	    (++g_ns_lowmem_zero_rewrites & (g_ns_lowmem_zero_rewrites - 1)) == 0) {
		fprintf(stderr, "[LOWMEM-ZERO] canonical [0] %08x->%08x (ROMBase %08x + 0x10000 -> "
		        "hardware %08x + 0x10000); reset SSP/PC reseed of [0]/[4] now suppressed; "
		        "[4]=%08x kept; trap_pc=%08x rewrites=%llu (#1858)\n",
		        old0, z.value, (uint32)ROMBase, NS_LOWMEM_CANONICAL_ROMBASE,
		        old4, trap_pc, (unsigned long long)g_ns_lowmem_zero_rewrites);
		fflush(stderr);
	}
	/* #1621 S1a witness (NS_M18_BLUE_VIEW set, either value): where these two
	 * writes landed -- physical words 0/1 of the PPC vector page (the #1277
	 * collision, ~600k/boot) or the logical cells through the alias. */
	if (__builtin_expect(ns_s1_receipts != 0, 0))
		ns_s1_note_resume_write();
	if (phase_ledger) g_ns_resume_ledger[NS_RESUME_RESET_WRITES] += 2;
	/* Flood guard (diagnostics hygiene, #324 side quest): this fires on every twi that
	 * reaches this seam -- measured ~600k/boot, ~150MB of real fprintf I/O in the hot
	 * path, distorting timing. Print the first 10 verbatim (message text UNCHANGED --
	 * tools/greps depend on the prefix), then every 100,000th with a running total so
	 * the signal ("still re-seeding, how often") survives without the flood. */
	static uint64_t s_reset_reseed_count = 0;
	++s_reset_reseed_count;
	if (s_reset_reseed_count <= 10 || (s_reset_reseed_count % 100000) == 0) {
		fprintf(stderr, "[HEAVY-68K] 68k reset vectors re-seeded post-PPC-vector-copy: "
		        "[0] %08x->%08x (SSP) [4] %08x->%08x (PC) - RESET continuation gets a valid 68k PC",
		        old0, ReadMacInt32(0), old4, ReadMacInt32(4));
		if (s_reset_reseed_count > 10)
			fprintf(stderr, " [suppressed, total=%llu]", (unsigned long long)s_reset_reseed_count);
		fprintf(stderr, "\n");
	}
	if (warm_entry)
		fprintf(stderr, "[WARM-ENTRY] NS_M18_WARM_ENTRY=1: 68k reset PC retargeted to "
		        "%08x (warm/post-OF entry 0x500000b6); first 68k PC will be WARM not cold 0x5000002c\n",
		        reset_68k_pc);

	/* B2 step 5: top-up NATMEM_EMU with the NW-trampoline forge KernelMemory region
	 * [0x68fb0000..0x69010000] (sub-KDP pool, page-descriptor block, the NKHWInfo 'Hnfo'
	 * record @0x68ff4f70). Those forge maps are created DURING boot, after the early
	 * InitAll NATMEM_EMU snapshot, so the emulator (RMEMBASE=NATMEM_EMU) would fault
	 * reading them (the 68k reads Hnfo at 0x5000afb4 right after reset). This seam is
	 * after the forge maps exist and before the emulator's first Hnfo read. One-shot
	 * (same propagation gate). No-op when NATMEM_EMU wasn't built. */
	/* The normal path historically reissued this idempotent top-up on every resume.
	 * Under either context-alias gate that would immediately overwrite the more-specific
	 * alias below on the next resume, so freeze the broad shared map after its first
	 * successful construction. Gate-off retains the historical behavior. */
	const bool context_alias = s_lowmem_alias || s_irp_alias;
	bool context_alias_topped_up_now = false;
	if (!context_alias || !g_ns_context_alias_topup_done) {
		ns_m18_natmem_emu_topup(0x68fb0000u, 0x69010000u);
		g_ns_forge_topup_done = true;
		if (context_alias) {
			g_ns_context_alias_topup_done = true;
			context_alias_topped_up_now = true;
		}
	}
	/* #290 ordering is load-bearing: the broad forge top-up above includes
	 * 0x68fec000..0x68ff0000 and would overwrite an earlier logical-low alias with
	 * the page-descriptor backing. Install the context-only low alias AFTER it, while
	 * still before the relocated 68k HardwareInit reads Hnfo+0x10. Measured bad order:
	 * member sources became zero; correct order must expose physical 0x3f80 here. */
	/* The DEC seam can install this alias before the broad forge top-up above.
	 * That top-up uses VM_FLAGS_OVERWRITE and therefore replaces the alias even
	 * though ns_m18_lowmem_alias() has already latched `done`. Force exactly one
	 * reinstall when this call performed the one-shot broad top-up; later resume
	 * calls retain the cheap done-path. */
	ns_m18_lowmem_alias(context_alias_topped_up_now);
	/* #314: same ordering rule for the IRP.  The broad top-up exposes the bootstrap
	 * forge record; replace only the 68k context's IRP view with the live NK backing. */
	ns_m18_irp_alias(sdr1);
	/* #436/v02.13: its older layout has no separate IRP. Restore the exact
	 * LA_InfoRecord -> live-KDP page mapping after all producers are complete. */
	ns_m18_legacy_inforecord_alias(sdr1);
	/* #397: the public InfoRecord mapping is a distinct LA from the bootstrap IRP.
	 * Publish only after the live NK has completed the three size fields. */
	ns_m18_sysinfo_publish(sdr1);
	/* #436/v02.13: the older NK likewise names a public processor record but
	 * omits the Trampoline-produced Ovr geometry from that destination. */
	ns_m18_processor_info_publish();
}

void ns_m18_configinfo_repin_edp(uint32_t sdr1)
{
	static bool s_done = false;
	if (s_done) return;
	if (!NkSupervisorEnabled()) return;                 // newworld + NS_M18_NK_SUPERVISOR
	if (!MachineFrontierGate("NS_M18_LIVE_KDP")) return;     // default-ON for NewWorld; "0" opts out

	const uint32 live_kdp  = ns_nk_live_kdp_base(sdr1);
	const uint32 forge_kdp = (uint32)KernelDataAddr;    // NK_KDP_FORGE_BASE (0x68ffe000)
	if (live_kdp == forge_kdp) return;                  // htab unset / live==forge — wait for live SDR1

	const uint32 live_edp = live_kdp + 0x1000;          // LIVE EmulatorData == live ECB base
	const uint32 cfg_edp_slot = 0x30a4;                 // runtime ConfigInfo @0x3000, LA_EmulatorData +0xa4
	const uint32 prev = ReadMacInt32(cfg_edp_slot);
	WriteMacInt32(cfg_edp_slot, live_edp);
	s_done = true;
	fprintf(stderr, "[CONFIGINFO-EDP] live KDP=%08x: ConfigInfo[0x30a4] LA_EmulatorData "
	        "%08x->%08x (live EDP, derived from SDR1=%08x) — InitEmulator will prime "
	        "blue CB+0x194 live\n", live_kdp, prev, live_edp, sdr1);
}

/* NS_M18_EDP_PAGEMAP (default-OFF) — FAITHFUL Option-B for the EmulatorData forge/live split.
 *
 * MECHANISM VERDICT (measured, 2026-07-16): HEAVY's paged MMU does NOT walk the NK PageMap for
 * the EmulatorData page, so a real EDP PageMap descriptor would never install the PTE. Two
 * independent reasons:
 *   (1) The per-access pml consult (paged_mmu_live.cpp) classifies EA 0x68fff000 as IDENTITY:
 *       it is not inside a non-identity DBAT extent (BEPI!=BRPN), and the R-PW1 identity
 *       short-circuit means pml_translate returns pa==ea WITHOUT ever walking SDR1's HTAB.
 *       Even a correct PTE in the live page table would be bypassed for this EA.
 *   (2) More fundamentally, the actual reader of the IPL cell — the DR 68LC040 emulator's
 *       `lbz r7,0x71(r31)` at 0x6806d248 — runs JIT-NATIVE in the relocated arena and
 *       direct-addresses through NATMEM_EMU. It never calls vm_do_get_real_address, so the
 *       pml consult (a PPC-NATMEM interpreter-path hook) cannot see or translate its read.
 *
 * Therefore the faithful equivalent of the missing PTE is a HOST-side page alias: back the
 * forge EDP page (logical 0x68fff000) with the SAME host memory as the live EDP page
 * (physical live_kdp+0x1000), in BOTH the PPC NATMEM view and the 68k NATMEM_EMU view. One
 * page, two addresses, joined by a mach_vm_remap(copy=FALSE) — exactly what the real
 * Trampoline's PageMap PTE does, and the same idiom the DTBASE / arena-alias apertures use.
 *
 * WHY THIS SEAM AND NOT NS_M18_EDP_ALIAS's: EDP_ALIAS fired in the HEAVY 68k-launch path,
 * AFTER [DR68K] first instruction — it swapped the page out from under an emulator that had
 * already launched holding pointers into the old backing (measured: 0 68k instructions).
 * This runs at the mtsdr1 seam (execute_mtspr, beside pml_live_notify_sdr1) — the point where
 * the NK sets its final SDR1, which producer-register evidence proves runs BEFORE InitEmulator
 * reads ConfigInfo.LA_EmulatorData and builds blue's CB at the arena EDP 0x68fff000 (the same
 * seam the retired ns_m18_configinfo_repin_edp targeted). Establishing the alias HERE means
 * InitEmulator's writes to 0x68fff000 land directly on the shared live backing, so the producer
 * fills ONE unified page and the NK's later level-1 post is visible to the emulator's read. This
 * is EDP_ALIAS's mechanism moved to the correct pre-launch seam (EDP_ALIAS fired post-launch and
 * discarded the emulator's freshly-built forge context).
 *
 * NOT A POKE: writes no guest memory; it makes two views of what should be one page actually be
 * one page, removing an incoherence WE introduced (two forge/live backings). No collision with
 * the ns_m18_lowmem_alias hazard: forge_edp (0x68fff000) and live_edp (live_kdp+0x1000, e.g.
 * 0x1fdff000) are disjoint regions — we OVERWRITE only the forge scratch page's own backing.
 *
 * ACCEPTANCE (cheap same-cell test, emitted unconditionally when the gate is on): write
 * [0x68fff070], read [live_edp+0x70] — must be the SAME cell.
 *
 * ============================ STATUS: MEASURED NO-GO — DO NOT LAND ============================
 * The ACCEPTANCE same-cell test PASSES (write[68fff070] read[1fdff070] = same cell, split
 * dissolved) AND the seam is now correctly PRE-launch (EDP-PAGEMAP precedes [DR68K] first
 * instruction). BUT the boot REGRESSES, and the reason is architectural, not a seam bug (measured
 * 2026-07-16, HEAVY #52+DTBASE+EXT config):
 *
 *     control (gate OFF, two pages) : delivered_ext=15, reaches ~280 log lines
 *     IPL_MIRROR (surgical +0x70)   : delivered_ext=2483, [PROGRESS hwm=2863]
 *     THIS gate (whole-page alias)  : delivered_ext=0, SIGTRAP ~247 lines, NO hwm
 *
 * ROOT (evidence, not inference — control log lines 164/165/175):
 *   [ECB-REPUB] copies the CB VERBATIM forge(68fff000)->live(1fdff000): FaultSrcPC=6806e8b0.
 *   [HEAVY-68K] launch-CB propagated: live FaultSrcPC 6806e8b0 -> 6806e964 (producer continuation).
 * i.e. the arena-relocation machinery DELIBERATELY diverges the live CB (+0x100..+0x200) from the
 * forge CB: forge keeps the emulator's ARENA entry 0x6806e8b0 (r3=arena EDP 0x68fff000), live gets
 * the producer CONTINUATION 0x6806e964 so RFE resumes the loop-break. The two EmulatorData pages
 * are NOT meant to be identical — they legitimately hold different address-bearing CB fields at the
 * same offsets, a consequence of relocating the 68k emulator into the arena (0x6806xxxx) while the
 * NK stays un-relocated. A whole-page mach_vm_remap alias (page-granular) forces forge==live at ALL
 * offsets, collapsing that FaultSrcPC divergence -> EXT delivery breaks (15 -> 0).
 *
 * ONLY the IPL signal cell at EDP+0x70 (address-INDEPENDENT data) can be shared between the two
 * pages; that is exactly what NS_M18_IPL_MIRROR does surgically (delivered_ext=2483, hwm=2863).
 * A page-granular MMU-style alias cannot express "share ONE halfword, keep the rest divergent."
 * The faithful ONE-page model would require running the 68k emulator UN-relocated (so its CB
 * naturally carries live addresses) — an arena-architecture change (S1/S2 paged-MMU JIT
 * arena-backing), NOT a host page alias. Kept default-OFF as a recorded negative + the reusable
 * ACCEPTANCE same-cell probe. [POKE-LEDGER: FAILED-EXPERIMENT / recorded negative, default-OFF.]
 * ============================================================================================ */
void ns_m18_edp_pagemap_alias(uint32_t sdr1)
{
	static bool s_done = false;
	if (s_done) return;
	if (!MachineEnvFlag("NS_M18_EDP_PAGEMAP")) return;   // default-OFF -> byte-identical
	if (!NkSupervisorEnabled()) return;                  // newworld + NS_M18_NK_SUPERVISOR

	const uint32 live_kdp  = ns_nk_live_kdp_base(sdr1);
	const uint32 forge_kdp = (uint32)KernelDataAddr;     // NK_KDP_FORGE_BASE (0x68ffe000)
	if (live_kdp == 0 || live_kdp == forge_kdp) return;  // htab unset / live==forge — wait for live SDR1 (do NOT latch)

	const uint32 forge_edp = forge_kdp + 0x1000;         // 0x68fff000 = LA_EmulatorData (what the emulator reads)
	const uint32 live_edp  = live_kdp  + 0x1000;         // live_kdp+0x1000 = PA_EmulatorIplValue page (where the NK posts)
	s_done = true;                                        // one-shot regardless of remap result

#if defined(__APPLE__)
	mach_vm_address_t src = (mach_vm_address_t)(uintptr_t)Mac2HostAddr(live_edp);
	int n_ok = 0;
	/* (1) PPC/NK NATMEM view of the forge EDP page. */
	/* #2041: 4 KiB requests; refused on a 16 KiB host (see ns_alias_remap_guarded). */
	{
		mach_vm_address_t dst = (mach_vm_address_t)(uintptr_t)Mac2HostAddr(forge_edp);
		kern_return_t kr = KERN_SUCCESS;
		const NsAliasRemapOutcome o = ns_alias_remap_guarded("edp-pagemap-ppc",
			forge_edp, dst, live_edp, src, 0x1000, false, 0, 0, NULL, &kr);
		fprintf(stderr, "[EDP-PAGEMAP] NATMEM     %08x <- %08x (EmulatorData page, shared) %s (kr=%d)\n",
		        forge_edp, live_edp, o == NS_ALIAS_REMAPPED ? "ok"
		        : o == NS_ALIAS_REFUSED ? "REFUSED" : "FAILED", kr);
		if (o == NS_ALIAS_REMAPPED) n_ok++;
	}
	/* (2) 68k NATMEM_EMU view — the DR emulator reads EDP+0x71 through THIS one (direct-addressed). */
	if (ns_m18_natmem_emu_base) {
		mach_vm_address_t dst = (mach_vm_address_t)(ns_m18_natmem_emu_base + forge_edp);
		kern_return_t kr = KERN_SUCCESS;
		const NsAliasRemapOutcome o = ns_alias_remap_guarded("edp-pagemap-emu",
			forge_edp, dst, live_edp, src, 0x1000, false, 0, 0, NULL, &kr);
		fprintf(stderr, "[EDP-PAGEMAP] NATMEM_EMU %08x <- %08x (EmulatorData page, shared) %s (kr=%d)\n",
		        forge_edp, live_edp, o == NS_ALIAS_REMAPPED ? "ok"
		        : o == NS_ALIAS_REFUSED ? "REFUSED" : "FAILED", kr);
		if (o == NS_ALIAS_REMAPPED) n_ok++;
	}
	fprintf(stderr, "[EDP-PAGEMAP] live KDP=%08x (SDR1=%08x): EmulatorData is now ONE page in %d view(s); "
	        "NK PA_EmulatorIplValue %08x and emulator EDP+0x70 %08x are the SAME CELL\n",
	        live_kdp, sdr1, n_ok, live_edp + 0x70, forge_edp + 0x70);

	/* ACCEPTANCE: same-cell proof through the PPC NATMEM view (save/write-sentinel/read-other/restore). */
	{
		const uint32 save = ReadMacInt32(forge_edp + 0x70);
		WriteMacInt32(forge_edp + 0x70, 0xED9A11A5u);          // write via the emulator's LA
		const uint32 seen = ReadMacInt32(live_edp + 0x70);     // read via the NK's PA
		WriteMacInt32(forge_edp + 0x70, save);                 // restore
		fprintf(stderr, "[EDP-PAGEMAP] ACCEPTANCE same-cell: write[%08x]=ED9A11A5 read[%08x]=%08x -> %s (restored %08x)\n",
		        forge_edp + 0x70, live_edp + 0x70, seen,
		        (seen == 0xED9A11A5u) ? "SAME CELL (split dissolved)" : "STILL SPLIT", save);
	}
#else
	(void)forge_edp; (void)live_edp;
	fprintf(stderr, "[EDP-PAGEMAP] non-Apple host: mach_vm_remap alias unavailable (no-op)\n");
#endif
}

/* DIAGNOSTIC (default-OFF, NOT a shipped fix) — causal test for the dr68k=0 wall.
 * Hypothesis (LEADING, check #2 unproven): the NK DEC handler gates the 68k dispatch on
 * [KDP+0x5a0]!=0 (0x50313204), and the dispatch context the cold-init built sits at the
 * FORGE KDP while the live world reads the LIVE KDP (where +0x5a0=0) → never dispatches.
 * This seeds the live dispatch-context fields with the forge VALUES at the live-KDP seam
 * (post-SDR1, interp-aware) and lets the boot run: if dr68k flips to 1, the causal link is
 * PROVEN ([+0x5a0] IS the trigger) and (a)/(b) convergence is the fix; if dr68k stays 0,
 * [+0x5a0] is NOT the trigger → re-recon (a misdirected build saved). Stop-rule #6: this is
 * a HYPOTHESIS TEST, not the shipped fix (the fix converges the NK's own relocation; this
 * hand-seeds, gated NS_DIAG_SEED_DISPATCH, byte-identical when OFF). */
void ns_diag_seed_dispatch_live(uint32_t sdr1)
{
	static bool s_done = false;
	static const bool s_enabled = MachineEnvFlag("NS_DIAG_SEED_DISPATCH");
	if (s_done) return;
	if (!NkSupervisorEnabled()) return;
	if (!s_enabled) return;                              // default-OFF
	const uint32 live_kdp  = ns_nk_live_kdp_base(sdr1);
	const uint32 forge_kdp = (uint32)KernelDataAddr;    // 0x68ffe000
	if (live_kdp == forge_kdp) return;                  // htab unset / live==forge
	const uint32 v5a0 = ReadMacInt32(forge_kdp + 0x5a0);
	const uint32 v5a4 = ReadMacInt32(forge_kdp + 0x5a4);
	const uint32 v5a8 = ReadMacInt32(forge_kdp + 0x5a8);
	WriteMacInt32(live_kdp + 0x5a0, v5a0);
	WriteMacInt32(live_kdp + 0x5a4, v5a4);
	WriteMacInt32(live_kdp + 0x5a8, v5a8);
	s_done = true;
	fprintf(stderr, "[DIAG-SEED-DISPATCH] live KDP=%08x: seeded +0x5a0=%08x +0x5a4=%08x "
	        "+0x5a8=%08x from forge %08x (causal test for dr68k=0; default-OFF)\n",
	        live_kdp, v5a0, v5a4, v5a8, forge_kdp);
}

// Qualified End-only scope: leave ordinary depth and Set admission untouched. A real
// current SPRG3-selected EXT vector must resolve before relaxing depth; delivery
// re-resolves it again below. This supplies neither a vector nor a pending source.
static ExcDecision dm_end_nk_ext_decision(int pending, int depth, uint32 msr, uint32 resolved_vector)
{
 int delivery_depth=depth;
 if(ns_dm_end_call_active && pending && depth==2 && resolved_vector && VideoNativeDMNestedInterrupts())
  delivery_depth=1;
 return ExcDeliveryDecision(pending,delivery_depth,msr,0);
}

// The physical accessor bypasses translation and would dereference even an
// unmapped or device address. Only the trial's vetted RAM spans may use it.
static bool wp4_ext_physical_readable(uint32 pa, uint32 size)
{
	if (pa < RAMBase || uint64(pa) + size > uint64(RAMBase) + RAMSize ||
	    uint64(pa) + size > 0x100000000ull)
		return false;
	for (uint32 offset = 0; offset < size; ++offset)
		if (vm_is_mmio(pa + offset))
			return false;
	return ns_host_span_readable(uintptr_t(VMBaseDiff + vm_wrap_address(pa)), size);
}

bool sheepshaver_cpu::deliver_ext_injection_nk()
{
	// Poll the KEPT device-IRQ latch(es): the host once-per-edge latch OR the PIC
	// level (the same two sources deliver_pending_dec_exception OR-composes —
	// neither writes the other's word). Nothing pending => nothing to inject.
	/* Acquire the exact device-produced receipt once for this attempt. Deferred
	 * paths leave it live; a deassert/reassert race gives the CPU a new receipt,
	 * which the stale exact-match consume below cannot accidentally retire. */
	const newsheep::HostExtInputReceipt host_input =
		exc_host_irq_input.acquire_pending();
	const bool pic_pending = SheepExcExtPending() != 0;   /* #3258 consume split */
	const int ext_pending = host_input.valid() | (pic_pending ? 1 : 0);
	// dr68k pin#2 cell-state probe (2026-06-16, gated NS_NW_EXT_DEFER_LOG): at EE=1
	// polls, is the held EXT latch STILL SET? (reviewer MSG-69 keystone: CLEAR@EE=1 =>
	// fork-a latch-cleared; SET@EE=1 + no-deliver => fork-b re-poll-not-re-driven).
	{
		static int s_eel = -1, s_eecnt = 0;
		if (__builtin_expect(s_eel < 0, false)) {
			const char *e = getenv("NS_NW_EXT_DEFER_LOG"); s_eel = (e && *e && strcmp(e,"0")) ? 1 : 0;
		}
		if (s_eel && (msr_reg() & 0x8000) && ext_pending && s_eecnt++ < 12) {
			ExcDecision d1 = ExcDeliveryDecision(ext_pending, current_execute_depth(), msr_reg(), 0);
			uint32_t rm = ReadMacInt32(XLM_RUN_MODE);
			ExcDecision d2 = (d1 == EXC_DECIDE_DELIVER)
			               ? ExcDeliveryDecision(ext_pending, current_execute_depth(), msr_reg(), rm) : d1;
			uint32 lk = ns_nk_live_kdp_base(sdr1_reg());
			uint32 ext_cell = ReadMacInt32(lk + NK_KDP_EXT_VECTOR_OFFSET);
			uint32 dec_cell = ReadMacInt32(lk + 0x384);    /* DEC vector @ same (forge) base */
			fprintf(stderr, "[EXT-EE1] EE=1: d2=%d sdr1=%08x live_kdp=%08x "
			        "[+0x374 EXT]=%08x [+0x384 DEC]=%08x  (DEC nonzero => its forge fallback works)\n",
			        (int)d2, sdr1_reg(), lk, ext_cell, dec_cell);
		}
	}
	if (!ext_pending) {
        if(ns_dm_end_irq_active) VideoNativeDMEndIRQExtPoll(current_execute_depth(),msr_reg(),false,false,false,false,false,false);
        return false;
    }

	// #317 NOTE (fix (a) attempted + REVERTED, s422 2026-07-23): a context-mask-aware
	// deferral here (defer the src-0x19 injection while the running DR context is masked,
	// r25&7!=0, so the NK's IACK lands on the unmasked park) does NOT work: deferring the
	// injection leaves src 0x19 un-IACK'd, so the OpenPIC output stays asserted and the
	// HANDLE spcflag stays set -> check_spcflags re-runs every poll -> a tight loop
	// (measured held=1.1M, hwm collapse 13742->2919). Without any gate, the first IACK
	// wedges but MASKS the in-service output, which stops the loop. So the deferral would
	// have to live in the OpenPIC (suppress raising src 0x19 to the NK while the 68k is
	// masked) -- but the OpenPIC arbitrates on PPC CTPR, not the 68k IPL, so it cannot see
	// the 68k mask. The real fix is the S3 two-supervisor EOI reconciliation; oracle-diff
	// whether the real NK EOIs src 0x19 immediately (then eois=0 is our bug) or defers to
	// the 68k service. See plan section 10.12.

	// #269 DIAGNOSTIC cap (panel injection-rate scaling test, follow-up): stop
	// DELIVERING synthetic EXT after N injections (NS_NW_EXT_DELIVER_MAX=N,
	// 0 = unlimited, default). The rate test showed the park fires at exactly the
	// first NATIVE-band-landing injection (#3) across a 30x rate range; this cap
	// discriminates "the boot NEEDS that native-landing EXT to progress (waits
	// forever)" vs "without it the boot advances past the park point". Exact
	// (counts deliveries, not level-held raises). Not a fix. Tracked #269.
	{
		static const long s_deliver_max = []{
			const char *e = getenv("NS_NW_EXT_DELIVER_MAX");
			long v = e ? atol(e) : 0L;
			if (e) fprintf(stderr, "[269-MAX] NS_NW_EXT_DELIVER_MAX=%ld\n", v);
			return v;
		}();
		if (s_deliver_max > 0 && exc_stat_delivered_ext >= (uint64)s_deliver_max) {
			static int s_capped_logs = 0;
			if (s_capped_logs++ < 3)
				fprintf(stderr, "[269-MAX] EXT delivery CAPPED at %ld (pending held, not delivered)\n",
				        s_deliver_max);
			return false;
		}
	}

	// Gate on the architectural delivery decision: pending -> depth -> EE. dr68k
	// 4th wall-move (reviewer MSG-72, route-aware DEFER_NATIVE narrowing): this T2
	// EXT-injection seam ALWAYS delivers via the published-route 2-SPR shim
	// (SPRG1:=r1, SPRG2:=LR below — NO KDP register-save shim; the NK body does its
	// own complete save/restore). So the DEFER_NATIVE fence's rationale (the KDP
	// save shim corrupting a mid-native-excursion world-flip block, exc_core.cpp:70-
	// 73) does NOT apply here — exactly the M7 Task A route-aware narrowing DEC's
	// published route already has (glue:1210-1217). We therefore pass run_mode=0 and
	// do NOT re-check [XLM_RUN_MODE] — the NATIVE gate is narrowed away for THIS seam
	// ONLY (DEC / SC / PROGRAM decisions, in other functions, are byte-identical).
	// Pre-fix the run_mode re-check DEFER_NATIVE'd at every sdr1!=0 steady-state poll
	// (run_mode!=0 right after a DEC excursion) while the vector resolved live →
	// EXT starvation; the NK never took its external interrupt → dr68k stuck.
	const int ext_depth=current_execute_depth();
    const bool end_route_measured=(ns_dm_end_call_active || ns_dm_end_irq_active) && ext_depth==2;
    // Only qualified End or its explicit control pays this pre-decision read.
    // Unrelated calls and Set retain their decision-before-resolve ordering.
    const uint32 end_route=end_route_measured
     ? ExcResolveNkCurrentExtVector(sprg_reg(3),ns_nk_phys_read32,NULL) : 0;
    ExcDecision decision = dm_end_nk_ext_decision(ext_pending,ext_depth,msr_reg(),end_route);
    if(ns_dm_end_irq_active)
     VideoNativeDMEndIRQExtPoll(ext_depth,msr_reg(),true,end_route_measured,end_route!=0,
      decision==EXC_DECIDE_DEFER_DEPTH,decision==EXC_DECIDE_DEFER_EE,
      ext_depth==2 && decision==EXC_DECIDE_DELIVER);
	if (decision != EXC_DECIDE_DELIVER) {
		// dr68k EXT-defer probe (2026-06-16): confirm WHICH defer reason starves EXT
		// (DEPTH/EE/NATIVE) while DEC delivers. Gated NS_NW_EXT_DEFER_LOG, capped.
		static int s_ext_defer_log = -1, s_ext_defer_cnt = 0;
		if (__builtin_expect(s_ext_defer_log < 0, false)) {
			const char *e = getenv("NS_NW_EXT_DEFER_LOG");
			s_ext_defer_log = (e && *e && strcmp(e,"0")) ? 1 : 0;
		}
		if (s_ext_defer_log && s_ext_defer_cnt++ < 400)
			// #317 s422: added r24 (the DR's live 68k PC) to correlate EE=0 defers with
			// the boot-screen park (r24=0x50004d64). If the park's defers show EE=0, the
			// park DR runs PPC-uninterruptible; if EE=1-and-still-deferred, a different gate.
			fprintf(stderr, "[EXT-DEFER] decision=%d (3=DEPTH 4=EE 5=NATIVE) depth=%d "
			        "msr=%08x EE=%d run_mode=%08x r24=%08x\n", (int)decision, current_execute_depth(),
			        msr_reg(), (msr_reg() & 0x8000) ? 1 : 0, ReadMacInt32(XLM_RUN_MODE), gpr(24));
		return false;	// deferred: leave the level-held / latched source set
	}

	/* Foreign supervisor realm (guest_vec_route.h): physical 0x500, the foreign system's
	 * own stub, before the NanoKernel table resolution and the HWInfo/VIA publication,
	 * the KDP+0xEF4 guard and the IRP capture below, which write or read kernel data. */
	if (guest_vector_foreign()) {
		ExcEntryTable none = {};
		guest_vector_enter(ns_guest_vec::kExt,
		                   ExcEnter(pc(), msr_reg(), EXC_EXTERNAL, &none), "ext_nk");
		exc_stat_delivered_ext++;
		exc_host_irq_consume(host_input, pic_pending);
		return true;
	}

	// The physical 0x500 exception stub indexes the CURRENT table selected by
	// SPRG3. System/68k points at live KDP+0x360; native Alternate at +0x420.
	const uint32 vec_base = sprg_reg(3);
	const uint32 vec = ExcResolveNkCurrentExtVector(vec_base, ns_nk_phys_read32, NULL);
	if (vec == 0) {
		if (g_nk_ext_sentinel_reports++ < 6)
			fprintf(stderr, "[EXC-NK] EXT-injection STOP: current SPRG3 table %08x "
			        "+0x%x unresolved. Falling through.\n",
			        vec_base, (unsigned)NK_VECTOR_EXT_SLOT_OFFSET);
		return false;
	}
	/* #290: the NK is about to service an interrupt -- make sure it can SEE its
	 * PIC base first. Publishing here guarantees the record is live before the
	 * System handler runs; it is harmless for the Alternate handler. */
	ns_m18_hwinfo_publish("pre-EXT", sdr1_reg());
	ns_m18_viaintvect_publish("pre-EXT", sdr1_reg());

	/*
	 * This diagnostic used to remember only the immediately preceding pair.
	 * System and Alternate contexts legitimately alternate, so that turned a
	 * two-value observation into an unbounded per-interrupt log stream.  Keep
	 * the evidence while paying for each distinct mapping only once.
	 */
	struct SeenExtVector {
		uint32 base;
		uint32 vector;
	};
	static SeenExtVector s_seen_ext_vectors[4];
	static unsigned s_seen_ext_vector_count = 0;
	bool seen_ext_vector = false;
	for (unsigned i = 0; i < s_seen_ext_vector_count; ++i) {
		if (s_seen_ext_vectors[i].base == vec_base &&
		    s_seen_ext_vectors[i].vector == vec) {
			seen_ext_vector = true;
			break;
		}
	}
	if (!seen_ext_vector && s_seen_ext_vector_count < 4) {
		fprintf(stderr, "[EXC-NK] EXT vector resolved from current SPRG3=%08x +0x%x = %08x\n",
		        vec_base, (unsigned)NK_VECTOR_EXT_SLOT_OFFSET, vec);
		s_seen_ext_vectors[s_seen_ext_vector_count].base = vec_base;
		s_seen_ext_vectors[s_seen_ext_vector_count].vector = vec;
		++s_seen_ext_vector_count;
	}

	/* #284 (NS_CR2_TRACE=1, default-OFF): does the NK's 68k-interrupt signal survive?
	 *
	 * HOW THE NK ACTUALLY POSTS A 68k INTERRUPT (disassembled, 9.0.1):
	 * The 68k emulator gates EVERY instruction on a CR bit -- its dispatch loop ends
	 *     bgelr cr2        ; take the opcode handler ONLY if cr2 >= 0
	 *     b 0x6806d114     ; else -> the emulator's interrupt entry
	 * and the NK trips it in CommonPIHPath:
	 *     lwz r31, KDP.PostIntMaskInit(r1)   ; measured [KDP+0x674] = 0x00e00000
	 *     sth r28, 0(r23)                    ; post the level (we see 0x8001)
	 *     or  r13, r13, r31                  ; *** OR the mask into the SAVED CR ***
	 * 0x00e00000 is exactly cr2's LT/GT/EQ bits. The NK restores that CR on rfi, so
	 * the emulator's next instruction trips cr2 and takes the interrupt.
	 *
	 * So the whole handoff rides on ONE BIT: cr2lt (CR mask 0x00800000) being set in
	 * the guest CR when the NK returns to the emulator. If it is set and the emulator
	 * still never traps, the bug is downstream (our JIT losing CR across the arena
	 * boundary -- cf. POKE #2 "CR-preservation across the arena's multi-block 68k
	 * instruction"). If it is NOT set, the NK never signalled -- and then the suspect
	 * is our ExcEnter shim: the NK ORs the mask into r13, which it expects to hold the
	 * INTERRUPTED CONTEXT'S saved CR, and our injection is what builds that context.
	 *
	 * This trace splits those two worlds. It is the whole question, in one bit. */
	if (__builtin_expect(ns_cr2_trace_enabled(), false)) {
		static int s_n = 0;
		if (s_n < 12) {
			const uint32 cr_now = cr().get();
			const uint32 vec_base = sprg_reg(3);
			const uint32 cur_ext = vec_base ? ReadMacInt32(vec_base + 5u * 4u) : 0;
			fprintf(stderr, "[CR2] pre-inject #%d: pc=%08x cr=%08x cr2lt=%d "
			        "(PostIntMaskInit=%08x) r24=%08x SPRG3=%08x current-EXT=%08x\n",
			        ++s_n, (unsigned)pc(), cr_now,
			        (cr_now & 0x00800000u) ? 1 : 0,
			        ReadMacInt32(ns_nk_live_kdp_base(sdr1_reg()) + 0x674),
			        gpr(24), vec_base, cur_ext);
			fflush(stderr);
		}
	}

	// Build the injection transition against the NK-resolved table (NOT
	// g_exc_entry_table) and apply it. ExcInjectExternal re-reads + rebuilds; the
	// cache short-circuit above keeps the steady-state cost to one ExcEnter.
	uint32_t out_vec = 0;
	const uint32_t live_kdp = ns_nk_live_kdp_base(sdr1_reg());
	// S60: Guard NK IRQ-counter table pointer [KDP+0xEF4] against 68k-coherence
	// corruption. The DR emulator byte-fills memory with 0x3f3f3f3f (SheepShaver
	// uninit-fill), hitting [live_kdp+0xEF4]. The NK reads it as a counter-table
	// base ptr — dereferences it → SIGSEGV. NK has null-check (cmplwi r16,0; beq
	// skip) so zero = safe. The fill is byte-by-byte, so the word transitions
	// through 0x3f000000 → 0x003f0000 → 0x003f3f00 → 0x003f3f3f; detect by ANY
	// byte == 0x3f (the fill pattern). The NK never sets this cell to a non-zero
	// value, so any 0x3f-byte = corruption.
	if (live_kdp) {
		const uint32_t kdp_ef4 = ReadMacInt32(live_kdp + 0xEF4);
		auto has_3f_byte = [](uint32_t v) {
			return ((v & 0xff000000) == 0x3f000000) || ((v & 0x00ff0000) == 0x003f0000) ||
			       ((v & 0x0000ff00) == 0x00003f00) || ((v & 0x000000ff) == 0x0000003f);
		};
		if (kdp_ef4 != 0 && has_3f_byte(kdp_ef4)) {
			WriteMacInt32(live_kdp + 0xEF4, 0);
			static int s_ef4_resets = 0;
			if (s_ef4_resets++ < 8)
				fprintf(stderr, "[S60-KDP] [live_kdp+0xEF4]=%08x has 0x3f byte — "
				        "zeroed (68k coherence corruption guard)\n", kdp_ef4);
		}
	}
	// Capture live IRP once — timer thread uses it to re-stage [IRP+0xf18/0xf88]
	// to the NK's real allocation. live_kdp page differs from forge KDP page.
	if (!g_nw_live_irp && live_kdp) {
		uint32_t irp = ReadMacInt32(live_kdp - 0x20);
		if (irp && irp != 0x68FF4000u)
			__atomic_store_n(&g_nw_live_irp, irp, __ATOMIC_RELEASE);
	}
	ExcTransition te = ExcInjectExternal(pc(), msr_reg(),
	                                     vec_base,
	                                     ns_nk_phys_read32, NULL, &out_vec);
	if (te.pc == EXC_PC_UNRESOLVED) {
		// Vector vanished between resolve and inject: sentinel STOP.
		return false;
	}

	// Apply the 2-SPR shim + the architectural transition, identical to the
	// legacy EXT body (the EXT handler's shared save prologue at ROM 0x50313d40 consumes
	// SPRG1:=caller r1, SPRG2:=caller LR — no KDP save shim; the published-route
	// 2-SPR contract). SRR1.EE=1 is structurally guaranteed (the EE gate above).
	//
	// Do NOT preload r11 with SRR1 here. The real physical 0x500 vector stub
	// (branch words at ROM-file offset 0x300500, body at 0x300508) touches only
	// r1, LR, SPRG1 and SPRG2 before dispatch. The shared handler prologue at
	// ROM 0x50313d68 saves interrupted r11 to ctx+0x15c first, then at 0x50313d7c
	// executes mfsrr1 r11 for the EE sanity check; the return tail restores ctx+0x15c.
	// Preloading r11 here therefore makes the real prologue save SRR1 as the guest's
	// r11. In the DR 68k emulator r11 is D3, so the return corrupts D3 with the
	// 0xd032-class SRR1 image (QEMU preserves the interrupted value across the same
	// physical-0x500 -> handler -> return path).
	// The NanoKernel scheduler owns the interrupted register file. No host
	// snapshot or PC-range classification participates in this transition.
	/* #284: tag this EXT generation so execute_rfi can trace it AT THE RFI.
	 * NOTE what this shim does and does not do: it publishes SPRG1/SPRG2 (the
	 * "2-SPR published route") and SRR0/SRR1/MSR -- i.e. it hand-replicates PART of
	 * what the NK's REAL 0x500 vector stub does before entering the handler body. We
	 * jump STRAIGHT to the handler (KDP+0x374), bypassing that stub. If the stub also
	 * establishes state the handler's prologue depends on (CR capture into r13, EWA,
	 * other SPRGs), we are not providing it -- which is the leading hypothesis for why
	 * the NK's `or r13,r13,PostIntMaskInit` never reaches the guest CR. MEASURE FIRST:
	 * the rfi trace below tells us whether the bit is created at all. */
	if (wp4_ext_trial::active)
		wp4_ext_trial::supersede(static_cast<const powerpc_registers *>(regs_for_jit()));

	// #3117 arena-poll trial (wp4_ext_trial.h): tell record_sustained which listed
	// arena site, if any, this EXT interrupted.  Off: a single latched test.
	wp4_ext_trial::offer_ext_site(te.srr0);

	// #3117: let the guest stub save r1 and LR, after checking that the
	// physical code and its dispatch slot still match the observed route.
	// IRQ admission and edge consumption remain outside the experiment.
	static const char *const mode = getenv("NS_WP4_EXT_TRIAL");
	static const bool treatment = mode && strcmp(mode, "1") == 0;
	static const bool control = mode && strcmp(mode, "control") == 0;
	static const bool sustained_treatment = mode && strcmp(mode, "sustained") == 0;
	static const bool sustained_control = mode && strcmp(mode, "sustained-control") == 0;
	const bool sustained = sustained_treatment || sustained_control;
	bool physical = false;
	bool eligible = false;
	bool guard_failed = false;
	/* #2871 Phase C prep: keep WP4 EXT trial scoped to Coherent VM-off even when
	 * Coherent VM-on is active (where ns_m18_vm_shadow_active_flag stays 0 because
	 * Routed VM-shadow is declined, so checking only !ns_m18_vm_shadow_active_flag
	 * would mistake Coherent VM-on for VM-off). */
	if ((sustained || ((control || treatment) && wp4_ext_trial::can_start())) &&
	    ns_s1_low_armed && ns_xlate_armed &&
	    !ns_m18_vm_shadow_active_flag && !ns_coherent_vmon_active &&
	    TrampolineLoaderActiveRomIsExactV0228() &&
	    current_execute_depth() == 1 && !ns_dm_end_irq_active) {
		constexpr uint32 vector_pa = 0x500u;
		constexpr uint32 stub[] = {
			0x48000008u, 0x48000028u, 0x7c3143a6u, 0x7c2802a6u, 0x7c3243a6u,
			0x7c3342a6u, 0x80210014u, 0x7c2803a6u, 0x4e800021u, 0x00000500u,
		};
		unsigned matched_words = 0;
		if (wp4_ext_physical_readable(vector_pa, sizeof stub)) {
			while (matched_words < sizeof stub / sizeof stub[0] &&
			       vm_phys_read_memory_4(vector_pa + 4u * matched_words) == stub[matched_words])
				++matched_words;
		}
		const uint32 slot = vec_base + NK_VECTOR_EXT_SLOT_OFFSET;
		const bool target_matches = slot >= vec_base && (slot & 3u) == 0 &&
		    wp4_ext_physical_readable(slot, sizeof(uint32)) &&
		    vm_phys_read_memory_4(slot) == te.pc;
		// Clear IP for low vectors, and IR and DR for the physical view.
		constexpr uint32 entry_translation_or_prefix = 0x70u;
		if (matched_words == sizeof stub / sizeof stub[0] && target_matches &&
		    (te.msr & entry_translation_or_prefix) == 0) {
			eligible = true;
			physical = treatment || sustained_treatment;
			if (!sustained)
				wp4_ext_trial::begin(static_cast<const powerpc_registers *>(regs_for_jit()),
				                     te.pc, physical, false);
		} else if (sustained) {
			guard_failed = true;
		} else {
			fprintf(stderr, "[WP4-EXT] refused mode=%s matched_words=%u table=%08x "
			        "target_matches=%u entry_msr=%08x\n",
			        mode, matched_words, vec_base, target_matches ? 1u : 0u, te.msr);
			wp4_ext_trial::refuse();
		}
	}
	// Sampling consumes neither the interrupt nor the right to use the real
	// vector. A scheduler transfer can end a sample without disabling delivery.
	if (sustained && wp4_ext_trial::record_sustained(eligible, physical, guard_failed))
		wp4_ext_trial::begin(static_cast<const powerpc_registers *>(regs_for_jit()),
		                     te.pc, physical, true);

	ns_ext_origin_pc = te.srr0;
	ns_ext_origin_cr = (uint32)cr().get();
	ns_ext_gen_active = 1;

	NS_EXC_RING_HINT(0x500u);   /* this applier call passes no srr_kind */
	if (physical) {
		ExcTransition vector = te;
		vector.pc = 0x500u;
		apply_exception_entry(ExcEntryPlan(vector));
	} else {
		apply_exception_entry(ExcEntryPlan::with_sprg_save(te, gpr(1), lr()));
	}
	exc_stat_delivered_ext++;
	excc_note(EXCC_EXT, 0);
    if(ns_dm_end_irq_active) VideoNativeDMEndIRQDelivered(2,current_execute_depth(),te.srr0,te.pc,te.srr1);
	// CONSUME the host once-per-edge latch (the PIC level, C1, is NOT cleared —
	// the guest's IACK/EOI/mask drops it).
	exc_host_irq_consume(host_input, pic_pending);
	if (exc_stat_delivered_ext - exc_logbase_delivered_ext <= exc_log_window()) {
		const uint32 sp0 = sprg_reg(0);
		const uint32 sp0_m14 = sp0 ? ReadMacInt32(sp0 - 0x14) : 0;
		const uint32 sp0_m04 = sp0 ? ReadMacInt32(sp0 - 0x04) : 0;
		const uint32 sp0_5b0 = sp0 ? ReadMacInt32(sp0 + 0x5b0) : 0;
		fprintf(stderr, "[EXC-NK] EXT injected #%llu: restart=%08x srr1=%08x "
		        "msr=%08x -> entry=%08x | SPRG0=%08x [-0x14]=%08x [-4]=%08x [+0x5b0]=%08x\n",
		        (unsigned long long)exc_stat_delivered_ext, te.srr0, te.srr1,
		        te.msr, physical ? 0x500u : te.pc, sp0, sp0_m14, sp0_m04, sp0_5b0);
	}
	return true;
}

static bool ns_pcdiag_views(const char *what, uint32 ea, unsigned n);
static void ns_pcdiag_registers(const char *phase);

void sheepshaver_cpu::post_nested_return_interrupt(const char *site)
{
	// execute() already schedules a poll at 2 -> 1. Deeper legacy posts
	// still give host services and admitted depth-two handlers a chance
	// to run. Call only after the caller's registers have been restored.
	if (current_execute_depth() != 1 && MachineProfileIsNewWorld() && ExcAsyncPending()) {
		if (s_wp3_nested_return_fixture && s_wp3_nested_return_fixture->suppress)
			return;
		trigger_interrupt();
		ns_wp3_line_witness::old_kick(site, current_execute_depth());
	}
}

/* #2871 Phase B: under NewWorld Coherent VM-on, ptch 420 installs its 64-entry
 * (256-byte) 68k VBR table in r28 ([VBR+8] = VM page-fault handler) and runs
 * normal 68k code in 68k User mode (CR2.SO=0), reserving Supervisor mode
 * (CR2.SO=1) for exception handlers (where a bus error is a fatal double fault
 * -> jmp ([0x08]) -> AF0=0001 dsBusError).  Legacy execute_68k() forced
 * CR2.SO=1 and gpr(28)=0, which broke any page fault inside nested Execute68k
 * (e.g. ExtFS HoldMemory faulting an unfaulted VM ioBuffer).
 *
 * Preserve the caller's live 68k DR VBR and CR2.SO mode ONLY when entered from
 * try_fline_emulop_bridge() under NewWorld Coherent VM-on with a non-zero,
 * 4-byte-aligned 256-byte table inside guest RAM; native PPC callers, VM-off,
 * pre-StartVM (VBR=0), OldWorld, and newclassic keep CR2.SO=1 / gpr(28)=0. */
static inline bool ns_execute_68k_should_preserve_vbr(
	bool is_newworld, bool coherent_vmon, bool from_dr_68k,
	uint32 vbr, uint32 ram_base, uint32 ram_size)
{
	return is_newworld && coherent_vmon && from_dr_68k &&
	       vbr != 0 && (vbr & 3u) == 0 &&
	       vbr >= ram_base &&
	       (uint64)vbr + 256u <= (uint64)ram_base + (uint64)ram_size;
}

// Execute 68k routine
void sheepshaver_cpu::execute_68k(uint32 entry, M68kRegisters *r)
{
#if EMUL_TIME_STATS
	exec68k_count++;
	const clock_t exec68k_start = clock();
#endif

#if SAFE_EXEC_68K
	if (ReadMacInt32(XLM_RUN_MODE) != MODE_EMUL_OP)
		printf("FATAL: Execute68k() not called from EMUL_OP mode\n");
#endif

	/* NS_M18 S3-impl T4 (Operation NewSheep) — Execute68k disposition probe (G3.c).
	 * Under the master gate the NK is expected to own the 68k world via its OWN
	 * ECB/KDP dispatch (bctr@0x5031a8b8), so SS's synchronous Execute68k should be
	 * DEAD. We RETIRE conservatively: rather than hard-disable the path (which would
	 * break a still-driven EMUL_OP caller we cannot prove absent without a live boot
	 * — S2b is unbuilt this milestone), we surface a one-time landmark so the first
	 * gated boot RESOLVES G3.c (dead vs still-driven). The [KDP+0x1074]/[KDP+0x1078]
	 * read below now returns the NK's LIVE pair (the forge that staged the mirror
	 * constants is retired under the gate), not the forged values. Documented residue.
	 * Inert at default-OFF (never fires paravirtual or gated-OFF newworld). */
	if (NkSupervisorEnabled()) {
		static bool warned = false;
		if (!warned) {
			warned = true;
			fprintf(stderr, "[NK-SUP] T4 WARNING: execute_68k REACHED under the gate "
			        "(entry=%08x). The NK is expected to own 68k dispatch via "
			        "bctr@0x5031a8b8; [KDP+0x1074]/[KDP+0x1078] read live-NK (forge "
			        "retired). G3.c: this path is NOT dead — surface for boot triage.\n",
			        entry);
		}
	}

	// Save program counters and branch registers
	uint32 saved_pc = pc();
	uint32 saved_lr = lr();
	uint32 saved_ctr= ctr();
	uint32 saved_cr = get_cr();

	// Create MacOS stack frame
	// FIXME: make sure MacOS doesn't expect PPC registers to live on top
	uint32 sp = gpr(1);
	gpr(1) -= 56;
	WriteMacInt32(gpr(1), sp);

	// Save PowerPC registers
	uint32 saved_GPRs[19];
	memcpy(&saved_GPRs[0], &gpr(13), sizeof(uint32)*(32-13));
#if SAVE_FP_EXEC_68K
	double saved_FPRs[18];
	memcpy(&saved_FPRs[0], &fpr(14), sizeof(double)*(32-14));
#endif

	// Setup registers for 68k emulator
	const bool keep_live_vbr = ns_execute_68k_should_preserve_vbr(
		MachineProfileIsNewWorld(), ns_coherent_vmon_active,
		emul_op_from_dr_68k_, emul_op_68k_vbr_, RAMBase, RAMSize);
	cr().set(keep_live_vbr
	             ? (saved_cr & CR_SO_field<2>::mask())
	             : CR_SO_field<2>::mask());		// Supervisor/User mode
	for (int i = 0; i < 8; i++)					// d[0]..d[7]
	  gpr(8 + i) = r->d[i];
	for (int i = 0; i < 7; i++)					// a[0]..a[6]
	  gpr(16 + i) = r->a[i];
	gpr(23) = 0;
	gpr(24) = entry;
	gpr(25) = ReadMacInt32(XLM_68K_R25);		// MSB of SR
	gpr(26) = 0;
	gpr(28) = keep_live_vbr ? emul_op_68k_vbr_ : 0u;			// VBR
	gpr(29) = ReadMacInt32(KERNEL_DATA_BASE + 0x1074);		// Pointer to opcode table
	gpr(30) = ReadMacInt32(KERNEL_DATA_BASE + 0x1078);		// Address of emulator
	gpr(31) = KernelDataAddr + 0x1000;

	// #50 EXEC_RETURN sentinel re-seed (Operation NewSheep). main.cpp:232 seeds
	// [XLM_EXEC_RETURN_OPCODE]=M68K_EXEC_RETURN (0xfe41) at InitAll, but under HEAVY
	// the NK trampoline/loader re-owns low memory 0..0x3000 afterwards and clobbers
	// it to 0 (proven live: [EXEC68K-IN] sentinel[0x284c]=0000). With the sentinel
	// gone, the nested proc's rts pops 0x284c, the arena 68LC040 emulator fetches
	// 0x0000 (not 0xfe41), runs off interpreting zeros under the NK supervisor, and
	// never returns (the #42/#37/#48 nested-Execute68k freeze). Restore the documented
	// SheepShaver return convention at its point of use so the rts lands on a real
	// F-line sentinel that try_fline_emulop_bridge catches (-> SPCFLAG_CPU_EXEC_RETURN).
	// Faithful: re-writes exactly main.cpp:232's value into the cell it owns; no other
	// guest state forged. NewWorld/HEAVY-only; paravirtual/OldWorld byte-identical
	// (the cell already holds 0xfe41 there, and the gate skips the write).
	if (MachineProfileIsNewWorld() || MachineProfileIsNewClassic()) /* #2851: newclassic too */
		WriteMacInt16(XLM_EXEC_RETURN_OPCODE, M68K_EXEC_RETURN);

	// Push return address (points to EXEC_RETURN opcode) on stack
	gpr(1) -= 4;
	WriteMacInt32(gpr(1), XLM_EXEC_RETURN_OPCODE);

	// Rentering 68k emulator
	WriteMacInt32(XLM_RUN_MODE, MODE_68K);

	// Set r0 to 0 for 68k emulator
	gpr(0) = 0;

	// Execute 68k opcode
	uint32 opcode = ReadMacInt16(gpr(24));
	gpr(27) = (int32)(int16)ReadMacInt16(gpr(24) += 2);
	gpr(29) += opcode * 8;
	if (MachineEnvFlag("NS_M18_FLINE_TRACE")) {
		fprintf(stderr, "[EXEC68K-IN] entry=%08x opcode=%04x optab=%08x emubase=%08x "
			"sentinel[0x284c]=%04x sp(a7)=%08x [a7]=%08x -> execute(%08x)\n",
			(unsigned)entry, (unsigned)opcode,
			(unsigned)ReadMacInt32(KERNEL_DATA_BASE + 0x1074),
			(unsigned)ReadMacInt32(KERNEL_DATA_BASE + 0x1078),
			(unsigned)ReadMacInt16(XLM_EXEC_RETURN_OPCODE),
			(unsigned)gpr(1), (unsigned)ReadMacInt32(gpr(1)),
			(unsigned)gpr(29));
	}
	/* Observer adoption is deliberately after the complete nested guest setup.
	 * A zero token or rejected commit leaves the legacy execution byte-for-byte
	 * unchanged. The exact bridge above, not this C++ return, authenticates exit. */
	/* Save the outer pair so recursive Execute68k cannot destroy its lifetime. */
	const uint64_t outer_host_reentry_token = host_reentry_active_token_;
	const bool outer_exec_return_witness = host_reentry_exec_return_witness_;
	host_reentry_active_token_ = 0;
	host_reentry_exec_return_witness_ = false;
	uint64_t host_reentry_token = ns_dr_host_reentry_enter();
	if (host_reentry_token && !ns_dr_host_reentry_commit_enter(host_reentry_token))
		host_reentry_token = 0;
	host_reentry_active_token_ = host_reentry_token;
	const bool census_entry_diag = ns_pcdiag.enter(entry, current_execute_depth());
	if (census_entry_diag) {
		ns_pcdiag_fault_prepare(gpr(1));
		ns_pcdiag_registers("prepared");
		ns_pcdiag_views("return-slot", gpr(1), 4);
		ns_pcdiag_views("return-opcode", XLM_EXEC_RETURN_OPCODE, 2);
		fflush(stderr);
	}
	ns_wp3_line_witness::mark_legacy_return();
	execute(gpr(29));
	if (census_entry_diag) {
		ns_pcdiag.returned = true;
		ns_pcdiag_registers("inner-return");
		ns_pcdiag_views("returned-stack", gpr(1), 16);
		fflush(stderr);
	}
	const bool authenticated_exec_return =
		host_reentry_token && host_reentry_active_token_ == host_reentry_token &&
		host_reentry_exec_return_witness_;
	host_reentry_active_token_ = outer_host_reentry_token;
	host_reentry_exec_return_witness_ = outer_exec_return_witness;
	if (MachineEnvFlag("NS_M18_FLINE_TRACE"))
		fprintf(stderr, "[EXEC68K-OUT] entry=%08x inner execute() RETURNED, gpr24=%08x\n",
			(unsigned)entry, (unsigned)gpr(24));

	// Save r25 (contains current 68k interrupt level)
	WriteMacInt32(XLM_68K_R25, gpr(25));

	// Reentering EMUL_OP mode
	WriteMacInt32(XLM_RUN_MODE, MODE_EMUL_OP);

	// Save 68k registers
	for (int i = 0; i < 8; i++)					// d[0]..d[7]
	  r->d[i] = gpr(8 + i);
	for (int i = 0; i < 7; i++)					// a[0]..a[6]
	  r->a[i] = gpr(16 + i);

	// Restore PowerPC registers
	memcpy(&gpr(13), &saved_GPRs[0], sizeof(uint32)*(32-13));
#if SAVE_FP_EXEC_68K
	memcpy(&fpr(14), &saved_FPRs[0], sizeof(double)*(32-14));
#endif

	// Cleanup stack
	gpr(1) += 56;

	// Restore program counters and branch registers
	pc() = saved_pc;
	lr() = saved_lr;
	ctr()= saved_ctr;
	set_cr(saved_cr);

	/* Pop only after the caller's PPC architectural world is restored. The
	 * observer rejects an absent 0xfe41 witness and never guesses from a PC. */
	if (host_reentry_token)
		ns_dr_host_reentry_exit(host_reentry_token,
		                        authenticated_exec_return ? 1 : 0);

	post_nested_return_interrupt("execute_68k");

#if EMUL_TIME_STATS
	exec68k_time += (clock() - exec68k_start);
#endif
}

// Call MacOS PPC code
uint32 sheepshaver_cpu::execute_macos_code(uint32 tvect, int nargs, uint32 const *args)
{
#if EMUL_TIME_STATS
	macos_exec_count++;
	const clock_t macos_exec_start = clock();
#endif

	// Save program counters and branch registers
	uint32 saved_pc = pc();
	uint32 saved_lr = lr();
	uint32 saved_ctr= ctr();

	// Build trampoline with EXEC_RETURN
	SheepVar32 trampoline = POWERPC_EXEC_RETURN;
	lr() = trampoline.addr();

	gpr(1) -= 64;								// Create stack frame
	uint32 proc = ReadMacInt32(tvect);			// Get routine address
	uint32 toc = ReadMacInt32(tvect + 4);		// Get TOC pointer

	// Save PowerPC registers
	uint32 regs[8];
	regs[0] = gpr(2);
	for (int i = 0; i < nargs; i++)
		regs[i + 1] = gpr(i + 3);

	// Prepare and call MacOS routine
	gpr(2) = toc;
	for (int i = 0; i < nargs; i++)
		gpr(i + 3) = args[i];
	ns_wp3_line_witness::mark_legacy_return();
	execute(proc);
	uint32 retval = gpr(3);

	// Restore PowerPC registers
	for (int i = 0; i <= nargs; i++)
		gpr(i + 2) = regs[i];

	// Cleanup stack
	gpr(1) += 64;

	// Restore program counters and branch registers
	pc() = saved_pc;
	lr() = saved_lr;
	ctr()= saved_ctr;

	post_nested_return_interrupt("execute_macos_code");

#if EMUL_TIME_STATS
	macos_exec_time += (clock() - macos_exec_start);
#endif

	return retval;
}

// Execute ppc routine
void sheepshaver_cpu::execute_ppc(uint32 entry)
{
	// Save branch registers
	uint32 saved_lr = lr();

	SheepVar32 trampoline = POWERPC_EXEC_RETURN;
	WriteMacInt32(trampoline.addr(), POWERPC_EXEC_RETURN);
	lr() = trampoline.addr();

	ns_wp3_line_witness::mark_legacy_return();
	execute(entry);

	// Restore branch registers
	lr() = saved_lr;

	post_nested_return_interrupt("execute_ppc");
}

/*
 * NS_M18 Leg-C — the honest System-task firmware shim (Operation NewSheep).
 *
 * Spec: docs/archive/2026-06/newsheep-dr68k/2026-06-17-legc-systask-shim-implementation.md §9.
 *
 * At the republish seam (ppc-execute.cpp, post-SDR1-live, NK scheduler alive but the
 * 68k world un-dispatched), cause the GUEST to run the real NK 3-instruction reprio
 * sequence on the PRE-EXISTING System task — the exact path the NK's own 3 callers of
 * MakeReady take. This is firmware-not-forge: the shim does NOT write the ready queue or
 * its links itself; the real relocated NK routines do, with r8 = the live System task.
 *
 *   r8 = [live_KDP - 8]      (live System-task ptr — a cell, not a constant)
 *   MakeUnready(r8)          (guest reloc 0x00f23e4c; task is on a wait queue)
 *   [r8+0x19] = 2            (the architectural System priority the NK callers store inline)
 *   MakeReady(r8)            (guest reloc 0x00f23ed8 → sets the prio-2 bit 0x20000000 in
 *                             [KDP-0x970], links the task → NK dispatches the 68k System task)
 *
 * Relocation: the loaded NK lives at RAM base such that ROM 0x50300000 maps to 0x00f00000
 * (offset -0x50400000). ROM copies: MakeUnready 0x50323e4c, MakeReady 0x50323ed8,
 * Start68k 0x503244d4. Relocated: 0x00f23e4c / 0x00f23ed8 / 0x00f244d4 (spec §8/§9).
 *
 * Transparency: the shim runs reentrant guest subroutines via execute_ppc() (the same
 * mechanism get_resource/execute_macos_code use). It snapshots and restores the trapped-
 * from architectural state (GPRs/LR/CTR/CR/XER/PC) so the subsequent PROGRAM-trap
 * delivery at the seam sees the original CPU state; the ONLY persistent effect is the
 * queue/priority memory the real NK routines mutate. MSR/SPRs are untouched.
 */
#ifndef NS_M18_SYSTASK_MAKEUNREADY_RELOC
#define NS_M18_SYSTASK_MAKEUNREADY_RELOC 0x00f23e4cu   /* ROM 0x50323e4c - 0x50400000 */
#endif
#ifndef NS_M18_SYSTASK_MAKEREADY_RELOC
#define NS_M18_SYSTASK_MAKEREADY_RELOC  0x00f23ed8u   /* ROM 0x50323ed8 - 0x50400000 */
#endif

void sheepshaver_cpu::m18_systask_shim(uint32 sdr1)
{
	static bool s_done = false;
	static const bool s_enabled = MachineEnvFlag("NS_M18_SYSTASK_SHIM");
	if (s_done) return;
	if (!NkSupervisorEnabled()) return;                 // newworld + NS_M18_NK_SUPERVISOR
	if (!s_enabled) return;                              // default-OFF gate
	if (!PagedMmuEnabled()) return;                     // three-gate co-gate (PAGED_MMU)

	const uint32 live_kdp  = ns_nk_live_kdp_base(sdr1);
	const uint32 forge_kdp = (uint32)KernelDataAddr;    // 0x68ffe000
	if (live_kdp == forge_kdp) return;                  // htab unset / live==forge — pre-relocation

	// Idempotency: act only while the prio-2 RDYQ bit is still UNSET (the dr68k=0 wall).
	// Once MakeReady has set it, the System task is ready — never re-fire.
	const uint32 rdy = ReadMacInt32(live_kdp - 0x970);
	if (rdy & 0x20000000u) { s_done = true; return; }

	// r8 = the live System-task ptr (a cell at [live_KDP-8], not a constant).
	const uint32 task = ReadMacInt32(live_kdp - 8);

	// G1 GUARD (required): [task+4]=='TASK' AND [task+0x88]!=0. The name/CB derefs were
	// static-proven only — guard them; on failure skip + log and do NOT latch s_done
	// (a later seam visit may see a valid task).
	const uint32 tag = ReadMacInt32(task + 4);
	const uint32 cb  = ReadMacInt32(task + 0x88);
	if (tag != 0x5441534bu || cb == 0) {
		fprintf(stderr, "[SYSTASK-SHIM] guard-fail: live_kdp=%08x task=%08x [+4]=%08x "
		        "[+0x88]=%08x (want 'TASK'(0x5441534b), CB!=0) — SKIP\n",
		        live_kdp, task, tag, cb);
		return;
	}

	// Snapshot the trapped-from architectural state (restored after the guest calls).
	uint32 s_gpr[32];
	for (int i = 0; i < 32; i++) s_gpr[i] = gpr(i);
	const uint32 s_lr = lr(), s_ctr = ctr(), s_pc = pc();
	const uint32 s_cr = get_cr(), s_xer = get_xer();

	// R2 (the calling-convention crux, PROVEN by disasm): the relocated NK MakeUnready /
	// MakeReady are r1-relative to the KDP — `lwz r16,-0x970(r1)` (ready bitmap) and
	// `addi r17,r1,-0x9f0` + prio*0x20 (RDYQ head array). The NK's own callers invoke them
	// with r1 = the KDP base. We must therefore establish r1 = live_kdp for the call (the
	// documented register ABI, NOT a memory forge); the snapshot above restores the
	// trapped-from r1 afterward. SPRG0 is logged to confirm it equals the live KDP (R2).
	const uint32 sprg0 = sprg_reg(0);
	fprintf(stderr, "[SYSTASK-SHIM] R2: trapped r1=%08x sprg0=%08x live_kdp=%08x "
	        "(set r1:=live_kdp for the NK ABI; sprg0%slive_kdp) | task[+0x10]=%08x "
	        "[+0x14]=%08x [+0x18]=%02x [+0x19]=%02x\n",
	        s_gpr[1], sprg0, live_kdp, (sprg0 == live_kdp) ? "==" : "!=",
	        ReadMacInt32(task + 0x10), ReadMacInt32(task + 0x14),
	        ReadMacInt32(task + 0x18) & 0xff, ReadMacInt32(task + 0x19) & 0xff);

	const uint32 prio_before = ReadMacInt32(live_kdp - 0x970);

	// 1. MakeUnready(r8), r1=live_kdp — the task is on its wait queue ([task+0x18]!=0); the
	//    real NK routine splices it out (using the task's own embedded links [task+0x10/+0x14])
	//    and decrements the prior-priority RDYQ bookkeeping at [r1-0x970]. (G2: full disasm of
	//    0x50323e4c confirmed the dequeue is self-link-based and ends in blr at 0x50323f74.)
	gpr(1) = live_kdp;
	gpr(8) = task;
	execute_ppc(NS_M18_SYSTASK_MAKEUNREADY_RELOC);

	// 2. Set priority 2 at [task+0x19] — the architectural System priority the NK's own
	//    3 callers store inline between MakeUnready and MakeReady (spec §9 step 3). MakeReady
	//    reads it via `lbz r18,0x19(r8)` to pick RDYQ slot prio*0x20 and bit 0x80000000>>prio
	//    (prio 2 → bit 0x20000000, the [KDP-0x970] prio-2 bit = the dr68k=0 wall).
	WriteMacInt8(task + 0x19, 2);

	// 3. MakeReady(r8), r1=live_kdp — sets the prio-2 bit 0x20000000 in [KDP-0x970] and links
	//    the task on the prio-2 RDYQ head (r1-0x9f0+0x40) → the NK scheduler dispatches the
	//    68k System task. (r1 still = live_kdp from step 1.)
	gpr(8) = task;
	execute_ppc(NS_M18_SYSTASK_MAKEREADY_RELOC);

	const uint32 prio_after = ReadMacInt32(live_kdp - 0x970);

	// Restore the trapped-from state for the subsequent PROGRAM-trap delivery at the seam.
	for (int i = 0; i < 32; i++) gpr(i) = s_gpr[i];
	lr() = s_lr; ctr() = s_ctr; pc() = s_pc;
	set_cr(s_cr); set_xer(s_xer);

	s_done = true;
	fprintf(stderr, "[SYSTASK-SHIM] FIRED: live_kdp=%08x task=%08x prio('TASK','%c%c%c%c') "
	        "MakeUnready(%08x)->prio2[+0x19]->MakeReady(%08x): [KDP-0x970] %08x->%08x "
	        "(prio-2 bit %s)\n",
	        live_kdp, task,
	        (char)(tag>>24),(char)(tag>>16),(char)(tag>>8),(char)tag,
	        (uint32)NS_M18_SYSTASK_MAKEUNREADY_RELOC, (uint32)NS_M18_SYSTASK_MAKEREADY_RELOC,
	        prio_before, prio_after,
	        (prio_after & 0x20000000u) ? "SET (System task readied)" : "STILL UNSET (FAIL)");
}

/*
 * NS_M18 #101 CFM-publish causality CANARY (Operation NewSheep) — DIAGNOSTIC-ONLY.
 *
 * Contract doc: docs/archive/2026-07/planning/newsheep/2026-07-01-cfm-publish-contract.md.
 *
 * Goal: PROVE causality for the #101 CFM-publish contract. Register the NameRegistry
 * fragment into the CFM ROM-registry store S by calling the REAL producer
 * P=0x500dd560 via a nested PPC call from this C hook, then let the boot proceed and
 * observe whether store S now contains NameRegistry (which drives the connect resolver
 * → node+8 → $ABE9 install → park clears, moving `make cfm-contract-gate` toward GREEN).
 *
 * This is a CAUSALITY CANARY, not a shipped fix (same spirit as ns_m18_cfm_connect's
 * DIAGNOSTIC-ONLY banner): it forces the real producer to run out-of-band to test the
 * hypothesis that "run P=0x500dd560 with the right ABI → store S gains NameRegistry".
 * The faithful fix names the System-RAM trigger that runs P as part of the CFM-init pass.
 *
 * Mechanism: identical shape to m18_systask_shim (above). It runs a reentrant guest
 * subroutine via execute_ppc() (glue:2651 — sets LR=POWERPC_EXEC_RETURN, runs execute()
 * at nested depth, restores LR, re-raises deferred DEC/EXT; NO EMUL_OP-mode assert, safe
 * with r24=0). It snapshots and restores the trapped-from architectural state
 * (GPRs/LR/CTR/CR/XER/PC) so the block that was about to run at 0x500dcbb4 sees the
 * original CPU state; the ONLY persistent effect is whatever store-S memory the real
 * producer mutates. Precedent: m18_systask_shim (glue:2709).
 */
/*
 * m18_nrlib_pef_finalize — #101 FAITHFUL SHIPPED FIX (Operation NewSheep, gated
 * NS_M18_NRLIB_PEF_FINALIZE, default-OFF, flip-last).
 *
 * This is the graduated, shipped form of what canary-4 PROVED diagnostically. The real NewWorld
 * boot completes NameRegistry's CFM connection LAZILY, driven by an importing client's by-NAME
 * demand: GetSharedLibrary("NameRegistryLib"). GetSharedLibrary (sel +1, TVector code 0x500df890)
 * and GetMemFragment (sel +3, 0x500dfa98) call the SAME connect worker (glue 0x500e9d2c); they
 * differ only by-name vs by-memory + archType + a loadFlags bit. GetMemFragment (canary-4's Route
 * A') prepares the PEF body but DEFERS init (0 hits on NRLib init 0x50181a50 — the connect+init
 * gap canary-4 measured). GetSharedLibrary, by contrast, runs RunInitBlocks SYNCHRONOUSLY inside
 * that shared worker. So this ONE faithful public-API call replaces canary-4's GMF-prepare +
 * manual-init 0x50181a50 two-step: no forged output, no hardcoded 0x500dxxxx/0x500exxxx direct
 * call, no manual init — the guest completes the connection the way the real boot does.
 * (ConnectRecon, disasm HIGH; 2026-07-02 successor plan "Track 1 mechanism PINNED".)
 *
 * ENTRY SELECTION — RD-walk vs pinned: the FAITHFUL derivation is to read the live $AA5A
 * selector-dispatch RD at 0x10053af8 and walk to selector +1's TVector {code,toc}. We use the
 * M1Recon disasm-VALIDATED pinned pair {0x500df890, 0x100535c4} directly because the RD record
 * stride is not published in the recipe and a mis-walk would marshal a garbage code ptr into
 * execute_ppc (same rationale canary-4 documented). We cross-check the pinned toc against the RD's
 * live constant toc and log the RD header region so a later hardening pass can add the faithful
 * walk. The pinned toc 0x100535c4 == the RD's constant toc — the RD-walk is the faithful
 * derivation of exactly this pair.
 *
 * GetSharedLibrary register-in ABI (public CFM API):
 *   r2 = 0x100535c4 (TVector toc = CFM fragment RTOC)
 *   r3 = libName    = ptr to a RAM-guarded Str63 "NameRegistryLib" (len 0x0f + 15 ASCII bytes)
 *   r4 = archType   = 0x70777063 ('pwpc', kPowerPCCFragArch)
 *   r5 = loadFlags  = 1 (kReferenceCFrag)
 *   r6 = &connID    r7 = &mainAddr    r8 = &errName (Str255) — all RAM-guarded scratch
 * Snapshot/restore shape is identical to m18_systask_shim / m18_cfm_canary4 (32 GPR + LR/CTR/PC/
 * CR/XER; gpr(1) linkage headroom; the only persistent effects are the live CFM's own store
 * mutations — which is precisely the connection we are causing). RAM-guard every deref; abort loud
 * on an invalid entry or non-RAM scratch.
 */
// Forward decls for the seam-2 (deferred-init) hand-off, defined with the wrappers below.
static int nrlib_finalize_seam();
extern uint32 s_nrlib_deferred_init_rtoc;
extern bool   s_nrlib_deferred_init_pending;
void sheepshaver_cpu::m18_nrlib_pef_finalize()
{
	static bool s_done = false;
	if (s_done) return;
	if (!NkSupervisorEnabled()) return;                        // newworld + NS_M18_NK_SUPERVISOR
	if (!MachineEnvFlag("NS_M18_NRLIB_PEF_FINALIZE")) return;  // default-OFF gate (strict no-op unset)
	if (!PagedMmuEnabled()) return;                            // co-gate (PAGED_MMU)
	s_done = true;

	/* >>> #36 IS A DEAD-END FORGE — DO NOT BUILD ON IT (2026-07-12). <<<
	 * This poke synthesizes the NRLib CFM connect via a synchronous `execute_ppc(0x50181a50)`
	 * from a C++ hook. It clears the connect-incomplete park 0x500047ae, but it does so by
	 * FORCING the `'pwpc'` connect into an EMPTY +0x1c locator registry (0x1004d0dc) — BEFORE the
	 * Wave-1 CFM registration that a real boot runs first. Because the pump returns into our C++
	 * hook (not the ROM's own completion glue), the native->68k downswing never runs, so the boot
	 * wild-SPs one step later at 0x6806e2c0 (native-context). It TRADES an earlier park for a later
	 * crash. MEASURED PROOF it is a premature-forcing artifact: on the QEMU oracle the registration
	 * (RegisterLocator) fires PRE-mount at IDE=2213 and the `'pwpc'` connect resolves against it,
	 * with the connect happening NATURALLY only after the registration exists — HEAVY's 0x6806e2c0
	 * only happens because #36 forces the connect early into the empty registry. See
	 * docs/planning/newsheep/2026-07-12-101-{ordering-re,stage1-closure-producer}.md.
	 * RETIRE PLAN: #36 is superseded by the DISK-FREE PRE-MOUNT registration producer (make HEAVY's
	 * own parcel-connect pass drive RegisterLocator for the 9-lib `'pwpc'` closure). It stays
	 * default-OFF as an A/B / regression reference only — it is NOT a way forward. */
	fprintf(stderr,
	        "\n"
	        "================================================================================\n"
	        "  WARNING: NS_M18_NRLIB_PEF_FINALIZE=1 (#36) is ENABLED. This is a KNOWN DEAD-END\n"
	        "  FORGE, not a way forward: it forces the 'pwpc' connect into an EMPTY CFM locator\n"
	        "  registry (premature-forcing artifact), clearing 0x500047ae only to wild-SP at\n"
	        "  0x6806e2c0. Oracle-proven: a real boot registers PRE-mount, THEN resolves the\n"
	        "  connect. #36 is retained as an A/B reference; the fix is the disk-free pre-mount\n"
	        "  registration producer. See 2026-07-12-101-ordering-re.md.\n"
	        "================================================================================\n\n");

	// ---- grounded constants (successor plan 2026-07-02 "Track 1 mechanism PINNED"; ConnectRecon) ----
	const uint32 AA5A_RD      = 0x10053af8u;  // live CFM $AA5A selector-dispatch RD (toc=0x100535c4)
	const uint32 NR_BODY_CELL = 0x1004f1c8u;  // NR record+8 = prepared-body ptr (== node+8). NULL on HEAVY.
	const uint32 CFM_LIST_HEAD= 0x1004d0dcu;  // +0x1c resolver list head (the store the connect resolver walks)
	const uint32 ABE9_CELL    = 0x00001da4u;  // low-mem [0x1da4] = $ABE9 trap slot ($AAFE RD when installed)
	const uint32 PARK_PC      = 0x68067ed4u;  // dsCoreErr park; clears when $ABE9 installs (measured externally)
	// GetSharedLibrary = $AA5A selector +1 (M1Recon disasm-validated pinned entry; RD-walk derivation):
	const uint32 GSL_CODE     = 0x500df890u;  // GetSharedLibrary TVector code (sel +1)
	const uint32 GSL_TOC      = 0x100535c4u;  // GetSharedLibrary TVector toc (== the RD's constant toc)
	const uint32 GSL_ARCHTYPE = 0x70777063u;  // 'pwpc' (kPowerPCCFragArch)
	const uint32 GSL_LOADFLAGS= 0x00000001u;  // kReferenceCFrag

	auto is_ram = [](uint32 ea) -> bool { return guest_range_ok(ea, RAMBase, 0x0f000000u); };   // #1173: guest_ptr_bounds.h
	auto is_rom = [](uint32 ea) -> bool { return ea >= 0x50000000u && ea < 0x51000000u; };
	auto rd = [&](uint32 ea) -> uint32 {
		return (is_ram(ea) || is_rom(ea) || ea < 0x00010000u) ? ReadMacInt32(ea) : 0xBADD0000u;
	};

	// Snapshot the trapped-from architectural state (restored after the live-CFM call; the only
	// persistent effects are whatever store memory the LIVE CFM itself mutates — the point).
	uint32 s_gpr[32];
	for (int i = 0; i < 32; i++) s_gpr[i] = gpr(i);
	const uint32 s_lr = lr(), s_ctr = ctr(), s_pc = pc();
	const uint32 s_cr = get_cr(), s_xer = get_xer();

	fprintf(stderr,
	    "\n[NRLIB-PEF-FINALIZE] faithful CFM connect via live $AA5A GetSharedLibrary (sel +1).\n"
	    "    At prepare#2 (0x500dcbb4) block-entry, complete NameRegistry's connection by-NAME\n"
	    "    (GetSharedLibrary(\"NameRegistryLib\") -> shared connect worker 0x500e9d2c runs\n"
	    "    RunInitBlocks synchronously). $AA5A RD 0x%08x, TVector {code=0x%08x, toc=0x%08x}.\n"
	    "    Observe record+8 / +0x1c node / $ABE9 [0x1da4] / PARK-CLEAR past 0x%08x.\n\n",
	    AA5A_RD, GSL_CODE, GSL_TOC, PARK_PC);

	// ---- MEASURE phase (read-only, BEFORE the live-CFM call) ----
	const uint32 nr_body_before  = rd(NR_BODY_CELL);
	const uint32 list_head_before= rd(CFM_LIST_HEAD);
	const uint32 abe9_before     = rd(ABE9_CELL);
	// Cross-check the pinned toc against the RD's live header (the RD's constant toc recurs across
	// records). rd_w0 is the RD's leading word; we log the header region so a later hardening pass
	// can design the faithful sel+1 record walk. The pinned pair {code,toc} is the walk's result.
	const uint32 rd_w0 = rd(AA5A_RD + 0x0u);
	const uint32 rd_w1 = rd(AA5A_RD + 0x4u);
	const uint32 rd_w2 = rd(AA5A_RD + 0x8u);
	fprintf(stderr,
	    "[NRLIB-PEF-FINALIZE] MEASURE(before): NR record+8 [0x%08x]=%08x (expect 0=unpublished)\n"
	    "[NRLIB-PEF-FINALIZE]   +0x1c list head [0x%08x]=%08x   $ABE9 [0x%08x]=%08x (expect _Unimpl)\n"
	    "[NRLIB-PEF-FINALIZE]   $AA5A RD header words: [+0]=%08x [+4]=%08x [+8]=%08x\n",
	    NR_BODY_CELL, nr_body_before, CFM_LIST_HEAD, list_head_before,
	    ABE9_CELL, abe9_before, rd_w0, rd_w1, rd_w2);
	fflush(stderr);

	// ---- entry guard ----
	uint32 entry_code = GSL_CODE;   // 0x500df890 (GetSharedLibrary sel +1)
	uint32 entry_toc  = GSL_TOC;    // 0x100535c4 (RD constant toc)
	if (!(is_rom(entry_code) || is_ram(entry_code))) {
		fprintf(stderr,
		    "[NRLIB-PEF-FINALIZE] ABORT: pinned GetSharedLibrary code=%08x is neither ROM nor arena RAM. "
		    "No call made; state untouched.\n",
		    entry_code);
		for (int i = 0; i < 32; i++) gpr(i) = s_gpr[i];
		lr() = s_lr; ctr() = s_ctr; pc() = s_pc;
		set_cr(s_cr); set_xer(s_xer);
		return;
	}

	// RAM-guarded scratch band carved out of the snapshotted stack, well clear of the 0x40 linkage
	// headroom and any callee frame. MUST be RAM (never ROM) — the CFM writes through these ptrs and
	// reads the libName string. Reuses canary-4's scratch layout, plus a Str63 libName buffer below.
	auto ram_ok = [&](uint32 ea) -> bool {
		return is_ram(ea) || (ea >= 0x60000000u && ea < 0x70000000u);
	};
	const uint32 libName_buf = s_gpr[1] - 0x360;   // 32-byte Str63 "NameRegistryLib" buffer
	const uint32 errName_buf = s_gpr[1] - 0x300;   // 256-byte Str255 errName buffer  [-0x300, -0x200)
	const uint32 p_connID    = s_gpr[1] - 0x320;   // &connID   (4 bytes)
	const uint32 p_mainAddr  = s_gpr[1] - 0x324;   // &mainAddr (4 bytes)
	const bool scratch_ram = ram_ok(libName_buf) && ram_ok(errName_buf)
	                       && ram_ok(p_connID) && ram_ok(p_mainAddr);
	if (!scratch_ram) {
		fprintf(stderr,
		    "[NRLIB-PEF-FINALIZE] ABORT: scratch band not RAM (libName=%08x errName=%08x connID=%08x "
		    "mainAddr=%08x sp=%08x). No call made; state untouched.\n",
		    libName_buf, errName_buf, p_connID, p_mainAddr, s_gpr[1]);
		for (int i = 0; i < 32; i++) gpr(i) = s_gpr[i];
		lr() = s_lr; ctr() = s_ctr; pc() = s_pc;
		set_cr(s_cr); set_xer(s_xer);
		return;
	}

	// Build the Str63 libName "NameRegistryLib" (Pascal string: len byte then ASCII bytes). The
	// connect resolver's name compare is case-insensitive Str63 content match (contract doc).
	static const char kLibName[] = "NameRegistryLib";
	const uint32 name_len = (uint32)(sizeof(kLibName) - 1);   // 15
	WriteMacInt8(libName_buf, (uint8)name_len);
	for (uint32 i = 0; i < name_len; i++)
		WriteMacInt8(libName_buf + 1 + i, (uint8)kLibName[i]);
	WriteMacInt8(errName_buf, 0);   // length byte 0 = empty Str255
	WriteMacInt32(p_connID, 0);
	WriteMacInt32(p_mainAddr, 0);

	gpr(1) -= 64;              // linkage headroom (restored after the call)
	gpr(2) = entry_toc;        // r2 := the entry's TVector TOC (CFM fragment RTOC)
	gpr(3) = libName_buf;      // libName   = Str63 "NameRegistryLib"
	gpr(4) = GSL_ARCHTYPE;     // archType  = 'pwpc'
	gpr(5) = GSL_LOADFLAGS;    // loadFlags = kReferenceCFrag (1)
	gpr(6) = p_connID;         // &connID
	gpr(7) = p_mainAddr;       // &mainAddr
	gpr(8) = errName_buf;      // &errName (Str255)

	fprintf(stderr,
	    "[NRLIB-PEF-FINALIZE] CALL(live-CFM GetSharedLibrary, $AA5A sel +1): code=%08x r2(toc)=%08x r1=%08x(-64)\n"
	    "[NRLIB-PEF-FINALIZE]   r3(libName)=%08x \"NameRegistryLib\" r4(archType)=%08x r5(loadFlags)=%08x\n"
	    "[NRLIB-PEF-FINALIZE]   r6(&connID)=%08x r7(&mainAddr)=%08x r8(&errName Str255)=%08x\n",
	    entry_code, (uint32)gpr(2), (uint32)gpr(1),
	    (uint32)gpr(3), (uint32)gpr(4), (uint32)gpr(5),
	    (uint32)gpr(6), (uint32)gpr(7), (uint32)gpr(8));
	fflush(stderr);

	execute_ppc(entry_code);
	const uint32 ret = gpr(3);   // GetSharedLibrary OSErr
	gpr(1) += 64;

	// Capture out-params.
	const uint32 out_connID   = rd(p_connID);
	const uint32 out_mainAddr = rd(p_mainAddr);
	const uint32 errName_len  = ReadMacInt8(errName_buf) & 0xff;

	// ---- MEASURE phase (read-only, AFTER the GetSharedLibrary call) ----
	const uint32 nr_body_after  = rd(NR_BODY_CELL);
	const uint32 list_head_after= rd(CFM_LIST_HEAD);
	const uint32 abe9_after     = rd(ABE9_CELL);
	fprintf(stderr,
	    "[NRLIB-PEF-FINALIZE] RETURN: GetSharedLibrary r3=%08x (%d OSErr)  connID=%08x mainAddr=%08x  errName len=%u\n"
	    "[NRLIB-PEF-FINALIZE] MEASURE(after): NR record+8 [0x%08x] %08x -> %08x %s\n"
	    "[NRLIB-PEF-FINALIZE]   +0x1c list head [0x%08x] %08x -> %08x %s\n"
	    "[NRLIB-PEF-FINALIZE]   $ABE9 [0x%08x] %08x -> %08x %s\n"
	    "[NRLIB-PEF-FINALIZE] WATCH (measured externally by the coordinator boot): PARK-CLEAR past 0x%08x.\n"
	    "[NRLIB-PEF-FINALIZE]   => by-name GSL installs $ABE9 + clears park => faithful connect+init fired.\n",
	    ret, (int32)ret, out_connID, out_mainAddr, errName_len,
	    NR_BODY_CELL, nr_body_before, nr_body_after,
	    (nr_body_after != nr_body_before) ? "(CHANGED)" : "(unchanged)",
	    CFM_LIST_HEAD, list_head_before, list_head_after,
	    (list_head_after != list_head_before) ? "(CHANGED)" : "(unchanged)",
	    ABE9_CELL, abe9_before, abe9_after,
	    (abe9_after != abe9_before) ? "(INSTALLED/CHANGED)" : "(unchanged)",
	    PARK_PC);
	fflush(stderr);

	// ---- INIT LEG (the proven two-step): GSL/GMF only PREPARE (record+8 fills) but DEFER init
	// (measured: init 0x50181a50 = 0 hits after the connect). NRLib's RunInitBlocks — the routine that
	// installs $ABE9 — is a deferred step. Run the (bypassed) real init with the fragment's real prepared
	// RTOC (body[+4]), the same body-derived derivation canary-4 step-C proved clears the park. This runs
	// REAL guest code (no forge); the only deviation from a real boot is that WE pump the bypassed init
	// here rather than the guest's deferred drainer (the max-fidelity B2 follow-up). Semi-faithful, gated.
	const uint32 NRLIB_INIT = 0x50181a50u;   // NRLib RunInitBlocks (installs $ABE9); needs only r2=RTOC
	if (nr_body_after != 0) {
		const uint32 init_rtoc = ReadMacInt32(nr_body_after + 4);   // body[+4] = NRLib's prepared RTOC
		const uint32 init_code0 = ReadMacInt32(nr_body_after);      // body[+0] = a TVector code (plausibility)
		const bool rtoc_ok = guest_range_ok(init_rtoc, RAMBase, 0x10000000u)   // #1173: guest_ptr_bounds.h
		                  && (init_code0 >= 0x50000000u && init_code0 < 0x60000000u);
		if (rtoc_ok && nrlib_finalize_seam() == 2) {
			// seam-2 DISAMBIGUATOR: DON'T run the suspect init here (nested in the CFM sweep at
			// prepare#2). Stash the valid body-derived RTOC and let the quiescent-seam wrapper run
			// it after the sweep unwinds. GSL-prepare (the RAM body 0x100578e8) still happened here.
			s_nrlib_deferred_init_rtoc    = init_rtoc;
			s_nrlib_deferred_init_pending = true;
			fprintf(stderr,
			    "[NRLIB-PEF-FINALIZE] INIT DEFERRED (seam=2): stashed r2=body[+4]=%08x (body=%08x); "
			    "will run NRLib init 0x%08x at first quiescent post-sweep block.\n",
			    init_rtoc, nr_body_after, NRLIB_INIT);
			fflush(stderr);
		} else if (rtoc_ok) {
			gpr(1) = s_gpr[1] - 64;      // fresh linkage headroom
			gpr(2) = init_rtoc;          // NRLib init reads only r2 (prologue clobbers r3)
			fprintf(stderr,
			    "[NRLIB-PEF-FINALIZE] INIT: run NRLib init 0x%08x with r2=body[+4]=%08x (body=%08x)\n",
			    NRLIB_INIT, init_rtoc, nr_body_after);
			fflush(stderr);
			execute_ppc(NRLIB_INIT);
			gpr(1) += 64;
			const uint32 abe9_post_init = rd(ABE9_CELL);
			fprintf(stderr,
			    "[NRLIB-PEF-FINALIZE] INIT done: $ABE9 [0x%08x] %08x -> %08x %s  (PARK-CLEAR measured externally)\n",
			    ABE9_CELL, abe9_after, abe9_post_init,
			    (abe9_post_init != abe9_after) ? "(INSTALLED)" : "(unchanged)");
			fflush(stderr);
		} else {
			fprintf(stderr,
			    "[NRLIB-PEF-FINALIZE] INIT SKIP: body-derived RTOC invalid (body=%08x [+4]=%08x [+0]=%08x)\n",
			    nr_body_after, init_rtoc, init_code0);
			fflush(stderr);
		}
	}

	// Restore the trapped-from state so the 0x500dcbb4 block runs as if untouched (only the live
	// CFM's own store mutations — the connection we just caused — persist).
	for (int i = 0; i < 32; i++) gpr(i) = s_gpr[i];
	lr() = s_lr; ctr() = s_ctr; pc() = s_pc;
	set_cr(s_cr); set_xer(s_xer);
}

// #101 B2 DISAMBIGUATOR (seam 2). Run the deferred NRLib init (0x50181a50) from a QUIESCENT
// post-CFM-sweep block, using the RTOC that the GSL-prepare stashed at prepare#2. This is the
// SAME init poke as the inline two-step, but fired OFF the reentrant mid-prepare#2 seam and on
// the quiescent block's own (valid, unwound) stack. If the wild-SP crash 0x6806e2c0 VANISHES vs
// the seam-0 baseline => reentrancy/context (b); if it PERSISTS byte-identically => genuine wall (a).
void sheepshaver_cpu::m18_nrlib_run_deferred_init()
{
	if (!s_nrlib_deferred_init_pending) return;
	s_nrlib_deferred_init_pending = false;   // one-shot

	const uint32 NRLIB_INIT = 0x50181a50u;
	const uint32 ABE9_CELL  = 0x00001da4u;
	const uint32 init_rtoc  = s_nrlib_deferred_init_rtoc;

	// Snapshot the quiescent block's architectural state (restored after; the persistent effect is
	// only whatever NRLib's own RunInitBlocks writes — i.e. the $ABE9 install we want).
	uint32 s_gpr[32];
	for (int i = 0; i < 32; i++) s_gpr[i] = gpr(i);
	const uint32 s_lr = lr(), s_ctr = ctr(), s_pc = pc();
	const uint32 s_cr = get_cr(), s_xer = get_xer();

	const uint32 abe9_before = (ABE9_CELL < 0x00010000u) ? ReadMacInt32(ABE9_CELL) : 0;
	fprintf(stderr,
	    "[NRLIB-PEF-FINALIZE] DEFERRED-INIT (seam=2, quiescent block pc=%08x sp=%08x): run NRLib init "
	    "0x%08x with r2=%08x; $ABE9 [0x%08x]=%08x before.\n",
	    s_pc, s_gpr[1], NRLIB_INIT, init_rtoc, ABE9_CELL, abe9_before);
	fflush(stderr);

	gpr(1) = s_gpr[1] - 64;     // fresh linkage headroom on the quiescent block's own stack
	gpr(2) = init_rtoc;         // NRLib init reads only r2
	execute_ppc(NRLIB_INIT);
	gpr(1) += 64;

	const uint32 abe9_after = (ABE9_CELL < 0x00010000u) ? ReadMacInt32(ABE9_CELL) : 0;
	fprintf(stderr,
	    "[NRLIB-PEF-FINALIZE] DEFERRED-INIT done: $ABE9 [0x%08x] %08x -> %08x %s  (PARK-CLEAR + wild-SP measured externally)\n",
	    ABE9_CELL, abe9_before, abe9_after,
	    (abe9_after != abe9_before) ? "(INSTALLED)" : "(unchanged)");
	fflush(stderr);

	// Restore the quiescent block's state so it resumes as if untouched.
	for (int i = 0; i < 32; i++) gpr(i) = s_gpr[i];
	lr() = s_lr; ctr() = s_ctr; pc() = s_pc;
	set_cr(s_cr); set_xer(s_xer);
}

/* #436 v02.13 interrupt-attachment A/B (DIAGNOSTIC-ONLY, default-OFF).
 *
 * v02.13's MotherBoardHAL CreateInterruptTree initializer runs before the OF
 * device nodes it wants are eligible in NameRegistry. Unlike v02.27's newer
 * DriverServicesLib, it has no later per-node attachment fallback, so the
 * KeyLargo ATA AIM reaches AddBus without its ROM-defined `driver-ist` property.
 *
 * A later full-initializer re-drive was falsified: that routine enumerates the
 * internal NameRegistry while this profile's ATA node is visible through the
 * OF-CI-backed RegEntryID consumed by AddBus. This experiment instead drives the
 * same MotherBoardHAL import stubs and DriverServices public entries against the
 * exact RegEntryID already present in the natural AddBus PB. It captures the
 * guest-allocated category sets at CreateInterruptTree's return, derives each
 * vector's category/member from the guest's low-memory route tables, publishes
 * only those existing identities, and reads the result back. No static set IDs,
 * later-ROM payloads, or ATA-AIM bypass are used.
 */
namespace {

/* Normal-chain #436 retirement ledger. The older instruction tracer required
 * NS_JIT_NO_CHAIN=1, but that changes the scheduling path whose final ATA event
 * we need to observe. This deliberately records only block containment and a
 * bounded tail: counts establish liveness, while the tail orders the last
 * handler/dequeue edges without claiming mid-block register precision. */
enum v0213_ata_edge {
	V0213_ATA_HANDLER = 1,
	V0213_ATA_HANDLER_RETURN,
	V0213_ATA_DISPATCH_RETURN,
	V0213_ATA_NOTIFY,
	V0213_ATA_IO_DONE,
	V0213_ATA_DEQUEUE_GATE,
	V0213_ATA_DEQUEUE_CALL,
	V0213_ATA_TRAP4,
	V0213_ATA_DEQUEUE_POST,
	V0213_ATA_IACK_VECTOR,
	V0213_ATA_IACK_DECISION
};
struct v0213_debug_entry {
	uint64 hits;
	uint32 r1, lr, srr0, srr1, sprg0, sprg3;
};
struct v0213_ata_handler {
	uint32 descriptor, code, toc, refcon, member;
	uint64 entries;
};
struct v0213_ata_edge_event {
	uint64 seq;
	uint32 edge, pc, r3, r4, r5, lr;
};
static v0213_ata_handler s_v0213_ata_handlers[2] = {};
static v0213_ata_edge_event s_v0213_ata_edges[64] = {};
static uint64 s_v0213_ata_edge_counts[12] = {};
static uint64 s_v0213_ata_edge_seq = 0;
static bool s_v0213_ata_edge_dump_registered = false;
static v0213_debug_entry s_v0213_debug_entry = {};

static void v0213_ata_edge_record(uint32 edge, uint32 pc,
	uint32 r3, uint32 r4, uint32 r5, uint32 return_pc)
{
	if (edge == 0 || edge >= 12)
		return;
	v0213_ata_edge_event &event = s_v0213_ata_edges[s_v0213_ata_edge_seq % 64u];
	event.seq = s_v0213_ata_edge_seq++;
	event.edge = edge;
	event.pc = pc;
	event.r3 = r3;
	event.r4 = r4;
	event.r5 = r5;
	event.lr = return_pc;
	s_v0213_ata_edge_counts[edge]++;
}

static void v0213_ata_edge_dump()
{
	fprintf(stderr,
	    "[V0213-ATA-EDGE] summary handlers={m%u:%08x/%llu,m%u:%08x/%llu} "
	    "return=%llu dispatch=%llu notify=%llu io-done=%llu "
	    "dequeue={gate:%llu,call:%llu,trap4:%llu,post:%llu} "
	    "iack={vector:%llu,decision:%llu} retained=%llu/64\n",
	    s_v0213_ata_handlers[0].member, s_v0213_ata_handlers[0].code,
	    (unsigned long long)s_v0213_ata_handlers[0].entries,
	    s_v0213_ata_handlers[1].member, s_v0213_ata_handlers[1].code,
	    (unsigned long long)s_v0213_ata_handlers[1].entries,
	    (unsigned long long)s_v0213_ata_edge_counts[V0213_ATA_HANDLER_RETURN],
	    (unsigned long long)s_v0213_ata_edge_counts[V0213_ATA_DISPATCH_RETURN],
	    (unsigned long long)s_v0213_ata_edge_counts[V0213_ATA_NOTIFY],
	    (unsigned long long)s_v0213_ata_edge_counts[V0213_ATA_IO_DONE],
	    (unsigned long long)s_v0213_ata_edge_counts[V0213_ATA_DEQUEUE_GATE],
	    (unsigned long long)s_v0213_ata_edge_counts[V0213_ATA_DEQUEUE_CALL],
	    (unsigned long long)s_v0213_ata_edge_counts[V0213_ATA_TRAP4],
	    (unsigned long long)s_v0213_ata_edge_counts[V0213_ATA_DEQUEUE_POST],
	    (unsigned long long)s_v0213_ata_edge_counts[V0213_ATA_IACK_VECTOR],
	    (unsigned long long)s_v0213_ata_edge_counts[V0213_ATA_IACK_DECISION],
	    (unsigned long long)(s_v0213_ata_edge_seq < 64u ? s_v0213_ata_edge_seq : 64u));
	fprintf(stderr,
	    "[V0213-NK-DEBUG] entries=%llu first={r1:%08x lr:%08x srr0:%08x "
	    "srr1:%08x sprg0:%08x sprg3:%08x}\n",
	    (unsigned long long)s_v0213_debug_entry.hits,
	    s_v0213_debug_entry.r1, s_v0213_debug_entry.lr,
	    s_v0213_debug_entry.srr0, s_v0213_debug_entry.srr1,
	    s_v0213_debug_entry.sprg0, s_v0213_debug_entry.sprg3);
	const uint64 retained = s_v0213_ata_edge_seq < 64u ? s_v0213_ata_edge_seq : 64u;
	const uint64 oldest = s_v0213_ata_edge_seq - retained;
	for (uint64 i = 0; i < retained; ++i) {
		const v0213_ata_edge_event &event = s_v0213_ata_edges[(oldest + i) % 64u];
		fprintf(stderr,
		    "[V0213-ATA-EDGE #%llu] edge=%u pc=%08x r3=%08x r4=%08x "
		    "r5=%08x lr=%08x\n",
		    (unsigned long long)event.seq, event.edge, event.pc, event.r3,
		    event.r4, event.r5, event.lr);
	}
}

} // namespace

void sheepshaver_cpu::m18_v0213_interrupt_attach(uint32 block_pc,
	uint32 block_end)
{
	static uint32 s_motherboard_toc = 0;
	static uint32 s_driver_services_toc = 0;
	static uint32 s_source_sets[8] = {0};
	static uint32 s_endpoint_sets[8] = {0};
	static uint32 s_natural_handler_sets[8] = {0};
	static bool s_natural_sets_captured = false;
	static bool s_ata_properties_early = false;
	static uint32 s_properties_early_mask = 0u;
	static bool s_bootstrap_retire_reported = false;
	static bool s_fired = false;
	static bool s_refused = false;
	static bool s_closure_pending = false;
	static bool s_closure_early_committed = false;
	static bool s_closure_committing = false;
	static uint32 s_closure_install_inflight = 0u;
	static uint32 s_closure_installed_mask = 0u;
	static uint32 s_closure_globals = 0u;
	static uint32 s_closure_table = 0u;
	static uint32 s_closure_route_count = 0u;
	static uint32 s_closure_nodes[8] = {0u};
	static uint32 s_closure_slots[8] = {0u};
	static uint32 s_closure_vectors[8] = {0u};
	static uint32 s_closure_sets[8] = {0u};
	static uint32 s_closure_members[8] = {0u};
	(void)block_end;

	if (!MachineEnvFlag("NS_M18_V0213_INTERRUPT_ATTACH"))
		return;

	// Exact decoded legacy NanoKernel identities. v02.21 carries byte-identical
	// MotherBoardHAL and DriverServices routines at independently measured PEF
	// relocations; later ROMs own the late per-node attachment and remain no-ops.
	const uint32 rom_virt = TrampolineRomVirt();
	const uint32 nk_version = rom_virt
	    ? ReadMacInt32(rom_virt + 0x310004u) : 0u;
	const bool is_v0213 = nk_version == 0x02130009u;
	const bool is_v0221 = nk_version == 0x0221000bu;
	if (!TrampolineLoaderRan() || (!is_v0213 && !is_v0221))
		return;
	const uint32 motherboard_delta = is_v0221 ? 0x27c0u : 0u;
	const uint32 driver_services_delta = is_v0221 ? 0x25e4u : 0u;
	const int32 native_ata_delta = is_v0221 ? -0x3630 : 0;
	const uint32 CREATE_INTERRUPT_TREE = 0x5019c3acu + motherboard_delta;
	const uint32 CREATE_INTERRUPT_TREE_RETURN = 0x5019cab8u + motherboard_delta;
	const uint32 CREATE_SOURCE_TREE = 0x5018cbf0u + driver_services_delta;
	const uint32 INSTALL_INTERRUPT_FUNCTIONS = 0x5018d048u + driver_services_delta;
	const uint32 INSTALL_INTERRUPT_FUNCTIONS_RETURN = 0x5018d100u + driver_services_delta;
	const uint32 ATTACH_INTERRUPT_PROPERTY = 0x5019dd34u + motherboard_delta;
	const uint32 INTERRUPT_ALLOC = 0x5019df60u + motherboard_delta;
	const uint32 NATIVE_ATA_MGR = (uint32)(0x501e3940 + native_ata_delta);
	/* JIT callbacks name the compiled block, not necessarily the instruction
	 * that motivated it. Normalize a containing block to one exact ROM landmark;
	 * this preserves the existing register contracts and avoids treating block-
	 * entry state as if it came from a mid-block instruction. */
	const uint32 callback_targets[] = {
		CREATE_INTERRUPT_TREE, CREATE_INTERRUPT_TREE_RETURN, CREATE_SOURCE_TREE,
		INSTALL_INTERRUPT_FUNCTIONS, INSTALL_INTERRUPT_FUNCTIONS_RETURN,
		NATIVE_ATA_MGR, 0x5018c818u, 0x5018c9d4u,
		0x501e285cu, 0x501e45d0u, 0x6806c4d0u, 0x6806c4e8u,
		0x6806e8d0u, 0x6806c4f0u, 0x00f2146cu, 0x00f21504u,
		0x00f226c0u
	};
	for (unsigned i = 0;
	     i < sizeof(callback_targets) / sizeof(callback_targets[0]); ++i) {
		if (block_pc <= callback_targets[i] && callback_targets[i] < block_end) {
			block_pc = callback_targets[i];
			break;
		}
	}
	for (unsigned i = 0; i < 2u; ++i) {
		if (s_v0213_ata_handlers[i].code &&
		    block_pc <= s_v0213_ata_handlers[i].code &&
		    s_v0213_ata_handlers[i].code < block_end) {
			block_pc = s_v0213_ata_handlers[i].code;
			break;
		}
	}
	if (block_pc == 0x00f226c0u) {
		if (s_v0213_debug_entry.hits++ == 0) {
			s_v0213_debug_entry.r1 = gpr(1);
			s_v0213_debug_entry.lr = lr();
			s_v0213_debug_entry.srr0 = srr0_reg();
			s_v0213_debug_entry.srr1 = srr1_reg();
			s_v0213_debug_entry.sprg0 = sprg_reg(0);
			s_v0213_debug_entry.sprg3 = sprg_reg(3);
		}
		return;
	}
	auto is_guest_ram = [](uint32 ea) -> bool {
		return guest_range_ok(ea, RAMBase, 0x0f000000u) ||   // #1173: guest_ptr_bounds.h
		       (ea >= 0x60000000u && ea < 0x70000000u);
	};
	auto call_guest = [&](uint32 code, uint32 toc,
	                     const uint32 *args, int nargs) -> int32 {
		uint32 call_gpr[32];
		for (int i = 0; i < 32; ++i) call_gpr[i] = gpr(i);
		const uint32 call_lr = lr(), call_ctr = ctr(), call_pc = pc();
		const uint32 call_cr = get_cr(), call_xer = get_xer();
		gpr(1) = call_gpr[1] - 0x1000u;
		gpr(2) = toc;
		for (int i = 0; i < nargs; ++i) gpr(3 + i) = args[i];
		execute_ppc(code);
		const int32 result = (int32)(uint32)gpr(3);
		for (int i = 0; i < 32; ++i) gpr(i) = call_gpr[i];
		lr() = call_lr; ctr() = call_ctr; pc() = call_pc;
		set_cr(call_cr); set_xer(call_xer);
		return result;
	};
	/* Read-only ordering witness. The replacement route table must not become
	 * visible while the synthetic bootstrap source is still in service: doing
	 * so changes the completion path of the already-delivered level-1 interrupt.
	 * Record the first later PPC block boundary only after the real PIC model has
	 * observed a balanced IACK/EOI. No PIC or guest state is changed here. */
	if (s_natural_sets_captured && !s_bootstrap_retire_reported &&
	    OpenPICSourceRetiredRegistered(OPENPIC_IRQ_HOST)) {
		s_bootstrap_retire_reported = true;
		fprintf(stderr,
		    "[V0213-INTERRUPT-ORDER] bootstrap source 0x%02x retired "
		    "before PPC block=%08x; route publication may proceed\n",
		    OPENPIC_IRQ_HOST, block_pc);
		fflush(stderr);
	}

	/* Observe the natural platform installs and the later ATA AIM replacement.
	 * This must remain live after the attachment A/B fires: the distinction we
	 * need is precisely whether the consumer subsequently installs its primary
	 * handler on the property pair.  Arguments follow the public
	 * InstallInterruptFunctions(set, member, refCon, handler, enabler, disabler)
	 * contract; no guest state is changed. */
	if (block_pc == INSTALL_INTERRUPT_FUNCTIONS) {
		static unsigned s_install_reports = 0;
		/* CreateInterruptTree installs each category's natural platform primary
		 * on an intermediate set, not on the later per-device endpoint set.  The
		 * exact v02.13 handler descriptors identify those guest-created sets. */
		const uint32 observed_handler = gpr(6);
		const uint32 observed_code = is_guest_ram(observed_handler)
		    ? ReadMacInt32(observed_handler) : 0u;
		if (observed_code == 0x5019bb7cu + motherboard_delta)
			s_natural_handler_sets[1] = gpr(3);
		else if (observed_code == 0x5019bba8u + motherboard_delta)
			s_natural_handler_sets[2] = gpr(3);
		else if (observed_code == 0x5019bc00u + motherboard_delta)
			s_natural_handler_sets[4] = gpr(3);
		if (s_closure_pending && !s_closure_committing &&
		    gpr(3) == s_endpoint_sets[2] &&
		    (gpr(4) == 2u || gpr(4) == 3u) && gpr(6) != 0u) {
			s_closure_install_inflight = gpr(4);
			const unsigned index = gpr(4) - 2u;
			s_v0213_ata_handlers[index].descriptor = gpr(6);
			s_v0213_ata_handlers[index].code = observed_code;
			s_v0213_ata_handlers[index].toc = is_guest_ram(gpr(6))
			    ? ReadMacInt32(gpr(6) + 4u) : 0u;
			s_v0213_ata_handlers[index].refcon = gpr(5);
			s_v0213_ata_handlers[index].member = gpr(4);
			if (!s_v0213_ata_edge_dump_registered) {
				s_v0213_ata_edge_dump_registered = true;
				atexit(v0213_ata_edge_dump);
			}
		}
		if (s_install_reports++ < 24u) {
			const uint32 handler = gpr(6);
			fprintf(stderr,
			    "[V0213-INTERRUPT-ATTACH] observed InstallInterruptFunctions "
			    "set=%08x member=%u refCon=%08x handler=%08x "
			    "enabler=%08x disabler=%08x lr=%08x handler-fd={%08x,%08x}\n",
			    gpr(3), gpr(4), gpr(5), handler, gpr(7), gpr(8),
			    lr(),
			    is_guest_ram(handler) ? ReadMacInt32(handler) : 0u,
			    is_guest_ram(handler) ? ReadMacInt32(handler + 4u) : 0u);
			fflush(stderr);
		}
		return;
	}

	for (unsigned i = 0; i < 2u; ++i) {
		if (s_v0213_ata_handlers[i].code &&
		    block_pc == s_v0213_ata_handlers[i].code) {
			s_v0213_ata_handlers[i].entries++;
			v0213_ata_edge_record(V0213_ATA_HANDLER, block_pc,
			    gpr(3), gpr(4), gpr(5), lr());
			return;
		}
	}
	struct fixed_edge { uint32 pc, edge; };
	static const fixed_edge fixed_edges[] = {
		{0x5018c818u, V0213_ATA_HANDLER_RETURN},
		{0x5018c9d4u, V0213_ATA_DISPATCH_RETURN},
		{0x501e285cu, V0213_ATA_NOTIFY},
		{0x501e45d0u, V0213_ATA_IO_DONE},
		{0x6806c4d0u, V0213_ATA_DEQUEUE_GATE},
		{0x6806c4e8u, V0213_ATA_DEQUEUE_CALL},
		{0x6806e8d0u, V0213_ATA_TRAP4},
		{0x6806c4f0u, V0213_ATA_DEQUEUE_POST},
		{0x00f2146cu, V0213_ATA_IACK_VECTOR},
		{0x00f21504u, V0213_ATA_IACK_DECISION}
	};
	for (unsigned i = 0; i < sizeof(fixed_edges) / sizeof(fixed_edges[0]); ++i) {
		if (block_pc == fixed_edges[i].pc) {
			v0213_ata_edge_record(fixed_edges[i].edge, block_pc,
			    gpr(3), gpr(4), gpr(5), lr());
			return;
		}
	}
	if (block_pc == INSTALL_INTERRUPT_FUNCTIONS_RETURN) {
		if (!s_closure_pending || s_closure_committing ||
		    (s_closure_install_inflight != 2u &&
		     s_closure_install_inflight != 3u))
			return;
		const uint32 completed_member = s_closure_install_inflight;
		s_closure_install_inflight = 0u;
		s_closure_installed_mask |= 1u << (completed_member - 2u);
		fprintf(stderr,
		    "[V0213-INTERRUPT-CLOSURE] ATA handler member %u install returned "
		    "successfully (mask=%u/3)\n",
		    completed_member, s_closure_installed_mask);
		if (s_closure_installed_mask != 3u)
			return;

		s_closure_committing = true;
		int32 result = 0;
		/* v02.13 leaves the DR-emulator's low-memory Kernel Data Pointer at
		 * the pre-launch branch word 0x48000028. The first post-ATA volatile
		 * trap prologue loads that cell and immediately stores at KDP+0x18;
		 * with the stale word this is the measured 0x48000040 fault. Publish
		 * only the KDP derived from the live SDR1, and require its independently
		 * republished context pointer before changing the exact stale preimage.
		 * Later ROMs publish this cell themselves and never enter this exact-
		 * v02.13 closure. */
		const uint32 live_kdp = ns_nk_live_kdp_base(sdr1_reg());
		const uint32 old_xlm_kd = ReadMacInt32(XLM_KERNEL_DATA);
		const bool live_kdp_valid = live_kdp != 0x68ffe000u &&
		    live_kdp >= guest_min_valid_addr(RAMBase) &&   // #1173: guest_ptr_bounds.h floor (was bare RAMBase, #1163)
		    (uint64)live_kdp + 0x2000u <= (uint64)RAMBase + RAMSize &&
		    ReadMacInt32(live_kdp + 0x65cu) == live_kdp + 0x1000u;
		if (!live_kdp_valid ||
		    (old_xlm_kd != 0x48000028u && old_xlm_kd != live_kdp))
			result = -50;
		const uint32 platform_enabler = ReadMacInt32(s_motherboard_toc - 0x1cu);
		const uint32 platform_disabler = s_motherboard_toc + 0x4cu;
		/* CreateInterruptTree's natural per-node path first applies option 2 to
		 * each category endpoint set, then installs MotherBoardHAL's platform
		 * enabler/disabler on every attached member (0x5019c5e0..0x5019c614 and
		 * 0x5019c8c0..0x5019c8d8). Reproduce that exact guest API sequence for
		 * every independently derived route. A later device driver supplies only
		 * its nonzero primary handler/refCon, so DriverServices preserves these
		 * platform functions; the zero handler below likewise preserves the ATA
		 * primaries which have just returned successfully. */
		for (uint32 which = 0;
		     !s_closure_early_committed &&
		     which < s_closure_route_count && result == 0; ++which) {
			bool first_for_set = true;
			for (uint32 prior = 0; prior < which; ++prior)
				if (s_closure_sets[prior] == s_closure_sets[which]) {
					first_for_set = false;
					break;
				}
			if (first_for_set) {
				const uint32 options_args[] = {s_closure_sets[which], 2u};
				result = call_guest(0x5019df30u + motherboard_delta,
				                    s_motherboard_toc,
				                    options_args, 2);
			}
		}
		for (uint32 which = 0;
		     !s_closure_early_committed &&
		     which < s_closure_route_count && result == 0; ++which) {
			const uint32 install_args[] = {
				s_closure_sets[which], s_closure_members[which], 0u, 0u,
				platform_enabler, platform_disabler
			};
			result = call_guest(INSTALL_INTERRUPT_FUNCTIONS,
			                    s_driver_services_toc, install_args, 6);
		}
		if (result == 0) {
			if (old_xlm_kd == 0x48000028u)
				WriteMacInt32(XLM_KERNEL_DATA, live_kdp);
			if (!s_closure_early_committed) {
				for (uint32 which = 0; which < s_closure_route_count; ++which) {
					const uint32 row = s_closure_globals + 0xa28u +
					    s_closure_slots[which] * 20u;
					WriteMacInt32(row + 4u, s_closure_nodes[which]);
					WriteMacInt32(row + 12u, s_closure_nodes[which]);
					WriteMacInt16(row + 18u, 1u);
				}
				WriteMacInt32(s_closure_globals + 0x1068u, s_closure_table);
				for (uint32 which = 0; which < s_closure_route_count; ++which) {
					/* Cuda is already live through the ROM-installed direct callback.
					 * Its System-owned endpoint remains incomplete even after low-memory
					 * vector $64 moves to RAM: the bounded deferred-enable control clears
					 * this callback and reproduces the gpch999 stall. Keep that authentic
					 * callback until the missing endpoint owner is understood. ATA differs:
					 * both native endpoint handlers have just installed successfully, so
					 * those routes must be enabled before disk I/O can run. */
					const bool cuda_direct_route =
					    s_closure_slots[which] == 1u &&
					    s_closure_vectors[which] == 25u &&
					    s_closure_sets[which] == s_endpoint_sets[1] &&
					    s_closure_members[which] == 1u;
					if (cuda_direct_route)
						continue;
					const uint32 enable_args[] = {s_closure_vectors[which]};
					(void)call_guest(0x5019bd34u + motherboard_delta,
					                 s_motherboard_toc,
					                 enable_args, 1);
				}
			}
		}
		fprintf(stderr,
		    "[V0213-INTERRUPT-CLOSURE] COMMIT after both ATA handlers: "
		    "table=%08x routes=%u "
		    "XLM_KERNEL_DATA=%08x->%08x r3=%d\n",
		    s_closure_table, s_closure_route_count,
		    old_xlm_kd, ReadMacInt32(XLM_KERNEL_DATA), result);
		s_closure_pending = false;
		s_closure_committing = false;
		fflush(stderr);
		return;
	}

	if (s_fired || s_refused)
		return;

	if (block_pc == CREATE_INTERRUPT_TREE) {
		if (!s_motherboard_toc) {
			s_motherboard_toc = gpr(2);
			fprintf(stderr,
			    "[V0213-INTERRUPT-ATTACH] captured natural CreateInterruptTree "
			    "entry=0x%08x live-r2=0x%08x\n",
			    CREATE_INTERRUPT_TREE, s_motherboard_toc);
			fflush(stderr);
		}
		return;
	}
	if (block_pc == CREATE_INTERRUPT_TREE_RETURN && !s_natural_sets_captured) {
		for (uint32 category = 1u; category <= 7u; ++category) {
			s_source_sets[category] =
			    ReadMacInt32(gpr(1) + 0xb4u + category * 4u);
			s_endpoint_sets[category] =
			    ReadMacInt32(gpr(1) + 0xf4u + category * 4u);
		}
		s_natural_sets_captured = true;
		/* v02.13's ATA client must see driver-ist before AddBus,
		 * but publishing the replacement dispatch table here reroutes the still-in-
		 * service bootstrap level-1 interrupt before its EOI. Derive all six routes,
		 * attach only the required properties now, and leave the dispatch table/rows
		 * untouched.
		 * The compatibility reconstruction attaches only its ROM-derived display
		 * endpoint here; this lets the generated NDRV consume the authentic
		 * driver-ist before Open without publishing a live route too early.
		 * SCC retains its non-interrupt fallback.
		 * The post-ATA closure restores Cuda plus ATA: Cuda already has the natural
		 * category-1 platform handler, while publication still waits until both ATA
		 * primaries exist. */
		if (MachineEnvFlag("NS_M18_V0213_INTERRUPT_HELPER") &&
		    MachineEnvFlag("NS_M18_V0213_INTERRUPT_CLOSURE")) {
			const bool include_display = true;
			uint32 category_members[8] = {0u};
			uint32 route_count = 0u;
			uint32 ata_mask = 0u;
			bool display_identity = false;
			bool identities_valid = true;
			int32 early_result = 0;
			for (uint32 slot = 0; slot < 8u && identities_valid; ++slot) {
				const uint32 vector = ReadMacInt16(0x3f80u + slot * 2u);
				if (vector == 0xffffu)
					break;
				const uint32 category = ReadMacInt8(0x3f00u + slot);
				if (category == 0u || category > 7u ||
				    !is_guest_ram(s_endpoint_sets[category])) {
					identities_valid = false;
					break;
				}
				uint32 matches = 0u;
				for (uint32 probe = 0; probe < 64u; ++probe)
					if (ReadMacInt16(0x3f80u + probe * 2u) == vector)
						matches++;
				if (matches != 1u) {
					identities_valid = false;
					break;
				}
				const uint32 member = ++category_members[category];
				if (slot == 0u && vector == 29u && category == 2u && member == 1u)
					display_identity = true;
				if (slot == 2u && vector == 13u && category == 2u && member == 2u)
					ata_mask |= 1u;
				if (slot == 3u && vector == 14u && category == 2u && member == 3u)
					ata_mask |= 2u;
				if ((include_display && slot == 0u) || slot == 2u || slot == 3u) {
					/* v02.13's AAPL,interrupts values are one-based logical
					 * sources, while VectorLookupTable slots are zero-based.
					 * Keep that schema boundary explicit: passing the raw slot
					 * silently attached only one ATA member and left AddBus
					 * pending before its first GetDevConfig call. */
					const uint32 attach_args[] = {
						slot + 1u, s_endpoint_sets[category], member
					};
					early_result = call_guest(ATTACH_INTERRUPT_PROPERTY,
					    s_motherboard_toc, attach_args, 3);
					fprintf(stderr,
					    "[V0213-INTERRUPT-EARLY] AttachInterruptProperty "
					    "logical=%u vector=%u pair={%08x,%u} r3=%d\n",
					    slot + 1u, vector, s_endpoint_sets[category], member,
					    early_result);
					if (early_result != 0)
						break;
					s_properties_early_mask |= 1u << slot;
				}
				route_count++;
			}
			const uint32 expected_property_mask = include_display ? 0x0du : 0x0cu;
			identities_valid = identities_valid && route_count == 6u &&
			    ata_mask == 3u && (!include_display || display_identity) &&
			    s_properties_early_mask == expected_property_mask;
			if (!identities_valid && early_result == 0)
				early_result = -50;
			if (early_result != 0) {
				s_refused = true;
				fprintf(stderr,
				    "[V0213-INTERRUPT-EARLY] REFUSED property publication "
				    "identities=%d routes=%u ata-mask=%u display=%d r3=%d\n",
				    (int)identities_valid, route_count, ata_mask,
				    (int)display_identity, early_result);
			} else {
				s_ata_properties_early = true;
				fprintf(stderr,
				    "[V0213-INTERRUPT-EARLY] %s properties published; "
				    "dispatch table remains untouched until both ATA handlers return\n",
				    include_display ? "display+ATA" : "ATA");
			}
		}
		const uint32 globals = vm_read_memory_4(vm_read_memory_4(0x2b6u) + 0x210u);
		const uint32 records = globals
		    ? vm_read_memory_4(globals + 0x1068u) : 0u;
		fprintf(stderr,
		    "[V0213-INTERRUPT-ATTACH] captured natural tree sets "
		    "source={1:%08x 2:%08x 3:%08x 4:%08x} "
		    "endpoint={1:%08x 2:%08x 3:%08x 4:%08x} result=%d\n",
		    s_source_sets[1], s_source_sets[2], s_source_sets[3],
		    s_source_sets[4], s_endpoint_sets[1], s_endpoint_sets[2],
		    s_endpoint_sets[3], s_endpoint_sets[4],
		    (int32)(uint32)gpr(3));
		fprintf(stderr,
		    "[V0213-INTERRUPT-ATTACH] tree-return dispatch globals=%08x "
		    "table=%08x first={%08x,%08x,%04x} second={%08x,%08x,%04x}\n",
		    globals, records,
		    records ? vm_read_memory_4(records) : 0u,
		    records ? vm_read_memory_4(records + 4u) : 0u,
		    records ? vm_read_memory_2(records + 8u) : 0u,
		    records ? vm_read_memory_4(records + 10u) : 0u,
		    records ? vm_read_memory_4(records + 14u) : 0u,
		    records ? vm_read_memory_2(records + 18u) : 0u);
		fflush(stderr);
		return;
	}
	if (block_pc == CREATE_SOURCE_TREE) {
		if (!s_driver_services_toc) {
			s_driver_services_toc = gpr(2);
			fprintf(stderr,
			    "[V0213-INTERRUPT-ATTACH] captured natural DriverServices "
			    "CreateInterruptSourceTree entry=0x%08x live-r2=0x%08x\n",
			    CREATE_SOURCE_TREE, s_driver_services_toc);
			fflush(stderr);
		}
		return;
	}

	if (block_pc != NATIVE_ATA_MGR)
		return;

	const uint32 pb = gpr(3);
	// NativeATAMgr is a selector dispatcher. Ignore its other legitimate calls
	// (for example 0x91) and arm only on the measured AddATABus v2/0x93 PB.
	if (!is_guest_ram(pb) || ReadMacInt8(pb + 6u) != 2u ||
	    ReadMacInt8(pb + 18u) != 0x93u)
		return;
	if (!s_motherboard_toc || !s_driver_services_toc ||
	    !s_natural_sets_captured) {
		s_refused = true;
		fprintf(stderr,
		    "[V0213-INTERRUPT-ATTACH] REFUSED at NativeATAMgr: mb-toc=%08x "
		    "ds-toc=%08x sets-captured=%d pb=%08x version=%02x selector=%02x\n",
		    s_motherboard_toc, s_driver_services_toc,
		    (int)s_natural_sets_captured, pb,
		    (unsigned)ReadMacInt8(pb + 6u), (unsigned)ReadMacInt8(pb + 18u));
		fflush(stderr);
		return;
	}

	uint32 s_gpr[32];
	for (int i = 0; i < 32; i++) s_gpr[i] = gpr(i);
	const uint32 s_lr = lr(), s_ctr = ctr(), s_pc = pc();
	const uint32 s_cr = get_cr(), s_xer = get_xer();
	const uint32 regid = ReadMacInt32(pb + 48u);
	const uint32 call_stack = s_gpr[1] - 0x1000u;
	if (s_gpr[1] < 0x1000u || !is_guest_ram(s_gpr[1]) ||
	    !is_guest_ram(call_stack) || !is_guest_ram(regid) ||
	    (ReadMacInt32(regid) == 0 && ReadMacInt32(regid + 4u) == 0 &&
	     ReadMacInt32(regid + 8u) == 0 && ReadMacInt32(regid + 12u) == 0)) {
		s_refused = true;
		fprintf(stderr,
		    "[V0213-INTERRUPT-ATTACH] REFUSED: unsafe live state r1=%08x "
		    "call-stack=%08x regID=%08x\n",
		    s_gpr[1], call_stack, regid);
		fflush(stderr);
		return;
	}

	// Scratch lies below the trapped caller but well above the private nested-call
	// stack. No fixed arena addresses and no caller-frame overlap.
	const uint32 name = s_gpr[1] - 0x200u;
	const uint32 value_size = s_gpr[1] - 0x240u;
	const uint32 vectors = s_gpr[1] - 0x250u;
	const uint32 ist_value = s_gpr[1] - 0x2a0u;
	const uint32 verify_value = s_gpr[1] - 0x2c0u;
	for (uint32 p = verify_value; p < s_gpr[1]; p += 4u)
		WriteMacInt32(p, 0);
	auto put_cstr = [&](const char *text) {
		const uint32 n = (uint32)strlen(text);
		for (uint32 i = 0; i <= n; ++i)
			WriteMacInt8(name + i, (uint8)text[i]);
	};
	// Exact v02.13 entries. NameRegistry calls go through MotherBoardHAL's own
	// imported TVector stubs, so their target RTOC is resolved by guest linkage.
	const uint32 NR_PROPERTY_GET = 0x5019ded0u + motherboard_delta;
	const uint32 NR_PROPERTY_CREATE = 0x5019dfd8u + motherboard_delta;
	const uint32 NR_PROPERTY_SET = 0x5019dff0u + motherboard_delta;
	const uint32 CHANGE_INTERRUPT_SET_OPTIONS = 0x5019df30u + motherboard_delta;
	const uint32 DEFAULT_INTERRUPT_ENABLER = 0x5019bd34u + motherboard_delta;

	if (MachineEnvFlag("NS_M18_V0213_INTERRUPT_HELPER")) {
		s_fired = true;
		const char *keys[3] = {
			"AAPL,interrupt-priorities",
			"AAPL,interrupt-vectors",
			"AAPL,interrupts"
		};
		uint32 cells[3][2] = {{0}};
		int32 gets[3] = {-1, -1, -1};
		for (unsigned k = 0; k < 3u; ++k) {
			put_cstr(keys[k]);
			WriteMacInt32(value_size, 8u);
			const uint32 args[] = {regid, name, verify_value, value_size};
			gets[k] = call_guest(NR_PROPERTY_GET, s_motherboard_toc,
			                     args, 4);
			cells[k][0] = ReadMacInt32(verify_value);
			cells[k][1] = ReadMacInt32(verify_value + 4u);
		}
		int32 helper_result = 0;
		if (gets[0] != 0 || gets[1] != 0 || gets[2] != 0 ||
		    cells[0][0] != 2u || cells[0][1] != 2u ||
		    cells[1][0] != 13u || cells[1][1] != 14u ||
		    cells[2][0] != 3u || cells[2][1] != 4u ||
		    !s_endpoint_sets[2]) {
			helper_result = -50;
		} else {
			for (uint32 i = 0;
			     !s_ata_properties_early && i < 2u && helper_result == 0; ++i) {
				const uint32 args[] = {
					cells[2][i], s_endpoint_sets[2], i + 2u
				};
				helper_result = call_guest(ATTACH_INTERRUPT_PROPERTY,
				                           s_motherboard_toc, args, 3);
				fprintf(stderr,
				    "[V0213-INTERRUPT-HELPER] AttachInterruptProperty "
				    "logical=%u pair={%08x,%u} r3=%d\n",
				    cells[2][i], s_endpoint_sets[2], i + 2u,
				    helper_result);
			}
		}
		put_cstr("driver-ist");
		WriteMacInt32(value_size, 24u);
		const uint32 verify_args[] = {regid, name, verify_value, value_size};
		const int32 verify_result = call_guest(NR_PROPERTY_GET,
		                                       s_motherboard_toc,
		                                       verify_args, 4);
		const bool property_verified = verify_result == 0 &&
		    ReadMacInt32(value_size) == 24u &&
		    ReadMacInt32(verify_value) == s_endpoint_sets[2] &&
		    ReadMacInt32(verify_value + 4u) == 2u &&
		    ReadMacInt32(verify_value + 8u) == s_endpoint_sets[2] &&
		    ReadMacInt32(verify_value + 12u) == 3u &&
		    ReadMacInt32(verify_value + 16u) == 0u &&
		    ReadMacInt32(verify_value + 20u) == 0u;
		if (helper_result == 0 && !property_verified)
			helper_result = -50;

		/* v02.13's natural producer allocated seven non-sentinel records for the
		 * six live VectorLookupTable rows, but wrote no valid route. Preserve that
		 * measured off-by-one as a refusal discriminator; it is evidence about the
		 * broken producer, not permission to accept an arbitrary empty table. Its
		 * internal NameRegistry iterator cannot see the later service identity
		 * carried by NativeATAMgr's AddBus PB. Complete the
		 * exact in-ROM producer contract from that live RegEntryID. Every identity
		 * below comes from validated guest properties, the guest-created category
		 * set, or the live VectorLookupTable; storage comes from MotherBoardHAL's
		 * allocator. Refuse unless the old table has no live vector route and both
		 * target rows are pristine. */
		if (helper_result == 0 && !s_closure_pending &&
		    MachineEnvFlag("NS_M18_V0213_INTERRUPT_CLOSURE")) {
			const bool ata_only = false;
			const bool include_display = true;
			const uint32 globals_cell = vm_read_memory_4(0x2b6u);
			const uint32 globals = is_guest_ram(globals_cell)
			    ? vm_read_memory_4(globals_cell + 0x210u) : 0u;
			const uint32 old_table = is_guest_ram(globals)
			    ? vm_read_memory_4(globals + 0x1068u) : 0u;
			uint32 old_count = 0u;
			uint32 old_valid_routes = 0u;
			for (; is_guest_ram(old_table) && old_count < 80u; ++old_count) {
				const uint16 vector = vm_read_memory_2(old_table + old_count * 10u + 8u);
				if (vector == 0x0800u)
					break;
				for (uint32 slot = 0; slot < 64u; ++slot) {
					const uint16 live_vector = ReadMacInt16(0x3f80u + slot * 2u);
					if (live_vector != 0xffffu && vector == live_vector) {
						old_valid_routes++;
						break;
					}
				}
			}

			uint32 route_count = 0u;
			uint32 slots[8] = {0u};
			uint32 vectors_live[8] = {0u};
			uint32 endpoint_live[8] = {0u};
			uint32 members_live[8] = {0u};
			uint32 ata_route_mask = 0u;
			bool closure_valid = property_verified &&
			    cells[0][0] == 2u && cells[0][1] == 2u &&
			    cells[1][0] == 13u && cells[1][1] == 14u &&
			    cells[2][0] == 3u && cells[2][1] == 4u &&
			    s_endpoint_sets[2] && old_count == 7u &&
			    old_valid_routes == 0u &&
			    vm_read_memory_2(old_table + old_count * 10u + 8u) == 0x0800u;
			for (uint32 slot = 0; slot < 64u && closure_valid; ++slot) {
				const uint32 vector = ReadMacInt16(0x3f80u + slot * 2u);
				if (vector == 0xffffu)
					break;
				if (vector == 0x0800u || route_count >= 8u) {
					closure_valid = false;
					break;
				}
				const uint32 category = ReadMacInt8(0x3f00u + slot);
				uint32 member = 1u;
				uint32 matches = 0u;
				for (uint32 prior = 0; prior < slot; ++prior)
					if (ReadMacInt16(0x3f80u + prior * 2u) != 0xffffu &&
					    ReadMacInt8(0x3f00u + prior) == category)
						member++;
				for (uint32 probe = 0; probe < 64u; ++probe)
					if (ReadMacInt16(0x3f80u + probe * 2u) == vector)
						matches++;
				const uint32 row = globals + 0xa28u + slot * 20u;
				if (matches != 1u || category == 0u || category > 7u ||
				    !is_guest_ram(s_endpoint_sets[category]) ||
				    vm_read_memory_4(row + 4u) != 0u ||
				    vm_read_memory_4(row + 12u) != 0u ||
				    vm_read_memory_2(row + 18u) != 0u) {
					closure_valid = false;
					break;
				}
				slots[route_count] = slot;
				vectors_live[route_count] = vector;
				/* CreateInterruptTree builds source -> platform-handler -> endpoint
				 * set hierarchy and writes endpoint/member pairs into its dispatch
				 * table. DriverServices traverses the parent platform resolver when
				 * an endpoint member is signalled; naming the intermediate set here
				 * instead skips that child relationship and re-signals VIA forever. */
				endpoint_live[route_count] = s_endpoint_sets[category];
				if (!is_guest_ram(endpoint_live[route_count])) {
					closure_valid = false;
					break;
				}
				members_live[route_count] = member;
				if (slot + 1u == cells[2][0] &&
				    vector == cells[1][0] &&
				    endpoint_live[route_count] == s_endpoint_sets[2] &&
				    member == 2u)
					ata_route_mask |= 1u;
				if (slot + 1u == cells[2][1] &&
				    vector == cells[1][1] &&
				    endpoint_live[route_count] == s_endpoint_sets[2] &&
				    member == 3u)
					ata_route_mask |= 2u;
				route_count++;
			}
			if (route_count + 1u != old_count || ata_route_mask != 3u)
				closure_valid = false;

			const uint32 platform_enabler = ReadMacInt32(s_motherboard_toc - 0x1cu);
			const uint32 platform_disabler = s_motherboard_toc + 0x4cu;
			if (!closure_valid || !is_guest_ram(platform_enabler) ||
			    !is_guest_ram(platform_disabler) ||
			    ReadMacInt32(platform_enabler) != 0x5019bf28u + motherboard_delta ||
			    ReadMacInt32(platform_enabler + 4u) != s_motherboard_toc ||
				ReadMacInt32(platform_disabler) != 0x5019c098u + motherboard_delta ||
				ReadMacInt32(platform_disabler + 4u) != s_motherboard_toc) {
				fprintf(stderr,
				    "[V0213-INTERRUPT-CLOSURE] REFUSED producer state "
				    "old=%08x/records=%u/valid=%u/sentinel=%04x "
				    "routes=%u/ata-mask=%u endpoint=%08x "
				    "enabler=%08x/{%08x,%08x} disabler=%08x/{%08x,%08x}\n",
				    old_table, old_count, old_valid_routes,
				    is_guest_ram(old_table)
				        ? vm_read_memory_2(old_table + old_count * 10u + 8u) : 0u,
				    route_count, ata_route_mask, s_endpoint_sets[2], platform_enabler,
				    is_guest_ram(platform_enabler) ? ReadMacInt32(platform_enabler) : 0u,
				    is_guest_ram(platform_enabler) ? ReadMacInt32(platform_enabler + 4u) : 0u,
				    platform_disabler, ReadMacInt32(platform_disabler),
				    ReadMacInt32(platform_disabler + 4u));
				helper_result = -50;
			}
			if (helper_result == 0) {
				uint32 selected_routes[4] = {8u, 8u, 8u, 8u};
				uint32 selected_route_count = 0u;
				for (uint32 which = 0; which < route_count; ++which)
					if ((include_display && slots[which] == 0u) ||
					    (!ata_only && slots[which] == 1u) ||
					    slots[which] + 1u == cells[2][0] ||
					    slots[which] + 1u == cells[2][1])
						selected_routes[selected_route_count++] = which;
				const uint32 display_route = include_display ? selected_routes[0] : 8u;
				const uint32 cuda_index = include_display ? 1u : 0u;
				const uint32 cuda_route = selected_routes[cuda_index];
				const uint32 expected_routes = (ata_only ? 2u : 3u) +
				    (include_display ? 1u : 0u);
				const bool display_valid = !include_display ||
				    (display_route < route_count && slots[display_route] == 0u &&
				     vectors_live[display_route] == 29u &&
				     endpoint_live[display_route] == s_endpoint_sets[2] &&
				     members_live[display_route] == 1u);
				if (selected_route_count != expected_routes || !display_valid ||
				    (!ata_only &&
				     (cuda_route >= route_count || slots[cuda_route] != 1u ||
				      vectors_live[cuda_route] != 25u ||
				      endpoint_live[cuda_route] != s_endpoint_sets[1] ||
				      members_live[cuda_route] != 1u))) {
					helper_result = -50;
					s_refused = true;
					fprintf(stderr,
					    "[V0213-INTERRUPT-CLOSURE] REFUSED selected route "
					    "cardinality=%u display={slot=%u vector=%u set=%08x member=%u} "
					    "cuda={slot=%u vector=%u set=%08x member=%u}\n",
					    selected_route_count,
					    display_route < route_count ? slots[display_route] : 0xffffffffu,
					    display_route < route_count ? vectors_live[display_route] : 0xffffffffu,
					    display_route < route_count ? endpoint_live[display_route] : 0u,
					    display_route < route_count ? members_live[display_route] : 0u,
					    cuda_route < route_count ? slots[cuda_route] : 0xffffffffu,
					    cuda_route < route_count ? vectors_live[cuda_route] : 0xffffffffu,
					    cuda_route < route_count ? endpoint_live[cuda_route] : 0u,
					    cuda_route < route_count ? members_live[cuda_route] : 0u);
					fflush(stderr);
					return;
				}
				const uint32 table_args[] = {(selected_route_count + 1u) * 10u, 0u};
				const uint32 new_table = (uint32)call_guest(
				    INTERRUPT_ALLOC, s_motherboard_toc, table_args, 2);
				uint32 nodes[8] = {0u};
				for (uint32 which = 0;
				     which < selected_route_count && is_guest_ram(new_table); ++which) {
					const uint32 node_args[] = {10u, 0u};
					nodes[which] = (uint32)call_guest(
					    INTERRUPT_ALLOC, s_motherboard_toc, node_args, 2);
				}
				bool allocations_valid = is_guest_ram(new_table);
				for (uint32 which = 0; which < selected_route_count; ++which)
					if (!is_guest_ram(nodes[which]))
						allocations_valid = false;
				if (!allocations_valid) {
					helper_result = -108;
				} else {
					for (uint32 which = 0; which < selected_route_count; ++which) {
						const uint32 route = selected_routes[which];
						const uint32 record = new_table + which * 10u;
						WriteMacInt32(record, endpoint_live[route]);
						WriteMacInt32(record + 4u, members_live[route]);
						WriteMacInt16(record + 8u, vectors_live[route]);
						WriteMacInt32(nodes[which], members_live[route]);
						WriteMacInt32(nodes[which] + 4u, 0u);
						WriteMacInt8(nodes[which] + 8u, 0u);
					}
					const uint32 sentinel = new_table + selected_route_count * 10u;
					WriteMacInt32(sentinel, 0u);
					WriteMacInt32(sentinel + 4u, 0u);
					WriteMacInt16(sentinel + 8u, 0x0800u);
					s_closure_globals = globals;
					s_closure_table = new_table;
					s_closure_route_count = selected_route_count;
					for (uint32 which = 0; which < selected_route_count; ++which) {
						const uint32 route = selected_routes[which];
						s_closure_nodes[which] = nodes[which];
						s_closure_slots[which] = slots[route];
						s_closure_vectors[which] = vectors_live[route];
						s_closure_sets[which] = endpoint_live[route];
						s_closure_members[which] = members_live[route];
					}
					s_closure_installed_mask = 0u;
					s_closure_install_inflight = 0u;
					s_closure_pending = true;
					fprintf(stderr,
					    "[V0213-INTERRUPT-CLOSURE] PREPARED old=%08x/records=%u/valid=%u "
						    "new=%08x routes=%u (%s); commit waits for both ATA handlers\n",
						    old_table, old_count, old_valid_routes, new_table,
						    selected_route_count,
						    include_display
						        ? (ata_only ? "display+ATA-only diagnostic"
						                    : "display+Cuda+ATA")
						        : (ata_only ? "ATA-only diagnostic" : "Cuda+ATA"));
					for (uint32 which = 0; which < selected_route_count; ++which) {
						const uint32 route = selected_routes[which];
						fprintf(stderr,
						    "[V0213-INTERRUPT-CLOSURE] route[%u] slot=%u "
						    "vector=%u set=%08x member=%u node=%08x\n",
						    which, slots[route], vectors_live[route],
						    endpoint_live[route], members_live[route], nodes[which]);
					}
				}
			}
		}

		if (helper_result == 0 &&
		    MachineEnvFlag("NS_M18_V0213_PPC_LOWMEM_ALIAS")) {
			/* The real PageMap maps this logical window onto physical low memory.
			 * The existing NATMEM_EMU alias deliberately covers only relocated 68k
			 * blocks; register the same non-identity range with the live per-access
			 * PPC MMU classifier for this discriminator. No guest byte is changed. */
			pml_record_of_map(pml_live(), 0x68fec000u, 0u, 0x4000u, 0u);
			fprintf(stderr,
			    "[V0213-INTERRUPT-HELPER] registered diagnostic PPC PageMap "
			    "68fec000..68feffff -> physical 00000000..00003fff\n");
		}
		for (uint32 i = 0; i < 2u && helper_result == 0 &&
		     !s_closure_pending; ++i) {
			const uint32 args[] = {cells[1][i]};
			(void)call_guest(DEFAULT_INTERRUPT_ENABLER,
			                 s_motherboard_toc, args, 1);
		}
		fprintf(stderr,
		    "[V0213-INTERRUPT-HELPER] properties priority={%u,%u} "
		    "vectors={%u,%u} logical={%u,%u}; helper-r3=%d "
		    "driver-ist-r3=%d verified=%d size=%u "
		    "cells=%08x,%08x,%08x,%08x,%08x,%08x "
		    "lookup-alias=%04x,%04x,%04x,%04x,%04x\n",
		    cells[0][0], cells[0][1], cells[1][0], cells[1][1],
		    cells[2][0], cells[2][1], helper_result, verify_result,
		    (int)property_verified,
		    ReadMacInt32(value_size), ReadMacInt32(verify_value),
		    ReadMacInt32(verify_value + 4u),
		    ReadMacInt32(verify_value + 8u),
		    ReadMacInt32(verify_value + 12u),
		    ReadMacInt32(verify_value + 16u),
		    ReadMacInt32(verify_value + 20u),
		    vm_read_memory_2(0x68feff80u),
		    vm_read_memory_2(0x68feff82u),
		    vm_read_memory_2(0x68feff84u),
		    vm_read_memory_2(0x68feff86u),
		    vm_read_memory_2(0x68feff88u));
		fflush(stderr);
		return;
	}

	// Latch before nested calls: their JIT dispatch observes these same hooks.
	s_fired = true;
	fprintf(stderr,
	    "\n*** [V0213-INTERRUPT-ATTACH] DIAGNOSTIC A/B — guest API identity bridge ***\n"
	    "[V0213-INTERRUPT-ATTACH] before NativeATAMgr pb=%08x regID=%08x "
	    "mb-r2=%08x ds-r2=%08x\n",
	    pb, regid, s_motherboard_toc, s_driver_services_toc);
	fflush(stderr);

	put_cstr("AAPL,interrupt-vectors");
	WriteMacInt32(value_size, 8u);
	const uint32 get_vectors_args[] = {regid, name, vectors, value_size};
	int32 result = call_guest(NR_PROPERTY_GET, s_motherboard_toc,
	                          get_vectors_args, 4);
	const uint32 vector_count = ReadMacInt32(value_size) / 4u;
	fprintf(stderr,
	    "[V0213-INTERRUPT-ATTACH] RegistryPropertyGet(AAPL,interrupt-vectors) "
	    "r3=%d size=%u vectors=%u,%u\n",
	    result, ReadMacInt32(value_size), ReadMacInt32(vectors),
	    ReadMacInt32(vectors + 4u));

	/* Observe the legacy producer input independently of the derived vector
	 * property.  v02.13's MotherBoardHAL builds its private attachment map from
	 * this property; do not infer its shape from AAPL,interrupt-vectors. */
	put_cstr("AAPL,interrupts");
	WriteMacInt32(value_size, 24u);
	const uint32 get_interrupts_args[] = {regid, name, verify_value, value_size};
	const int32 interrupts_result = call_guest(NR_PROPERTY_GET,
	                                           s_motherboard_toc,
	                                           get_interrupts_args, 4);
	fprintf(stderr,
	    "[V0213-INTERRUPT-ATTACH] RegistryPropertyGet(AAPL,interrupts) "
	    "r3=%d size=%u cells=%08x,%08x,%08x,%08x\n",
	    interrupts_result, ReadMacInt32(value_size),
	    ReadMacInt32(verify_value), ReadMacInt32(verify_value + 4u),
	    ReadMacInt32(verify_value + 8u), ReadMacInt32(verify_value + 12u));

	uint32 endpoint_sets[2] = {0, 0};
	uint32 endpoint_members[2] = {0, 0};
	uint32 categories[2] = {0, 0};
	if (result == 0 && vector_count == 2u &&
	    ReadMacInt32(vectors) == 13u && ReadMacInt32(vectors + 4u) == 14u) {
		for (uint32 which = 0; which < 2u && result == 0; ++which) {
			const uint32 wanted = ReadMacInt32(vectors + which * 4u);
			uint32 matches = 0;
			for (uint32 slot = 0; slot < 64u; ++slot) {
				if (ReadMacInt16(0x3f80u + slot * 2u) != wanted)
					continue;
				matches++;
				const uint32 category = ReadMacInt8(0x3f00u + slot);
				uint32 member = 1u;
				for (uint32 prior = 0; prior < slot; ++prior)
					if (ReadMacInt16(0x3f80u + prior * 2u) != 0xffffu &&
					    ReadMacInt8(0x3f00u + prior) == category)
						member++;
				categories[which] = category;
				endpoint_members[which] = member;
			}
			if (matches != 1u || categories[which] == 0u ||
			    categories[which] > 7u ||
			    !s_source_sets[categories[which]] ||
			    !s_endpoint_sets[categories[which]]) {
				result = -50;
				break;
			}
			endpoint_sets[which] = s_endpoint_sets[categories[which]];
		}
		// Exact measured v02.13 ATA route: vectors 13/14 are members 2/3
		// of category 2's single endpoint set. Refuse any mutated table.
		if (result == 0 &&
		    (categories[0] != 2u || categories[1] != 2u ||
		     endpoint_members[0] != 2u || endpoint_members[1] != 3u ||
		     endpoint_sets[0] != endpoint_sets[1]))
			result = -50;
	} else if (result == 0) {
		result = -50;
	}
	fprintf(stderr,
	    "[V0213-INTERRUPT-ATTACH] derived routes r3=%d "
	    "v13={category=%u source=%08x endpoint=%08x member=%u} "
	    "v14={category=%u source=%08x endpoint=%08x member=%u}\n",
	    result, categories[0], s_source_sets[categories[0] & 7u],
	    endpoint_sets[0], endpoint_members[0], categories[1],
	    s_source_sets[categories[1] & 7u], endpoint_sets[1],
	    endpoint_members[1]);

	/* Census the exact MotherBoardHAL dispatch records consumed by the platform
	 * closure at 0x5019bf28.  This is observation-only and bounded by the ROM's
	 * 0x0800 sentinel; it tells us whether the late set/member identity already
	 * has a natural hardware-vector mapping. */
	const uint32 globals = vm_read_memory_4(vm_read_memory_4(0x2b6u) + 0x210u);
	const uint32 dispatch_records = globals
	    ? vm_read_memory_4(globals + 0x1068u) : 0u;
	unsigned dispatch_count = 0, route_matches = 0;
	if (is_guest_ram(dispatch_records)) {
		for (; dispatch_count < 80u; ++dispatch_count) {
			const uint32 record = dispatch_records + dispatch_count * 10u;
			const int16 vector = (int16)vm_read_memory_2(record + 8u);
			if (vector == (int16)0x0800)
				break;
			const uint32 set = vm_read_memory_4(record);
			const uint32 member = vm_read_memory_4(record + 4u);
			fprintf(stderr,
			    "[V0213-INTERRUPT-ATTACH] natural dispatch record[%u] "
			    "={set=%08x member=%u vector=%d}\n",
			    dispatch_count, set, member, (int)vector);
			if ((set == endpoint_sets[0] && member == endpoint_members[0]) ||
			    (set == endpoint_sets[1] && member == endpoint_members[1])) {
				route_matches++;
			}
		}
	}
	fprintf(stderr,
	    "[V0213-INTERRUPT-ATTACH] natural dispatch table=%08x "
	    "records=%u selected-route-matches=%u\n",
	    dispatch_records, dispatch_count, route_matches);

	// MotherBoardHAL's natural per-node path installs its platform enabler and
	// disabler on each endpoint-set member after creating the child set
	// (CreateInterruptTree 0x5019c8c0..0x5019c8dc). Reproduce that guest-owned
	// transition with the exact live function descriptors from its captured TOC;
	// merely publishing the child identities leaves the OpenPIC source masked.
	const uint32 platform_enabler = ReadMacInt32(s_motherboard_toc - 0x1cu);
	const uint32 platform_disabler = s_motherboard_toc + 0x4cu;
	const uint32 platform_enabler_code = is_guest_ram(platform_enabler)
	    ? ReadMacInt32(platform_enabler) : 0u;
	const uint32 platform_enabler_toc = is_guest_ram(platform_enabler)
	    ? ReadMacInt32(platform_enabler + 4u) : 0u;
	const uint32 platform_disabler_code = is_guest_ram(platform_disabler)
	    ? ReadMacInt32(platform_disabler) : 0u;
	const uint32 platform_disabler_toc = is_guest_ram(platform_disabler)
	    ? ReadMacInt32(platform_disabler + 4u) : 0u;
	fprintf(stderr,
	    "[V0213-INTERRUPT-ATTACH] platform closures enabler=%08x->{%08x,%08x} "
	    "disabler=%08x->{%08x,%08x}\n",
	    platform_enabler, platform_enabler_code, platform_enabler_toc,
	    platform_disabler, platform_disabler_code, platform_disabler_toc);
	if (result == 0 &&
	    (!platform_enabler || !platform_disabler ||
	     platform_enabler_code != 0x5019bf28u + motherboard_delta ||
	     platform_disabler_code != 0x5019c098u + motherboard_delta ||
	     platform_enabler_toc != s_motherboard_toc ||
	     platform_disabler_toc != s_motherboard_toc))
		result = -50;
	if (result == 0) {
		const uint32 options_args[] = {endpoint_sets[0], 2u};
		result = call_guest(CHANGE_INTERRUPT_SET_OPTIONS,
		                    s_motherboard_toc, options_args, 2);
		fprintf(stderr,
		    "[V0213-INTERRUPT-ATTACH] ChangeInterruptSetOptions "
		    "set=%08x options=2 r3=%d\n", endpoint_sets[0], result);
	}
	for (uint32 i = 0; result == 0 && i < 2u; ++i) {
		const uint32 install_args[] = {
			endpoint_sets[i], endpoint_members[i], 0u, 0u,
			platform_enabler, platform_disabler
		};
		result = call_guest(INSTALL_INTERRUPT_FUNCTIONS,
		                    s_driver_services_toc, install_args, 6);
		fprintf(stderr,
		    "[V0213-INTERRUPT-ATTACH] InstallInterruptFunctions endpoint "
		    "member={%08x,%u} enabler=%08x disabler=%08x r3=%d\n",
		    endpoint_sets[i], endpoint_members[i], platform_enabler,
		    platform_disabler, result);
	}

	if (result == 0 && endpoint_sets[0] && endpoint_sets[1]) {
		put_cstr("driver-ist");
		WriteMacInt32(ist_value, endpoint_sets[0]);
		WriteMacInt32(ist_value + 4u, endpoint_members[0]);
		WriteMacInt32(ist_value + 8u, endpoint_sets[1]);
		WriteMacInt32(ist_value + 12u, endpoint_members[1]);
		const uint32 create_args[] = {regid, name, ist_value, 16u};
		result = call_guest(NR_PROPERTY_CREATE, s_motherboard_toc,
		                    create_args, 4);
		if (result != 0) {
			const uint32 set_args[] = {regid, name, ist_value, 16u};
			result = call_guest(NR_PROPERTY_SET, s_motherboard_toc,
			                    set_args, 4);
		}
		WriteMacInt32(value_size, 16u);
		const uint32 verify_args[] = {regid, name, verify_value, value_size};
		const int32 verify_result = call_guest(NR_PROPERTY_GET, s_motherboard_toc,
		                                       verify_args, 4);
		const bool verified = verify_result == 0 && ReadMacInt32(value_size) == 16u &&
		    ReadMacInt32(verify_value) == ReadMacInt32(ist_value) &&
		    ReadMacInt32(verify_value + 4u) == endpoint_members[0] &&
		    ReadMacInt32(verify_value + 8u) == ReadMacInt32(ist_value + 8u) &&
		    ReadMacInt32(verify_value + 12u) == endpoint_members[1];
		fprintf(stderr,
		    "[V0213-INTERRUPT-ATTACH] publish r3=%d verify-r3=%d size=%u "
		    "pairs={%08x,%u},{%08x,%u} verified=%d\n",
		    result, verify_result, ReadMacInt32(value_size),
		    ReadMacInt32(verify_value), ReadMacInt32(verify_value + 4u),
		    ReadMacInt32(verify_value + 8u), ReadMacInt32(verify_value + 12u),
		    (int)verified);
		if (!verified)
			result = verify_result ? verify_result : -50;
	}

	for (int i = 0; i < 32; i++) gpr(i) = s_gpr[i];
	lr() = s_lr; ctr() = s_ctr; pc() = s_pc; set_cr(s_cr); set_xer(s_xer);
	fprintf(stderr,
	    "[V0213-INTERRUPT-ATTACH] bridge result=%d; architectural state restored\n",
	    result);
	fflush(stderr);
}

void sheepshaver_cpu::call_get_resource(powerpc_cpu * cpu,uint32 old_get_resource,uint32 indexed) {
 static_cast<sheepshaver_cpu *>(cpu)->get_resource(old_get_resource,indexed!=0);
}

// The generated PPC wrappers bind observations to the actual CPU and their
// unchanged 68-byte stack frame. A read-only hook must not change guest GPRs.
void sheepshaver_cpu::call_vm_hybrid_thunk_before(powerpc_cpu *cpu,uint32 indexed)
{
 sheepshaver_cpu *c=static_cast<sheepshaver_cpu *>(cpu);
 NsVMHybridThunkBefore(c->gpr(3),int16(c->gpr(4)),c->gpr(1),uintptr_t(c),indexed!=0);
}
void sheepshaver_cpu::call_vm_hybrid_thunk_after(powerpc_cpu *cpu)
{
 sheepshaver_cpu *c=static_cast<sheepshaver_cpu *>(cpu);
 NsVMHybridThunkAfter(c->gpr(3),int16(c->gpr(4)),c->gpr(5),c->gpr(1),uintptr_t(c));
}

// Resource Manager thunk
inline void sheepshaver_cpu::get_resource(uint32 old_get_resource,bool indexed)
{
	uint32 type = gpr(3);
	int16 id = gpr(4);
 // Begin before calling guest Resource Manager code: a nested callback must
 // not see a stale successful-install token during an unresolved replacement.
 NSVMHybridLoadScope vm_load(type,indexed?-1:id);

	// Create stack frame
	gpr(1) -= 56;

	// Call old routine
	execute_ppc(old_get_resource);

	// Call CheckLoad()
	uint32 handle = gpr(3);
	check_load_invoc_with_vm_attempt(type,id,handle,vm_load.attempt);
	gpr(3) = handle;

	// Cleanup stack
	gpr(1) += 56;
}


/**
 *		SheepShaver CPU engine interface
 **/

// PowerPC CPU emulator.  CPU-thread code (the CPU loop, EmulOps, init/teardown, the
// harness) uses this plain pointer.  Code that can run on ANY OTHER thread must use
// NsCpuRef below instead (#2985).
static sheepshaver_cpu *ppc_cpu = NULL;

/* #2985 cross-thread lifetime of the CPU object.
 *
 * WHY (technical).  The CPU thread deletes the object in exit_emul_ppc() while other threads
 * are still alive and still calling in: the tick thread (TriggerInterrupt at 60 Hz, the guest
 * clock checkpoint, the guest-cap stop), device and host-event threads (SetInterruptFlag ->
 * TriggerInterrupt, ns_virt_events), the native-wire SIGTERM thread and the diagnostic stop
 * hooks (RequestHostForceQuit -> ns_request_cpu_exec_return).  Quit() joins the tick and
 * NVRAM threads only AFTER exit_emul_ppc(), and nothing joins the SIGTERM thread.  Those
 * callers used to test the plain pointer and call through it, so one landing between the
 * delete and the NULL store wrote into freed memory (reproduced by NS_TEST_CPU_LIFETIME;
 * under libgmalloc the process dies of SIGSEGV).
 * The fix is a published copy of the pointer plus a count of callers inside it:
 *   caller:   users++ ; cpu = published ; if (cpu) call ; users--
 *   teardown: published = NULL ; wait until users == 0 ; delete
 * Both sides use seq_cst, so in their single total order either the caller's load comes
 * after the NULL store (it sees NULL and does nothing) or teardown's wait sees the caller's
 * increment (it waits for that call to finish before the delete).  No third outcome.
 *
 * WHY (plain).  A quit request, an interrupt kick or a harness TERM that arrived while the
 * emulator was shutting down could scribble on memory that had just been freed.  Now every
 * such call either reaches a live CPU or does nothing, and the shutdown waits for any call
 * already in progress.
 *
 * COST.  Two atomic read-modify-writes per cross-thread call (a request or a kick, at most a
 * few hundred per second).  Nothing on the CPU thread's block-entry poll, nothing in emitted
 * code.  The teardown wait is bounded: a holder only sets an spcflag or reads a register
 * (ns_request_jit_sfx_capsule also takes its own request mutex, which only requesters use).
 *
 * WHAT IT DOES NOT COVER.  CPU-thread code keeps the plain pointer, including the destructor
 * (it still sees ppc_cpu set while it runs, as before).  A caller that runs on the CPU thread
 * itself, or while the CPU thread is suspended in a fault it is serving (the Mach MMIO
 * handler), cannot overlap the delete and is unchanged.  A new cross-thread entry point must
 * use NsCpuRef.  jit-test/run-cpu-lifetime.py (#2985 follow-up) fails on any use of the plain
 * ppc_cpu outside an allowlist of CPU-thread functions, so a new raw use has to be argued in. */
static std::atomic<sheepshaver_cpu *> s_cpu_shared(NULL);
static std::atomic<unsigned> s_cpu_shared_users(0);

/* #2985 residue (1), revised after review of #3015: the one CPU read the fault handler (and the
 * monitor it can enter) makes.  It reads the PUBLISHED copy (s_cpu_shared), not the plain
 * ppc_cpu.
 * WHY a single snapshot: sigsegv_handler used to test ppc_cpu and then read it again for every
 * use, so a fault while teardown cleared the pointer could pass the test, read NULL and fault
 * again inside the handler (EXC_BAD_ACCESS at the PC field's offset, 0x42c): the crash report
 * was lost.  With one snapshot the test and every use agree.
 * WHY the published copy: teardown clears it FIRST (ns_cpu_unpublish_and_quiesce), before the
 * wait, the delete and the plain NULL store.  A handler that starts after that store sees NULL
 * and prints the no-CPU line instead of reading a CPU about to be (or already) freed.  Reading
 * the plain pointer instead let a handler starting any time up to the plain NULL store, i.e.
 * also AFTER the delete, snapshot a freed pointer; and that read raced a plain (non-atomic)
 * store, a formal data race.  s_cpu_shared is std::atomic on both sides.  The plain ppc_cpu
 * now has no reader off the CPU thread.
 * COST: a fault on the CPU thread inside teardown (the wait, the destructor) now dumps without
 * registers (the no-CPU line).  The guest-PC-keyed skips below cannot apply then anyway: the
 * CPU thread is not executing guest code during teardown.
 * WHY NOT NsCpuRef here (pinned by the lifetime source check, rule handler-counted-guard).
 * (a) The guard would also read the published copy, so it would add nothing to the read.
 * (b) Its teardown side waits for counted callers: under a POSIX signal on the CPU thread, a
 * guard taken while that thread sits in the teardown wait makes teardown wait for itself until
 * the bound, then leak the CPU.  A signal handler must not be waited for.
 * WHAT STAYS UNPROTECTED.  A handler that took its snapshot BEFORE teardown's unpublish and is
 * still using it after the delete (teardown does not wait for the handler; the handler is long:
 * it formats several dumps) reads freed memory and can fault again, losing the rest of its
 * report.  This narrows the window to "snapshot taken before the unpublish"; it does not close
 * it.  The load is a std::atomic acquire load: lock-free, async-signal-safe, one ldar on
 * AArch64. */
static inline sheepshaver_cpu *ns_cpu_fault_snapshot(void)
{
	return s_cpu_shared.load(std::memory_order_acquire);
}

/* #2985 residue (3): a debug/test-build-only thread-identity check for the functions the
 * lifetime source check allowlists as CPU-thread-only (jit-test/run-cpu-lifetime.py pins the
 * list of functions that call NS_ASSERT_CPU_THREAD()).
 * WHY: the allowlist's "runs only on the CPU thread" is read from code; this turns it into a
 * run-time witness in builds that opt in with -DNS_CPU_THREAD_ASSERT=1.
 * Product cost: none.  NS_CPU_THREAD_ASSERT defaults to 0, the macro then expands to
 * ((void)0) and no code or string is emitted; the lifetime lane fails if a release binary
 * contains the "[CPU-THREAD-ASSERT]" marker.
 * It reports and counts rather than aborting: a violation line is a finding to report, not
 * noise to silence.  (#3018 item 1: fatal guest faults now tear down through
 * QuitEmulatorFatalFault() -> exit_emul_ppc_fatal(), which unpublishes s_cpu_shared without
 * calling exit_emul_ppc() or deleting ppc_cpu on the Mach exception thread.)
 * NOT established: anything about functions without the check (the per-instruction and
 * per-block diagnostics are left out on purpose), nor about builds that did not opt in.  The
 * owner is the thread that last published a CPU (ns_cpu_install): init_emul_ppc on the
 * emulator thread, or the opcode harness thread. */
#ifndef NS_CPU_THREAD_ASSERT
#define NS_CPU_THREAD_ASSERT 0
#endif
#if NS_CPU_THREAD_ASSERT
static pthread_t s_cpu_owner_thread;
static std::atomic<int> s_cpu_owner_known(0);
static std::atomic<unsigned long> s_cpu_thread_checks(0), s_cpu_thread_violations(0);
/* Optional -DNS_CPU_THREAD_ASSERT_LOG="\"/path\"": also append each line there with the pid,
 * because many test runners keep only their own verdict and drop the emulator's stderr. */
static void ns_cpu_thread_emit(const char *line)
{
	fputs(line, stderr);
#ifdef NS_CPU_THREAD_ASSERT_LOG
	if (FILE *f = fopen(NS_CPU_THREAD_ASSERT_LOG, "a")) {
		fprintf(f, "pid=%d %s", (int)getpid(), line);
		fclose(f);
	}
#endif
}
/* Per-entry-point counts (#3015 review: a total alone could not say WHICH entry points a lane
 * exercised).  Keyed by the __func__ pointer; 32 slots for 19 callers; debug builds only. */
static const char *s_cpu_thread_fn[32];
static std::atomic<unsigned long> s_cpu_thread_fn_checks[32];
static std::mutex s_cpu_thread_fn_mu;
static void ns_cpu_thread_count(const char *fn)
{
	for (unsigned i = 0; i < 32; ++i) {
		const char *f = __atomic_load_n(&s_cpu_thread_fn[i], __ATOMIC_ACQUIRE);
		if (f == fn) { s_cpu_thread_fn_checks[i].fetch_add(1, std::memory_order_relaxed); return; }
		if (f == NULL) {
			std::lock_guard<std::mutex> g(s_cpu_thread_fn_mu);
			if (s_cpu_thread_fn[i] == NULL)
				__atomic_store_n(&s_cpu_thread_fn[i], fn, __ATOMIC_RELEASE);
			if (s_cpu_thread_fn[i] == fn) { s_cpu_thread_fn_checks[i].fetch_add(1); return; }
		}
	}
}
static void ns_cpu_thread_summary(void)
{
	char line[160];
	snprintf(line, sizeof line, "[CPU-THREAD-ASSERT] summary checks=%lu violations=%lu\n",
	         s_cpu_thread_checks.load(), s_cpu_thread_violations.load());
	ns_cpu_thread_emit(line);
	for (unsigned i = 0; i < 32 && s_cpu_thread_fn[i]; ++i) {
		snprintf(line, sizeof line, "[CPU-THREAD-ASSERT] entry fn=%s checks=%lu\n",
		         s_cpu_thread_fn[i], s_cpu_thread_fn_checks[i].load());
		ns_cpu_thread_emit(line);
	}
}
static bool ns_cpu_thread_is_owner(void)
{
	return pthread_equal(pthread_self(), s_cpu_owner_thread) != 0;
}
static void ns_cpu_thread_record_owner(void)
{
	s_cpu_owner_thread = pthread_self();
	if (!s_cpu_owner_known.exchange(1)) {
		atexit(ns_cpu_thread_summary);
		fprintf(stderr, "[CPU-THREAD-ASSERT] armed: owner thread recorded at CPU publish\n");
	}
}
static void ns_cpu_thread_check(const char *fn)
{
	if (!s_cpu_owner_known.load(std::memory_order_acquire))
		return;   /* no CPU published yet: nothing to compare against */
	s_cpu_thread_checks.fetch_add(1, std::memory_order_relaxed);
	ns_cpu_thread_count(fn);
	if (!ns_cpu_thread_is_owner()) {
		const unsigned long v = s_cpu_thread_violations.fetch_add(1) + 1;
		if (v <= 20) {
			char line[200];
			snprintf(line, sizeof line, "[CPU-THREAD-ASSERT] VIOLATION fn=%s ran on a thread "
			         "other than the CPU thread (violations=%lu)\n", fn, v);
			ns_cpu_thread_emit(line);
		}
	}
}
#define NS_ASSERT_CPU_THREAD() ns_cpu_thread_check(__func__)
#else
#define NS_ASSERT_CPU_THREAD() ((void)0)
#endif

/* The guard, parameterised by a between-steps hook so the fixture can pause a caller exactly
 * between "count me" and "read the pointer" (#2985 follow-up).  Product code uses NsCpuRef =
 * NsCpuRefT<NsCpuRefNoHook>, whose hook is an empty inline function: no load, no branch, the
 * same code as before.  The fixture instantiates the SAME constructor body with a pausing
 * hook, so a change to the order of the two steps is what the fixture exercises.
 * Order matters: count first, then read.  Reading first could pick up the CPU just before
 * teardown unpublishes it, while teardown (seeing a zero count) deletes it: a use-after-free. */
struct NsCpuRefNoHook { static inline void between_count_and_load() {} };
template <class Hook>
class NsCpuRefT {
public:
	NsCpuRefT()
	{
		s_cpu_shared_users.fetch_add(1, std::memory_order_seq_cst);
		Hook::between_count_and_load();
		cpu = s_cpu_shared.load(std::memory_order_seq_cst);
	}
	~NsCpuRefT() { s_cpu_shared_users.fetch_sub(1, std::memory_order_release); }
	explicit operator bool() const { return cpu != NULL; }
	sheepshaver_cpu *operator->() const { return cpu; }
	sheepshaver_cpu *get() const { return cpu; }
private:
	sheepshaver_cpu *cpu;
	NsCpuRefT(const NsCpuRefT &);
	NsCpuRefT &operator=(const NsCpuRefT &);
};
typedef NsCpuRefT<NsCpuRefNoHook> NsCpuRef;

/* Install a CPU for both views.  The only place a CPU is published; init_emul_ppc and the
 * opcode harness reach it through ns_cpu_create_and_install() / directly. */
void ns_cpu_install(sheepshaver_cpu *cpu)
{
	ppc_cpu = cpu;
	s_cpu_shared.store(cpu, std::memory_order_seq_cst);
#if NS_CPU_THREAD_ASSERT
	ns_cpu_thread_record_owner();
#endif
}

/* init_emul_ppc's construction step, split out so the opcode harness can run the same
 * create -> exit_emul_ppc -> create cycle the warm-restart path runs (#2985 follow-up). */
sheepshaver_cpu *ns_cpu_create_and_install(void)
{
	wp4_dec_frame::init();
	sheepshaver_cpu *cpu = new sheepshaver_cpu();
	ns_cpu_install(cpu);
	return cpu;
}

/* #2985 NS_TEST_CPU_LIFETIME fixture seam (test-only; NULL in every product run, so
 * teardown pays one load and an untaken branch per point, once per teardown).  The fixture
 * sets it to run cross-thread stop requests at fixed points inside exit_emul_ppc(), which
 * makes the teardown race deterministic instead of a timing accident. */
/* AFTER_DELETE fires only when the object really was deleted, LEAKED only when the bounded wait
 * refused (#2985 residue (4)): before, one hook point fired on both branches, so a fixture
 * without libgmalloc could not tell a leak from a delete. */
static void (*s_cpu_teardown_test_hook)(int point) = NULL;

/* #2985 follow-up: how long teardown waits for callers already inside NsCpuRef.
 * Why a bound: an unbounded silent wait turns a wedged caller (a thread stopped in a debugger,
 * or a future caller that blocks inside the guard) into a hang with no line in the log.
 * Margin: a holder runs bounded straight-line code (one atomic fetch_or, a few register reads,
 * or formatting the register JSON; ns_request_jit_sfx_capsule also takes a mutex only other
 * requesters use), i.e. microseconds, plus however long the scheduler keeps it off a core.
 * 5 s is three orders of magnitude above a millisecond-scale deschedule on a host at load ~100,
 * so a healthy run does not reach it.  The fixture shortens it to exercise the refusal. */
static unsigned s_cpu_quiesce_bound_ms = 5000;
static unsigned s_cpu_leaked_total = 0;
/* Receipts of the last wait, read by the fixture (#2985 residue (5)): loop iterations and how
 * many of them slept.  Teardown-only; never on a hot path. */
static unsigned s_cpu_quiesce_last_iters = 0, s_cpu_quiesce_last_sleeps = 0;

uint64_t ns_cpu_monotonic_ms_for_test(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* #3018 item 1: atomically withdraw the published CPU view for fault handlers and
 * cross-thread NsCpuRef callers without waiting for in-flight holders or touching the
 * CPU-thread-owned plain ppc_cpu pointer.  Lock-free seq_cst store. */
static inline void ns_cpu_unpublish_for_fault(void)
{
	s_cpu_shared.store(NULL, std::memory_order_seq_cst);
}

/* Withdraw the CPU from other threads and wait, up to the bound, for any call already inside
 * NsCpuRef.  True: no other thread can reach the object any more, so the caller may delete it.
 * False: callers are still inside after the bound; the caller must NOT delete (see
 * exit_emul_ppc).  Either way new callers already see no CPU.  The plain ppc_cpu is left
 * alone: CPU-thread code (the destructor included) still sees it. */
static bool ns_cpu_unpublish_and_quiesce(void)
{
	s_cpu_shared.store(NULL, std::memory_order_seq_cst);
	if (s_cpu_teardown_test_hook)
		s_cpu_teardown_test_hook(NS_CPU_TEARDOWN_UNPUBLISHED);
	const uint64_t start = ns_cpu_monotonic_ms_for_test();
	unsigned users, iters = 0, sleeps = 0;
	s_cpu_quiesce_last_iters = s_cpu_quiesce_last_sleeps = 0;
	while ((users = s_cpu_shared_users.load(std::memory_order_seq_cst)) != 0) {
		s_cpu_quiesce_last_iters = ++iters;
		s_cpu_quiesce_last_sleeps = sleeps;
		if (ns_cpu_monotonic_ms_for_test() - start >= s_cpu_quiesce_bound_ms) {
			++s_cpu_leaked_total;
			fprintf(stderr, "[CPU-LIFETIME] REFUSED delete: %u cross-thread caller(s) still "
			        "inside NsCpuRef after %u ms; the CPU object is left allocated (leaked) so "
			        "they cannot touch freed memory; leaked_total=%u\n", users,
			        s_cpu_quiesce_bound_ms, s_cpu_leaked_total);
			fflush(stderr);
			return false;
		}
		/* #2985 residue (5): yield a few times (a holder normally leaves within microseconds),
		 * then sleep with a doubling backoff capped at 1 ms.  Before, the loop spun on
		 * sched_yield for the whole bound, burning a core for up to 5 s on a host whose other
		 * threads were the ones we were waiting for.  The cap keeps the bound's resolution at
		 * about a millisecond, so the bound and the REFUSED receipt are unchanged. */
		if (iters <= 16) {
			sched_yield();
		} else {
			const unsigned shift = iters - 17 < 5 ? iters - 17 : 5;   /* 31 us .. 1 ms */
			struct timespec ts = { 0, (long)(31250u << shift) };
			nanosleep(&ts, NULL);
			s_cpu_quiesce_last_sleeps = ++sleeps;
		}
	}
	return true;
}

/* #2985 follow-up: the guest PC for a diagnostic sample taken on any thread.  Holds the
 * guard only for the read, never across the caller's (possibly long) byte loop. */
static uint32 ns_cpu_guest_pc_or_zero(void)
{
	NsCpuRef cpu;
	return cpu ? cpu->ns_guest_pc_ppc() : 0u;
}

/* Retire a CPU the harness owns: unpublish, wait, and delete only when nobody is inside. */
void ns_cpu_retire_and_delete(sheepshaver_cpu *cpu)
{
	if (ns_cpu_unpublish_and_quiesce())
		delete cpu;
}

static void (*s_cpu_ordering_pause_hook)(void) = NULL;
struct NsCpuTestOrderingHook {
	static inline void between_count_and_load()
	{
		if (s_cpu_ordering_pause_hook)
			s_cpu_ordering_pause_hook();
	}
};
void ns_cpu_set_ordering_pause_hook(void (*hook)(void)) { s_cpu_ordering_pause_hook = hook; }
void ns_cpu_test_with_ref(bool paused_ordering, void (*fn)(sheepshaver_cpu *cpu, void *ctx), void *ctx)
{
	if (paused_ordering) {
		NsCpuRefT<NsCpuTestOrderingHook> ref;
		fn(ref.get(), ctx);
	} else {
		NsCpuRef ref;
		fn(ref.get(), ctx);
	}
}
void ns_cpu_clear_plain_for_test(void) { ppc_cpu = NULL; }
bool ns_cpu_both_views_null_for_test(void) { return s_cpu_shared.load() == NULL && ppc_cpu == NULL; }
bool ns_cpu_is_published_for_test(sheepshaver_cpu *expected) { return s_cpu_shared.load() == expected && ppc_cpu == expected; }
bool ns_cpu_plain_is_null_for_test(void) { return ppc_cpu == NULL; }
sheepshaver_cpu *ns_cpu_fault_snapshot_for_test(void) { return ns_cpu_fault_snapshot(); }
bool ns_cpu_thread_is_owner_for_test(void) {
#if NS_CPU_THREAD_ASSERT
	return ns_cpu_thread_is_owner();
#else
	return false;
#endif
}
unsigned long ns_cpu_thread_violations_for_test(void) {
#if NS_CPU_THREAD_ASSERT
	return s_cpu_thread_violations.load();
#else
	return 0;
#endif
}
void ns_cpu_set_teardown_test_hook(void (*hook)(int point)) { s_cpu_teardown_test_hook = hook; }
void ns_cpu_set_quiesce_bound_ms_for_test(unsigned ms) { s_cpu_quiesce_bound_ms = ms; }
unsigned ns_cpu_leaked_total_for_test(void) { return s_cpu_leaked_total; }
unsigned ns_cpu_quiesce_last_iters_for_test(void) { return s_cpu_quiesce_last_iters; }
unsigned ns_cpu_quiesce_last_sleeps_for_test(void) { return s_cpu_quiesce_last_sleeps; }

// Read actual outer nesting; a task-time seam alone does not establish that
// the next Execute68k End will run at the admitted depth two.
int NsDisplayResizeOuterDepth()
{ NsCpuRef cpu; return cpu?cpu->current_execute_depth():0; }


// Read only a bounded self-task span. A missing alias prints UNREADABLE; never
// dereference an unchecked guest pointer to diagnose the original fault. These
// are host alias receipts, not permission checks or proof of an HTAB mapping.
static bool ns_pcdiag_read(uint64 base, uint32 ea, unsigned n, uint8 *out)
{
	if (!n || n > 32 || (uint64)ea + n > 0x100000000ull) return false;
	// Reuse the checked self-task copy primitive; it returns false on hosts
	// without a safe implementation. The census imposes its own span bound.
	return ns_bootstack_slot_copy(NULL, (uintptr_t)(base + ea), out, n);
}

static bool ns_pcdiag_views(const char *what, uint32 ea, unsigned n)
{
	uint8 flat[32] = {}, emu[32] = {};
	const bool flat_ok = ns_pcdiag_read(0x400000000000ull, ea, n, flat);
	const bool emu_ok = ns_pcdiag_read(0x440000000000ull, ea, n, emu);
	fprintf(stderr, "[PROCESS-CENSUS-ENTRY] VIEW seq=%u kind=%u what=%s ea=%08x n=%u natmem=",
		ns_pcdiag_sequence, ns_pcdiag_kind, what, ea, n);
	if (flat_ok) { for (unsigned i = 0; i < n; ++i) fprintf(stderr, "%02x", flat[i]); }
	else fprintf(stderr, "UNREADABLE");
	fprintf(stderr, " emu=");
	if (emu_ok) { for (unsigned i = 0; i < n; ++i) fprintf(stderr, "%02x", emu[i]); }
	else fprintf(stderr, "UNREADABLE");
	const bool equal = flat_ok && emu_ok && memcmp(flat, emu, n) == 0;
	fprintf(stderr, " equal=%s scope=host-alias-only\n",
		flat_ok && emu_ok ? (equal ? "1" : "0") : "UNMEASURED");
	return equal;
}

static void ns_pcdiag_registers(const char *phase)
{
	fprintf(stderr, "[PROCESS-CENSUS-ENTRY] STATE seq=%u kind=%u phase=%s depth=%u "
		"pc=%08x lr=%08x sp=%08x r24=%08x r25=%08x r29=%08x r30=%08x r31=%08x "
		"cr=%08x msr=%08x sprg0=%08x\n", ns_pcdiag_sequence, ns_pcdiag_kind, phase,
		(unsigned)ppc_cpu->current_execute_depth(), ppc_cpu->ns_guest_pc_ppc(),
		ppc_cpu->ns_guest_lr_ppc(), ppc_cpu->gpr(1),
		ppc_cpu->gpr(24), ppc_cpu->gpr(25), ppc_cpu->gpr(29), ppc_cpu->gpr(30),
		ppc_cpu->gpr(31), ppc_cpu->get_cr(), ppc_cpu->msr_reg(), ppc_cpu->sprg_reg(0));
}

// W24 covers nested arena instructions. Non-arena execution can promote to the
// canonical JIT even at depth > 1; W25 separately observes that block boundary.
// Neither observer changes the route, and neither claims all-instruction cover.
bool ns_process_census_fault_diag_active = false;
bool ns_process_census_native_diag_active = false;
static NSProcessCensusRTSControl ns_pcdiag_rts;
struct NSPCTraceRow {
	uint32 pc, op, next, lr, msr, srr0, srr1, dar, dsisr, r[32];
	unsigned depth;
	bool after;
	uint64 ordinal;
};
struct NSPCFaultTrace {
	NSPCTraceRow ring[64] = {};
	uint64 instructions = 0, rows = 0;
	unsigned dumps = 0, targets = 0, frames = 0, stores = 0, trap_views = 0, slot_views = 0;
	bool descriptor_seen = false, native_seen = false, bad_return = false;
	bool error_frame_pending = false, store_control_attempted = false, af0_error_seen = false;
	uint32 native_code = 0, native_toc = 0;
	bool store_pending = false, store_is_control = false, store_control = false;
	NSPCTraceRow store = {};
	uint32 store_ea = 0;
	unsigned store_width = 0;
	uint8 af0_before[2] = {};
	bool af0_before_ok = false;
};
static NSPCFaultTrace ns_pcft;

static uint32 ns_pcdiag_be(const uint8 *p, unsigned n)
{
	uint32 v = 0;
	for (unsigned i = 0; i < n; ++i) v = (v << 8) | p[i];
	return v;
}
static bool ns_pcdiag_equal_read(uint32 ea, unsigned n, uint8 *out)
{
	uint8 other[32] = {};
	return ns_pcdiag_read(0x400000000000ull, ea, n, out) &&
		ns_pcdiag_read(0x440000000000ull, ea, n, other) && !memcmp(out, other, n);
}
static NSPCTraceRow ns_pcdiag_row(uint32 pc, uint32 op, unsigned depth, bool after)
{
	NSPCTraceRow x = {};
	x.pc = pc; x.op = op; x.depth = depth; x.after = after;
	x.next = ppc_cpu->ns_guest_pc_ppc(); x.lr = ppc_cpu->ns_guest_lr_ppc();
	x.msr = ppc_cpu->msr_reg(); x.ordinal = ns_pcft.instructions;
	x.srr0 = ppc_cpu->srr0_reg(); x.srr1 = ppc_cpu->srr1_reg();
	x.dar = ppc_cpu->dar_reg(); x.dsisr = ppc_cpu->dsisr_reg();
	for (unsigned i = 0; i < 32; ++i) x.r[i] = ppc_cpu->gpr(i);
	return x;
}
static void ns_pcdiag_row_print(const char *why, const NSPCTraceRow &x)
{
	fprintf(stderr, "[PROCESS-CENSUS-FAULT] ROW seq=%u kind=%u why=%s n=%llu "
		"after=%u depth=%u pc=%08x op=%08x next=%08x lr=%08x msr=%08x "
		"r1=%08x r2=%08x r3=%08x r4=%08x r6=%08x r7=%08x r8=%08x "
		"r24=%08x r27=%08x r28=%08x r29=%08x\n",
		ns_pcdiag_sequence, ns_pcdiag_kind, why, (unsigned long long)x.ordinal,
		x.after, x.depth, x.pc, x.op, x.next, x.lr, x.msr,
		x.r[1], x.r[2], x.r[3], x.r[4], x.r[6], x.r[7], x.r[8],
		x.r[24], x.r[27], x.r[28], x.r[29]);
}
static void ns_pcdiag_trace_dump(const char *why)
{
	if (ns_pcft.dumps++ >= 4) return;
	fprintf(stderr, "[PROCESS-CENSUS-FAULT] WINDOW seq=%u kind=%u why=%s "
		"instructions=%llu selected=%llu overwritten=%llu control_load=%u "
		"route_escape=%u store_control=%u native_candidate=%08x native_seen=%u scope=uncached-scalar-only\n",
		ns_pcdiag_sequence, ns_pcdiag_kind, why,
		(unsigned long long)ns_pcft.instructions, (unsigned long long)ns_pcft.rows,
		(unsigned long long)(ns_pcft.rows > 64 ? ns_pcft.rows - 64 : 0),
		ns_pcdiag_rts.loaded, ns_pcdiag_rts.escaped, ns_pcft.store_control, ns_pcft.native_code, ns_pcft.native_seen);
	const uint64 begin = ns_pcft.rows > 64 ? ns_pcft.rows - 64 : 0;
	for (uint64 i = begin; i < ns_pcft.rows; ++i)
		ns_pcdiag_row_print("ring", ns_pcft.ring[i % 64]);
	fprintf(stderr, "[PROCESS-CENSUS-FAULT] WINDOW_END seq=%u kind=%u why=%s rows=%u\n",
		ns_pcdiag_sequence, ns_pcdiag_kind, why, (unsigned)(ns_pcft.rows - begin));
	fflush(stderr);
}
static void ns_pcdiag_fault_context(const char *why, const NSPCTraceRow &x)
{
	ns_pcdiag_row_print(why, x);
	fprintf(stderr, "[PROCESS-CENSUS-FAULT] GPRS seq=%u kind=%u why=%s",
		ns_pcdiag_sequence, ns_pcdiag_kind, why);
	for (unsigned i = 0; i < 32; ++i) fprintf(stderr, " r%u=%08x", i, x.r[i]);
	fprintf(stderr, "\n");
	ns_pcdiag_views("fault-stack-raw", x.r[1], 32);
	ns_pcdiag_views("fault-c70-c74-raw", 0xc70, 8);
	ns_pcdiag_views("fault-af0", 0xaf0, 2);
}

// W25 retains block boundaries, not instruction retirement. A block can fault
// or call a helper before its declared end; SRR0/DAR below are raw snapshots,
// never proof that this block produced those registers. Fixed storage avoids
// guest-time allocation and the bounded dump cannot turn into a boot trace.
struct NSPCNativeBlock {
	NSPCTraceRow before = {}, after = {};
	uint32 end = 0;
	unsigned instructions = 0, id = 0;
	bool paired = false;
};
struct NSPCNativeTrace {
	NSPCNativeBlock ring[64] = {};
	unsigned blocks = 0, pairs = 0, unpaired = 0, foreign = 0;
	bool pending = false, control = false, sealed = false, frame_valid = false, candidate_pair = false;
	bool last_pending = false, last_paired = false;
	uint32 last_pc = 0, last_op = 0, last_next = 0;
	unsigned last_depth = 0;
	uint64 last_ordinal = 0;
};
static NSPCNativeTrace ns_pcnt;

static void ns_pcdiag_native_block_print(const char *what, const NSPCNativeBlock &b)
{
	const NSPCTraceRow &p = b.before, &q = b.after;
	fprintf(stderr, "[PROCESS-CENSUS-NATIVE] BLOCK seq=%u kind=%u what=%s id=%u "
		"depth=%u paired=%u pc=%08x end=%08x n_insns=%u next=%08x "
		"pre_lr=%08x post_lr=%08x pre_sp=%08x post_sp=%08x "
		"pre_r2=%08x post_r2=%08x pre_r3=%08x post_r3=%08x "
		"pre_msr=%08x post_msr=%08x pre_srr0=%08x post_srr0=%08x "
		"pre_srr1=%08x post_srr1=%08x pre_dar=%08x post_dar=%08x "
		"pre_dsisr=%08x post_dsisr=%08x scope=block-boundary-only\n",
		ns_pcdiag_sequence, ns_pcdiag_kind, what, b.id, p.depth, b.paired,
		p.pc, b.end, b.instructions, q.next, p.lr, q.lr, p.r[1], q.r[1],
		p.r[2], q.r[2], p.r[3], q.r[3], p.msr, q.msr, p.srr0, q.srr0,
		p.srr1, q.srr1, p.dar, q.dar, p.dsisr, q.dsisr);
}

static void ns_pcdiag_native_seal(const char *why)
{
	if (!ns_process_census_native_diag_active || ns_pcnt.sealed) return;
	ns_pcnt.sealed = true;
	if (ns_pcnt.pending) { ++ns_pcnt.unpaired; ns_pcnt.pending = false; }
	const unsigned begin = ns_pcnt.blocks > 64 ? ns_pcnt.blocks - 64 : 0;
	fprintf(stderr, "[PROCESS-CENSUS-NATIVE] WINDOW seq=%u kind=%u why=%s "
		"blocks=%u pairs=%u overwritten=%u unpaired=%u foreign=%u control_pair=%u\n",
		ns_pcdiag_sequence, ns_pcdiag_kind, why, ns_pcnt.blocks, ns_pcnt.pairs,
		begin, ns_pcnt.unpaired, ns_pcnt.foreign, ns_pcnt.control);
	for (unsigned i = begin; i < ns_pcnt.blocks; ++i)
		ns_pcdiag_native_block_print("ring", ns_pcnt.ring[i % 64]);
	fprintf(stderr, "[PROCESS-CENSUS-NATIVE] WINDOW_END seq=%u kind=%u why=%s "
		"rows=%u control_pair=%u frame_valid=%u candidate_pair=%u remainder=UNMEASURED\n",
		ns_pcdiag_sequence, ns_pcdiag_kind, why, ns_pcnt.blocks - begin,
		ns_pcnt.control, ns_pcnt.frame_valid, ns_pcnt.candidate_pair);
	ns_process_census_native_diag_active = false;
	fflush(stderr);
}

extern "C" void ns_process_census_diag_block(uint32 pc, uint32 end,
	unsigned instructions, unsigned depth, bool after)
{
	if (!ns_process_census_native_diag_active || !ppc_cpu || !ns_pcdiag.entered ||
	    ns_pcdiag_kind != 1) return;
	// A deeper callback can execute while the owned native block is suspended.
	// Do not let its return close the parent's pair or overwrite its pending row.
	if (depth != ns_pcdiag.depth) { if (!after) ++ns_pcnt.foreign; return; }
	if (!after) {
		if (ns_pcnt.pending) { ++ns_pcnt.unpaired; ns_pcnt.pending = false; }
		if (ns_pcnt.blocks == 32768) {
			ns_pcdiag_native_seal("block-cap-UNMEASURED"); return;
		}
		NSPCNativeBlock &b = ns_pcnt.ring[ns_pcnt.blocks % 64];
		b = NSPCNativeBlock{}; b.id = ++ns_pcnt.blocks;
		b.before = ns_pcdiag_row(pc, 0, depth, false);
		b.end = end; b.instructions = instructions; ns_pcnt.pending = true;
		if (b.id == 1) {
			const bool joined = ns_pcnt.last_paired && ns_pcnt.last_depth == depth &&
				ns_pcnt.last_next == pc && ns_pcnt.last_ordinal == ns_pcft.instructions;
			fprintf(stderr, "[PROCESS-CENSUS-NATIVE] ENTRY_CONTROL seq=%u kind=1 id=1 "
				"depth=%u pc=%08x srr0=%08x srr1=%08x program_entry=%u "
				"predecessor_join=%u prior_pc=%08x prior_op=%08x prior_next=%08x "
				"prior_uncached_n=%llu\n", ns_pcdiag_sequence, depth, pc,
				b.before.srr0, b.before.srr1, pc == 0x00f14700, joined,
				ns_pcnt.last_pc, ns_pcnt.last_op, ns_pcnt.last_next,
				(unsigned long long)ns_pcnt.last_ordinal);
			fflush(stderr);
		}
	} else {
		if (!ns_pcnt.pending || !ns_pcnt.blocks) { ++ns_pcnt.unpaired; return; }
		NSPCNativeBlock &b = ns_pcnt.ring[(ns_pcnt.blocks - 1) % 64];
		b.after = ns_pcdiag_row(pc, 0, depth, true);
		b.paired = b.before.pc == pc && b.before.depth == depth && b.end == end &&
			b.instructions == instructions && instructions > 0 && b.before.next == pc;
		ns_pcnt.pending = false;
		if (b.paired) ++ns_pcnt.pairs; else ++ns_pcnt.unpaired;
		if (b.id == 1) {
			ns_pcnt.control = b.paired;
			ns_pcdiag_native_block_print("EXIT_CONTROL", b);
			fflush(stderr);
		}
		if (b.paired && pc == ns_pcft.native_code && !ns_pcnt.candidate_pair) {
			ns_pcnt.candidate_pair = true;
			ns_pcdiag_native_block_print("CANDIDATE_BLOCK_PAIR", b);
		}
	}
}

// Print and interpret the SAME checked bytes. Host-alias equality is not a
// guest translation witness; a wrong/unknown frame is retained without decode.
static bool ns_pcdiag_native_view(const char *what, uint32 ea, unsigned n, uint8 *out)
{
	uint8 emu[32] = {};
	const bool flat_ok = ns_pcdiag_read(0x400000000000ull, ea, n, out);
	const bool emu_ok = ns_pcdiag_read(0x440000000000ull, ea, n, emu);
	const bool equal = flat_ok && emu_ok && !memcmp(out, emu, n);
	fprintf(stderr, "[PROCESS-CENSUS-NATIVE] VIEW seq=%u what=%s ea=%08x n=%u natmem=",
		ns_pcdiag_sequence, what, ea, n);
	if (flat_ok) for (unsigned i = 0; i < n; ++i) fprintf(stderr, "%02x", out[i]);
	else fprintf(stderr, "UNREADABLE");
	fprintf(stderr, " emu=");
	if (emu_ok) for (unsigned i = 0; i < n; ++i) fprintf(stderr, "%02x", emu[i]);
	else fprintf(stderr, "UNREADABLE");
	fprintf(stderr, " equal=%u scope=host-alias-only\n", equal);
	return equal;
}

static void ns_pcdiag_native_syserror(const NSPCTraceRow &x)
{
	uint8 trap[2] = {}, header[32] = {}, tail[16] = {};
	const bool trap_ok = x.r[24] >= 2 &&
		ns_pcdiag_native_view("A9C9", x.r[24] - 2, 2, trap) && ns_pcdiag_be(trap, 2) == 0xa9c9;
	const bool header_ok = ns_pcdiag_native_view("frame-header", x.r[1], 32, header);
	const bool tail_span = (uint64)x.r[1] + 0x120 <= 0x100000000ull;
	const bool tail_ok = tail_span &&
		ns_pcdiag_native_view("frame-native-pc", x.r[1] + 0x110, 16, tail);
	const bool format_e = header_ok && ns_pcdiag_be(header + 6, 2) == 0xe05c &&
		ns_pcdiag_be(header + 0x14, 2) == 0x1300;
	ns_pcnt.frame_valid = trap_ok && format_e && tail_ok;
	fprintf(stderr, "[PROCESS-CENSUS-NATIVE] FIRST_A9C9 seq=%u kind=1 depth=%u "
		"pc=%08x op=%08x D0=%08x frame=%08x trap_valid=%u header_equal=%u "
		"format_e=%u tail_span=%u tail_equal=%u cause_valid=%u cause=%02x "
		"native_pc_valid=%u native_pc=%08x builder_return=%08x "
		"status=%s scope=host-alias-only\n", ns_pcdiag_sequence, x.depth,
		x.pc, x.op, x.r[8], x.r[1], trap_ok, header_ok, format_e, tail_span,
		tail_ok, trap_ok && format_e, header[0x18], ns_pcnt.frame_valid,
		ns_pcdiag_be(tail + 4, 4), ns_pcdiag_be(header + 12, 4),
		ns_pcnt.frame_valid ? "FORMAT_E_SNAPSHOT" : "UNMEASURED");
	ns_pcdiag_native_seal("first-A9C9");
}

// RoutineDescriptor/RoutineRecord layouts are in macos_util.h. The count is
// zero based. Resolve the requested selector's unique candidate from at most 256 raw
// records; matching aliases are only a snapshot, not MMU or call authority.
// Only an actual later instruction at that candidate PC earns NATIVE_ENTRY.
static void ns_pcdiag_descriptor(uint32 descriptor)
{
	ns_pcft.native_code = ns_pcft.native_toc = 0;
	uint8 h[12] = {}, rr[20] = {}, match[20] = {}, tv[8] = {};
	bool ok = ns_pcdiag_equal_read(descriptor, 12, h);
	unsigned count = ok ? ns_pcdiag_be(h + 10, 2) + 1 : 0, matches = 0;
	ok = ok && h[0] == 0xaa && h[1] == 0xfe && h[2] == 7 &&
		count <= 256 && (uint64)descriptor + 12 + count * 20 <= 0x100000000ull;
	if (ok) for (unsigned i = 0; i < count; ++i) {
		if (!ns_pcdiag_equal_read(descriptor + 12 + i * 20, 20, rr)) { ok = false; break; }
		if (ns_pcdiag_be(rr + 16, 4) == ns_pcdiag_selector && rr[5] == 1) {
			++matches; memcpy(match, rr, 20);
		}
	}
	uint32 tvector = matches == 1 ? ns_pcdiag_be(match + 8, 4) : 0;
	ok = ok && matches == 1 && tvector && ns_pcdiag_equal_read(tvector, 8, tv);
	if (ok) {
		ns_pcft.native_code = ns_pcdiag_be(tv, 4);
		ns_pcft.native_toc = ns_pcdiag_be(tv + 4, 4);
		ok = ns_pcft.native_code && !(ns_pcft.native_code & 3);
		if (!ok) ns_pcft.native_code = 0;
	}
	fprintf(stderr, "[PROCESS-CENSUS-FAULT] RD_CANDIDATE seq=%u descriptor=%08x "
		"records=%u matches=%u status=%s selector=%04x procinfo=%08x "
		"isa=%u flags=%04x tvector=%08x code=%08x toc=%08x scope=host-alias-only\n",
		ns_pcdiag_sequence, descriptor, count, matches, ok ? "SNAPSHOT" : "UNMEASURED", ns_pcdiag_selector,
		ns_pcdiag_be(match, 4), match[5], ns_pcdiag_be(match + 6, 2), tvector,
		ns_pcft.native_code, ns_pcft.native_toc);
}

extern "C" void ns_process_census_diag_route(uint32 pc, unsigned depth)
{
	if (!ns_pcdiag.entered || depth < ns_pcdiag.depth || ns_pcdiag_rts.escaped) return;
	ns_pcdiag_rts.escaped = true;
	fprintf(stderr, "[PROCESS-CENSUS-FAULT] ROUTE_ESCAPE seq=%u kind=%u pc=%08x "
		"depth=%u coverage=UNMEASURED reason=outside-uncached-observer\n",
		ns_pcdiag_sequence, ns_pcdiag_kind, pc, depth);
	fflush(stderr);
}

extern "C" void ns_process_census_diag_instruction(uint32 pc, uint32 op,
	unsigned depth, bool after)
{
	if (!ppc_cpu || !ns_pcdiag.entered || depth < ns_pcdiag.depth) return;
	const bool owner = depth == ns_pcdiag.depth;
	if (!after && ns_pcft.store_pending) {
		ns_pcdiag_row_print("STORE_UNPAIRED-UNMEASURED", ns_pcft.store);
		ns_pcft.store_pending = false;
	}
	if (!after && ++ns_pcft.instructions > 2000000) {
		ns_pcdiag_native_seal("uncached-cap-UNMEASURED");
		ns_pcdiag_trace_dump("instruction-cap-remainder-UNMEASURED");
		ns_process_census_fault_diag_active = false;
		return;
	}
	if (ns_process_census_native_diag_active && owner) {
		if (!after) {
			ns_pcnt.last_pc = pc; ns_pcnt.last_op = op; ns_pcnt.last_depth = depth;
			ns_pcnt.last_ordinal = ns_pcft.instructions;
			ns_pcnt.last_pending = true; ns_pcnt.last_paired = false;
		} else {
			ns_pcnt.last_paired = ns_pcnt.last_pending && ns_pcnt.last_pc == pc &&
				ns_pcnt.last_op == op && ns_pcnt.last_depth == depth &&
				ns_pcnt.last_ordinal == ns_pcft.instructions;
			ns_pcnt.last_next = ppc_cpu->ns_guest_pc_ppc(); ns_pcnt.last_pending = false;
		}
	}
	if (ns_pcdiag_kind == 0) {
		if (!after) ns_pcdiag_rts.before(pc, op, ppc_cpu->gpr(1), owner);
		else ns_pcdiag_rts.after(pc, op, ppc_cpu->ns_guest_pc_ppc(),
			ppc_cpu->gpr(1), ppc_cpu->gpr(24), owner);
	}
	const bool rts = pc == 0x680a73a8 && op == 0x83010000;
	const bool frame = pc >= 0x6806d7cc && pc <= 0x6806d7dc;
	const bool trap = pc == 0x680d4478 || pc == 0x680d57f0 || pc == 0x680d4e48;
	const bool dispatch = pc == 0x68069738 || pc == 0x68069758;
	const bool jump = pc == 0x68067ce0 || pc == 0x68067d20 || pc == 0x68067e6c;
	const bool native = !after && ns_pcft.native_code && pc == ns_pcft.native_code;
	uint32 ea = 0; unsigned width = 0;
	bool af0_store = false, store_control = false;
	if (!after && ns_pcft.stores < 4) {
		const uint32 *r = ppc_cpu->ns_test_native_ab_registers()->gpr;
		const bool scalar = ns_process_census_scalar_store(op, r, ea, width);
		af0_store = scalar && ea < 0xaf2 && (uint64)ea + width > 0xaf0;
		// The query naturally pushes its $8000 result sentinel. The immutable
		// guest-buffer thunks first save A2 (2f0a), so their slot is SP-6;
		// the legacy thunk uses SP-2. The W26 SP-2-only observer missed its
		// control. Observe the selected stack shape without adding a write.
		store_control = scalar && owner && ns_pcdiag_kind == 1 && !ns_pcft.store_control_attempted &&
			ea == ns_pcdiag_rts.sp - ns_pcdiag_result_stack_bytes && width == 2 && (r[(op >> 21) & 31] & 0xffff) == 0x8000;
	}
	const bool store_after = after && ns_pcft.store_pending &&
		ns_pcft.store.pc == pc && ns_pcft.store.op == op && ns_pcft.store.depth == depth &&
		ns_pcft.store.ordinal == ns_pcft.instructions;
	if (!(rts || frame || trap || dispatch || jump || native || af0_store || store_control || store_after)) return;
	const NSPCTraceRow x = ns_pcdiag_row(pc, op, depth, after);
	if (ns_process_census_native_diag_active && owner && !after &&
	    pc == 0x680d4e48 && op == 0x807f0720)
		ns_pcdiag_native_syserror(x);
	ns_pcft.ring[ns_pcft.rows++ % 64] = x;
	if (!after && (af0_store || store_control)) {
		if (af0_store) ++ns_pcft.stores;
		ns_pcft.store = x; ns_pcft.store_pending = true;
		ns_pcft.store_is_control = store_control;
		if (store_control) ns_pcft.store_control_attempted = true;
		ns_pcft.store_ea = ea; ns_pcft.store_width = width;
		ns_pcft.af0_before_ok = ns_pcdiag_equal_read(store_control ? ea : 0xaf0, 2, ns_pcft.af0_before);
		if (af0_store) ns_pcdiag_fault_context("AF0_STORE_BEFORE", x);
	}
	if (store_after) {
		uint8 value[2] = {};
		const bool equal = ns_pcdiag_equal_read(ns_pcft.store_is_control ? ns_pcft.store_ea : 0xaf0, 2, value);
		if (ns_pcft.store_is_control)
			ns_pcft.store_control = equal && ns_pcdiag_be(value, 2) == 0x8000 && x.next == pc + 4;
		fprintf(stderr, "[PROCESS-CENSUS-FAULT] %s seq=%u pc=%08x op=%08x "
			"ea=%08x width=%u source=%08x next=%08x fallthrough=%u "
			"before=%04x before_equal=%u after=%04x after_equal=%u\n",
			ns_pcft.store_is_control ? "STORE_CONTROL_PAIR" : "AF0_STORE_PAIR",
			ns_pcdiag_sequence, pc, op, ns_pcft.store_ea, ns_pcft.store_width,
			ns_pcft.store.r[(op >> 21) & 31], x.next, x.next == pc + 4,
			ns_pcdiag_be(ns_pcft.af0_before, 2), ns_pcft.af0_before_ok,
			ns_pcdiag_be(value, 2), equal);
		ns_pcft.store_pending = false;
		if (!ns_pcft.store_is_control) {
			ns_pcdiag_fault_context("AF0_STORE_AFTER", x);
			if (!ns_pcft.af0_error_seen && ns_pcft.af0_before_ok && equal &&
				ns_pcdiag_be(ns_pcft.af0_before, 2) == 0 && ns_pcdiag_be(value, 2) == 2 && x.next == pc + 4) {
				ns_pcft.af0_error_seen = true;
				ns_pcdiag_trace_dump("first-AF0-0002-pair");
			} else if (ns_pcft.stores == 1) ns_pcdiag_trace_dump("first-AF0-store-pair");
		}
	}
	if (!after && pc == 0x6806d7cc && (x.r[6] == 8 || x.r[6] == 12) && ns_pcft.frames++ < 2) {
		ns_pcft.error_frame_pending = true;
		ns_pcdiag_fault_context("RAW_ERROR_FRAME_BEGIN", x);
		if (ns_pcft.frames == 1) ns_pcdiag_trace_dump("first-raw-error-frame");
	}
	if (after && pc == 0x6806d7dc && (x.r[6] == 8 || x.r[6] == 12) && ns_pcft.error_frame_pending) {
		ns_pcft.error_frame_pending = false;
		ns_pcdiag_views("error-frame-raw", x.r[1], 16);
	}
	if (!after && trap && ns_pcft.trap_views++ < 8) {
		ns_pcdiag_row_print("TRAP_ENTRY", x);
		ns_pcdiag_views("trap-stack", x.r[1], 24);
		ns_pcdiag_views("trap-68k-pc", x.r[24] - 2, 16);
	}
	if (!after && pc == 0x68069738 && ns_pcft.slot_views++ < 12)
		ns_pcdiag_views("actual-trap-slot", x.r[6] + x.r[7], 4);
	if (!after && pc == 0x680d57f0 && !ns_pcft.descriptor_seen) {
		ns_pcft.descriptor_seen = true;
		ns_pcdiag_descriptor(x.r[24] - 2);
	}
	if (after && x.next == pc + 4 && (rts || pc == 0x68069738 || pc == 0x68067ce0) && ns_pcft.targets++ < 12) {
		ns_pcdiag_row_print("TARGET_PRODUCED", x);
		ns_pcdiag_views("target-bytes", x.r[24], 32);
		if (rts) ns_pcdiag_views("return-load-source", ns_pcft.ring[(ns_pcft.rows - 2) % 64].r[1], 4);
	}
	if (native && !ns_pcft.native_seen) {
		ns_pcft.native_seen = true;
		ns_pcdiag_row_print("NATIVE_ENTRY", x);
		fprintf(stderr, "[PROCESS-CENSUS-FAULT] NATIVE_MATCH seq=%u toc_match=%u "
			"scope=candidate-instruction-entry-only\n", ns_pcdiag_sequence, x.r[2] == ns_pcft.native_toc);
		ns_pcdiag_views("native-output-before", x.r[3], 8);
	}
	if (after && rts && x.next == pc + 4 && x.r[24] == 0x7fffdead && !ns_pcft.bad_return) {
		ns_pcft.bad_return = true;
		ns_pcdiag_fault_context("POISON_RTS_LOADED", x);
		ns_pcdiag_trace_dump("first-poison-return");
	}
	// A poisoned odd target may be upstream of the first address error. Do
	// not lose its producer merely because the unbacked-fetch printer ran
	// later in W23. Stop only after both facts, or the fixed instruction cap.
	if (ns_pcft.bad_return && ns_pcft.af0_error_seen) {
		ns_pcdiag_native_seal("fault-observer-stop-UNMEASURED");
		fprintf(stderr, "[PROCESS-CENSUS-FAULT] STOP seq=%u kind=%u "
			"reason=AF0-and-poison-captured remainder=UNMEASURED\n",
			ns_pcdiag_sequence, ns_pcdiag_kind);
		ns_process_census_fault_diag_active = false;
	}
	fflush(stderr);
}

static void ns_pcdiag_fault_prepare(uint32 sp)
{
	ns_pcdiag_rts.sp = sp;
}

// Keep the reader's 32-byte ceiling for W26 and the four W27 query thunks.
// Every checked piece must agree, including the third piece of the 76-byte
// info thunk. The selector/length/span contract is checked before any reads.
// This only admits a code snapshot; alias equality does not establish guest
// data permissions or that any of these bytes subsequently executed.
static bool ns_pcdiag_code_views(uint32 code, uint32 size)
{
	if (!ns_process_census_diag_code_size(size) ||
	    uint64(code) + size > 0x100000000ull) return false;
	bool equal = true;
	for (unsigned off = 0; off < size; off += 32) {
		const unsigned remaining = size - off;
		const char *what = off == 0 ? "code" : off == 32 ? "code-tail" : "code-tail-2";
		equal = ns_pcdiag_views(what, code + off, remaining > 32 ? 32 : remaining) && equal;
	}
	return equal;
}

extern "C" bool ns_process_census_diag_begin(unsigned kind, uint32 code,
	uint32 size, uint32 scratch, uint32 scratch_size, unsigned selector)
{
	if (!ppc_cpu || ns_pcdiag.active ||
	    !ns_process_census_diag_request(kind, selector, code, size, scratch, scratch_size))
		return false;
	ns_pcdiag_kind = kind;
	ns_pcdiag_selector = selector;
	ns_pcdiag_result_stack_bytes = kind == 1 && size != 16 ? 6 : 2;
	++ns_pcdiag_sequence;
	fprintf(stderr, "[PROCESS-CENSUS-ENTRY] BEGIN seq=%u kind=%u code=%08x size=%u "
		"scratch=%08x scratch_size=%u selector=%04x api=%s scope=prospective\n",
		ns_pcdiag_sequence, kind, code, size, scratch, scratch_size,
		selector, ns_process_census_selector_name(selector));
	ns_pcdiag_registers("outer");
	const bool code_equal = ns_pcdiag_code_views(code, size);
	ns_pcdiag_views("scratch", scratch, 8);
	ns_pcdiag_views("outer-stack", ppc_cpu->gpr(1), 32);
	ns_pcdiag_views("xlm-r25", XLM_68K_R25, 4);
	const uint32 live_kdp = ns_nk_live_kdp_base(ppc_cpu->sdr1_reg());
	ns_pcdiag_views("live-edp-pair", live_kdp + 0x1074u, 8);
	fflush(stderr);
	if (!code_equal) {
		fprintf(stderr, "[PROCESS-CENSUS-ENTRY] REFUSED seq=%u reason=code-alias-unconfirmed\n", ns_pcdiag_sequence);
		return false;
	}
	ns_pcdiag = NSProcessCensusEntryDiagState{};
	ns_pcdiag.active = true;
	ns_pcdiag.code = code;
	const char *fault_diag = getenv("NS_UI_PROCESS_CENSUS_FAULT_DIAG");
	ns_process_census_fault_diag_active = fault_diag && strcmp(fault_diag, "1") == 0;
	ns_pcdiag_rts = NSProcessCensusRTSControl{};
	ns_pcft = NSPCFaultTrace{};
	ns_pcnt = NSPCNativeTrace{};
	const char *native_diag = getenv("NS_UI_PROCESS_CENSUS_NATIVE_DIAG");
	ns_process_census_native_diag_active = ns_process_census_fault_diag_active && kind == 1 &&
		native_diag && strcmp(native_diag, "1") == 0;
	if (ns_process_census_fault_diag_active)
		fprintf(stderr, "[PROCESS-CENSUS-FAULT] ARMED seq=%u kind=%u owner=pending "
		    "ring=64 dumps=4 instructions=2000000 scope=uncached-scalar-only\n",
		    ns_pcdiag_sequence, ns_pcdiag_kind);
	if (ns_process_census_native_diag_active)
		fprintf(stderr, "[PROCESS-CENSUS-NATIVE] ARMED seq=%u kind=1 ring=64 "
			"blocks=32768 uncached_limit=2000000 stop=first-A9C9 scope=block-boundary-only\n",
			ns_pcdiag_sequence);
	return true;
}

extern "C" bool ns_process_census_diag_end(void)
{
	const char *fault_diag = getenv("NS_UI_PROCESS_CENSUS_FAULT_DIAG");
	const bool fault_requested = fault_diag && strcmp(fault_diag, "1") == 0;
	const bool control = !fault_requested || ns_pcdiag_kind != 0 || ns_pcdiag_rts.complete();
	const bool complete = ns_pcdiag.complete() && control;
	ns_pcdiag_native_seal("host-return");
	if (fault_requested) ns_pcdiag_trace_dump("host-return");
	ns_process_census_fault_diag_active = false;
	fprintf(stderr, "[PROCESS-CENSUS-ENTRY] END seq=%u kind=%u entered=%u "
		"sentinel=%u returned=%u authenticated=%u selector=%04x api=%s\n", ns_pcdiag_sequence,
		ns_pcdiag_kind, ns_pcdiag.entered, ns_pcdiag.sentinel, ns_pcdiag.returned, complete,
		ns_pcdiag_selector, ns_process_census_selector_name(ns_pcdiag_selector));
	ns_pcdiag = NSProcessCensusEntryDiagState{};
	fflush(stderr);
	return complete;
}


extern "C" void ns_chrp_transition_later_from_glue(void)
{
	NS_ASSERT_CPU_THREAD();   /* #2985 residue (3): debug builds only */
	if (ppc_cpu)
		ns_chrp_transition_later_observe(ppc_cpu->ns_test_native_ab_registers());
}

/* #888 coherent Deus Ex sound-teardown postmortem capsule. RPC threads only
 * publish one action/epoch and set an spcflag. The complete register and queue
 * image is copied by SheepSfxCapsuleApplyPending() after generated execution
 * has returned to check_spcflags(), so the JSON can never combine registers
 * from one guest instant with queue bytes from another. */
struct NsSfxCapsuleSnapshot {
	uint64_t epoch;
	uint32_t gpr[32];
	uint32_t pc, lr, ctr, cr, xer, msr, srr0, srr1;
	uint64_t probe_visits;
	uint32_t probe_captured, probe_r0, probe_r4, probe_ea;
	uint32_t queue_base;
	bool queue_valid;
	uint8_t queue[JIT_SFX_QUEUE_CAPSULE_QUEUE_BYTES];
};

static std::atomic<uint64_t> s_sfx_capsule_requested_epoch(0);
static std::atomic<uint64_t> s_sfx_capsule_applied_epoch(0);
static std::atomic<int> s_sfx_capsule_requested_action(0);
static std::mutex s_sfx_capsule_request_mutex;
static std::mutex s_sfx_capsule_snapshot_mutex;
static JitSfxQueueCapsuleState s_sfx_capsule_state;
static JitSfxQueueCapsuleApplyResult s_sfx_capsule_result =
	JIT_SFX_QUEUE_CAPSULE_ERROR_MISSING_ARM;
static NsSfxCapsuleSnapshot s_sfx_capsule_frozen = {};

#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
extern "C" int ppc_jit_aarch64_sfx_queue_get_latest(
	uint32_t *, uint32_t *, uint32_t *, uint32_t *, uint64_t *);
extern "C" void ppc_jit_aarch64_sfx_queue_reset_latest(void);
#endif

static bool ns_sfx_capsule_configured(void)
{
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	const char *value = getenv("NS_JIT_SFX_QUEUE_PROBE");
	return value && strcmp(value, "1") == 0;
#else
	return false;
#endif
}

extern "C" int ns_request_jit_sfx_capsule(int action, uint64_t *epoch)
{
	NsCpuRef cpu;   /* #2985: RPC thread; held across the request mutex (requesters only) */
	if (!cpu || !ns_sfx_capsule_configured() ||
	    (action != JIT_SFX_QUEUE_CAPSULE_ARM &&
	                 action != JIT_SFX_QUEUE_CAPSULE_FREEZE))
		return 0;
	std::lock_guard<std::mutex> lock(s_sfx_capsule_request_mutex);
	const uint64_t applied =
		s_sfx_capsule_applied_epoch.load(std::memory_order_acquire);
	if (s_sfx_capsule_requested_epoch.load(std::memory_order_acquire) != applied)
		return 0; /* one-slot mailbox: never overwrite an unapplied request */
	const uint64_t next = applied + 1;
	s_sfx_capsule_requested_action.store(action, std::memory_order_relaxed);
	s_sfx_capsule_requested_epoch.store(next, std::memory_order_release);
	if (epoch) *epoch = next;
	cpu->request_sfx_capsule();
	return 1;
}

void SheepSfxCapsuleApplyPending(const powerpc_registers &regs)
{
	const uint64_t requested =
		s_sfx_capsule_requested_epoch.load(std::memory_order_acquire);
	if (requested == s_sfx_capsule_applied_epoch.load(std::memory_order_relaxed))
		return;
	const int action =
		s_sfx_capsule_requested_action.load(std::memory_order_relaxed);
	std::lock_guard<std::mutex> lock(s_sfx_capsule_snapshot_mutex);
	s_sfx_capsule_result = s_sfx_capsule_state.apply(action, requested);
	if (s_sfx_capsule_result == JIT_SFX_QUEUE_CAPSULE_APPLIED_ARM) {
		/* Reset at this same quiescent boundary. A tuple left by launch audio must
		 * not masquerade as evidence produced between ARM and FREEZE. */
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
		ppc_jit_aarch64_sfx_queue_reset_latest();
#endif
		s_sfx_capsule_frozen = NsSfxCapsuleSnapshot();
	} else if (s_sfx_capsule_result == JIT_SFX_QUEUE_CAPSULE_APPLIED_FREEZE) {
		NsSfxCapsuleSnapshot snap = {};
		snap.epoch = requested;
		for (unsigned i = 0; i < 32; ++i) snap.gpr[i] = regs.gpr[i];
		snap.pc = regs.pc; snap.lr = regs.lr; snap.ctr = regs.ctr;
		snap.cr = regs.cr.get(); snap.xer = regs.xer.get();
		snap.msr = regs.msr; snap.srr0 = regs.srr0; snap.srr1 = regs.srr1;
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
		const int probe_enabled = ppc_jit_aarch64_sfx_queue_get_latest(
			&snap.probe_captured, &snap.probe_r0, &snap.probe_r4,
			&snap.probe_ea, &snap.probe_visits);
		if (probe_enabled && snap.probe_captured) {
			/* r4 is the slot byte offset and EA is queue_base+r4. r6 is
			 * the owning object, not the first queue record; subtracting the
			 * constant 0x41f28 as well would snapshot unrelated object data. */
			if (jit_sfx_queue_capsule_queue_base(
			        snap.probe_ea, snap.probe_r4, &snap.queue_base)) {
				/* The queue spans pages. Translate every EA through the live MMU;
				 * one Mac2HostAddr()+memcpy would silently assume that distinct
				 * virtual pages are physically contiguous. MMIO is excluded because
				 * this is a read-only RAM artifact, not a device transaction. */
				bool readable = true;
				for (size_t i = 0; i < sizeof(snap.queue); ++i) {
					const uint32_t ea = snap.queue_base + (uint32_t)i;
					const uint32_t pa = g_paged_mmu_active ?
						pml_live_consult_ea(ea) : ea;
					const uint64_t ram_lo = RAMBase;
					const uint64_t ram_hi = ram_lo + (uint64_t)RAMSize;
					if (vm_is_mmio(ea) || pa < ram_lo || pa >= ram_hi) {
						readable = false;
						break;
					}
					snap.queue[i] = vm_read_memory_1(ea);
				}
				snap.queue_valid = readable;
			}
		}
#endif
		s_sfx_capsule_frozen = snap;
	}
	s_sfx_capsule_applied_epoch.store(requested, std::memory_order_release);
	fprintf(stderr,
	        "[SFX-CAPSULE] applied epoch=%llu result=%s queue_valid=%u\n",
	        (unsigned long long)requested,
	        jit_sfx_queue_capsule_result_name(s_sfx_capsule_result),
	        s_sfx_capsule_frozen.queue_valid ? 1u : 0u);
}

static const char *ns_sfx_capsule_phase_name(JitSfxQueueCapsulePhase phase)
{
	switch (phase) {
	case JIT_SFX_QUEUE_CAPSULE_IDLE: return "idle";
	case JIT_SFX_QUEUE_CAPSULE_ARMED: return "armed";
	case JIT_SFX_QUEUE_CAPSULE_FROZEN: return "frozen";
	}
	return "refused";
}

/* Return a complete JSON document or zero. Silent truncation would make a
 * partial queue look like a coherent 350-record artifact, so the caller must
 * provide the documented bounded buffer (currently 64 KiB). */
extern "C" int ppc_jit_aarch64_sfx_capsule_get_json(char *buf, int bufsz)
{
	if (!buf || bufsz <= 0)
		return 0;
	std::lock_guard<std::mutex> lock(s_sfx_capsule_snapshot_mutex);
	const uint64_t requested =
		s_sfx_capsule_requested_epoch.load(std::memory_order_acquire);
	const uint64_t applied =
		s_sfx_capsule_applied_epoch.load(std::memory_order_acquire);
	const bool refused = applied != 0 &&
		!jit_sfx_queue_capsule_result_ok(s_sfx_capsule_result);
	const bool configured = ns_sfx_capsule_configured();
	const char *state = refused ? "refused" :
		ns_sfx_capsule_phase_name(s_sfx_capsule_state.phase);
	char head[2048];
	const int head_n = snprintf(head, sizeof(head),
		"{\"enabled\":%s,\"state\":\"%s\",\"requested_epoch\":%llu,"
		"\"applied_epoch\":%llu,\"result\":\"%s\",\"queue_valid\":%s,"
		"\"queue_base\":\"0x%08x\",\"probe\":{\"visits\":%llu,"
		"\"captured\":%u,\"r0\":\"0x%08x\",\"r4\":\"0x%08x\","
		"\"ea\":\"0x%08x\"}",
		configured ? "true" : "false", state,
		(unsigned long long)requested, (unsigned long long)applied,
		applied ? jit_sfx_queue_capsule_result_name(s_sfx_capsule_result) : "none",
		s_sfx_capsule_frozen.queue_valid ? "true" : "false",
		s_sfx_capsule_frozen.queue_base,
		(unsigned long long)s_sfx_capsule_frozen.probe_visits,
		s_sfx_capsule_frozen.probe_captured,
		s_sfx_capsule_frozen.probe_r0, s_sfx_capsule_frozen.probe_r4,
		s_sfx_capsule_frozen.probe_ea);
	if (head_n <= 0 || head_n >= (int)sizeof(head))
		return 0;
	std::string json(head, (size_t)head_n);
	if (s_sfx_capsule_state.phase == JIT_SFX_QUEUE_CAPSULE_FROZEN) {
		char regs[1024];
		int n = snprintf(regs, sizeof(regs),
			",\"cpu\":{\"pc\":\"0x%08x\",\"lr\":\"0x%08x\","
			"\"ctr\":\"0x%08x\",\"cr\":\"0x%08x\",\"xer\":\"0x%08x\","
			"\"msr\":\"0x%08x\",\"srr0\":\"0x%08x\",\"srr1\":\"0x%08x\","
			"\"gpr\":[",
			s_sfx_capsule_frozen.pc, s_sfx_capsule_frozen.lr,
			s_sfx_capsule_frozen.ctr, s_sfx_capsule_frozen.cr,
			s_sfx_capsule_frozen.xer, s_sfx_capsule_frozen.msr,
			s_sfx_capsule_frozen.srr0, s_sfx_capsule_frozen.srr1);
		if (n <= 0 || n >= (int)sizeof(regs)) return 0;
		json.append(regs, (size_t)n);
		for (unsigned i = 0; i < 32; ++i) {
			char word[24];
			n = snprintf(word, sizeof(word), "%s\"0x%08x\"",
			             i ? "," : "", s_sfx_capsule_frozen.gpr[i]);
			if (n <= 0 || n >= (int)sizeof(word)) return 0;
			json.append(word, (size_t)n);
		}
		json += "]},\"queue_records\":[";
		if (s_sfx_capsule_frozen.queue_valid) {
			static const char digits[] = "0123456789abcdef";
			for (unsigned entry = 0;
			     entry < JIT_SFX_QUEUE_CAPSULE_ENTRY_COUNT; ++entry) {
				char prefix[64];
				n = snprintf(prefix, sizeof(prefix),
				             "%s{\"index\":%u,\"hex\":\"",
				             entry ? "," : "", entry);
				if (n <= 0 || n >= (int)sizeof(prefix)) return 0;
				json.append(prefix, (size_t)n);
				const uint8_t *record = s_sfx_capsule_frozen.queue +
					entry * JIT_SFX_QUEUE_CAPSULE_ENTRY_STRIDE;
				for (unsigned j = 0; j < JIT_SFX_QUEUE_CAPSULE_ENTRY_STRIDE; ++j) {
					json.push_back(digits[record[j] >> 4]);
					json.push_back(digits[record[j] & 0x0f]);
				}
				json += "\"}";
			}
		}
		json += "]";
	}
	json += "}";
	if (json.size() >= (size_t)bufsz) {
		buf[0] = '\0';
		return 0;
	}
	memcpy(buf, json.data(), json.size());
	buf[json.size()] = '\0';
	return (int)json.size();
}

// Lock-free terminal-event seam for native devices. In particular, Cuda invokes
// its system-control callback while the VIA MMIO region is locked, so that
// callback may request an unwind but must never call Quit()/tear down devices.
// Callers: the Cuda system-control adapter and RequestHostForceQuit (main_unix.cpp,
// main_windows.cpp).  Since #2975 the unwind is honoured only by the outermost execute()
// (see request_exec_return); the name is kept for those callers.
// #2985: any thread, including during teardown; NsCpuRef makes a late request a no-op.
extern "C" void ns_request_cpu_exec_return(void)
{
	// Wake a parked CPU so it observes SPCFLAG_CPU_TERMINAL_UNWIND without
	// latching vm_sleep_abort: same-PID guest Restart shares this unwind path,
	// while true host/guest shutdown callers invoke vm_sleep_abort_for_shutdown().
	ns_vm_sleep_request_wake("exec-return");
	NsCpuRef cpu;
	if (cpu)
		cpu->request_exec_return();
}

/* #1981 NS_GUEST_CLOCK=cpu: the ~1 kHz checkpoint request from the tick thread's paced
 * sleep.  Request only -- the CPU thread credits and publishes in check_spcflags, because the
 * paced clock has a single writer.  Called only when armed; before the CPU object exists it
 * is a no-op (nothing to credit yet). */
extern "C" void ns_request_cpu_clock_checkpoint(void)
{
	NsCpuRef cpu;   /* #2985: tick thread */
	if (cpu)
		cpu->request_clock_checkpoint();
}

/* #1999/#2000 NS_VIRT_EVENTS=cpu: a host thread pushed into the ns_virt_events ring, or the
 * scheduler needs CPU-thread service.  Request only -- the CPU thread applies in
 * check_spcflags.  Before the CPU object exists it is a no-op; the records wait in the ring
 * and main_unix.cpp re-raises once at CPU start (ns_virt_events.h). */
extern "C" void ns_request_cpu_virt_events(void)
{
	NsCpuRef cpu;   /* #2985: any host thread */
	if (cpu)
		cpu->request_virt_events();
}

/* Queue-only cross-thread profiler control. The RPC/redraw thread publishes
 * the request here; check_spcflags() applies it at a quiescent block boundary. */
extern "C" int ns_request_jit_profile_phase(int action, uint64_t *epoch)
{
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	NsCpuRef cpu;   /* #2985: RPC / repair thread */
	if (!cpu || !ppc_jit_aarch64_profile_phase_request(action, epoch))
		return 0;
	cpu->request_profile_phase();
	return 1;
#else
	(void)action;
	(void)epoch;
	return 0;
#endif
}

// Queue only: the CPU loop copies its own state, never this RPC thread.
extern "C" int ns_request_cpu_state_snapshot(void)
{
    NsCpuRef cpu;   /* #2985: RPC thread */
    if (!cpu) return 0;
    cpu->request_state_snapshot();
    return 1;
}

// S37 instruments (milestone #37): strong overrides of the weak guest-PC
// accessors in mmio_bus.cpp. The 68k DR PC is gpr(24) (immediate writeback, so
// it is current at an MMIO fault); the PPC PC is pc() (block-entry granular).
// Read-only; only ever called from inside the gated tracers (default-off).
// #2985: device models can call these off the CPU thread (the VIA shift-register trace from
// the tick thread's ADB autopoll), so they read through NsCpuRef.
extern "C" uint32_t ns_m18_guest_pc_68k(void) { NsCpuRef cpu; return cpu ? cpu->ns_guest_pc_68k() : 0; }
extern "C" uint32_t ns_m18_guest_pc_ppc(void) { NsCpuRef cpu; return cpu ? cpu->ns_guest_pc_ppc() : 0; }
extern "C" uint32_t ns_m18_guest_lr_ppc(void) { NsCpuRef cpu; return cpu ? cpu->ns_guest_lr_ppc() : 0; }
extern "C" uint32_t ns_m18_guest_msr_ppc(void) { NsCpuRef cpu; return cpu ? cpu->ns_guest_msr_ppc() : 0; }
extern "C" int ns_m18_cpu_ext_pending(void) { return SheepExcExtPending(); }

/* #1953 (NS_DETLOG, default off): CPU-ring record for sites that have no CPU object in
 * hand -- the VIA device model, the Microseconds EmulOp, the HLE Time Manager.
 * WHY (technical): the (kind, pc) path the diff tool aligns on needs these host-time reads
 * in the SAME ordered stream as mftb/DEC/IRQ_POLL; a separate ring would lose their order
 * relative to the branch they feed.  Only callers on the CPU thread, or running while it
 * is suspended at the very access being recorded (the Mach MMIO fault handler), may use
 * it: the ring has one producer by contract (ns_detlog.h).
 * WHY (plain): without these, a split caused by a VIA counter or Microseconds read prints
 * "candidate cause: NONE" and looks like an unexplained divergence.
 * NOT established: that pc() is the instruction that made the access (block-entry granular
 * in the JIT lanes; the PPC side of the 68k emulator for EmulOps). */
extern "C" void ns_detlog_cpu_here(uint8_t kind, uint64_t value, uint32_t aux, int with_reghash)
{
	if (!ns_detlog_armed())
		return;
	NsCpuRef cpu;   /* #2985: the VIA time read can come from a host thread */
	if (!cpu)
		return;
	uint64_t ord[NS_DETLOG_NORD];
	ns_detlog_read_cpu_ordinals(ord);
	ns_detlog_cpu(kind, cpu->ns_guest_pc_ppc(), value, aux,
	              with_reghash ? cpu->ns_detlog_reghash_now() : 0u, ord);
}
extern "C" uint32_t ns_m18_v0213_irq_cell(unsigned which)
{
	NsCpuRef cpu;   /* #2985: VIA report, any thread */
	if (!cpu)
		return 0xffffffffu;
	const uint32_t kdp = ns_nk_live_kdp_base(cpu->sdr1_reg());
	if (!kdp)
		return 0xffffffffu;
	switch (which) {
	case 0: return ReadMacInt32(kdp + 0x674u); /* post mask */
	case 1: return ReadMacInt32(kdp + 0x678u); /* clear mask */
	case 2: return ReadMacInt32(kdp - 0x72cu); /* v02.13 deferred CR image */
	case 3: {
		const uint32_t task = ReadMacInt32(kdp - 0x8f0u);
		return task ? ReadMacInt32(task + 0x64u) : 0u;
	}
	default: return 0xffffffffu;
	}
}
extern "C" unsigned ns_m18_cpu_execute_depth(void)
{
	NsCpuRef cpu;   /* #2985: VIA report, any thread */
	return cpu ? (unsigned)cpu->current_execute_depth() : 0u;
}
/* #574: synchronous OHCI doorbell producer snapshot.  The UIM is native PPC at
 * this seam, so callers must not apply the DR D0/A0/PC aliases to these GPRs.
 * Indices 32/33 stay outside the architectural range so the device layer can
 * request PC/LR without depending on the CPU class. */
extern "C" uint32_t ns_m18_usb_guest_gpr(unsigned index)
{
	NsCpuRef cpu;   /* #2985: OHCI producer trace, any thread */
	if (!cpu) return 0;
	if (index == 32) return cpu->ns_guest_pc_ppc();
	if (index == 33) return cpu->ns_guest_lr_ppc();
	return cpu->ns_guest_gpr(index);
}

extern "C" bool ns_m18_usb_guest_read_u32(uint32_t addr, uint32_t *value)
{
	const uint64_t end = (uint64_t)addr + 4u;
	const uint64_t ram_end = (uint64_t)RAMBase + RAMSize;
	const uint64_t rom_end = (uint64_t)ROMBase + ROM_AREA_SIZE;
	/* #574's ABI backchain lives in RAM, but each saved LR names a callsite in
	 * ROM.  Keep this diagnostic accessor bounded to those two real mappings so
	 * an invalid frame cannot turn a read-only unwind into an arbitrary host read. */
	const bool in_ram = guest_range_ok(addr, RAMBase, RAMSize);   // #1173: guest_ptr_bounds.h
	const bool in_rom = addr >= ROMBase && end <= rom_end;
	if (!value || (!in_ram && !in_rom))
		return false;
	*value = ReadMacInt32(addr);
	return true;
}

// Free-function wrapper called from the seam (ppc-execute.cpp). ppc_cpu is the active
// sheepshaver_cpu; we are already inside its execute() loop at the seam.
void ns_m18_systask_shim(uint32_t sdr1)
{
	if (ppc_cpu) ppc_cpu->m18_systask_shim(sdr1);
}

// #101 FAITHFUL SHIPPED FIX free-fn wrapper (Operation NewSheep). Same call site + gating shape
// as the canaries; fires ONLY at prepare#2 (0x500dcbb4). Completes NameRegistry's CFM connection
// via the live $AA5A GetSharedLibrary("NameRegistryLib") (sel +1). The method's own gates (one-shot
// + NkSupervisor + NS_M18_NRLIB_PEF_FINALIZE + PagedMmu) make an unset flag a strict no-op — this
// is the shipped fix, default-OFF until accepted (flip-last). See m18_nrlib_pef_finalize().
// #101 B2 DISAMBIGUATOR (option 3, successor plan 2026-07-02): NS_M18_NRLIB_PEF_FINALIZE_SEAM
// selects WHERE the (identical) finalize fires, to separate reentrancy (b) from a genuine
// native-context wall (a) behind the wild-SP crash at 0x6806e2c0.
//   seam 0 / unset / "prepare2"  = current behavior: fire AT prepare#2 block-entry (0x500dcbb4),
//                                   nested inside the guest's live CFM-prepare sweep (REENTRANT).
//   seam 1 / "quiescent"         = defer: at 0x500dcbb4 only RECORD that prepare#2 was reached,
//                                   then fire the SAME finalize at the first block-entry that lands
//                                   OUTSIDE the CFM code region (0x500d0000-0x500effff) and outside
//                                   the NK dispatcher (0x50310000-0x5031ffff) — i.e. after the whole
//                                   CFM prepare sweep has unwound, on the caller's own valid stack,
//                                   NON-REENTRANT w.r.t. the CFM heap. Same finalize LOGIC; only the
//                                   firing point moves. If the wild-SP vanishes => reentrancy (b);
//                                   if it persists byte-identically => genuine native-context wall (a).
//   seam 2 / "init"             = split: GSL-prepare AT prepare#2 (gets the good prepared RAM body
//                                   + valid RTOC, like seam 0), but DEFER only the suspect INIT poke
//                                   (execute_ppc 0x50181a50) to the first quiescent post-sweep block.
//                                   Isolates the INIT poke (WildSPRecon's prime suspect) from the GSL
//                                   prepare — the decisive (a)-vs-(b) test.
static int nrlib_finalize_seam()
{
	static int s = -1;
	if (s < 0) {
		const char *v = getenv("NS_M18_NRLIB_PEF_FINALIZE_SEAM");
		if (v && (v[0] == '2' || strcmp(v, "init") == 0)) s = 2;
		else if (v && (v[0] == '1' || strcmp(v, "quiescent") == 0 || strcmp(v, "systask") == 0)) s = 1;
		else s = 0;
	}
	return s;
}
static bool   s_nrlib_prepare2_seen = false;
// seam-2 hand-off: the GSL-prepare stashes the body-derived init RTOC; the quiescent seam runs it.
// Non-static (forward-declared extern before the method above) so the method can stash into them.
uint32 s_nrlib_deferred_init_rtoc    = 0;
bool   s_nrlib_deferred_init_pending = false;

static inline bool nrlib_seam_quiescent_pc(uint32_t block_pc)
{
	const bool in_cfm = (block_pc >= 0x500d0000u && block_pc < 0x500f0000u);
	const bool in_nk  = (block_pc >= 0x50310000u && block_pc < 0x50320000u);
	return !(in_cfm || in_nk);                   // outside the CFM sweep and NK dispatch
}

extern "C" void ns_m18_nrlib_pef_finalize(uint32_t block_pc)
{
	if (!ppc_cpu) return;
	const int seam = nrlib_finalize_seam();
	if (seam == 0) {
		// Default (prepare2) seam — unchanged.
		if (block_pc == 0x500dcbb4u) ppc_cpu->m18_nrlib_pef_finalize();
		return;
	}
	if (seam == 2) {
		// Split: GSL-prepare + stash init RTOC at prepare#2 (the method's INIT leg self-defers
		// under seam 2); run the stashed init at the first quiescent post-sweep block.
		if (block_pc == 0x500dcbb4u) { s_nrlib_prepare2_seen = true; ppc_cpu->m18_nrlib_pef_finalize(); return; }
		if (!s_nrlib_prepare2_seen || !s_nrlib_deferred_init_pending) return;
		if (!nrlib_seam_quiescent_pc(block_pc)) return;
		ppc_cpu->m18_nrlib_run_deferred_init();
		return;
	}
	// seam 1: whole finalize (GSL+init) at the first quiescent post-sweep block.
	if (block_pc == 0x500dcbb4u) { s_nrlib_prepare2_seen = true; return; }
	if (!s_nrlib_prepare2_seen) return;
	if (!nrlib_seam_quiescent_pc(block_pc)) return;
	ppc_cpu->m18_nrlib_pef_finalize();           // one-shot guarded inside the method
}

// #436 v02.13 interrupt-attachment A/B. Capture natural MotherBoardHAL and
// DriverServices RTOCs, then bridge the exact AddBus RegEntryID through those
// guest APIs. The method enforces ROM/PB shape; unset is a strict no-op.
extern "C" void ns_m18_v0213_interrupt_attach(uint32_t block_pc,
	uint32_t block_end)
{
	static const bool s_enabled = MachineEnvFlag("NS_M18_V0213_INTERRUPT_ATTACH");
	static bool s_poll_bootstrap_retirement = false;
	if (!s_enabled || !ppc_cpu) return;
	if (block_pc <= 0x5019cab8u && 0x5019cab8u < block_end)
		s_poll_bootstrap_retirement = true;
	/* Glue owns both the fixed target list and the dynamically learned ATA
	 * handler PCs. Always forward the measured range while this exact-family
	 * feature is active; the method returns immediately unless it contains a
	 * relevant landmark. */
	ppc_cpu->m18_v0213_interrupt_attach(block_pc, block_end);
	if (s_poll_bootstrap_retirement &&
	    OpenPICSourceRetiredRegistered(OPENPIC_IRQ_HOST))
		s_poll_bootstrap_retirement = false;
}

// NS_M18 (HEAVY) EmulOp F-line bridge: JIT codegen-hook entry (emitted at the
// arena emulator's F-line raise stub 0x6806d764 by ppc-jit.cpp). ppc_cpu is the
// active cpu (the JIT only runs from inside its single-threaded execute() loop).
// Returns 1 if an EMUL_OP was dispatched (JIT resumes past it), 0 to run the
// real 68k frame-builder. See sheepshaver_cpu::try_fline_emulop_bridge().
extern "C" int ns_m18_emulop_fline_bridge(void)
{
	if (!ppc_cpu)
		return 0;
	/* #2847 B-prime (NS_M18_XLATE): the bridge reads the faulting 68k word at the arena's
	 * LOGICAL 68k PC ([gpr(24)-2]) before execute_emul_op opens its own handler scope, so it
	 * must already resolve through the guest's map.  WHY: E1 dev run 2 (diagnostic, n=1)
	 * reached dsLineFErr right after the hybrid VM decline: a flat read of an EMUL_OP placed
	 * in RAM above 0x00c00000 (blue logical != physical there) saw another page's word,
	 * declared "not an EMUL_OP" and let the genuine F-line vector run.  Plain terms: read
	 * the Mac's instruction where the Mac thinks it is.  Unarmed: the enter returns 0 and
	 * leave(0) does nothing. */
	/* #2881: the same read under the #1882 NK-window split (NS_M18_NK_WINDOW_SPLIT=1, the
	 * VM-off product default) needs the split's host-HLE scope too.  WHY (technical): the
	 * live NanoKernel leaves [0x00eff000,0x01000000) out of blue's page list, so a blue
	 * logical address there is served from blue_backing, while the physical NATMEM bytes
	 * are the NanoKernel's own code.  The arena emulator fetched the EMUL_OP word through
	 * the routed DR=1 lane (blue), but this bridge ran outside any scope -- execute()
	 * suspends it for nested guest execution, and nothing re-entered it here -- so its
	 * host read went physical and saw NK code (MEASURED: [2881-BT], fix-runs/D-C2, a
	 * 2-byte read at stub+0x18 by this function, scope=0).  The ExtFS unit-62 `.Disk`
	 * stub's Open EMUL_OP was then not recognised, the genuine F-line vector ran, and the
	 * nested Open('.Disk') never returned.  Plain terms: when the shared-folder driver
	 * landed in that one megabyte, we looked for its instruction in the wrong copy of
	 * memory, so the Finder froze.  The scope routes only accesses whose class the split
	 * calls blue (trapping MSR[DR]=1, PC outside the NK); an NK-context caller (IR=0 gap
	 * PC) stays physical, and outside the gap nothing changes.  NOT ESTABLISHED here:
	 * any other host reader of guest code outside a handler scope, or a width-0 pointer
	 * walked across a gap edge (I1882-NK-WINDOW-DESIGN.md §11.5 item 4).  Unarmed (split
	 * off, or XLATE, whose interlock refuses the split): the enter returns 0 and leave(0)
	 * does nothing. */
	const uint32 xl_scope = ns_xlate_hle_scope_enter(ppc_cpu->ns_guest_msr_ppc());
	const int r = ppc_cpu->try_fline_emulop_bridge();
	ns_xlate_hle_scope_leave(xl_scope);
	return r;
}

extern "C" int ns_m18_emulop_bridge_recipe(uint32_t *raise_pc,
	                                         uint32_t *loop_top_pc)
{
	return RomCompatEmulOpBridgeRecipe(raise_pc, loop_top_pc) ? 1 : 0;
}

// #50 dispatch-flag trace: logging-only hook emitted into the JIT block at the
// arena dispatch decision 0x68067dbc (bgtctr cr1 -> CTR=r23; bgelr cr2 -> handler).
// Fires for EVERY traversal (main-stream + nested), unlike NS_PROBE_PC/DECODE_TRACE
// which are blind to this JIT-chained interior. Gated NS_M18_DISPATCH_TRACE,
// default-off; observability only (Stop-rule #6). Sampled to avoid log flood; the
// nested rts return is distinguishable by r24==0x284c (the EXEC_RETURN sentinel PC).
extern "C" void ns_m18_dispatch_trace(uint32 site_pc)
{
	if (!ppc_cpu) return;
	static int enabled = -1;
	if (enabled < 0) {
		const char *e = getenv("NS_M18_DISPATCH_TRACE");
		enabled = (e && *e && *e != '0') ? 1 : 0;
	}
	if (!enabled) return;
	sheepshaver_cpu *c = ppc_cpu;
	uint32 r1 = c->gpr(1), r24 = c->gpr(24), r23 = c->gpr(23), r27 = c->gpr(27);
	uint32 cr  = c->get_cr();
	// Nested host-proc context: the rts handler runs with r1 = our pushed 68k
	// stack (~0x17ffexxx) or r24 = the EXEC_RETURN sentinel PC 0x284c. Main stream
	// has r24 in 0x5003xxxx / r1 high. Catch ALL nested, sample main.
	bool nested = (r24 == 0x284c) || (r24 < 0x4000) ||
	              ((r1 & 0xffff0000) == 0x17ff0000);
	static int n = 0, nn = 0;
	bool log = nested ? (nn++ < 48) : (n++ < 8);
	if (log)
		fprintf(stderr, "[DISP-TRACE]%s pc=%08x r1=%08x r24=%08x r23=%08x r27=%04x "
			"CR=%08x cr1.GT=%u cr2.LT=%u cr1=%x cr2=%x\n",
			nested ? " NESTED" : "", (unsigned)site_pc, (unsigned)r1,
			(unsigned)r24, (unsigned)r23, (unsigned)(r27 & 0xffff),
			(unsigned)cr, (cr >> (31 - 5)) & 1, (cr >> (31 - 8)) & 1,
			(cr >> (31 - 7)) & 0xf, (cr >> (31 - 11)) & 0xf);
}

/* #1148 narrow gate-2 receiver stub retained for ns_dr_stack_transition_instruction. */
extern "C" void ns_m18_vm_payload_return_stack_transition(int, uint32,
	uint32, uint32, uint32, uint32)
{
}

// M3a Task 4: free-function seam for check_spcflags (declared in ppc-cpu.hpp
// next to HandleInterrupt — same idiom). Newworld-gated at the call site.
bool SheepExcDeliverPending(void)
{
	NS_ASSERT_CPU_THREAD();   /* #2985 residue (3): debug builds only */
	return ppc_cpu && ppc_cpu->deliver_pending_dec_exception();
}

// NS_M18 S3 T2: free-function seam for the EXT-injection shim (same idiom as
// SheepExcDeliverPending). Newworld-gated AND NkSupervisorEnabled()-gated at the
// call site (ppc-cpu.cpp spcflag poll); inert by construction at default OFF.
bool SheepExcDeliverExtInjection(void)
{
	NS_ASSERT_CPU_THREAD();   /* #2985 residue (3): debug builds only */
	return ppc_cpu && ppc_cpu->deliver_ext_injection_nk();
}

// NS_M18 S3 (reviewer MSG-40): DEC delivery seam under the NK gate. The DEC
// timeslice interrupt — now async-delivered via the re-enabled on_dec_write
// one-shot — reaches the current SPRG3-selected DEC vector (+0x24, resolved inside
// deliver_pending_dec_exception) here. Gated DEC-first: deliver_pending_dec_exception
// prioritizes DEC internally (`if (!dec_pending)` skips the EXT branch), so when
// the DEC latch is set it delivers ONLY DEC and never touches the NULLED
// g_exc_entry_table EXT vector — EXT (level-held) waits one poll for T2 above.
// Pre-checked on the latch so the function isn't entered for a stray EXT-only poll.
bool SheepExcDeliverDecInjection(void)
{
	NS_ASSERT_CPU_THREAD();   /* #2985 residue (3): debug builds only */
	if (!ppc_cpu) return false;
	if (!VirtClockDECPending(&g_virt_clock)) return false;
	return ppc_cpu->deliver_pending_dec_exception();
}

/* NK-syscall-surface Task A: the sc-side vector-stub shim (Q-S2 pinned ABI,
 * M3A-ENTRY-TABLE.md "Syscall entry resolution (vector 0xC00)").
 *
 * Transcribed from the real 0xC00 vector-stub TEMPLATE at ROM file 0x300c08
 * ([STATIC], never installed at [0xC00] — page probed junk/uninstalled):
 *   mtspr SPRG1,r1 / mflr r1 / mtspr SPRG2,r1 / mfspr r1,SPRG3 /
 *   lwz r1,0x30(r1) / mtlr r1 / blrl
 * Its postconditions reduce to EXACTLY TWO SPR writes the handler consumes:
 *   SPRG1 := caller r1   (consumed at 0x313d48: [KDP+4] := SPRG1 — the
 *                         caller-r1 save the restore path returns through)
 *   SPRG2 := caller LR   (consumed at 0x313d84: r12 := SPRG2 → ctx → exit
 *                         mtlr r12 — the caller's return LR)
 * Everything else the handler consumes (SPRG0=KDP, SPRG3=KDP+0x360,
 * [KDP-0x14] ctx, [KDP-0x10]/[KDP-4]) is NK-maintained staged state,
 * live-verified — no KDP writes, no register mutation, no guest-side seeds.
 *
 * DELIBERATE ASYMMETRY vs the DEC-path KDP shim above (plan rev 2 P-m5;
 * Task-0 finding): the SYSCALL save path saves through the [KDP-0x14] current
 * ctx (the MMCB mid-excursion), NOT [KDP+0x65c] — the DEC-shim's [KDP+0x65c]
 * offset logic does NOT transfer and is intentionally absent here. Only what
 * Q-S2's register table demands is transcribed.
 *
 * Host-side glue helper called from execute_syscall's newworld arm (the DEC
 * precedent; MACHINE-LAYER-PLAN §2d profile-gated slow-path site discipline —
 * keeps powerpc_cpu honest). Called only when the entry resolved (the
 * delivered-sc counter rides here, plan rev 2 P-M4: counters for counts,
 * probes for ABI). selector_r0 is telemetry-only — the shim's architectural
 * effect is exactly the two SPR writes. */
extern "C" void SheepExcSyscallShim(uint32 caller_r1, uint32 caller_lr, uint32 selector_r0,
                                    uint32 resolved_entry)
{
	NS_ASSERT_CPU_THREAD();   /* #2985 residue (3): debug builds only */
	// Stage 3 apply_exception_entry publishes SPRG1/SPRG2 with SRR and MSR.
	exc_stat_delivered_sc++;
	excc_note(EXCC_SC, 0);
	/* Task C: per-selector count (find-or-append; see exc_sc_sel_counts). */
	{
		unsigned i = 0;
		while (i < exc_sc_sel_distinct && exc_sc_sel_counts[i].sel != selector_r0)
			i++;
		if (i < exc_sc_sel_distinct)
			exc_sc_sel_counts[i].n++;
		else if (i < exc_sc_sel_cap()) {
			exc_sc_sel_counts[i].sel = selector_r0;
			exc_sc_sel_counts[i].n = 1;
			exc_sc_sel_distinct = i + 1;
		} else
			exc_sc_sel_overflow++;
		if (exc_stat_delivered_sc == 1)
			atexit(exc_dump_sc_selectors);
	}
	// First few deliveries to stderr for live triage (the DEC-delivery idiom);
	// the running total rides the [HB] heartbeat as the 5th exc= field.
	// #1252: print resolved_entry (the ExcTransition.pc the caller actually
	// delivered into), NOT g_exc_entry_table.syscall_entry — under
	// NkSupervisorEnabled() that global is NULLED by the T3/T4 retirement while
	// delivery itself resolves the vector live from the KDP into a local table,
	// so the retired-global read always printed entry=00000000 regardless of
	// where the sc actually vectored (a false zero; see #1252/#1250).
	if (exc_stat_delivered_sc - exc_logbase_delivered_sc <= exc_log_window())
		fprintf(stderr, "[EXC] SC delivered #%llu: r0=%08x r1=%08x lr=%08x -> entry=%08x\n",
		        (unsigned long long)exc_stat_delivered_sc, selector_r0,
		        caller_r1, caller_lr, resolved_entry);
}

/* #316: PatchROM fixes FE0A selector 0x0A in the static NanoKernel, but the
 * guest Trampoline later expands a separate live copy. Apply the same canonical
 * V=P repair once the first PROGRAM transition proves that copy exists. This is
 * an exception slow-path hook, not a block-entry scheduler. */
extern "C" volatile uint32_t ns_xlate_requested;   /* #1621 S3 (guest_data_mmu_live.cpp) */

/* The admitted Trampoline expands a private live NanoKernel copy after static
 * ROM patching, so patch the exact copied consumer beside the existing V2P
 * relocation repair.  The three windows prove both the lwz and its sole
 * page-coordinate comparison; a drifted family remains completely untouched.
 *
 * FAMILY KEYING (#1151, 2026-09-02).  The windows live at DIFFERENT decoded
 * offsets in each NanoKernel version, so the offsets and preimages come from
 * the pinned per-family table in nw_vm_page_coord_recipe.h -- selected by the
 * SEALED post-commit ROM-compat contract (RomCompatIsV0224/RomCompatIsV0227),
 * which is minted only after the exact decoded-SHA-256 / container-MD5
 * identity plan commits.  Plainly: before this, a v02.24 boot read v02.27's
 * offsets, found foreign instructions there, refused by design, and therefore
 * never installed the shadow publication at all.
 *
 * BOUNDED LIMITS -- DO NOT WIDEN.  Fail-closed in both directions: an
 * unrecognised family patches NOTHING, and a recognised family must match
 * EVERY expected word or it patches nothing.  Never relax a word comparison,
 * never scan for a "nearby" match, and never let one family's offsets stand in
 * for another's -- a wrong site here overwrites live supervisor code with an
 * EMUL_OP and the damage surfaces far from its cause.  Supporting a new family
 * means adding its independently measured row and sealed-family selection,
 * never changing the preimage checks or falling back to another row. */
static void ns_m18_patch_vm_page_coord(void)
{
	if (g_ns_vm_page_coord_state != -1)
		return;
	g_ns_vm_page_coord_state = 0;
	if (!MachineProfileIsNewWorld())
		return;
	/* The coordinate adapters below are needed only for relocated RAM.  The
	 * shadow publication is different: selector 0 maps a 1 MiB logical heap
	 * allocation onto backing one host page higher, so its physical-only tail
	 * must remain separate even when RAM itself starts at zero.  Keeping that
	 * transaction while leaving zero-based arithmetic organic prevents NK page
	 * descriptors from overwriting the adjacent System-heap free block. */
	const bool needs_coordinate_adapters = RAMBase != 0;
	/* Only exactly one sealed family may select an independently measured row.
	 * Keep v02.13 and impossible multiple-commit states refused; a printable
	 * family label alone never authorizes patching copied supervisor code. */
	const bool sealed_v0213 = RomCompatIsV0213();
	const bool sealed_v0224 = RomCompatIsV0224();
	const bool sealed_v0227 = RomCompatIsV0227();
	const bool sealed_v0228 = RomCompatIsV0228();
	const char *const family_label = NwVmPageCoordFamilyLabel(
	        sealed_v0213, sealed_v0224, sealed_v0227, sealed_v0228);
	uint32 recipe_offset = 0, recipe_words[3] = {0, 0, 0};
	if (!RomCompatRelocatedV2PRecipe(&recipe_offset, recipe_words)) {
		fprintf(stderr,
		        "[NW-VM-PAGE-COORD] REFUSED: no admitted sealed-ROM recipe "
		        "(detected NanoKernel family=%s) -- page-coordination seams NOT "
		        "installed, no [NW-VM-SHADOW] publication will occur, guest VM "
		        "bring-up runs against an UNCOORDINATED NanoKernel: any VM-on "
		        "measurement on this ROM is a NON-MEASUREMENT\n",
		        family_label);
		return;
	}
	(void)recipe_offset;
	NwVmPageCoordFamily family = NW_VM_PAGE_COORD_FAMILY_NONE;
	if (sealed_v0224 && !sealed_v0213 && !sealed_v0227 && !sealed_v0228)
		family = NW_VM_PAGE_COORD_FAMILY_V0224;
	else if (sealed_v0227 && !sealed_v0213 && !sealed_v0224 && !sealed_v0228)
		family = NW_VM_PAGE_COORD_FAMILY_V0227;
	else if (sealed_v0228 && !sealed_v0213 && !sealed_v0224 && !sealed_v0227)
		family = NW_VM_PAGE_COORD_FAMILY_V0228;
	NwVmPageCoordRecipe recipe;
	if (!NwVmPageCoordRecipeFor(family, &recipe)) {
		fprintf(stderr,
		        "[NW-VM-PAGE-COORD] REFUSED: no measured page-coordination "
		        "window recipe for the detected NanoKernel family=%s "
		        "(v02.13=%u v02.24=%u v02.27=%u v02.28=%u) -- page-coordination "
		        "seams NOT installed, no [NW-VM-SHADOW] publication will occur, "
		        "guest VM bring-up runs against an UNCOORDINATED NanoKernel: any "
		        "VM-on measurement on this ROM is a NON-MEASUREMENT\n",
		        family_label,
		        sealed_v0213 ? 1u : 0u, sealed_v0224 ? 1u : 0u,
		        sealed_v0227 ? 1u : 0u, sealed_v0228 ? 1u : 0u);
		return;
	}
	const uint32 rom_virt = TrampolineRomVirt();
	const uint32 decoded = recipe.site_decoded_offset;
	const uint32 selector17_decoded = recipe.selector17_decoded_offset;
	/* Bound the highest window we touch (selector17 + its two words) inside
	 * guest RAM before any read; the ordering also keeps the arithmetic free
	 * of wraparound on a short or absent RAM configuration. */
	if (!rom_virt || selector17_decoded > RAMSize ||
	    RAMSize - selector17_decoded < 8u ||
	    rom_virt > RAMSize - selector17_decoded - 8u) {
		fprintf(stderr,
		        "[NW-VM-PAGE-COORD] REFUSED: copied-NK range unavailable "
		        "(detected NanoKernel family=%s rom_virt=%08x selector17=%08x "
		        "RAMSize=%08x) -- page-coordination seams NOT installed, no "
		        "[NW-VM-SHADOW] publication will occur, guest VM bring-up runs "
		        "against an UNCOORDINATED NanoKernel: any VM-on measurement on "
		        "this ROM is a NON-MEASUREMENT\n",
		        family_label, rom_virt, selector17_decoded, (uint32)RAMSize);
		return;
	}
	const uint32 site = rom_virt + decoded;
	const uint32 array_window = rom_virt + recipe.array_decoded_offset;
	const uint32 selector17_site = rom_virt + selector17_decoded;
	for (unsigned i = 0; i < NW_VM_PAGE_COORD_SITE_WORDS; ++i) {
		if (ReadMacInt32(site + i * 4u) != recipe.site_words[i]) {
			fprintf(stderr,
			        "[NW-VM-PAGE-COORD] REFUSED at %08x word%u=%08x expected=%08x "
			        "(family=%s)\n",
			        site, i, ReadMacInt32(site + i * 4u), recipe.site_words[i],
			        recipe.family_name);
			return;
		}
	}
	for (unsigned i = 0; i < NW_VM_PAGE_COORD_ARRAY_WORDS; ++i) {
		if (ReadMacInt32(array_window + i * 4u) != recipe.array_words[i]) {
			fprintf(stderr,
			        "[NW-VM-PAGE-COORD] REFUSED array window %08x "
			        "word%u=%08x expected=%08x (family=%s)\n",
			        array_window, i, ReadMacInt32(array_window + i * 4u),
			        recipe.array_words[i], recipe.family_name);
			return;
		}
	}
	for (unsigned i = 0; i < NW_VM_PAGE_COORD_SELECTOR17_WORDS; ++i) {
		if (ReadMacInt32(selector17_site + i * 4u) != recipe.selector17_words[i]) {
			fprintf(stderr,
			        "[NW-VM-PAGE-COORD] REFUSED selector17 window %08x "
			        "word%u=%08x expected=%08x (family=%s)\n", selector17_site, i,
			        ReadMacInt32(selector17_site + i * 4u),
			        recipe.selector17_words[i], recipe.family_name);
			return;
		}
	}
	const uint32 consumer = site + NW_VM_PAGE_COORD_CONSUMER_DELTA;
	const uint32 lookup_first = site + NW_VM_PAGE_COORD_LOOKUP_FIRST_DELTA;
	const uint32 lookup_second = site + NW_VM_PAGE_COORD_LOOKUP_SECOND_DELTA;
	const uint32 array_index = array_window + NW_VM_PAGE_COORD_ARRAY_INDEX_DELTA;
	const uint32 shadow_publish = site + NW_VM_PAGE_COORD_SHADOW_PUBLISH_DELTA;
	if (needs_coordinate_adapters) {
		WriteMacInt32(consumer,
		        POWERPC_EMUL_OP | (PPC_OP_NW_VM_PAGE_COORD + 3u));
		WriteMacInt32(lookup_first,
		        POWERPC_EMUL_OP | (PPC_OP_NW_VM_LOOKUP_COORD + 3u));
		WriteMacInt32(lookup_second,
		        POWERPC_EMUL_OP | (PPC_OP_NW_VM_LOOKUP_COORD + 3u));
		WriteMacInt32(array_index,
		        POWERPC_EMUL_OP | (PPC_OP_NW_VM_ARRAY_COORD + 3u));
		WriteMacInt32(selector17_site,
		        POWERPC_EMUL_OP | (PPC_OP_NW_VM_SELECTOR17_COORD + 3u));
	}
	WriteMacInt32(shadow_publish,
	        POWERPC_EMUL_OP | (PPC_OP_NW_VM_SHADOW_PUBLISH + 3u));
	FlushCodeCache(consumer, selector17_site + 4u);
	g_ns_vm_page_coord_state = 1;
	fprintf(stderr,
	        "[NW-VM-PAGE-COORD] installed admitted copied-NK seams "
	        "family=%s mode=%s at "
	        "%08x/%08x/%08x/%08x/%08x preimages="
	        "812106ac/54a7a33e/54a7a33e/54a7b2be/40860004 "
	        "selectors=%u/%u/%u/%u (cache invalidated)\n",
	        recipe.family_name,
	        needs_coordinate_adapters ? "relocated-coordinates+shadow" :
	                                    "zero-based-shadow-only",
	        consumer, lookup_first, lookup_second, array_index, selector17_site,
	        (unsigned)PPC_OP_NW_VM_PAGE_COORD,
	        (unsigned)PPC_OP_NW_VM_LOOKUP_COORD,
	        (unsigned)PPC_OP_NW_VM_ARRAY_COORD,
	        (unsigned)PPC_OP_NW_VM_SELECTOR17_COORD);
	if (!needs_coordinate_adapters)
		fprintf(stderr,
		        "[NW-VM-PAGE-COORD] physical-zero RAM: shadow publication "
		        "installed; coordinate consumers remain organic\n");
}

/* FE1F-service-surface Task A (plan rev 3): the 0x700-side vector-stub shim —
 * the sc-shim's sibling, one vector over. The NK's 0x700 handler (0x50314700)
 * opens with the SAME save helper the sc handler family uses (bl 0x50313d40),
 * which consumes exactly the two SPRs the real lowmem vector stub writes:
 *   SPRG1 := caller r1   (consumed at 0x313d4c: [KDP+4] := SPRG1)
 *   SPRG2 := caller LR   (consumed at 0x313d84: r12 := SPRG2; the handler's
 *                         fast rfi exit restores LR from SPRG2 / r1 from SPRG1
 *                         at 0x314ad8..0x314ae8)
 * — verified by static disassembly of the raw==patched dump (md5 7b1378be…)
 * this session. Transcribe ONLY what the handler consumes (the sc-shim rule);
 * everything else it reads (SPRG0=KDP, [KDP-0x14] ctx, [KDP+0x648] table base,
 * exit-pointer array [KDP+0x5f0+4·slot]) is NK-maintained staged state.
 *
 * Called from execute_illegal's newworld trap arm (ppc-execute.cpp) when the
 * program entry is RESOLVED, before the transition is applied. trap_word/srr0
 * are telemetry: the slot id rides the placeholder encoding (twi 31,r31,N =
 * 0x0fff000N — the NK decodes it the same way, xoris r8,r8,0x0fff). Slot 15 is
 * the DR allocator-exhaustion path: rung-2 Task T's parked-stop diagnostics
 * moved HERE as telemetry (plan rev 3 item 1 — the slot is a real trap
 * placeholder, restored; exhaustion now reaches the NK's own slot-15 exit). */
static void ns_wp3_trap_latch_after_slow(uint32 sdr1, uint32 resolved_entry);

extern "C" void SheepExcProgramShim(uint32 caller_r1, uint32 caller_lr,
                                    uint32 trap_word, uint32 srr0,
                                    uint32 resolved_entry)
{
	NS_ASSERT_CPU_THREAD();   /* #2985 residue (3): debug builds only */
	ns_m18_patch_vm_page_coord();
	// Stage 3 apply_exception_entry publishes SPRG1/SPRG2 with SRR and MSR.
	exc_stat_delivered_program++;
	excc_note(EXCC_PROGRAM, trap_word);
	const bool is_slot = (trap_word & 0xffff0000u) == 0x0fff0000u;
	const uint32 slot = trap_word & 0xffffu;
	if (is_slot && slot == 4) {
		if (ns_ext_eoi_audit_enabled())
			g_ext_slot4_audit_count++;
		if (ns_ext_eoi_ring_enabled())
			ns_ext_eoi_chain_event(1, srr0, caller_r1);
	}
	if (is_slot && slot > exc_stat_max_program_slot) exc_stat_max_program_slot = slot;
	if (exc_stat_delivered_program - exc_logbase_delivered_program <= exc_log_window()) {
		char slotbuf[16];
		if (is_slot) snprintf(slotbuf, sizeof slotbuf, "%u", slot);
		else         snprintf(slotbuf, sizeof slotbuf, "n/a");
		// S3 MixedMode recon: r3/r4/r5 are the KCall args. For slot-1
		// (KCallRunAlternateContext) r3 = the native-fragment effective
		// address the NK resolves through its block/segment cache + BAT/SR
		// walk (handler 0x503143a0); a miss -> disposition panic -> SysError.
		// Capturing r3 here closes the one inferred gap in the wall recon
		// (NS_PROBE_PC is decode-cache-blind on the 0x6806xxxx twi site).
		// r0 is the SELECTOR for the slot-8 FE1F native-callout gateway: the
		// NK's 0x700 handler dispatches on the trapped context's saved r0
		// (ctx+0x104), bounds-checked against 0x86 -- NOT on r3. Without it a
		// slot-8 line names the surface but not WHICH service was requested,
		// which is the datum that identifies the callout (M6A "Q-F2").
		// #1252: print resolved_entry (the ExcTransition.pc the caller actually
		// delivered into), NOT g_exc_entry_table.program_entry — same false-zero
		// shape as the sc shim above: under NkSupervisorEnabled() the global is
		// NULLED by the T3/T4 retirement while delivery resolves the vector live
		// from the KDP into a local table, so the retired-global read always
		// printed entry=00000000 regardless of where the PROGRAM trap actually
		// vectored (see #1252/#1250).
		fprintf(stderr, "[EXC] PROGRAM delivered #%llu: srr0=%08x word=%08x slot=%s "
		        "r0=%08x r1=%08x lr=%08x r3=%08x r4=%08x r5=%08x -> entry=%08x\n",
		        (unsigned long long)exc_stat_delivered_program, srr0, trap_word,
		        slotbuf, ppc_cpu->gpr(0), caller_r1, caller_lr,
		        ppc_cpu->gpr(3), ppc_cpu->gpr(4), ppc_cpu->gpr(5),
		        resolved_entry);
	}
	if (is_slot && slot == 15)
		fprintf(stderr, "[EXC] PROGRAM slot-15 (DR allocator EXHAUSTION) #%llu: "
		        "srr0=%08x — pool-sizing tripwire (was Task T's parked stop; "
		        "now delivered to the NK slot-15 exit)\n",
		        (unsigned long long)exc_stat_delivered_program, srr0);

	/* #63 PROOF-OF-ROOT INTERVENTION (NS_M18_ALT_EDP_TABLE, default-OFF, opt-in, NewWorld).
	 * Two-method root (FINDINGS-i63 UPDATE 3+4): the #63 dsChkErr park is a MixedMode native->68k
	 * wild jump to PC=0 in the arena LC040 emulator. The $FE01 opcode handler (arena 0x680ff008 =
	 * static 0x503ff008) is `lwz r5,0x9e0(r31); b 0x5036de10` -> `mtlr r5; lwz r7,0(r1); blr` — i.e.
	 * it CALLS the routine pointer in [EDP+0x9e0]. When the emulator runs in the ALTERNATE MixedMode
	 * context (r31 = alt-EDP = the RunAlternateContext r5 = 0x68fff740), the whole emulator
	 * dispatch-vector table at [EDP+0x700..~+0x9e0] is ALL ZERO (measured: [alt+0x9e0]=0), so the
	 * $FE01 blr calls 0 -> PC=0. The PRIMARY EDP (KernelDataAddr+0x1000 = 0x68fff000) has this table
	 * POPULATED with shared emulator-code pointers (e.g. [+0x9e0]=0x6806de1c, [+0x800..]=0x6806d780…)
	 * valid in BOTH contexts (the emulator code is shared). The RunAlternateContext switch copies the
	 * per-context REGISTER block (+0x00..~+0x7c) but NOT this EDP-relative dispatch-vector table.
	 *   This intervention copies the primary EDP's dispatch-vector table window into the alternate
	 *   context at the slot-1 KCall (publish-before-consume: in place BEFORE the rfi switches the
	 *   emulator into the alternate context that reads it). The window +0x700..+0xa00 is chosen to
	 *   cover the measured vector region (incl. the $FE01 consumer +0x9e0 and the service vectors
	 *   +0x700/+0x714/+0x7fc/+0x800.., +0x964). It is EDP-relative and lands FAR above the alt
	 *   context's own register block (alt+0x700 = 0x68fffe40 >> alt+0x7c), so it does not clobber it.
	 *   VALUES are FAITHFUL (the live primary EDP's own shared dispatch-vector table — not forged).
	 *   SITE is PROVISIONAL (a host-side copy at the switch, NOT the faithful S3 native-alternate-
	 *   context constructor). POKE-LEDGER #20; retire-plan = fold into the S3 constructor (build the
	 *   full +0x200..+0xa00 context there). alt-base = r5 (derived, not hardcoded); skip if r5 is not
	 *   a sane forge-EDP base or equals the primary EDP (no-op). */
	if (is_slot && slot == 1) {
		static int alt_edp_table = -1;
		if (alt_edp_table < 0)
			alt_edp_table = (MachineEnvFlag("NS_M18_ALT_EDP_TABLE")
			                 && MachineProfileIsNewWorld()) ? 1 : 0;
		if (alt_edp_table) {
			const uint32 primary_edp = (uint32)KernelDataAddr + 0x1000;   // 0x68fff000
			const uint32 alt_base    = ppc_cpu->gpr(5);                   // 0x68fff740 (the RAC r5)
			/* sane alt-base: a forge-EDP-region pointer distinct from the primary EDP. */
			const bool sane = (alt_base >= primary_edp + 0x40)
			               && (alt_base <  primary_edp + 0x1000)
			               && (alt_base != primary_edp);
			static int copies = 0;
			if (sane) {
				/* Copy the dispatch-vector window +0x700..+0xa00, but ONLY where the
				 * destination (alt_base+off) lands PAST the primary EDP page
				 * (>= primary_edp+0x1000) — the alt context's table physically overlaps
				 * the primary EDP's own +0xe40..+0xfff for the low offsets (alt_base is only
				 * 0x740 above primary_edp), and clobbering the live primary EDP there would
				 * corrupt the primary context. The $FE01 consumer +0x9e0 (alt 0x69000120) is
				 * safely past the boundary, so this still provisions the failing cell. Skipped
				 * low offsets are reported so the proof's coverage is honest. */
				uint32 skipped = 0, copied = 0;
				for (uint32 off = 0x700; off < 0xa00; off += 4) {
					if (alt_base + off < primary_edp + 0x1000) { skipped++; continue; }
					WriteMacInt32(alt_base + off, ReadMacInt32(primary_edp + off));
					copied++;
				}
				if ((copies++ & (copies - 1)) == 0)   // log 1,2,4,8,…
					fprintf(stderr, "[ALT-EDP-TABLE] slot-1 KCall #%d: primary EDP %08x -> alt-base "
					        "%08x: copied %u longs (off>=%lx), skipped %u (overlap primary EDP) "
					        "([+0x9e0] src=%08x dst now=%08x)\n",
					        copies, primary_edp, alt_base, copied,
					        (unsigned long)(primary_edp + 0x1000 - alt_base), skipped,
					        ReadMacInt32(primary_edp + 0x9e0),
					        ReadMacInt32(alt_base + 0x9e0));
			} else if ((copies++ & (copies - 1)) == 0) {
				fprintf(stderr, "[ALT-EDP-TABLE] slot-1 KCall: alt-base r5=%08x NOT a sane "
				        "forge-EDP base (primary=%08x) — skipped\n", alt_base, primary_edp);
			}
		}
		/* #63 S3 Q3: a slot-1-KCall SP-bias mechanism-proof (NS_M18_SP_SEPARATION) was ATTEMPTED
		 * and ABANDONED here (FINDINGS-i63 UPDATE 12, POKE-LEDGER #21): the KCall is the WRONG site
		 * ([alt-EDP+0x3c]=0x10066722 there, a $FE01 transient, not the SP pointer the restore at
		 * 0x500ef25c uses), and runtime reads in this hot KCall path DERAIL the race-sensitive boot
		 * (program_max 8 -> 0). The faithful path is read-only RE of the NK SP-source at the restore,
		 * not a live poke. Reverted to keep the path byte-identical. */
	}

	/* S3 MixedMode INTERVENTION SPIKE (NS_M18_LIVE_EDP_LAUNCH, default-OFF, opt-in).
	 * The post-CHECKLOAD wall: KCall#1 = KCallRunAlternateContext resolves r3 (here a
	 * FORGE-EDP pointer 0x68fff4xx) as an effective address through the live NK BAT/SR/PT
	 * walk (handler 0x503143a0); the forge EDP (0x68fff000 = KernelDataAddr+0x1000) is
	 * outside the live NK's mapped space -> resolve miss -> disposition panic -> SysError
	 * (UPDATE 8/9). The faithful root is the forge/live EmulatorData address split (M1).
	 * This spike TESTS direction A by intervention (truth-protocol: measure, don't infer):
	 * just-in-time at the slot-1 KCall, copy the forge EDP descriptor window into the
	 * live NK-mapped EDP (live_kdp+0x1000) and rewrite the forge-EDP-relative KCall args
	 * (r3/r5) to the live EDP, so the NK resolves a LIVE-mapped address. Falsifier: the
	 * 0x10024df8/0x10026702 spin clears + r24 advances. A NULL result (still spins) means
	 * the live EDP isn't NK-translatable / content matters -> scope grows. Diagnostic,
	 * reversible, gated; NOT the faithful fix (which builds EDP live, not copies it). */
	if (is_slot && slot == 1) {
		static int live_edp_spike = -1;
		if (live_edp_spike < 0)
			live_edp_spike = MachineEnvFlag("NS_M18_LIVE_EDP_LAUNCH") ? 1 : 0;
		if (live_edp_spike) {
			const uint32 forge_kdp = (uint32)KernelDataAddr;            // 0x68ffe000
			const uint32 live_kdp  = ns_nk_live_kdp_base(ppc_cpu->sdr1_reg());
			if (live_kdp != 0 && live_kdp != forge_kdp) {
				const uint32 forge_edp = forge_kdp + 0x1000;           // 0x68fff000
				const uint32 live_edp  = live_kdp  + 0x1000;           // NK-mapped EDP
				// Copy the descriptor/reg-block window (+0x200..+0x800: covers r3=+0x400,
				// r5=+0x740). Skip the CB region (+0x100..+0x200 = the in-flight NK save base).
				for (uint32 off = 0x200; off < 0x800; off += 4)
					WriteMacInt32(live_edp + off, ReadMacInt32(forge_edp + off));
				uint32 r3 = ppc_cpu->gpr(3), r5 = ppc_cpu->gpr(5);
				uint32 nr3 = r3, nr5 = r5;
				if (r3 >= forge_edp && r3 < forge_edp + 0x1000) nr3 = live_edp + (r3 - forge_edp);
				if (r5 >= forge_edp && r5 < forge_edp + 0x1000) nr5 = live_edp + (r5 - forge_edp);
				ppc_cpu->gpr(3) = nr3;
				ppc_cpu->gpr(5) = nr5;
				fprintf(stderr, "[LIVE-EDP-SPIKE] slot-1 KCall: forge_edp=%08x live_edp=%08x  "
				        "r3 %08x->%08x  r5 %08x->%08x (copied +0x200..+0x800)\n",
				        forge_edp, live_edp, r3, nr3, r5, nr5);
			}
		}
	}

	/* S3 M1 INTERVENTION TEST (NS_M18_DBAT_INJECT, default-OFF, opt-in). Falsifiable test
	 * of the M1 root: KCall#1 (RunAlternateContext) fails because r3=0x68fff400 (the native
	 * CB, in the EmulatorData aperture) is NOT covered by the guest NK's live [KDP+0x320]
	 * DBATs (slot 0=ROM, slot 1=0x68000000+1MB; the aperture at 0x68ffxxxx is unmapped =
	 * the M1 forge-vs-live coverage gap; oracle proved a real boot maps 0x68ffe000->live KDP).
	 * Inject the EDP-aperture DBAT into the FREE software-table slot 2 ([KDP+0x330/334]) AT the
	 * slot-1 KCall delivery -- the NK installer 0x50315340 writes all 4 slots, so an early
	 * NS_SEED_MEM is OVERWRITTEN (verified: the seed didn't persist); the shim fires AFTER the
	 * installer. The walk 0x503154b8 scans all 4 slots, so slot 2 is consulted. Falsifier
	 * (ground truth, NOT r24 alone): the switch 0x50312b0c fires instead of SysError 0x503272e0;
	 * cache [KDP+0x340] registers 0x68fff400; [KDP-0x14]->0x68fff400. Predicted: resolve+switch,
	 * then a NEW wall (empty CB -> bad resume PC) = a measurement WIN (isolates the mapping
	 * layer). DIAGNOSTIC ONLY -- the faithful fix is making the NK installer map the KernelData
	 * aperture (Part B), not this poke. nk-re spec 2026-06-20. */
	/* S3 arm-C ConfigInfo fix (NS_M18_CFGINFO_MIRROR, default-OFF) — GATED INTERIM (Option A), POKE.
	 * The native 'pwpc' CFM-env check (ROM PPC 0x500cef8c via arm C 0x5000f6f0 of boot-validation
	 * 0x5000f2b0) reads the EmulatorData ConfigInfo at the HARDCODED forge KDP base 0x68ffe000:
	 * lhz r5,[KDP+0xfe4]; cmpwi r5,0x1ff; bgt ok; else li r3,-0x7272 (=0x8d8e) -> _SysError #$4e2b. The NK
	 * BUILDS this ConfigInfo only at the LIVE KDP 0x1fdfe000 (watchpoint: NK 0x500109bc writes
	 * [live+0xfe4]=0x02270160), with FORGE-relative record pointers but the RECORDS at the live KDP; the
	 * forge KDP is never built -> gate reads 0 -> 0x8d8e. This copies the live header (+0xfd8..; NOT +0xfd0
	 * = the 68k 'Hnfo' slot our seeder owns) to the forge KDP and rebases its forge-relative pointers.
	 *
	 * ★ CORRECTION (2026-06-22, VERIFIED 2-method — supersedes the prior "REFUTED 3 ways / fix must be
	 * 'pwpc'-CONTEXT MMU-level" comment): there is NO MMU on the 'pwpc' read path. The lhz @0x500cf030
	 * compiles to a FLAT [RMEMBASE,EA] load (ppc-jit.cpp:2555) with RMEMBASE = NATMEM for any non-arena
	 * block (emit_load_mem_base, ppc-jit.cpp:899) — a flat NATMEM+0x68ffe000 add, no SDR1/BAT/PTE. So an
	 * "MMCB_MAP-style EA->PA mapping" is IMPOSSIBLE for this consumer (MMCB_MAP works only because ITS
	 * consumer is the NK's software-BAT walk). The earlier "different per-context PA" conclusion was
	 * CONFOUNDED by the then-unfixed [0x478] CFM low-mem wall: with that wall masking a passing gate, the
	 * boot still hit 4e2b downstream and looked like "the mirror doesn't work." A/B once [0x478] is fixed
	 * (NS_M18_LOWMEM_COHERENT): coherent WITHOUT mirror -> 4e2b (FAIL); coherent WITH mirror -> 0x5000026a
	 * GREEN. ⇒ this mirror is NECESSARY + SUFFICIENT. It remains a POKE (rewrites the NK's forge-relative
	 * ptrs); the FAITHFUL retire-plan is KDP UNIFICATION (Option B host-VA alias / C producer-side), an
	 * M1-family effort. Task-0: docs/archive/2026-07/superpowers/plans/2026-06-22-s3-cfginfo-mmu-task0.md (supersedes the
	 * MMU framing in 2026-06-21-s3-configinfo-fix-task0.md §8-12). POKE-LEDGER #7. */
	{
		// DEFAULT-ON for NewWorld (2026-06-22, I): the mirror is the verified necessary+sufficient
		// interim that clears the arm-C ConfigInfo wall (POKE-LEDGER #7; faithful retire = KDP
		// unification, still owed). Promoted from opt-in to default so the cleared frontier is the
		// default HEAVY state. NewWorld-gated (paravirtual unaffected). Opt-OUT NS_M18_NO_CFGINFO_MIRROR.
		static int cfginfo_mirror = -1;
		if (cfginfo_mirror < 0)
			cfginfo_mirror = MachineFrontierGate("NS_M18_CFGINFO_MIRROR") ? 1 : 0;  // NewWorld default; NS_M18_CFGINFO_MIRROR=0 opts out
		if (cfginfo_mirror) {
			const uint32 live_kdp  = ns_nk_live_kdp_base(ppc_cpu->sdr1_reg());
			const uint32 forge_kdp = (uint32)KernelDataAddr;
			/* Only arm the [0x68ff2000,0x68ff4000) alias when Coherent VM-on was
			 * finalized AND XLATE actually armed (if XLATE refused at runtime, e.g.
			 * unauthorized ROM v02.13/v02.21/v02.24-without-auth, JIT reads NATMEM
			 * flat and cannot translate the alias window). */
			const bool coherent_vmon_kdp_alias =
				ns_coherent_vmon_active && ns_xlate_armed != 0;
			if (coherent_vmon_kdp_alias && live_kdp != 0 && live_kdp != forge_kdp &&
			    live_kdp >= RAMBase + 0x1000u &&
			    (uint64_t)live_kdp + 0x1000u <= (uint64_t)RAMBase + (uint64_t)RAMSize &&
			    ns_kdp_inforec_alias_live_kdp != live_kdp) {
				ns_kdp_inforec_alias_live_kdp = live_kdp;
				ns_xlate_edp_route_changed();
				fprintf(stderr, "[KDP-INFOREC-ALIAS] armed live_kdp=%08x window=[%08x,%08x) -> [%08x,%08x) (#2871)\n",
				        live_kdp,
				        (uint32)NS_KDP_INFOREC_ALIAS_BASE,
				        (uint32)(NS_KDP_INFOREC_ALIAS_BASE + NS_KDP_INFOREC_ALIAS_SIZE),
				        live_kdp - 0x1000u, live_kdp + 0x1000u);
			}
			const bool use_kdp_alias = coherent_vmon_kdp_alias &&
				ns_kdp_inforec_alias_live_kdp == live_kdp;
			if (live_kdp != 0 && live_kdp != forge_kdp && ReadMacInt32(live_kdp + 0xfe4) != 0
			    && ReadMacInt32(forge_kdp + 0xfe4) != ReadMacInt32(live_kdp + 0xfe4)) {
				/* Mirror the 'pwpc' ConfigInfo header (+0xfd8..+0xff8). DO NOT touch +0xfd0/+0xfd4 —
				 * that is the 68k-side 'Hnfo' ptr slot our seeder owns (glue:4043).
				 * ★ REBASE pointer fields forge->live: MEASURED (watchpoint) — the NK builds the header
				 * with FORGE-relative record pointers (e.g. [+0xfe0]=0x68ffedc0) but builds the RECORDS at
				 * the LIVE KDP (0x1fdfedc0; [rec+0x100]=1 @ live). Under Coherent VM-on (#2871), rebasing
				 * into physical 0x0fdfxxxx collides with the 1 GiB VM logical space; rebase into the
				 * dedicated [0x68ff2000,0x68ff4000) live-KDP alias window instead. */
				for (uint32 off = 0xfd8; off <= 0xff8; off += 4) {
					uint32 v = ReadMacInt32(live_kdp + off);
					v = ns_kdp_inforec_rebase_ptr(off, v, live_kdp, forge_kdp, use_kdp_alias);
					WriteMacInt32(forge_kdp + off, v);
				}

				/* S3 Stage-a (#68): faithfully reproduce NKBuiltinInit's processor-info init.
				 * The MixedMode save-record pool [EDP+0xE0..0xEC] (0x68fff0e0) is never provisioned
				 * because the 68k ROM pool-producer 0x50001180 skips its write: _Gestalt('ppcf') &
				 * gestaltPowerPCHasVectorInstructions (bit number 4, mask 0x10) is CLEAR. Root (MEASURED + two-method +
				 * reference-grounded): the 'ppcf' value derives from NKProcessorInfo.ProcessorVersionReg
				 * (the PVR) at KDP+0xf20 (elliotnunn/powermac-rom InfoRecords.a:347-352); on HEAVY that
				 * field is 0 because NKBuiltinInit.s:802-803 (`mfpvr; stw ProcessorVersionReg`) never ran
				 * on the continuation cold-init path. The 68k classifier 0x50049c0c reads word[0] (the
				 * HIGH 16 bits of the PVR via `move.w (a3)`), so PVR=0x000c0000 -> version byte 0x0c ->
				 * [block+0x1d]=0x0c -> 'ppcf'=0x3b -> bit 0x10 SET -> producer falls through -> pool
				 * self-provisions. FAITHFUL (the NK's own `mfpvr` value into the NK-defined field), NOT a
				 * poke of 'ppcf'/[block+0x1d]/[EDP+0xE0]. Deeper retire = make NKBuiltinInit's processor-
				 * info init actually run on cold-init (M1-family). Write BOTH the live record (where the
				 * rebased NKProcessorInfoPtr [+0xfd8] points: live_kdp+0xf20) AND the forge record
				 * (forge_kdp+0xf20) — a hedge in case this seam runs before the ptr rebase is consulted
				 * (red-team Point 3). TIMING: the 'ppcf' table byte is cached ONCE at the 0x50000220
				 * Gestalt registration; this write must precede it — falsifiable post-fix via
				 * [0x100437cd]==0x0c (acceptance sub-check). POKE-LEDGER: FAITHFUL.
				 *
				 * >>> #26 RETIRED — DEFAULT FLIPPED ON->OFF 2026-07-12 (redundant; re-A/B on the DEFAULT
				 * path). <<< The premise ("WE must supply the PVR because NKBuiltinInit's `mfpvr; stw`
				 * never ran on cold-init") went STALE, the same way #80's did after the vperm fix. A re-A/B
				 * on the DEFAULT 8-gate HEAVY path (#36/NS_M18_NRLIB_PEF_FINALIZE OFF — the prior
				 * "load-bearing" A/B was measured on the #36-ON path) MEASURED with NS_M18_NO_PVR_INFO=1
				 * (this write suppressed):
				 *   - live NKProcessorInfo.ProcessorVersionReg [0x1fdfef20] = 0x000c0000 in BOTH arms —
				 *     and ALREADY 0x000c0000 at the @twi trap, BEFORE this seam fires. A faithful producer
				 *     (the parcels/CPU-detect path — `[ROMPATCH] parcels: per-CPU-data injection SKIPPED
				 *     (ROM self-handles faked PVR=000c0000)`, CPU-detect @0x310a1c) sets the LIVE field
				 *     independently of #26; the `!= PVR` guard means #26 never even writes live (already
				 *     equal), only the vestigial forge copy.
				 *   - MixedMode save-record pool [0x68fff0e0] = 0x10044000 STILL self-provisions with #26
				 *     OFF (identical to ON) — so the 'ppcf' data-streams guard passes WITHOUT #26.
				 *   - boot byte-identical: program_max=8, dr68k=1, DR block 0x6806e8c0, dec_expiries within
				 *     run-noise (4111 vs 4139), same terminal wall. The ONLY cell #26 changes is the
				 *     THROWAWAY forge copy [0x68ffef20] (0x000c0000 ON vs 0 OFF), which the 'pwpc' consumer
				 *     never reads (it rebases forge->live). #80-crack decider: removing #26 = NO-OP.
				 * => REDUNDANT. Default-OFF is faithful (removes a write the ROM already performs). Opt back
				 * in with NS_M18_PVR_INFO=1 (still HEAVY/NewWorld-scoped via this mirror block) for A/B /
				 * regression only. Legacy NS_M18_NO_PVR_INFO is now moot (default is already off). Deep
				 * dive: docs/archive/2026-07/planning/newsheep/2026-07-12-26-pvr-reab.md. #26/#201. */
				static int pvr_info = -1;
				if (pvr_info < 0) {
					pvr_info = MachineEnvFlag("NS_M18_PVR_INFO") ? 1 : 0;  // #26 default-OFF (redundant); opt-IN
					if (pvr_info) {
						// LOUD opt-in warning (mirrors #80/#254): re-enabling #26 re-adds a now-REDUNDANT
						// PVR write. The faithful parcels/CPU-detect path already supplies PVR=000c0000 to
						// the live NKProcessorInfo field and the MixedMode pool self-provisions without it;
						// this seam only re-writes the vestigial forge copy. Retained solely as an A/B /
						// regression escape hatch. See docs/archive/2026-07/planning/newsheep/2026-07-12-26-pvr-reab.md.
						fprintf(stderr,
						        "\n"
						        "================================================================================\n"
						        "  WARNING: NS_M18_PVR_INFO=1 (#26) is ENABLED. This PVR seed was flipped\n"
						        "  default-OFF 2026-07-12 as REDUNDANT: the parcels/CPU-detect path already\n"
						        "  supplies PVR=000c0000 to the live NKProcessorInfo field and the MixedMode\n"
						        "  pool [0x68fff0e0] self-provisions without it (re-A/B: boot byte-identical).\n"
						        "  Kept only as an A/B / regression escape hatch; it re-writes the throwaway\n"
						        "  forge copy and does NOT help the boot. Why removed: 2026-07-12-26-pvr-reab.md.\n"
						        "================================================================================\n\n");
					}
				}
				if (pvr_info && PVR != 0) {
					bool wrote = false;
					if (ReadMacInt32(live_kdp + 0xf20) != PVR)  { WriteMacInt32(live_kdp + 0xf20, PVR);  wrote = true; }
					if (ReadMacInt32(forge_kdp + 0xf20) != PVR) { WriteMacInt32(forge_kdp + 0xf20, PVR); wrote = true; }
					static bool pvr_logged = false;
					if (wrote && !pvr_logged) { pvr_logged = true;
						fprintf(stderr, "[PVR-INFO] NKProcessorInfo.ProcessorVersionReg <- PVR=%08x "
						        "(live %08x + forge %08x; reproduces NKBuiltinInit mfpvr; for 'ppcf' data-streams)\n",
						        PVR, live_kdp + 0xf20, forge_kdp + 0xf20); }
				}

				/* S3 #68 NK-init batch (C1+C3 + C2 — faithful static values, default-ON, opt-out NS_M18_NO_INFORECS).
				 *
				 * C1+C3: Reproduce NKBuiltinInit.s:806-812 + OverrideProcessorInfo (NKProcInfoTbl.s:51-57):
				 * After writing the PVR the NK falls into OverrideProcessorInfo, which copies the static
				 * ProcessorInfoTable row matching the PVR-high byte into KDP.ProcessorInfo.Ovr
				 * (NKPublic.a NKProcessorInfo.Ovr..OvrEnd = kdp+0xf30..+0xf53, 0x24 bytes).
				 * This never ran on HEAVY (NKBuiltinInit cold-init was bypassed).
				 * Values from NKProcInfoTbl.s line 46 (PnfoTblEnt 4, 32, 32, 32, 32, 0, 32, 32, 32, 32, 32, 8, 8, 128, 2)
				 * for 000c = 7400 (G4). The macro expands as: dc.l a*1024, b*1024, c*1024; dc.w d..o.
				 * Written to BOTH live and forge (like the PVR fix above). FAITHFUL. POKE-LEDGER: FAITHFUL.
				 *
				 * C2: The existing [CFGINFO-MIRROR] loop covers +0xfd8..+0xff8 but omits:
				 *   +0xfc0 InfoRecordPtr (self-ptr, forge-region → rebase),
				 *   +0xfc8 NKProcessorStatePtr (PSA ptr, forge-region → rebase),
				 *   +0xfcc NKProcessorStateVer/Len (const → copy),
				 *   +0xfd4 NKHWInfoVer/Len (const → copy; seeder owns +0xfd0 NKHWInfoPtr, not us),
				 *   +0xffc NKProcessorInfoVer2/Len2 (const → copy, loop end+4).
				 * Same rebase rule: forge-KDP-region ptr (0x68ff0000..0x69000000) → += rebase; else copy.
				 * References: NKPublic.a InfoRecord struct + NKBuiltinInit.s:606-712. FAITHFUL. */
				static int inforecs = -1;
				if (inforecs < 0)
					inforecs = MachineEnvFlag("NS_M18_NO_INFORECS") ? 0 : 1;  // default-ON; opt-out NS_M18_NO_INFORECS=1
				/* #27 RETIRE-CANDIDATE WITH CAVEATS (2026-07-12) — NOT a clean #26/#80-style retire.
				 * Latent at Milestone 3 (removing it is byte-identical, same stale-premise shape), BUT
				 * unlike #26 (a vestigial forge copy) #27 writes the 7400 OverrideProcessorInfo Ovr block =
				 * real cache/TLB/coherency GEOMETRY that LATER stages plausibly consume (Gestalt, cache
				 * flush alignment, VM setup, DMA coherency at rung-4+), and it may have NO alternative
				 * source on HEAVY (NKBuiltinInit cold-init bypassed). So retiring it on "byte-identical now"
				 * could zero the geometry and cause a subtle LATER coherency bug (opposite of #80). Before
				 * retiring, do the alternative-source + later-stage A/B in
				 * docs/archive/2026-07/planning/newsheep/2026-07-12-27-inforecs-knockon.md — do NOT copy the #26 recipe. */
				if (MachineEnvFlag("NS_M18_NO_INFORECS")) {
					static bool s_ir_warned = false;
					if (!s_ir_warned) { s_ir_warned = true;
						fprintf(stderr,
						        "[#27 WARNING] NS_M18_NO_INFORECS=1 suppresses the 7400 OverrideProcessorInfo\n"
						        "  cache/TLB/coherency geometry. This is PROSPECTIVE/UNVALIDATED: #27 is a\n"
						        "  retire-candidate but its data may be load-bearing for LATER stages (Gestalt/\n"
						        "  cache/VM/DMA) with no alternative HEAVY source. See 2026-07-12-27-inforecs-knockon.md.\n");
					}
				}
				if (inforecs) {
					bool ir_wrote = false;

					/* C1+C3: NKProcessorInfo Ovr block (NKProcInfoTbl.s:46, 000c = 7400) */
					/* 3 dc.l: PageSize, DataCacheTotalSize, InstCacheTotalSize (each arg * 1024) */
					static const uint32 ovr_longs[3] = {
						4U  * 1024U,   /* 0xf30 PageSize */
						32U * 1024U,   /* 0xf34 DataCacheTotalSize = 0x8000 */
						32U * 1024U,   /* 0xf38 InstCacheTotalSize = 0x8000 */
					};
					/* 12 dc.w: CoherencyBlockSize..TransCacheAssociativity */
					static const uint16_t ovr_words[12] = {
						32,    /* 0xf3c CoherencyBlockSize */
						32,    /* 0xf3e ReservationGranuleSize */
						0,     /* 0xf40 CombinedCaches (split = 0) */
						32,    /* 0xf42 InstCacheLineSize */
						32,    /* 0xf44 DataCacheLineSize */
						32,    /* 0xf46 DataCacheBlockSizeTouch */
						32,    /* 0xf48 InstCacheBlockSize */
						32,    /* 0xf4a DataCacheBlockSize */
						8,     /* 0xf4c InstCacheAssociativity */
						8,     /* 0xf4e DataCacheAssociativity */
						128,   /* 0xf50 TransCacheTotalSize */
						2,     /* 0xf52 TransCacheAssociativity */
					};
					for (int oi = 0; oi < 3; oi++) {
						const uint32 off = 0xf30 + (uint32)(oi * 4);
						if (ReadMacInt32(live_kdp + off) != ovr_longs[oi]) {
							WriteMacInt32(live_kdp  + off, ovr_longs[oi]);
							ir_wrote = true;
						}
						WriteMacInt32(forge_kdp + off, ovr_longs[oi]);
					}
					for (int wi = 0; wi < 12; wi++) {
						const uint32 off = 0xf3c + (uint32)(wi * 2);
						if (ReadMacInt16(live_kdp + off) != ovr_words[wi]) {
							WriteMacInt16(live_kdp  + off, ovr_words[wi]);
							ir_wrote = true;
						}
						WriteMacInt16(forge_kdp + off, ovr_words[wi]);
					}

					/* C2: InfoRecord gap-fill (NKPublic.a InfoRecord; NKBuiltinInit.s:606-712)
					 * Read live, rebase forge-region ptrs, write forge. */
					static const uint32 c2_offsets[] = { 0xfc0u, 0xfc8u, 0xfccu, 0xfd4u, 0xffcu };
					for (int ci = 0; ci < 5; ci++) {
						const uint32 off = c2_offsets[ci];
						uint32 v = ReadMacInt32(live_kdp + off);
						v = ns_kdp_inforec_rebase_ptr(off, v, live_kdp, forge_kdp, use_kdp_alias);
						if (ReadMacInt32(forge_kdp + off) != v) {
							WriteMacInt32(forge_kdp + off, v);
							ir_wrote = true;
						}
					}

					static bool ir_logged = false;
					if (ir_wrote && !ir_logged) { ir_logged = true;
						fprintf(stderr, "[INFORECS] NKProcessorInfo.Ovr[kdp+0xf30..+0xf53]=7400-row "
						        "(live+forge) + InfoRecord gaps[+0xfc0/+0xfc8/+0xfcc/+0xfd4/+0xffc]->forge "
						        "(NKProcInfoTbl.s:46 + NKPublic.a InfoRecord; #68 C1+C2+C3)\n"); }
				}

				/* Tried ALSO propagating into NATMEM_EMU via ns_m18_natmem_emu_topup(forge page) —
				 * STILL invisible to the 'pwpc' JIT read (arm C still 0x8d8e). So the 'pwpc' arena-JIT
				 * read of 0x68ffe000 is NOT reached by NATMEM, NATMEM_EMU-topup, OR the paged path; its
				 * backing must be resolved by the arena PPC-JIT's own addressing (next investigation). */
				static bool cfg_logged = false;
				if (!cfg_logged) { cfg_logged = true;
					fprintf(stderr, "[CFGINFO-MIRROR] live KDP %08x ConfigInfo[+0xfd8..+0xff8] -> forge KDP "
					        "%08x ([+0xfe4]=%08x) at r24(68k PC)=%08x\n", live_kdp, forge_kdp,
					        ReadMacInt32(live_kdp + 0xfe4), ppc_cpu->gpr(24)); }
			}
			if (__builtin_expect(ns_wp3_trap_latch(), false) &&
			    live_kdp != 0 && live_kdp != forge_kdp &&
			    ReadMacInt32(live_kdp + 0xfe4) != 0 &&
			    ReadMacInt32(forge_kdp + 0xfe4) == ReadMacInt32(live_kdp + 0xfe4)) {
				ns_wp3_trap_latch_mark(ns_wp3_trap_latch_state(), ppc_cpu->sdr1_reg(),
				                       NS_TRAP_LATCH_CFGINFO);
			}
		} else if (__builtin_expect(ns_wp3_trap_latch(), false)) {
			ns_wp3_trap_latch_mark(ns_wp3_trap_latch_state(), ppc_cpu->sdr1_reg(),
			                       NS_TRAP_LATCH_CFGINFO);
		}
	}

	if (is_slot && slot == 1) {
		static int dbat_inject = -1;
		if (dbat_inject < 0) dbat_inject = MachineEnvFlag("NS_M18_DBAT_INJECT") ? 1 : 0;
		if (dbat_inject) {
			const uint32 live_kdp = ns_nk_live_kdp_base(ppc_cpu->sdr1_reg());
			if (live_kdp != 0 && live_kdp != (uint32)KernelDataAddr) {
				/* M1 falsifiable intervention (corrected 2026-06-20): map the EmulatorData
				 * aperture 0x68ffxxxx IDENTITY into free DBAT slot 2 so RunAlternateContext's
				 * early walk (0x50314428→0x503154b8) resolves r3=0x68fff400 → cr0≠EQ → the
				 * dispose beq (0x50314430) is NOT taken → switch. 1MB block 0x68f00000..0x69000000
				 * covers KDP(0x68ffe000)+MMCB(0x68fff400); BRPN==BEPI (identity, the post-walk PA
				 * contract). Mirrors the live slot-1 encoding (0x..001f BL=1MB Vs|Vp). The earlier
				 * non-identity 0x68fe0003/0x00fe0043 missed (wrong size + non-identity PA). */
				WriteMacInt32(live_kdp + 0x330, 0x68f0001f);   // BATU slot 2: BEPI=0x68f00000 BL=1MB Vs|Vp
				WriteMacInt32(live_kdp + 0x334, 0x68f00043);   // BATL slot 2: BRPN=0x68f00000 IDENTITY WIMG/PP=0x43
				fprintf(stderr, "[DBAT-INJECT] slot-1 KCall: live[KDP+0x330]=0x68f0001f "
				        "[KDP+0x334]=0x68f00043 (EDP aperture 0x68f00000+1MB identity; walk should resolve r3=%08x)\n",
				        ppc_cpu->gpr(3));
			}
		}
	}

	/* M1 MACHINE-LAYER INSTALL (NS_M18_MMCB_MAP, default-ON on NewWorld; PR #20, made FAITHFUL by PR #21 red-team).
	 * Fix for the MixedMode/RunAlternateContext wall (root M1, proven by NS_M18_DBAT_INJECT): make the
	 * EmulatorData/MMCB aperture (r3 = 0x68fff400) resolvable by the live NK so KCall#1 resolves +
	 * SWITCHES instead of disposing → SysError.
	 *   (C) [KDP+0x320] DBAT slot 2 (slot base 0x320 + 2*8 = OFFSET 0x330) — identity, covers the
	 *       aperture. Genuine MACHINE/MMU STATE the NK's own real-mode walk reads; installing it lets
	 *       the NK RESOLVE the aperture ITSELF (and populate its own MRU cache). FAITHFUL.
	 * The faithful DBAT (C) ALONE clears the wall: VERIFIED 2026-06-21 (NS_M18_MMCB_DBAT_ONLY A/B) —
	 * DBAT-only advances 0x5000f2da → 0x5000ff80, IDENTICAL to the old forge+DBAT. So the earlier
	 * [KDP+0x340] MRU-cache PRE-SEED (which short-circuited the NK's own resolve = a FORGE of an NK
	 * output) was REMOVED — the merged arena poll-skip (PR #21) cured the JIT race that had "needed" it.
	 * The diagnostic forge branch is retired too; its evidence remains in the poke ledger. Falsifier:
	 * under DEFAULT JIT the switch 0x50312b0c fires instead of SysError 0x503272e0; positive control =
	 * gate OFF disposes. */
	if (is_slot && slot == 1) {
		static int mmcb_map = -1;
		if (mmcb_map < 0) mmcb_map = MachineFrontierGate("NS_M18_MMCB_MAP") ? 1 : 0;
		if (mmcb_map) {
			const uint32 live_kdp = ns_nk_live_kdp_base(ppc_cpu->sdr1_reg());
			if (live_kdp != 0 && live_kdp != (uint32)KernelDataAddr) {
				const uint32 mmcb_ea = ppc_cpu->gpr(3) & 0xFFFFFFC0u;   // logical MMCB EA, masked to 64B
				WriteMacInt32(live_kdp + 0x330, 0x68f0001f);           // (C) FAITHFUL: DBAT slot2 BATU (identity)
				/* S3 FAITHFUL aperture-DBAT BATL (2026-06-21). The NK walk (0x503154b8) returns
				 * r31 = BATL | (EA&offset); RunAlternateContext (0x50314470) DISPOSES if r31&0x3
				 * (= the aperture DBAT's PP field) == 0b11. The aperture is the EmulatorData context
				 * block the handler WRITES -> needs RW -> PP=0b10 (0x68f00042). 0b11 is rejected;
				 * 0b01/0b00 aren't RW. The prior 0x68f00043 (PP=0b11) was copied from slot-1, NOT
				 * measured. The NK's own installer (0x50315340) does NOT map this aperture (the M1 gap,
				 * disasm-confirmed), so we inject it with the NK-required PP. Confirmed by intervention:
				 * dispose clears, success path runs, boot advances dec_expiries 1->3436. Override knob
				 * NS_M18_BATL_OVERRIDE (default-OFF) kept for A/B audit. */
					/* Configuration is immutable and this slot fires ~300k times/boot. */
					static const char *s_batl_override = getenv("NS_M18_BATL_OVERRIDE");
					static const uint32 s_batl = s_batl_override
						? (uint32)strtoul(s_batl_override, 0, 16) : 0x68f00042;
					WriteMacInt32(live_kdp + 0x334, s_batl);  // (C) DBAT slot2 BATL PP=0b10 RW
				if (__builtin_expect(ns_wp3_trap_latch(), false))
					ns_wp3_trap_latch_mark(ns_wp3_trap_latch_state(), ppc_cpu->sdr1_reg(),
					                       NS_TRAP_LATCH_MMCB_DBAT);
				/* Flood guard (diagnostics hygiene, #324 side quest): this fires on every
				 * slot-1 KCall -- measured ~300k/boot. Same first-10 + every-100,000th
				 * policy as the [HEAVY-68K] re-seed guard above; message text unchanged. */
				static uint64_t s_mmcb_map_count = 0;
				++s_mmcb_map_count;
				if (s_mmcb_map_count <= 10 || (s_mmcb_map_count % 100000) == 0) {
					fprintf(stderr, "[MMCB-MAP] slot-1 KCall: faithful DBAT slot2 identity @[KDP+0x330] "
					        "(aperture mapped; ea=%08x)", mmcb_ea);
					if (s_mmcb_map_count > 10)
						fprintf(stderr, " [suppressed, total=%llu]", (unsigned long long)s_mmcb_map_count);
					fprintf(stderr, "\n");
				}
			}
		}

	}

	if (__builtin_expect(ns_wp3_trap_latch() && NkSupervisorEnabled(), false))
		ns_wp3_trap_latch_after_slow(ppc_cpu->sdr1_reg(), resolved_entry);
}

/* #3116/#3220 WP3 (NS_WP3=trap-latch, default OFF): evaluate completion of every
 * boot-era trap-leg publication piece for the active SDR1 and seal the fast arm
 * once all 12 bits are satisfied and no diagnostic/experiment flag interlocks it. */
static const char *ns_wp3_trap_latch_interlock_reason(void)
{
	/* The tripwire counts the slow trap-leg helpers. Sealing this latch would
	 * bypass those calls and make an incomplete census look like a quiet one. */
	if (ns_ct_on()) return "NS_CONTRACT_TRIPWIRE";
	const char *e = getenv("NS_JIT_PHASE_LEDGER");
	if (e && *e && strcmp(e, "0") != 0) return "NS_JIT_PHASE_LEDGER";
	if (MachineEnvFlag("NS_M18_EDP_PROPAGATE")) return "NS_M18_EDP_PROPAGATE";
	if (MachineEnvFlag("NS_M18_WARM_ENTRY")) return "NS_M18_WARM_ENTRY";
	if (MachineEnvFlag("NS_DIAG_SEED_DISPATCH")) return "NS_DIAG_SEED_DISPATCH";
	if (MachineEnvFlag("NS_M18_PAGED_READ")) return "NS_M18_PAGED_READ";
	if (MachineEnvFlag("NS_M18_SYSTASK_SHIM")) return "NS_M18_SYSTASK_SHIM";
	if (MachineEnvFlag("NS_NK_DELIVER_DEBUG")) return "NS_NK_DELIVER_DEBUG";
	if (MachineEnvFlag("NS_M18_ALT_EDP_TABLE")) return "NS_M18_ALT_EDP_TABLE";
	if (MachineEnvFlag("NS_M18_LIVE_EDP_LAUNCH")) return "NS_M18_LIVE_EDP_LAUNCH";
	if (MachineEnvFlag("NS_M18_DBAT_INJECT")) return "NS_M18_DBAT_INJECT";
	if (getenv("NS_NK_PROBE_DELIVER")) return "NS_NK_PROBE_DELIVER";
	if (!MachineHeavy68kEnabled()) return "heavy_68k_off";
	if (!MachineFrontierGate("NS_LOWMEM_ZERO_CANONICAL")) return "lowmem_zero_off";
	if (!MachineFrontierGate("NS_M18_NK_KDP_LIVE")) return "nk_kdp_live_off";
	return nullptr;
}

static void ns_wp3_trap_latch_after_slow(uint32 sdr1, uint32 resolved_entry)
{
	NsWp3TrapLatchState &s = ns_wp3_trap_latch_state();
	s.slow_calls++;
	if (s.blocked)
		return;
	/* The trap arm's completion bits describe Mac OS publications (ECB, IRP,
	 * ConfigInfo, MMCB...) keyed to the KERNEL's translation context.  While a
	 * foreign SDR1 is current (nk_kdp_identity.h) those bits say nothing about
	 * the active HTAB, so never seal under it; the slow path keeps running and
	 * the next kernel-context trap seals as before. */
	if (!ns_nk_identity_kernel_context(sdr1))
		return;
	static bool s_interlock_checked = false;
	if (__builtin_expect(!s_interlock_checked, false)) {
		s_interlock_checked = true;
		if (const char *reason = ns_wp3_trap_latch_interlock_reason()) {
			ns_wp3_trap_latch_set_blocked(s, reason);
			fprintf(stderr, "[WP3-TRAP-LATCH] interlocked off: %s\n", reason);
			return;
		}
	}
	if (sdr1 == 0 || resolved_entry == 0 || ns_lowmem_zero_suspended != 0)
		return;
	/* Stay on the slow path through the per-generation [EXC] PROGRAM log window so
	 * diagnostic log counts and formatting remain byte-for-byte identical. */
	if (exc_stat_delivered_program - exc_logbase_delivered_program < exc_log_window())
		return;

	ns_wp3_trap_latch_note_sdr1(s, sdr1);

	static const bool s_dtbase_enabled = MachineFrontierGate("NS_M18_DTBASE_PROPAGATE");
	static const bool s_uit_enabled = MachineEnvFlag("NS_M18_UNIVTABLE_PROPAGATE");
	static const bool s_hwinfo_enabled = MachineEnvFlag("NS_M18_HWINFO_PUBLISH");
	static const bool s_mmcb_map_enabled = MachineFrontierGate("NS_M18_MMCB_MAP");
	static const bool s_lowmem_alias = MachineEnvFlag("NS_M18_LOWMEM_ALIAS");
	static const bool s_irp_alias = MachineEnvFlag("NS_M18_IRP_ALIAS");
	static const bool s_context_alias = s_lowmem_alias || s_irp_alias;

	if (g_nw_ecb_republish_done)
		ns_wp3_trap_latch_mark(s, sdr1, NS_TRAP_LATCH_ECB_REPUBLISH);
	if (!ns_m18_swi_mailbox_enabled())
		ns_wp3_trap_latch_mark(s, sdr1, NS_TRAP_LATCH_SWI_LAYOUT);
	if (!s_dtbase_enabled || (g_nw_dtbase_done && (!s_uit_enabled || g_nw_uit_done)))
		ns_wp3_trap_latch_mark(s, sdr1, NS_TRAP_LATCH_DTBASE);
	if (!s_hwinfo_enabled || g_nw_hwinfo_publish_done)
		ns_wp3_trap_latch_mark(s, sdr1, NS_TRAP_LATCH_HWINFO);
#if defined(__APPLE__)
	if (ns_s1_requested == 0 || ns_s1_low_armed != 0)
		ns_wp3_trap_latch_mark(s, sdr1, NS_TRAP_LATCH_S1_LOW);
#else
	ns_wp3_trap_latch_mark(s, sdr1, NS_TRAP_LATCH_S1_LOW);
#endif
	if (g_ns_lowmem_zero_latched && ns_lowmem_zero_suspended == 0)
		ns_wp3_trap_latch_mark(s, sdr1, NS_TRAP_LATCH_LOWMEM_ZERO);

	const bool topup_ok = s_context_alias ? g_ns_context_alias_topup_done : g_ns_forge_topup_done;
#if defined(__APPLE__)
	const bool lowmem_ok =
	        (!ns_m18_lowmem_alias_enabled() || g_ns_lowmem_alias_done) &&
	        (!MachineNativeDisplayEnabled() || g_nw_native_driver_bridge_published);
	const bool irp_ok =
	        !ns_m18_irp_alias_enabled() || g_ns_irp_alias_done || ns_m18_legacy_inforecord_aliased;
	const bool legacy_ok =
	        !ns_m18_irp_alias_enabled() || ns_m18_legacy_inforecord_aliased ||
	        g_ns_legacy_inforecord_not_applicable;
	const bool sysinfo_ok =
	        !ns_m18_irp_alias_enabled() || ns_m18_sysinfo_published;
#else
	const bool lowmem_ok = true;
	const bool irp_ok = true;
	const bool legacy_ok = true;
	const bool sysinfo_ok = true;
#endif
	const bool procinfo_ok =
	        !ns_m18_irp_alias_enabled() || g_ns_processor_info_published ||
	        g_ns_processor_info_not_applicable || !g_ns_trampoline_processor_info;
	if (topup_ok && lowmem_ok && irp_ok && legacy_ok && sysinfo_ok && procinfo_ok)
		ns_wp3_trap_latch_mark(s, sdr1, NS_TRAP_LATCH_ALIASES);

	if (g_ns_vm_page_coord_state != -1)
		ns_wp3_trap_latch_mark(s, sdr1, NS_TRAP_LATCH_PATCHES);
	if (!s_mmcb_map_enabled)
		ns_wp3_trap_latch_mark(s, sdr1, NS_TRAP_LATCH_MMCB_DBAT);
	ns_wp3_trap_latch_mark(s, sdr1, NS_TRAP_LATCH_VECTOR);

	const volatile uint32_t *lowmem0_host = nullptr;
#if defined(__APPLE__)
	/* Under S1a (vm.hpp:419), host reads of guest EA 0 outside HLE resolve directly to
	 * NATMEM_EMU+0.  When S1a is unarmed, leave null so the watch uses ReadMacInt32(0). */
	if (ns_s1_low_armed != 0 && ns_m18_natmem_emu_base != 0)
		lowmem0_host = (const volatile uint32_t *)(uintptr_t)ns_m18_natmem_emu_base;
#endif
	if (ns_wp3_trap_latch_try_seal(s, sdr1, resolved_entry, (uint32)ROMBase, lowmem0_host)) {
		fprintf(stderr,
		        "[WP3-TRAP-LATCH] SEALED #%llu sdr1=%08x vec=%08x slow_calls=%llu "
		        "lowmem0=%s\n",
		        (unsigned long long)s.seal_count, sdr1, resolved_entry,
		        (unsigned long long)s.slow_calls,
		        lowmem0_host ? "s1-direct" : "vm-read");
	}
}

static void ns_wp3_trap_latch_rewrite_lowmem0(NsWp3TrapLatchState &s, uint32 trap_pc)
{
	const uint32 old0 = ReadMacInt32(0);
	const uint32 old4 = ReadMacInt32(4);
	const NsLowmemZeroAction z =
	        NsLowmemZeroDecide(true, &g_ns_lowmem_zero_latched, old0, (uint32)ROMBase, 0x00100000u);
	if (z.write)
		WriteMacInt32(0, z.value);
	if (!z.rewrote)
		return;
	s.lowmem0_rewrites++;
	if ((++g_ns_lowmem_zero_rewrites & (g_ns_lowmem_zero_rewrites - 1)) == 0) {
		fprintf(stderr, "[LOWMEM-ZERO] canonical [0] %08x->%08x (ROMBase %08x + 0x10000 -> "
		        "hardware %08x + 0x10000); reset SSP/PC reseed of [0]/[4] now suppressed; "
		        "[4]=%08x kept; trap_pc=%08x rewrites=%llu (#1858)\n",
		        old0, z.value, (uint32)ROMBase, NS_LOWMEM_CANONICAL_ROMBASE,
		        old4, trap_pc, (unsigned long long)g_ns_lowmem_zero_rewrites);
		fflush(stderr);
	}
#if defined(__APPLE__)
	if (__builtin_expect(ns_s1_receipts != 0, 0))
		ns_s1_note_resume_write();
#endif
}

extern "C" bool SheepExcProgramTrapLatched(uint32 caller_r1, uint32 trap_word,
                                           uint32 srr0, uint32 sdr1,
                                           uint32 *out_vec)
{
	NS_ASSERT_CPU_THREAD();
	NsWp3TrapLatchState &s = ns_wp3_trap_latch_state();
	if (__builtin_expect(s.latched_sdr1 == 0 || s.latched_sdr1 != sdr1 ||
	                     ns_lowmem_zero_suspended != 0, false)) {
		if (ns_lowmem_zero_suspended != 0)
			ns_wp3_trap_latch_invalidate(s);
		return false;
	}
	/* Arena emulator window [0x68000000, 0x68100000): watch guest [0] on every fast
	 * hit so late ROM-producer writes of ROMBase+0x10000 still receive the #1858
	 * canonical 0xFFC10000 rewrite. */
	if (srr0 >= 0x68000000u && srr0 < 0x68100000u) {
		const uint32_t fallback_be = s.lowmem0_host ? 0u : ns_wp3_trap_bswap32(ReadMacInt32(0));
		if (__builtin_expect(ns_wp3_trap_latch_lowmem0_is_rom(s, fallback_be), false))
			ns_wp3_trap_latch_rewrite_lowmem0(s, srr0);
	}
	exc_stat_delivered_program++;
	excc_note(EXCC_PROGRAM, trap_word);
	const bool is_slot = (trap_word & 0xffff0000u) == 0x0fff0000u;
	if (is_slot) {
		const uint32 slot = trap_word & 0xffffu;
		if (__builtin_expect(slot == 4, false)) {
			if (ns_ext_eoi_audit_enabled())
				g_ext_slot4_audit_count++;
			if (ns_ext_eoi_ring_enabled())
				ns_ext_eoi_chain_event(1, srr0, caller_r1);
		}
		if (__builtin_expect(slot > exc_stat_max_program_slot, false))
			exc_stat_max_program_slot = slot;
		if (__builtin_expect(slot == 15, false)) {
			fprintf(stderr, "[EXC] PROGRAM slot-15 (DR allocator EXHAUSTION) #%llu: "
			        "srr0=%08x — pool-sizing tripwire (was Task T's parked stop; "
			        "now delivered to the NK slot-15 exit)\n",
			        (unsigned long long)exc_stat_delivered_program, srr0);
		}
	}
	s.fast_hits++;
	*out_vec = s.program_vec;
	return true;
}

/* NS_M18 S3-impl T4 (Operation NewSheep) — the sc/program LIVE-vector resolvers.
 *
 * The T2 EXT-injection precedent (deliver_ext_injection_nk / ExcInjectExternal),
 * applied to the SYNCHRONOUS sc + program seams. Under the master gate the forged
 * g_exc_entry_table.{syscall,program}_entry constants are NULLED (the T3 retirement
 * block, extended by T4), so execute_syscall / execute_illegal MUST resolve the NK's
 * REAL vector from the LIVE KDP table — NK-published [KDP+0x390]=0x50314ac0 (sc) /
 * [KDP+0x37c]=0x50314700 (program) — and ExcEnter re-pointed at a LOCAL NK table, NOT
 * g_exc_entry_table. This RETIRES the SS sc-as-illegal handling under the gate (the
 * caller never falls to execute_illegal) and makes the NK SC vector own sc live
 * (Stop-rule #5 closure: NK SC live AND sc-as-illegal retired — not the increment fix).
 *
 * Sentinel guard (Stop-rule #6): an uninstalled / poisoned KDP slot (0/DEADBEEF/~0)
 * means the NK install has not run (EXPECTED gated-ON pre-S2b — no loader). The returned
 * transition carries pc==EXC_PC_UNRESOLVED; the caller STOPs rather than vector into
 * junk. Never hardcode the vector (QEMU-as-oracle-class — Stop-rule #9): it is read live.
 *
 * Returned BY VALUE through extern "C" (ExcTransition is POD). Inert at default-OFF: the
 * callers gate on NkSupervisorEnabled(), so paravirtual + gated-OFF newworld never call
 * these — byte-identical. */
extern "C" ExcTransition SheepExcSyscallVectorNk(uint32_t restart_pc, uint32_t cur_msr, uint32_t kdp_base)
{
	// Delegate to the PURE exc_inject module (the same resolve+re-point path the
	// planted-table micro-test exercises). nk_kdp_read32 is the ReadMacInt32 adapter
	// the EXT injector already uses. g_exc_entry_table is NEVER consulted.
	// S3 A1: kdp_base is the NK's LIVE KDP (threaded from the trap site), not the
	// stale forge KERNEL_DATA_BASE.
	uint32_t vec = 0;
	return ExcInjectSyscall(restart_pc, cur_msr, kdp_base,
	                        nk_kdp_read32, NULL, &vec);
}

extern "C" ExcTransition SheepExcProgramVectorNk(uint32_t restart_pc, uint32_t cur_msr, uint32_t kdp_base)
{
	uint32_t vec = 0;
	return ExcInjectProgram(restart_pc, cur_msr, kdp_base,
	                        nk_kdp_read32, NULL, &vec);
}

/* NK-supervisor sc entry through [SPRG3+0x30] (DEFAULT ON; NS_EXC_SC_VIA_SPRG3=0 escapes
 * to [KDP+0x390]). Contract, bounds and what it does not establish: sc_sprg3_route.h.
 * Reader: guest main RAM (where the live KDP and its vector tables sit on NewWorld) or the
 * kernel-data window (the forge KDP), the same two regions ns_vec_gate_diag_read32 admits,
 * and only when the host page is mapped readable and not a device; anything else is
 * refused so a bad SPRG3 can neither fault the host nor read a device. The value is the
 * raw physical (NATMEM) word, NOT ReadMacInt32's view: the KDP route this replaces read
 * through ReadMacInt32 and so saw its EDP / inforec-alias / IRP redirects; the stub's
 * untranslated lwz does not (sc_sprg3_route.h, BEHAVIOUR CHANGES). */

/* Host pages already probed readable by ns_nk_phys_read32, so a default boot pays one
 * mach_vm_region per new page rather than one per sc/DEC/EXT (host_mapping_probe.h asks
 * hot-path callers to cache). Two entries: the SPRG3 table page and the KDP page. Sound
 * because both regions are mapped at emulator start and never unmapped for the process
 * lifetime (a snapshot restore rewrites their contents, not their mappings). CPU thread only. */
static NkPhysPageCache s_nk_phys_ok_pages;

static bool ns_nk_phys_read32(uint32_t pa, uint32_t *out, void *)
{
	/* PHYSICAL, as the low-vector stubs' lwz runs with translation off: the NATMEM view
	 * at that address, never the paged-MMU consult / EDP / IRP redirects ReadMacInt32 may
	 * apply. Enforces alignment, overflow-free RAM or kernel-data bounds, MMIO refusal,
	 * and cached host-page readability before vm_phys_read_memory_4(). */
	return nk_phys_checked_read32(
		pa, out, NkPhysScope::MainRamOrKernelData, (uint32_t)RAMBase, (uint32_t)RAMSize,
		[](uint32_t addr) { return vm_is_mmio(addr); },
		[](uint32_t addr) { return (uintptr_t)(VMBaseDiff + vm_wrap_address(addr)); },
		[](uintptr_t host, size_t len) { return ns_host_span_readable(host, len); },
		&s_nk_phys_ok_pages,
		[](uint32_t addr) { return (uint32_t)vm_phys_read_memory_4(addr); });
}

static bool ns_sc_route_read32(uint32_t a, uint32_t *out, void *ctx)
{
	return ns_nk_phys_read32(a, out, ctx);
}

/* The ROM image (the stub template), host-probed; never device space. */
static bool ns_sc_rom_read32(uint32_t a, uint32_t *out, void *)
{
	if ((a & 3u) || a < ROMBase || a - ROMBase > ROM_AREA_SIZE - 4u)
		return false;
	if (vm_is_mmio(a) || !ns_host_span_readable((uintptr_t)(VMBaseDiff + vm_wrap_address(a)), 4))
		return false;
	*out = vm_phys_read_memory_4(a);
	return true;
}

static int s_sc_sprg3_gate = -1;   /* -1 unread, 0 escaped (KDP+0x390), 1 on (default) */
static uint64_t s_sc_sprg3_routed = 0, s_sc_sprg3_routed_differs = 0;
static uint64_t s_sc_sprg3_fallback[ns_sc_sprg3::kOutcomes] = {};   /* by Outcome */
/* -1 unchecked; else ns_sc_sprg3::StubCheck. Checked once, at the first NK-supervisor sc. */
static int s_sc_sprg3_stub = -1;
static const char *s_sc_sprg3_lr_source = "unchecked";   /* receipt token, set with it */

static void sc_sprg3_report(void)
{
	fprintf(stderr, "[EXC-SC-SPRG3] summary routed=%llu routed_differs=%llu "
	        "fallback_unsupported_msr=%llu fallback_no_table=%llu fallback_no_handler=%llu "
	        "fallback_stub_mismatch=%llu lr_source=%s\n",
	        (unsigned long long)s_sc_sprg3_routed,
	        (unsigned long long)s_sc_sprg3_routed_differs,
	        (unsigned long long)s_sc_sprg3_fallback[(int)ns_sc_sprg3::Outcome::UnsupportedMsr],
	        (unsigned long long)s_sc_sprg3_fallback[(int)ns_sc_sprg3::Outcome::NoTable],
	        (unsigned long long)s_sc_sprg3_fallback[(int)ns_sc_sprg3::Outcome::NoHandler],
	        (unsigned long long)s_sc_sprg3_fallback[(int)ns_sc_sprg3::Outcome::StubMismatch],
	        s_sc_sprg3_lr_source);
}

static bool sc_sprg3_gate(void)
{
	if (__builtin_expect(s_sc_sprg3_gate >= 0, 1))
		return s_sc_sprg3_gate != 0;
	/* Read at the first NK-supervisor sc, so only boots that take one print anything.
	 * Exactly "0" escapes and "1"/unset is the default; any other spelling is REFUSED
	 * loudly and keeps the default, so a typo cannot silently select either route. */
	const char *v = getenv("NS_EXC_SC_VIA_SPRG3");
	const bool escaped = v && !strcmp(v, "0");
	if (v && *v && !escaped && strcmp(v, "1") != 0)
		fprintf(stderr, "[EXC-SC-SPRG3] REFUSED: NS_EXC_SC_VIA_SPRG3=%s is not 0 or 1; "
		        "keeping the default [SPRG3+0x30] route\n", v);
	s_sc_sprg3_gate = escaped ? 0 : 1;
	if (escaped) {
		fprintf(stderr, "[EXC-SC-SPRG3] ESCAPED: NS_EXC_SC_VIA_SPRG3=0, NK-supervisor sc "
		        "enters [KDP+0x390] with the caller's r1/LR (the pre-default route)\n");
		return false;
	}
	/* Check the stub's LR against the ROM template the NK installs from (see
	 * sc_sprg3_route.h). Mismatch refuses the route for every call (counted below). */
	unsigned bad_word = 0;
	uint32_t bad_value = 0;
	const ns_sc_sprg3::StubCheck sc = ns_sc_sprg3::verify_stub(
		ROMBase + ns_sc_sprg3::kStubTemplateRomOffset, ns_sc_rom_read32, NULL,
		&bad_word, &bad_value);
	if (sc == ns_sc_sprg3::StubCheck::Mismatch)
		fprintf(stderr, "[EXC-SC-SPRG3] stub template mismatch at word %u (vector offset "
		        "%03x): read %08x; every NK sc falls back to KDP+0x390 (stub-mismatch)\n",
		        bad_word, 0xc00u + 4u * bad_word, bad_value);
	s_sc_sprg3_stub = (int)sc;
	/* lr_source: rom-template is the only stock-boot pass. An unreadable template is
	 * expected only on the opcode harness (no ROM mapped) and says derived-harness there;
	 * anywhere else it is DERIVED-UNVERIFIED in capitals, so a stock-boot check can treat
	 * it as a failure. The route still runs (fail-open) with the derived LR. */
	const bool harness = ns_vec_gate::opcode_harness();
	const char *lr_source = sc == ns_sc_sprg3::StubCheck::Verified ? "rom-template"
	                      : sc == ns_sc_sprg3::StubCheck::Mismatch ? "REFUSED-MISMATCH"
	                      : harness ? "derived-harness" : "DERIVED-UNVERIFIED";
	s_sc_sprg3_lr_source = lr_source;
	fprintf(stderr, "[EXC-SC-SPRG3] route=sprg3+0x%x r1=handler lr=%08x lr_source=%s "
	        "template=%08x (default; NS_EXC_SC_VIA_SPRG3=0 restores KDP+0x390); "
	        "fallback=KDP+0x390 on unsupported-msr|no-table|no-handler|stub-mismatch; "
	        "summary at exit\n",
	        (unsigned)ns_sc_sprg3::kSlotOffset, (unsigned)ns_sc_sprg3::kStubReturn, lr_source,
	        (unsigned)(ROMBase + ns_sc_sprg3::kStubTemplateRomOffset));
	NSExitDumpRegisterNamed("sc_sprg3_report", sc_sprg3_report);
	return true;
}

extern "C" ExcTransition SheepExcSyscallRouteSprg3(uint32_t restart_pc, uint32_t cur_msr,
                                                   uint32_t sprg3, uint32_t r0,
                                                   ExcTransition kdp_route, bool *via_sprg3)
{
	*via_sprg3 = false;
	if (!sc_sprg3_gate())
		return kdp_route;
	ns_sc_sprg3::Result res = ns_sc_sprg3::resolve(cur_msr, sprg3, ns_sc_route_read32, NULL);
	if (res.outcome == ns_sc_sprg3::Outcome::Resolved &&
	    s_sc_sprg3_stub == (int)ns_sc_sprg3::StubCheck::Mismatch)
		res.outcome = ns_sc_sprg3::Outcome::StubMismatch;
	const ns_sc_sprg3::Outcome o = res.outcome;
	const uint32_t handler = res.handler;
	const char *kdp_txt = kdp_route.pc == EXC_PC_UNRESOLVED ? "unresolved" : "resolved";
	if (o != ns_sc_sprg3::Outcome::Resolved) {
		/* Falling back to the System table's slot silently is the shape of the original
		 * bug, so every fallback is counted, and the first 16 of each reason print with
		 * the table, the slot as read, and the KDP target used instead. */
		const uint64_t n = ++s_sc_sprg3_fallback[(int)o];
		if (n <= 16) {
			char slot[24];
			if (res.read_ok) snprintf(slot, sizeof slot, "%08x", res.slot);
			else strcpy(slot, o == ns_sc_sprg3::Outcome::NoHandler ? "refused" : "-");
			fprintf(stderr, "[EXC-SC-SPRG3] FALLBACK #%llu reason=%s sc_pc=%08x r0=%08x "
			        "msr=%08x sprg3=%08x slot=%s kdp_route=%s kdp_handler=%08x%s\n",
			        (unsigned long long)n, ns_sc_sprg3::outcome_name(o), restart_pc, r0,
			        cur_msr, sprg3, slot, kdp_txt, kdp_route.pc,
			        n == 16 ? " (later ones of this reason counted only)" : "");
		}
		return kdp_route;
	}
	ExcEntryTable tbl = {};
	tbl.syscall_entry = handler;
	const ExcTransition t = ExcEnter(restart_pc, cur_msr, EXC_SC, &tbl);
	const bool differs = kdp_route.pc != handler;
	++s_sc_sprg3_routed;
	if (differs) ++s_sc_sprg3_routed_differs;
	/* Default-on verbosity: an agreeing route is only counted (a normal boot takes
	 * thousands); the first 16 routes whose target differs from [KDP+0x390] -- the case
	 * this route exists for -- print one line each. */
	if (differs && s_sc_sprg3_routed_differs <= 16)
		fprintf(stderr, "[EXC-SC-SPRG3] ROUTED-DIFFERS #%llu sc_pc=%08x r0=%08x sprg3=%08x "
		        "handler=%08x kdp_route=%s kdp_handler=%08x\n",
		        (unsigned long long)s_sc_sprg3_routed_differs, restart_pc,
		        r0, sprg3, handler, kdp_txt, kdp_route.pc);
	*via_sprg3 = true;
	return t;
}

/* ---- Foreign-realm physical vector entry (guest_vec_route.h; NS_EXC_GUEST_VECTORS) ----
 * The DEC, EXT, program, FP-unavailable and AltiVec-unavailable sites call
 * SheepExcGuestVectorRoute only after ns_guest_vec::foreign_route() said Foreign; ISI and
 * DSI do the same check inside guest_isi_live / guest_dsi_live with RAM-word receipts.
 *
 * Reader: guest main RAM only (on NewWorld RAMBase is 0, so the vector page, the 0x180
 * dispatcher and a foreign table all sit there), aligned, never a device, host page probed;
 * PHYSICAL (NATMEM) words, the view the vpc15 RAM dump measured. The opcode harness has no
 * RAM at physical 0; its NS_TEST_GUEST_VECTORS fixture maps a low page and admits it here
 * through s_guest_vec_test_low_size, which nothing else sets. */
uint32 s_guest_vec_test_low_size = 0;
static bool ns_guest_vec_phys_read32(uint32_t pa, uint32_t *out, void *)
{
	if (pa & 3u)
		return false;
	const bool in_ram = RAMSize >= 4u && pa >= RAMBase && pa - RAMBase <= RAMSize - 4u;
	const bool in_fixture = s_guest_vec_test_low_size >= 4u &&
	                        pa <= s_guest_vec_test_low_size - 4u;
	if (!in_ram && !in_fixture)
		return false;
	if (vm_is_mmio(pa) || vm_is_mmio(pa + 3u) ||
	    !ns_host_span_readable((uintptr_t)(VMBaseDiff + vm_wrap_address(pa)), 4))
		return false;
	*out = vm_phys_read_memory_4(pa);
	return true;
}

static void ns_guest_vec_summary_dump(void) { ns_guest_vec::summary(stderr); }
static void ns_guest_vec_register_summary(void)
{
	NSExitDumpRegisterNamed("guest_vec_summary", ns_guest_vec_summary_dump);
}
/* The header prints its ARMED line at the first realm check of any lane; the summary then
 * rides the exit-dump registry (it also runs on the fatal paths) instead of atexit. */
__attribute__((constructor)) static void ns_guest_vec_install_registrar(void)
{
	ns_guest_vec::state().register_summary = ns_guest_vec_register_summary;
}

/* arch is the architectural transition the caller computed with ExcEnter for this class
 * (SRR0, SRR1 with any cause bits, handler MSR); its pc is ignored. Returns it re-pointed
 * at the physical vector after the stub check. A refusal is a fail-stop with a receipt:
 * a foreign context is never handed to a NanoKernel route. */
extern "C" ExcTransition SheepExcGuestVectorRoute(uint32_t vec, ExcTransition arch,
                                                  uint32_t pc, uint32_t msr, uint32_t sprg0,
                                                  uint32_t sprg3, const char *lane)
{
	NS_ASSERT_CPU_THREAD();
	const ns_guest_vec::Check c =
		ns_guest_vec::check(vec, msr, sprg3, ns_guest_vec_phys_read32, NULL);
	if (c.refusal != ns_guest_vec::Refusal::None) {
		ns_guest_vec::note_refused(vec, pc, msr, sprg0, sprg3, c, lane);
		NSExitDumpRunFatalRegistered("guest-vector-refused");   /* incl. the summary */
		fflush(stderr);
		abort();
	}
	ns_guest_vec::note_routed(vec, pc, arch.srr0, msr, sprg0, sprg3, c);
	arch.pc = c.vector_pa;
	return arch;
}

// M3a Task 4 telemetry export (heartbeat + crash-path dump).
// M6a W2: + out[3] = deferred_native (the native-excursion DEC fence).
// NK-syscall-surface Task A: + out[4] = delivered_sc (plan rev 2 P-M4).
// FE1F-service-surface Task A: + out[5] = delivered_program (6th exc= field).
// Wave-2 W2-3: + out[6] = delivered_ext (7th field, APPENDED LAST). Emitters
// print it only when SheepExcExtConfigured() — gated-off boots keep the
// 6-field tuple byte-identical to the pre-W2-3 baseline class.
extern "C" void SheepExcStats(uint64_t out[7])
{
	out[0] = exc_stat_delivered_dec;
	out[1] = exc_stat_deferred_ee;
	out[2] = exc_stat_deferred_depth;
	out[3] = exc_stat_deferred_native;
	out[4] = exc_stat_delivered_sc;
	out[5] = exc_stat_delivered_program;
	out[6] = exc_stat_delivered_ext;
}

extern "C" uint32_t SheepExcMaxProgramSlot(void) { return exc_stat_max_program_slot; }

// C2.0 RPC: dump PPC registers as JSON for the SiliconSheep Inspector
// #2985 follow-up: the RPC thread calls this, and the warm-restart path runs exit_emul_ppc()
// with the RPC server still live, so it reads through NsCpuRef.
extern "C" void ns_dump_registers_json(char *buf, int bufsz) {
	NsCpuRef cpu;
	if (!cpu) {
		snprintf(buf, bufsz, "{\"error\":\"CPU not initialized\"}");
		return;
	}
	cpu->dump_regs_json(buf, bufsz);
}

void FlushCodeCache(uintptr start, uintptr end)
{
	NS_ASSERT_CPU_THREAD();
	D(bug("FlushCodeCache(%08x, %08x)\n", start, end));
	// InitAll()->ThunksInit()->NQDInitResidentBridge() flushes resident
	// SheepMem thunks before init_emul_ppc() creates ppc_cpu; guard on live CPU.
	NsCpuRef cpu;
	if (!cpu)
		return;
	cpu->invalidate_cache_range(start, end);
}

/* Dump PPC registers / the emulation log of the CPU the caller already holds.  #2985 residue
 * (1): sigsegv_handler runs on whichever thread serves the fault (on macOS the Mach exception
 * thread, never the CPU thread), so it passes its own single snapshot rather than having these
 * re-read the global after its NULL check.  NULL-safe for the same reason. */
static void dump_registers_of(sheepshaver_cpu *cpu)
{
	if (cpu) cpu->dump_registers();
}

static void dump_log_of(sheepshaver_cpu *cpu)
{
	if (cpu) cpu->dump_log();
}

/* Monitor commands ("regs", "log"): the monitor is entered from sigsegv_handler (enter_mon) on
 * the fault-serving thread, so they take the same single snapshot the handler does. */
static void dump_registers(void)
{
	dump_registers_of(ns_cpu_fault_snapshot());
}

static void dump_log(void)
{
	dump_log_of(ns_cpu_fault_snapshot());
}

// True iff [ea, ea+len) lies wholly inside one mapped, safe-to-read guest region.
// The disassembler (dump_disassembly) reads a window AROUND a PC; when the PC is
// wild (e.g. a bad control transfer into the unmapped 0x681xxxxx gap above the
// 1MB HEAVY arena, or the 0x68ffxxxx aperture), an unguarded Mac2Host_memcpy walks
// off the end of the mapped page and SIGSEGVs a SECOND time INSIDE the SIGSEGV
// handler — a double fault that kills the process (EXIT=139) and destroys the very
// fault report we were trying to print. Ranges mirror the sigsegv_handler mac_fault
// test plus the relocated HEAVY 68k arena window [0x68000000,0x68100000).
static inline bool disasm_range_readable(bfd_vma ea, int len)
{
	if (len <= 0) return false;
	const uint64 lo = (uint64)ea, hi = lo + (uint64)(unsigned)len;
	if (lo >= ROMBase && hi <= (uint64)ROMBase + ROM_AREA_SIZE) return true;
	if (guest_range_ok((uint32)lo, RAMBase, RAMSize) && hi <= (uint64)RAMBase + RAMSize) return true;   // #1173: guest_ptr_bounds.h
	if (lo >= DR_CACHE_BASE && hi <= (uint64)DR_CACHE_BASE + DR_CACHE_SIZE) return true;
	if (lo >= 0x68000000u && hi <= 0x68100000u) return true;   // HEAVY arena emulator window
	return false;
}

static int read_mem(bfd_vma memaddr, bfd_byte *myaddr, int length, struct disassemble_info *info)
{
	if (!disasm_range_readable(memaddr, length)) {
		// Degrade gracefully: zero-fill so print_insn_ppc emits a harmless word
		// instead of double-faulting on unmapped guest memory.
		memset(myaddr, 0, length);
		return 0;
	}
	Mac2Host_memcpy(myaddr, memaddr, length);
	return 0;
}

static void dump_disassembly(const uint32 pc, const int prefix_count, const int suffix_count)
{
	struct disassemble_info info;
	INIT_DISASSEMBLE_INFO(info, stderr, fprintf);
	info.read_memory_func = read_mem;

	const int count = prefix_count + suffix_count + 1;
	const uint32 base_addr = pc - prefix_count * 4;
	for (int i = 0; i < count; i++) {
		const bfd_vma addr = base_addr + i * 4;
		fprintf(stderr, "%s0x%8llx:  ", addr == pc ? " >" : "  ", addr);
		print_insn_ppc(addr, &info);
		fprintf(stderr, "\n");
	}
}

#if defined(USE_AARCH64_JIT)
extern "C" bool ppc_jit_pc_in_cache(const void *host_pc);
extern "C" bool ppc_jit_aarch64_native_owner(
	const void *host_pc, uint32_t *out_guest_pc, uint32_t *out_guest_insns,
	size_t *out_native_offset, size_t *out_native_size);
#endif

/* ==========================================================================
 *  #1882 NS_M18_NK_WINDOW_GUARD (DEFAULT-OFF) - refuse a foreign store into the
 *  live NanoKernel window.  Pure planning/classification + rationale:
 *  nk_window_guard.h; design: docs/newworld-boot/I1882-NK-WINDOW-DESIGN.md.
 *
 *  Technical: at the DEC seam where the NK first publishes its EXT vector, read
 *  the LIVE bank table the Trampoline authored (IRP+0xDF0, IRP = [KDP-0x20]),
 *  find the gap that holds that vector, and mprotect(PROT_READ) the whole host
 *  pages of that gap in the NATMEM (PPC-lane) view.  A JIT store from guest code
 *  outside the gap is REFUSED: printed, then left to the ordinary fatal SIGSEGV
 *  path, so the NanoKernel's words never change.  Any other writer (the NK
 *  itself, the arena alias, an unattributable JIT block, host C++/interpreter)
 *  gets its host page released and logged, and the tick below re-protects
 *  released pages once a second so one legitimate write does not blind the
 *  guard for the rest of the run.
 *
 *  Plain: #1882's disk buffer silently overwrote the NanoKernel's jump table and
 *  the emulator died later somewhere unrelated.  Armed, that store is the crash,
 *  it names its writer, and the table is still intact when it happens.
 *
 *  Deliberate limits (keep them; see the header too):
 *   - NATMEM_EMU (the 68k arena lane) is a separate host mapping of the same
 *     pages and is NOT protected: 68k-lane stores into the window are UNOBSERVED.
 *   - Host C++ and interpreter stores are RELEASED, not refused: this guard
 *     cannot tell our own HLE/device code from a guest store it emulates.
 *   - Unset or "0": nothing happens, not even a receipt.  Any other value than
 *     "1" is a configuration error and is refused with a receipt.
 * ========================================================================== */
/* The guard protects and reads the PHYSICAL NanoKernel window.  Mac2HostAddr and
 * ReadMacInt resolve through vm_do_get_real_address_width, which under
 * NS_M18_NK_WINDOW_SPLIT routes a hole address to blue's backing whenever the CPU
 * is in a blue DR=1 context -- and the guard's handler and tick run in exactly
 * that context.  Without this the guard would mprotect, and compare fault
 * addresses against, blue's memory instead of the NanoKernel's. */
static inline void *ns_nkwg_phys_host(uint32 ea) { return (void *)(VMBaseDiff + (uintptr)ea); }
static NkWindowGuardPlan g_nkwg_plan = {};
static uintptr g_nkwg_host_page = 0;
static uint64 g_nkwg_released[4] = {};          /* 256 host pages max: 4 MiB / 16 KiB */
static uint64 g_nkwg_count[NKWG_REFUSE_FOREIGN + 1] = {};
static uint64 g_nkwg_rearms = 0;
static uint64 g_nkwg_last_rearm_ns = 0;
static uint64 g_nkwg_last_alive_ns = 0;
static uint64 g_nkwg_arm_ns = 0;
static uint64 g_nkwg_alive_lines = 0;
static uint64 g_nkwg_logged = 0;

static uint64 ns_nkwg_now_ns(void)
{
	struct timespec ts = {};
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64)ts.tv_sec * UINT64_C(1000000000) + (uint64)ts.tv_nsec;
}

static void ns_nk_window_guard_summary(void)
{
	if (!g_nkwg_plan.valid)
		return;
	fprintf(stderr, "[NK-WINDOW-GUARD] summary armed=%u guarded=[%08x,%08x) "
	        "released-owner=%llu released-arena=%llu released-unattributed=%llu "
	        "released-host=%llu refused-foreign=%llu rearms=%llu "
	        "(atexit: not printed on a fatal/_exit path)\n",
	        (unsigned)g_nkwg_armed, g_nkwg_plan.guard_lo, g_nkwg_plan.guard_hi,
	        (unsigned long long)g_nkwg_count[NKWG_RELEASE_OWNER],
	        (unsigned long long)g_nkwg_count[NKWG_RELEASE_ARENA],
	        (unsigned long long)g_nkwg_count[NKWG_RELEASE_UNATTRIBUTED],
	        (unsigned long long)g_nkwg_count[NKWG_RELEASE_HOST],
	        (unsigned long long)g_nkwg_count[NKWG_REFUSE_FOREIGN],
	        (unsigned long long)g_nkwg_rearms);
}

static void ns_nk_window_guard_arm(uint32 live_kdp, uint32 live_ext)
{
	const char *env = getenv("NS_M18_NK_WINDOW_GUARD");
	if (!env || !*env || strcmp(env, "0") == 0)
		return;
	if (strcmp(env, "1") != 0) {
		fprintf(stderr, "[NK-WINDOW-GUARD] NOT armed: NS_M18_NK_WINDOW_GUARD=%s is not "
		        "\"1\" (configuration error; nothing protected)\n", env);
		return;
	}
	if (g_nkwg_armed)
		return;
	/* IRP is the NK-published [KDP-0x20] (the live copy of the Trampoline's
	 * NKSystemInfo lives at IRP+0xDC0, its bank table at IRP+0xDF0). */
	const uint32 irp = (live_kdp >= 0x20u &&
	                    guest_range_ok(live_kdp - 0x20u, RAMBase, RAMSize))
		? ReadMacInt32(live_kdp - 0x20u) : 0u;
	if (irp == 0 || !guest_range_ok(irp + 0xDF0u, RAMBase, RAMSize) ||
	    !guest_range_ok(irp + 0xDF0u + 8u * NKWG_MAX_BANKS - 4u, RAMBase, RAMSize)) {
		fprintf(stderr, "[NK-WINDOW-GUARD] NOT armed: live IRP unresolved "
		        "(KDP=%08x [KDP-0x20]=%08x) - refusing to guess a bank table\n",
		        live_kdp, irp);
		return;
	}
	uint32 pairs[2 * NKWG_MAX_BANKS];
	for (unsigned i = 0; i < 2 * NKWG_MAX_BANKS; ++i)
		pairs[i] = ReadMacInt32(irp + 0xDF0u + 4u * i);
	const uint32 host_page = (uint32)getpagesize();
	const NkWindowGuardPlan plan = NkWindowGuardPlanFor(pairs, NKWG_MAX_BANKS, live_ext,
	                                                    (uint32)RAMBase, (uint32)RAMSize,
	                                                    host_page);
	/* Print the live table itself: it is the evidence the hole came from the
	 * guest, and it is otherwise read by no printer on the VM-off lane. */
	fprintf(stderr, "[NK-WINDOW-GUARD] live banks (IRP=%08x+0xDF0, KDP=%08x):", irp, live_kdp);
	for (unsigned i = 0; i < NKWG_MAX_BANKS; ++i)
		if (pairs[2 * i + 1] != 0)
			fprintf(stderr, " [%08x,%08x)", pairs[2 * i], pairs[2 * i] + pairs[2 * i + 1]);
	fprintf(stderr, "\n");
	if (!plan.valid) {
		fprintf(stderr, "[NK-WINDOW-GUARD] NOT armed: reason=%s nk_vector=%08x "
		        "hole=[%08x,%08x) host_page=0x%x\n",
		        NkWindowGuardRefusalName(plan.refusal), live_ext,
		        plan.hole_lo, plan.hole_hi, host_page);
		return;
	}
	void *host = ns_nkwg_phys_host(plan.guard_lo);
	const size_t len = (size_t)(plan.guard_hi - plan.guard_lo);
	if (mprotect(host, len, PROT_READ) != 0) {
		fprintf(stderr, "[NK-WINDOW-GUARD] NOT armed: mprotect(PROT_READ) failed "
		        "errno=%d on [%08x,%08x)\n", errno, plan.guard_lo, plan.guard_hi);
		return;
	}
	g_nkwg_plan = plan;
	g_nkwg_host_page = host_page;
	memset(g_nkwg_released, 0, sizeof(g_nkwg_released));
	g_nkwg_arm_ns = g_nkwg_last_rearm_ns = g_nkwg_last_alive_ns = ns_nkwg_now_ns();
	__atomic_store_n(&g_nkwg_armed, 1u, __ATOMIC_RELEASE);
	static bool s_atexit = false;
	if (!s_atexit) { s_atexit = true; atexit(ns_nk_window_guard_summary); }
	/* In-band positive control for the FAULT PATH (mprotect -> SIGSEGV -> our
	 * handler -> release -> retried store), which an uneventful run never
	 * exercises: a host store of the word's own value.  Guest-visible bytes do
	 * not change (same value).  It proves the release path only; the JIT refusal
	 * path is proven by classification unit tests, not by this. */
	{
		volatile uint32 *probe = (volatile uint32 *)ns_nkwg_phys_host(plan.guard_lo);
		const uint64 before = __atomic_load_n(&g_nkwg_count[NKWG_RELEASE_HOST], __ATOMIC_RELAXED);
		const uint32 value = *probe;
		*probe = value;
		const uint64 after = __atomic_load_n(&g_nkwg_count[NKWG_RELEASE_HOST], __ATOMIC_RELAXED);
		const bool live = after == before + 1 && *probe == value;
		fprintf(stderr, "[NK-WINDOW-GUARD] self-test: host store of the unchanged word "
		        "[%08x]=%08x %s (released-host %llu -> %llu)\n", plan.guard_lo, value,
		        live ? "FAULTED and was released: fault path LIVE"
		             : "did NOT take the guard fault path: guard NOT live",
		        (unsigned long long)before, (unsigned long long)after);
		if (!live) {
			ns_nk_window_guard_disarm("self-test failed");
			return;
		}
	}
	fprintf(stderr, "[NK-WINDOW-GUARD] armed: nk_vector=%08x hole=[%08x,%08x) "
	        "guarded=[%08x,%08x) host_pages=%u x 0x%x view=NATMEM(PPC lane) "
	        "unguarded: edges [%08x,%08x)+[%08x,%08x), NATMEM_EMU(68k lane); "
	        "refuses=JIT stores from guest code outside the hole; releases+logs the rest\n",
	        live_ext, plan.hole_lo, plan.hole_hi, plan.guard_lo, plan.guard_hi,
	        (unsigned)(len / host_page), host_page,
	        plan.hole_lo, plan.guard_lo, plan.guard_hi, plan.hole_hi);
}

static void ns_nk_window_guard_disarm(const char *why)
{
	if (!g_nkwg_armed)
		return;
	__atomic_store_n(&g_nkwg_armed, 0u, __ATOMIC_RELEASE);
	const int rc = mprotect(ns_nkwg_phys_host(g_nkwg_plan.guard_lo),
	                        (size_t)(g_nkwg_plan.guard_hi - g_nkwg_plan.guard_lo),
	                        PROT_READ | PROT_WRITE);
	fprintf(stderr, "[NK-WINDOW-GUARD] disarmed (%s) rc=%d\n", why, rc);
	ns_nk_window_guard_summary();
	g_nkwg_plan.valid = false;
}

/* CPU thread, DEC seam.  Re-protect released pages at most once a second, and
 * print an in-window liveness line whose protection count is READ BACK from the
 * host VM (not from our own bookkeeping), so "no refusal" after Photoshop starts
 * can be told apart from "guard no longer protecting anything". */
static void ns_nk_window_guard_tick(void)
{
	const uint64 now = ns_nkwg_now_ns();
	if (now - g_nkwg_last_rearm_ns >= UINT64_C(1000000000)) {
		g_nkwg_last_rearm_ns = now;
		for (unsigned w = 0; w < 4; ++w) {
			uint64 bits = __atomic_exchange_n(&g_nkwg_released[w], (uint64)0, __ATOMIC_ACQ_REL);
			while (bits) {
				const unsigned b = (unsigned)__builtin_ctzll(bits);
				bits &= bits - 1;
				const uint32 page = g_nkwg_plan.guard_lo + (uint32)((w * 64u + b) * g_nkwg_host_page);
				if (page >= g_nkwg_plan.guard_hi)
					continue;
				if (mprotect(ns_nkwg_phys_host(page), g_nkwg_host_page, PROT_READ) == 0)
					g_nkwg_rearms++;
			}
		}
	}
	/* Liveness: every 10 s for the first 60 lines, then every 100 s. */
	const uint64 period = g_nkwg_alive_lines < 60 ? UINT64_C(10000000000) : UINT64_C(100000000000);
	if (now - g_nkwg_last_alive_ns < period)
		return;
	g_nkwg_last_alive_ns = now;
	g_nkwg_alive_lines++;
	unsigned total = 0, readonly = 0;
#if defined(__APPLE__)
	for (uint32 page = g_nkwg_plan.guard_lo; page < g_nkwg_plan.guard_hi;
	     page += (uint32)g_nkwg_host_page) {
		mach_vm_address_t qa = (mach_vm_address_t)(uintptr)ns_nkwg_phys_host(page);
		mach_vm_size_t qsz = 0;
		vm_region_basic_info_data_64_t info;
		mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64;
		mach_port_t obj = MACH_PORT_NULL;
		total++;
		if (mach_vm_region(mach_task_self(), &qa, &qsz, VM_REGION_BASIC_INFO_64,
		                   (vm_region_info_t)&info, &cnt, &obj) == KERN_SUCCESS &&
		    qa <= (mach_vm_address_t)(uintptr)ns_nkwg_phys_host(page) &&
		    (info.protection & VM_PROT_WRITE) == 0)
			readonly++;
	}
#endif
	fprintf(stderr, "[NK-WINDOW-GUARD] alive since_arm=%.1fs host-readonly=%u/%u "
	        "released-owner=%llu released-arena=%llu released-unattributed=%llu "
	        "released-host=%llu refused-foreign=%llu rearms=%llu\n",
	        (double)(now - g_nkwg_arm_ns) / 1e9, readonly, total,
	        (unsigned long long)g_nkwg_count[NKWG_RELEASE_OWNER],
	        (unsigned long long)g_nkwg_count[NKWG_RELEASE_ARENA],
	        (unsigned long long)g_nkwg_count[NKWG_RELEASE_UNATTRIBUTED],
	        (unsigned long long)g_nkwg_count[NKWG_RELEASE_HOST],
	        (unsigned long long)g_nkwg_count[NKWG_REFUSE_FOREIGN],
	        (unsigned long long)g_nkwg_rearms);
}

/* Returns true when the fault was ours and has been serviced (*ret set).
 * Returns false for "not ours" AND for a refusal: a refused store must fall
 * through to the ordinary fatal dump so every existing crash detector fires. */
static bool ns_nk_window_guard_fault(sigsegv_info_t *sip, uintptr addr,
                                     uint32 cpu_pc, uint32 cpu_lr,
                                     sigsegv_return_t *ret)
{
	const uintptr lo = (uintptr)ns_nkwg_phys_host(g_nkwg_plan.guard_lo);
	const uintptr hi = lo + (uintptr)(g_nkwg_plan.guard_hi - g_nkwg_plan.guard_lo);
	if (addr < lo || addr >= hi)
		return false;
	const uint32 ea = g_nkwg_plan.guard_lo + (uint32)(addr - lo);
	const uintptr fault_pc = (uintptr)sigsegv_get_fault_instruction_address(sip);
	bool in_jit = false, owner_known = false;
	uint32 owner_pc = 0, owner_insns = 0;
	size_t native_off = 0, native_size = 0;
#if defined(USE_AARCH64_JIT)
	in_jit = (fault_pc & 3u) == 0 && ppc_jit_pc_in_cache((const void *)fault_pc);
	if (in_jit)
		owner_known = ppc_jit_aarch64_native_owner((const void *)fault_pc, &owner_pc,
		                                           &owner_insns, &native_off, &native_size);
#endif
	/* [0x68000000,0x68100000) is the HEAVY arena's executable alias of this
	 * window (ns_m18_map_arena_alias in main_unix.cpp). */
	const int verdict = NkWindowGuardClassify(g_nkwg_plan, ea, in_jit, owner_known,
	                                          owner_pc, 0x68000000u, 0x68100000u);
	if (verdict == NKWG_OUTSIDE)
		return false;
	__atomic_add_fetch(&g_nkwg_count[verdict], 1ull, __ATOMIC_RELAXED);
	const uint32 word_before = vm_phys_read_memory_4(ea & ~3u);
	if (verdict == NKWG_REFUSE_FOREIGN) {
		fprintf(stderr, "[NK-WINDOW-GUARD] REFUSED-FOREIGN ea=%08x word_before=%08x "
		        "writer_block=%08x insns=%u native=+0x%zx/0x%zx host_pc=%p "
		        "cpu_pc=%08x cpu_lr=%08x hole=[%08x,%08x) -- store NOT landed; "
		        "ending through the fatal SIGSEGV path (cpu_* are the CPU struct, "
		        "stale inside a JIT block; writer_block is the authority)\n",
		        ea, word_before, owner_pc, owner_insns, native_off, native_size,
		        (void *)fault_pc, cpu_pc, cpu_lr,
		        g_nkwg_plan.hole_lo, g_nkwg_plan.hole_hi);
		fflush(stderr);
		return false;
	}
	const uintptr page = addr & ~(g_nkwg_host_page - 1);
	if (mprotect((void *)page, g_nkwg_host_page, PROT_READ | PROT_WRITE) != 0) {
		fprintf(stderr, "[NK-WINDOW-GUARD] FATAL: release mprotect failed errno=%d "
		        "ea=%08x verdict=%s\n", errno, ea, NkWindowGuardVerdictName(verdict));
		return false;
	}
	const unsigned index = (unsigned)((page - lo) / g_nkwg_host_page);
	if (index < 256u)
		__atomic_fetch_or(&g_nkwg_released[index / 64u], (uint64)1 << (index % 64u),
		                  __ATOMIC_ACQ_REL);
	if (__atomic_add_fetch(&g_nkwg_logged, 1ull, __ATOMIC_RELAXED) <= 64)
		fprintf(stderr, "[NK-WINDOW-GUARD] %s ea=%08x word_before=%08x "
		        "writer_block=%08x(%s) host_pc=%p cpu_pc=%08x page=%08x "
		        "(re-protected by the next 1 s tick)\n",
		        NkWindowGuardVerdictName(verdict), ea, word_before, owner_pc,
		        owner_known ? "jit-owner" : (in_jit ? "jit-unknown" : "not-jit"),
		        (void *)fault_pc, cpu_pc,
		        g_nkwg_plan.guard_lo + (uint32)(page - lo));
	*ret = SIGSEGV_RETURN_SUCCESS;
	return true;
}

/* ==========================================================================
 *  #2011 NS_M18_RAMTOP_BAND_GUARD (DEFAULT-OFF) - name the writer of the flat
 *  ram_top band.  Pure planning/classification + rationale: ramtop_band_guard.h.
 *
 *  Technical: once the VM shadow is published (ns_m18_vm_shadow_active_flag),
 *  at the DEC seam where SDR1 is valid, mprotect(PROT_READ) the host pages of
 *  [RAMSize-4MiB, HTABORG) in the NATMEM view (VMBaseDiff+EA) and, when it is
 *  mapped, the NATMEM_EMU alias.  The first store to each host page traps here,
 *  is logged with its lane, guest PC and EA, and the page is released so the
 *  store retries and lands unchanged.  A 1 s tick re-protects released pages so
 *  a later writer of the same page is also seen.
 *
 *  Plain: #2011's font sector landed in this band's flat host memory instead of
 *  the guest's real page.  This names who put it there.  It changes no bytes and
 *  no routes; a trapped store always completes.
 *
 *  Deliberate limits (keep them; see the header too):
 *   - Observer only: never refuses, never redirects.
 *   - Stores before the publish seam, and stores through any host mapping other
 *     than the two protected views, are UNOBSERVED.
 *   - HOST-lane rows name the CPU struct's PC; that cannot tell an interpreted
 *     guest store from our own C++ (HLE, device models).  host_sym is printed so
 *     a reader can.
 *   - Unset or "0": nothing happens, not even a receipt.  Any value other than
 *     "1" is a configuration error, refused with a receipt.
 * ========================================================================== */
extern "C" volatile uint32_t ns_rtbg_armed_flag = 0;   /* read by the ijit realm */
extern "C" RtbRealmSnap ns_rtbg_realm = {};             /* written by the ijit realm */
RtbPlan g_rtbg_plan = {};
static uintptr g_rtbg_emu_lo = 0;                       /* 0 when the EMU view is not guarded */
static volatile uint32 g_rtbg_selftest_active = 0;
uint32 g_rtbg_first_trap_ea = 0;
uint64 g_rtbg_traps = 0;
static uint64 g_rtbg_lane_count[RTB_LANES][2] = {};    /* [lane][msr DR] */
static uint64 g_rtbg_released[2][RTB_MAX_PAGES / 64] = {};  /* [view][page bit] */
static uint64 g_rtbg_rearms = 0, g_rtbg_logged = 0;
static uint64 g_rtbg_arm_ns = 0, g_rtbg_last_rearm_ns = 0, g_rtbg_last_alive_ns = 0;
static const uint64 RTBG_LOG_BUDGET = 4000;
/* #2596 NS_M18_GAP2_WRITE_WATCH reuses this machinery over the NK bank table's
 * second gap (ns_gap2ww_arm below).  One watch per run: the two never arm
 * together, and the receipts say which one owns it.  What differs per owner:
 *  - the printed tag (both literals stay in the source for the catalogue);
 *  - the re-protect period: 1 s for the band (#2011's measured cost), 10 ms
 *    for the gap.  The gap is one 16 KiB host page shared with blue's bank-2
 *    tail, so a 1 s period would let one tail store blind the watch for a
 *    second, exactly when a record store could land (T-8, #2596).  Plain: the
 *    watch looks again 100 times a second instead of once.  Cost bound: at most
 *    100 host faults a second per view;
 *  - the focus range: the UNWIDENED gap.  Rows say in_gap=1/0, and the tick
 *    compares the focus bytes with the arm-time snapshot (FOCUS-CHANGED once,
 *    the last result in the summary), a witness that does not depend on any
 *    trap having been taken.
 *    A trap-free run whose focus bytes changed is the watch's blind spot (a
 *    write through an unprotected host mapping, or the same page within one
 *    period) and must be read as UNOBSERVED WRITER, not as "no write". */
static const char kRtbgTagRamtop[] = "[RAMTOP-BAND-GUARD]";
static const char *g_rtbg_tag = kRtbgTagRamtop;
static uint64 g_rtbg_rearm_period_ns = UINT64_C(1000000000);
static uint32 g_rtbg_focus_lo = 0, g_rtbg_focus_hi = 0;   /* 0,0 = no focus (band mode) */
static uint8 *g_rtbg_focus_snap = NULL;                     /* focus bytes at arm, physical view */
static uint64 g_rtbg_focus_traps = 0, g_rtbg_focus_logged = 0;
/* Focus diff, computed on the CPU thread by the tick (never at atexit: Quit()
 * releases guest RAM before exit(), so an atexit read of NATMEM faults and
 * takes every later summary with it -- measured on the first #2596 smoke run). */
static uint64 g_rtbg_focus_checked_ns = 0, g_rtbg_focus_checks = 0;
static uint32 g_rtbg_focus_changed = 0, g_rtbg_focus_first = 0, g_rtbg_focus_last = 0;
static bool g_rtbg_focus_change_reported = false;
static const uint64 RTBG_FOCUS_LOG_BUDGET = 1024;           /* in-gap rows, printed past the main budget */
/* Top writers by (lane, guest pc): a small open table, overflow counted. */
struct RtbgWriter { uint32 pc; uint32 lane; uint64 n; uint32 first_ea; };
static RtbgWriter g_rtbg_writers[64] = {};
static uint64 g_rtbg_writer_overflow = 0;

void *ns_rtbg_natmem(uint32 ea) { return (void *)(VMBaseDiff + (uintptr)ea); }

static void ns_rtbg_note_writer(uint32 pc, int lane, uint32 ea)
{
	for (unsigned i = 0; i < 64; ++i) {
		RtbgWriter &w = g_rtbg_writers[i];
		if (w.n != 0 && w.pc == pc && w.lane == (uint32)lane) { w.n++; return; }
		if (w.n == 0) { w.pc = pc; w.lane = (uint32)lane; w.n = 1; w.first_ea = ea; return; }
	}
	g_rtbg_writer_overflow++;
}

static void ns_rtbg_summary(void)
{
	if (!g_rtbg_plan.valid)
		return;
	fprintf(stderr, "%s summary guarded=[%08x,%08x) views=natmem%s traps=%llu "
	        "logged=%llu (budget %llu) rearms=%llu first_trap_ea=%08x "
	        "(atexit: not printed on a fatal/_exit path; the TRAP rows are the record)\n",
	        g_rtbg_tag, g_rtbg_plan.lo, g_rtbg_plan.hi, g_rtbg_emu_lo ? "+emu" : "",
	        (unsigned long long)g_rtbg_traps, (unsigned long long)g_rtbg_logged,
	        (unsigned long long)RTBG_LOG_BUDGET, (unsigned long long)g_rtbg_rearms,
	        g_rtbg_first_trap_ea);
	for (int l = 0; l < RTB_LANES; ++l)
		fprintf(stderr, "%s lane %-12s dr0=%llu dr1=%llu\n", g_rtbg_tag, RtbLaneName(l),
		        (unsigned long long)g_rtbg_lane_count[l][0],
		        (unsigned long long)g_rtbg_lane_count[l][1]);
	for (unsigned i = 0; i < 64 && g_rtbg_writers[i].n; ++i)
		fprintf(stderr, "%s writer lane=%s pc=%08x traps=%llu first_ea=%08x\n", g_rtbg_tag,
		        RtbLaneName((int)g_rtbg_writers[i].lane), g_rtbg_writers[i].pc,
		        (unsigned long long)g_rtbg_writers[i].n, g_rtbg_writers[i].first_ea);
	fprintf(stderr, "%s writer-table overflow=%llu\n", g_rtbg_tag,
	        (unsigned long long)g_rtbg_writer_overflow);
	/* #2596 end-state witness: the focus diff the tick last computed (see
	 * ns_rtbg_focus_check).  Independent of the traps, so "changed>0 with
	 * focus_traps=0" names the watch's blind spot instead of hiding it.  Bytes
	 * changed after the last check are not in this line; the exit RAM image
	 * (NS_EXIT_RAMDUMP) is the authority for the final state. */
	if (g_rtbg_focus_snap && g_rtbg_focus_hi > g_rtbg_focus_lo) {
		const uint32 changed = g_rtbg_focus_changed;
		fprintf(stderr, "%s focus [%08x,%08x) bytes-changed-since-arm=%u first=%08x last=%08x "
		        "checked_at_since_arm=%.1fs checks=%llu focus_traps=%llu focus_rows=%llu "
		        "(physical view; %s)\n",
		        g_rtbg_tag, g_rtbg_focus_lo, g_rtbg_focus_hi, changed,
		        changed ? g_rtbg_focus_lo + g_rtbg_focus_first : 0u,
		        changed ? g_rtbg_focus_lo + g_rtbg_focus_last : 0u,
		        g_rtbg_focus_checks ? (double)(g_rtbg_focus_checked_ns - g_rtbg_arm_ns) / 1e9 : 0.0,
		        (unsigned long long)g_rtbg_focus_checks,
		        (unsigned long long)g_rtbg_focus_traps, (unsigned long long)g_rtbg_focus_logged,
		        g_rtbg_focus_checks == 0 ? "NEVER CHECKED: UNMEASURED"
		        : changed == 0 ? "unchanged at the last check"
		        : (g_rtbg_focus_traps ? "see in_gap=1 TRAP rows for writers"
		                              : "CHANGED WITH NO TRAP: writer UNOBSERVED"));
	}
}

int ns_rtbg_protect(uintptr host, size_t len, int prot)
{
	return mprotect((void *)host, len, prot);
}

/* Defined with the split below; read here only for the #2596 arm receipt. */

void ns_rtbg_disarm(const char *why)
{
	if (!g_rtbg_armed)
		return;
	__atomic_store_n(&g_rtbg_armed, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&ns_rtbg_armed_flag, 0u, __ATOMIC_RELEASE);
	const size_t len = (size_t)(g_rtbg_plan.hi - g_rtbg_plan.lo);
	const int rc = ns_rtbg_protect((uintptr)ns_rtbg_natmem(g_rtbg_plan.lo), len, PROT_READ | PROT_WRITE);
	const int rc2 = g_rtbg_emu_lo ? ns_rtbg_protect(g_rtbg_emu_lo, len, PROT_READ | PROT_WRITE) : 0;
	fprintf(stderr, "%s disarmed (%s) rc=%d emu_rc=%d\n", g_rtbg_tag, why, rc, rc2);
	ns_rtbg_summary();
	g_rtbg_plan.valid = false;
	/* A later generation (guest Restart) may re-arm either owner from scratch. */
	free(g_rtbg_focus_snap);
	g_rtbg_focus_snap = NULL;
	g_rtbg_focus_lo = g_rtbg_focus_hi = 0;
	g_rtbg_focus_checks = 0;
	g_rtbg_focus_changed = 0;
	g_rtbg_focus_change_reported = false;
}

/* Protect a validated plan in both views, run the in-band positive control,
 * and publish.  Shared by the #2011 band guard and the #2596 gap-2 watch; the
 * caller has set g_rtbg_tag, the period and the focus range.  Returns false
 * (nothing left protected) on any failure, with a receipt. */
bool ns_rtbg_arm_plan(const RtbPlan &plan)
{
	const uint32 host_page = plan.host_page;
	const size_t len = (size_t)(plan.hi - plan.lo);
	if (ns_rtbg_protect((uintptr)ns_rtbg_natmem(plan.lo), len, PROT_READ) != 0) {
		fprintf(stderr, "%s NOT armed: mprotect(PROT_READ) failed errno=%d "
		        "on natmem [%08x,%08x)\n", g_rtbg_tag, errno, plan.lo, plan.hi);
		return false;
	}
	/* The NATMEM_EMU alias is a second host mapping of the same pages; a store
	 * through it would land in the dump's flat frame yet bypass a NATMEM-only
	 * guard, which would falsely read as "no flat store".  Guard it when mapped. */
	uintptr emu_lo = 0;
	if (ns_m18_natmem_emu_base) {
		const uintptr cand = (uintptr)ns_m18_natmem_emu_base + plan.lo;
		if (ns_rtbg_protect(cand, len, PROT_READ) == 0)
			emu_lo = cand;
		else
			fprintf(stderr, "%s emu view NOT guarded: mprotect errno=%d "
			        "(stores through NATMEM_EMU are UNOBSERVED)\n", g_rtbg_tag, errno);
	}
	g_rtbg_plan = plan;
	g_rtbg_emu_lo = emu_lo;
	memset(g_rtbg_released, 0, sizeof(g_rtbg_released));
	g_rtbg_arm_ns = g_rtbg_last_rearm_ns = g_rtbg_last_alive_ns = ns_nkwg_now_ns();
	__atomic_store_n(&g_rtbg_armed, 1u, __ATOMIC_RELEASE);
	static bool s_atexit = false;
	if (!s_atexit) { s_atexit = true; atexit(ns_rtbg_summary); }
	/* In-band positive control (#2011 pre-registration): a host store of the
	 * probe word's own value.  It must be the guard's FIRST trap, trap once,
	 * and leave the word unchanged; otherwise the run is FATAL-HARNESS and the
	 * guard disarms rather than report an unproven zero. */
	{
		volatile uint32 *probe = (volatile uint32 *)ns_rtbg_natmem(plan.probe_ea);
		const uint64 before = __atomic_load_n(&g_rtbg_traps, __ATOMIC_ACQUIRE);
		const uint32 value = *probe;
		__atomic_store_n(&g_rtbg_selftest_active, 1u, __ATOMIC_RELEASE);
		*probe = value;
		__atomic_store_n(&g_rtbg_selftest_active, 0u, __ATOMIC_RELEASE);
		const uint64 after = __atomic_load_n(&g_rtbg_traps, __ATOMIC_ACQUIRE);
		const bool live = RtbSelfTestLive(before, after, g_rtbg_first_trap_ea, plan.probe_ea,
		                                  value, *probe);
		fprintf(stderr, "%s self-test probe=%08x value=%08x traps %llu -> %llu "
		        "first_trap_ea=%08x: %s\n", g_rtbg_tag, plan.probe_ea, value,
		        (unsigned long long)before, (unsigned long long)after, g_rtbg_first_trap_ea,
		        live ? "PASS (fault path LIVE)" : "FATAL-HARNESS (fault path not proven)");
		if (!live) {
			ns_rtbg_disarm("self-test failed: FATAL-HARNESS");
			return false;
		}
		/* Re-protect the probe page so the probe does not consume its first write. */
		const uintptr page = (uintptr)ns_rtbg_natmem(plan.probe_ea) & ~(uintptr)(host_page - 1);
		if (ns_rtbg_protect(page, host_page, PROT_READ) == 0) {
			const int idx = RtbPageIndex(plan, plan.probe_ea);
			__atomic_fetch_and(&g_rtbg_released[0][idx / 64], ~((uint64)1 << (idx % 64)),
			                   __ATOMIC_ACQ_REL);
		}
	}
	__atomic_store_n(&ns_rtbg_armed_flag, 1u, __ATOMIC_RELEASE);
	return true;
}

/* CPU thread, DEC seam, VM shadow published, SDR1 valid. */
static void ns_rtbg_arm(uint32 sdr1)
{
	static int s_req = -1;
	if (s_req < 0) {
		const char *env = getenv("NS_M18_RAMTOP_BAND_GUARD");
		if (!env || !*env || strcmp(env, "0") == 0)
			s_req = 0;
		else if (strcmp(env, "1") != 0) {
			fprintf(stderr, "[RAMTOP-BAND-GUARD] NOT armed: NS_M18_RAMTOP_BAND_GUARD=%s is not "
			        "\"1\" (configuration error; nothing protected)\n", env);
			s_req = 0;
		} else
			s_req = 1;
	}
	if (s_req == 0 || g_rtbg_armed || g_rtbg_plan.valid)
		return;
	const uint32 host_page = (uint32)getpagesize();
	const RtbPlan plan = RtbPlanFor((uint32)RAMBase, (uint32)RAMSize, sdr1 & 0xffff0000u, host_page);
	if (!plan.valid) {
		fprintf(stderr, "[RAMTOP-BAND-GUARD] NOT armed: reason=%s ram=[%08x,+%08x) sdr1=%08x "
		        "host_page=0x%x\n", RtbRefusalName(plan.refusal), (uint32)RAMBase,
		        (uint32)RAMSize, sdr1, host_page);
		s_req = 0;   /* refuse once; never guess a different band */
		return;
	}
	g_rtbg_tag = kRtbgTagRamtop;
	g_rtbg_rearm_period_ns = UINT64_C(1000000000);
	g_rtbg_focus_lo = g_rtbg_focus_hi = 0;
	if (!ns_rtbg_arm_plan(plan)) {
		s_req = 0;
		return;
	}
	fprintf(stderr, "[RAMTOP-BAND-GUARD] armed: guarded=[%08x,%08x) host_pages=%u x 0x%x "
	        "views=natmem(VMBaseDiff)%s htab=%08x (never protected) sdr1=%08x "
	        "releases+logs every trapped store (observer: no refusal, no redirect); "
	        "re-protect period 1 s; log budget %llu rows\n",
	        plan.lo, plan.hi, plan.pages, host_page,
	        g_rtbg_emu_lo ? "+emu(NATMEM_EMU alias)" : " (emu alias NOT guarded)",
	        sdr1 & 0xffff0000u, sdr1, (unsigned long long)RTBG_LOG_BUDGET);
}

/* CPU thread (tick).  Compare the focus bytes with the arm-time snapshot and
 * print the first change once, with the first changed word and the trap count
 * so far, so a change that no trap names still gets a time bound. */
static void ns_rtbg_focus_check(uint64 now)
{
	if (!g_rtbg_focus_snap || g_rtbg_focus_hi <= g_rtbg_focus_lo)
		return;
	const uint8 *cur = (const uint8 *)ns_rtbg_natmem(g_rtbg_focus_lo);
	const uint32 n = g_rtbg_focus_hi - g_rtbg_focus_lo;
	uint32 changed = 0, first = 0, last = 0;
	for (uint32 i = 0; i < n; ++i)
		if (cur[i] != g_rtbg_focus_snap[i]) {
			if (changed == 0) first = i;
			last = i;
			changed++;
		}
	g_rtbg_focus_changed = changed;
	g_rtbg_focus_first = first;
	g_rtbg_focus_last = last;
	g_rtbg_focus_checked_ns = now;
	g_rtbg_focus_checks++;
	if (changed && !g_rtbg_focus_change_reported) {
		g_rtbg_focus_change_reported = true;
		const uint32 w = first & ~3u;
		uint32 was = 0, is = 0;
		for (unsigned b = 0; b < 4 && w + b < n; ++b) {
			was = (was << 8) | g_rtbg_focus_snap[w + b];
			is = (is << 8) | cur[w + b];
		}
		fprintf(stderr, "%s FOCUS-CHANGED first seen at since_arm=%.1f ms: %u byte(s) differ "
		        "from the arm snapshot, first at %08x (word %08x -> %08x), last at %08x; "
		        "focus_traps so far=%llu%s\n",
		        g_rtbg_tag, (double)(now - g_rtbg_arm_ns) / 1e6, changed,
		        g_rtbg_focus_lo + first, was, is, g_rtbg_focus_lo + last,
		        (unsigned long long)g_rtbg_focus_traps,
		        g_rtbg_focus_traps ? "" : " (NO in-gap trap yet: writer UNOBSERVED so far)");
	}
}

static void ns_rtbg_tick(void)
{
	const uint64 now = ns_nkwg_now_ns();
	if (now - g_rtbg_last_rearm_ns >= g_rtbg_rearm_period_ns) {
		g_rtbg_last_rearm_ns = now;
		ns_rtbg_focus_check(now);
		for (unsigned v = 0; v < 2; ++v) {
			const uintptr base = v == 0 ? (uintptr)ns_rtbg_natmem(g_rtbg_plan.lo) : g_rtbg_emu_lo;
			if (!base) continue;
			for (unsigned w = 0; w < RTB_MAX_PAGES / 64; ++w) {
				uint64 bits = __atomic_exchange_n(&g_rtbg_released[v][w], (uint64)0, __ATOMIC_ACQ_REL);
				while (bits) {
					const unsigned b = (unsigned)__builtin_ctzll(bits);
					bits &= bits - 1;
					const unsigned idx = w * 64u + b;
					if (idx >= g_rtbg_plan.pages) continue;
					if (ns_rtbg_protect(base + (uintptr)idx * g_rtbg_plan.host_page,
					                    g_rtbg_plan.host_page, PROT_READ) == 0)
						g_rtbg_rearms++;
				}
			}
		}
	}
	if (now - g_rtbg_last_alive_ns < UINT64_C(30000000000))
		return;
	g_rtbg_last_alive_ns = now;
	fprintf(stderr, "%s alive since_arm=%.1fs traps=%llu logged=%llu rearms=%llu "
	        "ijit-natmem=%llu jit-block=%llu jit-unknown=%llu host=%llu focus_traps=%llu\n",
	        g_rtbg_tag, (double)(now - g_rtbg_arm_ns) / 1e9, (unsigned long long)g_rtbg_traps,
	        (unsigned long long)g_rtbg_logged, (unsigned long long)g_rtbg_rearms,
	        (unsigned long long)(g_rtbg_lane_count[RTB_LANE_IJIT_NATMEM][0] + g_rtbg_lane_count[RTB_LANE_IJIT_NATMEM][1]),
	        (unsigned long long)(g_rtbg_lane_count[RTB_LANE_JIT_BLOCK][0] + g_rtbg_lane_count[RTB_LANE_JIT_BLOCK][1]),
	        (unsigned long long)(g_rtbg_lane_count[RTB_LANE_JIT_UNKNOWN][0] + g_rtbg_lane_count[RTB_LANE_JIT_UNKNOWN][1]),
	        (unsigned long long)(g_rtbg_lane_count[RTB_LANE_HOST][0] + g_rtbg_lane_count[RTB_LANE_HOST][1]),
	        (unsigned long long)g_rtbg_focus_traps);
}

/* Returns true when the fault was in a guarded view and has been released. */
static bool ns_rtbg_fault(sigsegv_info_t *sip, uintptr addr, uint32 cpu_pc, uint32 cpu_lr,
                          uint32 cpu_msr, sigsegv_return_t *ret)
{
	const size_t len = (size_t)(g_rtbg_plan.hi - g_rtbg_plan.lo);
	const uintptr nat_lo = (uintptr)ns_rtbg_natmem(g_rtbg_plan.lo);
	unsigned view;
	uintptr view_lo;
	if (addr >= nat_lo && addr < nat_lo + len) { view = 0; view_lo = nat_lo; }
	else if (g_rtbg_emu_lo && addr >= g_rtbg_emu_lo && addr < g_rtbg_emu_lo + len) { view = 1; view_lo = g_rtbg_emu_lo; }
	else return false;
	const uint32 ea = g_rtbg_plan.lo + (uint32)(addr - view_lo);
	const uintptr fault_pc = (uintptr)sigsegv_get_fault_instruction_address(sip);
	bool in_jit = false, owner_known = false;
	uint32 owner_pc = 0, owner_insns = 0;
	size_t native_off = 0, native_size = 0;
#if defined(USE_AARCH64_JIT)
	in_jit = (fault_pc & 3u) == 0 && ppc_jit_pc_in_cache((const void *)fault_pc);
	if (in_jit)
		owner_known = ppc_jit_aarch64_native_owner((const void *)fault_pc, &owner_pc,
		                                           &owner_insns, &native_off, &native_size);
#endif
	const RtbRealmSnap snap = ns_rtbg_realm;
	const bool selftest = __atomic_load_n(&g_rtbg_selftest_active, __ATOMIC_ACQUIRE) != 0;
	const int lane = RtbClassify(selftest, in_jit, owner_known, RtbRealmCovers(snap, ea));
	const unsigned dr = (cpu_msr & 0x10u) ? 1u : 0u;
	const uint32 guest_pc = lane == RTB_LANE_IJIT_NATMEM ? snap.pc
	                      : (lane == RTB_LANE_JIT_BLOCK ? owner_pc : cpu_pc);
	const uint64 ordinal = __atomic_add_fetch(&g_rtbg_traps, 1ull, __ATOMIC_ACQ_REL);
	if (ordinal == 1)
		g_rtbg_first_trap_ea = ea;
	__atomic_add_fetch(&g_rtbg_lane_count[lane][dr], 1ull, __ATOMIC_RELAXED);
	ns_rtbg_note_writer(guest_pc, lane, ea);
    if (__atomic_exchange_n(&g_wp4_native_read_guard,0u,__ATOMIC_ACQ_REL)) {
        // This fixture's inaccessible page cannot be sampled until released.
        // The original generated LDR then retries; no operand is synthesized.
        const uintptr test_page=addr & ~(uintptr)(g_rtbg_plan.host_page-1u);
        if (ns_rtbg_protect(test_page,g_rtbg_plan.host_page,PROT_READ|PROT_WRITE)!=0) return false;
    }
	const uint32 word_before = *(volatile uint32 *)ns_rtbg_natmem(ea & ~3u);
	const uintptr page = addr & ~(uintptr)(g_rtbg_plan.host_page - 1);
	if (ns_rtbg_protect(page, g_rtbg_plan.host_page, PROT_READ | PROT_WRITE) != 0) {
		fprintf(stderr, "%s FATAL: release mprotect failed errno=%d ea=%08x\n",
		        g_rtbg_tag, errno, ea);
		return false;
	}
	const int idx = RtbPageIndex(g_rtbg_plan, ea);
	if (idx >= 0)
		__atomic_fetch_or(&g_rtbg_released[view][idx / 64], (uint64)1 << (idx % 64),
		                  __ATOMIC_ACQ_REL);
	/* #2596: a trap inside the unwidened focus range (gap 2) always gets a row,
	 * up to its own budget, even after the main budget is spent, so a late
	 * record store cannot hide behind earlier bank-tail rows. */
	const bool in_focus = g_rtbg_focus_hi > g_rtbg_focus_lo &&
	                      ea - g_rtbg_focus_lo < g_rtbg_focus_hi - g_rtbg_focus_lo;
	/* The arm-time probe is our own store of an unchanged word: it gets its row
	 * but is not a writer, so it must not turn "CHANGED WITH NO TRAP" into "see
	 * the rows". */
	if (in_focus && lane != RTB_LANE_SELFTEST)
		__atomic_add_fetch(&g_rtbg_focus_traps, 1ull, __ATOMIC_RELAXED);
	const bool main_row = __atomic_add_fetch(&g_rtbg_logged, 1ull, __ATOMIC_RELAXED) <= RTBG_LOG_BUDGET;
	const bool focus_row = in_focus &&
		__atomic_add_fetch(&g_rtbg_focus_logged, 1ull, __ATOMIC_RELAXED) <= RTBG_FOCUS_LOG_BUDGET;
	if (main_row || focus_row) {
		Dl_info di = {};
		const char *sym = (!in_jit && dladdr((const void *)fault_pc, &di) && di.dli_sname)
			? di.dli_sname : (in_jit ? "<jit-cache>" : "?");
		fprintf(stderr, "%s TRAP #%llu lane=%s ea=%08x page=%08x view=%s "
		        "guest_pc=%08x msr=%08x dr=%u realm{pc=%08x ea=%08x w=%u wr=%u kind=%u} "
		        "owner_block=%08x(%s insns=%u native=+0x%zx) cpu_pc=%08x cpu_lr=%08x "
		        "word_before=%08x host_pc=%p host_sym=%s t_ms=%.1f%s\n",
		        g_rtbg_tag, (unsigned long long)ordinal, RtbLaneName(lane), ea,
		        g_rtbg_plan.lo + (uint32)idx * g_rtbg_plan.host_page, view ? "emu" : "natmem",
		        guest_pc, cpu_msr, dr, snap.pc, snap.ea, snap.width, snap.write, snap.kind,
		        owner_pc, owner_known ? "jit-owner" : (in_jit ? "jit-unknown" : "not-jit"),
		        owner_insns, native_off, cpu_pc, cpu_lr, word_before, (void *)fault_pc, sym,
		        (double)(ns_nkwg_now_ns() - g_rtbg_arm_ns) / 1e6,
		        g_rtbg_focus_hi > g_rtbg_focus_lo ? (in_focus ? " in_gap=1" : " in_gap=0") : "");
	}
	*ret = SIGSEGV_RETURN_SUCCESS;
	return true;
}

/* Name the host image and symbol that own a fatal host PC (#1608 follow-up).
 *
 * WHY: the fatal print gave only a raw host `pc`. macOS loads the executable at an
 * ASLR-slid address, so `atos -o SheepShaver <pc>` without `-l <load address>`
 * resolves against the unslid image and names an unrelated function. On 2026-09-16
 * that attributed a C++ interpreter fault to JIT code and sent an investigation the
 * wrong way. This prints the containing image path, its load address and slide, and
 * a ready `atos -o ... -l ...` line, so the pc can be symbolised exactly offline.
 *
 * `host-sym` comes from dladdr(), which on macOS reports the nearest symbol it can see
 * in that image, NOT necessarily the function containing pc (a static/inlined function
 * has no visible entry, so a far-away preceding symbol can be named). Do not print a
 * symbol-relative offset from dli_saddr: a shared-cache observation disagreed with
 * atos by 0x2d0 (#1734), so it could point an investigator at the wrong instruction.
 * The name is only a hint and the atos line is the authority. A pc in anonymous memory
 * (the JIT cache, or a wild jump) has no image, and that is printed explicitly rather
 * than omitted.
 *
 * Signal-safety: dladdr() and the dyld image iteration are not async-signal-safe, but
 * this handler already calls fprintf() and much heavier dumps after this point. They
 * only read dyld's image list; the residual risk is a fault taken while dyld itself
 * holds its lock, which would hang here instead of printing -- and in that case the
 * raw pc/ea lines above have already been written. */
static void ns_sigsegv_print_host_image(const void *pc)
{
	Dl_info info;
	memset(&info, 0, sizeof(info));
	if (pc == NULL || dladdr(pc, &info) == 0 || info.dli_fname == NULL) {
		fprintf(stderr, "  host-image none (pc is not inside a loaded image: "
		        "JIT cache, anonymous mapping or wild branch)\n");
		return;
	}
	if (info.dli_sname != NULL)
		fprintf(stderr, "  host-sym %s (nearest visible symbol; offset unavailable; "
		        "confirm with atos)\n", info.dli_sname);
	else
		fprintf(stderr, "  host-sym unavailable (no visible symbol precedes pc)\n");
#if defined(__APPLE__)
	const uint32_t count = _dyld_image_count();
	for (uint32_t i = 0; i < count; i++) {
		const char *name = _dyld_get_image_name(i);
		if (name == NULL || strcmp(name, info.dli_fname) != 0)
			continue;
		const struct mach_header *header = _dyld_get_image_header(i);
		const intptr_t slide = _dyld_get_image_vmaddr_slide(i);
		fprintf(stderr, "  host-image %s load=%p slide=0x%lx\n", name,
		        (void *)header, (unsigned long)slide);
		fprintf(stderr, "  host-atos atos -o '%s' -l %p %p\n", name,
		        (void *)header, pc);
		return;
	}
	/* dladdr named a file dyld's list does not carry under the same string. */
	fprintf(stderr, "  host-image %s load=unavailable\n", info.dli_fname);
#else
	fprintf(stderr, "  host-image %s (load address not printed on this host)\n",
	        info.dli_fname);
#endif
}

sigsegv_return_t sigsegv_handler(sigsegv_info_t *sip)
{
    // Count before every recovery, including the screen path: a successful
    // emulation of a fault is not proof that the original native word retired.
    wp4_context_native::note_fault();
    saverec_return_gap();
#if ENABLE_VOSF
	// Handle screen fault
	extern bool Screen_fault_handler(sigsegv_info_t *sip);
	if (Screen_fault_handler(sip))
		return SIGSEGV_RETURN_SUCCESS;
#endif

	const uintptr addr = (uintptr)sigsegv_get_fault_address(sip);
	/* #2985 residue (1): ONE read of the CPU pointer for the whole handler (see
	 * ns_cpu_fault_snapshot: why a snapshot, why not NsCpuRef, and what stays unprotected).
	 * Every test and use below, and dump_registers_of/dump_log_of, use this copy. */
	sheepshaver_cpu * const cpu = ns_cpu_fault_snapshot();

	/* #1882 NS_M18_NK_WINDOW_GUARD (default-off): a store into the protected
	 * NanoKernel window.  Serviced (released) writers return here; a refused
	 * foreign store falls through so the ordinary fatal dump and exit code 70
	 * are unchanged.  Unarmed cost: one relaxed load of a zero word. */
	if (__atomic_load_n(&g_nkwg_armed, __ATOMIC_ACQUIRE)) {
		sigsegv_return_t nkwg_ret = SIGSEGV_RETURN_FAILURE;
		/* sigsegv_handler is sheepshaver_cpu's friend; the guard is not. */
		const uint32 nkwg_pc = cpu ? (uint32)cpu->pc() : 0u;
		const uint32 nkwg_lr = cpu ? (uint32)cpu->lr() : 0u;
		if (ns_nk_window_guard_fault(sip, addr, nkwg_pc, nkwg_lr, &nkwg_ret))
			return nkwg_ret;
	}

	/* #2011 NS_M18_RAMTOP_BAND_GUARD (default-off): a store into the protected
	 * ram_top band.  Always released (observer); unarmed cost: one load. */
	if (__atomic_load_n(&g_rtbg_armed, __ATOMIC_ACQUIRE)) {
		sigsegv_return_t rtbg_ret = SIGSEGV_RETURN_FAILURE;
		const uint32 rtbg_pc = cpu ? (uint32)cpu->pc() : 0u;
		const uint32 rtbg_lr = cpu ? (uint32)cpu->lr() : 0u;
		const uint32 rtbg_msr = cpu ? (uint32)cpu->msr_reg() : 0u;
		if (ns_rtbg_fault(sip, addr, rtbg_pc, rtbg_lr, rtbg_msr, &rtbg_ret))
			return rtbg_ret;
	}

#if defined(__APPLE__) && defined(_STRUCT_ARM_THREAD_STATE64)
	// NS_M18_EDP_FASTMEM probe: the DR emulator's direct read of the (protected)
	// NATMEM_EMU EDP page. Decode + serve (IPL cell from live, CB from forge) + count.
	if (g_edp_fm_active && g_edp_fm_host_lo && addr >= g_edp_fm_host_lo && addr < g_edp_fm_host_hi) {
		void *ts = sigsegv_get_thread_state(sip);
		if (ts && ns_m18_edp_fastmem_dispatch(addr, ts))
			return SIGSEGV_RETURN_STATE_MODIFIED;
		fprintf(stderr, "[EDP-FASTMEM] FATAL: in-range fault not serviced (host 0x%lx)\n", (unsigned long)addr);
		return SIGSEGV_RETURN_FAILURE;
	}
#endif

	// Machine Layer M1: MMIO bus dispatch (MACHINE-LAYER-PLAN.md section 2b, JIT
	// path). Must run BEFORE any legacy skip (and before the ROM-write check
	// below) so no device-space access is silently eaten. Inactive on the
	// paravirtual default (predicted-untaken branch).
#if defined(__APPLE__) && defined(_STRUCT_ARM_THREAD_STATE64)
	if (mmio_bus_active) {
		uint32 gaddr = (uint32)((uintptr)addr - VMBaseDiff);   // host -> guest
		if (MMIOBusInRange(gaddr)) {
			void *ts = sigsegv_get_thread_state(sip);
			if (ts && MMIOMachFaultDispatch(gaddr, ts))
				return SIGSEGV_RETURN_STATE_MODIFIED;
			fprintf(stderr, "[MMIO] FATAL: in-range fault not serviced (gaddr=0x%08x)\n", gaddr);
			return SIGSEGV_RETURN_FAILURE;
		}
	}
#endif

#if HAVE_SIGSEGV_SKIP_INSTRUCTION
	// Ignore writes to ROM
	if ((addr - (uintptr)ROMBaseHost) < ROM_SIZE) {
		/* #2927: count-only; pc is the CPU's published PC (block entry under the JIT). */
		ns_ct_hit(NS_CT_ROM_WRITE_DROP, cpu != NULL ? (uint32)cpu->pc() : 0);
		return SIGSEGV_RETURN_SKIP_INSTRUCTION;
	}

	// Get program counter of target CPU (cpu: the snapshot taken at entry)
	if (cpu == NULL) {
		/* A guest fault arrived before the CPU object exists (or after teardown), so
		 * there is no PC to classify against. Dereferencing it here CRASHED THE FAULT
		 * HANDLER ITSELF: measured EXC_BAD_ACCESS / KERN_INVALID_ADDRESS at 0x42c, which
		 * is exactly the PC field's offset from a NULL base -- an opaque SIGSEGV-inside-
		 * SIGSEGV death instead of a diagnosable condition.
		 *
		 * Reproduced by booting an OldWorld ROM through a profile that leaves the
		 * NewWorld/M18 gates on (`sheep boot --profile oracle-86-cfm-watch`): the boot
		 * faults early and the handler died on this line. Guarding it does not fix that
		 * mismatch -- it converts a crash into a message that says where to look, which
		 * is the difference between an unreportable bug and a ticket.
		 *
		 * Rate-limited: a handler that floods on every fault is its own denial of
		 * service. */
		static int reported = 0;
		if (reported < 5) {
			reported++;
			fprintf(stderr, "[SIGSEGV] fault at %p with NO CPU object yet "
			        "(no published CPU: before init or during teardown) -- cannot "
			        "classify; failing the access. This is "
			        "normally an init-order or ROM/machine-profile mismatch (e.g. an "
			        "OldWorld ROM booted with NewWorld gates on).\n", (void *)addr);
		}
		return SIGSEGV_RETURN_FAILURE;
	}
	const uint32 pc = cpu->pc();
	
	// Fault in Mac ROM or RAM?
	bool mac_fault = (pc >= ROMBase && pc < (ROMBase + ROM_AREA_SIZE)) || guest_range_ok(pc, RAMBase, RAMSize) || (pc >= DR_CACHE_BASE && pc < (DR_CACHE_BASE + DR_CACHE_SIZE));   // #1173: guest_ptr_bounds.h
	if (mac_fault) {

		// Legacy PC-keyed skip hacks (installer probes, serial-driver device
		// probes). PARAVIRTUAL ONLY: on the newworld fidelity profile and the
		// NS_MMIO_BUS=1 named third config these would silently eat MMIO
		// accesses the bus must see (MACHINE-LAYER-PLAN.md section 2b).
		if (!MachineUsesMMIOBus()) {

			// "VM settings" during MacOS 8 installation
			if (pc == ROMBase + 0x488160 && cpu->gpr(20) == 0xf8000000)
				return SIGSEGV_RETURN_SKIP_INSTRUCTION;

			// MacOS 8.5 installation
			else if (pc == ROMBase + 0x488140 && cpu->gpr(16) == 0xf8000000)
				return SIGSEGV_RETURN_SKIP_INSTRUCTION;

			// MacOS 8 serial drivers on startup
			else if (pc == ROMBase + 0x48e080 && (cpu->gpr(8) == 0xf3012002 || cpu->gpr(8) == 0xf3012000))
				return SIGSEGV_RETURN_SKIP_INSTRUCTION;

			// MacOS 8.1 serial drivers on startup
			else if (pc == ROMBase + 0x48c5e0 && (cpu->gpr(20) == 0xf3012002 || cpu->gpr(20) == 0xf3012000))
				return SIGSEGV_RETURN_SKIP_INSTRUCTION;
			else if (pc == ROMBase + 0x4a10a0 && (cpu->gpr(20) == 0xf3012002 || cpu->gpr(20) == 0xf3012000))
				return SIGSEGV_RETURN_SKIP_INSTRUCTION;

			// MacOS 8.6 serial drivers on startup (with DR Cache and OldWorld ROM)
			else if ((pc - DR_CACHE_BASE) < DR_CACHE_SIZE && (cpu->gpr(16) == 0xf3012002 || cpu->gpr(16) == 0xf3012000))
				return SIGSEGV_RETURN_SKIP_INSTRUCTION;
			else if ((pc - DR_CACHE_BASE) < DR_CACHE_SIZE && (cpu->gpr(20) == 0xf3012002 || cpu->gpr(20) == 0xf3012000))
				return SIGSEGV_RETURN_SKIP_INSTRUCTION;
		}

		// Ignore writes to the zero page (SheepMem; both profiles)
		if ((uint32)(addr - SheepMem::ZeroPage()) < (uint32)SheepMem::PageSize())
			return SIGSEGV_RETURN_SKIP_INSTRUCTION;

		// Ignore all other faults, if requested. PARAVIRTUAL ONLY: on the
		// newworld profile and the NS_MMIO_BUS=1 named third config an
		// unexpected fault must abort loudly, not be silently skipped
		// (MACHINE-LAYER-PLAN.md section 2b / section 6).
		// #2847 PK-0: newclassic forces this off regardless of the pref (which
		// defaults TRUE). A skipped faulting store would make "the emulator ran"
		// unfalsifiable, which is how June's Path A "passed NK init".
		if (!MachineUsesMMIOBus() && !MachineProfileIsNewClassic() &&
		    PrefsFindBool("ignoresegv"))
			return SIGSEGV_RETURN_SKIP_INSTRUCTION;
	}
#else
#error "FIXME: You don't have the capability to skip instruction within signal handlers"
#endif

#if defined(__APPLE__) && defined(_STRUCT_ARM_THREAD_STATE64) && defined(USE_AARCH64_JIT)
	/* #2620 NS_PAST_RAM_UNASSIGNED (DEFAULT ON, =0 is the retained rollback control): a JIT
	 * guest load/store through the NATMEM base to an UNBACKED guest-physical address (past RAM,
	 * outside the ROM area; the MMIO hull already returned above) is emulated as an unassigned
	 * bus access, QEMU-style: loads read 0, stores are dropped, the host pc steps over the
	 * access. WHY (technical) and the oracle quote: past_ram_unassigned.h. WHY (plain): a single
	 * wild guest pointer (#2620, lbz 0xdedce9db, 9.2.2 VM off) used to kill the emulator here.
	 *
	 * Placed on the already-fatal path ONLY: every serviced fault returned above, so no access
	 * that worked before can change behaviour. Bounds (do not widen without new evidence): JIT
	 * register-offset forms only, base register == VMBaseDiff exactly, guest VM shadow off, and
	 * the host MMU reports no mapping at all for the faulting page. Anything else falls through
	 * to the unchanged fatal report and exit 70. It does not make the guest's pointer correct:
	 * the guest reads 0 where it expected data, and may fail later on its own terms. */
	{
		const uintptr_t pru_pc = (uintptr_t)sigsegv_get_fault_instruction_address(sip);
		const bool pru_in_jit = (pru_pc & 3u) == 0 && ppc_jit_pc_in_cache((const void *)pru_pc);
		_STRUCT_ARM_THREAD_STATE64 *pru_ts = pru_in_jit
			? (_STRUCT_ARM_THREAD_STATE64 *)sigsegv_get_thread_state(sip) : NULL;
		if (pru_ts) {
			/* Host MMU authority: mach_vm_region returns the first region at or ABOVE the
			 * address, so the page is unbacked iff none starts at or below it. A mapped but
			 * protected page (a guard with its own owner) is refused. Runs on the Mach
			 * exception thread, not in a signal context, and only on this fatal path. */
			mach_vm_address_t r_addr = (mach_vm_address_t)addr;
			mach_vm_size_t r_size = 0;
			vm_region_basic_info_data_64_t r_info;
			mach_msg_type_number_t r_cnt = VM_REGION_BASIC_INFO_COUNT_64;
			mach_port_t r_obj = MACH_PORT_NULL;
			const kern_return_t r_kr = mach_vm_region(mach_task_self(), &r_addr, &r_size,
				VM_REGION_BASIC_INFO_64, (vm_region_info_t)&r_info, &r_cnt, &r_obj);
			const bool pru_unmapped = r_kr != KERN_SUCCESS || r_addr > (mach_vm_address_t)addr;
			uint64_t pru_x[31];
			for (int i = 0; i < 29; i++) pru_x[i] = pru_ts->__x[i];
			pru_x[29] = pru_ts->__fp; pru_x[30] = pru_ts->__lr;
			const uint32_t pru_insn = *(const volatile uint32_t *)pru_pc;
			const PastRamDecision pru = past_ram_unassigned_classify(
				pru_insn, (uint64_t)addr, (uint64_t)VMBaseDiff, pru_x, true, pru_unmapped,
				ns_m18_vm_shadow_active_flag != 0, (uint32_t)RAMBase, (uint32_t)RAMSize,
				(uint32_t)ROMBase, (uint32_t)ROM_AREA_SIZE);
			static int s_pru_state = -1;   /* -1 unread, 0 off, 1 on; Mach handler thread only */
			if (s_pru_state < 0) {
				const char *e = getenv("NS_PAST_RAM_UNASSIGNED");
				bool refused = false;
				s_pru_state = past_ram_unassigned_enabled(e, &refused) ? 1 : 0;
				if (refused)
					fprintf(stderr, "[PAST-RAM] REFUSED NS_PAST_RAM_UNASSIGNED='%s' (use 1 or 0); "
					        "keeping the default (on)\n", e);
			}
			uint32_t blk = 0, blk_insns = 0;
			size_t blk_off = 0, blk_size = 0;
			if (!ppc_jit_aarch64_native_owner((const void *)pru_pc, &blk, &blk_insns,
			                                  &blk_off, &blk_size))
				blk = 0;
			const unsigned bytes = 1u << pru.acc.size_log2;
			if (pru.verdict == PRU_CLAIM && s_pru_state == 1) {
				static uint64_t s_pru_loads = 0, s_pru_stores = 0;
				const uint64_t n = pru.acc.is_load ? ++s_pru_loads : ++s_pru_stores;
				ns_ct_hit(pru.acc.is_load ? NS_CT_PAST_RAM_READ0 : NS_CT_PAST_RAM_STORE_DROP, blk);
				if (past_ram_should_report(s_pru_loads + s_pru_stores))
					fprintf(stderr, "[PAST-RAM] unassigned %s size=%u ea=0x%08x -> %s "
					        "guest_block=0x%08x cpu_pc=0x%08x host_pc=%p a64=0x%08x "
					        "ram=[0x%08x,+0x%08x) %s#%llu total=%llu "
					        "(NS_PAST_RAM_UNASSIGNED=0 restores the fatal SIGSEGV)\n",
					        pru.acc.is_load ? "load" : "store", bytes, pru.guest_ea,
					        pru.acc.is_load ? "read 0" : "dropped", blk, (uint32)cpu->pc(),
					        (void *)pru_pc, pru_insn, (uint32)RAMBase, (uint32)RAMSize,
					        pru.acc.is_load ? "load" : "store", (unsigned long long)n,
					        (unsigned long long)(s_pru_loads + s_pru_stores));
				if (pru.acc.is_load && pru.acc.rt != 31)
					pru_ts->__x[pru.acc.rt] = 0;   /* zero-extended, as the LDR would */
				arm_thread_state64_set_pc_fptr(*pru_ts, (void *)(pru_pc + 4));
				return SIGSEGV_RETURN_STATE_MODIFIED;
			}
			/* Not claimed. Name why when the access WAS a NATMEM-based JIT access, so the fatal
			 * report below says which bound kept it fatal. Prints additionally; exit stays 70. */
			if (pru.verdict == PRU_CLAIM || pru.verdict == PRU_IN_RAM_OR_ROM ||
			    pru.verdict == PRU_HOST_MAPPED || pru.verdict == PRU_VM_ON)
				fprintf(stderr, "[PAST-RAM] NOT CLAIMED reason=%s %s size=%u ea=0x%08x "
				        "guest_block=0x%08x (fault stays fatal)\n",
				        pru.verdict == PRU_CLAIM ? "off(NS_PAST_RAM_UNASSIGNED=0)"
				                                 : past_ram_refusal_name(pru.verdict),
				        pru.acc.is_load ? "load" : "store", bytes, pru.guest_ea, blk);
		}
	}
#endif

	PkHostFaultReport((uint64)(uintptr_t)sigsegv_get_fault_address(sip));   // #2847 PK-0
	fprintf(stderr, "SIGSEGV\n");
	fprintf(stderr, "  pc %p\n", sigsegv_get_fault_instruction_address(sip));
	fprintf(stderr, "  ea %p\n", sigsegv_get_fault_address(sip));
	ns_sigsegv_print_host_image((const void *)sigsegv_get_fault_instruction_address(sip));
#if defined(__aarch64__)
	/* A generated-code PC is anonymous to the normal symbolizer. Preserve its
	 * raw word while the cache is still mapped so the next run can name the bad
	 * addressing form; plainly, a bare JIT address is otherwise unactionable. */
	const uintptr_t fault_pc =
		(uintptr_t)sigsegv_get_fault_instruction_address(sip);
	const bool fault_in_jit = (fault_pc & 3u) == 0
#if defined(USE_AARCH64_JIT)
		&& ppc_jit_pc_in_cache((const void *)fault_pc)
#else
		&& false
#endif
		;
	if (fault_in_jit)
		fprintf(stderr, "  a64-insn 0x%08x\n",
		        *(const volatile uint32_t *)fault_pc);
#if defined(USE_AARCH64_JIT)
	if (fault_in_jit) {
		uint32_t guest_pc = 0, guest_insns = 0;
		size_t native_offset = 0, native_size = 0;
		if (ppc_jit_aarch64_native_owner(
				(const void *)fault_pc, &guest_pc, &guest_insns,
				&native_offset, &native_size))
			fprintf(stderr,
			        "  jit-owner guest=0x%08x insns=%u native=+0x%zx/0x%zx\n",
			        guest_pc, guest_insns, native_offset, native_size);
		else
			fprintf(stderr, "  jit-owner unavailable (not a live block)\n");
		/* #2107: the fatal path already knows the exact live native PC. Print the
		 * optional compile-time PPC word now, before later guest-memory dumps can
		 * themselves fault. This reads only immutable live-block sidecar metadata;
		 * no allocation, guest pointer read, or cache mutation occurs here. */
		ppc_jit_aarch64_fatal_map_dump((const void *)fault_pc, stderr);
		/* The opt-in entry witness holds only registers captured before the
		 * matched PPC body. A wild guest r3 must not trigger a second fault while
		 * reporting the first one. */
		ppc_jit_aarch64_target_entry_fatal_dump(stderr);
	}
#endif
#if defined(__APPLE__) && defined(_STRUCT_ARM_THREAD_STATE64)
	if (fault_in_jit) {
		void *raw_state = sigsegv_get_thread_state(sip);
		if (raw_state) {
			const _STRUCT_ARM_THREAD_STATE64 *state =
				(const _STRUCT_ARM_THREAD_STATE64 *)raw_state;
			/* JIT memory forms use x19 as the host base and w0 as guest EA;
			 * printing both separates a bad opcode from a clobbered address. */
			fprintf(stderr,
			        "  a64-regs x0=%016llx x1=%016llx x19=%016llx x20=%016llx\n",
			        (unsigned long long)state->__x[0],
			        (unsigned long long)state->__x[1],
			        (unsigned long long)state->__x[19],
			        (unsigned long long)state->__x[20]);
			/* The sidecar names which saved x21..x28 registers still own the
			 * mapped integer load's PPC base/index. Read only this Mach fault context: post-fault
			 * PPC state can be stale mid-block, and guest RAM may be unsafe. */
#if defined(USE_AARCH64_JIT)
			ppc_jit_aarch64_fatal_operands_dump((const void *)fault_pc,
			                                    state->__x, stderr);
#endif
		}
	}
#endif
#endif
	/* #1884: name a fatal fault that IS the interpreter's flat fetch of the guest PC.
	 *
	 * WHY (technical): on the VM-off lane the interpreter fetches with a plain
	 * vm_read_memory_4(pc) == *(VMBaseDiff + pc). A guest branch to a PC with no host
	 * backing (#1882: pc = lr = 0x291928f8 on a 256 MiB guest) faults right here, and the
	 * generic block below is byte-identical to an emulator bug. WHY (plain): the harness
	 * saw only EXIT=70 and could not tell "the guest jumped into nothing" from "we crashed".
	 *
	 * This runs only on the already-fatal path: every serviced fault (VOSF, EDP, MMIO, ROM
	 * write, legacy skips, zero page) returned above, so no working fetch can be turned into
	 * a fault by it and the interpreter's hot path gains no instruction. The host MMU at
	 * fault time is the authority for "backed", not a region list (guest_fetch_fault.h owns
	 * the predicate and its limits). It prints ADDITIONALLY: the "SIGSEGV" block, the dumps
	 * and exit code 70 below are unchanged, so every existing crash detector still fires.
	 *
	 * It does NOT establish that the guest has no translation for pc: vm_shadow=1 means the
	 * guest VM was live and the flat fetch may have ignored a valid guest mapping (the
	 * #1621/#1760 class), so read that field before calling it a guest bug. It also does not
	 * attribute a decode-cache predecode that ran past the block's first word (ea > pc). */
	{
#if defined(__aarch64__)
		const bool fetch_fault_in_jit = fault_in_jit;
#else
		const bool fetch_fault_in_jit = false;
#endif
		const uint32 fetch_pc = cpu->pc();
		const bool pc_in_rom_area =
			fetch_pc >= ROMBase && fetch_pc - ROMBase < ROM_AREA_SIZE;
		if (guest_fetch_fault_is_pc_fetch((uint64_t)addr, (uint64_t)VMBaseDiff, fetch_pc,
		                                  fetch_fault_in_jit, pc_in_rom_area)) {
			const bool in_ram = guest_range_ok(fetch_pc, RAMBase, RAMSize);
			const bool in_dr_cache =
				fetch_pc >= DR_CACHE_BASE && fetch_pc - DR_CACHE_BASE < DR_CACHE_SIZE;
			const bool in_arena = fetch_pc >= 0x68000000u && fetch_pc < 0x68100000u;
			fprintf(stderr,
			        "[GUEST-FETCH-FAULT] FATAL interpreter instruction fetch of guest "
			        "pc=0x%08x hit an unreadable host page: region=%s lr=0x%08x "
			        "ctr=0x%08x msr=0x%08x vm_shadow=%u ram=[0x%08x,+0x%08x) "
			        "(guest control transfer to a PC the flat fetch cannot read; "
			        "exit stays 70)\n",
			        fetch_pc,
			        guest_fetch_fault_region_label(in_ram, in_dr_cache, in_arena),
			        (uint32)cpu->lr(), (uint32)cpu->ctr(), (uint32)cpu->msr_reg(),
			        ns_m18_vm_shadow_active_flag != 0 ? 1u : 0u,
			        (uint32)RAMBase, (uint32)RAMSize);
#if defined(USE_AARCH64_JIT) && defined(__aarch64__)
			/* #2107: a matched JIT entry may precede this interpreter fetch.
			 * Retain its bounded, register-only history at this classified fatal
			 * seam; the rows do not identify the wild-fetch producer. The dump
			 * reads no guest memory and is silent unless explicitly armed. */
			ppc_jit_aarch64_target_entry_fatal_dump(stderr);
#endif
		}
	}
	// Dump the system-zone/free-block-tree on the crash path too — SIGSEGV skips
	// atexit, so the spin-only NS_M18_ZONE_DUMP is blind to a crash branch. No-op
	// unless NS_M18_ZONE_DUMP set;
	// idempotent; reads mapped RAM only (0x10000000 region), so it won't re-fault.
	ns_m18_zone_dump_now();
	// Machine Layer M1 acceptance instrumentation (Task 12): the atexit MMIO
	// stats dump is skipped when the diagnostic boot dies on a signal, so emit
	// the bus telemetry here, before the heavier register/disasm/trace dumps
	// that can themselves re-fault. The fault PC is a normal guest PC (not a
	// bus dispatch), so no device lock is held — reading the counters is safe.
	if (MachineUsesMMIOBus()) {
		MMIOBusDumpStats(stderr);
		MMIOMachFaultReport(stderr, "crash");   // #3174: plain counter reads
		// Machine Layer M3b (Task 3): Cuda protocol counters on the crash path
		// too — same reasoning, counters-read-only (CudaFormatStatsRegistered
		// snprintfs the registered instance's plain counters; returns 0 until
		// bus bring-up registers it, so paravirtual/early crashes stay silent).
		// 1024 like the atexit caller: the line outgrew 512 when the autopoll
		// skip-reason and busy-cause splits were added, and truncation here would
		// silently drop the transport state fields the crash path exists to show.
		char cuda_stats[1024];
		if (CudaFormatStatsRegistered(cuda_stats, sizeof(cuda_stats)))
			fprintf(stderr, "[CUDA] %s\n", cuda_stats);
		CudaDumpPacketTrace(stderr);   // no-op unless NS_CUDA_TRACE=1
		// Wave-2 W2-3: OpenPIC counters + the Q8 first-IACK record on the
		// crash path too (registered-instance formatters return 0 unless the
		// NS_NW_PIC bring-up registered the PIC — gated-off boots unchanged).
		char pic_stats[512];
		if (OpenPICFormatStatsRegistered(pic_stats, sizeof(pic_stats)))
			fprintf(stderr, "[PIC] %s\n", pic_stats);
		if (OpenPICFormatFirstIACKsRegistered(pic_stats, sizeof(pic_stats)))
			fprintf(stderr, "[PIC] first-iacks: %s\n", pic_stats);
	}
	// Machine Layer M2 acceptance instrumentation (Task 8): same reasoning for
	// the virtual-clock telemetry — the [VCLK] atexit dump never runs on the
	// signal-death path, and the seam DoD asserts mtspr_dec/mfspr_dec counts.
	if (VirtClockReady(&g_virt_clock))
		VirtClockDumpStats(&g_virt_clock, stderr);
	// Machine Layer M3a (Task 4): same reasoning for the DEC exception-delivery
	// telemetry — the heartbeat is periodic and the atexit path never runs on
	// signal death, so emit the counters here too. Newworld-only (the hook never
	// runs on paravirtual; keeps paravirtual crash output byte-identical).
	if (MachineProfileIsNewWorld()) {
		uint64_t exc[7];
		SheepExcStats(exc);
		/* W2-3: the 7th field (delivered_ext) prints only when the EXT source
		 * is configured — gated-off boots keep the 6-field line byte-identical. */
		char extbuf[40];
		extbuf[0] = 0;
		if (SheepExcExtConfigured())
			snprintf(extbuf, sizeof extbuf, " delivered_ext=%llu",
			         (unsigned long long)exc[6]);
		fprintf(stderr, "[EXC] delivered_dec=%llu deferred_ee=%llu deferred_depth=%llu "
		        "deferred_native=%llu delivered_sc=%llu delivered_program=%llu%s\n",
		        (unsigned long long)exc[0], (unsigned long long)exc[1],
		        (unsigned long long)exc[2], (unsigned long long)exc[3],
		        (unsigned long long)exc[4], (unsigned long long)exc[5], extbuf);
		/* Task C: the atexit selector dump does not fire on the signal-death
		 * path (same reasoning as the counters above) — dump explicitly. */
		exc_dump_sc_selectors();
		/* M7 Task A: host-irq latch counters on the crash path too (atexit
		 * never runs here). Silent unless NS_NW_HOST_IRQ armed the source. */
		char hirq_stats[160];
		if (SheepExcHostIrqFormatStats(hirq_stats, sizeof(hirq_stats)))
			fprintf(stderr, "[EXC] host-irq: %s\n", hirq_stats);
	}
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	/* NS_DR_R24_RING crash flush — EARLY, right after the counters-only
	 * telemetry and BEFORE dump_registers()/dump_disassembly(), which can
	 * themselves re-fault and kill the process (instr-hardening item 3).
	 * Once-guarded in ppc-cpu.cpp; no-op unless the ring is enabled. */
	ppc_jit_r24ring_crash_flush();
	ppc_jit_a0_watch_crash_flush();
	/* NS_M18_REACH crash flush — alongside r24ring; no-op unless armed. */
	ppc_jit_reach_crash_flush();
	/* NS_M18_TRACE_68K crash flush — 68k-RAM window ring; no-op unless armed. */
	ns_m18_t68k_crash_flush();
	/* #205 L3 store-trace DB crash flush (arena JIT-inline + interp seams) — async-
	 * signal-safe write(2) to a pre-opened fd; no-op unless NS_M18_TRACEDB_JIT /
	 * NS_M18_TRACEDB is armed. So an EXIT-133 boot still yields a queryable capture. */
	ppc_jit_tracedb_crash_flush();
	store_tracedb_crash_flush();
#endif
	dump_registers_of(cpu);
	dump_log_of(cpu);
	dump_disassembly(pc, 8, 8);
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	/* Dump the in-memory JIT execution trace ring (NS_JIT_TRACE_RING=1) —
	 * the block-execution history leading up to this crash. */
	ppc_jit_dump_trace_ring();
#endif

	enter_mon();
	/* Declare a non-zero outcome before unwinding: this is a FATAL guest fault, and the
	 * teardown bypass (#481) now lets us exit cleanly instead of trapping in AppKit. Exiting
	 * 0 here would turn a crash into a silent pass that every harness reads as success. 70 =
	 * EX_SOFTWARE ("an internal software error"), and it does not collide with the restart
	 * code 75 or the wrapper's timeout 124. */
	NSSetFatalExitCode(70);
	/* #3018 item 1: unpublish s_cpu_shared and exit without a cross-thread quiesce
	 * wait or delete of ppc_cpu while the CPU thread is suspended inside it. */
	QuitEmulatorFatalFault();

	return SIGSEGV_RETURN_FAILURE;
}

/*
 *  Initialize CPU emulation
 */


/* NS_M18 S2b T3 (Operation NewSheep) — the CHRP launch seam state.
 * Armed ONCE, at the bottom of the newworld init block, when the T1 loader has
 * placed the real MacOS.elf (TrampolineLoaderRan()) under the boot-latched gate.
 * When armed, emul_ppc() enters PPC execution at the Trampoline's ELF entry
 * (0x20f078) INSTEAD of the forge's NanoKernelEntry (ROMBase+0x310000). The forge
 * body still runs (T5 loader-gates it); T3 only re-points the boot PC + the CHRP
 * entry registers. Default-OFF: g_s2b_launch_armed stays false, emul_ppc() is
 * byte-identical, the forge path is unchanged. */
static bool   g_s2b_launch_armed = false;
static uint32 g_s2b_launch_entry = 0;

/* NS_M18 S2b T4 — the live OF-CI context (Core99 DT) bound into the shim, created
 * once at the gated launch. NULL until T4 wiring runs (default-OFF: stays NULL,
 * the shim is INERT and ns_ofci_shim_invoke refuses with r3=-1). */
extern "C" bool ns_m18_guest_mem_is_gone(void);   /* ppc-cpu.cpp, set by Quit() (#681) */
static bool ns_ofci_claim_read_byte(void *, uint32_t pa, uint8_t *out)
{
	/* This observer covers physical main RAM only. Refuse aliases, MMIO, ROM and
	 * wrap instead of turning an unreadable byte into a plausible hash. */
	if (!out || pa >= RAMSize)
		return false;
	/* #2588: the OFCI claim-epoch NS_EXIT_DUMP reads through here after Quit() has released
	 * guest RAM on a normal Shut Down; the RAMSize bound alone would let that read fault.
	 * A refusal is counted by the observer as a read failure, not hashed as a value. */
	if (ns_m18_guest_mem_is_gone())
		return false;
	*out = *(const uint8_t *)Mac2HostAddr(pa);
	return true;
}

static bool ns_nk_integrity_rom_read_byte(void *, uint32_t address, uint8_t *out)
{
	if (!out || address < 0x50000000u || address - 0x50000000u >= ROM_SIZE)
		return false;
	*out = ROMBaseHost[address - 0x50000000u];
	return true;
}

static of_ci_context *g_s2b_ofci_ctx = NULL;

/* The /mmu recording stub's [S2B-SHIM-COLLIDE] STOP hook (Stop-rule #13): a
 * placement collision between the Trampoline's /mmu claim/map and the reserved
 * r5-shim page is a loud, logged abort, never a silent post-S1 fault. */
static void s2b_shim_collide_abort(void)
{
	fprintf(stderr, "[S2B-SHIM-COLLIDE] the Trampoline claimed/mapped the reserved "
	        "r5-shim page (TRAMP_SHIM_ENTRY) - aborting (Stop-rule #13)\n");
	abort();
}

/* #101 disk-lane HLE-serve spike (issue #183): copy served host-medium bytes into
 * guest-physical memory. Registered as the OF-CI disk backend's guest writer so that
 * TU stays PURE. Only ever invoked when NS_M18_DISK_SERVE=1 AND a disk read-blocks is
 * issued (measured: never on HEAVY - the CFM park is upstream of any disk attempt). */
static bool s2b_guest_write(uint32_t guest_addr, const void *src, uint32_t len)
{
	if (!src || guest_addr > RAMSize || len > RAMSize - guest_addr) {
		fprintf(stderr, "[OFCI-GUEST-WRITE-REFUSED] %u bytes -> guest 0x%08x outside RAM[0,0x%08x)\n",
		        len, guest_addr, RAMSize);
		return false;
	}
	fprintf(stderr, "[OFCI-GUEST-WRITE] %u bytes -> guest 0x%08x (host %p)\n",
	        len, guest_addr, Mac2HostAddr(guest_addr));
	memcpy(Mac2HostAddr(guest_addr), src, len);
	return true;
}

/* #1078 (docs/newworld-boot/I1078-CHRP-LAUNCH-TRANSLATION-ORACLE-CAPTURE.md):
 * publish a self-authored, real-mode-identity BAT pair for each placed
 * Trampoline PT_LOAD range, plus MSR IR=DR=1/PR=0, so canonical instruction
 * fetch (NS_GUEST_INSTRUCTION_MMU=1) can resolve the CHRP entry `0x0020f078`
 * instead of taking ArchitecturalFault on the cold, all-zero BAT/SR/SDR1 state
 * `init_registers()` leaves behind. This does NOT touch init_registers() (the
 * cold-CPU construction stays cold for every other boot path) and does NOT
 * replicate the QEMU/OpenBIOS oracle's hash/PTE route (Task-0 found that
 * route real but OpenBIOS-specific and far larger to build faithfully - a
 * real HTAB in guest RAM). VERIFIED (not proven) for this specific binary: a
 * whole-image capstone census of MacOS.elf found zero mfsr, mfsrin,
 * mfibat[ul], mfdbat[ul], or mfsdr1 instructions anywhere, so no guest code
 * reads back translation-route state -- but this does not rule out an
 * observable difference via some OTHER mechanism (fault-suppression from BAT
 * overcoverage, or hash-walk reference/change-bit side effects on ordinary
 * memory); see the design doc §7's "Residual risk" note for the precise,
 * still-open claim boundary.
 *
 * Gated: only called when guest_isi_live_route_requested() (NS_GUEST_
 * INSTRUCTION_MMU=1) is set, so every other boot (including every existing
 * gate-off NewSheep boot and every non-canonical-fetch NewWorld boot) is
 * completely untouched - this function is never even called for them.
 *
 * Sizing uses TrampolineLoaderAllSegmentRanges() (the ACTUAL placed PT_LOAD
 * geometry for whichever ROM family loaded), never the TRAMP_DATA_MEMSZ/
 * TRAMP_EXEC_FILESZ manifest constants - those describe only the default
 * (v02.24/27/28) family; v02.21 places the same two vaddrs with different
 * filesz/memsz (trampoline_loader.h), so hardcoding those constants would
 * silently under- or over-size the BAT on that family.
 *
 * Only IBAT0/DBAT0 and IBAT1/DBAT1 (bat_reg 0-3 and 8-11) are used, leaving
 * IBAT2/3 and DBAT2/3 free — the NanoKernel's own later BAT program (which
 * runs after the Trampoline's own MMU-off `rfi`, per the census above) writes
 * its own slots without colliding with or needing to reuse these. */
static void s2b_publish_trampoline_launch_translation(sheepshaver_cpu *cpu)
{
	using namespace newsheep::nkdr::internal;

	TrampExecutableRange ranges[TRAMP_MAX_SEG];
	int n = TrampolineLoaderAllSegmentRanges(ranges, TRAMP_MAX_SEG);
	if (n <= 0) {
		fprintf(stderr, "[S2B-LAUNCH-BAT] no placed PT_LOAD ranges to publish - "
		        "canonical fetch will still take ArchitecturalFault\n");
		return;
	}

	/* #1078 fix (architecture-review findings #1/#2): plan and validate ALL
	 * ranges BEFORE publishing anything. tramp_identity_bat_plan_for_ranges()
	 * refuses (returns false) - loudly, with no BAT touched and no partial
	 * apply - if any range fails to size, if there are more ranges than the
	 * kBatPairs slots available, or if any two ranges' ROUNDED BAT blocks
	 * would overlap (independently-rounded-up blocks can overlap even when
	 * the raw PT_LOAD ranges are disjoint; PPC BAT overlap is undefined
	 * behavior on real hardware). The old code sized ranges one at a time,
	 * silently `continue`d past a sizing failure, and silently stopped after
	 * the first kBatPairs ranges - all three were the "gate stays effectively
	 * off"-by-partial-forge failure mode Stop-rule discipline forbids; this
	 * function is now all-or-nothing. */
	static const int kBatPairs = 2;   /* IBAT0/1, DBAT0/1 - IBAT2/3, DBAT2/3 stay free */
	TrampIdentityBatPlan plan;
	char plan_err[256];
	if (!tramp_identity_bat_plan_for_ranges(ranges, n, kBatPairs, &plan,
	                                         plan_err, sizeof plan_err)) {
		fprintf(stderr, "[S2B-LAUNCH-BAT] REFUSING to publish ANY identity BAT: %s "
		        "- canonical fetch will take ArchitecturalFault at the CHRP entry "
		        "(fail-closed: no partial BAT coverage, MSR left untouched)\n",
		        plan_err);
		return;
	}

	for (int published = 0; published < plan.n_blocks; ++published) {
		const uint32_t batu = plan.batu[published];
		const uint32_t batl = plan.batl[published];

		/* Program the SAME identity mapping into both the instruction-BAT and
		 * data-BAT pairs at this slot: the Trampoline's PIC entry both fetches
		 * instructions from its exec range AND loads its TOC/SDA pointer table
		 * from its data range under the SAME MSR[IR]=MSR[DR]=1 this seam sets,
		 * so one-sided coverage (e.g. IBAT only) would leave the data reads
		 * taking a DSI even though the ISI preflight above them passed. */
		const int ibat_idx = published * 2;        /* bat_reg 0,1 then 2,3 (IBAT0U/L, IBAT1U/L) */
		const int dbat_idx = 8 + published * 2;     /* bat_reg 8,9 then 10,11 (DBAT0U/L, DBAT1U/L) */
		const uint32_t ibat_u_spr = powerpc_registers::SPR_IBAT0U + ibat_idx;
		const uint32_t dbat_u_spr = powerpc_registers::SPR_IBAT0U + dbat_idx;

		cpu->bat_reg(ibat_idx)     = batu;
		cpu->bat_reg(ibat_idx + 1) = batl;
		cpu->bat_reg(dbat_idx)     = batu;
		cpu->bat_reg(dbat_idx + 1) = batl;
		/* MMU-shadow-consistent publication (Task-0 doc S3): the same setter
		 * the real mtspr(bat) execution path calls (ppc-execute.cpp), so the
		 * paged-MMU shadow map agrees with these registers from the first
		 * instruction, not just from the first guest mtspr. */
		pml_live_notify_bat(ibat_u_spr, batu);
		pml_live_notify_bat(ibat_u_spr + 1, batl);
		pml_live_notify_bat(dbat_u_spr, batu);
		pml_live_notify_bat(dbat_u_spr + 1, batl);
		/* #1621 S3 (NS_M18_XLATE): a host BAT write is a BAT write; the software TLB
		 * must not keep a translation filled under the old BATs.  No-op unless armed
		 * (this seam normally runs before the first translated access arms it). */
		if (__builtin_expect(ns_jit_flush_gap_on, false))   /* #2967 census, default off */
			ns_jit_flush_gap_note_mapping_write(NS_FGAP_TRIG_HOST_BAT, (unsigned)ibat_idx, 0, batu);
		ns_xlate_flush("host-bat");

		fprintf(stderr, "[S2B-LAUNCH-BAT] slot %d: range [0x%08x,0x%08x) -> "
		        "IBAT%d/DBAT%d U=0x%08x L=0x%08x (identity, WIMG=0, PP=2)\n",
		        published, ranges[published].base,
		        ranges[published].base + ranges[published].size,
		        published, published, batu, batl);
	}

	/* MSR IR=DR=1 (translation on), PR=0 (supervisor), FP=1: the exact value
	 * the QEMU/OpenBIOS oracle measured live at this entry (Task-0 doc S1,
	 * qemu-chrp-entry-901.json MSR=0x00002030) - reused because it is already
	 * verified real CHRP-handoff state, not because the route is being copied.
	 * Deliberately NOT EE=1/ME=1 (both set in the cold 0xf072 value this
	 * overrides): no exception vector or handler exists yet at launch, so
	 * enabling external-interrupt delivery this early would be a new,
	 * unevidenced risk the oracle's own captured value does not take either.
	 * ME=0 is NOT chosen as protection against machine-check CONDITIONS - it
	 * cannot be: architecturally, a genuine machine-check event under ME=0
	 * checkstops the processor instead of being handled, which is a harder
	 * failure than delivery, not a softer one. ME=0 is reused here purely
	 * because it is the oracle's own measured value at this exact entry. */
	static const uint32 kTrampLaunchMsr = 0x00002030u;
	cpu->set_msr_architectural(kTrampLaunchMsr);

	fprintf(stderr, "[S2B-LAUNCH-BAT] published %d/%d identity BAT slot(s), MSR=0x%08x "
	        "(IR=DR=1, PR=0) - canonical fetch should now resolve the CHRP entry\n",
	        plan.n_blocks, n, kTrampLaunchMsr);
}

struct NewWorldPersistentMapping {
	uint32 base;
	uint32 size;
	bool acquired;
};

/* init_emul_ppc() is re-entered for an in-process NewWorld restart, while the
 * host mappings it created on the first boot intentionally remain alive.
 * Reuse only a mapping this process successfully acquired at the exact same
 * guest range.  A generic vm_acquire_fixed() failure is never evidence that
 * the desired mapping already exists or is safe to write. */
static bool ensure_newworld_mapping(NewWorldPersistentMapping *mapping,
		uint32 base, uint32 size, const char *label)
{
	if (mapping->acquired) {
		if (mapping->base == base && mapping->size == size)
			return true;
		fprintf(stderr,
		        "[NW-TRAMP] ERROR: persistent %s mapping changed "
		        "[%08x..%08x) -> [%08x..%08x); refusing reuse\n",
		        label, mapping->base, mapping->base + mapping->size,
		        base, base + size);
		return false;
	}
	void *const destination = Mac2HostAddr(base);
	newsheep::placement::history().before_replacement(destination, size);
	if (vm_acquire_fixed(destination, size) < 0) {
		fprintf(stderr,
		        "[NW-TRAMP] WARNING: failed to map %s region [%08x..%08x): %s\n",
		        label, base, base + size, strerror(errno));
		return false;
	}
	mapping->base = base;
	mapping->size = size;
	mapping->acquired = true;
	return true;
}

/* CLAIM-REF: 1648-EXIT-RAMDUMP-SURVIVES-THE-FATAL-PATH status=WITHDRAWN
 * (#1648 documented this instrument as writing the image on the fatal-SIGSEGV path; it ran
 * there but wrote 0 bytes.  docs/FALSIFICATION-LEDGER.md owns the withdrawal.)
 *
#1621/#1639/#1603 (ported from diag/1639-mem-align f91319e5f, originally
 * diag/1621-t14-bank0-floor a194fbbc5): NS_EXIT_RAMDUMP=<path>, default OFF.
 * WHAT: at exit (the NSExitDump chain, which also runs on the fatal-SIGSEGV
 * QuitEmulator path) write guest physical RAM [0, RAMSize) from the NATMEM view to
 * <path>; file offset = guest PA.  The image is always RAMSize bytes long: a guest
 * page the host cannot read is left as a zero hole and NAMED in the report line,
 * never silently dropped and never turned into a truncated file.
 *
 * WHY (technical): the #1621/#1639/#1603 readouts ($1EF8, MemTop, VMGlobals, the [$378]
 * ring against the HTAB, live ECB cells) are read offline from this image.  On the #1603
 * branch the only image writer was NS_FAULT_HANDOFF_RAMDUMP, a parameter of the fault
 * hand-off ring, whose per-instruction recording after its latch shifts paging timing.
 * WHY (plain): get the memory picture at the end of a run without switching on the
 * heavy recorder that changes what the run does.
 *
 * WHEN IT IS TAKEN (#1653, and this is the load-bearing part): Quit() calls this through
 * ns_exit_ramdump_now() BEFORE its vm_mac_release(RAMBase, RAMSize).  It must, because Quit()
 * releases guest RAM and only then calls exit(), so an atexit-only dump reads a mapping that no
 * longer exists.  A host SIGSEGV reaches exit() THROUGH QuitEmulator()/Quit(); the NS_TERM_DUMP
 * drain calls exit() directly and never enters Quit().  That is the whole reason clean exits wrote
 * a full 256 MiB and every host-SIGSEGV arm wrote nothing (9 of 9 vs 14 of 14 across the retained
 * runs in /Users/Shared/macemu/dumps/, 2026-09-17).  Measured in band on the same arm after the
 * counting rewrite: unreadable=268435456 from pa=00000000, errno=14 -- one hole the size of RAM.
 *
 * WHY CHUNKED + pwrite, not one fwrite: a single write(2) of the whole span is ALL-OR-NOTHING
 * against EFAULT, so one unreadable host page anywhere inside it costs the other 65,535 and the
 * run produces a 0-byte file that reads like "the dump never ran".  pwrite carries the offset
 * explicitly, so a skipped page stays at its true guest PA instead of shifting everything after
 * it; the final ftruncate guarantees the length even when the unreadable pages are at the tail.
 * A hole is NAMED in the log rather than swallowed.
 *
 * COST: nothing until exit when set (one getenv at init); at exit 256 1-MiB pwrites on
 * the frontier arm, with a per-page retry only inside a chunk that failed.  OFF: one
 * getenv at init.
 *
 * DOES NOT MEASURE: a run that abort()s without unwinding through QuitEmulator -- abort()
 * skips atexit, so the [EXIT-RAMDUMP] result line is then ABSENT = UNMEASURED, not an
 * empty image (NS_FATAL_EXIT_DUMPS does not call this); the CONTENT of a hole (a hole
 * reads back as zeros and is indistinguishable from real zeros unless you read the report
 * line); logical addresses the guest VM remaps (no translation); EMU-only aliases outside
 * guest physical RAM (e.g. the 0x68fff000 EDP view, or anything in the NATMEM_EMU arena);
 * a guest still running while the image is written (not frozen, so it can race). */
/* The chunked image writer itself, shared by NS_EXIT_RAMDUMP (tag "[EXIT-RAMDUMP]", output
 * byte-identical to before the split) and NS_FP_TBSTORE_WATCH's T1/T2 trigger images (#1937), which
 * call it mid-run on the CPU thread.  No once-guard here: each caller owns its own. */
extern "C" void ns_ram_image_write(const char *rd, const char *tag)
{
	const size_t total = (size_t)RAMSize;
	if (RAMBaseHost == NULL || total == 0) {
		/* Distinct from a write failure on purpose: "we never had a RAM base" and
		 * "the kernel refused the buffer" are different defects and used to print
		 * the same wrote=0 line. */
		fprintf(stderr, "%s file=%s RAMSize=%08x wrote=0 NO-RAM-BASE "
		        "(RAMBaseHost=%p) (guest physical, NATMEM view)\n", tag,
		        rd, RAMSize, (void *)RAMBaseHost);
		fflush(stderr);
		return;
	}
	int fd = open(rd, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) {
		fprintf(stderr, "%s file=%s RAMSize=%08x wrote=0 OPEN-FAILED "
		        "errno=%d (%s) (guest physical, NATMEM view)\n", tag,
		        rd, RAMSize, errno, strerror(errno));
		fflush(stderr);
		return;
	}
	const size_t CHUNK = 1u << 20;   /* fast path: 256 syscalls for a 256 MiB image */
	const size_t PAGE  = 0x1000;     /* guest page = retry granularity */
	size_t wrote = 0, unreadable = 0, io_failed = 0;
	size_t hole_runs = 0, first_unreadable = (size_t)-1, first_io_failure = (size_t)-1;
	int hole_errno = 0, io_errno = 0;
	bool in_hole = false;
	/* Keep the first few hole runs so the log names WHERE the guest image is missing,
	 * which is the whole point of not just swallowing the failure. */
	size_t hole_base[8], hole_len[8];
	for (size_t off = 0; off < total; ) {
		size_t len = total - off;
		if (len > CHUNK) len = CHUNK;
		ssize_t n = pwrite(fd, RAMBaseHost + off, len, (off_t)off);
		if (n == (ssize_t)len) {
			wrote += len; off += len; in_hole = false; continue;
		}
		/* Something in this chunk is unwritable. Re-do it a page at a time so the
		 * loss is bounded by the actual bad page(s), not by the chunk. */
		for (size_t p = off; p < off + len; p += PAGE) {
			size_t plen = off + len - p;
			if (plen > PAGE) plen = PAGE;
			ssize_t m = pwrite(fd, RAMBaseHost + p, plen, (off_t)p);
			if (m == (ssize_t)plen) { wrote += plen; in_hole = false; continue; }
			const int e = (m < 0) ? errno : 0;
			if (m < 0 && (e == EFAULT || e == EINVAL)) {
				/* The host cannot read this guest page. */
				if (first_unreadable == (size_t)-1) {
					first_unreadable = p; hole_errno = e;
				}
				unreadable += plen;
				if (!in_hole) {
					if (hole_runs < 8) { hole_base[hole_runs] = p; hole_len[hole_runs] = 0; }
					hole_runs++;
					in_hole = true;
				}
				if (hole_runs <= 8) hole_len[hole_runs - 1] += plen;
			} else {
				/* A real I/O failure (short write, ENOSPC, EIO ...). Counted
				 * separately: it says the FILE is bad, not the guest memory. */
				if (first_io_failure == (size_t)-1) {
					first_io_failure = p; io_errno = e;
				}
				io_failed += plen;
				in_hole = false;
			}
		}
		off += len;
	}
	/* The image must be RAMSize long whatever happened, so that file offset == guest PA
	 * holds for every consumer even when the missing pages are at the end. */
	const bool sized = (ftruncate(fd, (off_t)total) == 0);
	close(fd);
	const char *verdict = (io_failed || !sized) ? "SHORT-WRITE"
	                    : (unreadable ? "HOLES" : "COMPLETE");
	fprintf(stderr, "%s file=%s RAMSize=%08x wrote=%zu unreadable=%zu "
	        "io_failed=%zu image=%zu %s (guest physical, NATMEM view)\n", tag,
	        rd, RAMSize, wrote, unreadable, io_failed, sized ? total : wrote, verdict);
	if (unreadable) {
		fprintf(stderr, "%s unreadable host pages: runs=%zu first_pa=%08x "
		        "errno=%d (%s) -- those file ranges are ZERO HOLES, not guest zeros\n", tag,
		        hole_runs, (unsigned)first_unreadable, hole_errno, strerror(hole_errno));
		for (size_t i = 0; i < hole_runs && i < 8; ++i)
			fprintf(stderr, "%s hole #%zu pa=%08x len=%zu\n", tag,
			        i, (unsigned)hole_base[i], hole_len[i]);
		if (hole_runs > 8)
			fprintf(stderr, "%s hole runs beyond the first 8 not listed "
			        "(runs=%zu)\n", tag, hole_runs);
	}
	if (io_failed)
		fprintf(stderr, "%s I/O failure: bytes=%zu first_pa=%08x errno=%d (%s)"
		        " -- the FILE is incomplete, independent of guest memory\n", tag,
		        io_failed, (unsigned)first_io_failure, io_errno, strerror(io_errno));
	fflush(stderr);
}

static void ns_exit_ramdump(void)
{
	const char *rd = getenv("NS_EXIT_RAMDUMP");
	if (!rd || !*rd) return;
	/* ONCE, whoever calls first. Quit() calls ns_exit_ramdump_now() while RAM is still
	 * mapped; the atexit registration then fires again AFTER vm_mac_release(). Without this
	 * guard that second pass would O_TRUNC the good image and replace it with an all-holes
	 * one -- the failure would look like the fix not working. */
	static bool done;
	if (done) return;
	done = true;
	ns_ram_image_write(rd, "[EXIT-RAMDUMP]");
}

/* #1653: let Quit() take the image BEFORE it releases guest RAM. Quit() does
 * vm_mac_release(RAMBase, RAMSize) and only then exit(), so an atexit-only dump reads memory
 * that no longer exists -- measured as unreadable=RAMSize from pa=0, errno=14, on every arm
 * that died by host SIGSEGV. The atexit registration stays as the fallback for exit paths
 * that never enter Quit() (notably the NS_TERM_DUMP drain), where RAM is still mapped. */
extern "C" void ns_exit_ramdump_now(void)
{
	ns_exit_ramdump();
}

/* ppc-execute.cpp: arms NS_DSI_BAND_CENSUS and NS_FAULT_HANDOFF_RING (both default OFF)
 * so their ARMED receipts and exit reports exist on runs that never take a DSI. */
extern "C" void ns_vm_fault_instruments_arm(void);

static bool ns_ram_handoff_admitted(bool loaded, bool staged, bool published)
{
    return ns_ram_handoff_admit_impl(
        MachineProfileIsNewWorld(),
        RAMSize,
        NewWorldRamProducerProbeRequested(),
        loaded,
        staged,
        published,
        TrampolineRequiredPreparationFailure,
        NewWorldRamRequiresGuestPageMap,
        [](int code) { NSSetFatalExitCode(code); },
        []() { RequestHostForceQuit(); });
}

void init_emul_ppc(void)
{
    bool parcels_staged = false, toolbox_published = false;
    if(ns_nvram::native_wire_enabled() && (!MachineProfileIsNewWorld() || !TrampolineLoaderGateEnabled())) {
        NSSetFatalExitCode(70);RequestHostForceQuit();return;
    }
	newsheep::placement::history().begin_init();
	{
		static bool exit_ramdump_registered;
		const char *rd = getenv("NS_EXIT_RAMDUMP");
		if (!exit_ramdump_registered && rd && *rd) {
			exit_ramdump_registered = true;
			fprintf(stderr, "[EXIT-RAMDUMP] ARMED file=%s (no ring; written at exit)\n", rd);
			NSExitDumpRegisterNamed("exit_ramdump", ns_exit_ramdump);
		}
	}
	ns_vm_fault_instruments_arm();
	// Export jitcachesize pref as env var for ppc-cpu.cpp (which can't include prefs.h).
	// The pref value is in bytes (after K/M/G suffix parsing); convert to KB for the
	// env var since ppc_jit_aarch64_init() takes KB.
	if (!getenv("NS_JIT_CACHE_KB")) {
		int32 bytes = PrefsFindInt32("jitcachesize");
		if (bytes > 0) {
			int32 kb = bytes / 1024;
			if (kb < 1024) kb = 1024;       /* minimum 1 MB */
			if (kb > 1048576) kb = 1048576;  /* maximum 1 GB */
			char buf[32];
			snprintf(buf, sizeof(buf), "%d", kb);
			setenv("NS_JIT_CACHE_KB", buf, 0);
		}
	}

	// Get pointer to KernelData in host address space
	kernel_data = (KernelData *)Mac2HostAddr(KERNEL_DATA_BASE);

	// Initialize main CPU emulator
	ns_cpu_create_and_install();
	if (ss_snapshot_is_restoring()) {
		/* Cold-Init Skip for VM snapshot restore: perform ONLY host-side
		 * backing reservations and host exception/supervisor table setup.
		 * Never write guest RAM/lowmem/KDP/ECB/IRP/trampoline/OF-CI/XLM or
		 * cold CPU registers; canonical state is restored in emul_ppc(). */
		if (MachineProfileIsNewWorld()) {
			const uint32 kdp = KernelDataAddr;
			const uint32 sub_kdp_size = 0x8000;
			const uint32 shmem_base = kdp & ~0x3FFF;
			const uint32 sub_kdp_base = shmem_base - sub_kdp_size;
			static NewWorldPersistentMapping restore_sub_kdp = {};
			ensure_newworld_mapping(&restore_sub_kdp, sub_kdp_base, sub_kdp_size, "sub-KDP");

			const uint32 htab_size = 0x10000;
			const uint32 htab_base = kdp + 0x2000;
			static NewWorldPersistentMapping restore_htab = {};
			ensure_newworld_mapping(&restore_htab, htab_base, htab_size, "HTAB");

			const uint32 page_count = RAMSize / 4096;
			const uint32 pgdesc_size = (page_count * 4 + 0xFFF) & ~0xFFF;
			const uint32 kmem_base = (sub_kdp_base - pgdesc_size) & ~0xFFFF;
			static NewWorldPersistentMapping restore_pgdesc = {};
			ensure_newworld_mapping(&restore_pgdesc, kmem_base, sub_kdp_base - kmem_base, "page-descriptor");
			extern uint32 g_ss_restore_kmem_base;
			extern uint32 g_ss_restore_shmem_base;
			extern uint32 g_ss_restore_htab_base;
			g_ss_restore_kmem_base = kmem_base;
			g_ss_restore_shmem_base = shmem_base;
			g_ss_restore_htab_base = htab_base;

			if (MachineFrontierGate("NS_NW_SC_SURFACE"))
				g_exc_entry_table.syscall_entry = NW_SYSCALL_ENTRY_DEFAULT;
			if (exc_dec_published_enabled())
				g_exc_entry_table.interrupt_entry = NW_INTERRUPT_PUBLISHED_DEFAULT;
			exc_entry_table_apply_env_override();
			if (MachineFrontierGate("NS_NW_FE1F_SURFACE"))
				g_exc_entry_table.program_entry = NW_PROGRAM_ENTRY_DEFAULT;
			if (NkSupervisorEnabled()) {
				g_exc_entry_table.interrupt_entry = 0;
				g_exc_entry_table.external_entry  = 0;
				g_exc_entry_table.syscall_entry   = 0;
				g_exc_entry_table.program_entry   = 0;
				const bool dec_deliver = !MachineEnvFlag("NS_M18_DEC_DELIVER_OFF");
				VirtClockSuppressHostDEC(!dec_deliver);
				EventSchedulerYield(true);
			}
		}
#if ENABLE_MON
		mon_add_command("regs", dump_registers, "regs                     Dump PowerPC registers\n");
		mon_add_command("log", dump_log, "log                      Dump PowerPC emulation log\n");
#endif
#if EMUL_TIME_STATS
		emul_start_time = clock();
#endif
		return;
	}
	ppc_cpu->set_register(powerpc_registers::GPR(3), any_register((uint32)ROMBase + 0x30d000));
	ppc_cpu->set_register(powerpc_registers::GPR(4), any_register(KernelDataAddr + 0x1000));
	// NS_NW_TRAMPOLINE (New World parcels probe, default off): the parcels nanokernel expects the
	// Trampoline bootloader to have set SPRG0 = per-CPU/KDP base (it does `mfsprg r1,0` BEFORE ever
	// setting it). SheepShaver runs no Trampoline, so SPRG0=0 -> garbage KDP -> the first spinlock
	// (ROM 0x312700, boot block 12) reads a garbage lock word and deadlocks. Seed SPRG0 with the
	// KernelData base as a first probe; watch the next read via NS_LOG_FIRST_BLOCKS. 1.1 sets its own
	// SPRG0 in Init, so this initial value is harmless there. See NEW-WORLD-ROM-SUPPORT-PLAN.md.
	if (MachineProfileIsNewWorld()) {
		/* NS_M18 S2b T1 (Operation NewSheep) — staged-asset Trampoline loader.
		 * Boot-latched behind NS_M18_TRAMPOLINE  MachineProfileIsNewWorld()  the
		 * 9.0.1-ROM-identity guard (default OFF => inert, this whole arm is already
		 * newworld-only). When ON + the 9.0.1 ROM is loaded, place the real
		 * MacOS.elf PT_LOAD segments at their ELF vaddrs (0x100000/0x200000). T1
		 * ONLY loads; the CHRP launch seam (r5/r2/entry + jump 0x20f078) is T3, and
		 * loader-gating the forge below is T5 — neither lands here yet. */
		if (TrampolineLoaderGateEnabled()) {
			if (TrampolineLoaderRun() < 0) {
                // Later stages are not reached: test this owner's failure now.
                if (!ns_ram_handoff_admitted(false, true, true)) return;
				fprintf(stderr, "[S2B-LOADER] load failed - staying on the forge path\n");
			} else {
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
				ppc_jit_aarch64_clear_boot_owned_ranges();
				TrampExecutableRange ranges[TRAMP_MAX_SEG + 1];
				const int nr = TrampolineLoaderExecutableRanges(
					ranges, TRAMP_MAX_SEG + 1);
				for (int i = 0; i < nr; ++i)
					ppc_jit_aarch64_register_boot_owned_range(
						ranges[i].base, ranges[i].size);
#endif
			}
		}

		/* P1: SPRG0 = per-CPU block base.
		 * P2: the nanokernel indexes KDP at NEGATIVE offsets (lock word at [KDP-0xb50]).
		 * P3 (new): the nanokernel's pool/heap allocator initializes a free-list at KDP-0x7000
		 * (0x68FF7000). KERNEL_AREA_SIZE is only 0x2000 — the shmem mapping covers
		 * [KDP-0x2000, KDP+0x2000) after SHMLBA alignment. Everything below KDP-0x2000 is
		 * UNMAPPED, so the pool init's stores silently fault (ignoresegv skips them), the pool
		 * data structure is never written, the allocator reads garbage, and the zeroing loop
		 * stalls. Fix: explicitly map and zero 0x8000 bytes below the kernel-data shmem base.
		 * The shmem base is at (KernelDataAddr & ~(SHMLBA-1)); we back the region just below it.
		 * Default off; gated so the 1.1 path is untouched. See SPRG0-KDP-DESIGN.md. */
		const uint32 kdp = KernelDataAddr;
		const uint32 sub_kdp_size = 0x8000;
		const uint32 shmem_base = kdp & ~0x3FFF;  // SHMLBA=0x4000 on arm64
		const uint32 sub_kdp_base = shmem_base - sub_kdp_size;
		static NewWorldPersistentMapping sub_kdp_mapping = {};
		if (ensure_newworld_mapping(&sub_kdp_mapping, sub_kdp_base,
		                            sub_kdp_size, "sub-KDP")) {
			memset(Mac2HostAddr(sub_kdp_base), 0, sub_kdp_size);
			fprintf(stderr, "[NW-TRAMP] mapped+zeroed sub-KDP pool region [%08x..%08x) (%u KB)\n",
			        sub_kdp_base, shmem_base, sub_kdp_size / 1024);
		}

		/* P4+P5: Kernel memory layout matching Init.s expectations.
		 *
		 * Init.s (the NanoKernel's boot code) computes the memory layout from r13/r14/r15
		 * (which rom_patches.cpp seeds via lis instructions at 0x310008). It expects:
		 *   HTAB_base = r13 + r15 - r14   (HTAB at TOP of kernel memory)
		 *   KDP       = (HTAB_base & ~0xFFFF) - 0x2000
		 *   KernelMemoryBase = r13         (bottom of allocation)
		 *   KernelMemoryEnd  = r13 + r15   (top = end of HTAB)
		 *
		 * The free-list priming loop (Reset.s, at ~0x503121B4 in decompressed ROM) builds
		 * page descriptors growing UPWARD via `stwu r31, 4(r29)`, starting at
		 * KernelMemoryBase - 4. For 256MB RAM / 4KB pages = 65536 entries × 4 bytes = 256KB.
		 * (NB: the ROM patch `desc_create` NOPs this stwu for OldWorld; for NW, the
		 * g_rom_904_lenient path skips that NOP so the real instruction executes.)
		 *
		 * Memory layout (ascending addresses):
		 *   68FB0000  [kmem_base]      — KernelMemoryBase (r13)
		 *             |                  page descriptors grow UPWARD (256KB)
		 *   68FF0000  |                  (end of descriptor region)
		 *   68FF4000  [sub_kdp_base]   — sub-KDP pool + IRP (32KB, zeroed)
		 *   68FFC000  [shmem_base]     — KDP shmem alignment boundary
		 *   68FFE000  [kdp]            — Kernel Data Page (8KB)
		 *   69000000  [htab_base]      — HTAB (64KB, at KDP+0x2000)
		 *   69010000  [kmem_end]       — KernelMemoryEnd (r13+r15)
		 *
		 * Init.s will recompute KDP from HTAB placement. For it to land on our
		 * KernelDataAddr (0x68FFE000), HTAB must be at KDP+0x2000 = 0x69000000. */
		const uint32 htab_size = 0x10000;  // 64KB minimum HTAB
		const uint32 htab_base = kdp + 0x2000;  // Init.s: KDP = (HTAB & ~0xFFFF) - 0x2000
		static NewWorldPersistentMapping htab_mapping = {};
		const bool htab_mapped = ensure_newworld_mapping(
		    &htab_mapping, htab_base, htab_size, "HTAB");
		if (htab_mapped && NkSupervisorEnabled()) {
			/* NS_M18 S3-impl T4 (Operation NewSheep): RETIRE the SDR1/HTAB forge
			 * under the master gate. The real NanoKernel programs SDR1 (and the
			 * HTAB it covers) LIVE via mtspr@0x50315290 (SR) / @0x503152c4 (BAT) /
			 * the SDR1 store on its own install path — once S2b's loader reaches it.
			 * We KEEP the vm_acquire_fixed BACKING (above): the guest physical pages
			 * still need to exist for the NK to write its HTAB into; that backing is
			 * NOT the register forge and its relocation is T5/S2b's concern (carried
			 * as documented residue). We RETIRE only the forged register write +
			 * the HTAB zeroing (the NK manages its own HTAB contents). Stop-rule #1:
			 * do not forge a frozen output the real producer writes. */
			fprintf(stderr, "[NK-SUP] T4: SDR1/HTAB forge RETIRED — backing mapped "
			        "[%08x..%08x) (%u KB) but SDR1/HTAB-zero left to the NK's live "
			        "install (mtspr SDR1; SR@0x50315290 / BAT@0x503152c4)\n",
			        htab_base, htab_base + htab_size, htab_size / 1024);
		} else if (htab_mapped) {
			memset(Mac2HostAddr(htab_base), 0, htab_size);
			ppc_cpu->gpr(0) = 0;
			ppc_cpu->sdr1_reg() = htab_base;  // HTABMASK=0 → 64KB
			fprintf(stderr, "[NW-TRAMP] HTAB mapped [%08x..%08x) (%u KB), SDR1=%08x\n",
			        htab_base, htab_base + htab_size, htab_size / 1024, htab_base);
		}

		/* Page descriptor region: the ROM's free-list builder (stwu r31,4(r29))
		 * writes page descriptors UPWARD starting at KernelMemoryBase.
		 * For 256MB RAM / 4KB pages = 65536 entries × 4 bytes = 256KB.
		 * KernelMemoryBase must be low enough that the descriptors don't overwrite
		 * the sub-KDP pool, IRP, or KDP. Place it so descriptors end before the
		 * sub-KDP pool (0x68FF4000), leaving a safety gap. */
		const uint32 ram_size_bytes = RAMSize;
		const uint32 page_count = ram_size_bytes / 4096;
		const uint32 pgdesc_size = (page_count * 4 + 0xFFF) & ~0xFFF;
		const uint32 kmem_end  = htab_base + htab_size;
		// KernelMemoryBase: must be 64KB-aligned (lis-compatible) and leave room for
		// pgdesc_size bytes of descriptors ABOVE it before hitting sub_kdp_base.
		const uint32 kmem_base = (sub_kdp_base - pgdesc_size) & ~0xFFFF;
		static NewWorldPersistentMapping pgdesc_mapping = {};
		if (ensure_newworld_mapping(&pgdesc_mapping, kmem_base,
		                            sub_kdp_base - kmem_base, "page-descriptor")) {
			memset(Mac2HostAddr(kmem_base), 0, sub_kdp_base - kmem_base);
			fprintf(stderr, "[NW-TRAMP] page-descriptor region [%08x..%08x) (%u KB) for %u pages\n",
			        kmem_base, sub_kdp_base, (sub_kdp_base - kmem_base) / 1024, page_count);
		}
		fprintf(stderr, "[NW-TRAMP] KernelMemoryBase=%08x, KernelMemoryEnd=%08x (total=%08x)\n",
		        kmem_base, kmem_end, kmem_end - kmem_base);

		/* P6: NKSystemInfo — GPR(5) points to firmware info block so Init.s
		 * copies it into KDP.SysInfo (KDP+0xC00 region).
		 * Place at sub_kdp_base (already mapped+zeroed, safe from descriptor writes). */
		const uint32 sysinfo_addr = sub_kdp_base;
		memset(Mac2HostAddr(sysinfo_addr), 0, 0x120);

		/* #324 H-mem carve-out (NS_M18_NK_MEM_CARVE — DEFAULT-ON for NewWorld since #338,
		 * opt-out NS_M18_NK_MEM_CARVE=0; recon doc §9).
		 * H-mem CONFIRMED (w5 boot: MemTop [0x108]=0x20000000): the blue System's
		 * usable RAM spans the FULL bank [RAMBase..RAMBase+RAMSize), which INCLUDES
		 * the live NK's private top-of-RAM carve-out (relocated KDP=0x1fdfe000,
		 * IRP=0x1fdf4000, kernel pool observed at ~0x1fd8xxxx). A deep-boot buffer
		 * allocation — the native ATA driver's read destination, traced to
		 * *(*(requestContext+0x18)) — then lands at 0x1fd8acf8 ON a LIVE NK timer
		 * node; the NK timer-expiry unlink (0x503236c8) derefs the clobbered link
		 * -> the deterministic #324 SIGSEGV. The guest is behaving CORRECTLY on our
		 * bad memory-map input (OF-layer wrong-value class).
		 *
		 * FIX: the real NK (NKInit.s:1730-1822, powermac-rom-0229) computes
		 *   UsableMemorySize = LogicalMemorySize = min(free_pages, VMMaxVirtualPages)*4096
		 * with free_pages sourced from the bank table (IRP+0xDF0) and the leftover
		 * (physical - usable) reserved for the NK. Reducing Bank0Size to the usable
		 * extent makes min(reduced_free, VMMax) == reduced_free whether or not the
		 * NKInit carve actually runs on HEAVY (the bank reduction dominates the min,
		 * so no separate PageMap/VMMax clamp is required). ALSO authoring
		 * UsableMemorySize(+0x004)/LogicalMemorySize(+0x008) covers the case where
		 * the carve is skipped and the System reads those fields directly.
		 * PhysicalMemorySize(+0x000) stays FULL — physical RAM IS full; only the
		 * blue-usable extent is carved. The /memory OF reg (of_ci_set_memory_size)
		 * likewise stays full (it reports physical), and the RAMSize fault-range
		 * checks are unaffected (the NK region is still valid physical RAM).
		 *
		 * #1665 F3: the reserve now comes from NewWorldNkReserveBytes(): by default the
		 * measured NK-consistent 0x5dd000 at 256 MiB (top 0x0fa23000 = the live NK's own
		 * UsableMemorySize); the fixed 4 MB below for other layouts or with
		 * NS_NW_NK_CONSISTENT_TOP=0.
		 * NEWWORLD_NK_RESERVE_BYTES: conservative fixed 4 MB. Observed lowest NK node
		 * 0x1fd8acf8 = top-0x275308 (~2.46 MB below the 0x20000000 top); 4 MB leaves
		 * ~1.5 MB margin for pool growth over a full boot. TODO(tighten): derive the
		 * exact NK low bound from the NK's own UsableMemorySize output (irp+0xdc4) or
		 * the live KDP pool base (KDP-0x7000) via an instrumented boot, and size the
		 * reserve to match rather than this fixed floor. */
		const bool nk_mem_carve = MachineFrontierGate("NS_M18_NK_MEM_CARVE");
		const NewWorldMemoryBounds memory_bounds =
			NewWorldMemoryBoundsFor(RAMBase, ram_size_bytes, nk_mem_carve);
		uint32 nk_bank0_size = memory_bounds.usable_size;

		/* #1151 NK-IMAGE TOP placement (NS_M18_NK_IMAGE_TOP - DEFAULT-OFF).
		 * Docs: docs/newworld-boot/I1151-PARK-MEDIUM-CONTROL.md §3 and §7 (where this
		 * gate landed and was measured), docs/newworld-boot/I1882-NK-WINDOW-DESIGN.md
		 * §1 and §4 (why it cannot work).  Issues #1151, #1882.
		 *
		 * WHAT IT DOES: moves the STAGED Mac OS ROM parcels container from
		 * TRAMP_ROM_VIRT_DEFAULT (guest 0x00c00000) to the top of the usable extent,
		 * and shrinks Bank0 in the NKSystemInfo record WE author (the forge record at
		 * sub_kdp_base, 0x68ff4000) so it ends below the container.
		 *
		 * CLAIM-REF: 1151-WILD-BLR status=PARTLY_WITHDRAWN
		 * ⛔ CORRECTED 2026-09-23 (#1882, PR #1904; ledger 1151-WILD-BLR, whose ROOT
		 * paragraph is withdrawn, and 1151-NK-IMAGE-RELOCATABLE).  This block was written on the premise that the
		 * NanoKernel sits "INSIDE the Bank0 we publish as free RAM", so the guest
		 * legitimately allocates over it and moving the image out of that Bank0 would
		 * protect it.  That premise is withdrawn:
		 *  - The Bank0 edited here is our forge table.  The real-Trampoline path
		 *    bypasses the forge entry, and the live NanoKernel reads the table Apple's
		 *    Trampoline builds at [KDP-0x20]+0xDF0.  That live table ALREADY leaves the
		 *    NK window [0x00eff000,0x01000000) out (five v02.27 dumps, the v02.28
		 *    [NK-WINDOW-GUARD] receipt, and the QEMU oracle all agree).
		 *  - The clobber is our flat serving: blue DR=1 stores run logical = physical
		 *    in our PPC lane, while the NK maps blue logical 0x00f1xxxx elsewhere.  That
		 *    is the #1621 class ("flat serving ignores the NK map"), not a map defect.
		 *  - Relocation is refuted: moving the container 240 MB with this gate (and with
		 *    NS_M18_ROM_VIRT) left the live NK at 0x00f03000/0x00f10000 (PARK-MEDIUM-
		 *    CONTROL §3).  The Trampoline places the NK body, not our staging address.
		 * The measurements from #1151 still stand: the overwritten `sc` table at
		 * 0x00f1ad34, the wild `blr` on selector 0x1f, and the BlockMove (ROM
		 * 0x500f4e40) writer on the v02.27 park arm (I1151-WILD-BLR-PRODUCER.md).  Only
		 * the reading of WHY the guest could write there changed.
		 *
		 * WHAT THIS GATE DOES NOT DO (so nobody arms it as a fix):
		 *  - It edits only the forge NKSystemInfo/IRP bank table.  The live NK does not
		 *    read it, so the published usable extent the guest actually runs on does
		 *    not change.
		 *  - It does not move the live NanoKernel body or its `sc` table, and it does
		 *    not stop a single blue store from reaching the NK window.  In plain terms:
		 *    it moves a staging copy the kernel has already been unpacked from, so the
		 *    crash it was written for still happens.
		 *  - It has been exercised on one boot, and its refusal arms (explicit
		 *    NS_M18_ROM_VIRT, usable extent too small) have never run live.
		 * The fix belongs in how blue stores reach memory: the NS_M18_NK_WINDOW_SPLIT
		 * split view or translating blue DR=1 accesses through the NK map
		 * (I1882-NK-WINDOW-DESIGN.md §4 options c/d).  The gate is kept as the
		 * instrument that produced the relocation negative.
		 *
		 * Env is read DIRECTLY, not through MachineFrontierGate(): that resolves only
		 * names in the DEFAULT-ON catalog and returns false for anything else, which
		 * makes a default-off gate silently unarmable (the sibling gate below carries
		 * the same note, learned the hard way). */
		const char *nk_image_top_env = getenv("NS_M18_NK_IMAGE_TOP");
		if (nk_image_top_env && *nk_image_top_env &&
		    strcmp(nk_image_top_env, "0") != 0) {
			if (getenv("NS_M18_ROM_VIRT") != NULL) {
				fprintf(stderr, "[NK-IMAGE-TOP] NOT armed: NS_M18_ROM_VIRT is set "
				        "explicitly and WINS - refusing to move the aperture out "
				        "from under an operator override\n");
			} else if (nk_bank0_size <= TRAMP_PARCEL_SIZE + 0x00400000u) {
				fprintf(stderr, "[NK-IMAGE-TOP] NOT armed: usable extent %08x is too "
				        "small to give up %08x for the staged image\n",
				        nk_bank0_size, (uint32)TRAMP_PARCEL_SIZE);
			} else {
				const uint32 img_lo = ((uint32)RAMBase + nk_bank0_size -
				                       TRAMP_PARCEL_SIZE) & ~(TRAMP_PARCEL_SIZE - 1);
				TrampolineSetPlannedRomVirt(img_lo);
				const uint32 old_size = nk_bank0_size;
				nk_bank0_size = img_lo - (uint32)RAMBase;
				fprintf(stderr, "[NK-IMAGE-TOP] armed: staged image -> [%08x..%08x); "
				        "bank0/usable %08x -> %08x (-%u KB, single bank, no hole)\n",
				        img_lo, img_lo + (uint32)TRAMP_PARCEL_SIZE,
				        old_size, nk_bank0_size, (old_size - nk_bank0_size) / 1024);
			}
		}

		WriteMacInt32(sysinfo_addr + 0x000, ram_size_bytes);  // PhysicalMemorySize (full)
		if (nk_mem_carve) {
			WriteMacInt32(sysinfo_addr + 0x004, nk_bank0_size);  // UsableMemorySize  (carved)
			WriteMacInt32(sysinfo_addr + 0x008, nk_bank0_size);  // LogicalMemorySize (carved)
		}
		WriteMacInt32(sysinfo_addr + 0x030, RAMBase);         // Bank0Start
		WriteMacInt32(sysinfo_addr + 0x034, nk_bank0_size);   // Bank0Size (carved when gated)
		ppc_cpu->gpr(5) = sysinfo_addr;
		/* #1621 T14: export the usable top for NS_M18_ARENA_PAST_RAM_FAULT_FLOOR=bank0
		 * (defined in ppc-execute.cpp; read only by that default-off gate). */
		ns_nk_usable_top = (uint32)RAMBase + nk_bank0_size;
		fprintf(stderr, "[NW-TRAMP] NKSystemInfo@%08x: PhysMem=%08x Bank0=[%08x..+%08x)%s\n",
		        sysinfo_addr, ram_size_bytes, (uint32)RAMBase, nk_bank0_size,
		        nk_mem_carve ? " [NK_MEM_CARVE: usable<phys, top reserved]" : "");

		/* P7: IRP (Info Record Page) — the skipped cold-init (0x5031008C) normally
		 * sets [KDP-0x20] = KDP - 0xA000. The free-list bank scan (Reset.s) reads
		 * bank entries from IRP+0xDF0..IRP+0xEBC (26 eight-byte {start,size} pairs)
		 * via: r30 = [KDP-0x20]; r19 = r30 + 0xDE8; then iterates lwzu/lwz at r19.
		 * Without this pointer, r30=0 and the scan reads guest low memory (all zeros),
		 * producing r22=0xFFFFFFFC (no pages found) and an ~infinite mapping loop. */
		const uint32 irp_base = kdp - 0xA000;  // = 0x68FF4000 (inside sub-KDP pool)
		WriteMacInt32(irp_base + 0xDF0, RAMBase);         // Bank0Start
		WriteMacInt32(irp_base + 0xDF4, nk_bank0_size);   // Bank0Size (carved when gated; #324 H-mem — see NKSystemInfo block above)
		// Banks 1-25 already zero (sub-KDP pool was zeroed above)
		fprintf(stderr, "[NW-TRAMP] IRP=%08x, bank0@%08x=[%08x..+%08x)\n",
		        irp_base, irp_base + 0xDF0, (uint32)RAMBase, nk_bank0_size);

		/* #1151 NK-IMAGE bank carve (NS_M18_NK_IMAGE_BANK — DEFAULT-OFF).
		 * Docs: docs/newworld-boot/I1151-NK-IMAGE-BANK-CARVE.md,
		 * docs/newworld-boot/I1882-NK-WINDOW-DESIGN.md §1.
		 *
		 * WHAT IT DOES: splits the Bank0 of the NKSystemInfo record WE author (the
		 * forge record and its IRP+0xDF0 mirror, written just above) into two banks
		 * with a hole over the staged container [rom_virt, rom_virt+TRAMP_PARCEL_SIZE)
		 * = [0x00c00000,0x01000000), which holds the NK body (0x00f10000) and its `sc`
		 * dispatch table (0x00f1ad34).
		 *
		 * ⛔ PREMISE CORRECTED 2026-09-23 (#1882; ledger 1151-NK-BANK-CARVE, superseded
		 * in part, and 1151-WILD-BLR, tagged on the NK_IMAGE_TOP block above).  This carve was written because "Bank0 publishes [RAMBase, +usable)
		 * as free RAM, which CONTAINS the NK, so a guest BlockMove is free to allocate
		 * over it" (a wrong-memory-map reading, #324 one region lower).  Withdrawn: the
		 * live NanoKernel does not read this forge table.  It reads the Trampoline's
		 * table at [KDP-0x20]+0xDF0, which already has a hole at [0x00eff000,
		 * 0x01000000).  The guest's map is right; our flat blue DR=1 store serving
		 * lands on the NK (#1621 class).  So the hole this gate adds was already
		 * present in the table that matters, and absent from nothing the guest reads.
		 * The INERT result below stands; the reason it was inert is that one.
		 *
		 * WHAT THIS GATE DOES NOT DO: it edits only the forge table.  It changes no
		 * bank the live NK reads, moves nothing, and does not stop the clobber.  In
		 * plain terms: arming it changes a table nobody consults on the real-Trampoline
		 * path, so it cannot protect the NanoKernel.  Do not arm it as a fix.
		 *
		 * THE EXPRESSION (measured against the NanoKernel's own source, the v2
		 * kernel we run — NKInit.s `ListFreePhysicalPages`, mirrored by Reset.s
		 * `Reset68kPageDescriptors`): NKSystemInfo carries MaxBanks = 26 eight-byte
		 * {start,size} pairs at +0x030..+0x0FC, mirrored at IRP+0xDF0..0xEBC (the
		 * IRP copy IS `IRP.SystemInfo + NKSystemInfo.Bank0Start`). The scan is a
		 * fixed 26-iteration loop with NO early termination on a zero-size bank and
		 * NO contiguity requirement, so two banks with a hole between them are
		 * expressible and counted correctly.
		 *
		 * ⚠ WHY THIS IS DEFAULT-OFF AND IS NOT A FIX. The same kernel source
		 * shows the page list is a LINEAR array: logical page N <- FlatPageList[N],
		 * and NKBuiltinInit.s anchors the blue area at the FIRST nonzero bank. So a
		 * hole shears logical from physical for everything above it — and our
		 * DIRECT_ADDRESSING lane is flat V=P (the HTAB is never consulted for an
		 * in-RAM EA). On that lane the guest still ADDRESSES 0x00f1ad34 directly, so
		 * arming this alone does NOT stop the clobber (MEASURED — see the doc).
		 * (#1882 correction: it was landed as "the prerequisite for the guest-MMU
		 * lane that would make it bite".  It is not one.  A lane that translates
		 * blue accesses would translate through the live NK map, which already
		 * excludes the NK window, so it needs nothing from this forge edit.) */
		/* Read the env DIRECTLY: MachineFrontierGate() resolves only names in the
		 * k_graduated_gates DEFAULT-ON catalog and returns false for anything else,
		 * so routing a default-OFF gate through it makes it silently unarmable
		 * (caught by the missing [NK-IMAGE-BANK] receipt in the first armed run). */
		const char *nk_image_bank_env = getenv("NS_M18_NK_IMAGE_BANK");
		if (nk_image_bank_env && *nk_image_bank_env &&
		    strcmp(nk_image_bank_env, "0") != 0) {
			const uint32 img_lo = TrampolineRomVirtPlanned();
			const uint32 img_hi = img_lo + TRAMP_PARCEL_SIZE;
			const uint32 bank_lo = (uint32)RAMBase;
			const uint32 bank_hi = (uint32)RAMBase + nk_bank0_size;
			/* Mode "c" = the agreed Option-C fallback: ONE bank starting above the
			 * image (reserve [RAMBase..img_hi)) instead of a two-bank hole. Kept as
			 * a mode so the fallback has a MEASURED verdict rather than an argued
			 * one. It is strictly worse: NKBuiltinInit.s anchors the blue area at
			 * the FIRST nonzero bank, so this moves the blue base off 0 — the
			 * #681 RAMBase-shear class. */
			const bool mode_c = (nk_image_bank_env[0] == 'c' || nk_image_bank_env[0] == 'C');
			if (mode_c && img_lo != 0 && img_hi < bank_hi) {
				const uint32 b0_size = bank_hi - img_hi;
				WriteMacInt32(sysinfo_addr + 0x030, img_hi);    // Bank0Start
				WriteMacInt32(sysinfo_addr + 0x034, b0_size);   // Bank0Size
				WriteMacInt32(irp_base + 0xDF0, img_hi);        // Bank0Start
				WriteMacInt32(irp_base + 0xDF4, b0_size);       // Bank0Size
				fprintf(stderr, "[NK-IMAGE-BANK] armed MODE-C: single bank "
				        "[%08x..+%08x); [%08x..%08x) reserved below it\n",
				        img_hi, b0_size, bank_lo, img_hi);
			} else if (img_lo != 0 && img_lo > bank_lo && img_hi < bank_hi) {
				const uint32 b0_size = img_lo - bank_lo;
				const uint32 b1_size = bank_hi - img_hi;
				/* Bank0 = below the image, Bank1 = above it. Both mirrors. */
				WriteMacInt32(sysinfo_addr + 0x034, b0_size);   // Bank0Size
				WriteMacInt32(sysinfo_addr + 0x038, img_hi);    // Bank1Start
				WriteMacInt32(sysinfo_addr + 0x03c, b1_size);   // Bank1Size
				WriteMacInt32(irp_base + 0xDF4, b0_size);       // Bank0Size
				WriteMacInt32(irp_base + 0xDF8, img_hi);        // Bank1Start
				WriteMacInt32(irp_base + 0xDFC, b1_size);       // Bank1Size
				fprintf(stderr, "[NK-IMAGE-BANK] armed: NK image hole [%08x..%08x) "
				        "withheld; bank0=[%08x..+%08x) bank1=[%08x..+%08x) "
				        "usable %08x->%08x (-%u KB)\n",
				        img_lo, img_hi, bank_lo, b0_size, img_hi, b1_size,
				        nk_bank0_size, b0_size + b1_size,
				        (img_hi - img_lo) / 1024);
			} else {
				fprintf(stderr, "[NK-IMAGE-BANK] NOT armed: image [%08x..%08x) is not "
				        "strictly inside bank0 [%08x..%08x) - refusing to author a "
				        "bank table I cannot express\n",
				        img_lo, img_hi, bank_lo, bank_hi);
			}
		}

		/* M6a Wave 2 item #1 (M6A-WAVE2-SHIM-RECON.md §2 Option A, §3 row 1):
		 * seed the NK hardware-info record ('Hnfo') behind [KDP+0xfd0] so the ROM's
		 * 68k machine detect (0x5000afb4: move.l ([$68ffefd0],$70),d0 / cmpi.l
		 * #'Hnfo' / move.w ([$68ffefd0],$76),d0 — byte-verified in the raw parcels
		 * image) takes the data-driven table-match path (0xAB86, record list @0xE15C,
		 * id 0x3035 = [0xE1DC]) and the raw machine-probe dispatcher at ROM+0xAD7C —
		 * which jumps into AddrMap DATA and F-line-faults (memo §1.2/§1.3) — is
		 * never reached.
		 *
		 * Placement: record at IRP+0xf00 = 0x68ff4f00, in the mapped+zeroed sub-KDP
		 * pool (clear of the NKSystemInfo block at +0x000..0x120, the IRP bank table
		 * at +0xDF0..0xEBC, and the NK pool free-list at KDP-0x7000). This address
		 * ALSO satisfies the PPC-side sibling check [[KDP-0x20]+0xf70] == 'Hnfo'
		 * (memo §2.4 item 4 / §6.5 same-record hypothesis: [KDP+0xfd0] =
		 * [KDP-0x20]+0xf00 puts the +0x70 tag at IRP+0xf70) for free.
		 *
		 * Record layout (memo §2 Option A + §6.4):
		 *   +0x08  pointer to a writable scratch record — the copy-out at ROM+0xAC20
		 *          (movea.l ([$68ffefd0],$8),a0; byte-verified) writes scratch
		 *          fields +0x10..+0x16
		 *   +0x70  'Hnfo' tag (0x486e666f)
		 *   +0x76  machine id WORD = 0x3035 (the id the universal_info patch's
		 *          synthesized record carries; present in the parcels record table
		 *          at 0xE1DC)
		 *   rest   zero (pool pre-zeroed above)
		 * Scratch record at 0x68ff5000 — the machine-detect copy-out writes
		 * scratch bytes +0x10..+0x17 there, so it is NOT free space.  Rung 2
		 * Task T: the MM save-record pool, briefly staged at this same address
		 * (the rev 2 C1 collision), is relocated to 0x68ff5800; the scratch
		 * page reserve is 0x68ff5000..0x68ff57ff.  Authoritative allocation:
		 * the "Sub-KDP occupancy map" in M6A-ONGOING-ENTRY-DESIGN.md
		 * ("Rung 2 contracts") — consult/extend it before placing ANYTHING in
		 * [0x68ff4000..0x68ffc000).
		 *
		 * NOTE: the [KDP+0xfd0] POINTER lives in the KDP page, which NK cold-init
		 * partially wipes (cf. the KDP+0x6b4 cap clobber, comment below) — the
		 * table[0] trampoline (rom_patches.cpp, PatchROM_NW_trampoline) re-asserts
		 * it GUEST-SIDE after NK init; the record body here is the durable part. */
		const uint32 hnfo_rec     = irp_base + 0xf00;   // 0x68ff4f00
		const uint32 hnfo_scratch = irp_base + 0x1000;  // 0x68ff5000
		WriteMacInt32(hnfo_rec + 0x08, hnfo_scratch);   // writable scratch (0xAC20 copy-out)
		WriteMacInt32(hnfo_rec + 0x70, 0x486e666f);     // 'Hnfo' tag
		WriteMacInt16(hnfo_rec + 0x76, 0x3035);         // machine id (memo: [0xE1DC])
		WriteMacInt32(kdp + 0xfd0, hnfo_rec);           // [KDP+0xfd0] → record
		fprintf(stderr, "[NW-TRAMP] W2 'Hnfo' record @%08x ([KDP+0xfd0]), id=0x3035, "
		        "scratch=%08x (machine-detect data path, memo §2 Option A)\n",
		        hnfo_rec, hnfo_scratch);

		/* NS_M18 D2 (#112): faithful packed "PMR&" OF device-tree blob producer.
		 * GATE: NS_M18_DT_BLOB (default-OFF) AND NewWorld. Gate-off is byte-
		 * identical (this block is skipped entirely; [Hnfo+0x04] stays NIL and
		 * [Hnfo+0x08] stays the machine-detect scratch ptr seeded above).
		 *
		 * D0 (agent-memory d0_importer_reachability_verdict) MEASURED that HEAVY
		 * already REACHES the in-ROM 68k DeviceTreeBase reader 0x500444d6
		 * (loads [Hnfo+0x04]); on HEAVY [Hnfo+0x04]=NIL so the importer walk finds
		 * a NIL source, authors nothing, and the System dies at the empty-registry
		 * wall 0x34101000. Here we serialize our Core99 OF-CI tree
		 * (openfirmware_ci.cpp) into the DISASM-proven packed format and publish it
		 * at DeviceTreeBase so the already-running walker authors Devices:device-
		 * tree:* and clears the wall. This feeds the REAL producer its real input;
		 * it is NOT a hand-authored NameRegistry forge.
		 *
		 * Hnfo+0x08 reconciliation: the real NKHWInfo holds DeviceTreeEnd at +0x08
		 * (QEMU-measured 0x6404e32c). The M6a machine-detect copy-out at ROM+0xAC20
		 * (movea.l ([$68ffefd0],$8),a0; writes a0+0x10..0x16) consumes +0x08 as a
		 * WRITABLE pointer — on a real boot that writable pointer IS DeviceTreeEnd
		 * (mapped OF memory past the tree). So pointing +0x08 at blobEnd satisfies
		 * BOTH the importer's DeviceTreeEnd AND machine-detect's scratch write,
		 * provided blobEnd+0x10.. is mapped+zeroed (the 128KB blob region below has
		 * ample headroom past the ~few-KB blob). Gate-off keeps the 0x68ff5000
		 * scratch seed. */
		if (MachineEnvFlag("NS_M18_DT_BLOB") && MachineProfileIsNewWorld()) {
			of_ci_context *dt = of_ci_create_core99();
			size_t blen = 0;
			const uint32 dt_stage_cap = 0x20000;   // 128 KB staging
			uint8 *stage = dt ? (uint8 *)malloc(dt_stage_cap) : NULL;
			if (dt && stage) {
				of_ci_set_memory_size(dt, RAMSize);  // /memory reg size = real RAMSize
				blen = of_ci_serialize_packed(dt, stage, dt_stage_cap);
			}
			/* Dedicated mapped region for the blob, placed in the unmapped gap
			 * just BELOW KernelMemoryBase (kmem_base, computed above). This MUST
			 * be < EMU_SPAN (0x69000000): the 68k emulator reads memory through
			 * NATMEM_EMU, whose mirror (main_unix.cpp ns_m18_build_natmem_emu,
			 * built AFTER this NW-TRAMP setup) snapshots every committed region in
			 * [0..0x69000000) into the 68k view. A blob ABOVE 0x69000000 is NOT
			 * mirrored -> the in-ROM 68k getprop walker SIGSEGVs dereferencing it
			 * (measured: walker r24=0x50044512 faulted on r16=DeviceTreeBase at
			 * 0x6902xxxx). Below kmem_base is unmapped + unused (NK allocates
			 * upward FROM kmem_base), and < 0x68ff4000 < EMU_SPAN, so a fresh map
			 * here is both free and within the 68k-visible mirror window. */
			const uint32 blob_map_size = 0x20000;   // 128 KB (blob + machine-detect headroom)
			const uint32 blob_base     = kmem_base - blob_map_size;
			bool placed = false;
			if (blen >= 12) {
				static NewWorldPersistentMapping blob_mapping = {};
				if (ensure_newworld_mapping(&blob_mapping, blob_base,
				                            blob_map_size, "DT-BLOB")) {
					memset(Mac2HostAddr(blob_base), 0, blob_map_size);
					memcpy(Mac2HostAddr(blob_base), stage, blen);
#if defined(__APPLE__)
					/* The in-ROM OF->NR importer walks this blob from the 68k DR
					 * emulator, which reads memory through NATMEM_EMU. That mirror
					 * was already built (main_unix) before this NW-TRAMP map, so
					 * alias the blob region into it now (copy=FALSE shared backing),
					 * exactly as ns_m18_build_natmem_emu() does. Without this the
					 * walker SIGSEGVs (measured: r24=0x50044512 lwzx on
					 * r16=DeviceTreeBase). */
					if (ns_m18_natmem_emu_base) {
						mach_vm_address_t dst = (mach_vm_address_t)(ns_m18_natmem_emu_base + blob_base);
						vm_prot_t cur = 0, mx = 0;
						kern_return_t kr = mach_vm_remap(
							mach_task_self(), &dst, blob_map_size, 0,
							VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(),
							(mach_vm_address_t)(uintptr_t)Mac2HostAddr(blob_base),
							FALSE /*share backing*/, &cur, &mx, VM_INHERIT_NONE);
						fprintf(stderr, "[NW-TRAMP] D2 DT-BLOB: NATMEM_EMU alias %s "
						        "(emu_dst=%llx kr=%d)\n",
						        (kr == KERN_SUCCESS) ? "ok" : "FAILED",
						        (unsigned long long)dst, kr);
					}
#endif
					const uint32 dt_base = blob_base + 0x0c;       // DeviceTreeBase (root node)
					const uint32 dt_end  = blob_base + (uint32)blen; // DeviceTreeEnd
					WriteMacInt32(hnfo_rec + 0x04, dt_base);       // [Hnfo+0x04] = DeviceTreeBase
					WriteMacInt32(hnfo_rec + 0x08, dt_end);        // [Hnfo+0x08] = DeviceTreeEnd
					// #194 s417: these counters belong to the Mach fastmem seam above.
#if defined(__APPLE__) && defined(_STRUCT_ARM_THREAD_STATE64)
					g_m18_dt_blob_base = blob_base;
					g_m18_dt_blob_end  = dt_end;
					g_m18_dt_blob_size = blob_map_size;
#endif
					placed = true;
					fprintf(stderr, "[NW-TRAMP] D2 DT-BLOB: %zu bytes @%08x mapped [%08x..%08x), "
					        "[Hnfo+0x04]=DeviceTreeBase=%08x [Hnfo+0x08]=DeviceTreeEnd=%08x\n",
					        blen, blob_base, blob_base, blob_base + blob_map_size, dt_base, dt_end);
				}
			}
			if (!placed)
				fprintf(stderr, "[NW-TRAMP] D2 DT-BLOB: FAILED (serialized=%zu bytes, map ok? %d) "
				        "— [Hnfo+0x04]/+0x08 left unchanged\n", blen,
				        (int)(blen >= 12));
			if (stage) free(stage);
			if (dt) of_ci_destroy(dt);
		}

		/* R3a Option A (Leg alpha; #201 / #215 / #212 / PR #211) — NS_M18_DTBASE_PROPAGATE,
		 * default-OFF. Complete the S1 /mmu work-area aperture the real firmware relies on.
		 *
		 * MEASURED ROOT CAUSE (2026-07-10, 3 FRESH HEAVY 8-gate boots; write-gap sizing +
		 * R3a findings): the REAL Trampoline copy/materialize pass RUNS and writes a full,
		 * importer-format packed device tree ("PMR&BGsTree" self-relative blob, root at
		 * 0x0100000c, ~222 KB to 0x010363e4) to the claim-arena floor at LOGICAL 0x01000000
		 * via V=P stores (NS_M18_DT_BLOB was OFF -> this is the Trampoline's native output,
		 * not our serializer). But it ADVERTISES DeviceTreeBase = PHYSICAL 0x6400000c in a
		 * two-address work-area model (disasm MacOS.elf 0x20c59c: lis r4,0x6400 -> physical
		 * base 0x64000000; DeviceTreeBase = phys+0x0C). On real hardware the Trampoline's
		 * /mmu `map` establishes logical(0x01000000) -> physical(0x64000000) so the tree the
		 * copy pass writes logically lands physically at 0x64000000 and 0x6400000c is valid.
		 * On HEAVY the /mmu backend (trampoline_ofci_backends.cpp mmu_backend) is a
		 * NON-ACCEPTANCE recording stub: its `map` arm only RECORDS (virt,phys,size,mode),
		 * it NEVER remaps host pages. So the aperture is never established; the V=P stores
		 * land at physical 0x01000000 while DeviceTreeBase points at the UNBACKED, byte-zero
		 * physical 0x6400000c. MEASURED coherence split: live Hnfo [0x1fdf4f04]=0x6400000c
		 * (dangles), forge Hnfo [0x68ff4f04]=NIL (the cell the 68k importer 0x50044740 reads).
		 * The importer derefs a NIL/empty root, exits at 0x500447be before authoring any NR
		 * node -> #101 author gap / #194 DriverServices gap.
		 *
		 * R3a PRIOR ART (2026-07-10, findings 2026-07-10-r3a-dtbase-propagate): backed
		 * 0x64000000 with a FRESH ZERO page + propagated the live pointer. Result (c): forge
		 * cell non-NIL and readable, but the region was EMPTY (the tree is at 0x01000000, not
		 * 0x64000000) -> importer still bailed on an empty root. R3a "backed the right ADDRESS,
		 * wrong CONTENT."
		 *
		 * OPTION A (this code, PREFERRED, FAITHFUL): stand up the aperture the real /mmu map
		 * would create by ALIASING physical 0x64000000 to the SAME host backing pages as the
		 * real tree at logical 0x01000000 (mach_vm_remap copy=FALSE shared). Then 0x6400000c
		 * resolves to the real "PMR&BGsTree" root and the advertised DeviceTreeBase becomes
		 * valid — exactly what a real Apple /mmu produces. Because the alias is SHARED, the
		 * Trampoline's later V=P stores into 0x01000000 are visible at 0x6400000c with NO
		 * timing race (Piece 1 runs here EARLY, before the copy pass; the pages are shared, so
		 * content written later still appears). Piece 2 (twi seam, ns_m18_dtbase_propagate)
		 * then copies the live DeviceTreeBase to the forge Hnfo the 68k reads.
		 *
		 * FAITHFUL, NOT A FORGE (poke-ledger: FAITHFUL): this completes the S1 /mmu acceptance
		 * the real firmware depends on (it materializes the aperture, not the content) and
		 * propagates the Trampoline's OWN computed output. No hand-authored NR node, no
		 * fabricated tree bytes. Gated default-OFF for safety until the real /mmu backend lands
		 * in S1 (then this becomes redundant and retires). Same CFGINFO-MIRROR class as the
		 * live<->forge KDP reconciliations. Sizing / dimensions: extent 0x6400000c..0x640363e4
		 * (~222 KB) rounded up to a 256 KB segment (0x40000); 0x64000000 < EMU_SPAN 0x69000000
		 * so it is inside the 68k-visible NATMEM_EMU mirror window.
		 *
		 * CAVEAT: this is the #101/#194 importer leg. It does NOT clear the #201 accl/font park
		 * (the closure client was MEASURED not to read DeviceTreeBase: 44-site xref, 0 in the
		 * closure range). Success = importer advances past its DeviceTreeBase-read bail. */
		if (MachineFrontierGate("NS_M18_DTBASE_PROPAGATE") && MachineProfileIsNewWorld()) {   // default-ON NewWorld (opt-out =0)
			const uint32 tree_logical = 0x01000000;   // where the Trampoline's V=P flatten lands (root 0x0100000c)
			const uint32 dtb_phys     = 0x64000000;   // advertised PHYSICAL DeviceTree work-area base (DeviceTreeBase=0x6400000c)
			/* DeviceTree aperture span. 0x40000 (256 KB) sized the driver-LESS tree
			 * (0x6400000c..0x640363e4, ~222 KB). When the driver-parcel carriers attach
			 * (NS_M18_OFCI_COMPAT_DRIVERS: gmac/keylargo-ata), the Trampoline's parcel
			 * matcher decompresses each driver PEF payload INTO the DeviceTree, growing it
			 * to DeviceTreeEnd=0x6404703c (~283 KB, MEASURED 2026-07-11). The DR 68k PEF
			 * relocation loop at 0x680691c8 then reads the driver PEF near the tree tail and
			 * walks r17 to 0x64040000 (lwzu r4,4(r17), r17=0x6403fffc) — one word PAST the
			 * 256 KB aperture -> deterministic SIGSEGV at EA 0x64040000 (host NATMEM_EMU
			 * 0x440064040000). Root-caused 2026-07-11 (docs/planning/newsheep/2026-07-11-
			 * closure-breadth-fix.md): NOT a JIT bug / forge / missing PEF loader — the
			 * arena mirror is undersized vs the driver-augmented tree. NS_M18_DT_MIRROR_FULL
			 * (default-OFF -> byte-identical) sizes the aperture to 0x80000 (512 KB) which
			 * covers the measured 283 KB tree with margin; extra pages just alias unused
			 * shared tree-logical RAM (harmless when unread). #201/#212/#194. */
			const uint32 dtb_size     = MachineEnvFlag("NS_M18_DT_MIRROR_FULL") ? 0x00080000u : 0x00040000u;
#if defined(__APPLE__)
			mach_vm_address_t src = (mach_vm_address_t)(uintptr_t)Mac2HostAddr(tree_logical);
			/* (1) PHYSICAL aperture in the PPC/NK NATMEM view: alias 0x64000000 to the SAME
			 * backing pages as the tree at logical 0x01000000 (copy=FALSE shared). This is the
			 * aperture a real Apple /mmu map would establish. Shared => the Trampoline's later
			 * V=P stores into 0x01000000 appear at 0x6400000c with no timing race. */
			{
				mach_vm_address_t dst = (mach_vm_address_t)(uintptr_t)Mac2HostAddr(dtb_phys);
				vm_prot_t cur = 0, mx = 0;
				kern_return_t kr = mach_vm_remap(
					mach_task_self(), &dst, dtb_size, 0,
					VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(),
					src, FALSE /*share backing*/, &cur, &mx, VM_INHERIT_NONE);
				fprintf(stderr, "[NW-TRAMP] R3a-A DTBASE-APERTURE: NATMEM phys 0x64000000 <- "
				        "logical 0x01000000 (real tree, shared) %s (dst=%llx kr=%d)\n",
				        (kr == KERN_SUCCESS) ? "ok" : "FAILED",
				        (unsigned long long)dst, kr);
			}
			/* (2) 68k view: alias 0x64000000 in NATMEM_EMU to the same tree pages, so the
			 * in-ROM 68k OF->NR importer (reads via RMEMBASE=NATMEM_EMU) derefs the real tree
			 * at 0x6400000c. Piece 2's topup re-mirrors this too; belt-and-suspenders. */
			if (ns_m18_natmem_emu_base) {
				mach_vm_address_t dst = (mach_vm_address_t)(ns_m18_natmem_emu_base + dtb_phys);
				vm_prot_t cur = 0, mx = 0;
				kern_return_t kr = mach_vm_remap(
					mach_task_self(), &dst, dtb_size, 0,
					VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(),
					src, FALSE /*share backing*/, &cur, &mx, VM_INHERIT_NONE);
				fprintf(stderr, "[NW-TRAMP] R3a-A DTBASE-APERTURE: NATMEM_EMU 0x64000000 <- "
				        "logical 0x01000000 (real tree, shared) %s (emu_dst=%llx kr=%d)\n",
				        (kr == KERN_SUCCESS) ? "ok" : "FAILED",
				        (unsigned long long)dst, kr);
			}
#endif
			fprintf(stderr, "[NW-TRAMP] R3a-A DTBASE-PROPAGATE: physical 0x64000000 aperture "
			        "aliased to the real V=P tree at 0x01000000 (shared); forge-Hnfo pointer "
			        "copy deferred to twi seam (ns_m18_dtbase_propagate)\n");
		}


		ppc_cpu->sprg_reg(0) = kdp;
		// M3a (Boot-A root cause): the cold MSR fiction 0xf072 claims EE=1 from the
		// first instruction, so the first DEC expiry delivered into NK COLD-INIT
		// (all registers zero, LR=0 -> the handler's r7-flag blr exit jumped to 0).
		// Architecturally reset MSR has EE=0; the OS enables interrupts when ready.
		// Seed the newworld boot MSR as the fiction MINUS EE (0x7072): delivery
		// defers (deferred_ee telemetry) until the NK genuinely raises EE, at which
		// point the Task-3 EE-edge re-raise delivers at the correct moment.
		// Paravirtual keeps 0xf072 (cold value in init_registers, untouched).
		// NS_M18 S3-impl T4: RETIRE the boot-MSR forge under the master gate. The
		// real NK boot path (S2b's CHRP launch seam below, glue:~3547, "overrides
		// the register state the forge above staged ... MSR") programs MSR live; the
		// forge here is a substitute for the unbuilt loader (Stop-rule #1). Gate OFF
		// (paravirtual + gated-OFF newworld): the 0x7072 seed runs byte-identically.
		if (!NkSupervisorEnabled()) {
			ppc_cpu->set_msr_architectural(0x7072);
			fprintf(stderr, "[EXC] boot MSR seeded 0x7072 (EE=0 until the NK enables interrupts)\n");
		} else {
			fprintf(stderr, "[NK-SUP] T4: boot-MSR forge RETIRED — MSR left to the NK's "
			        "live boot/launch path (cold init_registers value until the loader sets it)\n");
		}
		memset(Mac2HostAddr(kdp - 0x1000), 0, 0x1000);
		WriteMacInt32(kdp - 4, kdp);
		WriteMacInt32(kdp - 0x20, irp_base);  // [KDP-0x20] = IRP base (NK cold-init overwrites with real alloc)
		g_nw_kdp = kdp;                        // SheepGetLiveIRPBase() reads [g_nw_kdp-0x20] dynamically
		fprintf(stderr, "[NW-TRAMP] SPRG0=%08x, [SPRG0-4]=KDP=%08x, [KDP-0x20]=IRP=%08x\n",
		        (uint32)kdp, (uint32)kdp, irp_base);
		/* NB: the page-descriptor build-loop cap (KDP+0x6b4) cannot be seeded here —
		 * the nanokernel cold-init zeroes the KDP region after init_emul_ppc, so any
		 * value written now is clobbered before the loop reads it. The cap is forced
		 * to the real page count via a ROM instruction patch instead; see the
		 * "page-descriptor loop cap" patch in rom_patches.cpp (patch_nanokernel). */

		/* P8: Dispatch fields for the 68k emulator handoff.
		 * The parcels nanokernel's dispatch routine (0x503126b4) does:
		 *   lwz r8, 0x5a0(r1)  → mtspr SPRG0  (context ptr)
		 *   lwz r8, 0x5a4(r1)  → addi +0x26e8 → mtspr SRR0  (68k code base → entry)
		 *   lwz r4, 0x648(r1)  (opcode table — set below)
		 *   lwz r9, -0x964(r1) → mtspr SRR1   (UserModeMSR — set below)
		 *   rfi  → enters SheepShaver's DR Emulator at code_base + 0x26e8
		 *
		 * The cold-init path (0x50310040, never taken) sets +0x5a0/+0x5a4 and posts
		 * the first work item to [KDP-0x900]. We seed them here instead.
		 * code_base: patch_68k_emul() writes emulator start at ROM+0x36f900.
		 * 0x5036f900 - 0x26e8 = 0x5036d218. */
		const uint32 emul_code_base = (uint32)ROMBase + 0x36d218;
		WriteMacInt32(kdp + 0x5a0, kdp);             // context ptr = KDP (same as SPRG0)
		WriteMacInt32(kdp + 0x5a4, emul_code_base);  // 68k code base (primary ROM)
		// [KDP-0x900] = SCC (serial controller) base address.
		// The nanokernel's check_work (0x50326880) reads SCC RR0 via this
		// pointer; if null, returns -1 immediately (no serial hardware).
		// Non-null: check_work does BAT3-setup, reads RR0 byte 2, checks
		// bit 0 ("Rx char available"). If set, reads data byte 6.
		//
		// The register access pattern (alternating reg#/data writes at
		// offsets 2 and 6) matches a Zilog SCC (8530), not a VIA 6522.
		//
		// M1: point check_work at the bus's SCC region (0xF3012000). The SCC 8530
		// model (machine/dev_scc8530.cpp) answers RR0 honestly — bit0 ("Rx char
		// available") is always 0 because no Rx source is connected in M1, so the
		// old M0 phantom-character hazards no longer apply: the nanokernel's idle/
		// yield primitive (0x503272e0) never falls through to the Thud debug console
		// (0x50327540), and check_work's timeout loop (0x50326548) sees a stable
		// "no character" state. The byte writes the nanokernel makes during SCC init
		// now Mach-fault into the model instead of corrupting fake memory
		// (SPIKE-S3 §2: lbz +2 = RR0, lbz +6 = data, full WR init at 0x50326980).
		// NS_NW_NO_SCC=1 restores the M0 behavior (base 0 → check_work returns -1).
		if (!MachineEnvFlag("NS_NW_NO_SCC")) {
			WriteMacInt32(kdp - 0x900, 0xF3012000);
			fprintf(stderr, "[NW-TRAMP] [KDP-0x900]=0xF3012000 (SCC via MMIO bus)\n");
		} else {
			WriteMacInt32(kdp - 0x900, 0);
			fprintf(stderr, "[NW-TRAMP] [KDP-0x900]=0 (no SCC — check_work returns -1)\n");
		}
		fprintf(stderr, "[NW-TRAMP] dispatch: +0x5a0(ctx)=%08x, +0x5a4(code_base)=%08x, "
		        "entry=%08x\n",
		        kdp, emul_code_base, emul_code_base + 0x26e8);

		// ECB pointer and DR Emulator KDP fields (read by DR Emulator at handoff).
		// These must be set for Path A (nanokernel trampoline) as well as Path B.
		const uint32 ecb = kdp + 0x1000;
		WriteMacInt32(kdp + 0x65c, ecb);          // ECB ptr → EmulatorData at KDP+0x1000
		WriteMacInt32(kdp + 0x660, 0);
		// M6a Wave 1 rev-2 finding 6 NOTE: [KDP+0x5a4] (=0x5036d218, 68k code
		// base, seeded above) is a DORMANT cross-world constant — PRIMARY-world
		// value in a mirror-world boot, on a route probe-verified never to
		// execute today (the jump68k dispatch tail / patched entry).
		// Reconcile when its route goes live (M6A-DR-HANDOFF-ANALYSIS.md §3).
		//
		// Rung-2 Task X RESOLUTION (verify-and-leave, plan rev 3.1 item 4) for
		// the [KDP+0x5f0/+0x5f4] pair below: these glue seeds are DEAD ON
		// ARRIVAL.  NK cold-init rebuilds both words to the staged NK pair
		// 0x50313bf8/0x503143a0 BEFORE the first table[0] dispatch — probe
		// evidence (/tmp/taskx_boot1.log, 2026-06-11): at table[0] COLD entry
		// visit=1 (the earliest post-NK observable) [KDP+0x5f0]=0x50313bf8
		// [KDP+0x5f4]=0x503143a0 already, and identically at the first WARM
		// (native-completion) entry.  The live warm switch-back path traverses
		// the NK-rebuilt values correctly (W2 round trip) — do NOT retarget to
		// the mirror (the once-planned 0x50466080 retarget is STRUCK: it would
		// destroy both switch directions).  CHOICE: comment-only, seeds kept —
		// removal can't be fully proven safe (a pre-NK-rebuild reader inside NK
		// cold-init can't be excluded without instrumenting NK init, and the
		// known consumers — the slot-stub exits — first run post-rebuild), and
		// the stale primary-world values are guaranteed overwritten pre-dispatch.
		WriteMacInt32(kdp + 0x5f0, (uint32)ROMBase + 0x366080);  // EMUL_RETURN handler (dead seed, see above)
		WriteMacInt32(kdp + 0x5f4, (uint32)ROMBase + 0x366080);  // (dead seed — NK rebuilds pre-dispatch)
		// M6a Wave 1 (memo §3 row "[KDP+0x648]"; plan rev 2 finding 7): this field
		// is architecturally the entry-VECTOR table, not the opcode dispatch table —
		// the skipped NK writer (0x503107fc) computes LA_EmulatorCode + [ConfigInfo
		// +0x84] = ROMBase+0x460000+0xe8c0.  The old seed ROMBase+0x380000 was wrong
		// on both identity (opcode table) and world (primary, in a mirror boot).
		// Mirror entry-vector table = ROMBase+0x46e8c0 (table[0] = the [NW-TRAMP]
		// redirect target, probe-verified entered).
		WriteMacInt32(kdp + 0x648, (uint32)ROMBase + 0x46e8c0);  // entry-vector table (mirror)
		WriteMacInt32(kdp - 0x964, 0x0000d032);                  // UserModeMSR

		// 68k exception vectors: SP=0 (diagnostic), reset PC, and rte stubs for 2..63.
		// S2b.1 (#101): warm-entry gate retargets the reset PC (0x2a cold / 0xb4 warm).
		// Default OFF => ROMBase+0x2a, byte-identical.
		const uint32 reset_68k = (uint32)ROMBase + (MachineEnvFlag("NS_M18_WARM_ENTRY") ? 0xb4 : 0x2a);
		WriteMacInt32(0, 0);
		WriteMacInt32(4, reset_68k);
		const uint32 rte_addr = (uint32)ROMBase + 0x3196;
		for (int vec = 2; vec < 64; vec++)
			WriteMacInt32(vec * 4, rte_addr);
		/* M6a Wave 2 item #2 (M6A-WAVE2-SHIM-RECON.md §2 "exception-vector
		 * quick-win", §3 row 2): vectors 0x10 (illegal) / 0x28 (A-line) / 0x2C
		 * (F-line) get DEDICATED diagnosable-stop stubs — one `bra.s *` self-loop
		 * each, planted by PatchROM_NW_trampoline in the mirror zero run at
		 * 0x50429c00/10/20 — so a vectored exception parks at a unique probe-able
		 * PC instead of the shared rte stub (or, pre-fix, the PC=0 slide of the
		 * Wave-1 crash, memo §1.3).
		 * NOTE (re-verified in Wave 2): these glue-time low-memory writes are
		 * WIPED before the 68k world starts — the Wave-1 crash dump shows
		 * [0x2C]=0 despite the rte loop above. The writes that actually survive
		 * are the guest-side stores in the table[0] trampoline (rom_patches.cpp),
		 * which re-assert these three vectors after NK init; seeded here too for
		 * symmetry and for any pre-NK consumer. */
		WriteMacInt32(0x10, (uint32)ROMBase + 0x429c00);  // illegal-instruction stop
		WriteMacInt32(0x28, (uint32)ROMBase + 0x429c10);  // A-line stop
		WriteMacInt32(0x2C, (uint32)ROMBase + 0x429c20);  // F-line stop
		fprintf(stderr, "[NW-TRAMP] W2 68k vector stop stubs: [0x10]=%08x "
		        "[0x28]=%08x [0x2c]=%08x (bra.s * self-loops)\n",
		        (uint32)ROMBase + 0x429c00, (uint32)ROMBase + 0x429c10,
		        (uint32)ROMBase + 0x429c20);
		fprintf(stderr, "[NW-TRAMP] ECB=%08x +0x648(entry-vectors)=%08x +0x5f0(emul_ret)=%08x "
		        "guest[4](68k-reset)=%08x\n",
		        ecb, (uint32)ROMBase + 0x46e8c0,
		        (uint32)ROMBase + 0x366080, reset_68k);

		// ECB pre-population: the nanokernel scheduler context-switches to the
		// DR Emulator by restoring GPRs from ECB and bctr'ing to ECB+0xfc.
		// Without cold-start init, the ECB is garbage → crash. Pre-populate
		// the fields the context-switch reads:
		//   ECB+0xfc        = dispatch target (ongoing entry 0x5036f900)
		//   ECB+0x104+N*8   = saved GPR N (zero most, set r24/r29)
		//   ECB+0x7fc+i*4   = 68k opcode handler table (0x97 entries)
		// The nanokernel's context-switch restore uses r6 = KDP+0x1100
		// (not KDP+0x1000). ECB "base" for the restore is at +0x100 from ecb.
		const uint32 ctx = ecb + 0x100;
		memset(Mac2HostAddr(ecb), 0, 0x2000);
		// M6a Wave 1 (memo §3 row "ECB ctx+0xfc/+0x1ec", §4 mirror option; plan rev 2
		// finding 4): mirror-world values — the old ROMBase+0x36f900/+0x380000 were
		// PRIMARY-world constants in a MIRROR-world boot (region 0x50360000 never
		// compiles; the live kernel/emulator run from the 0x504xxxxx mirror).
		//   ctx+0xfc  := ROMBase+0x46f900  (mirror ongoing entry)
		//   ctx+0x1ec := ROMBase+0x480000  (saved r29 = mirror LA_DispatchTable)
		// Rev-2 NOTE: these are COLD-BOOT seeds only — the NK's interrupt save
		// dynamically overwrites them (stw r10,0xfc(r6) etc., the scheduler's
		// [r6+0xfc]/+0x13c..0x16c save/restore convention, memo §2.4) once the
		// first real round-trip happens; the rung-2 ongoing-entry contract owns
		// their steady-state values.
		WriteMacInt32(ctx + 0xfc, (uint32)ROMBase + 0x46f900);  // dispatch → ongoing entry (mirror)
		WriteMacInt32(ctx + 0x1c4, reset_68k);   // saved r24 = 68k reset PC
		WriteMacInt32(ctx + 0x1ec, (uint32)ROMBase + 0x480000);  // saved r29 = mirror dispatch table

		// Build 0x97-entry 68k opcode handler table at ECB+0x7fc.
		// Each entry = halfword from ROM+0x36dc42 OR'd with page base.
		const uint32 page_base = (uint32)ROMBase + 0x36e000;
		const uint8 *hw_src = ROMBaseHost + 0x36dc42;
		for (int i = 0; i < 0x97; i++) {
			uint16 hw = (hw_src[i*2] << 8) | hw_src[i*2 + 1];
			WriteMacInt32(ecb + 0x7fc + i * 4, hw | page_base);
		}

		WriteMacInt32(XLM_KERNEL_DATA, kdp);
		fprintf(stderr, "[NW-TRAMP] ECB pre-populated: dispatch=%08x r24=%08x r29=%08x "
		        "table[0x97] at ECB+0x7fc, XLM_KERNEL_DATA=%08x\n",
		        (uint32)ROMBase + 0x46f900, reset_68k,
		        (uint32)ROMBase + 0x480000, kdp);

		// PATH B DIAGNOSTIC (NS_NW_SYNTH_ENTRY) — may be removable.
		// Skips the nanokernel and enters DR Emulator directly. Dead end
		// at Mixed-Mode (0xFFC0 F-line needs nanokernel). Kept for
		// diagnostics. ROM patch at 0x310000 is Path-B-only.
		if (MachineEnvFlag("NS_NW_SYNTH_ENTRY")) {
			fprintf(stderr, "[NW-SYNTH] KDP=%08x ECB=%08x 68k-reset=%08x\n",
			        kdp, ecb, reset_68k);
			fprintf(stderr, "[NW-SYNTH] guest[0]=%08x guest[4]=%08x "
			        "(cold-start dispatch at ROM+0x36e964)\n",
			        ReadMacInt32(0), ReadMacInt32(4));
		}

		/* W2-4 DEC reload cadence (the storm root cause): [KDP+0xf2c] is the NK
		 * scheduler's timebase-frequency global (ticks/second). Evidence chain:
		 *   - timeslice re-arm 0x503249ac..c0: deadline = now + {0,[KDP+0xf2c]}
		 *   - duration->ticks helper 0x50323708: positive r8 -> ([0xf2c]/250)*r8/4
		 *     (ms->ticks), negative -> ([0xf2c]/0x3d090)*|r8|/4 (us->ticks; the
		 *     250000 literal is IN the ROM, pinning the units to ticks/sec)
		 *   - RDYQ init 0x503237c4 converts -0x412 (1042us timeslice) through it
		 *     into the run-queue quantum [KDP-0x9d4]
		 * NK cold-init ZEROES the word (0x50326fe8) and the config path that loads
		 * the real value on hardware never runs in the trampoline boot, so every
		 * timeslice deadline computed to now+0 -> mtdec 0 -> instant re-expiry ->
		 * the 250K/s DEC storm (EE-CHAIN-RECON.md D-6/D-7). Stage the frequency
		 * here, before the guest runs: NK init (0x50311368) copies it into the
		 * scheduler-mode table [KDP+0xf88] and RDYQ init derives the quantum.
		 * Verified live: seeding restores delivery->reprogram->quiet cadence and
		 * un-starves the 68k world. Same staging family as main.cpp's KDP+0xf6c
		 * timebase-frequency word. */
		WriteMacInt32(kdp + 0xf28, 0);
		WriteMacInt32(kdp + 0xf2c, (uint32)TimebaseSpeed);
		fprintf(stderr, "[NW-TRAMP] scheduler timebase-frequency staged: [KDP+0xf2c]=%u "
		        "(timeslice quantum source; DEC cadence)\n", (uint32)TimebaseSpeed);

		/* M7 item 1 — Execute68k newworld port (INTERRUPT-INJECTION-RECON.md Q1/Q5
		 * item 1, seed-proven boot 2): execute_68k (this file, gpr(29)/gpr(30) setup)
		 * reads the kernel-data emulator pair [KDP+0x1074] (pointer to 68k opcode
		 * dispatch table) / [KDP+0x1078] (emulator code base). On paravirtual the NK/
		 * emulator init populates them from the boot structure that rom_patches.cpp
		 * patch_nanokernel_boot stages (lp[0xa8>>2]=LA_DispatchTable=ROMBase+0x480000,
		 * lp[0xac>>2]=LA_EmulatorCode=ROMBase+0x460000, rom_patches.cpp:1514-1515); on
		 * the trampoline boot that init never runs and both words are NULL — the first
		 * synchronous Execute68k (boot sequencer's OP_NAME_REGISTRY -> FindLibSymbol ->
		 * Execute68k(proc1=0x50510000)) computed execute(0x558f*8) into zeroed low RAM
		 * and died at the 0x100000 fetch fault (P-M5). Stage the MIRROR-world values
		 * (the live kernel/emulator run from the 0x504xxxxx mirror, M6a Wave 1 — same
		 * reasoning as the ctx+0xfc/+0x1ec staging above):
		 *   [KDP+0x1074] := 0x50480000  (mirror LA_DispatchTable)
		 *   [KDP+0x1078] := 0x50460000  (mirror LA_EmulatorCode; recon residue R-II4:
		 *                   value by symmetry with rom_patches.cpp:1515, pair proven
		 *                   live by the NS_SEED_MEM discriminator boot)
		 * Same staging family as [KDP+0xf28]/[KDP+0xf2c] above. Structurally inert on
		 * paravirtual: inside the MachineProfileIsNewWorld() trampoline block. */
		// NS_M18 S3-impl T4: RETIRE the Execute68k emulator-pair forge under the
		// master gate. Under the NK supervisor the NK reaches the 68k world via its
		// OWN ECB/KDP dispatch (bctr@0x5031a8b8) and populates [KDP+0x1074]/[KDP+0x1078]
		// (opcode-dispatch table / emulator base) LIVE on that path. Forging them here
		// is a substitute for the unbuilt loader/NK init (Stop-rule #1). The paired
		// READ in sheepshaver_cpu::execute_68k (gpr(29)/gpr(30) = ReadMacInt32(KDP+0x1074/
		// 0x1078)) therefore reads the NK's LIVE values under the gate, not these forged
		// mirror constants — so "the forged-value read must not fire under the gate" holds.
		// (Execute68k reachability under the gate is G3.c, owed a boot; see the gated
		// diagnostic in execute_68k.) Gate OFF: the staging runs byte-identically.
		if (!NkSupervisorEnabled()) {
			WriteMacInt32(kdp + 0x1074, (uint32)ROMBase + 0x480000);
			WriteMacInt32(kdp + 0x1078, (uint32)ROMBase + 0x460000);
			fprintf(stderr, "[NW-TRAMP] Execute68k emulator pair staged: [KDP+0x1074]=%08x "
			        "(mirror dispatch table) [KDP+0x1078]=%08x (mirror emulator base)\n",
			        (uint32)ROMBase + 0x480000, (uint32)ROMBase + 0x460000);
		} else {
			fprintf(stderr, "[NK-SUP] T4: Execute68k emulator-pair forge RETIRED — "
			        "[KDP+0x1074]/[KDP+0x1078] left to the NK's live ECB/KDP dispatch "
			        "(bctr@0x5031a8b8)\n");
		}

		/* M7 Task B-2 (interrupt-injection plan, "Coordinator sign-off: the
		 * level-source staging", shape (i)) — the guest-memory half of the
		 * host-source-joins-the-PIC-rail staging.  Init-time PLATFORM
		 * CONSTANTS that Mac OS's native interrupt init (MPIC driver /
		 * Interrupt Manager) writes on a real boot, never per-interrupt event
		 * state (the fake-poke fence stays: every delivery still traverses
		 * PIC-IACK -> vector -> level test -> 68k chain).  Same sanctioned
		 * class as [KDP+0x1074/0x1078] and [KDP+0xf2c] above.
		 *
		 *   [[KDP-0x20]+0xf18] := 0xF3040000 — the NK-held PIC base the EXT
		 *     fallback reads at 0x50325f48 (lwz r22,0xf18(r20), [STATIC]
		 *     rom901.bin md5 d1a267a9); its IACK lwbrx is r22+0x200a0 and EOI
		 *     stwx r22+0x200b0 = the model's CPU0 IACK/EOI registers
		 *     (dev_openpic.h: CPU bank +0x20000, regs 0xA0/0xB0).  Value =
		 *     OPENPIC_CORE99_BASE (MacIO BAR + 0x40000, donor study Q6): the
		 *     guest mapping the real init would create for the MPIC — guest
		 *     addressing is physical here.  Survives NK cold-init (the IRP
		 *     page is the durable side of the Hnfo precedent; [KDP-0x20] is
		 *     live-proven re-read by the fallback).  Recorded in the sub-KDP
		 *     occupancy map (M6A-ONGOING-ENTRY-DESIGN.md).
		 *   [0x3f00+0x3f] := 1 — the lowmem vector->level table byte the
		 *     fallback's lbz r28,0x3f00(r26) reads (0x503260a4) for vector
		 *     0x3F (= OPENPIC_IRQ_HOST, main_unix.cpp/dev_openpic.h — the
		 *     reserved host input, vector=input identity).  Level 1: the host
		 *     tick source stands in for the platform's 60 Hz/VIA-class
		 *     interrupt, which is the 68k LEVEL-1 autovector chain (Q-I3:
		 *     CHRP level-1 @0xec50 -> via_int -> OP_IRQ -> Ticks); must be
		 *     >0 (post skips on 0 — the Task-B break link) and !=7 (the
		 *     deferred-slot leg 0x503260a8).  Lowmem may be wiped before the
		 *     68k world starts (the W2 68k-vector evidence) — SetInterruptFlag
		 *     re-asserts this byte once at the first edge and logs which copy
		 *     survived.
		 * Gating (binding constraint 3, stated): structurally tied to the PIC
		 * being registered — same env pair as the main_unix staging
		 * (NS_NW_HOST_IRQ + NS_NW_PIC, both re-parsed here with identical
		 * semantics), inside the MachineProfileIsNewWorld() trampoline block:
		 * gated-off and paravirtual boots are byte-identical. */
		{
			/* M7 Task C flip: NS_NW_HOST_IRQ is newworld-default-ON
			 * (explicit-"0" opt-out) — polarity must match main_unix's
			 * bring-up parse exactly. NS_NW_PIC stays default OFF (its
			 * flip is HELD per W2-3 stop-rule 3), so this staging remains
			 * test-cluster-only until the PIC flip lands. */
			const char *pic_env  = getenv("NS_NW_PIC");
			const bool hirq_on = MachineFrontierGate("NS_NW_HOST_IRQ");
			const bool pic_on  = pic_env  && pic_env[0]  && pic_env[0]  != '0';
			if (hirq_on && pic_on) {
				WriteMacInt32(irp_base + 0xf18, 0xF3040000);  // OPENPIC_CORE99_BASE
				// S62: vector must be OPENPIC_HOST_VECTOR=1, not input=0x3f.
				// NK EXT fallback (0x503260c4: stb r26,0x912(r24)) stores the raw
				// IACK byte as 68k interrupt identity; frame builder shifts it into
				// PC[31:24].  With 0x3f → PC=0x3f0047b0 (DR crash); with 1 →
				// 68k level-1 autovector (CHRP level-1@0xec50→OP_IRQ→Ticks).
				/* #1621 S1a: the reader is the NK's real-mode EXT fallback, so the
				 * byte is physical; under the alias WriteMacInt8 would put it on the
				 * logical cell (physical 0x7f01). */
				if (ns_s1_low_armed)
					vm_phys_write_memory_1(0x3f00 + OPENPIC_HOST_VECTOR, 1);
				else
					WriteMacInt8(0x3f00 + OPENPIC_HOST_VECTOR, 1);
				// EOI gate: NK EXT fallback (0x50326050) does `lhz r27,0xf88(r20)`
				// then `cmplw r26, r27` — EOI written only when IACK vector == r27.
				// IACK now returns OPENPIC_HOST_VECTOR=1 (S62). Stage 1 so the EOI
				// fires, which unblocks the NK interrupt dispatch cycle. (S3/S62)
				WriteMacInt16(irp_base + 0xf88, OPENPIC_HOST_VECTOR);
				fprintf(stderr, "[NW-TRAMP] PIC-rail level source staged: "
				        "[[KDP-0x20]+0xf18]=%08x=0xF3040000 (NK-held PIC base) "
				        "[0x3f01]=1 (vector 1 -> 68k level 1, S62) "
				        "[[KDP-0x20]+0xf88]=1 (EOI gate: HOST vector S62)\n",
				        irp_base + 0xf18);
			}
		}

		/* NS_SEED_MEM (immediate form): apply the no-PC seeds now — the natural
		 * "post-init" point, after the nanokernel trampoline has populated the KDP /
		 * ECB. The PC-triggered form fires later at its target block entry. */
		ns_seed_mem_apply_immediate();

		/* M3a Task 3 + NK-syscall-surface Task A: finalize the exception entry
		 * table for newworld.
		 * Defaults: interrupt_entry = 0x50412b1c (probe-verified, M3A-ENTRY-TABLE.md);
		 *           syscall_entry   = 0x50314ac0 — newworld DEFAULT since Task C
		 *           (acceptance battery green pre/post-flip); opt-out with
		 *           NS_NW_SC_SURFACE=0 (polarity mirrors NS_NW_MM_SWITCH) restores
		 *           the abort-with-capture baseline (syscall_entry = 0).
		 * Precedence (plan rev 2 P-M1): NS_EXC_ENTRY > NS_NW_SC_SURFACE default > 0.
		 *
		 * The override x gate 2x2 (P-M1, pinned; gate now default-ON, =0 opts out):
		 *   gate=0,  no override       -> {0x50412b1c, 0}            (FATAL sc baseline)
		 *   default, no override       -> {0x50412b1c, 0x50314ac0}   (surface armed)
		 *   gate=0,  NS_EXC_ENTRY=I,S  -> {I, S}   override active REGARDLESS of gate —
		 *                                 the designed PROBE-S3 no-rebuild channel
		 *   default, NS_EXC_ENTRY=I    -> {I, 0x50314ac0}  no-comma form PRESERVES the
		 *                                 default syscall entry (see trap fix below) */
		{
			/* Task C flip: default ON; explicit "0" opts out (NS_NW_MM_SWITCH
			 * polarity — NOT MachineEnvFlag, which would read unset as off). */
			const bool sc_surface = MachineFrontierGate("NS_NW_SC_SURFACE");
			if (sc_surface) {
				g_exc_entry_table.syscall_entry = NW_SYSCALL_ENTRY_DEFAULT;
				fprintf(stderr, "[NW-SC] syscall surface armed (newworld default; "
				        "opt-out NS_NW_SC_SURFACE=0): "
				        "entry=0x%08x (primary copy, NK-published [KDP+0x390]); "
				        "shim=SPRG1:=caller r1, SPRG2:=caller LR\n",
				        g_exc_entry_table.syscall_entry);
			} else {
				fprintf(stderr, "[NW-SC] syscall surface OFF (NS_NW_SC_SURFACE=0 "
				        "opt-out): syscall_entry=0 — abort-with-capture baseline\n");
			}
			/* W2-4 step 0: NS_NW_DEC_PUBLISHED (newworld DEFAULT since the M7
			 * Task C cluster flip — the flip W2-4 reserved as its final
			 * acceptance; opt-out =0) re-points the DEC delivery target from
			 * the save-and-switch body 0x50412b1c (KDP shim) to the
			 * NK-published handler 0x50313200, [KDP+0x384] [PROBE✓] — primary
			 * copy, the publication precedent. Applied BEFORE the NS_EXC_ENTRY
			 * parse so the override precedence is unchanged (override > gate
			 * default > legacy default). The matching shim-shape switch lives
			 * in the delivery hook (the gate selects shim shape; the override
			 * selects entry value only — see exc_dec_published_enabled()).
			 * Live-inert at today's frontier: delivered_dec=0 on the boot path
			 * (no EE riser yet — W2L-3); the harness lane (run-exc.sh H8) is
			 * the end-to-end observable until W2-4 step 1 arms the riser. */
			if (exc_dec_published_enabled()) {
				g_exc_entry_table.interrupt_entry = NW_INTERRUPT_PUBLISHED_DEFAULT;
				fprintf(stderr, "[NW-DEC] published DEC route armed "
				        "(NS_NW_DEC_PUBLISHED=1): interrupt_entry=0x%08x "
				        "(primary copy, NK-published [KDP+0x384]); "
				        "shim=SPRG1:=caller r1, SPRG2:=caller LR (KDP shim "
				        "retired on this route)\n",
				        g_exc_entry_table.interrupt_entry);
			}
			/* TRAP FIX (plan rev 2 P-M1): the no-comma NS_EXC_ENTRY=0xINT form
			 * previously ZEROED syscall_entry — a post-flip trap (overriding the
			 * interrupt entry would have silently re-broken the resolved syscall
			 * surface). It now PRESERVES the syscall entry (gate default or 0);
			 * only an explicit ",0xSC" field overrides it.
			 * W2-1 (rev 2 F1): the parse itself moved to the shared helper
			 * exc_entry_table_apply_env_override() so the NS_TEST harness path
			 * (which never reaches this block) applies the same override. */
			if (!exc_entry_table_apply_env_override()) {
				fprintf(stderr, "[EXC] entry table: interrupt=0x%08x syscall=0x%08x\n",
				        g_exc_entry_table.interrupt_entry,
				        g_exc_entry_table.syscall_entry);
			}
			/* P-M1: NS_EXC_SC=legacy only acts on the UNRESOLVED-entry path
			 * (execute_syscall). With the entry resolved it is inert — say so
			 * loudly once instead of silently ignoring the knob. */
			const char *sc_legacy = getenv("NS_EXC_SC");
			if (sc_legacy && sc_legacy[0] == 'l' && g_exc_entry_table.syscall_entry != 0)
				fprintf(stderr, "[EXC] WARNING: NS_EXC_SC=legacy is INERT — syscall entry "
				        "resolved (0x%08x); legacy no-op applies only to the unresolved path "
				        "(reproduce the legacy datum with NS_NW_SC_SURFACE=0 NS_EXC_SC=legacy)\n",
				        g_exc_entry_table.syscall_entry);

			/* FE1F-service-surface Task A (plan rev 3): the program-interrupt
			 * (0x700) delivery surface — NEWWORLD DEFAULT since Task C
			 * (acceptance battery green pre/post-flip); explicit-"0"-only
			 * opt-out NS_NW_FE1F_SURFACE=0 (the NS_NW_SC_SURFACE polarity
			 * precedent — NOT MachineEnvFlag, which would read unset as off).
			 * Opted out, the Task-T/U parked stops stay and the 0x5000f248
			 * park baseline is byte-identical (Task C gate (e)).
			 *
			 * Env-flag matrix (rev 2 P-m5, behavior pinned): this surface is
			 * MEANINGLESS with NS_NW_MM_SWITCH=0 or NS_NW_SC_SURFACE=0 — the
			 * boot never reaches the FE1F callout without the MixedMode switch
			 * + the sc surface (the e3e0 routine sits 5 sc deliveries past the
			 * MixedMode round trip). Combined-opt-out decision: the surface
			 * still ARMS (harmless — the twi sites are unreachable on such a
			 * boot) but logs the misconfig loudly; a pre-FE1F A/B wants the
			 * upstream knob, not this one. The same gate also controls the
			 * PatchROM-time placeholder restore (rom_patches.cpp). */
			{
				const bool fe1f_surface = MachineFrontierGate("NS_NW_FE1F_SURFACE");
				if (fe1f_surface) {
					g_exc_entry_table.program_entry = NW_PROGRAM_ENTRY_DEFAULT;
					fprintf(stderr, "[NW-FE1F] FE1F surface armed (newworld default; "
					        "opt-out NS_NW_FE1F_SURFACE=0): program_entry=0x%08x "
					        "(primary copy, NK-published [KDP+0x37c]); twi/tw "
					        "trap-taken -> 0x700; "
					        "shim=SPRG1:=caller r1, SPRG2:=caller LR\n",
					        g_exc_entry_table.program_entry);
					const bool mm_on = MachineFrontierGate("NS_NW_MM_SWITCH");
					const bool sc_on = (g_exc_entry_table.syscall_entry != 0);
					if (!mm_on || !sc_on)
						fprintf(stderr, "[NW-FE1F] MISCONFIG: FE1F surface armed with "
						        "%s%s%s OFF — the boot cannot reach the FE1F callout; "
						        "surface stays armed but inert (P-m5)\n",
						        !mm_on ? "NS_NW_MM_SWITCH" : "",
						        (!mm_on && !sc_on) ? " and " : "",
						        !sc_on ? "the sc surface" : "");
				} else {
					fprintf(stderr, "[NW-FE1F] FE1F surface OFF (NS_NW_FE1F_SURFACE=0 "
					        "opt-out): program_entry=0 — twi unresolved (FATAL on "
					        "trap-taken), parked-stop slot baseline\n");
				}
			}

			/* NS_M18 S3 T3 (Operation NewSheep): RETIRE the synthetic supervisor
			 * under the master gate. We are already inside MachineProfileIsNewWorld();
			 * NkSupervisorEnabled() additionally AND-s the env flag (default OFF), so
			 * gated-OFF newworld and paravirtual are byte-identical (this block is
			 * never entered). */
			if (NkSupervisorEnabled()) {
				/* Null the synthetic DEC + EXT vectors of g_exc_entry_table. The NK
				 * installs its own vectors; the legacy delivery hook
				 * (SheepExcDeliverPending) is bypassed at the spcflag poll (T3,
				 * ppc-cpu.cpp), and T2's EXT-injection resolves the live NK EXT
				 * vector from KDP+0x374 — NOT this table. The syscall_entry /
				 * program_entry fields are LEFT INTACT for T4 (the sc/program forge
				 * retirement owns them; they are still live under the gate at T3).
				 *
				 * NS_M18 S3-impl T4: NULL syscall_entry + program_entry too. Under the
				 * gate execute_syscall / execute_illegal's twi-arm no longer consult
				 * g_exc_entry_table — they resolve the NK's REAL sc/program vectors LIVE
				 * from the KDP table (SC=KDP+0x390 / PROGRAM=KDP+0x37c) via
				 * SheepExcSyscallVectorNk / SheepExcProgramVectorNk and ExcEnter
				 * re-pointed at the NK vector (the T2 EXT precedent). So the forged
				 * constants here are retired: the NK SC vector 0x50314ac0 owns sc and
				 * the SS sc-as-illegal fallback is gone (Stop-rule #5 closure). */
				g_exc_entry_table.interrupt_entry = 0;
				g_exc_entry_table.external_entry  = 0;
				g_exc_entry_table.syscall_entry   = 0;
				g_exc_entry_table.program_entry   = 0;
				/* YIELD the SS scheduler. The NK's DEC loop 0x50313200 is the live
				 * rescheduler, so: (1) suppress the host on_dec_write arming in
				 * VirtClockWriteDEC — the guest's DEC writes STILL update the virtual
				 * clock (the NK reads it via mfspr), only the synthetic host-side
				 * arming is retired; (2) make the host EventScheduler pump quiescent
				 * (run_due_events returns the idle slice). Pure machine/ modules stay
				 * gate-symbol-free; the gate flips these via setters here. */
				/* NS_M18 S3 (DEC-scoped delivery, reviewer MSG-40): KEEP the pump
				 * yielded for normal timers (EventSchedulerYield), but RE-ENABLE
				 * on_dec_write so the NK's mtspr-DEC schedules the host one-shot
				 * (fire_while_yielded) that fires the DEC expiry at the zero-crossing
				 * → delivered to the current SPRG3-selected DEC vector (+0x24 at
				 * delivery). This is the async path that beats the NK's re-arm; the
				 * lazy-on-read path is defeated. Opt-out NS_M18_DEC_DELIVER_OFF=1
				 * restores the full suppression (A/B).
				 *
				 * DESIGN DECISION — DEC-scoped (un-suppress on_dec_write + keep the
				 * pump yielded so run_due_events fires ONLY fire_while_yielded timers)
				 * vs the simpler "pump-wide un-yield" (EventSchedulerYield(false), fire
				 * everything): the focused red-team verdict was that under this gate the
				 * EventScheduler queue was DEC-only when this decision landed (VIA
				 * T1/T2 inert with NS_NW_PIC default-OFF), so pump-wide and DEC-scoped
				 * were operationally equivalent. Device interrupts are now online:
				 * the Cuda SR transport explicitly marks its real per-byte completion
				 * timers `fire_while_yielded`, while unrelated host timers remain
				 * quiescent. This is the narrow extension anticipated here — the NK
				 * owns the device completion, not a revival of the synthetic scheduler. */
				const bool dec_deliver = !MachineEnvFlag("NS_M18_DEC_DELIVER_OFF");
				VirtClockSuppressHostDEC(!dec_deliver);   // dec_deliver => on_dec_write active
				EventSchedulerYield(true);                // pump stays DEC-scoped (fire_while_yielded only)
				fprintf(stderr, "[NK-SUP] T3+T4: synthetic supervisor retired — "
				        "g_exc_entry_table DEC/EXT/SC/PROGRAM vectors nulled (T4 adds "
				        "SC/PROGRAM; sc/program now resolve LIVE from KDP+0x390/0x37c), "
				        "event scheduler yielded; DEC delivery %s (DEC-scoped async, "
				        "current-SPRG3 vector +0x24)\n",
				        dec_deliver ? "RE-ENABLED" : "suppressed (NS_M18_DEC_DELIVER_OFF)");
			}
		}

		/* NS_M18 S2b T3 (Operation NewSheep) — the CHRP launch seam.
		 * Sited at the BOTTOM of the newworld init block so it overrides the
		 * register state the forge above staged (gpr3/4/5, SPRG0, MSR, ...). Armed
		 * ONLY when the T1 loader actually placed the real MacOS.elf
		 * (TrampolineLoaderRan() — true iff TrampolineLoaderGateEnabled() held AND
		 * the load succeeded). Default-OFF: TrampolineLoaderRan()==false, this whole
		 * block is skipped, the forge path is byte-identical.
		 *
		 * What T3 wires (the launch-seam half of G2b.a, structurally):
		 *   - r5 = the T2 marshalling shim's guest entry (TRAMP_SHIM_ENTRY); the
		 *          ns_ofci_shim_opcode() EXEC_NATIVE intercept word is written there.
		 *   - r2 = 0x1001e8 (TRAMP_LAUNCH_R2, pinned TOC/SDA base).
		 *   - r3/r4 = documented provisional 0 (carried S2a residue), env-overridable
		 *          via NS_M18_R3/NS_M18_R4 (T-5) so first-boot bringup can sweep the
		 *          ABI without a recompile. NEVER a hidden ABI — logged in [S2B-LAUNCH]
		 *          and confirmed at the first post-S1 gated boot (Stop-rule #8).
		 *   - the boot PC is re-pointed to the Trampoline ELF entry 0x20f078 via
		 *          g_s2b_launch_armed (consumed in emul_ppc()), INSTEAD of the forge's
		 *          ROMBase+0x310000 NanoKernelEntry.
		 *
		 * NOT T3: the forge body is NOT deleted/disabled here (that is T5's
		 * loader-gating of PatchROM_NW_trampoline + the glue forge staging). T3 only
		 * RE-POINTS; when the gate flips ON post-S1 the launch takes over, when OFF
		 * the forge runs unchanged. The gated-ON live observable (PIC stub
		 * self-relocates, first OF-CI call resolves) is DEFERRED-TO-post-S1-boot as a
		 * LIMIT (needs T4's wired backend + S1's live /mmu) — not a checkable T3 gate. */
        if (!ns_ram_handoff_admitted(TrampolineLoaderRan(), true, true)) return;
        if(ns_nvram::native_wire_enabled() && (!TrampolineLoaderRan() || !TrampolineLoaderActiveRomIsExactV0228())) {
            NSSetFatalExitCode(70);RequestHostForceQuit();return;
        }
		if (TrampolineLoaderRan()) {
			/* r3/r4 documented provisional (default 0), env-overridable (T-5). */
			uint32 r3_prov = 0, r4_prov = 0;
			const uint32 tramp_entry = TrampolineLoaderEntry();
			const uint32 tramp_r2 = TrampolineLoaderLaunchR2();
			const uint32 tramp_shim = TrampolineLoaderShimEntry();
			if (const char *e3 = getenv("NS_M18_R3")) r3_prov = (uint32)strtoul(e3, NULL, 0);
			if (const char *e4 = getenv("NS_M18_R4")) r4_prov = (uint32)strtoul(e4, NULL, 0);

			/* Write the EXEC_NATIVE intercept opcode at the shim's reserved guest
			 * entry (= r5). Big-endian via WriteMacInt32; ns_ofci_shim_opcode()
			 * returns the natural-order opcode value. The shim stays host-side INERT
			 * until T4 binds the ctx + callback (ns_ofci_shim_invoke returns -1). */
			newsheep::placement::VmShimPlacement::store(tramp_shim, ns_ofci_shim_opcode());

			/* CHRP entry registers (override the forge's gpr setup above). */
			ppc_cpu->gpr(2) = tramp_r2;
			ppc_cpu->gpr(3) = r3_prov;
			ppc_cpu->gpr(4) = r4_prov;
			ppc_cpu->gpr(5) = tramp_shim;

			/* #2927: enter the Trampoline with the MSR QEMU/OpenBIOS enters this client
			 * with, not the cold init_registers() value.  0xf072 is upstream SheepShaver's
			 * user-mode constant (2003 kpx_cpu mfmsr hardcode; that model never ran
			 * supervisor code); with PR=1 every privileged instruction of the firmware-
			 * client phase ran in problem state (4.9M on one 9.2.2 boot, #2927).
			 * 0x00002030 is the oracle's value at this PC on v02.27
			 * (qemu-chrp-entry-901.json) and on v02.28 (lead-20261112-qemu-oracle r2:
			 * pc=0020f078 msr=00002030), and the value
			 * s2b_publish_trampoline_launch_translation() below already uses.  It is an
			 * emulator's choice, not a citation of the Open Firmware PowerPC binding.
			 * From 0xf072 to 0x2030: EE, PR, ME, IP and RI go 1 -> 0; FP, IR, DR stay 1.
			 * No emulator code reads ME or RI.  IP is read only on vector/FP-unavailable
			 * delivery (exc_core.h ExcVectorUnavailablePC, vec_unavailable_nk.h prepare),
			 * which no boot reached before the hand-off.
			 *
			 * Why it is a pure correction, and the limit: in the Trampoline images checked
			 * (capstone), MSR is read only to save/restore it around the two clock
			 * calibrations (mfmsr 0x0020fea0 and 0x0020ff2c, EE cleared inside), SR/SDR1/
			 * TLB are never written, the BAT writes all store 0 (0x0020f0b8), and the
			 * hand-off is `li r0,0x3000; mtsrr1 r0; rfi` (0x0020f0ac..b4), a literal, so
			 * the entry value cannot outlive it.  Checked: v02.28 (9.2.2 universal ROM,
			 * also measured by a boot pair) and v02.27 (9.0.1 ROM), whose ELF is byte-
			 * identical to v02.24's (8.4 ROM, the 9.2.1 medium's).  NOT checked: v02.13
			 * and v02.21, which keep the cold 0xf072 (same reason the #1078 block below
			 * refuses unverified identities).  Paravirtual/OldWorld never reach this seam.
			 * NS_CHRP_CLIENT_MSR=0 restores the cold value everywhere (A/B, rollback). */
			{
				static const uint32 kChrpClientEntryMsr = 0x00002030u;
				const char *e = getenv("NS_CHRP_CLIENT_MSR");
				const bool legacy = e && e[0] == '0' && e[1] == '\0';
				const char *identity =
					TrampolineLoaderActiveRomIsExactV0228() ? "v02.28" :
					TrampolineLoaderActiveRomIsExactV0227() ? "v02.27" :
					TrampolineLoaderActiveRomIsExactV0224() ? "v02.24" : NULL;
				const bool armed = !legacy && identity != NULL;
				if (armed)
					ppc_cpu->set_msr_architectural(kChrpClientEntryMsr);
				fprintf(stderr, "[CHRP-CLIENT-MSR] %s msr=%08x at Trampoline entry identity=%s (%s)\n",
				        armed ? "armed" : "cold", (uint32)ppc_cpu->msr_reg(),
				        identity ? identity : "unverified",
				        legacy ? "NS_CHRP_CLIENT_MSR=0: cold init_registers value"
				        : armed ? "default; QEMU/OpenBIOS entry value; NS_CHRP_CLIENT_MSR=0 restores 0xf072"
				                : "Trampoline image not checked for MSR use: cold 0xf072 kept");
			}

			/* #1078: publish a self-authored real-mode-identity BAT (+ MSR IR=DR=1/
			 * PR=0) for the placed Trampoline ranges, gated behind the SAME canonical
			 * instruction-fetch switch (NS_GUEST_INSTRUCTION_MMU=1) that decides
			 * whether guest_isi_live_execute() even attempts canonical translation at
			 * all. Gate-off boots never call this — cold all-zero BAT/SR/SDR1 and
			 * MSR=0xf072 from init_registers() remain completely untouched, so the
			 * issue's own acceptance criteria ("gate-off remains byte/trajectory
			 * compatible") holds by construction, not by a separate check here.
			 *
			 * #1078 fix (architecture-review finding #5, scope): TrampolineLoaderRan()
			 * admits FIVE exact ROM/Trampoline identities (v02.13/21/24/27/28 -
			 * tramp_rom_identities() in trampoline_loader.cpp), but the "no guest code
			 * can observe BAT-vs-hash/PTE" precondition (Task-0 doc §7) was verified by
			 * a whole-image capstone census of only ONE of them: the exact v02.27/9.0.1
			 * MacOS.elf asset. The other four families are different binaries (different
			 * sizes/entries per trampoline_loader.h - e.g. TRAMP_ENTRY_V0221 vs
			 * TRAMP_ENTRY) that have never been disassembled for this property, so
			 * publishing a BAT for them would be exactly the "unverified identity"
			 * forge this project's Truth Protocol forbids. TrampolineLoaderActiveRomIs
			 * ExactV0227() is the SAME exact-identity pinning primitive #1170's fault-
			 * chain work and RomCompatIsV0224() already use (private-row pointer
			 * equality off the full decoded-SHA-256/container-MD5 lookup, never a family
			 * string) - reused here rather than widening scope on an unverified guess.
			 * Every other admitted identity falls back to the pre-#1078 cold path
			 * (untouched BAT/SR/SDR1, MSR=0xf072): safe, and byte/trajectory-identical
			 * to this fix's own gate-off behavior. */
			if (newsheep::nkdr::internal::guest_isi_live_route_requested()) {
				if (TrampolineLoaderActiveRomIsExactV0227()) {
					s2b_publish_trampoline_launch_translation(ppc_cpu);
				} else {
					fprintf(stderr, "[S2B-LAUNCH-BAT] NS_GUEST_INSTRUCTION_MMU=1 requested "
					        "but the active ROM/Trampoline identity is not the exact "
					        "v02.27/9.0.1 asset whose pre-rfi control flow was verified "
					        "free of SR/BAT/SDR1 reads (docs/newworld-boot/I1078-CHRP-"
					        "LAUNCH-TRANSLATION-ORACLE-CAPTURE.md §7) - REFUSING to publish "
					        "an unverified-identity BAT for this other admitted family; "
					        "canonical fetch falls back to the cold, all-zero BAT/SR/SDR1 "
					        "state (safe, matches pre-#1078 behavior)\n");
				}
			}

			/* Re-point the boot PC: emul_ppc() will enter at the Trampoline ELF entry
			 * instead of the forge's ROMBase+0x310000. */
			g_s2b_launch_armed = true;
			g_s2b_launch_entry = tramp_entry;

			fprintf(stderr, "[S2B-LAUNCH] CHRP entry: pc=0x%08x r2=0x%08x r3=0x%08x "
			        "r4=0x%08x r5=0x%08x (shim opcode=0x%08x) — forge path BYPASSED "
			        "(r3/r4 provisional%s%s, confirm at first post-S1 gated boot)\n",
			        tramp_entry, tramp_r2, r3_prov, r4_prov, tramp_shim,
			        ns_ofci_shim_opcode(),
			        getenv("NS_M18_R3") ? " [NS_M18_R3 override]" : "",
			        getenv("NS_M18_R4") ? " [NS_M18_R4 override]" : "");

			/* NS_M18 S2b T4 — wire of_ci_callback behind the gate. The T3 seam
			 * above wrote the EXEC_NATIVE intercept opcode at TRAMP_SHIM_ENTRY (= r5)
			 * and the shim stays INERT until bound here. Create the Core99 DT context
			 * ONCE, install the pinned call-method backends (/mmu recording stub —
			 * NON-ACCEPTANCE, owed to S1; disk S4 stub; display no-op; RTAS stub),
			 * install the [S2B-SHIM-COLLIDE] STOP hook, and bind the live context +
			 * of_ci_callback into the shim. DT queries + interpret literals resolve in
			 * of_ci_callback directly. After this, a guest bctrl through r5 marshals a
			 * real CHRP call into the dispatcher. */
			/* A restart constructs a fresh firmware session.  Unbind before
			 * destroying the prior context so the native shim can never retain a
			 * dangling callback context between CPU generations. */
			if (g_s2b_ofci_ctx) {
                // Native-wire owns context lifetime: if native_wire_reset_for_restart()
                // already tore it down during ns_newworld_reset_machine(), clear our
                // non-owning pointer; otherwise refuse an un-reset re-entry (exit 70).
                if (ns_nvram::native_wire_enabled()) {
                    if (!ns_nvram::native_wire_context_active()) {
                        g_s2b_ofci_ctx = NULL;
                    } else {
                        NSSetFatalExitCode(70);RequestHostForceQuit();return;
                    }
                } else {
                    ns_ofci_shim_bind(NULL, NULL);
                    of_ci_destroy(g_s2b_ofci_ctx);
                    g_s2b_ofci_ctx = NULL;
                }
			}
            g_s2b_ofci_ctx = ns_nvram::native_wire_create(TrampolineLoaderActiveRomIsExactV0228(),
                TrampOfciFlatRam{RAMBaseHost,RAMBase,RAMSize});
            if(!g_s2b_ofci_ctx) {NSSetFatalExitCode(70);RequestHostForceQuit();return;}
            if (ns_nvram::native_wire_enabled()) {
                of_ata_bus_topology ata_topo;
                NSQueryNewWorldAtaBusTopology(&ata_topo);
                // Process lifetime distinguishes a cold launch from the guest's
                // in-place Restart, whose newly selected target must be honored.
                static bool firmware_entered = false;
                of_ci_apply_nvram_boot_device(g_s2b_ofci_ctx, &ata_topo, firmware_entered);
                firmware_entered = true;
            }
			ofci_claim_epoch_configure(ns_ofci_claim_read_byte, NULL);
			ofci_claim_epoch_reset();
			ns_nk_integrity_configure(ns_ofci_claim_read_byte, NULL,
			    ns_nk_integrity_rom_read_byte, NULL,
			    TrampolineLoaderActiveRomIsExactV0227());
			ns_nk_integrity_reset();
			ns_ofci_ata_epoch_reset();
			of_ci_set_shim_entry(g_s2b_ofci_ctx, tramp_shim);
			/* NS_M18 OF-CI early-environment fidelity: publish the real guest
			 * RAMSize into /memory reg, and arm the `claim` bump-allocator with a
			 * guest-physical arena above the loaded MacOS.elf image (which tops out
			 * ~0x211000) and below RAMSize. This stops the Trampoline consuming
			 * claim()=0 / size=0 and relocating into the zero gap. */
			of_ci_set_memory_size(g_s2b_ofci_ctx, RAMSize);
			of_ci_set_guest_ram_bounds(g_s2b_ofci_ctx, RAMBaseHost, RAMSize);
			of_ci_set_claim_arena(g_s2b_ofci_ctx, 0x01000000u, RAMSize);
			fprintf(stderr, "[S2B-OFCI] env fidelity: /memory reg size=0x%x, "
			        "claim arena [0x01000000,0x%x)\n", RAMSize, RAMSize);

			/* OF-diff harness (PR #211, issue #194): NS_OFCI_DT_DUMP dumps our live
			 * Core99 device tree (every node-path + prop + BE value-hex) as [OFCI-DT]
			 * lines so tools/of-diff.py can score FAITHFULNESS of served values against
			 * the QEMU/OpenBIOS reference corpus + IEEE-1275/Apple bindings. Dumped here
			 * (after memory-size + claim-arena are set, before parcels/guest queries) so
			 * the snapshot reflects the tree the ROM will actually query. Default-OFF,
			 * NewWorld-trampoline path only, read-only/non-perturbing.
			 * Spec: docs/archive/2026-07/planning/newsheep/2026-07-09-of-diff-harness-spec.md. */
			if (const char *dtd = getenv("NS_OFCI_DT_DUMP"))
				if (*dtd && strcmp(dtd, "0") != 0)
					of_ci_dump_devicetree(g_s2b_ofci_ctx, stderr);

			/* BootX pre-stage (Operation NewSheep): stage the compressed Mac OS ROM
			 * image into guest RAM and publish the exact /rom/macos toolbox property
			 * Trampoline's BootScript can read ConfigInfo (at image+0x30D000) and
			 * derive the real NanoKernelEntry (= rom_virt+0x310000). Without this the
			 * BootScript reads a garbage NanoKernelEntry and iNK stays 0. */
			if (TrampolineStageParcels() == 0) {
                parcels_staged = true;
				const bool lzss_property = TrampolineToolboxUsesLzssProperty();
				const bool property_ok = of_ci_set_toolbox_payload(
					g_s2b_ofci_ctx, lzss_property,
					TrampolineRomVirt(), TrampolineParcelSize());
                toolbox_published = property_ok;
                if (!ns_ram_handoff_admitted(true, true, property_ok)) return;
				/* NanoKernelEntry = the CONTINUATION the launch stub jumps to =
				 * rom_virt + ConfigInfo(0x30D000) + KernelCodeOffset(0x3000) =
				 * rom_virt + 0x310000. Watchpoint-proven (2026-06-15): the Trampoline
				 * writes exactly this into its boot_args[+0x18]; the launch STUB itself
				 * sits one anchor earlier at rom_virt + KernelCodeBase(0x300000) +
				 * KernelCodeOffset = rom_virt + 0x303000. [S2B-PARCEL] logs both. */
				fprintf(stderr, "[S2B-OFCI] /rom/macos %s=(0x%08x,0x%08x) %s; "
				        "NK body(continuation)=0x%08x (launch-stub=0x%08x)\n",
				        lzss_property ? "AAPL,toolbox-image,lzss" : "AAPL,toolbox-parcels",
				        TrampolineRomVirt(), TrampolineParcelSize(),
				        property_ok ? "published" : "FAILED TO PUBLISH",
				        TrampolineRomVirt() + 0x310000u, TrampolineRomVirt() + 0x303000u);
			} else {
				if (!ns_ram_handoff_admitted(true, false, false)) return;
                fprintf(stderr, "[S2B-OFCI] WARNING: parcel staging failed - the Trampoline "
				        "will read a garbage NanoKernelEntry (iNK will stay 0)\n");
			}
			int n_backends = tramp_ofci_install_backends(g_s2b_ofci_ctx);
			tramp_ofci_set_shim_entry(tramp_shim);
			tramp_ofci_set_stop_fn(s2b_shim_collide_abort);
			/* #101 disk-lane HLE-serve spike (issue #183): register the guest writer
			 * so the OF-CI disk read-blocks backend can move real host-medium bytes
			 * into the guest buffer. Behaviorally inert unless NS_M18_DISK_SERVE=1 AND
			 * a disk read-blocks is actually issued (measured: it is not - the park is
			 * upstream). Registering the fn ptr changes nothing gate-OFF. */
			tramp_ofci_set_guest_writer(s2b_guest_write);
			/* NS_M18 S1-bringup: hand the /mmu MINIMALLY-REAL backend the guest
			 * RAM/ROM apertures so translate/map honor V=P identity (phys==virt)
			 * for the Trampoline's pre-NK-install addresses. NON-ACCEPTANCE: V=P
			 * is a bringup approximation, not S1's live (SR/BAT/SDR1) MMU. */
			tramp_ofci_set_mmu_extent(RAMBase, RAMSize, ROMBase, ROM_AREA_SIZE);
			fprintf(stderr, "[S2B-OFCI] /mmu MINIMALLY-REAL V=P extents: "
			        "RAM[0x%08x,+0x%08x) ROM[0x%08x,+0x%08x) (NON-ACCEPTANCE bringup)\n",
			        RAMBase, RAMSize, ROMBase, (uint32_t)ROM_AREA_SIZE);
            if(!ns_nvram::native_wire_bind(g_s2b_ofci_ctx)) {
                NSSetFatalExitCode(70);RequestHostForceQuit();return;
            }
			fprintf(stderr, "[S2B-OFCI] wired of_ci_callback: Core99 DT context + %d "
			        "call-method backends installed (/mmu=RECORDING STUB, NON-ACCEPTANCE "
			        "— real /mmu owed to S1; disk=S4 stub; display=no-op; rtas=stub); "
			        "shim bound at r5=0x%08x\n", n_backends, tramp_shim);
		}
	}
    if (!ns_ram_handoff_admitted(TrampolineLoaderRan(), parcels_staged, toolbox_published)) return;
	WriteMacInt32(XLM_RUN_MODE, MODE_68K);

#if ENABLE_MON
	// Install "regs" command in cxmon
	mon_add_command("regs", dump_registers, "regs                     Dump PowerPC registers\n");
	mon_add_command("log", dump_log, "log                      Dump PowerPC emulation log\n");
#endif

#if EMUL_TIME_STATS
	emul_start_time = clock();
#endif
}

/*
 *  Deinitialize emulation
 */

void exit_emul_ppc(void)
{
	if (wp4_dec_frame::active.load()) wp4_dec_frame::core().stop("cpu-exit");
	NS_ASSERT_CPU_THREAD();   /* #2985 residue (3): debug builds only */
#if EMUL_TIME_STATS
	clock_t emul_end_time = clock();

	printf("### Statistics for SheepShaver emulation parts\n");
	const clock_t emul_time = emul_end_time - emul_start_time;
	printf("Total emulation time : %.1f sec\n", double(emul_time) / double(CLOCKS_PER_SEC));
	printf("Total interrupt count: %d (%2.1f Hz)\n", interrupt_count,
		   (double(interrupt_count) * CLOCKS_PER_SEC) / double(emul_time));
	printf("Total ppc interrupt count: %d (%2.1f %%)\n", ppc_interrupt_count,
		   (double(ppc_interrupt_count) * 100.0) / double(interrupt_count));

#define PRINT_STATS(LABEL, VAR_PREFIX) do {								\
		printf("Total " LABEL " count : %d\n", VAR_PREFIX##_count);		\
		printf("Total " LABEL " time  : %.1f sec (%.1f%%)\n",			\
			   double(VAR_PREFIX##_time) / double(CLOCKS_PER_SEC),		\
			   100.0 * double(VAR_PREFIX##_time) / double(emul_time));	\
	} while (0)

	PRINT_STATS("Execute68k[Trap] execution", exec68k);
	PRINT_STATS("NativeOp execution", native_exec);
	PRINT_STATS("MacOS routine execution", macos_exec);

#undef PRINT_STATS
	printf("\n");
#endif

	/* #2985: other threads lose sight of the CPU, and any call already in flight finishes,
	 * BEFORE the delete; until #2985 the pointer was cleared only after it (see NsCpuRef).
	 * At the bound (a caller still inside after s_cpu_quiesce_bound_ms) the object is leaked,
	 * not deleted: deleting under a live holder is the use-after-free this exists to prevent.
	 * Quit path: the process is about to exit, so the leak costs nothing and only the
	 * destructor's own work is skipped (paged-read teardown capture, decode cache release).
	 * Warm-restart path (NS_NEWWORLD_RESTART): the same choice, deliberately.  The new CPU is
	 * a fresh object, the leaked one stays valid for the wedged caller, and each refusal prints
	 * its own line with leaked_total, so a repeated leak is visible rather than silent.  The
	 * alternative, refusing the restart, would end a running guest over a stuck host-side
	 * diagnostic thread.  Neither path is reachable in a healthy run (margin at the bound). */
	if (ns_cpu_unpublish_and_quiesce()) {
		delete ppc_cpu;
		if (s_cpu_teardown_test_hook)
			s_cpu_teardown_test_hook(NS_CPU_TEARDOWN_AFTER_DELETE);
	} else if (s_cpu_teardown_test_hook) {
		s_cpu_teardown_test_hook(NS_CPU_TEARDOWN_LEAKED);
	}
	ppc_cpu = NULL;
}

/* #3018 item 1: fatal-fault teardown on the crash-handling thread (Mach exception
 * thread / signal context) while the CPU thread is suspended inside the CPU object.
 * Atomically unpublishes s_cpu_shared so any subsequent fault takes sigsegv_handler's
 * NULL-snapshot path (SIGSEGV_RETURN_FAILURE) and cross-thread NsCpuRef callers
 * immediately see NULL, then skips the 5 s quiesce wait and the cross-thread delete
 * of ppc_cpu (Quit() ends directly in exit(), so the suspended CPU thread never
 * resumes and the OS reclaims process memory).  Never touches the plain CPU-thread-
 * owned ppc_cpu pointer and does not invoke NS_ASSERT_CPU_THREAD(). */
void exit_emul_ppc_fatal(void)
{
	ns_cpu_unpublish_for_fault();
	if (s_cpu_teardown_test_hook)
		s_cpu_teardown_test_hook(NS_CPU_TEARDOWN_UNPUBLISHED);
}

#if PPC_ENABLE_JIT && PPC_REENTRANT_JIT
// Initialize EmulOp trampolines
void init_emul_op_trampolines(basic_dyngen & dg)
{
	typedef void (*func_t)(dyngen_cpu_base, uint32);
	func_t func;

	// EmulOp
	emul_op_trampoline = dg.gen_start();
	func = &sheepshaver_cpu::call_execute_emul_op;
	dg.gen_invoke_CPU_T0(func);
	dg.gen_exec_return();
	dg.gen_end();

	// NativeOp
	native_op_trampoline = dg.gen_start();
	func = &sheepshaver_cpu::call_execute_native_op;
	dg.gen_invoke_CPU_T0(func);	
	dg.gen_exec_return();
	dg.gen_end();

	D(bug("EmulOp trampoline:   %p\n", emul_op_trampoline));
	D(bug("NativeOp trampoline: %p\n", native_op_trampoline));
}
#endif

/*
 *  Emulation loop
 */

void emul_ppc(uint32 entry)
{
	NS_ASSERT_CPU_THREAD();   /* #2985 residue (3): debug builds only */
	// End the stopped placement window before any guest execution.
	newsheep::placement::history().seal();
#if 0
	ppc_cpu->start_log();
#endif
	if (ss_snapshot_is_restoring()) {
		uint32_t restored_entry = entry;
		if (!ss_snapshot_complete_restore_on_cpu_thread(&restored_entry))
			return;
		entry = restored_entry;
	} else {
		/* NS_M18 S2b T3: when the CHRP launch seam is armed (the T1 loader placed the
		 * real MacOS.elf under the gate), enter at the Trampoline ELF entry (0x20f078)
		 * instead of the forge's NanoKernelEntry. Default-OFF: not armed, byte-identical. */
		if (g_s2b_launch_armed) {
			fprintf(stderr, "[S2B-LAUNCH] entering Trampoline at 0x%08x (forge entry 0x%08x bypassed)\n",
			        g_s2b_launch_entry, entry);
			entry = g_s2b_launch_entry;
		}
		/* #2847 PK-0: newclassic never enters the NanoKernel (ROMBase+0x310000).
		 * The host has already built the kernel pages (InitAll); here it places the
		 * emulator image in the arena and enters it the way InitEmulator's rfi does,
		 * at LA_EmulatorCode+EmulatorEntryOffset with r3=EDP and r4=DispatchTable. */
		if (MachineProfileIsNewClassic()) {
			const uint32 pk_entry = PkPrepareArena();
			if (pk_entry == 0) {
				fprintf(stderr, "[PK] FATAL: arena preparation failed; not entering guest\n");
				return;
			}
			uint32 pk_gpr[32];
			PkColdEntryGprs(pk_gpr);
			for (int i = 0; i < 32; i++)
				ppc_cpu->gpr(i) = pk_gpr[i];
			entry = pk_entry;
		}
	}
	// start emulation loop and enable code translation or caching
	ppc_cpu->execute(entry);
}

/*
 *  Handle PowerPC interrupt
 */

/* #2927 C4 stage 1, #2967 (spcflags.hpp SPCFLAG_JIT_FLUSH_REQUEST): wake the dispatcher for a
 * pending JIT flush latch.  Any thread (the MMIO-registry hook may run off the CPU thread):
 * spcflags.set is an atomic fetch_or.  A no-op before the CPU exists. */
extern "C" void SheepJitFlushRequest(void)
{
	NsCpuRef cpu;   /* #2985 */
	if (cpu)
		static_cast<powerpc_registers *>(cpu->regs_for_jit())->spcflags.set(
			SPCFLAG_JIT_FLUSH_REQUEST);
}

void TriggerInterrupt(void)
{
	idle_resume();
  // Trigger interrupt to main cpu only.  #2985: tick, device and host-event threads call
  // this, and Quit() joins the tick thread only after exit_emul_ppc(), so go through NsCpuRef.
  NsCpuRef cpu;
  if (cpu)
	  cpu->trigger_interrupt();
}

/* #3116: the three 60 Hz retry backstops (main_unix.cpp) call this instead of TriggerInterrupt
 * so NS_WP3_LINE_WITNESS can classify each post as clear or overlapping.  Unarmed it IS
 * TriggerInterrupt.  Armed, it repeats TriggerInterrupt's three live lines on purpose:
 *  - the overlap bit needs the spcflags word returned by the SAME fetch_or; a second read
 *    after TriggerInterrupt() would race the other posters (tick, device, host threads);
 *  - run-cpu-lifetime.py pins NsCpuRef textually inside each cross-thread entry point's own
 *    body (CROSS_THREAD, #3004), so the ref cannot move into a shared helper.
 * #3258 reviewed this (from the #3225 review): not a pass-through, kept.  If TriggerInterrupt's
 * live lines change, change these with them; both are in run-cpu-lifetime.py's CROSS_THREAD. */
void TriggerInterruptBackstop(NsWp3Backstop kind)
{
	if (!ns_wp3_line_witness::enabled) {
		TriggerInterrupt();
		return;
	}
	idle_resume();
	NsCpuRef cpu;
	const uint32 previous = cpu ? cpu->trigger_interrupt() : 0;
	constexpr uint32 irq = SPCFLAG_CPU_TRIGGER_INTERRUPT | SPCFLAG_CPU_HANDLE_INTERRUPT;
	ns_wp3_line_witness::backstop(kind, (bool)cpu, (previous & irq) != 0);
}

/* #1621 S1a (NS_M18_BLUE_VIEW, default off): ppc-execute.cpp. */
extern "C" volatile uint32_t ns_s1_low_armed;
extern "C" void ns_s1_periodic(void);
void HandleInterrupt(powerpc_registers *r)
{
	NS_ASSERT_CPU_THREAD();   /* #2985 residue (3): debug builds only */
	/* #1621 S1a: the alias's fail-stop polls on the CPU thread from the one poll
	 * every lane reaches, before the IRQ_NEST early return.  Unarmed: one load. */
	if (__builtin_expect(ns_s1_low_armed != 0, 0))
		ns_s1_periodic();
#ifdef USE_SDL_VIDEO
#if SDL_VERSION_ATLEAST(3, 0, 0)
	// When the SDL3 thread-0 main loop is active, thread 0 owns SDL_PumpEvents()
	// and the PPC CPU worker thread must never pump Cocoa/SDL events directly.
	if (!SDLVideoMainLoopActive())
		SDL_PumpEvents();
#else
	// We must fill in the events queue in the same thread that did call SDL_SetVideoMode()
	SDL_PumpEvents();
#endif
#endif

	// Do nothing if interrupts are disabled
	if (int32(ReadMacInt32(XLM_IRQ_NEST)) > 0)
		return;

	// Update interrupt count
#if EMUL_TIME_STATS
	interrupt_count++;
#endif

	/* #2847 PK-2: newclassic has no NanoKernel, so the MODE_NATIVE arm's
	 * ppc_cpu->interrupt(ROMBase+0x312b1c) (an NK entry) and the MODE_EMUL_OP
	 * nested Execute68k injection must never run there. The PseudoKernel owns
	 * interrupt delivery (timers, software interrupts); only the MODE_68K arm's
	 * receipted host Ticks advance below is kept. */
	if (MachineProfileIsNewClassic()) {
		PkHandleInterrupt(r);
		if (ReadMacInt32(XLM_RUN_MODE) != MODE_68K)
			return;
	}
	// Interrupt action depends on current run mode
	switch (ReadMacInt32(XLM_RUN_MODE)) {
	case MODE_68K: {
		// 68k emulator active, trigger 68k interrupt level 1.
		// M3a rev-2 F3/M2: on NewWorld, WriteMacInt16(KDP+0x67c, 1) and the CR-mask
		// injection are paravirtual fake-delivery machinery; they corrupt live guest
		// CR / KDP interrupt level mid-NK-execution. Fenced on newworld
		// (plan 2026-06-10-machine-layer-m3a.md rev 2).
		//
		// #317 DIAGNOSTIC (NS_M18_DR_CR2_INJECT=1, default-OFF): during the boot-screen
		// 68k spin (r24=0x50004d64, MODE_68K), `r` IS the DR emulator's live PPC context
		// -- so ORing PostIntMaskInit (cr2) into r->cr directly trips the DR's per-insn
		// `bgelr cr2` gate -> 0x6806d114 -> 68k level-1 autovector [0x64] -> via_int ->
		// OP_IRQ -> VBL queue walk -> the clearer 0x500086a4. This is the SAME cr2 the NK
		// is supposed to set itself (CR2 trace proved it does NOT: "our ExcEnter context").
		// It confirms end-to-end whether a real 68k level-1 during the spin advances the
		// boot; it is a POKE (forges the NK's output) and must NOT land as the fix.
		/* #2847 PK-1 run10: on newclassic the authentic NewWorld 68k interrupt
		 * dispatcher (0x5000ed0a..) reads HWInfo PendingInts/VectorMask tables and
		 * never clears this posted level, so a host-posted level 1 re-entered it
		 * forever. The PseudoKernel owns interrupt posting and PK-1 posts none:
		 * no level is written here; the host 60 Hz Ticks advance below stays (the
		 * paravirtual tick HLE). Receipt once. */
		if (MachineProfileIsNewClassic()) {
			static bool pk_once = false;
			if (!pk_once) {
				pk_once = true;
				fprintf(stderr, "[PK-DEV] 60 Hz tick: host advances Ticks ($16A); NO 68k interrupt "
				        "level posted (PK-1 posts no interrupts)\n");
			}
		} else if (!MachineProfileIsNewWorld()) {
			WriteMacInt16(ReadMacInt32(KERNEL_DATA_BASE + 0x67c), 1);
			uint32 cr_mask = ReadMacInt32(KERNEL_DATA_BASE + 0x674);
			if (cr_mask != 0)
				r->cr.set(r->cr.get() | cr_mask);
		} else if (ns_m18_dr_cr2_inject_enabled()) {
			// #317: newworld DR level-1 injection. On newworld [KDP+0x67c] is not the
			// DR's level cell -- the DR reads its pending level as a BYTE at the FORGE
			// EDP+0x71 (= KernelDataAddr+0x1000+0x71; forge_edp per IPL_MIRROR). Post
			// 0x8001 at +0x70 so the byte at +0x71 reads 1 (level-1), THEN OR cr2 into
			// the live DR context so its per-insn `bgelr cr2` gate diverts to the
			// emulator interrupt entry 0x6806d114, which reads that level cell.
			WriteMacInt16((uint32)KernelDataAddr + 0x1000 + 0x70, 0x8001);
			uint32 cr_mask = ReadMacInt32(KERNEL_DATA_BASE + 0x674);
			if (cr_mask != 0)
				r->cr.set(r->cr.get() | cr_mask);
		}
		// Early-boot Ticks fallback for the legacy machine path. PPC nanokernel
		// spin-waits (0x5031040c, 0x50313d34, etc.) poll Ticks directly, so CR
		// injection alone cannot release them. NewWorld deliberately does NOT use
		// this writer: HandleInterrupt() runs once per CPU poll request, not once
		// per VBL, and the renewable #436 lease can resume it hundreds of times per
		// second. The Unix tick thread is NewWorld's single independent 60.15 Hz
		// hardware rider; counting both made Ticks run about 9x fast immediately
		// after a guest-clock lease expired. OldWorld/paravirtual retains the
		// historical keep-set because it has no NewWorld rider.
		const bool is_newworld = MachineProfileIsNewWorld();
		const bool guest_owns_ticks =
			__atomic_load_n(&g_exc_consume_stats.ticks_guest_owner,
			                __ATOMIC_ACQUIRE);
		/* #2851 PK-6: newclassic advances Ticks from the wall clock instead
		 * (PkHandleInterrupt): one increment per poll ran it at ~97 Hz in PK-6 run6,
		 * so the guest's own clock and the harness's ticks-based [READY] seconds
		 * ran ~1.6x fast. */
		if (!is_newworld && !guest_owns_ticks && !MachineProfileIsNewClassic())
			WriteMacInt32(0x16a, ReadMacInt32(0x16a) + 1);
		// M8 Task B (Ticks rider, rev-2 A5): census the host keep-set writer so
		// guest-claimed Ticks = total 0x16c increments minus this delta. Counter
		// only (data-only, unconditional); printed in the consume-gated
		// [IRQ-CONSUME] atexit dump.
		if (!is_newworld && !guest_owns_ticks) {
			static const bool trace_clock = [] {
				const char *value = getenv("NS_GUEST_CLOCK_TRACE");
				return value && *value && *value != '0';
			}();
			if (trace_clock)
				__atomic_fetch_add(&g_exc_consume_stats.ticks_keepset, 1u,
				                   __ATOMIC_RELAXED);
			else
				g_exc_consume_stats.ticks_keepset++;
		}
		// [NW-INT] tick-50 injection deleted (M3a): real DEC delivery via the exception core replaces it (plan 2026-06-10-machine-layer-m3a.md Task 4).
		break;
	}
    
#if INTERRUPTS_IN_NATIVE_MODE
	case MODE_NATIVE:
		// M3a: on newworld, this arm does nothing — stale static entry (0x312b1c),
		// nested-execute path; M3a delivers via the exception core instead
		// (plan 2026-06-10-machine-layer-m3a.md Task 4). XLM_RUN_MODE stays MODE_68K
		// on newworld anyway (M3A-ENTRY-TABLE.md finding 3) — this fence is insurance.
		if (!MachineProfileIsNewWorld()) {
			// 68k emulator inactive, in nanokernel?
			if (r->gpr[1] != KernelDataAddr) {

				// Prepare for 68k interrupt level 1
				WriteMacInt16(ReadMacInt32(KERNEL_DATA_BASE + 0x67c), 1);
				WriteMacInt32(ReadMacInt32(KERNEL_DATA_BASE + 0x658) + 0xdc,
							  ReadMacInt32(ReadMacInt32(KERNEL_DATA_BASE + 0x658) + 0xdc)
							  | ReadMacInt32(KERNEL_DATA_BASE + 0x674));

				// Execute nanokernel interrupt routine (this will activate the 68k emulator)
				DisableInterrupt();
				if (ROMType == ROMTYPE_NEWWORLD)
					ppc_cpu->interrupt(ROMBase + 0x312b1c);
				else
					ppc_cpu->interrupt(ROMBase + 0x312a3c);
			}
		}
		break;
#endif
    
#if INTERRUPTS_IN_EMUL_OP_MODE
	case MODE_EMUL_OP:
		// M8 Task B (M7 Task C disposition 2, named for "the slot-4 consumption
		// work"): fence the MODE_EMUL_OP Execute68k injection arm on newworld
		// when the consumption machinery is armed. With the real consumption
		// rail live (NK post -> DR slot-4/level-1 poll -> via_int chain on the
		// JIT path), a host-side nested Execute68k of the interrupt proc
		// mid-EMUL_OP is the redundant paravirtual injection path - it races
		// the guest's own consumption of the same posted event and runs the
		// via_int chain in a nested-execute excursion (probe-blind, Q-I4-class
		// confusion). Same gate as the rest of this milestone's machinery
		// (default OFF, flip-last at Task C); paravirtual byte-identical.
		if (MachineProfileIsNewWorld() && ExcIrqConsumeEnabled())
			break;
		// 68k emulator active, within EMUL_OP routine, execute 68k interrupt routine directly when interrupt level is 0
		if ((ReadMacInt32(XLM_68K_R25) & 7) == 0) {
#if EMUL_TIME_STATS
			const clock_t interrupt_start = clock();
#endif
#if 1
			// Execute full 68k interrupt routine
			M68kRegisters r;
			uint32 old_r25 = ReadMacInt32(XLM_68K_R25);	// Save interrupt level
			WriteMacInt32(XLM_68K_R25, 0x21);			// Execute with interrupt level 1
			static const uint8 proc_template[] = {
				0x3f, 0x3c, 0x00, 0x00,			// move.w	#$0000,-(sp)	(fake format word)
				0x48, 0x7a, 0x00, 0x0a,			// pea		@1(pc)			(return address)
				0x40, 0xe7,						// move		sr,-(sp)		(saved SR)
				0x20, 0x78, 0x00, 0x064,		// move.l	$64,a0
				0x4e, 0xd0,						// jmp		(a0)
				M68K_RTS >> 8, M68K_RTS & 0xff	// @1
			};
			BUILD_SHEEPSHAVER_PROCEDURE(proc);
			Execute68k(proc, &r);
			WriteMacInt32(XLM_68K_R25, old_r25);		// Restore interrupt level
#else
			// Only update cursor
			if (HasMacStarted()) {
				if (InterruptFlags & INTFLAG_VIA) {
					ClearInterruptFlag(INTFLAG_VIA);
					ADBInterrupt();
					ExecuteNative(NATIVE_VIDEO_VBL);
				}
			}
#endif
#if EMUL_TIME_STATS
			interrupt_time += (clock() - interrupt_start);
#endif
		}
		break;
#endif
	}
}

void sheepshaver_cpu::call_execute_native_op(powerpc_cpu * cpu, uint32 selector) {
	static_cast<sheepshaver_cpu *>(cpu)->execute_native_op(selector);
}

/* #1882 phase 2c: same host-HLE scope as execute_emul_op, for the PPC
 * native-op thunks (the other synchronous host-work-for-the-guest entry). */
struct NksNativeOpScope {
	uint32 fl_token, xl_token;
	/* #1621 S0: the census HLE scope rides the same entry (default off).
	 * #1621 S3 PR1: so does the NS_M18_XLATE HLE scope (default off). */
	NksNativeOpScope() :
		fl_token(ns_fl_hle_scope_enter(ppc_cpu ? ppc_cpu->ns_guest_msr_ppc() : 0u)),
		xl_token(ns_xlate_hle_scope_enter(ppc_cpu ? ppc_cpu->ns_guest_msr_ppc() : 0u)) {}
	~NksNativeOpScope() {
		ns_xlate_hle_scope_leave(xl_token);
		ns_fl_hle_scope_leave(fl_token);
	}
};

/* #1366 -- the IN-BAND thunk-entry census.
 *
 * Every native-op thunk lives in SheepMem, so every one of them is exposed to
 * the VM-on ISI this issue is about. The fault-side counter cannot answer
 * "does the thunk RUN?" because the lane that emits it is installed only when
 * the VM shadow is (#1363's non-measurement: a zero from an uninstalled lane
 * is not a zero). This counter sits at the far end of the thunk instead, so a
 * VM-off run and a VM-on run are measured by the SAME instrument. */
static uint64_t ns_native_op_entries[NATIVE_OP_MAX];

static void ns_native_op_census_dump(void)
{
	uint64_t total = 0;
	for (int i = 0; i < NATIVE_OP_MAX; ++i)
		total += ns_native_op_entries[i];
	fprintf(stderr, "[NATIVE-OP-CENSUS] total=%llu video_doio=%llu "
	        "video_vbl=%llu ether_irq=%llu serial_status=%llu ofci=%llu\n",
	        (unsigned long long)total,
	        (unsigned long long)ns_native_op_entries[NATIVE_VIDEO_DO_DRIVER_IO],
	        (unsigned long long)ns_native_op_entries[NATIVE_VIDEO_VBL],
	        (unsigned long long)ns_native_op_entries[NATIVE_ETHER_IRQ],
	        (unsigned long long)ns_native_op_entries[NATIVE_SERIAL_STATUS],
	        (unsigned long long)ns_native_op_entries[NATIVE_OF_CI_SHIM]);
	fflush(stderr);
}

// Execute NATIVE_OP routine
void sheepshaver_cpu::execute_native_op(uint32 selector)
{
	ScopedHostFpRoundingGuard fp_round_guard(*this);
	const NksNativeOpScope nks_scope;
	if (selector < (uint32)NATIVE_OP_MAX) {
		static bool census_registered = false;
		if (!census_registered) {
			census_registered = true;
			NSExitDumpRegisterNamed("ns_native_op_census_dump",
			                        ns_native_op_census_dump);
		}
		++ns_native_op_entries[selector];
	}
#if EMUL_TIME_STATS
	native_exec_count++;
	const clock_t native_exec_start = clock();
#endif

	switch (selector) {
	case NATIVE_PATCH_NAME_REGISTRY:
		DoPatchNameRegistry();
		break;
	case NATIVE_OF_CI_SHIM:
		/* NS_M18 S2b T2: the real Trampoline calls r5 (a guest bctrl) which lands
		 * here via the EXEC_NATIVE intercept. r3 = guest BE-32 CHRP array ptr;
		 * marshal it through of_ci_callback and return the int as r3. INERT until
		 * T4 binds the live context+callback (ns_ofci_shim_invoke refuses, r3=-1). */
		ns_ofci_memory_fixture_note("before",gpr(3));
		gpr(3) = ns_ofci_shim_invoke(gpr(3));
		ns_ofci_memory_fixture_note("after",gpr(3));
		// The strict invocation is drained. Prevent another guest word before
		// outer execute returns; runtime consumes the terminal request there.
		if (newsheep::core99::internal::native_execution_ofci_exit_pending_live())
			spcflags().set(SPCFLAG_CPU_EXEC_RETURN);
		break;
	case NATIVE_VIDEO_INSTALL_ACCEL:
		VideoInstallAccel();
		break;
	case NATIVE_VIDEO_VBL:
		VideoVBL();
		break;
	case NATIVE_VIDEO_DO_DRIVER_IO:
		/* #2851 PK-6: newclassic carries the same generated CFM-import ndrv
		 * (VideoDriverStub.i in its host tree), so it takes the import-table ABI;
		 * the legacy arm called VSL through never-resolved TVectors (run2: jump
		 * to 0x55590000 right after DoDriverIO open). */
		if ((MachineProfileIsNewWorld() && MachineNativeDisplayEnabled()) ||
		    MachineProfileIsNewClassic()) {
			if (!VideoSetDriverImports(gpr(8))) {
				gpr(3) = (int32)(int16)paramErr;
				break;
			}
		} else {
			// Historical registry PEF: five-argument ABI, no r8 import table.
			VideoSetLegacyDriverMode();
		}
		gpr(3) = (int32)(int16)VideoDoDriverIO(
		    gpr(3), gpr(4), gpr(5), gpr(6), gpr(7));
		if (MachineProfileIsNewWorld() && MachineNativeDisplayEnabled())
			NQDOnNativeDriverIO(gpr(8), gpr(6), gpr(7), (int16)gpr(3));
		break;
	case NATIVE_OPENGL_SPIKE: {
		if (!OpenGLSpikeEnabled()) {
			gpr(3) = -1;
			break;
		}
		const OpenGLSpikeCall call{
			gpr(12), gpr(2), ns_guest_msr_ppc(), gpr(1),
			{gpr(3), gpr(4), gpr(5), gpr(6), gpr(7), gpr(8), gpr(9), gpr(10)},
			{fpr(1), fpr(2), fpr(3), fpr(4), fpr(5), fpr(6), fpr(7),
			 fpr(8), fpr(9), fpr(10), fpr(11), fpr(12), fpr(13)},
		};
		gpr(3) = OpenGLSpikeDispatch(call);
		break;
	}
	case NATIVE_ETHER_PCI_SERVICE:
		static_assert(NATIVE_ETHER_PCI_SERVICE == 47, "PEF PCI service opcode mismatch");
#if defined(__APPLE__) && !defined(_WIN32)
		if (of_ci_ethernet_driver() == OF_ETHER_PCI) {
			extern uint32 EtherTrialPCIService(uint32, uint32, uint32, uint32);
			gpr(3) = EtherTrialPCIService(gpr(3), gpr(4), gpr(5), gpr(6));
			break;
		}
#endif
		gpr(3) = 0;
		break;
	case NATIVE_ETHER_INIT_RETURN:
		static_assert(NATIVE_ETHER_INIT_RETURN == 46, "OF trial opcode mismatch");
		fprintf(stderr, "[ETHER-NDRV] guest-init-return=%u\n", (unsigned)gpr(3));
		break;
	case NATIVE_ETHER_DISCOVERY_RETURN:
        static_assert(NATIVE_ETHER_DISCOVERY_RETURN == 45, "OF trial opcode mismatch");
        fprintf(stderr, "[ETHER-NDRV] guest-return=%s r3=%08x\n",
                gpr(3) ? "GetOTInstallInfo" : "ValidateHardware", (unsigned)gpr(3));
        break;
	case NATIVE_ETHER_AO_GET_HWADDR:
		AO_get_ethernet_address(gpr(3));
		break;
	case NATIVE_ETHER_AO_ADD_MULTI:
		AO_enable_multicast(gpr(3));
		break;
	case NATIVE_ETHER_AO_DEL_MULTI:
		AO_disable_multicast(gpr(3));
		break;
	case NATIVE_ETHER_AO_SEND_PACKET:
		AO_transmit_packet(gpr(3));
		break;
	case NATIVE_ETHER_IRQ:
		EtherIRQ();
		break;
	case NATIVE_ETHER_INIT:
        if (getenv("NS_2853_ETHER_NDRV"))
            fprintf(stderr, "[ETHER-NDRV] guest-init dispatch=%08x\n", (unsigned)gpr(3));
#ifdef USE_ETHER_FULL_DRIVER
		if (EtherGuestImportsEnabled()) {
			gpr(3) = EtherInstallGuestImports(gpr(3), gpr(4), gpr(5), gpr(6));
			break;
		}
#endif
		gpr(3) = InitStreamModule((void *)gpr(3));
		break;
	case NATIVE_ETHER_TERM:
		TerminateStreamModule();
		break;
	case NATIVE_ETHER_OPEN:
#if defined(USE_ETHER_FULL_DRIVER) || SIZEOF_VOID_P != 4
		gpr(3) = MAC_ENXIO;
#else
		gpr(3) = ether_open((queue_t *)gpr(3), (void *)gpr(4), gpr(5), gpr(6), (void*)gpr(7));
#endif
		break;
	case NATIVE_ETHER_CLOSE:
#if defined(USE_ETHER_FULL_DRIVER) || SIZEOF_VOID_P != 4
		gpr(3) = MAC_ENXIO;
#else
		gpr(3) = ether_close((queue_t *)gpr(3), gpr(4), (void *)gpr(5));
#endif
		break;
	case NATIVE_ETHER_WPUT:
#if defined(USE_ETHER_FULL_DRIVER) || SIZEOF_VOID_P != 4
		gpr(3) = MAC_ENXIO;
#else
		gpr(3) = ether_wput((queue_t *)gpr(3), (mblk_t *)gpr(4));
#endif
		break;
	case NATIVE_ETHER_RSRV:
#if defined(USE_ETHER_FULL_DRIVER) || SIZEOF_VOID_P != 4
		gpr(3) = MAC_ENXIO;
#else
		gpr(3) = ether_rsrv((queue_t *)gpr(3));
#endif
		break;
	case NATIVE_NQD_SYNC_HOOK:
		gpr(3) = NQD_sync_hook_ctx(gpr(3), ns_guest_msr_ppc()) ? 1u : 0u;
		break;
	case NATIVE_NQD_UNKNOWN_HOOK:
		gpr(3) = NQD_unknown_hook_ctx(gpr(3), ns_guest_msr_ppc()) ? 1u : 0u;
		break;
	case NATIVE_NQD_BITBLT_HOOK:
		gpr(3) = NQD_bitblt_hook_ctx(gpr(3), ns_guest_msr_ppc()) ? 1u : 0u;
		break;
	case NATIVE_NQD_BITBLT: {
		NqdGuestFallbackRegs fb = {};
		if (NQD_bitblt_ctx(gpr(3), ns_guest_msr_ppc(), &fb)) {
			gpr(4) = fb.r4;
			gpr(5) = fb.r5;
			gpr(6) = fb.r6;
			gpr(7) = fb.r7;
			gpr(8) = fb.r8;
			gpr(9) = fb.r9;
			gpr(12) = 1u;
		} else {
			gpr(12) = 0u;
		}
		break;
	}
	case NATIVE_NQD_FILLRECT_HOOK:
		gpr(3) = NQD_fillrect_hook_ctx(gpr(3), ns_guest_msr_ppc()) ? 1u : 0u;
		break;
	case NATIVE_NQD_INVRECT:
		gpr(12) = NQD_invrect_ctx(gpr(3), ns_guest_msr_ppc()) ? 1u : 0u;
		break;
	case NATIVE_NQD_FILLRECT: {
		NqdGuestFallbackRegs fb = {};
		if (NQD_fillrect_ctx(gpr(3), ns_guest_msr_ppc(), &fb)) {
			gpr(4) = fb.r4;
			gpr(5) = fb.r5;
			gpr(6) = fb.r6;
			gpr(7) = fb.r7;
			gpr(8) = fb.r8;
			gpr(12) = 1u;
		} else {
			gpr(12) = 0u;
		}
		break;
	}
	case NATIVE_SERIAL_NOTHING:
	case NATIVE_SERIAL_OPEN:
	case NATIVE_SERIAL_PRIME_IN:
	case NATIVE_SERIAL_PRIME_OUT:
	case NATIVE_SERIAL_CONTROL:
	case NATIVE_SERIAL_STATUS:
	case NATIVE_SERIAL_CLOSE: {
		typedef int16 (*SerialCallback)(uint32, uint32);
		static const SerialCallback serial_callbacks[] = {
			SerialNothing,
			SerialOpen,
			SerialPrimeIn,
			SerialPrimeOut,
			SerialControl,
			SerialStatus,
			SerialClose
		};
		gpr(3) = serial_callbacks[selector - NATIVE_SERIAL_NOTHING](gpr(3), gpr(4));
		break;
	}
	case NATIVE_GET_RESOURCE:
		get_resource(ReadMacInt32(XLM_GET_RESOURCE));
		break;
	case NATIVE_GET_1_RESOURCE:
		get_resource(ReadMacInt32(XLM_GET_1_RESOURCE));
		break;
	case NATIVE_GET_IND_RESOURCE:
		get_resource(ReadMacInt32(XLM_GET_IND_RESOURCE),true);
		break;
	case NATIVE_GET_1_IND_RESOURCE:
		get_resource(ReadMacInt32(XLM_GET_1_IND_RESOURCE),true);
		break;
	case NATIVE_R_GET_RESOURCE:
		get_resource(ReadMacInt32(XLM_R_GET_RESOURCE));
		break;
	case NATIVE_MAKE_EXECUTABLE:
		MakeExecutable(0, gpr(4), gpr(5));
		break;
    case NATIVE_VM_HYBRID_BEFORE_ID:
    case NATIVE_VM_HYBRID_BEFORE_INDEX:
        call_vm_hybrid_thunk_before(this,selector==NATIVE_VM_HYBRID_BEFORE_INDEX);
        break;
    case NATIVE_VM_HYBRID_CHECK_LOAD:
        call_vm_hybrid_thunk_after(this);
        break;
	case NATIVE_CHECK_LOAD_INVOC:
		check_load_invoc(gpr(3), gpr(4), gpr(5));
		break;
	case NATIVE_NAMED_CHECK_LOAD_INVOC:
		named_check_load_invoc(gpr(3), gpr(4), gpr(5));
		break;
	case NATIVE_AUDIO_REFILL:
		audio_awacs_handle_callback_op(
			gpr(3), gpr(4), true, (gpr(5) & 0xffu) != 0);
		break;
	case NATIVE_AUDIO_DISPATCH:
		{
			const AudioAwacsMemoryOps mem_ops = audio_awacs_mem_ops();
			const uint32 params = gpr(3);
			const int16 selector = (int16)ReadMacInt16(params + cp_what);
			audio_awacs_census_dispatch(selector);
			const bool full_hle = audio_awacs_full_hle_bridge_enabled();
			if (full_hle && audio_awacs_hle_selector(selector)) {
				// The native AWACS component and AudioDispatch share ComponentParameters.
				// Route the whole supported lifecycle, not only PlaySourceBuffer: the
				// HLE Open/Init/AddSource calls create Apple Mixer state whose later
				// GetSourceData pulls drive callback-backed game streams.  Unknown
				// selectors remain native so this bridge cannot silently broaden ABI.
				if (audio_awacs_census_enabled())
					++g_audio_awacs_hle_dispatches;
				gpr(3) = AudioDispatch(params, 0);
				pc() = lr() - 4;
				break;
			}
			if (selector == kSoundComponentStopSourceSelect ||
			    selector == kSoundComponentPauseSourceSelect) {
				audio_stop_native_stream();
			} else if (selector == kSoundComponentStartSourceSelect) {
				audio_start_native_stream();
			}
			if (selector == kSoundComponentPlaySourceBufferSelect) {
				const uint32 p = params + cp_params;
				uint32 candidate = 0;
				(void)audio_awacs_read_be32(p + 4, &candidate, mem_ops);
				if (audio_awacs_census_enabled()) {
					if (candidate &&
					    audio_awacs_guest_word_readable(candidate, AUDIO_AWACS_PB_MIN_BYTES) &&
					    g_audio_awacs_play_sample_count < 16) {
						AudioAwacsPlaySample &s =
							g_audio_awacs_play_samples[g_audio_awacs_play_sample_count++];
						(void)audio_awacs_read_be32(p, &s.word0, mem_ops);
						s.param_block = candidate;
						(void)audio_awacs_read_be32(p + 8, &s.word2, mem_ops);
						(void)audio_awacs_read_be32(candidate, &s.record_size, mem_ops);
						(void)audio_awacs_read_be32(candidate + 4 + scd_flags, &s.flags, mem_ops);
						(void)audio_awacs_read_be32(candidate + 4 + scd_format, &s.format, mem_ops);
						(void)audio_awacs_read_be16(candidate + 4 + scd_numChannels, &s.channels, mem_ops);
						(void)audio_awacs_read_be16(candidate + 4 + scd_sampleSize, &s.sample_size, mem_ops);
						uint32 rate_fixed = 0;
						(void)audio_awacs_read_be32(candidate + 4 + scd_sampleRate, &rate_fixed, mem_ops);
						s.rate = rate_fixed >> 16;
						(void)audio_awacs_read_be32(candidate + 4 + scd_sampleCount, &s.frames, mem_ops);
						(void)audio_awacs_read_be32(candidate + 4 + scd_buffer, &s.buffer, mem_ops);
						(void)audio_awacs_read_be32(candidate + 48, &s.more_rtn, mem_ops);
						(void)audio_awacs_read_be32(candidate + 52, &s.completion_rtn, mem_ops);
						(void)audio_awacs_read_be32(candidate + 56, &s.ref_con, mem_ops);
						uint16 result_u16 = 0;
						(void)audio_awacs_read_be16(candidate + 60, &result_u16, mem_ops);
						s.result = (int16)result_u16;
						s.more_readable =
							audio_awacs_read_be32(s.more_rtn, &s.more_head[0], mem_ops) &&
							audio_awacs_read_be32(s.more_rtn + 4, &s.more_head[1], mem_ops);
						s.completion_readable =
							audio_awacs_read_be32(s.completion_rtn, &s.completion_head[0], mem_ops) &&
							audio_awacs_read_be32(s.completion_rtn + 4, &s.completion_head[1], mem_ops);
					} else {
						++g_audio_awacs_play_sample_overflow;
					}
				}
				const AudioAwacsPlayPlan plan = audio_awacs_plan_play_source_buffer(
					candidate,
					audio_awacs_refill_enabled(),
					audio_awacs_native_passthrough_enabled(),
					full_hle,
					mem_ops);
				if (plan.decision == AudioAwacsPlayDecision::PassthroughRaw) {
					// Apple's contract sends this block through the full component chain
					// to configure later GetSourceData calls.  This diagnostic A/B resumes
					// the replaced prologue instead of pretending every block is ready PCM;
					// keep it gated until the absent AWACS/DBDMA tail is characterized.
					if (audio_awacs_census_enabled())
						++g_audio_awacs_play_passthrough;
					gpr(0) = lr();
					break;
				}
				if (audio_awacs_callback_probe_enabled() &&
				    !g_audio_awacs_callback_probe_calls &&
				    plan.more_rtn && !plan.frames &&
				    audio_awacs_guest_word_readable(plan.more_rtn, 8)) {
					(void)audio_awacs_read_be32(
						plan.more_rtn, &g_audio_awacs_callback_probe_code, mem_ops);
					(void)audio_awacs_read_be32(
						plan.more_rtn + 4, &g_audio_awacs_callback_probe_toc, mem_ops);
					const bool code_ok =
						audio_awacs_guest_word_readable(
							g_audio_awacs_callback_probe_code, 4);
					const bool toc_ok =
						audio_awacs_guest_word_readable(
							g_audio_awacs_callback_probe_toc, 4);
					if (code_ok && toc_ok) {
						// SoundParamProcPtr takes SoundParamBlockPtr*.  SheepVar32 gives
						// the guest callback writable, stable storage without borrowing
						// the caller's stack across the nested execute_macos_code call.
						SheepVar32 pb_cell = candidate;
						++g_audio_awacs_callback_probe_calls;
						g_audio_awacs_callback_probe_return = call_macos1(plan.more_rtn, pb_cell.addr());
						g_audio_awacs_callback_probe_pb = ReadMacInt32(pb_cell.addr());
						if (g_audio_awacs_callback_probe_pb &&
						    audio_awacs_guest_word_readable(
							    g_audio_awacs_callback_probe_pb,
							    AUDIO_AWACS_PB_SCD_OFFSET + AUDIO_AWACS_SCD_BUFFER + 4)) {
							const uint32 returned_data = g_audio_awacs_callback_probe_pb + 4;
							(void)audio_awacs_read_be32(
								returned_data + scd_sampleCount,
								&g_audio_awacs_callback_probe_frames, mem_ops);
							(void)audio_awacs_read_be32(
								returned_data + scd_buffer,
								&g_audio_awacs_callback_probe_buffer, mem_ops);
							if (g_audio_awacs_callback_probe_frames &&
							    g_audio_awacs_callback_probe_buffer)
								g_audio_awacs_callback_probe_enqueued =
									audio_enqueue_native_buffer(returned_data);
						}
					}
				}
				if (plan.decision == AudioAwacsPlayDecision::RejectInvalid) {
					if (audio_awacs_census_enabled())
						++g_audio_awacs_play_rejected;
					gpr(3) = noHardwareErr;
					pc() = lr() - 4;
					break;
				}
				if (plan.decision == AudioAwacsPlayDecision::WrapAndResumeNative) {
					audio_start_native_stream();
					// Resolve and validate wrappers/writability before mirroring
					// any initial PCM so a dropped wrapper never leaves half-applied
					// state or queues audio for a rejected PlaySourceBuffer call.
					uint32 more_wrapper = 0;
					uint32 completion_wrapper = 0;
					if (plan.wrap_more) {
						more_wrapper = audio_awacs_wrap_callback(plan.more_rtn, true);
						if (!more_wrapper ||
						    !audio_awacs_guest_word_writable(candidate + 48, 4)) {
							if (audio_awacs_census_enabled())
								++g_audio_awacs_refill_wrapper_dropped;
							gpr(3) = noHardwareErr;
							pc() = lr() - 4;
							break;
						}
					}
					if (plan.wrap_completion) {
						completion_wrapper = audio_awacs_wrap_callback(plan.completion_rtn, false);
						if (!completion_wrapper ||
						    !audio_awacs_guest_word_writable(candidate + 52, 4)) {
							if (audio_awacs_census_enabled())
								++g_audio_awacs_refill_wrapper_dropped;
							gpr(3) = noHardwareErr;
							pc() = lr() - 4;
							break;
						}
					}
					if (plan.enqueue_initial) {
						const bool accepted = audio_enqueue_native_buffer(candidate + 4);
						if (audio_awacs_census_enabled()) {
							if (accepted)
								++g_audio_awacs_play_accepted;
							else
								++g_audio_awacs_play_rejected;
						}
						if (!accepted) {
							gpr(3) = noHardwareErr;
							pc() = lr() - 4;
							break;
						}
					}
					if (plan.wrap_more) {
						WriteMacInt32(candidate + 48, more_wrapper);
						if (audio_awacs_census_enabled())
							++g_audio_awacs_refill_wrapped;
					}
					if (plan.wrap_completion) {
						WriteMacInt32(candidate + 52, completion_wrapper);
						if (audio_awacs_census_enabled()) {
							++g_audio_awacs_refill_wrapped;
							++g_audio_awacs_completion_wrapped;
						}
					}
					// Preserve the replaced native prologue so the real driver owns
					// callback scheduling and teardown, as in the proven passthrough arm.
					gpr(0) = lr();
					break;
				}
				audio_start_native_stream();
				const uint32 sound_data = candidate ? candidate + 4 : 0;
				const bool accepted = audio_enqueue_native_buffer(sound_data);
				if (audio_awacs_census_enabled()) {
					if (accepted)
						++g_audio_awacs_play_accepted;
					else
						++g_audio_awacs_play_rejected;
				}
				gpr(3) = accepted ? noErr : noHardwareErr;
				// POWERPC_NATIVE_OP function 0 advances PC by four after this handler.
				// Bias by one instruction to emulate the native dispatcher's return to LR;
				// landing at LR+4 would skip the caller's next instruction and corrupt state.
				pc() = lr() - 4;
				break;
			}
			// Preserve the entry instruction replaced by this NativeOp so every
			// selector that does not need the absent DMA engine stays native.
			gpr(0) = lr();
		}
		break;
	default:
		if (selector == wp3_fixture_native_selector && s_wp3_nested_return_fixture) {
			auto &fixture = *s_wp3_nested_return_fixture;
			fixture.call(*this, fixture.context);
			break;
		}
		/* pc() is the guest PPC dispatch PC in execute_sheep; on M68K_EXEC_NATIVE
		 * via try_fline_emulop_bridge it is the arena PPC PC, and legacy dyngen
		 * PPC_REENTRANT_JIT advances pc before jumping to native_op_trampoline. */
		printf("FATAL: NATIVE_OP called with bogus selector %d pc=%08x\n",
		       selector, (unsigned)pc());
		QuitEmulator();
		break;
	}

#if EMUL_TIME_STATS
	native_exec_time += (clock() - native_exec_start);
#endif
}

/*
 *  Execute 68k subroutine (must be ended with EXEC_RETURN)
 *  This must only be called by the emul_thread when in EMUL_OP mode
 *  r->a[7] is unused, the routine runs on the caller's stack
 */

void Execute68k(uint32 pc, M68kRegisters *r)
{
	NS_ASSERT_CPU_THREAD();   /* #2985 residue (3): debug builds only */
	ppc_cpu->execute_68k(pc, r);
}

/*
 *  Execute 68k A-Trap from EMUL_OP routine
 *  r->a[7] is unused, the routine runs on the caller's stack
 */

void Execute68kTrap(uint16 trap, M68kRegisters *r)
{
	SheepVar proc_var(4);
	uint32 proc = proc_var.addr();
	WriteMacInt16(proc, trap);
	WriteMacInt16(proc + 2, M68K_RTS);
	Execute68k(proc, r);
}

/*
 *  Call MacOS PPC code
 */

uint32 call_macos(uint32 tvect)
{
	NS_ASSERT_CPU_THREAD();   /* #2985 residue (3): debug builds only */
	return ppc_cpu->execute_macos_code(tvect, 0, NULL);
}

uint32 call_macos1(uint32 tvect, uint32 arg1)
{
	NS_ASSERT_CPU_THREAD();   /* #2985 residue (3): debug builds only */
	const uint32 args[] = { arg1 };
	return ppc_cpu->execute_macos_code(tvect, sizeof(args)/sizeof(args[0]), args);
}

uint32 call_macos2(uint32 tvect, uint32 arg1, uint32 arg2)
{
	NS_ASSERT_CPU_THREAD();   /* #2985 residue (3): debug builds only */
	const uint32 args[] = { arg1, arg2 };
	return ppc_cpu->execute_macos_code(tvect, sizeof(args)/sizeof(args[0]), args);
}

uint32 call_macos3(uint32 tvect, uint32 arg1, uint32 arg2, uint32 arg3)
{
	NS_ASSERT_CPU_THREAD();   /* #2985 residue (3): debug builds only */
	const uint32 args[] = { arg1, arg2, arg3 };
	return ppc_cpu->execute_macos_code(tvect, sizeof(args)/sizeof(args[0]), args);
}

uint32 call_macos4(uint32 tvect, uint32 arg1, uint32 arg2, uint32 arg3, uint32 arg4)
{
	NS_ASSERT_CPU_THREAD();   /* #2985 residue (3): debug builds only */
	const uint32 args[] = { arg1, arg2, arg3, arg4 };
	return ppc_cpu->execute_macos_code(tvect, sizeof(args)/sizeof(args[0]), args);
}

uint32 call_macos5(uint32 tvect, uint32 arg1, uint32 arg2, uint32 arg3, uint32 arg4, uint32 arg5)
{
	NS_ASSERT_CPU_THREAD();   /* #2985 residue (3): debug builds only */
	const uint32 args[] = { arg1, arg2, arg3, arg4, arg5 };
	return ppc_cpu->execute_macos_code(tvect, sizeof(args)/sizeof(args[0]), args);
}

uint32 call_macos6(uint32 tvect, uint32 arg1, uint32 arg2, uint32 arg3, uint32 arg4, uint32 arg5, uint32 arg6)
{
	NS_ASSERT_CPU_THREAD();   /* #2985 residue (3): debug builds only */
	const uint32 args[] = { arg1, arg2, arg3, arg4, arg5, arg6 };
	return ppc_cpu->execute_macos_code(tvect, sizeof(args)/sizeof(args[0]), args);
}

uint32 call_macos7(uint32 tvect, uint32 arg1, uint32 arg2, uint32 arg3, uint32 arg4, uint32 arg5, uint32 arg6, uint32 arg7)
{
	NS_ASSERT_CPU_THREAD();   /* #2985 residue (3): debug builds only */
	const uint32 args[] = { arg1, arg2, arg3, arg4, arg5, arg6, arg7 };
	return ppc_cpu->execute_macos_code(tvect, sizeof(args)/sizeof(args[0]), args);
}

/* ==========================================================================
 *  Whole-machine VM snapshot capture/restore glue (CPU, exc_core, MMU, vm_shadow)
 * ========================================================================== */

static void ss_capture_exc_into(SsExcCoreSnapshot *out)
{
	out->entry_interrupt = g_exc_entry_table.interrupt_entry;
	out->entry_syscall = g_exc_entry_table.syscall_entry;
	out->entry_program = g_exc_entry_table.program_entry;
	out->entry_external = g_exc_entry_table.external_entry;
	out->entry_data_storage = g_exc_entry_table.data_storage_entry;
	out->entry_instruction_storage = g_exc_entry_table.instruction_storage_entry;
	out->entry_vector_unavailable = g_exc_entry_table.vector_unavailable_entry;
	out->riser_stub_base = g_exc_riser_window.stub_base;
	out->riser_stub_end = g_exc_riser_window.stub_end;
	out->riser_reload_start = g_exc_riser_window.reload_start;
	out->riser_reload_end = g_exc_riser_window.reload_end;
	out->riser_armed = g_exc_riser_window.armed ? 1u : 0u;
	out->deferred_ee_edge = g_exc_deferred_ee_edge ? 1u : 0u;
	if (VirtClockReady(&g_virt_clock)) {
		out->dec_pending = VirtClockDECPending(&g_virt_clock) ? 1u : 0u;
		out->dec_armed = (uint8_t)(__atomic_load_n(&g_virt_clock.dec_arm_word,
		                                           __ATOMIC_ACQUIRE) & 1u);
	} else {
		out->dec_pending = 0u;
		out->dec_armed = 0u;
	}
	out->ext_pending = SheepExcExtPending() ? 1u : 0u;
	out->host_irq_pending = SheepExcHostIrqPending() ? 1u : 0u;
	out->interrupt_flags = __atomic_load_n(&InterruptFlags, __ATOMIC_ACQUIRE);
	out->nw_kdp = g_nw_kdp;
	out->nw_live_irp = g_nw_live_irp;
}

static void ss_restore_exc_from(const SsExcCoreSnapshot *in)
{
	g_exc_entry_table.interrupt_entry = in->entry_interrupt;
	g_exc_entry_table.syscall_entry = in->entry_syscall;
	g_exc_entry_table.program_entry = in->entry_program;
	g_exc_entry_table.external_entry = in->entry_external;
	g_exc_entry_table.data_storage_entry = in->entry_data_storage;
	g_exc_entry_table.instruction_storage_entry = in->entry_instruction_storage;
	g_exc_entry_table.vector_unavailable_entry = in->entry_vector_unavailable;
	g_exc_riser_window.stub_base = in->riser_stub_base;
	g_exc_riser_window.stub_end = in->riser_stub_end;
	g_exc_riser_window.reload_start = in->riser_reload_start;
	g_exc_riser_window.reload_end = in->riser_reload_end;
	g_exc_riser_window.armed = in->riser_armed ? 1u : 0u;
	g_exc_deferred_ee_edge = in->deferred_ee_edge ? 1u : 0u;
	SheepExcExtSetPending(in->ext_pending ? 1 : 0);
	exc_host_irq_input.deassert();
	if (in->host_irq_pending)
		(void)exc_host_irq_input.assert_edge();
	__atomic_store_n(&InterruptFlags, in->interrupt_flags, __ATOMIC_RELEASE);
	g_nw_kdp = in->nw_kdp;
	__atomic_store_n(&g_nw_live_irp, in->nw_live_irp, __ATOMIC_RELEASE);
}

extern "C" int ss_ppc_cpu_execute_depth(void)
{
	NsCpuRef cpu;
	return cpu ? cpu->current_execute_depth() : 0;
}

extern "C" void ss_ppc_cpu_set_preexec_resave(bool active)
{
	powerpc_cpu::ss_snapshot_set_preexec_resave(active);
}

extern "C" uint32_t ss_ppc_cpu_current_pc(void)
{
	NsCpuRef cpu;
	return cpu ? cpu->get_register(powerpc_registers::PC).i : 0u;
}

extern "C" bool ss_ppc_cpu_capture_struct(SsPpcCpuSnapshot *out)
{
	NsCpuRef cpu;
	if (!cpu || !out)
		return false;
	/* Refuse capture inside an active HLE handler scope or nested execute(). */
	if (ns_xlate_hle_scope != 0u)
		return false;
	if (!cpu->ss_snapshot_capture_cpu(out))
		return false;

	if (VirtClockReady(&g_virt_clock)) {
		const uint64_t tb = VirtClockTB(&g_virt_clock);
		out->tbl = (uint32_t)(tb & 0xffffffffu);
		out->tbu = (uint32_t)(tb >> 32);
		out->dec = VirtClockReadDEC(&g_virt_clock);
	}
	ss_capture_exc_into(&out->exc);

	/* When vm_sleep_set(true) kicked SPCFLAG_CPU_TRIGGER_INTERRUPT solely to
	 * park at check_spcflags() with no actual pending async interrupt or
	 * deferred edge, strip that synthetic wake bit so restore begins cleanly. */
	const bool any_async_pending =
		out->exc.dec_pending != 0u ||
		out->exc.ext_pending != 0u ||
		out->exc.host_irq_pending != 0u ||
		out->exc.deferred_ee_edge != 0u ||
		out->exc.wp3_exact_msr_poll_pending != 0u ||
		out->exc.interrupt_flags != 0u;
	if (!any_async_pending && out->spcflags == SS_PPC_SPCFLAGS_TRIGGER_INTERRUPT)
		out->spcflags = 0u;

	return ss_snapshot_cpu_validate(out);
}

extern "C" bool ss_ppc_cpu_restore_struct(const SsPpcCpuSnapshot *in)
{
	NsCpuRef cpu;
	if (!cpu || !in || !ss_snapshot_cpu_validate(in))
		return false;
	if (!cpu->ss_snapshot_restore_cpu(in))
		return false;

	if (VirtClockReady(&g_virt_clock)) {
		VirtClockWriteTBU(&g_virt_clock, in->tbu);
		VirtClockWriteTBL(&g_virt_clock, in->tbl);
		/* Reset prior-write counter so restoring a negative DEC value never
		 * fires a synthetic 0->1 write_edge; then restore exact arm/pending. */
		g_virt_clock.mtspr_dec_writes = 0;
		VirtClockWriteDEC(&g_virt_clock, in->dec);
		if (!in->exc.dec_armed) {
			const uint64_t arm = __atomic_load_n(&g_virt_clock.dec_arm_word,
			                                     __ATOMIC_ACQUIRE);
			__atomic_store_n(&g_virt_clock.dec_arm_word, arm & ~UINT64_C(1),
			                 __ATOMIC_RELEASE);
		}
		if (in->exc.dec_pending)
			__atomic_store_n(&g_virt_clock.dec_pending, 1u, __ATOMIC_RELEASE);
		else
			VirtClockClearDECPending(&g_virt_clock);
	}
	ss_restore_exc_from(&in->exc);

	if (ns_xlate_armed)
		ns_xlate_flush("snapshot-restore");
	return true;
}

extern "C" bool ss_ppc_cpu_save(uint8_t *buf, size_t cap, size_t *out_len)
{
	SsPpcCpuSnapshot snap;
	if (!ss_ppc_cpu_capture_struct(&snap))
		return false;
	return ss_snapshot_cpu_encode(&snap, buf, cap, out_len);
}

extern "C" bool ss_ppc_cpu_load(const uint8_t *buf, size_t len)
{
	SsPpcCpuSnapshot snap;
	if (!ss_snapshot_cpu_decode(buf, len, &snap))
		return false;
	return ss_ppc_cpu_restore_struct(&snap);
}

extern "C" bool ss_exc_save(uint8_t *buf, size_t cap, size_t *out_len)
{
	SsExcCoreSnapshot snap;
	memset(&snap, 0, sizeof(snap));
	ss_capture_exc_into(&snap);
	return ss_snapshot_exc_encode(&snap, buf, cap, out_len);
}

extern "C" bool ss_exc_load(const uint8_t *buf, size_t len)
{
	SsExcCoreSnapshot snap;
	if (!ss_snapshot_exc_decode(buf, len, &snap))
		return false;
	ss_restore_exc_from(&snap);
	if (VirtClockReady(&g_virt_clock)) {
		if (!snap.dec_armed) {
			const uint64_t arm = __atomic_load_n(&g_virt_clock.dec_arm_word,
			                                     __ATOMIC_ACQUIRE);
			__atomic_store_n(&g_virt_clock.dec_arm_word, arm & ~UINT64_C(1),
			                 __ATOMIC_RELEASE);
		}
		if (snap.dec_pending)
			__atomic_store_n(&g_virt_clock.dec_pending, 1u, __ATOMIC_RELEASE);
		else
			VirtClockClearDECPending(&g_virt_clock);
	}
	return true;
}

extern "C" bool ss_mmu_capture_struct(SsMmuSnapshot *out)
{
	if (!out)
		return false;
	paged_mmu_live_t *m = pml_live();
	if (!m || !ss_snapshot_pml_capture(m, out))
		return false;
	out->paged_mmu_active = g_paged_mmu_active ? 1u : 0u;
	out->xlate_requested = ns_xlate_requested ? 1u : 0u;
	out->xlate_armed = ns_xlate_armed ? 1u : 0u;
	return ss_snapshot_mmu_validate(out);
}

extern "C" bool ss_mmu_restore_struct(const SsMmuSnapshot *in)
{
	if (!in || !ss_snapshot_mmu_validate(in))
		return false;
	paged_mmu_live_t *m = pml_live();
	if (!m || !ss_snapshot_pml_restore(m, in))
		return false;
	g_paged_mmu_active = (in->paged_mmu_active != 0u);
	if (in->xlate_armed != 0u && ns_xlate_requested != 0) {
		if (ns_nk_usable_top == 0u && MachineProfileIsNewWorld()) {
			const bool nk_mem_carve = MachineFrontierGate("NS_M18_NK_MEM_CARVE");
			const NewWorldMemoryBounds memory_bounds =
			    NewWorldMemoryBoundsFor(RAMBase, RAMSize, nk_mem_carve);
			ns_nk_usable_top = (uint32)RAMBase + memory_bounds.usable_size;
		}
		NsCpuRef cpu;
		const uint32_t arm_msr = cpu ? cpu->test_msr() : 0u;
		const uint32_t arm_pc = cpu ? (uint32_t)cpu->get_register(powerpc_registers::PC).i : 0u;
		if (!ns_xlate_try_arm(arm_msr, arm_pc, "snapshot-restore"))
			return false;
	} else if (in->xlate_armed == 0u) {
		__atomic_store_n(&ns_xlate_armed, 0u, __ATOMIC_RELEASE);
	}
	/* Flush all cached TLB/JIT-TLB/PA-index entries so post-restore accesses
	 * cold-rebuild directly from the restored HTAB/BAT/SR/MSR state. */
	if (ns_xlate_armed)
		ns_xlate_flush("snapshot-restore");
	{
		NsCpuRef cpu;
		if (cpu)
			cpu->invalidate_cache();
	}
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	ppc_jit_aarch64_flush();
#endif
	return true;
}

extern "C" bool ss_mmu_save(uint8_t *buf, size_t cap, size_t *out_len)
{
	SsMmuSnapshot snap;
	if (!ss_mmu_capture_struct(&snap))
		return false;
	return ss_snapshot_mmu_encode(&snap, buf, cap, out_len);
}

extern "C" bool ss_mmu_load(const uint8_t *buf, size_t len)
{
	SsMmuSnapshot snap;
	if (!ss_snapshot_mmu_decode(buf, len, &snap))
		return false;
	return ss_mmu_restore_struct(&snap);
}

extern "C" bool ss_vm_shadow_capture_struct(SsVmShadowSnapshot *out)
{
	if (!out)
		return false;
	memset(out, 0, sizeof(*out));
	out->active_flag = ns_m18_vm_shadow_active_flag ? 1u : 0u;
	out->publication_generation = ns_m18_vm_shadow_publication_generation;
	out->ea = ns_m18_vm_shadow_geometry.ea;
	out->pa = ns_m18_vm_shadow_geometry.pa;
	out->size = ns_m18_vm_shadow_geometry.size;
	out->union_end = ns_m18_vm_shadow_geometry.union_end;
	out->mode = ns_m18_vm_shadow_geometry.mode;
	out->reserved = ns_m18_vm_shadow_geometry.reserved;
	return ss_snapshot_vm_shadow_validate(out);
}

extern "C" bool ss_vm_shadow_restore_struct(const SsVmShadowSnapshot *in)
{
	if (!in || !ss_snapshot_vm_shadow_validate(in))
		return false;
	/* Never restore a raw host pointer: tail_host_base always resets to 0. */
	NsVmShadowActiveGeometry g = {};
	g.ea = in->ea;
	g.pa = in->pa;
	g.size = in->size;
	g.union_end = in->union_end;
	g.mode = in->mode;
	g.reserved = in->reserved;
	g.tail_host_base = 0u;
	ns_m18_vm_shadow_geometry = g;
	ns_m18_vm_shadow_publication_generation = in->publication_generation;
	ns_m18_vm_shadow_active_flag = in->active_flag ? 1u : 0u;
	ns_m18_vm_shadow_jit_flush_pending = 0u;
	return true;
}

extern "C" bool ss_vm_shadow_save(uint8_t *buf, size_t cap, size_t *out_len)
{
	SsVmShadowSnapshot snap;
	if (!ss_vm_shadow_capture_struct(&snap))
		return false;
	return ss_snapshot_vm_shadow_encode(&snap, buf, cap, out_len);
}

extern "C" bool ss_vm_shadow_load(const uint8_t *buf, size_t len)
{
	SsVmShadowSnapshot snap;
	if (!ss_snapshot_vm_shadow_decode(buf, len, &snap))
		return false;
	return ss_vm_shadow_restore_struct(&snap);
}

uint32 g_ss_restore_kmem_base = 0;
uint32 g_ss_restore_shmem_base = 0;
uint32 g_ss_restore_htab_base = 0;

static uint32_t ss_kernel_area_align(void)
{
#ifdef SHMLBA
	return (uint32_t)SHMLBA;
#else
	return (uint32_t)getpagesize();
#endif
}

static void ss_snapshot_forge_kernel_geometry(uint32_t *kd_base_out, uint32_t *kd_size_out,
                                              uint32_t *sub_kdp_base_out, uint32_t *sub_kdp_size_out)
{
	const uint32_t kd_align = ss_kernel_area_align();
	const uint32_t kd_base = (uint32_t)(KERNEL_DATA_BASE & ~(uintptr)(kd_align - 1u));
	const uint32_t kd_size = ((uint32_t)KERNEL_AREA_SIZE + kd_align - 1u) & ~(kd_align - 1u);
	uint32_t sub_kdp_base = 0u;
	uint32_t sub_kdp_size = 0u;
	if (MachineProfileIsNewWorld()) {
		sub_kdp_base = ((uint32_t)KernelDataAddr & ~0x3FFFu) - 0x8000u;
		sub_kdp_size = 0x8000u;
	}
	if (kd_base_out) *kd_base_out = kd_base;
	if (kd_size_out) *kd_size_out = kd_size;
	if (sub_kdp_base_out) *sub_kdp_base_out = sub_kdp_base;
	if (sub_kdp_size_out) *sub_kdp_size_out = sub_kdp_size;
}

extern "C" bool ss_snapshot_glue_apertures_save(uint8_t *buf, size_t cap, size_t *out_len)
{
	// Version 2 layout:
	//   52-byte header (13 * u32):
	//     version(2), flags, nw_live_kdp, nk_ext_vector_live, kdp_inforec_live_kdp,
	//     irp_redirect_live_irp, edp_redirect_live_edp, processor_info_addr,
	//     ipl_mirror_packed ((last_live << 16) | last_forge),
	//     kd_base, kd_size, sub_kdp_base, sub_kdp_size
	//   followed by:
	//     kd_size bytes from Mac2HostAddr(kd_base) (Forge KDP/EDP shmem segment)
	//     sub_kdp_size bytes from Mac2HostAddr(sub_kdp_base) (NewWorld sub-KDP pool/Hnfo)
	static const size_t kHdrBytes = 52u;
	uint32_t kd_base = 0u, kd_size = 0u, sub_kdp_base = 0u, sub_kdp_size = 0u;
	ss_snapshot_forge_kernel_geometry(&kd_base, &kd_size, &sub_kdp_base, &sub_kdp_size);
	const size_t total_bytes = kHdrBytes + (size_t)kd_size + (size_t)sub_kdp_size;
	if (out_len)
		*out_len = total_bytes;
	if (!buf)
		return true;
	if (cap < total_bytes)
		return false;

	uint32 flags = 0u;
	if (ns_coherent_vmon_active) flags |= (1u << 0);
	if (g_nw_ecb_republish_done) flags |= (1u << 1);
	if (g_nw_hwinfo_publish_done) flags |= (1u << 2);
	if (g_nw_dtbase_done) flags |= (1u << 3);
	if (g_nw_uit_done) flags |= (1u << 4);
	if (g_nw_native_driver_bridge_published) flags |= (1u << 5);
	if (g_ns_lowmem_alias_done) flags |= (1u << 6);
	if (g_ns_irp_alias_done) flags |= (1u << 7);
	if (g_ns_legacy_inforecord_not_applicable) flags |= (1u << 8);
	if (g_ns_processor_info_not_applicable) flags |= (1u << 9);
	if (g_ns_lowmem_zero_latched) flags |= (1u << 10);
#if defined(__APPLE__)
	if (ns_m18_legacy_inforecord_aliased) flags |= (1u << 11);
#endif
	if (g_ns_processor_info_published) flags |= (1u << 12);
#if defined(__APPLE__)
	if (ns_m18_sysinfo_published) flags |= (1u << 13);
#endif
	if (g_ns_context_alias_topup_done) flags |= (1u << 14);
	if (g_ns_forge_topup_done) flags |= (1u << 15);
	{
		const uint32 vm_coord_enc =
		    (g_ns_vm_page_coord_state == 0) ? 1u :
		    ((g_ns_vm_page_coord_state == 1) ? 2u : 0u);
		flags |= (vm_coord_enc << 16);
	}

	const uint32_t ipl_mirror_packed =
	    (((uint32_t)g_ns_ipl_mirror_last_live) << 16) |
	    (uint32_t)g_ns_ipl_mirror_last_forge;

	size_t pos = 0;
	ss_snap_put_u32(buf, &pos, 2u);
	ss_snap_put_u32(buf, &pos, flags);
	ss_snap_put_u32(buf, &pos, g_nw_live_kdp);
	ss_snap_put_u32(buf, &pos, g_nk_ext_vector_live);
	ss_snap_put_u32(buf, &pos, ns_kdp_inforec_alias_live_kdp);
	ss_snap_put_u32(buf, &pos, ns_irp_redirect_live_irp);
	ss_snap_put_u32(buf, &pos, ns_edp_redirect_live_edp);
	ss_snap_put_u32(buf, &pos, g_ns_trampoline_processor_info);
	ss_snap_put_u32(buf, &pos, ipl_mirror_packed);
	ss_snap_put_u32(buf, &pos, kd_base);
	ss_snap_put_u32(buf, &pos, kd_size);
	ss_snap_put_u32(buf, &pos, sub_kdp_base);
	ss_snap_put_u32(buf, &pos, sub_kdp_size);
	if (kd_size > 0u) {
		memcpy(buf + pos, Mac2HostAddr(kd_base), kd_size);
		pos += kd_size;
	}
	if (sub_kdp_size > 0u) {
		memcpy(buf + pos, Mac2HostAddr(sub_kdp_base), sub_kdp_size);
		pos += sub_kdp_size;
	}
	return pos == total_bytes;
}

extern "C" void ns_m18_bat_arena_notify_bat(uint32 spr, uint32 val);

/* Snapshot restore of the NanoKernel identity (nk_kdp_identity.h).  The
 * snapshot does not carry the identity as such; it carries g_nw_live_kdp, which
 * the EXT-vector publication seam set from ns_nk_live_kdp_base() -- i.e. from
 * the identity -- once the kernel published its vectors.  That is the
 * authoritative source: the restored SDR1 may belong to a foreign context (a
 * snapshot taken while Virtual PC had its HTAB installed) and cannot name
 * Mac OS's KDP.  A snapshot taken before that publication (live_kdp == 0) falls
 * back to the restored SDR1, i.e. the pre-identity derivation; such a snapshot
 * taken inside a foreign context is UNMEASURED.  g_nw_live_kdp is a one-shot
 * (set once at the EXT publication) and does not follow a later relocation, so
 * when it disagrees with the restored SDR1's derived KDP the restored SPRG0 --
 * the kernel's own pointer -- picks between them.  Runs once per restore: the
 * runtime calls it before ss_mmu_load, and the aperture loader skips its own
 * call when that already happened. */
extern "C" void ss_snapshot_reset_glue_state(void)
{
	g_ss_nk_identity_seeded = false;
}

extern "C" void ss_snapshot_seed_nk_identity(uint32_t live_kdp)
{
	NsCpuRef cpu;
	if (!cpu)
		return;
	g_ss_nk_identity_seeded = true;
	NsNkKdpIdentity &id = ns_nk_kdp_identity_state();
	ns_nk_identity_reset_boot(id);
	const uint32_t sdr1 = cpu->sdr1_reg();
	const uint32_t sprg0 = cpu->test_sprg(0);
	const uint32_t published = (live_kdp != 0 && live_kdp != (uint32_t)KernelDataAddr)
		? live_kdp : 0u;
	const uint32_t derived = ns_nk_kdp_derive(sdr1);
	uint32_t kdp = 0;
	const char *from = "restored-sdr1";
	if (published && derived && published != derived) {
		if (sprg0 == derived) {
			kdp = derived; from = "restored-sdr1(sprg0-names-it;published-stale)";
		} else if (sprg0 == published) {
			kdp = published; from = "published-live-kdp(sprg0-names-it)";
		} else {
			kdp = published; from = "published-live-kdp(sprg0-names-neither)";
		}
	} else if (published) {
		kdp = published; from = "published-live-kdp";
	} else {
		kdp = derived;
		from = live_kdp ? "restored-sdr1(published-was-forge)" : "restored-sdr1";
	}
	if (!ns_nk_kdp_geometry_ok(kdp, (uint32_t)RAMBase, (uint32_t)RAMSize)) {
		fprintf(stderr, "[NK-KDP] SNAPSHOT identity=none live_kdp=%08x sdr1=%08x sprg0=%08x "
		        "-- pre-identity derivation\n", live_kdp, sdr1, sprg0);
		return;
	}
	ns_nk_identity_seed(id, kdp, sdr1, sprg0, NS_NK_ID_SRC_SNAPSHOT);
	fprintf(stderr, "[NK-KDP] SNAPSHOT identity_kdp=%08x from=%s published=%08x sdr1=%08x "
	        "sprg0=%08x kernel_context=%u corroborated=%u gen=%u\n", kdp, from, live_kdp,
	        sdr1, sprg0, id.foreign_active ? 0u : 1u, id.corroborated, id.generation);
}

extern "C" void ss_snapshot_glue_seed_nk_identity(const uint8_t *buf, size_t len)
{
	size_t pos = 0;
	uint32 ver = 0, flags = 0, live_kdp = 0;
	if (!buf || !ss_snap_get_u32(buf, len, &pos, &ver) || ver != 2u ||
	    !ss_snap_get_u32(buf, len, &pos, &flags) ||
	    !ss_snap_get_u32(buf, len, &pos, &live_kdp))
		live_kdp = 0;
	ss_snapshot_seed_nk_identity(live_kdp);
}

static bool ss_snapshot_guest_ram_page_valid(uint32_t addr,
                                             uint32_t pre_bytes,
                                             uint32_t post_bytes)
{
	if (addr == 0u || (addr & 0xfffu) != 0u)
		return false;
	const uint64_t ram_lo = (uint64_t)(uint32_t)RAMBase;
	const uint64_t ram_hi = ram_lo + (uint64_t)(uint32_t)RAMSize;
	const uint64_t addr64 = (uint64_t)addr;
	if (ram_hi <= ram_lo ||
	    addr64 < ram_lo + (uint64_t)pre_bytes ||
	    addr64 + (uint64_t)post_bytes > ram_hi) {
		return false;
	}
	return true;
}

extern "C" bool ss_snapshot_glue_apertures_load(const uint8_t *buf, size_t len)
{
	static const size_t kHdrBytes = 52u;
	if (!buf || len < kHdrBytes)
		return false;
	size_t pos = 0;
	uint32 ver = 0, flags = 0, live_kdp = 0, ext_vec = 0;
	uint32 kdp_inforec_kdp = 0, irp_live = 0, edp_live = 0, proc_info = 0;
	uint32 ipl_mirror_packed = 0, kd_base = 0, kd_size = 0, sub_kdp_base = 0, sub_kdp_size = 0;
	if (!ss_snap_get_u32(buf, len, &pos, &ver) || ver != 2u ||
	    !ss_snap_get_u32(buf, len, &pos, &flags) ||
	    !ss_snap_get_u32(buf, len, &pos, &live_kdp) ||
	    !ss_snap_get_u32(buf, len, &pos, &ext_vec) ||
	    !ss_snap_get_u32(buf, len, &pos, &kdp_inforec_kdp) ||
	    !ss_snap_get_u32(buf, len, &pos, &irp_live) ||
	    !ss_snap_get_u32(buf, len, &pos, &edp_live) ||
	    !ss_snap_get_u32(buf, len, &pos, &proc_info) ||
	    !ss_snap_get_u32(buf, len, &pos, &ipl_mirror_packed) ||
	    !ss_snap_get_u32(buf, len, &pos, &kd_base) ||
	    !ss_snap_get_u32(buf, len, &pos, &kd_size) ||
	    !ss_snap_get_u32(buf, len, &pos, &sub_kdp_base) ||
	    !ss_snap_get_u32(buf, len, &pos, &sub_kdp_size)) {
		return false;
	}

	uint32_t expected_kd_base = 0u, expected_kd_size = 0u;
	uint32_t expected_sub_kdp_base = 0u, expected_sub_kdp_size = 0u;
	ss_snapshot_forge_kernel_geometry(&expected_kd_base, &expected_kd_size,
	                                  &expected_sub_kdp_base, &expected_sub_kdp_size);
	if (kd_base != expected_kd_base || kd_size != expected_kd_size ||
	    sub_kdp_base != expected_sub_kdp_base || sub_kdp_size != expected_sub_kdp_size ||
	    len != kHdrBytes + (size_t)kd_size + (size_t)sub_kdp_size) {
		return false;
	}

	// Validate all restored guest physical aperture pages atomically before
	// mutating any global state or constructing host pointers via VMBaseDiff.
	if ((live_kdp != 0u &&
	     !ss_snapshot_guest_ram_page_valid(live_kdp, 0x1000u, 0x1000u)) ||
	    (kdp_inforec_kdp != 0u &&
	     !ss_snapshot_guest_ram_page_valid(kdp_inforec_kdp, 0x1000u, 0x1000u)) ||
	    (irp_live != 0u &&
	     !ns_irp_redirect_live_pa_valid(irp_live, (uint32_t)RAMBase, (uint32_t)RAMSize)) ||
	    (edp_live != 0u &&
	     (edp_live == (uint32_t)NS_EDP_REDIRECT_FORGE_EDP ||
	      !ss_snapshot_guest_ram_page_valid(edp_live, 0u, NS_EDP_REDIRECT_PAGE)))) {
		return false;
	}

	g_nw_live_kdp = live_kdp;
	g_nk_ext_vector_live = ext_vec;
	if (!g_ss_nk_identity_seeded)   /* the runtime seeds before ss_mmu_load */
		ss_snapshot_seed_nk_identity(live_kdp);
	ns_coherent_vmon_active = (flags & (1u << 0)) != 0;
	g_nw_ecb_republish_done = (flags & (1u << 1)) != 0;
	g_nw_hwinfo_publish_done = (flags & (1u << 2)) != 0;
	g_nw_dtbase_done = (flags & (1u << 3)) != 0;
	g_nw_uit_done = (flags & (1u << 4)) != 0;
	g_nw_native_driver_bridge_published = (flags & (1u << 5)) != 0;
	g_ns_lowmem_alias_done = (flags & (1u << 6)) != 0;
	g_ns_irp_alias_done = (flags & (1u << 7)) != 0;
	g_ns_legacy_inforecord_not_applicable = (flags & (1u << 8)) != 0;
	g_ns_processor_info_not_applicable = (flags & (1u << 9)) != 0;
	g_ns_lowmem_zero_latched = (flags & (1u << 10)) != 0;
#if defined(__APPLE__)
	ns_m18_legacy_inforecord_aliased = (flags & (1u << 11)) != 0;
#endif
	g_ns_processor_info_published = (flags & (1u << 12)) != 0;
#if defined(__APPLE__)
	ns_m18_sysinfo_published = (flags & (1u << 13)) != 0;
#endif
	g_ns_context_alias_topup_done = (flags & (1u << 14)) != 0;
	g_ns_forge_topup_done = (flags & (1u << 15)) != 0;
	{
		const uint32 vm_coord_enc = (flags >> 16) & 3u;
		g_ns_vm_page_coord_state =
		    (vm_coord_enc == 1u) ? 0 : ((vm_coord_enc == 2u) ? 1 : -1);
	}
	g_ns_trampoline_processor_info = proc_info;
	g_ns_ipl_mirror_last_live = (uint16)((ipl_mirror_packed >> 16) & 0xffffu);
	g_ns_ipl_mirror_last_forge = (uint16)(ipl_mirror_packed & 0xffffu);

	const uint8_t *kd_bytes = buf + pos;
	pos += kd_size;
	const uint8_t *sub_kdp_bytes = buf + pos;
	pos += sub_kdp_size;

	NsCpuRef cpu;
	if (MachineProfileIsNewWorld() && cpu) {
		// 1. Re-notify non-identity DBAT host VM aliases (DBAT0L..DBAT3U -> SPR 536..543;
		//    send lower before upper per pair so s_bat[batl] is ready when upper fires)
		for (int p = 0; p < 4; ++p) {
			ns_m18_bat_arena_notify_bat(537u + (uint32)(2 * p), cpu->bat_reg(8 + 2 * p + 1));
			ns_m18_bat_arena_notify_bat(536u + (uint32)(2 * p), cpu->bat_reg(8 + 2 * p));
		}

		// 2. Propagate restore-phase kernel regions (sub-KDP, HTAB, pgdesc) into NATMEM_EMU
		//    BEFORE copying restored sub-KDP bytes so both NATMEM and NATMEM_EMU see them.
		if (ns_m18_natmem_emu_base) {
			if (g_ss_restore_kmem_base && g_ss_restore_shmem_base > g_ss_restore_kmem_base)
				ns_m18_natmem_emu_topup(g_ss_restore_kmem_base, g_ss_restore_shmem_base);
			if (g_ss_restore_htab_base)
				ns_m18_natmem_emu_topup(g_ss_restore_htab_base, g_ss_restore_htab_base + 0x10000u);
		}

		// 3. Restore Forge kernel_area (KERNEL_DATA_BASE shmem, aliased across NATMEM,
		//    KERNEL_DATA2_BASE, and NATMEM_EMU) and sub_kdp BEFORE re-arming IRP/EDP aliases.
		if (kd_size > 0u)
			memcpy(Mac2HostAddr(kd_base), kd_bytes, kd_size);
		if (sub_kdp_size > 0u)
			memcpy(Mac2HostAddr(sub_kdp_base), sub_kdp_bytes, sub_kdp_size);

		// 4. Re-establish DTBASE-APERTURE (0x64000000 <- 0x01000000 in NATMEM & NATMEM_EMU)
		if (MachineFrontierGate("NS_M18_DTBASE_PROPAGATE")) {
			const uint32 tree_logical = 0x01000000u;
			const uint32 dtb_phys = 0x64000000u;
			const uint32 dtb_size = MachineEnvFlag("NS_M18_DT_MIRROR_FULL") ? 0x00080000u : 0x00040000u;
#if defined(__APPLE__)
			mach_vm_address_t src = (mach_vm_address_t)(uintptr_t)Mac2HostAddr(tree_logical);
			{
				mach_vm_address_t dst = (mach_vm_address_t)(uintptr_t)Mac2HostAddr(dtb_phys);
				vm_prot_t cur = 0, mx = 0;
				(void)mach_vm_remap(mach_task_self(), &dst, dtb_size, 0,
				                    VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(),
				                    src, FALSE, &cur, &mx, VM_INHERIT_NONE);
			}
			if (ns_m18_natmem_emu_base) {
				mach_vm_address_t dst = (mach_vm_address_t)(ns_m18_natmem_emu_base + dtb_phys);
				vm_prot_t cur = 0, mx = 0;
				(void)mach_vm_remap(mach_task_self(), &dst, dtb_size, 0,
				                    VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(),
				                    src, FALSE, &cur, &mx, VM_INHERIT_NONE);
			}
#endif
		}

		// 5. Re-arm lowmem alias, IRP redirect/alias, KDP InfoRecord alias, and EDP one-page redirect
		if ((flags & (1u << 6)) != 0) {
			g_ns_lowmem_alias_done = false;
			ns_m18_lowmem_alias(true);
		}
		if (((flags & (1u << 7)) != 0 || irp_live != 0) && ns_m18_irp_alias_enabled()) {
			g_ns_irp_alias_done = false;
			ns_irp_redirect_live_irp = 0;
			ns_irp_redirect_note_reset();
			if (ReadMacInt32(0x68ffefd0u) == 0u) {
				WriteMacInt32(0x68ffefd0u, NS_IRP_REDIRECT_FORGE_BASE + 0xf00u);
			}
			ns_m18_irp_alias(cpu->sdr1_reg());
		}
		ns_kdp_inforec_alias_live_kdp = kdp_inforec_kdp;
		if (edp_live != 0) {
			if (ns_wp3_edp_one_page())
				ns_edp_redirect_arm_stage6();
			uint8 *live_host = (uint8 *)(VMBaseDiff + (uintptr)edp_live);
			uint8 *forge_host = Mac2HostAddr(0x68fff000u);
			uint8 *forge_emu_host = ns_m18_natmem_emu_base
			    ? (uint8 *)(uintptr_t)(ns_m18_natmem_emu_base + 0x68fff000u)
			    : NULL;
			ns_edp_redirect_restore_active(edp_live, (uint64_t)VMBaseDiff, live_host, forge_host,
			                               forge_emu_host, ns_m18_vm_shadow_active_flag != 0);
		}

		ns_xlate_edp_route_changed();
		if (ns_xlate_armed)
			ns_xlate_flush("snapshot-restore");
		cpu->invalidate_cache();
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
		ppc_jit_aarch64_flush();
#endif
	} else if (kd_size > 0u) {
		memcpy(Mac2HostAddr(kd_base), kd_bytes, kd_size);
	}
	return true;
}
