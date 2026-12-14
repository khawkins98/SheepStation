#include "Menus.r"

#ifndef ABOUT_LABEL
#define ABOUT_LABEL "About UnClassic Web..."
#endif
resource 'MENU' (128) {
    128, textMenuProc, allEnabled, enabled, apple,
    { ABOUT_LABEL, noIcon, noKey, noMark, plain;
      "-", noIcon, noKey, noMark, plain; }
};
resource 'MENU' (129) {
    129, textMenuProc, allEnabled, enabled, "File",
    { "Quit", noIcon, "Q", noMark, plain; }
};
resource 'MENU' (130) {
    130, textMenuProc, allEnabled, enabled, "Navigate",
    { "Back", noIcon, "[", noMark, plain;
      "Forward", noIcon, "]", noMark, plain;
      "Home", noIcon, noKey, noMark, plain;
      "Reload Page", noIcon, "R", noMark, plain;
      "-", noIcon, noKey, noMark, plain;
      "Refresh Image", noIcon, noKey, noMark, plain;
      "Open Location", noIcon, "L", noMark, plain; }
};
resource 'MENU' (131) {
    131, textMenuProc, allEnabled, enabled, "Edit",
    { "Undo", noIcon, "Z", noMark, plain;
      "-", noIcon, noKey, noMark, plain;
      "Cut", noIcon, "X", noMark, plain;
      "Copy", noIcon, "C", noMark, plain;
      "Paste", noIcon, "V", noMark, plain;
      "Select All", noIcon, "A", noMark, plain;
      "-", noIcon, noKey, noMark, plain;
      "Find...", noIcon, "F", noMark, plain;
      "Find Next", noIcon, "G", noMark, plain; }
};
resource 'MBAR' (128) { { 128, 129, 131, 130 }; };
#include "Processes.r"

resource 'SIZE' (-1) {
    reserved, acceptSuspendResumeEvents, reserved, canBackground,
    needsActivateOnFGSwitch, backgroundAndForeground, dontGetFrontClicks,
    ignoreChildDiedEvents, is32BitCompatible, isHighLevelEventAware,
    onlyLocalHLEvents, notStationeryAware, dontUseTextEditServices,
    reserved, reserved, reserved,
    20480 * 1024,
    20480 * 1024
};
