"""Generated RPC and SHM wire constants from tools/rpc_schema.json.

DO NOT EDIT BY HAND. Run ``python3 tools/rpc_schema_gen.py`` to regenerate.
"""
from __future__ import annotations

import struct

SCHEMA_VERSION = 1

RPC_ERROR_NO_ERROR = 0
RPC_ERROR_GENERIC = -1000
RPC_ERROR_ERRNO_SET = -1001
RPC_ERROR_NO_MEMORY = -1002
RPC_ERROR_CONNECTION_NULL = -1003
RPC_ERROR_CONNECTION_TYPE_MISMATCH = -1004
RPC_ERROR_MESSAGE_TRUNCATED = -1005
RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH = -1006
RPC_ERROR_MESSAGE_ARGUMENT_UNKNOWN = -1007

RPC_MESSAGE_START = -3000
RPC_MESSAGE_END = -3001
RPC_MESSAGE_ACK = -3002
RPC_MESSAGE_REPLY = -3003
RPC_MESSAGE_FAILURE = -3004

RPC_TYPE_INVALID = 0
RPC_TYPE_CHAR = -2000
RPC_TYPE_BOOLEAN = -2001
RPC_TYPE_INT32 = -2002
RPC_TYPE_UINT32 = -2003
RPC_TYPE_STRING = -2004
RPC_TYPE_ARRAY = -2005

MAX_RPC_STRING_BYTES = 67108864
MAX_RPC_ARRAY_BYTES = 16777216
MAX_STRING_REPLY_BYTES = MAX_RPC_STRING_BYTES

METHOD_ERROR_ALERT = 1
METHOD_WARNING_ALERT = 2
METHOD_EXIT = 3
METHOD_SET_PREF = 10
METHOD_INPUT_LOCKOUT = 11
METHOD_FRAMESKIP = 12
METHOD_MOUSE_GRAB = 13
METHOD_GET_STATS = 14
METHOD_READ_MEMORY = 15
METHOD_DUMP_REGISTERS = 16
METHOD_UI_SNAPSHOT = 17
METHOD_GET_PROFILE = 18
METHOD_GET_FALLBACKS = 19
METHOD_GET_TIMING = 20
METHOD_GET_OPCODE_MIX = 21
METHOD_GET_HEATMAP = 22
METHOD_MEM_SEARCH = 23
METHOD_MEM_READ_JSON = 24
METHOD_PROFILE_PHASE = 25
METHOD_GET_PHASE_PROFILE = 26
METHOD_OPTICAL_INSERT = 27
METHOD_OPTICAL_EJECT = 28
METHOD_WINDOW_VISIBLE = 29
METHOD_DISPLAY_SIZE = 30
METHOD_SFX_CAPSULE_CONTROL = 31
METHOD_GET_SFX_CAPSULE = 32
METHOD_VOLUME_ATTACH = 33
METHOD_VOLUME_DETACH = 34
METHOD_VOLUME_WINDOW_OPEN = 35
METHOD_VOLUME_WINDOW_CLOSE = 36
METHOD_VOLUME_LIST = 37
METHOD_MOUSE_MOTION_REL = 38
METHOD_MOUSE_REL_MODE = 39
METHOD_INPUT_TRACE_PHASE = 40
METHOD_INPUT_CURSOR_POINT = 41
METHOD_AUDIO_MUTE = 42
METHOD_RUNTIME_PC_PROBE = 43
METHOD_CPU_STATE_SNAPSHOT = 44
METHOD_DISPLAY_RESIZE = 45
METHOD_CONSOLE_FRAME = 46
METHOD_SUBSCRIBE_EVENTS = 48
METHOD_SET_WINDOW_TITLE = 49
METHOD_HOST_AUDIO_QUIET = 50
METHOD_GET_WINDOW_FRAME = 51
METHOD_SET_WINDOW_FRAME = 52
METHOD_SET_FULLSCREEN = 53
METHOD_SYNC_CHROME = 54
METHOD_RAISE_WINDOW = 55
METHOD_INPUT_POINTER = 56
METHOD_INPUT_BUTTON = 57
METHOD_INPUT_KEY = 58
METHOD_EXTFS_SAVE_TRACE = 59
METHOD_SET_VM_SLEEP = 60
METHOD_GET_VM_SLEEP = 61
METHOD_SYNC_GUEST_STATUS = 62
METHOD_YIELD_ACTIVATION = 63
METHOD_SYNC_GUEST_NAME = 64
METHOD_SAVE_SNAPSHOT = 65
METHOD_GET_SNAPSHOT_STATUS = 66
METHOD_SET_SEAMLESS = 67
METHOD_GET_SEAMLESS = 68
METHOD_SET_MEDIA_CAPTURE = 69
METHOD_GET_MEDIA_CAPTURE = 70
METHOD_EXTFS_LIST_ROOTS = 71
METHOD_EXTFS_ADD_ROOT = 72
METHOD_EXTFS_REMOVE_ROOT = 73
METHOD_SET_CPU_SPEED = 74
METHOD_GUEST_AGENT_REQUEST = 75
METHOD_INPUT_GESTURE = 76
RPC_METHOD_UI_SNAPSHOT = METHOD_UI_SNAPSHOT

CONSOLE_FRAME_VERSION = 1
CONSOLE_FRAME_MAX_DIMENSION = 4096
CONSOLE_FRAME_MAX_PIXELS = 8847360
CONSOLE_FRAME_MAX_BYTES = 268435456
CONSOLE_FRAME_HEADER_FIELDS = ('version', 'session', 'generation', 'sequence', 'width', 'height', 'stride', 'size')
CONSOLE_FRAME_HEADER_STRUCT = struct.Struct('<8Q')
CONSOLE_FRAME_HEADER_SIZE = CONSOLE_FRAME_HEADER_STRUCT.size

CAPABILITY_TIERS: dict[str, str] = {
    'host_observed_readonly': 'Host-observed, read-only (witness-grade). Reads host or memory-walked state without calling guest Toolbox APIs.',
    'host_initiated_guest_query': 'Host-initiated guest query (witness-grade only with nonce, guards, and receipts; arm-specific).',
    'guest_cooperative': 'Guest-cooperative (setup and convenience only; NEVER a gate verdict).',
    'host_control': 'Host-side control or input action (non-read).',
    'dev_only': 'Dev/diagnostic-only (compiled out of shipping release product builds).',
}

RPC_METHOD_TIERS: dict[int, str] = {
    METHOD_ERROR_ALERT: 'host_control',
    METHOD_WARNING_ALERT: 'host_control',
    METHOD_EXIT: 'host_control',
    METHOD_SET_PREF: 'dev_only',
    METHOD_INPUT_LOCKOUT: 'host_control',
    METHOD_FRAMESKIP: 'host_control',
    METHOD_MOUSE_GRAB: 'host_control',
    METHOD_GET_STATS: 'host_observed_readonly',
    METHOD_READ_MEMORY: 'dev_only',
    METHOD_DUMP_REGISTERS: 'dev_only',
    METHOD_UI_SNAPSHOT: 'host_observed_readonly',
    METHOD_GET_PROFILE: 'dev_only',
    METHOD_GET_FALLBACKS: 'dev_only',
    METHOD_GET_TIMING: 'dev_only',
    METHOD_GET_OPCODE_MIX: 'dev_only',
    METHOD_GET_HEATMAP: 'dev_only',
    METHOD_MEM_SEARCH: 'dev_only',
    METHOD_MEM_READ_JSON: 'dev_only',
    METHOD_PROFILE_PHASE: 'dev_only',
    METHOD_GET_PHASE_PROFILE: 'dev_only',
    METHOD_OPTICAL_INSERT: 'host_control',
    METHOD_OPTICAL_EJECT: 'host_control',
    METHOD_WINDOW_VISIBLE: 'host_control',
    METHOD_DISPLAY_SIZE: 'host_control',
    METHOD_SFX_CAPSULE_CONTROL: 'dev_only',
    METHOD_GET_SFX_CAPSULE: 'dev_only',
    METHOD_VOLUME_ATTACH: 'host_control',
    METHOD_VOLUME_DETACH: 'host_control',
    METHOD_VOLUME_WINDOW_OPEN: 'host_control',
    METHOD_VOLUME_WINDOW_CLOSE: 'host_control',
    METHOD_VOLUME_LIST: 'host_observed_readonly',
    METHOD_MOUSE_MOTION_REL: 'host_control',
    METHOD_MOUSE_REL_MODE: 'host_control',
    METHOD_INPUT_TRACE_PHASE: 'dev_only',
    METHOD_INPUT_CURSOR_POINT: 'host_observed_readonly',
    METHOD_AUDIO_MUTE: 'dev_only',
    METHOD_RUNTIME_PC_PROBE: 'dev_only',
    METHOD_CPU_STATE_SNAPSHOT: 'dev_only',
    METHOD_DISPLAY_RESIZE: 'host_control',
    METHOD_CONSOLE_FRAME: 'host_observed_readonly',
    METHOD_SUBSCRIBE_EVENTS: 'host_observed_readonly',
    METHOD_SET_WINDOW_TITLE: 'host_control',
    METHOD_HOST_AUDIO_QUIET: 'host_control',
    METHOD_GET_WINDOW_FRAME: 'host_observed_readonly',
    METHOD_SET_WINDOW_FRAME: 'host_control',
    METHOD_SET_FULLSCREEN: 'host_control',
    METHOD_SYNC_CHROME: 'host_control',
    METHOD_RAISE_WINDOW: 'host_control',
    METHOD_INPUT_POINTER: 'host_control',
    METHOD_INPUT_BUTTON: 'host_control',
    METHOD_INPUT_KEY: 'host_control',
    METHOD_EXTFS_SAVE_TRACE: 'dev_only',
    METHOD_SET_VM_SLEEP: 'host_control',
    METHOD_GET_VM_SLEEP: 'host_observed_readonly',
    METHOD_SYNC_GUEST_STATUS: 'host_control',
    METHOD_YIELD_ACTIVATION: 'host_control',
    METHOD_SYNC_GUEST_NAME: 'host_control',
    METHOD_SAVE_SNAPSHOT: 'host_control',
    METHOD_GET_SNAPSHOT_STATUS: 'host_observed_readonly',
    METHOD_SET_SEAMLESS: 'host_control',
    METHOD_GET_SEAMLESS: 'host_observed_readonly',
    METHOD_SET_MEDIA_CAPTURE: 'host_control',
    METHOD_GET_MEDIA_CAPTURE: 'host_observed_readonly',
    METHOD_EXTFS_LIST_ROOTS: 'host_observed_readonly',
    METHOD_EXTFS_ADD_ROOT: 'host_control',
    METHOD_EXTFS_REMOVE_ROOT: 'host_control',
    METHOD_SET_CPU_SPEED: 'host_control',
    METHOD_GUEST_AGENT_REQUEST: 'guest_cooperative',
    METHOD_INPUT_GESTURE: 'host_control',
}

RPC_READ_METHOD_SPECS: dict[int, dict[str, object]] = {
    METHOD_GET_STATS: {'id': 14, 'c_name': 'RPC_METHOD_GET_STATS', 'short_name': 'METHOD_GET_STATS', 'tier': 'host_observed_readonly', 'refusal_meaning': 'Empty or malformed reply indicates an incomplete stats read or protocol mismatch.', 'timeout_meaning': 'Socket timeout means the stats read did not complete in budget; never treat as zero counters.'},
    METHOD_UI_SNAPSHOT: {'id': 17, 'c_name': 'RPC_METHOD_UI_SNAPSHOT', 'short_name': 'METHOD_UI_SNAPSHOT', 'tier': 'host_observed_readonly', 'refusal_meaning': "snapshotStatus='UNAVAILABLE' (e.g. guest-read-refused, snapshot-busy, cpu-not-running, snapshot-timeout, invalid-request) or nonce mismatch must raise an explicit refusal error, never an empty window/process list.", 'timeout_meaning': 'RPC timeout leaves guest UI/process state unmeasured and must raise an explicit timeout error.', 'option_tiers': {'ownership:foreground-v1': 'host_initiated_guest_query', 'processes:census-v1': 'host_initiated_guest_query'}},
    METHOD_VOLUME_LIST: {'id': 37, 'c_name': 'RPC_METHOD_VOLUME_LIST', 'short_name': 'METHOD_VOLUME_LIST', 'tier': 'host_observed_readonly', 'refusal_meaning': "Unknown mount_state or missing/malformed JSON fields fail closed; 'cannot-measure' is preserved distinct from 'not-mounted'.", 'timeout_meaning': 'Socket timeout means volume listing is unmeasured and must raise an explicit error.'},
    METHOD_INPUT_CURSOR_POINT: {'id': 41, 'c_name': 'RPC_METHOD_INPUT_CURSOR_POINT', 'short_name': 'METHOD_INPUT_CURSOR_POINT', 'tier': 'host_observed_readonly', 'refusal_meaning': "'unreadable' means guest low-memory cursor state could not be read (returned as None / Unavailable, never (0,0)); malformed text raises protocol error.", 'timeout_meaning': 'Socket timeout raises an explicit timeout error.'},
    METHOD_CONSOLE_FRAME: {'id': 46, 'c_name': 'RPC_METHOD_CONSOLE_FRAME', 'short_name': 'METHOD_CONSOLE_FRAME', 'tier': 'host_observed_readonly', 'refusal_meaning': 'Status -1 (Unavailable) or RPC_MESSAGE_FAILURE (unauthorized peer / disabled console frame) means no frame is available; 0 means Pending.', 'timeout_meaning': 'Budget/socket timeout means frame negotiation did not complete and leaves no frame.'},
    METHOD_SUBSCRIBE_EVENTS: {'id': 48, 'c_name': 'RPC_METHOD_SUBSCRIBE_EVENTS', 'short_name': 'METHOD_SUBSCRIBE_EVENTS', 'tier': 'host_observed_readonly', 'refusal_meaning': 'RPC_MESSAGE_FAILURE / non-ACK means peer is unauthorized or server rejected subscription.', 'timeout_meaning': 'Event-read timeout means no event arrived in the wait window (distinct from stream EOF/error).'},
    METHOD_GET_WINDOW_FRAME: {'id': 51, 'c_name': 'RPC_METHOD_GET_WINDOW_FRAME', 'short_name': 'METHOD_GET_WINDOW_FRAME', 'tier': 'host_observed_readonly', 'refusal_meaning': 'RPC_MESSAGE_FAILURE or empty/malformed JSON indicates window frame could not be read.', 'timeout_meaning': 'Socket timeout means window frame was not observed.'},
    METHOD_GET_VM_SLEEP: {'id': 61, 'c_name': 'RPC_METHOD_GET_VM_SLEEP', 'short_name': 'METHOD_GET_VM_SLEEP', 'tier': 'host_observed_readonly', 'refusal_meaning': "Missing 'sleeping' boolean or malformed/empty payload fails closed rather than defaulting to false.", 'timeout_meaning': 'Socket timeout means VM sleep state is unknown and raises an explicit timeout error.'},
    METHOD_GET_SNAPSHOT_STATUS: {'id': 66, 'c_name': 'RPC_METHOD_GET_SNAPSHOT_STATUS', 'short_name': 'METHOD_GET_SNAPSHOT_STATUS', 'tier': 'host_observed_readonly', 'refusal_meaning': 'Missing boolean fields or malformed/empty JSON fails closed.', 'timeout_meaning': 'Socket timeout means snapshot restore status is unmeasured.'},
    METHOD_GET_SEAMLESS: {'id': 68, 'c_name': 'RPC_METHOD_GET_SEAMLESS', 'short_name': 'METHOD_GET_SEAMLESS', 'tier': 'host_observed_readonly', 'refusal_meaning': "Missing 'seamless' boolean or malformed/empty payload fails closed.", 'timeout_meaning': 'Socket timeout means seamless state is unmeasured.'},
    METHOD_GET_MEDIA_CAPTURE: {'id': 70, 'c_name': 'RPC_METHOD_GET_MEDIA_CAPTURE', 'short_name': 'METHOD_GET_MEDIA_CAPTURE', 'tier': 'host_observed_readonly', 'refusal_meaning': 'Missing required fields or malformed/empty payload fails closed.', 'timeout_meaning': 'Socket timeout means media capture state is unmeasured.'},
    METHOD_EXTFS_LIST_ROOTS: {'id': 71, 'c_name': 'RPC_METHOD_EXTFS_LIST_ROOTS', 'short_name': 'METHOD_EXTFS_LIST_ROOTS', 'tier': 'host_observed_readonly', 'refusal_meaning': 'RPC_MESSAGE_FAILURE (unauthorized peer) or missing/malformed fields fails closed rather than returning empty roots.', 'timeout_meaning': 'Socket timeout means ExtFS root listing is unmeasured.'},
}
