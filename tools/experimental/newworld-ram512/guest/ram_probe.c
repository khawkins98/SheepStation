/* Guest-native allocation/data-integrity witness, not an emulator state poke.
 * A fresh per-run token is ordinary input beside the application. The host
 * accepts its receipt only after authentic shutdown and exact clone custody.
 */
#include <Types.h>
#include <Memory.h>
#include <Files.h>
#include <Processes.h>
#include <Gestalt.h>
#include <Events.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BYTES (288UL * 1024UL * 1024UL)
#define TOKEN_NAME "\pRAM Probe Token"
#define RECEIPT_NAME "\pRAM Probe Receipt"
typedef char word_must_be_32_bits[(sizeof(unsigned long) == 4) ? 1 : -1];

static OSErr sibling(const FSSpec *app, ConstStr255Param name, FSSpec *out)
{
    OSErr err = FSMakeFSSpec(app->vRefNum, app->parID, name, out);
    return err == fnfErr ? noErr : err;
}

static void cooperate(void)
{
    EventRecord event;
    /* Ordinary cooperative scheduling keeps the guest responsive and lets the
     * host observe the probe's real foreground process. No test data changes. */
    (void)WaitNextEvent(0, &event, 0, NULL);
}

static unsigned long pattern(unsigned long index, unsigned long seed)
{
    /* Full-width index mixing makes different pages/segments carry different
     * words. A periodic byte pattern could accidentally bless aliased pages. */
    unsigned long x = index ^ seed;
    x ^= x >> 16;
    x *= 0x7feb352dUL;
    x ^= x >> 15;
    x *= 0x846ca68bUL;
    return x ^ (x >> 16);
}

int main(void)
{
    ProcessSerialNumber psn;
    ProcessInfoRec info;
    FSSpec app, tokenSpec, receiptSpec;
    OSErr err, memoryErr = (OSErr)-32768, closeErr = (OSErr)-32768;
    short ref = -1;
    long count, physical = 0;
    unsigned long base = 0, end = 0, i, written = 0, checked = 0;
    unsigned long expectedHash = 2166136261UL, observedHash = 2166136261UL;
    unsigned long mismatches = 0, firstBad = 0, seed;
    volatile unsigned long *block = NULL;
    char nonce[17] = "", seedText[9], line[768];
    const char *stage = "process";
    int pass = 0;

    err = GetCurrentProcess(&psn);
    if (err != noErr) return 2;
    memset(&info, 0, sizeof info);
    info.processInfoLength = sizeof info;
    info.processAppSpec = &app;
    err = GetProcessInformation(&psn, &info);
    if (err != noErr) return 2;
    stage = "token";
    err = sibling(&app, TOKEN_NAME, &tokenSpec);
    if (err != noErr) goto receipt;
    err = FSpOpenDF(&tokenSpec, fsRdPerm, &ref);
    if (err != noErr) goto receipt;
    count = 16;
    err = FSRead(ref, &count, nonce);
    closeErr = FSClose(ref);
    if (err != noErr || closeErr != noErr || count != 16) goto receipt;
    nonce[16] = 0;
    for (i = 0; i < 16; ++i)
        if (!nonce[i] || !strchr("0123456789abcdef", nonce[i])) goto receipt;
    memcpy(seedText, nonce, 8);
    seedText[8] = 0;
    seed = strtoul(seedText, NULL, 16);
    (void)Gestalt(gestaltPhysicalRAMSize, &physical);

    cooperate();
    stage = "allocate";
    block = (volatile unsigned long *)NewPtr((Size)BYTES);
    memoryErr = MemError();
    if (!block || memoryErr != noErr) goto receipt;
    base = (unsigned long)block;
    end = base + BYTES;
    stage = "range";
    if (end < base || end <= 0x10000000UL || end > 0x20000000UL ||
        GetPtrSize((Ptr)block) != (Size)BYTES) goto receipt;

    stage = "write";
    for (i = 0; i < BYTES / 4; ++i) {
        block[i] = pattern(i, seed);
        ++written;
        if ((i & 0xfffffUL) == 0) cooperate();
    }
    stage = "verify";
    /* Reverse verification follows the complete write pass. If high pages
     * alias lower ones, later stores have already destroyed their patterns. */
    for (i = BYTES / 4; i != 0; ) {
        unsigned long expected, observed;
        --i;
        expected = pattern(i, seed);
        observed = block[i];
        expectedHash = (expectedHash ^ expected) * 16777619UL;
        observedHash = (observedHash ^ observed) * 16777619UL;
        if (expected != observed) {
            if (!mismatches) firstBad = i;
            ++mismatches;
        }
        ++checked;
        if ((i & 0xfffffUL) == 0) cooperate();
    }
    pass = written == BYTES / 4 && checked == BYTES / 4 &&
           !mismatches && expectedHash == observedHash;
    if (pass) stage = "complete";

receipt:
    if (block) DisposePtr((Ptr)block);
    err = sibling(&app, RECEIPT_NAME, &receiptSpec);
    if (err != noErr) return 2;
    err = FSpDelete(&receiptSpec);
    if (err != noErr && err != fnfErr) return 2;
    err = FSpCreate(&receiptSpec, 'NSHP', 'TEXT', smSystemScript);
    if (err != noErr) return 2;
    err = FSpOpenDF(&receiptSpec, fsWrPerm, &ref);
    if (err != noErr) return 2;
    sprintf(line, "RAM512v1 nonce=%s verdict=%s stage=%s bytes=%lu base=%08lx end=%08lx "
        "written=%lu checked=%lu mismatches=%lu first_bad=%lu expected=%08lx observed=%08lx "
        "mem_err=%d physical=%08lx\r", nonce, pass ? "PASS" : "FAIL", stage,
        BYTES, base, end, written, checked, mismatches, firstBad, expectedHash,
        observedHash, memoryErr, (unsigned long)physical);
    count = (long)strlen(line);
    err = FSWrite(ref, &count, line);
    closeErr = FSClose(ref);
    return pass && err == noErr && closeErr == noErr && count == (long)strlen(line) ? 0 : 1;
}
