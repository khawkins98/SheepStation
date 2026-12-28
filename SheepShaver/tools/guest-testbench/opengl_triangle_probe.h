#ifndef SHEEPSTATION_OPENGL_TRIANGLE_PROBE_H
#define SHEEPSTATION_OPENGL_TRIANGLE_PROBE_H

#include "agl_abi.h"

typedef void (*Color3f)(GLfloat, GLfloat, GLfloat);

#ifdef OPENGL_TEXTURED_PROBE
#include "opengl_texture_probe.h"
#elif defined(OPENGL_GRID_PROBE)
#include "opengl_grid_probe.h"
#elif defined(OPENGL_PAIR_PROBE)
#include "opengl_pair_probe.h"
#endif

typedef GLboolean (*SetOffScreen)(AGLContext, GLsizei, GLsizei, GLsizei, void *);

static WindowPtr clipped_triangle_window(const Rect *placement, Rect *left_only,
                                         const Rect *pixels)
{
    WindowPtr window = NewCWindow(NULL, placement, "\pOpenGL Triangle", true, 0,
                                  (WindowPtr)-1L, false, 0);
    if (!window)
        return NULL;
    RGBColor green = {0, 0xffff, 0};
    SetPort(window);
    RGBForeColor(&green);
    PaintRect(pixels);
    ForeColor(blackColor);
    ClipRect(left_only);
    return window;
}

typedef struct OpenGLProbeMetadata {
    GLint agl_major;
    GLint agl_minor;
    GLint accelerated;
    GLint memory;
    GLint depth;
    GLint stencil;
    GLint lights;
    Boolean bound;
    Boolean renderer_ok;
    Boolean swap_interval_ok;
    Boolean portable_strings_ok;
    Boolean hosted_strings_ok;
} OpenGLProbeMetadata;

/* Collect AGL/GL metadata and check portable Apple OpenGL 1.1+ invariants only.
 * Hosted OpenGL vendor/capability assertions stay isolated in
 * probe_hosted_vendor_assertions so portable Apple GL probes can run against
 * Hosted OpenGL, hardware Apple GL, or Apple's software renderer. */
static Boolean probe_portable_metadata(ConnectionID connection, TbLog *journal, AGLDevice device,
                                       AGLPixelFormat format, AGLContext context,
                                       OpenGLProbeMetadata *meta)
{
    typedef void (*Version)(GLint *, GLint *);
    typedef void (*GetInteger)(GLenum, GLint *);
    typedef AGLRendererInfo (*QueryRenderer)(const AGLDevice *, GLint);
    typedef GLboolean (*DescribeRenderer)(AGLRendererInfo, GLenum, GLint *);
    typedef void (*DestroyRenderer)(AGLRendererInfo);
    typedef GLboolean (*DescribeFormat)(AGLPixelFormat, GLenum, GLint *);
    typedef GLboolean (*SetInteger)(AGLContext, GLenum, const GLint *);
    Version version = NULL;
    QueryRenderer query = NULL;
    DescribeRenderer describe = NULL;
    DestroyRenderer destroy = NULL;
    SetInteger set = NULL;
    DescribeFormat describe_format = NULL;
    FnGlGetString get_string = NULL;
    GetInteger get_integer = NULL;
    memset(meta, 0, sizeof(*meta));
    meta->depth = -1;
    meta->stencil = -1;
    meta->lights = -1;
#define GL_PROBE_BIND(symbol, fn) agl_find_tvector(connection, "\p" #symbol, (void **)&fn)
    if (!GL_PROBE_BIND(aglGetVersion, version) || !GL_PROBE_BIND(aglQueryRendererInfo, query) ||
        !GL_PROBE_BIND(aglDescribeRenderer, describe) || !GL_PROBE_BIND(aglDestroyRendererInfo, destroy) ||
        !GL_PROBE_BIND(aglDescribePixelFormat, describe_format) || !GL_PROBE_BIND(aglSetInteger, set) ||
        !GL_PROBE_BIND(glGetString, get_string) || !GL_PROBE_BIND(glGetIntegerv, get_integer)) {
        tb_log_line(journal, "triangle-metadata=bind-fail");
        return false;
    }
#undef GL_PROBE_BIND
    meta->bound = true;
    get_integer(0x0d31, &meta->lights); // GL_MAX_LIGHTS
    const GLint interval = 0;
    AGLRendererInfo renderer = query(&device, 1);
    version(&meta->agl_major, &meta->agl_minor);
    if (renderer) {
        const Boolean has_accel = describe(renderer, AGL_ACCELERATED, &meta->accelerated) != 0;
        const Boolean has_mem = describe(renderer, 120, &meta->memory) != 0;
        meta->renderer_ok = has_accel && has_mem;
        destroy(renderer);
    }
    const Boolean format_ok = describe_format(format, AGL_DEPTH_SIZE, &meta->depth) &&
                              describe_format(format, 13, &meta->stencil);
    meta->swap_interval_ok = set(context, 222, &interval) != 0;
    const GLubyte *vendor = get_string(GL_VENDOR);
    const GLubyte *driver = get_string(GL_RENDERER);
    const GLubyte *gl_version = get_string(GL_VERSION);
    const GLubyte *extensions = get_string(0x1f03);
    meta->portable_strings_ok = vendor && *vendor && driver && *driver &&
                                gl_version && *gl_version && extensions != NULL;
    meta->hosted_strings_ok = meta->portable_strings_ok &&
                              strcmp((const char *)vendor, "SheepStation") == 0 &&
                              strcmp((const char *)gl_version, "1.1") == 0 &&
                              (!*extensions ||
                               strcmp((const char *)extensions, "GL_EXT_compiled_vertex_array") == 0);
    return format_ok && meta->agl_major >= 1 && meta->agl_minor >= 0 &&
           meta->depth >= 16 && meta->stencil >= 0 &&
           meta->portable_strings_ok && meta->lights >= 8;
}

#ifndef OPENGL_PORTABLE_PROBE
/* SheepStation Hosted OpenGL vendor/capability contract. Not asserted by
 * OPENGL_PORTABLE_PROBE builds targeting Apple hardware/software GL. */
static Boolean probe_hosted_vendor_assertions(const OpenGLProbeMetadata *meta)
{
    return meta->renderer_ok && meta->swap_interval_ok &&
           meta->agl_major == 1 && meta->agl_minor == 1 &&
           meta->accelerated == 1 && meta->memory == 32 * 1024 * 1024 &&
           meta->depth == 16 && meta->stencil == 0 &&
           meta->hosted_strings_ok && meta->lights == 8;
}
#endif

static Boolean probe_metadata(ConnectionID connection, TbLog *journal, AGLDevice device,
                              AGLPixelFormat format, AGLContext context)
{
    OpenGLProbeMetadata meta;
    const Boolean portable_ok = probe_portable_metadata(connection, journal, device, format, context, &meta);
    if (!meta.bound)
        return false;
#ifdef OPENGL_PORTABLE_PROBE
    const Boolean reported = portable_ok;
    const Boolean strings_ok = meta.portable_strings_ok;
#else
    const Boolean reported = portable_ok && probe_hosted_vendor_assertions(&meta);
    const Boolean strings_ok = meta.hosted_strings_ok;
#endif
    tb_log_line(journal, "triangle-metadata=%s agl=%d.%d gpu=%d memory=%ld depth=%d stencil=%d strings=%d lights=%d",
                reported ? "pass" : "fail", meta.agl_major, meta.agl_minor, meta.accelerated,
                (long)meta.memory, meta.depth, meta.stencil, strings_ok, meta.lights);
    return reported;
}

#ifdef OPENGL_TEXTURED_PROBE
static Boolean probe_buffer_rect(ConnectionID connection, TbLog *journal, WindowPtr window,
                                 WindowPtr cover, AGLContext context, FnAglSwapBuffers swap,
                                 FnGlClearColor clear_color, FnGlClear clear)
{
    typedef GLboolean (*SetInteger)(AGLContext, GLenum, const GLint *);
    typedef GLboolean (*ContextOption)(AGLContext, GLenum);
    typedef GLboolean (*UpdateContext)(AGLContext);
    SetInteger set = NULL;
    ContextOption enable = NULL, disable = NULL, is_enabled = NULL;
    UpdateContext update = NULL;

#define GL_PROBE_BIND(symbol, fn) agl_find_tvector(connection, "\p" #symbol, (void **)&fn)
    if (!GL_PROBE_BIND(aglSetInteger, set) || !GL_PROBE_BIND(aglEnable, enable) ||
        !GL_PROBE_BIND(aglDisable, disable) || !GL_PROBE_BIND(aglIsEnabled, is_enabled) ||
        !GL_PROBE_BIND(aglUpdateContext, update)) {
        tb_log_line(journal, "buffer-rect=bind-fail");
        return false;
    }
#undef GL_PROBE_BIND

    enum { buffer_rect = 202, page_size = 4096 };
    const Rect all = {0, 0, 128, 128};
    RGBColor green = {0, 0xffff, 0};
    SetPort(window);
    RGBForeColor(&green);
    PaintRect(&all);
    ForeColor(blackColor);
    Point origin = {0, 0};
    LocalToGlobal(&origin);
    const Rect structure = (**((WindowPeek)window)->strucRgn).rgnBBox;
    // The rectangle reaches underneath the existing cover and across the
    // left-half QuickDraw clip. Its origin is relative to the window frame.
    const GLint requested[] = {origin.h + 20 - structure.left,
                               structure.bottom - (origin.v + 24 + 64), 64, 64};
    Ptr allocation = NewPtr(3 * page_size);
    if (!allocation)
        return false;
    const uintptr_t page = ((uintptr_t)allocation + page_size) & ~(uintptr_t)(page_size - 1);
    GLint *parameters = (GLint *)(page - 8);
    memcpy(parameters, requested, sizeof(requested));
    const Boolean configured = !is_enabled(context, buffer_rect) && set(context, buffer_rect, parameters) &&
        enable(context, buffer_rect) && is_enabled(context, buffer_rect) && update(context);
    DisposePtr(allocation);
    if (!configured) {
        tb_log_line(journal, "buffer-rect=configure-fail");
        return false;
    }

    RGBColor inside, left, above, clipped, covering, disabled;
    clear_color(1, 0, 0, 1);
    clear(GL_COLOR_BUFFER_BIT);
    swap(context);
    GetCPixel(28, 29, &inside);
    GetCPixel(12, 29, &left);
    GetCPixel(28, 16, &above);
    GetCPixel(72, 29, &clipped);
    SetPort(cover);
    GetCPixel(12, 12, &covering);
    SetPort(window);

    Boolean restored = disable(context, buffer_rect) && !is_enabled(context, buffer_rect) && update(context);
    clear_color(0, 0, 1, 1);
    clear(GL_COLOR_BUFFER_BIT);
    swap(context);
    GetCPixel(12, 29, &disabled);
    const Boolean result = restored &&
        inside.red == 0xffff && inside.green == 0 && inside.blue == 0 &&
        left.red == 0 && left.green == 0xffff && left.blue == 0 &&
        above.red == 0 && above.green == 0xffff && above.blue == 0 &&
        clipped.red == 0 && clipped.green == 0xffff && clipped.blue == 0 &&
        covering.red == 0xffff && covering.green == 0 && covering.blue == 0xffff &&
        disabled.red == 0 && disabled.green == 0 && disabled.blue == 0xffff;
    tb_log_line(journal, "buffer-rect=%s inside=%04x,%04x,%04x left=%04x,%04x,%04x above=%04x,%04x,%04x",
                result ? "pass" : "fail", inside.red, inside.green, inside.blue,
                left.red, left.green, left.blue, above.red, above.green, above.blue);
    tb_log_line(journal, "buffer-rect-clipped=%04x,%04x,%04x cover=%04x,%04x,%04x disabled=%04x,%04x,%04x",
                clipped.red, clipped.green, clipped.blue, covering.red, covering.green, covering.blue,
                disabled.red, disabled.green, disabled.blue);
    return result;
}
#endif

static Boolean probe_triangle(ConnectionID connection, TbLog *journal, Boolean direct)
{
    FnAglChoosePixelFormat choose = NULL;
    FnAglCreateContext create = NULL;
    FnAglDestroyContext destroy = NULL;
    FnAglDestroyPixelFormat free_format = NULL;
    FnAglSetCurrentContext current = NULL;
    FnAglSwapBuffers swap = NULL;
    SetOffScreen set_offscreen = NULL;
    FnAglSetDrawable set_drawable = NULL;
    FnGlClearColor clear_color = NULL;
    FnGlClear clear = NULL;
    FnGlBegin begin = NULL;
    Color3f color = NULL;
    FnGlEnd end = NULL;
#ifdef OPENGL_FRONT_BUFFER_PROBE
    void (*flush)(void) = NULL, (*finish)(void) = NULL;
#endif
    typedef void (*Vertex2f)(GLfloat, GLfloat);
    Vertex2f vertex = NULL;

#define GL_PROBE_BIND(symbol, fn) agl_find_tvector(connection, "\p" #symbol, (void **)&fn)
    if (!GL_PROBE_BIND(aglChoosePixelFormat, choose) || !GL_PROBE_BIND(aglCreateContext, create) ||
        !GL_PROBE_BIND(aglDestroyContext, destroy) || !GL_PROBE_BIND(aglDestroyPixelFormat, free_format) ||
        !GL_PROBE_BIND(aglSetCurrentContext, current) || !GL_PROBE_BIND(aglSetOffScreen, set_offscreen) ||
        !GL_PROBE_BIND(aglSetDrawable, set_drawable) || !GL_PROBE_BIND(aglSwapBuffers, swap) || !GL_PROBE_BIND(glClearColor, clear_color) ||
        !GL_PROBE_BIND(glClear, clear) || !GL_PROBE_BIND(glBegin, begin) ||
        !GL_PROBE_BIND(glColor3f, color) || !GL_PROBE_BIND(glVertex2f, vertex) || !GL_PROBE_BIND(glEnd, end)) {
        tb_log_line(journal, "triangle-bind=fail");
        return false;
    }
#ifdef OPENGL_FRONT_BUFFER_PROBE
    if (!GL_PROBE_BIND(glFlush, flush) || !GL_PROBE_BIND(glFinish, finish)) {
        tb_log_line(journal, "front-bind=fail");
        return false;
    }
#endif
#undef GL_PROBE_BIND

    enum { size = 128 };
    const Rect pixels = {0, 0, size, size};
    const Rect placement = {100, 100, 100 + size, 100 + size};
    Rect left_only = {0, 0, size, size / 2};
    const GLint attrs[] = {AGL_RGBA,
#ifndef OPENGL_FRONT_BUFFER_PROBE
                           AGL_DOUBLEBUFFER,
#endif
#ifndef OPENGL_PORTABLE_PROBE
                           72, AGL_ACCELERATED,
#endif
                           AGL_RED_SIZE, 5,
                           AGL_GREEN_SIZE, 5, AGL_BLUE_SIZE, 5, AGL_ALPHA_SIZE, 0,
#ifndef OPENGL_PORTABLE_PROBE
                           13, 8,
#endif
                           AGL_DEPTH_SIZE, 16, AGL_NONE};
    AGLDevice device = GetMainDevice();
    GWorldPtr world = NULL;
    PixMapHandle source = NULL;
    WindowPtr window = NULL;
    WindowPtr cover = NULL;
    AGLPixelFormat format = choose(&device, 1, attrs);
    AGLContext context = NULL;
    Boolean locked = false;
    Boolean result = false;
    if (format)
        context = create(format, NULL);
    if (!context || !current(context)) {
        tb_log_line(journal, "triangle-context=fail");
        goto done;
    }
    if (!probe_metadata(connection, journal, device, format, context))
        goto done;
#ifdef OPENGL_PAIR_PROBE
    {
        const Rect right = {100, 300, 100 + size, 300 + size};
        WindowPtr saved;
        GetPort(&saved);
        window = NewCWindow(NULL, &placement, "\pLeft", true, 0, (WindowPtr)-1L, false, 0);
        cover = NewCWindow(NULL, &right, "\pRight", true, 0, (WindowPtr)-1L, false, 0);
        if (window && cover) {
            result = probe_window_pair(journal, window, cover, context, set_drawable, swap,
                                       clear_color, clear);
#ifdef OPENGL_PAIR_INTERLEAVED_PROBE
            if (result) {
                result = probe_window_pair_interleaved(journal, window, cover, context,
                                                       set_drawable, swap, clear_color, clear);
            }
#endif
        }
        SetPort(saved);
        goto done;
    }
#endif
    if (direct) {
        window = clipped_triangle_window(&placement, &left_only, &pixels);
        if (!window || !set_drawable(context, (CGrafPtr)window)) {
            tb_log_line(journal, "triangle-drawable=fail");
            goto done;
        }
    } else {
        if (NewGWorld(&world, 32, &pixels, NULL, NULL, 0) != noErr) {
            tb_log_line(journal, "triangle-gworld=fail");
            goto done;
        }
        source = GetGWorldPixMap(world);
        locked = LockPixels(source);
        if (!locked ||
            !set_offscreen(context, size, size, (*source)->rowBytes & 0x3fff, GetPixBaseAddr(source))) {
            tb_log_line(journal, "triangle-target=fail");
            goto done;
        }
    }

#ifdef OPENGL_GRID_PROBE
    {
        GWorldPtr saved;
        GDHandle device_saved;
        GetGWorld(&saved, &device_saved);
        SetGWorld(world, NULL);
        result = probe_grid(connection, journal, context, swap, begin, end, vertex, color);
        SetGWorld(saved, device_saved);
        goto done;
    }
#endif
#ifdef OPENGL_FRONT_BUFFER_PROBE
    // Neither test uses aglSwapBuffers. The first call must write through to
    // the front GWorld before the subsequent flush draws over it.
    clear_color(0.0f, 1.0f, 0.0f, 1.0f);
    clear(GL_COLOR_BUFFER_BIT);
    finish();
    const unsigned char *first_pixel = (const unsigned char *)GetPixBaseAddr(source);
    Boolean finished = first_pixel[1] <= 4 && first_pixel[2] >= 240 && first_pixel[3] <= 4;
    tb_log_line(journal, "front-finish=%s", finished ? "pass" : "fail");
    if (!finished)
        goto done;
#endif
    clear_color(0.0f, 0.0f, 0.25f, 1.0f);
    clear(GL_COLOR_BUFFER_BIT);
#ifdef OPENGL_TEXTURED_PROBE
    if (!probe_glu_table(connection, journal) ||
        !probe_indexed_lighting(connection, journal, context, swap, color))
        goto done;
    clear(GL_COLOR_BUFFER_BIT);
    if (!draw_textured_triangle(connection, journal, begin, end, color))
        goto done;
#else
    begin(GL_TRIANGLES);
    color(1.0f, 0.0f, 0.0f);
    vertex(-0.9f, -0.75f);
    vertex(0.9f, -0.75f);
    vertex(0.0f, 0.8f);
    end();
#endif
#ifdef OPENGL_FRONT_BUFFER_PROBE
    flush();
#else
    swap(context);
#endif
    if (!direct) {
        const unsigned char *image = (const unsigned char *)GetPixBaseAddr(source);
        const unsigned char *center = image + 76 * ((*source)->rowBytes & 0x3fff) + 48 * 4;
        tb_log_line(journal, "triangle-offscreen=%02x,%02x,%02x", center[1], center[2], center[3]);
        if (center[1] < 240 || center[2] > 4 || center[3] > 4)
            goto done;
        window = clipped_triangle_window(&placement, &left_only, &pixels);
        if (!window) {
            tb_log_line(journal, "triangle-window=fail");
            goto done;
        }
        CopyBits((BitMap *)*source, (BitMap *)*(((CGrafPtr)window)->portPixMap),
                 &pixels, &pixels, srcCopy, NULL);
    }

    RGBColor drawn, clipped, background;
    GetCPixel(48, 76, &drawn);
    GetCPixel(90, 76, &clipped);
    GetCPixel(10, 10, &background);
    result = drawn.red >= 0xf000 && drawn.green <= 0x0800 && drawn.blue <= 0x0800 &&
             clipped.red <= 0x0800 && clipped.green >= 0xf000 && clipped.blue <= 0x0800 &&
             background.red <= 0x0800 && background.green <= 0x0800 &&
             background.blue >= 0x3000 && background.blue <= 0x5000;
    tb_log_line(journal, "triangle-window=%04x,%04x,%04x clipped=%04x,%04x,%04x background=%04x,%04x,%04x",
                drawn.red, drawn.green, drawn.blue, clipped.red, clipped.green, clipped.blue,
                background.red, background.green, background.blue);
    if (direct && result) {
        const Rect cover_placement = {164, 135, 187, 156};
        const Rect cover_pixels = {0, 0, 23, 21};
        RGBColor magenta = {0xffff, 0, 0xffff};
        cover = NewCWindow(NULL, &cover_placement, "\pCover", true, 0,
                           (WindowPtr)-1L, false, 0);
        result = cover != NULL;
        if (cover) {
            SetPort(cover);
            RGBForeColor(&magenta);
            PaintRect(&cover_pixels);
            SetPort(window);
            // Remove the previous triangle from an uncovered part of the window.
            // A refused swap must not pass merely by leaving the first image.
            const Rect erased = {99, 58, 102, 64};
            PaintRect(&erased);
            swap(context);
            GetCPixel(60, 100, &drawn);
            GetCPixel(90, 76, &clipped);
            SetPort(cover);
            RGBColor covering;
            GetCPixel(12, 12, &covering);
            result = drawn.red >= 0xf000 && drawn.green <= 0x0800 && drawn.blue <= 0x0800 &&
                     clipped.red <= 0x0800 && clipped.green >= 0xf000 && clipped.blue <= 0x0800 &&
                     covering.red >= 0xf000 && covering.green <= 0x0800 && covering.blue >= 0xf000;
            tb_log_line(journal, "triangle-cover=%04x,%04x,%04x visible=%04x,%04x,%04x clipped=%04x,%04x,%04x",
                        covering.red, covering.green, covering.blue, drawn.red, drawn.green, drawn.blue,
                        clipped.red, clipped.green, clipped.blue);
        }
    }
#ifdef OPENGL_TEXTURED_PROBE
    if (result)
        result = probe_buffer_rect(connection, journal, window, cover, context, swap, clear_color, clear);
#endif
    {
        const UInt32 deadline = TickCount() + 210;
        while ((SInt32)(deadline - TickCount()) > 0) {
            EventRecord event;
            (void)WaitNextEvent(everyEvent, &event, 1, NULL);
        }
    }

done:
    if (context) {
        if (direct)
            set_drawable(context, NULL);
        current(NULL);
        destroy(context);
    }
    if (cover)
        DisposeWindow(cover);
    if (window)
        DisposeWindow(window);
    if (locked)
        UnlockPixels(source);
    if (world)
        DisposeGWorld(world);
    if (format)
        free_format(format);
    tb_log_line(journal, "triangle=%s", result ? "pass" : "fail");
    return result;
}

#endif
