#define ABOUT_LABEL "About UnClassic..."
#include "web.r"

// Share Apple and File with the browser. The menu IDs are distinct so
// Calculator shortcuts can never resolve to the browser's Edit commands.
resource 'MENU' (132) {
    132, textMenuProc, allEnabled, enabled, "Calculator",
    { "Clear", noIcon, "K", noMark, plain;
      "Refresh", noIcon, "R", noMark, plain; }
};
resource 'MBAR' (132) { { 128, 129, 132 }; };

// Match the isolated editor's command positions. The disconnect action
// retires one channel. It cannot discard the shared VM or its siblings.
resource 'MENU' (133) {
    133, textMenuProc, allEnabled, enabled, "File",
    { "New", noIcon, "N", noMark, plain;
      "New Window", noIcon, noKey, noMark, plain;
      "Open...", noIcon, "O", noMark, plain;
      "-", noIcon, noKey, noMark, plain;
      "Save", noIcon, "S", noMark, plain;
      "Save As...", noIcon, noKey, noMark, plain;
      "-", noIcon, noKey, noMark, plain;
      "Close Document", noIcon, "W", noMark, plain;
      "Quit", noIcon, "Q", noMark, plain;
      "-", noIcon, noKey, noMark, plain;
      "Disconnect...", noIcon, noKey, noMark, plain;
      "-", noIcon, noKey, noMark, plain;
      "Open Volume Sharing...", noIcon, noKey, noMark, plain; }
};
resource 'MENU' (134) {
    134, textMenuProc, allEnabled, enabled, "Edit",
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
resource 'MBAR' (133) { { 128, 133, 134 }; };
