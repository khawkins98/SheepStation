/*
 *  main.cpp - ROM patches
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

#include "main.h"
#include "version.h"
#include "prefs.h"
#include "prefs_editor.h"
#include "cpu_emulation.h"
#include "emul_op.h"
#include "xlowmem.h"
#include "xpram.h"
#include "timer.h"
#include "adb.h"
#include "sony.h"
#include "disk.h"
#include "cdrom.h"
#include "scsi.h"
#include "video.h"
#include "audio.h"
#include "webcam.h"
#include "ether.h"
#include "serial.h"
#include "clip.h"
#include "extfs.h"
#include "sys.h"
#include "macos_util.h"
#include "rom_patches.h"
#include "machine_profile.h"
#include "pseudo_kernel.h"
#include "user_strings.h"
#include "vm_alloc.h"
#include "sigsegv.h"
#include "thunks.h"
#include "vm_snapshot_runtime.h"

#define DEBUG 0
#include "debug.h"

#ifdef ENABLE_MON
#include "mon.h"

static uint32 sheepshaver_read_byte(uintptr adr)
{
	return ReadMacInt8(adr);
}

static void sheepshaver_write_byte(uintptr adr, uint32 b)
{
	WriteMacInt8(adr, b);
}
#endif


void InitializeBootGlobs()
{
	// Create BootGlobs at top of Mac memory.
	// #324 H-mem carve (NS_M18_NK_MEM_CARVE) — GRADUATED TO DEFAULT-ON FOR NEWWORLD (#338).
	// It is now a MachineFrontierGate: an explicit env still wins (incl. "0" = opt out, so the
	// per-gate A/B in the #324 recon still works), otherwise it defaults ON for the NewWorld
	// profile ONLY. That NewWorld scoping is load-bearing here and is why this reader is used
	// rather than a raw getenv: BootGlobs creation is on the SHARED path, and an unconditional
	// default-ON would silently cost the paravirtual/8.6 boot 4 MB of usable RAM. Note also that
	// `ROMType` is NOT yet valid at this point — PatchROM() (which assigns it) runs later in
	// InitAll — so ROMType is not an available guard here; MachineConfigInit() has already run
	// (main_unix.cpp), so the profile is.
	// #324 H-mem carve: the 68k RAM sizer computes
	// MemTop [$108] = a4 + 0x1c where a4 = BootGlobsAddr (the ROM-patched run_diags lea
	// in rom_patches.cpp reads the SAME base). With MemTop = RAMBase+RAMSize (full), the
	// blue System's usable RAM includes the live NK top-of-RAM pool (~0x1fd8xxxx) and a
	// deep-boot buffer alloc lands ON a live NK timer node -> the #324 SIGSEGV. Lowering
	// BootGlobsAddr by the NK reserve drops MemTop (and the a4-derived BufPtr $10c) below
	// the NK pool. MUST stay in lockstep with the rom_patches.cpp run_diags lea and the
	// glue NKSystemInfo carve: all read NewWorldNkReserveBytes() (the live NK's own top
	// at 256 MiB by default, #1665; the fixed 4 MB elsewhere or with NS_NW_NK_CONSISTENT_TOP=0). See sheepshaver_glue.cpp NKSystemInfo block +
	// recon §9. Paravirtual and an explicit NS_M18_NK_MEM_CARVE=0 keep the old
	// byte-identical path (no usable-memory reservation).
	const NewWorldMemoryBounds memory_bounds = NewWorldMemoryBoundsFor(
		RAMBase, RAMSize, MachineFrontierGate("NS_M18_NK_MEM_CARVE"));
	const uint32 boot_top = memory_bounds.usable_top;   // = MemTop
	BootGlobsAddr = boot_top - 0x1c;
	WriteMacInt32(BootGlobsAddr - 5 * 4, boot_top);				// MemTop
	WriteMacInt32(BootGlobsAddr + 0 * 4, RAMBase);				// First RAM bank
	WriteMacInt32(BootGlobsAddr + 1 * 4, RAMSize);
	WriteMacInt32(BootGlobsAddr + 2 * 4, (uint32)-1);			// End of bank table
}

/*
 *  Clear and seed SheepShaver's private low-memory bridge [0..0x3000) and XLM_* cells.
 *  Called by InitAll() on cold boot and ns_newworld_reset_machine() after whole-RAM clear.
 */
void InitializeLowMemory()
{
	D(bug("Initializing Low Memory...\n"));
	Mac_memset(0, 0, 0x3000);
	WriteMacInt32(XLM_SIGNATURE, FOURCC('B','a','a','h'));			// Signature to detect SheepShaver
	WriteMacInt32(XLM_SHEEPSTATION_SIG, FOURCC('S','H','S','T'));	// Signature to detect SheepStation host bridges
	WriteMacInt32(XLM_SHEEPSTATION_SIG2, FOURCC('B','a','a','h'));	// Secondary SheepStation signature (safe under NewWorld NK)
	WriteMacInt32(XLM_KERNEL_DATA, KernelDataAddr);					// For trap replacement routines
	WriteMacInt32(XLM_PVR, PVR);									// Theoretical PVR
	WriteMacInt32(XLM_BUS_CLOCK, BusClockSpeed);					// For DriverServicesLib patch
	WriteMacInt16(XLM_EXEC_RETURN_OPCODE, M68K_EXEC_RETURN);		// For Execute68k() (RTS from the executed 68k code will jump here and end 68k mode)
	WriteMacInt32(XLM_ZERO_PAGE, SheepMem::ZeroPage());				// Pointer to read-only page with all bits set to 0
#if !EMULATED_PPC
#ifdef SYSTEM_CLOBBERS_R2
	WriteMacInt32(XLM_TOC, (uint32)TOC);							// TOC pointer of emulator
#endif
#ifdef SYSTEM_CLOBBERS_R13
	WriteMacInt32(XLM_R13, (uint32)R13);							// TLS register
#endif
#endif

	WriteMacInt32(XLM_ETHER_AO_GET_HWADDR, NativeFunction(NATIVE_ETHER_AO_GET_HWADDR));	// Low level ethernet driver functions
	WriteMacInt32(XLM_ETHER_AO_ADD_MULTI, NativeFunction(NATIVE_ETHER_AO_ADD_MULTI));
	WriteMacInt32(XLM_ETHER_AO_DEL_MULTI, NativeFunction(NATIVE_ETHER_AO_DEL_MULTI));
	WriteMacInt32(XLM_ETHER_AO_SEND_PACKET, NativeFunction(NATIVE_ETHER_AO_SEND_PACKET));

	WriteMacInt32(XLM_ETHER_INIT, NativeFunction(NATIVE_ETHER_INIT));	// DLPI ethernet driver functions
	WriteMacInt32(XLM_ETHER_TERM, NativeFunction(NATIVE_ETHER_TERM));
	WriteMacInt32(XLM_ETHER_OPEN, NativeFunction(NATIVE_ETHER_OPEN));
	WriteMacInt32(XLM_ETHER_CLOSE, NativeFunction(NATIVE_ETHER_CLOSE));
	WriteMacInt32(XLM_ETHER_WPUT, NativeFunction(NATIVE_ETHER_WPUT));
	WriteMacInt32(XLM_ETHER_RSRV, NativeFunction(NATIVE_ETHER_RSRV));
	WriteMacInt32(XLM_VIDEO_DOIO, NativeFunction(NATIVE_VIDEO_DO_DRIVER_IO));
#if EMULATED_PPC
	if (OpenGLSpikeEnabled()) {
		const uint32 entry = NativeFunction(NATIVE_OPENGL_SPIKE);
		WriteMacInt32(XLM_OPENGL_SPIKE, entry);
		fprintf(stderr, "[OPENGL-SPIKE] published entry=%08x\n", entry);
	}
#endif
	D(bug("Low Memory initialized\n"));
}

/*
 *  Initialize everything, returns false on error
 */

bool InitAll(const char *vmdir)
{
	const bool restoring_snapshot = ss_snapshot_is_restoring();

	// Load NVRAM
	XPRAMInit(vmdir);

	if (!restoring_snapshot) {
		// Load XPRAM default values if signature not found
		if (XPRAM[0x130c] != 0x4e || XPRAM[0x130d] != 0x75
		 || XPRAM[0x130e] != 0x4d || XPRAM[0x130f] != 0x63) {
			D(bug("Loading XPRAM default values\n"));
			memset(XPRAM + 0x1300, 0, 0x100);
			XPRAM[0x130c] = 0x4e;	// "NuMc" signature
			XPRAM[0x130d] = 0x75;
			XPRAM[0x130e] = 0x4d;
			XPRAM[0x130f] = 0x63;
			XPRAM[0x1301] = 0x80;	// InternalWaitFlags = DynWait (don't wait for SCSI devices upon bootup)
			XPRAM[0x1310] = 0xa8;	// Standard PRAM values
			XPRAM[0x1311] = 0x00;
			XPRAM[0x1312] = 0x00;
			XPRAM[0x1313] = 0x22;
			XPRAM[0x1314] = 0xcc;
			XPRAM[0x1315] = 0x0a;
			XPRAM[0x1316] = 0xcc;
			XPRAM[0x1317] = 0x0a;
			XPRAM[0x131c] = 0x00;
			XPRAM[0x131d] = 0x02;
			XPRAM[0x131e] = 0x63;
			XPRAM[0x131f] = 0x00;
			XPRAM[0x1308] = 0x13;
			XPRAM[0x1309] = 0x88;
			XPRAM[0x130a] = 0x00;
			XPRAM[0x130b] = 0xcc;
			XPRAM[0x1376] = 0x00;	// OSDefault = MacOS
			XPRAM[0x1377] = 0x01;
			XPRAM[0x138a] = 0x25;	// Use PPC memory manager ("Modern Memory Manager")
		}

		// Set boot volume
		int16 i16 = PrefsFindInt32("bootdrive");
		XPRAM[0x1378] = i16 >> 8;
		XPRAM[0x1379] = i16 & 0xff;
		i16 = PrefsFindInt32("bootdriver");
		XPRAM[0x137a] = i16 >> 8;
		XPRAM[0x137b] = i16 & 0xff;

		// The cold launch also clears the final page of RAM.
		memset(RAMBaseHost + RAMSize - 4096, 0, 4096);
		InitializeBootGlobs();
	}

	// Init thunks
	if (!ThunksInit())
		return false;

	// Init drivers
	SonyInit();
	DiskInit();
	CDROMInit();
	SCSIInit();

	// Init external file system
	ExtFSInit();
#if defined(__APPLE__)
	// A disabled primary folder alone no longer rules out extra roots.
	if (const char *inbox = getenv("NS_STATION_INBOX")) {
		const char *share = PrefsFindString("extfs");
		if (*inbox == '/' && share && (!strcmp(share, "false") || !strcmp(share, "/dev/null")) &&
		    !PrefsFindString("extfs_root") && !ss_extfs_has_roots())
			fprintf(stderr, "[STATION-DISK] inbox protocol=1 ready\n");
	}
#endif

	// Init ADB
	ADBInit();

	// Init audio
	AudioInit();

	// Init webcam
	WebcamInit();

	// Init network
	EtherInit();

	// Init serial ports
	SerialInit();

	// Init Time Manager
	TimerInit();

	// Init clipboard
	ClipInit();

	// Init video
	if (!VideoInit())
		return false;

	// Install ROM patches
	if (!PatchROM()) {
		if (!RomCompatLaunchRefused())
			ErrorAlert(GetString(STR_UNSUPPORTED_ROM_TYPE_ERR));
		return false;
	}

	if (!restoring_snapshot) {
		// Initialize Kernel Data
		Mac_memset(KERNEL_DATA_BASE, 0, sizeof(KernelData));
		/* #2847 PK-0: newclassic authors the kernel pages itself (PkBuildKernelState
		 * below, every word receipted). The legacy forge here serves SheepShaver's
		 * patched NanoKernel, which newclassic never runs, so it is skipped rather
		 * than left as unreceipted words in pages the PseudoKernel owns. */
		if (MachineProfileIsNewClassic()) {
			/* nothing: see PkBuildKernelState() */
		} else if (ROMType == ROMTYPE_NEWWORLD) {
			uint32 of_dev_tree = SheepMem::Reserve(4 * sizeof(uint32));
			Mac_memset(of_dev_tree, 0, 4 * sizeof(uint32));
			uint32 vector_lookup_tbl = SheepMem::Reserve(128);
			uint32 vector_mask_tbl = SheepMem::Reserve(64);
			Mac_memset(KERNEL_DATA_BASE + 0xb80, 0x3d, 0x80);
			Mac_memset(vector_lookup_tbl, 0, 128);
			Mac_memset(vector_mask_tbl, 0, 64);
			WriteMacInt32(KERNEL_DATA_BASE + 0xb80, ROMBase);
			WriteMacInt32(KERNEL_DATA_BASE + 0xb84, of_dev_tree);			// OF device tree base
			WriteMacInt32(KERNEL_DATA_BASE + 0xb90, vector_lookup_tbl);
			WriteMacInt32(KERNEL_DATA_BASE + 0xb94, vector_mask_tbl);
			WriteMacInt32(KERNEL_DATA_BASE + 0xb98, ROMBase);				// OpenPIC base
			WriteMacInt32(KERNEL_DATA_BASE + 0xbb0, 0);						// ADB base
			WriteMacInt32(KERNEL_DATA_BASE + 0xc20, RAMSize);
			WriteMacInt32(KERNEL_DATA_BASE + 0xc24, RAMSize);
			WriteMacInt32(KERNEL_DATA_BASE + 0xc30, RAMSize);
			WriteMacInt32(KERNEL_DATA_BASE + 0xc34, RAMSize);
			WriteMacInt32(KERNEL_DATA_BASE + 0xc38, 0x00010020);
			WriteMacInt32(KERNEL_DATA_BASE + 0xc3c, 0x00200001);
			WriteMacInt32(KERNEL_DATA_BASE + 0xc40, 0x00010000);
			WriteMacInt32(KERNEL_DATA_BASE + 0xc50, RAMBase);
			WriteMacInt32(KERNEL_DATA_BASE + 0xc54, RAMSize);
			WriteMacInt32(KERNEL_DATA_BASE + 0xf60, PVR);
			WriteMacInt32(KERNEL_DATA_BASE + 0xf64, CPUClockSpeed);			// clock-frequency
			WriteMacInt32(KERNEL_DATA_BASE + 0xf68, BusClockSpeed);			// bus-frequency
			WriteMacInt32(KERNEL_DATA_BASE + 0xf6c, TimebaseSpeed);			// timebase-frequency
		} else if (ROMType == ROMTYPE_GOSSAMER) {
			WriteMacInt32(KERNEL_DATA_BASE + 0xc80, RAMSize);
			WriteMacInt32(KERNEL_DATA_BASE + 0xc84, RAMSize);
			WriteMacInt32(KERNEL_DATA_BASE + 0xc90, RAMSize);
			WriteMacInt32(KERNEL_DATA_BASE + 0xc94, RAMSize);
			WriteMacInt32(KERNEL_DATA_BASE + 0xc98, 0x00010020);
			WriteMacInt32(KERNEL_DATA_BASE + 0xc9c, 0x00200001);
			WriteMacInt32(KERNEL_DATA_BASE + 0xca0, 0x00010000);
			WriteMacInt32(KERNEL_DATA_BASE + 0xcb0, RAMBase);
			WriteMacInt32(KERNEL_DATA_BASE + 0xcb4, RAMSize);
			WriteMacInt32(KERNEL_DATA_BASE + 0xf60, PVR);
			WriteMacInt32(KERNEL_DATA_BASE + 0xf64, CPUClockSpeed);			// clock-frequency
			WriteMacInt32(KERNEL_DATA_BASE + 0xf68, BusClockSpeed);			// bus-frequency
			WriteMacInt32(KERNEL_DATA_BASE + 0xf6c, TimebaseSpeed);			// timebase-frequency
		} else {
			WriteMacInt32(KERNEL_DATA_BASE + 0xc80, RAMSize);
			WriteMacInt32(KERNEL_DATA_BASE + 0xc84, RAMSize);
			WriteMacInt32(KERNEL_DATA_BASE + 0xc90, RAMSize);
			WriteMacInt32(KERNEL_DATA_BASE + 0xc94, RAMSize);
			WriteMacInt32(KERNEL_DATA_BASE + 0xc98, 0x00010020);
			WriteMacInt32(KERNEL_DATA_BASE + 0xc9c, 0x00200001);
			WriteMacInt32(KERNEL_DATA_BASE + 0xca0, 0x00010000);
			WriteMacInt32(KERNEL_DATA_BASE + 0xcb0, RAMBase);
			WriteMacInt32(KERNEL_DATA_BASE + 0xcb4, RAMSize);
			WriteMacInt32(KERNEL_DATA_BASE + 0xf80, PVR);
			WriteMacInt32(KERNEL_DATA_BASE + 0xf84, CPUClockSpeed);			// clock-frequency
			WriteMacInt32(KERNEL_DATA_BASE + 0xf88, BusClockSpeed);			// bus-frequency
			WriteMacInt32(KERNEL_DATA_BASE + 0xf8c, TimebaseSpeed);			// timebase-frequency
		}

		// Initialize extra low memory
		InitializeLowMemory();

		// #2847 PK-0: after the low-memory init, which zeroes 0..0x3000 that the
		// PseudoKernel's MacLowMemInit pairs must survive.
		if (MachineProfileIsNewClassic() && !PkBuildKernelState())
			return false;
	}

#if ENABLE_MON
	// Initialize mon
	mon_init();
	mon_read_byte = sheepshaver_read_byte;
	mon_write_byte = sheepshaver_write_byte;
#endif

	return true;
}

/*
 * NewWorld copies its NanoKernel/vector working set across physical low
 * memory after InitAll() initializes SheepShaver's private XLM words. Native
 * guest drivers consume two immutable bridge inputs from that reserved area:
 * the emulator TOC (native-PPC hosts only) and the VideoDoDriverIO thunk.
 * Re-publish only those inputs; no Mac OS global or driver result is authored.
 */
void RepublishNativeDriverBridge(void)
{
#if EMULATED_PPC
	const uint32 toc = 0;
#else
	const uint32 toc = (uint32)TOC;
#endif
	const uint32 doio = NativeFunction(NATIVE_VIDEO_DO_DRIVER_IO);
	const uint32 old_toc = ReadMacInt32(XLM_TOC);
	const uint32 old_doio = ReadMacInt32(XLM_VIDEO_DOIO);
	WriteMacInt32(XLM_TOC, toc);
	WriteMacInt32(XLM_VIDEO_DOIO, doio);
	fprintf(stderr,
	        "[NATIVE-DRIVER-BRIDGE] republished immutable XLM words after "
	        "NewWorld low-memory copy: TOC %08x->%08x DoDriverIO %08x->%08x "
	        "code=%08x/%08x\n",
	        (unsigned)old_toc, (unsigned)toc,
	        (unsigned)old_doio, (unsigned)doio,
	        (unsigned)ReadMacInt32(doio),
	        (unsigned)ReadMacInt32(doio + 4));
	/* #1366 E1 cross-check (EXPERIMENTAL SCAFFOLDING).  openfirmware_ci.cpp
	 * patches a literal EmulOp word into the video NDRV because it cannot
	 * include thunks.h.  This site can, so it is where the literal is proved
	 * against the live thunk table: if the two ever disagree, the inlined
	 * escape would call a DIFFERENT native op and the experiment would report
	 * a clean-looking wrong answer. */
	const char *inline_escape = getenv("NS_VIDEO_INLINE_ESCAPE");
	if (inline_escape && strcmp(inline_escape, "1") == 0) {
		const uint32 want = 0x180010c2;
		const uint32 live = NativeOpcode(NATIVE_VIDEO_DO_DRIVER_IO);
		fprintf(stderr, "[VIDEO-INLINE-ESCAPE] CROSS-CHECK live NativeOpcode="
		        "%08x patched=%08x -> %s\n", (unsigned)live, (unsigned)want,
		        live == want ? "MATCH" : "MISMATCH -- the inlined word calls a "
		        "DIFFERENT native op; every number from this run is void");
		fflush(stderr);
	}
}

void CDROMOpenDone() {
	// At this point, any initial CD-ROM drives have been added to the drive queue.
	if (ROMType == ROMTYPE_NEWWORLD) {
		// The PRAM boot device setting has no apparent effect,
		// but we can achieve a boot with the specified device by reordering the drive queue ourselves.
		int bootdriver = PrefsFindInt32("bootdriver");
		if (bootdriver) {
			MoveDrivesFromDriverToFront(bootdriver);
		}
	}
}

/*
 *  Deinitialize everything
 */

void ExitAll(void)
{
#if ENABLE_MON
	// Deinitialize mon
	mon_exit();
#endif

	// Save NVRAM
	XPRAMExit();

	// Exit clipboard
	ClipExit();

	// Exit Time Manager
	TimerExit();

	// Exit serial
	SerialExit();

	// Exit network
	EtherExit();

	// Exit audio
	AudioExit();

	// Exit webcam
	WebcamExit();

	// Exit ADB
	ADBExit();

	// Exit video
	VideoExit();

	// Exit external file system
	ExtFSExit();

	// Exit drivers
	SCSIExit();
	CDROMExit();
	DiskExit();
	SonyExit();

	// Delete thunks
	ThunksExit();
}


/*
 *  Patch things after system startup (gets called by disk driver accRun routine)
 */

void PatchAfterStartup(void)
{
	ExecuteNative(NATIVE_VIDEO_INSTALL_ACCEL);
	InstallExtFS();
}
