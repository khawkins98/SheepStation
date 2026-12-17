/*
 *  rpc.h - Remote Procedure Calls
 *
 *  Basilisk II (C) 1997-2008 Christian Bauer
 *  Contributed by Gwenole Beauchesne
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

#ifndef RPC_H
#define RPC_H

// Error Types
enum {
  RPC_ERROR_NO_ERROR					= 0,
  RPC_ERROR_GENERIC						= -1000,
  RPC_ERROR_ERRNO_SET					= -1001,
  RPC_ERROR_NO_MEMORY					= -1002,
  RPC_ERROR_CONNECTION_NULL				= -1003,
  RPC_ERROR_CONNECTION_TYPE_MISMATCH	= -1004,
  RPC_ERROR_MESSAGE_TRUNCATED			= -1005,
  RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH	= -1006,
  RPC_ERROR_MESSAGE_ARGUMENT_UNKNOWN	= -1007,
};

// Connection Handling
typedef struct rpc_connection_t rpc_connection_t;
extern rpc_connection_t *rpc_init_server(const char *ident);
extern rpc_connection_t *rpc_init_client(const char *ident);
extern const char *rpc_connection_socket_path(const rpc_connection_t *connection);
extern int rpc_exit(rpc_connection_t *connection);
extern int rpc_listen_socket(rpc_connection_t *connection);
extern int rpc_listen_socket_nb(rpc_connection_t *connection);
// Drop only the accepted peer while retaining the listening endpoint. This is
// used after a timed-out client closes an untagged stream; accepting a fresh
// connection is safer than decoding its late frame as the next call's reply.
extern int rpc_disconnect_peer(rpc_connection_t *connection);
// Multi-peer primitives for poll()-driven servers: accept non-blocking peers
// that inherit the server's callback table, inspect their fds, and close each
// peer independently without tearing down the listening socket.
extern int rpc_server_fd(rpc_connection_t *connection);
extern int rpc_connection_fd(rpc_connection_t *connection);
extern rpc_connection_t *rpc_accept_peer_nb(rpc_connection_t *server);
extern int rpc_close_peer(rpc_connection_t *peer);
extern int rpc_listen(rpc_connection_t *connection);
extern int rpc_dispatch(rpc_connection_t *connection);
extern int rpc_wait_dispatch(rpc_connection_t *connection, int timeout);
extern int rpc_connection_busy(rpc_connection_t *connection);

// Message Passing
enum {
  RPC_TYPE_INVALID						=  0,
  RPC_TYPE_CHAR							= -2000,
  RPC_TYPE_BOOLEAN						= -2001,
  RPC_TYPE_INT32						= -2002,
  RPC_TYPE_UINT32						= -2003,
  RPC_TYPE_STRING						= -2004,
  RPC_TYPE_ARRAY						= -2005,
};
typedef struct rpc_message_t rpc_message_t;
extern int rpc_message_send_char(rpc_message_t *message, char c);
extern int rpc_message_send_int32(rpc_message_t *message, int32_t value);
extern int rpc_message_send_uint32(rpc_message_t *message, uint32_t value);
extern int rpc_message_send_string(rpc_message_t *message, const char *str);
extern int rpc_message_send_bytes(rpc_message_t *message, unsigned char *bytes, int count);
extern int rpc_message_recv_char(rpc_message_t *message, char *ret);
extern int rpc_message_recv_int32(rpc_message_t *message, int32_t *ret);
extern int rpc_message_recv_uint32(rpc_message_t *message, uint32_t *ret);
extern int rpc_message_recv_string(rpc_message_t *message, char **ret);
extern int rpc_message_recv_bytes(rpc_message_t *message, unsigned char *bytes, int count);
typedef int (*rpc_message_callback_t)(rpc_message_t *message, void *p_value);
typedef struct {
  int id;
  int size;
  rpc_message_callback_t send_callback;
  rpc_message_callback_t recv_callback;
} rpc_message_descriptor_t;
extern int rpc_message_add_callbacks(const rpc_message_descriptor_t *descs, int n_descs);

// Method Callbacks Handling
typedef int (*rpc_method_callback_t)(rpc_connection_t *connection);
typedef struct {
  int id;
  rpc_method_callback_t callback;
} rpc_method_descriptor_t;
extern int rpc_method_add_callbacks(rpc_connection_t *connection, const rpc_method_descriptor_t *descs, int n_descs);
extern int rpc_method_remove_callback_id(rpc_connection_t *connection, int id);
extern int rpc_method_remove_callbacks(rpc_connection_t *connection, const rpc_method_descriptor_t *descs, int n_descs);
// Per-dispatch peer authorization hook; returning <= 0 sends RPC_MESSAGE_FAILURE
// and aborts dispatch with RPC_ERROR_GENERIC before any method callback runs.
typedef int (*rpc_peer_authorize_callback_t)(rpc_connection_t *connection);
extern int rpc_set_peer_authorize_callback(rpc_connection_t *connection, rpc_peer_authorize_callback_t callback);

// Remote Procedure Call (method invocation)
extern int rpc_method_invoke(rpc_connection_t *connection, int method, ...);
extern int rpc_method_wait_for_reply(rpc_connection_t *connection, ...);
extern int rpc_method_get_args(rpc_connection_t *connection, ...);
extern int rpc_method_get_no_args(rpc_connection_t *connection);
extern int rpc_method_get_optional_string_arg(rpc_connection_t *connection, char **ret);
extern int rpc_method_get_ascii_arg(rpc_connection_t *connection, char *out, int capacity);
extern int rpc_method_send_reply(rpc_connection_t *connection, ...);
extern int rpc_method_send_ack(rpc_connection_t *connection);
extern int rpc_peer_is_same_uid(rpc_connection_t *connection);
extern int rpc_peer_is_local_process(rpc_connection_t *connection, int pid);

// Message Protocol — legacy (emulator → GUI)
enum {
  RPC_METHOD_ERROR_ALERT = 1,
  RPC_METHOD_WARNING_ALERT,
  RPC_METHOD_EXIT,

  // C2.0 bidirectional RPC — SiliconSheep → emulator (launcher commands)
  RPC_METHOD_SET_PREF       = 10,  // (string key, string value) → ACK
  RPC_METHOD_INPUT_LOCKOUT  = 11,  // (int32 on_off) → ACK — immediate toggle
  RPC_METHOD_FRAMESKIP      = 12,  // (int32 value) → ACK — immediate change
  RPC_METHOD_MOUSE_GRAB     = 13,  // (int32 on_off) → ACK — immediate toggle
  RPC_METHOD_GET_STATS      = 14,  // () → reply with stats string
  RPC_METHOD_READ_MEMORY    = 15,  // (uint32 addr, uint32 len) → reply with bytes
  RPC_METHOD_DUMP_REGISTERS = 16,
  RPC_METHOD_UI_SNAPSHOT    = 17,  // () → reply with guest UI state JSON
  RPC_METHOD_GET_PROFILE    = 18,  // () → reply with B1 profiler hot blocks JSON
  RPC_METHOD_GET_FALLBACKS  = 19,  // () → reply with B1 fallback trace JSON
  RPC_METHOD_GET_TIMING     = 20,  // () → reply with P3 per-block timing JSON
  RPC_METHOD_GET_OPCODE_MIX = 21,  // () → reply with instruction mix JSON
  RPC_METHOD_GET_HEATMAP    = 22,  // () → reply with region heat map JSON
  RPC_METHOD_MEM_SEARCH     = 23,  // (uint32 value, uint32 start, uint32 end) → reply with JSON {matches,count,truncated}
  RPC_METHOD_MEM_READ_JSON  = 24,  // (uint32 addr, uint32 count) → reply with JSON {addr,hex}
  RPC_METHOD_PROFILE_PHASE  = 25,  // (int32 START=1|STOP=2) → ACK when queued
  RPC_METHOD_GET_PHASE_PROFILE = 26, // () → frozen chain-entry profile JSON
  RPC_METHOD_OPTICAL_INSERT = 27, // (string read-only image path) → status string
  RPC_METHOD_OPTICAL_EJECT  = 28, // () → status string
  RPC_METHOD_WINDOW_VISIBLE = 29, // (int32 visible) → ACK — native SDL fallback
  RPC_METHOD_DISPLAY_SIZE   = 30, // (int32 width, int32 height) → ACK — settled host viewport
  RPC_METHOD_SFX_CAPSULE_CONTROL = 31, // (int32 ARM=1|FREEZE=2) → ACK when queued
  RPC_METHOD_GET_SFX_CAPSULE = 32, // () → frozen Deus Ex SFX postmortem JSON

  // #1012 writable volumes on the HLE .Disk driver. Every reply is a JSON object
  // carrying {"ok":bool,"outcome":string,...}; `outcome` is the machine-readable
  // half and the UI decides what to say from it. "refused-busy" is its own
  // outcome on purpose: a file open on the volume blocks the unmount, and the
  // host write must then be refused and EXPLAINED, never forced.
  RPC_METHOD_VOLUME_ATTACH  = 33, // (string path, int32 read_only, int32 request_id) → status JSON
  RPC_METHOD_VOLUME_DETACH  = 34, // (string path, int32 request_id) → status JSON
  RPC_METHOD_VOLUME_WINDOW_OPEN  = 35, // (string path, int32 request_id) → unmount, deny guest I/O
  RPC_METHOD_VOLUME_WINDOW_CLOSE = 36, // (string path, int32 request_id) → re-present
  RPC_METHOD_VOLUME_LIST    = 37, // () → JSON {driver_open,refnum,volumes:[…]}

  // #1128 grabbed-path pointer coverage. VNC delivers ABSOLUTE targets, so no
  // headless harness could exercise the RELATIVE path a grabbed SDL window uses --
  // which is exactly the path where host motion stops reaching the guest. This
  // injects deltas at the same HostMouseMoved seam SDL feeds, so a test drives the
  // real transport rather than a mock of it. Host-side only: it moves the mouse,
  // it does not write guest cursor state.
  RPC_METHOD_MOUSE_MOTION_REL = 38, // (int32 dx, int32 dy) → ACK
  // Relative mode is what a GRAB turns on, and a grab needs a window -- so headless
  // runs could not enter it at all, which is why RPC_METHOD_MOUSE_GRAB's
  // `capture=ON` marker does NOT imply the relative transport is live. This sets the
  // mode directly, exactly as driver_base::adapt_to_video_mode() does on grab.
  RPC_METHOD_MOUSE_REL_MODE = 39, // (int32 on_off) → ACK
  // Default-off input investigation phase token. It arms observers only; it
  // injects no input and writes no guest state.
  RPC_METHOD_INPUT_TRACE_PHASE = 40, // (int32 phase) → ACK
  // Dual-page-aware current cursor point for arm-specific motion gates.
  RPC_METHOD_INPUT_CURSOR_POINT = 41, // () → "x,y" string
  // #1041: host-injected mute/unmute for the SDL2/SDL3 audio journey harness.
  // Calls the SAME audio_set_main_mute() the Sound Manager calls when a guest
  // client sets siHardwareMute -- but INJECTED from the host, not driven from
  // guest UI. The 9.x Sound control panel is a custom-drawn CDEV pane UIDUMP
  // cannot resolve to a clickable coordinate (see run_newworld_virtual_memory.py's
  // Memory panel, which observes but never clicks for the identical reason), so
  // this is diagnostics/instrumentation, not a new audio semantic: it certifies
  // the mute/drain contract at the HLE seam, and explicitly does NOT certify
  // that a live guest control-panel click reaches the same setter.
  RPC_METHOD_AUDIO_MUTE = 42, // (int32 on_off) → ACK
  // Host-only, default-off, immutable target for relocated-code diagnostics.
  RPC_METHOD_RUNTIME_PC_PROBE = 43, // (uint32 pc, uint32 nonce) -> JSON status
  // Default-off, bounded CPU-owned observation; no debugger or guest trap.
  RPC_METHOD_CPU_STATE_SNAPSHOT = 44, // () -> snapshot or explicit non-measurement JSON
  RPC_METHOD_DISPLAY_RESIZE = 45, // (action, ticket, width, height) -> host preview/confirmation/status JSON
  RPC_METHOD_CONSOLE_FRAME = 46, // (session, socket path) -> status; frame and FD use separate socket
  // 47 was retired with Metal console (#3811).
  RPC_METHOD_SUBSCRIBE_EVENTS = 48, // () -> ACK, then streams ConsoleEvent JSON replies
  RPC_METHOD_SET_WINDOW_TITLE = 49, // (string title) -> ACK
  RPC_METHOD_HOST_AUDIO_QUIET = 50, // (int32 quiet) -> ACK
  RPC_METHOD_GET_WINDOW_FRAME = 51, // () -> JSON {x,y,width,height,position_valid,fullscreen}
  RPC_METHOD_SET_WINDOW_FRAME = 52, // (int32 x, int32 y, int32 w, int32 h, int32 set_pos) -> ACK
  RPC_METHOD_SET_FULLSCREEN   = 53, // (int32 want: 1=enter, 0=exit, -1=toggle) -> ACK
  RPC_METHOD_SYNC_CHROME      = 54, // (string json) -> ACK
  RPC_METHOD_RAISE_WINDOW     = 55, // (string activation_token) -> ACK
  RPC_METHOD_INPUT_POINTER    = 56, // (int32 x, int32 y) -> ACK
  RPC_METHOD_INPUT_BUTTON     = 57, // (int32 button [0=left,1=right,2=middle], int32 down [0|1]) -> ACK
  RPC_METHOD_INPUT_KEY        = 58, // (int32 mac_keycode [0..0x7f], int32 down [0|1]) -> ACK
  RPC_METHOD_EXTFS_SAVE_TRACE = 59, // (string arm:<nonce>:<leaf>|status:<nonce>|stop:<nonce>) -> JSON + ACK
  RPC_METHOD_SET_VM_SLEEP     = 60, // (int32 sleeping, string reason) -> JSON {"ok":bool,"sleeping":bool}
  RPC_METHOD_GET_VM_SLEEP     = 61, // () -> JSON {"sleeping":bool}
  // Issue #35: packed non-sensitive guest status snapshot (zero host paths),
  // cooperative macOS activation handoff, and VM display name sync.
  RPC_METHOD_SYNC_GUEST_STATUS   = 62, // (int32 word0_flags, int32 word1_details, int32 word2_extra) -> ACK
  RPC_METHOD_YIELD_ACTIVATION    = 63, // (int32 target_pid) -> ACK
  RPC_METHOD_SYNC_GUEST_NAME     = 64, // (string vm_name_utf8) -> ACK
  RPC_METHOD_SAVE_SNAPSHOT       = 65, // (string output_dir, int32 clock_policy_mode) -> JSON {"ok":bool,...}
  RPC_METHOD_GET_SNAPSHOT_STATUS = 66, // () -> JSON {"restoring":bool,"restore_completed":bool}
  RPC_METHOD_SET_SEAMLESS        = 67, // (int32 want: 1=enter, 0=exit, -1=toggle) -> JSON {"ok":bool,"seamless":bool}
  RPC_METHOD_GET_SEAMLESS        = 68, // () -> JSON {"seamless":bool}
  RPC_METHOD_SET_MEDIA_CAPTURE   = 69, // (int32 mic_enabled, string mic_device, int32 cam_enabled, string cam_device) -> JSON
  RPC_METHOD_GET_MEDIA_CAPTURE   = 70, // () -> JSON {"mic_enabled":bool,"mic_active":bool,"mic_device":str,"camera_enabled":bool,"camera_device":str,"restart_required":bool}
  RPC_METHOD_EXTFS_LIST_ROOTS    = 71, // () -> JSON {"mounted":bool,"virtual_root":bool,"primary":str,"roots":[...]}
  RPC_METHOD_EXTFS_ADD_ROOT      = 72, // (string path, string label, int32 read_only) -> JSON {"ok":bool,...}
  RPC_METHOD_EXTFS_REMOVE_ROOT   = 73, // (string path) -> JSON {"ok":bool,...}
  RPC_METHOD_SET_CPU_SPEED       = 74, // (int32 percent [1..100]) -> ACK
};

// C2.0: server-side connection for receiving launcher commands
extern rpc_connection_t *ns_rpc_server;

#endif /* RPC_H */
