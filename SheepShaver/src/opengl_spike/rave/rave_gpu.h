/*
 *  rave_gpu.h - Drawing for the RAVE engine on the host's GPU
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#ifndef RAVE_GPU_H
#define RAVE_GPU_H

namespace rave_gpu {

// One corner of a triangle, in pixels of the target. 68 bytes, and the
// layout the vertex shader reads.
struct Vertex {
	float x, y, z, inv_w;			// inv_w must be 1 where the guest gave none
	float r, g, b, a;
	float u, v;						// Both divided by w
	float kr, kg, kb;				// Scale for the texture colour
	float sr, sg, sb;				// Highlight added to it
	float rq = 0;					// OpenGL: 1/q where inv_w has q in it, else 0 (see rave.vert.hlsl)
};

// Blend factors, for OpenGL's arbitrary ones
enum {
	BF_RAVE,						// None given: RAVE's blending, as 'blend' says
	BF_ZERO, BF_ONE, BF_SRC_COLOR, BF_ONE_MINUS_SRC_COLOR, BF_DST_COLOR, BF_ONE_MINUS_DST_COLOR,
	BF_SRC_ALPHA, BF_ONE_MINUS_SRC_ALPHA, BF_DST_ALPHA, BF_ONE_MINUS_DST_ALPHA,
	BF_SRC_ALPHA_SATURATE = 13
};

// How a texture is sampled, beyond 'filter'. Zero is RAVE's way: 'filter'
// for both minifying and magnifying, one level, repeating.
enum {
	SAMPLE_GIVEN = 0x80,			// The bits below apply
	SAMPLE_MIN_LINEAR = 0x01,
	SAMPLE_MIP_NEAREST = 0x02, SAMPLE_MIP_LINEAR = 0x04,
	SAMPLE_CLAMP_S = 0x08, SAMPLE_CLAMP_T = 0x10
};

// Everything zero is RAVE's defaults for what it does not set
struct State {
	uint32 z_func = 0;				// The guest's numbering: 0 none, 1 <, 2 ==, 3 <=, 4 >, 5 !=, 6 >=, 7 always, 8 never
	bool z_write = false;
	bool persp_z = false;			// Depth from inv_w, not z
	uint32 blend = 0;				// 0 colours already multiplied by alpha, otherwise not
	void *texture = 0;				// From TextureNew(), or NULL
	bool filter = false;			// Linear when magnifying (and minifying unless 'sample' says)
	uint32 tex_op = 0;				// Bit 0 scale, bit 1 highlight, bit 2 decal
	uint32 alpha_func = 0;			// 0 none, then as z_func
	float alpha_ref = 0;

	// For OpenGL
	uint8 src_factor = BF_RAVE, dst_factor = BF_RAVE;	// BF_ONE, BF_ZERO is no blending
	uint8 color_mask_off = 0;		// Channels not written: 1 red, 2 green, 4 blue, 8 alpha
	uint8 sample = 0;				// SAMPLE_ bits
	uint8 max_level = 0;			// Highest mipmap level sampled
	bool scissor = false;			// Draw only inside this rectangle of the target
	int16 sx = 0, sy = 0, sw = 0, sh = 0;
};

// Whether there is a GPU to draw with. False sends the engine back to its
// own rasteriser.
bool Available();
const char *DriverName();

void *TargetNew(int w, int h);
void TargetDelete(void *target);

// Pixels are 0xAARRGGBB
void *TextureNew(int w, int h, const uint32 *argb);
void TextureUpdate(void *texture, int w, int h, const uint32 *argb);
void TextureDelete(void *texture);
void DrainDeadTextures();

// A texture with room for mipmaps, its contents undefined until updated,
// and an update of part of one level. An update waits for the drawing
// that uses the texture's old contents.
void *TextureNewLevels(int w, int h, int levels);
void TextureUpdateRect(void *texture, int level, int x, int y, int w, int h, const uint32 *argb);

// Triangles: n is a multiple of three
void Draw(void *target, const State &state, const Vertex *v, int n);
// The whole target; colour is a r g b, depth goes to 1
void Clear(void *target, bool color, bool depth, const float *argb);
void Discard(void *target);			// Forget what was drawn since the last Finish()

// Draw what is pending and read the picture back as 0xAARRGGBB
bool Finish(void *target, uint32 *pixels);

// Draw what is pending and send for the picture, without waiting for it.
// The next Finish() waits for it and returns it, if nothing was drawn or
// cleared since; anything else that sends work to the GPU for the target
// waits for it first.
bool FinishLater(void *target);

}

#endif
