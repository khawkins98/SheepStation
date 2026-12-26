#include "Processes.r"

/* RetroCarbonAPPL.r provides 'cfrg' (0) and 'carb' (0); only bump SIZE here. */
resource 'SIZE' (-1) {
    reserved, acceptSuspendResumeEvents, reserved, canBackground,
    doesActivateOnFGSwitch, backgroundAndForeground, dontGetFrontClicks,
    ignoreChildDiedEvents, is32BitCompatible, isHighLevelEventAware,
    onlyLocalHLEvents, notStationeryAware, dontUseTextEditServices,
    reserved, reserved, reserved,
    8192 * 1024,
    4096 * 1024
};
