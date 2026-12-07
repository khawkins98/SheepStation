#include "ati_pm4_host_platform_macos.h"

static void unavailable(AtiPM4HostFallbackReason *reason)
{
	if (reason != NULL)
		*reason = ATI_PM4_HOST_FALLBACK_UNAVAILABLE;
}

const char *AtiPM4HostPlatformRendererName(AtiPM4HostBackend backend)
{
	if ((backend == ATI_PM4_HOST_BACKEND_AUTO ||
	     backend == ATI_PM4_HOST_BACKEND_METAL) &&
	    AtiPM4MetalRendererAvailable())
		return AtiPM4MetalRendererName();
	if (backend == ATI_PM4_HOST_BACKEND_OPENGL &&
	    AtiPM4OpenGLRendererAvailable())
		return AtiPM4OpenGLRendererName();
	return "none";
}

bool AtiPM4HostPlatformRendererAvailable(AtiPM4HostBackend backend)
{
	if (backend == ATI_PM4_HOST_BACKEND_AUTO ||
	    backend == ATI_PM4_HOST_BACKEND_METAL)
		return AtiPM4MetalRendererAvailable();
	if (backend == ATI_PM4_HOST_BACKEND_OPENGL)
		return AtiPM4OpenGLRendererAvailable();
	return false;
}

bool AtiPM4HostPlatformDeferredQueueSupported(AtiPM4HostBackend backend)
{
	return (backend == ATI_PM4_HOST_BACKEND_AUTO ||
	        backend == ATI_PM4_HOST_BACKEND_METAL) &&
	       AtiPM4MetalDeferredQueueSupported();
}

AtiPM4HostPreflightOutcome AtiPM4HostPlatformPreflight(
	AtiPM4HostBackend backend, const AtiPM4HostRenderRequest *request,
	AtiPM4HostFallbackReason *reason)
{
	if (backend == ATI_PM4_HOST_BACKEND_AUTO ||
	    backend == ATI_PM4_HOST_BACKEND_METAL)
		return AtiPM4MetalPreflight(request, reason);
	if (backend == ATI_PM4_HOST_BACKEND_OPENGL)
		return AtiPM4OpenGLPreflight(request, reason);
	unavailable(reason);
	return ATI_PM4_HOST_PREFLIGHT_FALLBACK;
}

AtiPM4HostRenderOutcome AtiPM4HostPlatformRender(
	AtiPM4HostBackend backend, const AtiPM4HostRenderRequest *request,
	AtiPM4HostFallbackReason *reason)
{
	if (backend == ATI_PM4_HOST_BACKEND_AUTO ||
	    backend == ATI_PM4_HOST_BACKEND_METAL)
		return AtiPM4MetalRender(request, reason);
	if (backend == ATI_PM4_HOST_BACKEND_OPENGL)
		return AtiPM4OpenGLRender(request, reason);
	unavailable(reason);
	return ATI_PM4_HOST_RENDER_FALLBACK;
}

AtiPM4HostRenderOutcome AtiPM4HostPlatformRenderBatch(
	AtiPM4HostBackend backend, const AtiPM4HostRenderRequest *const *requests,
	size_t count, AtiPM4HostFallbackReason *reason)
{
	if (backend == ATI_PM4_HOST_BACKEND_AUTO ||
	    backend == ATI_PM4_HOST_BACKEND_METAL)
		return AtiPM4MetalRenderBatch(requests, count, reason);
	unavailable(reason);
	return ATI_PM4_HOST_RENDER_FALLBACK;
}

AtiPM4HostRenderOutcome AtiPM4HostPlatformRenderCommands(
	AtiPM4HostBackend backend, const AtiPM4HostCommand *commands, size_t count,
	AtiPM4HostFallbackReason *reason)
{
	if (backend == ATI_PM4_HOST_BACKEND_AUTO ||
	    backend == ATI_PM4_HOST_BACKEND_METAL)
		return AtiPM4MetalRenderCommands(commands, count, reason);
	unavailable(reason);
	return ATI_PM4_HOST_RENDER_FALLBACK;
}

AtiPM4HostSubmitOutcome AtiPM4HostPlatformSubmitCommands(
	AtiPM4HostBackend backend, const AtiPM4HostCommand *commands, size_t count,
	AtiPM4HostFallbackReason *reason)
{
	if (backend == ATI_PM4_HOST_BACKEND_AUTO ||
	    backend == ATI_PM4_HOST_BACKEND_METAL)
		return AtiPM4MetalSubmitCommands(commands, count, reason);
	unavailable(reason);
	return ATI_PM4_HOST_SUBMIT_FALLBACK;
}

AtiPM4HostSubmitOutcome AtiPM4HostPlatformAppendCommands(
	AtiPM4HostBackend backend, const AtiPM4HostCommand *commands, size_t count,
	AtiPM4HostFallbackReason *reason)
{
	if (backend == ATI_PM4_HOST_BACKEND_AUTO ||
	    backend == ATI_PM4_HOST_BACKEND_METAL)
		return AtiPM4MetalAppendCommands(commands, count, reason);
	unavailable(reason);
	return ATI_PM4_HOST_SUBMIT_FALLBACK;
}

AtiPM4HostRenderOutcome AtiPM4HostPlatformRetireCommands(
	AtiPM4HostFallbackReason *reason)
{
	return AtiPM4MetalRetireCommands(reason);
}

bool AtiPM4HostPlatformReset(AtiPM4HostBackend backend)
{
	if (backend == ATI_PM4_HOST_BACKEND_AUTO ||
	    backend == ATI_PM4_HOST_BACKEND_METAL)
		return AtiPM4MetalReset();
	if (backend == ATI_PM4_HOST_BACKEND_OPENGL)
		return AtiPM4OpenGLReset();
	return true;
}

void AtiPM4HostPlatformShutdown(void)
{
	AtiPM4MetalShutdown();
	AtiPM4OpenGLShutdownForTest();
}
