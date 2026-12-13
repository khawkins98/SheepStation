#include "Menus.r"
data 'UTok' (128) { "UCPIN0123456789A" };
resource 'MENU' (128) {
    128, textMenuProc, allEnabled, enabled, apple,
    { "About Linux Notes...", noIcon, noKey, noMark, plain;
      "-", noIcon, noKey, noMark, plain; }
};
resource 'MENU' (129) {
    129, textMenuProc, allEnabled, enabled, "File",
    { "Open by Name...", noIcon, "O", noMark, plain;
      "Save", noIcon, "S", noMark, plain;
      "Save As...", noIcon, noKey, noMark, plain;
      "Close", noIcon, "W", noMark, plain;
      "-", noIcon, noKey, noMark, plain;
      "Quit", noIcon, "Q", noMark, plain; }
};
resource 'MENU' (130) {
    130, textMenuProc, allEnabled, enabled, "Window",
    { "First Note", noIcon, "1", noMark, plain;
      "Second Note", noIcon, "2", noMark, plain;
      "Reconnect", noIcon, "R", noMark, plain; }
};
resource 'MBAR' (128) { { 128, 129, 130 }; };
