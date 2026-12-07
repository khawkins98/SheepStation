#include "Processes.r"

/* Small heap: probes 10.0.2.2:4430 via URLAccessLib, queries Open Transport interface info,
 * shows one summary alert, and optionally asks the Finder to open TCP/IP. */
resource 'SIZE' (-1) {
    reserved, acceptSuspendResumeEvents, reserved, cannotBackground,
    needsActivateOnFGSwitch, backgroundAndForeground, dontGetFrontClicks,
    ignoreChildDiedEvents, is32BitCompatible, isHighLevelEventAware,
    onlyLocalHLEvents, notStationeryAware, dontUseTextEditServices,
    reserved, reserved, reserved,
    512 * 1024,
    512 * 1024
};

#include "icons/network_check_icon.r"
