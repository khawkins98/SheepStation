#include "Menus.r"

resource 'MENU' (128) {
    128, textMenuProc, allEnabled, enabled, apple,
    { "About UnClassic TTY...", noIcon, noKey, noMark, plain;
      "-", noIcon, noKey, noMark, plain; }
};
resource 'MENU' (129) {
    129, textMenuProc, allEnabled, enabled, "File",
    { "Quit", noIcon, "Q", noMark, plain; }
};
resource 'MENU' (130) {
    130, textMenuProc, allEnabled, enabled, "Terminal",
    { "Clear Screen", noIcon, "K", noMark, plain;
      "Send Control-C", noIcon, ".", noMark, plain; }
};
resource 'MBAR' (128) { { 128, 129, 130 }; };
