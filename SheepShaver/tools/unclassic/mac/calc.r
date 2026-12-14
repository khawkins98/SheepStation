#include "Menus.r"

resource 'MENU' (128) {
    128, textMenuProc, allEnabled, enabled, apple,
    { "About UnClassic Calculator...", noIcon, noKey, noMark, plain;
      "-", noIcon, noKey, noMark, plain; }
};
resource 'MENU' (129) {
    129, textMenuProc, allEnabled, enabled, "File",
    { "Quit", noIcon, "Q", noMark, plain; }
};
resource 'MENU' (130) {
    130, textMenuProc, allEnabled, enabled, "Calculator",
    { "Clear", noIcon, "K", noMark, plain;
      "Refresh", noIcon, "R", noMark, plain; }
};
resource 'MBAR' (128) { { 128, 129, 130 }; };
