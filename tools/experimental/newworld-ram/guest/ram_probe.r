#include "Types.r"
/* Per-trial resource sizes are part of the prepared artifact identity.
 * They are hypotheses until actual guest heap availability is measured. */
#ifndef RAM_PROBE_PREFERRED_MIB
#error RAM_PROBE_PREFERRED_MIB must be explicitly selected
#endif
#ifndef RAM_PROBE_MINIMUM_MIB
#error RAM_PROBE_MINIMUM_MIB must be explicitly selected
#endif
#if RAM_PROBE_MINIMUM_MIB < 1 || RAM_PROBE_PREFERRED_MIB < RAM_PROBE_MINIMUM_MIB
#error invalid RAM probe heap bounds
#endif
resource 'SIZE' (-1) {
    reserved, ignoreSuspendResumeEvents, reserved, cannotBackground,
    needsActivateOnFGSwitch, backgroundAndForeground, dontGetFrontClicks,
    ignoreChildDiedEvents, is32BitCompatible, notHighLevelEventAware,
    onlyLocalHLEvents, notStationeryAware, dontUseTextEditServices,
    reserved, reserved, reserved,
    RAM_PROBE_PREFERRED_MIB * 1024 * 1024,
    RAM_PROBE_MINIMUM_MIB * 1024 * 1024
};
