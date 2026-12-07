#include "Processes.r"

/* Setup Guest Tools stays open while launching child tools and polling/yielding via
 * WaitNextEvent, so canBackground and acceptSuspendResumeEvents are enabled with a 1 MiB heap. */
resource 'SIZE' (-1) {
    reserved, acceptSuspendResumeEvents, reserved, canBackground,
    needsActivateOnFGSwitch, backgroundAndForeground, dontGetFrontClicks,
    ignoreChildDiedEvents, is32BitCompatible, isHighLevelEventAware,
    onlyLocalHLEvents, notStationeryAware, dontUseTextEditServices,
    reserved, reserved, reserved,
    1024 * 1024,
    1024 * 1024
};

#include "icons/setup_guest_tools_icon.r"
