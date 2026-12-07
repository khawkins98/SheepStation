/* One ordinary guest application call, never a host execution injection.
 * BEFORE/AFTER are custody aids, not proof of PR=1, handler entry or health. */
#ifndef WP4_STIMULUS_HOST_TEST
#include <Types.h>
#include <Files.h>
#include <Processes.h>
#include <OSUtils.h>
#else
#include "host_mac.h"
#endif
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "protocol.h"

#ifndef WP4_BUILD_ID
#error WP4_BUILD_ID must identify the prepared source/toolchain manifest
#endif

/* Explicit Pascal strings also let the host fixture exercise the exact names. */
static const unsigned char input_name[] = "\017WP4 Probe Input";
static const unsigned char before_name[] = "\020WP4 Probe Before";
static const unsigned char after_name[] = "\017WP4 Probe After";
static const unsigned char failure_name[] = "\021WP4 Probe Failure";
typedef uint32_t (*WP4Stub)(uint32_t, uint32_t);
extern uint32_t wp4_benign(uint32_t, uint32_t);
extern uint32_t wp4_illegal(uint32_t, uint32_t);
extern uint32_t wp4_privileged(uint32_t, uint32_t);

struct WP4Identity { uint32_t descriptor, toc, entry, pc, word, words[6]; };

static WP4Stub select_stub(enum WP4Mode mode)
{
    switch (mode) {
    case WP4_BENIGN: return wp4_benign;
    case WP4_ILLEGAL: return wp4_illegal;
    case WP4_PRIVILEGED: return wp4_privileged;
    }
    return NULL;
}

static int stub_identity(enum WP4Mode mode, WP4Stub stub, struct WP4Identity *out)
{
#ifdef WP4_STIMULUS_HOST_TEST
    /* The host has no CFM code descriptor. This boundary is separately checked
     * against the real SDK XCOFF/PEF output; it is not a simulated PPC run. */
    return wp4_host_identity((int)mode, stub, out);
#else
    struct Descriptor { uint32_t entry, toc, environment; };
    const struct Descriptor *d = (const struct Descriptor *)(uintptr_t)stub;
    const uint32_t expected[] = {0x7c651b78, 0x7c862378, 0x38e06a17,
        mode == WP4_ILLEGAL ? 0 : mode == WP4_PRIVILEGED ? 0x7ce000a6 : 0x60000000,
        0x7ce33b78, 0x4e800020};
    const uint32_t *words;
    unsigned i;
    typedef char pointer_must_be_32_bits[sizeof(void *) == 4 ? 1 : -1];
    (void)sizeof(pointer_must_be_32_bits);
    if (!d || ((uintptr_t)d & 3u) || !d->entry || (d->entry & 3u) ||
        d->entry > UINT32_MAX - 24u) return 0;
    words = (const uint32_t *)(uintptr_t)d->entry;
    for (i = 0; i < 6; ++i) if (words[i] != expected[i]) return 0;
    out->descriptor = (uint32_t)(uintptr_t)d;
    out->toc = d->toc;
    out->entry = d->entry;
    out->pc = d->entry + 12u;
    out->word = words[3];
    memcpy(out->words, words, sizeof out->words);
    return 1;
#endif
}

static OSErr sibling(const FSSpec *app, const unsigned char *name, FSSpec *out)
{
    OSErr err = FSMakeFSSpec(app->vRefNum, app->parID, name, out);
    return err == fnfErr ? noErr : err;
}

/* Never replace an earlier receipt: a second launch must not make an old AFTER
 * look like the result of this call. The prepared medium must be fresh. */
static OSErr write_new(const FSSpec *app, const unsigned char *name, const char *text)
{
    FSSpec spec;
    short ref;
    long count = (long)strlen(text), wanted = count;
    OSErr err = sibling(app, name, &spec), closed;
    if (err != noErr) return err;
    err = FSpCreate(&spec, 'WP4P', 'TEXT', smSystemScript);
    if (err != noErr) return err;
    err = FSpOpenDF(&spec, fsWrPerm, &ref);
    if (err != noErr) return err;
    err = FSWrite(ref, &count, text);
    closed = FSClose(ref);
    if (err != noErr) return err;
    if (count != wanted) return (OSErr)-39;
    return closed;
}

static int failure(const FSSpec *app, const char *stage, OSErr err)
{
    char text[160];
    /* All strings are constants; a malformed input supplies no trusted nonce. */
    sprintf(text, "WP4FAILv1 build=%s stage=%s err=%d\r", WP4_BUILD_ID, stage, err);
    (void)write_new(app, failure_name, text);
    (void)FlushVol(NULL, app->vRefNum);
    return 1;
}

int main(void)
{
    ProcessSerialNumber psn;
    ProcessInfoRec info;
    FSSpec app, input, old;
    struct WP4Input parsed;
    struct WP4Identity identity;
    WP4Stub stub;
    char text[WP4_INPUT_LIMIT + 1] = {0}, receipt[320];
    short ref;
    long length = 0, count;
    uint32_t result;
    OSErr err, closed;
    if (GetCurrentProcess(&psn) != noErr) return 2;
    memset(&info, 0, sizeof info);
    info.processInfoLength = sizeof info;
    info.processAppSpec = &app;
    if (GetProcessInformation(&psn, &info) != noErr) return 2;
    /* Both result names must be absent before entering the single-shot path. */
    err = FSMakeFSSpec(app.vRefNum, app.parID, before_name, &old);
    if (err != fnfErr) return failure(&app, "stale-before", err);
    err = FSMakeFSSpec(app.vRefNum, app.parID, after_name, &old);
    if (err != fnfErr) return failure(&app, "stale-after", err);
    err = sibling(&app, input_name, &input);
    if (err != noErr) return failure(&app, "input-path", err);
    err = FSpOpenDF(&input, fsRdPerm, &ref);
    if (err != noErr) return failure(&app, "input-open", err);
    err = GetEOF(ref, &length);
    if (err == noErr && length > 0 && length <= WP4_INPUT_LIMIT) {
        count = length;
        err = FSRead(ref, &count, text);
        if (err == noErr && count != length) err = (OSErr)-39;
    } else if (err == noErr) err = (OSErr)-50;
    closed = FSClose(ref);
    if (err != noErr || closed != noErr)
        return failure(&app, "input-read-close", err != noErr ? err : closed);
    if (!wp4_parse_input(text, (size_t)length, &parsed))
        return failure(&app, "input-grammar", (OSErr)-50);
    stub = select_stub(parsed.mode);
    if (!stub || !stub_identity(parsed.mode, stub, &identity))
        return failure(&app, "code-identity", (OSErr)-50);
    /* Only bounded validated strings and 32-bit numbers enter these records. */
    sprintf(receipt, "WP4BEFOREv1 nonce=%s mode=%s build=%s descriptor=%08lx toc=%08lx entry=%08lx pc=%08lx word=%08lx hi=%08lx lo=%08lx words=%08lx,%08lx,%08lx,%08lx,%08lx,%08lx\r",
        parsed.nonce, wp4_mode_name(parsed.mode), WP4_BUILD_ID,
        (unsigned long)identity.descriptor, (unsigned long)identity.toc,
        (unsigned long)identity.entry, (unsigned long)identity.pc, (unsigned long)identity.word,
        (unsigned long)parsed.high, (unsigned long)parsed.low,
        (unsigned long)identity.words[0], (unsigned long)identity.words[1],
        (unsigned long)identity.words[2], (unsigned long)identity.words[3],
        (unsigned long)identity.words[4], (unsigned long)identity.words[5]);
    err = write_new(&app, before_name, receipt);
    if (err != noErr) return failure(&app, "before-write-close", err);
    err = FlushVol(NULL, app.vRefNum);
    if (err != noErr) return failure(&app, "before-flush", err);
    result = stub(parsed.high, parsed.low);
    sprintf(receipt, "WP4AFTERv1 nonce=%s mode=%s build=%s returned=%08lx\r",
        parsed.nonce, wp4_mode_name(parsed.mode), WP4_BUILD_ID, (unsigned long)result);
    err = write_new(&app, after_name, receipt);
    if (err != noErr) return failure(&app, "after-write-close", err);
    err = FlushVol(NULL, app.vRefNum);
    return err == noErr ? 0 : failure(&app, "after-flush", err);
}
