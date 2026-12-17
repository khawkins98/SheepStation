/*
 * Clean-room Apple OpenGL (AGL + GL 1.1) C ABI declarations for PowerPC Mac OS 9.
 * Zero proprietary Apple SDK headers imported. Resolved at runtime from CFM
 * "OpenGLLibrary" verifying kTVectorCFragSymbol (cls == 2).
 */
#ifndef AGL_ABI_H
#define AGL_ABI_H

#include <Multiverse.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    kPowerPCCFragArchAgl = 0x70777063u, /* 'pwpc' */
    kTVectorCFragSymbolAgl = 2
};

typedef unsigned char GLboolean;
typedef unsigned int GLenum;
typedef unsigned int GLbitfield;
typedef int GLint;
typedef unsigned int GLuint;
typedef int GLsizei;
typedef float GLfloat;
typedef float GLclampf;
typedef unsigned char GLubyte;
typedef double GLdouble;
typedef double GLclampd;

typedef GDHandle AGLDevice;
typedef CGrafPtr AGLDrawable;
typedef struct __AGLPixelFormatRec *AGLPixelFormat;
typedef struct __AGLRendererInfoRec *AGLRendererInfo;
typedef struct __AGLContextRec *AGLContext;

_Static_assert(sizeof(void *) == 4 && sizeof(GLint) == 4 && sizeof(GLfloat) == 4,
               "PPC32 OpenGL ABI");

enum {
    AGL_NONE = 0,
    AGL_ALL_RENDERERS = 1,
    AGL_BUFFER_SIZE = 2,
    AGL_LEVEL = 3,
    AGL_RGBA = 4,
    AGL_DOUBLEBUFFER = 5,
    AGL_STEREO = 6,
    AGL_AUX_BUFFERS = 7,
    AGL_RED_SIZE = 8,
    AGL_GREEN_SIZE = 9,
    AGL_BLUE_SIZE = 10,
    AGL_ALPHA_SIZE = 11,
    AGL_DEPTH_SIZE = 12,
    AGL_STENCIL_SIZE = 13,
    AGL_RENDERER_ID = 70,
    AGL_SINGLE_RENDERER = 71,
    AGL_NO_RECOVERY = 72,
    AGL_ACCELERATED = 73,
    AGL_CLOSEST_POLICY = 74,
    AGL_ROBUST = 75
};

enum {
    GL_FALSE = 0,
    GL_TRUE = 1,
    GL_TRIANGLES = 0x0004,
    GL_TRIANGLE_STRIP = 0x0005,
    GL_TRIANGLE_FAN = 0x0006,
    GL_QUADS = 0x0007,
    GL_DEPTH_BUFFER_BIT = 0x00000100,
    GL_COLOR_BUFFER_BIT = 0x00004000,
    GL_LESS = 0x0201,
    GL_LEQUAL = 0x0203,
    GL_ALWAYS = 0x0207,
    GL_SRC_ALPHA = 0x0302,
    GL_ONE_MINUS_SRC_ALPHA = 0x0303,
    GL_BACK = 0x0405,
    GL_FRONT = 0x0404,
    GL_FRONT_AND_BACK = 0x0408,
    GL_CW = 0x0900,
    GL_CCW = 0x0901,
    GL_CULL_FACE = 0x0B44,
    GL_FOG = 0x0B60,
    GL_FOG_DENSITY = 0x0B62,
    GL_FOG_START = 0x0B63,
    GL_FOG_END = 0x0B64,
    GL_FOG_MODE = 0x0B65,
    GL_FOG_COLOR = 0x0B66,
    GL_DEPTH_TEST = 0x0B71,
    GL_BLEND = 0x0BE2,
    GL_PACK_ALIGNMENT = 0x0D05,
    GL_UNPACK_ALIGNMENT = 0x0CF5,
    GL_TEXTURE_2D = 0x0DE1,
    GL_UNSIGNED_BYTE = 0x1401,
    GL_MODELVIEW = 0x1700,
    GL_PROJECTION = 0x1701,
    GL_RGBA = 0x1908,
    GL_FLAT = 0x1D00,
    GL_SMOOTH = 0x1D01,
    GL_REPLACE = 0x1E01,
    GL_VENDOR = 0x1F00,
    GL_RENDERER = 0x1F01,
    GL_VERSION = 0x1F02,
    GL_MODULATE = 0x2100,
    GL_DECAL = 0x2101,
    GL_TEXTURE_ENV_MODE = 0x2200,
    GL_TEXTURE_ENV = 0x2300,
    GL_NEAREST = 0x2600,
    GL_LINEAR = 0x2601,
    GL_LINEAR_MIPMAP_LINEAR = 0x2703,
    GL_TEXTURE_MAG_FILTER = 0x2800,
    GL_TEXTURE_MIN_FILTER = 0x2801,
    GL_TEXTURE_WRAP_S = 0x2802,
    GL_TEXTURE_WRAP_T = 0x2803,
    GL_CLAMP = 0x2900,
    GL_REPEAT = 0x2901,
    GL_CLAMP_TO_EDGE = 0x812F
};

typedef AGLRendererInfo (*FnAglQueryRendererInfo)(const AGLDevice *gdevs, GLint ndev);
typedef void (*FnAglDestroyRendererInfo)(AGLRendererInfo info);
typedef AGLRendererInfo (*FnAglNextRendererInfo)(AGLRendererInfo info);
typedef GLboolean (*FnAglDescribeRenderer)(AGLRendererInfo info, GLint prop, GLint *value);
typedef AGLPixelFormat (*FnAglChoosePixelFormat)(const AGLDevice *gdevs, GLint ndev, const GLint *attribs);
typedef void (*FnAglDestroyPixelFormat)(AGLPixelFormat pix);
typedef AGLContext (*FnAglCreateContext)(AGLPixelFormat pix, AGLContext share);
typedef GLboolean (*FnAglDestroyContext)(AGLContext ctx);
typedef GLboolean (*FnAglSetDrawable)(AGLContext ctx, AGLDrawable draw);
typedef GLboolean (*FnAglSetCurrentContext)(AGLContext ctx);
typedef void (*FnAglSwapBuffers)(AGLContext ctx);
typedef GLenum (*FnAglGetError)(void);

typedef void (*FnGlViewport)(GLint x, GLint y, GLsizei width, GLsizei height);
typedef void (*FnGlMatrixMode)(GLenum mode);
typedef void (*FnGlLoadIdentity)(void);
typedef void (*FnGlOrtho)(GLdouble left, GLdouble right, GLdouble bottom, GLdouble top,
                          GLdouble zNear, GLdouble zFar);
typedef void (*FnGlClearColor)(GLclampf red, GLclampf green, GLclampf blue, GLclampf alpha);
typedef void (*FnGlClearDepth)(GLclampd depth);
typedef void (*FnGlClear)(GLbitfield mask);
typedef void (*FnGlEnable)(GLenum cap);
typedef void (*FnGlDisable)(GLenum cap);
typedef void (*FnGlDepthFunc)(GLenum func);
typedef void (*FnGlBlendFunc)(GLenum sfactor, GLenum dfactor);
typedef void (*FnGlCullFace)(GLenum mode);
typedef void (*FnGlFrontFace)(GLenum mode);
typedef void (*FnGlShadeModel)(GLenum mode);
typedef void (*FnGlFogi)(GLenum pname, GLint param);
typedef void (*FnGlFogf)(GLenum pname, GLfloat param);
typedef void (*FnGlFogfv)(GLenum pname, const GLfloat *params);
typedef void (*FnGlBegin)(GLenum mode);
typedef void (*FnGlEnd)(void);
typedef void (*FnGlColor4f)(GLfloat red, GLfloat green, GLfloat blue, GLfloat alpha);
typedef void (*FnGlTexCoord2f)(GLfloat s, GLfloat t);
typedef void (*FnGlVertex3f)(GLfloat x, GLfloat y, GLfloat z);
typedef void (*FnGlGenTextures)(GLsizei n, GLuint *textures);
typedef void (*FnGlDeleteTextures)(GLsizei n, const GLuint *textures);
typedef void (*FnGlBindTexture)(GLenum target, GLuint texture);
typedef void (*FnGlTexParameteri)(GLenum target, GLenum pname, GLint param);
typedef void (*FnGlTexEnvi)(GLenum target, GLenum pname, GLint param);
typedef void (*FnGlTexImage2D)(GLenum target, GLint level, GLint internalformat,
                               GLsizei width, GLsizei height, GLint border,
                               GLenum format, GLenum type, const void *pixels);
typedef void (*FnGlPixelStorei)(GLenum pname, GLint param);
typedef void (*FnGlReadBuffer)(GLenum mode);
typedef void (*FnGlReadPixels)(GLint x, GLint y, GLsizei width, GLsizei height,
                               GLenum format, GLenum type, void *pixels);
typedef void (*FnGlFinish)(void);
typedef const GLubyte *(*FnGlGetString)(GLenum name);
typedef GLenum (*FnGlGetError)(void);

typedef struct AglApi {
    ConnectionID conn;
    FnAglQueryRendererInfo aglQueryRendererInfo;
    FnAglDestroyRendererInfo aglDestroyRendererInfo;
    FnAglNextRendererInfo aglNextRendererInfo;
    FnAglDescribeRenderer aglDescribeRenderer;
    FnAglChoosePixelFormat aglChoosePixelFormat;
    FnAglDestroyPixelFormat aglDestroyPixelFormat;
    FnAglCreateContext aglCreateContext;
    FnAglDestroyContext aglDestroyContext;
    FnAglSetDrawable aglSetDrawable;
    FnAglSetCurrentContext aglSetCurrentContext;
    FnAglSwapBuffers aglSwapBuffers;
    FnAglGetError aglGetError;

    FnGlViewport glViewport;
    FnGlMatrixMode glMatrixMode;
    FnGlLoadIdentity glLoadIdentity;
    FnGlOrtho glOrtho;
    FnGlClearColor glClearColor;
    FnGlClearDepth glClearDepth;
    FnGlClear glClear;
    FnGlEnable glEnable;
    FnGlDisable glDisable;
    FnGlDepthFunc glDepthFunc;
    FnGlBlendFunc glBlendFunc;
    FnGlCullFace glCullFace;
    FnGlFrontFace glFrontFace;
    FnGlShadeModel glShadeModel;
    FnGlFogi glFogi;
    FnGlFogf glFogf;
    FnGlFogfv glFogfv;
    FnGlBegin glBegin;
    FnGlEnd glEnd;
    FnGlColor4f glColor4f;
    FnGlTexCoord2f glTexCoord2f;
    FnGlVertex3f glVertex3f;
    FnGlGenTextures glGenTextures;
    FnGlDeleteTextures glDeleteTextures;
    FnGlBindTexture glBindTexture;
    FnGlTexParameteri glTexParameteri;
    FnGlTexEnvi glTexEnvi;
    FnGlTexImage2D glTexImage2D;
    FnGlPixelStorei glPixelStorei;
    FnGlReadBuffer glReadBuffer;
    FnGlReadPixels glReadPixels;
    FnGlFinish glFinish;
    FnGlGetString glGetString;
    FnGlGetError glGetError;
} AglApi;

static inline Boolean agl_find_tvector(ConnectionID conn, ConstStr255Param name, void **out_fn)
{
    Ptr sym = NULL;
    SymClass cls = 0;

    if (FindSymbol(conn, name, &sym, &cls) != noErr || sym == NULL || cls != kTVectorCFragSymbolAgl) {
        return false;
    }
    *out_fn = (void *)sym;
    return true;
}

static inline Boolean agl_load_api(AglApi *api)
{
    Ptr main_addr = NULL;
    Str255 err_name;

    if (api == NULL) {
        return false;
    }
    api->conn = NULL;
    if (GetSharedLibrary("\pOpenGLLibrary", kPowerPCCFragArchAgl, kReferenceCFrag,
                         &api->conn, &main_addr, err_name) != noErr ||
        api->conn == NULL) {
        return false;
    }
    if (!agl_find_tvector(api->conn, "\paglQueryRendererInfo", (void **)&api->aglQueryRendererInfo) ||
        !agl_find_tvector(api->conn, "\paglDestroyRendererInfo", (void **)&api->aglDestroyRendererInfo) ||
        !agl_find_tvector(api->conn, "\paglNextRendererInfo", (void **)&api->aglNextRendererInfo) ||
        !agl_find_tvector(api->conn, "\paglDescribeRenderer", (void **)&api->aglDescribeRenderer) ||
        !agl_find_tvector(api->conn, "\paglChoosePixelFormat", (void **)&api->aglChoosePixelFormat) ||
        !agl_find_tvector(api->conn, "\paglDestroyPixelFormat", (void **)&api->aglDestroyPixelFormat) ||
        !agl_find_tvector(api->conn, "\paglCreateContext", (void **)&api->aglCreateContext) ||
        !agl_find_tvector(api->conn, "\paglDestroyContext", (void **)&api->aglDestroyContext) ||
        !agl_find_tvector(api->conn, "\paglSetDrawable", (void **)&api->aglSetDrawable) ||
        !agl_find_tvector(api->conn, "\paglSetCurrentContext", (void **)&api->aglSetCurrentContext) ||
        !agl_find_tvector(api->conn, "\paglSwapBuffers", (void **)&api->aglSwapBuffers) ||
        !agl_find_tvector(api->conn, "\paglGetError", (void **)&api->aglGetError) ||
        !agl_find_tvector(api->conn, "\pglViewport", (void **)&api->glViewport) ||
        !agl_find_tvector(api->conn, "\pglMatrixMode", (void **)&api->glMatrixMode) ||
        !agl_find_tvector(api->conn, "\pglLoadIdentity", (void **)&api->glLoadIdentity) ||
        !agl_find_tvector(api->conn, "\pglOrtho", (void **)&api->glOrtho) ||
        !agl_find_tvector(api->conn, "\pglClearColor", (void **)&api->glClearColor) ||
        !agl_find_tvector(api->conn, "\pglClearDepth", (void **)&api->glClearDepth) ||
        !agl_find_tvector(api->conn, "\pglClear", (void **)&api->glClear) ||
        !agl_find_tvector(api->conn, "\pglEnable", (void **)&api->glEnable) ||
        !agl_find_tvector(api->conn, "\pglDisable", (void **)&api->glDisable) ||
        !agl_find_tvector(api->conn, "\pglDepthFunc", (void **)&api->glDepthFunc) ||
        !agl_find_tvector(api->conn, "\pglBlendFunc", (void **)&api->glBlendFunc) ||
        !agl_find_tvector(api->conn, "\pglCullFace", (void **)&api->glCullFace) ||
        !agl_find_tvector(api->conn, "\pglFrontFace", (void **)&api->glFrontFace) ||
        !agl_find_tvector(api->conn, "\pglShadeModel", (void **)&api->glShadeModel) ||
        !agl_find_tvector(api->conn, "\pglFogi", (void **)&api->glFogi) ||
        !agl_find_tvector(api->conn, "\pglFogf", (void **)&api->glFogf) ||
        !agl_find_tvector(api->conn, "\pglFogfv", (void **)&api->glFogfv) ||
        !agl_find_tvector(api->conn, "\pglBegin", (void **)&api->glBegin) ||
        !agl_find_tvector(api->conn, "\pglEnd", (void **)&api->glEnd) ||
        !agl_find_tvector(api->conn, "\pglColor4f", (void **)&api->glColor4f) ||
        !agl_find_tvector(api->conn, "\pglTexCoord2f", (void **)&api->glTexCoord2f) ||
        !agl_find_tvector(api->conn, "\pglVertex3f", (void **)&api->glVertex3f) ||
        !agl_find_tvector(api->conn, "\pglGenTextures", (void **)&api->glGenTextures) ||
        !agl_find_tvector(api->conn, "\pglDeleteTextures", (void **)&api->glDeleteTextures) ||
        !agl_find_tvector(api->conn, "\pglBindTexture", (void **)&api->glBindTexture) ||
        !agl_find_tvector(api->conn, "\pglTexParameteri", (void **)&api->glTexParameteri) ||
        !agl_find_tvector(api->conn, "\pglTexEnvi", (void **)&api->glTexEnvi) ||
        !agl_find_tvector(api->conn, "\pglTexImage2D", (void **)&api->glTexImage2D) ||
        !agl_find_tvector(api->conn, "\pglPixelStorei", (void **)&api->glPixelStorei) ||
        !agl_find_tvector(api->conn, "\pglReadBuffer", (void **)&api->glReadBuffer) ||
        !agl_find_tvector(api->conn, "\pglReadPixels", (void **)&api->glReadPixels) ||
        !agl_find_tvector(api->conn, "\pglFinish", (void **)&api->glFinish) ||
        !agl_find_tvector(api->conn, "\pglGetString", (void **)&api->glGetString) ||
        !agl_find_tvector(api->conn, "\pglGetError", (void **)&api->glGetError)) {
        (void)CloseConnection(&api->conn);
        api->conn = NULL;
        return false;
    }
    return true;
}

static inline void agl_unload_api(AglApi *api)
{
    if (api != NULL && api->conn != NULL) {
        (void)CloseConnection(&api->conn);
        api->conn = NULL;
    }
}

#ifdef __cplusplus
}
#endif

#endif /* AGL_ABI_H */
