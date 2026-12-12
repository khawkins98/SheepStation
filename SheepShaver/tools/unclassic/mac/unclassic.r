#include "Menus.r"

resource 'MENU' (128) {
    128, textMenuProc, allEnabled, enabled, apple,
    { "About Unclassic...", noIcon, noKey, noMark, plain;
      "-", noIcon, noKey, noMark, plain; }
};
resource 'MENU' (129) {
    129, textMenuProc, allEnabled, enabled, "File",
    { "Close", noIcon, "W", noMark, plain;
      "-", noIcon, noKey, noMark, plain;
      "Quit", noIcon, "Q", noMark, plain; }
};
resource 'MENU' (130) {
    130, textMenuProc, allEnabled, enabled, "Edit",
    { "Undo", noIcon, "Z", noMark, plain; }
};
resource 'MENU' (131) {
    131, textMenuProc, allEnabled, enabled, "Scene",
    { "Step", noIcon, "S", noMark, plain;
      "Invert", noIcon, "I", noMark, plain;
      "-", noIcon, noKey, noMark, plain;
      "Reset", noIcon, "R", noMark, plain; }
};
resource 'MENU' (132) {
    132, textMenuProc, allEnabled, enabled, "Window",
    { "Sunrise", noIcon, "1", noMark, plain;
      "Orbit", noIcon, "2", noMark, plain; }
};
resource 'MBAR' (128) { { 128, 129, 130, 131, 132 }; };
