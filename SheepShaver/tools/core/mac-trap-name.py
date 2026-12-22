#!/usr/bin/env python3
"""
mac-trap-name.py -- classic Mac OS 68k A-trap name resolver.

Given an A-trap word (0xAxxx), print its symbolic name, whether it lives in
the OS-trap dispatch table (0xA000-0xA0FF, "_Open"/"_Read"/MemMgr/...) or the
Toolbox-trap dispatch table (0xA800-0xABFF, "_HFSDispatch"/"_ControlStrip..."),
and -- for the "manager dispatcher" traps that fan out via a selector in a
register or the parameter block -- a short note plus a secondary selector
table where we have one (currently the ATA Manager MgrFCode selectors).

Standalone, stdlib-only. Built for Operation NewSheep RE work: naming a trap
seen at a dispatch site (e.g. NS_PROBE_68K / a DECODE_TRACE) is a constant
need, and no local tool did it before this one -- this session burned time
manually confirming 0xAAF1 == the ATA Manager dispatcher.

Not a repo-specific tool: the trap table is standard classic Mac OS ABI
knowledge (Inside Macintosh / the MPW "Traps.h" / SysTraps.a convention),
independent of any SheepShaver ROM image. Accuracy over completeness: entries
we are not fully confident of are flagged "(unverified)" in the note field --
treat those as leads, not ground truth, and cross-check against a real
Traps.h / SysEqu.a or a disassembly before relying on them for a fix.

Usage:
    python3 tools/mac-trap-name.py 0xAAF1
    python3 tools/mac-trap-name.py 0xA9F4 0xAAFE 0xA004
    python3 tools/mac-trap-name.py --search ATA
    python3 tools/mac-trap-name.py --ata-selector 0x8a
    python3 tools/mac-trap-name.py --reverse 0x5004b396
    python3 tools/mac-trap-name.py --self-test
"""

import sys

# ---------------------------------------------------------------------------
# Trap word encoding (background, for --reverse and for reading the tables):
#
# An A-line instruction word 1010 xxxx xxxx xxxx (0xA000-0xAFFF) is a trap.
# The dispatcher tells OS traps from Toolbox traps by bit 11 (0x0800):
#   bit 11 == 0  -> OS trap.    Trap number = word & 0x00FF (256 slots,
#                   0xA000-0xA0FF), plus the "fast" auto-pop bit (0x0400)
#                   and the "flags-preserved" bit (0x0200) which are set by
#                   some callers but do not change *which* routine runs.
#   bit 11 == 1  -> Toolbox trap. Trap number = word & 0x03FF (1024 slots,
#                   0xA800-0xABFF); bit 10 (0x0400) again is a calling-
#                   convention flag (register vs stack for GetTrapAddress),
#                   not part of the routine identity for our purposes.
#
# We key the tables by the canonical word as commonly written in Inside
# Macintosh / MPW headers (e.g. 0xAAF1, 0xA004). Lookups try the exact word
# first, then mask to the defining bits, so a word seen with an extra flag bit
# set still resolves. For that fallback to work an OS key must be flag-free
# (0xA0nn): the Memory Manager keys are stored that way, with the header's
# flagged spelling (e.g. 0xA11E for _NewPtr) named in the note.
# ---------------------------------------------------------------------------

# OS traps: keep the A-line nibble, bit 11 and the trap number; clear the flag
# bits 8-10. Before 2026-11-05 this was 0x08FF, which also cleared the 0xA nibble,
# so a flagged word such as 0xA11E (_NewPtr) masked to 0x001E and missed every key.
OS_TRAP_MASK = 0xF8FF
TOOLBOX_TRAP_MASK = 0xFBFF  # Toolbox traps: ignore the bit-10 convention flag

# name, note ("" if none), verified (bool)
OS_TRAPS = {
    0xA000: ("_Open", "Device Manager: open a driver", True),
    0xA001: ("_Close", "Device Manager: close a driver", True),
    0xA002: ("_Read", "Device Manager: read", True),
    0xA003: ("_Write", "Device Manager: write", True),
    0xA004: ("_Control", "Device Manager: control call (csCode in param block)", True),
    0xA005: ("_Status", "Device Manager: status call (csCode in param block)", True),
    0xA006: ("_KillIO", "Device Manager: abort pending I/O", True),
    0xA007: ("_GetVolInfo", "File Manager (older HFS call)", True),
    0xA008: ("_Create", "File Manager: create file", True),
    0xA009: ("_Delete", "File Manager: delete file", True),
    0xA00A: ("_OpenRF", "File Manager: open resource fork", True),
    0xA00B: ("_Rename", "File Manager: rename", True),
    0xA00C: ("_GetFileInfo", "File Manager", True),
    0xA00D: ("_SetFileInfo", "File Manager", True),
    0xA00E: ("_UnmountVol", "File Manager", True),
    0xA00F: ("_MountVol", "File Manager: mount a volume", True),
    0xA010: ("_Allocate", "File Manager: allocate contiguous blocks", True),
    0xA011: ("_GetEOF", "File Manager: get logical EOF", True),
    0xA012: ("_SetEOF", "File Manager: set logical EOF", True),
    0xA013: ("_FlushVol", "File Manager: flush volume buffers", True),
    0xA014: ("_GetVol", "File Manager: get default volume", True),
    0xA015: ("_SetVol", "File Manager: set default volume", True),
    0xA016: ("_FInitQueue", "File Manager: init the I/O queue", True),
    0xA017: ("_Eject", "File Manager: eject removable volume", True),
    0xA018: ("_GetFPos", "File Manager: get file mark position", True),
    # CORRECTED 2026-11-05 (#2847 S-A): this block was shifted by one slot from
    # 0xA01B to 0xA027 (0xA01E answered "_MaxMem" where it is _NewPtr, 0xA022
    # answered "_GetPtrSize" where it is _NewHandle), and 0xA029/0xA02A/0xA02C held
    # names whose traps are 0xA04B/0xA04C/0xA04D. A misnamed allocator in a trap
    # census sends a reader to the wrong Memory Manager routine.
    # Source for every entry from 0xA019 to 0xA02E and the 0xA04B..0xA06A
    # additions below: Apple Universal Interfaces 3.0.1 Traps.h (Memory Manager
    # enum). Keys are flag-free (0xA0nn); the header's canonical word with flag
    # bits (for example 0xA11E) resolves through OS_TRAP_MASK.
    0xA019: ("_InitZone", "Memory Manager: init a heap zone", True),
    0xA01A: ("_GetZone", "Memory Manager: get current zone (canonical 0xA11A)", True),
    0xA01B: ("_SetZone", "Memory Manager: set current zone", True),
    0xA01C: ("_FreeMem", "Memory Manager: free bytes in current heap", True),
    0xA01D: ("_MaxMem", "Memory Manager: grow/compact and return biggest block "
             "(canonical 0xA11D)", True),
    0xA01E: ("_NewPtr", "Memory Manager: allocate a nonrelocatable block (canonical "
             "0xA11E; 0xA31E NewPtrClear, 0xA51E NewPtrSys, 0xA71E NewPtrSysClear)", True),
    0xA01F: ("_DisposePtr", "Memory Manager: dispose a nonrelocatable block "
             "(older spelling _DisposPtr)", True),
    0xA020: ("_SetPtrSize", "Memory Manager", True),
    0xA021: ("_GetPtrSize", "Memory Manager", True),
    0xA022: ("_NewHandle", "Memory Manager: allocate a relocatable block (canonical "
             "0xA122; 0xA322 NewHandleClear)", True),
    0xA023: ("_DisposeHandle", "Memory Manager: dispose a relocatable block "
             "(older spelling _DisposHandle)", True),
    0xA024: ("_SetHandleSize", "Memory Manager", True),
    0xA025: ("_GetHandleSize", "Memory Manager", True),
    0xA026: ("_HandleZone", "Memory Manager: zone owning a handle (canonical 0xA126)", True),
    0xA027: ("_ReallocHandle", "Memory Manager: reallocate a purged handle", True),
    0xA028: ("_RecoverHandle", "Memory Manager: handle from a master-pointer value "
             "(canonical 0xA128)", True),
    0xA029: ("_HLock", "Memory Manager: lock a relocatable block", True),
    0xA02A: ("_HUnlock", "Memory Manager: unlock a relocatable block", True),
    0xA02B: ("_EmptyHandle", "Memory Manager: purge a block, keep its master pointer", True),
    0xA02C: ("_InitApplZone", "Memory Manager: reinitialize the application heap", True),
    0xA02D: ("_SetApplLimit", "Memory Manager: set the application heap limit", True),
    0xA02E: ("_BlockMove", "Memory Manager: copy bytes (0xA22E BlockMoveData)", True),
    0xA02F: ("_PostEvent", "Event Manager: append an event to the event queue", True),
    0xA030: ("_OSEventAvail", "Event Manager: inspect an OS event without dequeueing", True),
    0xA031: ("_GetOSEvent", "Event Manager: return and dequeue a matching OS event", True),
    0xA032: ("_FlushEvents", "Event Manager: discard matching queued events", True),
    0xA03B: ("_Delay", "TickCount-based delay; duration is passed in A0", True),
    # CORRECTED 2026-11-05 (#2847): 0xA040 was "_MaxApplZone" (0xA063) and 0xA046
    # was "_HGetState" (0xA069). Source: Universal Interfaces 3.0.1 Traps.h.
    0xA040: ("_ResrvMem", "Memory Manager: reserve space for a nonrelocatable block", True),
    0xA046: ("_GetTrapAddress", "Trap Manager: get a trap's dispatch address (canonical "
             "0xA146; 0xA346 GetOSTrapAddress, 0xA746 GetToolTrapAddress)", True),
    # CORRECTED 2026-09-03 (agent/1151-codex-consistency): "_HSetState" is 0xA06A,
    # not 0xA047, so this entry named the wrong routine. The trap NUMBER 0x47 is
    # measured -- ptch 420's Table A patches it and the live slot is
    # [0x051c] = 0x400 + 0x47*4 -- but the NAME below is still unverified against a
    # real Traps.h. See ADDRESS-CODEX.md section 5d.
    0xA047: ("_SetTrapAddress", "unverified: OS-trap-table setter (0xA146 is the "
             "matching getter). #1151: patched by ptch 420 Table A, slot [0x051c]", False),
    # CORRECTED 2026-09-03: was "_HandToHand", which is 0xA9E1. 0xA051 is _ReadXPRam
    # -- MEASURED in ptch 420 at payload +0x6df8, the engine's ONLY PRAM read, one
    # byte at PRAM offset $AF (the backing-store SIZE input, NOT the VM enable).
    0xA051: ("_ReadXPRam", "MEASURED (#1151): extended-PRAM read. ptch 420's only "
             "PRAM access, payload +0x6df8, one byte at $AF", True),
    0xA198: ("_UprvBits", "unverified low-level trap", False),
    0xA1AD: ("_Gestalt", "Gestalt Manager: feature-query dispatcher "
             "(selector is a 4-char OSType passed in D0, e.g. 'ram '/'proc')", True),
    0xA1AE: ("_NewGestalt", "Gestalt Manager: register a new selector proc", False),
    0xA1AF: ("_ReplaceGestalt", "Gestalt Manager", False),
    0xA1B0: ("_NewGestaltProc", "Gestalt Manager (unverified variant)", False),
    # CORRECTED 2026-09-03: this was "_HFSPinaforeDispatch (unverified)", which is
    # WRONG and was actively believed by a lane. The #1151 corpus MEASURED this as
    # _MemoryDispatch -- ptch 420 implements it ITSELF at payload +0x4ba8 (a full
    # dispatcher, selectors -12..+15, 4 = LockMemoryContiguous), and our own
    # sheepshaver_glue.cpp ns_m18_memsize_legacy_c5_restore() reasons about that
    # handler by name. See docs/newworld-boot/I1151-PTCH420-FILE-MAPPING-API.md.
    # ADDED 2026-09-03 (agent/1151-codex-consistency): the Time Manager triad. The
    # corpus proved all three -- ptch 420's Table A patches them at payload
    # +0x508c / +0x50c0 / +0x50f4, cross-validated 12/12 against the live OS trap
    # table, and the slot arithmetic 0x400 + trapnum*4 gives exactly the measured
    # [0x0560] / [0x0564] / [0x0568]. +0x50f4 is what the parked foreground runs.
    # See docs/newworld-boot/I1151-PARKED-STACK-READ.md and ADDRESS-CODEX.md 5d.
    0xA058: ("_InsTime", "Time Manager: install a task. #1151: patched by ptch 420 "
             "at payload +0x508c, live slot [0x0560]", True),
    0xA059: ("_RmvTime", "Time Manager: remove a task. #1151: patched by ptch 420 "
             "at payload +0x50c0, live slot [0x0564]", True),
    0xA05A: ("_PrimeTime", "Time Manager: activate a task. #1151: patched by ptch 420 "
             "at payload +0x50f4, live slot [0x0568] -- the 60 Hz idle the parked "
             "HEAVY boot executes. NOTE $568 is THIS TRAP'S SLOT, not a bespoke VM hook",
             True),
    # ADDED 2026-11-05 (#2847): the Memory Manager names that the block above used to
    # hold at the wrong slots, at their Traps.h slots, so --search still finds them.
    0xA04B: ("_SetGrowZone", "Memory Manager: install a grow-zone proc", True),
    0xA04C: ("_CompactMem", "Memory Manager: compact a heap zone", True),
    0xA04D: ("_PurgeMem", "Memory Manager: purge to free bytes", True),
    0xA063: ("_MaxApplZone", "Memory Manager: expand application heap to max", True),
    0xA069: ("_HGetState", "Memory Manager: get handle lock/purge flags", True),
    0xA06A: ("_HSetState", "Memory Manager: set handle lock/purge flags", True),
    0xA05C: ("_MemoryDispatch", "MEASURED (#1151): ptch 420 implements it at payload "
             "+0x4ba8, selectors -12..+15, sel 4 = LockMemoryContiguous", True),
    # MEASURED (#1151): absent from Apple's Traps.h -- there is a literal gap between
    # _DoVBLTask 0xA072 and _SIntInstall 0xA075 -- but PRESENT and non-NULL in the
    # 9.0.1 ROM trap table, so it dispatches to real ROM code. It owns the VM on/off
    # configuration record: selector 0x10 reads, 0x11 writes, into a 38-byte buffer.
    0xA072: ("_DoVBLTask", "VBL Manager: run the VBL task queue. #1151: patched by "
             "ptch 420 at payload +0x4e9e, live slot [0x05c8]", True),
    0xA074: ("<undocumented OS trap>", "MEASURED (#1151): gap in Apple's Traps.h but "
             "live in the 9.0.1 ROM; owns the VM on/off record, sel 0x10 read / 0x11 write", True),
    0xA1AA: ("_SwapMMUMode", "unverified", False),
    0xA1E0: ("_TESetScrap", "unverified TextEdit/Scrap-adjacent trap", False),
    0xA23A: ("_SlotManager", "Slot Manager (older name; superseded by SDeleteWord-style selectors)", False),
    0xA06B: ("_SysEnvirons", "System: SysEnvirons compatibility call "
             "(superseded by Gestalt; still used to detect Gestalt itself)", True),
    0xA078: ("_GetIndADB", "ADB Manager: return the indexed device information block", True),
    0xA260: ("_HFSDispatch", "File Manager: HFS-extended dispatcher "
             "(selector in D0 low word: GetVolParms, GetVInfo, MakeFSSpec, "
             "PBHGetVolParms, PBCatSearch, ExchangeFiles, ...)", True),
    0xA33A: ("_SlotVInstall", "Slot Manager: install a vendor's sResource-driven code", False),
    0xA33B: ("_SlotVRemove", "Slot Manager", False),
    0xA33C: ("_AttachVBL", "Slot Manager / VBL", False),
    0xA33D: ("_DoVBLTask", "Slot Manager / VBL", False),
    # CORRECTED 2026-11-05 (#2847): was "_SetApplLimit", which is 0xA02D.
    0xA06E: ("_SlotManager", "Slot Manager dispatcher (Traps.h 0xA06E)", True),
    0xA9C9: ("_SetCurrentA5", "unverified: A5-world housekeeping", False),
}

TOOLBOX_TRAPS = {
    0xA800: ("_SoundDispatch", "Sound Manager dispatcher (selector low byte in D0)", False),
    0xA802: ("_SndDisposeChannel", "Sound Manager", False),
    0xA803: ("_SndAddModifier", "Sound Manager", False),
    0xA804: ("_SndDoCommand", "Sound Manager", False),
    0xA805: ("_SndDoImmediate", "Sound Manager", False),
    0xA806: ("_SndPlay", "Sound Manager", False),
    0xA807: ("_SndControl", "Sound Manager", False),
    0xA808: ("_SndNewChannel", "Sound Manager", False),
    0xA809: ("_InitProcMenu", "Menu Manager (unverified)", False),
    0xA81C: ("_ScrnBitMap", "QuickDraw (unverified)", False),
    0xA822: ("_DeltaPoint", "QuickDraw", False),
    0xA823: ("_ZoomWindow", "Window Manager", False),
    0xA826: ("_TrapAvailable", "Trap Manager: is this trap implemented?", True),
    0xA82A: ("_ComponentDispatch", "Component Manager dispatcher "
             "(ComponentFunctionSelector in the call, fans out into QuickTime "
             "components etc.)", True),
    0xA82B: ("_ComponentFunction", "Component Manager", False),
    0xA82C: ("_ComponentSetTarget", "Component Manager (unverified)", False),
    0xA836: ("_GetComponentInfo", "Component Manager", False),
    0xA858: ("_GetOSTrapAddress", "Trap Manager", False),
    0xA85F: ("_GetToolboxTrapAddress", "Trap Manager", False),
    0xA860: ("_WaitNextEvent", "Event Manager: wait for the next matching event", True),
    0xA96E: ("_Dequeue", "Queue Manager: remove an element from a queue", True),
    0xA96F: ("_Enqueue", "Queue Manager: append an element to a queue", True),
    0xA970: ("_GetNextEvent", "Event Manager: return and dequeue a matching event", True),
    0xA971: ("_EventAvail", "Event Manager: inspect an event without dequeueing", True),
    0xA88F: ("_IdleUpdate", "unverified Process Manager idle hook", False),
    0xA88A: ("_HighLevelEventFlag", "Event Manager (unverified)", False),
    0xA890: ("_MenuChoice", "Menu Manager (unverified)", False),
    0xA9A0: ("_GetResource", "Resource Manager", True),
    0xA9A1: ("_GetNamedResource", "Resource Manager", True),
    0xA9A2: ("_LoadResource", "Resource Manager", True),
    0xA9A3: ("_ReleaseResource", "Resource Manager", True),
    0xA9A4: ("_HomeResFile", "Resource Manager", False),
    0xA9A5: ("_SizeRsrc", "Resource Manager (GetResourceSizeOnDisk family, unverified exact name)", False),
    0xA9AB: ("_UpdateResFile", "Resource Manager", False),
    0xA9AD: ("_CurResFile", "Resource Manager", False),
    0xA9AE: ("_CreateResFile", "Resource Manager", False),
    0xA9B0: ("_OpenResFile", "Resource Manager", True),
    0xA9B1: ("_CloseResFile", "Resource Manager", True),
    0xA9B7: ("_SystemEvent", "OS Event Manager (unverified)", False),
    0xA9C9: ("_NewPtr_TB", "unverified: some sources list a Toolbox-mirrored NewPtr here", False),
    0xA9E9: ("_GetTrapAddress", "Trap Manager", False),
    0xA9EA: ("_SetTrapAddress", "Trap Manager", False),
    0xA9F0: ("_LoadSeg", "Segment Loader: load and jump to a CODE segment "
             "(the classic '_LoadSeg trap' every jump-table stub uses)", True),
    0xA9F1: ("_UnloadSeg", "Segment Loader", True),
    0xA9F2: ("_Launch", "Process Manager: launch an application", False),
    0xA9F3: ("_Chain", "Process Manager: chain to another application", False),
    0xA9F4: ("_ExitToShell", "Process Manager: quit to Finder/shell", True),
    0xA9F5: ("_GetAppParms", "Process Manager", False),
    0xA9F6: ("_GetResFileAttrs", "Resource Manager (unverified)", False),
    0xA9F7: ("_SetResFileAttrs", "Resource Manager (unverified)", False),
    0xA9FA: ("_InitDialogs", "Dialog Manager (unverified slot)", False),
    0xAA51: ("_HOpen", "File Manager HFS variant (unverified)", False),
    0xAA52: ("_HOpenRF", "File Manager HFS variant (unverified)", False),
    # MEASURED (#1148/#1151): the File-Mapping API dispatcher. Handler is ptch 420
    # payload +0x6a6e, which jumps through the longword at low-mem $07B0 with a
    # 17-entry selector table at +0x6a78 in a0. Installed by Table A from +0x7814,
    # i.e. ONLY on the StartVM success path -- the API and Gestalt('flmp') arrive
    # together or not at all. Selector in d0 (SUSPECTED).
    # ADDED 2026-09-03 (agent/1151-codex-consistency): MEASURED (#1151) as the only
    # $A895 in the whole ptch 420 payload, at +0x69be inside File-Mapping selector -1
    # (+0x69aa), with _ShutDown selector 3 = ShutDwnInstall, flags 4, proc +0x5bfe.
    # See docs/newworld-boot/I1151-AA81-HANDLER-COMPLETES.md section 3.
    0xA895: ("_ShutDown", "Shutdown Manager dispatcher (selector in the low word: "
             "1=ShutDwnPower, 2=ShutDwnStart, 3=ShutDwnInstall, 4=ShutDwnRemove). "
             "#1151: ptch 420 registers its VM teardown proc through selector 3", True),
    0xAA81: ("_FileMappingDispatch", "MEASURED (#1148): ptch 420 +0x6a6e via [$07B0]; "
             "installed by ptch 420's Table A at +0x4d7a from the worker at +0x7814; MEASURED -2..+14 selectors. NOTE: StartVM's WORKER installs it, but StartVM itself DOES NOT COMPLETE (#1151) -- do not read this slot as proof the routine succeeded", True),
    0xAA53: ("_HGetVInfo", "File Manager HFS variant (unverified)", False),
    0xAA54: ("_HCreate", "File Manager HFS variant (unverified)", False),
    0xAA55: ("_HDelete", "File Manager HFS variant (unverified)", False),
    0xAA56: ("_HRename", "File Manager HFS variant (unverified)", False),
    0xAA60: ("_PPCToolBox", "PPC Toolbox dispatcher (unverified exact number)", False),
    0xAA70: ("_DeviceManagerDispatch", "unverified generic device-manager dispatcher slot", False),
    0xAA90: ("_NBPDispatch", "AppleTalk NBP dispatcher (unverified)", False),
    0xAAA0: ("_ADSPDispatch", "AppleTalk ADSP dispatcher (unverified)", False),
    0xAADB: ("_DisplayDispatch", "Display Manager dispatcher "
             "(selector-based monitor-configuration calls; unverified exact number)", False),
    0xAADC: ("_ControlStripDispatch", "Control Strip Manager dispatcher "
             "(selector-based; unverified exact number)", False),
    0xAAF0: ("_HFSUtilDispatch", "unverified HFS utility dispatcher", False),
    0xAAF1: ("_ATADispatch", "ATA Manager dispatcher -- selector-based (MgrFCode passed "
             "in the parameter block / D1); see --ata-selector for the FCode table. "
             "This is the trap seen dispatching classic Mac ATA driver calls "
             "(e.g. from the 0x5000dfa2 A-trap dispatch site in this ROM).", True),
    0xAAFE: ("_MixedModeMagic", "Mixed Mode Manager magic trap -- CFM/68K "
             "boundary-crossing glue (RoutineDescriptor calls route through here; "
             "also referred to as _MixedModeDispatch in some docs)", True),
    0xAB1E: ("_QTDispatch", "QuickTime dispatcher (selector-based; unverified exact number)", False),
    0xAB1F: ("_TextServicesDispatch", "Text Services Manager dispatcher (unverified exact number)", False),
    0xAB4C: ("_GXDispatch", "QuickDraw GX dispatcher (unverified exact number)", False),
    0xAB5D: ("_DSpDispatch", "DrawSprocket dispatcher (unverified exact number)", False),
    0xAB65: ("_ScriptUtil", "Script Manager utility dispatcher (unverified exact number)", False),
    0xAB6D: ("_PowerMgrDispatch", "Power Manager dispatcher "
             "(selector-based sleep/wake/battery calls; unverified exact number)", False),
    0xAB1C: ("_ShieldCursor", "unverified: cursor-shield-region toolbox call", False),
}

# ATA Manager MgrFCode selectors (low byte of the FCode passed to _ATADispatch,
# 0xAAF1). These are the values seen in the ATA Manager's csCode/FCode field.
# Best-effort from the ATA Manager 3.x interface; several are unverified.
ATA_SELECTORS = {
    0x80: ("ATA_ExecIO", "Execute an ATA I/O request (the common data-transfer FCode)", False),
    0x81: ("ATA_ImmediateIO", "unverified: immediate (polled) I/O variant", False),
    0x82: ("ATA_BusInquiry", "Query bus capabilities (bus number, device presence)", False),
    0x83: ("ATA_DevReset", "Reset a device on the bus", False),
    0x84: ("ATA_ContinueOp", "unverified: continue a previously queued op", False),
    0x85: ("ATA_AbortOp", "unverified: abort a queued op", False),
    0x86: ("ATA_TimeoutOp", "unverified: adjust op timeout", False),
    0x87: ("ATA_MgrInquiry", "Query the ATA Manager version/capabilities", False),
    0x88: ("ATA_DevIdentify", "Run IDENTIFY DEVICE and return the result block", False),
    0x89: ("ATA_DevInquiry", "unverified: device inquiry (parallel to DevIdentify)", False),
    0x8A: ("ATA_GetDevConfig", "Get the current device configuration block "
           "(confirmed this session while chasing the 0xAAF1 dispatch site)", True),
    0x8B: ("ATA_SetDevConfig", "unverified: set device configuration block", False),
}


def _resolve_trap(word):
    word &= 0xFFFF
    if word & 0x0800:
        key = word & TOOLBOX_TRAP_MASK
        table, kind = TOOLBOX_TRAPS, "Toolbox"
    else:
        key = word & OS_TRAP_MASK
        table, kind = OS_TRAPS, "OS"

    return word, kind, table.get(word) or table.get(key)


def _fmt_trap(word):
    word, kind, entry = _resolve_trap(word)
    if entry is None:
        return ("0x%04X  %-8s  <not in this ABI table>\n"
                "        This table answers APPLE'S ABI, not what this project has already\n"
                "        MEASURED. Before concluding a trap is unnamed, ALSO run:\n"
                "          grep -rIn '%04X' docs/ SheepShaver/src/\n"
                "          grep -rIn '%04X' docs/archive/ ; git log -S'%04X' --oneline\n"
                "        and check docs/newworld-boot/ADDRESS-CODEX.md section 5d (trap-word\n"
                "        index). A <unknown> here has already confirmed one wrong conclusion."
                % (word, kind, word, word, word))
    name, note, verified = entry
    tag = "" if verified else " (unverified)"
    if note:
        return "0x%04X  %-8s  %s%s  -- %s" % (word, kind, name, tag, note)
    return "0x%04X  %-8s  %s%s" % (word, kind, name, tag)


def cmd_lookup(words):
    for w in words:
        try:
            val = int(w, 16)
        except ValueError:
            print("%s  <not a hex trap word>" % w)
            continue
        print(_fmt_trap(val))


def cmd_search(term):
    term_low = term.lower()
    hits = []
    for word, (name, note, verified) in sorted(OS_TRAPS.items()):
        if term_low in name.lower() or term_low in note.lower():
            hits.append((word, "OS", name, note, verified))
    for word, (name, note, verified) in sorted(TOOLBOX_TRAPS.items()):
        if term_low in name.lower() or term_low in note.lower():
            hits.append((word, "Toolbox", name, note, verified))
    if not hits:
        print("no matches for %r" % term)
        return
    for word, kind, name, note, verified in hits:
        tag = "" if verified else " (unverified)"
        print("0x%04X  %-8s  %s%s  -- %s" % (word, kind, name, tag, note))


def cmd_ata_selector(sel_str):
    try:
        sel = int(sel_str, 16)
    except ValueError:
        print("%s  <not a hex selector>" % sel_str)
        return
    entry = ATA_SELECTORS.get(sel)
    if entry is None:
        print("0x%02X  <unknown ATA MgrFCode selector -- not in local table>" % sel)
        return
    name, note, verified = entry
    tag = "" if verified else " (unverified)"
    print("0x%02X  %s%s  -- %s" % (sel, name, tag, note))


def cmd_reverse(addr_str):
    print("--reverse is guidance-only (no runtime table read implemented).")
    print("To find which A-trap dispatches to guest handler %s:" % addr_str)
    print("  1. OS traps live in the low-memory OS trap dispatch table.")
    print("     Table base is low-memory global UTableBase ($0B54 on a real Mac;")
    print("     in-guest read: word at UTableBase + 4*trap_number gives the")
    print("     handler address for OS trap 0xA000+trap_number).")
    print("  2. Toolbox traps live in a table pointed to by low-memory global")
    print("     ToolboxTrapTable / low-mem $0C00-ish region on old ROMs, or via")
    print("     the trap dispatcher's own table on NewWorld (walk with the")
    print("     Trap Manager's _GetToolboxTrapAddress convention: table entry")
    print("     for Toolbox trap 0xA800+trap_number).")
    print("  3. In this repo: dump the table with NS_PROBE_PC at the dispatcher")
    print("     entry (e.g. the 0x5000dfa2 A-trap dispatch site), reading")
    print("     [UTableBase:0x400] or the Toolbox table equivalent, then grep")
    print("     the dumped words for %s and take (offset/4) as the trap number." % addr_str)
    print("  4. This script does not read guest/live memory -- pair it with")
    print("     NS_PROBE_PC's [rN:SIZE] memory-range dump (see SheepShaver docs)")
    print("     to pull the actual table bytes, then feed the resulting trap")
    print("     word back into this script for the name.")


def run_self_test():
    cases = [
        (0xAAF1, "ATADispatch"),
        (0xAAFE, "MixedMode"),
        (0xA004, "_Control"),
        (0xA03B, "_Delay"),
        (0xA02F, "_PostEvent"),
        (0xA031, "_GetOSEvent"),
        (0xA860, "_WaitNextEvent"),
        (0xA970, "_GetNextEvent"),
        (0xA971, "_EventAvail"),
        (0xA078, "_GetIndADB"),
        (0xA260, "_HFSDispatch"),
        # The #1148/#1151 corpus entries. These are here so a future edit cannot
        # silently regress the traps whose WRONG or MISSING answers were believed:
        # 0xA05C once returned "_HFSPinaforeDispatch", 0xA051 once returned
        # "_HandToHand" (which is 0xA9E1), and 0xAA81's <unknown> actively confirmed
        # a wrong conclusion. Cross-index: ADDRESS-CODEX.md section 5d.
        (0xAA81, "_FileMappingDispatch"),
        (0xA05C, "_MemoryDispatch"),
        (0xA074, "<undocumented OS trap>"),
        (0xA051, "_ReadXPRam"),
        (0xA058, "_InsTime"),
        (0xA059, "_RmvTime"),
        (0xA05A, "_PrimeTime"),
        (0xA072, "_DoVBLTask"),
        (0xA895, "_ShutDown"),
        (0xA013, "_FlushVol"),
    ]
    ok = True
    print("=== self-test: trap lookups ===")
    for word, expect_substr in cases:
        line = _fmt_trap(word)
        passed = expect_substr in line
        ok = ok and passed
        print("%s  [%s]  %s" % (line, "PASS" if passed else "FAIL", expect_substr))

    print("=== self-test: Memory Manager trap numbers (Traps.h, #2847) ===")
    # Exact-name checks, because a substring test cannot catch the off-by-one this
    # block once had: each word must resolve to its own routine and not to the
    # routine one slot away. Flagged canonical words (0xA11E, 0xA122, ...) must
    # resolve to the same entry as their flag-free keys.
    mm_cases = (
        (0xA01D, "_MaxMem"), (0xA11D, "_MaxMem"),
        (0xA01E, "_NewPtr"), (0xA11E, "_NewPtr"), (0xA31E, "_NewPtr"),
        (0xA51E, "_NewPtr"), (0xA71E, "_NewPtr"),
        (0xA021, "_GetPtrSize"),
        (0xA022, "_NewHandle"), (0xA122, "_NewHandle"), (0xA322, "_NewHandle"),
        (0xA023, "_DisposeHandle"), (0xA029, "_HLock"), (0xA02E, "_BlockMove"),
        (0xA04B, "_SetGrowZone"), (0xA04C, "_CompactMem"), (0xA04D, "_PurgeMem"),
        (0xA063, "_MaxApplZone"), (0xA069, "_HGetState"),
        (0xA146, "_GetTrapAddress"),
    )
    for word, expected_name in mm_cases:
        _, kind, entry = _resolve_trap(word)
        passed = kind == "OS" and entry is not None and entry[0] == expected_name
        ok = ok and passed
        print("0x%04X -> %s  [%s]  %s" % (
            word, entry[0] if entry else "?", "PASS" if passed else "FAIL", expected_name))

    print("=== self-test: Queue Manager resolver contract ===")
    # Exercise the same canonicalization used by CLI lookups. Bit 10 changes the
    # calling convention, not the Toolbox routine; confusing it with identity
    # made documented aliases silently miss the canonical 0xAxxx table keys.
    queue_cases = (
        (0xA96E, "_Dequeue", "_Enqueue"),
        (0xAD6E, "_Dequeue", "_Enqueue"),
        (0xA96F, "_Enqueue", "_Dequeue"),
        (0xAD6F, "_Enqueue", "_Dequeue"),
    )
    for word, expected_name, wrong_adjacent_name in queue_cases:
        _, kind, entry = _resolve_trap(word)
        passed = (kind == "Toolbox" and entry is not None
                  and entry[0] == expected_name
                  and entry[0] != wrong_adjacent_name
                  and entry[2] is True)
        ok = ok and passed
        print("0x%04X -> %s verified=%s  [%s]" % (
            word, entry[0] if entry else "?", entry[2] if entry else "?",
            "PASS" if passed else "FAIL"))

    _, kind, entry = _resolve_trap(0xAD6D)
    passed = kind == "Toolbox" and entry is None
    ok = ok and passed
    print("0xAD6D -> <unknown>  [%s]" % ("PASS" if passed else "FAIL"))

    print("=== self-test: ATA selector ===")
    sel = 0x8A
    entry = ATA_SELECTORS.get(sel)
    passed = entry is not None and entry[0] == "ATA_GetDevConfig"
    ok = ok and passed
    print("0x%02X -> %s  [%s]" % (sel, entry[0] if entry else "?", "PASS" if passed else "FAIL"))

    print()
    print("SELF-TEST: %s" % ("ALL PASS" if ok else "FAILURES PRESENT"))
    return ok


def main(argv):
    if not argv:
        print(__doc__)
        return 1

    if argv[0] == "--self-test":
        return 0 if run_self_test() else 1

    if argv[0] == "--search":
        if len(argv) < 2:
            print("usage: --search TERM")
            return 1
        cmd_search(argv[1])
        return 0

    if argv[0] == "--ata-selector":
        if len(argv) < 2:
            print("usage: --ata-selector 0xNN")
            return 1
        cmd_ata_selector(argv[1])
        return 0

    if argv[0] == "--reverse":
        if len(argv) < 2:
            print("usage: --reverse 0xADDR")
            return 1
        cmd_reverse(argv[1])
        return 0

    cmd_lookup(argv)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
