/* QuickTime 4+ dynamic capability probe for Classic PPC only.
 * ABI: Apple Image Compression Manager, QTNewGWorldFromPtr.
 * A caller-owned guest buffer remains valid until after DisposeGWorld.
 * EnterMovies/ExitMovies are optional runtime imports so a missing component
 * can be reported without preventing launch.
 */
typedef OSErr (*WrapFn)(GWorldPtr *, OSType, const Rect *, CTabHandle, GDHandle, GWorldFlags, void *, long);
typedef OSErr (*EnterFn)(void);
typedef void (*ExitFn)(void);
_Static_assert(TARGET_CPU_PPC && sizeof(void *) == 4 && sizeof(long) == 4 && sizeof(Rect) == 8, "Classic PPC ABI");

static ConnectionID connection;
static ExitFn exitMovies;
static WrapFn wrapGWorld;
static int entered;

static Ptr findExport(const unsigned char *name)
{
    Ptr p = NULL;
    SymClass c;
    if (FindSymbol(connection, name, &p, &c) != noErr || c != kPEFTVectorSymbol) return NULL;
    return p;
}

typedef struct {
    GWorldPtr gworld;
    PixMapHandle pixMap;
    Ptr rawPtr;
    void *pixels;
    uint32_t bufLen;
    uint16_t width;
    uint16_t height;
    uint16_t rowBytes;
    uint8_t depth;
    int locked;
} Uc3Surface;

static int initQuickTime(void)
{
    Str255 errName;
    Ptr mainEntry = NULL;
    if (GetSharedLibrary((ConstStringPtr)"\pQuickTimeLib", kPowerPCArch, kReferenceCFrag,
                         &connection, &mainEntry, errName) != noErr) {
        return -2;
    }
    EnterFn enter = (EnterFn)findExport((ConstStringPtr)"\pEnterMovies");
    exitMovies = (ExitFn)findExport((ConstStringPtr)"\pExitMovies");
    wrapGWorld = (WrapFn)findExport((ConstStringPtr)"\pQTNewGWorldFromPtr");
    if (!enter || !exitMovies || !wrapGWorld) return -3;
    if (enter() != noErr) return -4;
    entered = 1;
    return 0;
}

static void closeQuickTime(void)
{
    if (entered && exitMovies) exitMovies();
    entered = 0;
    if (connection) CloseConnection(&connection);
    connection = NULL;
}

static uint8_t detectScreenDepth(void)
{
    GDHandle dev = GetMainDevice();
    if (dev && *dev && (*dev)->gdPMap && *(*dev)->gdPMap &&
        (*(*dev)->gdPMap)->pixelSize == 16) {
        return 16u;
    }
    return 32u;
}

static void disposeWrappedSurface(Uc3Surface *s)
{
    if (!s) return;
    if (s->locked && s->pixMap) UnlockPixels(s->pixMap);
    if (s->gworld) DisposeGWorld(s->gworld);
    if (s->rawPtr) DisposePtr(s->rawPtr);
    memset(s, 0, sizeof *s);
}

static int createWrappedSurface(uint16_t width, uint16_t height, uint8_t depth, Uc3Surface *out)
{
    if (!out || !wrapGWorld) return -1;
    memset(out, 0, sizeof *out);

    uint16_t rowBytes = 0;
    uint32_t bufLen = 0;
    if (!uc3_valid_geometry(width, height, depth, &rowBytes, &bufLen)) return -9;
    if (FreeMem() < (int32_t)(bufLen + 1024u * 1024u)) return -10;

    Ptr raw = NewPtrClear((Size)(bufLen + 15u));
    if (!raw) return -10;
    void *aligned = (void *)(((uintptr_t)raw + 15u) & ~(uintptr_t)15u);

    Rect r = {0, 0, (short)height, (short)width};
    GWorldPtr gw = NULL;
    OSErr err = wrapGWorld(&gw, (OSType)(depth == 16u ? 16u : 32u), &r, NULL, NULL, 0,
                           aligned, (long)rowBytes);
    if (err != noErr || !gw) {
        if (gw) DisposeGWorld(gw);
        DisposePtr(raw);
        return err ? (int)err : -5;
    }
    PixMapHandle pm = GetGWorldPixMap(gw);
    if (!pm || !LockPixels(pm)) {
        DisposeGWorld(gw);
        DisposePtr(raw);
        return -6;
    }
    if ((*pm)->pixelSize != depth || ((*pm)->rowBytes & 0x3fff) != (long)rowBytes ||
        GetPixBaseAddr(pm) != (Ptr)aligned) {
        UnlockPixels(pm);
        DisposeGWorld(gw);
        DisposePtr(raw);
        return -7;
    }
    out->gworld = gw;
    out->pixMap = pm;
    out->rawPtr = raw;
    out->pixels = aligned;
    out->bufLen = bufLen;
    out->width = width;
    out->height = height;
    out->rowBytes = rowBytes;
    out->depth = depth;
    out->locked = 1;
    return 0;
}
