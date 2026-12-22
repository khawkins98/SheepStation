// Guest UI introspection (Backend A) — read-only host-side walk of the classic Mac OS
// Toolbox structures. Serviced from the idle hook. See
// docs/archive/2026-06/superpowers/specs/2026-06-06-guest-ui-introspection-design.md
#ifndef UI_INTROSPECT_H
#define UI_INTROSPECT_H

#include "sysdeps.h"
#include "cpu_emulation.h"   // RAMBase/RAMSize here; ReadMacInt*/Mac2HostAddr for includers (Backend A)
#include "guest_ptr_bounds.h"   // pure bounds logic, standalone-testable (guest_ptr_bounds_test.cpp)
#include <cstdint>
#include <string>
#include <vector>
#include "ui_foreground.h"

#if defined(EMULATED_PPC) && EMULATED_PPC
extern "C" volatile uint32_t ns_xlate_armed __attribute__((weak));
extern "C" volatile uint32_t ns_xlate_hle_scope __attribute__((weak));
extern "C" int ns_xlate_host_thread_pa(uint32_t ea, uint32_t *pa) __attribute__((weak));
extern "C" int pml_live_data_translation_on(void) __attribute__((weak));
extern "C" uint8_t *vm_guest_buffer_host_access_ex(uint32_t addr, uint32_t len, int access,
    int *out_reason, uint32_t *out_pa, int *out_arch) __attribute__((weak));

// Probe whether the single guest byte at logical `a` is backed under active VM without
// calling ns_hle_guest_span_access() (so speculative pointer checks never increment
// [HLE-GUEST-SPAN] refused= counters).
// - Coherent VM-on (ns_xlate_armed != 0): inside ns_xlate_hle_scope on the CPU thread,
//   vm_guest_buffer_host_access_ex() resolves < RAMSize, >= RAMSize, ROM, and SheepMem;
//   off-scope or on the tick thread (disk_repair.cpp), ns_xlate_host_thread_pa() is
//   thread-safe against FlatPageList/arch state.
// - Routed VM-on (ns_xlate_armed == 0, pml_live_data_translation_on() != 0): consult
//   vm_guest_buffer_host_access_ex().
// - VM-off: *vm_active_out = false; caller falls back to physical RAM bounds.
static inline bool ns_ui_guest_byte_ok(uint32_t a, bool *vm_active_out)
{
	if (&ns_xlate_armed != nullptr && ns_xlate_armed != 0) {
		*vm_active_out = true;
		if (&ns_xlate_hle_scope != nullptr && ns_xlate_hle_scope != 0 &&
		    vm_guest_buffer_host_access_ex != nullptr) {
			return vm_guest_buffer_host_access_ex(a, 1, 1 /*VMGB_ACCESS_READ*/,
			                                      nullptr, nullptr, nullptr) != nullptr;
		}
		if (ns_xlate_host_thread_pa != nullptr) {
			uint32_t pa = 0;
			return ns_xlate_host_thread_pa(a, &pa) >= 0;
		}
		return false;
	}
	if (&pml_live_data_translation_on != nullptr &&
	    pml_live_data_translation_on != nullptr &&
	    pml_live_data_translation_on() != 0 &&
	    vm_guest_buffer_host_access_ex != nullptr) {
		*vm_active_out = true;
		return vm_guest_buffer_host_access_ex(a, 1, 1 /*VMGB_ACCESS_READ*/,
		                                      nullptr, nullptr, nullptr) != nullptr;
	}
	*vm_active_out = false;
	return false;
}
#else
static inline bool ns_ui_guest_byte_ok(uint32_t, bool *vm_active_out)
{
	*vm_active_out = false;
	return false;
}
#endif

// Is `a` a guest pointer we can safely dereference? Valid Mac pointers/handles are even-aligned
// and backed in mapped Mac RAM or active paged guest VM ([0x100, ...)). This validates only the
// single byte AT `a` — for a multi-byte read, pair this with extent/wrap checks (e.g.
// ui_extent_ok) or fallible ui_read_span() reads; guest_ptr_ok/guest_range_ok do not own extent
// checking themselves. (Shared with emul_op.cpp and disk_repair.cpp.)
static inline bool guest_ptr_ok(uint32 a)
{
	if ((a & 1u) != 0 || a < 0x100u) return false;
	bool vm_active = false;
	const bool mapped = ns_ui_guest_byte_ok(a, &vm_active);
	return ::guest_ptr_ok_vm(a, RAMBase, RAMSize, vm_active, mapped);
}

// Is the guest BYTE at `a` backed in mapped Mac RAM or active paged guest VM? Range-only (no
// even-alignment requirement): for the END of an extent (title/item string's last byte), which
// legitimately lands on an ODD address.
static inline bool guest_range_ok(uint32 a)
{
	if (a < 0x100u) return false;
	bool vm_active = false;
	const bool mapped = ns_ui_guest_byte_ok(a, &vm_active);
	return ::guest_range_ok_vm(a, RAMBase, RAMSize, vm_active, mapped);
}

// Called from the idle hook (OP_IDLE_TIME). No-op unless NS_UI_DUMP_DIR is set and a request
// file is present; otherwise polls/services one UI-snapshot request.
// A query callback is supplied only at the EMUL_OP idle seam. The ordinary
// serializer/RPC has no callback and never executes guest code.
using UIProcessCensus = std::string (*)(const std::string &nonce);
using UIForegroundSnapshot = ns_ui_foreground::Capture (*)(const ns_ui_foreground::Serializer &);
using UIDialogText = std::string (*)(uint32_t, const std::vector<unsigned> &, const std::string &);
extern void ui_introspect_service(UIProcessCensus census = nullptr,
                                 UIForegroundSnapshot foreground = nullptr,
                                 UIDialogText dialog_text = nullptr);

// C2.0 RPC: get a JSON snapshot of guest UI state (direct offline serialization;
// preserved for unit tests without a running CPU thread).
extern "C" void ns_ui_snapshot_json(char *buf, int bufsz);

// CPU-thread atomic mailbox transport for live RPC_METHOD_UI_SNAPSHOT calls:
// zero idle cost, unbounded std::string JSON output, optional caller nonce or
// JSON options ("ownership":"foreground-v1", "processes":"census-v1",
// "dialogText":"static-v1", "contractPhase":"wp3-stage1-v1"), and safe
// timeout/abandonment handling. Plain snapshots default to 1000 ms (check_spcflags);
// optioned queries requiring OP_IDLE_TIME post-READY default to 3500 ms and
// require explicit environment arming (default-off).
namespace ns_ui_snapshot { struct Mailbox; }
using UISnapshotWakeHook = bool (*)(void);
extern void ns_ui_snapshot_set_wake_hook(UISnapshotWakeHook hook);
extern uint32_t ns_ui_snapshot_rpc_default_timeout_ms(const std::string &caller_arg);
extern std::string ns_ui_snapshot_rpc(const std::string &caller_arg,
                                      uint32_t timeout_ms = 0);
extern "C" int ns_ui_snapshot_mailbox_pending(void);
extern "C" void ns_ui_snapshot_mailbox_service(void);
extern void ns_ui_snapshot_mailbox_service_idle(UIProcessCensus census = nullptr,
                                                UIForegroundSnapshot foreground = nullptr,
                                                UIDialogText dialog_text = nullptr);
extern ns_ui_snapshot::Mailbox &ns_ui_snapshot_mailbox_for_test(void);

struct SeamlessMaskStats;
extern bool ns_seamless_collect_mask(int width, int height,
                                     std::vector<uint8_t> *out_mask,
                                     uint64_t *out_version,
                                     SeamlessMaskStats *out_stats);

#endif // UI_INTROSPECT_H
