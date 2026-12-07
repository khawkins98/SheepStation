/*
 * Guest-native Classic Mac OS 9.1+ File Mapping conformance probe.
 *
 * The File Mapping subset is audited against Apple TN2011; see the local
 * compatibility header for provenance and compile-time ABI checks.
 */
#include <Types.h>
#include <Files.h>
#include <Gestalt.h>
#include <Processes.h>
#include "tn2011_file_mapping.h"
#include <stdio.h>
#include <string.h>

#define UNATTEMPTED ((OSErr)-32768)
#define FIXTURE_NAME "\pFile Mapping Probe Data"
#define RECEIPT_NAME "\pFile Mapping Probe Receipt"
#define IO_CHUNK 1024

/* Gestalt.h in Retro68's multiversal interfaces names the selectors but not
 * these result bits.  `flmp` bit 0 says the File Mapping API is installed;
 * `vm  ` bit 0 says VM is present and bit 3 says File Mapping is enabled.
 * Check all three before calling an imported File Mapping routine: on a VM-off
 * system the unavailable import can raise a modal instead of returning OSErr,
 * which would prevent the fail-closed FMAP1 receipt from being written. */
#define FILE_MAPPING_API_PRESENT 0x00000001L
#define VM_PRESENT               0x00000001L
#define VM_FILE_MAPPING_ENABLED  0x00000008L

typedef struct Results {
    OSErr processErr, pageErr, flmpErr, vmErr;
    OSErr deleteDataErr, createErr, openWriteErr, writeErr, closeWriteErr;
    OSErr mappedOpenErr, mapErr, unmapErr, mappedCloseErr;
    OSErr reopenErr, readErr, closeReadErr, receiptErr;
    long page, flmpRaw, vmRaw;
    unsigned long expectedLength, viewLength;
    unsigned long expectedHash, mappedHash, ordinaryHash;
    unsigned char boundary[7];
    int boundaryOK;
    const char *stage;
    int pass;
} Results;

static unsigned char pattern(unsigned long i)
{
    return (unsigned char)(((i * 131UL) + 17UL) & 0xffUL);
}

static unsigned long fnvByte(unsigned long hash, unsigned char value)
{
    return (hash ^ value) * 16777619UL;
}

static void initResults(Results *r)
{
    memset(r, 0, sizeof(*r));
    r->processErr = r->pageErr = r->flmpErr = r->vmErr = UNATTEMPTED;
    r->deleteDataErr = r->createErr = r->openWriteErr = UNATTEMPTED;
    r->writeErr = r->closeWriteErr = r->mappedOpenErr = UNATTEMPTED;
    r->mapErr = r->unmapErr = r->mappedCloseErr = UNATTEMPTED;
    r->reopenErr = r->readErr = r->closeReadErr = UNATTEMPTED;
    r->receiptErr = UNATTEMPTED;
    r->stage = "start";
}

static OSErr appSpec(FSSpec *spec)
{
    ProcessSerialNumber psn;
    ProcessInfoRec info;
    OSErr err = GetCurrentProcess(&psn);
    if (err != noErr) return err;
    memset(&info, 0, sizeof(info));
    info.processInfoLength = sizeof(info);
    info.processAppSpec = spec;
    return GetProcessInformation(&psn, &info);
}

static OSErr siblingSpec(const FSSpec *app, ConstStr255Param name, FSSpec *out)
{
    OSErr err = FSMakeFSSpec(app->vRefNum, app->parID, name, out);
    return (err == fnfErr) ? noErr : err;
}

static OSErr writeFixture(FSSpec *spec, unsigned long length,
                          unsigned long *expectedHash, Results *r)
{
    unsigned char buf[IO_CHUNK];
    unsigned long offset = 0, hash = 2166136261UL;
    short refnum = -1;
    OSErr err;

    r->deleteDataErr = FSpDelete(spec);
    if (r->deleteDataErr != noErr && r->deleteDataErr != fnfErr)
        return r->deleteDataErr;
    r->createErr = FSpCreate(spec, 'NSHP', 'BINA', smSystemScript);
    if (r->createErr != noErr) return r->createErr;
    r->openWriteErr = FSpOpenDF(spec, fsWrPerm, &refnum);
    if (r->openWriteErr != noErr) return r->openWriteErr;

    r->writeErr = noErr;
    while (offset < length) {
        long count = (long)((length - offset > IO_CHUNK) ? IO_CHUNK : length - offset);
        long i;
        for (i = 0; i < count; ++i) {
            buf[i] = pattern(offset + (unsigned long)i);
            hash = fnvByte(hash, buf[i]);
        }
        err = FSWrite(refnum, &count, buf);
        if (err != noErr || count <= 0) {
            r->writeErr = (err != noErr) ? err : ioErr;
            break;
        }
        offset += (unsigned long)count;
    }
    r->closeWriteErr = FSClose(refnum);
    *expectedHash = hash;
    if (r->writeErr != noErr) return r->writeErr;
    return r->closeWriteErr;
}

static OSErr ordinaryHash(FSSpec *spec, unsigned long length,
                          unsigned long *hashOut, Results *r)
{
    unsigned char buf[IO_CHUNK];
    unsigned long done = 0, hash = 2166136261UL;
    short refnum = -1;
    OSErr err;
    r->reopenErr = FSpOpenDF(spec, fsRdPerm, &refnum);
    if (r->reopenErr != noErr) return r->reopenErr;
    r->readErr = noErr;
    while (done < length) {
        long count = (long)((length - done > IO_CHUNK) ? IO_CHUNK : length - done);
        long requested = count, i;
        err = FSRead(refnum, &count, buf);
        if ((err != noErr && err != eofErr) || count != requested) {
            r->readErr = (err != noErr) ? err : eofErr;
            break;
        }
        for (i = 0; i < count; ++i) hash = fnvByte(hash, buf[i]);
        done += (unsigned long)count;
    }
    r->closeReadErr = FSClose(refnum);
    *hashOut = hash;
    if (r->readErr != noErr) return r->readErr;
    return r->closeReadErr;
}

static OSErr writeReceipt(const FSSpec *app, Results *r)
{
    FSSpec spec;
    short refnum = -1;
    char line[2048];
    long count;
    OSErr err, deleteErr;

    err = siblingSpec(app, RECEIPT_NAME, &spec);
    if (err != noErr) return err;
    deleteErr = FSpDelete(&spec);
    if (deleteErr != noErr && deleteErr != fnfErr) return deleteErr;
    err = FSpCreate(&spec, 'NSHP', 'TEXT', smSystemScript);
    if (err != noErr) return err;
    err = FSpOpenDF(&spec, fsWrPerm, &refnum);
    if (err != noErr) return err;

    sprintf(line,
      "FMAP1 verdict=%s stage=%s process=%d page_err=%d flmp_err=%d vm_err=%d "
      "page=%ld flmp_raw=%08lx vm_raw=%08lx expected_len=%lu view_len=%lu "
      "delete_data=%d create=%d open_write=%d write=%d close_write=%d "
      "mapped_open=%d map=%d unmap=%d mapped_close=%d reopen=%d read=%d close_read=%d "
      "boundary=%02x,%02x,%02x,%02x,%02x,%02x,%02x boundary_ok=%d "
      "expected_hash=%08lx mapped_hash=%08lx ordinary_hash=%08lx\r",
      r->pass ? "PASS" : "FAIL", r->stage,
      r->processErr, r->pageErr, r->flmpErr, r->vmErr,
      r->page, r->flmpRaw, r->vmRaw, r->expectedLength, r->viewLength,
      r->deleteDataErr, r->createErr, r->openWriteErr, r->writeErr,
      r->closeWriteErr, r->mappedOpenErr, r->mapErr, r->unmapErr,
      r->mappedCloseErr, r->reopenErr, r->readErr, r->closeReadErr,
      r->boundary[0], r->boundary[1], r->boundary[2], r->boundary[3],
      r->boundary[4], r->boundary[5], r->boundary[6], r->boundaryOK,
      r->expectedHash, r->mappedHash, r->ordinaryHash);
    count = (long)strlen(line);
    err = FSWrite(refnum, &count, line);
    if (err == noErr) err = FSClose(refnum); else (void)FSClose(refnum);
    return err;
}

int main(void)
{
    Results r;
    FSSpec app, fixture;
    BackingFileID backing = NULL;
    FileViewID view = NULL;
    LogicalAddress base = NULL;
    ByteCount viewLength = 0;
    unsigned long offsets[7], i;
    OSErr err;

    initResults(&r);
    r.processErr = appSpec(&app);
    if (r.processErr != noErr) { r.stage = "process"; return 1; }

    r.pageErr = Gestalt(gestaltLogicalPageSize, &r.page);
    r.flmpErr = Gestalt(gestaltFileMappingAttr, &r.flmpRaw);
    r.vmErr = Gestalt(gestaltVMAttr, &r.vmRaw);

    /* These stages deliberately precede fixture creation as well as every File
     * Mapping import.  A FAIL receipt records the guest's organic Gestalt answer;
     * it does not substitute a capability or treat absence as API success. */
    if (r.flmpErr != noErr) { r.stage = "flmp_gestalt"; goto receipt; }
    if ((r.flmpRaw & FILE_MAPPING_API_PRESENT) == 0) {
        r.stage = "file_mapping_api_absent"; goto receipt;
    }
    if (r.vmErr != noErr) { r.stage = "vm_gestalt"; goto receipt; }
    if ((r.vmRaw & VM_PRESENT) == 0) {
        r.stage = "vm_absent"; goto receipt;
    }
    if ((r.vmRaw & VM_FILE_MAPPING_ENABLED) == 0) {
        r.stage = "file_mapping_off"; goto receipt;
    }
    if (r.pageErr != noErr || r.page < 512 || r.page > 1048576L) {
        r.stage = "page"; goto receipt;
    }
    r.expectedLength = (unsigned long)r.page * 3UL;
    if (r.expectedLength / 3UL != (unsigned long)r.page) {
        r.stage = "length"; goto receipt;
    }
    err = siblingSpec(&app, FIXTURE_NAME, &fixture);
    if (err != noErr) { r.createErr = err; r.stage = "fixture_spec"; goto receipt; }
    err = writeFixture(&fixture, r.expectedLength, &r.expectedHash, &r);
    if (err != noErr) { r.stage = "fixture_write"; goto receipt; }

    r.mappedOpenErr = FSpOpenMappedFile(&fixture, false,
                                        kCanReadMappedFile, &backing);
    if (r.mappedOpenErr != noErr) { r.stage = "mapped_open"; goto receipt; }
    r.mapErr = MapFileView(backing, NULL, kMapEntireFork,
                           kFileViewAccessReadOnly, 0, kNilOptions,
                           &base, &viewLength, &view);
    r.viewLength = (unsigned long)viewLength;
    if (r.mapErr != noErr) { r.stage = "map"; goto close_backing; }
    if (r.viewLength != r.expectedLength || base == NULL) {
        r.stage = "view_length"; goto unmap;
    }

    offsets[0] = 0; offsets[1] = (unsigned long)r.page - 1;
    offsets[2] = (unsigned long)r.page; offsets[3] = (unsigned long)r.page + 1;
    offsets[4] = 2UL * (unsigned long)r.page - 1;
    offsets[5] = 2UL * (unsigned long)r.page;
    offsets[6] = r.expectedLength - 1;
    r.boundaryOK = 1;
    for (i = 0; i < 7; ++i) {
        r.boundary[i] = ((volatile unsigned char *)base)[offsets[i]];
        if (r.boundary[i] != pattern(offsets[i])) r.boundaryOK = 0;
    }
    r.mappedHash = 2166136261UL;
    for (i = 0; i < r.viewLength; ++i)
        r.mappedHash = fnvByte(r.mappedHash, ((volatile unsigned char *)base)[i]);
    if (!r.boundaryOK) r.stage = "boundary";
    else if (r.mappedHash != r.expectedHash) r.stage = "mapped_hash";

unmap:
    r.unmapErr = UnmapFileView(view);
    view = NULL;
    /* stage attributes the first operational failure, not the last cleanup
     * error.  Continue cleanup and ordinary reads and retain their raw statuses
     * so a later failure stays visible without hiding the original cause.
     * "start" here means no earlier check failed; it is not a PASS verdict. */
    if (r.unmapErr != noErr && strcmp(r.stage, "start") == 0)
        r.stage = "unmap";
close_backing:
    r.mappedCloseErr = CloseMappedFile(backing);
    backing = NULL;
    if (r.mappedCloseErr != noErr && strcmp(r.stage, "start") == 0)
        r.stage = "mapped_close";

    err = ordinaryHash(&fixture, r.expectedLength, &r.ordinaryHash, &r);
    if (strcmp(r.stage, "start") == 0) {
        if (err != noErr) r.stage = "ordinary_read";
        else if (r.ordinaryHash != r.expectedHash) r.stage = "ordinary_hash";
    }

    r.pass = r.mapErr == noErr && r.viewLength == r.expectedLength &&
             r.boundaryOK && r.mappedHash == r.expectedHash &&
             r.unmapErr == noErr && r.mappedCloseErr == noErr &&
             r.reopenErr == noErr && r.readErr == noErr &&
             r.closeReadErr == noErr && r.ordinaryHash == r.expectedHash;
    if (r.pass) r.stage = "complete";

receipt:
    r.receiptErr = writeReceipt(&app, &r);
    return (r.pass && r.receiptErr == noErr) ? 0 : 1;
}
