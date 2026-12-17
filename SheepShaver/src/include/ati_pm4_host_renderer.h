/*
 * ati_pm4_host_renderer.h - optional host renderer contract for decoded Rage 128 PM4
 *
 * The guest-visible ATI device owns packet decoding and the CPU rasterizer remains the
 * correctness fallback. A host backend may decline a draw only before changing guest VRAM;
 * this rule is what makes optional Metal/OpenGL implementations safe on every host.
 */

#ifndef ATI_PM4_HOST_RENDERER_H
#define ATI_PM4_HOST_RENDERER_H

#include <stddef.h>
#include <stdint.h>
#include <vector>

// CPU contract for the SDG F.7/F.9 transparent 8x8 mono brush with ROP3 Dn
// and full write mask. Alignment zero only; arbitrary brush/ROP setup is not
// established here. A refusal leaves every byte untouched.
bool AtiPM4MonoInvert32(uint8_t *vram, size_t vram_size, uint32_t offset,
    uint32_t pitch_pixels, uint32_t x, uint32_t y, uint32_t width,
    uint32_t height, uint32_t bitmap0, uint32_t bitmap1);
// #2660: the same contract at 1, 2 or 4 bytes per pixel.
bool AtiPM4MonoInvert(uint8_t *vram, size_t vram_size, uint32_t offset,
    uint32_t pitch_pixels, uint32_t bytes_per_pixel, uint32_t x, uint32_t y,
    uint32_t width, uint32_t height, uint32_t bitmap0, uint32_t bitmap1);

enum AtiPM4HostBackend {
	ATI_PM4_HOST_BACKEND_CPU = 0,
	ATI_PM4_HOST_BACKEND_AUTO,
	ATI_PM4_HOST_BACKEND_METAL,
	ATI_PM4_HOST_BACKEND_OPENGL
};

enum AtiPM4HostRenderOutcome {
	/* No guest VRAM mutation occurred; the caller must run the CPU renderer. */
	ATI_PM4_HOST_RENDER_FALLBACK = 0,
	/* The backend completed the draw and made the coherent VRAM result visible. */
	ATI_PM4_HOST_RENDER_HANDLED = 1
};

enum AtiPM4HostSubmitOutcome {
	/* No GPU work or guest mutation exists; keep the synchronous path. */
	ATI_PM4_HOST_SUBMIT_FALLBACK = 0,
	/* One platform-owned submission is pending and guest VRAM is untouched. */
	ATI_PM4_HOST_SUBMIT_PENDING = 1
};

enum AtiPM4HostPreflightOutcome {
	/* The caller must stay synchronous and use the complete CPU fallback path. */
	ATI_PM4_HOST_PREFLIGHT_FALLBACK = 0,
	/* Guest state is structurally eligible; execution can still fail resources. */
	ATI_PM4_HOST_PREFLIGHT_ELIGIBLE = 1
};

enum AtiPM4HostFallbackReason {
	ATI_PM4_HOST_FALLBACK_NONE = 0,
	ATI_PM4_HOST_FALLBACK_BACKEND,
	ATI_PM4_HOST_FALLBACK_UNAVAILABLE,
	ATI_PM4_HOST_FALLBACK_INPUT,
	ATI_PM4_HOST_FALLBACK_CONTEXT,
	ATI_PM4_HOST_FALLBACK_TOPOLOGY,
	ATI_PM4_HOST_FALLBACK_FORMAT,
	ATI_PM4_HOST_FALLBACK_VERTEX_SHAPE,
	ATI_PM4_HOST_FALLBACK_STATE,
	ATI_PM4_HOST_FALLBACK_SETUP,
	ATI_PM4_HOST_FALLBACK_DST_FORMAT,
	ATI_PM4_HOST_FALLBACK_DST_SURFACE,
	ATI_PM4_HOST_FALLBACK_SCISSOR,
	ATI_PM4_HOST_FALLBACK_VERTEX,
	ATI_PM4_HOST_FALLBACK_RESOURCE,
	ATI_PM4_HOST_FALLBACK_COMMAND,
	ATI_PM4_HOST_FALLBACK_COUNT
};

enum AtiPM4HostStateFlag {
	ATI_PM4_HOST_STATE_DEPTH = 1u << 0u,
	ATI_PM4_HOST_STATE_TEXTURE = 1u << 1u,
	ATI_PM4_HOST_STATE_BLEND = 1u << 2u,
	ATI_PM4_HOST_STATE_PERSPECTIVE = 1u << 3u,
	ATI_PM4_HOST_STATE_COMBINATIONS = 16u
};

#define ATI_PM4_HOST_CONTEXT_DWORDS 12u
#define ATI_PM4_HOST_TEXTURE_MIPS 11u
#define ATI_PM4_HOST_FOG_TABLE_ENTRIES 256u

struct AtiPM4HostRenderRequest {
	uint32_t format;
	uint32_t control;
	const uint32_t *vertex_words;
	uint32_t vertex_word_count;
	const uint32_t *context;
	uint16_t context_valid;
	uint32_t scale_3d_cntl;
	uint32_t fpu_setup;
	bool fpu_setup_valid;
	uint32_t constant_color;
	bool constant_color_valid;
	uint32_t mc_src1_cntl;
	bool mc_src1_cntl_valid;
	uint32_t prim_tex_cntl;
	uint32_t prim_tex_combine;
	uint32_t tex_size_pitch;
	const uint32_t *tex_offsets;
	uint16_t tex_offset_valid;
	const uint8_t *fog_table;
	bool fog_table_valid;
	uint8_t *vram;
	size_t vram_size;
	uint32_t framebuffer_width;
	uint32_t framebuffer_height;
};

struct AtiPM4HostDepthClear16Request {
	uint8_t *vram;
	size_t vram_size;
	uint32_t byte_offset;
	uint32_t pitch_pixels;
	bool tiled;
	uint16_t x, y, width, height;
	uint16_t depth;
};

struct AtiPM4HostDepthClearRequest {
	uint8_t *vram;
	size_t vram_size;
	uint32_t byte_offset;
	uint32_t pitch_pixels;
	uint32_t bytes_per_pixel;
	bool tiled;
	uint16_t x, y, width, height;
	uint32_t depth;
};

enum AtiPM4HostCommandKind {
	ATI_PM4_HOST_COMMAND_DRAW = 0,
	ATI_PM4_HOST_COMMAND_DEPTH_CLEAR16,
	ATI_PM4_HOST_COMMAND_DEPTH_CLEAR
};

struct AtiPM4HostCommand {
	AtiPM4HostCommandKind kind;
	const AtiPM4HostRenderRequest *draw;
	AtiPM4HostDepthClear16Request depth_clear16;
	AtiPM4HostDepthClearRequest depth_clear;
};

/* Parser callbacks lend vertex/state arrays only for the duration of one
 * call. This owner copies those descriptors for a future ordered queue while
 * deliberately retaining the emulator-owned VRAM pointer, whose visibility
 * must still be controlled by the PM4 flush lifecycle. */
struct AtiPM4HostOwnedRenderRequest {
	uint32_t format;
	uint32_t control;
	std::vector<uint32_t> vertex_words;
	uint32_t context[ATI_PM4_HOST_CONTEXT_DWORDS];
	uint16_t context_valid;
	uint32_t scale_3d_cntl;
	uint32_t fpu_setup;
	bool fpu_setup_valid;
	uint32_t constant_color;
	bool constant_color_valid;
	uint32_t mc_src1_cntl;
	bool mc_src1_cntl_valid;
	uint32_t prim_tex_cntl;
	uint32_t prim_tex_combine;
	uint32_t tex_size_pitch;
	uint32_t tex_offsets[ATI_PM4_HOST_TEXTURE_MIPS];
	uint16_t tex_offset_valid;
	uint8_t fog_table[ATI_PM4_HOST_FOG_TABLE_ENTRIES];
	bool fog_table_valid;
	uint8_t *vram;
	size_t vram_size;
	uint32_t framebuffer_width;
	uint32_t framebuffer_height;

	bool Assign(const AtiPM4HostRenderRequest *source);
	AtiPM4HostRenderRequest View(void) const;
};

AtiPM4HostBackend AtiPM4HostBackendParse(const char *value, bool *valid);
AtiPM4HostBackend AtiPM4HostBackendDefault(void);
AtiPM4HostBackend AtiPM4HostBackendResolve(AtiPM4HostBackend requested);
const char *AtiPM4HostBackendName(AtiPM4HostBackend backend);
const char *AtiPM4HostPlatformName(AtiPM4HostBackend backend);
bool AtiPM4HostBackendAvailable(AtiPM4HostBackend backend);
/* Resolve the graduated combined-queue policy. An explicit "0" is the rollback;
 * unset defaults on only for an available auto/Metal renderer. */
bool AtiPM4HostDeferredQueueEnabled(AtiPM4HostBackend backend,
                                   const char *override_value);
const char *AtiPM4HostFallbackReasonName(AtiPM4HostFallbackReason reason);
uint32_t AtiPM4HostUnsupportedStateMask(const AtiPM4HostRenderRequest *request);
AtiPM4HostRenderOutcome AtiPM4HostRender(
	AtiPM4HostBackend backend, const AtiPM4HostRenderRequest *request,
	AtiPM4HostFallbackReason *reason);
/* Clean-room CPU reference oracle implementing the complete Rage 128 Pro 3D
 * contract shared with the Metal backend for byte-exact memcmp verification
 * and host CPU rendering. Guarantees no guest VRAM mutation on FALLBACK. */
AtiPM4HostRenderOutcome AtiPM4HostRenderCpuOracle(
	const AtiPM4HostRenderRequest *request,
	AtiPM4HostFallbackReason *reason);
AtiPM4HostRenderOutcome AtiPM4HostRenderCommandsCpuOracle(
	const AtiPM4HostCommand *commands, size_t command_count,
	AtiPM4HostFallbackReason *reason);
/* All-or-nothing combined submission. FALLBACK guarantees that no guest VRAM
 * changed, so callers may replay the requests through the ordinary ordered
 * single-draw path. A handled batch completes every request in array order. */
AtiPM4HostRenderOutcome AtiPM4HostRenderBatch(
	AtiPM4HostBackend backend, const AtiPM4HostRenderRequest *const *requests,
	size_t request_count, AtiPM4HostFallbackReason *reason);
/* Heterogeneous ordered submission. Like the draw-only batch, FALLBACK means
 * no guest byte changed; the caller may therefore replay every command through
 * its synchronous CPU implementation without duplicating an earlier effect. */
AtiPM4HostRenderOutcome AtiPM4HostRenderCommands(
	AtiPM4HostBackend backend, const AtiPM4HostCommand *commands,
	size_t command_count, AtiPM4HostFallbackReason *reason);
/* Capacity-only asynchronous seam. Submit either owns one complete platform
 * operation while leaving guest VRAM untouched or declines before ownership.
 * Retire publishes the coherent result only after successful completion; a
 * retirement fallback likewise leaves guest VRAM untouched for ordered CPU
 * replay from the emulator-owned command list. */
AtiPM4HostSubmitOutcome AtiPM4HostSubmitCommands(
	AtiPM4HostBackend backend, const AtiPM4HostCommand *commands,
	size_t command_count, AtiPM4HostFallbackReason *reason);
/* Extend the one platform-owned ordered operation without publishing guest
 * VRAM. FALLBACK leaves both the existing pending work and the new commands
 * untouched, so the caller may retire the former before replaying the latter. */
AtiPM4HostSubmitOutcome AtiPM4HostAppendCommands(
	AtiPM4HostBackend backend, const AtiPM4HostCommand *commands,
	size_t command_count, AtiPM4HostFallbackReason *reason);
AtiPM4HostRenderOutcome AtiPM4HostRetireCommands(
	AtiPM4HostFallbackReason *reason);
AtiPM4HostPreflightOutcome AtiPM4HostPreflight(
	AtiPM4HostBackend backend, const AtiPM4HostRenderRequest *request,
	AtiPM4HostFallbackReason *reason);
/* Reset is a generation boundary, not a draw cancellation. The caller must
 * first retire its owned queue; false means platform work was still pending. */
bool AtiPM4HostReset(AtiPM4HostBackend backend);
void AtiPM4HostShutdown(void);

/* Exactly one platform implementation is selected by configure. FALLBACK is the
 * no-mutation promise, not a partially completed guest operation. */
AtiPM4HostRenderOutcome AtiPM4HostPlatformRender(
	AtiPM4HostBackend backend, const AtiPM4HostRenderRequest *request,
	AtiPM4HostFallbackReason *reason);
AtiPM4HostRenderOutcome AtiPM4HostPlatformRenderBatch(
	AtiPM4HostBackend backend, const AtiPM4HostRenderRequest *const *requests,
	size_t request_count, AtiPM4HostFallbackReason *reason);
AtiPM4HostRenderOutcome AtiPM4HostPlatformRenderCommands(
	AtiPM4HostBackend backend, const AtiPM4HostCommand *commands,
	size_t command_count, AtiPM4HostFallbackReason *reason);
AtiPM4HostSubmitOutcome AtiPM4HostPlatformSubmitCommands(
	AtiPM4HostBackend backend, const AtiPM4HostCommand *commands,
	size_t command_count, AtiPM4HostFallbackReason *reason);
AtiPM4HostSubmitOutcome AtiPM4HostPlatformAppendCommands(
	AtiPM4HostBackend backend, const AtiPM4HostCommand *commands,
	size_t command_count, AtiPM4HostFallbackReason *reason);
AtiPM4HostRenderOutcome AtiPM4HostPlatformRetireCommands(
	AtiPM4HostFallbackReason *reason);
AtiPM4HostPreflightOutcome AtiPM4HostPlatformPreflight(
	AtiPM4HostBackend backend, const AtiPM4HostRenderRequest *request,
	AtiPM4HostFallbackReason *reason);
const char *AtiPM4HostPlatformRendererName(AtiPM4HostBackend backend);
bool AtiPM4HostPlatformRendererAvailable(AtiPM4HostBackend backend);
bool AtiPM4HostPlatformDeferredQueueSupported(AtiPM4HostBackend backend);
bool AtiPM4HostPlatformReset(AtiPM4HostBackend backend);
void AtiPM4HostPlatformShutdown(void);

#endif
