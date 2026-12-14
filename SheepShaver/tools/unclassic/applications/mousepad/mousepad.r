#ifndef ABOUT_LABEL
#define ABOUT_LABEL "About Mousepad..."
#define QUIT_LABEL "Quit Mousepad"
#endif
#include "Menus.r"

resource 'MENU' (128) {
    128, textMenuProc, allEnabled, enabled, apple,
    { ABOUT_LABEL, noIcon, noKey, noMark, plain;
      "-", noIcon, noKey, noMark, plain; }
};
resource 'MENU' (129) {
    129, textMenuProc, allEnabled, enabled, "File",
    { "New", noIcon, "N", noMark, plain;
      "New Window", noIcon, noKey, noMark, plain;
      "Open...", noIcon, "O", noMark, plain;
      "-", noIcon, noKey, noMark, plain;
      "Save", noIcon, "S", noMark, plain;
      "Save As...", noIcon, noKey, noMark, plain;
      "-", noIcon, noKey, noMark, plain;
      "Close Document", noIcon, "W", noMark, plain;
      QUIT_LABEL, noIcon, "Q", noMark, plain;
      "-", noIcon, noKey, noMark, plain;
      "Discard Linux Session...", noIcon, noKey, noMark, plain; }
};
resource 'MENU' (130) {
    130, textMenuProc, allEnabled, enabled, "Edit",
    { "Undo", noIcon, "Z", noMark, plain;
      "-", noIcon, noKey, noMark, plain;
      "Cut", noIcon, "X", noMark, plain;
      "Copy", noIcon, "C", noMark, plain;
      "Paste", noIcon, "V", noMark, plain;
      "Select All", noIcon, "A", noMark, plain;
      "-", noIcon, noKey, noMark, plain;
      "Find...", noIcon, "F", noMark, plain;
      "-", noIcon, noKey, noMark, plain;
      "Refresh Image", noIcon, "R", noMark, plain; }
};
resource 'MBAR' (128) { { 128, 129, 130 }; };
#include "Processes.r"

resource 'SIZE' (-1) {
    reserved, acceptSuspendResumeEvents, reserved, canBackground,
    needsActivateOnFGSwitch, backgroundAndForeground, dontGetFrontClicks,
    ignoreChildDiedEvents, is32BitCompatible, isHighLevelEventAware,
    onlyLocalHLEvents, notStationeryAware, dontUseTextEditServices,
    reserved, reserved, reserved,
    6144 * 1024,
    6144 * 1024
};
