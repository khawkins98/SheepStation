"""Inject File Manager failures in the Guest Tools extension publisher."""

from pathlib import Path
import subprocess
import tempfile
import unittest


HARNESS = r"""
#include <assert.h>
#include <stdbool.h>
#include <string.h>

typedef short OSErr;
typedef bool Boolean;
typedef struct { short vRefNum; long parID; unsigned char name[64]; } FSSpec;
typedef struct { unsigned fdType, fdCreator, fdFlags; } FInfo;
typedef struct { struct { short ioVRefNum; long ioDirID; unsigned char *ioNamePtr;
                           int ioFlAttrib; FInfo ioFlFndrInfo; } hFileInfo; } CInfoPBRec;
typedef struct { short ioVRefNum; long ioDirID, ioNewDirID; unsigned char *ioNamePtr; } CMovePBRec;
enum { noErr, dupFNErr, eofErr, ioErr, paramErr, smSystemScript, fsRdPerm, fsWrPerm,
       kTemporaryFolderType, source, extensions, temporary };
enum Failure { OK, Unrelated, Replaced, Collision, Write, Short, Empty, Close, Exchange, Move };
static enum Failure fault;
static bool staged, published;
static int opened;

static OSErr PBGetCatInfoSync(CInfoPBRec *pb) {
    bool target = pb->hFileInfo.ioDirID == extensions;
    pb->hFileInfo.ioDirID = target && fault == Replaced ? 57 : 42;
    pb->hFileInfo.ioFlFndrInfo.fdType = target && fault == Unrelated ? 'TEXT' : 'INIT';
    pb->hFileInfo.ioFlFndrInfo.fdCreator = 'NSGT';
    return noErr;
}
static OSErr FindFolder(short disk, int kind, bool create, short *vol, long *dir) {
    *vol = disk;
    *dir = temporary;
    return noErr;
}
static OSErr FSpCreate(FSSpec *file, unsigned creator, unsigned type, int script) {
    assert(file->parID == temporary && creator == 'NSGT' && type == 'INIT');
    if (fault == Collision) return dupFNErr;
    staged = true;
    return noErr;
}
static OSErr FSpOpenDF(FSSpec *file, int mode, short *ref) {
    assert(file->parID == (mode == fsRdPerm ? source : temporary));
    ++opened;
    *ref = mode == fsRdPerm ? 1 : 2;
    return noErr;
}
static OSErr FSpOpenRF(FSSpec *file, int mode, short *ref) {
    FSpOpenDF(file, mode, ref);
    *ref += 2;
    return noErr;
}
static OSErr GetEOF(short ref, long *len) {
    *len = ref == 3 && fault == Empty ? 0 : 5000;
    return noErr;
}
static OSErr FSRead(short ref, long *len, char *buf) {
    memset(buf, ref, *len);
    return noErr;
}
static OSErr FSWrite(short ref, long *len, char *buf) {
    assert(buf[0] == ref - 1);
    if (ref == 4 && fault == Short) --*len;
    return ref == 4 && fault == Write ? ioErr : noErr;
}
static OSErr FSClose(short ref) {
    --opened;
    return ref == 4 && fault == Close ? ioErr : noErr;
}
static OSErr FSpExchangeFiles(FSSpec *a, FSSpec *b) {
    assert(staged && !opened && a->parID == temporary && b->parID == extensions);
    if (fault == Exchange) return ioErr;
    published = true;
    return noErr;
}
static OSErr PBCatMoveSync(CMovePBRec *pb) {
    assert(staged && !opened && pb->ioDirID == temporary && pb->ioNewDirID == extensions);
    if (fault == Move) return dupFNErr;
    staged = false;
    published = true;
    return noErr;
}
static OSErr FSpDelete(FSSpec *file) {
    assert(staged && file->parID == temporary);
    staged = false;
    return noErr;
}

#include "extension_copy.h"

int main(void) {
    FSSpec src = {1, source}, dst = {2, extensions};
    for (fault = OK; fault <= Move; ++fault) {
        published = false;
        int err = copy_extension_forks(&src, &dst, fault == Move ? 0 : 42);
        assert((err == noErr) == (fault == OK));
        assert(published == (fault == OK) && !staged && !opened);
    }
    fault = OK;
    published = false;
    assert(copy_extension_forks(&src, &dst, 0) == noErr);
    assert(published && !staged && !opened);
}
"""


class ExtensionCopyTest(unittest.TestCase):
    def test_only_publish_complete_copies(self):
        launcher = Path(__file__).resolve().parents[1] / "guest-tools-launcher"
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "copy-test"
            subprocess.run(
                ["cc", "-std=c11", "-Wno-multichar", "-I", launcher, "-x", "c", "-", "-o", binary],
                input=HARNESS, text=True, check=True, timeout=60,
            )
            subprocess.run([binary], check=True, timeout=30)


if __name__ == "__main__":
    unittest.main()
