/*
 * PowerPC CFM Video Digitizer ('vdig') component ('NSWC' 128) for Mac OS 9.
 * Copyright (C) SheepStation contributors — GPL-2.0-or-later.
 *
 * Registers "SheepStation Camera" ('vdig'/'shpc'/'NSGT') with the Component
 * Manager at INIT time and bridges frame grabs over 0xFE7F ('NSCM') to host
 * AVFoundation or deterministic test-pattern video frames in SheepStation.
 */
#include <Multiverse.h>
#include <stdint.h>

enum {
    kWebcamMagic = 0x4E53434DUL,     /* 'NSCM' */
    kWebcamReplyOk = 0x4E534F4BUL,   /* 'NSOK' */
    kWebcamOpQuery = 0UL,
    kWebcamOpOpen = 1UL,
    kWebcamOpClose = 2UL,
    kWebcamOpGrab = 3UL,

    kFmtARGB32 = 0x41524742UL,       /* 'ARGB' */
    kFmtRGB555 = 0x35353542UL,       /* '555B' */
    kFmtRawCodec = 0x72617720UL,     /* 'raw ' */

    kDefaultWidth = 320,
    kDefaultHeight = 240,
    kMinWidth = 160,
    kMinHeight = 120,
    kMaxWidth = 640,
    kMaxHeight = 480,

    kVdigType = 0x76646967UL,        /* 'vdig' */
    kVdigSubType = 0x73687063UL,     /* 'shpc' */
    kVdigMfr = 0x4E534754UL,         /* 'NSGT' */
    kVdigVersion = 0x00020001L,

    kFinderSignature = 0x4D414353UL,  /* 'MACS' */
    kFinderType = 0x464E4452UL,       /* 'FNDR' */
    kTrapOSDispatch = 0xA88F,
    kTrapUnimplemented = 0xA89F,

    kRegisterComponentGlobal = 1,

    kCompOpenSelect = -1,
    kCompCloseSelect = -2,
    kCompCanDoSelect = -3,
    kCompVersionSelect = -4,
    kCompTargetSelect = -6,

    kVDGetMaxSrcRectSelect = 0x0001,
    kVDGetActiveSrcRectSelect = 0x0002,
    kVDSetDigitizerRectSelect = 0x0003,
    kVDGetDigitizerRectSelect = 0x0004,
    kVDGetVBlankRectSelect = 0x0005,
    kVDGetPlayThruDestinationSelect = 0x0008,
    kVDSetBrightnessSelect = 0x000C,
    kVDGetBrightnessSelect = 0x000D,
    kVDSetContrastSelect = 0x000E,
    kVDSetHueSelect = 0x000F,
    kVDSetSharpnessSelect = 0x0010,
    kVDSetSaturationSelect = 0x0011,
    kVDGetContrastSelect = 0x0012,
    kVDGetHueSelect = 0x0013,
    kVDGetSharpnessSelect = 0x0014,
    kVDGetSaturationSelect = 0x0015,
    kVDGrabOneFrameSelect = 0x0016,
    kVDGetDigitizerInfoSelect = 0x0019,
    kVDGetCurrentFlagsSelect = 0x001A,
    kVDSetInputColorSpaceModeSelect = 0x0022,
    kVDGetInputColorSpaceModeSelect = 0x0023,
    kVDSetClipStateSelect = 0x0024,
    kVDGetClipStateSelect = 0x0025,
    kVDSetPlayThruDestinationSelect = 0x002D,
    kVDSetPlayThruOnOffSelect = 0x002E,
    kVDSetFieldPreferenceSelect = 0x002F,
    kVDGetFieldPreferenceSelect = 0x0030,
    kVDPreflightDestinationSelect = 0x0032,
    kVDPreflightGlobalRectSelect = 0x0033,
    kVDSetPlayThruGlobalRectSelect = 0x0034,
    kVDSetBlackLevelValueSelect = 0x0037,
    kVDGetBlackLevelValueSelect = 0x0038,
    kVDSetWhiteLevelValueSelect = 0x0039,
    kVDGetWhiteLevelValueSelect = 0x003A,
    kVDGetVideoDefaultsSelect = 0x003B,
    kVDGetNumberOfInputsSelect = 0x003C,
    kVDGetInputFormatSelect = 0x003D,
    kVDSetInputSelect = 0x003E,
    kVDGetInputSelect = 0x003F,
    kVDSetInputStandardSelect = 0x0040,
    kVDSetupBuffersSelect = 0x0041,
    kVDGrabOneFrameAsyncSelect = 0x0042,
    kVDDoneSelect = 0x0043,
    kVDSetCompressionSelect = 0x0044,
    kVDCompressOneFrameAsyncSelect = 0x0045,
    kVDCompressDoneSelect = 0x0046,
    kVDReleaseCompressBufferSelect = 0x0047,
    kVDGetImageDescriptionSelect = 0x0048,
    kVDResetCompressSequenceSelect = 0x0049,
    kVDSetCompressionOnOffSelect = 0x004A,
    kVDGetCompressionTypesSelect = 0x004B,
    kVDSetTimeBaseSelect = 0x004C,
    kVDSetFrameRateSelect = 0x004D,
    kVDGetDataRateSelect = 0x004E,
    kVDGetPreferredTimeScaleSelect = 0x0051,
    kVDReleaseAsyncBuffersSelect = 0x0052,
    kVDSetDataRateSelect = 0x0054,
    kVDSetPreferredImageDimensionsSelect = 0x005A,
    kVDGetPreferredImageDimensionsSelect = 0x005B,
    kVDGetInputNameSelect = 0x005C,
    kVDSetDestinationPortSelect = 0x005D,
    kVDGetDeviceNameAndFlagsSelect = 0x005E,

    kDigiInDoesNTSC = (1L << 0),
    kDigiInDoesPAL = (1L << 1),
    kDigiInDoesComponent = (1L << 10),
    kDigiInDoesColor = (1L << 12),
    kDigiInSignalLock = (1L << 31),

    kDigiOutDoes16 = (1L << 4),
    kDigiOutDoes32 = (1L << 5),
    kDigiOutDoesShrink = (1L << 8),
    kDigiOutDoesStretch = (1L << 7),
    kDigiOutDoesAsyncGrabs = (1L << 25),
    kDigiOutDoesCompress = (1L << 27),

    kVdTypeBasic = 0,
    kNtscIn = 0,
    kRgbComponentIn = 2,
    kVdUseAnyField = 0,
    kVdUseOddField = 1,
    kVdUseEvenField = 2,

    kDigiUnimpErr = -2201,
    kQtParamErr = -2202,
    kBadCallOrderErr = -2209,
    kNoDeviceForChannel = -9400,
    kNoCodecErr = -8961,
    kBadComponentSelector = (long)0x80008002L,

    kVdFlagShowInputsAsDevices = (1UL << 0),
    kCodecInfoDoes32 = (1L << 3),
    kCodecInfoDoesCompress = (1L << 15)
};

typedef SInt32 ComponentResult;
typedef ComponentResult VideoDigitizerError;
typedef OSType CodecType;
typedef UInt32 CodecQ;
typedef Ptr TimeBase;
typedef void *MatrixRecordPtr;
typedef long MatrixRecord[3][3];
typedef RgnHandle *RgnHandlePtr;

#pragma pack(push, 2)
typedef struct ComponentDescription {
    OSType componentType;
    OSType componentSubType;
    OSType componentManufacturer;
    UInt32 componentFlags;
    UInt32 componentFlagsMask;
} ComponentDescription;

typedef struct ComponentParameters {
    UInt8 flags;
    UInt8 paramSize;
    SInt16 what;
    long params[1];
} ComponentParameters;

typedef struct DigitizerInfo {
    SInt16 vdigType;
    SInt32 inputCapabilityFlags;
    SInt32 outputCapabilityFlags;
    SInt32 inputCurrentFlags;
    SInt32 outputCurrentFlags;
    SInt16 slot;
    void *gdh;
    void *maskgdh;
    SInt16 minDestHeight;
    SInt16 minDestWidth;
    SInt16 maxDestHeight;
    SInt16 maxDestWidth;
    SInt16 blendLevels;
    SInt32 reserved;
} DigitizerInfo;

typedef struct VdigBufferRec {
    PixMapHandle dest;
    Point location;
    SInt32 reserved;
} VdigBufferRec;

typedef struct VdigBufferRecList {
    SInt16 count;
    MatrixRecordPtr matrix;
    RgnHandle mask;
    VdigBufferRec list[1];
} VdigBufferRecList;
typedef VdigBufferRecList *VdigBufferRecListPtr;
typedef VdigBufferRecListPtr *VdigBufferRecListHandle;

typedef struct VDCompressionList {
    Component codec;
    CodecType cType;
    Str63 typeName;
    Str63 name;
    SInt32 formatFlags;
    SInt32 compressFlags;
    SInt32 reserved;
} VDCompressionList;
typedef VDCompressionList *VDCompressionListPtr;
typedef VDCompressionListPtr *VDCompressionListHandle;

typedef struct ImageDescription {
    SInt32 idSize;
    CodecType cType;
    SInt32 resvd1;
    SInt16 resvd2;
    SInt16 dataRefIndex;
    SInt16 version;
    SInt16 revisionLevel;
    OSType vendor;
    CodecQ temporalQuality;
    CodecQ spatialQuality;
    SInt16 width;
    SInt16 height;
    Fixed hRes;
    Fixed vRes;
    SInt32 dataSize;
    SInt16 frameCount;
    Str31 name;
    SInt16 depth;
    SInt16 clutID;
} ImageDescription;
typedef ImageDescription *ImageDescriptionPtr;
typedef ImageDescriptionPtr *ImageDescriptionHandle;

typedef struct WideValue {
    SInt32 hi;
    UInt32 lo;
} WideValue;

typedef struct TimeRecord {
    WideValue value;
    SInt32 scale;
    TimeBase base;
} TimeRecord;

typedef struct WebcamGrabReq {
    UInt32 dst_addr;
    UInt32 dst_rowbytes;
    UInt16 width;
    UInt16 height;
    UInt32 pixel_format;
    UInt32 out_frame_seq;
    UInt32 out_timestamp_ms;
} WebcamGrabReq;
#pragma pack(pop)

_Static_assert(sizeof(ComponentDescription) == 20, "ComponentDescription ABI size");
_Static_assert(sizeof(DigitizerInfo) == 42, "DigitizerInfo ABI size");
_Static_assert(sizeof(VdigBufferRec) == 12, "VdigBufferRec ABI size");
_Static_assert(sizeof(VdigBufferRecList) == 22, "VdigBufferRecList ABI size");
_Static_assert(sizeof(VDCompressionList) == 148, "VDCompressionList ABI size");
_Static_assert(sizeof(ImageDescription) == 86, "ImageDescription ABI size");
_Static_assert(sizeof(TimeRecord) == 16, "TimeRecord ABI size");
_Static_assert(sizeof(WebcamGrabReq) == 24, "WebcamGrabReq ABI size");

extern pascal Component FindNextComponent(Component aComponent,
                                          ComponentDescription *looking);
extern pascal Component RegisterComponent(const ComponentDescription *cd,
                                        UniversalProcPtr componentEntryPoint,
                                        SInt16 global,
                                        Handle componentName,
                                        Handle componentInfo,
                                        Handle componentIcon);
extern pascal void SetComponentInstanceStorage(ComponentInstance aComponentInstance,
                                               Handle theStorage);
extern pascal ComponentResult CallComponentFunctionWithStorageProcInfo(Handle storage,
                                                                      ComponentParameters *params,
                                                                      ProcPtr func,
                                                                      ProcInfoType funcProcInfo);

typedef struct VdigGlobals {
    ComponentInstance self;
    UInt8 host_open;
    UInt8 playthru_on;
    UInt8 compression_on;
    UInt8 async_valid;
    SInt16 input_standard;
    SInt16 field_pref;
    SInt16 width;
    SInt16 height;
    Fixed fps;
    SInt32 data_rate;
    TimeBase time_base;
    PixMapHandle playthru_pix;
    Rect playthru_rect;
    Rect digitizer_rect;
    VdigBufferRecListHandle async_buffers;
    UInt32 comp_buf_bytes;
    Ptr comp_buf[2];
    UInt8 comp_ready[2];
    UInt8 comp_next_idx;
    UInt8 comp_ready_idx;
    UInt32 last_seq;
    UInt32 last_ts_ms;
    UInt16 brightness;
    UInt16 contrast;
    UInt16 hue;
    UInt16 saturation;
    UInt16 sharpness;
    UInt16 black_level;
    UInt16 white_level;
} VdigGlobals;
typedef VdigGlobals *VdigGlobalsPtr;
typedef VdigGlobalsPtr *VdigGlobalsHandle;

enum {
    kDoorProcInfo = kPascalStackBased |
                    (kFourByteCode << kCallingConventionWidth) |
                    STACK_ROUTINE_PARAMETER(1, kFourByteCode) |
                    STACK_ROUTINE_PARAMETER(2, kFourByteCode),
    kCompEntryProcInfo = kPascalStackBased |
                         (kFourByteCode << kCallingConventionWidth) |
                         STACK_ROUTINE_PARAMETER(1, kFourByteCode) |
                         STACK_ROUTINE_PARAMETER(2, kFourByteCode),
    kPiH_R = kPascalStackBased | (kFourByteCode << kCallingConventionWidth) |
             STACK_ROUTINE_PARAMETER(1, kFourByteCode),
    kPiH_W_R = kPiH_R | STACK_ROUTINE_PARAMETER(2, kTwoByteCode),
    kPiH_B_R = kPiH_R | STACK_ROUTINE_PARAMETER(2, kOneByteCode),
    kPiH_L_R = kPiH_R | STACK_ROUTINE_PARAMETER(2, kFourByteCode),
    kPiH_WL_R = kPiH_R | STACK_ROUTINE_PARAMETER(2, kTwoByteCode) |
                STACK_ROUTINE_PARAMETER(3, kFourByteCode),
    kPiH_LL_R = kPiH_R | STACK_ROUTINE_PARAMETER(2, kFourByteCode) |
                STACK_ROUTINE_PARAMETER(3, kFourByteCode),
    kPiH_LLL_R = kPiH_LL_R | STACK_ROUTINE_PARAMETER(4, kFourByteCode),
    kPiH_LLLL_R = kPiH_LLL_R | STACK_ROUTINE_PARAMETER(5, kFourByteCode),
    kPiH_LLLLL_R = kPiH_LLLL_R | STACK_ROUTINE_PARAMETER(6, kFourByteCode),
    kPiH_LLLLLLL_R = kPiH_LLLLL_R | STACK_ROUTINE_PARAMETER(7, kFourByteCode) |
                     STACK_ROUTINE_PARAMETER(8, kFourByteCode),
    kPiH_LWLLLL_R = kPiH_R | STACK_ROUTINE_PARAMETER(2, kFourByteCode) |
                    STACK_ROUTINE_PARAMETER(3, kTwoByteCode) |
                    STACK_ROUTINE_PARAMETER(4, kFourByteCode) |
                    STACK_ROUTINE_PARAMETER(5, kFourByteCode) |
                    STACK_ROUTINE_PARAMETER(6, kFourByteCode) |
                    STACK_ROUTINE_PARAMETER(7, kFourByteCode)
};

/*
 * 68k door stub: pascal UInt32 call_webcam_door(UInt32 op, UInt32 arg_a0)
 *   move.l #'NSCM', d0  (0x203C, 0x4E53, 0x434D)
 *   move.l 8(sp), d1    (0x222F, 0x0008)  // arg 1: op
 *   move.l 4(sp), a0    (0x206F, 0x0004)  // arg 2: arg_a0
 *   dc.w   0xFE7F       (0xFE7F)
 *   move.l d0, 12(sp)   (0x2F40, 0x000C)
 *   rtd    #8           (0x4E74, 0x0008)
 */
static const UInt16 kWebcamDoor68k[] = {
    0x203C, 0x4E53, 0x434D,
    0x222F, 0x0008,
    0x206F, 0x0004,
    0xFE7F,
    0x2F40, 0x000C,
    0x4E74, 0x0008
};

static UniversalProcPtr g_door_68k_upp = NULL;
static UniversalProcPtr g_component_upp = NULL;
static UniversalProcPtr g_orig_draw_menu_bar_upp = NULL;
static UniversalProcPtr g_draw_menu_bar_upp = NULL;
static UInt8 g_in_draw_patch = 0;
static UInt8 g_finder_registered = 0;

static void zero_bytes(void *ptr, UInt32 len)
{
    volatile UInt8 *p = (volatile UInt8 *)ptr;
    while (len-- > 0) {
        *p++ = 0;
    }
}

static void copy_pstr(const char *cstr, UInt8 *out, UInt32 max_len)
{
    UInt32 len = 0;
    while (cstr[len] != '\0' && len < max_len) {
        out[len + 1] = (UInt8)cstr[len];
        len++;
    }
    out[0] = (UInt8)len;
}

static UInt32 call_webcam_door(UInt32 op, UInt32 arg_a0)
{
    if (g_door_68k_upp == NULL) {
        return 0;
    }
    return (UInt32)CallUniversalProc(g_door_68k_upp, (ProcInfoType)kDoorProcInfo, op, arg_a0);
}

static VideoDigitizerError ensure_host_open(VdigGlobalsPtr st)
{
    UInt32 reply;
    if (st->host_open) {
        return noErr;
    }
    reply = call_webcam_door(kWebcamOpOpen, 0);
    if (reply != kWebcamReplyOk) {
        return kNoDeviceForChannel;
    }
    st->host_open = 1;
    return noErr;
}

static void close_host_if_open(VdigGlobalsPtr st)
{
    if (!st->host_open) {
        return;
    }
    (void)call_webcam_door(kWebcamOpClose, 0);
    st->host_open = 0;
}

static void touch_dst_pages(UInt32 dst_addr, UInt32 dst_rowbytes,
                            UInt16 width, UInt16 height, UInt32 fmt)
{
    UInt32 bpp = (fmt == kFmtRGB555) ? 2UL : 4UL;
    UInt32 row_bytes = (UInt32)width * bpp;
    UInt32 total_span;
    UInt32 off;
    volatile UInt8 *base;
    if (dst_addr == 0UL || height == 0U || row_bytes == 0UL) {
        return;
    }
    total_span = (UInt32)(height - 1U) * dst_rowbytes + row_bytes;
    base = (volatile UInt8 *)(uintptr_t)dst_addr;
    /* Touch every 4 KiB destination page so demand-zero VM allocations are
     * mapped in guest PTEs before the host HLE grab checks/writes them. */
    for (off = 0UL; off < total_span; off += 4096UL) {
        UInt8 v = base[off];
        base[off] = v;
    }
    {
        UInt8 v = base[total_span - 1UL];
        base[total_span - 1UL] = v;
    }
}

static VideoDigitizerError grab_into_buffer(VdigGlobalsPtr st,
                                            UInt32 dst_addr,
                                            UInt32 dst_rowbytes,
                                            UInt16 width,
                                            UInt16 height,
                                            UInt32 fmt)
{
    WebcamGrabReq req;
    VideoDigitizerError err;
    UInt32 reply;

    err = ensure_host_open(st);
    if (err != noErr) {
        return err;
    }
    touch_dst_pages(dst_addr, dst_rowbytes, width, height, fmt);
    req.dst_addr = dst_addr;
    req.dst_rowbytes = dst_rowbytes;
    req.width = width;
    req.height = height;
    req.pixel_format = fmt;
    req.out_frame_seq = 0;
    req.out_timestamp_ms = 0;
    reply = call_webcam_door(kWebcamOpGrab, (UInt32)(uintptr_t)&req);
    if (reply != kWebcamReplyOk) {
        return kNoDeviceForChannel;
    }
    st->last_seq = req.out_frame_seq;
    st->last_ts_ms = req.out_timestamp_ms;
    return noErr;
}

static VideoDigitizerError grab_into_pixmap(VdigGlobalsPtr st, PixMapHandle pm, const Rect *clip_rect)
{
    PixMapPtr pix;
    SInt16 depth;
    UInt16 rowbytes;
    UInt32 fmt;
    UInt16 src_w;
    UInt16 src_h;
    UInt32 dst_addr;
    SInt16 x_off = 0;
    SInt16 y_off = 0;

    if (pm == NULL || *pm == NULL) {
        return kQtParamErr;
    }
    pix = *pm;
    if (pix->baseAddr == NULL) {
        return kQtParamErr;
    }
    rowbytes = (UInt16)((UInt16)pix->rowBytes & 0x3FFFU);
    depth = pix->pixelSize;
    if (depth == 32) {
        fmt = kFmtARGB32;
    } else if (depth == 16) {
        fmt = kFmtRGB555;
    } else {
        return kQtParamErr;
    }
    SInt32 pw = (SInt32)pix->bounds.right - (SInt32)pix->bounds.left;
    SInt32 ph = (SInt32)pix->bounds.bottom - (SInt32)pix->bounds.top;
    if (pw < 16 || ph < 16) {
        return kQtParamErr;
    }
    src_w = (UInt16)pw;
    src_h = (UInt16)ph;
    if (clip_rect != NULL) {
        SInt32 cw = (SInt32)clip_rect->right - (SInt32)clip_rect->left;
        SInt32 ch = (SInt32)clip_rect->bottom - (SInt32)clip_rect->top;
        if (clip_rect->left < pix->bounds.left || clip_rect->top < pix->bounds.top ||
            clip_rect->right > pix->bounds.right || clip_rect->bottom > pix->bounds.bottom ||
            cw < 16 || ch < 16) {
            return kQtParamErr;
        }
        x_off = (SInt16)(clip_rect->left - pix->bounds.left);
        y_off = (SInt16)(clip_rect->top - pix->bounds.top);
        src_w = (UInt16)cw;
        src_h = (UInt16)ch;
    }
    if (src_w > kMaxWidth) {
        src_w = kMaxWidth;
    }
    if (src_h > kMaxHeight) {
        src_h = kMaxHeight;
    }
    if (src_w < 16 || src_h < 16) {
        return kQtParamErr;
    }
    dst_addr = (UInt32)(uintptr_t)pix->baseAddr +
               (UInt32)y_off * rowbytes +
               (UInt32)x_off * (UInt32)(depth / 8);
    return grab_into_buffer(st, dst_addr, rowbytes, src_w, src_h, fmt);
}

static void free_compress_buffers(VdigGlobalsPtr st)
{
    int i;
    for (i = 0; i < 2; i++) {
        if (st->comp_buf[i] != NULL) {
            DisposePtr(st->comp_buf[i]);
            st->comp_buf[i] = NULL;
        }
        st->comp_ready[i] = 0;
    }
    st->comp_buf_bytes = 0;
}

static VideoDigitizerError ensure_compress_buffers(VdigGlobalsPtr st)
{
    UInt32 need_bytes = (UInt32)st->width * (UInt32)st->height * 4UL;
    int i;
    if (st->comp_buf_bytes == need_bytes && st->comp_buf[0] != NULL && st->comp_buf[1] != NULL) {
        return noErr;
    }
    free_compress_buffers(st);
    for (i = 0; i < 2; i++) {
        st->comp_buf[i] = NewPtrClear((Size)need_bytes);
        if (st->comp_buf[i] == NULL) {
            free_compress_buffers(st);
            st->compression_on = 0;
            return -108;
        }
    }
    st->comp_buf_bytes = need_bytes;
    return noErr;
}

static pascal ComponentResult vdig_open(Handle storage, ComponentInstance self)
{
    VdigGlobalsHandle h;
    VdigGlobalsPtr st;
    (void)storage;

    if (call_webcam_door(kWebcamOpQuery, 0) != kWebcamReplyOk) {
        return kNoDeviceForChannel;
    }
    h = (VdigGlobalsHandle)NewHandleClear((Size)sizeof(VdigGlobals));
    if (h == NULL || *h == NULL) {
        return -108; /* memFullErr */
    }
    MoveHHi((Handle)h);
    HLock((Handle)h);
    st = *h;
    st->self = self;
    st->input_standard = kNtscIn;
    st->field_pref = kVdUseAnyField;
    st->width = kDefaultWidth;
    st->height = kDefaultHeight;
    st->fps = (15L << 16);
    st->data_rate = (SInt32)kDefaultWidth * kDefaultHeight * 4L * 15L;
    st->digitizer_rect.top = 0;
    st->digitizer_rect.left = 0;
    st->digitizer_rect.bottom = kDefaultHeight;
    st->digitizer_rect.right = kDefaultWidth;
    st->brightness = 32767;
    st->contrast = 32767;
    st->hue = 32767;
    st->saturation = 32767;
    st->sharpness = 32767;
    st->black_level = 32767;
    st->white_level = 32767;
    SetComponentInstanceStorage(self, (Handle)h);
    return noErr;
}

static pascal ComponentResult vdig_close(Handle storage, ComponentInstance self)
{
    (void)self;
    if (storage != NULL && *storage != NULL) {
        VdigGlobalsPtr st = *(VdigGlobalsHandle)storage;
        free_compress_buffers(st);
        close_host_if_open(st);
        HUnlock(storage);
        DisposeHandle(storage);
        SetComponentInstanceStorage(self, NULL);
    }
    return noErr;
}

static pascal ComponentResult vdig_version(Handle storage)
{
    (void)storage;
    return kVdigVersion;
}

static pascal ComponentResult vdig_cando(Handle storage, SInt16 ftnNumber);

static pascal VideoDigitizerError vd_get_max_src_rect(Handle storage, SInt16 std, Rect *r)
{
    (void)storage;
    (void)std;
    if (r == NULL) return kQtParamErr;
    r->top = 0; r->left = 0; r->bottom = kDefaultHeight; r->right = kDefaultWidth;
    return noErr;
}

static pascal VideoDigitizerError vd_get_active_src_rect(Handle storage, SInt16 std, Rect *r)
{
    return vd_get_max_src_rect(storage, std, r);
}

static pascal VideoDigitizerError vd_set_digitizer_rect(Handle storage, Rect *r)
{
    VdigGlobalsPtr st;
    SInt16 w, h;
    if (storage == NULL || *storage == NULL || r == NULL) return kQtParamErr;
    w = (SInt16)(r->right - r->left);
    h = (SInt16)(r->bottom - r->top);
    if (w < kMinWidth || h < kMinHeight || w > kMaxWidth || h > kMaxHeight) return kQtParamErr;
    st = *(VdigGlobalsHandle)storage;
    st->digitizer_rect = *r;
    st->width = w;
    st->height = h;
    if (st->compression_on) {
        return ensure_compress_buffers(st);
    }
    return noErr;
}

static pascal VideoDigitizerError vd_get_digitizer_rect(Handle storage, Rect *r)
{
    VdigGlobalsPtr st;
    if (storage == NULL || *storage == NULL || r == NULL) return kQtParamErr;
    st = *(VdigGlobalsHandle)storage;
    *r = st->digitizer_rect;
    return noErr;
}

static pascal VideoDigitizerError vd_get_vblank_rect(Handle storage, SInt16 std, Rect *r)
{
    (void)storage;
    (void)std;
    if (r == NULL) return kQtParamErr;
    r->top = 0; r->left = 0; r->bottom = 0; r->right = kDefaultWidth;
    return noErr;
}

static pascal VideoDigitizerError vd_get_digitizer_info(Handle storage, DigitizerInfo *info)
{
    VdigGlobalsPtr st;
    (void)storage;
    if (storage == NULL || *storage == NULL || info == NULL) return kQtParamErr;
    st = *(VdigGlobalsHandle)storage;
    zero_bytes(info, (UInt32)sizeof(*info));
    info->vdigType = kVdTypeBasic;
    info->inputCapabilityFlags = kDigiInDoesColor | kDigiInDoesComponent |
                                 kDigiInDoesNTSC | kDigiInDoesPAL;
    info->outputCapabilityFlags = kDigiOutDoes16 | kDigiOutDoes32 |
                                  kDigiOutDoesShrink | kDigiOutDoesStretch |
                                  kDigiOutDoesAsyncGrabs | kDigiOutDoesCompress;
    info->inputCurrentFlags = info->inputCapabilityFlags | (st->host_open ? kDigiInSignalLock : 0L);
    info->outputCurrentFlags = info->outputCapabilityFlags;
    info->minDestHeight = kMinHeight;
    info->minDestWidth = kMinWidth;
    info->maxDestHeight = kMaxHeight;
    info->maxDestWidth = kMaxWidth;
    return noErr;
}

static pascal VideoDigitizerError vd_get_current_flags(Handle storage, SInt32 *in_flags, SInt32 *out_flags)
{
    DigitizerInfo info;
    VideoDigitizerError err = vd_get_digitizer_info(storage, &info);
    if (err != noErr) return err;
    if (in_flags != NULL) *in_flags = info.inputCurrentFlags;
    if (out_flags != NULL) *out_flags = info.outputCurrentFlags;
    return noErr;
}

static pascal VideoDigitizerError vd_get_playthru_dest(Handle storage,
                                                       PixMapHandle *dest,
                                                       Rect *dest_rect,
                                                       MatrixRecordPtr m,
                                                       RgnHandlePtr mask)
{
    VdigGlobalsPtr st;
    if (storage == NULL || *storage == NULL) return kQtParamErr;
    st = *(VdigGlobalsHandle)storage;
    if (dest != NULL) *dest = st->playthru_pix;
    if (dest_rect != NULL) *dest_rect = st->playthru_rect;
    (void)m;
    if (mask != NULL) *mask = NULL;
    return noErr;
}

static pascal VideoDigitizerError vd_set_playthru_dest(Handle storage,
                                                       PixMapHandle dest,
                                                       Rect *dest_rect,
                                                       MatrixRecordPtr m,
                                                       RgnHandle mask)
{
    VdigGlobalsPtr st;
    (void)m;
    (void)mask;
    if (storage == NULL || *storage == NULL || dest == NULL || *dest == NULL) return kQtParamErr;
    st = *(VdigGlobalsHandle)storage;
    st->playthru_pix = dest;
    if (dest_rect != NULL) {
        st->playthru_rect = *dest_rect;
    } else {
        st->playthru_rect = (*dest)->bounds;
    }
    return noErr;
}

static pascal VideoDigitizerError vd_preflight_dest(Handle storage,
                                                    Rect *digi_rect,
                                                    PixMap **dest,
                                                    Rect *dest_rect,
                                                    MatrixRecordPtr m)
{
    (void)storage;
    (void)m;
    if (dest == NULL || *dest == NULL) return kQtParamErr;
    if (digi_rect != NULL) {
        digi_rect->top = 0; digi_rect->left = 0;
        digi_rect->bottom = kDefaultHeight; digi_rect->right = kDefaultWidth;
    }
    if (dest_rect != NULL && (dest_rect->right - dest_rect->left) <= 0) {
        *dest_rect = (*dest)->bounds;
    }
    return noErr;
}

static pascal VideoDigitizerError vd_preflight_global_rect(Handle storage, GrafPtr w, Rect *r)
{
    (void)storage;
    (void)w;
    if (r == NULL) return kQtParamErr;
    return noErr;
}

static pascal VideoDigitizerError vd_set_playthru_global_rect(Handle storage, GrafPtr w, Rect *r)
{
    VdigGlobalsPtr st;
    (void)w;
    if (storage == NULL || *storage == NULL || r == NULL) return kQtParamErr;
    st = *(VdigGlobalsHandle)storage;
    st->playthru_rect = *r;
    return noErr;
}

static pascal VideoDigitizerError vd_set_playthru_onoff(Handle storage, SInt16 state)
{
    VdigGlobalsPtr st;
    if (storage == NULL || *storage == NULL) return kQtParamErr;
    st = *(VdigGlobalsHandle)storage;
    st->playthru_on = (state != 0) ? 1 : 0;
    if (st->playthru_on) {
        return ensure_host_open(st);
    }
    if (!st->compression_on) {
        close_host_if_open(st);
    }
    return noErr;
}

static pascal VideoDigitizerError vd_set_dest_port(Handle storage, CGrafPtr port)
{
    VdigGlobalsPtr st;
    if (storage == NULL || *storage == NULL) return kQtParamErr;
    st = *(VdigGlobalsHandle)storage;
    if (port != NULL) {
        st->playthru_pix = port->portPixMap;
        st->playthru_rect = port->portRect;
    }
    return noErr;
}

static pascal VideoDigitizerError vd_grab_one_frame(Handle storage)
{
    VdigGlobalsPtr st;
    if (storage == NULL || *storage == NULL) return kQtParamErr;
    st = *(VdigGlobalsHandle)storage;
    if (st->playthru_pix == NULL) return kBadCallOrderErr;
    return grab_into_pixmap(st, st->playthru_pix, &st->playthru_rect);
}

static pascal VideoDigitizerError vd_setup_buffers(Handle storage, VdigBufferRecListHandle list)
{
    VdigGlobalsPtr st;
    if (storage == NULL || *storage == NULL) return kQtParamErr;
    st = *(VdigGlobalsHandle)storage;
    st->async_buffers = list;
    st->async_valid = 1;
    if (list != NULL) {
        return ensure_host_open(st);
    }
    return noErr;
}

static pascal VideoDigitizerError vd_grab_one_frame_async(Handle storage, SInt16 buffer)
{
    VdigGlobalsPtr st;
    VdigBufferRecListPtr bl;
    VdigBufferRec *rec;
    Rect clip_rect;
    if (storage == NULL || *storage == NULL) return kQtParamErr;
    st = *(VdigGlobalsHandle)storage;
    if (!st->async_valid || st->async_buffers == NULL || *st->async_buffers == NULL) {
        return kBadCallOrderErr;
    }
    bl = *st->async_buffers;
    if (buffer < 0 || buffer >= bl->count) return kQtParamErr;
    rec = &bl->list[buffer];
    if (rec->dest == NULL || *(rec->dest) == NULL) return kQtParamErr;
    clip_rect.top = rec->location.v;
    clip_rect.left = rec->location.h;
    clip_rect.bottom = (SInt16)(clip_rect.top + st->height);
    clip_rect.right = (SInt16)(clip_rect.left + st->width);
    return grab_into_pixmap(st, rec->dest, &clip_rect);
}

static pascal VideoDigitizerError vd_done(Handle storage, SInt16 buffer)
{
    VdigGlobalsPtr st;
    if (storage == NULL || *storage == NULL) return kQtParamErr;
    st = *(VdigGlobalsHandle)storage;
    if (!st->async_valid || st->async_buffers == NULL || *st->async_buffers == NULL) return 0;
    if (buffer < 0 || buffer >= (*st->async_buffers)->count) return 0;
    return 1;
}

static pascal VideoDigitizerError vd_release_async_buffers(Handle storage)
{
    VdigGlobalsPtr st;
    if (storage == NULL || *storage == NULL) return kQtParamErr;
    st = *(VdigGlobalsHandle)storage;
    st->async_buffers = NULL;
    st->async_valid = 0;
    if (!st->playthru_on && !st->compression_on) {
        close_host_if_open(st);
    }
    return noErr;
}

static pascal VideoDigitizerError vd_get_num_inputs(Handle storage, SInt16 *inputs)
{
    (void)storage;
    if (inputs == NULL) return kQtParamErr;
    *inputs = 0; /* 0-based count: 1 input (index 0) */
    return noErr;
}

static pascal VideoDigitizerError vd_get_input_format(Handle storage, SInt16 input, SInt16 *fmt)
{
    (void)storage;
    if (fmt == NULL || input != 0) return kQtParamErr;
    *fmt = kRgbComponentIn;
    return noErr;
}

static pascal VideoDigitizerError vd_set_input(Handle storage, SInt16 input)
{
    (void)storage;
    return (input == 0) ? noErr : kQtParamErr;
}

static pascal VideoDigitizerError vd_get_input(Handle storage, SInt16 *input)
{
    (void)storage;
    if (input == NULL) return kQtParamErr;
    *input = 0;
    return noErr;
}

static pascal VideoDigitizerError vd_set_input_standard(Handle storage, SInt16 std)
{
    if (storage == NULL || *storage == NULL) return kQtParamErr;
    (*(VdigGlobalsHandle)storage)->input_standard = std;
    return noErr;
}

static pascal VideoDigitizerError vd_get_input_name(Handle storage, SInt32 input, Str255 name)
{
    (void)storage;
    if (name == NULL || input != 0) return kQtParamErr;
    copy_pstr("SheepStation Camera", name, 255);
    return noErr;
}

static pascal VideoDigitizerError vd_get_device_name_and_flags(Handle storage, Str255 name, UInt32 *flags)
{
    (void)storage;
    if (name != NULL) copy_pstr("SheepStation Camera", name, 255);
    if (flags != NULL) *flags = kVdFlagShowInputsAsDevices;
    return noErr;
}

static pascal VideoDigitizerError vd_set_field_pref(Handle storage, SInt16 flag)
{
    if (storage == NULL || *storage == NULL) return kQtParamErr;
    if (flag != kVdUseAnyField && flag != kVdUseOddField && flag != kVdUseEvenField) return kQtParamErr;
    (*(VdigGlobalsHandle)storage)->field_pref = flag;
    return noErr;
}

static pascal VideoDigitizerError vd_get_field_pref(Handle storage, SInt16 *flag)
{
    if (storage == NULL || *storage == NULL || flag == NULL) return kQtParamErr;
    *flag = (*(VdigGlobalsHandle)storage)->field_pref;
    return noErr;
}

static pascal VideoDigitizerError vd_get_video_defaults(Handle storage,
                                                      UInt16 *black, UInt16 *white,
                                                      UInt16 *bright, UInt16 *hue,
                                                      UInt16 *sat, UInt16 *contrast,
                                                      UInt16 *sharp)
{
    (void)storage;
    if (black) *black = 32767;
    if (white) *white = 32767;
    if (bright) *bright = 32767;
    if (hue) *hue = 32767;
    if (sat) *sat = 32767;
    if (contrast) *contrast = 32767;
    if (sharp) *sharp = 32767;
    return noErr;
}

static pascal VideoDigitizerError vd_set_u16_field(Handle storage, SInt16 what, UInt16 *val)
{
    VdigGlobalsPtr st;
    UInt16 *dst;
    if (storage == NULL || *storage == NULL || val == NULL) return kQtParamErr;
    st = *(VdigGlobalsHandle)storage;
    switch (what) {
        case kVDSetBrightnessSelect: dst = &st->brightness; break;
        case kVDSetContrastSelect:   dst = &st->contrast; break;
        case kVDSetHueSelect:        dst = &st->hue; break;
        case kVDSetSaturationSelect: dst = &st->saturation; break;
        case kVDSetSharpnessSelect:  dst = &st->sharpness; break;
        case kVDSetBlackLevelValueSelect: dst = &st->black_level; break;
        default: dst = &st->white_level; break;
    }
    *dst = *val;
    return noErr;
}

static pascal VideoDigitizerError vd_set_brightness(Handle s, UInt16 *v) { return vd_set_u16_field(s, kVDSetBrightnessSelect, v); }
static pascal VideoDigitizerError vd_set_contrast(Handle s, UInt16 *v)   { return vd_set_u16_field(s, kVDSetContrastSelect, v); }
static pascal VideoDigitizerError vd_set_hue(Handle s, UInt16 *v)        { return vd_set_u16_field(s, kVDSetHueSelect, v); }
static pascal VideoDigitizerError vd_set_saturation(Handle s, UInt16 *v) { return vd_set_u16_field(s, kVDSetSaturationSelect, v); }
static pascal VideoDigitizerError vd_set_sharpness(Handle s, UInt16 *v)  { return vd_set_u16_field(s, kVDSetSharpnessSelect, v); }
static pascal VideoDigitizerError vd_set_black(Handle s, UInt16 *v)      { return vd_set_u16_field(s, kVDSetBlackLevelValueSelect, v); }
static pascal VideoDigitizerError vd_set_white(Handle s, UInt16 *v)      { return vd_set_u16_field(s, kVDSetWhiteLevelValueSelect, v); }

static pascal VideoDigitizerError vd_get_brightness(Handle s, UInt16 *v) { if (!s || !*s || !v) return kQtParamErr; *v = (*(VdigGlobalsHandle)s)->brightness; return noErr; }
static pascal VideoDigitizerError vd_get_contrast(Handle s, UInt16 *v)   { if (!s || !*s || !v) return kQtParamErr; *v = (*(VdigGlobalsHandle)s)->contrast; return noErr; }
static pascal VideoDigitizerError vd_get_hue(Handle s, UInt16 *v)        { if (!s || !*s || !v) return kQtParamErr; *v = (*(VdigGlobalsHandle)s)->hue; return noErr; }
static pascal VideoDigitizerError vd_get_saturation(Handle s, UInt16 *v) { if (!s || !*s || !v) return kQtParamErr; *v = (*(VdigGlobalsHandle)s)->saturation; return noErr; }
static pascal VideoDigitizerError vd_get_sharpness(Handle s, UInt16 *v)  { if (!s || !*s || !v) return kQtParamErr; *v = (*(VdigGlobalsHandle)s)->sharpness; return noErr; }
static pascal VideoDigitizerError vd_get_black(Handle s, UInt16 *v)      { if (!s || !*s || !v) return kQtParamErr; *v = (*(VdigGlobalsHandle)s)->black_level; return noErr; }
static pascal VideoDigitizerError vd_get_white(Handle s, UInt16 *v)      { if (!s || !*s || !v) return kQtParamErr; *v = (*(VdigGlobalsHandle)s)->white_level; return noErr; }

static pascal VideoDigitizerError vd_set_cspace(Handle storage, SInt16 m) { (void)storage; (void)m; return noErr; }
static pascal VideoDigitizerError vd_get_cspace(Handle storage, SInt16 *m) { (void)storage; if (!m) return kQtParamErr; *m = 0; return noErr; }
static pascal VideoDigitizerError vd_set_clip_state(Handle storage, SInt16 s) { (void)storage; (void)s; return noErr; }
static pascal VideoDigitizerError vd_get_clip_state(Handle storage, SInt16 *s) { (void)storage; if (!s) return kQtParamErr; *s = 0; return noErr; }

static pascal VideoDigitizerError vd_get_compression_types(Handle storage, VDCompressionListHandle h)
{
    VDCompressionListPtr entry;
    (void)storage;
    if (h == NULL) return kQtParamErr;
    SetHandleSize((Handle)h, (Size)sizeof(VDCompressionList));
    if (GetHandleSize((Handle)h) < (Size)sizeof(VDCompressionList)) return -108;
    entry = *h;
    zero_bytes(entry, (UInt32)sizeof(*entry));
    entry->codec = NULL;
    entry->cType = kFmtRawCodec;
    copy_pstr("Uncompressed ARGB", entry->typeName, 63);
    copy_pstr("SheepStation Raw Video", entry->name, 63);
    entry->formatFlags = kCodecInfoDoes32;
    entry->compressFlags = kCodecInfoDoesCompress;
    return noErr;
}

static pascal VideoDigitizerError vd_set_compression(Handle storage,
                                                     CodecType ctype,
                                                     SInt16 depth,
                                                     Rect *bounds,
                                                     CodecQ spatial_q,
                                                     CodecQ temporal_q,
                                                     SInt32 kf_rate)
{
    VdigGlobalsPtr st;
    SInt16 w = kDefaultWidth;
    SInt16 h = kDefaultHeight;
    (void)depth;
    (void)spatial_q;
    (void)temporal_q;
    (void)kf_rate;
    if (storage == NULL || *storage == NULL) return kQtParamErr;
    if (ctype != 0 && ctype != kFmtRawCodec) return kNoCodecErr;
    if (bounds != NULL) {
        w = (SInt16)(bounds->right - bounds->left);
        h = (SInt16)(bounds->bottom - bounds->top);
        if (w < kMinWidth || h < kMinHeight || w > kMaxWidth || h > kMaxHeight) {
            return kQtParamErr;
        }
    }
    st = *(VdigGlobalsHandle)storage;
    st->width = w;
    st->height = h;
    if (st->compression_on) {
        return ensure_compress_buffers(st);
    }
    return noErr;
}

static pascal VideoDigitizerError vd_set_compression_onoff(Handle storage, Boolean state)
{
    VdigGlobalsPtr st;
    VideoDigitizerError err;
    if (storage == NULL || *storage == NULL) return kQtParamErr;
    st = *(VdigGlobalsHandle)storage;
    st->compression_on = state ? 1 : 0;
    if (!st->compression_on) {
        free_compress_buffers(st);
        if (!st->playthru_on && !st->async_valid) {
            close_host_if_open(st);
        }
        return noErr;
    }
    err = ensure_compress_buffers(st);
    if (err != noErr) {
        return err;
    }
    return ensure_host_open(st);
}

static pascal VideoDigitizerError vd_compress_one_frame_async(Handle storage)
{
    VdigGlobalsPtr st;
    int idx;
    VideoDigitizerError err;
    if (storage == NULL || *storage == NULL) return kQtParamErr;
    st = *(VdigGlobalsHandle)storage;
    if (!st->compression_on || st->comp_buf[0] == NULL) return kBadCallOrderErr;
    idx = st->comp_next_idx & 1;
    err = grab_into_buffer(st,
                           (UInt32)(uintptr_t)st->comp_buf[idx],
                           (UInt32)st->width * 4UL,
                           (UInt16)st->width,
                           (UInt16)st->height,
                           kFmtARGB32);
    if (err != noErr) {
        return err;
    }
    st->comp_ready[idx] = 1;
    st->comp_ready_idx = (UInt8)idx;
    st->comp_next_idx = (UInt8)(idx ^ 1);
    return noErr;
}

static pascal VideoDigitizerError vd_compress_done(Handle storage,
                                                   UInt8 *queued_frame_count,
                                                   Ptr *the_data,
                                                   SInt32 *data_size,
                                                   UInt8 *similarity,
                                                   TimeRecord *t)
{
    VdigGlobalsPtr st;
    int idx;
    if (storage == NULL || *storage == NULL || queued_frame_count == NULL) return kQtParamErr;
    st = *(VdigGlobalsHandle)storage;
    if (!st->compression_on) return kBadCallOrderErr;
    idx = st->comp_ready_idx & 1;
    if (!st->comp_ready[idx]) {
        *queued_frame_count = 0;
        return noErr;
    }
    *queued_frame_count = 1;
    if (the_data != NULL) *the_data = st->comp_buf[idx];
    if (data_size != NULL) {
        UInt32 frame_bytes = (UInt32)st->width * (UInt32)st->height * 4UL;
        if (frame_bytes > st->comp_buf_bytes) frame_bytes = st->comp_buf_bytes;
        *data_size = (SInt32)frame_bytes;
    }
    if (similarity != NULL) *similarity = 0; /* Keyframe */
    if (t != NULL) {
        UInt32 sec = st->last_ts_ms / 1000UL;
        UInt32 rem_ticks = ((st->last_ts_ms % 1000UL) * 600UL) / 1000UL;
        uint64_t ticks = (uint64_t)sec * 600ULL + (uint64_t)rem_ticks;
        t->value.hi = (SInt32)(ticks >> 32);
        t->value.lo = (UInt32)(ticks & 0xFFFFFFFFULL);
        t->scale = 600;
        t->base = st->time_base;
    }
    return noErr;
}

static pascal VideoDigitizerError vd_release_compress_buffer(Handle storage, Ptr buf)
{
    VdigGlobalsPtr st;
    int i;
    if (storage == NULL || *storage == NULL || buf == NULL) return kQtParamErr;
    st = *(VdigGlobalsHandle)storage;
    for (i = 0; i < 2; i++) {
        if (st->comp_buf[i] == buf) {
            st->comp_ready[i] = 0;
            return noErr;
        }
    }
    return noErr;
}

static pascal VideoDigitizerError vd_get_image_description(Handle storage, ImageDescriptionHandle desc)
{
    VdigGlobalsPtr st;
    ImageDescriptionPtr p;
    if (storage == NULL || *storage == NULL || desc == NULL) return kQtParamErr;
    st = *(VdigGlobalsHandle)storage;
    SetHandleSize((Handle)desc, (Size)sizeof(ImageDescription));
    if (GetHandleSize((Handle)desc) < (Size)sizeof(ImageDescription)) return -108;
    p = *desc;
    zero_bytes(p, (UInt32)sizeof(*p));
    p->idSize = (SInt32)sizeof(ImageDescription);
    p->cType = kFmtRawCodec;
    p->version = 1;
    p->revisionLevel = 1;
    p->vendor = kVdigMfr;
    p->width = st->width;
    p->height = st->height;
    p->hRes = (72L << 16);
    p->vRes = (72L << 16);
    p->dataSize = (SInt32)st->width * (SInt32)st->height * 4L;
    p->frameCount = 1;
    copy_pstr("None", p->name, 31);
    p->depth = 32;
    p->clutID = -1;
    return noErr;
}

static pascal VideoDigitizerError vd_reset_compress_seq(Handle storage)
{
    VdigGlobalsPtr st;
    if (storage == NULL || *storage == NULL) return kQtParamErr;
    st = *(VdigGlobalsHandle)storage;
    st->comp_ready[0] = 0;
    st->comp_ready[1] = 0;
    return noErr;
}

static pascal VideoDigitizerError vd_set_time_base(Handle storage, TimeBase t)
{
    if (storage == NULL || *storage == NULL) return kQtParamErr;
    (*(VdigGlobalsHandle)storage)->time_base = t;
    return noErr;
}

static pascal VideoDigitizerError vd_set_frame_rate(Handle storage, Fixed fps)
{
    if (storage == NULL || *storage == NULL) return kQtParamErr;
    (*(VdigGlobalsHandle)storage)->fps = fps;
    return noErr;
}

static pascal VideoDigitizerError vd_get_data_rate(Handle storage, SInt32 *mspf, Fixed *fps, SInt32 *bps)
{
    VdigGlobalsPtr st;
    if (storage == NULL || *storage == NULL) return kQtParamErr;
    st = *(VdigGlobalsHandle)storage;
    if (mspf != NULL) *mspf = 66;
    if (fps != NULL) *fps = st->fps;
    if (bps != NULL) *bps = st->data_rate;
    return noErr;
}

static pascal VideoDigitizerError vd_set_data_rate(Handle storage, SInt32 bps)
{
    if (storage == NULL || *storage == NULL) return kQtParamErr;
    (*(VdigGlobalsHandle)storage)->data_rate = bps;
    return noErr;
}

static pascal VideoDigitizerError vd_get_pref_timescale(Handle storage, SInt32 *ts)
{
    (void)storage;
    if (ts == NULL) return kQtParamErr;
    *ts = 600;
    return noErr;
}

static pascal VideoDigitizerError vd_set_pref_dims(Handle storage, SInt32 w, SInt32 h)
{
    VdigGlobalsPtr st;
    if (storage == NULL || *storage == NULL) return kQtParamErr;
    if (w < kMinWidth || h < kMinHeight || w > kMaxWidth || h > kMaxHeight) return kQtParamErr;
    st = *(VdigGlobalsHandle)storage;
    st->width = (SInt16)w;
    st->height = (SInt16)h;
    if (st->compression_on) {
        return ensure_compress_buffers(st);
    }
    return noErr;
}

static pascal VideoDigitizerError vd_get_pref_dims(Handle storage, SInt32 *w, SInt32 *h)
{
    VdigGlobalsPtr st;
    if (storage == NULL || *storage == NULL) return kQtParamErr;
    st = *(VdigGlobalsHandle)storage;
    if (w != NULL) *w = st->width;
    if (h != NULL) *h = st->height;
    return noErr;
}

static int lookup_selector(SInt16 what, ProcPtr *fn_out, ProcInfoType *pi_out)
{
    switch (what) {
        case kCompOpenSelect:    *fn_out = (ProcPtr)vdig_open; *pi_out = kPiH_L_R; return 1;
        case kCompCloseSelect:   *fn_out = (ProcPtr)vdig_close; *pi_out = kPiH_L_R; return 1;
        case kCompCanDoSelect:   *fn_out = (ProcPtr)vdig_cando; *pi_out = kPiH_W_R; return 1;
        case kCompVersionSelect: *fn_out = (ProcPtr)vdig_version; *pi_out = kPiH_R; return 1;
        case kVDGetMaxSrcRectSelect: *fn_out = (ProcPtr)vd_get_max_src_rect; *pi_out = kPiH_WL_R; return 1;
        case kVDGetActiveSrcRectSelect: *fn_out = (ProcPtr)vd_get_active_src_rect; *pi_out = kPiH_WL_R; return 1;
        case kVDSetDigitizerRectSelect: *fn_out = (ProcPtr)vd_set_digitizer_rect; *pi_out = kPiH_L_R; return 1;
        case kVDGetDigitizerRectSelect: *fn_out = (ProcPtr)vd_get_digitizer_rect; *pi_out = kPiH_L_R; return 1;
        case kVDGetVBlankRectSelect: *fn_out = (ProcPtr)vd_get_vblank_rect; *pi_out = kPiH_WL_R; return 1;
        case kVDGetPlayThruDestinationSelect: *fn_out = (ProcPtr)vd_get_playthru_dest; *pi_out = kPiH_LLLL_R; return 1;
        case kVDSetBrightnessSelect: *fn_out = (ProcPtr)vd_set_brightness; *pi_out = kPiH_L_R; return 1;
        case kVDGetBrightnessSelect: *fn_out = (ProcPtr)vd_get_brightness; *pi_out = kPiH_L_R; return 1;
        case kVDSetContrastSelect: *fn_out = (ProcPtr)vd_set_contrast; *pi_out = kPiH_L_R; return 1;
        case kVDSetHueSelect: *fn_out = (ProcPtr)vd_set_hue; *pi_out = kPiH_L_R; return 1;
        case kVDSetSharpnessSelect: *fn_out = (ProcPtr)vd_set_sharpness; *pi_out = kPiH_L_R; return 1;
        case kVDSetSaturationSelect: *fn_out = (ProcPtr)vd_set_saturation; *pi_out = kPiH_L_R; return 1;
        case kVDGetContrastSelect: *fn_out = (ProcPtr)vd_get_contrast; *pi_out = kPiH_L_R; return 1;
        case kVDGetHueSelect: *fn_out = (ProcPtr)vd_get_hue; *pi_out = kPiH_L_R; return 1;
        case kVDGetSharpnessSelect: *fn_out = (ProcPtr)vd_get_sharpness; *pi_out = kPiH_L_R; return 1;
        case kVDGetSaturationSelect: *fn_out = (ProcPtr)vd_get_saturation; *pi_out = kPiH_L_R; return 1;
        case kVDGrabOneFrameSelect: *fn_out = (ProcPtr)vd_grab_one_frame; *pi_out = kPiH_R; return 1;
        case kVDGetDigitizerInfoSelect: *fn_out = (ProcPtr)vd_get_digitizer_info; *pi_out = kPiH_L_R; return 1;
        case kVDGetCurrentFlagsSelect: *fn_out = (ProcPtr)vd_get_current_flags; *pi_out = kPiH_LL_R; return 1;
        case kVDSetInputColorSpaceModeSelect: *fn_out = (ProcPtr)vd_set_cspace; *pi_out = kPiH_W_R; return 1;
        case kVDGetInputColorSpaceModeSelect: *fn_out = (ProcPtr)vd_get_cspace; *pi_out = kPiH_L_R; return 1;
        case kVDSetClipStateSelect: *fn_out = (ProcPtr)vd_set_clip_state; *pi_out = kPiH_W_R; return 1;
        case kVDGetClipStateSelect: *fn_out = (ProcPtr)vd_get_clip_state; *pi_out = kPiH_L_R; return 1;
        case kVDSetPlayThruDestinationSelect: *fn_out = (ProcPtr)vd_set_playthru_dest; *pi_out = kPiH_LLLL_R; return 1;
        case kVDSetPlayThruOnOffSelect: *fn_out = (ProcPtr)vd_set_playthru_onoff; *pi_out = kPiH_W_R; return 1;
        case kVDSetFieldPreferenceSelect: *fn_out = (ProcPtr)vd_set_field_pref; *pi_out = kPiH_W_R; return 1;
        case kVDGetFieldPreferenceSelect: *fn_out = (ProcPtr)vd_get_field_pref; *pi_out = kPiH_L_R; return 1;
        case kVDPreflightDestinationSelect: *fn_out = (ProcPtr)vd_preflight_dest; *pi_out = kPiH_LLLL_R; return 1;
        case kVDPreflightGlobalRectSelect: *fn_out = (ProcPtr)vd_preflight_global_rect; *pi_out = kPiH_LL_R; return 1;
        case kVDSetPlayThruGlobalRectSelect: *fn_out = (ProcPtr)vd_set_playthru_global_rect; *pi_out = kPiH_LL_R; return 1;
        case kVDSetBlackLevelValueSelect: *fn_out = (ProcPtr)vd_set_black; *pi_out = kPiH_L_R; return 1;
        case kVDGetBlackLevelValueSelect: *fn_out = (ProcPtr)vd_get_black; *pi_out = kPiH_L_R; return 1;
        case kVDSetWhiteLevelValueSelect: *fn_out = (ProcPtr)vd_set_white; *pi_out = kPiH_L_R; return 1;
        case kVDGetWhiteLevelValueSelect: *fn_out = (ProcPtr)vd_get_white; *pi_out = kPiH_L_R; return 1;
        case kVDGetVideoDefaultsSelect: *fn_out = (ProcPtr)vd_get_video_defaults; *pi_out = kPiH_LLLLLLL_R; return 1;
        case kVDGetNumberOfInputsSelect: *fn_out = (ProcPtr)vd_get_num_inputs; *pi_out = kPiH_L_R; return 1;
        case kVDGetInputFormatSelect: *fn_out = (ProcPtr)vd_get_input_format; *pi_out = kPiH_WL_R; return 1;
        case kVDSetInputSelect: *fn_out = (ProcPtr)vd_set_input; *pi_out = kPiH_W_R; return 1;
        case kVDGetInputSelect: *fn_out = (ProcPtr)vd_get_input; *pi_out = kPiH_L_R; return 1;
        case kVDSetInputStandardSelect: *fn_out = (ProcPtr)vd_set_input_standard; *pi_out = kPiH_W_R; return 1;
        case kVDSetupBuffersSelect: *fn_out = (ProcPtr)vd_setup_buffers; *pi_out = kPiH_L_R; return 1;
        case kVDGrabOneFrameAsyncSelect: *fn_out = (ProcPtr)vd_grab_one_frame_async; *pi_out = kPiH_W_R; return 1;
        case kVDDoneSelect: *fn_out = (ProcPtr)vd_done; *pi_out = kPiH_W_R; return 1;
        case kVDSetCompressionSelect: *fn_out = (ProcPtr)vd_set_compression; *pi_out = kPiH_LWLLLL_R; return 1;
        case kVDCompressOneFrameAsyncSelect: *fn_out = (ProcPtr)vd_compress_one_frame_async; *pi_out = kPiH_R; return 1;
        case kVDCompressDoneSelect: *fn_out = (ProcPtr)vd_compress_done; *pi_out = kPiH_LLLLL_R; return 1;
        case kVDReleaseCompressBufferSelect: *fn_out = (ProcPtr)vd_release_compress_buffer; *pi_out = kPiH_L_R; return 1;
        case kVDGetImageDescriptionSelect: *fn_out = (ProcPtr)vd_get_image_description; *pi_out = kPiH_L_R; return 1;
        case kVDResetCompressSequenceSelect: *fn_out = (ProcPtr)vd_reset_compress_seq; *pi_out = kPiH_R; return 1;
        case kVDSetCompressionOnOffSelect: *fn_out = (ProcPtr)vd_set_compression_onoff; *pi_out = kPiH_B_R; return 1;
        case kVDGetCompressionTypesSelect: *fn_out = (ProcPtr)vd_get_compression_types; *pi_out = kPiH_L_R; return 1;
        case kVDSetTimeBaseSelect: *fn_out = (ProcPtr)vd_set_time_base; *pi_out = kPiH_L_R; return 1;
        case kVDSetFrameRateSelect: *fn_out = (ProcPtr)vd_set_frame_rate; *pi_out = kPiH_L_R; return 1;
        case kVDGetDataRateSelect: *fn_out = (ProcPtr)vd_get_data_rate; *pi_out = kPiH_LLL_R; return 1;
        case kVDGetPreferredTimeScaleSelect: *fn_out = (ProcPtr)vd_get_pref_timescale; *pi_out = kPiH_L_R; return 1;
        case kVDReleaseAsyncBuffersSelect: *fn_out = (ProcPtr)vd_release_async_buffers; *pi_out = kPiH_R; return 1;
        case kVDSetDataRateSelect: *fn_out = (ProcPtr)vd_set_data_rate; *pi_out = kPiH_L_R; return 1;
        case kVDSetPreferredImageDimensionsSelect: *fn_out = (ProcPtr)vd_set_pref_dims; *pi_out = kPiH_LL_R; return 1;
        case kVDGetPreferredImageDimensionsSelect: *fn_out = (ProcPtr)vd_get_pref_dims; *pi_out = kPiH_LL_R; return 1;
        case kVDGetInputNameSelect: *fn_out = (ProcPtr)vd_get_input_name; *pi_out = kPiH_LL_R; return 1;
        case kVDSetDestinationPortSelect: *fn_out = (ProcPtr)vd_set_dest_port; *pi_out = kPiH_L_R; return 1;
        case kVDGetDeviceNameAndFlagsSelect: *fn_out = (ProcPtr)vd_get_device_name_and_flags; *pi_out = kPiH_LL_R; return 1;
        default: return 0;
    }
}

static pascal ComponentResult vdig_cando(Handle storage, SInt16 ftnNumber)
{
    ProcPtr fn = NULL;
    ProcInfoType pi = 0;
    (void)storage;
    return (ftnNumber == kCompTargetSelect || lookup_selector(ftnNumber, &fn, &pi)) ? 1 : 0;
}

static pascal ComponentResult vdig_component_entry(ComponentParameters *params, Handle storage)
{
    ProcPtr fn = NULL;
    ProcInfoType pi = 0;

    if (params == NULL) {
        return kQtParamErr;
    }
    if (params->what == kCompTargetSelect) {
        return noErr;
    }
    if (!lookup_selector(params->what, &fn, &pi)) {
        return kBadComponentSelector;
    }
    return CallComponentFunctionWithStorageProcInfo(storage, params, fn, pi);
}

static Boolean current_process_is_finder(void)
{
    ProcessSerialNumber psn;
    ProcessInfoRec info;

    if (GetToolTrapAddress(kTrapOSDispatch & 0x03FF) ==
        GetToolTrapAddress(kTrapUnimplemented & 0x03FF)) {
        return false;
    }
    psn.highLongOfPSN = 0;
    psn.lowLongOfPSN = 0;
    if (GetCurrentProcess(&psn) != noErr) {
        return false;
    }
    zero_bytes(&info, (UInt32)sizeof(info));
    info.processInfoLength = (UInt32)sizeof(info);
    if (GetProcessInformation(&psn, &info) != noErr) {
        return false;
    }
    return info.processSignature == kFinderSignature &&
           info.processType == kFinderType;
}

static Component register_vdig_component_once(void)
{
    ComponentDescription query;
    ComponentDescription cd;
    Component existing;
    Component registered;
    Handle name_h;
    Handle info_h;
    Str255 name_p;
    Str255 info_p;

    if (g_component_upp == NULL) {
        return NULL;
    }
    zero_bytes(&query, (UInt32)sizeof(query));
    query.componentType = kVdigType;
    query.componentSubType = kVdigSubType;
    query.componentManufacturer = kVdigMfr;
    existing = FindNextComponent(NULL, &query);
    if (existing != NULL) {
        return existing;
    }

    zero_bytes(&cd, (UInt32)sizeof(cd));
    cd.componentType = kVdigType;
    cd.componentSubType = kVdigSubType;
    cd.componentManufacturer = kVdigMfr;

    copy_pstr("SheepStation Camera", name_p, 255);
    name_h = NewHandle((Size)(name_p[0] + 1));
    if (name_h != NULL && *name_h != NULL) {
        BlockMoveData(name_p, *name_h, (Size)(name_p[0] + 1));
    }
    copy_pstr("SheepStation host camera QuickTime Video Digitizer.", info_p, 255);
    info_h = NewHandle((Size)(info_p[0] + 1));
    if (info_h != NULL && *info_h != NULL) {
        BlockMoveData(info_p, *info_h, (Size)(info_p[0] + 1));
    }

    registered = RegisterComponent(&cd, g_component_upp, kRegisterComponentGlobal,
                                   name_h, info_h, NULL);
    if (name_h != NULL) DisposeHandle(name_h);
    if (info_h != NULL) DisposeHandle(info_h);
    return registered;
}

static pascal void patched_DrawMenuBar(void)
{
    if (!g_finder_registered && !g_in_draw_patch) {
        g_in_draw_patch = 1;
        if (current_process_is_finder()) {
            /* QuickTime and System Extensions can initialize/rebuild Component
             * Manager after INIT 128 runs; verify registration once Finder starts. */
            if (register_vdig_component_once() != NULL) {
                g_finder_registered = 1;
            }
        }
        g_in_draw_patch = 0;
    }
    if (g_orig_draw_menu_bar_upp != NULL) {
        (void)CallUniversalProc(g_orig_draw_menu_bar_upp, kPascalStackBased);
    }
}

void webcam_vdig_init_main(void)
{
    UniversalProcPtr orig_dmb;

    g_door_68k_upp = NewRoutineDescriptor((ProcPtr)kWebcamDoor68k,
                                          (ProcInfoType)kDoorProcInfo,
                                          kM68kISA);
    if (g_door_68k_upp == NULL) {
        return;
    }
    if (call_webcam_door(kWebcamOpQuery, 0) != kWebcamReplyOk) {
        DisposeRoutineDescriptor(g_door_68k_upp);
        g_door_68k_upp = NULL;
        return;
    }

    g_component_upp = NewRoutineDescriptor((ProcPtr)vdig_component_entry,
                                           (ProcInfoType)kCompEntryProcInfo,
                                           kPowerPCISA);
    if (g_component_upp == NULL) {
        DisposeRoutineDescriptor(g_door_68k_upp);
        g_door_68k_upp = NULL;
        return;
    }

    (void)register_vdig_component_once();

    orig_dmb = (UniversalProcPtr)GetToolTrapAddress(_DrawMenuBar & 0x03FF);
    if (orig_dmb != NULL) {
        g_draw_menu_bar_upp = NewRoutineDescriptor((ProcPtr)patched_DrawMenuBar,
                                                   (ProcInfoType)kPascalStackBased,
                                                   kPowerPCISA);
        if (g_draw_menu_bar_upp != NULL) {
            g_orig_draw_menu_bar_upp = orig_dmb;
            SetToolTrapAddress((ProcPtr)g_draw_menu_bar_upp, _DrawMenuBar & 0x03FF);
        }
    }
}
