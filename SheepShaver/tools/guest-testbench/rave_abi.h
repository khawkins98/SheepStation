/*
 * Clean-room QuickDraw 3D RAVE C ABI declarations for PowerPC Mac OS 9.
 * Zero proprietary Apple SDK headers imported. Layout and offsets follow
 * documented Classic PPC32 Mixed Mode / CFM ABI invariants and are guarded
 * by compile-time _Static_assert checks.
 */
#ifndef RAVE_ABI_H
#define RAVE_ABI_H

#include <Multiverse.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    kPowerPCCFragArchRave = 0x70777063u, /* 'pwpc' */
    kTVectorCFragSymbolRave = 2
};

typedef long TQAError;
enum {
    kQANoErr = 0,
    kQAError = 1,
    kQAOutOfMemory = 2,
    kQANotSupported = 3,
    kQAParamErr = 4,
    kQAInvalidMethod = 5,
    kQAOutOfDate = 6,
    kQACancelled = 7
};

typedef long TQAImagePixelType;
enum {
    kQAPixel_Alpha1 = 0,
    kQAPixel_RGB16 = 1,
    kQAPixel_ARGB16 = 2,
    kQAPixel_RGB32 = 3,
    kQAPixel_ARGB32 = 4,
    kQAPixel_CL4 = 5,
    kQAPixel_CL8 = 6,
    kQAPixel_RGB16_565 = 7
};

typedef long TQADeviceType;
enum {
    kQADeviceMemory = 0,
    kQADeviceGDevice = 1,
    kQADeviceClip = 2
};

typedef long TQAClipType;
enum {
    kQAClipRgn = 0,
    kQAClipWin32Rgn = 1
};

typedef long TQAGestaltSelector;
enum {
    kQAGestalt_OptionalFeatures = 0,
    kQAGestalt_FastFeatures = 1,
    kQAGestalt_VendorID = 2,
    kQAGestalt_EngineID = 3,
    kQAGestalt_Revision = 4,
    kQAGestalt_ASCIINameLength = 5,
    kQAGestalt_ASCIIName = 6,
    kQAGestalt_TextureMemory = 7,
    kQAGestalt_FastTextureMemory = 8
};

enum {
    kQAOptional_DeepZ = 1u << 0,
    kQAOptional_Texture = 1u << 1,
    kQAOptional_Blend = 1u << 4,
    kQAOptional_BlendAlpha = 1u << 5,
    kQAOptional_PerspectiveZ = 1u << 8,
    kQAOptional_NoClear = 1u << 10,
    kQAOptional_NoDither = 1u << 16,
    kQAOptional_Fog = 1u << 17
};

enum {
    kQAContext_None = 0u,
    kQAContext_NoZBuffer = 1u << 0,
    kQAContext_DeepZ = 1u << 1,
    kQAContext_DoubleBuffer = 1u << 2,
    kQAContext_Cache = 1u << 3,
    kQAContext_NoDither = 1u << 4
};

enum {
    kQATexture_None = 0u,
    kQATexture_Lock = 1u << 0,
    kQATexture_Mipmap = 1u << 1,
    kQATexture_NoCompression = 1u << 2,
    kQATexture_HighCompression = 1u << 3
};

typedef long TQATagInt;
typedef long TQATagFloat;
typedef long TQATagPtr;

enum {
    kQATag_ZFunction = 0,
    kQATag_ColorBG_a = 1,
    kQATag_ColorBG_r = 2,
    kQATag_ColorBG_g = 3,
    kQATag_ColorBG_b = 4,
    kQATag_Width = 5,
    kQATag_ZMinOffset = 6,
    kQATag_ZMinScale = 7,
    kQATag_Antialias = 8,
    kQATag_Blend = 9,
    kQATag_PerspectiveZ = 10,
    kQATag_TextureFilter = 11,
    kQATag_TextureOp = 12,
    kQATag_Texture = 13,
    kQATag_CSGTag = 14,
    kQATag_CSGEquation = 15,
    kQATag_BufferComposite = 16,
    kQATag_FogMode = 17,
    kQATag_FogColor_a = 18,
    kQATag_FogColor_r = 19,
    kQATag_FogColor_g = 20,
    kQATag_FogColor_b = 21,
    kQATag_FogStart = 22,
    kQATag_FogEnd = 23,
    kQATag_FogDensity = 24,
    kQATag_TextureWrapU = 110,
    kQATag_TextureWrapV = 111
};

enum {
    kQAZFunction_None = 0,
    kQAZFunction_LT = 1,
    kQAZFunction_EQ = 2,
    kQAZFunction_LE = 3,
    kQAZFunction_GT = 4,
    kQAZFunction_NE = 5,
    kQAZFunction_GE = 6,
    kQAZFunction_True = 7
};

enum {
    kQABlend_PreMultiply = 0,
    kQABlend_Interpolate = 1,
    kQABlend_OpenGL = 2
};

enum {
    kQAPerspectiveZ_Off = 0,
    kQAPerspectiveZ_On = 1
};

enum {
    kQATextureFilter_Fast = 0,
    kQATextureFilter_Mid = 1,
    kQATextureFilter_Best = 2
};

enum {
    kQATextureOp_None = 0,
    kQATextureOp_Modulate = 1u << 0,
    kQATextureOp_Highlight = 1u << 1,
    kQATextureOp_Decal = 1u << 2,
    kQATextureOp_Shrink = 1u << 3
};

enum {
    kQAFogMode_None = 0,
    kQAFogMode_Alpha = 1,
    kQAFogMode_Linear = 2,
    kQAFogMode_Exponential = 3,
    kQAFogMode_ExponentialSquared = 4
};

enum {
    kQAComposite_None = 0,
    kQAComposite_PreMultiply = 1,
    kQAComposite_Interpolate = 2
};

enum {
    kQATriFlags_None = 0u,
    kQATriFlags_Backfacing = 1u << 0
};

typedef struct TQAEngine TQAEngine;
typedef struct TQATexture TQATexture;
typedef struct TQADrawPrivate TQADrawPrivate;
typedef struct TQADrawContext TQADrawContext;

typedef struct TQARect {
    long left;
    long right;
    long top;
    long bottom;
} TQARect;

typedef struct TQAImage {
    long width;
    long height;
    long rowBytes;
    void *pixmap;
} TQAImage;

typedef struct TQADeviceMemory {
    long rowBytes;
    TQAImagePixelType pixelType;
    long width;
    long height;
    void *baseAddr;
} TQADeviceMemory;

typedef union TQAPlatformDevice {
    TQADeviceMemory memoryDevice;
    GDHandle gDevice;
} TQAPlatformDevice;

typedef struct TQADevice {
    TQADeviceType deviceType;
    TQAPlatformDevice device;
} TQADevice;

typedef union TQAPlatformClip {
    RgnHandle clipRgn;
    void *clipWin32Rgn;
} TQAPlatformClip;

typedef struct TQAClip {
    TQAClipType clipType;
    TQAPlatformClip clip;
} TQAClip;

typedef struct TQAVGouraud {
    float x;
    float y;
    float z;
    float invW;
    float r;
    float g;
    float b;
    float a;
} TQAVGouraud;

typedef struct TQAVTexture {
    float x;
    float y;
    float z;
    float invW;
    float r;
    float g;
    float b;
    float a;
    float uOverW;
    float vOverW;
    float kd_r;
    float kd_g;
    float kd_b;
    float ks_r;
    float ks_g;
    float ks_b;
} TQAVTexture;

typedef struct TQATriMeshData {
    long nTriangles;
    const void *triangles;
} TQATriMeshData;

typedef void (*TQASetFloat)(TQADrawContext *drawContext, TQATagFloat tag, float newValue);
typedef void (*TQASetInt)(TQADrawContext *drawContext, TQATagInt tag, unsigned long newValue);
typedef void (*TQASetPtr)(TQADrawContext *drawContext, TQATagPtr tag, const void *newValue);
typedef float (*TQAGetFloat)(const TQADrawContext *drawContext, TQATagFloat tag);
typedef unsigned long (*TQAGetInt)(const TQADrawContext *drawContext, TQATagInt tag);
typedef void *(*TQAGetPtr)(const TQADrawContext *drawContext, TQATagPtr tag);
typedef void (*TQADrawPoint)(const TQADrawContext *drawContext, const TQAVGouraud *v);
typedef void (*TQADrawLine)(const TQADrawContext *drawContext, const TQAVGouraud *v0, const TQAVGouraud *v1);
typedef void (*TQADrawTriGouraud)(const TQADrawContext *drawContext, const TQAVGouraud *v0,
                                  const TQAVGouraud *v1, const TQAVGouraud *v2, unsigned long flags);
typedef void (*TQADrawTriTexture)(const TQADrawContext *drawContext, const TQAVTexture *v0,
                                  const TQAVTexture *v1, const TQAVTexture *v2, unsigned long flags);
typedef void (*TQADrawVGouraud)(const TQADrawContext *drawContext, long nVertices,
                                unsigned long vertexType, const void *vertices,
                                const unsigned long *flags);
typedef void (*TQADrawVTexture)(const TQADrawContext *drawContext, long nVertices,
                                unsigned long vertexType, const void *vertices,
                                const unsigned long *flags);
typedef void (*TQADrawBitmap)(const TQADrawContext *drawContext, const TQAVGouraud *v,
                              void *bitmap);
typedef void (*TQARenderStart)(const TQADrawContext *drawContext, const TQARect *dirtyRect,
                               const TQADrawContext *initialContext);
typedef TQAError (*TQARenderEnd)(const TQADrawContext *drawContext, const TQARect *modifiedRect);
typedef TQAError (*TQARenderAbort)(const TQADrawContext *drawContext);
typedef TQAError (*TQAFlush)(const TQADrawContext *drawContext);
typedef TQAError (*TQASync)(const TQADrawContext *drawContext);
typedef void (*TQAGenericPtr)(void);

struct TQADrawContext {
    TQADrawPrivate *drawPrivate;         /* 0 */
    long version;                        /* 4 */
    TQASetFloat setFloat;                /* 8 */
    TQASetInt setInt;                    /* 12 */
    TQASetPtr setPtr;                    /* 16 */
    TQAGetFloat getFloat;                /* 20 */
    TQAGetInt getInt;                    /* 24 */
    TQAGetPtr getPtr;                    /* 28 */
    TQADrawPoint drawPoint;              /* 32 */
    TQADrawLine drawLine;                /* 36 */
    TQADrawTriGouraud drawTriGouraud;    /* 40 */
    TQADrawTriTexture drawTriTexture;    /* 44 */
    TQADrawVGouraud drawVGouraud;        /* 48 */
    TQADrawVTexture drawVTexture;        /* 52 */
    TQADrawBitmap drawBitmap;            /* 56 */
    TQARenderStart renderStart;          /* 60 */
    TQARenderEnd renderEnd;              /* 64 */
    TQARenderAbort renderAbort;          /* 68 */
    TQAFlush flush;                      /* 72 */
    TQASync sync;                        /* 76 */
    TQAGenericPtr submitVerticesGouraud; /* 80 */
    TQAGenericPtr submitVerticesTexture; /* 84 */
    TQAGenericPtr drawTriMeshGouraud;    /* 88 */
    TQAGenericPtr drawTriMeshTexture;    /* 92 */
    TQAGenericPtr setNoticeMethod;       /* 96 */
    TQAGenericPtr getNoticeMethod;       /* 100 */
};

_Static_assert(sizeof(void *) == 4 && sizeof(long) == 4, "PPC32 RAVE ABI");
_Static_assert(sizeof(TQARect) == 16, "TQARect size");
_Static_assert(sizeof(TQAImage) == 16, "TQAImage size");
_Static_assert(sizeof(TQADeviceMemory) == 20, "TQADeviceMemory size");
_Static_assert(sizeof(TQAVGouraud) == 32, "TQAVGouraud size");
_Static_assert(sizeof(TQAVTexture) == 64, "TQAVTexture size");
_Static_assert(offsetof(TQADrawContext, drawTriGouraud) == 40, "TQADrawContext::drawTriGouraud offset");
_Static_assert(offsetof(TQADrawContext, drawTriTexture) == 44, "TQADrawContext::drawTriTexture offset");
_Static_assert(offsetof(TQADrawContext, renderStart) == 60, "TQADrawContext::renderStart offset");
_Static_assert(offsetof(TQADrawContext, renderEnd) == 64, "TQADrawContext::renderEnd offset");
_Static_assert(offsetof(TQADrawContext, sync) == 76, "TQADrawContext::sync offset");

typedef TQAEngine *(*FnQADeviceGetFirstEngine)(const TQADevice *device);
typedef TQAEngine *(*FnQADeviceGetNextEngine)(const TQADevice *device, const TQAEngine *currentEngine);
typedef TQAError (*FnQAEngineGestalt)(const TQAEngine *engine, TQAGestaltSelector selector, void *response);
typedef TQAError (*FnQADrawContextNew)(const TQADevice *device, const TQARect *rect, const TQAClip *clip,
                                       const TQAEngine *engine, unsigned long flags,
                                       TQADrawContext **newDrawContext);
typedef void (*FnQADrawContextDelete)(TQADrawContext *drawContext);
typedef TQAError (*FnQATextureNew)(const TQAEngine *engine, unsigned long flags,
                                   TQAImagePixelType pixelType, const TQAImage images[],
                                   TQATexture **newTexture);
typedef TQAError (*FnQATextureDetach)(const TQAEngine *engine, TQATexture *texture);
typedef void (*FnQATextureDelete)(const TQAEngine *engine, TQATexture *texture);

typedef struct RaveApi {
    ConnectionID conn;
    FnQADeviceGetFirstEngine QADeviceGetFirstEngine;
    FnQADeviceGetNextEngine QADeviceGetNextEngine;
    FnQAEngineGestalt QAEngineGestalt;
    FnQADrawContextNew QADrawContextNew;
    FnQADrawContextDelete QADrawContextDelete;
    FnQATextureNew QATextureNew;
    FnQATextureDetach QATextureDetach;
    FnQATextureDelete QATextureDelete;
} RaveApi;

static inline Boolean rave_find_tvector(ConnectionID conn, ConstStr255Param name, void **out_fn)
{
    Ptr sym = NULL;
    SymClass cls = 0;

    if (FindSymbol(conn, name, &sym, &cls) != noErr || sym == NULL || cls != kTVectorCFragSymbolRave) {
        return false;
    }
    *out_fn = (void *)sym;
    return true;
}

static inline Boolean rave_load_api_diag(
    RaveApi *api, OSErr *out_err1, OSErr *out_err2,
    const char **out_sym, Str255 out_err_name)
{
    Ptr main_addr = NULL;
    Str255 err_name;
    OSErr e1 = noErr, e2 = noErr;

    memset(err_name, 0, sizeof err_name);
    if (out_err1 != NULL) *out_err1 = noErr;
    if (out_err2 != NULL) *out_err2 = noErr;
    if (out_sym != NULL) *out_sym = NULL;
    if (out_err_name != NULL) out_err_name[0] = 0;
    if (api == NULL) {
        return false;
    }
    api->conn = NULL;
    e1 = GetSharedLibrary("\pQuickDraw\xaa 3D Accelerator", kPowerPCCFragArchRave,
                          kReferenceCFrag, &api->conn, &main_addr, err_name);
    if (e1 != noErr) {
        api->conn = NULL;
        e2 = GetSharedLibrary("\pQuickDraw\xaa 3D RAVE", kPowerPCCFragArchRave,
                              kReferenceCFrag, &api->conn, &main_addr, err_name);
    }
    if (e1 != noErr && e2 != noErr) {
        api->conn = NULL;
        e2 = GetSharedLibrary("\pQuickDraw 3D RAVE", kPowerPCCFragArchRave,
                              kReferenceCFrag, &api->conn, &main_addr, err_name);
    }
    if (e1 != noErr && e2 != noErr) {
        if (out_err1 != NULL) *out_err1 = e1;
        if (out_err2 != NULL) *out_err2 = e2;
        if (out_err_name != NULL) {
            unsigned n = (unsigned)err_name[0];
            if (n > 255u) n = 255u;
            memcpy(out_err_name, err_name, n + 1u);
        }
        return false;
    }
    if (api->conn == NULL) {
        if (out_err1 != NULL) *out_err1 = e1;
        if (out_err2 != NULL) *out_err2 = e2;
        return false;
    }
    if (!rave_find_tvector(api->conn, "\pQADeviceGetFirstEngine", (void **)&api->QADeviceGetFirstEngine)) {
        if (out_sym) *out_sym = "QADeviceGetFirstEngine";
    } else if (!rave_find_tvector(api->conn, "\pQADeviceGetNextEngine", (void **)&api->QADeviceGetNextEngine)) {
        if (out_sym) *out_sym = "QADeviceGetNextEngine";
    } else if (!rave_find_tvector(api->conn, "\pQAEngineGestalt", (void **)&api->QAEngineGestalt)) {
        if (out_sym) *out_sym = "QAEngineGestalt";
    } else if (!rave_find_tvector(api->conn, "\pQADrawContextNew", (void **)&api->QADrawContextNew)) {
        if (out_sym) *out_sym = "QADrawContextNew";
    } else if (!rave_find_tvector(api->conn, "\pQADrawContextDelete", (void **)&api->QADrawContextDelete)) {
        if (out_sym) *out_sym = "QADrawContextDelete";
    } else if (!rave_find_tvector(api->conn, "\pQATextureNew", (void **)&api->QATextureNew)) {
        if (out_sym) *out_sym = "QATextureNew";
    } else if (!rave_find_tvector(api->conn, "\pQATextureDetach", (void **)&api->QATextureDetach)) {
        if (out_sym) *out_sym = "QATextureDetach";
    } else if (!rave_find_tvector(api->conn, "\pQATextureDelete", (void **)&api->QATextureDelete)) {
        if (out_sym) *out_sym = "QATextureDelete";
    } else {
        return true;
    }
    (void)CloseConnection(&api->conn);
    api->conn = NULL;
    return false;
}

static inline Boolean rave_load_api(RaveApi *api)
{
    return rave_load_api_diag(api, NULL, NULL, NULL, NULL);
}

static inline void rave_unload_api(RaveApi *api)
{
    if (api != NULL && api->conn != NULL) {
        (void)CloseConnection(&api->conn);
        api->conn = NULL;
    }
}

#ifdef __cplusplus
}
#endif

#endif /* RAVE_ABI_H */
