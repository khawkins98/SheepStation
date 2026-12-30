#include "Processes.r"
#include "Dialogs.r"

resource 'SIZE' (-1) {
    reserved, acceptSuspendResumeEvents, reserved, canBackground,
    needsActivateOnFGSwitch, backgroundAndForeground, dontGetFrontClicks,
    ignoreChildDiedEvents, is32BitCompatible, isHighLevelEventAware,
    onlyLocalHLEvents, notStationeryAware, dontUseTextEditServices,
    reserved, reserved, reserved,
    2048 * 1024,
    2048 * 1024
};

resource 'DITL' (128, purgeable) {
    {
        {64, 220, 84, 288},
        Button {
            enabled,
            "OK"
        },
        {16, 20, 52, 288},
        StaticText {
            disabled,
            "Watchdog Modal Check: intentional pause."
        }
    }
};

resource 'ALRT' (128, purgeable) {
    {120, 160, 220, 468},
    128,
    {
        OK, visible, sound1,
        OK, visible, sound1,
        OK, visible, sound1,
        OK, visible, sound1
    },
    alertPositionMainScreen
};
