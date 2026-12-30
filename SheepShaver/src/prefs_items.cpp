/*
 *  prefs_items.cpp - Common preferences items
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

#include "sys.h"
#include "prefs.h"


// Common preferences items (those which exist on all platforms)
prefs_desc common_prefs_items[] = {
	{"disk", TYPE_STRING, true,         "device/file name of Mac volume"},
	{"floppy", TYPE_STRING, true,       "device/file name of Mac floppy drive"},
	{"cdrom", TYPE_STRING, true,        "device/file names of Mac CD-ROM drive"},
	{"extfs", TYPE_STRING, false,       "root path of ExtFS"},
	{"extfs_root", TYPE_STRING, true,   "additional shared folder root ([ro:][label=]/path)"},
	{"scsi0", TYPE_STRING, false,       "SCSI target for Mac SCSI ID 0"},
	{"scsi1", TYPE_STRING, false,       "SCSI target for Mac SCSI ID 1"},
	{"scsi2", TYPE_STRING, false,       "SCSI target for Mac SCSI ID 2"},
	{"scsi3", TYPE_STRING, false,       "SCSI target for Mac SCSI ID 3"},
	{"scsi4", TYPE_STRING, false,       "SCSI target for Mac SCSI ID 4"},
	{"scsi5", TYPE_STRING, false,       "SCSI target for Mac SCSI ID 5"},
	{"scsi6", TYPE_STRING, false,       "SCSI target for Mac SCSI ID 6"},
	{"screen", TYPE_STRING, false,      "video mode"},
	{"windowmodes", TYPE_INT32, false,  "bitmap of allowed window video modes"},
	{"screenmodes", TYPE_INT32, false,  "bitmap of allowed fullscreen video modes"},
	{"seriala", TYPE_STRING, false,     "device name of Mac serial port A"},
	{"serialb", TYPE_STRING, false,     "device name of Mac serial port B"},
	{"rom", TYPE_STRING, false,         "path of ROM file"},
	{"machine", TYPE_STRING, false,     "machine profile: paravirtual (default) or newworld"},
	{"machine_form_factor", TYPE_STRING, false, "newworld machine form factor: desktop (default) or laptop"},
	{"machine_capability", TYPE_STRING, false, "newworld machine capability profile: faithful (default) or enhanced"},
	{"bootdrive", TYPE_INT32, false,    "boot drive number"},
	{"bootdriver", TYPE_INT32, false,   "boot driver number"},
	{"ramsize", TYPE_INT32, false,      "size of Mac RAM in bytes"},
	{"frameskip", TYPE_INT32, false,    "number of frames to skip in refreshed video modes"},
	{"gfxaccel", TYPE_BOOLEAN, false,   "turn on QuickDraw acceleration"},
	{"nocdrom", TYPE_BOOLEAN, false,    "don't install CD-ROM driver"},
	{"nonet", TYPE_BOOLEAN, false,      "don't use Ethernet"},
	{"ethernet_adapter", TYPE_STRING, false, "guest Ethernet adapter selected by SheepStation"},
	{"fastappletalk", TYPE_BOOLEAN, false, "shorten AppleTalk router discovery during startup (may miss slow AppleTalk networks)"},
	{"nosound", TYPE_BOOLEAN, false,    "don't enable sound output"},
	{"soundin", TYPE_BOOLEAN, false,    "enable .AppleSoundInput microphone capture (default false)"},
	{"soundindevice", TYPE_STRING, false, "preferred host microphone device name for .AppleSoundInput"},
	{"soundingain", TYPE_INT32, false,  "sound input boost in percent (100 = none)"},
	{"camera", TYPE_BOOLEAN, false,     "enable QuickTime camera passthrough (default false)"},
	{"cameradevice", TYPE_STRING, false, "preferred host camera device name or __test_pattern__"},
	{"nogui", TYPE_BOOLEAN, false,      "skip the settings (prefs editor) window at launch and show guest DebugStr as a host warning; does NOT hide the emulator video window (#1849)"},
	// Retired/ignored engine-side VNC prefs kept so existing user prefs files still load cleanly.
	{"vncserver", TYPE_BOOLEAN, false, "retired (ignored); engine VNC server was removed"},
	{"vncport", TYPE_INT32, false, "retired (ignored); engine VNC server was removed"},
	{"displaycolordepth", TYPE_INT32, false, "display color depth"},
	{"ignoreillegal", TYPE_BOOLEAN, false, "ignore illegal instructions"},
	{"noclipboard", TYPE_BOOLEAN, false, "disable host clipboard sharing"},
	{"noclipconversion", TYPE_BOOLEAN, false, "don't convert clipboard contents"},
	{"ignoresegv", TYPE_BOOLEAN, false, "ignore illegal memory accesses"},
	{"jit", TYPE_BOOLEAN, false,        "enable JIT compiler"},
	{"jit68k", TYPE_BOOLEAN, false,     "enable 68k DR emulator"},
	{"jitcachesize", TYPE_INT32, false, "JIT code cache size in KiB (1024-byte KB) or with a K/M/G suffix, e.g. 262144 or 256M. "
		"Prefs-file numbers are bytes and also accept KB/MB/GB suffixes. Zero selects the 256 MiB default. Positive sizes are clamped to 1 MiB–1 GiB."},
	{"altivec", TYPE_BOOLEAN, false,    "advertise AltiVec to the guest ('ppcf' gestalt) so apps use the vector unit (default on since #1272; aarch64 JIT compiles AltiVec->NEON). See USER-HANDBOOK."},
	{"hybrid", TYPE_BOOLEAN, false,     "enable experimental Hybrid Applications 1.0 discovery and 0xfe67 bridge (default false; NS_HYBRID=1/0 overrides)."},
	{"webview", TYPE_BOOLEAN, false,    "enable experimental SHEEP-WEBVIEW v1.0 Host Web Service bridge over 0xfe67 (default false; NS_WEBVIEW=1/0 overrides)."},
	{"webview_profile", TYPE_STRING, false, "optional SHEEP-WEBVIEW helper profile ID (unset = ephemeral; NS_WEBVIEW_PROFILE_ID overrides)."},
	{"keyboardtype", TYPE_INT32, false, "hardware keyboard type"},
	{"hardcursor", TYPE_BOOLEAN, false, "hardware mouse cursor"},
	{"mousegrabscale", TYPE_INT32, false, "captured relative mouse speed percentage (25-400, default 150) -- a FLAT multiplier: same gain at every speed"},
	{"mousegrabramp", TYPE_BOOLEAN, false, "apply the host's mouse acceleration RAMP to captured motion (default false; gain rises with speed, on top of mousegrabscale)"},
	{"usbmouse16bit", TYPE_BOOLEAN, false, "16-bit USB mouse axes in Report Protocol (default true, false for 8-bit compatibility)"},
	{"mousebus", TYPE_STRING, false, "mouse transport: auto (default), usb, or adb"},
	{"gamepad", TYPE_BOOLEAN, false, "enable SDL3 game controller -> USB HID gamepad on OHCI port 2 (default true)"},
	{"mouseedgerelease", TYPE_BOOLEAN, false, "release captured input by pushing the pointer off a screen edge (default true; Ctrl-F5 always works too)"},
	{"mouseedgedwell", TYPE_INT32, false, "how long the edge feels sticky before a push counts, in ms (default 250) -- this is what makes ARRIVING at an edge never release"},
	{"mouseedgepush", TYPE_INT32, false, "how hard you must then shove, in guest pixels (default 80; deliberately scales with the window). Pressure drains as you push, so this sets a SPEED to sustain, not a distance to accumulate -- which is why resting at an edge never adds up"},
	{"adbpollhz", TYPE_INT32, false,    "ADB input poll rate in Hz (NewWorld only; 0 = device default ~91Hz. Clamped to the device rate - lower values only, and they degrade input. Advanced/diagnostic; see DIAGNOSTICS.md)"},
	{"hotkey", TYPE_INT32, false,       "hotkey modifier"},
	{"scale_nearest",TYPE_BOOLEAN,false,"nearest neighbor scaling"},
	{"scale_integer",TYPE_BOOLEAN,false,"integer scaling"},
	{"dynamic_resize",TYPE_BOOLEAN,false,"ask the guest to follow settled host window resizes"},
	{"seamless",TYPE_BOOLEAN,false,"opt-in transparent desktop cutout over guest Mac OS 9 windows (default false)"},
	{"video_mode_list",TYPE_STRING,false,"available resolution policy: legacy (default) or full"},
	{"cpuclock", TYPE_INT32, 0,			"CPU clock [MHz] of system info"},
	{"cpuspeed", TYPE_INT32, false,		"CPU speed limit percentage (1-100, default 100 unlimited)"},
	{"timescale", TYPE_INT32, 0,			"diagnostic guest time scale [1-16]"},
	{"yearofs", TYPE_INT32, 0,			"year offset"},
	{"dayofs", TYPE_INT32, 0,			"day offset"},
	{"mag_rate", TYPE_STRING, 0,			"rate of magnification"},
	{"gammaramp", TYPE_STRING, false,	"gamma ramp (on, off or fullscreen)"},
	{"swap_opt_cmd", TYPE_BOOLEAN, false,	"swap option and command key"},
	{"host_domain", TYPE_STRING, true,	"handle DNS requests for this domain on the host (slirp only)"},
	{"redir", TYPE_STRING, true,		"port forwarding for slirp"},
	{"sheepssl", TYPE_STRING, false,	"SheepSSL: let classic browsers open https:// sites through a host TLS bridge: on, off or auto (unset = auto = on by default in --with-sheepssl builds; true/false accepted). slirp only, builds configured --with-sheepssl; NS_SHEEPSSL overrides. See DIAGNOSTICS.md"},
	{"sheepssl_simplify", TYPE_STRING, false,	"SheepSSL: simplify modern web pages for classic browsers (#47): on, off or auto (unset = auto = on in --with-sheepssl builds; true/false accepted). Only while SheepSSL runs; NS_SHEEPSSL_SIMPLIFY overrides. See DIAGNOSTICS.md"},
	{"printer", TYPE_STRING, false,		"SheepStation PDF printer: receive Mac OS 9 LaserWriter 8 LPR jobs on 10.0.2.2:515 and convert to PDF via Ghostscript: on, off or auto (unset = on with slirp; NS_PRINTER overrides)."},
	{"printer_dir", TYPE_STRING, false,	"SheepStation PDF printer output folder (unset = ~/Documents/SheepStation Prints; NS_PRINTER_DIR overrides)."},
	{"title", TYPE_STRING, false,	"window title"},
	{"architecture", TYPE_STRING, false, "system architecture: coherent (default, Coherent Memory), newclassic (New Classic, experimental, #2851); NS_ARCHITECTURE overrides. See USER-HANDBOOK."},
	{"sound_buffer", TYPE_INT32, false,	"sound buffer length"},
	{"name_encoding", TYPE_INT32, false,	"file name encoding"},
	{"init_grab", TYPE_BOOLEAN, false,	"initially grabbing mouse"},
	{NULL, TYPE_END, false, NULL} // End of list
};

/*
 *  Set default values for preferences items
 */

void AddPrefsDefaults(void)
{
#ifndef PREFS_EDITOR
	SysAddSerialPrefs();
#endif
	PrefsAddInt32("bootdriver", 0);
	PrefsAddInt32("bootdrive", 0);
	PrefsAddInt32("ramsize", 16 * 1024 * 1024);
	PrefsAddInt32("frameskip", 1);
	PrefsAddBool("gfxaccel", true);
	PrefsAddBool("nocdrom", false);
	PrefsAddBool("nonet", false);
	// Most emulated guests have no physical AppleTalk router to discover, so avoid
	// paying five 500 ms retries in every profile. The exact guest-code guard still
	// fails closed, and fastappletalk=false restores Apple's cadence for real or
	// slow bridged/VDE AppleTalk networks.
	PrefsAddBool("fastappletalk", true);
	PrefsAddBool("nosound", false);
	PrefsAddBool("soundin", false);
	PrefsAddBool("camera", false);
	PrefsAddBool("nogui", false);
	// Compatibility defaults for retired engine-side VNC prefs.
	PrefsAddBool("vncserver", false);
	PrefsAddInt32("vncport", 5900);
	PrefsAddInt32("displaycolordepth", 0);
	PrefsAddInt32("timescale", 1);
	PrefsAddInt32("cpuspeed", 100);
	PrefsAddBool("ignoreillegal", true);
	PrefsAddBool("noclipboard", false);
	// SheepSSL (#3725): deliberately NO default for the string pref "sheepssl".
	// Unset means auto, and SavePrefsToStream writes an unset string pref not
	// at all, so a saved prefs file records on/off only when someone chose it.
	// A registered default would be written back into every prefs file and
	// become indistinguishable from a user's Off when the product default
	// flips (#3757). sheepssl-unit-test checks this. The same holds for
	// "sheepssl_simplify" (#47): unset means auto, no registered default.
	PrefsAddBool("noclipconversion", false);
	PrefsAddBool("ignoresegv", true);

	// Machine Layer profile (docs/planning/MACHINE-LAYER-PLAN.md). paravirtual =
	// today's proven path; newworld = the Core99 fidelity profile (M0+).
	PrefsAddString("machine", "paravirtual");
	PrefsAddString("machine_form_factor", "desktop");

	// On aarch64 the native JIT (ppc-jit.cpp, USE_AARCH64_JIT) runs unconditionally;
	// this pref controls the legacy kpx_cpu codegen JIT only. Default true on all builds.
	PrefsAddBool("jit", true);
	PrefsAddBool("jit68k", false);
	// Enabled by default for guests missing the ppcf Gestalt selector. The
	// fallback registers the selector without changing the emulated CPU model.
	PrefsAddBool("altivec", true);
	// Experimental Hybrid Applications 1.0 bridge stays off by default.
	PrefsAddBool("hybrid", false);
	// Experimental Host Web Service bridge stays off by default.
	// Deliberately leave "webview_profile" unset so default sessions stay ephemeral.
	PrefsAddBool("webview", false);

	PrefsAddInt32("keyboardtype", 5);
	// 150%. A 300% default was tried and REVERTED (#416, 2026-07-30): it was chosen
	// against the Mac OS 9.2.1 INSTALLER CD, whose minimal System ships no Mouse control
	// panel, and where captured motion behaved badly for reasons that had nothing to do
	// with gain. On a full 9.2.2 install the pointer is good at Mac OS's own default
	// tracking, so a high multiplier is compensation for an environment rather than a
	// sensible default. Raising this masks the real variable; leave it at 150 and let
	// users tune it.
	PrefsAddInt32("mousegrabscale", 150);
	PrefsAddString("mousebus", "auto");
	PrefsAddBool("usbmouse16bit", true);
	PrefsAddBool("gamepad", true);
	// The host acceleration RAMP, distinct from the flat multiplier above. Default OFF:
	// hand-judged A/B at 150% found no perceptible difference with the hint confirmed
	// armed, so it does not earn being on by default. Exposed because it is the other
	// half of "how fast is the pointer" and users ask for it by name.
	PrefsAddBool("mousegrabramp", false);
	// Edge release (#430), modelled on Parallels' "mouse pointer sticks at window
	// edges". Default ON: the complaint this answers is that a captured pointer can
	// only be given back through a hotkey nobody discovers, which is not how any
	// other window on a Mac behaves.
	//
	// These two numbers encode a FEELING, and the asymmetry in it is deliberate:
	// failing to release is a minor annoyance (Ctrl-F5 still works), while
	// releasing unasked takes the pointer away mid-task. So they are set on the
	// safe side -- 250ms of stickiness, then 80px of push, which with the drain in
	// edge_release.h means a sustained 200 units/s. Measured hand tremor at a
	// rested edge is 62-125 units/s; a deliberate shove is several times 200.
	//
	// Lowering either narrows that margin against a resting hand. Raising either
	// only makes the gesture harder to trigger, which is the safe direction.
	// Hand-verified 2026-08-01 on Mac OS 9.2.1; a gesture has no instrument, so
	// any change here needs a hand test rather than a green suite.
	PrefsAddBool("mouseedgerelease", true);
	PrefsAddInt32("mouseedgedwell", 250);
	PrefsAddInt32("mouseedgepush", 80);
	// 0 = "use the device model's own autopoll_rate" (~91Hz). A nonzero value can
	// only SLOW polling: it is clamped to the device rate so it can never overclock
	// the emulated ADB bus (R4/#124). See MACHINE-LAYER-PLAN 2h.
	PrefsAddInt32("adbpollhz", 0);
	// Keep standalone and pre-#632 profiles on their established fixed-desktop,
	// boot-size-capped contract. A frontend may opt a newly created VM into the
	// independent resize and full-mode-list policies (#632/#634).
	PrefsAddBool("dynamic_resize", false);
	PrefsAddBool("seamless", false);
	PrefsAddString("video_mode_list", "legacy");

#ifdef __APPLE__
	PrefsAddBool("swap_opt_cmd", false);
#else
	PrefsAddBool("swap_opt_cmd", true);
#endif
}
