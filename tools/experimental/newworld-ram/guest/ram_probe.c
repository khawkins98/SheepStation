/* Ordinary guest-native RAM integrity witness. No emulator state writes.
 * The input contract is exact, bounded and distinct from the eventual receipt.
 * A receipt alone cannot establish process completion or its own final close.
 */
#include <Types.h>
#include <Memory.h>
#include <Files.h>
#include <Processes.h>
#include <Gestalt.h>
#include <Events.h>
#include <OSUtils.h>
#include <stdio.h>
#include <string.h>

#define INPUT_NAME "\pRAM Probe Input"
#define RECEIPT_NAME "\pRAM Probe Receipt"
#define MAX_CAPACITY 0x40000000UL
#define MIN_CAPACITY 0x01000000UL
#define INPUT_LIMIT 255
#define STAGING_TICKS 300UL

typedef char word_must_be_32_bits[(sizeof(unsigned long) == 4) ? 1 : -1];

static OSErr sibling(const FSSpec *app, ConstStr255Param name, FSSpec *out)
{
    OSErr err = FSMakeFSSpec(app->vRefNum, app->parID, name, out);
    return err == fnfErr ? noErr : err;
}

static void cooperate(void)
{
    EventRecord event;
    (void)WaitNextEvent(0, &event, 0, NULL);
}

static UInt32 stage_before_allocation(void)
{
    EventRecord event;
    UInt32 began = TickCount();
    UInt32 elapsed;
    /* A fast successful probe can finish between complete host censuses. Give
     * the ordinary Process Manager a shared pre-allocation cooperative window,
     * on every capacity/control arm. This does not guarantee host observation.
     * UInt32 subtraction preserves elapsed ticks across TickCount wrap; record
     * the actual delta, never a constant or an application operation timing. */
    do {
        (void)WaitNextEvent(0, &event, 1, NULL);
        elapsed = (UInt32)(TickCount() - began);
    } while (elapsed < STAGING_TICKS);
    return elapsed;
}

static int literal(const char **cursor, const char *value)
{
    size_t n = strlen(value);
    if (strncmp(*cursor, value, n)) return 0;
    *cursor += n;
    return 1;
}

static int hexword(const char **cursor, unsigned long *value)
{
    unsigned long n = 0;
    int i;
    for (i = 0; i < 8; ++i) {
        unsigned char c = (unsigned char)(*cursor)[i];
        unsigned long digit;
        if (c >= '0' && c <= '9') digit = c - '0';
        else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
        else return 0;
        n = (n << 4) | digit;
    }
    *cursor += 8;
    *value = n;
    return 1;
}

static int decimal(const char **cursor, unsigned long *value)
{
    const char *p = *cursor;
    unsigned long n = 0;
    if (*p < '0' || *p > '9') return 0;
    if (*p == '0' && p[1] >= '0' && p[1] <= '9') return 0;
    while (*p >= '0' && *p <= '9') {
        unsigned long digit = (unsigned long)(*p - '0');
        if (n > (MAX_CAPACITY - digit) / 10) return 0;
        n = n * 10 + digit;
        ++p;
    }
    *cursor = p;
    *value = n;
    return 1;
}

static int parse_input(const char *text, long length, char nonce[17],
    unsigned long *physical, unsigned long *bytes, unsigned long *min_end,
    unsigned long *seed)
{
    const char *p = text;
    unsigned long unused;
    int i;
    if (length <= 0 || length > INPUT_LIMIT ||
        (long)strlen(text) != length || !literal(&p, "RAMINPUTv2 nonce=")) return 0;
    /* Require exactly sixteen lowercase hex characters, then the next field. */
    for (i = 0; i < 16; ++i)
        if (!p[i] || !strchr("0123456789abcdef", p[i])) return 0;
    memcpy(nonce, p, 16);
    nonce[16] = 0;
    if (!hexword(&p, seed) || !hexword(&p, &unused) ||
        !literal(&p, " physical=") || !hexword(&p, physical) ||
        !literal(&p, " bytes=") || !decimal(&p, bytes) ||
        !literal(&p, " min_end=") || !hexword(&p, min_end)) return 0;
    /* One CR, LF or CRLF terminator; extra bytes/fields/lines refuse. */
    if (*p == '\r') { ++p; if (*p == '\n') ++p; }
    else if (*p == '\n') ++p;
    else return 0;
    if (p != text + length || *p) return 0;
    return *physical >= MIN_CAPACITY && *physical <= MAX_CAPACITY &&
        !(*physical & 0xfffUL) && *bytes && !(*bytes & 0xfffUL) &&
        *bytes <= *physical && *min_end >= 0x3000UL &&
        !(*min_end & 0xfffUL) && *min_end <= *physical;
}

static unsigned long pattern(unsigned long index, unsigned long seed)
{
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
    FSSpec app, inputSpec, receiptSpec;
    OSErr err, inputErr = (OSErr)-50, gestaltErr = (OSErr)-32768;
    OSErr memoryErr = (OSErr)-32768, sizeErr = (OSErr)-32768;
    OSErr freeErr = (OSErr)-32768, closeErr;
    short ref = -1;
    long count, inputLength = 0, physical = 0, allocationSize = 0;
    unsigned long requestedPhysical = 0, bytes = 0, minEnd = 0, seed = 0;
    unsigned long base = 0, end = 0, i, written = 0, checked = 0;
    unsigned long expectedHash = 2166136261UL, observedHash = 2166136261UL;
    unsigned long mismatches = 0, firstBad = 0;
    UInt32 stagedTicks = 0;
    volatile unsigned long *block = NULL;
    char nonce[17] = "0000000000000000";
    char input[INPUT_LIMIT + 1] = {0}, line[1024];
    const char *stage = "process";
    int pass = 0;

    err = GetCurrentProcess(&psn);
    if (err != noErr) return 2;
    memset(&info, 0, sizeof info);
    info.processInfoLength = sizeof info;
    info.processAppSpec = &app;
    if (GetProcessInformation(&psn, &info) != noErr) return 2;
    stage = "input";
    err = sibling(&app, INPUT_NAME, &inputSpec);
    if (err != noErr) { inputErr = err; goto receipt; }
    err = FSpOpenDF(&inputSpec, fsRdPerm, &ref);
    if (err != noErr) { inputErr = err; goto receipt; }
    err = GetEOF(ref, &inputLength);
    if (err == noErr && inputLength > 0 && inputLength <= INPUT_LIMIT) {
        count = inputLength;
        err = FSRead(ref, &count, input);
        if (err == noErr && count != inputLength) err = (OSErr)-39;
    } else if (err == noErr) err = (OSErr)-50;
    closeErr = FSClose(ref);
    ref = -1;
    if (err != noErr || closeErr != noErr) {
        inputErr = err != noErr ? err : closeErr;
        goto receipt;
    }
    input[inputLength] = 0;
    if (!parse_input(input, inputLength, nonce, &requestedPhysical, &bytes, &minEnd, &seed))
        goto receipt;
    inputErr = noErr;

    stage = "gestalt";
    gestaltErr = Gestalt(gestaltPhysicalRAMSize, &physical);
    if (gestaltErr != noErr || (unsigned long)physical != requestedPhysical) goto receipt;
    stage = "staging";
    stagedTicks = stage_before_allocation();
    if (stagedTicks < STAGING_TICKS) goto receipt;
    stage = "allocate";
    block = (volatile unsigned long *)NewPtr((Size)bytes);
    memoryErr = MemError();
    if (!block || memoryErr != noErr) goto receipt;
    stage = "size";
    allocationSize = GetPtrSize((Ptr)block);
    sizeErr = MemError();
    if (sizeErr != noErr || allocationSize != (long)bytes) goto receipt;
    stage = "range";
    base = (unsigned long)block;
    end = base + bytes;
    if (base < 0x3000UL || (base & 3UL) || end < base ||
        end <= minEnd || end > requestedPhysical) goto receipt;

    stage = "write";
    for (i = 0; i < bytes / 4; ++i) {
        block[i] = pattern(i, seed);
        ++written;
        if ((i & 0xfffffUL) == 0) cooperate();
    }
    stage = "verify";
    /* Full write before reverse verify detects destructive page aliasing.
     * This covers the reported allocation, not system-owned or all free RAM. */
    for (i = bytes / 4; i != 0; ) {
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
    pass = stagedTicks >= STAGING_TICKS && written == bytes / 4 && checked == bytes / 4 &&
        !mismatches && expectedHash == observedHash;

receipt:
    if (block) {
        DisposePtr((Ptr)block);
        freeErr = MemError();
        if (freeErr != noErr) { pass = 0; stage = "free"; }
    }
    if (pass) stage = "complete";
    err = sibling(&app, RECEIPT_NAME, &receiptSpec);
    if (err != noErr) return 2;
    err = FSpDelete(&receiptSpec);
    if (err != noErr && err != fnfErr) return 2;
    err = FSpCreate(&receiptSpec, 'NSHP', 'TEXT', smSystemScript);
    if (err != noErr) return 2;
    err = FSpOpenDF(&receiptSpec, fsWrPerm, &ref);
    if (err != noErr) return 2;
    sprintf(line, "RAMPROBEv3 nonce=%s verdict=%s stage=%s staged_ticks=%lu bytes=%lu base=%08lx end=%08lx "
        "written=%lu checked=%lu mismatches=%lu first_bad=%lu expected=%08lx observed=%08lx "
        "physical=%08lx requested_physical=%08lx min_end=%08lx alloc_size=%ld "
        "input_err=%d gestalt_err=%d mem_err=%d size_err=%d free_err=%d\r",
        nonce, pass ? "PASS" : "FAIL", stage, (unsigned long)stagedTicks, bytes, base, end, written, checked,
        mismatches, firstBad, expectedHash, observedHash, (unsigned long)physical,
        requestedPhysical, minEnd, allocationSize, inputErr, gestaltErr, memoryErr,
        sizeErr, freeErr);
    count = (long)strlen(line);
    err = FSWrite(ref, &count, line);
    closeErr = FSClose(ref);
    /* Host acceptance separately requires live process identity/completion and
     * stopped-private-disk extraction. The receipt cannot prove its own close. */
    return pass && err == noErr && closeErr == noErr && count == (long)strlen(line) ? 0 : 1;
}
