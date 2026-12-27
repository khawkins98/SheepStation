/*
 *  gl_context.h - The OpenGL state machine behind the guest's contexts
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#ifndef GL_CONTEXT_H
#define GL_CONTEXT_H

namespace gl {

// The calls, numbered as in the guest library
enum {
#define GL_FUNCTION(n, name, ret, args) F_##name = n,
#include "gl_functions.inc"
#undef GL_FUNCTION
	F_COUNT,
	F_INIT = F_COUNT,		// The library's initialisation routine
	F_TERM					// and its termination routine
};

// One argument of a call
struct Arg {
	uint32 u;		// Integer and pointer arguments
	double d;		// Floating-point arguments
};

// What the pixel format gives a context
struct Format {
	bool double_buffer = false;
	int32 color = 32, alpha = 0, depth = 0, stencil = 0;
};

// What an application's contexts share: textures, and the names of
// textures and display lists
struct Shared;
Shared *SharedNew();
void SharedDelete(Shared *s);

constexpr int kLightCount = 8;

struct Context;
Context *ContextNew(Shared *s, const Format &f, bool trace_draws, bool cva_enabled = true);
void ContextDelete(Context *c);

// The size of the drawable. The picture is lost when it changes. False
// if there is nothing to draw with.
bool ContextSetSize(Context *c, int w, int h);
void ContextGetSize(const Context *c, int &w, int &h);

// A call other than an agl one, with this context current
uint32 ContextCall(Context *c, int f, const Arg *a, uint32 msr);

// Whether glFlush and glFinish should show the picture: the context
// draws to the front buffer
bool ContextDrawsToFront(const Context *c);

// End the diagnostic interval at a guest swap, with an optional bounded receipt.
void ContextTraceFrame(Context *c, bool report);

// Draw what is pending and read the picture: w * h pixels of 0xAARRGGBB,
// top row first
bool ContextRead(Context *c, uint32 *pixels);

// Draw what is pending and send for the picture without waiting for it:
// ContextRead() returns it, if no call came in between
bool ContextReadLater(Context *c);

// Provided by opengl.cpp: a line in the log under the call being made,
// and a note (once per text) that the guest asked for something we do
// not do
void Note(const char *fmt, ...);
void Missing(const char *what);

}

#endif
