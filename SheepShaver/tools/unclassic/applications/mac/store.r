#include "Menus.r"
resource 'MENU' (128) {
    128, textMenuProc, allEnabled, enabled, apple,
    { "About Software Center...", noIcon, noKey, noMark, plain;
      "-", noIcon, noKey, noMark, plain; }
};
resource 'MENU' (129) {
    129, textMenuProc, allEnabled, enabled, "File",
    { "Refresh Catalog", noIcon, "R", noMark, plain;
      "Update Shortcuts", noIcon, "U", noMark, plain;
      "-", noIcon, noKey, noMark, plain;
      "Close", noIcon, "W", noMark, plain;
      "-", noIcon, noKey, noMark, plain;
      "Quit", noIcon, "Q", noMark, plain; }
};
resource 'MBAR' (128) { { 128, 129 }; };
#include "Processes.r"
resource 'SIZE' (-1) {
    reserved, acceptSuspendResumeEvents, reserved, canBackground,
    needsActivateOnFGSwitch, backgroundAndForeground, dontGetFrontClicks,
    ignoreChildDiedEvents, is32BitCompatible, isHighLevelEventAware,
    onlyLocalHLEvents, notStationeryAware, dontUseTextEditServices,
    reserved, reserved, reserved,
    8 * 1024 * 1024,
    8 * 1024 * 1024
};
#include "store_icon.r"
