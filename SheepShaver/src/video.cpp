/*
 *  video.cpp - Video/graphics emulation
 *
 *  SheepShaver (C) 1997-2008 Marc Hellwig and Christian Bauer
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

/*
 * TODO
 * - check for supported modes ???
 */

#include <stdio.h>
#include <string.h>

#include "sysdeps.h"
#include "video.h"
#include "gfxaccel.h"
#include "video_defs.h"
#include "prefs.h"
#include "main.h"
#include "adb.h"
#include "macos_util.h"
#include "user_strings.h"
#include "version.h"
#include "thunks.h"
#include "device_state_codec.h"
#include "video_ndrv_abi.h"
#include "native_display_modes.h"
#include "display_resize_control.h"
#include <chrono>
#include "machine_profile.h"
#include "rom_patches.h"
#include "display_modes.h"	// #632: advertised resolutions + nearest-mode pick
#include "rsrc_patches.h"
#include "nk_checkpoint.h"
#include "vm_shadow_map.h"
#if EMULATED_PPC
extern int NsDisplayResizeOuterDepth();
#else
static int NsDisplayResizeOuterDepth() { return 0; }
#endif
#include "emul_op.h"			// #632: M68K_RTS for the Display Manager call stub
#include "hle_guest_guard.h"		// #1695: resolve-or-refuse for guest pointers below

#include <atomic>
#include <mutex>
#include <stdlib.h>

#define DEBUG 0
#include "debug.h"


// Global variables
bool video_activated = false;		// Flag: video display activated, mouse and keyboard data valid
uint32 screen_base = 0;				// Frame buffer base address
int cur_mode;						// Number of current video mode (index in VModes array)
int display_type = DIS_INVALID;		// Current display type
rgb_color mac_pal[256];
rgb_color mac_gamma[256];
uint8 remap_mac_be[256];
uint8 MacCursor[68] = {16, 1};	// Mac cursor image
// Provenance (L4): extended ARGB32 cursor buffer for 16x16 & 32x32 1-8-bit cursors
// (inspired by ibraud/SheepRazor SheepRazor/src/video.cpp, Isaac Braud, 74d93b1250 / HEAD,
// Tier 3 GPL-2.0-or-later). MacCursor[68] remains populated for 16x16 1-bit cursors.
VideoCursorImage MacCursorImage = {};
// Leaf lock guarding concurrent CPU/EmulOp cursor writes vs SDL/snapshot reads;
// never held across video_set_cursor() or SDL calls.
static std::mutex s_cursor_state_mutex;

void VideoSnapshotCursorState(VideoCursorImage *out_image, uint8 *out_mac_cursor68)
{
	std::lock_guard<std::mutex> lock(s_cursor_state_mutex);
	if (out_image)
		*out_image = MacCursorImage;
	if (out_mac_cursor68)
		memcpy(out_mac_cursor68, MacCursor, sizeof(MacCursor));
}

void VideoCommitCursorState(const VideoCursorImage &image, const uint8 *mac_cursor68)
{
	std::lock_guard<std::mutex> lock(s_cursor_state_mutex);
	if (mac_cursor68)
		memcpy(MacCursor, mac_cursor68, sizeof(MacCursor));
	MacCursorImage = image;
}


bool keyfile_valid;		// Flag: Keyfile is valid, enable full-screen modes


/*
 *  Video mode information (constructed by VideoInit())
 */

struct VideoInfo VModes[NS_VMODES_CAPACITY];


/*
 *  Driver local variables
 */

VidLocals *private_data = NULL;	// Pointer to driver local variables (there is only one display, so this is ok)

static long save_conf_id = APPLE_W_640x480;
static long save_conf_mode = APPLE_8_BIT;


/*
 *  #1695 video path -- guest pointers the NDRV Control/Status handlers read out
 *  of guest memory and then dereference.
 *
 *  WHY (technical).  VideoControl()/VideoStatus() receive the IOParam `pb` from
 *  the driver dispatch, read `param = *(pb + csParam)` out of it, and from there
 *  follow further guest-stored pointers: the ColorSpec[] array at csTable
 *  (cscSetEntries reads it, cscGetEntries WRITES into it), the caller's GammaTbl
 *  at csGTable, the CursorImage -> PixMap/BitMap handle chain, and the
 *  VPBlock at csVPBlockPtr.  All of them were dereferenced with the flat
 *  ReadMacInt/WriteMacInt/Mac2HostAddr accessors.  Under guest VM-on each can be
 *  a legal logical address above RAMSize whose translation pml_live_consult_ea()
 *  cannot see, and a flat access then walks off the NATMEM mapping -- the #1759
 *  Class-A shape that faulted as #1691 and #1758.  These sites now go through the
 *  #1958/#1967 per-site layer (hle_guest_guard.h), exactly as the ExtFS, Prime,
 *  ADB, audio and Sony sites do: page-wise admission where the code keeps its
 *  per-field accessors, one contiguous host pointer where host code walks bytes
 *  (the gamma lookup arrays, the cursor bit data, the gamma table copy).
 *
 *  WHY (plain).  If we cannot prove we can find the colour table (or cursor, or
 *  gamma table) the guest pointed us at, refuse that one driver call with an
 *  error it already knows how to get, instead of crashing or scribbling.
 *
 *  UNCHANGED ON VM-OFF.  With no paged MMU every non-MMIO span is served flat
 *  (VMGB_SERVED_FLAT_NO_MMU, #2017), and every SERVED answer is the pointer the
 *  flat accessor would have produced, so a run that prints no REFUSED witness
 *  behaved exactly as before.  NS_M18_HLE_GUEST_BUFFER_XLATE=0 restores the flat
 *  code at every site (hle_guest_guard.h).
 *
 *  WHAT THIS DOES NOT ESTABLISH.
 *   - Nothing about #2044's cause.  #2044's two measured instances drew at 32 bpp,
 *     where cscSetEntries returns controlErr before touching csTable and no CLUT
 *     is involved; these guards close a latent path, they do not explain wrong
 *     image colour tables.  No run has shown an above-RAMSize pointer at any of
 *     these sites (reach is UNMEASURED; the [HLE-GUEST-SPAN] REPORT counts it).
 *   - An admitted address INSIDE RAM is served by the same flat path as before,
 *     so the #1621 BLIND-REMAP case (an in-RAM logical page the NK maps elsewhere)
 *     is not detected here -- which is the class #2044 is SUSPECTED of.
 *   - Not covered, on purpose: `pb` itself (register-supplied, #1759 Class B) and
 *     Driver Gestalt's pb+csParam; the framebuffer writes of cscGrayPage (VRAM is
 *     not a vm_guest_buffer host region, so a span guard would refuse every one
 *     on a paged arm -- the same reason gfxaccel's NQD_fillrect/NQD_invrect are
 *     left to their own design on #1967); kInitializeCommand's DriverInitInfo
 *     copy; and the display-bridge readers in shared/SDL/video_sdl3.cpp, which
 *     have their own ns_bridge_ptr_ok() gate.
 */

/* Bytes of the csParam record VideoControl() touches for one csCode, measured
 * from the case arm's own accesses (and, for SetMode/SwitchMode, from the
 * backends' video_mode_change(), which reads VDSwitchInfoRec up to csBaseAddr).
 * 0 = the arm never dereferences `param`, so nothing is asked.  The LAST byte
 * touched, not the size of the Apple record, so an unused tail on an
 * unresolvable page is not refused.  tools/test_hle_guest_span.py re-derives
 * every entry from the case bodies and fails on a mismatch. */
static uint32 video_control_param_extent(int16 code)
{
	switch (code) {
		case cscSetMode:                    return csBaseAddr + 4;
		case cscSetEntries:                 return csCount + 2;
		case cscSetGamma:                   return csGTable + 4;
		case cscGrayPage:                   return csPage + 2;
		case cscSetGray:                    return 1;
		case cscSetInterrupt:               return 1;
		case cscSwitchMode:                 return csBaseAddr + 4;
		case cscSavePreferredConfiguration: return csData + 4;
		case cscSetHardwareCursor:          return 4;
		case cscDrawHardwareCursor:         return csCursorVisible + 4;
		default:                            return 0;
	}
}

/* The same for VideoStatus(); every non-zero entry is written by the handler. */
static uint32 video_status_param_extent(int16 code)
{
	switch (code) {
		case cscGetMode:                    return csBaseAddr + 4;
		case cscGetEntries:                 return csCount + 2;
		case cscGetPageCnt:                 return csPage + 2;
		case cscGetPageBase:                return csBaseAddr + 4;
		case cscGetGray:                    return 1;
		case cscGetInterrupt:               return 1;
		case cscGetGamma:                   return 4;
		case cscGetCurMode:                 return csBaseAddr + 4;
		case cscGetConnection:              return csDisplayComponent + 4;
		case cscGetPreferredConfiguration:  return csData + 4;
		case cscGetNextResolution:          return csMaxDepthMode + 2;
		case cscGetVideoParameters:         return csDeviceType + 4;
		case cscGetModeTiming:              return csTimingFlags + 4;
		case cscSupportsHardwareCursor:     return 4;
		case cscGetHardwareCursorDrawState: return csCursorSet + 4;
		default:                            return 0;
	}
}

/* One ColorSpec record (csValue, csRed, csGreen, csBlue); both entry handlers
 * step their table pointer by this and touch all four fields of each record. */
#define NS_VIDEO_COLORSPEC_SIZE 8u


// The historical registry-published PEF has no CFM imports and resolves these
// services from the host callback. The generated NewWorld PEF owns completion,
// VSL lifecycle, NameRegistry discovery, and its DriverServices ISR in guest
// code instead.
typedef int16 (*iocic_ptr)(void *, int16);
static uint32 iocic_tvect = 0;
static inline int16 IOCommandIsComplete(uintptr arg1, int16 arg2)
{
	return (int16)CallMacOS2(iocic_ptr, iocic_tvect, (void *)arg1, arg2);
}
typedef int16 (*vslnewis_ptr)(void *, uint32, uint32 *);
static uint32 vslnewis_tvect = 0;
static inline int16 VSLNewInterruptService(uintptr arg1, uint32 arg2, uintptr arg3)
{
	return (int16)CallMacOS3(vslnewis_ptr, vslnewis_tvect,
	                        (void *)arg1, arg2, (uint32 *)arg3);
}
typedef int16 (*vsldisposeis_ptr)(uint32);
static uint32 vsldisposeis_tvect = 0;
static inline int16 VSLDisposeInterruptService(uint32 arg1)
{
	return (int16)CallMacOS1(vsldisposeis_ptr, vsldisposeis_tvect, arg1);
}
typedef int16 (*vsldois_ptr)(uint32);
static uint32 vsldois_tvect = 0;
static uint64 video_vsl_do_calls = 0;
static uint64 video_vsl_do_errors = 0;
static int16 video_vsl_do_last_status = 0;
int16 VSLDoInterruptService(uint32 service_id)
{
	const int16 status = (int16)CallMacOS1(
	    vsldois_ptr, vsldois_tvect, service_id);
	video_vsl_do_calls++;
	video_vsl_do_last_status = status;
	if (status != noErr) {
		video_vsl_do_errors++;
		if (video_vsl_do_errors <= 8) {
			fprintf(stderr,
			        "[VIDEO-NDRV] VSLDoInterruptService #%llu "
			        "service=%08x status=%d\n",
			        (unsigned long long)video_vsl_do_calls,
			        (unsigned)service_id, (int)status);
		}
	}
	return status;
}

typedef void (*nqdmisc_ptr)(uint32, void *);
static uint32 nqdmisc_tvect = 0;
static uint64 video_host_nqdmisc_calls = 0;
void NQDMisc(uint32 arg1, uintptr arg2)
{
	video_host_nqdmisc_calls++;
	CallMacOS2(nqdmisc_ptr, nqdmisc_tvect, arg1, (void *)arg2);
}
static uint32 video_import_table = 0;
static bool video_private_native = false;
static bool video_stats_registered = false;
static bool video_stats_dumped = false;
static bool video_closure_live = false;
static uint32 video_stats_service = 0;
static uint32 video_stats_enabled = 0;
static uint32 video_stats_installed = 0;
static uint32 video_stats_source_enabled = 0;
static uint32 video_stats_isr_code = 0;
static uint32 video_stats_isr_toc = 0;
static uint32 video_stats_secondary_code = 0;
static uint32 video_stats_secondary_toc = 0;
static uint32 video_stats_ist_set = 0;
static uint32 video_stats_ist_member = 0;
static uint32 video_stats_bar1 = 0;
static uint32 video_stats_old_refcon = 0;
static uint32 video_stats_old_handler = 0;
static uint32 video_stats_old_enabler = 0;
static uint32 video_stats_old_disabler = 0;
static uint32 video_stats_saved_functions_valid = 0;
static uint32 video_stats_old_source_was_enabled = 0;
static int32 video_stats_lifecycle_last_status = 0;
static uint32 video_stats_lifecycle_errors = 0;
static uint32 video_stats_interrupt_installs = 0;
static uint32 video_stats_interrupt_restores = 0;
static uint32 video_stats_isr_calls = 0;
static uint32 video_stats_isr_handled = 0;
static uint32 video_stats_isr_not_handled = 0;
static uint32 video_stats_isr_returns = 0;
static uint32 video_stats_vsl_do_calls = 0;
static int32 video_stats_vsl_do_last_status = 0;
static uint32 video_stats_vsl_do_errors = 0;
static uint32 video_stats_secondary_pending = 0;
static uint32 video_stats_secondary_deferred = 0;
static uint32 video_stats_secondary_queue_calls = 0;
static uint32 video_stats_secondary_queue_coalesced = 0;
static uint32 video_stats_secondary_deferred_count = 0;
static int32 video_stats_secondary_queue_last_status = 0;
static uint32 video_stats_secondary_queue_errors = 0;
static uint32 video_stats_secondary_calls = 0;
static uint32 video_stats_secondary_running = 0;
static uint32 video_stats_secondary_skips = 0;
static uint32 video_stats_open_arm_pending = 0;
static uint32 video_stats_driver_io_depth = 0;
static uint32 video_stats_current_command = 0;
static uint32 video_stats_isr_during_driver_io = 0;
static uint32 video_stats_first_isr_seen = 0;
static uint32 video_stats_first_isr_depth = 0;
static uint32 video_stats_first_isr_command = 0;
static uint32 video_stats_open_stage = 0;
static uint32 video_stats_property_size = 0;
static int32 video_stats_open_failure_status = 0;
static uint32 video_stats_reg_entry[4] = {0, 0, 0, 0};
static uint32 video_stats_nqd_probe_armed = 0;
static uint32 video_stats_nqd_probe_state = 0;
static uint32 video_stats_nqd_probe_active = 0;
static uint32 video_stats_nqd_probe_task_attempts = 0;
static uint32 video_stats_nqd_probe_non_task_skips = 0;
static uint32 video_stats_nqd_probe_last_exec_level = 0;
static uint32 video_stats_nqd_probe_reg_command = 0;
static uint32 video_stats_nqd_probe_reg_kind = 0;
static uint32 video_stats_nqd_probe_hooks_installed = 0;
static uint32 video_stats_nqd_probe_draw_calls = 0;
static uint32 video_stats_nqd_probe_sync_calls = 0;
static uint32 video_stats_nqd_probe_inactive_calls = 0;
static uint32 video_stats_nqd_probe_first_params = 0;
static uint32 video_stats_nqd_probe_last_params = 0;
static uint32 video_stats_nqd_probe_op_calls[NS_VIDEO_NDRV_NQD_DRAW_OP_COUNT] = {};
static uint32 video_nqd_probe_logged_table = 0;
static uint32 video_nqd_probe_logged_state = 0;

static const char *VideoNativeOpenStageName(uint32 stage)
{
	switch (stage) {
	case NS_VIDEO_NDRV_OPEN_STAGE_DRIVER_IST_SIZE:
		return "driver-ist-size";
	case NS_VIDEO_NDRV_OPEN_STAGE_DRIVER_IST_GET:
		return "driver-ist-get";
	case NS_VIDEO_NDRV_OPEN_STAGE_AAPL_ADDRESS_SIZE:
		return "AAPL,address-size";
	case NS_VIDEO_NDRV_OPEN_STAGE_AAPL_ADDRESS_GET:
		return "AAPL,address-get";
	case NS_VIDEO_NDRV_OPEN_STAGE_ASSIGNED_ADDRESSES_SIZE:
		return "assigned-addresses-size";
	case NS_VIDEO_NDRV_OPEN_STAGE_ASSIGNED_ADDRESSES_GET:
		return "assigned-addresses-get";
	case NS_VIDEO_NDRV_OPEN_STAGE_REGISTRY_CONTRACT:
		return "registry-contract";
	case NS_VIDEO_NDRV_OPEN_STAGE_BAR_CONTRACT:
		return "bar-contract";
	case NS_VIDEO_NDRV_OPEN_STAGE_DEVICE_CONTRACT:
		return "device-contract";
	case NS_VIDEO_NDRV_OPEN_STAGE_GET_INTERRUPT_FUNCTIONS:
		return "GetInterruptFunctions";
	case NS_VIDEO_NDRV_OPEN_STAGE_VSL_NEW:
		return "VSLNewInterruptService";
	case NS_VIDEO_NDRV_OPEN_STAGE_INSTALL_INTERRUPT_FUNCTIONS:
		return "InstallInterruptFunctions";
	case NS_VIDEO_NDRV_OPEN_STAGE_COMPLETE:
		return "complete";
	case NS_VIDEO_NDRV_OPEN_STAGE_COMPLETE_NO_INTERRUPTS:
		return "complete-no-interrupts";
	default:
		return "none/unknown";
	}
}

static uint32 video_driver_data(uint32 data_offset)
{
	return video_import_table +
	       data_offset - NS_VIDEO_NDRV_IMPORT_HEADER_OFFSET;
}

static void VideoCaptureNativeDriverStats(void)
{
	if (video_import_table == 0)
		return;
	video_stats_service = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_SERVICE_ID_OFFSET));
	video_stats_enabled = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_VBL_ENABLED_OFFSET));
	video_stats_installed = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_INTERRUPT_INSTALLED_OFFSET));
	video_stats_source_enabled = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_SOURCE_ENABLED_OFFSET));
	video_stats_isr_code = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_ISR_TVECTOR_OFFSET));
	video_stats_isr_toc = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_ISR_TVECTOR_OFFSET + 4));
	video_stats_secondary_code = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_SECONDARY_TVECTOR_OFFSET));
	video_stats_secondary_toc = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_SECONDARY_TVECTOR_OFFSET + 4));
	video_stats_ist_set = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_DRIVER_IST_OFFSET));
	video_stats_ist_member = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_DRIVER_IST_OFFSET + 4));
	video_stats_bar1 = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_BAR1_BASE_OFFSET));
	video_stats_old_refcon = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_OLD_REFCON_OFFSET));
	video_stats_old_handler = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_OLD_HANDLER_OFFSET));
	video_stats_old_enabler = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_OLD_ENABLER_OFFSET));
	video_stats_old_disabler = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_OLD_DISABLER_OFFSET));
	video_stats_saved_functions_valid = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_SAVED_FUNCTIONS_VALID_OFFSET));
	video_stats_old_source_was_enabled = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_OLD_SOURCE_WAS_ENABLED_OFFSET));
	video_stats_lifecycle_last_status = (int32)ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_LIFECYCLE_LAST_STATUS_OFFSET));
	video_stats_lifecycle_errors = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_LIFECYCLE_ERRORS_OFFSET));
	video_stats_interrupt_installs = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_INTERRUPT_INSTALLS_OFFSET));
	video_stats_interrupt_restores = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_INTERRUPT_RESTORES_OFFSET));
	video_stats_isr_calls = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_ISR_CALLS_OFFSET));
	video_stats_isr_handled = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_ISR_HANDLED_OFFSET));
	video_stats_isr_not_handled = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_ISR_NOT_HANDLED_OFFSET));
	video_stats_isr_returns = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_ISR_RETURNS_OFFSET));
	video_stats_vsl_do_calls = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_VSL_DO_CALLS_OFFSET));
	video_stats_vsl_do_last_status = (int32)ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_VSL_DO_LAST_STATUS_OFFSET));
	video_stats_vsl_do_errors = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_VSL_DO_ERRORS_OFFSET));
	video_stats_secondary_pending = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_SECONDARY_PENDING_OFFSET));
	video_stats_secondary_deferred = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_SECONDARY_DEFERRED_OFFSET));
	video_stats_secondary_queue_calls = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_SECONDARY_QUEUE_CALLS_OFFSET));
	video_stats_secondary_queue_coalesced = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_SECONDARY_QUEUE_COALESCED_OFFSET));
	video_stats_secondary_deferred_count = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_SECONDARY_DEFERRED_COUNT_OFFSET));
	video_stats_secondary_queue_last_status = (int32)ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_SECONDARY_QUEUE_LAST_STATUS_OFFSET));
	video_stats_secondary_queue_errors = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_SECONDARY_QUEUE_ERRORS_OFFSET));
	video_stats_secondary_calls = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_SECONDARY_CALLS_OFFSET));
	video_stats_secondary_running = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_SECONDARY_RUNNING_OFFSET));
	video_stats_secondary_skips = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_SECONDARY_SKIPS_OFFSET));
	video_stats_open_arm_pending = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_OPEN_ARM_PENDING_OFFSET));
	video_stats_driver_io_depth = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_DRIVER_IO_DEPTH_OFFSET));
	video_stats_current_command = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_CURRENT_COMMAND_OFFSET));
	video_stats_isr_during_driver_io = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_ISR_DURING_DRIVER_IO_OFFSET));
	video_stats_first_isr_seen = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_FIRST_ISR_SEEN_OFFSET));
	video_stats_first_isr_depth = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_FIRST_ISR_DEPTH_OFFSET));
	video_stats_first_isr_command = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_FIRST_ISR_COMMAND_OFFSET));
	video_stats_open_stage = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_OPEN_STAGE_OFFSET));
	video_stats_property_size = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_PROPERTY_SIZE_OFFSET));
	video_stats_open_failure_status = (int32)ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_OPEN_FAILURE_STATUS_OFFSET));
	for (unsigned i = 0; i < 4; ++i)
		video_stats_reg_entry[i] = ReadMacInt32(
		    video_driver_data(NS_VIDEO_NDRV_REG_ENTRY_OFFSET + i * 4));
	video_stats_nqd_probe_armed = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_NQD_PROBE_ARMED_OFFSET));
	video_stats_nqd_probe_state = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_NQD_PROBE_STATE_OFFSET));
	video_stats_nqd_probe_active = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_NQD_PROBE_ACTIVE_OFFSET));
	video_stats_nqd_probe_task_attempts = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_NQD_PROBE_TASK_ATTEMPTS_OFFSET));
	video_stats_nqd_probe_non_task_skips = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_NQD_PROBE_NON_TASK_SKIPS_OFFSET));
	video_stats_nqd_probe_last_exec_level = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_NQD_PROBE_LAST_EXEC_LEVEL_OFFSET));
	video_stats_nqd_probe_reg_command = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_NQD_PROBE_REG_COMMAND_OFFSET));
	video_stats_nqd_probe_reg_kind = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_NQD_PROBE_REG_KIND_OFFSET));
	video_stats_nqd_probe_hooks_installed = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_NQD_PROBE_HOOKS_INSTALLED_OFFSET));
	video_stats_nqd_probe_draw_calls = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_NQD_PROBE_DRAW_CALLS_OFFSET));
	video_stats_nqd_probe_sync_calls = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_NQD_PROBE_SYNC_CALLS_OFFSET));
	video_stats_nqd_probe_inactive_calls = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_NQD_PROBE_INACTIVE_CALLS_OFFSET));
	video_stats_nqd_probe_first_params = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_NQD_PROBE_FIRST_PARAMS_OFFSET));
	video_stats_nqd_probe_last_params = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_NQD_PROBE_LAST_PARAMS_OFFSET));
	for (unsigned op = 0; op < NS_VIDEO_NDRV_NQD_DRAW_OP_COUNT; ++op)
		video_stats_nqd_probe_op_calls[op] = ReadMacInt32(
		    video_driver_data(NS_VIDEO_NDRV_NQD_PROBE_OP_CALLS_OFFSET + op * 4));
}

static void VideoObserveNativeNqdProbe(void)
{
	if (!video_closure_live || video_import_table == 0 ||
	    !MachineSheepStationDisplayAccelProbeEnabled())
		return;
	if (video_nqd_probe_logged_table != video_import_table) {
		video_nqd_probe_logged_table = video_import_table;
		video_nqd_probe_logged_state = 0;
	}
	const uint32 state = ReadMacInt32(
	    video_driver_data(NS_VIDEO_NDRV_NQD_PROBE_STATE_OFFSET));
	if (state != video_nqd_probe_logged_state) {
		video_nqd_probe_logged_state = state;
		VideoCaptureNativeDriverStats();
		fprintf(stderr,
		        "[SHEEPSTATION-QDDISP] ndrv_state state=%u hooks=%u "
		        "exec_level=%u reg_cmd=%u reg_kind=%u task_attempts=%u "
		        "non_task_skips=%u host_reentry_calls=%llu\n",
		        (unsigned)video_stats_nqd_probe_state,
		        (unsigned)video_stats_nqd_probe_hooks_installed,
		        (unsigned)video_stats_nqd_probe_last_exec_level,
		        (unsigned)video_stats_nqd_probe_reg_command,
		        (unsigned)video_stats_nqd_probe_reg_kind,
		        (unsigned)video_stats_nqd_probe_task_attempts,
		        (unsigned)video_stats_nqd_probe_non_task_skips,
		        (unsigned long long)video_host_nqdmisc_calls);
		fflush(stderr);
	}
}

static void VideoNativeDriverDumpStats(void)
{
	if (video_import_table == 0)
		return;
	if (video_stats_dumped)
		return;
	video_stats_dumped = true;
	/*
	 * A disconnected PEF closure may already have released or reused its data
	 * section. Only sample live guest storage; after Close/Finalize report the
	 * last snapshot taken at the native ABI boundary.
	 */
	if (video_closure_live)
		VideoCaptureNativeDriverStats();
	fprintf(stderr,
	        "[VIDEO-NDRV] guest service stats%s: service=%08x enabled=%u "
	        "interrupt={installed=%u source_enabled=%u "
	        "vector=%08x/%08x secondary_vector=%08x/%08x "
	        "ist=%08x/%u bar1=%08x "
	        "installs=%u restores=%u calls=%u handled=%u not_handled=%u returns=%u} "
	        "secondary={pending=%u deferred=%u running=%u queue_calls=%u "
	        "coalesced=%u deferred_count=%u queue_errors=%u queue_last=%d "
	        "calls=%u skips=%u} "
	        "saved={valid=%u prior_enabled=%u refcon=%08x handler=%08x "
	        "enabler=%08x disabler=%08x} "
	        "ordering={arm_pending=%u io_depth=%u current_command=%u "
	        "isr_during_io=%u first=%u/%u/%u} "
	        "lifecycle={errors=%u last=%d open_stage=%u/%s "
	        "open_failure=%d property_size=%u "
	        "reg_entry=%08x/%08x/%08x/%08x} "
	        "guestVSLDo={calls=%u errors=%u last=%d} "
	        "hostVSLDo={calls=%llu errors=%llu last=%d}\n",
	        video_closure_live ? "" : " (last ABI-boundary snapshot; closure closed)",
	        (unsigned)video_stats_service,
	        (unsigned)video_stats_enabled,
	        (unsigned)video_stats_installed,
	        (unsigned)video_stats_source_enabled,
	        (unsigned)video_stats_isr_code,
	        (unsigned)video_stats_isr_toc,
	        (unsigned)video_stats_secondary_code,
	        (unsigned)video_stats_secondary_toc,
	        (unsigned)video_stats_ist_set,
	        (unsigned)video_stats_ist_member,
	        (unsigned)video_stats_bar1,
	        (unsigned)video_stats_interrupt_installs,
	        (unsigned)video_stats_interrupt_restores,
	        (unsigned)video_stats_isr_calls,
	        (unsigned)video_stats_isr_handled,
	        (unsigned)video_stats_isr_not_handled,
	        (unsigned)video_stats_isr_returns,
	        (unsigned)video_stats_secondary_pending,
	        (unsigned)video_stats_secondary_deferred,
	        (unsigned)video_stats_secondary_running,
	        (unsigned)video_stats_secondary_queue_calls,
	        (unsigned)video_stats_secondary_queue_coalesced,
	        (unsigned)video_stats_secondary_deferred_count,
	        (unsigned)video_stats_secondary_queue_errors,
	        (int)video_stats_secondary_queue_last_status,
	        (unsigned)video_stats_secondary_calls,
	        (unsigned)video_stats_secondary_skips,
	        (unsigned)video_stats_saved_functions_valid,
	        (unsigned)video_stats_old_source_was_enabled,
	        (unsigned)video_stats_old_refcon,
	        (unsigned)video_stats_old_handler,
	        (unsigned)video_stats_old_enabler,
	        (unsigned)video_stats_old_disabler,
	        (unsigned)video_stats_open_arm_pending,
	        (unsigned)video_stats_driver_io_depth,
	        (unsigned)video_stats_current_command,
	        (unsigned)video_stats_isr_during_driver_io,
	        (unsigned)video_stats_first_isr_seen,
	        (unsigned)video_stats_first_isr_depth,
	        (unsigned)video_stats_first_isr_command,
	        (unsigned)video_stats_lifecycle_errors,
	        (int)video_stats_lifecycle_last_status,
	        (unsigned)video_stats_open_stage,
	        VideoNativeOpenStageName(video_stats_open_stage),
	        (int)video_stats_open_failure_status,
	        (unsigned)video_stats_property_size,
	        (unsigned)video_stats_reg_entry[0],
	        (unsigned)video_stats_reg_entry[1],
	        (unsigned)video_stats_reg_entry[2],
	        (unsigned)video_stats_reg_entry[3],
	        (unsigned)video_stats_vsl_do_calls,
	        (unsigned)video_stats_vsl_do_errors,
	        (int)video_stats_vsl_do_last_status,
	        (unsigned long long)video_vsl_do_calls,
	        (unsigned long long)video_vsl_do_errors,
	        (int)video_vsl_do_last_status);
	if (MachineSheepStationDisplayAccelProbeEnabled() ||
	    video_stats_nqd_probe_armed != 0 ||
	    video_stats_nqd_probe_state != 0) {
		fprintf(stderr,
		        "[SHEEPSTATION-QDDISP] ndrv_summary armed=%u state=%u "
		        "active=%u hooks=%u exec_level=%u reg_cmd=%u reg_kind=%u "
		        "task_attempts=%u non_task_skips=%u draw_calls=%u "
		        "sync_calls=%u inactive_calls=%u first_params=0x%08x "
		        "last_params=0x%08x ops=[%u,%u,%u,%u,%u,%u,%u,%u] "
		        "host_reentry_calls=%llu\n",
		        (unsigned)video_stats_nqd_probe_armed,
		        (unsigned)video_stats_nqd_probe_state,
		        (unsigned)video_stats_nqd_probe_active,
		        (unsigned)video_stats_nqd_probe_hooks_installed,
		        (unsigned)video_stats_nqd_probe_last_exec_level,
		        (unsigned)video_stats_nqd_probe_reg_command,
		        (unsigned)video_stats_nqd_probe_reg_kind,
		        (unsigned)video_stats_nqd_probe_task_attempts,
		        (unsigned)video_stats_nqd_probe_non_task_skips,
		        (unsigned)video_stats_nqd_probe_draw_calls,
		        (unsigned)video_stats_nqd_probe_sync_calls,
		        (unsigned)video_stats_nqd_probe_inactive_calls,
		        (unsigned)video_stats_nqd_probe_first_params,
		        (unsigned)video_stats_nqd_probe_last_params,
		        (unsigned)video_stats_nqd_probe_op_calls[0],
		        (unsigned)video_stats_nqd_probe_op_calls[1],
		        (unsigned)video_stats_nqd_probe_op_calls[2],
		        (unsigned)video_stats_nqd_probe_op_calls[3],
		        (unsigned)video_stats_nqd_probe_op_calls[4],
		        (unsigned)video_stats_nqd_probe_op_calls[5],
		        (unsigned)video_stats_nqd_probe_op_calls[6],
		        (unsigned)video_stats_nqd_probe_op_calls[7],
		        (unsigned long long)video_host_nqdmisc_calls);
		fflush(stderr);
	}
}

void VideoNativeDriverPrepareShutdown(void)
{
	/*
	 * Normal guest power-off releases guest RAM before C atexit handlers run.
	 * Capture and print the NDRV's guest-owned counters while that RAM is still
	 * mapped; VideoNativeDriverDumpStats is idempotent, so its registered atexit
	 * invocation remains the timeout/SIGTERM fallback and otherwise does nothing.
	 */
	VideoNativeDriverDumpStats();
}

static void VideoSetDriverVBLActive(bool active)
{
	if (video_import_table != 0)
		WriteMacInt32(
		    video_driver_data(NS_VIDEO_NDRV_VBL_ENABLED_OFFSET),
		    active ? 1 : 0);
}

static void VideoSyncDriverVBLState(void)
{
	if (video_import_table != 0)
		VideoCaptureNativeDriverStats();
	VideoObserveNativeNqdProbe();
	if (private_data != NULL && video_import_table != 0)
		private_data->vslServiceID =
		    video_stats_service;
	if (private_data != NULL && video_import_table != 0)
		private_data->interruptsEnabled =
		    video_stats_enabled != 0;
}

bool VideoDriverOwnsVBL(void)
{
	return video_closure_live && video_import_table != 0 &&
	       ReadMacInt32(
	           video_driver_data(
	               NS_VIDEO_NDRV_INTERRUPT_INSTALLED_OFFSET)) != 0 &&
	       ReadMacInt32(
	           video_driver_data(NS_VIDEO_NDRV_SERVICE_ID_OFFSET)) != 0;
}

/*
 * CFM resolves this table from imports declared by VideoDriverStub.i, then the
 * DoDriverIO PEF passes its guest address in r8 before entering EXEC_NATIVE.
 * This is the driver/library boundary: the host never guesses a TVector and
 * never performs a nested early-boot FindLibSymbol lookup.
 */
bool VideoSetDriverImports(uint32 table)
{
	const uint32 import_table_size =
	    (NS_VIDEO_NDRV_NQD_MISC_OFFSET - NS_VIDEO_NDRV_IMPORT_HEADER_OFFSET) + 4u;
	if (table == 0 ||
	    !hle_guest_fields_ok_access(NS_HLE_SITE(VIDEO_IMPORT_TABLE), table,
	                                import_table_size, VMGB_ACCESS_READ) ||
	    ReadMacInt32(table + 0) != NS_VIDEO_NDRV_MAGIC ||
	    ReadMacInt32(table + 4) != NS_VIDEO_NDRV_VERSION ||
	    ReadMacInt32(table + 8) != NS_VIDEO_NDRV_IMPORT_COUNT) {
		fprintf(stderr,
		        "[VIDEO-NDRV] rejected import table @0x%08x "
		        "(magic/version/count mismatch)\n", (unsigned)table);
		return false;
	}

	const uint32 imports[NS_VIDEO_NDRV_IMPORT_COUNT] = {
		ReadMacInt32(table + NS_VIDEO_NDRV_IO_COMPLETE_OFFSET -
		             NS_VIDEO_NDRV_IMPORT_HEADER_OFFSET),
		ReadMacInt32(table + NS_VIDEO_NDRV_GET_INTERRUPT_FUNCTIONS_OFFSET -
		             NS_VIDEO_NDRV_IMPORT_HEADER_OFFSET),
		ReadMacInt32(table + NS_VIDEO_NDRV_INSTALL_INTERRUPT_FUNCTIONS_OFFSET -
		             NS_VIDEO_NDRV_IMPORT_HEADER_OFFSET),
		ReadMacInt32(table + NS_VIDEO_NDRV_QUEUE_SECONDARY_INTERRUPT_HANDLER_OFFSET -
		             NS_VIDEO_NDRV_IMPORT_HEADER_OFFSET),
		ReadMacInt32(table + NS_VIDEO_NDRV_CURRENT_EXECUTION_LEVEL_OFFSET -
		             NS_VIDEO_NDRV_IMPORT_HEADER_OFFSET),
		ReadMacInt32(table + NS_VIDEO_NDRV_REGISTRY_PROPERTY_GET_SIZE_OFFSET -
		             NS_VIDEO_NDRV_IMPORT_HEADER_OFFSET),
		ReadMacInt32(table + NS_VIDEO_NDRV_REGISTRY_PROPERTY_GET_OFFSET -
		             NS_VIDEO_NDRV_IMPORT_HEADER_OFFSET),
		ReadMacInt32(table + NS_VIDEO_NDRV_VSL_NEW_OFFSET -
		             NS_VIDEO_NDRV_IMPORT_HEADER_OFFSET),
		ReadMacInt32(table + NS_VIDEO_NDRV_VSL_DISPOSE_OFFSET -
		             NS_VIDEO_NDRV_IMPORT_HEADER_OFFSET),
		ReadMacInt32(table + NS_VIDEO_NDRV_VSL_DO_OFFSET -
		             NS_VIDEO_NDRV_IMPORT_HEADER_OFFSET),
		ReadMacInt32(table + NS_VIDEO_NDRV_NQD_MISC_OFFSET -
		             NS_VIDEO_NDRV_IMPORT_HEADER_OFFSET),
	};
	for (uint32 i = 0; i < NS_VIDEO_NDRV_IMPORT_COUNT; ++i) {
		if (imports[i] == 0) {
			fprintf(stderr,
			        "[VIDEO-NDRV] rejected unresolved import %u/%u "
			        "from table @0x%08x\n",
			        (unsigned)(i + 1),
			        (unsigned)NS_VIDEO_NDRV_IMPORT_COUNT,
			        (unsigned)table);
			return false;
		}
	}

	const bool changed =
		vsldois_tvect != imports[9] ||
		nqdmisc_tvect != imports[10] ||
		video_import_table != table;
	vsldois_tvect = imports[9];
	nqdmisc_tvect = imports[10];
	if (video_import_table != table) {
		video_nqd_probe_logged_table = table;
		video_nqd_probe_logged_state = 0;
		video_host_nqdmisc_calls = 0;
	}
	video_import_table = table;
	if (!video_stats_registered) {
		atexit(VideoNativeDriverDumpStats);
		video_stats_registered = true;
	}

	if (changed) {
		fprintf(stderr,
		        "[VIDEO-NDRV] accepted CFM import table @0x%08x: "
		        "IOComplete=%08x DriverServices={GetInterruptFunctions=%08x "
		        "InstallInterruptFunctions=%08x QueueSecondary=%08x "
		        "CurrentExecutionLevel=%08x} "
		        "NameRegistry={GetSize=%08x Get=%08x} "
		        "VSL={%08x,%08x,%08x} "
		        "NQDMisc=%08x gamma_scratch=%u\n",
		        (unsigned)table, (unsigned)imports[0],
		        (unsigned)imports[1], (unsigned)imports[2],
		        (unsigned)imports[3], (unsigned)imports[4],
		        (unsigned)imports[5], (unsigned)imports[6],
		        (unsigned)imports[7], (unsigned)imports[8],
		        (unsigned)imports[9],
		        (unsigned)nqdmisc_tvect,
		        (unsigned)NS_VIDEO_NDRV_GAMMA_SIZE);

		/* #681 Step 0: the import table holds guest TVectors; the CODE address
		 * behind each is what a PC probe needs, and (unlike the heap TVector)
		 * it is a stable library address across boots -- DriverServicesLib's
		 * entries are already pinned at 0x50184b18/0x50184c84 for the same
		 * reason. Dereference the three VSL TVectors so VSLNewInterruptService
		 * can be probed on the ATI arm, where our NDRV is not loaded and this
		 * table therefore never appears. */
		const uint32 vsl_new_code = hle_guest_fields_ok_access(
		    NS_HLE_SITE(VIDEO_IMPORT_TABLE), imports[7], 4u, VMGB_ACCESS_READ)
		    ? ReadMacInt32(imports[7]) : 0u;
		const uint32 vsl_disp_code = hle_guest_fields_ok_access(
		    NS_HLE_SITE(VIDEO_IMPORT_TABLE), imports[8], 4u, VMGB_ACCESS_READ)
		    ? ReadMacInt32(imports[8]) : 0u;
		const uint32 vsl_do_code = hle_guest_fields_ok_access(
		    NS_HLE_SITE(VIDEO_IMPORT_TABLE), imports[9], 4u, VMGB_ACCESS_READ)
		    ? ReadMacInt32(imports[9]) : 0u;
		fprintf(stderr, "[VIDEO-NDRV] VSL TVector -> code: new=%08x->%08x "
		        "dispose=%08x->%08x do=%08x->%08x\n",
		        (unsigned)imports[7], (unsigned)vsl_new_code,
		        (unsigned)imports[8], (unsigned)vsl_disp_code,
		        (unsigned)imports[9], (unsigned)vsl_do_code);
	}
	return true;
}

void VideoSetLegacyDriverMode(void)
{
	video_import_table = 0;
	video_closure_live = false;
}


// Prototypes
static int16 set_gamma(VidLocals *csSave, uint32 gamma);


/*
 *  Tell whether window/screen is activated or not (for mouse/keyboard polling)
 */
 
bool VideoActivated(void)
{
	return video_activated;	
}


/*
 *  Create RGB snapshot of current screen
 */

bool VideoSnapshot(int xsize, int ysize, uint8 *p)
{
	if (display_type == DIS_WINDOW) {
		uint8 *screen = (uint8 *)private_data->saveBaseAddr;
		uint32 row_bytes = VModes[cur_mode].viRowBytes;	
		uint32 y2size = VModes[cur_mode].viYsize;
		uint32 x2size = VModes[cur_mode].viXsize;
		for (int j=0;j<ysize;j++) {
			for (int i=0;i<xsize;i++) {
				*p++ = mac_pal[screen[uint32(float(j)*float(y2size)/float(ysize))*row_bytes+uint32(float(i)*float(x2size)/float(xsize))]].red;
				*p++ = mac_pal[screen[uint32(float(j)*float(y2size)/float(ysize))*row_bytes+uint32(float(i)*float(x2size)/float(xsize))]].green;
				*p++ = mac_pal[screen[uint32(float(j)*float(y2size)/float(ysize))*row_bytes+uint32(float(i)*float(x2size)/float(xsize))]].blue;
			}
		}
		return true;
	}
	return false;
}


/*
 *  Determine whether we should use the hardware or software cursor, and return true for the former, false for the latter.
 *  Currently we use the hardware cursor if we can, but perhaps this can be made a preference someday.
 */

static bool UseHardwareCursor(void)
{
	return video_can_change_cursor();
}


/*
 *  Video driver open routine
 */

static int16 VideoOpen(uint32 pb, VidLocals *csSave)
{
	D(bug("Video Open\n"));

	// Set up VidLocals
	csSave->saveBaseAddr = screen_base;
	fprintf(stderr, "[M12-VIDEO] VideoOpen: saveBaseAddr=0x%08x (screen_base)\n",
	        (unsigned)screen_base);
	csSave->saveData = VModes[cur_mode].viAppleID;// First mode ...
	csSave->saveMode = VModes[cur_mode].viAppleMode;
	csSave->savePage = 0;
	{
		const uint32 open_mode = VModes[cur_mode].viAppleMode;
		const uint32 open_bits = (open_mode >= APPLE_1_BIT && open_mode <= APPLE_32_BIT)
			? (1u << (open_mode - APPLE_1_BIT)) : 0;
		VideoRecordConfirmedModeSwitch(VModes[cur_mode].viAppleID, open_mode,
		                               open_bits, open_bits,
		                               VModes[cur_mode].viRowBytes,
		                               (int)VModes[cur_mode].viXsize,
		                               (int)VModes[cur_mode].viYsize,
		                               screen_base);
	}
	csSave->saveVidParms = 0;			// Add the right table
	csSave->luminanceMapping = false;
	csSave->cursorHardware = UseHardwareCursor();
	csSave->cursorX = 0;
	csSave->cursorY = 0;
	csSave->cursorVisible = 0;
	csSave->cursorSet = 0;
	csSave->cursorHotFlag = false;
	csSave->cursorHotX = 0;
	csSave->cursorHotY = 0;

	// Find and set default gamma table.
	if (!video_private_native) {
		csSave->gammaTable = 0;
		csSave->maxGammaTableSize = 0;
	}
	const int16 gamma_status = set_gamma(csSave, 0);
	if (gamma_status != noErr)
		return gamma_status;

	if (video_private_native) {
		/*
		 * The generated NewWorld PEF registers VSL after this leaf returns.
		 * Recursive guest entry here parks the early native-driver loader.
		 */
		csSave->vslServiceID = 0;
		csSave->interruptsEnabled = false;
	} else {
		// Preserve the historical registry-driver lifecycle byte-for-byte.
		SheepVar32 theServiceID = 0;
		VSLNewInterruptService(csSave->regEntryID,
		                       FOURCC('v','b','l',' '),
		                       theServiceID.addr());
		csSave->vslServiceID = theServiceID.value();
		csSave->interruptsEnabled = true;
	}

	return noErr;
}


/*
 *  Video driver control routine
 */

static bool allocate_gamma_table(VidLocals *csSave, uint32 size)
{
	if (video_private_native) {
		/*
		 * The generated PEF owns a bounded scratch area. Never enter
		 * NewPtrSys/DisposePtr recursively from the NewWorld native leaf.
		 */
		return csSave->gammaTable != 0 &&
		       size <= csSave->maxGammaTableSize;
	}
	if (size > csSave->maxGammaTableSize) {
		if (csSave->gammaTable) {
			Mac_sysfree(csSave->gammaTable);
			csSave->gammaTable = 0;
			csSave->maxGammaTableSize = 0;
		}
		if ((csSave->gammaTable = Mac_sysalloc(size)) == 0)
			return false;
		csSave->maxGammaTableSize = size;
	}
	return true;
}

 static inline uint8 max(uint8 a, uint8 b) {
	 return a > b? a : b;
 }

/* #1695: the driver's own gamma table could not be resolved.  Detach it rather
 * than free it -- on the native NDRV path gammaTable points into the driver's
 * data section (VideoDoDriverIO), which DisposePtr must never see -- leaving the
 * same "no gamma table" state allocate_gamma_table() leaves on memFullErr, which
 * cscSetEntries handles by skipping correction.  Costs at most one leaked
 * system-heap block per refusal on the legacy path; no run has shown one. */
static int16 gamma_table_unresolved(VidLocals *csSave)
{
	csSave->gammaTable = 0;
	csSave->maxGammaTableSize = 0;
	return memFullErr;
}

// Palette entries as the guest set them, and what gamma made of them. mac_pal holds
// only the result, so a gamma change alone could not reach an indexed screen (#314).
static rgb_color pal_source[256];
static rgb_color pal_applied[256];
static bool pal_known[256];	// the guest has set this entry

static void regamma_indexed_palette(const VidLocals *csSave)
{
	if (IsDirectMode(csSave->saveMode))
		return;
	for (int i = 0; i < 256; i++) {
		rgb_color &pal = mac_pal[i];
		// Leave an entry the guest never set, and one a snapshot restore replaced
		// without its source color, until the guest sets it.
		if (!pal_known[i] || pal.red != pal_applied[i].red || pal.green != pal_applied[i].green ||
		    pal.blue != pal_applied[i].blue)
			continue;
		pal.red = mac_gamma[pal_source[i].red].red;
		pal.green = mac_gamma[pal_source[i].green].green;
		pal.blue = mac_gamma[pal_source[i].blue].blue;
		pal_applied[i] = pal;
	}
	video_set_palette();
}

static int16 set_gamma(VidLocals *csSave, uint32 gamma)
{
	if (gamma == 0) { // Build linear ramp, 256 entries

		// Allocate new table, if necessary
		if (!allocate_gamma_table(csSave, SIZEOF_GammaTbl + 256))
			return memFullErr;
		/* #1695: our own table (Mac_sysalloc or driver data), written per field
		 * below; checked before the first write. */
		if (!hle_guest_fields_ok(NS_HLE_SITE(VIDEO_GAMMA_TABLE), csSave->gammaTable, SIZEOF_GammaTbl + 256))
			return gamma_table_unresolved(csSave);

		// Initialize header
		WriteMacInt16(csSave->gammaTable + gVersion, 0);		// A  version 0 style of the GammaTbl structure
		WriteMacInt16(csSave->gammaTable + gType, 0);			// Frame buffer hardware invariant
		WriteMacInt16(csSave->gammaTable + gFormulaSize, 0);	// No formula data, just correction data
		WriteMacInt16(csSave->gammaTable + gChanCnt, 1);		// Apply same correction to Red, Green, & Blue
		WriteMacInt16(csSave->gammaTable + gDataCnt, 256);		// gDataCnt == 2^^gDataWidth
		WriteMacInt16(csSave->gammaTable + gDataWidth, 8);		// 8 bits of significant data per entry

		// Build the linear ramp
		uint32 p = csSave->gammaTable + gFormulaData;
		
		for (int i=0; i<256; i++) {
			WriteMacInt8(p + i, i);
			mac_gamma[i].red = mac_gamma[i].green = mac_gamma[i].blue = i;
		}
		video_set_gamma(256);
		regamma_indexed_palette(csSave);
	} else { // User-supplied gamma table

		/* #1695: csGTable is a guest-stored pointer (#1759 Class A).  Header
		 * first, page-wise, because it is read per field; paramErr is what a
		 * bad header already returns. */
		if (!hle_guest_fields_ok(NS_HLE_SITE(VIDEO_GAMMA_USER), gamma, SIZEOF_GammaTbl))
			return paramErr;

		// Validate header
		if (ReadMacInt16(gamma + gVersion) != 0)
			return paramErr;
		if (ReadMacInt16(gamma + gType) != 0)
			return paramErr;
		int chan_cnt = ReadMacInt16(gamma + gChanCnt);
		if (chan_cnt != 1 && chan_cnt != 3)
			return paramErr;
		int data_width = ReadMacInt16(gamma + gDataWidth);
		if (data_width > 8)
			return paramErr;
		int data_cnt = ReadMacInt16(gamma + gDataCnt);
		if (data_cnt != (1 << data_width))
			return paramErr;

		// Allocate new table, if necessary
		const uint32 formula_size = (uint16)ReadMacInt16(gamma + gFormulaSize);
		int size = SIZEOF_GammaTbl + formula_size + chan_cnt * data_cnt;
		/* #1695: Mac2Mac_memcpy() resolves each side ONCE, from its first byte,
		 * for the whole length, so both tables must resolve contiguously.  The
		 * caller's table is checked before allocating, so a refusal changes
		 * nothing.  The copy itself stays on Mac2Mac_memcpy() -- a served span
		 * is the pointer that call computes anyway -- so the #1882 NK-split
		 * straddle routing and the #1959 write observer still see it. */
		if (hle_guest_span(NS_HLE_SITE(VIDEO_GAMMA_USER), gamma, size) == NULL)
			return paramErr;
		if (!allocate_gamma_table(csSave, size))
			return memFullErr;
		if (hle_guest_span(NS_HLE_SITE(VIDEO_GAMMA_TABLE), csSave->gammaTable, size) == NULL)
			return gamma_table_unresolved(csSave);

		// Copy table
		Mac2Mac_memcpy(csSave->gammaTable, gamma, size);
		
		// Save new gamma data for video impl
		if (data_width != 8) {
			// FIXME: handle bit-packed data
		} else {
			// The correction data follows formula_size bytes of formula data. gFormulaSize
			// is only that field's offset: adding it read every table four entries late,
			// so black came out as the fifth entry (#314).
			uint32 p = csSave->gammaTable + gFormulaData + formula_size;

			uint32 p_red;
			uint32 p_green;
			uint32 p_blue;
			
			// make values increasing as some implementations really don't like it when gamma tables aren't
			uint8 max_red = 0;
			uint8 max_green = 0;
			uint8 max_blue = 0;
					
			if (chan_cnt == 3) {
				p_red = p;
				p_green = p + data_cnt;
				p_blue = p + data_cnt * 2;
			} else {
				p_red = p_green = p_blue = p;
			}
			for (int i=0; i < data_cnt; i++) {
				max_red = max(max_red, ReadMacInt8(p_red++));
				max_green = max(max_green, ReadMacInt8(p_green++));
				max_blue = max(max_blue, ReadMacInt8(p_blue++));
				mac_gamma[i].red = max_red;
				mac_gamma[i].green = max_green;
				mac_gamma[i].blue = max_blue;
			}
		}
		video_set_gamma(data_cnt);
		// Only an 8-bit table was read into mac_gamma above.
		if (data_width == 8)
			regamma_indexed_palette(csSave);
	}
	return noErr;
}

/* #431 hardware-cursor triage.
 *
 * The reported symptom is "hardcursor shows no cursor". That single symptom has
 * SIX indistinguishable causes, because cscSetHardwareCursor has five early
 * controlErr returns before it ever sets anything, and a sixth possibility is
 * that the guest never calls it at all. Guessing between them is what makes this
 * expensive; counting them costs nothing and answers it in one boot.
 *
 * Absence of a marker is not a measured zero, so `calls` is counted separately
 * from every rejection: a report of all-zeroes means the selector was never
 * reached, which is a different bug from any rejection.
 *
 * The DrawHardwareCursor counters serve the ticket's second defect ("cannot
 * reach the whole screen"): they record how many position updates arrived and
 * the extremes actually requested, so "the guest never asked for the corner" can
 * be told apart from "we mishandled the corner it asked for".
 */
static uint64 hwc_set_calls = 0;        /* cscSetHardwareCursor entered */
static uint64 hwc_rej_disabled = 0;     /*   ...rejected: cursorHardware false */
static uint64 hwc_rej_no_pixmap = 0;    /*   ...rejected: null CursorImage pixmap */
static uint64 hwc_rej_rowbytes = 0;     /*   ...rejected: rowBytes != 2 (not 16x16 1-bit) */
static uint64 hwc_rej_no_mask = 0;      /*   ...rejected: null mask bitmap */
static uint64 hwc_rej_cant_change = 0;  /*   ...rejected: video_can_change_cursor() false */
static uint64 hwc_rej_unresolved = 0;   /*   ...rejected: a guest pointer in the chain did not
                                         *      resolve (#1695; site witness in [HLE-GUEST-SPAN]) */
static uint64 hwc_rej_dims = 0;         /*   ...rejected: dimensions outside [1..32] */
static uint64 hwc_rej_depth = 0;        /*   ...rejected: unsupported pixelType or pixelSize */
static uint64 hwc_rej_ctab = 0;         /*   ...rejected: missing/invalid ColorTable or index */
static uint64 hwc_set_ok = 0;           /*   ...accepted */
static uint64 hwc_draw_calls = 0;       /* cscDrawHardwareCursor entered */
static uint64 hwc_draw_rej_disabled = 0;
static int32 hwc_min_x = 0x7fffffff, hwc_max_x = -0x7fffffff;
static int32 hwc_min_y = 0x7fffffff, hwc_max_y = -0x7fffffff;
/* Terminal state. Counts alone cannot answer "is the pointer on screen right now?":
 * a session with many visible draws still ends invisible if the LAST draw asked for
 * invisible -- and every counter above still reads healthy while nothing is drawn. */
static uint64 hwc_draw_visible = 0, hwc_draw_invisible = 0;
static uint32 hwc_last_visible = 0;
static int32 hwc_last_x = 0, hwc_last_y = 0;
static bool hwc_report_armed = false;
/* Shape accounting for the ticket's remaining criterion, "changes shape correctly
 * (arrow / I-beam / watch)". Whether a shape is *correct* only an eye can judge,
 * but whether the guest ever handed us a different one -- and whether we accepted
 * it -- is measurable, and it is the half that can regress silently while every
 * counter above still reads healthy. A session stuck on one shape reads
 * distinct=1, which is a different observation from set: never being reached.
 * The slot table is deliberately small and reports what it dropped rather than
 * growing without bound. */
#define HWC_SHAPE_SLOTS 16
static uint64 hwc_shape_hash[HWC_SHAPE_SLOTS];
static uint64 hwc_shape_seen[HWC_SHAPE_SLOTS];
/* Keep the bits, not only the digest. A digest proves the shapes DIFFER; only the
 * bits say WHICH shapes they were, and "arrow / I-beam / watch" is the actual
 * criterion. Rendering them at exit answers that by reading a log instead of by
 * watching a live window -- which no unattended run can do. */
static uint8 hwc_shape_bits[HWC_SHAPE_SLOTS][64];
static uint16 hwc_shape_dims[HWC_SHAPE_SLOTS][2];
static bool hwc_shape_is_bw[HWC_SHAPE_SLOTS];
static unsigned hwc_shape_used = 0;
static uint64 hwc_shape_changes = 0;   /* accepted sets whose bits differed from the last */
static uint64 hwc_shape_dropped = 0;   /* distinct shapes past the slot table */

/* FNV-1a over the accepted cursor pixels and invert mask. */
static uint64 hwc_shape_digest_image(const VideoCursorImage &img)
{
	uint64 hash = 0xcbf29ce484222325ULL;
	const uint32 words[2] = {img.width, img.height};
	const uint8 *hdr = (const uint8 *)words;
	for (unsigned i = 0; i < sizeof(words); ++i) {
		hash ^= (uint64)hdr[i];
		hash *= 0x100000001b3ULL;
	}
	const uint32 npix = img.width * img.height;
	const uint8 *px = (const uint8 *)img.pixels;
	for (uint32 i = 0; i < npix * 4u; ++i) {
		hash ^= (uint64)px[i];
		hash *= 0x100000001b3ULL;
	}
	for (uint32 i = 0; i < img.height * 4u; ++i) {
		hash ^= (uint64)img.invert_mask[i];
		hash *= 0x100000001b3ULL;
	}
	return hash;
}

static void hwc_record_shape(const VideoCursorImage &img, const uint8 *bw_bits, bool changed)
{
	if (changed)
		hwc_shape_changes++;
	const uint64 hash = hwc_shape_digest_image(img);
	for (unsigned i = 0; i < hwc_shape_used; ++i) {
		if (hwc_shape_hash[i] == hash) {
			hwc_shape_seen[i]++;
			return;
		}
	}
	if (hwc_shape_used == HWC_SHAPE_SLOTS) {
		hwc_shape_dropped++;
		return;
	}
	hwc_shape_hash[hwc_shape_used] = hash;
	hwc_shape_seen[hwc_shape_used] = 1;
	hwc_shape_dims[hwc_shape_used][0] = (uint16)img.width;
	hwc_shape_dims[hwc_shape_used][1] = (uint16)img.height;
	hwc_shape_is_bw[hwc_shape_used] = (bw_bits != NULL);
	if (bw_bits != NULL)
		memcpy(hwc_shape_bits[hwc_shape_used], bw_bits, 64);
	hwc_shape_used++;
}

/* Render one accepted cursor as 16 rows of text.
 *
 *   '#' opaque black    '.' opaque white    ':' inverting    ' ' transparent
 *
 * Classic 16x16 cursors are image + mask: mask 1 means the pixel is drawn, and
 * image then selects black or white. Mask 0 with image 1 is the XOR/inverting
 * case real cursors use for the I-beam over dark text. */
static void hwc_render_shape(unsigned slot)
{
	const uint8 *image = hwc_shape_bits[slot];
	const uint8 *mask = hwc_shape_bits[slot] + 32;
	for (unsigned row = 0; row < 16; ++row) {
		char line[17];
		for (unsigned col = 0; col < 16; ++col) {
			const unsigned byte = row * 2u + (col >> 3);
			const unsigned bit = 0x80u >> (col & 7u);
			const bool ink = (image[byte] & bit) != 0;
			const bool solid = (mask[byte] & bit) != 0;
			line[col] = solid ? (ink ? '#' : '.') : (ink ? ':' : ' ');
		}
		line[16] = '\0';
		fprintf(stderr, "[HWCURSOR]     |%s|\n", line);
	}
}

static void hwc_report(void)
{
	if (!hwc_set_calls && !hwc_draw_calls) {
		fprintf(stderr, "[HWCURSOR] cscSetHardwareCursor and cscDrawHardwareCursor were "
		                "NEVER called -- the guest never asked for a hardware cursor "
		                "(this is a measured zero, not a missing instrument)\n");
		return;
	}
	fprintf(stderr, "[HWCURSOR] set: calls=%llu ok=%llu rejected={disabled=%llu "
	        "no-pixmap=%llu rowBytes!=2=%llu no-mask=%llu cant-change=%llu unresolved=%llu "
	        "dims=%llu depth=%llu ctab=%llu}\n",
	        (unsigned long long)hwc_set_calls, (unsigned long long)hwc_set_ok,
	        (unsigned long long)hwc_rej_disabled, (unsigned long long)hwc_rej_no_pixmap,
	        (unsigned long long)hwc_rej_rowbytes, (unsigned long long)hwc_rej_no_mask,
	        (unsigned long long)hwc_rej_cant_change, (unsigned long long)hwc_rej_unresolved,
	        (unsigned long long)hwc_rej_dims, (unsigned long long)hwc_rej_depth,
	        (unsigned long long)hwc_rej_ctab);
	if (hwc_set_ok) {
		fprintf(stderr, "[HWCURSOR] shapes: distinct=%u changes=%llu dropped=%llu%s\n",
		        hwc_shape_used, (unsigned long long)hwc_shape_changes,
		        (unsigned long long)hwc_shape_dropped,
		        hwc_shape_used == 1
		            ? "  <-- one shape all session; shape switching was NOT exercised"
		            : "");
		for (unsigned i = 0; i < hwc_shape_used; ++i) {
			fprintf(stderr, "[HWCURSOR]   shape[%u] %ux%u fnv=%016llx accepted=%llu\n", i,
			        (unsigned)hwc_shape_dims[i][0], (unsigned)hwc_shape_dims[i][1],
			        (unsigned long long)hwc_shape_hash[i],
			        (unsigned long long)hwc_shape_seen[i]);
			if (hwc_shape_is_bw[i])
				hwc_render_shape(i);
		}
	}
	if (hwc_draw_calls)
		fprintf(stderr, "[HWCURSOR] draw: calls=%llu rejected-disabled=%llu "
		        "requested x=[%d..%d] y=[%d..%d] visible=%llu invisible=%llu "
		        "LAST={x=%d y=%d visible=%u}%s\n",
		        (unsigned long long)hwc_draw_calls,
		        (unsigned long long)hwc_draw_rej_disabled,
		        hwc_min_x, hwc_max_x, hwc_min_y, hwc_max_y,
		        (unsigned long long)hwc_draw_visible,
		        (unsigned long long)hwc_draw_invisible,
		        hwc_last_x, hwc_last_y, (unsigned)hwc_last_visible,
		        hwc_last_visible ? "" : "  <-- session ENDED with the cursor hidden");
	else
		fprintf(stderr, "[HWCURSOR] draw: never called -- no position was ever requested\n");
}

static inline void hwc_arm_report(void)
{
	if (!hwc_report_armed) { hwc_report_armed = true; atexit(hwc_report); }
}

static int16 VideoControl(uint32 pb, VidLocals *csSave)
{
	if (pb == 0 || !hle_guest_fields_ok_access(NS_HLE_SITE(VIDEO_PB), pb, csParam + 4, VMGB_ACCESS_READ))
		return controlErr;
	int16 code = ReadMacInt16(pb + csCode);
	D(bug("VideoControl %d: ", code));
	uint32 param = ReadMacInt32(pb + csParam);
	/* #1695: `param` is a guest-stored pointer (#1759 Class A); admit the bytes
	 * this csCode touches, page-wise, before the first access -- including the
	 * [VIDEO-NDRV] print's read below.  controlErr is what an unsupported code
	 * already returns.  A refusal is counted in the [HLE-GUEST-SPAN] REPORT,
	 * not in the [HWCURSOR] counters, which it precedes. */
	if (!hle_guest_fields_ok(NS_HLE_SITE(VIDEO_CONTROL_PARAM), param, video_control_param_extent(code)))
		return controlErr;
	if (video_private_native) {
		static unsigned native_control_reports = 0;
		if (native_control_reports++ < 24) {
			fprintf(stderr, "[VIDEO-NDRV] Control csCode=%d param=%08x",
			        (int)code, (unsigned)param);
			if (code == cscSetInterrupt)
				fprintf(stderr, " disable=%u", (unsigned)ReadMacInt8(param));
			fprintf(stderr, "\n");
		}
	}
	switch (code) {

		case cscReset:									// VidReset
			D(bug("VidReset\n"));
			return controlErr;

		case cscKillIO:									// VidKillIO
			D(bug("VidKillIO\n"));
			return controlErr;

		case cscSetMode:								// SetVidMode
			D(bug("SetVidMode\n"));
			D(bug("mode:%04x page:%04x \n", ReadMacInt16(param + csMode),
				ReadMacInt16(param + csPage)));
			WriteMacInt32(param + csData, csSave->saveData);
			return video_mode_change(csSave, param);

		case cscSetEntries: {							// SetEntries
			D(bug("SetEntries\n"));					
			if (VModes[cur_mode].viAppleMode > APPLE_8_BIT) return controlErr;
			uint32 s_pal = ReadMacInt32(param + csTable);
			uint16 start = ReadMacInt16(param + csStart);
			uint16 count = ReadMacInt16(param + csCount);
			// Both loops write count + 1 entries (i = 0..count) into mac_pal[256];
			// sequential mode starts at mac_pal + start, so start + count must stay < 256.
			if (s_pal == 0 || count > 255 ||
			    (start != 0xffff && (uint32)start + (uint32)count >= 256u))
				return controlErr;
			/* #1695: csTable is a guest-stored pointer (#1759 Class A) read per
			 * field below, count+1 records in both modes; admitted before the
			 * palette is touched, so a refusal leaves mac_pal unchanged. */
			if (!hle_guest_fields_ok(NS_HLE_SITE(VIDEO_SET_ENTRIES), s_pal, (count + 1u) * NS_VIDEO_COLORSPEC_SIZE))
				return controlErr;

			// Preparations for gamma correction
			bool do_gamma = false;
			uint8 *red_gamma = NULL;
			uint8 *green_gamma = NULL;
			uint8 *blue_gamma = NULL;
			int gamma_data_width = 0;
			if (csSave->gammaTable) {
#ifdef __BEOS__
				// Windows are gamma-corrected by BeOS
				const bool can_do_gamma = (display_type == DIS_SCREEN);
#else
				const bool can_do_gamma = true;
#endif
				if (can_do_gamma) {
					uint32 gamma_table = csSave->gammaTable;
					/* #1695: the driver's own table (set_gamma).  Its header is
					 * read per field; its data is then indexed through ONE host
					 * pointer (red, then +gamma_cnt green, +2*gamma_cnt blue), so
					 * that part must resolve contiguously.  Re-validate the
					 * guest-writable header fields into locals before span lookup
					 * so guest mutation after set_gamma cannot cause TOCTOU/OOB.
					 * Refused with controlErr before mac_pal is touched. */
					if (!hle_guest_fields_ok(NS_HLE_SITE(VIDEO_GAMMA_TABLE), gamma_table, SIZEOF_GammaTbl))
						return controlErr;
					const uint32 formula_size = (uint16)ReadMacInt16(gamma_table + gFormulaSize);
					const uint32 gamma_off = (uint32)gFormulaData + formula_size;
					if (gamma_table > UINT32_MAX - gamma_off)
						return controlErr;
					const uint32 gamma_data = gamma_table + gamma_off;
					const int chan_cnt = (uint16)ReadMacInt16(gamma_table + gChanCnt);
					const uint32 raw_width = (uint16)ReadMacInt16(gamma_table + gDataWidth);
					const uint32 gamma_cnt = (uint16)ReadMacInt16(gamma_table + gDataCnt);
					if ((chan_cnt != 1 && chan_cnt != 3) ||
					    raw_width > 8u ||
					    gamma_cnt != (1u << raw_width))
						return controlErr;
					red_gamma = hle_guest_span(NS_HLE_SITE(VIDEO_GAMMA_TABLE), gamma_data,
					                           (chan_cnt == 1 ? 1u : 3u) * gamma_cnt);
					if (red_gamma == NULL)
						return controlErr;
					if (chan_cnt == 1)
						green_gamma = blue_gamma = red_gamma;
					else {
						green_gamma = red_gamma + gamma_cnt;
						blue_gamma = green_gamma + gamma_cnt;
					}
					gamma_data_width = (int)raw_width;
					do_gamma = true;
				}
			}

			// Set palette
			rgb_color *d_pal;
			if (start == 0xffff) {			// Indexed
				for (int i=0; i<=count; i++) {
					d_pal = mac_pal + (ReadMacInt16(s_pal + csValue) & 0xff);
					uint8 red = (uint16)ReadMacInt16(s_pal + csRed) >> 8;
					uint8 green = (uint16)ReadMacInt16(s_pal + csGreen) >> 8;
					uint8 blue = (uint16)ReadMacInt16(s_pal + csBlue) >> 8;
					if (csSave->luminanceMapping)
						red = green = blue = (red * 0x4ccc + green * 0x970a + blue * 0x1c29) >> 16;
					const int entry = d_pal - mac_pal;
					pal_source[entry].red = red;
					pal_source[entry].green = green;
					pal_source[entry].blue = blue;
					if (do_gamma) {
						red = red_gamma[red >> (8 - gamma_data_width)];
						green = green_gamma[green >> (8 - gamma_data_width)];
						blue = blue_gamma[blue >> (8 - gamma_data_width)];
					}
					(*d_pal).red = red;
					(*d_pal).green = green;
					(*d_pal).blue = blue;
					pal_applied[entry] = *d_pal;
					pal_known[entry] = true;
					s_pal += 8;
				}
			} else {						// Sequential
				d_pal = mac_pal + start;
				for (int i=0; i<=count; i++) {
					uint8 red = (uint16)ReadMacInt16(s_pal + csRed) >> 8;
					uint8 green = (uint16)ReadMacInt16(s_pal + csGreen) >> 8;
					uint8 blue = (uint16)ReadMacInt16(s_pal + csBlue) >> 8;
					if (csSave->luminanceMapping)
						red = green = blue = (red * 0x4ccc + green * 0x970a + blue * 0x1c29) >> 16;
					const int entry = d_pal - mac_pal;
					pal_source[entry].red = red;
					pal_source[entry].green = green;
					pal_source[entry].blue = blue;
					if (do_gamma) {
						red = red_gamma[red >> (8 - gamma_data_width)];
						green = green_gamma[green >> (8 - gamma_data_width)];
						blue = blue_gamma[blue >> (8 - gamma_data_width)];
					}
					(*d_pal).red = red;
					(*d_pal).green = green;
					(*d_pal).blue = blue;
					pal_applied[entry] = *d_pal;
					pal_known[entry] = true;
					d_pal++;
					s_pal += 8;
				}
			}
			video_set_palette();
			return noErr;
		}

		case cscSetGamma: {							// SetGamma
			uint32 user_table = ReadMacInt32(param + csGTable);
			D(bug("SetGamma %08x\n", user_table));
			return set_gamma(csSave, user_table);
		}

		case cscGrayPage: {							// GrayPage
			D(bug("GrayPage %d\n", ReadMacInt16(param + csPage)));
			if (ReadMacInt16(param + csPage))
				return paramErr;

			uint32 pattern[6] = {
				0xaaaaaaaa,		// 1 bpp
				0xcccccccc,		// 2 bpp
				0xf0f0f0f0,		// 4 bpp
				0xff00ff00,		// 8 bpp
				0xffff0000,		// 16 bpp
				0xffffffff		// 32 bpp
			};
			uint32 p = csSave->saveBaseAddr;
			uint32 pat = pattern[VModes[cur_mode].viAppleMode - APPLE_1_BIT];
			bool invert = (VModes[cur_mode].viAppleMode == APPLE_32_BIT);
			for (uint32 y=0; y<VModes[cur_mode].viYsize; y++) {
				for (uint32 x=0; x<VModes[cur_mode].viRowBytes; x+=4) {
					WriteMacInt32(p + x, pat);
					if (invert)
						pat = ~pat;
				}
				p += VModes[cur_mode].viRowBytes;
				pat = ~pat;
			}
			return noErr;
		}

		case cscSetGray:							// SetGray
			D(bug("SetGray %02x\n", ReadMacInt8(param)));
			csSave->luminanceMapping = ReadMacInt8(param);
			return noErr;

		case cscSetInterrupt:						// SetInterrupt
			D(bug("SetInterrupt\n"));
			csSave->interruptsEnabled = !ReadMacInt8(param);
			VideoSetDriverVBLActive(csSave->interruptsEnabled);
			return noErr;

		case cscDirectSetEntries:					// DirectSetEntries
			D(bug("DirectSetEntries\n"));
			return controlErr;

		case cscSetDefaultMode:						// SetDefaultMode
			D(bug("SetDefaultMode\n"));
			return controlErr;

		case cscSwitchMode:
			D(bug("cscSwitchMode (Display Manager support) \nMode:%02x ID:%04x Page:%d\n",
			  ReadMacInt16(param + csMode), ReadMacInt32(param + csData), ReadMacInt16(param + csPage)));
			return video_mode_change(csSave, param);

		case cscSavePreferredConfiguration:
			D(bug("SavePreferredConfiguration\n"));
			save_conf_id = ReadMacInt32(param + csData);
			save_conf_mode = ReadMacInt16(param + csMode);
			return noErr;

		case cscSetHardwareCursor: {
//			D(bug("SetHardwareCursor\n"));
			hwc_arm_report();
			hwc_set_calls++;

			if (!csSave->cursorHardware) {
				hwc_rej_disabled++;
				return controlErr;
			}

			csSave->cursorSet = false;
			bool changed = false;

			/* #1695 + L4 (provenance: ibraud/SheepRazor SheepRazor/src/video.cpp,
			 * Isaac Braud, 74d93b1250 / HEAD, Tier 3 GPL-2.0-or-later): every pointer
			 * in this chain is read OUT of guest memory (#1759 Class A): the
			 * CursorImage, its two handles, their master pointers, the PixMap/BitMap
			 * headers, optional CTabHandle + ColorTable, and the image/mask spans.
			 * Each is admitted via hle_guest_fields_ok / hle_guest_span BEFORE its
			 * first access. Refusals return controlErr and increment [HWCURSOR]
			 * counters without mutating MacCursor or MacCursorImage. */
			uint32 cursor = ReadMacInt32(param);	// Pointer to CursorImage
			if (!hle_guest_fields_ok(NS_HLE_SITE(VIDEO_CURSOR_REC), cursor, ciCursorBitMask + 4)) {
				hwc_rej_unresolved++;
				return controlErr;
			}

			// Image
			uint32 pmhandle = ReadMacInt32(cursor + ciCursorPixMap);
			if (pmhandle != 0 && !hle_guest_fields_ok(NS_HLE_SITE(VIDEO_CURSOR_REC), pmhandle, 4)) {
				hwc_rej_unresolved++;
				return controlErr;
			}
			if (pmhandle == 0 || ReadMacInt32(pmhandle) == 0) {
				hwc_rej_no_pixmap++;
				return controlErr;
			}
			uint32 pixmap = ReadMacInt32(pmhandle);
			/* Admit PixMap baseAddr (+0) and rowBytes (+4) first; B&W cursors may
			 * reside in a compact 14-byte BitMap record. */
			if (!hle_guest_fields_ok(NS_HLE_SITE(VIDEO_CURSOR_REC), pixmap, 6)) {
				hwc_rej_unresolved++;
				return controlErr;
			}

			uint16 rb = ReadMacInt16(pixmap + 4);
			bool is_bw = (rb & 0x8000) == 0;
			uint16 rowBytes = rb & 0x3FFF;
			int w = 16, h = 16, depth = 1;
			uint16 ct_flags = 0;
			int ct_entries = 0;
			const uint8 *ctab_bytes = NULL;

			if (is_bw) {
				if ((rb & 0x7FFF) != 2) {
					hwc_rej_rowbytes++;
					return controlErr;
				}
			} else {
				/* Color PixMap reads bounds (+6..+13), pixelType (+30), pixelSize (+32),
				 * and pmTable (+42..+45). Admit 46 bytes before reading any of them. */
				if (!hle_guest_fields_ok(NS_HLE_SITE(VIDEO_CURSOR_REC), pixmap, 46)) {
					hwc_rej_unresolved++;
					return controlErr;
				}
				int top = (int16)ReadMacInt16(pixmap + 6);
				int left = (int16)ReadMacInt16(pixmap + 8);
				int bottom = (int16)ReadMacInt16(pixmap + 10);
				int right = (int16)ReadMacInt16(pixmap + 12);
				w = right - left;
				h = bottom - top;
				if (w < 1 || h < 1 || w > NS_HW_CURSOR_MAX_DIM || h > NS_HW_CURSOR_MAX_DIM) {
					hwc_rej_dims++;
					return controlErr;
				}
				int pixelType = ReadMacInt16(pixmap + 30);
				depth = ReadMacInt16(pixmap + 32);
				if (pixelType != 0 || (depth != 1 && depth != 2 && depth != 4 && depth != 8)) {
					hwc_rej_depth++;
					return controlErr;
				}
				if (rowBytes < (w * depth + 7) / 8) {
					hwc_rej_rowbytes++;
					return controlErr;
				}
				uint32 cth = ReadMacInt32(pixmap + 42);
				if (cth != 0 && !hle_guest_fields_ok(NS_HLE_SITE(VIDEO_CURSOR_REC), cth, 4)) {
					hwc_rej_unresolved++;
					return controlErr;
				}
				uint32 ctab = cth ? ReadMacInt32(cth) : 0;
				if (ctab == 0) {
					hwc_rej_ctab++;
					return controlErr;
				}
				if (!hle_guest_fields_ok(NS_HLE_SITE(VIDEO_CURSOR_REC), ctab, 8)) {
					hwc_rej_unresolved++;
					return controlErr;
				}
				ct_flags = ReadMacInt16(ctab + 4);
				ct_entries = (int)(int16)ReadMacInt16(ctab + 6) + 1;
				if (ct_entries < 1 || ct_entries > 256) {
					hwc_rej_ctab++;
					return controlErr;
				}
				ctab_bytes = hle_guest_span(NS_HLE_SITE(VIDEO_CURSOR_DATA), ctab, 8u + (uint32)ct_entries * 8u);
				if (ctab_bytes == NULL) {
					hwc_rej_unresolved++;
					return controlErr;
				}
			}

			// Mask
			uint32 bmhandle = ReadMacInt32(cursor + ciCursorBitMask);
			if (bmhandle != 0 && !hle_guest_fields_ok(NS_HLE_SITE(VIDEO_CURSOR_REC), bmhandle, 4)) {
				hwc_rej_unresolved++;
				return controlErr;
			}
			if (bmhandle == 0 || ReadMacInt32(bmhandle) == 0) {
				hwc_rej_no_mask++;
				return controlErr;
			}
			uint32 bitmap = ReadMacInt32(bmhandle);
			if (!hle_guest_fields_ok(NS_HLE_SITE(VIDEO_CURSOR_REC), bitmap, 4)) {
				hwc_rej_unresolved++;
				return controlErr;
			}
			if (!is_bw && !hle_guest_fields_ok(NS_HLE_SITE(VIDEO_CURSOR_REC), bitmap, 6)) {
				hwc_rej_unresolved++;
				return controlErr;
			}
			uint16 maskRowBytes = is_bw ? 2 : (ReadMacInt16(bitmap + 4) & 0x3FFF);
			if (maskRowBytes < (w + 7) / 8) {
				hwc_rej_rowbytes++;
				return controlErr;
			}

			uint32 image_addr = ReadMacInt32(pixmap);
			uint32 mask_addr = ReadMacInt32(bitmap);
			if (image_addr == 0) {
				hwc_rej_no_pixmap++;
				return controlErr;
			}
			if (mask_addr == 0) {
				hwc_rej_no_mask++;
				return controlErr;
			}
			uint32 image_bytes = (uint32)rowBytes * (uint32)h;
			uint32 mask_bytes = (uint32)maskRowBytes * (uint32)h;
			const uint8 *const cursor_image = hle_guest_span(NS_HLE_SITE(VIDEO_CURSOR_DATA), image_addr, image_bytes);
			const uint8 *const cursor_mask = hle_guest_span(NS_HLE_SITE(VIDEO_CURSOR_DATA), mask_addr, mask_bytes);
			if (cursor_image == NULL || cursor_mask == NULL) {
				hwc_rej_unresolved++;
				return controlErr;
			}

			VideoCursorImage decoded = {};
			decoded.width = (uint32)w;
			decoded.height = (uint32)h;
			decoded.hot_x = csSave->cursorHotX < (uint32)w ? csSave->cursorHotX : (uint32)(w - 1);
			decoded.hot_y = csSave->cursorHotY < (uint32)h ? csSave->cursorHotY : (uint32)(h - 1);
			decoded.valid = true;
			decoded.has_invert = false;

			for (int y = 0; y < h; ++y) {
				for (int x = 0; x < w; ++x) {
					const bool opaque = ((cursor_mask[y * maskRowBytes + (x >> 3)] >> (7 - (x & 7))) & 1) != 0;
					uint32 rgb = 0;
					if (is_bw) {
						const bool ink = ((cursor_image[y * rowBytes + (x >> 3)] >> (7 - (x & 7))) & 1) != 0;
						rgb = ink ? 0x000000u : 0xFFFFFFu;
					} else {
						const int bit = x * depth;
						const uint8 raw_byte = cursor_image[y * rowBytes + (bit >> 3)];
						const int v = (raw_byte >> (8 - depth - (bit & 7))) & ((1 << depth) - 1);
						int idx = -1;
						if (ct_flags & 0x8000u) {
							idx = (v < ct_entries) ? v : -1;
						} else {
							for (int j = 0; j < ct_entries; ++j) {
								const uint16 val = (uint16)((ctab_bytes[8 + j * 8] << 8) | ctab_bytes[8 + j * 8 + 1]);
								if (val == v) {
									idx = j;
									break;
								}
							}
						}
						if (idx < 0) {
							hwc_rej_ctab++;
							return controlErr;
						}
						const uint8 *const e = ctab_bytes + 8 + idx * 8;
						rgb = ((uint32)e[2] << 16) | ((uint32)e[4] << 8) | (uint32)e[6];
					}
					uint32 &dst = decoded.pixels[y * w + x];
					if (opaque) {
						dst = 0xFF000000u | rgb;
					} else if (rgb == 0xFFFFFFu) {
						dst = 0x00000000u;
					} else {
						dst = 0xFF000000u;
						decoded.has_invert = true;
						decoded.invert_mask[y * 4 + (x >> 3)] |= (uint8)(0x80u >> (x & 7));
					}
				}
			}

			// Get cursor data even on a screen, to set the right cursor image when switching back to a window.
			// Hotspot is stale, but will be fixed by the next call to DrawHardwareCursor, which is likely to
			// occur immediately hereafter.
			VideoCursorImage recorded_image = {};
			uint8 recorded_bw[64] = {};
			{
				std::lock_guard<std::mutex> lock(s_cursor_state_mutex);
				if (!MacCursorImage.valid ||
				    MacCursorImage.width != decoded.width ||
				    MacCursorImage.height != decoded.height ||
				    MacCursorImage.has_invert != decoded.has_invert ||
				    memcmp(MacCursorImage.pixels, decoded.pixels, (size_t)w * (size_t)h * sizeof(uint32)) != 0 ||
				    memcmp(MacCursorImage.invert_mask, decoded.invert_mask, (size_t)h * 4u) != 0) {
					changed = true;
				}
				MacCursorImage = decoded;

				if (is_bw) {
					if (memcmp(MacCursor + 4, cursor_image, 32)) {
						memcpy(MacCursor + 4, cursor_image, 32);
						changed = true;
					}
					if (memcmp(MacCursor + 4 + 32, cursor_mask, 32)) {
						memcpy(MacCursor + 4 + 32, cursor_mask, 32);
						changed = true;
					}
				}
				recorded_image = MacCursorImage;
				if (is_bw)
					memcpy(recorded_bw, MacCursor + 4, 64);
			}

			// Set new cursor image
			if (!video_can_change_cursor()) {
				hwc_rej_cant_change++;
				return controlErr;
			}
			if (changed)
				video_set_cursor();

			csSave->cursorSet = true;
			csSave->cursorHotFlag = true;
			hwc_set_ok++;
			hwc_record_shape(recorded_image, is_bw ? recorded_bw : NULL, changed);
			return noErr;
		}

		case cscDrawHardwareCursor: {
//			D(bug("DrawHardwareCursor\n"));
			hwc_arm_report();
			hwc_draw_calls++;

			if (!csSave->cursorHardware) {
				hwc_draw_rej_disabled++;
				return controlErr;
			}

			int32 oldX = csSave->cursorX;
			int32 oldY = csSave->cursorY;
			uint32 oldVisible = csSave->cursorVisible;

			csSave->cursorX = ReadMacInt32(param + csCursorX);
			csSave->cursorY = ReadMacInt32(param + csCursorY);
			csSave->cursorVisible = ReadMacInt32(param + csCursorVisible);
			bool changed = (csSave->cursorVisible != oldVisible);

			/* Extremes of what the GUEST asked for. If these never approach the
			 * screen bounds, "cannot reach the whole screen" is an input-delivery
			 * problem upstream of this file, not a cursor-placement one here. */
			if (csSave->cursorX < hwc_min_x) hwc_min_x = csSave->cursorX;
			if (csSave->cursorX > hwc_max_x) hwc_max_x = csSave->cursorX;
			if (csSave->cursorY < hwc_min_y) hwc_min_y = csSave->cursorY;
			if (csSave->cursorY > hwc_max_y) hwc_max_y = csSave->cursorY;
			hwc_last_x = csSave->cursorX;
			hwc_last_y = csSave->cursorY;
			hwc_last_visible = csSave->cursorVisible;
			if (csSave->cursorVisible) hwc_draw_visible++; else hwc_draw_invisible++;

			/* #636: forward to the backend so VNC clients get a pointer. Without this
			 * a `hardcursor` session is pointer-less over VNC -- QuickDraw has stopped
			 * compositing into the framebuffer, and the host cursor we draw instead
			 * never reaches a remote viewer. Sent BEFORE the hotspot heuristic below
			 * so a position update is never lost to an early return. */
#if defined(USE_SDL3)
			video_set_cursor_position(csSave->cursorX, csSave->cursorY,
			                          csSave->cursorVisible != 0);
#endif

			// If this is the first DrawHardwareCursor call since the cursor was last set (via SetHardwareCursor),
			// attempt to set an appropriate cursor hotspot.  SetHardwareCursor itself does not know what the
			// hotspot should be; it knows only the cursor image and mask.  The hotspot is known only to the caller,
			// and we have to try to infer it here.  The usual sequence of calls when changing the cursor is:
			//
			//	DrawHardwareCursor with (oldX, oldY, invisible)
			//	SetHardwareCursor with (cursor)
			//	DrawHardwareCursor with (newX, newY, visible)
			//
			// The key thing to note is that the sequence is intended not to change the current screen pixel location
			// indicated by the hotspot.  Thus, the difference between (newX, newY) and (oldX, oldY) reflects precisely
			// the difference between the old cursor hotspot and the new one.  For example, if you change from a
			// cursor whose hotspot is (1, 1) to one whose hotspot is (7, 4), then you must adjust the cursor position
			// by (-6, -3) in order for the same screen pixel to remain under the new hotspot.
			//
			// Alas, on rare occasions this heuristic can fail, and if you did nothing else you could even get stuck
			// with the wrong hotspot from then on.  To address that possibility, we force the hotspot to (1, 1)
			// whenever the cursor being drawn is the standard arrow.  Thus, while it is very unlikely that you will
			// ever have the wrong hotspot, if you do, it is easy to recover.

			if (csSave->cursorHotFlag) {
				csSave->cursorHotFlag = false;
				D(bug("old hotspot (%d, %d)\n", csSave->cursorHotX, csSave->cursorHotY));

				std::lock_guard<std::mutex> lock(s_cursor_state_mutex);
				const int32 maxHotX = (MacCursorImage.valid && MacCursorImage.width > 0)
					? (int32)MacCursorImage.width - 1 : 15;
				const int32 maxHotY = (MacCursorImage.valid && MacCursorImage.height > 0)
					? (int32)MacCursorImage.height - 1 : 15;
				const bool is_16x16_bw = !MacCursorImage.valid ||
					(MacCursorImage.width == 16 && MacCursorImage.height == 16);

				static uint8 arrow[] = {
					0x00, 0x00, 0x40, 0x00, 0x60, 0x00, 0x70, 0x00, 0x78, 0x00, 0x7C, 0x00, 0x7E, 0x00, 0x7F, 0x00,
					0x7F, 0x80, 0x7C, 0x00, 0x6C, 0x00, 0x46, 0x00, 0x06, 0x00, 0x03, 0x00, 0x03, 0x00, 0x00, 0x00,
				};
				if (is_16x16_bw && memcmp(MacCursor + 4, arrow, 32) == 0) {
					csSave->cursorHotX = 1;
					csSave->cursorHotY = 1;
				} else if (csSave->cursorX != oldX || csSave->cursorY != oldY) {
					int32 hotX = csSave->cursorHotX + (oldX - csSave->cursorX);
					int32 hotY = csSave->cursorHotY + (oldY - csSave->cursorY);

					if (0 <= hotX && hotX <= maxHotX && 0 <= hotY && hotY <= maxHotY) {
						csSave->cursorHotX = hotX;
						csSave->cursorHotY = hotY;
					}
				}
				if (csSave->cursorHotX > maxHotX)
					csSave->cursorHotX = (uint8)maxHotX;
				if (csSave->cursorHotY > maxHotY)
					csSave->cursorHotY = (uint8)maxHotY;
				if (MacCursorImage.valid &&
				    (MacCursorImage.hot_x != csSave->cursorHotX ||
				     MacCursorImage.hot_y != csSave->cursorHotY)) {
					MacCursorImage.hot_x = csSave->cursorHotX;
					MacCursorImage.hot_y = csSave->cursorHotY;
					changed = true;
				}
				const uint8 mc_hot_x = csSave->cursorHotX <= 15 ? csSave->cursorHotX : 15;
				const uint8 mc_hot_y = csSave->cursorHotY <= 15 ? csSave->cursorHotY : 15;
				if (MacCursor[2] != mc_hot_x || MacCursor[3] != mc_hot_y) {
					MacCursor[2] = mc_hot_x;
					MacCursor[3] = mc_hot_y;
					changed = true;
				}
				D(bug("new hotspot (%d, %d)\n", csSave->cursorHotX, csSave->cursorHotY));
			}

			if (changed && video_can_change_cursor())
				video_set_cursor();

			return noErr;
		}

		case 43: {	// Driver Gestalt
			if (!hle_guest_fields_ok_access(NS_HLE_SITE(VIDEO_PB), pb, csParam + 8, VMGB_ACCESS_READWRITE))
				return controlErr;
			uint32 sel = ReadMacInt32(pb + csParam);
			D(bug(" driver gestalt %c%c%c%c\n", sel >> 24, sel >> 16,  sel >> 8, sel));
			switch (sel) {
				case FOURCC('v','e','r','s'):
					WriteMacInt32(pb + csParam + 4, 0x01008000);
					break;
				case FOURCC('i','n','t','f'):
					WriteMacInt32(pb + csParam + 4, FOURCC('c','a','r','d'));
					break;
				case FOURCC('s','y','n','c'):
					WriteMacInt32(pb + csParam + 4, 0x01000000);
					break;
				default:
					return statusErr;
			};
			return noErr;
		}

		default:
			D(bug(" unknown control code %d\n", code));
			return controlErr;
	}
}


/*
 *  Video driver status routine
 */

static inline int bits_for_apple_mode(uint32 apple_mode)
{
	switch (apple_mode) {
	case APPLE_1_BIT:  return 1;
	case APPLE_2_BIT:  return 2;
	case APPLE_4_BIT:  return 4;
	case APPLE_8_BIT:  return 8;
	case APPLE_16_BIT: return 16;
	case APPLE_32_BIT: return 32;
	default:           return 0;
	}
}

static inline bool vmode_entry_valid(const VideoInfo &v)
{
	if (v.viType == DIS_INVALID)
		return false;
	const int bpp = bits_for_apple_mode(v.viAppleMode);
	return bpp > 0 &&
	       NSDisplayModePairValid((int)v.viXsize, (int)v.viYsize, bpp,
	                              v.viRowBytes, NS_DISPLAY_BAR0_APERTURE_BYTES);
}

// Search for given AppleID in mode table
static bool has_mode(uint32 id)
{
	VideoInfo *p = VModes;
	while (p->viType != DIS_INVALID) {
		if (p->viAppleID == id && vmode_entry_valid(*p))
			return true;
		p++;
	}
	return false;
}

// Find maximum depth for given AppleID
static uint32 max_depth(uint32 id)
{
	uint32 max = APPLE_1_BIT;
	VideoInfo *p = VModes;
	while (p->viType != DIS_INVALID) {
		if (p->viAppleID == id && vmode_entry_valid(*p) && p->viAppleMode > max)
			max = p->viAppleMode;
		p++;
	}
	return max;
}

// Get X/Y size of specified resolution
static void get_size_of_resolution(int id, uint32 &x, uint32 &y)
{
	VideoInfo *p = VModes;
	while (p->viType != DIS_INVALID) {
		if (p->viAppleID == id && vmode_entry_valid(*p)) {
			x = p->viXsize;
			y = p->viYsize;
			return;
		}
		p++;
	}
	x = y = 0;
}


/*
 *  #632: host-driven display-mode change (drag-resize).
 *
 *  The host side (video_sdl3.cpp) publishes a SETTLED window size here. This
 *  side runs at guest TASK time on the OP_IDLE_TIME seam and asks the guest's
 *  own Display Manager to perform the switch, exactly as the Monitors control
 *  panel does. That matters: Display Manager is what reconfigures QuickDraw,
 *  moves the menu bar, and notifies the Finder and every open application. A
 *  host-side framebuffer swap would change the pixels underneath an OS that
 *  still believed it owned the old geometry.
 *
 *  This is host INTEGRATION, not a forged producer value: nothing here writes
 *  guest display state. The one unfaithful element is that the request arrives
 *  from outside the guest instead of from a user clicking in Monitors -- the
 *  same shape as a VM guest-tools agent. The ordinary preference controls the
 *  behavior; fresh SiliconSheep VMs opt in while existing and standalone VMs
 *  keep the compatible default. NS_DYNAMIC_RESIZE is only an explicit
 *  diagnostic override.
 */

// Requested host window size, published from the SDL thread, consumed at idle.
static std::atomic<uint32_t> dynamic_mode_request(0);	// (w<<16)|h; 0 = none

enum {
	DM_DIAGNOSTIC_IDLE = 0,
	DM_DIAGNOSTIC_ARMING = 1,
	DM_DIAGNOSTIC_ARMED = 2,
	DM_DIAGNOSTIC_CONSUMED = 3
};
static std::atomic<uint32_t> diagnostic_dm_state(DM_DIAGNOSTIC_IDLE);
static std::atomic<uint32_t> diagnostic_dm_id(0);
static std::atomic<uint32_t> diagnostic_dm_depth(0);
static std::atomic<bool> diagnostic_ati_live(false);
static bool native_dm_resize_call_active = false;
static NSDisplayResizeControl display_resize_control;
static std::atomic<uint64_t> s_video_display_mode_generation{0};
static std::mutex s_video_mode_gen_mutex;
struct VideoModeGenState {
	bool valid = false;
	uint32 mode_id = 0;
	uint32 depth_mode = 0;
	uint32 bits = 0;
	uint32 pixel_size = 0;
	uint32 row_bytes = 0;
	int width = 0;
	int height = 0;
	uint32 base_addr = 0;
};
static VideoModeGenState s_video_mode_gen_state;

uint64_t VideoDisplayModeGeneration(void)
{
	return s_video_display_mode_generation.load(std::memory_order_acquire);
}

uint64_t VideoBumpDisplayModeGeneration(void)
{
	std::lock_guard<std::mutex> lock(s_video_mode_gen_mutex);
	s_video_mode_gen_state.valid = false;
	return s_video_display_mode_generation.fetch_add(1, std::memory_order_acq_rel) + 1;
}

void VideoRecordConfirmedModeSwitch(uint32 mode_id, uint32 depth_mode,
                                    uint32 bits, uint32 pixel_size,
                                    uint32 row_bytes, int width, int height,
                                    uint32 base_addr)
{
	uint64_t gen = 0;
	{
		std::lock_guard<std::mutex> lock(s_video_mode_gen_mutex);
		const uint32 eff_ps = pixel_size ? pixel_size : bits;
		const bool changed =
			!s_video_mode_gen_state.valid ||
			s_video_mode_gen_state.mode_id != mode_id ||
			s_video_mode_gen_state.depth_mode != depth_mode ||
			s_video_mode_gen_state.bits != bits ||
			s_video_mode_gen_state.pixel_size != eff_ps ||
			s_video_mode_gen_state.row_bytes != row_bytes ||
			s_video_mode_gen_state.width != width ||
			s_video_mode_gen_state.height != height ||
			s_video_mode_gen_state.base_addr != base_addr;
		if (changed) {
			s_video_mode_gen_state.valid = true;
			s_video_mode_gen_state.mode_id = mode_id;
			s_video_mode_gen_state.depth_mode = depth_mode;
			s_video_mode_gen_state.bits = bits;
			s_video_mode_gen_state.pixel_size = eff_ps;
			s_video_mode_gen_state.row_bytes = row_bytes;
			s_video_mode_gen_state.width = width;
			s_video_mode_gen_state.height = height;
			s_video_mode_gen_state.base_addr = base_addr;
			gen = s_video_display_mode_generation.fetch_add(
			    1, std::memory_order_acq_rel) + 1;
		} else {
			gen = s_video_display_mode_generation.load(std::memory_order_acquire);
		}
	}
	display_resize_control.record_mode_commit(
		mode_id, depth_mode, bits, pixel_size, row_bytes, width, height, base_addr, gen);
}

void VideoRecordModeReopenFailure(int error, bool recovered,
                                  uint32 active_mode_id, uint32 active_depth_mode,
                                  uint32 active_bits, uint32 active_pixel_size,
                                  uint32 active_row_bytes, int active_width,
                                  int active_height, uint32 active_base_addr)
{
	uint64_t gen = 0;
	{
		std::lock_guard<std::mutex> lock(s_video_mode_gen_mutex);
		const uint32 eff_ps = active_pixel_size ? active_pixel_size : active_bits;
		const bool changed = recovered && active_row_bytes != 0 && (
			!s_video_mode_gen_state.valid ||
			s_video_mode_gen_state.mode_id != active_mode_id ||
			s_video_mode_gen_state.depth_mode != active_depth_mode ||
			s_video_mode_gen_state.bits != active_bits ||
			s_video_mode_gen_state.pixel_size != eff_ps ||
			s_video_mode_gen_state.row_bytes != active_row_bytes ||
			s_video_mode_gen_state.width != active_width ||
			s_video_mode_gen_state.height != active_height ||
			s_video_mode_gen_state.base_addr != active_base_addr);
		if (changed) {
			s_video_mode_gen_state.valid = true;
			s_video_mode_gen_state.mode_id = active_mode_id;
			s_video_mode_gen_state.depth_mode = active_depth_mode;
			s_video_mode_gen_state.bits = active_bits;
			s_video_mode_gen_state.pixel_size = eff_ps;
			s_video_mode_gen_state.row_bytes = active_row_bytes;
			s_video_mode_gen_state.width = active_width;
			s_video_mode_gen_state.height = active_height;
			s_video_mode_gen_state.base_addr = active_base_addr;
			gen = s_video_display_mode_generation.fetch_add(
			    1, std::memory_order_acq_rel) + 1;
		} else {
			gen = s_video_display_mode_generation.load(std::memory_order_acquire);
		}
	}
	display_resize_control.record_reopen_failure(
		error, recovered, active_mode_id, active_depth_mode, active_bits,
		active_pixel_size, active_row_bytes, active_width, active_height,
		active_base_addr, gen);
}

static uint64 display_resize_now()
{
 return std::chrono::duration_cast<std::chrono::microseconds>(
  std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool VideoDisplayResizeKeepsHostWindow(void)
{
 return display_resize_control.keeps_host_window(display_resize_now());
}

void VideoDisplayResizeCommand(int action, uint32 sequence, int width, int height,
                              char *reply, size_t capacity)
{
 const uint64 now = display_resize_now();
 const auto s = display_resize_control.request(action, sequence, width, height, now);
 char choices[4096]="";size_t used=0;
 for(unsigned i=0;i<s.choice_count && i<NS_RESIZE_MAX_CHOICES;++i) {
  const auto &c=s.choices[i];
  int n=snprintf(choices+used,sizeof choices-used,"%s{\"width\":%d,\"height\":%d,\"bits\":%u}",i?",":"",c.width,c.height,c.bits);
  if(n<0 || size_t(n)>=sizeof choices-used) { choices[0]=0;break; }
  used+=size_t(n);
 }
 static const char *phases[] = {"idle", "planning", "ready", "queued", "switching",
  "deferred", "completing", "complete", "unchanged", "refused", "cancelled"};
 char queue[32]="null", begin[32]="null", set[32]="null", deferred[32]="null", end[32]="null";
 // Absent stage witnesses are null, never a measured zero-duration stage.
 if(s.begin_us && s.confirmed_us) snprintf(queue,sizeof queue,"%llu",(unsigned long long)((s.begin_us-s.confirmed_us)/1000));
 if(s.begin_return_us && s.begin_us) snprintf(begin,sizeof begin,"%llu",(unsigned long long)((s.begin_return_us-s.begin_us)/1000));
 if(s.set_return_us && s.begin_return_us) snprintf(set,sizeof set,"%llu",(unsigned long long)((s.set_return_us-s.begin_return_us)/1000));
 if(s.end_enter_us && s.set_return_us) snprintf(deferred,sizeof deferred,"%llu",(unsigned long long)((s.end_enter_us-s.set_return_us)/1000));
 if(s.finished_us && s.end_enter_us) snprintf(end,sizeof end,"%llu",(unsigned long long)((s.finished_us-s.end_enter_us)/1000));
 const uint64_t live_gen = VideoDisplayModeGeneration();
 snprintf(reply,capacity,"{\"sequence\":%u,\"phase\":\"%s\",\"viewportWidth\":%d,\"viewportHeight\":%d,"
  "\"currentWidth\":%d,\"currentHeight\":%d,\"targetWidth\":%d,\"targetHeight\":%d,\"mode\":%u,\"depth\":%u,\"error\":%d,"
  "\"stride\":%u,\"rowBytes\":%u,\"pixelSize\":%u,\"currentRowBytes\":%u,\"targetRowBytes\":%u,"
  "\"appliedMode\":%u,\"appliedDepth\":%u,\"appliedBits\":%u,\"appliedPixelSize\":%u,\"appliedRowBytes\":%u,"
  "\"appliedWidth\":%d,\"appliedHeight\":%d,\"modeGeneration\":%llu,"
  "\"reopenFailed\":%s,\"reopenRecovered\":%s,"
  "\"queueMs\":%s,\"beginMs\":%s,\"setMs\":%s,\"deferredMs\":%s,\"endMs\":%s,"
  "\"currentBits\":%u,\"targetBits\":%u,\"allChoices\":%s,\"choices\":[%s]}",
  s.sequence,phases[s.phase],s.width,s.height,s.current_width,s.current_height,
  s.target_width,s.target_height,s.mode,s.depth,s.error,
  s.stride,s.row_bytes,s.pixel_size,s.current_row_bytes,s.target_row_bytes,
  s.applied_mode,s.applied_depth,s.applied_bits,s.applied_pixel_size,s.applied_row_bytes,
  s.applied_width,s.applied_height,(unsigned long long)(live_gen ? live_gen : s.mode_generation),
  s.reopen_failed?"true":"false",s.reopen_recovered?"true":"false",
  queue,begin,set,deferred,end,
  s.current_bits,s.target_bits,s.explicit_choices?"true":"false",choices);
}

static bool native_ati_resize_supported()
{
 return MachineAtiRage128PsIdentityEnabled() && MachineProfileIsNewWorld() && RomCompatIsV0228();
}

// Below this much difference from the current mode we do nothing. Without it,
// the window furniture rounding after our own switch could select the next
// mode down and cascade.
static const int kDynamicModeHysteresis = 32;

// Hysteresis alone is not enough when the host window manager CLAMPS the window
// we just opened (small host display, dock, menu bar): the clamped size can miss
// the mode by more than the hysteresis and walk us down one mode per switch.
// More importantly, a measured third transaction after the former 1.5-second
// host-time guard stranded DMEndConfigureDisplays. Require 300 advancing guest
// ticks: five seconds at Mac OS's authentic 60 Hz clock and, unlike wall time,
// evidence that guest clock/scheduler activity continued between transactions.
// The passing repeated-switch gate validates this envelope; it does not assign
// the still-unmeasured asynchronous queue producer. The newest request remains
// pending.
static const uint32 kDynamicModeCooldownTicks = 300;
static uint32 dynamic_mode_last_switch_ticks = 0;

// A production Display Manager transaction yields between Set and End. The
// Handle and system-heap stub are guest-owned objects and must remain live
// across that yield; only the later authentic DMEndConfigureDisplays call may
// release them. Diagnostic one-shots retain their historical synchronous path.
static uint32 deferred_dm_proc_area = 0;
static uint32 deferred_dm_display_state = 0;
static uint32 deferred_dm_set_ticks = 0;
static uint32 deferred_dm_caller_a5 = 0;
static int16 deferred_dm_set_err = noErr;
static bool deferred_dm_finishing = false;
static uint32 deferred_dm_confirmed_sequence=0;
static uint64 deferred_dm_install_token=0;
static bool deferred_dm_short_candidate=false;
// Separate from the inter-transaction cooldown: only qualified, freshly
// confirmed transactions may test the shorter pre-End scheduler interval.
// Opt-in only: absent/invalid overrides retain 300. Named resource loads are
// not completely intercepted, so the installation/outcome guards below do not
// establish safe default-on policy or Display Manager queue readiness.
static uint32 dm_end_defer_ticks()
{
 return NsVMHybridShortDeferRequested()?60u:300u;
}
static const int16 kDMEndDeferred = 1; // internal status, never reported as OSErr

// The PPC observer reads this only when NS_M18_ATI_MODE_CENSUS is armed. The
// synchronous Execute68k interval is the invariant: if DoSwitchMode runs while
// active, it came from our host request; otherwise the guest initiated it.
// Keeping provenance host-side avoids writing a marker into guest state and
// accidentally changing the transaction being measured.
static VideoDMProbeSnapshot dm_probe_snapshot = {};
static VideoATIResolutionProbeSnapshot ati_resolution_probe_snapshot = {};
static VideoATIResolutionClientSummary ati_resolution_client_summary = {};
static uint32 ati_resolution_ndrv_tvector = 0;
static int16 ati_resolution_ndrv_refnum = 0;
static uint32 ati_resolution_ndrv_identity_matches = 0;

bool VideoGetDMProbeSnapshot(VideoDMProbeSnapshot *out)
{
	if (out == NULL)
		return false;
	*out = dm_probe_snapshot;
	return dm_probe_snapshot.active != 0;
}

bool VideoGetATIResolutionProbeSnapshot(VideoATIResolutionProbeSnapshot *out)
{
	if (out == NULL)
		return false;
	*out = ati_resolution_probe_snapshot;
	return ati_resolution_probe_snapshot.active != 0;
}

void VideoJoinATIResolutionNDRVEntry(uint64 sequence, uint32 refnum,
	bool exact_identity)
{
	if (!ati_resolution_probe_snapshot.active ||
	    ati_resolution_probe_snapshot.sequence != sequence ||
	    ati_resolution_probe_snapshot.refnum != refnum)
		return;
	ati_resolution_probe_snapshot.ndrv_entries++;
	if (exact_identity)
		ati_resolution_probe_snapshot.exact_identity_entries++;
}

void VideoSetATIResolutionNDRVIdentity(int16 refnum, uint32 tvector)
{
	// Loader identity is immutable for a boot. Count duplicates instead of last-
	// writer-wins so two matching installs make the client fail as ambiguous.
	ati_resolution_ndrv_identity_matches++;
	if (ati_resolution_ndrv_identity_matches == 1) {
		ati_resolution_ndrv_refnum = refnum;
		ati_resolution_ndrv_tvector = tvector;
	}
}

bool VideoGetATIResolutionClientSummary(VideoATIResolutionClientSummary *out)
{
	if (out == NULL)
		return false;
	*out = ati_resolution_client_summary;
	return ati_resolution_client_summary.attempted != 0;
}

// Permission and diagnostic collection have distinct exact-End scopes. Admission
// is not a delivery witness: the CPU reports only after its real transition.
// No pending source, guest queue, completion word or Tick is authored here.
// Permission scope is independent of collection: normal qualified End calls
// can admit real IRQs without clocks/counters/logging in the diagnostic hooks.
bool ns_dm_end_call_active=false;
bool ns_dm_end_irq_active=false;
// Permission is carried only from a freshly validated Set call site, never
// inferred from a profile or from an unrelated callback which happens to nest.
enum DMEndValidatedKind { DM_END_NONE, DM_END_PS, DM_END_DEFAULT };
static DMEndValidatedKind validated_dm_set_kind=DM_END_NONE;
static DMEndValidatedKind deferred_dm_end_kind=DM_END_NONE;
static uint32 deferred_dm_begin_seam=0;
static bool dm_end_kind_supported(DMEndValidatedKind kind)
{
 if(!MachineProfileIsNewWorld() || !RomCompatIsV0228()) return false;
 const bool ati_live=diagnostic_ati_live.load(std::memory_order_acquire);
 if(kind==DM_END_PS) return ati_live && native_ati_resize_supported();
 if(kind==DM_END_DEFAULT) return !ati_live && !MachineAtiDisplayProbeEnabled();
 return false;
}
static const char *dm_end_kind_name(DMEndValidatedKind kind)
{
 return kind==DM_END_PS?"ps":kind==DM_END_DEFAULT?"default":"none";
}
static int dm_end_irq_mode()
{
 static const int mode=[] {
  const char *e=getenv("NS_DM_END_IRQ_DIAGNOSTIC");
  return e && !strcmp(e,"1") ? 1 : e && !strcmp(e,"0") ? 0 : -1;
 }();return mode;
}
static uint64 end_irq_sequence=0,end_irq_started=0,end_irq_polls=0,end_irq_eligible=0,end_irq_deferred=0;
static uint64 end_irq_delivered_dec=0,end_irq_delivered_ext=0;
static uint64 end_irq_pending_dec=0,end_irq_pending_ext=0,end_irq_pending_both=0;
static bool end_irq_watchdog=false;
static uint64 end_ext_polls=0,end_ext_pending=0,end_ext_depth2=0,end_ext_ee=0;
static uint64 end_ext_route_checks=0,end_ext_route_resolved=0,end_ext_deferred_depth=0,end_ext_deferred_ee=0,end_ext_admitted=0;
static bool end_ext_watchdog=false;
static void dm_end_ext_summary(const char *stage)
{
 fprintf(stderr,"[ATI-DM-END-EXT] %s seq=%llu mode=%d kind=%s polls=%llu pending=%llu pending_depth2=%llu pending_ee=%llu route_checks=%llu route_resolved=%llu deferred_depth=%llu deferred_ee=%llu admitted=%llu delivered=%llu\n",
  stage,(unsigned long long)end_irq_sequence,dm_end_irq_mode(),dm_end_kind_name(deferred_dm_end_kind),
  (unsigned long long)end_ext_polls,(unsigned long long)end_ext_pending,
  (unsigned long long)end_ext_depth2,(unsigned long long)end_ext_ee,
  (unsigned long long)end_ext_route_checks,(unsigned long long)end_ext_route_resolved,
  (unsigned long long)end_ext_deferred_depth,(unsigned long long)end_ext_deferred_ee,
  (unsigned long long)end_ext_admitted,(unsigned long long)end_irq_delivered_ext);fflush(stderr);
}
void VideoNativeDMEndIRQExtPoll(int depth,uint32 msr,bool pending,bool route_measured,bool route_resolved,
                               bool deferred_depth,bool deferred_ee,bool admitted)
{
 if(!ns_dm_end_irq_active) return;
 ++end_ext_polls;
 if(pending) {
  ++end_ext_pending;if(depth==2) ++end_ext_depth2;if(msr&0x8000) ++end_ext_ee;
 }
 if(route_measured) ++end_ext_route_checks;
 if(route_measured && route_resolved) ++end_ext_route_resolved;
 if(deferred_depth) ++end_ext_deferred_depth;
 if(deferred_ee) ++end_ext_deferred_ee;
 if(admitted) ++end_ext_admitted;
 if(!end_ext_watchdog && !(end_ext_polls&1023) && display_resize_now()-end_irq_started>=10000000) {
  end_ext_watchdog=true;dm_end_ext_summary("watchdog");
 }
}
void VideoNativeDMEndIRQPoll(int depth,uint32 pc,uint32 msr,bool published,int dec,int ext,bool deferred_depth)
{
 if(!ns_dm_end_irq_active) return;
 ++end_irq_polls;
 // Raw source-presence counts are not per-source route eligibility or delivery.
 // In particular, a DEC-selected published route does not qualify an EXT route.
 if(dec) ++end_irq_pending_dec;
 if(ext) ++end_irq_pending_ext;
 if(dec && ext) ++end_irq_pending_both;
 if(depth==2 && published && (msr&0x8000) && (dec||ext)) {
  ++end_irq_eligible;if(deferred_depth) ++end_irq_deferred;
 }
 if(!end_irq_watchdog && !(end_irq_polls&1023) && display_resize_now()-end_irq_started>=10000000) {
  end_irq_watchdog=true;
  fprintf(stderr,"[ATI-DM-END-IRQ] watchdog seq=%llu mode=%d kind=%s polls=%llu eligible=%llu deferred=%llu dec_delivered=%llu ext_delivered=%llu pending_dec_polls=%llu pending_ext_polls=%llu pending_both_polls=%llu depth=%d pc=%08x msr=%08x pending_dec=%d pending_ext=%d published=%u\n",
   (unsigned long long)end_irq_sequence,dm_end_irq_mode(),dm_end_kind_name(deferred_dm_end_kind),(unsigned long long)end_irq_polls,
   (unsigned long long)end_irq_eligible,(unsigned long long)end_irq_deferred,
   (unsigned long long)end_irq_delivered_dec,(unsigned long long)end_irq_delivered_ext,
   (unsigned long long)end_irq_pending_dec,(unsigned long long)end_irq_pending_ext,
   (unsigned long long)end_irq_pending_both,depth,pc,msr,dec,ext,published);
  fflush(stderr);
 }
}
void VideoNativeDMEndIRQDelivered(int source,int depth,uint32 restart,uint32 entry,uint32 srr1)
{
 if(!ns_dm_end_irq_active || depth!=2) return;
 uint64 &count=source==1?end_irq_delivered_dec:end_irq_delivered_ext;
 if(++count==1) {
  fprintf(stderr,"[ATI-DM-END-IRQ] delivered seq=%llu kind=%s source=%s depth=%d restart=%08x entry=%08x srr1=%08x\n",
   (unsigned long long)end_irq_sequence,dm_end_kind_name(deferred_dm_end_kind),source==1?"DEC":"EXT",depth,restart,entry,srr1);fflush(stderr);
 }
}

static int dm_nested_interrupt_override()
{
 static const int mode=[] {
  const char *e=getenv("NS_DM_NESTED_INTERRUPTS");
  return e && !strcmp(e,"0")?0:e && !strcmp(e,"1")?1:-1;
 }();return mode;
}

bool VideoNativeDMNestedInterrupts(void)
{
 // A catalogue-validated native Set can need real interrupts to finish.
 // Qualified production End has a separate scope; collection remains opt-in.
 // Every unrelated nested Toolbox call stays fenced.
 if (!dm_probe_snapshot.active && !ns_dm_end_call_active && !ns_dm_end_irq_active) return false;
 const int override_mode=dm_nested_interrupt_override();
 if (override_mode==0) return false;
 // Literal diagnostic0 retains the old fence for controlled comparisons. The
 // absent flag admits only the same validated, currently bound End scope.
 if(ns_dm_end_call_active || ns_dm_end_irq_active)
  return ns_dm_end_call_active && dm_end_irq_mode()!=0 && dm_end_kind_supported(deferred_dm_end_kind);
 // The new Default permission applies only to End. Its Set and every other
 // non-ATI nested callback retain the existing production delivery fence.
 if(!diagnostic_ati_live.load(std::memory_order_acquire)) return false;
 static const bool diagnostic_configured=getenv("NS_DM_DIAGNOSTIC_ID")!=NULL;
 return (native_dm_resize_call_active && native_ati_resize_supported()) ||
        (override_mode==1 && diagnostic_configured);
}

bool VideoDynamicModeEnabled(void)
{
	// Only the qualified Ps/v02.28 path has a native public-mode client.
	// Other ATI adapters must stay fixed; generated Default IDs are never
	// a fallback when the live native catalogue cannot be used.
	if (diagnostic_ati_live.load(std::memory_order_acquire) && !native_ati_resize_supported())
		return false;
	const char *e = getenv("NS_DYNAMIC_RESIZE");
	if (e && e[0])
		return e[0] != '0';
	return PrefsFindBool("dynamic_resize");
}

void VideoRequestDynamicMode(int width, int height)
{
	if (!VideoDynamicModeEnabled())
		return;
	if (width <= 0 || height <= 0 || width > 0xffff || height > 0xffff)
		return;
	dynamic_mode_request.store(((uint32_t)width << 16) | (uint32_t)height,
	                           std::memory_order_relaxed);
}

void VideoNotifyNativeAtiLive(void)
{
	/* This notification follows complete PixMap-format and BAR-extent
	 * validation in SDL. An ATI preference or PCI identity alone is not enough:
	 * consuming the diagnostic before the NDRV owns scanout reproduced a host
	 * request against the wrong driver and made a harness miss look like a guest
	 * refusal. Monotonic within a single boot generation; VideoResetForRestart()
	 * clears it across same-PID Restart. */
	// SDL notifies on every validated frame, not just the initial takeover.
	// Clearing every time would erase host requests before the guest idle seam.
	if (!diagnostic_ati_live.exchange(true, std::memory_order_acq_rel))
		dynamic_mode_request.store(0, std::memory_order_relaxed);
}

int VideoArmDiagnosticDMTransaction(void)
{
	const char *id_text = getenv("NS_DM_DIAGNOSTIC_ID");
	if (!id_text || !id_text[0])
		return 0;					// ordinary display-size RPC

	const char *depth_text = getenv("NS_DM_DIAGNOSTIC_DEPTH");
	const char *census = getenv("NS_M18_ATI_MODE_CENSUS");
	char *id_end = NULL;
	char *depth_end = NULL;
	const unsigned long id = strtoul(id_text, &id_end, 0);
	const unsigned long depth = depth_text && depth_text[0]
		? strtoul(depth_text, &depth_end, 0) : 0;
	if (!census || strcmp(census, "1") || id_end == id_text || *id_end ||
	    id > 0xfffffffful || !depth_text || !depth_text[0] ||
	    depth_end == depth_text || *depth_end || depth > 0xfffffffful) {
		fprintf(stderr,
		        "[RESIZE] refusing diagnostic DM one-shot: requires census=1 "
		        "and uint32 NS_DM_DIAGNOSTIC_ID/DEPTH\n");
		fflush(stderr);
		return -1;				// fail closed; never fall through to resize
	}

	uint32_t expected = DM_DIAGNOSTIC_IDLE;
	if (diagnostic_dm_state.compare_exchange_strong(
	        expected, DM_DIAGNOSTIC_ARMING,
	        std::memory_order_acq_rel, std::memory_order_acquire)) {
		diagnostic_dm_id.store((uint32_t)id, std::memory_order_relaxed);
		diagnostic_dm_depth.store((uint32_t)depth, std::memory_order_relaxed);
		/* ARMING reserves the only transaction while remaining invisible to the
		 * task-time consumer. Publish ARMED with release ordering only after both
		 * operands exist; its acquire CAS then cannot observe zero/stale values. */
		diagnostic_dm_state.store(DM_DIAGNOSTIC_ARMED, std::memory_order_release);
		fprintf(stderr,
		        "[RESIZE] diagnostic DM one-shot armed id=0x%02x depth=0x%02x; "
		        "waiting for live ATI PixMap\n",
		        (unsigned)id, (unsigned)depth);
	} else {
		fprintf(stderr,
		        "[RESIZE] diagnostic DM one-shot already %s; duplicate RPC ignored\n",
		        expected == DM_DIAGNOSTIC_ARMING ? "arming" :
		        expected == DM_DIAGNOSTIC_ARMED ? "armed" : "consumed");
	}
	fflush(stderr);
	return 1;
}

// DMSetDisplayMode(theDevice, displayModeID, &depthMode, reserved, displayState)
// is a selector call on trap 0xABEB: selector high byte = parameter word count
// (10 words = five longs), low byte = routine.
//
// The selector is 0x0A11, independently matched in the ROM and every checked
// Universal Interfaces inline form. InterfaceLib!DMSetDisplayMode's TVector
// points at PPC glue at
// 0x500fa6d8, which disassembles to:
//
//   mflr r0; stw r0,8(r1); stwu r1,-0x40(r1)
//   mr   r10,r7 / mr r9,r6 / mr r6,r3 / mr r7,r4 / mr r8,r5   ; shuffle args
//   lwz  r3,0x1dac(0)                                          ; DM dispatch cell
//   li   r4,-0x58 ; addis r4,r4,4                              ; 0x0003ffa8
//   li   r5,0xa11                                              ; <-- SELECTOR
//   bl   0x5011ed1c                                            ; dispatch helper
//   extsh r3,r3                                                ; sign-extend OSErr
//
// 0x0a as the parameter-word count matches five long arguments, which is a
// consistency check on the reading. The earlier experimental 0x0a18 value was
// a local miscopy; it was not supplied by Universal Interfaces.
//
// MEASURED CAVEAT (#632): 0xABEB is a SHARED selector dispatcher in this ROM --
// rom_patches.cpp already documents the Name Registry riding the same trap
// (`moveq #-1,d0 ; _abeb`). The earlier 0x0a18 experiment entered and never
// returned on 9.2.1. That run was useful evidence but did not identify the
// complete failure: even correctly resolved 68K-backed CFM routines hung when
// entered with CallMacOS. The working route combines the verified 0x0a11
// selector with Execute68k's nested-68K bookkeeping.
static uint16 dm_set_display_mode_selector(void)
{
	static uint16 sel = 0;
	if (sel == 0) {
		const char *e = getenv("NS_DM_SET_MODE_SELECTOR");
		long v = (e && *e) ? strtol(e, NULL, 0) : 0x0a11;
		sel = (uint16)((v > 0 && v <= 0xffff) ? v : 0x0a11);
	}
	return sel;
}

#define LMEM_MAIN_DEVICE 0x8a4		// GDHandle of the main screen

// GDevice records are movable: the Handle and driver refnum bind the owner,
// while a changed record address alone is not replacement. This is a bounded
// read-only binding check, not proof against Handle/refnum reuse. Never query
// Status here: End still owns an open Display Manager transaction.
struct DMEndOwner {
 uint32 handle=0,record=0;
 int16 refnum=0;
 bool valid=false;
};
static DMEndOwner deferred_dm_owner;
static bool dm_end_owner_ram(uint32 p,uint32 n)
{
 return p && n && p>=RAMBase && (uint64)p+n<=(uint64)RAMBase+RAMSize;
}
static DMEndOwner dm_end_owner_snapshot(uint32 expected_handle,DMEndValidatedKind kind)
{
 DMEndOwner owner;
 if(kind!=DM_END_PS && kind!=DM_END_DEFAULT) return owner;
 const uint32 handle=ReadMacInt32(LMEM_MAIN_DEVICE);
 if(handle!=expected_handle || !dm_end_owner_ram(handle,4)) return owner;
 const uint32 record=ReadMacInt32(handle);
 if(!dm_end_owner_ram(record,2)) return owner;
 const int16 refnum=(int16)ReadMacInt16(record);
 // Native Status requires an installed negative unit refnum. Default Display
 // also legitimately uses zero; imposing the native contract there denies it.
 if(kind==DM_END_PS && refnum>=0) return owner;
 owner.handle=handle;owner.record=record;owner.refnum=refnum;owner.valid=true;
 return owner;
}
static bool dm_end_owner_matches(const DMEndOwner &saved,const DMEndOwner &current)
{
 return saved.valid && current.valid && saved.handle==current.handle && saved.refnum==current.refnum;
}


/*
 *  Preferred route: resolve DMSetDisplayMode through CFM and call the PowerPC
 *  TVector directly, instead of guessing a selector for a shared A-trap
 *  dispatcher. This uses two primitives the tree already relies on --
 *  FindLibSymbol() (the same GetSharedLibrary/FindSymbol pair ether.cpp uses to
 *  bind OTKernelLib) and CallMacOS5().
 *
 *  It is also SAFE to probe: an unknown library or symbol makes FindLibSymbol()
 *  return 0, which is a clean miss and a log line, not a hang. That is the whole
 *  reason to prefer it over trying selector values one boot at a time.
 *
 *  Candidate libraries are tried in order and every outcome is logged, so one
 *  boot turns "which library exports this?" from a guess into a measurement.
 */
/*
 *  Is this resolved symbol a real PowerPC TVector, or a Mixed Mode
 *  RoutineDescriptor wrapping a 68K implementation?
 *
 *  This matters because CallMacOS() assumes a TVector: it reads the code
 *  pointer from word 0 and the TOC from word 1 and jumps. A RoutineDescriptor
 *  starts with the Mixed Mode A-trap 0xAAFE instead, so word 0 is 0xAAFE0000 --
 *  jumping there executes garbage, which looks exactly like the spin we
 *  measured. Display Manager is 68K-backed in the ROM, so this is the likely
 *  shape of the bug, and it is OURS rather than Mac OS's.
 *
 *  Read-only, so it runs unconditionally and reports on every resolve.
 */
static bool dm_symbol_is_routine_descriptor(const char *what, uint32 sym)
{
	if (sym == 0)
		return false;
	const uint32 w0 = ReadMacInt32(sym);
	const uint32 w1 = ReadMacInt32(sym + 4);
	const bool is_rd = (ReadMacInt16(sym) == 0xaafe);
	fprintf(stderr, "[RESIZE] %s @%08x word0=%08x word1=%08x -> %s\n",
	        what, (unsigned)sym, (unsigned)w0, (unsigned)w1,
	        is_rd ? "RoutineDescriptor (68K-backed; CallMacOS would jump into "
	                "the 0xAAFE trap word -- OUR bug)"
	              : "TVector (code+TOC; safe for CallMacOS)");
	fflush(stderr);
	return is_rd;
}

// Weak platform hooks overridden by video_sdl3.cpp to pause the 60 Hz redraw
// thread, clear its native scanout latch/surface geometry, and resume across
// same-PID Restart without breaking SDL2/headless builds.
extern "C" __attribute__((weak)) void VideoPlatformPauseForRestart(void) {}
extern "C" __attribute__((weak)) void VideoPlatformResetForRestart(void) {}
extern "C" __attribute__((weak)) void VideoPlatformResumeAfterRestart(void) {}

void VideoPauseForRestart(void)
{
	VideoBumpDisplayModeGeneration();
	VideoPlatformPauseForRestart();
}

void VideoResumeAfterRestart(void)
{
	VideoPlatformResumeAfterRestart();
}

// File-scope caches for per-boot guest lookups/probes so VideoResetForRestart()
// clears Gen-1 state across same-PID Restart (#3360).
static uint32 dm_set_display_mode_cached_tvect = 0;
static bool dm_set_display_mode_resolved = false;
static int dm_present_cached = -1;
static bool ati_resolution_chain_attempted = false;
static bool ati_public_catalogue_attempted = false;

static uint32 dm_set_display_mode_tvect(void)
{
	if (dm_set_display_mode_resolved)
		return dm_set_display_mode_cached_tvect;
	dm_set_display_mode_resolved = true;

	// Pascal strings, length-prefixed the way ether.cpp writes them.
	static const char *const libs[] = {
		"\014InterfaceLib",
		"\012DisplayLib",
		"\021DisplayManagerLib",
		"\020VideoServicesLib",
	};
	for (unsigned i = 0; i < sizeof(libs) / sizeof(libs[0]); i++) {
		const uint32 t = FindLibSymbol(libs[i], "\020DMSetDisplayMode");
		fprintf(stderr, "[RESIZE] CFM %s!DMSetDisplayMode -> %08x\n",
		        libs[i] + 1, (unsigned)t);
		if (t) {
			// Classify before anyone calls it: a RoutineDescriptor must NOT be
			// handed to CallMacOS.
			if (dm_symbol_is_routine_descriptor("DMSetDisplayMode", t)) {
				fprintf(stderr, "[RESIZE] symbol is a RoutineDescriptor -- CallMacOS "
				        "would jump into the 0xAAFE trap word; refusing\n");
				fflush(stderr);
				break;			// leave tvect 0; refuse the CallMacOS route
			}
			dm_set_display_mode_cached_tvect = t;
			break;
		}
	}
	if (dm_set_display_mode_cached_tvect == 0)
		fprintf(stderr, "[RESIZE] DMSetDisplayMode not exported by any candidate library\n");
	fflush(stderr);
	return dm_set_display_mode_cached_tvect;
}

/*
 *  Clear all per-boot guest video, Display Manager, ATI NDRV, and resize
 *  transaction state on same-PID NewWorld machine restart (#3360).
 *
 *  WHY (technical): ns_newworld_reset_machine() wipes guest RAM and reboots
 *  generation 2 in the same host process. Cached guest TVectors/GDHandles,
 *  one-way ATI takeover latches, duplicate-install counters, and in-flight
 *  deferred Display Manager / resize tickets all refer to generation 1.
 *  WHY (plain): without this reset, generation 2 sees stale ATI state on early
 *  boot or Extensions-Off, refuses Gen-2 ATI NDRV registration as a duplicate,
 *  or calls CallMacOS() on a wiped Gen-1 guest RAM address during resize.
 */
void VideoResetForRestart(void)
{
	// Dispose host-side VidLocals without calling Mac_sysfree(): guest RAM is
	// wiped immediately after this hook, and leaving private_data non-NULL with
	// video_private_native == false would cause Gen-2 VideoDisposePrivateData()
	// to call Mac_sysfree() on Gen-1 guest pointers during kInitializeCommand.
	if (private_data != NULL) {
		delete private_data;
		private_data = NULL;
	}
	iocic_tvect = 0;
	vslnewis_tvect = 0;
	vsldisposeis_tvect = 0;
	vsldois_tvect = 0;
	nqdmisc_tvect = 0;
	video_import_table = 0;
	video_private_native = false;
	video_closure_live = false;

	dynamic_mode_request.store(0, std::memory_order_relaxed);
	diagnostic_ati_live.store(false, std::memory_order_release);
	diagnostic_dm_state.store(DM_DIAGNOSTIC_IDLE, std::memory_order_release);
	diagnostic_dm_id.store(0, std::memory_order_relaxed);
	diagnostic_dm_depth.store(0, std::memory_order_relaxed);
	native_dm_resize_call_active = false;
	dynamic_mode_last_switch_ticks = 0;

	deferred_dm_proc_area = 0;
	deferred_dm_display_state = 0;
	deferred_dm_set_ticks = 0;
	deferred_dm_caller_a5 = 0;
	deferred_dm_set_err = noErr;
	deferred_dm_finishing = false;
	deferred_dm_confirmed_sequence = 0;
	deferred_dm_install_token = 0;
	deferred_dm_short_candidate = false;

	dm_probe_snapshot = {};
	ati_resolution_probe_snapshot = {};
	ati_resolution_client_summary = {};
	ati_resolution_ndrv_tvector = 0;
	ati_resolution_ndrv_refnum = 0;
	ati_resolution_ndrv_identity_matches = 0;

	ns_dm_end_call_active = false;
	ns_dm_end_irq_active = false;
	validated_dm_set_kind = DM_END_NONE;
	deferred_dm_end_kind = DM_END_NONE;
	deferred_dm_begin_seam = 0;
	deferred_dm_owner = DMEndOwner{};
	end_irq_watchdog = false;
	end_ext_watchdog = false;

	dm_set_display_mode_cached_tvect = 0;
	dm_set_display_mode_resolved = false;
	dm_present_cached = -1;
	ati_resolution_chain_attempted = false;
	ati_public_catalogue_attempted = false;
	save_conf_id = APPLE_W_640x480;
	save_conf_mode = APPLE_8_BIT;

	display_resize_control.reset_for_restart();
	VideoPlatformResetForRestart();
}

// The caller world is ABI context, not a guessed low-memory replacement.
// Keep a diagnostic rollback for the pre-fix zero-A5 control; this does not
// qualify ATI mode IDs or change the live-driver admission rule above.
static uint32 dm_caller_a5(uint32 caller_a5)
{
	static const bool preserve = [] {
		const char *e = getenv("NS_DM_CALLER_A5");
		return !e || strcmp(e, "0") != 0;
	}();
	return preserve ? caller_a5 : 0;
}

// DMBeginConfigureDisplays(Handle *) and DMEndConfigureDisplays(Handle) are
// one-long calls on the same shared dispatcher. These selectors are the exact
// Universal Interfaces inline forms (0x0206 / 0x0207); their high byte also
// cross-checks the two parameter words on the 68K stack.
static int16 call_dm_one_long(uint32 proc_area, uint16 selector, uint32 arg, uint32 caller_a5,
                              uint32 *returned_a5 = nullptr)
{
	static const uint8 proc_template[] = {
		0x55, 0x4f,                           // subq.w #2,sp ; OSErr result
		0x2f, 0x3c, 0x00, 0x00, 0x00, 0x00, // move.l #arg,-(sp)
		0x30, 0x3c, 0x00, 0x00,             // move.w #selector,d0
		0xab, 0xeb,                           // _DisplayDispatch
		0x30, 0x1f,                           // move.w (sp)+,d0
		(uint8)(M68K_RTS >> 8), (uint8)(M68K_RTS & 0xff)
	};
	M68kRegisters r = {};
	r.a[5] = caller_a5;
	Host2Mac_memcpy(proc_area, proc_template, sizeof(proc_template));
	WriteMacInt32(proc_area + 4, arg);
	WriteMacInt16(proc_area + 10, selector);
	Execute68k(proc_area, &r);
	if(returned_a5) *returned_a5=r.a[5]; // Actual returned register, not CurrentA5.
	return (int16)(r.d[0] & 0xffff);
}

// Ask Display Manager to switch to `apple_id` at `depth_mode`.
// Returns the OSErr it reported, or a negative sentinel if we could not call.
static int16 call_dm_set_display_mode(uint32 apple_id, uint32 depth_mode,
                                     bool from_checkload, bool defer_end, uint32 caller_a5,
                                     uint32 confirmed_sequence=0, uint64 install_token=0)
{
	M68kRegisters r = {};
	// Display Manager can call ROM helpers that address globals through A5
	// (v02.28 5008cd0a: movea.l (a5),a0). A zeroed host call frame loses
	// that guest caller world and can turn low-memory data into a pointer.
	// Carry the actual EmulOp caller's A5; do not patch CurrentA5 or guest globals.
	r.a[5] = caller_a5;

	const uint32 main_device = ReadMacInt32(LMEM_MAIN_DEVICE);
	if (main_device == 0) {
		fprintf(stderr, "[RESIZE] no MainDevice yet -- guest QuickDraw not up\n");
		return -32000;
	}

	// Display Manager present? gestaltDisplayMgrAttr = 'dply'. Asking turns
	// "the guest has no Display Manager" into a clear log line instead of an
	// unexplained trap into an unimplemented dispatcher. Once per boot is
	// enough; VideoResetForRestart() resets dm_present_cached across Restart.
	if (dm_present_cached < 0) {
		r.d[0] = FOURCC('d','p','l','y');
		Execute68kTrap(0xa1ad, &r);		// Gestalt()
		dm_present_cached = (r.d[0] & 0xffff) ? 0 : 1;
		fprintf(stderr, "[RESIZE] Display Manager %s (Gestalt 'dply' attrs=0x%08x)\n",
		        dm_present_cached ? "present" : "ABSENT", (unsigned)r.a[0]);
		fflush(stderr);
	}
	if (!dm_present_cached)
		return -32002;

	/*
	 *  HOW THIS IS CALLED, and why it took four wrong answers to get here.
	 *
	 *  Display Manager is reached through the 68K A-trap dispatcher with a
	 *  selector in d0, executed via Execute68k -- the sanctioned nested-68K
	 *  path. Two things had to be right at once:
	 *
	 *    1. THE SELECTOR IS 0x0A11, independently matched in the ROM and the
	 *       Universal Interfaces inline form. InterfaceLib!DMSetDisplayMode's
	 *       TVector
	 *       points at PPC glue at 0x500fa6d8 which does `li r5,0xa11` before
	 *       dispatching. (High byte 0x0a = ten parameter words = five longs,
	 *       which cross-checks the reading.)
	 *
	 *    2. IT MUST GO THROUGH Execute68k, NOT CallMacOS. execute_macos_code()
	 *       saves PPC registers and builds an EXEC_RETURN trampoline but does
	 *       none of the 68K-emulator bookkeeping Execute68k does, and it cannot
	 *       complete a PPC->68K Mixed Mode round trip from inside a
	 *       host-initiated call. Measured: harmless InterfaceLib!SysBeep never
	 *       returns through CallMacOS from this seam, while the pure-PowerPC
	 *       leaf InterfaceLib!TickCount does. Every other CallMacOS site in
	 *       this tree binds a NATIVE PowerPC library (OTKernelLib,
	 *       NameRegistryLib) -- we were the first to aim it at a 68K-backed
	 *       routine.
	 *
	 *  With both right, Display Manager returns noErr, drives our driver
	 *  through cscSwitchMode, and the OS reconfigures the desktop.
	 *
	 *  NS_DM_FORCE_CFM=1 selects the CallMacOS route instead. It is kept only
	 *  to reproduce finding (2); it hangs on 9.2.1.
	 */
	// --- preferred: the native CFM call ------------------------------------
	bool force_cfm = false;
	{
		const char *e = getenv("NS_DM_FORCE_CFM");
		force_cfm = (e && e[0] && e[0] != '0');
	}
	const uint32 tvect = force_cfm ? dm_set_display_mode_tvect() : 0;
	if (tvect) {
		r.d[0] = 4;
		Execute68kTrap(0xa71e, &r);		// NewPtrSysClear() for the depthMode in/out
		const uint32 cfm_depth_ptr = r.a[0];
		if (cfm_depth_ptr == 0) {
			fprintf(stderr, "[RESIZE] NewPtrSysClear failed -- cannot call Display Manager\n");
			return -32001;
		}
		WriteMacInt32(cfm_depth_ptr, depth_mode);
		fprintf(stderr, "[RESIZE] stage=call-enter route=cfm tvect=%08x device=%08x "
		        "mode=0x%02x depth=0x%02x\n",
		        (unsigned)tvect, (unsigned)main_device,
		        (unsigned)apple_id, (unsigned)depth_mode);
		fflush(stderr);
		const uint32 rc = CallMacOS5(uint32, tvect, main_device, apple_id,
		                             cfm_depth_ptr, 0, 0);
		const int16 cfm_err = (int16)(rc & 0xffff);
		fprintf(stderr, "[RESIZE] stage=call-return route=cfm osErr=%d depthOut=0x%02x\n",
		        (int)cfm_err, (unsigned)ReadMacInt32(cfm_depth_ptr));
		fflush(stderr);
		r.a[0] = cfm_depth_ptr;
		Execute68kTrap(0xa01f, &r);		// DisposePtr()
		return cfm_err;
	}

	// --- the working route: 68K A-trap dispatch via Execute68k -------------
	// 0xABEB is a SHARED selector dispatcher -- rom_patches.cpp documents the
	// Name Registry riding the same trap as `moveq #-1,d0 ; _abeb`.
	if (force_cfm) {
		fprintf(stderr, "[RESIZE] NS_DM_FORCE_CFM set but DMSetDisplayMode did not "
		        "resolve to a callable TVector\n");
		fflush(stderr);
		return -32003;
	}

	static const uint8 proc_template[] = {
		0x55, 0x4f,							//  0: subq.w  #2,sp        ; OSErr result
		0x2f, 0x3c, 0x00, 0x00, 0x00, 0x00,	//  2: move.l  #theDevice,-(sp)
		0x2f, 0x3c, 0x00, 0x00, 0x00, 0x00,	//  8: move.l  #displayModeID,-(sp)
		0x2f, 0x3c, 0x00, 0x00, 0x00, 0x00,	// 14: move.l  #depthModePtr,-(sp)
		0x42, 0xa7,							// 20: clr.l   -(sp)        ; reserved
		0x2f, 0x3c, 0x00, 0x00, 0x00, 0x00,	// 22: move.l  #displayState,-(sp)
		0x30, 0x3c, 0x0a, 0x18,				// 28: move.w  #selector,d0
		0xab, 0xeb,							// 32: _DisplayDispatch
		0x30, 0x1f,							// 34: move.w  (sp)+,d0     ; OSErr
		(uint8)(M68K_RTS >> 8), (uint8)(M68K_RTS & 0xff)
	};

	// One system heap block holds the largest stub, the transaction Handle,
	// and the in/out depthMode long.
	const uint32 proc_size = (uint32)sizeof(proc_template);
	r.d[0] = proc_size + 8;
	Execute68kTrap(0xa71e, &r);			// NewPtrSysClear()
	const uint32 proc_area = r.a[0];
	if (proc_area == 0) {
		fprintf(stderr, "[RESIZE] NewPtrSysClear failed -- cannot call Display Manager\n");
		return -32001;
	}
	const uint32 state_ptr = proc_area + proc_size;
	const uint32 depth_ptr = state_ptr + 4;

	// Make the documented configuration boundary explicit. SUSPECTED link under
	// test: the prior null-state call changed geometry but live Console validation
	// found Finder window chrome stale until the next click. The API contract
	// motivates Begin/End, but a no-click live run must still verify that this
	// transaction cures the redraw; no Display Notice count is claimed here.
	fprintf(stderr, "[RESIZE] stage=begin-configure selector=0x0206\n");
	fflush(stderr);
	const int16 begin_err = call_dm_one_long(proc_area, 0x0206, state_ptr, caller_a5);
	display_resize_control.begun(display_resize_now());
	const uint32 display_state = ReadMacInt32(state_ptr);
	fprintf(stderr, "[RESIZE] stage=begin-return osErr=%d state=%08x\n",
	        (int)begin_err, (unsigned)display_state);
	fflush(stderr);
	if (begin_err != noErr) {
		r.a[0] = proc_area;
		Execute68kTrap(0xa01f, &r);		// DisposePtr()
		return begin_err;
	}
	if (display_state == 0) {
		// noErr promises a live configuration Handle. Continuing with NULL would
		// silently fall back to the old immediate Set call and make the logs claim
		// a transaction that never existed. Fail before Set/End instead.
		fprintf(stderr, "[RESIZE] begin returned noErr without a display-state Handle\n");
		fflush(stderr);
		r.a[0] = proc_area;
		Execute68kTrap(0xa01f, &r);		// DisposePtr()
		return -32004;
	}

	Host2Mac_memcpy(proc_area, proc_template, proc_size);
	WriteMacInt32(proc_area + 4, main_device);
	WriteMacInt32(proc_area + 10, apple_id);
	WriteMacInt32(proc_area + 16, depth_ptr);
	WriteMacInt32(proc_area + 24, display_state);
	WriteMacInt16(proc_area + 30, dm_set_display_mode_selector());
	WriteMacInt32(depth_ptr, depth_mode);

	// Staged so a stall is attributable. The call runs guest Toolbox code that
	// re-enters our own driver; if it never comes back, the last stage printed
	// says whether we even got into Display Manager.
	fprintf(stderr, "[RESIZE] stage=call-enter route=atrap device=%08x mode=0x%02x depth=0x%02x "
	        "selector=0x%04x stub=%08x\n",
	        (unsigned)main_device, (unsigned)apple_id, (unsigned)depth_mode,
	        (unsigned)dm_set_display_mode_selector(), (unsigned)proc_area);
	fflush(stderr);
	dm_probe_snapshot.sequence++;
	dm_probe_snapshot.active = 1;
	dm_probe_snapshot.device = main_device;
	dm_probe_snapshot.requested_id = apple_id;
	dm_probe_snapshot.requested_depth = depth_mode;
	dm_probe_snapshot.display_state = display_state;
	dm_probe_snapshot.stub = proc_area;
	dm_probe_snapshot.seam = from_checkload ? 1u : 0u;
	Execute68k(proc_area, &r);
	dm_probe_snapshot.active = 0;
	const int16 set_err = (int16)(r.d[0] & 0xffff);
	fprintf(stderr, "[RESIZE] stage=call-return osErr=%d depthOut=0x%02x\n",
	        (int)set_err, (unsigned)ReadMacInt32(depth_ptr));
	fflush(stderr);

	if (defer_end) {
		/* DMSetDisplayMode has synchronously reopened the driver, but Mac OS may
		 * still have Display Manager work queued for its cooperative scheduler.
		 * Calling End from this same host-entered idle turn intermittently spins
		 * forever in the ROM's queue wait. Preserve the documented transaction
		 * Handle and return to Mac OS; the service below waits for the measured
		 * default 300-Tick scheduler envelope before authentic End; the separate
		 * explicit short-defer experiment has additional owner/policy guards.
		 * No queue record, completion flag, mode, or framebuffer is host-authored. */
		deferred_dm_proc_area = proc_area;
		deferred_dm_display_state = display_state;
		deferred_dm_set_ticks = ReadMacInt32(0x016a);
		display_resize_control.step(NS_RESIZE_DEFERRED, display_resize_now());
		// End and disposal belong to the same guest caller world as Begin/Set.
		deferred_dm_caller_a5 = caller_a5;
		deferred_dm_set_err = set_err;
        // Only an explicitly validated successful Set can license this separate
        // scope. A profile match or diagnostic Set is not enough.
        deferred_dm_end_kind=set_err==noErr && dm_end_kind_supported(validated_dm_set_kind)
         ? validated_dm_set_kind : DM_END_NONE;
        deferred_dm_owner=dm_end_owner_snapshot(main_device,deferred_dm_end_kind);
        const auto confirmed=display_resize_control.snapshot();
        // Keep the token captured before Begin/Set. A reset or nested load
        // during those guest calls must not substitute a newer authority.
        deferred_dm_confirmed_sequence=confirmed_sequence;
        deferred_dm_install_token=install_token;
        deferred_dm_short_candidate=set_err==noErr && confirmed_sequence &&
         confirmed.sequence==confirmed_sequence && confirmed.phase==NS_RESIZE_DEFERRED &&
         install_token && install_token==NsVMHybridInstallToken() &&
         dm_end_kind_supported(deferred_dm_end_kind);
        deferred_dm_begin_seam=from_checkload?1u:0u;
		fprintf(stderr,
		        "[RESIZE] stage=end-deferred state=%08x until guest tick advances past %u\n",
		        (unsigned)display_state, (unsigned)deferred_dm_set_ticks);
		fflush(stderr);
		return kDMEndDeferred;
	}

	// Always close a successfully opened transaction, even when the requested
	// mode was refused. Prefer the Set error; otherwise report End's result.
	fprintf(stderr, "[RESIZE] stage=end-configure selector=0x0207 state=%08x\n",
	        (unsigned)display_state);
	fflush(stderr);
	const int16 end_err = call_dm_one_long(proc_area, 0x0207, display_state, caller_a5);
	fprintf(stderr, "[RESIZE] stage=end-return osErr=%d\n", (int)end_err);
	fflush(stderr);

	r.a[0] = proc_area;
	Execute68kTrap(0xa01f, &r);			// DisposePtr()
	return set_err != noErr ? set_err : end_err;
}

static bool finish_deferred_dm_transaction(uint32 current_caller_a5, bool from_checkload)
{
	if (deferred_dm_proc_area == 0)
		return false;
	if (deferred_dm_finishing)
		return true;

	const uint32 guest_ticks = ReadMacInt32(0x016a);
	const uint32 elapsed=guest_ticks-deferred_dm_set_ticks; // unsigned wraparound
    if(elapsed<60) return true;
    bool short_wait=false;
    if(elapsed<kDynamicModeCooldownTicks) {
     if(!deferred_dm_short_candidate || dm_end_defer_ticks()!=60) return true;
     const auto confirmed=display_resize_control.snapshot();
     const DMEndOwner owner=dm_end_owner_snapshot(deferred_dm_owner.handle,deferred_dm_end_kind);
     short_wait=confirmed.sequence==deferred_dm_confirmed_sequence &&
      confirmed.phase==NS_RESIZE_DEFERRED && deferred_dm_install_token &&
      NsVMHybridInstallToken()==deferred_dm_install_token &&
      !ns_m18_vm_shadow_active_flag && !ns_checkpoint_restore_armed() &&
      ReadMacInt16(0x0b78)==0xfd8a &&
      dm_end_kind_supported(deferred_dm_end_kind) && dm_end_owner_matches(deferred_dm_owner,owner) &&
      dm_end_irq_mode()!=0 && dm_nested_interrupt_override()!=0 && NsDisplayResizeOuterDepth()==1;
     // A failed guard never gains authority later in this transaction. Genuine
     // End still occurs at 300 with its original Handle/A5; no retry is forged.
     if(!short_wait) { deferred_dm_short_candidate=false;return true; }
    }
    fprintf(stderr,"[RESIZE-DEFER] ticket=%u selected_wait=%u elapsed_ticks=%u install_token=%llu outer_depth=%d\n",
     deferred_dm_confirmed_sequence,short_wait?60u:300u,elapsed,
     (unsigned long long)deferred_dm_install_token,NsDisplayResizeOuterDepth());

	deferred_dm_finishing = true;
	display_resize_control.step(NS_RESIZE_COMPLETING, display_resize_now());
	const uint32 proc_area = deferred_dm_proc_area;
	const uint32 display_state = deferred_dm_display_state;
	const int16 set_err = deferred_dm_set_err;
	fprintf(stderr,
	        "[RESIZE] stage=end-configure selector=0x0207 state=%08x after guest tick %u->%u\n",
	        (unsigned)display_state, (unsigned)deferred_dm_set_ticks,
	        (unsigned)guest_ticks);
	fflush(stderr);
    const bool end_kind_supported=dm_end_kind_supported(deferred_dm_end_kind);
    const DMEndOwner current_owner=dm_end_owner_snapshot(deferred_dm_owner.handle,deferred_dm_end_kind);
    const bool owner_matches=dm_end_owner_matches(deferred_dm_owner,current_owner);
    ns_dm_end_call_active=end_kind_supported && owner_matches;
    ns_dm_end_irq_active=end_kind_supported && dm_end_irq_mode()>=0;
    // A mismatch denies only the exceptional IRQ permission. We must still
    // attempt genuine End on the original transaction Handle/saved A5 below;
    // skipping it or disposing its Handle here would abandon DM ownership.
    if(ns_dm_end_irq_active) {
     ++end_irq_sequence;end_irq_started=display_resize_now();end_irq_polls=end_irq_eligible=end_irq_deferred=0;
     end_irq_delivered_dec=end_irq_delivered_ext=0;
     end_irq_pending_dec=end_irq_pending_ext=end_irq_pending_both=0;end_irq_watchdog=false;
     end_ext_polls=end_ext_pending=end_ext_depth2=end_ext_ee=0;
     end_ext_route_checks=end_ext_route_resolved=end_ext_deferred_depth=end_ext_deferred_ee=end_ext_admitted=0;
     end_ext_watchdog=false;
     fprintf(stderr,"[ATI-DM-END-IRQ] enter seq=%llu mode=%d kind=%s saved_a5=%08x outer_a5=%08x saved_seam=%u outer_seam=%u outer_sp=unmeasured state=%08x tick=%u\n",
      (unsigned long long)end_irq_sequence,dm_end_irq_mode(),dm_end_kind_name(deferred_dm_end_kind),
      deferred_dm_caller_a5,current_caller_a5,deferred_dm_begin_seam,from_checkload?1u:0u,display_state,guest_ticks);fflush(stderr);
     fprintf(stderr,"[ATI-DM-END-IRQ] owner seq=%llu match=%u saved_valid=%u current_valid=%u saved_handle=%08x current_handle=%08x saved_record=%08x current_record=%08x saved_refnum=%d current_refnum=%d moved=%u\n",
      (unsigned long long)end_irq_sequence,owner_matches,deferred_dm_owner.valid,current_owner.valid,
      deferred_dm_owner.handle,current_owner.handle,deferred_dm_owner.record,current_owner.record,
      deferred_dm_owner.refnum,current_owner.refnum,
      owner_matches && deferred_dm_owner.record!=current_owner.record);fflush(stderr);
    }
	// The later caller is observed only: End still receives the saved caller A5.
    // M68kRegisters.a[7] is explicitly unused by Execute68k, so this surface has
    // no source-backed outer/returned SP; do not print an invented zero as one.
    uint32 returned_a5=0;
	const int16 end_err = call_dm_one_long(proc_area, 0x0207, display_state, deferred_dm_caller_a5,
                                         ns_dm_end_irq_active?&returned_a5:nullptr);
    if(ns_dm_end_irq_active) {
     fprintf(stderr,"[ATI-DM-END-IRQ] return seq=%llu mode=%d kind=%s error=%d output_a5=%08x output_sp=unmeasured polls=%llu eligible=%llu deferred=%llu dec_delivered=%llu ext_delivered=%llu pending_dec_polls=%llu pending_ext_polls=%llu pending_both_polls=%llu\n",
      (unsigned long long)end_irq_sequence,dm_end_irq_mode(),dm_end_kind_name(deferred_dm_end_kind),end_err,returned_a5,(unsigned long long)end_irq_polls,
      (unsigned long long)end_irq_eligible,(unsigned long long)end_irq_deferred,
      (unsigned long long)end_irq_delivered_dec,(unsigned long long)end_irq_delivered_ext,
      (unsigned long long)end_irq_pending_dec,(unsigned long long)end_irq_pending_ext,
      (unsigned long long)end_irq_pending_both);fflush(stderr);
    }
    if(ns_dm_end_irq_active) dm_end_ext_summary("return");
    // Disposal is another nested call; the End-only experiment must end first.
    ns_dm_end_irq_active=false;
    ns_dm_end_call_active=false;
    deferred_dm_owner=DMEndOwner();
    deferred_dm_end_kind=DM_END_NONE;
    deferred_dm_begin_seam=0;
    deferred_dm_confirmed_sequence=0;
    deferred_dm_install_token=0;
    deferred_dm_short_candidate=false;
	fprintf(stderr, "[RESIZE] stage=end-return osErr=%d\n", (int)end_err);

	M68kRegisters r = {};
	r.a[5] = deferred_dm_caller_a5;
	r.a[0] = proc_area;
	Execute68kTrap(0xa01f, &r); // DisposePtr(), after End has released its Handle
	deferred_dm_proc_area = 0;
	deferred_dm_display_state = 0;
	deferred_dm_set_ticks = 0;
	deferred_dm_caller_a5 = 0;
	deferred_dm_set_err = noErr;
	deferred_dm_finishing = false;
	dynamic_mode_last_switch_ticks = guest_ticks;

	const int16 err = set_err != noErr ? set_err : end_err;
	const auto resize = display_resize_control.snapshot();
	const uint64 finished_us = display_resize_now();
	display_resize_control.finish(err, finished_us);
	if (resize.phase==NS_RESIZE_COMPLETING)
		fprintf(stderr, "[RESIZE-TIMING] ticket=%u queued_us=%llu begin_us=%llu set_us=%llu deferred_us=%llu end_us=%llu error=%d\n",
		 resize.sequence, (unsigned long long)(resize.begin_us-resize.confirmed_us),
		 (unsigned long long)(resize.begin_return_us-resize.begin_us),
		 (unsigned long long)(resize.set_return_us-resize.begin_return_us),
		 (unsigned long long)(resize.end_enter_us-resize.set_return_us),
		 (unsigned long long)(finished_us-resize.end_enter_us), err);
	if (err == noErr && diagnostic_ati_live.load(std::memory_order_acquire))
		// Native ATI owns a separate catalogue; VModes is not its live geometry.
		fprintf(stderr, "[RESIZE] native ATI transaction complete; geometry is owned by live PixMap\n");
	else if (err == noErr)
		fprintf(stderr, "[RESIZE] guest now %dx%d\n",
		        (int)VModes[cur_mode].viXsize, (int)VModes[cur_mode].viYsize);
	else
		fprintf(stderr, "[RESIZE] Display Manager refused the switch: OSErr %d\n",
		        (int)err);
	fflush(stderr);
	return true;
}

/*
 *  Service a pending host resize request. Called from OP_IDLE_TIME, i.e. at
 *  task time with the guest quiescent -- the only context in which calling
 *  Display Manager is legal.
 */
/*
 *  Which guest context performs the switch (#632). The idle seam is inside the
 *  ROM's SynchIdleTime, i.e. inside WaitNextEvent, which is the leading
 *  explanation for Display Manager spinning there. OP_CHECKLOAD fires on
 *  resource load -- also task time, but from an application's own code rather
 *  than from inside the event-loop wait -- so it is a free way to test whether
 *  a different task-time context is acceptable to Display Manager.
 *
 *  NS_DM_SEAM=checkload moves the switch there. Default stays idle.
 */
static bool dynamic_mode_seam_is_checkload(void)
{
	static int on = -1;
	if (on < 0) {
		const char *e = getenv("NS_DM_SEAM");
		on = (e && strcmp(e, "checkload") == 0) ? 1 : 0;
		if (on)
			fprintf(stderr, "[RESIZE] seam=checkload (switch runs from OP_CHECKLOAD, "
			        "not the idle handler)\n");
	}
	return on == 1;
}

static void service_dynamic_mode(bool from_checkload, uint32 caller_a5);

void VideoServiceDynamicMode(uint32 caller_a5)
{
	VideoObserveNativeNqdProbe();
	if (dynamic_mode_seam_is_checkload())
		return;						// the CHECKLOAD entry owns it
	service_dynamic_mode(false, caller_a5);
}

void VideoServiceDynamicModeFromCheckLoad(uint32 caller_a5)
{
	if (!dynamic_mode_seam_is_checkload())
		return;
	service_dynamic_mode(true, caller_a5);
}

/*
 * Enumerate the mode IDs exported by the driver currently bound to MainDevice.
 * This deliberately uses synchronous _Status rather than a PEF address: Device
 * Manager supplies the live driver/object, while NS_M18_ATI_MODE_CENSUS proves
 * that each call entered and returned from the authenticated relocated ATI
 * implementation. In plain terms, the caller asks the real installed driver
 * and the independent observer proves which driver answered.
 *
 * GetNextResolution is predecessor-driven, so no iterator state is persisted.
 * The only guest writes are a temporary system-heap CntrlParam and its 24-byte
 * result record. No mode switch, mapping, register write, or resize is allowed.
 */
static bool service_ati_resolution_chain(void)
{
	const char *chain = getenv("NS_M18_ATI_RESOLUTION_CHAIN");
	if (!chain || strcmp(chain, "1"))
		return false;

	// Once armed this diagnostic owns the seam, including while waiting for ATI
	// takeover. Falling through would let an unrelated resize mutate the state
	// whose read-only mode catalogue we are trying to measure.
	if (ati_resolution_chain_attempted)
		return true;
	const char *census = getenv("NS_M18_ATI_MODE_CENSUS");
	if (!census || strcmp(census, "1")) {
		fprintf(stderr, "[ATI-RESOLUTION-CLIENT] refusing: chain requires "
		        "NS_M18_ATI_MODE_CENSUS=1 positive control\n");
		fflush(stderr);
		ati_resolution_chain_attempted = true;
		return true;
	}
	if (!diagnostic_ati_live.load(std::memory_order_acquire))
		return true;
	ati_resolution_chain_attempted = true;
	ati_resolution_client_summary.attempted = 1;

	const uint32 main_device = ReadMacInt32(LMEM_MAIN_DEVICE);
	auto guest_ram_range = [](uint32 addr, uint32 bytes) {
		return bytes != 0 && addr >= RAMBase &&
		       (uint64)addr + bytes <= (uint64)RAMBase + RAMSize;
	};
	if (!guest_ram_range(main_device, 4)) {
		fprintf(stderr, "[ATI-RESOLUTION-CLIENT] INVALID MainDevice handle=%08x\n",
		        (unsigned)main_device);
		fflush(stderr);
		return true;
	}
	const uint32 gd = ReadMacInt32(main_device);
	if (!guest_ram_range(gd, 2)) {
		fprintf(stderr, "[ATI-RESOLUTION-CLIENT] INVALID GDevice=%08x from handle=%08x\n",
		        (unsigned)gd, (unsigned)main_device);
		fflush(stderr);
		return true;
	}
	// GDevice.gdRefNum is the first signed word. A nonnegative value cannot name
	// an installed Device Manager unit and must never be sent to _Status.
	const int16 refnum = (int16)ReadMacInt16(gd);
	if (refnum >= 0) {
		fprintf(stderr, "[ATI-RESOLUTION-CLIENT] INVALID gdRefNum=%d\n", (int)refnum);
		fflush(stderr);
		return true;
	}
	if (ati_resolution_ndrv_identity_matches != 1 ||
	    ati_resolution_ndrv_refnum != refnum || ati_resolution_ndrv_tvector == 0) {
		fprintf(stderr,
		        "[ATI-RESOLUTION-CLIENT] INVALID exact-Pk identity matches=%u "
		        "identityRefNum=%d mainRefNum=%d tvector=%08x\n",
		        (unsigned)ati_resolution_ndrv_identity_matches,
		        (int)ati_resolution_ndrv_refnum, (int)refnum,
		        (unsigned)ati_resolution_ndrv_tvector);
		fflush(stderr);
		return true;
	}

	enum {
		kResolutionPBSize = 24,
		kTimingInfoSize = 20,
		kVPBlockSize = 42,
		kResolutionChainCap = 64
	};
	const uint32 allocation_size = SIZEOF_IOParam + kResolutionPBSize + kVPBlockSize;
	M68kRegisters r = {};
	r.d[0] = allocation_size;
	Execute68kTrap(0xa71e, &r);             // NewPtrSysClear()
	const uint32 pb = r.a[0];
	if (!guest_ram_range(pb, allocation_size)) {
		fprintf(stderr, "[ATI-RESOLUTION-CLIENT] NewPtrSysClear failed or returned "
		        "unsafe PB=%08x\n", (unsigned)pb);
		fflush(stderr);
		return true;
	}
	const uint32 info = pb + SIZEOF_IOParam;
	const uint32 vp_block = info + kResolutionPBSize;
	uint32 seen[kResolutionChainCap] = {};
	uint32 seen_n = 0;
	uint32 previous = kDisplayModeIDFindFirstResolution;
	bool complete = false;
	bool target_seen = false;
	bool target_refresh_written = false;
	uint32 target_refresh = 0;
	const char *failure = "cap exhausted before NoMore";

	for (uint32 row = 0; row < kResolutionChainCap; row++) {
		Mac_memset(pb, 0, allocation_size);
		Mac_memset(info, 0xa5, kResolutionPBSize);
		WriteMacInt16(pb + ioRefNum, (uint16)refnum);
		WriteMacInt16(pb + csCode, cscGetNextResolution);
		WriteMacInt32(pb + csParam, info);
		WriteMacInt32(info + csPreviousDisplayModeID, previous);

		ati_resolution_probe_snapshot.sequence++;
		ati_resolution_probe_snapshot.active = 1;
		ati_resolution_probe_snapshot.device = main_device;
		ati_resolution_probe_snapshot.refnum = (uint32)(int32)refnum;
		ati_resolution_probe_snapshot.parameter_block = info;
		ati_resolution_probe_snapshot.previous_id = previous;
		ati_resolution_probe_snapshot.ndrv_entries = 0;
		ati_resolution_probe_snapshot.exact_identity_entries = 0;
		// The classic _Status route can return Display Manager's cached catalogue
		// without entering the NDRV. Call the loader-resolved installed TVector
		// through its documented five-argument DoDriverIO ABI instead. Immediate
		// commands return their OSErr directly and do not need IOComplete. The
		// exact loader identity and target/refnum checks above are the entry proof:
		// nested CallMacOS execution is invisible to the outer JIT observer, so
		// requiring that blind hook manufactured a false missing-entry verdict.
		VideoJoinATIResolutionNDRVEntry(
		    ati_resolution_probe_snapshot.sequence,
		    ati_resolution_probe_snapshot.refnum, true);
		const uint32 direct_result = CallMacOS5(uint32,
		    ati_resolution_ndrv_tvector, 0, 0, pb, kStatusCommand,
		    kImmediateIOCommandKind);
		ati_resolution_probe_snapshot.active = 0;
		ati_resolution_client_summary.calls++;

		const int16 trap_result = (int16)(direct_result & 0xffff);
		if (ati_resolution_probe_snapshot.ndrv_entries != 1 ||
		    ati_resolution_probe_snapshot.exact_identity_entries != 1) {
			failure = "missing or ambiguous exact-Pk DoDriverIO entry";
			break;
		}
		ati_resolution_client_summary.joined_calls++;
		if (trap_result != noErr) {
			failure = "driver returned an error";
			break;
		}
		if (ReadMacInt32(info + csPreviousDisplayModeID) != previous) {
			failure = "driver changed predecessor input";
			break;
		}

		const uint32 mode = ReadMacInt32(info + csRIDisplayModeID);
		if (mode == 0xa5a5a5a5u) {
			failure = "driver returned success without writing an ID";
			break;
		}
		const uint16 resolution_flags = ReadMacInt16(info + csResolutionFlags);
		fprintf(stderr,
		        "[ATI-RESOLUTION-CLIENT] tx=%llu row=%u previous=%08x "
		        "publicID=%08x geometry=%ux%u refresh=%08x maxDepth=%u "
		        "flags=%s result=%d\n",
		        (unsigned long long)ati_resolution_probe_snapshot.sequence,
		        (unsigned)(row + 1), (unsigned)previous, (unsigned)mode,
		        (unsigned)ReadMacInt32(info + csHorizontalPixels),
		        (unsigned)ReadMacInt32(info + csVerticalLines),
		        (unsigned)ReadMacInt32(info + csRefreshRate),
		        (unsigned)ReadMacInt16(info + csMaxDepthMode),
		        resolution_flags == 0xa5a5u ? "UNWRITTEN" : "WRITTEN",
		        (int)trap_result);
		fflush(stderr);
		if (mode == kDisplayModeIDNoMoreResolutions) {
			complete = true;
			failure = NULL;
			break;
		}
		if (mode == kDisplayModeIDCurrent || mode == kDisplayModeIDInvalid ||
		    mode == kDisplayModeIDFindFirstResolution || (mode & 0x80000000u)) {
			failure = "driver returned a reserved public ID";
			break;
		}
		bool cycle = false;
		for (uint32 i = 0; i < seen_n; i++)
			if (seen[i] == mode) { cycle = true; break; }
		if (cycle) {
			failure = "public-ID cycle";
			break;
		}
		seen[seen_n++] = mode;
		if (mode == 0x35u) {
			target_seen = true;
			target_refresh = ReadMacInt32(info + csRefreshRate);
			target_refresh_written = target_refresh != 0xa5a5a5a5u;
		}
		previous = mode;
	}

	fprintf(stderr,
	        "[ATI-RESOLUTION-CLIENT] SUMMARY complete=%u modes=%u calls=%llu%s%s\n",
	        complete, (unsigned)seen_n,
	        (unsigned long long)ati_resolution_probe_snapshot.sequence,
	        failure ? " reason=" : "",
	        failure ? failure : "");
	ati_resolution_client_summary.complete = complete;
	ati_resolution_client_summary.modes = seen_n;
	fflush(stderr);

	/*
	 * Query only the final licensed catalogue member and one measured depth.
	 * These Status calls use the same installed Pk target as enumeration; they
	 * cannot change a mode. Sentinel-filled output plus per-field write masks
	 * prevents a successful OSErr from turning an untouched field into a
	 * plausible hardware claim.
	 */
	if (complete && target_seen) {
		auto direct_status = [&](uint16 code, uint32 parameter_block,
		                         bool &joined) -> int16 {
			WriteMacInt16(pb + ioRefNum, (uint16)refnum);
			WriteMacInt16(pb + csCode, code);
			WriteMacInt32(pb + csParam, parameter_block);
			ati_resolution_probe_snapshot.sequence++;
			ati_resolution_probe_snapshot.active = 1;
			ati_resolution_probe_snapshot.device = main_device;
			ati_resolution_probe_snapshot.refnum = (uint32)(int32)refnum;
			ati_resolution_probe_snapshot.parameter_block = parameter_block;
			ati_resolution_probe_snapshot.previous_id = 0x35u;
			ati_resolution_probe_snapshot.ndrv_entries = 0;
			ati_resolution_probe_snapshot.exact_identity_entries = 0;
			VideoJoinATIResolutionNDRVEntry(
			    ati_resolution_probe_snapshot.sequence,
			    ati_resolution_probe_snapshot.refnum, true);
			const uint32 result = CallMacOS5(uint32,
			    ati_resolution_ndrv_tvector, 0, 0, pb, kStatusCommand,
			    kImmediateIOCommandKind);
			ati_resolution_probe_snapshot.active = 0;
			joined = ati_resolution_probe_snapshot.ndrv_entries == 1 &&
			         ati_resolution_probe_snapshot.exact_identity_entries == 1;
			return (int16)(result & 0xffff);
		};

		Mac_memset(pb, 0, allocation_size);
		Mac_memset(info, 0xa5, kResolutionPBSize + kVPBlockSize);
		WriteMacInt32(info + csDisplayModeID, 0x35u);
		WriteMacInt16(info + csDepthMode, 130u);
		WriteMacInt32(info + csVPBlockPtr, vp_block);
		bool video_joined = false;
		const int16 video_err = direct_status(cscGetVideoParameters, info,
		                                              video_joined);
		uint32 video_mask = 0;
		if (ReadMacInt32(info + csPageCount) != 0xa5a5a5a5u) video_mask |= 1u << 0;
		if (ReadMacInt16(info + csDeviceType) != 0xa5a5u) video_mask |= 1u << 1;
		if (ReadMacInt16(vp_block + vpRowBytes) != 0xa5a5u) video_mask |= 1u << 2;
		bool bounds_written = true;
		for (uint32 i = 0; i < 4; i++)
			bounds_written &= ReadMacInt16(vp_block + vpBounds + i * 2) != 0xa5a5u;
		if (bounds_written) video_mask |= 1u << 3;
		char page_count[24], row_bytes[24], bounds[64];
		if (video_mask & (1u << 0))
			snprintf(page_count, sizeof(page_count), "%u",
			         (unsigned)ReadMacInt32(info + csPageCount));
		else strcpy(page_count, "UNKNOWN");
		if (video_mask & (1u << 2))
			snprintf(row_bytes, sizeof(row_bytes), "%u",
			         (unsigned)ReadMacInt16(vp_block + vpRowBytes));
		else strcpy(row_bytes, "UNKNOWN");
		if (video_mask & (1u << 3))
			snprintf(bounds, sizeof(bounds), "%d,%d,%d,%d",
			         (int)(int16)ReadMacInt16(vp_block + vpBounds),
			         (int)(int16)ReadMacInt16(vp_block + vpBounds + 2),
			         (int)(int16)ReadMacInt16(vp_block + vpBounds + 4),
			         (int)(int16)ReadMacInt16(vp_block + vpBounds + 6));
		else strcpy(bounds, "UNKNOWN");
		fprintf(stderr,
		        "[ATI-MODE-DETAIL] GetVideoParameters publicID=00000035 depth=130 "
		        "osErr=%d joined=%u writtenMask=%02x pageCount=%s rowBytes=%s "
		        "bounds=%s\n",
		        (int)video_err, video_joined, (unsigned)video_mask,
		        page_count, row_bytes, bounds);

		Mac_memset(pb, 0, allocation_size);
		Mac_memset(info, 0xa5, kTimingInfoSize);
		WriteMacInt32(info + csTimingMode, 0x35u);
		bool timing_joined = false;
		const int16 timing_err = direct_status(cscGetModeTiming, info,
		                                               timing_joined);
		uint32 timing_mask = 0;
		if (ReadMacInt32(info + csTimingFormat) != 0xa5a5a5a5u) timing_mask |= 1u << 0;
		if (ReadMacInt32(info + csTimingData) != 0xa5a5a5a5u) timing_mask |= 1u << 1;
		if (ReadMacInt32(info + csTimingFlags) != 0xa5a5a5a5u) timing_mask |= 1u << 2;
		char timing_format[24], timing_data[24], timing_flags[24], refresh[24];
		auto format_hex = [](char *dst, size_t size, uint32 value, bool written) {
			if (written) snprintf(dst, size, "%08x", (unsigned)value);
			else strcpy(dst, "UNKNOWN");
		};
		format_hex(timing_format, sizeof(timing_format),
		           ReadMacInt32(info + csTimingFormat), timing_mask & (1u << 0));
		format_hex(timing_data, sizeof(timing_data),
		           ReadMacInt32(info + csTimingData), timing_mask & (1u << 1));
		format_hex(timing_flags, sizeof(timing_flags),
		           ReadMacInt32(info + csTimingFlags), timing_mask & (1u << 2));
		format_hex(refresh, sizeof(refresh), target_refresh, target_refresh_written);
		fprintf(stderr,
		        "[ATI-MODE-DETAIL] GetModeTiming publicID=00000035 depth=130 "
		        "osErr=%d joined=%u writtenMask=%02x timingFormat=%s "
		        "timingData=%s timingFlags=%s catalogRefresh=%s\n",
		        (int)timing_err, timing_joined, (unsigned)timing_mask,
		        timing_format, timing_data, timing_flags, refresh);
		fprintf(stderr,
		        "[ATI-MODE-DETAIL] SUMMARY publicID=00000035 depth=130 queries=2 "
		        "joined=%u noSwitch=1\n",
		        (unsigned)video_joined + (unsigned)timing_joined);
		fflush(stderr);
	}
	r.a[0] = pb;
	Execute68kTrap(0xa01f, &r);              // DisposePtr()
	return true;
}

/* Read Display Manager's public catalogue through the installed MainDevice.
 * This is intentionally distinct from the Pk-only direct-NDRV census: _Status
 * may answer from DM's cache, which is precisely the namespace a public DM
 * client must use. It proves neither a private NDRV entry nor switchability.
 * Guest writes are confined to owned temporary parameter/result storage.
 */
// Each resize queries the currently installed driver afresh. The catalogue may
// change after a depth switch or a guest Monitors action; retaining VModes or a
// previous GDevice/refnum would cross ownership boundaries.
class NativeDisplayStatus {
 uint32 pb_ = 0, caller_a5_, device_record_ = 0;
 unsigned status_calls_ = 0;
 bool ram(uint32 p, uint32 n) const {
  return p && n && p >= RAMBase && (uint64)p+n <= (uint64)RAMBase+RAMSize;
 }
 bool owns_device() const {
  return pb_ && ReadMacInt32(LMEM_MAIN_DEVICE)==device &&
   ReadMacInt32(device)==device_record_ &&
   (int16)ReadMacInt16(device_record_)==refnum;
 }
public:
 uint32 device = 0, id = 0;
 int16 refnum = 0;
 uint16 depth = 0;
 explicit NativeDisplayStatus(uint32 a5) : caller_a5_(a5) {
  device = ReadMacInt32(LMEM_MAIN_DEVICE);
  if (!ram(device,4)) return;
  const uint32 gd = ReadMacInt32(device);
  if (!ram(gd,2)) return;
  device_record_ = gd;
  refnum = (int16)ReadMacInt16(gd);
  if (refnum >= 0) return;
  M68kRegisters r = {}; r.a[5]=a5; r.d[0]=SIZEOF_IOParam+24+42;
  Execute68kTrap(0xa71e,&r);
  if ((int16)r.d[0] == noErr && ram(r.a[0],SIZEOF_IOParam+24+42)) pb_=r.a[0];
 }
 ~NativeDisplayStatus() {
  if (pb_) { M68kRegisters r={};r.a[5]=caller_a5_;r.a[0]=pb_;Execute68kTrap(0xa01f,&r); }
 }
 NativeDisplayStatus(const NativeDisplayStatus &) = delete;
 NativeDisplayStatus &operator=(const NativeDisplayStatus &) = delete;
 uint32 info() const { return pb_+SIZEOF_IOParam; }
 bool valid() const { return pb_ != 0; }
 uint32 owner_record() const { return device_record_; }
 unsigned status_calls() const { return status_calls_; }
 int16 status(uint16 code) {
  ++status_calls_;
  Mac_memset(pb_,0,SIZEOF_IOParam);
  WriteMacInt16(pb_+ioRefNum,(uint16)refnum);
  WriteMacInt16(pb_+csCode,code);WriteMacInt32(pb_+csParam,info());
  M68kRegisters r={};r.a[5]=caller_a5_;r.a[0]=pb_;Execute68kTrap(0xa005,&r);
  return (int16)r.d[0];
 }
 bool current() {
  // A stable Handle alone does not prove its movable record or installed driver survived
  // a nested guest call. Refuse rather than query or switch through an obsolete owner.
  if (!owns_device()) return false;
  Mac_memset(info(),0xa5,24);
  // Status can nest guest work itself. Check its return against the same owner,
  // otherwise the last validation could approve a display replaced during it.
  if (status(cscGetCurMode)!=noErr || !owns_device()) return false;
  id=ReadMacInt32(info()+csData);depth=ReadMacInt16(info()+csMode);
  return id && !(id&0x80000000u) && depth>=128 && depth<=130;
 }
 void parameters(NSNativeDisplayMode &m) {
  const uint32 p=info();
   Mac_memset(p,0xa5,24);WriteMacInt32(p+csTimingMode,m.id);
   m.timing_error=status(cscGetModeTiming);
   m.timing_format=ReadMacInt32(p+csTimingFormat);m.timing=ReadMacInt32(p+csTimingData);
   m.flags=ReadMacInt32(p+csTimingFlags);
   const uint32 vp=p+24;Mac_memset(p,0xa5,24+42);
   WriteMacInt32(p+csDisplayModeID,m.id);WriteMacInt16(p+csDepthMode,m.depth);
   WriteMacInt32(p+csVPBlockPtr,vp);m.video_error=status(cscGetVideoParameters);
   m.row_bytes=ReadMacInt16(vp+vpRowBytes);m.top=(int16)ReadMacInt16(vp+vpBounds);
   m.left=(int16)ReadMacInt16(vp+vpBounds+2);m.bottom=(int16)ReadMacInt16(vp+vpBounds+4);
   m.right=(int16)ReadMacInt16(vp+vpBounds+6);m.pixel_size=ReadMacInt16(vp+vpPixelSize);
   m.pixel_type=ReadMacInt16(vp+vpPixelType);m.components=ReadMacInt16(vp+vpCmpCount);
   m.component_bits=ReadMacInt16(vp+vpCmpSize);
 }
 // Revalidate only an already-approved row. This prefix is NOT a complete
 // catalogue and cannot select a new best fit or license a fallback mode.
 bool approved_mode(uint32 wanted, uint16 wanted_depth, NSNativeDisplayMode &m) {
  if(!current()) return false;
  uint32 previous=kDisplayModeIDFindFirstResolution, seen[128]; unsigned count=0;
  for(unsigned i=0;i<128;++i) {
   const uint32 p=info(); Mac_memset(p,0xa5,24);
   WriteMacInt32(p+csPreviousDisplayModeID,previous);
   const int16 err=status(cscGetNextResolution);
   const uint32 next=ReadMacInt32(p+csRIDisplayModeID);
   if(err || ReadMacInt32(p+csPreviousDisplayModeID)!=previous ||
      next==kDisplayModeIDNoMoreResolutions || !next || (next&0x80000000u)) return false;
   for(unsigned j=0;j<count;++j) if(seen[j]==next) return false;
   seen[count++]=next;
   if(next==wanted) {
    if(wanted_depth>ReadMacInt16(p+csMaxDepthMode)) return false;
    m={}; m.id=next; m.depth=wanted_depth;
    m.width=ReadMacInt32(p+csHorizontalPixels); m.height=ReadMacInt32(p+csVerticalLines);
    m.refresh=ReadMacInt32(p+csRefreshRate);
    parameters(m);
    return NSNativeDisplayModeUsable(m) && current();
   }
   previous=next;
  }
  return false;
 }
 bool catalogue(NSNativeDisplayMode *out, unsigned &count, bool trace, bool with_parameters=true) {
  count=0;
  if (!current()) return false;
  uint32 previous=kDisplayModeIDFindFirstResolution;
  for (unsigned i=0;i<128;++i) {
   const uint32 p=info();Mac_memset(p,0xa5,24);
   WriteMacInt32(p+csPreviousDisplayModeID,previous);
   const int16 err=status(cscGetNextResolution);
   const uint32 next=ReadMacInt32(p+csRIDisplayModeID);
   if (err || ReadMacInt32(p+csPreviousDisplayModeID)!=previous) return false;
   if (next==kDisplayModeIDNoMoreResolutions) return true;
   if (!next || (next&0x80000000u)) return false;
   for (unsigned j=0;j<count;++j) if (out[j].id==next) return false;
   NSNativeDisplayMode m={};m.id=next;
   m.width=ReadMacInt32(p+csHorizontalPixels);m.height=ReadMacInt32(p+csVerticalLines);
   m.refresh=ReadMacInt32(p+csRefreshRate);
   const uint16 max_depth=ReadMacInt16(p+csMaxDepthMode);
   m.depth=depth<max_depth?depth:max_depth;
   // Metadata-only callers still require every predecessor, unique ID and the
   // terminal sentinel. They may not select from an early enumeration prefix.
   if(with_parameters) parameters(m);
   out[count++]=m;previous=next;
   if (trace) fprintf(stderr,"[ATI-PUBLIC-MODES] id=%08x geometry=%ux%u depth=%u refresh=%08x timingErr=%d flags=%08x videoErr=%d rowBytes=%u usable=%u\n",
    next,m.width,m.height,m.depth,m.refresh,m.timing_error,m.flags,m.video_error,m.row_bytes,NSNativeDisplayModeUsable(m));
  }
  return false; // No terminal sentinel: never license a truncated catalogue.
 }
};

static void service_ati_public_catalogue(uint32 caller_a5)
{
 const char *e=getenv("NS_ATI_PUBLIC_MODE_CATALOGUE");
 if (!e || strcmp(e,"1") || ati_public_catalogue_attempted || !diagnostic_ati_live.load(std::memory_order_acquire) || !EmulOpGuestDesktopReady()) return;
 ati_public_catalogue_attempted=true;NativeDisplayStatus status(caller_a5);
 NSNativeDisplayMode modes[128];unsigned count=0;
 const bool complete=status.catalogue(modes,count,true);
 fprintf(stderr,"[ATI-PUBLIC-MODES] complete=%u modes=%u noSwitch=1 current=%08x depth=%u refnum=%d\n",complete,count,status.id,status.depth,status.refnum);
 fflush(stderr);
}

static void service_native_ati_resize(uint32 caller_a5, bool from_checkload)
{
 static bool busy=false;
 if (busy || !EmulOpGuestDesktopReady()) return;
 uint32_t wh=dynamic_mode_request.load(std::memory_order_relaxed);
 if (!wh) return;
 const uint32 ticks=ReadMacInt32(0x16a);
 if (dynamic_mode_last_switch_ticks && ticks-dynamic_mode_last_switch_ticks<kDynamicModeCooldownTicks) return;
 busy=true;
 struct Reset { bool &b; ~Reset(){b=false;} } reset{busy};
 NativeDisplayStatus status(caller_a5);
 NSNativeDisplayMode modes[128];unsigned count=0;
 if (!status.catalogue(modes,count,false)) {
  dynamic_mode_request.compare_exchange_strong(wh,0,std::memory_order_relaxed);
  fprintf(stderr,"[ATI-RESIZE] refused incomplete live driver catalogue\n");return;
 }
 const int w=int(wh>>16),h=int(wh&0xffff);
 const int pick=NSNativeDisplayPick(modes,count,w,h,status.id);
 if (!dynamic_mode_request.compare_exchange_strong(wh,0,std::memory_order_relaxed)) return;
 if (pick<0) { fprintf(stderr,"[ATI-RESIZE] no usable live driver timing/depth\n");return; }
 const NSNativeDisplayMode target=modes[pick];
 if (target.id==status.id) return;
 // Match geometry as well as ID: otherwise a near-edge resize can change
 // only refresh rate, feeding an unnecessary change back into the host window.
 for(unsigned i=0;i<count;++i) if(modes[i].id==status.id &&
  ((modes[i].width==target.width && modes[i].height==target.height) ||
   (abs(w-int(modes[i].width))<kDynamicModeHysteresis && abs(h-int(modes[i].height))<kDynamicModeHysteresis))) return;
 const uint32 device=status.device, current_id=status.id;
 const uint16 current_depth=status.depth;
 if (!status.current() || status.device!=device || status.id!=current_id ||
     status.depth!=current_depth) return;
 fprintf(stderr,"[ATI-RESIZE] window=%dx%d -> %ux%u id=%08x depth=%u refnum=%d from=%08x catalogue=%u\n",
  w,h,target.width,target.height,target.id,target.depth,status.refnum,status.id,count);fflush(stderr);
 native_dm_resize_call_active=true;
 validated_dm_set_kind=DM_END_PS;
 const int16 err=call_dm_set_display_mode(target.id,target.depth,from_checkload,true,dm_caller_a5(caller_a5));
 validated_dm_set_kind=DM_END_NONE;
 native_dm_resize_call_active=false;
 if (err!=kDMEndDeferred) {
  dynamic_mode_last_switch_ticks=ReadMacInt32(0x16a);
  fprintf(stderr,"[ATI-RESIZE] transaction refused error=%d\n",err);
 }
}

// Preview through the same live namespaces as an ordinary resize. This does not
// call Begin/Set/End: the host must confirm this ticket before any mode changes.
static NSResizePhase plan_console_resize(const NSDisplayResizeState &request,
                                        uint32 caller_a5, NSDisplayResizeState &out)
{
 out = request;
 out.choice_count=0;
 auto add_choice=[&](int w,int h,uint32 mode,uint32 depth,uint32 bits,uint32 row_bytes=0,uint32 pixel_size=0) {
  for(unsigned i=0;i<out.choice_count;++i) if(out.choices[i].width==w && out.choices[i].height==h) return true;
  if(out.choice_count>=NS_RESIZE_MAX_CHOICES) return false;
  out.choices[out.choice_count++]={w,h,mode,depth,bits,row_bytes,pixel_size?pixel_size:bits};return true;
 };
 if (!VideoDynamicModeEnabled()) { out.error=-1; return NS_RESIZE_REFUSED; }
 // A native card may be installed before SDL publishes its first validated
 // scanout. Never preview generated Default IDs during that ownership gap.
 if (MachineAtiDisplayProbeEnabled() &&
     (!native_ati_resize_supported() || !diagnostic_ati_live.load(std::memory_order_acquire))) {
  out.error=-2; return NS_RESIZE_REFUSED;
 }
 out.native = diagnostic_ati_live.load(std::memory_order_acquire);
 if (out.native) {
  NativeDisplayStatus status(caller_a5);
  auto refuse=[&](int error) { out.error=error; out.driver_status_calls=status.status_calls(); return NS_RESIZE_REFUSED; };
  if(!status.current()) return refuse(-2);
  const uint32 current_id=status.id; const uint16 current_depth=status.depth;
  NSNativeDisplayMode current={};current.id=current_id;current.depth=current_depth;
  status.parameters(current);
  if(current.video_error || current.top || current.left || current.right<320 || current.bottom<240 ||
     current.right>2048 || current.bottom>2048 || !status.current() ||
     status.id!=current_id || status.depth!=current_depth) return refuse(-2);
  out.device=status.device;out.device_record=status.owner_record();out.refnum=status.refnum;
  out.current_mode=current_id;out.current_depth=current_depth;
  out.current_width=current.right;out.current_height=current.bottom;
  out.current_bits=current.pixel_size;
  out.current_pixel_size=current.pixel_size;
  out.current_row_bytes=current.row_bytes & 0x3fffu;
  // An exact fitted-window echo requests no change. Fresh current VP bounds and
  // owner checks suffice to keep that mode; they do NOT license a different mode
  // or establish any other catalogue member. Keeping the ticket path also
  // cancels older unapproved dialogs when a user drags back to the current size.
  if(!request.explicit_choices && request.width==out.current_width && request.height==out.current_height) {
   out.mode=current_id;out.depth=current_depth;
   out.target_width=out.current_width;out.target_height=out.current_height;
   out.target_bits=out.current_bits;
   out.target_pixel_size=out.current_pixel_size;
   out.target_row_bytes=out.current_row_bytes;
   out.stride=out.current_row_bytes;out.row_bytes=out.current_row_bytes;
   out.pixel_size=out.current_pixel_size;
   out.driver_status_calls=status.status_calls();
   return NS_RESIZE_UNCHANGED;
  }
  NSNativeDisplayMode modes[128];unsigned count=0;
  if(!status.catalogue(modes,count,false,false)) return refuse(-2);
  bool current_advertised=false;
  for(unsigned i=0;i<count;++i) if(modes[i].id==current_id &&
    modes[i].width==unsigned(out.current_width) && modes[i].height==unsigned(out.current_height)) current_advertised=true;
  if(!current_advertised) return refuse(-2);
  const int pick=NSNativeDisplayPickLazy(modes,count,request.width,request.height,current_id,
    [&](NSNativeDisplayMode &m) { status.parameters(m); });
  if(!status.current() || status.id!=current_id || status.depth!=current_depth) return refuse(-2);
  out.driver_status_calls=status.status_calls();
  if(pick<0) return refuse(-3);
  out.mode=modes[pick].id;out.depth=modes[pick].depth;
  out.target_width=modes[pick].width;out.target_height=modes[pick].height;
  out.target_bits=modes[pick].pixel_size;
  out.target_pixel_size=modes[pick].pixel_size;
  out.target_row_bytes=modes[pick].row_bytes & 0x3fffu;
  out.stride=out.target_row_bytes;out.row_bytes=out.target_row_bytes;
  out.pixel_size=out.target_pixel_size;
  if(request.explicit_choices) {
   // Browsing is explicit: validate one best timing per distinct geometry.
   // No result is cached across requests or presented from metadata alone.
   for(unsigned i=0;i<count;++i) {
    bool seen=false;for(unsigned j=0;j<i;++j) if(modes[j].width==modes[i].width && modes[j].height==modes[i].height) seen=true;
    if(seen) continue;
    NSNativeDisplayMode group[128];unsigned n=0;
    for(unsigned j=0;j<count;++j) if(modes[j].width==modes[i].width && modes[j].height==modes[i].height) group[n++]=modes[j];
    const int selected=NSNativeDisplayPickLazy(group,n,modes[i].width,modes[i].height,current_id,
      [&](NSNativeDisplayMode &m) { status.parameters(m); });
    if(selected>=0) {
     const auto &m=group[selected];
     if(!add_choice(m.width,m.height,m.id,m.depth,m.pixel_size,m.row_bytes&0x3fffu,m.pixel_size)) return refuse(-6);
    }
   }
   if(!status.current() || status.id!=current_id || status.depth!=current_depth) return refuse(-2);
   out.driver_status_calls=status.status_calls();
  }
 } else {
  if (VModes[0].viType==DIS_INVALID) { out.error=-2; return NS_RESIZE_REFUSED; }
  NSDisplayModeEntry entries[NS_DISPLAY_MAX_MODES]; int count=0;
  for(VideoInfo *p=VModes;p->viType!=DIS_INVALID && count<NS_DISPLAY_MAX_MODES;++p) {
   const int bpp=p->viAppleMode>=128 && p->viAppleMode<=133 ? int(1u<<(p->viAppleMode-128)) : 0;
   if(!NSDisplayModePairValid(int(p->viXsize),int(p->viYsize),bpp)) continue;
   bool seen=false;
   for(int i=0;i<count;++i) if(entries[i].apple_id==(int)p->viAppleID) seen=true;
   if(!seen) entries[count++]={(int)p->viXsize,(int)p->viYsize,(int)p->viAppleID};
  }
  const int pick=NSDisplayNearestMode(entries,count,request.width,request.height);
  if(pick<0) { out.error=-3; return NS_RESIZE_REFUSED; }
  out.device=ReadMacInt32(LMEM_MAIN_DEVICE);
  out.current_mode=VModes[cur_mode].viAppleID; out.current_depth=VModes[cur_mode].viAppleMode;
  out.current_width=VModes[cur_mode].viXsize; out.current_height=VModes[cur_mode].viYsize;
  out.mode=entries[pick].apple_id; out.depth=out.current_depth;
  if(out.depth>max_depth(out.mode)) out.depth=max_depth(out.mode);
  out.target_width=entries[pick].width; out.target_height=entries[pick].height;
  out.current_bits=out.current_depth>=128 && out.current_depth<=133 ? (1u<<(out.current_depth-128)) : 0;
  out.target_bits=out.depth>=128 && out.depth<=133 ? (1u<<(out.depth-128)) : 0;
  out.current_pixel_size=out.current_bits;
  out.target_pixel_size=out.target_bits;
  out.current_row_bytes=NSDisplayBytesPerRowForBits(out.current_width,int(out.current_bits));
  out.target_row_bytes=NSDisplayBytesPerRowForBits(out.target_width,int(out.target_bits));
  out.stride=out.target_row_bytes; out.row_bytes=out.target_row_bytes;
  out.pixel_size=out.target_pixel_size;
  if(request.explicit_choices) for(int i=0;i<count;++i) {
   uint32 depth=out.current_depth;if(depth>max_depth(entries[i].apple_id)) depth=max_depth(entries[i].apple_id);
   const uint32 bits=depth>=128 && depth<=133 ? (1u<<(depth-128)) : 0;
   const uint32 rb=NSDisplayBytesPerRowForBits(entries[i].width,int(bits));
   if(depth<128 || depth>133 || !add_choice(entries[i].width,entries[i].height,entries[i].apple_id,depth,bits,rb,bits)) {
    out.error=-6;return NS_RESIZE_REFUSED;
   }
  }
 }
 if(!add_choice(out.target_width,out.target_height,out.mode,out.depth,out.target_bits,out.target_row_bytes,out.target_pixel_size)) { out.error=-6;return NS_RESIZE_REFUSED; }
 if(request.explicit_choices) {
  for(unsigned i=0;i<out.choice_count;++i) if(out.choices[i].width==out.current_width && out.choices[i].height==out.current_height)
   out.choices[i]={out.current_width,out.current_height,out.current_mode,out.current_depth,out.current_bits,out.current_row_bytes,out.current_pixel_size};
  return NS_RESIZE_READY;
 }
 if(out.mode==out.current_mode ||
    (out.target_width==out.current_width && out.target_height==out.current_height) ||
    (abs(request.width-out.current_width)<kDynamicModeHysteresis &&
     abs(request.height-out.current_height)<kDynamicModeHysteresis)) return NS_RESIZE_UNCHANGED;
 return NS_RESIZE_READY;
}

static NSResizePhase revalidate_console_resize(const NSDisplayResizeState &request,
                                              uint32 caller_a5, NSDisplayResizeState &out)
{
 if(!request.native) {
  out=request;
  if(!VideoDynamicModeEnabled() || diagnostic_ati_live.load(std::memory_order_acquire) || MachineAtiDisplayProbeEnabled() ||
     VModes[0].viType==DIS_INVALID) { out.error=-4;return NS_RESIZE_REFUSED; }
  out.device=ReadMacInt32(LMEM_MAIN_DEVICE);
  out.current_mode=VModes[cur_mode].viAppleID;out.current_depth=VModes[cur_mode].viAppleMode;
  out.current_width=VModes[cur_mode].viXsize;out.current_height=VModes[cur_mode].viYsize;
  out.current_row_bytes=VModes[cur_mode].viRowBytes;
  for(VideoInfo *p=VModes;p->viType!=DIS_INVALID;++p)
   if(vmode_entry_valid(*p) &&
      p->viAppleID==request.mode && p->viAppleMode==request.depth &&
      p->viXsize==request.target_width && p->viYsize==request.target_height) {
    out.target_row_bytes=p->viRowBytes;
    out.stride=p->viRowBytes;out.row_bytes=p->viRowBytes;
    return NS_RESIZE_READY;
   }
  out.error=-4;return NS_RESIZE_REFUSED;
 }
 out=request; out.driver_status_calls=0;
 if(!VideoDynamicModeEnabled() || !native_ati_resize_supported() ||
    !diagnostic_ati_live.load(std::memory_order_acquire)) {
  out.error=-4; return NS_RESIZE_REFUSED;
 }
 NativeDisplayStatus status(caller_a5);
 NSNativeDisplayMode selected={}, current={};
 bool valid=status.approved_mode(request.mode,request.depth,selected);
 if(valid) {
  current.id=status.id; current.depth=status.depth; status.parameters(current);
  valid=current.video_error==noErr && !current.top && !current.left && status.current();
 }
 out.driver_status_calls=status.status_calls();
 if(!valid) { out.error=-4; return NS_RESIZE_REFUSED; }
 out.device=status.device; out.device_record=status.owner_record(); out.refnum=status.refnum;
 out.current_mode=status.id; out.current_depth=status.depth;
 out.current_width=current.right; out.current_height=current.bottom;
 out.current_bits=current.pixel_size; out.current_pixel_size=current.pixel_size;
 out.current_row_bytes=current.row_bytes & 0x3fffu;
 out.mode=selected.id; out.depth=selected.depth;
 out.target_width=selected.width; out.target_height=selected.height;
 out.target_bits=selected.pixel_size; out.target_pixel_size=selected.pixel_size;
 out.target_row_bytes=selected.row_bytes & 0x3fffu;
 out.stride=out.target_row_bytes; out.row_bytes=out.target_row_bytes;
 out.pixel_size=out.target_pixel_size;
 return NS_RESIZE_READY;
}

static bool service_confirmed_console_resize(uint32 caller_a5, bool from_checkload)
{
 static bool busy=false;
 if(busy) return true;
 const auto request=display_resize_control.snapshot();
 if(request.phase!=NS_RESIZE_PLANNING && request.phase!=NS_RESIZE_QUEUED) return false;
 if(!EmulOpGuestDesktopReady()) return true;
 if(request.phase==NS_RESIZE_QUEUED && dynamic_mode_last_switch_ticks &&
    ReadMacInt32(0x16a)-dynamic_mode_last_switch_ticks<kDynamicModeCooldownTicks) return true;
 busy=true;
 struct Reset { bool &flag; ~Reset(){flag=false;} } reset{busy};
 NSDisplayResizeState target;
 const uint64 query_started=display_resize_now();
 const NSResizePhase result=request.phase==NS_RESIZE_PLANNING
  ? plan_console_resize(request,caller_a5,target) : revalidate_console_resize(request,caller_a5,target);
 fprintf(stderr,"[RESIZE-PLAN] ticket=%u phase=%s elapsed_us=%llu native=%u status_calls=%u result=%d error=%d\n",
  request.sequence,request.phase==NS_RESIZE_PLANNING?"preview":"revalidate",
  (unsigned long long)(display_resize_now()-query_started),target.native,target.driver_status_calls,(int)result,target.error);
 if(request.phase==NS_RESIZE_PLANNING) {
  display_resize_control.planned(request.sequence,target,result);
  return true;
 }
 // The guest can change modes or replace its GDevice while a dialog is open.
 // Refuse a stale confirmation instead of silently substituting another mode.
 const bool same=result==NS_RESIZE_READY && target.native==request.native &&
  target.device==request.device && target.device_record==request.device_record &&
  target.refnum==request.refnum && target.current_mode==request.current_mode &&
  target.current_depth==request.current_depth && target.current_width==request.current_width &&
  target.current_height==request.current_height && target.mode==request.mode &&
  target.depth==request.depth && target.target_width==request.target_width &&
  target.target_height==request.target_height;
 if(!same) { display_resize_control.refuse(request.sequence,-4,display_resize_now()); return true; }
 if(!display_resize_control.begin(request.sequence,display_resize_now())) return true;
 fprintf(stderr,target.native
  ? "[ATI-RESIZE] window=%dx%d -> %dx%d id=%08x depth=%u refnum=%d from=%08x confirmed=%u\n"
  : "[RESIZE-CONFIRMED] window=%dx%d -> %dx%d id=%08x depth=%u refnum=%d from=%08x confirmed=%u\n",
  request.width,request.height,target.target_width,target.target_height,target.mode,
  target.depth,target.refnum,target.current_mode,request.sequence);
 native_dm_resize_call_active=target.native;
 // This point follows fresh revalidation, exact proposal comparison and ticket
 // claim. Confirmed Console resizes and direct VModes Default Display resizes
 // (#2829) carry explicit validated_dm_set_kind provenance; diagnostic calls do not.
 validated_dm_set_kind=target.native?DM_END_PS:DM_END_DEFAULT;
 // StartVM's authored vmOffErr epilogue writes -630 to the high word of
 // VMGlobals ($B78); other negative errors are not this outcome. See I1897
 // and I1151-STARTVM-EPILOGUE-ADJUDICATION. This read does not certify queues.
 const uint16 vm_highword=ReadMacInt16(0x0b78);
 const uint64 raw_install_token=NsVMHybridInstallToken();
 const uint64 install_token=vm_highword==0xfd8a?raw_install_token:0;
 fprintf(stderr,"[RESIZE-GUARD] ticket=%u vm_highword=%04x raw_install_token=%llu retained_token=%llu\n",
  request.sequence,vm_highword,(unsigned long long)raw_install_token,(unsigned long long)install_token);
 const int16 err=call_dm_set_display_mode(target.mode,target.depth,from_checkload,true,dm_caller_a5(caller_a5),
  request.sequence,install_token);
 validated_dm_set_kind=DM_END_NONE;
 native_dm_resize_call_active=false;
 if(err!=kDMEndDeferred) {
  dynamic_mode_last_switch_ticks=ReadMacInt32(0x16a);
  display_resize_control.finish(err,display_resize_now());
 }
 return true;
}

static void service_dynamic_mode(bool from_checkload, uint32 caller_a5)
{
	// A live Begin/Set transaction owns Display Manager until its deferred End.
	// Finish or continue waiting before considering ATI diagnostics or a newer
	// viewport; overlapping transactions would invalidate the preserved Handle.
	if (finish_deferred_dm_transaction(caller_a5,from_checkload))
		return;
	if (service_confirmed_console_resize(caller_a5,from_checkload))
		return;
	service_ati_public_catalogue(caller_a5);
	if (service_ati_resolution_chain())
		return;
	/* The diagnostic arm is deliberately not a resize request. It survives SDL
	 * publishing its own settled size, waits for a validated BAR-backed ATI
	 * PixMap, and then CAS-consumes exactly once at guest task time. Keep this
	 * before every ordinary resize/current-mode guard: those guards caused the
	 * earlier host probe to report only "queued" without reaching Display
	 * Manager. Merely configuring the diagnostic suppresses general resize. */
	if (getenv("NS_DM_DIAGNOSTIC_ID")) {
		if (!diagnostic_ati_live.load(std::memory_order_acquire))
			return;
		uint32_t expected = DM_DIAGNOSTIC_ARMED;
		if (!diagnostic_dm_state.compare_exchange_strong(
		        expected, DM_DIAGNOSTIC_CONSUMED,
		        std::memory_order_acq_rel, std::memory_order_acquire))
			return;
		const uint32_t target_id = diagnostic_dm_id.load(std::memory_order_relaxed);
		const uint32_t depth_mode = diagnostic_dm_depth.load(std::memory_order_relaxed);
		fprintf(stderr,
		        "[RESIZE] DIAGNOSTIC ONLY: servicing one host DM transaction "
		        "id=0x%02x depth=0x%02x after live ATI takeover; "
		        "this is not an ATI mode mapping\n",
		        (unsigned)target_id, (unsigned)depth_mode);
		fflush(stderr);
		// ATI also queues completion work after Set. Immediate End intermittently
		// waits with interrupts held by the nested-call fence (#2825). Use the
		// ordinary transaction's scheduler-driven deferred End, not a forged
		// completion or a wider interrupt exception around unrelated Toolbox work.
		const int16 err = call_dm_set_display_mode(target_id, depth_mode,
		                                               from_checkload, true, dm_caller_a5(caller_a5));
		fprintf(stderr, "[RESIZE] diagnostic DM one-shot returned %d\n", (int)err);
		fflush(stderr);
		return;
	}
	// Recheck after the diagnostic-only paths: a request can race native ATI
	// takeover after its publisher checked admission. Drop it instead of
	// passing a generated-driver ID to the live ATI NDRV.
	if (!VideoDynamicModeEnabled()) {
		dynamic_mode_request.store(0, std::memory_order_relaxed);
		return;
	}
 if (diagnostic_ati_live.load(std::memory_order_acquire)) {
  service_native_ati_resize(caller_a5,from_checkload);
  return; // Native IDs must never fall through to Default Display's VModes.
 }
	// Re-entrancy first, THEN consume: the switch runs guest code (Display
	// Manager calls our own driver, which can idle again). Taking the request
	// before this check would throw it away on a nested entry.
	static bool servicing = false;
	if (servicing)
		return;
	/* Mac OS performs its own Display Manager transactions while bringing up
	 * Finder. A Console window restored to a different size can publish a host
	 * request during that work; nesting our transaction there reached the real
	 * driver and then stranded DMEndConfigureDisplays' asynchronous completion.
	 * Keep the latest request pending until Finder has been stable for the
	 * existing two-second [READY] boundary. This waits for guest-owned state; it
	 * does not manufacture a queue flag, mode, or completion. */
	if (!EmulOpGuestDesktopReady())
		return;

	uint32_t wh = dynamic_mode_request.load(std::memory_order_relaxed);
	if (wh == 0)
		return;

	const int want_w = (int)(wh >> 16);
	const int want_h = (int)(wh & 0xffff);

	// Low-memory Ticks at 0x016a is Mac OS's scheduler-advancing 60 Hz clock.
	const uint32 guest_ticks = ReadMacInt32(0x016a);
	if (dynamic_mode_last_switch_ticks != 0 &&
	    guest_ticks - dynamic_mode_last_switch_ticks < kDynamicModeCooldownTicks) {
		/* Keep the newest settled viewport pending until the cooldown expires.
		 * The cooldown exists to reject the window manager's reflection of our
		 * own mode change, not to lose a later user drag. Consuming here made a
		 * real drag during those 1.5 seconds disappear permanently and let the
		 * packaged sweep appear to exercise four switches while issuing one. */
		return;
	}
	if (VModes[0].viType == DIS_INVALID)
		return;						// retain it until the driver is initialised

	/* Only the CPU thread consumes requests. Clear at the point where this
	 * request can actually be attempted so an SDL/RPC publisher racing us leaves
	 * its newer value pending instead of having it cleared by the old request. */
	if (!dynamic_mode_request.compare_exchange_strong(
	        wh, 0, std::memory_order_relaxed))
		return;

	// Collect the distinct advertised resolutions, then pick the best fit.
	NSDisplayModeEntry entries[NS_DISPLAY_MAX_MODES];
	int count = 0;
	for (VideoInfo *p = VModes; p->viType != DIS_INVALID && count < NS_DISPLAY_MAX_MODES; p++) {
		if (!vmode_entry_valid(*p))
			continue;
		bool seen = false;
		for (int i = 0; i < count; i++)
			if (entries[i].apple_id == (int)p->viAppleID) { seen = true; break; }
		if (seen)
			continue;
		entries[count].width = (int)p->viXsize;
		entries[count].height = (int)p->viYsize;
		entries[count].apple_id = (int)p->viAppleID;
		count++;
	}

	const int pick = NSDisplayNearestMode(entries, count, want_w, want_h);
	if (pick < 0)
		return;

	uint32 target_id = (uint32)entries[pick].apple_id;
	const uint32 cur_id = VModes[cur_mode].viAppleID;
	if (target_id == cur_id)
		return;						// already there

	// Hysteresis against our own window resize feeding back in.
	const int cur_w = (int)VModes[cur_mode].viXsize;
	const int cur_h = (int)VModes[cur_mode].viYsize;
	if (abs(want_w - cur_w) < kDynamicModeHysteresis &&
	    abs(want_h - cur_h) < kDynamicModeHysteresis)
		return;

	// Keep the current depth if the target supports it, else its deepest.
	uint32 depth_mode = VModes[cur_mode].viAppleMode;
	const uint32 target_max = max_depth(target_id);
	if (depth_mode > target_max)
		depth_mode = target_max;

	/* Diagnostic-only ATI contract probe. The generated driver's Apple IDs are
	 * not an ATI mapping: they are known to return smNoMoresRsrcs. A prior
	 * measured ATI CRTC ID reaches the NDRV but can hang, which is precisely the
	 * call-context experiment this override reproduces. Require the read-only
	 * census as a positive control so this cannot silently become product mode
	 * selection. Default-off and intentionally undocumented as a user feature. */
	const char *diag_id = getenv("NS_DM_DIAGNOSTIC_ID");
	if (diag_id && diag_id[0]) {
		const char *census = getenv("NS_M18_ATI_MODE_CENSUS");
		char *end = NULL;
		const unsigned long parsed_id = strtoul(diag_id, &end, 0);
		if (!census || strcmp(census, "1") || end == diag_id || *end ||
		    parsed_id > 0xfffffffful) {
			fprintf(stderr, "[RESIZE] refusing NS_DM_DIAGNOSTIC_ID='%s': "
			        "requires NS_M18_ATI_MODE_CENSUS=1 and a uint32 value\n",
			        diag_id);
			return;
		}
		target_id = (uint32)parsed_id;
		const char *diag_depth = getenv("NS_DM_DIAGNOSTIC_DEPTH");
		if (diag_depth && diag_depth[0]) {
			end = NULL;
			const unsigned long parsed_depth = strtoul(diag_depth, &end, 0);
			if (end == diag_depth || *end || parsed_depth > 0xfffffffful) {
				fprintf(stderr, "[RESIZE] refusing NS_DM_DIAGNOSTIC_DEPTH='%s': "
				        "expected a uint32 value\n", diag_depth);
				return;
			}
			depth_mode = (uint32)parsed_depth;
		}
		fprintf(stderr, "[RESIZE] DIAGNOSTIC ONLY: replacing generated-driver ID/depth "
		        "with id=0x%02x depth=0x%02x; this is not an ATI mode mapping\n",
		        (unsigned)target_id, (unsigned)depth_mode);
	}

	const uint32 applied_a5 = dm_caller_a5(caller_a5);
	fprintf(stderr, "[RESIZE] call-context callerA5=%08x appliedA5=%08x\n",
	        (unsigned)caller_a5, (unsigned)applied_a5);
	servicing = true;
	fprintf(stderr, "[RESIZE] window %dx%d settled -> requesting %dx%d "
	        "(mode 0x%02x depth 0x%02x) via Display Manager\n",
	        want_w, want_h, entries[pick].width, entries[pick].height,
	        (unsigned)target_id, (unsigned)depth_mode);
	// #2829: direct Default Display mode switches selected from the live VModes
	// catalogue need the same qualified deferred-End IRQ scope as confirmed
	// Console switches and direct native ATI switches, so real published NK
	// EXT/DEC interrupts are serviced while DMEndConfigureDisplays waits.
	// Keep NS_DM_DIAGNOSTIC_ID overrides fenced (DM_END_NONE) so diagnostic
	// probes never inherit production End admission; dm_end_kind_supported()
	// and dm_end_owner_snapshot()/dm_end_owner_matches() still enforce
	// NewWorld/v02.28, no-ATI ownership, and live GDevice Handle/refnum binding.
	const bool default_catalogue_set = !(diag_id && diag_id[0]);
	validated_dm_set_kind = default_catalogue_set ? DM_END_DEFAULT : DM_END_NONE;
	const int16 err = call_dm_set_display_mode(target_id, depth_mode, from_checkload, true, applied_a5);
	validated_dm_set_kind = DM_END_NONE;
	if (err != kDMEndDeferred)
		dynamic_mode_last_switch_ticks = ReadMacInt32(0x016a);
	servicing = false;

	if (err == kDMEndDeferred)
		return;
	if (err == 0)
		fprintf(stderr, "[RESIZE] guest now %dx%d\n",
		        (int)VModes[cur_mode].viXsize, (int)VModes[cur_mode].viYsize);
	else if (err <= -32000)
		// Our own sentinels, not the guest's. Calling these "OSErr" would
		// invent a refusal Display Manager never issued.
		fprintf(stderr, "[RESIZE] switch not attempted (reason=%d)\n", (int)err);
	else
		fprintf(stderr, "[RESIZE] Display Manager refused the switch: OSErr %d\n",
		        (int)err);
	fflush(stderr);
}


static int16 VideoStatus(uint32 pb, VidLocals *csSave)
{
	if (pb == 0 || !hle_guest_fields_ok_access(NS_HLE_SITE(VIDEO_PB), pb, csParam + 4, VMGB_ACCESS_READ))
		return statusErr;
	int16 code = ReadMacInt16(pb + csCode);
	D(bug("VideoStatus %d: ", code));
	uint32 param = ReadMacInt32(pb + csParam);
	/* #1695: as in VideoControl(); statusErr is what an unsupported code
	 * already returns, and nothing has been written yet. */
	if (!hle_guest_fields_ok(NS_HLE_SITE(VIDEO_STATUS_PARAM), param, video_status_param_extent(code)))
		return statusErr;
	switch (code) {

		case cscGetMode:							// GetMode
			D(bug("GetMode\n"));
			WriteMacInt32(param + csBaseAddr, csSave->saveBaseAddr);
			WriteMacInt16(param + csMode, csSave->saveMode);
			WriteMacInt16(param + csPage, csSave->savePage);
			D(bug("return: mode:%04x page:%04x ", ReadMacInt16(param + csMode),
				ReadMacInt16(param + csPage)));
			D(bug("base adress %08lx\n", ReadMacInt32(param + csBaseAddr)));
			return noErr;

		case cscGetEntries: {						// GetEntries
			D(bug("GetEntries\n"));	
			uint32 d_pal = ReadMacInt32(param + csTable);
			uint16 start = ReadMacInt16(param + csStart);
			uint16 count = ReadMacInt16(param + csCount);
			rgb_color *s_pal;
			if ((VModes[cur_mode].viAppleMode == APPLE_32_BIT)||
				(VModes[cur_mode].viAppleMode == APPLE_16_BIT)) {
				D(bug("ERROR: GetEntries in direct mode \n"));
				return statusErr;
			}
			/* #1695: csTable is a guest-stored pointer (#1759 Class A) that this
			 * handler WRITES colours into, per field, `count` records in both
			 * modes (unlike SetEntries' count+1: the upstream loop bound, kept).
			 * A flat write to the wrong page would plant a wrong colour table
			 * in someone else's memory, so it is admitted first; paramErr, as a
			 * bad sequential range already returns, before any byte is written.
			 * The sequential range check below still runs after this one. */
			if (!hle_guest_fields_ok(NS_HLE_SITE(VIDEO_GET_ENTRIES), d_pal, (uint32)count * NS_VIDEO_COLORSPEC_SIZE))
				return paramErr;

			if (start == 0xffff) {		// Indexed
				for (uint16 i=0;i<count;i++) {
					s_pal = mac_pal + (ReadMacInt16(d_pal + csValue) & 0xff);
					uint8 red = (*s_pal).red;
					uint8 green = (*s_pal).green;
					uint8 blue = (*s_pal).blue;
					WriteMacInt16(d_pal + csRed, red * 0x0101);
					WriteMacInt16(d_pal + csGreen, green * 0x0101);
					WriteMacInt16(d_pal + csBlue, blue * 0x0101);
					d_pal += 8;
				}
			} else {					// Sequential
				if (start + count > 255)
					return paramErr;
				s_pal = mac_pal + start;
				for (uint16 i=0;i<count;i++) {
					uint8 red = (*s_pal).red;
					uint8 green = (*s_pal).green;
					uint8 blue = (*s_pal).blue;
					s_pal++;
					WriteMacInt16(d_pal + csRed, red * 0x0101);
					WriteMacInt16(d_pal + csGreen, green * 0x0101);
					WriteMacInt16(d_pal + csBlue, blue * 0x0101);
					d_pal += 8;
				}
			};
			return noErr;
		}

		case cscGetPageCnt:						// GetPage
			D(bug("GetPage\n"));
			WriteMacInt16(param + csPage, 1);
			return noErr;

		case cscGetPageBase:						// GetPageBase
			D(bug("GetPageBase\n"));
			WriteMacInt32(param + csBaseAddr, csSave->saveBaseAddr);
			return noErr;

		case cscGetGray:							// GetGray
			D(bug("GetGray\n"));
			WriteMacInt8(param, csSave->luminanceMapping ? 1 : 0);
			return noErr;

		case cscGetInterrupt:						// GetInterrupt
			D(bug("GetInterrupt\n"));
			WriteMacInt8(param, csSave->interruptsEnabled ? 0 : 1);
			return noErr;

		case cscGetGamma:							// GetGamma
			D(bug("GetGamma\n"));
			WriteMacInt32(param, (uint32)csSave->gammaTable);
			return noErr;

		case cscGetDefaultMode:						// GetDefaultMode
			D(bug("GetDefaultMode\n"));
			return statusErr;

		case cscGetCurMode:							// GetCurMode
			D(bug("GetCurMode\n"));
			WriteMacInt16(param + csMode, csSave->saveMode);
			WriteMacInt32(param + csData, csSave->saveData);
			WriteMacInt16(param + csPage, csSave->savePage);
			WriteMacInt32(param + csBaseAddr, csSave->saveBaseAddr);
			
			D(bug("return: mode:%04x ID:%08lx page:%04x ", ReadMacInt16(param + csMode),
				ReadMacInt32(param + csData), ReadMacInt16(param + csPage)));
			D(bug("base adress %08lx\n", ReadMacInt32(param + csBaseAddr)));
			return noErr;

		case cscGetConnection:						// GetConnection
			D(bug("GetConnection\n"));
			WriteMacInt16(param + csDisplayType, kMultiModeCRT3Connect);
			// No sense code. The old 6/0x23 named a 21-inch multiscan monitor, and the Display
			// Manager then opened that monitor's own default (1152x870, so 1152x900 here)
			// instead of the configured startup size. With no code it uses the mode that
			// cscGetModeTiming marks as the default. A size saved inside Mac OS still wins, but
			// it is stored against the monitor, so one saved under the old code is not found.
			WriteMacInt8(param + csConnectTaggedType, 0);
			WriteMacInt8(param + csConnectTaggedData, 0);
			WriteMacInt32(param + csConnectFlags, (1<<kAllModesValid)|(1<<kAllModesSafe));
			WriteMacInt32(param + csDisplayComponent, 0);
			return noErr;

		case cscGetModeBaseAddress:
			D(bug("GetModeBaseAddress (obsolete !) \n"));
			return statusErr;

		case cscGetPreferredConfiguration:
			D(bug("GetPreferredConfiguration \n"));
			WriteMacInt16(param + csMode, save_conf_mode);
			WriteMacInt32(param + csData, save_conf_id);
			return noErr;

		case cscGetNextResolution: {
			D(bug("GetNextResolution \n"));
			unsigned int work_id = ReadMacInt32(param + csPreviousDisplayModeID);
			switch (work_id) {
				case kDisplayModeIDCurrent:
					work_id = csSave->saveData;
					break;
				case kDisplayModeIDFindFirstResolution:
					work_id = APPLE_ID_MIN;
					while (work_id <= APPLE_ID_MAX && !has_mode(work_id))
						work_id++;
					if (work_id > APPLE_ID_MAX) {
						WriteMacInt32(param + csRIDisplayModeID, kDisplayModeIDNoMoreResolutions);
						return noErr;
					}
					break;
				default:
					if (!has_mode(work_id))
						return paramErr;
					work_id++;
					while (work_id <= APPLE_ID_MAX && !has_mode(work_id))
						work_id++;
					if (work_id > APPLE_ID_MAX) {
						WriteMacInt32(param + csRIDisplayModeID, kDisplayModeIDNoMoreResolutions);
						return noErr;
					}
					break;
			}
			WriteMacInt32(param + csRIDisplayModeID, work_id);
			WriteMacInt16(param + csMaxDepthMode, max_depth(work_id));
			switch (work_id) {
				case APPLE_640x480:
					WriteMacInt32(param + csHorizontalPixels, 640);
					WriteMacInt32(param + csVerticalLines, 480);
					WriteMacInt32(param + csRefreshRate, 75<<16);
					break;
				case APPLE_W_640x480:
					WriteMacInt32(param + csHorizontalPixels, 640);
					WriteMacInt32(param + csVerticalLines, 480);
					WriteMacInt32(param + csRefreshRate, 60<<16);
					break;
				case APPLE_800x600:
					WriteMacInt32(param + csHorizontalPixels, 800);
					WriteMacInt32(param + csVerticalLines, 600);
					WriteMacInt32(param + csRefreshRate, 75<<16);
					break;
				case APPLE_W_800x600:
					WriteMacInt32(param + csHorizontalPixels, 800);
					WriteMacInt32(param + csVerticalLines, 600);
					WriteMacInt32(param + csRefreshRate, 60<<16);
					break;
				case APPLE_1024x768:
					WriteMacInt32(param + csHorizontalPixels, 1024);
					WriteMacInt32(param + csVerticalLines, 768);
					WriteMacInt32(param + csRefreshRate, 75<<16);
					break;
				case APPLE_1152x768:
					WriteMacInt32(param + csHorizontalPixels, 1152);
					WriteMacInt32(param + csVerticalLines, 768);
					WriteMacInt32(param + csRefreshRate, 75<<16);
					break;
				case APPLE_1152x900:
					WriteMacInt32(param + csHorizontalPixels, 1152);
					WriteMacInt32(param + csVerticalLines, 900);
					WriteMacInt32(param + csRefreshRate, 75<<16);
					break;
				case APPLE_1280x1024:
					WriteMacInt32(param + csHorizontalPixels, 1280);
					WriteMacInt32(param + csVerticalLines, 1024);
					WriteMacInt32(param + csRefreshRate, 75<<16);
					break;
				case APPLE_1600x1200:
					WriteMacInt32(param + csHorizontalPixels, 1600);
					WriteMacInt32(param + csVerticalLines, 1200);
					WriteMacInt32(param + csRefreshRate, 75<<16);
					break;
				case APPLE_CUSTOM:
				default: {
					uint32 x = 0, y = 0;
					get_size_of_resolution(work_id, x, y);
					WriteMacInt32(param + csHorizontalPixels, x);
					WriteMacInt32(param + csVerticalLines, y);
					WriteMacInt32(param + csRefreshRate, 75<<16);
					break;
				}
			}
			return noErr;
		}

		case cscGetVideoParameters:					// GetVideoParameters
			D(bug("GetVideoParameters ID:%08lx Depth:%04x\n",
				ReadMacInt32(param + csDisplayModeID),
				ReadMacInt16(param + csDepthMode)));

			// find right video mode						
			for (int i=0; VModes[i].viType!=DIS_INVALID; i++) {
				if (vmode_entry_valid(VModes[i]) &&
					(ReadMacInt16(param + csDepthMode) == VModes[i].viAppleMode) &&
					(ReadMacInt32(param + csDisplayModeID) == VModes[i].viAppleID)) {
					uint32 vpb = ReadMacInt32(param + csVPBlockPtr);
					/* #1695: csVPBlockPtr is a guest-stored pointer (#1759
					 * Class A) written per field up to vpPlaneBytes; paramErr,
					 * as an unknown mode already returns, before any write. */
					if (!hle_guest_fields_ok(NS_HLE_SITE(VIDEO_VPBLOCK), vpb, vpPlaneBytes + 4))
						return paramErr;
					WriteMacInt32(vpb + vpBaseOffset, 0);
					WriteMacInt16(vpb + vpRowBytes, VModes[i].viRowBytes);
					WriteMacInt16(vpb + vpBounds, 0);
					WriteMacInt16(vpb + vpBounds + 2, 0);
					WriteMacInt16(vpb + vpBounds + 4, VModes[i].viYsize);
					WriteMacInt16(vpb + vpBounds + 6, VModes[i].viXsize);
					WriteMacInt16(vpb + vpVersion, 0);		// Pixel Map version number
					WriteMacInt16(vpb + vpPackType, 0);
					WriteMacInt32(vpb + vpPackSize, 0);
					WriteMacInt32(vpb + vpPlaneBytes, 0);
					WriteMacInt32(vpb + vpHRes, 0x00480000);	// horiz res of the device (ppi)
					WriteMacInt32(vpb + vpVRes, 0x00480000);	// vert res of the device (ppi)
					switch (VModes[i].viAppleMode) {
						case APPLE_1_BIT:
							WriteMacInt16(vpb + vpPixelType, 0); 
							WriteMacInt16(vpb + vpPixelSize, 1);
							WriteMacInt16(vpb + vpCmpCount, 1);
							WriteMacInt16(vpb + vpCmpSize, 1);
							WriteMacInt32(param + csDeviceType, 0); // CLUT
							break;
						case APPLE_2_BIT:
							WriteMacInt16(vpb + vpPixelType, 0); 
							WriteMacInt16(vpb + vpPixelSize, 2);
							WriteMacInt16(vpb + vpCmpCount, 1);
							WriteMacInt16(vpb + vpCmpSize, 2);
							WriteMacInt32(param + csDeviceType, 0); // CLUT
							break;
						case APPLE_4_BIT:
							WriteMacInt16(vpb + vpPixelType, 0); 
							WriteMacInt16(vpb + vpPixelSize, 4);
							WriteMacInt16(vpb + vpCmpCount, 1);
							WriteMacInt16(vpb + vpCmpSize, 4);
							WriteMacInt32(param + csDeviceType, 0); // CLUT
							break;
						case APPLE_8_BIT:
							WriteMacInt16(vpb + vpPixelType, 0); 
							WriteMacInt16(vpb + vpPixelSize, 8);
							WriteMacInt16(vpb + vpCmpCount, 1);
							WriteMacInt16(vpb + vpCmpSize, 8);
							WriteMacInt32(param + csDeviceType, 0); // CLUT
							break;
						case APPLE_16_BIT:
							WriteMacInt16(vpb + vpPixelType, 0x10); 
							WriteMacInt16(vpb + vpPixelSize, 16);
							WriteMacInt16(vpb + vpCmpCount, 3);
							WriteMacInt16(vpb + vpCmpSize, 5);
							WriteMacInt32(param + csDeviceType, 2); // DIRECT
							break;
						case APPLE_32_BIT:
							WriteMacInt16(vpb + vpPixelType, 0x10); 
							WriteMacInt16(vpb + vpPixelSize, 32);
							WriteMacInt16(vpb + vpCmpCount, 3);
							WriteMacInt16(vpb + vpCmpSize, 8);
							WriteMacInt32(param + csDeviceType, 2); // DIRECT
							break;
					}
					WriteMacInt32(param + csPageCount, 1);
					return noErr;
				}
			}
			return paramErr;

		case cscGetModeTiming:
			D(bug("GetModeTiming mode %08lx\n", ReadMacInt32(param + csTimingMode)));
			WriteMacInt32(param + csTimingFormat, kDeclROMtables);
			WriteMacInt32(param + csTimingFlags, (1<<kModeValid)|(1<<kModeSafe)|(1<<kShowModeNow));		// Mode valid, safe, default and shown in Monitors panel
			for (int i=0; VModes[i].viType!=DIS_INVALID; i++) {
				if (vmode_entry_valid(VModes[i]) &&
					ReadMacInt32(param + csTimingMode) == VModes[i].viAppleID) {
					uint32 timing = timingUnknown;
					uint32 flags = (1<<kModeValid) | (1<<kShowModeNow);
					switch (VModes[i].viAppleID) {
						case APPLE_640x480:
							timing = timingVESA_640x480_75hz;
							flags |= (1<<kModeSafe);
							break;
						case APPLE_W_640x480:
							timing = timingVESA_640x480_60hz;
							flags |= (1<<kModeSafe);
							break;
						case APPLE_800x600:
							timing = timingVESA_800x600_75hz;
							flags |= (1<<kModeSafe);
							break;
						case APPLE_W_800x600:
							timing = timingVESA_800x600_60hz;
							flags |= (1<<kModeSafe);
							break;
						case APPLE_1024x768:
							timing = timingVESA_1024x768_75hz;
							break;
						case APPLE_1152x768:
							timing = timingApple_1152x870_75hz; // FIXME
							break;
						case APPLE_1152x900:
							timing = timingApple_1152x870_75hz;
							break;
						case APPLE_1280x1024:
							timing = timingVESA_1280x960_75hz;
							break;
						case APPLE_1600x1200:
							timing = timingVESA_1600x1200_75hz;
							break;
						default:
							timing = timingUnknown;
							break;
					}
					// The configured startup geometry always leads the mode list, whatever the
					// video_mode_list policy. kModeDefault is only valid alongside kModeSafe.
					if (VModes[i].viAppleID == VModes[0].viAppleID)
						flags |= (1<<kModeSafe) | (1<<kModeDefault);
					WriteMacInt32(param + csTimingData, timing);
					WriteMacInt32(param + csTimingFlags, flags);
					return noErr;
				}
			}
			return paramErr;

		case cscSupportsHardwareCursor:
			D(bug("SupportsHardwareCursor\n"));
			WriteMacInt32(param, csSave->cursorHardware);
			return noErr;

		case cscGetHardwareCursorDrawState:
			D(bug("GetHardwareCursorDrawState\n"));

			if (!csSave->cursorHardware)
				return statusErr;

			WriteMacInt32(param + csCursorX, csSave->cursorX);
			WriteMacInt32(param + csCursorY, csSave->cursorY);
			WriteMacInt32(param + csCursorVisible, csSave->cursorVisible);
			WriteMacInt32(param + csCursorSet, csSave->cursorSet);
			return noErr;

		default:
			D(bug(" unknown status code %d\n", code));
			return statusErr;
	}
}


/*
 *  Video driver close routine
 */

static int16 VideoClose(uint32 pb, VidLocals *csSave)
{
	D(bug("VideoClose\n"));

	csSave->interruptsEnabled = false;
	if (video_private_native) {
		// The guest PEF wrapper disposes the VSL service after this callback.
		VideoSetDriverVBLActive(false);
		video_closure_live = false;
	} else {
		VSLDisposeInterruptService(csSave->vslServiceID);
	}

	return noErr;
}


/*
 *  Native (PCI) driver entry
 */

static void VideoDisposePrivateData(void)
{
	if (private_data == NULL)
		return;
	if (!video_private_native) {
		if (private_data->gammaTable)
			Mac_sysfree(private_data->gammaTable);
		if (private_data->regEntryID)
			Mac_sysfree(private_data->regEntryID);
	}
	delete private_data;
	private_data = NULL;
	video_private_native = false;
}

int16 VideoDoDriverIO(uint32 spaceID, uint32 commandID, uint32 commandContents, uint32 commandCode, uint32 commandKind)
{
	VideoSyncDriverVBLState();
	static uint32 trace_count = 0;
	const bool late_lifecycle =
	    trace_count >= 16 &&
	    (commandCode == kCloseCommand ||
	     commandCode == kFinalizeCommand ||
	     commandCode == kSupersededCommand);
	if (trace_count < 16 || late_lifecycle) {
		fprintf(stderr,
		        "[VIDEO-NDRV] DoDriverIO #%u space=%08x command=%08x "
		        "contents=%08x code=%u kind=%u\n",
		        (unsigned)(trace_count + 1), (unsigned)spaceID,
		        (unsigned)commandID, (unsigned)commandContents,
		        (unsigned)commandCode, (unsigned)commandKind);
	}
	trace_count++;
	int16 err = noErr;

		switch (commandCode) {
		case kInitializeCommand:
		case kReplaceCommand:
			VideoDisposePrivateData();
			video_private_native = video_import_table != 0;
			if (!video_private_native) {
				iocic_tvect = FindLibSymbol(
				    "\021DriverServicesLib", "\023IOCommandIsComplete");
				vslnewis_tvect = FindLibSymbol(
				    "\020VideoServicesLib", "\026VSLNewInterruptService");
				vsldisposeis_tvect = FindLibSymbol(
				    "\020VideoServicesLib", "\032VSLDisposeInterruptService");
				vsldois_tvect = FindLibSymbol(
				    "\020VideoServicesLib", "\025VSLDoInterruptService");
				nqdmisc_tvect = FindLibSymbol(
				    "\014InterfaceLib", "\007NQDMisc");
				if (iocic_tvect == 0 || vslnewis_tvect == 0 ||
				    vsldisposeis_tvect == 0 || vsldois_tvect == 0 ||
				    nqdmisc_tvect == 0) {
					fprintf(stderr,
					        "FATAL: VideoDoDriverIO(): legacy video "
					        "service lookup failed\n");
					err = -1;
					break;
				}
			}
			private_data = new VidLocals;
			private_data->gammaTable = 0;
			private_data->maxGammaTableSize = 0;
			if (video_private_native) {
				private_data->regEntryID =
				    video_driver_data(NS_VIDEO_NDRV_REG_ENTRY_OFFSET);
				private_data->gammaTable =
				    video_driver_data(NS_VIDEO_NDRV_GAMMA_OFFSET);
				private_data->maxGammaTableSize =
				    NS_VIDEO_NDRV_GAMMA_SIZE;
			} else {
				private_data->regEntryID =
				    Mac_sysalloc(sizeof(RegEntryID));
				if (private_data->regEntryID == 0) {
					fprintf(stderr,
					        "FATAL: VideoDoDriverIO(): Can't allocate "
					        "legacy service owner\n");
					VideoDisposePrivateData();
					err = -1;
					break;
				}
			}
			if (commandContents == 0 || commandContents > UINT32_MAX - 18u ||
			    !hle_guest_fields_ok_access(NS_HLE_SITE(VIDEO_DRIVER_INIT),
			                                commandContents + 2u, 16u, VMGB_ACCESS_READ) ||
			    !hle_guest_fields_ok_access(NS_HLE_SITE(VIDEO_DRIVER_INIT),
			                                private_data->regEntryID, 16u, VMGB_ACCESS_WRITE)) {
				VideoDisposePrivateData();
				video_closure_live = false;
				err = paramErr;
				break;
			}
			Mac2Mac_memcpy(private_data->regEntryID, commandContents + 2, 16);	// DriverInitInfo.deviceEntry
			private_data->interruptsEnabled = false;	// Disable interrupts
			if (video_private_native)
				video_closure_live = true;
			break;

		case kFinalizeCommand:
		case kSupersededCommand:
			VideoDisposePrivateData();
			video_closure_live = false;
			break;

		case kOpenCommand:
			err = private_data != NULL
			    ? VideoOpen(commandContents, private_data)
			    : notOpenErr;
			break;

		case kCloseCommand:
			err = private_data != NULL
			    ? VideoClose(commandContents, private_data)
			    : notOpenErr;
			break;

		case kControlCommand:
			err = private_data != NULL
			    ? VideoControl(commandContents, private_data)
			    : notOpenErr;
			break;

		case kStatusCommand:
			err = private_data != NULL
			    ? VideoStatus(commandContents, private_data)
			    : notOpenErr;
			break;

		case kReadCommand:
		case kWriteCommand:
			break;

		case kKillIOCommand:
			err = abortErr;
			break;

		default:
			err = paramErr;
			break;
	}

	/* Arm the generated PEF's pure-guest post-startup kTaskLevel NQDMisc(6, &hook)
	 * registration only after desktop READY on a runtime Control/Status command.
	 * The host leaf performs zero CallMacOS2 re-entry; the PEF checks
	 * CurrentExecutionLevel() == kTaskLevel after this leaf returns. */
	if (err == noErr && video_private_native && video_closure_live &&
	    video_import_table != 0 &&
	    MachineSheepStationDisplayEnabled() &&
	    MachineSheepStationDisplayAccelProbeEnabled() &&
	    (commandCode == kControlCommand || commandCode == kStatusCommand) &&
	    EmulOpGuestDesktopReady()) {
		const uint32 armed_addr =
		    video_driver_data(NS_VIDEO_NDRV_NQD_PROBE_ARMED_OFFSET);
		if (ReadMacInt32(armed_addr) == 0) {
			WriteMacInt32(armed_addr, 1);
			fprintf(stderr,
			        "[SHEEPSTATION-QDDISP] ndrv_armed table=0x%08x "
			        "trigger_cmd=%u trigger_kind=%u desktop_ready=1 "
			        "host_reentry_calls=%llu\n",
			        (unsigned)video_import_table, (unsigned)commandCode,
			        (unsigned)commandKind,
			        (unsigned long long)video_host_nqdmisc_calls);
			fflush(stderr);
		}
	}

	if (video_import_table != 0)
		return err; // generated PEF owns asynchronous completion
	return commandKind == kImmediateIOCommandKind
	    ? err
	    : IOCommandIsComplete(commandID, err);
}

bool VideoSaveNdrvSnapshotState(uint8 *buf, size_t cap, size_t *out_len)
{
	DeviceStateWriter w;
	if (!w.WriteU32(1u) ||
	    !w.WriteU32(iocic_tvect) ||
	    !w.WriteU32(vslnewis_tvect) ||
	    !w.WriteU32(vsldisposeis_tvect) ||
	    !w.WriteU32(vsldois_tvect) ||
	    !w.WriteU32(nqdmisc_tvect) ||
	    !w.WriteU32(video_import_table) ||
	    !w.WriteBool(video_private_native) ||
	    !w.WriteBool(video_closure_live) ||
	    !w.WriteU32(video_stats_service) ||
	    !w.WriteU32(video_stats_enabled) ||
	    !w.WriteU32(video_stats_installed) ||
	    !w.WriteU32(video_stats_source_enabled) ||
	    !w.WriteU32(video_stats_isr_code) ||
	    !w.WriteU32(video_stats_isr_toc) ||
	    !w.WriteU32(video_stats_secondary_code) ||
	    !w.WriteU32(video_stats_secondary_toc) ||
	    !w.WriteU32(video_stats_ist_set)) {
		return false;
	}
	const std::vector<uint8_t> &bytes = w.Data();
	if (bytes.size() > cap)
		return false;
	if (!bytes.empty() && buf)
		memcpy(buf, bytes.data(), bytes.size());
	if (out_len)
		*out_len = bytes.size();
	return true;
}

bool VideoLoadNdrvSnapshotState(const uint8 *buf, size_t len)
{
	if (!buf && len > 0)
		return false;
	DeviceStateReader r(buf, len);
	uint32 ver = 0;
	uint32 tv[6] = {};
	bool priv_nat = false, closure = false;
	uint32 st[9] = {};
	if (!r.ReadU32(&ver) || ver != 1u)
		return false;
	for (size_t i = 0; i < 6u; ++i) {
		if (!r.ReadU32(&tv[i]))
			return false;
	}
	if (!r.ReadBool(&priv_nat) || !r.ReadBool(&closure))
		return false;
	for (size_t i = 0; i < 9u; ++i) {
		if (!r.ReadU32(&st[i]))
			return false;
	}
	if (!r.ExpectEOF())
		return false;

	iocic_tvect = tv[0];
	vslnewis_tvect = tv[1];
	vsldisposeis_tvect = tv[2];
	vsldois_tvect = tv[3];
	nqdmisc_tvect = tv[4];
	video_import_table = tv[5];
	video_private_native = priv_nat;
	video_closure_live = closure;
	video_stats_service = st[0];
	video_stats_enabled = st[1];
	video_stats_installed = st[2];
	video_stats_source_enabled = st[3];
	video_stats_isr_code = st[4];
	video_stats_isr_toc = st[5];
	video_stats_secondary_code = st[6];
	video_stats_secondary_toc = st[7];
	video_stats_ist_set = st[8];
	VideoBumpDisplayModeGeneration();
	// Step 5 runs before Step 7 maps S1a low memory to restored ram.bin pages;
	// clear/disarm now and re-arm once RAM/lowmem restore completes.
	NQDOnSnapshotRestore(0u);
	return true;
}

void VideoReconcileNdrvSnapshotAfterRamRestore(void)
{
	NQDOnSnapshotRestore(video_import_table);
}
