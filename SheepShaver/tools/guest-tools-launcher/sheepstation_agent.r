#include "Processes.r"

/* Background-only SheepStation Guest Agent ('NSGA'). Keeps the process out of the
 * Application Switcher, with no menu bar or windows, while running WaitNextEvent
 * and Apple Events in a genuine Process Manager context. */
resource 'SIZE' (-1) {
    reserved, acceptSuspendResumeEvents, reserved, canBackground,
    doesActivateOnFGSwitch, onlyBackground, dontGetFrontClicks,
    ignoreChildDiedEvents, is32BitCompatible, isHighLevelEventAware,
    onlyLocalHLEvents, notStationeryAware, dontUseTextEditServices,
    reserved, reserved, reserved,
    2048 * 1024,
    2048 * 1024
};

#include "icons/sheepstation_agent_icon.r"
