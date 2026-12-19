#ifndef SHEEPSTATION_OPENGL_TRIANGLE_PROBE_H
#define SHEEPSTATION_OPENGL_TRIANGLE_PROBE_H

#include "agl_abi.h"

typedef void (*Color3f)(GLfloat, GLfloat, GLfloat);

#ifdef OPENGL_TEXTURED_PROBE
#include "opengl_texture_probe.h"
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

static Boolean probe_metadata(ConnectionID connection, TbLog *journal, AGLDevice device,
                              AGLPixelFormat format, AGLContext context)
{
    typedef void (*Version)(GLint *, GLint *);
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
#define GL_PROBE_BIND(symbol, fn) agl_find_tvector(connection, "\p" #symbol, (void **)&fn)
    if (!GL_PROBE_BIND(aglGetVersion, version) || !GL_PROBE_BIND(aglQueryRendererInfo, query) ||
        !GL_PROBE_BIND(aglDescribeRenderer, describe) || !GL_PROBE_BIND(aglDestroyRendererInfo, destroy) ||
        !GL_PROBE_BIND(aglDescribePixelFormat, describe_format) || !GL_PROBE_BIND(aglSetInteger, set) ||
        !GL_PROBE_BIND(glGetString, get_string)) {
        tb_log_line(journal, "triangle-metadata=bind-fail");
        return false;
    }
#undef GL_PROBE_BIND
    GLint major = 0, minor = 0, accelerated = 0, memory = 0, depth = -1, stencil = -1;
    const GLint interval = 0;
    AGLRendererInfo renderer = query(&device, 1);
    version(&major, &minor);
    Boolean reported = renderer && describe(renderer, AGL_ACCELERATED, &accelerated) &&
                       describe(renderer, 120, &memory) &&
                       describe_format(format, AGL_DEPTH_SIZE, &depth) &&
                       describe_format(format, 13, &stencil) && set(context, 222, &interval);
    if (renderer)
        destroy(renderer);
    const GLubyte *vendor = get_string(GL_VENDOR);
    const GLubyte *driver = get_string(GL_RENDERER);
    const GLubyte *gl_version = get_string(GL_VERSION);
    const GLubyte *extensions = get_string(0x1f03);
    const Boolean strings_ok = vendor && strcmp((const char *)vendor, "SheepStation") == 0 &&
                               driver && *driver && gl_version && strcmp((const char *)gl_version, "1.1") == 0 &&
                               extensions && !*extensions;
    reported = reported && major == 1 && minor == 1 && accelerated == 1 && memory == 32 * 1024 * 1024 &&
               depth == 16 && stencil == 0 && strings_ok;
    tb_log_line(journal, "triangle-metadata=%s agl=%d.%d gpu=%d memory=%ld depth=%d stencil=%d strings=%d",
                reported ? "pass" : "fail", major, minor, accelerated, (long)memory, depth, stencil, strings_ok);
    return reported;
}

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
#undef GL_PROBE_BIND

    enum { size = 128 };
    const Rect pixels = {0, 0, size, size};
    const Rect placement = {100, 100, 100 + size, 100 + size};
    Rect left_only = {0, 0, size, size / 2};
    const GLint attrs[] = {AGL_RGBA, AGL_DOUBLEBUFFER, 72, AGL_ACCELERATED, AGL_RED_SIZE, 5,
                           AGL_GREEN_SIZE, 5, AGL_BLUE_SIZE, 5, AGL_ALPHA_SIZE, 0,
                           13, 8, AGL_DEPTH_SIZE, 16, AGL_NONE};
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

    clear_color(0.0f, 0.0f, 0.25f, 1.0f);
    clear(GL_COLOR_BUFFER_BIT);
#ifdef OPENGL_TEXTURED_PROBE
    if (!probe_indexed_lighting(connection, journal, context, swap, color))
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
    swap(context);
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
