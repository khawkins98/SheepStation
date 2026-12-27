/*
 *  rpc_server.h - Emulator control-plane RPC server interface
 */

#ifndef RPC_SERVER_H
#define RPC_SERVER_H

#include <stddef.h>
#include <stdint.h>

#include "rpc.h"

extern rpc_connection_t *ns_rpc_server;

void ns_rpc_init_server(void);
void ns_rpc_exit_server(void);

// Thread-safe reverse event emitters (SDL3/main/redraw -> subscribed Tauri
// event-stream peer). No-op when the server is stopped or no peer subscribed.
// ns_rpc_emit_close_requested and ns_rpc_emit_guest_menu_action return true
// iff queued to >= 1 active EventSubscriber.
bool ns_rpc_emit_close_requested(void);
void ns_rpc_emit_resize_requested(int width, int height);
void ns_rpc_emit_files_dropped(const char *const *paths, size_t count);
void ns_rpc_emit_focus_changed(bool focused);
void ns_rpc_emit_menu_action(const char *action);
bool ns_rpc_emit_guest_menu_action(const char *action);
void ns_rpc_emit_user_input_observed(const char *kind);
void ns_rpc_emit_sleep_state(bool sleeping);
void ns_rpc_emit_hang_state(bool hanging, const char *reason);
void ns_rpc_emit_guest_ready(uint32_t ticks);
void ns_rpc_set_guest_ready(bool ready);
bool ns_rpc_has_event_subscriber(void);
bool ns_rpc_emit_guest_settings_action(const char *kind, const char *target, int value_tristate, const char *value_str);

#ifdef __cplusplus
extern "C" {
#endif
void ns_rpc_schedule_guest_hibernate(uint32_t delay_ms);
void ns_rpc_gesture_notify_restart(void);
typedef void (*ns_rpc_usb_gesture_obs_fn)(bool *usb_configured,
                                          uint64_t *reports_sent,
                                          bool *has_pending,
                                          bool *direct_pointer_active);
void ns_rpc_register_usb_gesture_obs_hook(ns_rpc_usb_gesture_obs_fn fn);
#ifdef __cplusplus
}
#endif

int ns_runtime_optical_insert(const char *path, char *status, size_t status_size);
int ns_runtime_optical_eject(char *status, size_t status_size);

struct NSConsoleStatsSnapshot {
	uint64_t system_reads;
	uint64_t system_writes;
	uint64_t exchange_reads;
	uint64_t exchange_writes;
	uint64_t shared_optical_reads;
	uint64_t standalone_optical_reads;
	uint64_t shared_guest_ejects;
	uint64_t standalone_guest_ejects;
};
void ns_console_get_stats_snapshot(NSConsoleStatsSnapshot *out);

struct NSAtiHostdataRpcSnapshot {
	uint64_t observed, invalid, considered, accepted, rejected, sink_rejected;
	uint64_t readback, readback_mismatch, bytes_changed, mismatched_bytes;
};
void ns_ati_hostdata_rpc_snapshot(NSAtiHostdataRpcSnapshot *snapshot);

uint32_t ns_rpc_guest_lowmem_aperture_size(void);
bool ns_rpc_wave1_dr_alias_mapped(void);

int ns_process_cpu_percent(void);
int ns_sample_process_cpu_percent(void);

#endif /* RPC_SERVER_H */
