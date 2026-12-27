/*
 * api_compat_eventmgr_probe.c - Issue #205 Section 9A Event Manager pilot probe.
 *
 * Exercises deterministic synthetic Mac OS 9 Event Manager operations:
 *   1. fifo_peek_dequeue: FlushEvents(everyEvent, 0), PostEvent/PPostEvent across
 *      keyDown, keyUp, autoKey, app1Evt, app2Evt, non-destructive EventAvail peek,
 *      and exact FIFO GetNextEvent dequeue.
 *   2. mask_filtering: Selective EventAvail/GetNextEvent masks (app1Mask, app2Mask,
 *      keyUpMask, keyDownMask, everyEvent) proving masked-out events remain queued
 *      and dequeue afterward in FIFO order.
 *   3. modifier_and_flush_stop: Deterministic PPostEvent evtQModifiers preservation
 *      and FlushEvents(everyEvent, app1Mask) stopMask barrier semantics plus
 *      selective FlushEvents(keyDownMask, 0) filtering.
 *   4. mask_oserr: SetEventMask disabling app1Mask|keyUpMask -> deterministic
 *      evtNotEnb (1) OSErr on blocked types while allowed types succeed, then clean
 *      SetEventMask(everyEvent) restoration.
 *
 * Zero host-injected timing races and zero wall-clock duration assertions: ticks
 * and queue element addresses are allowlisted volatile fields only.
 *
 * Portability contract (checked by tools/tests/test_api_compat_eventmgr.py): uses
 * only documented Mac OS 9 Toolbox, Event Manager, File Manager, Gestalt, Process
 * Manager and Name Registry calls (Multiverse.h + standard C headers). Includes no
 * testbench header, reads no host low-memory signature, executes no special opcode
 * and contains no inline assembly, so the exact same PEF binary runs unmodified on
 * physical PowerPC Mac OS 9.2.2 hardware and inside SheepStation.
 */
#include <Multiverse.h>

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define PROBE_ID "evt-mgr-ordering-mask-v1"
#define PROBE_SCHEMA "api-compat-probe-v1"
#define OUTPUT_NAME "api_compat_probe.txt"
#define ROUTE_NAME "api_compat_route.txt"

/* Apple Universal Interfaces 3.4 NameRegistry.h C ABI (NameRegistryLib). */
typedef int32_t AcOSStatus;
typedef struct AcRegEntryID {
    uint32_t contents[4];
} AcRegEntryID;
typedef uint32_t AcRegPropertyValueSize;
extern AcOSStatus RegistryEntryIDInit(AcRegEntryID *id);
extern AcOSStatus RegistryEntryIDDispose(AcRegEntryID *id);
extern AcOSStatus RegistryCStrEntryLookup(const AcRegEntryID *searchPointID,
                                          const char *pathName,
                                          AcRegEntryID *foundEntry);
extern AcOSStatus RegistryPropertyGet(const AcRegEntryID *entryID,
                                      const char *propertyName,
                                      void *propertyValue,
                                      AcRegPropertyValueSize *propertySize);

enum {
    kInputSeed = 0x5EED0E71u,
    kGuardBytes = 64,
    kTranscriptSlots = 21,
    kTranscriptSlotBytes = 16,
    kTranscriptBytes = kTranscriptSlots * kTranscriptSlotBytes, /* 336 bytes */
    kDumpRowBytes = 112,
    kOnSystemDiskVRef = -32768,
    kCapsMagic = 0x53534443u, /* 'SSDC' */
    kHoldTicks = 1800u,
    kMaxDrainSteps = 64
};

/* Transcript slot flags. */
enum {
    kFlagDequeued = 0x0001u,
    kFlagBlockedErr = 0x0002u,
    kFlagDequeuedMod = 0x0003u
};

/* Deterministic synthetic event messages (no Cmd-Shift-digit FKEY combinations). */
enum {
    /* Case 1: fifo_peek_dequeue */
    kMsgFifoKeyDown = 0x00000041L,
    kMsgFifoKeyUp   = 0x00000142L,
    kMsgFifoAutoKey = 0x00000243L,
    kMsgFifoApp1    = 0x41505031L, /* 'APP1' */
    kMsgFifoApp2    = 0x41505032L, /* 'APP2' */

    /* Case 2: mask_filtering */
    kMsgMaskKeyDown1 = 0x00001041L,
    kMsgMaskApp1     = 0x4D313031L, /* 'M101' */
    kMsgMaskKeyUp    = 0x00001142L,
    kMsgMaskApp2     = 0x4D323032L, /* 'M202' */
    kMsgMaskKeyDown2 = 0x00001243L,

    /* Case 3: modifier_and_flush_stop */
    kMsgFlushDrop1    = 0x00002041L,
    kMsgFlushDrop2    = 0x00002142L,
    kMsgFlushStopApp1 = 0x53544F50L, /* 'STOP' */
    kMsgFlushKeepKey  = 0x00002243L,
    kMsgFlushKeepApp2 = 0x4B454550L, /* 'KEEP' */
    kMsgSelDrop1      = 0x00003044L,
    kMsgSelSurvApp2   = 0x53555256L, /* 'SURV' */
    kMsgSelDrop2      = 0x00003145L,
    kMsgSelSurvKeyUp  = 0x00003246L,

    /* Case 4: mask_oserr */
    kMsgErrBlkApp1    = 0x424C4B31L, /* 'BLK1' */
    kMsgErrBlkKeyUp   = 0x00004042L,
    kMsgErrOkKeyDown  = 0x00004141L,
    kMsgErrOkApp2     = 0x4F4B3232L, /* 'OK22' */
    kMsgErrRestApp1   = 0x52535431L, /* 'RST1' */
    kMsgErrRestKeyUp  = 0x00004242L
};

/* Explicit deterministic modifier masks assigned via PPostEvent in Case 3. */
enum {
    kModDrop1    = (shiftKey | btnState),                  /* 0x0280 */
    kModDrop2    = (optionKey | btnState),                 /* 0x0880 */
    kModStopApp1 = (cmdKey | ControlKey | btnState),       /* 0x1180 */
    kModKeepKey  = (shiftKey | optionKey | btnState),      /* 0x0a80 */
    kModKeepApp2 = (ControlKey | shiftKey | btnState)      /* 0x1280 */
};

/* ---- SHA-256 (FIPS 180-4), byte oriented so host and guest agree ---- */
typedef struct Sha256 {
    uint32_t h[8];
    uint8_t buf[64];
    uint32_t buf_len;
    uint32_t total_lo;
    uint32_t total_hi;
} Sha256;

static const uint32_t kSha256K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

static uint32_t rotr32(uint32_t x, unsigned n)
{
    return (x >> n) | (x << (32u - n));
}

static void sha256_init(Sha256 *s)
{
    static const uint32_t kInit[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };
    memcpy(s->h, kInit, sizeof kInit);
    s->buf_len = 0u;
    s->total_lo = 0u;
    s->total_hi = 0u;
}

static void sha256_block(Sha256 *s, const uint8_t *p)
{
    uint32_t w[64];
    uint32_t a, b, c, d, e, f, g, h;
    unsigned i;

    for (i = 0u; i < 16u; ++i) {
        w[i] = ((uint32_t)p[4u * i] << 24) | ((uint32_t)p[4u * i + 1u] << 16) |
               ((uint32_t)p[4u * i + 2u] << 8) | (uint32_t)p[4u * i + 3u];
    }
    for (i = 16u; i < 64u; ++i) {
        uint32_t s0 = rotr32(w[i - 15u], 7) ^ rotr32(w[i - 15u], 18) ^ (w[i - 15u] >> 3);
        uint32_t s1 = rotr32(w[i - 2u], 17) ^ rotr32(w[i - 2u], 19) ^ (w[i - 2u] >> 10);
        w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
    }
    a = s->h[0]; b = s->h[1]; c = s->h[2]; d = s->h[3];
    e = s->h[4]; f = s->h[5]; g = s->h[6]; h = s->h[7];
    for (i = 0u; i < 64u; ++i) {
        uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = h + S1 + ch + kSha256K[i] + w[i];
        uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + mj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d;
    s->h[4] += e; s->h[5] += f; s->h[6] += g; s->h[7] += h;
}

static void sha256_update(Sha256 *s, const void *data, uint32_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t old_lo = s->total_lo;

    s->total_lo += len;
    if (s->total_lo < old_lo) {
        s->total_hi++;
    }
    while (len > 0u) {
        uint32_t take = 64u - s->buf_len;
        if (take > len) {
            take = len;
        }
        memcpy(s->buf + s->buf_len, p, take);
        s->buf_len += take;
        p += take;
        len -= take;
        if (s->buf_len == 64u) {
            sha256_block(s, s->buf);
            s->buf_len = 0u;
        }
    }
}

static void sha256_byte(Sha256 *s, uint8_t b)
{
    sha256_update(s, &b, 1u);
}

static void sha256_final_hex(Sha256 *s, char out[65])
{
    static const char kHex[] = "0123456789abcdef";
    uint32_t bits_hi = (s->total_hi << 3) | (s->total_lo >> 29);
    uint32_t bits_lo = s->total_lo << 3;
    uint8_t len_be[8];
    unsigned i;

    sha256_byte(s, 0x80u);
    while (s->buf_len != 56u) {
        sha256_byte(s, 0x00u);
    }
    for (i = 0u; i < 4u; ++i) {
        len_be[i] = (uint8_t)(bits_hi >> (24u - 8u * i));
        len_be[4u + i] = (uint8_t)(bits_lo >> (24u - 8u * i));
    }
    sha256_update(s, len_be, 8u);
    for (i = 0u; i < 32u; ++i) {
        uint8_t v = (uint8_t)(s->h[i / 4u] >> (24u - 8u * (i % 4u)));
        out[2u * i] = kHex[v >> 4];
        out[2u * i + 1u] = kHex[v & 15u];
    }
    out[64] = '\0';
}

static void sha256_buffer_hex(const uint8_t *data, uint32_t len, char out[65])
{
    Sha256 s;
    sha256_init(&s);
    sha256_update(&s, data, len);
    sha256_final_hex(&s, out);
}

/* ---- guarded canonical transcript buffer shared with host model ---- */
static uint8_t sentinel_byte(uint32_t offset)
{
    return (uint8_t)(((offset * 0x9Du) ^ 0xC3u) & 0xFFu);
}

static uint8_t g_transcript_buf[kGuardBytes + kTranscriptBytes + kGuardBytes];
static uint32_t g_transcript_pos = 0u;

static void init_guarded_transcript(void)
{
    uint32_t i;
    memset(g_transcript_buf, 0, sizeof g_transcript_buf);
    for (i = 0u; i < (uint32_t)kGuardBytes; ++i) {
        g_transcript_buf[i] = sentinel_byte(i);
        g_transcript_buf[kGuardBytes + kTranscriptBytes + i] =
            sentinel_byte((uint32_t)(kGuardBytes + kTranscriptBytes) + i);
    }
    g_transcript_pos = 0u;
}

static void put_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFFu);
}

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

static void record_transcript_slot(uint16_t case_id, uint16_t step_id, uint16_t what,
                                   uint16_t modifiers, uint32_t message, int16_t err,
                                   uint16_t flags)
{
    uint8_t *p;
    if (g_transcript_pos >= (uint32_t)kTranscriptSlots) {
        g_transcript_pos++;
        return;
    }
    p = g_transcript_buf + kGuardBytes + g_transcript_pos * (uint32_t)kTranscriptSlotBytes;
    put_be16(p + 0u, case_id);
    put_be16(p + 2u, step_id);
    put_be16(p + 4u, what);
    put_be16(p + 6u, modifiers);
    put_be32(p + 8u, message);
    put_be16(p + 12u, (uint16_t)err);
    put_be16(p + 14u, flags);
    g_transcript_pos++;
}

/* ---- output journal: plain File Manager calls only ---- */
typedef struct Journal {
    short refnum;
    short vrefnum;
    Boolean open;
    Boolean io_failed;
} Journal;

static void pstr_from_cstr(const char *c, unsigned char p[256])
{
    size_t n = strlen(c);
    if (n > 255u) {
        n = 255u;
    }
    p[0] = (unsigned char)n;
    memcpy(p + 1, c, n);
}

static Boolean find_volume_named(const char *name, short *out_vref)
{
    HParamBlockRec pb;
    Str63 vname;
    short idx;
    size_t len = strlen(name);

    for (idx = 1; idx <= 32; ++idx) {
        memset(&pb, 0, sizeof pb);
        memset(vname, 0, sizeof vname);
        pb.volumeParam.ioNamePtr = vname;
        pb.volumeParam.ioVolIndex = idx;
        if (PBHGetVInfoSync(&pb) != noErr) {
            break;
        }
        if ((size_t)vname[0] == len && memcmp(vname + 1, name, len) == 0) {
            *out_vref = pb.volumeParam.ioVRefNum;
            return true;
        }
    }
    return false;
}

static OSErr own_app_spec(FSSpec *spec)
{
    ProcessSerialNumber psn;
    ProcessInfoRec info;
    OSErr err = GetCurrentProcess(&psn);

    if (err != noErr) {
        return err;
    }
    memset(&info, 0, sizeof info);
    info.processInfoLength = sizeof info;
    info.processName = NULL;
    info.processAppSpec = spec;
    return GetProcessInformation(&psn, &info);
}

static OSErr output_spec(const char *name, FSSpec *spec)
{
    Str255 pname;
    FSSpec app;
    short vref = 0;
    OSErr err;

    pstr_from_cstr(name, pname);
    if (find_volume_named("TestOut", &vref)) {
        return FSMakeFSSpec(vref, 2L, pname, spec);
    }
    err = own_app_spec(&app);
    if (err != noErr) {
        return err;
    }
    return FSMakeFSSpec(app.vRefNum, app.parID, pname, spec);
}

static Boolean journal_open(Journal *j)
{
    FSSpec spec;
    OSErr err;

    memset(j, 0, sizeof *j);
    err = output_spec(OUTPUT_NAME, &spec);
    if (err != noErr && err != fnfErr) {
        return false;
    }
    err = FSpCreate(&spec, 'ttxt', 'TEXT', smSystemScript);
    if (err != noErr && err != dupFNErr) {
        return false;
    }
    if (FSpOpenDF(&spec, fsRdWrPerm, &j->refnum) != noErr) {
        return false;
    }
    (void)SetEOF(j->refnum, 0);
    j->vrefnum = spec.vRefNum;
    j->open = true;
    return true;
}

static void journal_write(Journal *j, const char *text, size_t n)
{
    LONGINT cnt = (LONGINT)n;
    if (!j->open) {
        return;
    }
    if (FSWrite(j->refnum, &cnt, text) != noErr || cnt != (LONGINT)n) {
        j->io_failed = true;
    }
}

static void jline(Journal *j, const char *fmt, ...)
{
    static char buf[1200];
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof buf - 2u, fmt, ap);
    va_end(ap);
    if (n < 0) {
        j->io_failed = true;
        return;
    }
    if ((size_t)n > sizeof buf - 2u) {
        j->io_failed = true;
        n = (int)(sizeof buf - 2u);
    }
    buf[n++] = '\n';
    journal_write(j, buf, (size_t)n);
}

static void journal_close(Journal *j)
{
    if (!j->open) {
        return;
    }
    (void)FlushVol(NULL, j->vrefnum);
    (void)FSClose(j->refnum);
    j->open = false;
}

static void hex_bytes(const uint8_t *p, uint32_t n, char *out)
{
    static const char kHex[] = "0123456789abcdef";
    uint32_t i;
    for (i = 0u; i < n; ++i) {
        out[2u * i] = kHex[p[i] >> 4];
        out[2u * i + 1u] = kHex[p[i] & 15u];
    }
    out[2u * n] = '\0';
}

/* ---- provenance ---- */
static void emit_gestalt(Journal *j, const char *key, OSType sel, int mode)
{
    LONGINT resp = 0;
    OSErr err = Gestalt(sel, &resp);
    if (err != noErr) {
        jline(j, "%s=unavailable(err=%d)", key, (int)err);
    } else if (mode == 4) {
        jline(j, "%s=0x%04lx", key, (unsigned long)resp & 0xFFFFul);
    } else if (mode == 8) {
        jline(j, "%s=0x%08lx", key, (unsigned long)resp & 0xFFFFFFFFul);
    } else {
        jline(j, "%s=%ld", key, (long)resp);
    }
}

static void emit_probe_sha256(Journal *j)
{
    FSSpec app;
    short ref = 0;
    static uint8_t chunk[4096];
    Sha256 s;
    char hex[65];
    unsigned long total = 0ul;
    OSErr err = own_app_spec(&app);

    if (err == noErr) {
        err = FSpOpenDF(&app, fsRdPerm, &ref);
    }
    if (err != noErr) {
        jline(j, "probe_sha256=unavailable(err=%d)", (int)err);
        return;
    }
    sha256_init(&s);
    for (;;) {
        LONGINT cnt = (LONGINT)sizeof chunk;
        err = FSRead(ref, &cnt, chunk);
        if (cnt > 0) {
            sha256_update(&s, chunk, (uint32_t)cnt);
            total += (unsigned long)cnt;
        }
        if (err != noErr) {
            break;
        }
    }
    (void)FSClose(ref);
    if (err != eofErr) {
        jline(j, "probe_sha256=unavailable(err=%d)", (int)err);
        return;
    }
    sha256_final_hex(&s, hex);
    jline(j, "probe_sha256=%s", hex);
    jline(j, "probe_data_fork_bytes=%lu", total);
}

static void emit_extensions(Journal *j)
{
    short vref = 0;
    int32_t dir_id = 0;
    short idx;
    unsigned long count = 0ul;
    Sha256 s;
    char hex[65];
    OSErr err = FindFolder(kOnSystemDiskVRef, 'extn', false, &vref, &dir_id);

    if (err != noErr) {
        jline(j, "extensions=unavailable(err=%d)", (int)err);
        return;
    }
    sha256_init(&s);
    for (idx = 1; idx < 2048; ++idx) {
        CInfoPBRec pb;
        Str255 name;
        memset(&pb, 0, sizeof pb);
        name[0] = 0;
        pb.hFileInfo.ioNamePtr = name;
        pb.hFileInfo.ioVRefNum = vref;
        pb.hFileInfo.ioDirID = dir_id;
        pb.hFileInfo.ioFDirIndex = idx;
        if (PBGetCatInfoSync(&pb) != noErr) {
            break;
        }
        sha256_update(&s, name, (uint32_t)name[0] + 1u);
        if (pb.hFileInfo.ioFlAttrib & 0x10) {
            sha256_update(&s, "fold", 4u);
        } else {
            OSType t = pb.hFileInfo.ioFlFndrInfo.fdType;
            OSType c = pb.hFileInfo.ioFlFndrInfo.fdCreator;
            uint8_t tc[8];
            unsigned k;
            for (k = 0u; k < 4u; ++k) {
                tc[k] = (uint8_t)(t >> (24u - 8u * k));
                tc[4u + k] = (uint8_t)(c >> (24u - 8u * k));
            }
            sha256_update(&s, tc, 8u);
        }
        count++;
    }
    sha256_final_hex(&s, hex);
    jline(j, "extensions=count:%lu,sha256:%s", count, hex);
}

static void emit_display(Journal *j)
{
    GDHandle gd = GetMainDevice();
    if (gd == NULL || (**gd).gdPMap == NULL) {
        jline(j, "display_pixel_format=unavailable");
        return;
    }
    {
        PixMapHandle pm = (**gd).gdPMap;
        jline(j, "display_pixel_format=%dbpp/type%d/cmp%dx%d",
              (int)(**pm).pixelSize, (int)(**pm).pixelType,
              (int)(**pm).cmpCount, (int)(**pm).cmpSize);
    }
}

static void read_route_hint(char *out, size_t cap)
{
    FSSpec spec;
    short ref = 0;
    LONGINT cnt;
    size_t n;

    out[0] = '\0';
    if (output_spec(ROUTE_NAME, &spec) != noErr || FSpOpenDF(&spec, fsRdPerm, &ref) != noErr) {
        return;
    }
    cnt = (LONGINT)(cap - 1u);
    (void)FSRead(ref, &cnt, out);
    (void)FSClose(ref);
    n = (cnt > 0) ? (size_t)cnt : 0u;
    out[n] = '\0';
    while (n > 0u && (out[n - 1u] == '\r' || out[n - 1u] == '\n' || out[n - 1u] == ' ')) {
        out[--n] = '\0';
    }
}

static void emit_route(Journal *j)
{
    AcRegEntryID node;
    char model[64];
    char root_model[64];
    char hint[64];
    uint32_t caps[4] = {0u, 0u, 0u, 0u};
    AcRegPropertyValueSize sz;
    AcOSStatus st;
    AcOSStatus caps_st = -1;
    const char *route = "hardware-ppc-922";
    char basis[96];

    memset(model, 0, sizeof model);
    memset(root_model, 0, sizeof root_model);
    strcpy(basis, "no-sheepstation-identity");

    (void)RegistryEntryIDInit(&node);
    st = RegistryCStrEntryLookup(NULL, "Devices:device-tree", &node);
    if (st == noErr) {
        sz = sizeof root_model - 1u;
        (void)RegistryPropertyGet(&node, "model", root_model, &sz);
    }
    (void)RegistryEntryIDDispose(&node);
    jline(j, "machine_model=%s", root_model[0] ? root_model : "unavailable");

    (void)RegistryEntryIDInit(&node);
    st = RegistryCStrEntryLookup(NULL, "Devices:device-tree:pci:video", &node);
    if (st == noErr) {
        sz = sizeof model - 1u;
        (void)RegistryPropertyGet(&node, "model", model, &sz);
        sz = sizeof caps;
        caps_st = RegistryPropertyGet(&node, "SheepStation,display-caps", caps, &sz);
        if ((caps_st == noErr && sz == 16u && caps[0] == kCapsMagic) ||
            strcmp(model, "NewSheep Virtual Display") == 0) {
            /* No host-native Event Manager replacement path exists; stock
             * Mac OS 9 Event Manager runs in the guest. */
            route = "sheepstation-guest-fallback";
            strcpy(basis, "nr-guest-event-manager:stock");
        }
    }
    (void)RegistryEntryIDDispose(&node);
    jline(j, "video_model=%s", model[0] ? model : "unavailable");
    jline(j, "active_route=%s", route);
    jline(j, "route_basis=%s", basis);
    read_route_hint(hint, sizeof hint);
    jline(j, "declared_route=%s", hint[0] ? hint : "none");
}

/* ---- Event Manager helpers ---- */
static void drain_event_queue(void)
{
    EventRecord ev;
    int i;
    int empty_streak = 0;

    SetEventMask(everyEvent);
    FlushEvents(everyEvent, 0);
    /* Mac OS 9 Process Manager completes the app launch handshake on early
     * GetNextEvent calls and can surface a deferred launch event on the next
     * call; require three consecutive empty GetNextEvent/EventAvail checks so
     * startup events are fully settled before synthetic posting begins. */
    for (i = 0; i < kMaxDrainSteps; ++i) {
        if (GetNextEvent(everyEvent, &ev)) {
            empty_streak = 0;
        } else {
            empty_streak++;
            if (empty_streak >= 3 && !EventAvail(everyEvent, &ev)) {
                break;
            }
        }
    }
    FlushEvents(everyEvent, 0);
}

static void append_ev(char *out, size_t cap, size_t *pos, uint32_t idx,
                      const EventRecord *ev, Boolean include_mod)
{
    int n;
    if (include_mod) {
        n = snprintf(out + *pos, cap - *pos, "%s%d:0x%08lx:0x%04x",
                     (idx == 0u) ? "" : ",",
                     (int)ev->what,
                     (unsigned long)(uint32_t)ev->message,
                     (unsigned)(uint16_t)ev->modifiers);
    } else {
        n = snprintf(out + *pos, cap - *pos, "%s%d:0x%08lx",
                     (idx == 0u) ? "" : ",",
                     (int)ev->what,
                     (unsigned long)(uint32_t)ev->message);
    }
    if (n > 0 && (size_t)n < cap - *pos) {
        *pos += (size_t)n;
    }
}

/* ---- Case 1: Flush + PostEvent/PPostEvent + EventAvail peek + FIFO GetNextEvent ---- */
static void run_fifo_peek_dequeue(Journal *j, Boolean *self_ok)
{
    EventRecord ev, peek1, peek2;
    EvQElPtr qel1 = NULL, qel3 = NULL;
    OSErr e0, e1, e2, e3, e4;
    Boolean empty_avail, p1_ok, p2_ok, post_drain_avail;
    Boolean qel_valid;
    unsigned long t0, t1;
    uint32_t count = 0u, peek_matches = 0u;
    char order[512];
    size_t pos = 0u;
    int i;

    t0 = TickCount();
    drain_event_queue();

    memset(&ev, 0, sizeof ev);
    empty_avail = EventAvail(everyEvent, &ev);

    e0 = PostEvent(keyDown, kMsgFifoKeyDown);
    e1 = PPostEvent(keyUp, kMsgFifoKeyUp, &qel1);
    e2 = PostEvent(autoKey, kMsgFifoAutoKey);
    e3 = PPostEvent(app1Evt, kMsgFifoApp1, &qel3);
    e4 = PostEvent(app2Evt, kMsgFifoApp2);

    qel_valid = (qel1 != NULL && qel1->evtQWhat == keyUp && qel1->evtQMessage == kMsgFifoKeyUp &&
                 qel3 != NULL && qel3->evtQWhat == app1Evt && qel3->evtQMessage == kMsgFifoApp1);

    memset(&peek1, 0, sizeof peek1);
    memset(&peek2, 0, sizeof peek2);
    p1_ok = EventAvail(everyEvent, &peek1);
    p2_ok = EventAvail(everyEvent, &peek2);

    order[0] = '\0';
    for (i = 0; i < 10; ++i) {
        EventRecord pk, dq;
        Boolean pk_ok;
        memset(&pk, 0, sizeof pk);
        memset(&dq, 0, sizeof dq);
        pk_ok = EventAvail(everyEvent, &pk);
        if (!GetNextEvent(everyEvent, &dq)) {
            break;
        }
        if (pk_ok && pk.what == dq.what && pk.message == dq.message) {
            peek_matches++;
        }
        append_ev(order, sizeof order, &pos, count, &dq, false);
        record_transcript_slot(1u, (uint16_t)count, (uint16_t)dq.what, 0u,
                               (uint32_t)dq.message, 0, kFlagDequeued);
        count++;
    }
    if (count == 0u) {
        strcpy(order, "none");
    }

    memset(&ev, 0, sizeof ev);
    post_drain_avail = EventAvail(everyEvent, &ev);
    t1 = TickCount();

    jline(j, "case.fifo_peek_dequeue.empty_avail=%d", empty_avail ? 1 : 0);
    jline(j, "case.fifo_peek_dequeue.post_errs=%d,%d,%d,%d,%d",
          (int)e0, (int)e1, (int)e2, (int)e3, (int)e4);
    jline(j, "case.fifo_peek_dequeue.qel1_addr=0x%08lx", (unsigned long)(uintptr_t)qel1);
    jline(j, "case.fifo_peek_dequeue.qel3_addr=0x%08lx", (unsigned long)(uintptr_t)qel3);
    jline(j, "case.fifo_peek_dequeue.ppost_qel_valid=%d", qel_valid ? 1 : 0);
    jline(j, "case.fifo_peek_dequeue.peek1_ret=%d", p1_ok ? 1 : 0);
    jline(j, "case.fifo_peek_dequeue.peek1_event=%d:0x%08lx",
          (int)peek1.what, (unsigned long)(uint32_t)peek1.message);
    jline(j, "case.fifo_peek_dequeue.peek2_ret=%d", p2_ok ? 1 : 0);
    jline(j, "case.fifo_peek_dequeue.peek2_event=%d:0x%08lx",
          (int)peek2.what, (unsigned long)(uint32_t)peek2.message);
    jline(j, "case.fifo_peek_dequeue.peek_non_destructive=%d",
          (p1_ok && p2_ok && peek1.what == peek2.what && peek1.message == peek2.message) ? 1 : 0);
    jline(j, "case.fifo_peek_dequeue.peek_match_count=%lu", (unsigned long)peek_matches);
    jline(j, "case.fifo_peek_dequeue.dequeue_count=%lu", (unsigned long)count);
    jline(j, "case.fifo_peek_dequeue.dequeue_order=%s", order);
    jline(j, "case.fifo_peek_dequeue.post_drain_empty=%d", (!post_drain_avail && ev.what == nullEvent) ? 1 : 0);
    jline(j, "case.fifo_peek_dequeue.elapsed_ticks=%lu", (unsigned long)(t1 - t0));

    if (empty_avail || e0 != noErr || e1 != noErr || e2 != noErr || e3 != noErr || e4 != noErr ||
        !qel_valid || !p1_ok || !p2_ok || peek1.what != keyDown || peek1.message != kMsgFifoKeyDown ||
        peek2.what != keyDown || peek2.message != kMsgFifoKeyDown ||
        peek_matches != 5u || count != 5u || post_drain_avail || ev.what != nullEvent ||
        strcmp(order, "3:0x00000041,4:0x00000142,5:0x00000243,12:0x41505031,13:0x41505032") != 0) {
        *self_ok = false;
    }
}

/* ---- Case 2: Mask filtering leaves masked-out events queued in FIFO order ---- */
static void run_mask_filtering(Journal *j, Boolean *self_ok)
{
    static const INTEGER kMasks[5] = {
        app1Mask, keyUpMask, app2Mask, keyDownMask, everyEvent
    };
    EventRecord ev, peek_app2, peek_app1_after;
    OSErr e0, e1, e2, e3, e4;
    Boolean peek_app2_ok, peek_app1_ok, post_drain_avail;
    unsigned long t0, t1;
    uint32_t count = 0u;
    char order[512];
    size_t pos = 0u;
    int i;

    t0 = TickCount();
    drain_event_queue();

    e0 = PostEvent(keyDown, kMsgMaskKeyDown1);
    e1 = PostEvent(app1Evt, kMsgMaskApp1);
    e2 = PostEvent(keyUp,   kMsgMaskKeyUp);
    e3 = PostEvent(app2Evt, kMsgMaskApp2);
    e4 = PostEvent(keyDown, kMsgMaskKeyDown2);

    memset(&peek_app2, 0, sizeof peek_app2);
    peek_app2_ok = EventAvail(app2Mask, &peek_app2);

    order[0] = '\0';
    peek_app1_ok = true;
    memset(&peek_app1_after, 0, sizeof peek_app1_after);
    for (i = 0; i < 5; ++i) {
        memset(&ev, 0, sizeof ev);
        if (GetNextEvent(kMasks[i], &ev)) {
            append_ev(order, sizeof order, &pos, count, &ev, false);
            record_transcript_slot(2u, (uint16_t)count, (uint16_t)ev.what, 0u,
                                   (uint32_t)ev.message, 0, kFlagDequeued);
            count++;
        }
        if (i == 0) {
            peek_app1_ok = EventAvail(app1Mask, &peek_app1_after);
        }
    }
    if (count == 0u) {
        strcpy(order, "none");
    }

    memset(&ev, 0, sizeof ev);
    post_drain_avail = EventAvail(everyEvent, &ev);
    t1 = TickCount();

    jline(j, "case.mask_filtering.post_errs=%d,%d,%d,%d,%d",
          (int)e0, (int)e1, (int)e2, (int)e3, (int)e4);
    jline(j, "case.mask_filtering.masked_peek_app2=%d:%d:0x%08lx",
          peek_app2_ok ? 1 : 0, (int)peek_app2.what, (unsigned long)(uint32_t)peek_app2.message);
    jline(j, "case.mask_filtering.app1_absent_after_dequeue=%d",
          (!peek_app1_ok && peek_app1_after.what == nullEvent) ? 1 : 0);
    jline(j, "case.mask_filtering.dequeue_count=%lu", (unsigned long)count);
    jline(j, "case.mask_filtering.dequeue_order=%s", order);
    jline(j, "case.mask_filtering.post_drain_empty=%d", (!post_drain_avail && ev.what == nullEvent) ? 1 : 0);
    jline(j, "case.mask_filtering.elapsed_ticks=%lu", (unsigned long)(t1 - t0));

    if (e0 != noErr || e1 != noErr || e2 != noErr || e3 != noErr || e4 != noErr ||
        !peek_app2_ok || peek_app2.what != app2Evt || peek_app2.message != kMsgMaskApp2 ||
        peek_app1_ok || peek_app1_after.what != nullEvent ||
        count != 5u || post_drain_avail || ev.what != nullEvent ||
        strcmp(order, "12:0x4d313031,4:0x00001142,13:0x4d323032,3:0x00001041,3:0x00001243") != 0) {
        *self_ok = false;
    }
}

/* ---- Case 3: Modifier preservation & FlushEvents(mask, stopMask) semantics ---- */
static void run_modifier_and_flush_stop(Journal *j, Boolean *self_ok)
{
    EvQElPtr q0 = NULL, q1 = NULL, q2 = NULL, q3 = NULL, q4 = NULL;
    OSErr e0, e1, e2, e3, e4;
    OSErr s0, s1, s2, s3;
    EventRecord ev;
    Boolean post_drain_avail;
    Boolean peek_mods_match = true;
    unsigned long t0, t1;
    uint32_t surv_count = 0u, sel_count = 0u;
    char surv_order[512];
    char sel_order[512];
    size_t spos = 0u, selpos = 0u;
    int i;

    t0 = TickCount();
    drain_event_queue();

    e0 = PPostEvent(keyDown, kMsgFlushDrop1, &q0);
    if (e0 == noErr && q0 != NULL) q0->evtQModifiers = (INTEGER)kModDrop1;

    e1 = PPostEvent(keyUp, kMsgFlushDrop2, &q1);
    if (e1 == noErr && q1 != NULL) q1->evtQModifiers = (INTEGER)kModDrop2;

    e2 = PPostEvent(app1Evt, kMsgFlushStopApp1, &q2);
    if (e2 == noErr && q2 != NULL) q2->evtQModifiers = (INTEGER)kModStopApp1;

    e3 = PPostEvent(keyDown, kMsgFlushKeepKey, &q3);
    if (e3 == noErr && q3 != NULL) q3->evtQModifiers = (INTEGER)kModKeepKey;

    e4 = PPostEvent(app2Evt, kMsgFlushKeepApp2, &q4);
    if (e4 == noErr && q4 != NULL) q4->evtQModifiers = (INTEGER)kModKeepApp2;

    /* Flush all events up to (not including) app1Mask. Must drop q0 and q1,
     * halt at q2, and leave q2, q3 (keyDown!), and q4 intact with modifiers. */
    FlushEvents(everyEvent, app1Mask);

    surv_order[0] = '\0';
    for (i = 0; i < 10; ++i) {
        EventRecord pk, dq;
        Boolean pk_ok;
        memset(&pk, 0, sizeof pk);
        memset(&dq, 0, sizeof dq);
        pk_ok = EventAvail(everyEvent, &pk);
        if (!GetNextEvent(everyEvent, &dq)) {
            break;
        }
        if (!pk_ok || pk.what != dq.what || pk.message != dq.message || pk.modifiers != dq.modifiers) {
            peek_mods_match = false;
        }
        append_ev(surv_order, sizeof surv_order, &spos, surv_count, &dq, true);
        record_transcript_slot(3u, (uint16_t)surv_count, (uint16_t)dq.what,
                               (uint16_t)dq.modifiers, (uint32_t)dq.message, 0, kFlagDequeuedMod);
        surv_count++;
    }
    if (surv_count == 0u) {
        strcpy(surv_order, "none");
        peek_mods_match = false;
    }

    /* Second sub-check: selective FlushEvents(keyDownMask, 0) removes only
     * keyDown events across the entire queue while preserving app2Evt and keyUp. */
    s0 = PostEvent(keyDown, kMsgSelDrop1);
    s1 = PostEvent(app2Evt, kMsgSelSurvApp2);
    s2 = PostEvent(keyDown, kMsgSelDrop2);
    s3 = PostEvent(keyUp,   kMsgSelSurvKeyUp);

    FlushEvents(keyDownMask, 0);

    sel_order[0] = '\0';
    for (i = 0; i < 10; ++i) {
        memset(&ev, 0, sizeof ev);
        if (!GetNextEvent(everyEvent, &ev)) {
            break;
        }
        append_ev(sel_order, sizeof sel_order, &selpos, sel_count, &ev, false);
        record_transcript_slot(3u, (uint16_t)(3u + sel_count), (uint16_t)ev.what,
                               0u, (uint32_t)ev.message, 0, kFlagDequeued);
        sel_count++;
    }
    if (sel_count == 0u) {
        strcpy(sel_order, "none");
    }

    memset(&ev, 0, sizeof ev);
    post_drain_avail = EventAvail(everyEvent, &ev);
    t1 = TickCount();

    jline(j, "case.modifier_and_flush_stop.post_errs=%d,%d,%d,%d,%d",
          (int)e0, (int)e1, (int)e2, (int)e3, (int)e4);
    jline(j, "case.modifier_and_flush_stop.qel_stop_addr=0x%08lx", (unsigned long)(uintptr_t)q2);
    jline(j, "case.modifier_and_flush_stop.survivor_count=%lu", (unsigned long)surv_count);
    jline(j, "case.modifier_and_flush_stop.survivor_order=%s", surv_order);
    jline(j, "case.modifier_and_flush_stop.peek_modifiers_match=%d", peek_mods_match ? 1 : 0);
    jline(j, "case.modifier_and_flush_stop.selective_post_errs=%d,%d,%d,%d",
          (int)s0, (int)s1, (int)s2, (int)s3);
    jline(j, "case.modifier_and_flush_stop.selective_flush_count=%lu", (unsigned long)sel_count);
    jline(j, "case.modifier_and_flush_stop.selective_flush_order=%s", sel_order);
    jline(j, "case.modifier_and_flush_stop.post_drain_empty=%d",
          (!post_drain_avail && ev.what == nullEvent) ? 1 : 0);
    jline(j, "case.modifier_and_flush_stop.elapsed_ticks=%lu", (unsigned long)(t1 - t0));

    if (e0 != noErr || e1 != noErr || e2 != noErr || e3 != noErr || e4 != noErr ||
        s0 != noErr || s1 != noErr || s2 != noErr || s3 != noErr ||
        surv_count != 3u || !peek_mods_match ||
        strcmp(surv_order, "12:0x53544f50:0x1180,3:0x00002243:0x0a80,13:0x4b454550:0x1280") != 0 ||
        sel_count != 2u ||
        strcmp(sel_order, "13:0x53555256,4:0x00003246") != 0 ||
        post_drain_avail || ev.what != nullEvent) {
        *self_ok = false;
    }
}

/* ---- Case 4: SetEventMask -> evtNotEnb (1) OSErr checks + clean everyEvent restore ---- */
static void run_mask_oserr(Journal *j, Boolean *self_ok)
{
    static const uint16_t kMaskAll = 0xFFFFu;
    INTEGER restricted = (INTEGER)(kMaskAll & ~(uint16_t)(app1Mask | keyUpMask));
    EvQElPtr qel_blocked = NULL, qel_restored = NULL;
    OSErr err_blk_app1, err_blk_keyup, err_ok_keydown, err_ok_app2;
    OSErr err_rest_app1, err_rest_keyup;
    EventRecord ev;
    Boolean restored_qel_valid, post_drain_avail;
    unsigned long t0, t1;
    uint32_t allowed_count = 0u, restored_count = 0u;
    char allowed_order[256];
    char restored_order[256];
    size_t apos = 0u, rpos = 0u;
    int i;

    t0 = TickCount();
    drain_event_queue();

    SetEventMask(restricted);
    err_blk_app1 = PostEvent(app1Evt, kMsgErrBlkApp1);
    err_blk_keyup = PPostEvent(keyUp, kMsgErrBlkKeyUp, &qel_blocked);
    err_ok_keydown = PostEvent(keyDown, kMsgErrOkKeyDown);
    err_ok_app2 = PostEvent(app2Evt, kMsgErrOkApp2);

    record_transcript_slot(4u, 0u, (uint16_t)app1Evt, 0u, (uint32_t)kMsgErrBlkApp1,
                           (int16_t)err_blk_app1, kFlagBlockedErr);
    record_transcript_slot(4u, 1u, (uint16_t)keyUp, 0u, (uint32_t)kMsgErrBlkKeyUp,
                           (int16_t)err_blk_keyup, kFlagBlockedErr);

    allowed_order[0] = '\0';
    for (i = 0; i < 10; ++i) {
        memset(&ev, 0, sizeof ev);
        if (!GetNextEvent(everyEvent, &ev)) {
            break;
        }
        append_ev(allowed_order, sizeof allowed_order, &apos, allowed_count, &ev, false);
        record_transcript_slot(4u, (uint16_t)(2u + allowed_count), (uint16_t)ev.what,
                               0u, (uint32_t)ev.message, 0, kFlagDequeued);
        allowed_count++;
    }
    if (allowed_count == 0u) {
        strcpy(allowed_order, "none");
    }

    /* Restore everyEvent cleanly and confirm previously blocked event types post. */
    SetEventMask(everyEvent);
    err_rest_app1 = PostEvent(app1Evt, kMsgErrRestApp1);
    err_rest_keyup = PPostEvent(keyUp, kMsgErrRestKeyUp, &qel_restored);
    restored_qel_valid = (qel_restored != NULL && qel_restored->evtQWhat == keyUp &&
                          qel_restored->evtQMessage == kMsgErrRestKeyUp);

    restored_order[0] = '\0';
    for (i = 0; i < 10; ++i) {
        memset(&ev, 0, sizeof ev);
        if (!GetNextEvent(everyEvent, &ev)) {
            break;
        }
        append_ev(restored_order, sizeof restored_order, &rpos, restored_count, &ev, false);
        record_transcript_slot(4u, (uint16_t)(4u + restored_count), (uint16_t)ev.what,
                               0u, (uint32_t)ev.message, 0, kFlagDequeued);
        restored_count++;
    }
    if (restored_count == 0u) {
        strcpy(restored_order, "none");
    }

    memset(&ev, 0, sizeof ev);
    post_drain_avail = EventAvail(everyEvent, &ev);
    t1 = TickCount();

    jline(j, "case.mask_oserr.blocked_app1_err=%d", (int)err_blk_app1);
    jline(j, "case.mask_oserr.blocked_keyup_err=%d", (int)err_blk_keyup);
    jline(j, "case.mask_oserr.allowed_keydown_err=%d", (int)err_ok_keydown);
    jline(j, "case.mask_oserr.allowed_app2_err=%d", (int)err_ok_app2);
    jline(j, "case.mask_oserr.allowed_dequeue_count=%lu", (unsigned long)allowed_count);
    jline(j, "case.mask_oserr.allowed_dequeue_order=%s", allowed_order);
    jline(j, "case.mask_oserr.restored_app1_err=%d", (int)err_rest_app1);
    jline(j, "case.mask_oserr.restored_keyup_err=%d", (int)err_rest_keyup);
    jline(j, "case.mask_oserr.qel_restored_addr=0x%08lx", (unsigned long)(uintptr_t)qel_restored);
    jline(j, "case.mask_oserr.restored_qel_valid=%d", restored_qel_valid ? 1 : 0);
    jline(j, "case.mask_oserr.restored_dequeue_count=%lu", (unsigned long)restored_count);
    jline(j, "case.mask_oserr.restored_dequeue_order=%s", restored_order);
    jline(j, "case.mask_oserr.post_drain_empty=%d",
          (!post_drain_avail && ev.what == nullEvent) ? 1 : 0);
    jline(j, "case.mask_oserr.elapsed_ticks=%lu", (unsigned long)(t1 - t0));

    if (err_blk_app1 != evtNotEnb || err_blk_keyup != evtNotEnb ||
        err_ok_keydown != noErr || err_ok_app2 != noErr ||
        allowed_count != 2u || strcmp(allowed_order, "3:0x00004141,13:0x4f4b3232") != 0 ||
        err_rest_app1 != noErr || err_rest_keyup != noErr || !restored_qel_valid ||
        restored_count != 2u || strcmp(restored_order, "12:0x52535431,4:0x00004242") != 0 ||
        post_drain_avail || ev.what != nullEvent) {
        *self_ok = false;
    }
}

static void emit_transcript_audit(Journal *j, Boolean *self_ok)
{
    static char hex[2u * kDumpRowBytes + 1u];
    char head_sha[65], payload_sha[65], tail_sha[65];
    unsigned long head_changed = 0ul, tail_changed = 0ul;
    uint32_t i, row = 0u, pos = 0u;

    sha256_buffer_hex(g_transcript_buf, (uint32_t)kGuardBytes, head_sha);
    sha256_buffer_hex(g_transcript_buf + kGuardBytes, (uint32_t)kTranscriptBytes, payload_sha);
    sha256_buffer_hex(g_transcript_buf + kGuardBytes + kTranscriptBytes,
                      (uint32_t)kGuardBytes, tail_sha);

    for (i = 0u; i < (uint32_t)kGuardBytes; ++i) {
        if (g_transcript_buf[i] != sentinel_byte(i)) {
            head_changed++;
        }
        if (g_transcript_buf[kGuardBytes + kTranscriptBytes + i] !=
            sentinel_byte((uint32_t)(kGuardBytes + kTranscriptBytes) + i)) {
            tail_changed++;
        }
    }

    jline(j, "case.transcript.payload_bytes=%lu", (unsigned long)kTranscriptBytes);
    jline(j, "case.transcript.guard_bytes=%d", (int)kGuardBytes);
    jline(j, "case.transcript.slot_count=%lu", (unsigned long)g_transcript_pos);
    jline(j, "case.transcript.head_guard_sha256=%s", head_sha);
    jline(j, "case.transcript.transcript_sha256=%s", payload_sha);
    jline(j, "case.transcript.tail_guard_sha256=%s", tail_sha);
    jline(j, "case.transcript.self_head_guard_changed_bytes=%lu", head_changed);
    jline(j, "case.transcript.self_tail_guard_changed_bytes=%lu", tail_changed);

    hex_bytes(g_transcript_buf, (uint32_t)kGuardBytes, hex);
    jline(j, "dump.transcript.r%02lu=%s", (unsigned long)row++, hex);
    while (pos < (uint32_t)kTranscriptBytes) {
        uint32_t chunk = (uint32_t)kTranscriptBytes - pos;
        if (chunk > (uint32_t)kDumpRowBytes) {
            chunk = (uint32_t)kDumpRowBytes;
        }
        hex_bytes(g_transcript_buf + kGuardBytes + pos, chunk, hex);
        jline(j, "dump.transcript.r%02lu=%s", (unsigned long)row++, hex);
        pos += chunk;
    }
    hex_bytes(g_transcript_buf + kGuardBytes + kTranscriptBytes, (uint32_t)kGuardBytes, hex);
    jline(j, "dump.transcript.tail=%s", hex);

    if (g_transcript_pos != (uint32_t)kTranscriptSlots ||
        head_changed != 0ul || tail_changed != 0ul) {
        *self_ok = false;
    }
}

static void hold_result_window(Boolean ok)
{
    Rect r = {60, 40, 120, 340};
    WindowPtr w = NewCWindow(NULL, &r,
                             ok ? (ConstStringPtr)"\021API EventMgr Done"
                                : (ConstStringPtr)"\021API EventMgr Fail",
                             true, 4 /* noGrowDocProc */, (WindowPtr)-1L, false, 0);
    unsigned long deadline = TickCount() + kHoldTicks;

    while ((long)(TickCount() - deadline) < 0) {
        EventRecord ev;
        if (WaitNextEvent(everyEvent, &ev, 6, NULL)) {
            if (ev.what == keyDown || ev.what == autoKey || ev.what == mouseDown) {
                break;
            }
            if (ev.what == updateEvt) {
                BeginUpdate((WindowPtr)ev.message);
                EndUpdate((WindowPtr)ev.message);
            }
        }
    }
    if (w != NULL) {
        DisposeWindow(w);
    }
}

int main(void)
{
    Journal j;
    Boolean self_ok = true;
    Boolean complete = true;

    InitGraf(&qd.thePort);
    InitFonts();
    InitWindows();
    InitMenus();
    TEInit();
    InitDialogs(NULL);
    InitCursor();

    if (!journal_open(&j)) {
        hold_result_window(false);
        return 1;
    }

    init_guarded_transcript();

    jline(&j, "schema=%s", PROBE_SCHEMA);
    jline(&j, "probe_status=started");
    jline(&j, "probe_id=%s", PROBE_ID);
    emit_probe_sha256(&j);
    jline(&j, "input_seed=0x%08lx", (unsigned long)kInputSeed);
    jline(&j, "ticks_start=%lu", (unsigned long)TickCount());
    emit_gestalt(&j, "gestalt_machine", 'mach', 0);
    emit_gestalt(&j, "os_version", 'sysv', 4);
    emit_gestalt(&j, "rom_version", 'romv', 4);
    {
        LONGINT vm = 0;
        OSErr err = Gestalt('vm  ', &vm);
        if (err != noErr) {
            jline(&j, "vm_state=unavailable(err=%d)", (int)err);
        } else {
            jline(&j, "vm_state=%s", (vm & 1) ? "on" : "off");
        }
    }
    emit_extensions(&j);
    emit_display(&j);
    emit_route(&j);
    jline(&j, "case_count=4");

    run_fifo_peek_dequeue(&j, &self_ok);
    run_mask_filtering(&j, &self_ok);
    run_modifier_and_flush_stop(&j, &self_ok);
    run_mask_oserr(&j, &self_ok);
    emit_transcript_audit(&j, &self_ok);

    /* Ensure system event mask is restored cleanly before exiting. */
    SetEventMask(everyEvent);
    FlushEvents(everyEvent, 0);

    jline(&j, "ticks_end=%lu", (unsigned long)TickCount());
    jline(&j, "self_check=%s", self_ok ? "pass" : "fail");
    complete = complete && !j.io_failed;
    jline(&j, "probe_status=%s", complete ? "complete" : "incomplete");
    journal_close(&j);
    hold_result_window(complete && self_ok);
    return (complete && self_ok) ? 0 : 1;
}
