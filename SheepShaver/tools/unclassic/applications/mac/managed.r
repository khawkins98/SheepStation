#define ABOUT_LABEL "About Unclassic..."
#include "web.r"

// Share Apple and File with the browser. The menu IDs are distinct so
// Calculator shortcuts can never resolve to the browser's Edit commands.
resource 'MENU' (132) {
    132, textMenuProc, allEnabled, enabled, "Calculator",
    { "Clear", noIcon, "K", noMark, plain;
      "Refresh", noIcon, "R", noMark, plain; }
};
resource 'MBAR' (132) { { 128, 129, 132 }; };
