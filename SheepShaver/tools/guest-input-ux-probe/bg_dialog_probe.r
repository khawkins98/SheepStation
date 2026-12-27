#include "Types.r"
#include "Processes.r"

resource 'SIZE' (-1) {
    reserved, acceptSuspendResumeEvents, reserved, canBackground,
    doesActivateOnFGSwitch, backgroundAndForeground, dontGetFrontClicks,
    ignoreChildDiedEvents, is32BitCompatible, isHighLevelEventAware,
    onlyLocalHLEvents, notStationeryAware, dontUseTextEditServices,
    reserved, reserved, reserved,
    1024 * 1024,
    512 * 1024
};

/* Background dialog window kept open behind the foreground InputUxProbe app. */
resource 'DLOG' (128, purgeable) {
    {260, 60, 370, 380},
    movableDBoxProc,
    visible,
    noGoAway,
    0,
    128,
    "BgDialogAlert",
    noAutoCenter
};

resource 'DITL' (128, purgeable) {
    {
        {72, 220, 94, 300},
        Button { enabled, "OK" },
        {16, 20, 62, 300},
        StaticText { disabled, "Background Dialog Control: must stay untouched." }
    }
};
