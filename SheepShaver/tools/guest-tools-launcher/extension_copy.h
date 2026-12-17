#ifndef GT_EXTENSION_COPY_H
#define GT_EXTENSION_COPY_H

/* The user may leave the confirmation alert open while another application
 * replaces the target. Recheck the catalog ID before removing or exchanging it.
 * The Toolbox reports a file's CNID in ioDirID on a named lookup. */
static OSErr extension_id(FSSpec *file, long *id)
{
    CInfoPBRec pb = {0};
    pb.hFileInfo.ioVRefNum = file->vRefNum;
    pb.hFileInfo.ioDirID = file->parID;
    pb.hFileInfo.ioNamePtr = file->name;
    OSErr err = PBGetCatInfoSync(&pb);
    if (err) return err;
    FInfo *info = &pb.hFileInfo.ioFlFndrInfo;
    if ((pb.hFileInfo.ioFlAttrib & 0x10) || (info->fdFlags & 0x8000) ||
        info->fdType != 'INIT' || info->fdCreator != 'NSGT') return dupFNErr;
    *id = pb.hFileInfo.ioDirID;
    return noErr;
}

static OSErr check_extension(FSSpec *file, long expected)
{
    long id;
    OSErr err = extension_id(file, &id);
    if (err) return err;
    return id == expected ? noErr : dupFNErr;
}

static OSErr copy_extension_fork(FSSpec *src, FSSpec *dst, Boolean resource)
{
    short in, out;
    long remaining;
    char buf[4096];
    OSErr err = resource ? FSpOpenRF(src, fsRdPerm, &in) : FSpOpenDF(src, fsRdPerm, &in);
    if (err) return err;
    err = GetEOF(in, &remaining);
    /* Both payloads require INIT resources but can have an empty data fork. */
    if (!err && (remaining < 0 || (resource && !remaining))) err = eofErr;
    if (!err && remaining) {
        err = resource ? FSpOpenRF(dst, fsWrPerm, &out) : FSpOpenDF(dst, fsWrPerm, &out);
        if (!err) {
            while (!err && remaining > 0) {
                long chunk = remaining < (long)sizeof buf ? remaining : (long)sizeof buf;
                long actual = chunk;
                err = FSRead(in, &actual, buf);
                if (!err && actual != chunk) err = eofErr;
                if (!err) err = FSWrite(out, &actual, buf);
                if (!err && actual != chunk) err = ioErr;
                remaining -= chunk;
            }
            OSErr close_err = FSClose(out);
            if (!err) err = close_err;
        }
    }
    OSErr close_err = FSClose(in);
    return err ? err : close_err;
}

static OSErr copy_extension_forks(FSSpec *src, FSSpec *dst, long existing_id)
{
    FSSpec stage = *dst;
    long source_id;
    OSErr err = extension_id(src, &source_id);
    if (err) return err;
    /* Stage outside Extensions, on the same volume. A leftover partial file
     * cannot load at boot. Never delete an existing temporary item on collision. */
    err = FindFolder(dst->vRefNum, kTemporaryFolderType, true, &stage.vRefNum, &stage.parID);
    if (err) return err;
    if (stage.vRefNum != dst->vRefNum || stage.parID == dst->parID) return paramErr;
    err = FSpCreate(&stage, 'NSGT', 'INIT', smSystemScript);
    if (err) return err;
    err = copy_extension_fork(src, &stage, false);
    if (!err) err = copy_extension_fork(src, &stage, true);
    if (!err && existing_id) {
        err = check_extension(dst, existing_id);
        if (!err) err = FSpExchangeFiles(&stage, dst);
    } else if (!err) {
        CMovePBRec move = {0};
        move.ioVRefNum = stage.vRefNum;
        move.ioDirID = stage.parID;
        move.ioNamePtr = stage.name;
        move.ioNewDirID = dst->parID;
        err = PBCatMoveSync(&move);
        if (!err) return noErr;
    }
    /* After an exchange this is the old file. A cleanup error cannot undo
     * publication, so the caller still needs to request a restart. */
    (void)FSpDelete(&stage);
    return err;
}
#endif
