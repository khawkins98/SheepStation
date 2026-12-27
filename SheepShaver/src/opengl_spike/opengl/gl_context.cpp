/*
 *  gl_context.cpp - The OpenGL state machine behind the guest's contexts
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

/*
 *  OpenGL 1.1 on the CPU as far as the vertices go: transformation,
 *  clipping against the near and far planes and w, culling, and polygon
 *  offset happen here. What is left is triangles in pixels, and those go
 *  to the RAVE engine's GPU drawing (rave_gpu.h) as they are.
 *
 *  Lighting covers the observed directional and positional lights with
 *  default attenuation. Spotlights, fog, texture coordinate generation,
 *  clip planes, stencil, display lists, glDrawPixels, glBitmap and
 *  additional texture units remain outside this path.
 */

// SheepRazor v0.2.2, SheepRazor/src/opengl/gl_context.cpp
// 781c3606810c3a98819b356e72b8605e73cb8994. SheepStation translates
// the guest inputs used by its explicit renderer call set page by page.
#include "sysdeps.h"
#include "cpu_emulation.h"
#include "../rave/rave_gpu.h"
#include "../guest_buffers.h"
#include "gl_context.h"

#include <algorithm>
#include <array>
#include <math.h>
#include <string.h>
#include <map>
#include <set>
#include <vector>

namespace gl {

namespace {

// --- Names and values from the OpenGL headers ---

enum {
	GL_FALSE = 0, GL_TRUE = 1,
	GL_POINTS = 0, GL_LINES, GL_LINE_LOOP, GL_LINE_STRIP, GL_TRIANGLES, GL_TRIANGLE_STRIP,
	GL_TRIANGLE_FAN, GL_QUADS, GL_QUAD_STRIP, GL_POLYGON,
	GL_ADD = 0x0104,
	GL_NEVER = 0x0200, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS,
	GL_ZERO = 0, GL_ONE = 1, GL_SRC_COLOR = 0x0300, GL_ONE_MINUS_SRC_COLOR, GL_SRC_ALPHA,
	GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA, GL_DST_COLOR, GL_ONE_MINUS_DST_COLOR,
	GL_SRC_ALPHA_SATURATE,
	GL_FRONT_LEFT = 0x0400, GL_FRONT_RIGHT, GL_BACK_LEFT, GL_BACK_RIGHT, GL_FRONT, GL_BACK, GL_LEFT,
	GL_RIGHT, GL_FRONT_AND_BACK,
	GL_NO_ERROR = 0, GL_INVALID_ENUM = 0x0500, GL_INVALID_VALUE, GL_INVALID_OPERATION,
	GL_STACK_OVERFLOW, GL_STACK_UNDERFLOW, GL_OUT_OF_MEMORY,
	GL_CW = 0x0900, GL_CCW,
	GL_CURRENT_COLOR = 0x0B00, GL_CURRENT_TEXTURE_COORDS = 0x0B03, GL_POINT_SIZE = 0x0B11,
	GL_LINE_WIDTH = 0x0B21, GL_POLYGON_MODE = 0x0B40, GL_CULL_FACE = 0x0B44, GL_CULL_FACE_MODE,
	GL_FRONT_FACE, GL_LIGHTING = 0x0B50, GL_LIGHT_MODEL_LOCAL_VIEWER, GL_LIGHT_MODEL_TWO_SIDE,
	GL_LIGHT_MODEL_AMBIENT, GL_SHADE_MODEL, GL_COLOR_MATERIAL = 0x0B57, GL_FOG = 0x0B60,
	GL_NORMALIZE = 0x0BA1,
	GL_DEPTH_RANGE = 0x0B70, GL_DEPTH_TEST, GL_DEPTH_WRITEMASK, GL_DEPTH_CLEAR_VALUE, GL_DEPTH_FUNC,
	GL_STENCIL_TEST = 0x0B90, GL_MATRIX_MODE = 0x0BA0, GL_VIEWPORT = 0x0BA2,
	GL_MODELVIEW_STACK_DEPTH, GL_PROJECTION_STACK_DEPTH, GL_TEXTURE_STACK_DEPTH,
	GL_MODELVIEW_MATRIX, GL_PROJECTION_MATRIX, GL_TEXTURE_MATRIX,
	GL_ALPHA_TEST = 0x0BC0, GL_ALPHA_TEST_FUNC, GL_ALPHA_TEST_REF,
	GL_BLEND_DST = 0x0BE0, GL_BLEND_SRC, GL_BLEND,
	GL_COLOR_LOGIC_OP = 0x0BF2,
	GL_AUX_BUFFERS = 0x0C00, GL_DRAW_BUFFER, GL_READ_BUFFER,
	GL_SCISSOR_BOX = 0x0C10, GL_SCISSOR_TEST,
	GL_COLOR_CLEAR_VALUE = 0x0C22, GL_COLOR_WRITEMASK,
	GL_RGBA_MODE = 0x0C31, GL_DOUBLEBUFFER, GL_STEREO,
	GL_TEXTURE_GEN_S = 0x0C60, GL_TEXTURE_GEN_T, GL_TEXTURE_GEN_R, GL_TEXTURE_GEN_Q,
	GL_UNPACK_SWAP_BYTES = 0x0CF0, GL_UNPACK_LSB_FIRST, GL_UNPACK_ROW_LENGTH, GL_UNPACK_SKIP_ROWS,
	GL_UNPACK_SKIP_PIXELS, GL_UNPACK_ALIGNMENT,
	GL_PACK_SWAP_BYTES = 0x0D00, GL_PACK_LSB_FIRST, GL_PACK_ROW_LENGTH, GL_PACK_SKIP_ROWS,
	GL_PACK_SKIP_PIXELS, GL_PACK_ALIGNMENT,
	GL_MAX_LIST_NESTING = 0x0B31,
	GL_MAX_EVAL_ORDER = 0x0D30, GL_MAX_LIGHTS, GL_MAX_CLIP_PLANES, GL_MAX_TEXTURE_SIZE,
	GL_MAX_PIXEL_MAP_TABLE, GL_MAX_ATTRIB_STACK_DEPTH, GL_MAX_MODELVIEW_STACK_DEPTH,
	GL_MAX_NAME_STACK_DEPTH, GL_MAX_PROJECTION_STACK_DEPTH, GL_MAX_TEXTURE_STACK_DEPTH,
	GL_MAX_VIEWPORT_DIMS, GL_MAX_CLIENT_ATTRIB_STACK_DEPTH,
	GL_SUBPIXEL_BITS = 0x0D50, GL_INDEX_BITS, GL_RED_BITS, GL_GREEN_BITS, GL_BLUE_BITS, GL_ALPHA_BITS,
	GL_DEPTH_BITS, GL_STENCIL_BITS, GL_ACCUM_RED_BITS, GL_ACCUM_GREEN_BITS, GL_ACCUM_BLUE_BITS,
	GL_ACCUM_ALPHA_BITS,
	GL_TEXTURE_1D = 0x0DE0, GL_TEXTURE_2D,
	GL_TEXTURE_WIDTH = 0x1000, GL_TEXTURE_HEIGHT, GL_TEXTURE_INTERNAL_FORMAT = 0x1003,
	GL_TEXTURE_BORDER_COLOR, GL_TEXTURE_BORDER,
	GL_BYTE = 0x1400, GL_UNSIGNED_BYTE, GL_SHORT, GL_UNSIGNED_SHORT, GL_INT, GL_UNSIGNED_INT, GL_FLOAT,
	GL_DOUBLE = 0x140A,
	GL_MODELVIEW = 0x1700, GL_PROJECTION, GL_TEXTURE,
	GL_COLOR_INDEX = 0x1900, GL_STENCIL_INDEX, GL_DEPTH_COMPONENT, GL_RED, GL_GREEN, GL_BLUE, GL_ALPHA,
	GL_RGB, GL_RGBA, GL_LUMINANCE, GL_LUMINANCE_ALPHA,
	GL_POINT = 0x1B00, GL_LINE, GL_FILL,
	GL_FLAT = 0x1D00, GL_SMOOTH,
	GL_REPLACE = 0x1E01,
	GL_MODULATE = 0x2100, GL_DECAL,
	GL_TEXTURE_ENV_MODE = 0x2200, GL_TEXTURE_ENV_COLOR, GL_TEXTURE_ENV = 0x2300,
	GL_NEAREST = 0x2600, GL_LINEAR,
	GL_NEAREST_MIPMAP_NEAREST = 0x2700, GL_LINEAR_MIPMAP_NEAREST, GL_NEAREST_MIPMAP_LINEAR,
	GL_LINEAR_MIPMAP_LINEAR,
	GL_TEXTURE_MAG_FILTER = 0x2800, GL_TEXTURE_MIN_FILTER, GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T,
	GL_CLAMP = 0x2900, GL_REPEAT,
	GL_POLYGON_OFFSET_UNITS = 0x2A00, GL_POLYGON_OFFSET_POINT, GL_POLYGON_OFFSET_LINE,
	GL_R3_G3_B2 = 0x2A10,
	GL_AMBIENT = 0x1200, GL_DIFFUSE, GL_SPECULAR, GL_POSITION,
	GL_EMISSION = 0x1600, GL_SHININESS, GL_AMBIENT_AND_DIFFUSE,
	GL_CLIP_PLANE0 = 0x3000, GL_LIGHT0 = 0x4000,
	GL_DEPTH_BUFFER_BIT = 0x0100, GL_ACCUM_BUFFER_BIT = 0x0200, GL_STENCIL_BUFFER_BIT = 0x0400,
	GL_COLOR_BUFFER_BIT = 0x4000,
	GL_POLYGON_OFFSET_FILL = 0x8037, GL_POLYGON_OFFSET_FACTOR,
	GL_ALPHA4 = 0x803B, GL_ALPHA8, GL_ALPHA12, GL_ALPHA16,
	GL_LUMINANCE4, GL_LUMINANCE8, GL_LUMINANCE12, GL_LUMINANCE16,
	GL_LUMINANCE4_ALPHA4, GL_LUMINANCE6_ALPHA2, GL_LUMINANCE8_ALPHA8, GL_LUMINANCE12_ALPHA4,
	GL_LUMINANCE12_ALPHA12, GL_LUMINANCE16_ALPHA16,
	GL_INTENSITY, GL_INTENSITY4, GL_INTENSITY8, GL_INTENSITY12, GL_INTENSITY16,
	GL_RGB4 = 0x804F, GL_RGB5, GL_RGB8, GL_RGB10, GL_RGB12, GL_RGB16,
	GL_RGBA2, GL_RGBA4, GL_RGB5_A1, GL_RGBA8, GL_RGB10_A2, GL_RGBA12, GL_RGBA16,
	GL_TEXTURE_PRIORITY = 0x8066, GL_TEXTURE_RESIDENT, GL_TEXTURE_BINDING_1D, GL_TEXTURE_BINDING_2D,
	GL_PROXY_TEXTURE_1D = 0x8063, GL_PROXY_TEXTURE_2D,
	GL_VERTEX_ARRAY = 0x8074, GL_NORMAL_ARRAY, GL_COLOR_ARRAY, GL_INDEX_ARRAY, GL_TEXTURE_COORD_ARRAY,
	GL_EDGE_FLAG_ARRAY,
	GL_VERTEX_ARRAY_POINTER = 0x808E, GL_NORMAL_ARRAY_POINTER, GL_COLOR_ARRAY_POINTER,
	GL_INDEX_ARRAY_POINTER, GL_TEXTURE_COORD_ARRAY_POINTER, GL_EDGE_FLAG_ARRAY_POINTER,
	GL_BGR_EXT = 0x80E0, GL_BGRA_EXT,
	GL_CLAMP_TO_EDGE = 0x812F,
	GL_TEXTURE0_ARB = 0x84C0,
	GL_MAX_TEXTURE_UNITS_ARB = 0x84E2,
	GL_COMPILE = 0x1300, GL_COMPILE_AND_EXECUTE
};

const int MAX_TEXTURE_SIZE = 1024;
const int MAX_LEVELS = 11;					// Down from MAX_TEXTURE_SIZE
const int MAX_LOCK_VERTICES = 16384;		// Matches kMaxVertices dispatch bound
const size_t STACK_DEPTH[3] = {32, 2, 2};	// Modelview, projection, texture
const size_t ATTRIB_DEPTH = 16;

// Names of the calls, for the variants of glVertex, glColor and so on
const char *const names[] = {
#define GL_FUNCTION(n, name, ret, args) #name,
#include "gl_functions.inc"
#undef GL_FUNCTION
};


// --- Guest memory ---

// Whether the guest's pointer is to its RAM
bool readable(uint32 addr, uint32 size)
{
	if (addr >= RAMBase && addr - RAMBase < RAMSize && size <= RAMSize - (addr - RAMBase))
		return true;
	Missing("pointers outside RAM");
	return false;
}

inline uint32 be16(const uint8 *p) { return (uint32)p[0] << 8 | p[1]; }
inline uint32 be32(const uint8 *p) { return (uint32)p[0] << 24 | (uint32)p[1] << 16 | (uint32)p[2] << 8 | p[3]; }

inline float bef(const uint8 *p)
{
	const uint32 u = be32(p);
	float f;
	memcpy(&f, &u, 4);
	return f;
}

inline double bed(const uint8 *p)
{
	const uint64 u = (uint64)be32(p) << 32 | be32(p + 4);
	double d;
	memcpy(&d, &u, 8);
	return d;
}

int type_size(uint32 type)
{
	switch (type) {
	case GL_BYTE: case GL_UNSIGNED_BYTE: return 1;
	case GL_SHORT: case GL_UNSIGNED_SHORT: return 2;
	case GL_INT: case GL_UNSIGNED_INT: case GL_FLOAT: return 4;
	case GL_DOUBLE: return 8;
	}
	return 0;
}

// One value of a type, as OpenGL turns it into a float: integers as they
// are, or for colours scaled so that the type's range is -1 or 0 to 1
float read_value(const uint8 *p, uint32 type, bool normalize)
{
	switch (type) {
	case GL_BYTE: { const int v = (int8)p[0]; return normalize ? (2 * v + 1) / 255.0f : v; }
	case GL_UNSIGNED_BYTE: return normalize ? p[0] / 255.0f : p[0];
	case GL_SHORT: { const int v = (int16)be16(p); return normalize ? (2 * v + 1) / 65535.0f : v; }
	case GL_UNSIGNED_SHORT: return normalize ? be16(p) / 65535.0f : be16(p);
	case GL_INT: { const int32 v = (int32)be32(p); return normalize ? (float)((2.0 * v + 1) / 4294967295.0) : v; }
	case GL_UNSIGNED_INT: return normalize ? (float)(be32(p) / 4294967295.0) : be32(p);
	case GL_FLOAT: return bef(p);
	case GL_DOUBLE: return (float)bed(p);
	}
	return 0;
}

float clamp01(float x)
{
	return x < 0 ? 0 : x > 1 ? 1 : x;
}


// --- Matrices, column by column as OpenGL keeps them ---

struct Matrix {
	float m[16];
};

const Matrix IDENTITY = {{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}};

Matrix mul(const Matrix &a, const Matrix &b)
{
	Matrix r;
	for (int c = 0; c < 4; c++)
		for (int i = 0; i < 4; i++)
			r.m[c * 4 + i] = a.m[i] * b.m[c * 4] + a.m[4 + i] * b.m[c * 4 + 1]
				+ a.m[8 + i] * b.m[c * 4 + 2] + a.m[12 + i] * b.m[c * 4 + 3];
	return r;
}

void transform(const Matrix &a, const float *v, float *r)
{
	for (int i = 0; i < 4; i++)
		r[i] = a.m[i] * v[0] + a.m[4 + i] * v[1] + a.m[8 + i] * v[2] + a.m[12 + i] * v[3];
}

bool is_identity(const Matrix &a)
{
	return memcmp(&a, &IDENTITY, sizeof(a)) == 0;
}


// --- Objects ---

// Per share group, excluding the default name but including its storage.
constexpr size_t kMaxTextureNames = 4096;
constexpr uint64_t kTextureBudget = 256ull << 20;

struct Texture {
	uint64_t bytes = 0;
	void *gpu = NULL;
	int w = 0, h = 0, levels = 0;		// Of the GPU texture: level 0 and how many
	uint32 defined = 0;					// The levels given, a bit each
	uint32 base = GL_RGBA;				// Base format of the internal format of level 0
	uint32 internal = GL_RGBA;			// As the guest gave it
	uint32 min_filter = GL_NEAREST_MIPMAP_LINEAR, mag_filter = GL_LINEAR;
	uint32 wrap_s = GL_REPEAT, wrap_t = GL_REPEAT;
	float priority = 1;
};

}	// namespace

struct Shared {
	uint64_t texture_bytes = 0;
	std::map<uint32, Texture> textures;	// Name 0 is the default texture
	uint32 next_texture = 1, next_list = 1;
	std::set<Context *> contexts;
};

namespace {

// A vertex after transformation
struct Vtx {
	float c[4];		// Clip coordinates
	float col[4], back_col[4];
	float stq[3];	// Texture coordinates s, t and q, after the texture matrix
};

// A vertex in window coordinates (y up, as OpenGL's). The GPU takes q into
// its 1/w: see projective().
struct WinV {
	float x, y, z, inv_w, s, t, q;
	float rq;		// 1/q where projective() put q into 1/w, else 0
	const float *col, *back_col;
};

struct ArrayPtr {
	bool on = false;
	int size = 4;
	uint32 type = GL_FLOAT;
	int stride = 0;
	uint32 ptr = 0;
	uint32 step() const { return stride ? stride : size * type_size(type); }
};

using Color = std::array<float, 4>;
using Vec3 = std::array<float, 3>;

struct Light {
	Color ambient = {0, 0, 0, 1};
	Color diffuse = {0, 0, 0, 1};
	Color specular = {0, 0, 0, 1};
	Color position = {0, 0, 1, 0};
	bool enabled = false;
};

struct Material {
	Color ambient = {0.2f, 0.2f, 0.2f, 1};
	Color diffuse = {0.8f, 0.8f, 0.8f, 1};
	Color specular = {0, 0, 0, 1};
	Color emission = {0, 0, 0, 1};
	float shininess = 0;
};

struct Lighting {
	std::array<Light, kLightCount> lights;
	Material materials[2];
	Color ambient = {0.2f, 0.2f, 0.2f, 1};
	uint32 color_face = GL_FRONT_AND_BACK, color_mode = GL_AMBIENT_AND_DIFFUSE;
	bool enabled = false, two_sided = false, local_viewer = false;
	bool normalize = false, color_material = false;

	Lighting() { lights[0].diffuse = lights[0].specular = {1, 1, 1, 1}; }
};

// The state glPushAttrib saves, all of it whatever the mask says
struct Attribs {
	std::set<uint32> enabled;			// For glIsEnabled; the flags below are the ones we use
	bool depth_test = false, blend = false, alpha_test = false, cull = false, texture_2d = false;
	bool scissor_test = false, offset_fill = false, offset_line = false, offset_point = false;
	uint32 depth_func = GL_LESS;
	bool depth_mask = true;
	uint32 blend_src = GL_ONE, blend_dst = GL_ZERO;
	uint32 alpha_func = GL_ALWAYS;
	float alpha_ref = 0;
	uint32 cull_mode = GL_BACK, front_face = GL_CCW;
	uint32 shade_model = GL_SMOOTH;
	uint32 polygon_mode[2] = {GL_FILL, GL_FILL};	// Front, back
	float offset_factor = 0, offset_units = 0;
	float line_width = 1, point_size = 1;
	bool color_mask[4] = {true, true, true, true};
	float clear_color[4] = {0, 0, 0, 0};
	double clear_depth = 1;
	uint32 draw_buffer = GL_BACK, read_buffer = GL_BACK;
	uint32 tex_env_mode = GL_MODULATE;
	float tex_env_color[4] = {0, 0, 0, 0};
	uint32 bound_2d = 0;
	int32 viewport[4] = {0, 0, 0, 0};
	double depth_near = 0, depth_far = 1;
	int32 scissor_box[4] = {0, 0, 0, 0};
	float color[4] = {1, 1, 1, 1};
	float texcoord[4] = {0, 0, 0, 1};
	Vec3 normal = {0, 0, 1};
	Lighting lighting;
};

struct ClientAttribs {
	ArrayPtr vertex, color, texcoord, normal;
	int32 unpack_alignment = 4, unpack_row_length = 0, unpack_skip_rows = 0, unpack_skip_pixels = 0;
	int32 pack_alignment = 4, pack_row_length = 0, pack_skip_rows = 0, pack_skip_pixels = 0;
	bool unpack_swap = false, pack_swap = false;
	bool unpack_lsb = false, pack_lsb = false;           // kept for queries; bitmaps are not drawn
};

// How the texture environment colours a vertex
struct Env {
	bool textured;
	bool kd_color;			// Scale the texture by the vertex colour, or by one
	bool ks_color;			// Add the vertex colour
	bool alpha_one;			// The vertex's alpha is one
};

// What the variants of glVertex, glColor and the rest are
enum { IM_NONE, IM_VERTEX, IM_COLOR, IM_TEXCOORD, IM_NORMAL, IM_MULTITEXCOORD, IM_RASTERPOS, IM_INDEX };
struct Immediate {
	uint8 what = IM_NONE;
	uint8 count = 0;
	uint32 type = 0;
	bool vector = false;
};
Immediate immediate[F_COUNT];

}	// namespace

struct FrameTrace {
	uint32 draw_calls = 0, polygon_calls = 0, empty_draws = 0;
	uint32 array_rejects = 0, clears = 0, polygon_mask = 0;
	uint64 emitted_triangles = 0, emitted_from_polygons = 0;
	std::array<float, 3> first_polygon_depth{};
	uint32 first_polygon_color_mask = 0, first_polygon_depth_func = 0;
};

struct Context {
	Shared *shared;
	Format format;
	void *target = NULL;
	int w = 0, h = 0;
	bool sized = false;
	bool trace_draws = false;
	bool cva_enabled = true;
	FrameTrace frame_trace;
	uint32 error = GL_NO_ERROR;

	std::vector<Matrix> stacks[3];		// Modelview, projection, texture; back() is current
	int matrix_mode = 0;
	Matrix mvp;
	bool mvp_valid = false;
	uint32 mvp_serial = 1;				// Changes with mvp
	bool texture_identity = true;
	bool normal_matrix_valid = false;
	std::array<Vec3, 3> normal_matrix;

	Attribs a;
	ClientAttribs ca;
	std::vector<Attribs> attrib_stack;
	std::vector<ClientAttribs> client_attrib_stack;

	// glLockArraysEXT: positions transformed once
	int lock_first = 0, lock_count = 0;
	std::vector<Vtx> lock_cache;
	std::vector<uint32> lock_serial;	// mvp_serial of each entry, 0 for none

	bool in_begin = false;
	uint32 prim_mode = 0;
	std::vector<Vtx> prim;

	uint32 list_mode = 0;				// Compiling a display list

	// Scratch
	std::vector<rave_gpu::Vertex> out;
	std::vector<Vtx> clip_a, clip_b;
	std::vector<WinV> win;
	std::vector<Vtx> verts;
	std::vector<uint8> index_bytes;
	std::vector<uint32> pixels;
};

namespace {

void set_error(Context *c, uint32 e)
{
	if (c->error == GL_NO_ERROR)
		c->error = e;
}

Matrix &current_matrix(Context *c)
{
	return c->stacks[c->matrix_mode].back();
}

void invalidate_lock_cache(Context *c)
{
	if (c->lock_count > 0)
		std::fill(c->lock_serial.begin(), c->lock_serial.begin() + c->lock_count, 0u);
}

void matrix_changed(Context *c)
{
	if (c->matrix_mode == 0)
		c->normal_matrix_valid = false;
	if (c->matrix_mode == 2)
		c->texture_identity = is_identity(c->stacks[2].back());
	else {
		c->mvp_valid = false;
		c->mvp_serial++;
		if (c->mvp_serial == 0) {
			c->mvp_serial = 1;
			// Prevent a wrapped serial from matching an entry cached 2^32-1 updates ago.
			invalidate_lock_cache(c);
		}
	}
}

const Matrix &get_mvp(Context *c)
{
	if (!c->mvp_valid) {
		c->mvp = mul(c->stacks[1].back(), c->stacks[0].back());
		c->mvp_valid = true;
	}
	return c->mvp;
}

void mult_matrix(Context *c, const Matrix &m)
{
	Matrix &cur = current_matrix(c);
	cur = mul(cur, m);
	matrix_changed(c);
}

bool read_matrix(uint32 msr, uint32 addr, bool dbl, Matrix &m)
{
	uint8 p[128];
	if (!opengl_spike::ReadRam(msr, addr, p, dbl ? 128 : 64))
		return false;
	for (int i = 0; i < 16; i++)
		m.m[i] = dbl ? (float)bed(p + 8 * i) : bef(p + 4 * i);
	for (int i = 0; i < 16; i += 4)
		Note("column %d: %g %g %g %g", i / 4, m.m[i], m.m[i + 1], m.m[i + 2], m.m[i + 3]);
	return true;
}


// --- Textures ---

Texture *find_texture(Context *c, uint32 name)
{
	std::map<uint32, Texture>::iterator i = c->shared->textures.find(name);
	return i == c->shared->textures.end() ? NULL : &i->second;
}

Texture &bound_texture(Context *c)
{
	return c->shared->textures.at(c->a.bound_2d);
}

// The base format of an internal format, or 0 for one that is not
uint32 base_format(uint32 internal)
{
	switch (internal) {
	case 1: case GL_LUMINANCE: case GL_LUMINANCE4: case GL_LUMINANCE8: case GL_LUMINANCE12: case GL_LUMINANCE16:
		return GL_LUMINANCE;
	case 2: case GL_LUMINANCE_ALPHA: case GL_LUMINANCE4_ALPHA4: case GL_LUMINANCE6_ALPHA2:
	case GL_LUMINANCE8_ALPHA8: case GL_LUMINANCE12_ALPHA4: case GL_LUMINANCE12_ALPHA12: case GL_LUMINANCE16_ALPHA16:
		return GL_LUMINANCE_ALPHA;
	case 3: case GL_RGB: case GL_R3_G3_B2: case GL_RGB4: case GL_RGB5: case GL_RGB8: case GL_RGB10:
	case GL_RGB12: case GL_RGB16:
		return GL_RGB;
	case 4: case GL_RGBA: case GL_RGBA2: case GL_RGBA4: case GL_RGB5_A1: case GL_RGBA8: case GL_RGB10_A2:
	case GL_RGBA12: case GL_RGBA16:
		return GL_RGBA;
	case GL_ALPHA: case GL_ALPHA4: case GL_ALPHA8: case GL_ALPHA12: case GL_ALPHA16:
		return GL_ALPHA;
	case GL_INTENSITY: case GL_INTENSITY4: case GL_INTENSITY8: case GL_INTENSITY12: case GL_INTENSITY16:
		return GL_INTENSITY;
	}
	return 0;
}

bool has_alpha(uint32 base)
{
	return base == GL_RGBA || base == GL_LUMINANCE_ALPHA || base == GL_ALPHA || base == GL_INTENSITY;
}

int format_components(uint32 format)
{
	switch (format) {
	case GL_RED: case GL_GREEN: case GL_BLUE: case GL_ALPHA: case GL_LUMINANCE: return 1;
	case GL_LUMINANCE_ALPHA: return 2;
	case GL_RGB: case GL_BGR_EXT: return 3;
	case GL_RGBA: case GL_BGRA_EXT: return 4;
	}
	return 0;
}

// The guest's image as 0xAARRGGBB in the texture's base format. False if
// we cannot read it.
bool unpack_image(Context *c, uint32 msr, uint32 addr, int w, int h, uint32 format, uint32 type, uint32 base, std::vector<uint32> &out)
{
	const int n = format_components(format);
	const int size = type_size(type);
	if (n == 0 || size == 0 || type == GL_DOUBLE) {
		Missing("a texture image format or type");
		Note("format 0x%x, type 0x%x", format, type);
		return false;
	}
	const int row_length = c->ca.unpack_row_length > 0 ? c->ca.unpack_row_length : w;
	const int group = n * size;
	const uint32 align = c->ca.unpack_alignment;
	if (!addr || row_length < w || row_length > MAX_TEXTURE_SIZE ||
	    c->ca.unpack_skip_rows < 0 || c->ca.unpack_skip_pixels < 0 ||
	    c->ca.unpack_skip_rows >= MAX_TEXTURE_SIZE || c->ca.unpack_skip_pixels > row_length - w)
		return false;
	const uint32 row_bytes = (row_length * group + align - 1) / align * align;
	const uint64 start = uint64(addr) + uint64(c->ca.unpack_skip_rows) * row_bytes +
	                     uint32(c->ca.unpack_skip_pixels) * group;
	if (start + uint64(h - 1) * row_bytes + uint32(w) * group > (uint64(1) << 32))
		return false;
	if (c->ca.unpack_swap && size > 1)
		return false;

	out.resize(w * h);
	std::vector<uint8> row(w * group);
	for (int y = 0; y < h; y++) {
		if (!opengl_spike::ReadRam(msr, uint32(start) + uint32(y) * row_bytes,
		                           row.data(), uint32(row.size())))
			return false;
		const uint8 *p = row.data();
		for (int x = 0; x < w; x++, p += group) {
			float v[4];
			for (int i = 0; i < n; i++)
				v[i] = clamp01(read_value(p + i * size, type, true));
			float r = 0, g = 0, b = 0, a = 1;
			switch (format) {
			case GL_RED: r = v[0]; break;
			case GL_GREEN: g = v[0]; break;
			case GL_BLUE: b = v[0]; break;
			case GL_ALPHA: a = v[0]; break;
			case GL_LUMINANCE: r = g = b = v[0]; break;
			case GL_LUMINANCE_ALPHA: r = g = b = v[0]; a = v[1]; break;
			case GL_RGB: r = v[0]; g = v[1]; b = v[2]; break;
			case GL_BGR_EXT: b = v[0]; g = v[1]; r = v[2]; break;
			case GL_RGBA: r = v[0]; g = v[1]; b = v[2]; a = v[3]; break;
			case GL_BGRA_EXT: b = v[0]; g = v[1]; r = v[2]; a = v[3]; break;
			}
			// What the internal format keeps of it
			switch (base) {
			case GL_RGB: a = 1; break;
			case GL_LUMINANCE: g = b = r; a = 1; break;
			case GL_LUMINANCE_ALPHA: g = b = r; break;
			case GL_ALPHA: r = g = b = 1; break;
			case GL_INTENSITY: g = b = a = r; break;
			}
			out[y * w + x] = (uint32)(a * 255 + 0.5f) << 24 | (uint32)(r * 255 + 0.5f) << 16
				| (uint32)(g * 255 + 0.5f) << 8 | (uint32)(b * 255 + 0.5f);
		}
	}
	return true;
}

int level_count(int w, int h)
{
	int n = 1;
	while ((w > 1 || h > 1) && n < MAX_LEVELS + 1) {
		w = w > 1 ? w / 2 : 1;
		h = h > 1 ? h / 2 : 1;
		n++;
	}
	return n;
}

void tex_image(Context *c, const Arg *a, uint32 msr)
{
	const uint32 target = a[0].u;
	const int level = (int32)a[1].u;
	const uint32 internal = a[2].u;
	const int w = (int32)a[3].u, h = (int32)a[4].u, border = (int32)a[5].u;
	const uint32 format = a[6].u, type = a[7].u, pixels = a[8].u;
	const uint32 base = base_format(internal);
	if (target == GL_PROXY_TEXTURE_2D)
		return;
	if (target != GL_TEXTURE_2D) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	if (base == 0) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	if (level < 0 || level >= MAX_LEVELS || w < 0 || h < 0 || w > MAX_TEXTURE_SIZE || h > MAX_TEXTURE_SIZE) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	if (border != 0)
		Missing("texture borders");
	if (w == 0 || h == 0)
		return;

	Texture &t = bound_texture(c);
	const int w0 = w << level, h0 = h << level;
	if (w0 > MAX_TEXTURE_SIZE || h0 > MAX_TEXTURE_SIZE) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	std::vector<uint32> &image = c->pixels;
	if (!pixels)
		image.assign(w * h, 0);
	else if (!unpack_image(c, msr, pixels, w, h, format, type, level ? t.base : base, image)) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	// Publish replacement storage and format only after a successful upload.
	Texture next = t;
	if (level == 0 || !next.gpu) {
		if (!next.gpu || next.w != w0 || next.h != h0) {
			// SDL allocates the entire BGRA8 chain even for a single defined level.
			const int levels = level_count(w0, h0);
			uint64_t bytes = 0;
			for (int i = 0; i < levels; ++i)
				bytes += uint64_t(std::max(1, w0 >> i)) * std::max(1, h0 >> i) * 4;
			const uint64_t total = c->shared->texture_bytes - next.bytes + bytes;
			void *gpu = total <= kTextureBudget ? rave_gpu::TextureNewLevels(w0, h0, levels) : NULL;
			if (!gpu) {
				set_error(c, GL_OUT_OF_MEMORY);
				return;
			}
			next.bytes = bytes;
			next.w = w0;
			next.h = h0;
			next.levels = levels;
			next.gpu = gpu;
			next.defined = 0;
		}
		if (level == 0) {
			next.base = base;
			next.internal = internal;
		}
	} else if (level >= next.levels || (next.w >> level ? next.w >> level : 1) != w || (next.h >> level ? next.h >> level : 1) != h) {
		Note("level %d is %dx%d, not of a %dx%d texture", level, w, h, next.w, next.h);
		return;
	}
	if (!rave_gpu::TextureUpdateRect(next.gpu, level, 0, 0, w, h, image.data())) {
		if (next.gpu != t.gpu)
			rave_gpu::TextureDelete(next.gpu);
		set_error(c, GL_OUT_OF_MEMORY);
		return;
	}
	if (next.gpu != t.gpu) {
		rave_gpu::TextureDelete(t.gpu);
		c->shared->texture_bytes = c->shared->texture_bytes - t.bytes + next.bytes;
	}
	next.defined |= 1u << level;
	t = next;
}

void tex_sub_image(Context *c, const Arg *a, uint32 msr)
{
	const uint32 target = a[0].u;
	const int level = (int32)a[1].u;
	const int x = (int32)a[2].u, y = (int32)a[3].u, w = (int32)a[4].u, h = (int32)a[5].u;
	const uint32 format = a[6].u, type = a[7].u, pixels = a[8].u;
	if (target != GL_TEXTURE_2D) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	Texture &t = bound_texture(c);
	if (!t.gpu || level < 0 || level >= t.levels || !(t.defined & (1u << level))) {
		set_error(c, GL_INVALID_OPERATION);
		return;
	}
	const int lw = t.w >> level ? t.w >> level : 1, lh = t.h >> level ? t.h >> level : 1;
	if (x < 0 || y < 0 || w < 0 || h < 0 || x > lw || y > lh || w > lw - x || h > lh - y) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	if (w == 0 || h == 0 || pixels == 0)
		return;
	if (unpack_image(c, msr, pixels, w, h, format, type, t.base, c->pixels) &&
	    !rave_gpu::TextureUpdateRect(t.gpu, level, x, y, w, h, c->pixels.data()))
		set_error(c, GL_OUT_OF_MEMORY);
}

void tex_parameter(Context *c, uint32 target, uint32 pname, float value)
{
	if (target != GL_TEXTURE_2D) {
		if (target != GL_TEXTURE_1D)
			set_error(c, GL_INVALID_ENUM);
		return;
	}
	Texture &t = bound_texture(c);
	const uint32 v = (uint32)value;
	switch (pname) {
	case GL_TEXTURE_MIN_FILTER: t.min_filter = v; break;
	case GL_TEXTURE_MAG_FILTER: t.mag_filter = v; break;
	case GL_TEXTURE_WRAP_S: t.wrap_s = v; break;
	case GL_TEXTURE_WRAP_T: t.wrap_t = v; break;
	case GL_TEXTURE_PRIORITY: t.priority = value; break;
	case GL_TEXTURE_BORDER_COLOR: break;
	default: set_error(c, GL_INVALID_ENUM); break;
	}
}

void delete_texture(Context *c, uint32 name)
{
	if (name == 0)
		return;
	std::map<uint32, Texture>::iterator i = c->shared->textures.find(name);
	if (i == c->shared->textures.end())
		return;
	if (i->second.gpu)
		rave_gpu::TextureDelete(i->second.gpu);
	c->shared->texture_bytes -= i->second.bytes;
	c->shared->textures.erase(i);
	for (std::set<Context *>::iterator k = c->shared->contexts.begin(); k != c->shared->contexts.end(); ++k) {
		if ((*k)->a.bound_2d == name)
			(*k)->a.bound_2d = 0;
		// A later PopAttrib must not recreate a deleted name outside the cap.
		for (auto &saved : (*k)->attrib_stack)
			if (saved.bound_2d == name)
				saved.bound_2d = 0;
	}
}


// --- Drawing state ---

uint32 blend_factor(uint32 f)
{
	switch (f) {
	case GL_ZERO: return rave_gpu::BF_ZERO;
	case GL_ONE: return rave_gpu::BF_ONE;
	case GL_SRC_COLOR: return rave_gpu::BF_SRC_COLOR;
	case GL_ONE_MINUS_SRC_COLOR: return rave_gpu::BF_ONE_MINUS_SRC_COLOR;
	case GL_SRC_ALPHA: return rave_gpu::BF_SRC_ALPHA;
	case GL_ONE_MINUS_SRC_ALPHA: return rave_gpu::BF_ONE_MINUS_SRC_ALPHA;
	case GL_DST_ALPHA: return rave_gpu::BF_DST_ALPHA;
	case GL_ONE_MINUS_DST_ALPHA: return rave_gpu::BF_ONE_MINUS_DST_ALPHA;
	case GL_DST_COLOR: return rave_gpu::BF_DST_COLOR;
	case GL_ONE_MINUS_DST_COLOR: return rave_gpu::BF_ONE_MINUS_DST_COLOR;
	case GL_SRC_ALPHA_SATURATE: return rave_gpu::BF_SRC_ALPHA_SATURATE;
	}
	return rave_gpu::BF_ONE;
}

// OpenGL's comparison functions in the engine's numbering
uint32 compare_func(uint32 f)
{
	if (f == GL_NEVER)
		return 8;
	if (f > GL_NEVER && f <= GL_ALWAYS)
		return f - GL_NEVER;
	return 7;
}

// The rectangle drawing is confined to, in the target's pixels (y down)
void set_scissor(Context *c, rave_gpu::State &s, bool viewport)
{
	int x0 = 0, y0 = 0, x1 = c->w, y1 = c->h;		// OpenGL's way up
	if (viewport) {
		x0 = c->a.viewport[0]; y0 = c->a.viewport[1];
		x1 = x0 + c->a.viewport[2]; y1 = y0 + c->a.viewport[3];
	}
	if (c->a.scissor_test) {
		const int *b = c->a.scissor_box;
		if (b[0] > x0) x0 = b[0];
		if (b[1] > y0) y0 = b[1];
		if (b[0] + b[2] < x1) x1 = b[0] + b[2];
		if (b[1] + b[3] < y1) y1 = b[1] + b[3];
	}
	if (x1 < x0) x1 = x0;
	if (y1 < y0) y1 = y0;
	s.scissor = true;
	s.sx = x0;
	s.sy = c->h - y1;
	s.sw = x1 - x0;
	s.sh = y1 - y0;
}

// The state to draw with now. False if nothing would be drawn.
bool make_state(Context *c, rave_gpu::State &s, Env &env)
{
	const Attribs &a = c->a;
	if (a.alpha_test && a.alpha_func == GL_NEVER)
		return false;
	s.z_func = a.depth_test && c->format.depth ? compare_func(a.depth_func) : 0;
	s.z_write = a.depth_mask;
	if (a.blend) {
		s.src_factor = blend_factor(a.blend_src);
		s.dst_factor = blend_factor(a.blend_dst);
	} else {
		s.src_factor = rave_gpu::BF_ONE;
		s.dst_factor = rave_gpu::BF_ZERO;
	}
	s.color_mask_off = (a.color_mask[0] ? 0 : 1) | (a.color_mask[1] ? 0 : 2) | (a.color_mask[2] ? 0 : 4)
		| (a.color_mask[3] && c->format.alpha ? 0 : 8);
	if (a.alpha_test && a.alpha_func != GL_ALWAYS) {
		s.alpha_func = compare_func(a.alpha_func);
		s.alpha_ref = clamp01(a.alpha_ref);
	}
	set_scissor(c, s, true);

	env.textured = env.kd_color = env.ks_color = env.alpha_one = false;
	if (!a.texture_2d)
		return true;
	const Texture *t = find_texture(c, a.bound_2d);
	if (!t || !t->gpu || !(t->defined & 1))
		return true;
	const bool mip = t->min_filter != GL_NEAREST && t->min_filter != GL_LINEAR;
	int max_level = 0;
	if (mip)
		while (max_level + 1 < t->levels && (t->defined & (2u << max_level)))
			max_level++;
	s.texture = t->gpu;
	s.filter = t->mag_filter == GL_LINEAR;
	s.sample = rave_gpu::SAMPLE_GIVEN;
	if (t->min_filter == GL_LINEAR || t->min_filter == GL_LINEAR_MIPMAP_NEAREST || t->min_filter == GL_LINEAR_MIPMAP_LINEAR)
		s.sample |= rave_gpu::SAMPLE_MIN_LINEAR;
	if (t->min_filter == GL_NEAREST_MIPMAP_NEAREST || t->min_filter == GL_LINEAR_MIPMAP_NEAREST)
		s.sample |= rave_gpu::SAMPLE_MIP_NEAREST;
	if (t->min_filter == GL_NEAREST_MIPMAP_LINEAR || t->min_filter == GL_LINEAR_MIPMAP_LINEAR)
		s.sample |= rave_gpu::SAMPLE_MIP_LINEAR;
	if (t->wrap_s != GL_REPEAT)
		s.sample |= rave_gpu::SAMPLE_CLAMP_S;
	if (t->wrap_t != GL_REPEAT)
		s.sample |= rave_gpu::SAMPLE_CLAMP_T;
	s.max_level = max_level;

	env.textured = true;
	switch (a.tex_env_mode) {
	case GL_REPLACE:
		s.tex_op = t->base == GL_ALPHA ? 1 : 0;
		env.kd_color = t->base == GL_ALPHA;
		env.alpha_one = has_alpha(t->base);
		break;
	case GL_DECAL:
		s.tex_op = 4;
		break;
	case GL_ADD:
		s.tex_op = 3;
		env.ks_color = true;
		break;
	case GL_BLEND:
		Missing("GL_BLEND texture environment (drawn as GL_MODULATE)");
		// Fall through
	default:
		s.tex_op = 1;
		env.kd_color = true;
		break;
	}
	return true;
}


// --- Lighting ---

float dot(const Vec3 &a, const Vec3 &b)
{
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

Vec3 cross(const Vec3 &a, const Vec3 &b)
{
	return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

Vec3 unit_vector(const Vec3 &v)
{
	const float length = hypotf(hypotf(v[0], v[1]), v[2]);
	if (!(length > 0) || !isfinite(length))
		return {};
	return {v[0] / length, v[1] / length, v[2] / length};
}

Vec3 eye_normal(Context *c, const Vec3 &normal)
{
	auto &matrix = c->normal_matrix;
	if (!c->normal_matrix_valid) {
		const float *mv = c->stacks[0].back().m;
		const Vec3 x = {mv[0], mv[1], mv[2]}, y = {mv[4], mv[5], mv[6]}, z = {mv[8], mv[9], mv[10]};
		// Cofactor columns give the inverse transpose, including reflected and nonuniform scales.
		matrix = {cross(y, z), cross(z, x), cross(x, y)};
		const float determinant = dot(x, matrix[0]);
		if (determinant != 0 && isfinite(determinant)) {
			for (Vec3 &column : matrix)
				for (float &component : column)
					component /= determinant;
		} else {
			matrix = {};
		}
		c->normal_matrix_valid = true;
	}
	Vec3 result;
	for (size_t i = 0; i < result.size(); ++i)
		result[i] = matrix[0][i] * normal[0] + matrix[1][i] * normal[1] + matrix[2][i] * normal[2];
	return c->a.lighting.normalize ? unit_vector(result) : result;
}

void material_color(Material &material, uint32 name, const Color &value)
{
	switch (name) {
	case GL_AMBIENT: material.ambient = value; break;
	case GL_DIFFUSE: material.diffuse = value; break;
	case GL_SPECULAR: material.specular = value; break;
	case GL_EMISSION: material.emission = value; break;
	case GL_AMBIENT_AND_DIFFUSE: material.ambient = material.diffuse = value; break;
	}
}

bool selects_face(uint32 face, unsigned side)
{
	return face == GL_FRONT_AND_BACK || face == (side == 0 ? GL_FRONT : GL_BACK);
}

bool valid_face(uint32 face)
{
	return face == GL_FRONT || face == GL_BACK || face == GL_FRONT_AND_BACK;
}

bool valid_material_color(uint32 name)
{
	return name == GL_AMBIENT || name == GL_DIFFUSE || name == GL_SPECULAR ||
	       name == GL_EMISSION || name == GL_AMBIENT_AND_DIFFUSE;
}

void track_current_color(Attribs &a)
{
	auto &lighting = a.lighting;
	if (!lighting.color_material)
		return;
	const Color color = {a.color[0], a.color[1], a.color[2], a.color[3]};
	for (unsigned side = 0; side < 2; ++side)
		if (selects_face(lighting.color_face, side))
			material_color(lighting.materials[side], lighting.color_mode, color);
}

void light_vertex(Context *c, const float *position, const Vec3 &normal, const float *color, Vtx &v)
{
	const Lighting &lighting = c->a.lighting;
	const auto n = eye_normal(c, normal);
	float p[4];
	transform(c->stacks[0].back(), position, p);
	const float w = p[3] != 0 ? p[3] : 1;
	const Vec3 eye = {p[0] / w, p[1] / w, p[2] / w};
	const Vec3 viewer = lighting.local_viewer ? unit_vector({-eye[0], -eye[1], -eye[2]}) : Vec3{0, 0, 1};

	for (unsigned side = 0; side < (lighting.two_sided ? 2u : 1u); ++side) {
		Material material = lighting.materials[side];
		if (lighting.color_material && selects_face(lighting.color_face, side))
			material_color(material, lighting.color_mode, {color[0], color[1], color[2], color[3]});
		float *output = side == 0 ? v.col : v.back_col;
		for (unsigned i = 0; i < 3; ++i)
			output[i] = material.emission[i] + material.ambient[i] * lighting.ambient[i];
		const float sign = side == 0 ? 1 : -1;
		for (const Light &light : lighting.lights) {
			if (!light.enabled)
				continue;
			const Color &p = light.position;
			const Vec3 direction = p[3] == 0 ? unit_vector({p[0], p[1], p[2]}) :
			    unit_vector({p[0] / p[3] - eye[0], p[1] / p[3] - eye[1], p[2] / p[3] - eye[2]});
			const float diffuse = fmaxf(0, sign * dot(n, direction));
			float specular = 0;
			if (diffuse > 0) {
				const Vec3 halfway = unit_vector({direction[0] + viewer[0], direction[1] + viewer[1],
				                                  direction[2] + viewer[2]});
				specular = powf(fmaxf(0, sign * dot(n, halfway)), material.shininess);
			}
			for (unsigned i = 0; i < 3; ++i)
				output[i] += material.ambient[i] * light.ambient[i] +
				             diffuse * material.diffuse[i] * light.diffuse[i] +
				             specular * material.specular[i] * light.specular[i];
		}
		for (unsigned i = 0; i < 3; ++i)
			output[i] = fminf(1, fmaxf(0, output[i]));
		output[3] = clamp01(material.diffuse[3]);
	}
}

bool read_light_values(uint32 msr, uint32 address, Color &values, unsigned count = 4)
{
	uint8 bytes[4 * 4];
	if (!opengl_spike::ReadRam(msr, address, bytes, 4 * count))
		return false;
	for (unsigned i = 0; i < count; ++i) {
		values[i] = bef(bytes + 4 * i);
		if (!isfinite(values[i]))
			return false;
	}
	return true;
}

// --- Vertices ---

// A vertex's colour and texture coordinates
void vtx_attribs(Context *c, const float *col, const float *tex, Vtx &v)
{
	for (int i = 0; i < 4; i++)
		v.col[i] = v.back_col[i] = clamp01(col[i]);
	// s, t and q are interpolated across a primitive and divided at each
	// pixel. Engines that transform their own vertices give positions
	// already projected and 1/w in q, for textures in perspective.
	if (c->texture_identity) {
		v.stq[0] = tex[0];
		v.stq[1] = tex[1];
		v.stq[2] = tex[3];
	} else {
		float t[4];
		transform(c->stacks[2].back(), tex, t);
		v.stq[0] = t[0];
		v.stq[1] = t[1];
		v.stq[2] = t[3];
	}
}

// A vertex from the current values and a position in object coordinates
void make_vtx(Context *c, const float *pos, const float *col, const float *tex, Vtx &v,
              const Vec3 &normal)
{
	transform(get_mvp(c), pos, v.c);
	vtx_attribs(c, col, tex, v);
	if (c->a.lighting.enabled)
		light_vertex(c, pos, normal, col, v);
}

// Components of an array's element; false if the guest's memory is not there
bool read_array(const ArrayPtr &p, int i, float *out, bool normalize, uint32 msr,
                opengl_spike::ReadPageCache *page_cache = nullptr)
{
	const int size = type_size(p.type);
	if (!p.ptr || size == 0 || p.size < 1 || p.size > 4 || p.stride < 0 || i < 0)
		return false;
	const uint64 addr = uint64(p.ptr) + uint64(i) * uint32(p.step());
	const uint32 bytes = uint32(p.size * size);
	uint8 src[32];
	const uint8 *src_ptr = nullptr;
	if (page_cache) {
		if (addr > UINT32_MAX)
			return false;
		src_ptr = page_cache->ReadInlineOrCopy(msr, uint32(addr), bytes, src);
		if (!src_ptr)
			return false;
	} else {
		if (addr > UINT32_MAX || !opengl_spike::ReadRam(msr, uint32(addr), src, bytes))
			return false;
		src_ptr = src;
	}
	if (p.type == GL_FLOAT)
		for (int k = 0; k < p.size; k++)
			out[k] = bef(src_ptr + 4 * k);
	else
		for (int k = 0; k < p.size; k++)
			out[k] = read_value(src_ptr + k * size, p.type, normalize);
	return true;
}

// Element i of the enabled arrays; false if there is no vertex
bool array_element(Context *c, int i, Vtx &v, bool update_current, uint32 msr,
                   opengl_spike::ReadPageCache *page_cache = nullptr)
{
	float col[4] = {0, 0, 0, 1}, tex[4];
	Vec3 normal = c->a.normal;
	const float *colp = c->a.color, *texp = c->a.texcoord;
	if (c->ca.color.on) {
		if (read_array(c->ca.color, i, col, true, msr, page_cache))
			colp = col;
	}
	if (c->ca.texcoord.on) {
		tex[1] = tex[2] = 0;
		tex[3] = 1;
		if (read_array(c->ca.texcoord, i, tex, false, msr, page_cache))
			texp = tex;
	}
	if (c->ca.normal.on && (c->a.lighting.enabled || update_current) &&
	    !read_array(c->ca.normal, i, normal.data(), true, msr, page_cache))
		return false;
	if (update_current) {
		if (colp == col) {
			memcpy(c->a.color, col, sizeof(col));
			track_current_color(c->a);
		}
		c->a.normal = normal;
		if (texp == tex)
			memcpy(c->a.texcoord, tex, sizeof(tex));
	}
	if (!c->ca.vertex.on)
		return false;

	// Positions of locked arrays are transformed once per MVP serial.
	// Guard i >= lock_first before subtracting to avoid signed overflow when i < 0.
	if (c->cva_enabled && !c->a.lighting.enabled && c->lock_count > 0 &&
	    i >= c->lock_first && i - c->lock_first < c->lock_count) {
		const int k = i - c->lock_first;
		Vtx &cached = c->lock_cache[k];
		if (c->lock_serial[k] != c->mvp_serial) {
			float pos[4] = {0, 0, 0, 1};
			if (!read_array(c->ca.vertex, i, pos, false, msr, page_cache))
				return false;
			transform(get_mvp(c), pos, cached.c);
			c->lock_serial[k] = c->mvp_serial;
		}
		memcpy(v.c, cached.c, sizeof(v.c));
		vtx_attribs(c, colp, texp, v);
		return true;
	}

	float pos[4] = {0, 0, 0, 1};
	if (!read_array(c->ca.vertex, i, pos, false, msr, page_cache))
		return false;
	make_vtx(c, pos, colp, texp, v, normal);
	return true;
}


// --- Primitives ---

const float W_MIN = 1e-5f;

// Distance of a vertex inside each clipping plane
inline float plane_dist(const Vtx &v, int plane)
{
	switch (plane) {
	case 0: return v.c[3] - W_MIN;		// w > 0
	case 1: return v.c[2] + v.c[3];		// z >= -w
	default: return v.c[3] - v.c[2];	// z <= w
	}
}

inline bool needs_clip(const Vtx &v)
{
	return v.c[3] < W_MIN || v.c[2] < -v.c[3] || v.c[2] > v.c[3];
}

void lerp(const Vtx &a, const Vtx &b, float t, Vtx &r)
{
	for (int i = 0; i < 4; i++) {
		r.c[i] = a.c[i] + t * (b.c[i] - a.c[i]);
		r.col[i] = a.col[i] + t * (b.col[i] - a.col[i]);
		r.back_col[i] = a.back_col[i] + t * (b.back_col[i] - a.back_col[i]);
	}
	for (int i = 0; i < 3; i++)
		r.stq[i] = a.stq[i] + t * (b.stq[i] - a.stq[i]);
}

void to_window(Context *c, const Vtx &v, WinV &w)
{
	const float inv_w = 1.0f / v.c[3];
	const int32 *vp = c->a.viewport;
	w.x = vp[0] + (v.c[0] * inv_w + 1) * vp[2] * 0.5f;
	w.y = vp[1] + (v.c[1] * inv_w + 1) * vp[3] * 0.5f;
	w.z = (float)(c->a.depth_near + (v.c[2] * inv_w + 1) * 0.5 * (c->a.depth_far - c->a.depth_near));
	w.inv_w = inv_w;
	w.s = v.stq[0];
	w.t = v.stq[1];
	w.q = v.stq[2];
	w.rq = 0;
	w.col = v.col;
	w.back_col = v.back_col;
}

// The texture coordinates of a primitive's vertices, ready for emit. The GPU
// divides what it interpolates by w only, so q goes into the 1/w it is
// given: u = s/w, v = t/w and 1/w' = q/w interpolate to s/q and t/q at each
// pixel. Scaling all of a primitive's s, t and q alike changes nothing, so
// they are scaled to make the largest q 1. Where q is 1 throughout, as for
// most programs, nothing changes. Untextured, or where q is 0 or of both
// signs, s and t are divided by q at the vertices instead, as before.
//
// q/w would weigh the colours too, where OpenGL has 1/w. So each vertex
// also gets rq = 1/q, and the shaders multiply its colours by it and divide
// what they interpolate by rq interpolated: colours by 1/w again. Where the
// smallest q is 1e-30 of the largest or less, rq stays 0 and q/w weighs the
// colours. So it does on Direct3D until dxc has rebuilt its shaders, which
// do not read rq before (see rave_gpu.cpp).
void projective(WinV *v, int n, const Env &env)
{
	bool ones = true;
	float qmax = 0;
	for (int i = 0; i < n; i++) {
		ones = ones && v[i].q == 1;
		if (fabsf(v[i].q) > fabsf(qmax))
			qmax = v[i].q;
	}
	if (ones)
		return;
	bool apart = env.textured && qmax != 0 && std::isfinite(qmax);
	for (int i = 0; i < n && apart; i++)
		apart = (v[i].q > 0) == (qmax > 0) && v[i].q != 0;
	if (apart) {
		const float k = 1 / qmax;
		bool rq = true;
		for (int i = 0; i < n; i++) {
			v[i].s *= k;
			v[i].t *= k;
			v[i].rq = qmax / v[i].q;
			rq = rq && v[i].rq < 1e30f;		// Else the colours times rq could overflow
			v[i].q = v[i].q == qmax ? 1 : v[i].q * k;
		}
		for (int i = 0; i < n && !rq; i++)
			v[i].rq = 0;
		return;
	}
	for (int i = 0; i < n; i++) {
		if (v[i].q != 0) {
			v[i].s /= v[i].q;
			v[i].t /= v[i].q;
		}
		v[i].q = 1;
	}
}

void emit(Context *c, const WinV &w, const float *col, const Env &env, float z_offset)
{
	rave_gpu::Vertex o;
	o.x = w.x;
	o.y = c->h - w.y;
	o.z = w.z + z_offset;
	o.inv_w = w.inv_w * w.q;
	o.r = col[0]; o.g = col[1]; o.b = col[2];
	o.a = env.alpha_one ? 1 : col[3];
	o.u = w.s * w.inv_w;
	o.v = w.t * w.inv_w;
	o.rq = w.rq;
	if (env.kd_color) {
		o.kr = col[0]; o.kg = col[1]; o.kb = col[2];
	} else
		o.kr = o.kg = o.kb = 1;
	if (env.ks_color) {
		o.sr = col[0]; o.sg = col[1]; o.sb = col[2];
	} else
		o.sr = o.sg = o.sb = 0;
	c->out.push_back(o);
}

// The steepest slope of depth across a polygon, for glPolygonOffset
float depth_slope(const WinV *v, int n)
{
	for (int i = 1; i + 1 < n; i++) {
		const float ax = v[i].x - v[0].x, ay = v[i].y - v[0].y, az = v[i].z - v[0].z;
		const float bx = v[i + 1].x - v[0].x, by = v[i + 1].y - v[0].y, bz = v[i + 1].z - v[0].z;
		const float nz = ax * by - ay * bx;
		if (fabsf(nz) < 1e-6f)
			continue;
		const float dzdx = fabsf((ay * bz - az * by) / nz), dzdy = fabsf((az * bx - ax * bz) / nz);
		return dzdx > dzdy ? dzdx : dzdy;
	}
	return 0;
}

void draw_segment(Context *c, const WinV &a, const WinV &b, const float *col_a, const float *col_b, const Env &env, float width)
{
	float dx = b.x - a.x, dy = b.y - a.y;
	const float len = sqrtf(dx * dx + dy * dy);
	if (len < 1e-6f) {
		dx = 1;
		dy = 0;
	} else {
		dx /= len;
		dy /= len;
	}
	const float hw = (width < 1 ? 1 : width) * 0.5f;
	const float nx = -dy * hw, ny = dx * hw;
	WinV q[4] = {a, a, b, b};
	q[0].x += nx; q[0].y += ny;
	q[1].x -= nx; q[1].y -= ny;
	q[2].x -= nx; q[2].y -= ny;
	q[3].x += nx; q[3].y += ny;
	const float *cols[4] = {col_a, col_a, col_b, col_b};
	static const int order[6] = {0, 1, 2, 0, 2, 3};
	for (int i = 0; i < 6; i++)
		emit(c, q[order[i]], cols[order[i]], env, 0);
}

void draw_point_win(Context *c, const WinV &p, const float *col, const Env &env)
{
	const float hs = (c->a.point_size < 1 ? 1 : c->a.point_size) * 0.5f;
	WinV q[4] = {p, p, p, p};
	q[0].x -= hs; q[0].y -= hs;
	q[1].x += hs; q[1].y -= hs;
	q[2].x += hs; q[2].y += hs;
	q[3].x -= hs; q[3].y += hs;
	static const int order[6] = {0, 1, 2, 0, 2, 3};
	for (int i = 0; i < 6; i++)
		emit(c, q[order[i]], col, env, 0);
}

// A line in clip coordinates
void draw_line(Context *c, const Vtx &a0, const Vtx &b0, const float *flat, const Env &env)
{
	Vtx a = a0, b = b0;
	for (int plane = 0; plane < 3; plane++) {
		const float da = plane_dist(a, plane), db = plane_dist(b, plane);
		if (da < 0 && db < 0)
			return;
		if (da < 0) {
			Vtx t;
			lerp(a, b, da / (da - db), t);
			a = t;
		} else if (db < 0) {
			Vtx t;
			lerp(b, a, db / (db - da), t);
			b = t;
		}
	}
	WinV wv[2];
	to_window(c, a, wv[0]);
	to_window(c, b, wv[1]);
	projective(wv, 2, env);
	const WinV &wa = wv[0], &wb = wv[1];
	draw_segment(c, wa, wb, flat ? flat : a.col, flat ? flat : b.col, env, c->a.line_width);
}

void draw_point(Context *c, const Vtx &v, const Env &env)
{
	if (needs_clip(v))
		return;
	WinV w;
	to_window(c, v, w);
	projective(&w, 1, env);
	draw_point_win(c, w, v.col, env);
}

// Keep the original provoking vertex even when clipping removes it.
void draw_polygon(Context *c, const Vtx *const *in, int n, const Vtx *provoking, const Env &env)
{
	if (n < 3)
		return;
	bool clip = false;
	for (int i = 0; i < n; i++)
		if (needs_clip(*in[i])) {
			clip = true;
			break;
		}

	std::vector<WinV> &win = c->win;
	win.clear();
	if (clip) {
		std::vector<Vtx> &src = c->clip_a, &dst = c->clip_b;
		src.clear();
		for (int i = 0; i < n; i++)
			src.push_back(*in[i]);
		for (int plane = 0; plane < 3 && src.size() >= 3; plane++) {
			dst.clear();
			for (size_t i = 0; i < src.size(); i++) {
				const Vtx &p = src[i], &q = src[(i + 1) % src.size()];
				const float dp = plane_dist(p, plane), dq = plane_dist(q, plane);
				if (dp >= 0)
					dst.push_back(p);
				if ((dp >= 0) != (dq >= 0)) {
					Vtx t;
					lerp(p, q, dp / (dp - dq), t);
					dst.push_back(t);
				}
			}
			src.swap(dst);
		}
		if (src.size() < 3)
			return;
		win.resize(src.size());
		for (size_t i = 0; i < src.size(); i++)
			to_window(c, src[i], win[i]);
		// The colours point into src, which stays put until the next polygon
	} else {
		win.resize(n);
		for (int i = 0; i < n; i++)
			to_window(c, *in[i], win[i]);
	}
	const int m = (int)win.size();
	projective(&win[0], m, env);

	// Which way it faces, from its area in window coordinates
	float area = 0;
	for (int i = 0; i < m; i++) {
		const WinV &p = win[i], &q = win[(i + 1) % m];
		area += p.x * q.y - q.x * p.y;
	}
	const bool front = (area > 0) == (c->a.front_face == GL_CCW);
	if (c->a.cull) {
		const uint32 cm = c->a.cull_mode;
		if (cm == GL_FRONT_AND_BACK || (cm == GL_FRONT && front) || (cm == GL_BACK && !front))
			return;
	}

	const bool back_lit = !front && c->a.lighting.enabled && c->a.lighting.two_sided;
	if (back_lit)
		for (WinV &vertex : win)
			vertex.col = vertex.back_col;
	const float *flat = provoking ? (back_lit ? provoking->back_col : provoking->col) : nullptr;

	const uint32 mode = c->a.polygon_mode[front ? 0 : 1];
	bool offset = mode == GL_FILL ? c->a.offset_fill : mode == GL_LINE ? c->a.offset_line : c->a.offset_point;
	float z_offset = 0;
	if (offset && (c->a.offset_factor != 0 || c->a.offset_units != 0))
		z_offset = c->a.offset_factor * depth_slope(&win[0], m) + c->a.offset_units * (1.0f / (1 << 23));

	if (mode == GL_LINE) {
		for (int i = 0; i < m; i++) {
			WinV a = win[i], b = win[(i + 1) % m];
			a.z += z_offset;
			b.z += z_offset;
			draw_segment(c, a, b, flat ? flat : a.col, flat ? flat : b.col, env, c->a.line_width);
		}
		return;
	}
	if (mode == GL_POINT) {
		for (int i = 0; i < m; i++) {
			WinV p = win[i];
			p.z += z_offset;
			draw_point_win(c, p, flat ? flat : p.col, env);
		}
		return;
	}
	for (int i = 1; i + 1 < m; i++) {
		emit(c, win[0], flat ? flat : win[0].col, env, z_offset);
		emit(c, win[i], flat ? flat : win[i].col, env, z_offset);
		emit(c, win[i + 1], flat ? flat : win[i + 1].col, env, z_offset);
	}
}

// Vertices as glBegin's mode puts them together
void draw_prims(Context *c, uint32 mode, const Vtx *v, int n)
{
	if (!c->target || n <= 0 || c->list_mode == GL_COMPILE)
		return;
	const bool polygons = mode >= GL_TRIANGLES;
	if (c->trace_draws) {
		++c->frame_trace.draw_calls;
		if (polygons) {
			++c->frame_trace.polygon_calls;
			c->frame_trace.polygon_mask |= 1u << mode;
		}
	}
	rave_gpu::State s;
	Env env;
	if (!make_state(c, s, env)) {
		if (c->trace_draws)
			++c->frame_trace.empty_draws;
		return;
	}
	const bool flat = c->a.shade_model == GL_FLAT;
	c->out.clear();
	const Vtx *p[4];
	switch (mode) {
	case GL_POINTS:
		for (int i = 0; i < n; i++)
			draw_point(c, v[i], env);
		break;
	case GL_LINES:
		for (int i = 0; i + 1 < n; i += 2)
			draw_line(c, v[i], v[i + 1], flat ? v[i + 1].col : NULL, env);
		break;
	case GL_LINE_STRIP:
	case GL_LINE_LOOP:
		for (int i = 0; i + 1 < n; i++)
			draw_line(c, v[i], v[i + 1], flat ? v[i + 1].col : NULL, env);
		if (mode == GL_LINE_LOOP && n > 2)
			draw_line(c, v[n - 1], v[0], flat ? v[0].col : NULL, env);
		break;
	case GL_TRIANGLES:
		for (int i = 0; i + 2 < n; i += 3) {
			p[0] = &v[i]; p[1] = &v[i + 1]; p[2] = &v[i + 2];
			draw_polygon(c, p, 3, flat ? &v[i + 2] : nullptr, env);
		}
		break;
	case GL_TRIANGLE_STRIP:
		for (int i = 0; i + 2 < n; i++) {
			if (i & 1) {
				p[0] = &v[i + 1]; p[1] = &v[i];
			} else {
				p[0] = &v[i]; p[1] = &v[i + 1];
			}
			p[2] = &v[i + 2];
			draw_polygon(c, p, 3, flat ? &v[i + 2] : nullptr, env);
		}
		break;
	case GL_TRIANGLE_FAN:
		for (int i = 1; i + 1 < n; i++) {
			p[0] = &v[0]; p[1] = &v[i]; p[2] = &v[i + 1];
			draw_polygon(c, p, 3, flat ? &v[i + 1] : nullptr, env);
		}
		break;
	case GL_QUADS:
		for (int i = 0; i + 3 < n; i += 4) {
			p[0] = &v[i]; p[1] = &v[i + 1]; p[2] = &v[i + 2]; p[3] = &v[i + 3];
			draw_polygon(c, p, 4, flat ? &v[i + 3] : nullptr, env);
		}
		break;
	case GL_QUAD_STRIP:
		for (int i = 0; i + 3 < n; i += 2) {
			p[0] = &v[i]; p[1] = &v[i + 1]; p[2] = &v[i + 3]; p[3] = &v[i + 2];
			draw_polygon(c, p, 4, flat ? &v[i + 3] : nullptr, env);
		}
		break;
	case GL_POLYGON: {
		std::vector<const Vtx *> pp(n);
		for (int i = 0; i < n; i++)
			pp[i] = &v[i];
		draw_polygon(c, &pp[0], n, flat ? &v[0] : nullptr, env);
		break;
	}
	}
	if (c->trace_draws) {
		auto &trace = c->frame_trace;
		const size_t triangles = c->out.size() / 3;
		trace.empty_draws += triangles == 0;
		trace.emitted_triangles += triangles;
		if (polygons && triangles) {
			if (!trace.emitted_from_polygons) {
				for (size_t i = 0; i < 3; ++i)
					trace.first_polygon_depth[i] = c->out[i].z;
				trace.first_polygon_depth_func = s.z_func;
				trace.first_polygon_color_mask = s.color_mask_off;
			}
			trace.emitted_from_polygons += triangles;
		}
	}
	if (!c->out.empty())
		rave_gpu::Draw(c->target, s, &c->out[0], (int)c->out.size());
}

void clear(Context *c, uint32 mask)
{
	if (mask & GL_STENCIL_BUFFER_BIT)
		Missing("the stencil buffer");
	if (mask & GL_ACCUM_BUFFER_BIT)
		Missing("the accumulation buffer");
	if (!c->target || c->list_mode == GL_COMPILE)
		return;
	const Attribs &a = c->a;
	const bool any_color = a.color_mask[0] || a.color_mask[1] || a.color_mask[2] || (a.color_mask[3] && c->format.alpha);
	const bool color = (mask & GL_COLOR_BUFFER_BIT) && any_color;
	const bool depth = (mask & GL_DEPTH_BUFFER_BIT) && c->format.depth && a.depth_mask;
	if (!color && !depth)
		return;
	if (c->trace_draws)
		++c->frame_trace.clears;

	rave_gpu::State s;
	set_scissor(c, s, false);
	const bool whole = s.sx <= 0 && s.sy <= 0 && s.sx + s.sw >= c->w && s.sy + s.sh >= c->h;
	const bool all_color = a.color_mask[0] && a.color_mask[1] && a.color_mask[2];
	float argb[4] = {c->format.alpha ? clamp01(a.clear_color[3]) : 1, clamp01(a.clear_color[0]),
		clamp01(a.clear_color[1]), clamp01(a.clear_color[2])};
	if (whole && (!color || all_color) && (!depth || a.clear_depth >= 1)) {
		rave_gpu::Clear(c->target, color, depth, argb);
		return;
	}

	// Part of the target, or not all of it: a rectangle that writes what is cleared
	s.z_func = depth ? 7 : 0;
	s.z_write = depth;
	s.src_factor = rave_gpu::BF_ONE;
	s.dst_factor = rave_gpu::BF_ZERO;
	s.color_mask_off = color ? (a.color_mask[0] ? 0 : 1) | (a.color_mask[1] ? 0 : 2) | (a.color_mask[2] ? 0 : 4)
		| (a.color_mask[3] && c->format.alpha ? 0 : 8) : 0xf;
	const float z = (float)(a.clear_depth < 0 ? 0 : a.clear_depth > 1 ? 1 : a.clear_depth);
	rave_gpu::Vertex q[4];
	memset(q, 0, sizeof(q));
	const float x0 = s.sx, y0 = s.sy, x1 = s.sx + s.sw, y1 = s.sy + s.sh;
	const float xs[4] = {x0, x1, x1, x0}, ys[4] = {y0, y0, y1, y1};
	for (int i = 0; i < 4; i++) {
		q[i].x = xs[i]; q[i].y = ys[i]; q[i].z = z; q[i].inv_w = 1;
		q[i].r = argb[1]; q[i].g = argb[2]; q[i].b = argb[3]; q[i].a = argb[0];
		q[i].kr = q[i].kg = q[i].kb = 1;
	}
	const rave_gpu::Vertex tri[6] = {q[0], q[1], q[2], q[0], q[2], q[3]};
	rave_gpu::Draw(c->target, s, tri, 6);
}


// --- Queries ---

// Values of a glGet query, and whether they are colours (which glGetIntegerv
// scales). Returns how many, or 0 for a name we do not know.
int get_values(Context *c, uint32 pname, double *v, bool &is_color)
{
	const Format &f = c->format;
	const Attribs &a = c->a;
	const int color_bits = f.color == 16 ? 5 : 8;
	is_color = false;
	switch (pname) {
	case GL_MAX_TEXTURE_SIZE: v[0] = MAX_TEXTURE_SIZE; return 1;
	case GL_MAX_LIGHTS: v[0] = kLightCount; return 1;
	case GL_MAX_CLIP_PLANES: v[0] = 6; return 1;
	case GL_MAX_EVAL_ORDER: v[0] = 8; return 1;
	case GL_MAX_LIST_NESTING: v[0] = 64; return 1;
	case GL_MAX_PIXEL_MAP_TABLE: v[0] = 256; return 1;
	case GL_MAX_ATTRIB_STACK_DEPTH: v[0] = ATTRIB_DEPTH; return 1;
	case GL_MAX_CLIENT_ATTRIB_STACK_DEPTH: v[0] = ATTRIB_DEPTH; return 1;
	case GL_MAX_MODELVIEW_STACK_DEPTH: v[0] = STACK_DEPTH[0]; return 1;
	case GL_MAX_NAME_STACK_DEPTH: v[0] = 64; return 1;
	case GL_MAX_PROJECTION_STACK_DEPTH: v[0] = STACK_DEPTH[1]; return 1;
	case GL_MAX_TEXTURE_STACK_DEPTH: v[0] = STACK_DEPTH[2]; return 1;
	case GL_MAX_VIEWPORT_DIMS: v[0] = v[1] = 2048; return 2;
	case GL_MAX_TEXTURE_UNITS_ARB: v[0] = 1; return 1;
	case GL_SUBPIXEL_BITS: v[0] = 4; return 1;
	case GL_INDEX_BITS: v[0] = 0; return 1;
	case GL_RED_BITS: case GL_GREEN_BITS: case GL_BLUE_BITS: v[0] = color_bits; return 1;
	case GL_ALPHA_BITS: v[0] = f.alpha; return 1;
	case GL_DEPTH_BITS: v[0] = f.depth; return 1;
	case GL_STENCIL_BITS: v[0] = f.stencil; return 1;
	case GL_ACCUM_RED_BITS: case GL_ACCUM_GREEN_BITS: case GL_ACCUM_BLUE_BITS: case GL_ACCUM_ALPHA_BITS:
		v[0] = 0; return 1;
	case GL_AUX_BUFFERS: v[0] = 0; return 1;
	case GL_RGBA_MODE: v[0] = 1; return 1;
	case GL_DOUBLEBUFFER: v[0] = f.double_buffer; return 1;
	case GL_STEREO: v[0] = 0; return 1;
	case GL_VIEWPORT: for (int i = 0; i < 4; i++) v[i] = a.viewport[i]; return 4;
	case GL_SCISSOR_BOX: for (int i = 0; i < 4; i++) v[i] = a.scissor_box[i]; return 4;
	case GL_DEPTH_RANGE: v[0] = a.depth_near; v[1] = a.depth_far; return 2;
	case GL_MATRIX_MODE: v[0] = GL_MODELVIEW + c->matrix_mode; return 1;
	case GL_MODELVIEW_MATRIX: case GL_PROJECTION_MATRIX: case GL_TEXTURE_MATRIX: {
		const Matrix &m = c->stacks[pname - GL_MODELVIEW_MATRIX].back();
		for (int i = 0; i < 16; i++)
			v[i] = m.m[i];
		return 16;
	}
	case GL_MODELVIEW_STACK_DEPTH: case GL_PROJECTION_STACK_DEPTH: case GL_TEXTURE_STACK_DEPTH:
		v[0] = (double)c->stacks[pname - GL_MODELVIEW_STACK_DEPTH].size(); return 1;
	case GL_CURRENT_COLOR: is_color = true; for (int i = 0; i < 4; i++) v[i] = a.color[i]; return 4;
	case GL_CURRENT_TEXTURE_COORDS: for (int i = 0; i < 4; i++) v[i] = a.texcoord[i]; return 4;
	case GL_COLOR_CLEAR_VALUE: is_color = true; for (int i = 0; i < 4; i++) v[i] = a.clear_color[i]; return 4;
	case GL_COLOR_WRITEMASK: for (int i = 0; i < 4; i++) v[i] = a.color_mask[i]; return 4;
	case GL_DEPTH_CLEAR_VALUE: v[0] = a.clear_depth; return 1;
	case GL_DEPTH_FUNC: v[0] = a.depth_func; return 1;
	case GL_DEPTH_WRITEMASK: v[0] = a.depth_mask; return 1;
	case GL_BLEND_SRC: v[0] = a.blend_src; return 1;
	case GL_BLEND_DST: v[0] = a.blend_dst; return 1;
	case GL_ALPHA_TEST_FUNC: v[0] = a.alpha_func; return 1;
	case GL_ALPHA_TEST_REF: v[0] = a.alpha_ref; return 1;
	case GL_CULL_FACE_MODE: v[0] = a.cull_mode; return 1;
	case GL_FRONT_FACE: v[0] = a.front_face; return 1;
	case GL_SHADE_MODEL: v[0] = a.shade_model; return 1;
	case GL_POLYGON_MODE: v[0] = a.polygon_mode[0]; v[1] = a.polygon_mode[1]; return 2;
	case GL_POLYGON_OFFSET_FACTOR: v[0] = a.offset_factor; return 1;
	case GL_POLYGON_OFFSET_UNITS: v[0] = a.offset_units; return 1;
	case GL_LINE_WIDTH: v[0] = a.line_width; return 1;
	case GL_POINT_SIZE: v[0] = a.point_size; return 1;
	case GL_DRAW_BUFFER: v[0] = a.draw_buffer; return 1;
	case GL_READ_BUFFER: v[0] = a.read_buffer; return 1;
	case GL_TEXTURE_BINDING_2D: v[0] = a.bound_2d; return 1;
	case GL_TEXTURE_BINDING_1D: v[0] = 0; return 1;
	case GL_UNPACK_SWAP_BYTES: v[0] = c->ca.unpack_swap; return 1;
	case GL_UNPACK_LSB_FIRST: v[0] = c->ca.unpack_lsb; return 1;
	case GL_UNPACK_ALIGNMENT: v[0] = c->ca.unpack_alignment; return 1;
	case GL_UNPACK_ROW_LENGTH: v[0] = c->ca.unpack_row_length; return 1;
	case GL_UNPACK_SKIP_ROWS: v[0] = c->ca.unpack_skip_rows; return 1;
	case GL_UNPACK_SKIP_PIXELS: v[0] = c->ca.unpack_skip_pixels; return 1;
	case GL_PACK_SWAP_BYTES: v[0] = c->ca.pack_swap; return 1;
	case GL_PACK_LSB_FIRST: v[0] = c->ca.pack_lsb; return 1;
	case GL_PACK_ALIGNMENT: v[0] = c->ca.pack_alignment; return 1;
	case GL_PACK_ROW_LENGTH: v[0] = c->ca.pack_row_length; return 1;
	case GL_PACK_SKIP_ROWS: v[0] = c->ca.pack_skip_rows; return 1;
	case GL_PACK_SKIP_PIXELS: v[0] = c->ca.pack_skip_pixels; return 1;
	}
	// Capabilities read as booleans
	if (pname == GL_DEPTH_TEST || pname == GL_BLEND || pname == GL_ALPHA_TEST || pname == GL_CULL_FACE
		|| pname == GL_TEXTURE_2D || pname == GL_SCISSOR_TEST || pname == GL_LIGHTING || pname == GL_FOG
		|| pname == GL_STENCIL_TEST || pname == GL_POLYGON_OFFSET_FILL || (pname >= GL_VERTEX_ARRAY && pname <= GL_EDGE_FLAG_ARRAY)) {
		v[0] = a.enabled.count(pname) ? 1 : 0;
		return 1;
	}
	return 0;
}

void get(Context *c, int f, uint32 pname, uint32 dst, uint32 msr)
{
	double v[16];
	bool is_color;
	const int n = get_values(c, pname, v, is_color);
	if (n == 0) {
		Note("unknown query 0x%x", pname);
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	if (f == F_glGetFloatv) {
		uint8 bytes[16 * 4];
		for (int i = 0; i < n; ++i) {
			const float value = float(v[i]);
			uint32 bits;
			memcpy(&bits, &value, sizeof(bits));
			for (int byte = 0; byte < 4; ++byte)
				bytes[4 * i + byte] = uint8(bits >> (24 - 8 * byte));
		}
		opengl_spike::WriteRam(msr, dst, bytes, n * 4);
		return;
	}
	if (dst == 0 || !readable(dst, n * 8))
		return;
	for (int i = 0; i < n; i++) {
		if (f == F_glGetIntegerv) {
			int32 x = is_color ? (int32)(v[i] * 2147483647.0) : (int32)floor(v[i] + 0.5);
			WriteMacInt32(dst + 4 * i, x);
		} else if (f == F_glGetBooleanv)
			WriteMacInt8(dst + i, v[i] != 0);
		else {
			uint64 bits;
			memcpy(&bits, &v[i], 8);
			WriteMacInt32(dst + 8 * i, (uint32)(bits >> 32));
			WriteMacInt32(dst + 8 * i + 4, (uint32)bits);
		}
	}
}

void write_float(uint32 addr, float x)
{
	uint32 bits;
	memcpy(&bits, &x, 4);
	WriteMacInt32(addr, bits);
}


// --- glEnable ---

void set_enabled(Context *c, uint32 cap, bool on)
{
	Attribs &a = c->a;
	if (on)
		a.enabled.insert(cap);
	else
		a.enabled.erase(cap);
	switch (cap) {
	case GL_LIGHTING: a.lighting.enabled = on; break;
	case GL_NORMALIZE: a.lighting.normalize = on; break;
	case GL_COLOR_MATERIAL:
		a.lighting.color_material = on;
		track_current_color(a);
		break;
	case GL_DEPTH_TEST: a.depth_test = on; break;
	case GL_BLEND: a.blend = on; break;
	case GL_ALPHA_TEST: a.alpha_test = on; break;
	case GL_CULL_FACE: a.cull = on; break;
	case GL_TEXTURE_2D: a.texture_2d = on; break;
	case GL_SCISSOR_TEST: a.scissor_test = on; break;
	case GL_POLYGON_OFFSET_FILL: a.offset_fill = on; break;
	case GL_POLYGON_OFFSET_LINE: a.offset_line = on; break;
	case GL_POLYGON_OFFSET_POINT: a.offset_point = on; break;
	default:
		if (cap >= GL_LIGHT0 && cap < GL_LIGHT0 + kLightCount)
			a.lighting.lights[cap - GL_LIGHT0].enabled = on;
		if (!on)
			break;
		if (cap == GL_FOG) Missing("fog");
		else if (cap == GL_STENCIL_TEST) Missing("the stencil buffer");
		else if (cap == GL_TEXTURE_1D) Missing("1D textures");
		else if (cap >= GL_TEXTURE_GEN_S && cap <= GL_TEXTURE_GEN_Q) Missing("texture coordinate generation");
		else if (cap >= GL_CLIP_PLANE0 && cap < GL_CLIP_PLANE0 + 6) Missing("clip planes");
		else if (cap == GL_COLOR_LOGIC_OP) Missing("logic ops");
		break;
	}
}

ArrayPtr *client_array(Context *c, uint32 array)
{
	switch (array) {
	case GL_VERTEX_ARRAY: return &c->ca.vertex;
	case GL_COLOR_ARRAY: return &c->ca.color;
	case GL_TEXTURE_COORD_ARRAY: return &c->ca.texcoord;
	case GL_NORMAL_ARRAY: return &c->ca.normal;
	}
	return NULL;
}


// --- The variants of glVertex, glColor and the rest ---

void parse_immediate()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	static const struct { const char *prefix; uint8 what; } kinds[] = {
		{"glVertex", IM_VERTEX}, {"glColor", IM_COLOR}, {"glTexCoord", IM_TEXCOORD}, {"glNormal", IM_NORMAL},
		{"glMultiTexCoord", IM_MULTITEXCOORD}, {"glRasterPos", IM_RASTERPOS}, {"glIndex", IM_INDEX}
	};
	for (int f = 0; f < F_COUNT; f++) {
		const char *name = names[f];
		for (size_t k = 0; k < sizeof(kinds) / sizeof(kinds[0]); k++) {
			const size_t len = strlen(kinds[k].prefix);
			if (strncmp(name, kinds[k].prefix, len) != 0)
				continue;
			const char *p = name + len;
			Immediate im;
			im.what = kinds[k].what;
			if (*p >= '1' && *p <= '4')
				im.count = *p++ - '0';
			else if (im.what == IM_INDEX)
				im.count = 1;
			else
				break;						// glColorPointer and the like
			if (strncmp(p, "ub", 2) == 0) { im.type = GL_UNSIGNED_BYTE; p += 2; }
			else if (strncmp(p, "us", 2) == 0) { im.type = GL_UNSIGNED_SHORT; p += 2; }
			else if (strncmp(p, "ui", 2) == 0) { im.type = GL_UNSIGNED_INT; p += 2; }
			else if (*p == 'b') { im.type = GL_BYTE; p++; }
			else if (*p == 's') { im.type = GL_SHORT; p++; }
			else if (*p == 'i') { im.type = GL_INT; p++; }
			else if (*p == 'f') { im.type = GL_FLOAT; p++; }
			else if (*p == 'd') { im.type = GL_DOUBLE; p++; }
			else break;
			im.vector = *p == 'v';
			immediate[f] = im;
			break;
		}
	}
}

// The values of a call to one of them
int immediate_values(const Immediate &im, const Arg *a, float *v)
{
	const bool normalize = im.what == IM_COLOR || im.what == IM_NORMAL;
	if (im.vector) {
		const uint32 addr = a[0].u;
		const int size = type_size(im.type);
		if (addr == 0 || !readable(addr, im.count * size))
			return 0;
		const uint8 *p = Mac2HostAddr(addr);
		for (int i = 0; i < im.count; i++)
			v[i] = read_value(p + i * size, im.type, normalize);
		return im.count;
	}
	for (int i = 0; i < im.count; i++) {
		const uint32 u = a[i].u;
		switch (im.type) {
		case GL_BYTE: { const int x = (int8)u; v[i] = normalize ? (2 * x + 1) / 255.0f : x; break; }
		case GL_UNSIGNED_BYTE: v[i] = normalize ? (u & 0xff) / 255.0f : (u & 0xff); break;
		case GL_SHORT: { const int x = (int16)u; v[i] = normalize ? (2 * x + 1) / 65535.0f : x; break; }
		case GL_UNSIGNED_SHORT: v[i] = normalize ? (u & 0xffff) / 65535.0f : (u & 0xffff); break;
		case GL_INT: v[i] = normalize ? (float)((2.0 * (int32)u + 1) / 4294967295.0) : (int32)u; break;
		case GL_UNSIGNED_INT: v[i] = normalize ? (float)(u / 4294967295.0) : u; break;
		default: v[i] = (float)a[i].d; break;
		}
	}
	return im.count;
}

void call_immediate(Context *c, int f, const Arg *a)
{
	const Immediate &im = immediate[f];
	float v[4] = {0, 0, 0, 1};
	switch (im.what) {
	case IM_VERTEX: {
		if (!immediate_values(im, a, v))
			return;
		if (!c->in_begin)
			return;
		Vtx x;
		make_vtx(c, v, c->a.color, c->a.texcoord, x, c->a.normal);
		c->prim.push_back(x);
		break;
	}
	case IM_COLOR:
		if (im.count == 3)
			v[3] = 1;
		if (immediate_values(im, a, v)) {
			memcpy(c->a.color, v, sizeof(v));
			track_current_color(c->a);
		}
		break;
	case IM_TEXCOORD:
		if (immediate_values(im, a, v))
			memcpy(c->a.texcoord, v, sizeof(v));
		break;
	case IM_MULTITEXCOORD:
		if (immediate_values(im, a + 1, v)) {
			if (a[0].u == GL_TEXTURE0_ARB)
				memcpy(c->a.texcoord, v, sizeof(v));
			else
				Missing("more than one texture unit");
		}
		break;
	case IM_NORMAL:
		if (immediate_values(im, a, v))
			c->a.normal = {v[0], v[1], v[2]};
		break;
	case IM_RASTERPOS:
		Missing("glRasterPos");
		break;
	case IM_INDEX:
		break;
	}
}


// --- Display lists ---

// Calls that a display list does not keep: they act even while one is compiled
bool not_listed(int f)
{
	switch (f) {
	case F_glGetError: case F_glGetString: case F_glGetIntegerv: case F_glGetBooleanv: case F_glGetFloatv:
	case F_glGetDoublev: case F_glIsEnabled: case F_glIsList: case F_glIsTexture: case F_glGenLists:
	case F_glGenTextures: case F_glDeleteLists: case F_glDeleteTextures: case F_glEndList: case F_glFlush:
	case F_glFinish: case F_glVertexPointer: case F_glColorPointer: case F_glTexCoordPointer:
	case F_glNormalPointer: case F_glEnableClientState: case F_glDisableClientState: case F_glPixelStorei:
	case F_glPixelStoref: case F_glReadPixels: case F_glAreTexturesResident: case F_glGetTexParameterfv:
	case F_glGetTexParameteriv: case F_glGetTexEnvfv: case F_glGetTexEnviv: case F_glGetTexLevelParameteriv:
	case F_glGetTexLevelParameterfv: case F_glGetPointerv: case F_glPushClientAttrib: case F_glPopClientAttrib:
	case F_glLockArraysEXT: case F_glUnlockArraysEXT:
		return true;
	}
	return false;
}


// --- glReadPixels ---

void read_pixels(Context *c, const Arg *a)
{
	const int x = (int32)a[0].u, y = (int32)a[1].u, w = (int32)a[2].u, h = (int32)a[3].u;
	const uint32 format = a[4].u, type = a[5].u, dst = a[6].u;
	if (type != GL_UNSIGNED_BYTE || (format != GL_RGBA && format != GL_RGB && format != GL_BGRA_EXT)) {
		Missing("glReadPixels of this format or type");
		return;
	}
	if (!c->target || w <= 0 || h <= 0 || dst == 0)
		return;
	std::vector<uint32> pic(c->w * c->h);
	if (!rave_gpu::Finish(c->target, &pic[0]))
		return;
	const int n = format == GL_RGB ? 3 : 4;
	const int row_length = c->ca.pack_row_length > 0 ? c->ca.pack_row_length : w;
	const int align = c->ca.pack_alignment;
	const uint32 row_bytes = (row_length * n + align - 1) / align * align;
	const uint32 start = dst + c->ca.pack_skip_rows * row_bytes + c->ca.pack_skip_pixels * n;
	if (!readable(start, (h - 1) * row_bytes + w * n))
		return;
	uint8 *out = Mac2HostAddr(start);
	for (int j = 0; j < h; j++) {
		const int gy = y + j;
		uint8 *p = out + j * row_bytes;
		for (int i = 0; i < w; i++, p += n) {
			const int gx = x + i;
			if (gx < 0 || gy < 0 || gx >= c->w || gy >= c->h)
				continue;
			const uint32 px = pic[(c->h - 1 - gy) * c->w + gx];
			const uint8 r = px >> 16, g = px >> 8, b = px, al = px >> 24;
			if (format == GL_BGRA_EXT) {
				p[0] = b; p[1] = g; p[2] = r; p[3] = al;
			} else {
				p[0] = r; p[1] = g; p[2] = b;
				if (n == 4)
					p[3] = al;
			}
		}
	}
}

}	// namespace


/*
 *  Objects
 */

Shared *SharedNew()
{
	Shared *s = new Shared;
	s->textures[0] = Texture();
	return s;
}

void SharedDelete(Shared *s)
{
	if (s == NULL)
		return;
	for (std::map<uint32, Texture>::iterator i = s->textures.begin(); i != s->textures.end(); ++i)
		if (i->second.gpu)
			rave_gpu::TextureDelete(i->second.gpu);
	delete s;
	rave_gpu::DrainDeadTextures();
}

Context *ContextNew(Shared *s, const Format &f, bool trace_draws, bool cva_enabled)
{
	parse_immediate();
	Context *c = new Context;
	c->trace_draws = trace_draws;
	c->cva_enabled = cva_enabled;
	c->shared = s;
	c->format = f;
	for (int i = 0; i < 3; i++)
		c->stacks[i].push_back(IDENTITY);
	c->a.draw_buffer = c->a.read_buffer = f.double_buffer ? GL_BACK : GL_FRONT;
	s->contexts.insert(c);
	return c;
}

void ContextDelete(Context *c)
{
	if (c == NULL)
		return;
	c->shared->contexts.erase(c);
	if (c->target)
		rave_gpu::TargetDelete(c->target);
	delete c;
}

bool ContextSetSize(Context *c, int w, int h)
{
	if (w < 1) w = 1;
	if (h < 1) h = 1;
	if (w > 2048) w = 2048;
	if (h > 2048) h = 2048;
	if (c->target && c->w == w && c->h == h)
		return true;
	void *target = rave_gpu::TargetNew(w, h);
	if (!target) {
		Missing("drawing without a GPU");
		return false;
	}
	if (c->target)
		rave_gpu::TargetDelete(c->target);
	c->target = target;
	c->w = w;
	c->h = h;
	if (!c->sized) {
		// The viewport and scissor box start as the first drawable's size.
		c->a.viewport[2] = c->a.scissor_box[2] = w;
		c->a.viewport[3] = c->a.scissor_box[3] = h;
		c->sized = true;
	}
	// Black, as a new drawable is; alpha one where there is no alpha
	const float black[4] = {1, 0, 0, 0};
	rave_gpu::Clear(c->target, true, true, black);
	return true;
}

void ContextGetSize(const Context *c, int &w, int &h)
{
	w = c->w;
	h = c->h;
}

bool ContextDrawsToFront(const Context *c)
{
	return !c->format.double_buffer || c->a.draw_buffer == GL_FRONT || c->a.draw_buffer == GL_FRONT_AND_BACK
		|| c->a.draw_buffer == GL_FRONT_LEFT;
}

void ContextTraceFrame(Context *c, bool report)
{
	const FrameTrace &t = c->frame_trace;
	if (report) {
		fprintf(stderr, "[OPENGL-STARTUP] draws=%u polygon-draws=%u polygon-modes=%03x empty=%u "
		                "array-rejects=%u clears=%u gpu-triangles=%llu gpu-polygon-triangles=%llu "
		                "first-polygon-z=%g,%g,%g depth-func=%u color-mask-off=%x\n",
		        t.draw_calls, t.polygon_calls, t.polygon_mask, t.empty_draws, t.array_rejects, t.clears,
		        static_cast<unsigned long long>(t.emitted_triangles),
		        static_cast<unsigned long long>(t.emitted_from_polygons),
		        t.first_polygon_depth[0], t.first_polygon_depth[1], t.first_polygon_depth[2],
		        t.first_polygon_depth_func, t.first_polygon_color_mask);
	}
	c->frame_trace = {};
}

bool ContextRead(Context *c, uint32 *pixels)
{
	return c->target && rave_gpu::Finish(c->target, pixels);
}

bool ContextReadLater(Context *c)
{
	return c->target && rave_gpu::FinishLater(c->target);
}


/*
 *  A call
 */

uint32 ContextCall(Context *c, int f, const Arg *a, uint32 msr)
{
	if (f < 0 || f >= F_COUNT)
		return 0;
	if (c->list_mode == GL_COMPILE && !not_listed(f) && f != F_glNewList)
		return 0;

	if (immediate[f].what != IM_NONE) {
		call_immediate(c, f, a);
		return 0;
	}

	Attribs &st = c->a;
	switch (f) {
	case F_glGetError: {
		const uint32 e = c->error;
		c->error = GL_NO_ERROR;
		return e;
	}
	case F_glGetIntegerv: case F_glGetBooleanv: case F_glGetFloatv: case F_glGetDoublev:
		get(c, f, a[0].u, a[1].u, msr);
		return 0;
	case F_glGetPointerv: {
		uint32 p = 0;
		switch (a[0].u) {
		case GL_VERTEX_ARRAY_POINTER: p = c->ca.vertex.ptr; break;
		case GL_COLOR_ARRAY_POINTER: p = c->ca.color.ptr; break;
		case GL_TEXTURE_COORD_ARRAY_POINTER: p = c->ca.texcoord.ptr; break;
		case GL_NORMAL_ARRAY_POINTER: p = c->ca.normal.ptr; break;
		}
		if (a[1].u && readable(a[1].u, 4))
			WriteMacInt32(a[1].u, p);
		return 0;
	}

	// Begin and end
	case F_glBegin:
		if (a[0].u > GL_POLYGON) {
			set_error(c, GL_INVALID_ENUM);
			return 0;
		}
		c->in_begin = true;
		c->prim_mode = a[0].u;
		c->prim.clear();
		return 0;
	case F_glEnd:
		if (!c->in_begin) {
			set_error(c, GL_INVALID_OPERATION);
			return 0;
		}
		c->in_begin = false;
		if (!c->prim.empty())
			draw_prims(c, c->prim_mode, &c->prim[0], (int)c->prim.size());
		return 0;
	case F_glEdgeFlag: case F_glEdgeFlagv:
		return 0;

	// Arrays
	case F_glVertexPointer: case F_glColorPointer: case F_glTexCoordPointer: {
		ArrayPtr &p = f == F_glVertexPointer ? c->ca.vertex : f == F_glColorPointer ? c->ca.color : c->ca.texcoord;
		p.size = (int32)a[0].u;
		p.type = a[1].u;
		p.stride = (int32)a[2].u;
		p.ptr = a[3].u;
		// Only vertex positions are cached in lock_cache; multi-pass CVA shaders
		// intentionally rebind color/texcoord pointers while arrays stay locked.
		if (f == F_glVertexPointer)
			invalidate_lock_cache(c);
		if (p.size < 1 || p.size > 4 || type_size(p.type) == 0)
			set_error(c, GL_INVALID_VALUE);
		return 0;
	}
	case F_glNormalPointer:
		c->ca.normal.size = 3;
		c->ca.normal.type = a[0].u;
		c->ca.normal.stride = (int32)a[1].u;
		c->ca.normal.ptr = a[2].u;
		return 0;
	case F_glEnableClientState: case F_glDisableClientState: {
		ArrayPtr *p = client_array(c, a[0].u);
		if (p)
			p->on = f == F_glEnableClientState;
		if (a[0].u == GL_VERTEX_ARRAY)
			invalidate_lock_cache(c);
		if (f == F_glEnableClientState)
			st.enabled.insert(a[0].u);
		else
			st.enabled.erase(a[0].u);
		return 0;
	}
	case F_glArrayElement: {
		Vtx v;
		const bool ok = array_element(c, (int32)a[0].u, v, true, msr);
		if (ok && c->in_begin)
			c->prim.push_back(v);
		return 0;
	}
	case F_glDrawArrays: {
		if (c->in_begin) {
			set_error(c, GL_INVALID_OPERATION);
			return 0;
		}
		const int first = (int32)a[1].u, count = (int32)a[2].u;
		if (count <= 0 || count > MAX_LOCK_VERTICES || first < 0 || int64(first) + count - 1 > INT32_MAX)
			return 0;
		// Stack-local page cache lives strictly for this single draw call.
		opengl_spike::ReadPageCache page_cache;
		opengl_spike::ReadPageCache *cache_ptr = c->cva_enabled ? &page_cache : nullptr;
		c->verts.resize(count);
		for (int i = 0; i < count; ++i) {
			// A refused guest position cannot shift the remaining vertices into other primitives.
			if (!array_element(c, first + i, c->verts[i], false, msr, cache_ptr)) {
				if (c->trace_draws)
					++c->frame_trace.array_rejects;
				return 0;
			}
		}
		draw_prims(c, a[0].u, c->verts.data(), count);
		return 0;
	}
	case F_glDrawElements: {
		if (c->in_begin) {
			set_error(c, GL_INVALID_OPERATION);
			return 0;
		}
		const uint32 mode = a[0].u, type = a[2].u, indices = a[3].u;
		const int count = (int32)a[1].u;
		const int size = type == GL_UNSIGNED_BYTE ? 1 : type == GL_UNSIGNED_SHORT ? 2 : type == GL_UNSIGNED_INT ? 4 : 0;
		if (size == 0) {
			set_error(c, GL_INVALID_ENUM);
			return 0;
		}
		if (count <= 0 || count > MAX_LOCK_VERTICES)
			return 0;
		// Stack-local page cache lives strictly for this single draw call.
		opengl_spike::ReadPageCache page_cache;
		opengl_spike::ReadPageCache *cache_ptr = c->cva_enabled ? &page_cache : nullptr;
		auto &bytes = c->index_bytes;
		bytes.resize(count * size); // Both dispatch and context cap count before allocation.
		const bool indices_ok = cache_ptr
		    ? cache_ptr->ReadRam(msr, indices, bytes.data(), uint32(bytes.size()))
		    : opengl_spike::ReadRam(msr, indices, bytes.data(), uint32(bytes.size()));
		if (!indices_ok) {
			if (c->trace_draws)
				++c->frame_trace.array_rejects;
			return 0;
		}

		c->verts.resize(count);
		for (int i = 0; i < count; ++i) {
			const uint8 *p = bytes.data() + i * size;
			const uint32 index = size == 1 ? *p : size == 2 ? be16(p) : be32(p);
			// Dropping a missing vertex would change the topology of the whole draw.
			if (index > INT32_MAX || !array_element(c, int(index), c->verts[i], false, msr, cache_ptr)) {
				if (c->trace_draws)
					++c->frame_trace.array_rejects;
				return 0;
			}
		}
		draw_prims(c, mode, c->verts.data(), count);
		return 0;
	}
	case F_glInterleavedArrays:
		Missing("glInterleavedArrays");
		return 0;
	case F_glLockArraysEXT: {
		if (!c->cva_enabled) {
			Missing(names[f]);
			return 0;
		}
		if (c->in_begin) {
			set_error(c, GL_INVALID_OPERATION);
			return 0;
		}
		const int first = (int32)a[0].u, count = (int32)a[1].u;
		if (first < 0 || count < 0 || count > MAX_LOCK_VERTICES ||
		    int64(first) + int64(count) > INT32_MAX) {
			set_error(c, GL_INVALID_VALUE);
			return 0;
		}
		if (count == 0) {
			invalidate_lock_cache(c);
			c->lock_first = 0;
			c->lock_count = 0;
			return 0;
		}
		c->lock_first = first;
		c->lock_count = count;
		c->lock_cache.resize(count);
		c->lock_serial.assign(count, 0);
		return 0;
	}
	case F_glUnlockArraysEXT:
		if (!c->cva_enabled) {
			Missing(names[f]);
			return 0;
		}
		if (c->in_begin) {
			set_error(c, GL_INVALID_OPERATION);
			return 0;
		}
		invalidate_lock_cache(c);
		c->lock_first = 0;
		c->lock_count = 0;
		return 0;

	// Matrices
	case F_glMatrixMode:
		if (a[0].u >= GL_MODELVIEW && a[0].u <= GL_TEXTURE)
			c->matrix_mode = a[0].u - GL_MODELVIEW;
		else
			set_error(c, GL_INVALID_ENUM);
		return 0;
	case F_glLoadIdentity:
		current_matrix(c) = IDENTITY;
		matrix_changed(c);
		return 0;
	case F_glLoadMatrixf: case F_glLoadMatrixd: {
		Matrix m;
		if (read_matrix(msr, a[0].u, f == F_glLoadMatrixd, m)) {
			current_matrix(c) = m;
			matrix_changed(c);
		}
		return 0;
	}
	case F_glMultMatrixf: case F_glMultMatrixd: {
		Matrix m;
		if (read_matrix(msr, a[0].u, f == F_glMultMatrixd, m))
			mult_matrix(c, m);
		return 0;
	}
	case F_glPushMatrix: {
		std::vector<Matrix> &s = c->stacks[c->matrix_mode];
		if (s.size() >= STACK_DEPTH[c->matrix_mode])
			set_error(c, GL_STACK_OVERFLOW);
		else
			s.push_back(s.back());
		return 0;
	}
	case F_glPopMatrix: {
		std::vector<Matrix> &s = c->stacks[c->matrix_mode];
		if (s.size() <= 1)
			set_error(c, GL_STACK_UNDERFLOW);
		else {
			s.pop_back();
			matrix_changed(c);
		}
		return 0;
	}
	case F_glTranslatef: case F_glTranslated: {
		Matrix m = IDENTITY;
		m.m[12] = (float)a[0].d; m.m[13] = (float)a[1].d; m.m[14] = (float)a[2].d;
		mult_matrix(c, m);
		return 0;
	}
	case F_glScalef: case F_glScaled: {
		Matrix m = IDENTITY;
		m.m[0] = (float)a[0].d; m.m[5] = (float)a[1].d; m.m[10] = (float)a[2].d;
		mult_matrix(c, m);
		return 0;
	}
	case F_glRotatef: case F_glRotated: {
		double x = a[1].d, y = a[2].d, z = a[3].d;
		const double len = sqrt(x * x + y * y + z * z);
		if (len == 0)
			return 0;
		x /= len; y /= len; z /= len;
		const double r = a[0].d * M_PI / 180, s = sin(r), co = cos(r), t = 1 - co;
		Matrix m = IDENTITY;
		m.m[0] = (float)(x * x * t + co);     m.m[4] = (float)(x * y * t - z * s); m.m[8] = (float)(x * z * t + y * s);
		m.m[1] = (float)(y * x * t + z * s); m.m[5] = (float)(y * y * t + co);     m.m[9] = (float)(y * z * t - x * s);
		m.m[2] = (float)(x * z * t - y * s); m.m[6] = (float)(y * z * t + x * s); m.m[10] = (float)(z * z * t + co);
		mult_matrix(c, m);
		return 0;
	}
	case F_glOrtho: case F_glFrustum: {
		const double l = a[0].d, r = a[1].d, b = a[2].d, t = a[3].d, n = a[4].d, fa = a[5].d;
		if (l == r || b == t || n == fa || (f == F_glFrustum && (n <= 0 || fa <= 0))) {
			set_error(c, GL_INVALID_VALUE);
			return 0;
		}
		Matrix m = IDENTITY;
		if (f == F_glOrtho) {
			m.m[0] = (float)(2 / (r - l));
			m.m[5] = (float)(2 / (t - b));
			m.m[10] = (float)(-2 / (fa - n));
			m.m[12] = (float)(-(r + l) / (r - l));
			m.m[13] = (float)(-(t + b) / (t - b));
			m.m[14] = (float)(-(fa + n) / (fa - n));
		} else {
			m.m[0] = (float)(2 * n / (r - l));
			m.m[5] = (float)(2 * n / (t - b));
			m.m[8] = (float)((r + l) / (r - l));
			m.m[9] = (float)((t + b) / (t - b));
			m.m[10] = (float)(-(fa + n) / (fa - n));
			m.m[11] = -1;
			m.m[14] = (float)(-2 * fa * n / (fa - n));
			m.m[15] = 0;
		}
		mult_matrix(c, m);
		return 0;
	}

	// Where drawing goes
	case F_glViewport:
		if ((int32)a[2].u < 0 || (int32)a[3].u < 0) {
			set_error(c, GL_INVALID_VALUE);
			return 0;
		}
		for (int i = 0; i < 4; i++)
			st.viewport[i] = (int32)a[i].u;
		if (st.viewport[2] > 2048) st.viewport[2] = 2048;
		if (st.viewport[3] > 2048) st.viewport[3] = 2048;
		return 0;
	case F_glDepthRange:
		st.depth_near = a[0].d < 0 ? 0 : a[0].d > 1 ? 1 : a[0].d;
		st.depth_far = a[1].d < 0 ? 0 : a[1].d > 1 ? 1 : a[1].d;
		return 0;
	case F_glScissor:
		if ((int32)a[2].u < 0 || (int32)a[3].u < 0) {
			set_error(c, GL_INVALID_VALUE);
			return 0;
		}
		for (int i = 0; i < 4; i++)
			st.scissor_box[i] = (int32)a[i].u;
		return 0;
	case F_glDrawBuffer:
		st.draw_buffer = a[0].u;
		return 0;
	case F_glReadBuffer:
		st.read_buffer = a[0].u;
		return 0;

	// Fragments
	case F_glEnable: case F_glDisable:
		set_enabled(c, a[0].u, f == F_glEnable);
		return 0;
	case F_glIsEnabled:
		return st.enabled.count(a[0].u) ? GL_TRUE : GL_FALSE;
	case F_glDepthFunc:
		st.depth_func = a[0].u;
		return 0;
	case F_glDepthMask:
		st.depth_mask = (a[0].u & 0xff) != 0;
		return 0;
	case F_glBlendFunc:
		st.blend_src = a[0].u;
		st.blend_dst = a[1].u;
		return 0;
	case F_glAlphaFunc:
		st.alpha_func = a[0].u;
		st.alpha_ref = (float)a[1].d;
		return 0;
	case F_glColorMask:
		for (int i = 0; i < 4; i++)
			st.color_mask[i] = (a[i].u & 0xff) != 0;
		return 0;
	case F_glCullFace:
		st.cull_mode = a[0].u;
		return 0;
	case F_glFrontFace:
		st.front_face = a[0].u;
		return 0;
	case F_glShadeModel:
		st.shade_model = a[0].u;
		return 0;
	case F_glPolygonMode:
		if (a[0].u == GL_FRONT || a[0].u == GL_FRONT_AND_BACK)
			st.polygon_mode[0] = a[1].u;
		if (a[0].u == GL_BACK || a[0].u == GL_FRONT_AND_BACK)
			st.polygon_mode[1] = a[1].u;
		return 0;
	case F_glPolygonOffset:
		st.offset_factor = (float)a[0].d;
		st.offset_units = (float)a[1].d;
		return 0;
	case F_glLineWidth:
		st.line_width = (float)a[0].d;
		return 0;
	case F_glPointSize:
		st.point_size = (float)a[0].d;
		return 0;
	case F_glHint: case F_glFlush: case F_glFinish:
		return 0;

	// Clearing
	case F_glClearColor:
		for (int i = 0; i < 4; i++)
			st.clear_color[i] = (float)a[i].d;
		return 0;
	case F_glClearDepth:
		st.clear_depth = a[0].d;
		return 0;
	case F_glClearStencil: case F_glClearAccum: case F_glClearIndex:
		return 0;
	case F_glClear:
		clear(c, a[0].u);
		return 0;

	// Textures
	case F_glGenTextures: {
		const int n = (int32)a[0].u;
		if (n < 0 || n > 16384) {
			set_error(c, GL_INVALID_VALUE);
			return 0;
		}
		if (!n || (a[1].u & 3))
			return 0;
		std::vector<uint8> names(n * 4);
		uint32 next = c->shared->next_texture;
		for (int i = 0; i < n; i++) {
			while (next && c->shared->textures.count(next))
				++next;
			if (!next) {
				set_error(c, GL_OUT_OF_MEMORY);
				return 0;
			}
			const uint32 name = next++;
			for (unsigned byte = 0; byte < 4; ++byte)
				names[4 * i + byte] = uint8(name >> (24 - 8 * byte));
		}
		if (opengl_spike::WriteRam(msr, a[1].u, names.data(), names.size()))
			c->shared->next_texture = next;
		return 0;
	}
	case F_glDeleteTextures: {
		const int n = (int32)a[0].u;
		if (n <= 0 || n > 16384)
			return 0;
		std::vector<uint8> names(n * 4);
		if (!opengl_spike::ReadRam(msr, a[1].u, names.data(), names.size()))
			return 0;
		for (int i = 0; i < n; i++)
			delete_texture(c, be32(names.data() + 4 * i));
		return 0;
	}
	case F_glBindTexture:
		if (a[0].u == GL_TEXTURE_2D) {
			if (c->shared->textures.size() >= kMaxTextureNames + 1 && !find_texture(c, a[1].u)) {
				set_error(c, GL_OUT_OF_MEMORY);
				return 0;
			}
			st.bound_2d = a[1].u;
			c->shared->textures[a[1].u];		// Made at its first binding
		} else if (a[0].u != GL_TEXTURE_1D)
			set_error(c, GL_INVALID_ENUM);
		return 0;
	case F_glIsTexture:
		return a[0].u && find_texture(c, a[0].u) ? GL_TRUE : GL_FALSE;
	case F_glAreTexturesResident: {
		const int n = (int32)a[0].u;
		if (n > 0 && a[2].u && readable(a[2].u, n))
			for (int i = 0; i < n; i++)
				WriteMacInt8(a[2].u + i, GL_TRUE);
		return GL_TRUE;
	}
	case F_glPrioritizeTextures:
		return 0;
	case F_glTexImage2D:
		tex_image(c, a, msr);
		return 0;
	case F_glTexSubImage2D:
		tex_sub_image(c, a, msr);
		return 0;
	case F_glTexImage1D: case F_glTexSubImage1D:
		Missing("1D textures");
		return 0;
	case F_glCopyTexImage1D: case F_glCopyTexImage2D: case F_glCopyTexSubImage1D: case F_glCopyTexSubImage2D:
		Missing("copying to textures");
		return 0;
	case F_glTexParameterf: case F_glTexParameteri:
		tex_parameter(c, a[0].u, a[1].u, f == F_glTexParameterf ? (float)a[2].d : (float)(int32)a[2].u);
		return 0;
	case F_glTexParameterfv: case F_glTexParameteriv: {
		uint8 value[4];
		if (a[1].u != GL_TEXTURE_BORDER_COLOR && opengl_spike::ReadRam(msr, a[2].u, value, sizeof(value)))
			tex_parameter(c, a[0].u, a[1].u,
			              f == F_glTexParameterfv ? bef(value) : float(int32(be32(value))));
		return 0;
	}
	case F_glGetTexParameterfv: case F_glGetTexParameteriv: {
		const Texture &t = bound_texture(c);
		float v;
		switch (a[1].u) {
		case GL_TEXTURE_MIN_FILTER: v = t.min_filter; break;
		case GL_TEXTURE_MAG_FILTER: v = t.mag_filter; break;
		case GL_TEXTURE_WRAP_S: v = t.wrap_s; break;
		case GL_TEXTURE_WRAP_T: v = t.wrap_t; break;
		case GL_TEXTURE_PRIORITY: v = t.priority; break;
		case GL_TEXTURE_RESIDENT: v = 1; break;
		default: set_error(c, GL_INVALID_ENUM); return 0;
		}
		if (a[2].u && readable(a[2].u, 4)) {
			if (f == F_glGetTexParameterfv)
				write_float(a[2].u, v);
			else
				WriteMacInt32(a[2].u, (int32)v);
		}
		return 0;
	}
	case F_glGetTexLevelParameterfv: case F_glGetTexLevelParameteriv: {
		const Texture &t = bound_texture(c);
		const int level = (int32)a[1].u;
		int32 v = 0;
		const bool defined = a[0].u == GL_TEXTURE_2D && level >= 0 && level < 32 && (t.defined & (1u << level));
		switch (a[2].u) {
		case GL_TEXTURE_WIDTH: v = defined ? (t.w >> level ? t.w >> level : 1) : 0; break;
		case GL_TEXTURE_HEIGHT: v = defined ? (t.h >> level ? t.h >> level : 1) : 0; break;
		case GL_TEXTURE_INTERNAL_FORMAT: v = defined ? t.internal : 1; break;
		case GL_TEXTURE_BORDER: v = 0; break;
		default: set_error(c, GL_INVALID_ENUM); return 0;
		}
		if (a[0].u == GL_PROXY_TEXTURE_2D)
			Missing("proxy textures");
		if (a[3].u && readable(a[3].u, 4)) {
			if (f == F_glGetTexLevelParameterfv)
				write_float(a[3].u, (float)v);
			else
				WriteMacInt32(a[3].u, v);
		}
		return 0;
	}
	case F_glTexEnvf: case F_glTexEnvi:
		if (a[0].u == GL_TEXTURE_ENV && a[1].u == GL_TEXTURE_ENV_MODE)
			st.tex_env_mode = f == F_glTexEnvf ? (uint32)a[2].d : a[2].u;
		return 0;
	case F_glTexEnvfv: case F_glTexEnviv: {
		if (a[0].u != GL_TEXTURE_ENV || a[2].u == 0 || !readable(a[2].u, 16))
			return 0;
		const uint8 *p = Mac2HostAddr(a[2].u);
		if (a[1].u == GL_TEXTURE_ENV_MODE)
			st.tex_env_mode = f == F_glTexEnvfv ? (uint32)bef(p) : be32(p);
		else if (a[1].u == GL_TEXTURE_ENV_COLOR)
			for (int i = 0; i < 4; i++)
				st.tex_env_color[i] = f == F_glTexEnvfv ? bef(p + 4 * i) : (float)((int32)be32(p + 4 * i) / 2147483647.0);
		return 0;
	}
	case F_glGetTexEnvfv: case F_glGetTexEnviv:
		if (a[1].u == GL_TEXTURE_ENV_MODE && a[2].u && readable(a[2].u, 4)) {
			if (f == F_glGetTexEnvfv)
				write_float(a[2].u, (float)st.tex_env_mode);
			else
				WriteMacInt32(a[2].u, st.tex_env_mode);
		}
		return 0;
	case F_glPixelStorei: case F_glPixelStoref: {
		const int32 v = f == F_glPixelStorei ? (int32)a[1].u : (int32)a[1].d;
		ClientAttribs &ca = c->ca;
		switch (a[0].u) {
		case GL_UNPACK_ALIGNMENT: if (v == 1 || v == 2 || v == 4 || v == 8) ca.unpack_alignment = v; break;
		case GL_UNPACK_ROW_LENGTH: ca.unpack_row_length = v; break;
		case GL_UNPACK_SKIP_ROWS: ca.unpack_skip_rows = v; break;
		case GL_UNPACK_SKIP_PIXELS: ca.unpack_skip_pixels = v; break;
		case GL_UNPACK_SWAP_BYTES: ca.unpack_swap = v != 0; break;
		case GL_UNPACK_LSB_FIRST: ca.unpack_lsb = v != 0; break;
		case GL_PACK_ALIGNMENT: if (v == 1 || v == 2 || v == 4 || v == 8) ca.pack_alignment = v; break;
		case GL_PACK_ROW_LENGTH: ca.pack_row_length = v; break;
		case GL_PACK_SKIP_ROWS: ca.pack_skip_rows = v; break;
		case GL_PACK_SKIP_PIXELS: ca.pack_skip_pixels = v; break;
		case GL_PACK_SWAP_BYTES: ca.pack_swap = v != 0; break;
		case GL_PACK_LSB_FIRST: ca.pack_lsb = v != 0; break;
		}
		return 0;
	}
	case F_glActiveTextureARB:
		if (a[0].u != GL_TEXTURE0_ARB)
			Missing("more than one texture unit");
		return 0;
	case F_glClientActiveTextureARB:
		if (a[0].u != GL_TEXTURE0_ARB)
			Missing("more than one texture unit");
		return 0;

	// Rectangles
	case F_glRectf: case F_glRectd: case F_glRecti: case F_glRects: {
		const bool fl = f == F_glRectf || f == F_glRectd;
		float r[4];
		for (int i = 0; i < 4; i++)
			r[i] = fl ? (float)a[i].d : (float)(f == F_glRects ? (int16)a[i].u : (int32)a[i].u);
		Vtx v[4];
		const float xs[4] = {r[0], r[2], r[2], r[0]}, ys[4] = {r[1], r[1], r[3], r[3]};
		for (int i = 0; i < 4; i++) {
			const float pos[4] = {xs[i], ys[i], 0, 1};
			make_vtx(c, pos, st.color, st.texcoord, v[i], st.normal);
		}
		draw_prims(c, GL_POLYGON, v, 4);
		return 0;
	}

	// Saving state
	case F_glPushAttrib:
		if (c->attrib_stack.size() >= ATTRIB_DEPTH)
			set_error(c, GL_STACK_OVERFLOW);
		else
			c->attrib_stack.push_back(st);
		Missing("glPushAttrib (all state comes back, whatever the mask)");
		return 0;
	case F_glPopAttrib:
		if (c->attrib_stack.empty())
			set_error(c, GL_STACK_UNDERFLOW);
		else {
			st = c->attrib_stack.back();
			c->attrib_stack.pop_back();
		}
		return 0;
	case F_glPushClientAttrib:
		if (c->client_attrib_stack.size() >= ATTRIB_DEPTH)
			set_error(c, GL_STACK_OVERFLOW);
		else
			c->client_attrib_stack.push_back(c->ca);
		return 0;
	case F_glPopClientAttrib:
		if (c->client_attrib_stack.empty())
			set_error(c, GL_STACK_UNDERFLOW);
		else {
			c->ca = c->client_attrib_stack.back();
			c->client_attrib_stack.pop_back();
			invalidate_lock_cache(c);
		}
		return 0;

	// Display lists: names only
	case F_glGenLists: {
		const int n = (int32)a[0].u;
		if (n <= 0)
			return 0;
		const uint32 first = c->shared->next_list;
		c->shared->next_list += n;
		return first;
	}
	case F_glNewList:
		Missing("display lists");
		c->list_mode = a[1].u;
		return 0;
	case F_glEndList:
		c->list_mode = 0;
		return 0;
	case F_glCallList: case F_glCallLists:
		Missing("display lists");
		return 0;
	case F_glIsList:
		return a[0].u && a[0].u < c->shared->next_list ? GL_TRUE : GL_FALSE;
	case F_glDeleteLists: case F_glListBase:
		return 0;

	case F_glReadPixels:
		read_pixels(c, a);
		return 0;
	case F_glDrawPixels:
		Missing("glDrawPixels");
		return 0;
	case F_glBitmap:
		Missing("glBitmap");
		return 0;
	case F_glCopyPixels:
		Missing("glCopyPixels");
		return 0;

	// The observed lighting path uses the default attenuation and no spotlight.
	case F_glLightfv: {
		const uint32 light = a[0].u, name = a[1].u;
		if (light < GL_LIGHT0 || light >= GL_LIGHT0 + kLightCount ||
		    (name != GL_AMBIENT && name != GL_DIFFUSE && name != GL_SPECULAR && name != GL_POSITION)) {
			set_error(c, GL_INVALID_ENUM);
			return 0;
		}
		Color data;
		if (!read_light_values(msr, a[2].u, data))
			return 0;
		Light &state = st.lighting.lights[light - GL_LIGHT0];
		switch (name) {
		case GL_AMBIENT: state.ambient = data; break;
		case GL_DIFFUSE: state.diffuse = data; break;
		case GL_SPECULAR: state.specular = data; break;
		case GL_POSITION:
			// The light stays in eye space after subsequent camera or object transforms.
			transform(c->stacks[0].back(), data.data(), state.position.data());
			break;
		}
		return 0;
	}
	case F_glLightModelfv:
		if (a[0].u == GL_LIGHT_MODEL_AMBIENT) {
			Color data;
			if (read_light_values(msr, a[1].u, data))
				st.lighting.ambient = data;
		} else {
			set_error(c, GL_INVALID_ENUM);
		}
		return 0;
	case F_glLightModeli:
		if (a[0].u == GL_LIGHT_MODEL_TWO_SIDE)
			st.lighting.two_sided = a[1].u != 0;
		else if (a[0].u == GL_LIGHT_MODEL_LOCAL_VIEWER)
			st.lighting.local_viewer = a[1].u != 0;
		else
			set_error(c, GL_INVALID_ENUM);
		return 0;
	case F_glMaterialf: case F_glMaterialfv: {
		const uint32 face = a[0].u, name = a[1].u;
		const bool shininess = name == GL_SHININESS;
		if (!valid_face(face) || (!shininess && (f == F_glMaterialf || !valid_material_color(name)))) {
			set_error(c, GL_INVALID_ENUM);
			return 0;
		}
		Color data{};
		if (f == F_glMaterialf)
			data[0] = float(a[2].d);
		else if (!read_light_values(msr, a[2].u, data, shininess ? 1 : 4))
			return 0;
		if (shininess && (data[0] < 0 || data[0] > 128)) {
			set_error(c, GL_INVALID_VALUE);
			return 0;
		}
		for (unsigned side = 0; side < 2; ++side) {
			if (!selects_face(face, side))
				continue;
			Material &material = st.lighting.materials[side];
			if (shininess)
				material.shininess = data[0];
			else
				material_color(material, name, data);
		}
		return 0;
	}
	case F_glColorMaterial:
		if (!valid_face(a[0].u) || !valid_material_color(a[1].u)) {
			set_error(c, GL_INVALID_ENUM);
			return 0;
		}
		st.lighting.color_face = a[0].u;
		st.lighting.color_mode = a[1].u;
		track_current_color(st);
		return 0;

	// Accepted and not acted on: their features say so when enabled
	case F_glFogf: case F_glFogfv: case F_glFogi: case F_glFogiv:
	case F_glLightf: case F_glLighti: case F_glLightiv:
	case F_glLightModelf: case F_glLightModeliv:
	case F_glMateriali: case F_glMaterialiv:
	case F_glTexGend: case F_glTexGendv: case F_glTexGenf: case F_glTexGenfv: case F_glTexGeni: case F_glTexGeniv:
	case F_glClipPlane: case F_glStencilFunc: case F_glStencilMask: case F_glStencilOp:
	case F_glLineStipple: case F_glPolygonStipple: case F_glLogicOp: case F_glIndexMask:
	case F_glPixelTransferf: case F_glPixelTransferi: case F_glPixelZoom:
	case F_glPixelMapfv: case F_glPixelMapuiv: case F_glPixelMapusv:
	case F_glBlendColorEXT: case F_glBlendEquationEXT:
		return 0;
	}

	Missing(names[f]);
	return 0;
}

}	// namespace gl
