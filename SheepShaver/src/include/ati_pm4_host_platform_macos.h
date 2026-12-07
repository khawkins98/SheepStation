#ifndef ATI_PM4_HOST_PLATFORM_MACOS_H
#define ATI_PM4_HOST_PLATFORM_MACOS_H

#include "ati_pm4_host_renderer.h"

const char *AtiPM4MetalRendererName(void);
bool AtiPM4MetalRendererAvailable(void);
bool AtiPM4MetalDeferredQueueSupported(void);
AtiPM4HostPreflightOutcome AtiPM4MetalPreflight(
	const AtiPM4HostRenderRequest *, AtiPM4HostFallbackReason *);
AtiPM4HostRenderOutcome AtiPM4MetalRender(
	const AtiPM4HostRenderRequest *, AtiPM4HostFallbackReason *);
AtiPM4HostRenderOutcome AtiPM4MetalRenderBatch(
	const AtiPM4HostRenderRequest *const *, size_t, AtiPM4HostFallbackReason *);
AtiPM4HostRenderOutcome AtiPM4MetalRenderCommands(
	const AtiPM4HostCommand *, size_t, AtiPM4HostFallbackReason *);
AtiPM4HostSubmitOutcome AtiPM4MetalSubmitCommands(
	const AtiPM4HostCommand *, size_t, AtiPM4HostFallbackReason *);
AtiPM4HostSubmitOutcome AtiPM4MetalAppendCommands(
	const AtiPM4HostCommand *, size_t, AtiPM4HostFallbackReason *);
AtiPM4HostRenderOutcome AtiPM4MetalRetireCommands(
	AtiPM4HostFallbackReason *);
bool AtiPM4MetalReset(void);
void AtiPM4MetalShutdown(void);

const char *AtiPM4OpenGLRendererName(void);
bool AtiPM4OpenGLRendererAvailable(void);
AtiPM4HostPreflightOutcome AtiPM4OpenGLPreflight(
	const AtiPM4HostRenderRequest *, AtiPM4HostFallbackReason *);
AtiPM4HostRenderOutcome AtiPM4OpenGLRender(
	const AtiPM4HostRenderRequest *, AtiPM4HostFallbackReason *);
/* Focused machine-test seams. Production teardown is registered with atexit;
 * exposing the same operation pins its idempotence without borrowing SDL. */
void AtiPM4OpenGLShutdownForTest(void);
bool AtiPM4OpenGLReset(void);
void AtiPM4OpenGLSetSetupFailureForTest(bool);

#endif
