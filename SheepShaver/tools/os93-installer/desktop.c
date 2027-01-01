/* Mirror the stock-desktop guard in SheepStation/core/src/hfsplus_pkg_fs.rs.
 * This code runs against the inactive destination, never the live Preferences. */
#include <Multiverse.h>
#include <string.h>
#include <stdio.h>

static UInt32 word(const unsigned char *p)
{
    UInt32 value;
    memcpy(&value, p, sizeof value);  /* Native big-endian PPC, possibly unaligned. */
    return value;
}

/* Collection IDs vary by installation. Only a single unambiguous desktop
 * pattern named "Mac OS Default" permits changing the startup appearance. */
static Boolean stock_collection(Handle resource, int *found)
{
    if (!resource) return false;
    UInt32 size = GetHandleSize(resource);
    const unsigned char *p = (const unsigned char *)*resource;
    if (!p || size < 12 || word(p) != 0x10000) return false;
    UInt32 count = word(p + 8);
    if (!count && size == 12) return true;
    if (count > 1024) return false;
    UInt32 start = 16 + count * 16;
    if (start > size) return false;
    UInt32 bytes = word(p + start - 4);
    if (bytes > size - start) return false;
    for (UInt32 i = 0; i < count; ++i) {
        const unsigned char *entry = p + 12 + i * 16;
        if (word(entry) != 'dtpn') continue;
        UInt32 offset = word(entry + 12);
        if (offset < 4 || offset > bytes) return false;
        const unsigned char *name = p + start + offset;
        UInt32 len = word(name - 4);
        if (len < 15 || len > bytes - offset || memcmp(name, "\016Mac OS Default", 15))
            return false;
        ++*found;
    }
    return true;
}

Boolean stock_desktop(short volume, long system)
{
    const ConstStr255Param custom[] = {
        "\p:Preferences:Desktop Pictures Prefs", "\p:Preferences:Appearance Preferences",
        "\p:Preferences:Appearance Prefs", "\p:Preferences:Custom Desktop Patterns"
    };
    FSSpec file;
    for (unsigned i = 0; i < sizeof custom / sizeof custom[0]; ++i)
        if (FSMakeFSSpec(volume, system, custom[i], &file) != fnfErr) return false;
    OSErr err = FSMakeFSSpec(volume, system, "\p:Preferences:Mac OS Preferences", &file);
    if (err) return err == fnfErr;
    short old = CurResFile();
    short ref = FSpOpenResFile(&file, fsRdPerm);
    if (ref == -1) return false;
    int found = 0;
    short count = Count1Resources('coln');
    Boolean ok = count > 0;
    for (int i = 1; ok && i <= count; ++i)
        ok = stock_collection(Get1IndResource('coln', i), &found);
    CloseResFile(ref);
    UseResFile(old);
    return ok && found == 1;
}

static OSErr add_pref(Handle data, ResType type, short id)
{
    AddResource(data, type, id, "\p");
    OSErr err = ResError();
    if (err) DisposeHandle(data);
    return err;
}

OSErr install_desktop(short volume, long system)
{
    FSSpec picture, temp, prefs;
    if (!stock_desktop(volume, system)) return dupFNErr;
    OSErr err = FSMakeFSSpec(volume, system,
                            "\p:Appearance:Desktop Pictures:SheepStation 9.3", &picture);
    if (err) return err;
    err = FSMakeFSSpec(volume, system, "\p:Preferences:Desktop Pictures Prefs", &prefs);
    if (err != fnfErr) return err ? err : dupFNErr;
    /* Interrupted runs leave their private staging files untouched. */
    for (unsigned n = 0; n < 10000; ++n) {
        char name[32];
        Str255 stage;
        snprintf(name, sizeof name, "SS93 desktop stage %u", n);
        stage[0] = strlen(name);
        memcpy(stage + 1, name, stage[0]);
        err = FSMakeFSSpec(volume, prefs.parID, stage, &temp);
        if (!err) { err = dupFNErr; continue; }
        if (err != fnfErr) return err;
        err = FSpCreate(&temp, 'dkpx', 'PREF', smSystemScript);
        if (!err) break;
        if (err != dupFNErr) return err;
    }
    if (err) return err;
    FInfo info;
    err = FSpGetFInfo(&temp, &info);
    if (!err) { info.fdFlags |= 0x4000; err = FSpSetFInfo(&temp, &info); }
    if (err) { FSpDelete(&temp); return err; }
    short old = CurResFile();
    FSpCreateResFile(&temp, 'dkpx', 'PREF', smSystemScript);
    err = ResError();
    if (!err) {
        short ref = FSpOpenResFile(&temp, fsRdWrPerm);
        err = ResError();
        if (ref != -1) {
            /* The Alias Manager must see the final name and CNID. Only create
             * this preference after all selected files are published. */
            AliasHandle alias = NULL;
            err = NewAlias(NULL, &picture, &alias);
            if (!err) err = add_pref((Handle)alias, 'alis', 128);
            if (!err) {
                /* Mac OS 9 desktop picture record, version 1, main display, tiled.
                 * The alias ID and MacRoman name must match the installed JPEG. */
                const UInt32 header[] = {1, 372, 128, 'JPEG', 0, 1, 1, 256,
                                         0, 0, 0, 0, 0x03000400, 'JPEG'};
                Handle data = NewHandleClear(380);
                if (!data) err = memFullErr;
                else {
                    memcpy(*data, header, sizeof header);
                    memcpy(*data + sizeof header, picture.name, picture.name[0] + 1);
                    err = add_pref(data, 0x646b70c5, 0);
                }
            }
            CloseResFile(ref);
            if (!err) err = ResError();
            UseResFile(old);
        } else if (!err) err = ioErr;
    }
    if (!err) err = FlushVol(NULL, volume);
    if (!err) { info.fdFlags &= ~0x4000; err = FSpSetFInfo(&temp, &info); }
    if (!err) err = FSpRename(&temp, prefs.name);
    /* temp still names our private file if publication failed. */
    if (err) FSpDelete(&temp);
    return err;
}
