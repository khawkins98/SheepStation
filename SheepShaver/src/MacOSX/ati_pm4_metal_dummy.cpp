#include "ati_pm4_host_platform_macos.h"

static void unavailable(AtiPM4HostFallbackReason *reason)
{
	if (reason != NULL) *reason = ATI_PM4_HOST_FALLBACK_UNAVAILABLE;
}

const char *AtiPM4MetalRendererName(void) { return "cpu"; }
bool AtiPM4MetalRendererAvailable(void) { return false; }
bool AtiPM4MetalDeferredQueueSupported(void) { return false; }
AtiPM4HostPreflightOutcome AtiPM4MetalPreflight(
	const AtiPM4HostRenderRequest *, AtiPM4HostFallbackReason *reason)
{
	unavailable(reason); return ATI_PM4_HOST_PREFLIGHT_FALLBACK;
}
AtiPM4HostRenderOutcome AtiPM4MetalRender(
	const AtiPM4HostRenderRequest *, AtiPM4HostFallbackReason *reason)
{
	unavailable(reason); return ATI_PM4_HOST_RENDER_FALLBACK;
}
AtiPM4HostRenderOutcome AtiPM4MetalRenderBatch(
	const AtiPM4HostRenderRequest *const *, size_t, AtiPM4HostFallbackReason *reason)
{
	unavailable(reason); return ATI_PM4_HOST_RENDER_FALLBACK;
}
AtiPM4HostRenderOutcome AtiPM4MetalRenderCommands(
	const AtiPM4HostCommand *, size_t, AtiPM4HostFallbackReason *reason)
{
	unavailable(reason); return ATI_PM4_HOST_RENDER_FALLBACK;
}
AtiPM4HostSubmitOutcome AtiPM4MetalSubmitCommands(
	const AtiPM4HostCommand *, size_t, AtiPM4HostFallbackReason *reason)
{
	unavailable(reason); return ATI_PM4_HOST_SUBMIT_FALLBACK;
}
AtiPM4HostSubmitOutcome AtiPM4MetalAppendCommands(
	const AtiPM4HostCommand *, size_t, AtiPM4HostFallbackReason *reason)
{
	unavailable(reason); return ATI_PM4_HOST_SUBMIT_FALLBACK;
}
AtiPM4HostRenderOutcome AtiPM4MetalRetireCommands(
	AtiPM4HostFallbackReason *reason)
{
	unavailable(reason); return ATI_PM4_HOST_RENDER_FALLBACK;
}
