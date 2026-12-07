#include "ati_pm4_host_platform_macos.h"

const char *AtiPM4OpenGLRendererName(void) { return "cpu"; }
bool AtiPM4OpenGLRendererAvailable(void) { return false; }
AtiPM4HostPreflightOutcome AtiPM4OpenGLPreflight(
	const AtiPM4HostRenderRequest *, AtiPM4HostFallbackReason *reason)
{
	if (reason != NULL) *reason = ATI_PM4_HOST_FALLBACK_UNAVAILABLE;
	return ATI_PM4_HOST_PREFLIGHT_FALLBACK;
}
AtiPM4HostRenderOutcome AtiPM4OpenGLRender(
	const AtiPM4HostRenderRequest *, AtiPM4HostFallbackReason *reason)
{
	if (reason != NULL) *reason = ATI_PM4_HOST_FALLBACK_UNAVAILABLE;
	return ATI_PM4_HOST_RENDER_FALLBACK;
}
void AtiPM4OpenGLShutdownForTest(void) {}
void AtiPM4OpenGLSetSetupFailureForTest(bool) {}
