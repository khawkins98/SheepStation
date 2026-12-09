#include "guest_tools_common.h"
#include "classic_software_copy.h"

#include <stdio.h>

enum {
    kOnSystemDisk = -32768,
    kCreateFolder = true,
    kDontCreateFolder = false,
    kThemesFolderType = 'thme', /* Folders.h (omitted by Retro68 Multiverse.h) */
    kRootParent = 1,
    kRootDirectory = 2,
    kDirectoryAttribute = 0x10,
    kHasBeenInited = 0x0100,
    kFinderAliasFlag = 0x8000,
    kMaxCopyDepth = 64
};

static char fork_buffer[32 * 1024];

static OSErr catalog(short volume, long parent, StringPtr name, short index, CInfoPBRec *info)
{
    memset(info, 0, sizeof *info);
    info->hFileInfo.ioVRefNum = volume;
    info->hFileInfo.ioNamePtr = name;
    info->hFileInfo.ioDirID = parent;
    info->hFileInfo.ioFDirIndex = index;
    return PBGetCatInfoSync(info);
}

static Boolean is_directory(const CInfoPBRec *info)
{
    return (info->hFileInfo.ioFlAttrib & kDirectoryAttribute) != 0;
}

OSErr classic_folder_id(FSSpec *folder, long *directory)
{
    CInfoPBRec info;
    OSErr err = folder->parID == kRootParent
        ? catalog(folder->vRefNum, kRootDirectory, NULL, -1, &info)
        : catalog(folder->vRefNum, folder->parID, folder->name, 0, &info);
    if (err != noErr) return err;
    if (!is_directory(&info)) return dirNFErr;
    *directory = info.dirInfo.ioDrDirID;
    return noErr;
}

static OSErr close_fork(short ref, OSErr previous)
{
    OSErr err = FSClose(ref);
    return previous == noErr ? err : previous;
}

static OSErr copy_fork(FSSpec *source, FSSpec *dest, Boolean resource,
                       ClassicCopyYieldFn yield_fn, void *yield_ctx)
{
    short in, out;
    long remaining;
    OSErr err = resource ? FSpOpenRF(source, fsRdPerm, &in) : FSpOpenDF(source, fsRdPerm, &in);
    if (err != noErr) return err;
    err = GetEOF(in, &remaining);
    if (err != noErr || remaining == 0) return close_fork(in, err);
    err = resource ? FSpOpenRF(dest, fsWrPerm, &out) : FSpOpenDF(dest, fsWrPerm, &out);
    if (err != noErr) return close_fork(in, err);

    while (err == noErr && remaining > 0) {
        long chunk = remaining < (long)sizeof fork_buffer ? remaining : (long)sizeof fork_buffer;
        long actual = chunk;
        err = FSRead(in, &actual, fork_buffer);
        if (err == noErr && actual != chunk) err = eofErr;
        if (err == noErr) {
            err = FSWrite(out, &actual, fork_buffer);
            if (err == noErr && actual != chunk) err = ioErr;
        }
        remaining -= chunk;
        if (yield_fn != NULL) yield_fn(yield_ctx);
    }

    err = close_fork(out, err);
    return close_fork(in, err);
}

static OSErr copy_finder_info(const CInfoPBRec *from, FSSpec *dest)
{
    CInfoPBRec to;
    OSErr err = catalog(dest->vRefNum, dest->parID, dest->name, 0, &to);
    if (err != noErr) return err;

    /* Clear kHasBeenInited so Classic Mac OS Finder registers BNDL/icons in
     * the Desktop DB and assigns fresh positions instead of preserving stale ones. */
    if (is_directory(from)) {
        to.dirInfo.ioDrUsrWds = from->dirInfo.ioDrUsrWds;
        to.dirInfo.ioDrUsrWds.frFlags &= (uint16_t)~kHasBeenInited;
        to.dirInfo.ioDrFndrInfo = from->dirInfo.ioDrFndrInfo;
        to.dirInfo.ioDrCrDat = from->dirInfo.ioDrCrDat;
        to.dirInfo.ioDrMdDat = from->dirInfo.ioDrMdDat;
    } else {
        to.hFileInfo.ioFlFndrInfo = from->hFileInfo.ioFlFndrInfo;
        to.hFileInfo.ioFlFndrInfo.fdFlags &= (uint16_t)~kHasBeenInited;
        to.hFileInfo.ioFlXFndrInfo = from->hFileInfo.ioFlXFndrInfo;
        to.hFileInfo.ioFlCrDat = from->hFileInfo.ioFlCrDat;
        to.hFileInfo.ioFlMdDat = from->hFileInfo.ioFlMdDat;
    }
    /* With a name supplied PBSetCatInfo expects the parent ID, while the
     * preceding lookup returned the item's ID in the same field. */
    to.hFileInfo.ioDirID = dest->parID;
    return PBSetCatInfoSync(&to);
}

static OSErr copy_item(FSSpec *source, const CInfoPBRec *info, FSSpec *dest, unsigned depth,
                       ClassicCopyYieldFn yield_fn, void *yield_ctx)
{
    OSErr err;
    if (depth == kMaxCopyDepth) return paramErr;
    if (yield_fn != NULL) yield_fn(yield_ctx);

    if (is_directory(info)) {
        long new_dir;
        long source_dir = info->dirInfo.ioDrDirID;
        err = FSpDirCreate(dest, smSystemScript, &new_dir);
        if (err != noErr) return err;
        for (long index = 1; index <= INT16_MAX; ++index) {
            FSSpec child = {source->vRefNum, source_dir, {0}};
            FSSpec dest_child = {dest->vRefNum, new_dir, {0}};
            CInfoPBRec child_info;
            err = catalog(child.vRefNum, child.parID, child.name, (short)index, &child_info);
            if (err == fnfErr) return copy_finder_info(info, dest);
            if (err != noErr) return err;
            memcpy(dest_child.name, child.name, sizeof child.name);
            err = copy_item(&child, &child_info, &dest_child, depth + 1, yield_fn, yield_ctx);
            if (err != noErr) return err;
        }
        return paramErr; /* The Classic File Manager enumeration index is signed 16-bit. */
    }

    err = FSpCreate(dest, 0, 0, smSystemScript);
    if (err == noErr) err = copy_fork(source, dest, false, yield_fn, yield_ctx);
    if (err == noErr && info->hFileInfo.ioFlRLgLen != 0) {
        err = copy_fork(source, dest, true, yield_fn, yield_ctx);
    }
    if (err == noErr) err = copy_finder_info(info, dest);
    return err;
}

static OSErr remove_stage(FSSpec *item)
{
    CInfoPBRec info;
    OSErr err = catalog(item->vRefNum, item->parID, item->name, 0, &info);
    if (err != noErr) return err;
    if (is_directory(&info)) {
        FSSpec child = {item->vRefNum, info.dirInfo.ioDrDirID, {0}};
        /* Deleting child 1 shifts the next entry into its place. */
        for (;;) {
            err = catalog(child.vRefNum, child.parID, child.name, 1, &info);
            if (err == fnfErr) break;
            if (err != noErr) return err;
            err = remove_stage(&child);
            if (err != noErr) return err;
        }
    }
    return FSpDelete(item);
}

static OSErr ensure_subfolder(short volume, long parent, ConstStr255Param name, long *directory)
{
    FSSpec folder;
    OSErr err = FSMakeFSSpec(volume, parent, name, &folder);
    if (err == fnfErr) {
        err = FSpDirCreate(&folder, smSystemScript, directory);
        if (err == noErr) return noErr;
    }
    return err == noErr || err == dupFNErr ? classic_folder_id(&folder, directory) : err;
}

static OSErr find_destination(Destination kind, short *volume, long *directory)
{
    if (kind == kExtension || kind == kControlPanel) {
        return FindFolder(kOnSystemDisk, kind == kExtension ? kExtensionFolderType
                                                            : kControlPanelFolderType,
                          kDontCreateFolder, volume, directory);
    }

    if (kind == kTheme) {
        OSErr err = FindFolder(kOnSystemDisk, kThemesFolderType, kCreateFolder, volume, directory);
        if (err == noErr) return noErr;
        /* Fall back cleanly if kThemesFolderType is unavailable on a given Mac OS 9 setup. */
        long system_folder, appearance_dir;
        err = FindFolder(kOnSystemDisk, kSystemFolderType, kDontCreateFolder,
                         volume, &system_folder);
        if (err != noErr) return err;
        err = ensure_subfolder(*volume, system_folder, "\pAppearance", &appearance_dir);
        if (err != noErr) return err;
        return ensure_subfolder(*volume, appearance_dir, "\pTheme Files", directory);
    }

    long system_folder;
    OSErr err = FindFolder(kOnSystemDisk, kSystemFolderType, kDontCreateFolder,
                           volume, &system_folder);
    if (err != noErr) return err;
    return ensure_subfolder(*volume, kRootDirectory, "\pApplications (Mac OS 9)", directory);
}

static OSErr create_stage(short volume, FSSpec *stage, long *directory)
{
    stage->vRefNum = volume;
    stage->parID = kRootDirectory;
    for (int attempt = 1; attempt <= 99; ++attempt) {
        char name[32];
        Str255 pname;
        snprintf(name, sizeof name, "Classic Software Staging %d", attempt);
        gt_cstr_to_pstr(name, pname);
        memcpy(stage->name, pname, pname[0] + 1);
        OSErr err = FSpDirCreate(stage, smSystemScript, directory);
        if (err != dupFNErr) return err;
    }
    return dupFNErr;
}

Boolean classic_install(FSSpec *source, Destination kind, char *status, size_t capacity,
                        ClassicCopyYieldFn yield_fn, void *yield_ctx)
{
    CInfoPBRec info, existing;
    short volume;
    long directory, staging_dir;
    FSSpec stage;
    OSErr err = catalog(source->vRefNum, source->parID, source->name, 0, &info);
    if (err != noErr) {
        snprintf(status, capacity, "Source unavailable (error %d).", err);
        return false;
    }
    if (is_directory(&info) != (kind == kApplication) ||
        (!is_directory(&info) && (info.hFileInfo.ioFlFndrInfo.fdFlags & kFinderAliasFlag))) {
        snprintf(status, capacity, "%s", kind == kApplication ? "Expected an application folder."
                                                             : "Expected a file on the payload.");
        return false;
    }
    err = find_destination(kind, &volume, &directory);
    if (err != noErr) {
        snprintf(status, capacity, "Destination unavailable (error %d).", err);
        return false;
    }
    err = catalog(volume, directory, source->name, 0, &existing);
    if (err == noErr) {
        snprintf(status, capacity, "Skipped. An item with this name already exists.");
        return false;
    }
    if (err != fnfErr) {
        snprintf(status, capacity, "Could not check the destination (error %d).", err);
        return false;
    }

    /* Stage at the startup disk root so a partial add-on never appears in
     * an active system folder. CatMove publishes the new item without replacing
     * a name that appeared during the copy. */
    err = create_stage(volume, &stage, &staging_dir);
    if (err != noErr) {
        snprintf(status, capacity, "Could not prepare the copy (error %d).", err);
        return false;
    }
    FSSpec staged = {volume, staging_dir, {0}};
    memcpy(staged.name, source->name, sizeof staged.name);
    err = copy_item(source, &info, &staged, 0, yield_fn, yield_ctx);
    Boolean name_collision = false;
    if (err == noErr) {
        CMovePBRec move = {0};
        move.ioVRefNum = volume;
        move.ioDirID = staging_dir;
        move.ioNamePtr = staged.name;
        move.ioNewDirID = directory;
        err = PBCatMoveSync(&move);
        name_collision = err == dupFNErr;
    }
    OSErr cleanup = remove_stage(&stage);
    if (err == noErr) {
        const char *where = kind == kApplication ? "Applications (Mac OS 9)"
            : kind == kTheme ? "Appearance > Theme Files"
            : kind == kControlPanel ? "Control Panels"
            : "Extensions";
        snprintf(status, capacity, "Installed to %s.", where);
    } else if (name_collision) {
        snprintf(status, capacity, "Skipped. An item with this name already exists.");
    } else {
        snprintf(status, capacity, "Copy failed (error %d).", err);
    }
    if (cleanup != noErr) {
        char name[32];
        size_t used = strlen(status);
        gt_pstr_to_cstr(stage.name, name, sizeof name);
        snprintf(status + used, capacity - used, " Cleanup failed at disk root (%s, error %d).",
                 name, cleanup);
    }
    return err == noErr;
}
