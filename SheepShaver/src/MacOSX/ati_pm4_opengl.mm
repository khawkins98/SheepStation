#include "ati_pm4_host_platform_macos.h"
#include "dev_ati_rage128_probe.h"

#define GL_SILENCE_DEPRECATION
#import <OpenGL/OpenGL.h>
#import <OpenGL/gl3.h>

#include <algorithm>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

namespace {

static CGLContextObj g_context = NULL;
static bool g_initialized = false;
static bool g_setup_failure_for_test = false;
static GLuint g_program = 0u;
static GLuint g_vao = 0u;

struct OpenGLPreflight {
	uint32_t vc_format, dwords_per_vertex, vertex_count;
	uint32_t pitch_pixels;
	size_t byte_offset, surface_size;
	int32_t left, top, right, bottom;
	uint32_t width, height;
};

class CurrentContext {
public:
	CurrentContext() : previous(CGLGetCurrentContext()), active(false)
	{
		active = g_context != NULL &&
		    CGLSetCurrentContext(g_context) == kCGLNoError;
	}
	~CurrentContext()
	{
		if (active)
			CGLSetCurrentContext(previous);
	}
	bool IsActive() const { return active; }
private:
	CGLContextObj previous;
	bool active;
};

static void shutdown_opengl(void)
{
	if (g_context == NULL) {
		/* A failed initialization is still a completed lifecycle generation. Allow
		 * a later host/context change to retry instead of pinning the first miss. */
		g_initialized = false;
		return;
	}
	{
		CurrentContext current;
		if (current.IsActive()) {
			if (g_program != 0u) glDeleteProgram(g_program);
			if (g_vao != 0u) glDeleteVertexArrays(1, &g_vao);
		}
	}
	g_program = 0u;
	g_vao = 0u;
	if (CGLGetCurrentContext() == g_context)
		CGLSetCurrentContext(NULL);
	CGLReleaseContext(g_context);
	g_context = NULL;
	g_initialized = false;
}

static void initialize_opengl(void)
{
	if (g_initialized)
		return;
	g_initialized = true;
	CGLPixelFormatAttribute attributes[] = {
		kCGLPFAAccelerated,
		kCGLPFAOpenGLProfile,
		(CGLPixelFormatAttribute)kCGLOGLPVersion_3_2_Core,
		(CGLPixelFormatAttribute)0
	};
	CGLPixelFormatObj format = NULL;
	GLint count = 0;
	if (CGLChoosePixelFormat(attributes, &format, &count) != kCGLNoError ||
	    format == NULL || count == 0)
		return;
	const CGLError result = CGLCreateContext(format, NULL, &g_context);
	CGLReleasePixelFormat(format);
	if (result != kCGLNoError) {
		g_context = NULL;
		return;
	}
	/* This private context owns no window or SDL object. In plain terms, a
	 * presentation resize or teardown cannot invalidate an in-flight PM4 draw. */
	atexit(shutdown_opengl);
}

static float word_float(uint32_t word)
{
	float value;
	memcpy(&value, &word, sizeof(value));
	return value;
}

static uint32_t vertex_color(const uint32_t *words, uint32_t vc_format)
{
	if (vc_format == ATI_RAGE128_681_VC_FORMAT_ALPHA_ST)
		return words[4];
	uint32_t channels[4];
	for (unsigned i = 0u; i < 4u; ++i) {
		const float value = word_float(words[4u + i]);
		channels[i] = value <= 0.0f ? 0u : value >= 1.0f ? 255u :
		    (uint32_t)(value * 255.0f + 0.5f);
	}
	return (channels[3] << 24u) | (channels[2] << 16u) |
	       (channels[1] << 8u) | channels[0];
}

static AtiPM4HostFallbackReason preflight_request(
	const AtiPM4HostRenderRequest *request, OpenGLPreflight *preflight)
{
	OpenGLPreflight empty = {};
	*preflight = empty;
	initialize_opengl();
	if (g_context == NULL)
		return ATI_PM4_HOST_FALLBACK_UNAVAILABLE;
	if (request == NULL || request->vram == NULL || request->context == NULL ||
	    request->vertex_words == NULL)
		return ATI_PM4_HOST_FALLBACK_INPUT;
	if (!request->fpu_setup_valid ||
	    !AtiRage128FpuSetupStateSupported(request->fpu_setup))
		return ATI_PM4_HOST_FALLBACK_SETUP;
	if (!request->constant_color_valid ||
	    !AtiRage128CombineIgnoresConstantColor(request->prim_tex_combine) ||
	    !request->mc_src1_cntl_valid ||
	    AtiRage128SecondaryTextureEnabled(request->mc_src1_cntl))
		return ATI_PM4_HOST_FALLBACK_STATE;
	if (!AtiRage128ContextReady(request->context, request->context_valid))
		return ATI_PM4_HOST_FALLBACK_CONTEXT;
	if (!AtiRage128IsTriangleListControl(request->control))
		return ATI_PM4_HOST_FALLBACK_TOPOLOGY;
	preflight->vc_format = request->format & 0xffu;
	preflight->dwords_per_vertex =
	    preflight->vc_format == ATI_RAGE128_681_VC_FORMAT_ALPHA_ST ? 7u :
	    preflight->vc_format == ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_ST ? 10u : 0u;
	if (preflight->dwords_per_vertex == 0u)
		return ATI_PM4_HOST_FALLBACK_FORMAT;
	if (request->vertex_word_count < preflight->dwords_per_vertex * 3u ||
	    request->vertex_word_count % preflight->dwords_per_vertex != 0u)
		return ATI_PM4_HOST_FALLBACK_VERTEX_SHAPE;
	/* This first GL slice is intentionally narrower than Metal: no texture,
	 * depth, blend, perspective, alternate scale state, or RGB555. */
	if (AtiPM4HostUnsupportedStateMask(request) != 0u ||
	    (request->context[ATI_RAGE128_CTX_TEX_CNTL] &
	     ATI_RAGE128_TEX_CNTL_FOG_EN) != 0u ||
	    !AtiRage128Scale3DStateSupported(request->scale_3d_cntl) ||
	    request->scale_3d_cntl != ATI_RAGE128_SCALE_SRC_3D_SEL)
		return ATI_PM4_HOST_FALLBACK_STATE;
	const uint32_t pitch_offset =
	    request->context[ATI_RAGE128_CTX_DST_PITCH_OFFSET];
	if (((request->context[ATI_RAGE128_CTX_GUI_MASTER_CNTL] >> 8u) & 0x0fu) != 6u)
		return ATI_PM4_HOST_FALLBACK_DST_FORMAT;
	preflight->byte_offset = (size_t)(pitch_offset & 0x001fffffu) * 32u;
	preflight->pitch_pixels = ((pitch_offset >> 21u) & 0x03ffu) * 8u;
	preflight->surface_size =
	    (size_t)preflight->pitch_pixels * 4u * request->framebuffer_height;
	if (preflight->pitch_pixels == 0u || request->framebuffer_width == 0u ||
	    request->framebuffer_height == 0u ||
	    request->framebuffer_width > preflight->pitch_pixels ||
	    preflight->byte_offset > request->vram_size ||
	    preflight->surface_size > request->vram_size - preflight->byte_offset)
		return ATI_PM4_HOST_FALLBACK_DST_SURFACE;
	const uint32_t sc_tl = request->context[ATI_RAGE128_CTX_SC_TOP_LEFT];
	const uint32_t sc_br = request->context[ATI_RAGE128_CTX_SC_BOTTOM_RIGHT];
	if ((sc_tl & 0x3fffu) > (sc_br & 0x3fffu) ||
	    ((sc_tl >> 16u) & 0x3fffu) > ((sc_br >> 16u) & 0x3fffu))
		return ATI_PM4_HOST_FALLBACK_SCISSOR;
	preflight->left = INT32_MAX;
	preflight->top = INT32_MAX;
	preflight->right = -1;
	preflight->bottom = -1;
	preflight->vertex_count =
	    request->vertex_word_count / preflight->dwords_per_vertex;
	for (uint32_t i = 0u; i < preflight->vertex_count; i += 3u) {
		float x[3], y[3];
		for (uint32_t j = 0u; j < 3u; ++j) {
			const uint32_t *words = request->vertex_words +
			    (i + j) * preflight->dwords_per_vertex;
			x[j] = word_float(words[0]);
			y[j] = word_float(words[1]);
			const float z = word_float(words[2]);
			const float rhw = word_float(words[3]);
			const float s = word_float(words[preflight->vc_format ==
			    ATI_RAGE128_681_VC_FORMAT_ALPHA_ST ? 5u : 8u]);
			const float t = word_float(words[preflight->vc_format ==
			    ATI_RAGE128_681_VC_FORMAT_ALPHA_ST ? 6u : 9u]);
			float components[4];
			const float *component_ptr = NULL;
			uint32_t component_count = 0u;
			if (preflight->vc_format == ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_ST) {
				for (unsigned c = 0u; c < 4u; ++c)
					components[c] = word_float(words[4u + c]);
				component_ptr = components;
				component_count = 4u;
			}
			if (AtiRage128Vertex3DRejectMask(x[j], y[j], z, rhw, s, t,
			        component_ptr, component_count) != 0u)
				return ATI_PM4_HOST_FALLBACK_VERTEX;
		}
		const float area = (x[1] - x[0]) * (y[2] - y[0]) -
		                   (y[1] - y[0]) * (x[2] - x[0]);
		if (!isfinite(area))
			return ATI_PM4_HOST_FALLBACK_VERTEX;
		if (area == 0.0f)
			continue;
		int32_t left, right, top, bottom;
		if (!AtiRage128ClipTriangleScissor(
		        std::min(x[0], std::min(x[1], x[2])),
		        std::max(x[0], std::max(x[1], x[2])),
		        std::min(y[0], std::min(y[1], y[2])),
		        std::max(y[0], std::max(y[1], y[2])),
		        request->framebuffer_width, request->framebuffer_height,
		        sc_tl, sc_br, &left, &right, &top, &bottom))
			continue;
		preflight->left = std::min(preflight->left, left);
		preflight->right = std::max(preflight->right, right);
		preflight->top = std::min(preflight->top, top);
		preflight->bottom = std::max(preflight->bottom, bottom);
	}
	if (preflight->right < preflight->left ||
	    preflight->bottom < preflight->top)
		return ATI_PM4_HOST_FALLBACK_SCISSOR;
	preflight->width = (uint32_t)(preflight->right - preflight->left + 1);
	preflight->height = (uint32_t)(preflight->bottom - preflight->top + 1);
	if (preflight->width > INT32_MAX || preflight->height > INT32_MAX ||
	    (size_t)preflight->width * preflight->height > SIZE_MAX / 4u)
		return ATI_PM4_HOST_FALLBACK_RESOURCE;
	return ATI_PM4_HOST_FALLBACK_NONE;
}

static GLuint compile_shader(GLenum type, const char *source)
{
	GLuint shader = glCreateShader(type);
	if (shader == 0u)
		return 0u;
	glShaderSource(shader, 1, &source, NULL);
	glCompileShader(shader);
	GLint compiled = GL_FALSE;
	glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
	if (compiled == GL_FALSE) {
		glDeleteShader(shader);
		return 0u;
	}
	return shader;
}

static bool ensure_program(void)
{
	if (g_setup_failure_for_test)
		return false;
	if (g_program != 0u)
		return true;
	static const char *vertex_source =
	    "#version 150\n"
	    "void main(){vec2 p=gl_VertexID==0?vec2(-1,-1):"
	    "gl_VertexID==1?vec2(3,-1):vec2(-1,3);gl_Position=vec4(p,0,1);}\n";
	static const char *fragment_source =
	    "#version 150\n"
	    "uniform vec2 uP0,uP1,uP2;uniform vec4 uC0,uC1,uC2;"
	    "uniform vec2 uOrigin;uniform float uHeight;out vec4 outColor;"
	    "void main(){float px=uOrigin.x+gl_FragCoord.x;"
	    "float py=uOrigin.y+uHeight-gl_FragCoord.y;"
	    "float w0=(uP2.x-uP1.x)*(py-uP1.y)-(uP2.y-uP1.y)*(px-uP1.x);"
	    "float w1=(uP0.x-uP2.x)*(py-uP2.y)-(uP0.y-uP2.y)*(px-uP2.x);"
	    "float w2=(uP1.x-uP0.x)*(py-uP0.y)-(uP1.y-uP0.y)*(px-uP0.x);"
	    "if(!((w0>=0&&w1>=0&&w2>=0)||(w0<=0&&w1<=0&&w2<=0)))discard;"
	    "float a=(uP1.x-uP0.x)*(uP2.y-uP0.y)-(uP1.y-uP0.y)*(uP2.x-uP0.x);"
	    "vec4 c=clamp((w0*uC0+w1*uC1+w2*uC2)/a,0,255);c.a=0;"
	    "outColor=floor(c+vec4(0.5))/255.0;}\n";
	GLuint vertex = compile_shader(GL_VERTEX_SHADER, vertex_source);
	GLuint fragment = compile_shader(GL_FRAGMENT_SHADER, fragment_source);
	if (vertex == 0u || fragment == 0u) {
		if (vertex != 0u) glDeleteShader(vertex);
		if (fragment != 0u) glDeleteShader(fragment);
		return false;
	}
	g_program = glCreateProgram();
	glAttachShader(g_program, vertex);
	glAttachShader(g_program, fragment);
	glBindFragDataLocation(g_program, 0, "outColor");
	glLinkProgram(g_program);
	glDeleteShader(vertex);
	glDeleteShader(fragment);
	GLint linked = GL_FALSE;
	glGetProgramiv(g_program, GL_LINK_STATUS, &linked);
	if (linked == GL_FALSE) {
		glDeleteProgram(g_program);
		g_program = 0u;
		return false;
	}
	glGenVertexArrays(1, &g_vao);
	return g_vao != 0u && glGetError() == GL_NO_ERROR;
}

static AtiPM4HostRenderOutcome fallback(AtiPM4HostFallbackReason why,
	AtiPM4HostFallbackReason *reason)
{
	if (reason != NULL)
		*reason = why;
	return ATI_PM4_HOST_RENDER_FALLBACK;
}

} // namespace

const char *AtiPM4OpenGLRendererName(void) { return "opengl"; }

bool AtiPM4OpenGLRendererAvailable(void)
{
	initialize_opengl();
	CurrentContext current;
	/* A CGL object alone is not a usable renderer. Resolve explicit OpenGL only
	 * after this host can make it current and build the bounded raster program. */
	return current.IsActive() && ensure_program();
}

AtiPM4HostPreflightOutcome AtiPM4OpenGLPreflight(
	const AtiPM4HostRenderRequest *request, AtiPM4HostFallbackReason *reason)
{
	OpenGLPreflight preflight;
	const AtiPM4HostFallbackReason result = preflight_request(request, &preflight);
	if (reason != NULL)
		*reason = result;
	return result == ATI_PM4_HOST_FALLBACK_NONE ?
	    ATI_PM4_HOST_PREFLIGHT_ELIGIBLE : ATI_PM4_HOST_PREFLIGHT_FALLBACK;
}

AtiPM4HostRenderOutcome AtiPM4OpenGLRender(
	const AtiPM4HostRenderRequest *request, AtiPM4HostFallbackReason *reason)
{
	OpenGLPreflight p;
	AtiPM4HostFallbackReason failure = preflight_request(request, &p);
	if (failure != ATI_PM4_HOST_FALLBACK_NONE)
		return fallback(failure, reason);
	try {
		std::vector<uint8_t> pixels((size_t)p.width * p.height * 4u);
		for (uint32_t row = 0u; row < p.height; ++row) {
			const uint8_t *source = request->vram + p.byte_offset +
			    ((size_t)(p.top + row) * p.pitch_pixels + p.left) * 4u;
			uint8_t *target = &pixels[(size_t)(p.height - 1u - row) * p.width * 4u];
			for (uint32_t x = 0u; x < p.width; ++x) {
				target[x * 4u + 0u] = source[x * 4u + 1u];
				target[x * 4u + 1u] = source[x * 4u + 2u];
				target[x * 4u + 2u] = source[x * 4u + 3u];
				target[x * 4u + 3u] = source[x * 4u + 0u];
			}
		}
		CurrentContext current;
		if (!current.IsActive() || !ensure_program())
			return fallback(ATI_PM4_HOST_FALLBACK_SETUP, reason);
		while (glGetError() != GL_NO_ERROR) {}
		GLuint texture = 0u, framebuffer = 0u;
		glGenTextures(1, &texture);
		glBindTexture(GL_TEXTURE_2D, texture);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, p.width, p.height, 0,
		    GL_RGBA, GL_UNSIGNED_BYTE, &pixels[0]);
		glGenFramebuffers(1, &framebuffer);
		glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
		    GL_TEXTURE_2D, texture, 0);
		bool ok = texture != 0u && framebuffer != 0u &&
		    glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE &&
		    glGetError() == GL_NO_ERROR;
		if (ok) {
			glViewport(0, 0, p.width, p.height);
			glDisable(GL_BLEND); glDisable(GL_DEPTH_TEST); glDisable(GL_SCISSOR_TEST);
			glDisable(GL_DITHER); glDisable(GL_MULTISAMPLE);
			glUseProgram(g_program);
			glBindVertexArray(g_vao);
			glUniform2f(glGetUniformLocation(g_program, "uOrigin"),
			    (float)p.left, (float)p.top);
			glUniform1f(glGetUniformLocation(g_program, "uHeight"), (float)p.height);
			for (uint32_t i = 0u; i < p.vertex_count; i += 3u) {
				const uint32_t *v[3] = {
					request->vertex_words + (i + 0u) * p.dwords_per_vertex,
					request->vertex_words + (i + 1u) * p.dwords_per_vertex,
					request->vertex_words + (i + 2u) * p.dwords_per_vertex
				};
				for (unsigned j = 0u; j < 3u; ++j) {
					char point_name[] = "uP0";
					char color_name[] = "uC0";
					point_name[2] += j;
					color_name[2] += j;
					glUniform2f(glGetUniformLocation(g_program, point_name),
					    word_float(v[j][0]), word_float(v[j][1]));
					const uint32_t color = vertex_color(v[j], p.vc_format);
					glUniform4f(glGetUniformLocation(g_program, color_name),
					    (float)((color >> 16u) & 0xffu),
					    (float)((color >> 8u) & 0xffu),
					    (float)(color & 0xffu), (float)((color >> 24u) & 0xffu));
				}
				glDrawArrays(GL_TRIANGLES, 0, 3);
			}
			glFinish();
			ok = glGetError() == GL_NO_ERROR;
			if (ok) {
				glPixelStorei(GL_PACK_ALIGNMENT, 1);
				glReadPixels(0, 0, p.width, p.height, GL_RGBA,
				    GL_UNSIGNED_BYTE, &pixels[0]);
				ok = glGetError() == GL_NO_ERROR;
			}
		}
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		if (framebuffer != 0u) glDeleteFramebuffers(1, &framebuffer);
		if (texture != 0u) glDeleteTextures(1, &texture);
		if (!ok)
			return fallback(ATI_PM4_HOST_FALLBACK_RESOURCE, reason);
		/* GL completion and readback precede this first guest write. Therefore
		 * every error above can still hand the untouched draw to the CPU oracle. */
		for (uint32_t row = 0u; row < p.height; ++row) {
			uint8_t *target = request->vram + p.byte_offset +
			    ((size_t)(p.top + row) * p.pitch_pixels + p.left) * 4u;
			const uint8_t *source =
			    &pixels[(size_t)(p.height - 1u - row) * p.width * 4u];
			for (uint32_t x = 0u; x < p.width; ++x) {
				target[x * 4u + 0u] = source[x * 4u + 3u];
				target[x * 4u + 1u] = source[x * 4u + 0u];
				target[x * 4u + 2u] = source[x * 4u + 1u];
				target[x * 4u + 3u] = source[x * 4u + 2u];
			}
		}
	} catch (...) {
		return fallback(ATI_PM4_HOST_FALLBACK_RESOURCE, reason);
	}
	if (reason != NULL)
		*reason = ATI_PM4_HOST_FALLBACK_NONE;
	return ATI_PM4_HOST_RENDER_HANDLED;
}

void AtiPM4OpenGLShutdownForTest(void) { shutdown_opengl(); }
bool AtiPM4OpenGLReset(void)
{
	/* The private context owns no guest-generation state; each draw creates and
	 * destroys its FBO and reads back before returning. */
	return true;
}
void AtiPM4OpenGLSetSetupFailureForTest(bool fail)
{
	g_setup_failure_for_test = fail;
}
