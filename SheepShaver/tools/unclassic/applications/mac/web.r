#include "Menus.r"

resource 'MENU' (128) {
    128, textMenuProc, allEnabled, enabled, apple,
    { "About Unclassic Web...", noIcon, noKey, noMark, plain;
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
      "Reload Page", noIcon, "L", noMark, plain;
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
