/* Compile the real application against inert File Manager/code-image boundaries.
 * A longjmp models only non-return for transaction ordering, never an exception. */
#include <assert.h>
#include <setjmp.h>
#include <stdlib.h>
#define WP4_STIMULUS_HOST_TEST 1
#define WP4_BUILD_ID "0123456789abcdef"
#define main wp4_application_main
#include "program_stimulus.c"
#undef main

struct File { int exists, open, closed; char text[512]; size_t length; };
static struct File files[5];
static int fail_close, fail_flush, fail_write, short_write, short_read, bad_identity;
static int calls, called_mode, expected_mode, before_flushed, do_not_return;
static jmp_buf nonreturn;
static const char *names[] = {"", "WP4 Probe Input", "WP4 Probe Before", "WP4 Probe After", "WP4 Probe Failure"};

static int file_id(const FSSpec *spec)
{
    int i;
    assert(spec->vRefNum == 5 && spec->parID == 77);
    for (i = 1; i <= 4; ++i)
        if (spec->name[0] == strlen(names[i]) && !memcmp(spec->name + 1, names[i], spec->name[0])) return i;
    assert(!"unexpected sibling path"); return 0;
}

OSErr GetCurrentProcess(ProcessSerialNumber *psn) { psn->high = 0; psn->low = 123; return 0; }
OSErr GetProcessInformation(const ProcessSerialNumber *psn, ProcessInfoRec *info)
{
    assert(psn->low == 123 && info->processInfoLength == sizeof *info);
    info->processAppSpec->vRefNum = 5; info->processAppSpec->parID = 77; return 0;
}
OSErr FSMakeFSSpec(short volume, long parent, const unsigned char *name, FSSpec *spec)
{
    assert(name[0] <= 63);
    spec->vRefNum = volume; spec->parID = parent;
    memcpy(spec->name, name, (size_t)name[0] + 1);
    return files[file_id(spec)].exists ? noErr : fnfErr;
}
OSErr FSpCreate(const FSSpec *spec, uint32_t creator, uint32_t type, short script)
{
    int id = file_id(spec);
    assert(creator == 'WP4P' && type == 'TEXT' && script == smSystemScript);
    if (files[id].exists) return -48;
    files[id].exists = 1; return 0;
}
OSErr FSpOpenDF(const FSSpec *spec, short permission, short *ref)
{
    int id = file_id(spec);
    assert(permission == (id == 1 ? fsRdPerm : fsWrPerm));
    if (!files[id].exists) return fnfErr;
    files[id].open = 1; *ref = (short)id; return 0;
}
OSErr GetEOF(short ref, long *length) { assert(ref == 1 && files[ref].open); *length = (long)files[ref].length; return 0; }
OSErr FSRead(short ref, long *length, void *out)
{
    assert(ref == 1 && files[ref].open && *length == (long)files[ref].length);
    if (short_read) --*length;
    memcpy(out, files[ref].text, (size_t)*length); return 0;
}
OSErr FSWrite(short ref, long *length, const void *data)
{
    assert(ref >= 2 && ref <= 4 && files[ref].open && *length < (long)sizeof files[ref].text);
    if (fail_write == ref) return -36;
    if (short_write == ref) --*length;
    memcpy(files[ref].text, data, (size_t)*length); files[ref].text[*length] = 0;
    files[ref].length = (size_t)*length; return 0;
}
OSErr FSClose(short ref)
{
    assert(files[ref].open); files[ref].open = 0;
    if (fail_close == ref) return -36;
    files[ref].closed = 1; return 0;
}
OSErr FlushVol(const unsigned char *name, short volume)
{
    assert(!name && volume == 5);
    if (fail_flush) return -36;
    if (files[2].closed) before_flushed = 1;
    return 0;
}

int wp4_host_identity(int mode, WP4Stub stub, struct WP4Identity *identity)
{
    unsigned i;
    const uint32_t words[] = {0x7c651b78, 0x7c862378, 0x38e06a17,
        mode == WP4_ILLEGAL ? 0 : mode == WP4_PRIVILEGED ? 0x7ce000a6 : 0x60000000,
        0x7ce33b78, 0x4e800020};
    assert(stub == (mode == WP4_BENIGN ? wp4_benign : mode == WP4_ILLEGAL ? wp4_illegal : wp4_privileged));
    identity->descriptor = 0x00200000u + (uint32_t)mode * 12u;
    identity->toc = 0x00300000; identity->entry = 0x00100000u + (uint32_t)mode * 24u;
    identity->pc = identity->entry + 12u; identity->word = words[3];
    for (i = 0; i < 6; ++i) identity->words[i] = words[i];
    return !bad_identity;
}

static uint32_t invoke(int mode, uint32_t high, uint32_t low)
{
    assert(!bad_identity && mode == expected_mode && high == 0x01234567 && low == 0x89abcdef);
    assert(files[1].closed && files[2].closed && before_flushed && !files[3].exists);
    assert(strstr(files[2].text, "nonce=0123456789abcdef") && strstr(files[2].text, "words=7c651b78,7c862378,38e06a17,"));
    ++calls; called_mode = mode;
    if (do_not_return) longjmp(nonreturn, 1);
    return 0x6a17;
}
uint32_t wp4_benign(uint32_t high, uint32_t low) { return invoke(WP4_BENIGN, high, low); }
uint32_t wp4_illegal(uint32_t high, uint32_t low) { return invoke(WP4_ILLEGAL, high, low); }
uint32_t wp4_privileged(uint32_t high, uint32_t low) { return invoke(WP4_PRIVILEGED, high, low); }

static void reset(int mode)
{
    memset(files, 0, sizeof files);
    fail_close = fail_flush = fail_write = short_write = short_read = bad_identity = 0;
    calls = before_flushed = do_not_return = 0; expected_mode = mode; called_mode = -1;
    files[1].exists = 1;
    sprintf(files[1].text, "WP4INPUTv1 nonce=0123456789abcdef mode=%s\r", wp4_mode_name((enum WP4Mode)mode));
    files[1].length = strlen(files[1].text);
}

static void parser_controls(void)
{
    struct WP4Input parsed, prior;
    char input[128]; size_t i, length;
    reset(0); strcpy(input, files[1].text); length = strlen(input);
    memset(&prior, 0xa5, sizeof prior);
    for (i = 0; i < length; ++i) {
        char old = input[i]; input[i] = '!'; parsed = prior;
        assert(!wp4_parse_input(input, length, &parsed));
        assert(!memcmp(&prior, &parsed, sizeof prior)); input[i] = old;
    }
    for (i = 0; i < length; ++i) assert(!wp4_parse_input(input, i, &parsed));
    input[length] = 'x'; assert(!wp4_parse_input(input, length + 1, &parsed));
    input[length] = 0; input[10] = 0; assert(!wp4_parse_input(input, length, &parsed));
    assert(!wp4_parse_input(NULL, length, &parsed)); assert(!wp4_parse_input(input, length, NULL));
    memset(input, 'x', sizeof input); assert(!wp4_parse_input(input, sizeof input, &parsed));
    strcpy(input, "WP4INPUTv1 nonce=0000000000000000 mode=benign\r");
    assert(!wp4_parse_input(input, strlen(input), &parsed));
    strcpy(input, "WP4INPUTv1 nonce=0123456789ABCDEF mode=benign\r");
    assert(!wp4_parse_input(input, strlen(input), &parsed));
}

int main(void)
{
    int mode, defect;
    parser_controls();
    for (mode = WP4_BENIGN; mode <= WP4_PRIVILEGED; ++mode) {
        reset(mode); assert(wp4_application_main() == 0 && calls == 1 && called_mode == mode);
        assert(files[2].closed && files[3].closed && !files[4].exists);
        assert(strstr(files[3].text, "returned=00006a17\r"));
        printf("%s\n%s\n", files[2].text, files[3].text);
        reset(mode); do_not_return = 1;
        if (!setjmp(nonreturn)) { (void)wp4_application_main(); assert(!"stub should not return"); }
        assert(calls == 1 && files[2].closed && !files[3].exists);
    }
    for (defect = 0; defect < 10; ++defect) {
        reset(WP4_BENIGN);
        switch (defect) {
        case 0: files[1].text[0] = '!'; break;
        case 1: files[2].exists = 1; break;
        case 2: files[3].exists = 1; break;
        case 3: fail_close = 1; break;
        case 4: fail_close = 2; break;
        case 5: fail_flush = 1; break;
        case 6: fail_write = 2; break;
        case 7: short_write = 2; break;
        case 8: short_read = 1; break;
        case 9: bad_identity = 1; break;
        }
        assert(wp4_application_main() != 0 && calls == 0 && files[4].exists);
    }
    reset(WP4_BENIGN); files[1].length = WP4_INPUT_LIMIT + 1;
    assert(wp4_application_main() != 0 && calls == 0);
    puts("WP4 stimulus host controls PASS; guest execution/PR/exception response UNMEASURED");
    return 0;
}
