#include "Processes.r"

/* Lightweight Appearance Manager floating dock bar + self-copy installer. */
resource 'SIZE' (-1) {
    reserved, acceptSuspendResumeEvents, reserved, canBackground,
    needsActivateOnFGSwitch, backgroundAndForeground, dontGetFrontClicks,
    ignoreChildDiedEvents, is32BitCompatible, isHighLevelEventAware,
    onlyLocalHLEvents, notStationeryAware, dontUseTextEditServices,
    reserved, reserved, reserved,
    768 * 1024,
    512 * 1024
};

#include "icons/sheepstation_dock_icon.r"
