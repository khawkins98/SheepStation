#include "Processes.r"

/* Lightweight Appearance Manager window + self-copy into Control Panels / Apple Menu. */
resource 'SIZE' (-1) {
    reserved, acceptSuspendResumeEvents, reserved, canBackground,
    needsActivateOnFGSwitch, backgroundAndForeground, dontGetFrontClicks,
    ignoreChildDiedEvents, is32BitCompatible, isHighLevelEventAware,
    onlyLocalHLEvents, notStationeryAware, dontUseTextEditServices,
    reserved, reserved, reserved,
    768 * 1024,
    512 * 1024
};

#include "icons/sheepstation_settings_icon.r"
