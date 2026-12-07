#include "ati_pm4_host_renderer.h"

const char *AtiPM4HostPlatformRendererName(AtiPM4HostBackend)
{
	return "none";
}

bool AtiPM4HostPlatformRendererAvailable(AtiPM4HostBackend)
{
	return false;
}

bool AtiPM4HostPlatformDeferredQueueSupported(AtiPM4HostBackend)
{
	return false;
}

AtiPM4HostRenderOutcome AtiPM4HostPlatformRender(
	AtiPM4HostBackend, const AtiPM4HostRenderRequest *,
	AtiPM4HostFallbackReason *reason)
{
	/* A configured backend is optional. Returning before any write preserves the
	 * CPU renderer as the complete Linux/other-host implementation. */
	if (reason != NULL)
		*reason = ATI_PM4_HOST_FALLBACK_UNAVAILABLE;
	return ATI_PM4_HOST_RENDER_FALLBACK;
}

AtiPM4HostRenderOutcome AtiPM4HostPlatformRenderBatch(
	AtiPM4HostBackend, const AtiPM4HostRenderRequest *const *, size_t,
	AtiPM4HostFallbackReason *reason)
{
	/* Combined submission is no more available than single-draw rendering on
	 * this host. Do not let a queue turn Linux into a partial GPU backend. */
	if (reason != NULL)
		*reason = ATI_PM4_HOST_FALLBACK_UNAVAILABLE;
	return ATI_PM4_HOST_RENDER_FALLBACK;
}

AtiPM4HostRenderOutcome AtiPM4HostPlatformRenderCommands(
	AtiPM4HostBackend, const AtiPM4HostCommand *, size_t,
	AtiPM4HostFallbackReason *reason)
{
	/* A heterogeneous queue is deliberately unavailable here too. Linux and
	 * other dummy-platform hosts keep the complete synchronous CPU ordering. */
	if (reason != NULL)
		*reason = ATI_PM4_HOST_FALLBACK_UNAVAILABLE;
	return ATI_PM4_HOST_RENDER_FALLBACK;
}

AtiPM4HostSubmitOutcome AtiPM4HostPlatformSubmitCommands(
	AtiPM4HostBackend, const AtiPM4HostCommand *, size_t,
	AtiPM4HostFallbackReason *reason)
{
	if (reason != NULL)
		*reason = ATI_PM4_HOST_FALLBACK_UNAVAILABLE;
	return ATI_PM4_HOST_SUBMIT_FALLBACK;
}

AtiPM4HostSubmitOutcome AtiPM4HostPlatformAppendCommands(
	AtiPM4HostBackend, const AtiPM4HostCommand *, size_t,
	AtiPM4HostFallbackReason *reason)
{
	if (reason != NULL)
		*reason = ATI_PM4_HOST_FALLBACK_UNAVAILABLE;
	return ATI_PM4_HOST_SUBMIT_FALLBACK;
}

AtiPM4HostRenderOutcome AtiPM4HostPlatformRetireCommands(
	AtiPM4HostFallbackReason *reason)
{
	if (reason != NULL)
		*reason = ATI_PM4_HOST_FALLBACK_UNAVAILABLE;
	return ATI_PM4_HOST_RENDER_FALLBACK;
}

AtiPM4HostPreflightOutcome AtiPM4HostPlatformPreflight(
	AtiPM4HostBackend, const AtiPM4HostRenderRequest *,
	AtiPM4HostFallbackReason *reason)
{
	/* Structural admission never makes a non-Metal build pretend that deferred
	 * host completion exists; Linux remains synchronously CPU-authoritative. */
	if (reason != NULL)
		*reason = ATI_PM4_HOST_FALLBACK_UNAVAILABLE;
	return ATI_PM4_HOST_PREFLIGHT_FALLBACK;
}

bool AtiPM4HostPlatformReset(AtiPM4HostBackend)
{
	return true;
}

void AtiPM4HostPlatformShutdown(void) {}
