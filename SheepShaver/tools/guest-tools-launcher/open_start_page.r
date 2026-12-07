#include "Processes.r"

/* Small heap: locates Start Page.html beside itself, searches Desktop DB and catalog for
 * Netscape or IE5, optionally prompts once, and sends an Open Documents Apple event. */
resource 'SIZE' (-1) {
    reserved, acceptSuspendResumeEvents, reserved, cannotBackground,
    needsActivateOnFGSwitch, backgroundAndForeground, dontGetFrontClicks,
    ignoreChildDiedEvents, is32BitCompatible, isHighLevelEventAware,
    onlyLocalHLEvents, notStationeryAware, dontUseTextEditServices,
    reserved, reserved, reserved,
    512 * 1024,
    512 * 1024
};

#include "icons/open_start_page_icon.r"
