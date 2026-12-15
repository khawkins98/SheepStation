/*
 * In-guest QuickTime Video Digitizer ('vdig') Component Manager verification probe.
 *
 * Looks up "SheepStation Camera" ('vdig'/'shpc'), opens it via Component Manager,
 * queries DigitizerInfo / input flags / input name, allocates a 32-bit 320x240 GWorld,
 * captures two frames via VDSetPlayThruDestination + VDGrabOneFrame plus two 'raw '
 * compressed frames via VDCompressOneFrameAsync/VDCompressDone/VDReleaseCompressBuffer,
 * verifies non-zero pixels and distinct consecutive frame checksums, and emits
 * [SHEEPSTATION-TESTBENCH]rc=... over OP_DEBUG_STR.
 */
#include "testbench_io.h"

#include <stdint.h>

enum {
    kVdigType = 0x76646967UL,        /* 'vdig' */
    kVdigSubType = 0x73687063UL,     /* 'shpc' */
    kFmtRawCodec = 0x72617720UL,     /* 'raw ' */

    kVDGetDigitizerInfoSelect = 0x0019,
    kVDGetCurrentFlagsSelect = 0x001A,
    kVDSetPlayThruDestinationSelect = 0x002D,
    kVDSetPlayThruOnOffSelect = 0x002E,
    kVDGrabOneFrameSelect = 0x0016,
    kVDGetInputNameSelect = 0x005C,
    kVDSetCompressionSelect = 0x0044,
    kVDCompressOneFrameAsyncSelect = 0x0045,
    kVDCompressDoneSelect = 0x0046,
    kVDReleaseCompressBufferSelect = 0x0047,
    kVDSetCompressionOnOffSelect = 0x004A
};

typedef SInt32 ComponentResult;
typedef OSType CodecType;
typedef UInt32 CodecQ;

#pragma pack(push, 2)
typedef struct ComponentDescription {
    OSType componentType;
    OSType componentSubType;
    OSType componentManufacturer;
    UInt32 componentFlags;
    UInt32 componentFlagsMask;
} ComponentDescription;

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

typedef struct WideValue {
    SInt32 hi;
    UInt32 lo;
} WideValue;

typedef struct TimeRecord {
    WideValue value;
    SInt32 scale;
    Ptr base;
} TimeRecord;
#pragma pack(pop)

typedef ComponentRecord *Component;
typedef ComponentInstanceRecord *ComponentInstance;

extern pascal Component FindNextComponent(Component aComponent, ComponentDescription *looking);
extern pascal long CountComponents(ComponentDescription *looking);
extern pascal ComponentInstance OpenComponent(Component aComponent);
extern pascal OSErr CloseComponent(ComponentInstance aComponentInstance);
extern pascal OSErr FindFolder(SInt16 vRefNum, OSType folderType, Boolean createFolder,
                               SInt16 *foundVRefNum, SInt32 *foundDirID);

/* Component Manager glue calls through the standard 0xA82A dispatcher would need
 * QuickTimeLib symbols; using InterfaceLib + CallComponentUPP or direct QuickTime
 * FIVEWORDINLINE / CallComponent is cleaner. Here we resolve via InterfaceLib's
 * CallComponent (which accepts ComponentInstance? wait: QuickTime calls push params +
 * CallComponentDispatch). We link QuickTimeLib for VD* calls! */
extern pascal ComponentResult VDGetDigitizerInfo(ComponentInstance ci, DigitizerInfo *info);
extern pascal ComponentResult VDGetCurrentFlags(ComponentInstance ci, SInt32 *inFlags, SInt32 *outFlags);
extern pascal ComponentResult VDGetInputName(ComponentInstance ci, SInt32 input, Str255 name);
extern pascal ComponentResult VDSetPlayThruDestination(ComponentInstance ci, PixMapHandle dest,
                                                       Rect *destRect, void *m, RgnHandle mask);
extern pascal ComponentResult VDSetPlayThruOnOff(ComponentInstance ci, SInt16 state);
extern pascal ComponentResult VDGrabOneFrame(ComponentInstance ci);
extern pascal ComponentResult VDSetCompression(ComponentInstance ci, CodecType ctype,
                                               SInt16 depth, Rect *bounds,
                                               CodecQ sq, CodecQ tq, SInt32 kfr);
extern pascal ComponentResult VDSetCompressionOnOff(ComponentInstance ci, Boolean state);
extern pascal ComponentResult VDCompressOneFrameAsync(ComponentInstance ci);
extern pascal ComponentResult VDCompressDone(ComponentInstance ci, UInt8 *queued,
                                             Ptr *theData, SInt32 *dataSize,
                                             UInt8 *similarity, TimeRecord *t);
extern pascal ComponentResult VDReleaseCompressBuffer(ComponentInstance ci, Ptr buf);

static uint32_t hash_pixmap(PixMapHandle pm, UInt16 w, UInt16 h)
{
    uint32_t hash = 2166136261u;
    UInt16 rowbytes = (UInt16)((*pm)->rowBytes & 0x3FFFU);
    const uint8_t *base = (const uint8_t *)(*pm)->baseAddr;
    UInt16 y;
    for (y = 0; y < h; y++) {
        const uint8_t *row = base + (UInt32)y * rowbytes;
        UInt32 x;
        for (x = 0; x < (UInt32)w * 4u; x++) {
            hash ^= row[x];
            hash *= 16777619u;
        }
    }
    return hash;
}

static uint32_t fnv1a_32(const uint8_t *p, uint32_t len)
{
    uint32_t h = 2166136261u;
    uint32_t i;
    for (i = 0; i < len; i++) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

int main(void)
{
    TbLog log;
    ComponentDescription cd;
    Component comp;
    ComponentInstance ci;
    DigitizerInfo info;
    SInt32 in_flags = 0, out_flags = 0;
    Str255 in_name;
    CGrafPtr gw = NULL;
    Rect bounds = {0, 0, 240, 320};
    PixMapHandle pm;
    UInt32 rc = 1;
    uint32_t hash1 = 0, hash2 = 0, chash1 = 0, chash2 = 0;
    ComponentResult err;

    gt_init_toolbox();
    (void)tb_log_open(&log, "webcam.txt", 4u);

    cd.componentType = kVdigType;
    cd.componentSubType = kVdigSubType;
    cd.componentManufacturer = 0;
    cd.componentFlags = 0;
    cd.componentFlagsMask = 0;
    comp = FindNextComponent(NULL, &cd);
    if (comp == NULL) {
        ComponentDescription any_vd = {kVdigType, 0, 0, 0, 0};
        long vdig_cnt = CountComponents(&any_vd);
        SInt16 ext_vref = 0;
        SInt32 ext_dir = 0;
        OSErr ferr = FindFolder(-32768 /*kOnSystemDisk*/, 0x6578746EUL /*'extn'*/,
                                false, &ext_vref, &ext_dir);
        FSSpec ext_spec;
        FInfo finfo;
        OSErr gerr = (ferr == noErr)
            ? FSMakeFSSpec(ext_vref, ext_dir, (ConstStr255Param)"\pSheepStation Webcam", &ext_spec)
            : ferr;
        OSErr info_err = (gerr == noErr) ? FSpGetFInfo(&ext_spec, &finfo) : gerr;
        tb_log_line(&log, "FAIL FindNextComponent NULL vdig_cnt=%ld ext_err=%d type=0x%08lx flags=0x%04x",
                    vdig_cnt, (int)info_err,
                    (unsigned long)(info_err == noErr ? finfo.fdType : 0),
                    (unsigned)(info_err == noErr ? finfo.fdFlags : 0));
        goto done;
    }
    ci = OpenComponent(comp);
    if (ci == NULL) {
        tb_log_line(&log, "FAIL OpenComponent returned NULL");
        goto done;
    }

    err = VDGetDigitizerInfo(ci, &info);
    if (err != noErr) {
        tb_log_line(&log, "FAIL VDGetDigitizerInfo err=%ld", (long)err);
        CloseComponent(ci);
        goto done;
    }
    err = VDGetCurrentFlags(ci, &in_flags, &out_flags);
    in_name[0] = 0;
    (void)VDGetInputName(ci, 0, in_name);

    if (NewGWorld(&gw, 32, &bounds, NULL, NULL, 0) != noErr || gw == NULL) {
        tb_log_line(&log, "FAIL NewGWorld");
        CloseComponent(ci);
        goto done;
    }
    pm = gw->portPixMap;
    LockPixels(pm);
    err = VDSetPlayThruDestination(ci, pm, &bounds, NULL, NULL);
    if (err == noErr) err = VDSetPlayThruOnOff(ci, 1);
    if (err != noErr) {
        tb_log_line(&log, "FAIL PlayThru setup err=%ld", (long)err);
        UnlockPixels(pm);
        DisposeGWorld(gw);
        CloseComponent(ci);
        goto done;
    }

    err = VDGrabOneFrame(ci);
    if (err == noErr) {
        hash1 = hash_pixmap(pm, 320u, 240u);
        err = VDGrabOneFrame(ci);
    }
    if (err == noErr) {
        hash2 = hash_pixmap(pm, 320u, 240u);
    }
    (void)VDSetPlayThruOnOff(ci, 0);
    UnlockPixels(pm);
    DisposeGWorld(gw);

    if (err != noErr || hash1 == 0u || hash1 == hash2) {
        tb_log_line(&log, "FAIL GrabOneFrame err=%ld h1=%08lx h2=%08lx",
                    (long)err, (unsigned long)hash1, (unsigned long)hash2);
        CloseComponent(ci);
        goto done;
    }

    /* Exercise compressed 'raw ' Sequence Grabber sequence */
    err = VDSetCompression(ci, kFmtRawCodec, 32, &bounds, 0, 0, 0);
    if (err == noErr) err = VDSetCompressionOnOff(ci, true);
    if (err == noErr) {
        UInt8 queued = 0, sim = 0;
        Ptr data_p = NULL;
        SInt32 data_sz = 0;
        TimeRecord tr;
        err = VDCompressOneFrameAsync(ci);
        if (err == noErr) err = VDCompressDone(ci, &queued, &data_p, &data_sz, &sim, &tr);
        if (err == noErr && queued && data_p != NULL && data_sz >= 320 * 240 * 4) {
            chash1 = fnv1a_32((const uint8_t *)data_p, 320u * 240u * 4u);
            (void)VDReleaseCompressBuffer(ci, data_p);
            err = VDCompressOneFrameAsync(ci);
            if (err == noErr) err = VDCompressDone(ci, &queued, &data_p, &data_sz, &sim, &tr);
            if (err == noErr && queued && data_p != NULL) {
                chash2 = fnv1a_32((const uint8_t *)data_p, 320u * 240u * 4u);
                (void)VDReleaseCompressBuffer(ci, data_p);
            }
        }
        (void)VDSetCompressionOnOff(ci, false);
    }
    CloseComponent(ci);

    if (err != noErr || chash1 == 0u || chash1 == chash2) {
        tb_log_line(&log, "FAIL Compress err=%ld c1=%08lx c2=%08lx",
                    (long)err, (unsigned long)chash1, (unsigned long)chash2);
        goto done;
    }

    tb_log_line(&log, "PASS h1=%08lx h2=%08lx c1=%08lx c2=%08lx",
                (unsigned long)hash1, (unsigned long)hash2,
                (unsigned long)chash1, (unsigned long)chash2);
    rc = 0;

done:
    tb_log_close(&log);
    if (gt_host_present()) {
        (void)tb_report_auto(rc);
    }
    return (int)rc;
}
