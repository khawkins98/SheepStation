/* QuickTime 4+ dynamic capability probe for Classic PPC only.
 * ABI: Apple Image Compression Manager, QTNewGWorldFromPtr.
 * A caller-owned static guest buffer remains valid until after DisposeGWorld.
 * EnterMovies/ExitMovies are optional runtime imports so a missing component
 * can be reported in the existing QuickDraw window without preventing launch.
 */
typedef OSErr (*WrapFn)(GWorldPtr *,OSType,const Rect *,CTabHandle,GDHandle,GWorldFlags,void *,long);
typedef OSErr (*EnterFn)(void);
typedef void (*ExitFn)(void);
_Static_assert(TARGET_CPU_PPC && sizeof(void *)==4 && sizeof(long)==4 && sizeof(Rect)==8,"Classic PPC ABI");
static ConnectionID connection;
static ExitFn exitMovies;
static int entered, wrapResult=-1, wrapLocked;
static GWorldPtr wrapped;
static PixMapHandle wrapMap;
static uint32_t callerPixels[H][W] __attribute__((aligned(16)));

static Ptr findExport(const unsigned char *name) {
    Ptr p=NULL;
    SymClass c;
    if(FindSymbol(connection,name,&p,&c)!=noErr || c!=kPEFTVectorSymbol)return NULL;
    return p;
}

static int tryWrapping(void) {
    Str255 errName;
    Ptr mainEntry=NULL;
    if(GetSharedLibrary((ConstStringPtr)"\pQuickTimeLib",kPowerPCArch,kReferenceCFrag,
                        &connection,&mainEntry,errName)!=noErr)return -2;
    EnterFn enter=(EnterFn)findExport((ConstStringPtr)"\pEnterMovies");
    exitMovies=(ExitFn)findExport((ConstStringPtr)"\pExitMovies");
    WrapFn wrap=(WrapFn)findExport((ConstStringPtr)"\pQTNewGWorldFromPtr");
    if(!enter || !exitMovies || !wrap)return -3;
    if(enter()!=noErr)return -4;
    entered=1;
    OSErr err=wrap(&wrapped,32,&bounds,NULL,NULL,0,callerPixels,W*4);
    if(err!=noErr)return err;
    if(!wrapped)return -5;
    wrapMap=GetGWorldPixMap(wrapped);
    if(!wrapMap || !LockPixels(wrapMap))return -6;
    wrapLocked=1;
    if((*wrapMap)->pixelSize!=32 || ((*wrapMap)->rowBytes&0x3fff)!=W*4)return -7;
    if(GetPixBaseAddr(wrapMap)!=(Ptr)callerPixels)return -8;
    return 0;
}
static void closeWrapping(void) {
    if(wrapLocked)UnlockPixels(wrapMap);
    if(wrapped)DisposeGWorld(wrapped);
    if(entered)exitMovies();
    if(connection)CloseConnection(&connection);
}
