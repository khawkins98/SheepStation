// Startup diagnostics after ROM identification and architecture selection.
#ifndef INACTIVE_PREFS_H
#define INACTIVE_PREFS_H

#include <cstdio>
#include <cstring>

#include "prefs.h"

inline void WarnInactivePrefs(FILE *out, bool mac_arm64, bool coherent_newworld, bool exact_v0228)
{
	if (!mac_arm64 || !coherent_newworld || !exact_v0228)
		return;

	// keyboardtype remains a compatibility ADB input. Serial and boot
	// settings below concern native devices only, not the legacy HLE path.
	static const struct { const char *name; const char *reason; } prefs[] = {
		{"altivec", "The ROM detects the G4 vector unit. This setting only supplies a missing Gestalt selector."},
		{"jit68k", "The legacy 68k dynamic recompiler switch is disabled."},
		{"jit", "For interpreter diagnostics use NS_USE_JIT=0 with NS_M18_GUEST_VM_OFF=1."},
		{"ignoresegv", "NewWorld handles memory faults through its machine layer."},
		{"gfxaccel", "The legacy QuickDraw acceleration driver is not installed."},
		{"bootdrive", "Select the native boot medium through the launcher."},
		{"bootdriver", "Select the native boot medium through the launcher."},
		{"seriala", "The native SCC does not route output to the legacy host serial device."},
		{"serialb", "The native SCC does not route output to the legacy host serial device."},
		{"noclipconversion", "The macOS clipboard backend does not use this conversion switch."},
		{"dsp", "The macOS audio backend does not use an OSS device path."},
		{"mixer", "The macOS audio backend does not use an OSS mixer path."},
	};
	for (const auto &pref : prefs) {
		// The shipped product profile contains bootdriver -62. Only a CLI
		// override of that same value is distinguishable from the template.
		bool template_value = !strcmp(pref.name, "bootdriver") && PrefsFindInt32("bootdriver") == -62;
		if (PrefsSelectedForStartup(pref.name, template_value))
			fprintf(out, "[PREFS] %s is inactive on macOS arm64 NewWorld v02.28. %s\n", pref.name, pref.reason);
	}
}
#endif
