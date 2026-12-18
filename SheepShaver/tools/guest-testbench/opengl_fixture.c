#include "testbench_io.h"
#include <string.h>
#include "opengl_abi_fragment.h"
#include "opengl_fixture_resource.h"

enum { kSystemDisk = -32768, kCatalogDirectory = 0x10 };

#ifndef OPENGL_FIXTURE_RESTORE
/* This lab app is staged only on a private Quake system clone. The Apple
 * library stays in the corresponding stage path after the fork exchange. */
static OSErr write_fork(FSSpec *file, Boolean resource, const unsigned char *data, long size)
{
    short ref;
    OSErr err = resource ? FSpOpenRF(file, fsWrPerm, &ref) : FSpOpenDF(file, fsWrPerm, &ref);
    if (err)
        return err;
    long written = size;
    err = FSWrite(ref, &written, data);
    if (!err && written != size)
        err = ioErr;
    OSErr close_error = FSClose(ref);
    return err ? err : close_error;
}

#else
static OSErr verify_fork(FSSpec *file, Boolean resource, const unsigned char *data, long size)
{
    short ref;
    OSErr err = resource ? FSpOpenRF(file, fsRdPerm, &ref) : FSpOpenDF(file, fsRdPerm, &ref);
    if (err)
        return err;
    long length;
    err = GetEOF(ref, &length);
    if (!err && length != size)
        err = paramErr;
    unsigned char buffer[256];
    while (!err && size) {
        long count = size < (long)sizeof buffer ? size : (long)sizeof buffer;
        long read = count;
        err = FSRead(ref, &read, buffer);
        if (!err && (read != count || memcmp(buffer, data, count)))
            err = paramErr;
        data += count;
        size -= count;
    }
    OSErr close_error = FSClose(ref);
    return err ? err : close_error;
}
#endif

static OSErr exchange_library(TbLog *log)
{
    short extension_volume, system_volume;
    long extension_folder, system_folder, backup_folder;
    OSErr err = FindFolder(kSystemDisk, kExtensionFolderType, false,
                           &extension_volume, &extension_folder);
    if (!err)
        err = FindFolder(kSystemDisk, kSystemFolderType, false, &system_volume, &system_folder);
    if (err || extension_volume != system_volume)
        return err ? err : paramErr;
    FSSpec active, dir, stage;
    err = FSMakeFSSpec(extension_volume, extension_folder, "\pOpenGLLibrary", &active);
    if (err)
        return err;
    err = FSMakeFSSpec(system_volume, system_folder, "\pOpenGL Spike Backup", &dir);
#ifdef OPENGL_FIXTURE_RESTORE
    if (err)
        return err;
    CInfoPBRec catalog = {0};
    catalog.dirInfo.ioNamePtr = dir.name;
    catalog.dirInfo.ioVRefNum = dir.vRefNum;
    catalog.dirInfo.ioDrDirID = dir.parID;
    err = PBGetCatInfoSync(&catalog);
    if (err || !(catalog.hFileInfo.ioFlAttrib & kCatalogDirectory))
        return err ? err : dirNFErr;
    backup_folder = catalog.dirInfo.ioDrDirID;
    err = FSMakeFSSpec(system_volume, backup_folder, "\pOpenGLLibrary", &stage);
    if (err)
        return err;
    // Refuse to exchange an already restored or unrelated active library.
    err = verify_fork(&active, false, kFragment, sizeof kFragment);
    if (!err)
        err = verify_fork(&active, true, kResourceFork, sizeof kResourceFork);
    tb_log_line(log, "active-hosted-forks=%d", err);
#else
    if (err != fnfErr)
        return err ? err : dupFNErr;
    err = FSpDirCreate(&dir, smSystemScript, &backup_folder);
    if (err)
        return err;
    err = FSMakeFSSpec(system_volume, backup_folder, "\pOpenGLLibrary", &stage);
    if (err != fnfErr)
        return err ? err : dupFNErr;
    err = FSpCreate(&stage, '????', 'shlb', smSystemScript);
    if (!err)
        err = write_fork(&stage, false, kFragment, sizeof kFragment);
    if (!err)
        err = write_fork(&stage, true, kResourceFork, sizeof kResourceFork);
    tb_log_line(log, "stage-forks=%d", err);
#endif
    if (err)
        return err;
    err = FSpExchangeFiles(&stage, &active);
    tb_log_line(log, "exchange-forks=%d", err);
    if (!err)
        err = FlushVol(NULL, system_volume);
    return err;
}

int main(void)
{
#ifdef OPENGL_FIXTURE_RESTORE
    const char *journal_name = "opengl_restore.txt";
    const char *action = "restore";
#else
    const char *journal_name = "opengl_install.txt";
    const char *action = "install";
#endif
    TbLog journal;
    if (!tb_log_open(&journal, journal_name, 1))
        return 1;
    const OSErr result = exchange_library(&journal);
    tb_log_line(&journal, "%s=%d", action, result);
    tb_log_close(&journal);
    return result != noErr;
}
