#include "testbench_io.h"
#include "opengl_abi_fragment.h"
#include "opengl_fixture_resource.h"

enum { kSystemDisk = -32768 };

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

static OSErr install(TbLog *log)
{
    short extension_volume, system_volume;
    long extension_folder, system_folder, backup_folder;
    OSErr err = FindFolder(kSystemDisk, kExtensionFolderType, false,
                           &extension_volume, &extension_folder);
    if (!err)
        err = FindFolder(kSystemDisk, kSystemFolderType, false, &system_volume, &system_folder);
    if (err || extension_volume != system_volume)
        return err ? err : paramErr;
    FSSpec apple, dir, stage;
    err = FSMakeFSSpec(extension_volume, extension_folder, "\pOpenGLLibrary", &apple);
    tb_log_line(log, "apple-library=%d", err);
    if (err)
        return err;
    err = FSMakeFSSpec(system_volume, system_folder, "\pOpenGL Spike Backup", &dir);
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
    if (err)
        return err;
    err = FSpExchangeFiles(&stage, &apple);
    tb_log_line(log, "exchange-forks=%d", err);
    if (!err)
        err = FlushVol(NULL, system_volume);
    return err;
}

int main(void)
{
    TbLog journal;
    if (!tb_log_open(&journal, "opengl_install.txt", 1))
        return 1;
    const OSErr result = install(&journal);
    tb_log_line(&journal, "install=%d", result);
    tb_log_close(&journal);
    return result != noErr;
}
