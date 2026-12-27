/*
 *  hle_guest_span.h - #1958: per-site resolve-or-refuse for guest pointers that
 *  HLE handlers read out of guest memory (the rest of #1760's class).
 *
 *  WHY (technical).  #1703 and #1772 adopted vm_guest_buffer_host_ex() at three
 *  call sites (the ExtFS icon buffer and the two CheckLoad funnels).  The same
 *  shape -- a pointer the guest stored in a param block, dereferenced through a
 *  flat ReadMacInt / WriteMacInt / Mac2HostAddr accessor -- runs through the whole
 *  of ExtFSComm (`fe74`) and ExtFSHFS (`fe75`, 149-273 depth-1 arrivals per
 *  VM-on desktop run, 32 retained logs) and through the three block-I/O Prime
 *  entry points (DiskPrime/CDROMPrime/SonyPrime).  A flat accessor resolves an EA
 *  through pml_live_consult_ea() when the paged MMU is active, and that consult
 *  returns the EA unchanged for a miss AND for an identity mapping.  So a legal,
 *  mapped logical address above RAMSize whose translation the consult cannot see
 *  (the #1621 shape) is used as a raw offset past the end of the NATMEM mapping:
 *  SIGSEGV, as #1691 (0x102d5e00) and #1758 (0x102d64e8) measured.
 *
 *  WHY (plain).  The guest gave us addresses it can find; if we cannot prove we
 *  can find them too, we must say "no" to that one call instead of crashing the
 *  emulator.
 *
 *  TWO MODES, because the call sites touch memory in two different ways:
 *
 *   - ns_hle_guest_span() -- CONTIGUOUS.  Returns ONE host pointer for all `len`
 *     bytes, or NULL.  Use it where host code hands the pointer to memcpy, read(),
 *     write() or a string routine that walks it.  Exactly the helper's contract
 *     (vm_guest_buffer.h), plus per-site accounting.
 *
 *   - ns_hle_guest_fields_ok() -- PAGE-WISE.  Returns 1 when every PAGE the span
 *     touches resolves, else 0.  Use it where the site keeps its existing per-field
 *     ReadMacInt/WriteMacInt accessors (a param block, an FCB, a VCB).  Those
 *     accessors resolve each access on its own page, so a record that straddles two
 *     pages whose translations are NOT adjacent is still served correctly by them;
 *     requiring contiguity here would refuse a call the flat path handles.  The
 *     whole span is tried first (one helper call, the common case); only a refusal
 *     falls back to one helper call per page.
 *
 *  REFUSAL SEMANTICS (same as #1703/#1772).  A refusal says only that we could not
 *  PROVE we can serve the bytes; it is not a finding that the guest pointer is
 *  bogus (vm_guest_buffer.h, "WHAT THIS DOES NOT ESTABLISH").  Every SERVED answer
 *  is the pointer the flat accessor would have produced, so on a run that prints no
 *  REFUSED witness the adopted sites behaved exactly as before.  The caller turns a
 *  refusal into an OSErr the call already returns on another path. SDL3's CPU
 *  audio producers instead refuse a native enqueue or hand an empty block to
 *  the interrupt consumer; that consumer never reads guest pointers.
 *
 *  BOUNDED WITNESSES.  Each site prints its first 4 answers whatever they were, and
 *  keeps a separate reserve of 8 refusals so a refusal is not starved by successes
 *  ahead of it (the #1772 two-budget shape).  Per-site totals, which are NOT
 *  budgeted, print in the [HLE-GUEST-SPAN] REPORT at every normal exit (#2017:
 *  registered by ns_m18_hle_guest_buffer_xlate_on(), no env needed; the VM-off
 *  e2e runners fail on a non-zero refused=).  On a SIGSEGV exit (no atexit) the
 *  bounded witness lines are the only evidence and an absent REPORT is absent,
 *  not zero.
 *
 *  WHAT THIS DOES NOT ESTABLISH.
 *   - Nothing about a site that does not call it.  The adopted set is the one the
 *     NS_HLE_SITE_* enum names (#1958, #1967, then the #1695 video path);
 *     #1759's >= 47-site floor is wider, and #1967 lists the rows still flat.
 *   - Nothing across an Execute68k() between the check and the access: guest code
 *     runs there, and a page could in principle be remapped.  The adopted sites
 *     check immediately before their accesses where they can; where a check
 *     precedes a nested Execute68k (the ExtFSHFS param block), this is a stated gap.
 *   - Permissions: PP is not consulted (vm_guest_buffer.h).
 *
 *  GATING. These functions do not read NS_M18_HLE_GUEST_BUFFER_XLATE. Guest HLE
 *  consumers consult ns_m18_hle_guest_buffer_xlate_on() and keep their original
 *  flat code on the =0 opt-out, as at #1703. Host observation reads and SDL3
 *  CPU audio admission remain guarded independently of that legacy opt-out;
 *  it cannot reinstate guest-pointer reads on the SDL thread.
 *
 *  MAY WALK, MUST NEVER FAULT.  Callers run from an EmulOp inside the 68k
 *  interpreter; every uncertainty is a 0/NULL return.
 */

#ifndef NS_HLE_GUEST_SPAN_H
#define NS_HLE_GUEST_SPAN_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One id per adopted site.  Append only: the names below are printed in witness
 * lines and the REPORT, and a reader greps for them. */
enum {
	NS_HLE_SITE_EXTFS_COMM_PB = 0,  /* fe74 ExtFSComm paramBlock fields              */
	NS_HLE_SITE_EXTFS_VOLMOUNT_INFO,/* fe74 ffsIDVolMountMessage ioBuffer->vmiMedia  */
	NS_HLE_SITE_EXTFS_HFS_PB,       /* fe75 ExtFSHFS paramBlock fields               */
	NS_HLE_SITE_EXTFS_NAME_IN,      /* fe75 ioNamePtr / ppNamePtr bytes we read      */
	NS_HLE_SITE_EXTFS_NAME_OUT,     /* fe75 ioNamePtr bytes we write                 */
	NS_HLE_SITE_EXTFS_IOBUF,        /* fe75 fs_read/fs_write ioBuffer                */
	NS_HLE_SITE_EXTFS_VOLPARMS,     /* fe75 GetVolParms ioBuffer                     */
	NS_HLE_SITE_EXTFS_FCB,          /* fe75 FCB returned by UTResolveFCB & co        */
	NS_HLE_SITE_EXTFS_WDCB,         /* fe75 WDCB returned by UTResolveWDCB           */
	NS_HLE_SITE_EXTFS_VCB,          /* fe75 VCB (FSM argument, fcbVPtr, wdVCBPtr)    */
	NS_HLE_SITE_DISK_PRIME_BUF,     /* DiskPrime ioBuffer                            */
	NS_HLE_SITE_CDROM_PRIME_BUF,    /* CDROMPrime ioBuffer                           */
	NS_HLE_SITE_SONY_PRIME_BUF,     /* SonyPrime ioBuffer                            */
	/* #1967: the rest of #1759's Class A that the recipe arm reaches, plus two
	 * cheap same-driver rows.  Call-site helpers: hle_guest_guard.h. */
	NS_HLE_SITE_EXTFS_COMM_STACK,   /* fe74 EmulOp: 68k stack args + result word     */
	NS_HLE_SITE_EXTFS_HFS_STACK,    /* fe75 EmulOp: 68k stack args + result word     */
	NS_HLE_SITE_ADB_OP_BLOCK,       /* ADBOp: dataBuffPtr word at A0                 */
	NS_HLE_SITE_ADB_OP_BUF,         /* ADBOp: the data buffer ADBOp() reads/writes   */
	NS_HLE_SITE_EMULOP_STACK,       /* PUT_SCRAP/GET_SCRAP/DEBUG_STR 68k stack args  */
	NS_HLE_SITE_SCRAP_PUT_BUF,      /* PutScrap data block copied to the host        */
	NS_HLE_SITE_DEBUG_STR,          /* DebugStr Pascal string                        */
	NS_HLE_SITE_AUDIO_SOURCE_OUT,   /* AudioDispatch GetSource: *source output word  */
	NS_HLE_SITE_AUDIO_INFO_OUT,     /* AudioDispatch GetInfo: infoPtr record         */
	NS_HLE_SITE_AUDIO_INFO_LIST,    /* GetInfo *Available: the new handle's block    */
	NS_HLE_SITE_SONY_CONTROL_BUF,   /* SonyControl 'SC' csParam+2 track buffer       */
	NS_HLE_SITE_SONY_STATUS_BUF,    /* SonyStatus 6 csParam+2 format list            */
	/* #2017: COUNT-ONLY sites (ns_hle_guest_span_count).  They keep their own
	 * witness lines ([EXTFS-ICON], [RSRC-CHECKLOAD]) and are listed here only so
	 * their refusals reach the unbudgeted REPORT the e2e runners read. */
	NS_HLE_SITE_EXTFS_ICON,         /* fe74 ffsGetIconMessage icon buffer            */
	NS_HLE_SITE_CHECKLOAD_NATIVE,   /* check_load_invoc/named_check_load_invoc spans */
	NS_HLE_SITE_CHECKLOAD_EMULOP,   /* 68k OP_CHECKLOAD (fe73) spans                 */
	/* #1695 video path: the NDRV Control/Status handlers in video.cpp (call-site
	 * helpers: hle_guest_guard.h).  Refusal = the OSErr the handler already
	 * returns on another path; nothing is written first. */
	NS_HLE_SITE_VIDEO_CONTROL_PARAM,/* Control: csParam record, per-csCode extent    */
	NS_HLE_SITE_VIDEO_STATUS_PARAM, /* Status: csParam record, per-csCode extent     */
	NS_HLE_SITE_VIDEO_SET_ENTRIES,  /* cscSetEntries csTable ColorSpec[] (read)      */
	NS_HLE_SITE_VIDEO_GET_ENTRIES,  /* cscGetEntries csTable ColorSpec[] (written)   */
	NS_HLE_SITE_VIDEO_GAMMA_USER,   /* cscSetGamma csGTable: caller's GammaTbl       */
	NS_HLE_SITE_VIDEO_GAMMA_TABLE,  /* csSave->gammaTable: the driver's own copy     */
	NS_HLE_SITE_VIDEO_CURSOR_REC,   /* cscSetHardwareCursor CursorImage/handles/maps */
	NS_HLE_SITE_VIDEO_CURSOR_DATA,  /* ... the 32-byte image and mask bit data       */
	NS_HLE_SITE_VIDEO_VPBLOCK,      /* cscGetVideoParameters csVPBlockPtr record     */
	NS_HLE_SITE_E2E_OBSERVER,       /* bounded lifecycle observation reads */
	NS_HLE_SITE_UI_SNAPSHOT,        /* copied UI observation reads */
	NS_HLE_SITE_AUDIO_NATIVE_DESCRIPTOR, /* CPU-thread AWACS descriptor fields */
	NS_HLE_SITE_AUDIO_NATIVE_SAMPLES,    /* CPU-thread AWACS sample copy */
	NS_HLE_SITE_AUDIO_INTERRUPT_STATE,   /* CPU-thread mixer result pointer */
	NS_HLE_SITE_AUDIO_INTERRUPT_DESCRIPTOR, /* CPU-thread mixer descriptor */
	NS_HLE_SITE_AUDIO_INTERRUPT_SAMPLES, /* CPU-owned copy before SDL handoff */
	NS_HLE_SITE_SCRAP_IMPORT_FILL,  /* #3741 GetScrap stub FILL: host bytes into the guest block (write) */
	NS_HLE_SITE_SOUNDIN_PB,         /* .AppleSoundInput Device Manager ParamBlockRec */
	NS_HLE_SITE_SOUNDIN_BUF,        /* .AppleSoundInput ioBuffer sample write */
	NS_HLE_SITE_SOUNDIN_INFO_BUF,   /* .AppleSoundInput siDeviceName bufferptr write */
	NS_HLE_SITE_SOUNDIN_INFO_LIST,  /* .AppleSoundInput NewHandle master-ptr/block write */
	NS_HLE_SITE_WEBCAM_PARAM,       /* 0xfe7f 'NSCM' grab request parameter block    */
	NS_HLE_SITE_WEBCAM_BUF,         /* 0xfe7f 'NSCM' grab destination frame write    */
	NS_HLE_SITE_XPRAM_BUF,          /* OP_XPRAM1 guest buffer read/write             */
	NS_HLE_SITE_SCSI_STACK,         /* OP_SCSI_DISPATCH 68k stack args + result word */
	NS_HLE_SITE_SCSI_CDB,           /* SCSICmd CDB guest span                        */
	NS_HLE_SITE_SCSI_TIB,           /* exec_tib TIB records & scAdd/scMove/Complete  */
	NS_HLE_SITE_SCSI_BUF,           /* exec_tib scInc/scNoInc data buffer span       */
	NS_HLE_SITE_AUDIO_PARAMS,       /* AudioDispatch ComponentParameters header/args */
	NS_HLE_SITE_GUEST_AGENT_BUF,    /* 0xfe67 [SHEEPSTATION-AGENT] guest request/reply buffer */
	NS_HLE_SITE_VIDEO_IMPORT_TABLE, /* VideoSetDriverImports CFM import table (56 B) */
	NS_HLE_SITE_VIDEO_PB,           /* VideoControl/VideoStatus ParamBlockRec        */
	NS_HLE_SITE_VIDEO_DRIVER_INIT,  /* VideoDoDriverIO DriverInitInfo.deviceEntry    */
	NS_HLE_SITE_SERIAL_DCE,         /* Serial* DCtlEntry dCtlRefNum                  */
	NS_HLE_SITE_SERIAL_PB,          /* Serial* ParamBlockRec                         */
	NS_HLE_SITE_SERIAL_BUF,         /* SerialPrimeIn/Out ioBuffer guest span         */
	NS_HLE_SITE_CDROM_TOC_BUF,      /* CDROMControl(100) ReadTOC guest output buffer */
	NS_HLE_SITE_CDROM_STATUS_BUF,   /* CDROMStatus(6) format list guest output       */
	NS_HLE_SITE_COUNT
};

/* Stable short name ("extfs-hfs-pb", ...), never NULL; "unknown" out of range. */
const char *ns_hle_site_name(int site);

/* CONTIGUOUS: host pointer for all of [addr, addr+len), or NULL.  len == 0 is
 * refused, as in vm_guest_buffer_host_ex(); a caller with nothing to touch must
 * not ask. */
uint8_t *ns_hle_guest_span(int site, uint32_t addr, uint32_t len);

/* PAGE-WISE: 1 when every page of [addr, addr+len) resolves, else 0.  len == 0
 * returns 1 WITHOUT a helper call (nothing will be touched) and is not counted. */
int ns_hle_guest_fields_ok(int site, uint32_t addr, uint32_t len);

/* Intent follows vm_guest_buffer.h: this is host-backing admission, not PP. */
uint8_t *ns_hle_guest_span_access(int site, uint32_t addr, uint32_t len, int access);
int ns_hle_guest_fields_ok_access(int site, uint32_t addr, uint32_t len, int access);

/* COUNT-ONLY: record one answer that the caller obtained from
 * vm_guest_buffer_host_ex() itself, without printing a witness line (the caller
 * has its own).  `ok` is the served/refused verdict, `reason` its VMGB_* code.
 * An out-of-range site is ignored. */
void ns_hle_guest_span_count(int site, uint32_t addr, int ok, int reason);

/* Print one [HLE-GUEST-SPAN] REPORT line per site with a non-zero call count,
 * or a NONE line.  An exit handler on every run since #2017; safe to call at
 * any time. */
void ns_hle_guest_span_report(void);

#ifdef __cplusplus
}
#endif

#endif
