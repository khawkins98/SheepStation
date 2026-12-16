#include "Menus.r"
resource 'MENU' (128) {
    128, textMenuProc, allEnabled, enabled, apple,
    { "About Software Center...", noIcon, noKey, noMark, plain;
      "-", noIcon, noKey, noMark, plain; }
};
resource 'MENU' (129) {
    129, textMenuProc, allEnabled, enabled, "File",
    { "Close", noIcon, "W", noMark, plain;
      "-", noIcon, noKey, noMark, plain;
      "Open", noIcon, "O", noMark, plain;
      "Manage", noIcon, "K", noMark, plain;
      "Cancel Trial", noIcon, noKey, noMark, plain;
      "-", noIcon, noKey, noMark, plain;
      "Quit", noIcon, "Q", noMark, plain; }
};
resource 'MENU' (130) {
    130, textMenuProc, allEnabled, enabled, "Edit",
    { "Undo Changes", noIcon, "Z", noMark, plain;
      "-", noIcon, noKey, noMark, plain;
      "Find Package...", noIcon, "F", noMark, plain;
      "Select All", noIcon, "A", noMark, plain; }
};
resource 'MENU' (131) {
    131, textMenuProc, allEnabled, enabled, "Category",
    { "All categories", noIcon, noKey, noMark, plain;
      "Ready to try", noIcon, noKey, noMark, plain;
      "Office", noIcon, noKey, noMark, plain;
      "Internet", noIcon, noKey, noMark, plain;
      "Graphics", noIcon, noKey, noMark, plain;
      "Multimedia", noIcon, noKey, noMark, plain;
      "Development", noIcon, noKey, noMark, plain;
      "Utilities", noIcon, noKey, noMark, plain;
      "Games", noIcon, noKey, noMark, plain; }
};
resource 'MENU' (132) {
    132, textMenuProc, allEnabled, enabled, "View",
    { "Featured", noIcon, "1", noMark, plain;
      "Browse", noIcon, "2", noMark, plain;
      "Installed", noIcon, "3", noMark, plain;
      "Packages", noIcon, "4", noMark, plain;
      "-", noIcon, noKey, noMark, plain;
      "Ready to Try", noIcon, "T", noMark, plain; }
};
resource 'MBAR' (128) { { 128, 129, 130, 132 }; };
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
