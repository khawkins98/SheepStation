#include "Processes.r"

/* Small read-only diagnostic app: gathers Gestalt, display, OT, volume and PRAM location
 * info, writes one text file on the Desktop, and exits after user confirmation. */
resource 'SIZE' (-1) {
    reserved, acceptSuspendResumeEvents, reserved, cannotBackground,
    needsActivateOnFGSwitch, backgroundAndForeground, dontGetFrontClicks,
    ignoreChildDiedEvents, is32BitCompatible, isHighLevelEventAware,
    onlyLocalHLEvents, notStationeryAware, dontUseTextEditServices,
    reserved, reserved, reserved,
    768 * 1024,
    512 * 1024
};

#include "icons/guest_system_report_icon.r"
