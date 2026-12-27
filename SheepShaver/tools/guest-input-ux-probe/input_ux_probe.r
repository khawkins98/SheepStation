#include "Types.r"
#include "Processes.r"

resource 'SIZE' (-1) {
    reserved, acceptSuspendResumeEvents, reserved, canBackground,
    doesActivateOnFGSwitch, backgroundAndForeground, dontGetFrontClicks,
    ignoreChildDiedEvents, is32BitCompatible, isHighLevelEventAware,
    onlyLocalHLEvents, notStationeryAware, dontUseTextEditServices,
    reserved, reserved, reserved,
    2048 * 1024,
    1024 * 1024
};

/* Standard modal alert (Alert(128, NULL)) for foreground capture-dismissal tests. */
resource 'ALRT' (128, purgeable) {
    {150, 140, 270, 500},
    128,
    {
        OK, visible, silent,
        OK, visible, silent,
        OK, visible, silent,
        OK, visible, silent
    },
    alertPositionMainScreen
};

resource 'DITL' (128, purgeable) {
    {
        {80, 260, 102, 340},
        Button { enabled, "OK" },
        {16, 20, 66, 340},
        StaticText { disabled, "InputUx Capture Alert: click OK once to resume motion." }
    }
};

/* Cancelable progress dialog for Command-period responsive-cancellation test. */
resource 'DLOG' (129, purgeable) {
    {150, 140, 260, 500},
    dBoxProc,
    visible,
    noGoAway,
    0,
    129,
    "Blocked Operation",
    noAutoCenter
};

resource 'DITL' (129, purgeable) {
    {
        {72, 260, 94, 340},
        Button { enabled, "Cancel" },
        {16, 20, 62, 340},
        StaticText { disabled, "Blocked Operation Running (press Command-period to cancel)." }
    }
};
