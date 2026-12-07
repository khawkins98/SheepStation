#include "Processes.r"

/* Small heap: reads one tiny text file, shows StandardAlert dialogs, and calls ReadLocation /
 * WriteLocation. canBackground stays off; it quits as soon as the user finishes. */
resource 'SIZE' (-1) {
    reserved, acceptSuspendResumeEvents, reserved, cannotBackground,
    needsActivateOnFGSwitch, backgroundAndForeground, dontGetFrontClicks,
    ignoreChildDiedEvents, is32BitCompatible, isHighLevelEventAware,
    onlyLocalHLEvents, notStationeryAware, dontUseTextEditServices,
    reserved, reserved, reserved,
    512 * 1024,
    512 * 1024
};

#include "icons/set_time_zone_icon.r"
