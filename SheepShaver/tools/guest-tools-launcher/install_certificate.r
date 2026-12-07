#include "Processes.r"

/* Small heap: searches the catalog, shows StandardAlert prompts, and sends Apple events.
 * canBackground is enabled so the "Both" flow can yield via WaitNextEvent while Netscape
 * comes to the front and opens its certificate dialog before launching Internet Explorer 5. */
resource 'SIZE' (-1) {
    reserved, acceptSuspendResumeEvents, reserved, canBackground,
    needsActivateOnFGSwitch, backgroundAndForeground, dontGetFrontClicks,
    ignoreChildDiedEvents, is32BitCompatible, isHighLevelEventAware,
    onlyLocalHLEvents, notStationeryAware, dontUseTextEditServices,
    reserved, reserved, reserved,
    512 * 1024,
    512 * 1024
};

#include "icons/install_certificate_icon.r"
