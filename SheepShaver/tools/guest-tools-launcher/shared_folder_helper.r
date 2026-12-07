#include "Processes.r"

/* Small heap: scans mounted volumes, shows StandardAlert dialogs, and optionally writes
 * one alias file or sends one Apple event to the Finder. */
resource 'SIZE' (-1) {
    reserved, acceptSuspendResumeEvents, reserved, cannotBackground,
    needsActivateOnFGSwitch, backgroundAndForeground, dontGetFrontClicks,
    ignoreChildDiedEvents, is32BitCompatible, isHighLevelEventAware,
    onlyLocalHLEvents, notStationeryAware, dontUseTextEditServices,
    reserved, reserved, reserved,
    512 * 1024,
    512 * 1024
};

#include "icons/shared_folder_helper_icon.r"
