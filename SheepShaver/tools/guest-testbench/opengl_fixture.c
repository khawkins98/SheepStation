#include "testbench_io.h"
#include <string.h>
#include "opengl_abi_fragment.h"
#include "opengl_fixture_resource.h"

enum { kSystemDisk = -32768, kCatalogDirectory = 0x10 };
typedef enum LibraryKind { kAppleLibrary, kHostedLibrary } LibraryKind;

static OSErr compare_fork(FSSpec *file, Boolean resource, const unsigned char *data,
                          long size, Boolean *matches)
{
    short ref;
    OSErr err = resource ? FSpOpenRF(file, fsRdPerm, &ref) : FSpOpenDF(file, fsRdPerm, &ref);
    if (err)
        return err;
    long length = 0;
    err = GetEOF(ref, &length);
    *matches = !err && length == size;
    unsigned char buffer[256];
    while (!err && *matches && size) {
        long count = size < (long)sizeof buffer ? size : (long)sizeof buffer;
        long read = count;
        err = FSRead(ref, &read, buffer);
        if (!err && read != count)
            err = ioErr;
        *matches = !err && memcmp(buffer, data, count) == 0;
        data += count;
        size -= count;
    }
    OSErr close_error = FSClose(ref);
    return err ? err : close_error;
}

static UInt32 pef_word(const unsigned char *p)
{
    return (UInt32)p[0] << 24 | (UInt32)p[1] << 16 | (UInt32)p[2] << 8 | p[3];
}

static OSErr check_classic_library(FSSpec *file)
{
    short ref;
    OSErr err = FSpOpenDF(file, fsRdPerm, &ref);
    if (err)
        return err;
    unsigned char header[40];
    long length = 0;
    long count = sizeof header;
    err = GetEOF(ref, &length);
    if (!err)
        err = FSRead(ref, &count, header);
    if (!err && (count != (long)sizeof header || memcmp(header, "Joy!peffpwpc", 12) ||
                 pef_word(header + 12) != 1))
        err = paramErr;
    Boolean code = false;
    if (!err) {
        const unsigned sections = (unsigned)header[32] << 8 | header[33];
        const UInt32 table_end = sizeof header + sections * 28u;
        if (!sections || table_end > (UInt32)length)
            err = paramErr;
        for (unsigned i = 0; !err && i < sections; ++i) {
            unsigned char section[28];
            count = sizeof section;
            err = FSRead(ref, &count, section);
            if (!err && count != (long)sizeof section)
                err = paramErr;
            if (err)
                break;
            const UInt32 packed = pef_word(section + 16);
            const UInt32 offset = pef_word(section + 20);
            if (packed && (offset < table_end || offset > (UInt32)length || packed > (UInt32)length - offset))
                err = paramErr;
            code |= section[24] == 0 && packed != 0;
        }
    }
    OSErr close_error = FSClose(ref);
    if (err || close_error || !code)
        return err ? err : (close_error ? close_error : paramErr);

    const short previous = CurResFile();
    ref = FSpOpenResFile(file, fsRdPerm);
    if (ref == -1)
        return paramErr;
    UseResFile(ref);
    Handle fragments = Get1Resource('cfrg', 0);
    Boolean has_fragment = false;
    if (fragments && *fragments) {
        const long size = GetHandleSize(fragments);
        if (size >= 76) {
            const UInt32 members = pef_word((const unsigned char *)*fragments + 28);
            has_fragment = members != 0 && members <= (UInt32)(size - 32) / 44;
        }
    }
    CloseResFile(ref);
    UseResFile(previous);
    return has_fragment ? noErr : paramErr;
}

static OSErr identify_library(FSSpec *file, LibraryKind *kind)
{
    Boolean data_matches, resource_matches;
    OSErr err = compare_fork(file, false, kFragment, sizeof kFragment, &data_matches);
    if (!err)
        err = compare_fork(file, true, kResourceFork, sizeof kResourceFork, &resource_matches);
    if (err)
        return err;
    // A half-written hosted library must never be treated as an Apple backup.
    if (data_matches != resource_matches)
        return paramErr;
    if (data_matches) {
        *kind = kHostedLibrary;
        return noErr;
    }

    err = check_classic_library(file);
    if (!err)
        *kind = kAppleLibrary;
    return err;
}

#ifndef OPENGL_FIXTURE_RESTORE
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
    if (!err)
        err = SetEOF(ref, size);
    OSErr close_error = FSClose(ref);
    return err ? err : close_error;
}

static OSErr stage_hosted_library(short volume, long folder)
{
    // Only the helper's private scratch name may contain a partial write.
    // Once verified, rename it to the exchange name and flush before swapping.
    FSSpec stage;
    OSErr err = FSMakeFSSpec(volume, folder, "\pOpenGL Staging", &stage);
    if (err == fnfErr) {
        err = FSpCreate(&stage, 'NSGL', 'shlb', smSystemScript);
    } else if (!err) {
        FInfo info;
        err = FSpGetFInfo(&stage, &info);
        if (!err && (info.fdCreator != 'NSGL' || info.fdType != 'shlb'))
            err = dupFNErr;
    }
    if (!err)
        err = write_fork(&stage, false, kFragment, sizeof kFragment);
    if (!err)
        err = write_fork(&stage, true, kResourceFork, sizeof kResourceFork);
    LibraryKind staged;
    if (!err)
        err = identify_library(&stage, &staged);
    if (!err && staged != kHostedLibrary)
        err = paramErr;
    if (!err)
        err = FSpRename(&stage, "\pOpenGLLibrary");
    return err ? err : FlushVol(NULL, volume);
}
#endif

static OSErr get_backup_folder(FSSpec *dir, long *folder)
{
    CInfoPBRec catalog = {0};
    catalog.dirInfo.ioNamePtr = dir->name;
    catalog.dirInfo.ioVRefNum = dir->vRefNum;
    catalog.dirInfo.ioDrDirID = dir->parID;
    OSErr err = PBGetCatInfoSync(&catalog);
    if (err || !(catalog.hFileInfo.ioFlAttrib & kCatalogDirectory))
        return err ? err : dirNFErr;
    *folder = catalog.dirInfo.ioDrDirID;
    return noErr;
}

static OSErr exchange_library(TbLog *log)
{
#ifdef OPENGL_FIXTURE_RESTORE
    const LibraryKind desired = kAppleLibrary;
#else
    const LibraryKind desired = kHostedLibrary;
#endif
    short extension_volume, system_volume;
    long extension_folder, system_folder, backup_folder;
    OSErr err = FindFolder(kSystemDisk, kExtensionFolderType, false,
                           &extension_volume, &extension_folder);
    if (!err)
        err = FindFolder(kSystemDisk, kSystemFolderType, false, &system_volume, &system_folder);
    if (err || extension_volume != system_volume)
        return err ? err : paramErr;
    FSSpec active, dir, backup;
    err = FSMakeFSSpec(extension_volume, extension_folder, "\pOpenGLLibrary", &active);
    LibraryKind active_kind;
    if (!err)
        err = identify_library(&active, &active_kind);
    if (err)
        return err;
    tb_log_line(log, "active-library=%s", active_kind == kHostedLibrary ? "hosted" : "apple");
#ifdef OPENGL_FIXTURE_RESTORE
    if (active_kind == kHostedLibrary)
        tb_log_line(log, "active-hosted-forks=0");
#endif

    err = FSMakeFSSpec(system_volume, system_folder, "\pOpenGL Spike Backup", &dir);
    if (err == fnfErr && active_kind == kAppleLibrary) {
#ifdef OPENGL_FIXTURE_RESTORE
        tb_log_line(log, "exchange-forks=unchanged");
        return FlushVol(NULL, system_volume);
#else
        err = FSpDirCreate(&dir, smSystemScript, &backup_folder);
#endif
    } else if (!err) {
        err = get_backup_folder(&dir, &backup_folder);
    }
    if (err)
        return err;

    err = FSMakeFSSpec(system_volume, backup_folder, "\pOpenGLLibrary", &backup);
    if (err == fnfErr && active_kind == kAppleLibrary) {
#ifdef OPENGL_FIXTURE_RESTORE
        tb_log_line(log, "exchange-forks=unchanged");
        return FlushVol(NULL, system_volume);
#else
        err = stage_hosted_library(system_volume, backup_folder);
        tb_log_line(log, "stage-forks=%d", err);
        if (!err)
            err = FSMakeFSSpec(system_volume, backup_folder, "\pOpenGLLibrary", &backup);
#endif
    }
    LibraryKind backup_kind;
    if (!err)
        err = identify_library(&backup, &backup_kind);
    if (err)
        return err;
    // Exchange only a complementary pair. A completed exchange is recognizable
    // even if the earlier process exited before writing its completion receipt.
    if (active_kind == backup_kind)
        return paramErr;
#ifdef OPENGL_FIXTURE_STAGE_ONLY
    tb_log_line(log, "exchange-forks=staged");
    return FlushVol(NULL, system_volume);
#endif
    if (active_kind == desired) {
        tb_log_line(log, "exchange-forks=unchanged");
        return FlushVol(NULL, system_volume);
    }
    err = FSpExchangeFiles(&backup, &active);
    tb_log_line(log, "exchange-forks=%d", err);
    return err ? err : FlushVol(NULL, system_volume);
}

// An optical setup disc is read-only. Keep its result on the startup disk
// beside the backup, while the regression app can still use writable TestOut.
static Boolean open_system_journal(TbLog *log, ConstStr255Param name)
{
    short volume;
    long folder;
    OSErr err = FindFolder(kSystemDisk, kSystemFolderType, false, &volume, &folder);
    FSSpec file;
    if (!err)
        err = FSMakeFSSpec(volume, folder, name, &file);
    if (err == fnfErr) {
        err = FSpCreate(&file, 'NSGL', 'TEXT', smSystemScript);
    } else if (!err) {
        FInfo info;
        err = FSpGetFInfo(&file, &info);
        if (!err && (info.fdCreator != 'NSGL' || info.fdType != 'TEXT'))
            err = dupFNErr;
    }
    memset(log, 0, sizeof *log);
    if (err || FSpOpenDF(&file, fsWrPerm, &log->refnum))
        return false;
    if (SetEOF(log->refnum, 0)) {
        (void)FSClose(log->refnum);
        return false;
    }
    log->vrefnum = volume;
    log->flush_interval = 1;
    log->open = true;
    return true;
}

int main(void)
{
#ifdef OPENGL_FIXTURE_RESTORE
    const char *journal_name = "opengl_restore.txt";
    const char *action = "restore";
    ConstStr255Param system_journal = "\pHosted OpenGL Restore Log";
#elif defined(OPENGL_FIXTURE_STAGE_ONLY)
    const char *journal_name = "opengl_stage.txt";
    const char *action = "stage";
    ConstStr255Param system_journal = "\pHosted OpenGL Stage Log";
#else
    const char *journal_name = "opengl_install.txt";
    const char *action = "install";
    ConstStr255Param system_journal = "\pHosted OpenGL Install Log";
#endif
#ifdef OPENGL_FIXTURE_SETUP_DISC
    const Boolean test = false;
#else
    short test_volume;
    const Boolean test = tb_find_named_volume("TestOut", &test_volume);
#endif
    if (!test)
        gt_init_toolbox();
    TbLog journal;
    if (!(test ? tb_log_open(&journal, journal_name, 1) : open_system_journal(&journal, system_journal))) {
        if (!test)
            gt_alert(kAlertStopAlert, "\pCould not open the setup log.",
                     "\pThe Mac's startup disk must be writable.");
        return 1;
    }
    const OSErr result = exchange_library(&journal);
    tb_log_line(&journal, "%s=%d", action, result);
    tb_log_close(&journal);
    if (!test && result) {
        Str255 explanation;
        char detail[130];
        snprintf(detail, sizeof detail, "See the Hosted OpenGL log in the System Folder. Mac OS error %d.", result);
        gt_cstr_to_pstr(detail, explanation);
        gt_alert(kAlertStopAlert, "\pHosted OpenGL setup stopped.", explanation);
    } else if (!test) {
#ifdef OPENGL_FIXTURE_RESTORE
        gt_alert(kAlertNoteAlert, "\pApple OpenGL is active on disk.",
                 "\pShut down this Mac, eject the setup disc, and set Hosted OpenGL Preview to Off.");
#else
        gt_alert(kAlertNoteAlert, "\pHosted OpenGL has been prepared.",
                 "\pShut down this Mac, eject the setup disc, and set Hosted OpenGL Preview to On.");
#endif
    }
    return result != noErr;
}
