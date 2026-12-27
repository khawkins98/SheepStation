/*
 * api_compat_sound_probe.c - Issue #205 Section 9B Sound Manager pilot probe.
 *
 * Exercises deterministic Mac OS 9 Sound Manager operations (version query,
 * channel lifecycle, 16-bit stereo ExtSoundHeader and 8-bit mono SoundHeader
 * playback, ordered callBackCmd delivery, flushCmd/quietCmd cancellation,
 * guest PCM buffer ownership with head/tail guards, and safe invalid-call
 * OSErr codes) with zero exact wall-clock duration assertions.
 *
 * Portability contract (checked by tools/tests/test_api_compat.py): this file
 * uses only documented Mac OS 9 Toolbox, Sound Manager, File Manager, Gestalt,
 * Process Manager, Mixed Mode and Name Registry calls. It includes no
 * SheepStation testbench header, reads no host low-memory signature, executes
 * no emulator opcode and contains no inline assembly, so the exact same PEF
 * binary runs unmodified on a physical PowerPC Mac OS 9.2.2 machine and inside
 * SheepStation. Results go to "api_compat_probe.txt" on a volume named
 * "TestOut" when one is mounted, otherwise beside the application.
 *
 * Route classification reads only the public Name Registry: SheepStation
 * currently has no host-native Sound Manager mixing service, so when public
 * display properties identify SheepStation the probe reports
 * "sheepstation-guest-fallback" (stock Mac OS 9 Sound Manager over emulated
 * Core99 AWACS). Otherwise it reports "hardware-ppc-922"; the host comparator
 * requires an operator attestation before accepting a hardware reference, so
 * this label alone never promotes a capture to a reference.
 */
#include <Multiverse.h>

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define PROBE_ID "snd-mgr-channel-callback-v1"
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
    kInputSeed = 0x5EED500Du,
    kGuardBytes = 64,
    kDumpRowBytes = 256,
    kPcm16Frames = 1024,
    kPcm16Channels = 2,
    kPcm16Bytes = kPcm16Frames * kPcm16Channels * 2, /* 4096 bytes */
    kPcm8Frames = 1024,
    kPcm8Bytes = kPcm8Frames,                        /* 1024 bytes */
    kPcmFlushFrames = 8192,
    kPcmFlushBytes = kPcmFlushFrames,                /* 8192 bytes */
    kSampleRate22050 = 0x56220000L,                  /* 22050 Hz Fixed */
    kMiddleC = 60,
    kInitStereo = 0x00C0L,
    kMaxCallbacks = 16,
    kWaitSeqTicks = 600u,
    kWaitFlushTicks = 300u,
    kWaitIdleTicks = 60u,
    kOnSystemDiskVRef = -32768,
    kCapsMagic = 0x53534443u, /* 'SSDC' */
    kHoldTicks = 1800u
};

/* Callback tokens (deterministic 16-bit param1 and 32-bit param2 values). */
enum {
    kCbSeq1P1 = 0x1001,
    kCbSeq1P2 = 0x534E4431L, /* 'SND1' */
    kCbSeq2P1 = 0x1002,
    kCbSeq2P2 = 0x534E4432L, /* 'SND2' */
    kCbSeq3P1 = 0x1003,
    kCbSeq3P2 = 0x534E4433L, /* 'SND3' */
    kCbSeq4P1 = 0x1004,
    kCbSeq4P2 = 0x534E4434L, /* 'SND4' */
    kCbFlushedP1 = 0x2001,
    kCbFlushedP2 = 0x464C5348L, /* 'FLSH' */
    kCbPostQuietP1 = 0x2002,
    kCbPostQuietP2 = 0x51554954L /* 'QUIT' */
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

/* ---- deterministic PCM and guard generators shared with the host model ---- */
static uint32_t mix32(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

static uint8_t sentinel_byte(uint32_t offset)
{
    return (uint8_t)(((offset * 0x9Du) ^ 0xC3u) & 0xFFu);
}

static int16_t pcm16_sample(uint32_t frame, uint32_t ch)
{
    uint32_t v = mix32(kInputSeed ^ (0x16000000u | (frame << 1) | ch));
    return (int16_t)((int32_t)(v & 0x0FFFu) - 2048);
}

static uint8_t pcm8_mono_sample(uint32_t frame)
{
    uint32_t v = mix32(kInputSeed ^ (0x08000000u | frame));
    return (uint8_t)(0x70u + (v & 0x1Fu));
}

static uint8_t pcm8_flush_sample(uint32_t frame)
{
    uint32_t v = mix32(kInputSeed ^ (0xF1000000u | frame));
    return (uint8_t)(0x78u + (v & 0x0Fu));
}

/* Guarded static buffers: [64B head guard][PCM payload][64B tail guard]. */
static uint8_t g_pcm16_buf[kGuardBytes + kPcm16Bytes + kGuardBytes];
static uint8_t g_pcm8_buf[kGuardBytes + kPcm8Bytes + kGuardBytes];
static uint8_t g_pcm8_flush_buf[kGuardBytes + kPcmFlushBytes + kGuardBytes];

static void fill_guarded_pcm16(uint8_t *buf)
{
    uint32_t i;
    for (i = 0u; i < (uint32_t)kGuardBytes; ++i) {
        buf[i] = sentinel_byte(i);
        buf[kGuardBytes + kPcm16Bytes + i] = sentinel_byte((uint32_t)(kGuardBytes + kPcm16Bytes) + i);
    }
    for (i = 0u; i < (uint32_t)kPcm16Frames; ++i) {
        int16_t left = pcm16_sample(i, 0u);
        int16_t right = pcm16_sample(i, 1u);
        uint32_t off = (uint32_t)kGuardBytes + i * 4u;
        buf[off + 0u] = (uint8_t)((uint16_t)left >> 8);
        buf[off + 1u] = (uint8_t)((uint16_t)left & 0xFFu);
        buf[off + 2u] = (uint8_t)((uint16_t)right >> 8);
        buf[off + 3u] = (uint8_t)((uint16_t)right & 0xFFu);
    }
}

static void fill_guarded_pcm8(uint8_t *buf, uint32_t frames, Boolean is_flush)
{
    uint32_t i;
    for (i = 0u; i < (uint32_t)kGuardBytes; ++i) {
        buf[i] = sentinel_byte(i);
        buf[kGuardBytes + frames + i] = sentinel_byte((uint32_t)kGuardBytes + frames + i);
    }
    for (i = 0u; i < frames; ++i) {
        buf[kGuardBytes + i] = is_flush ? pcm8_flush_sample(i) : pcm8_mono_sample(i);
    }
}

/* ---- interrupt-safe Sound Manager callback log ---- */
typedef struct CbEvent {
    uint16_t cmd;
    uint16_t param1;
    uint32_t param2;
    uint8_t chan_match;
} CbEvent;

static volatile SndChannelPtr g_expected_chan = NULL;
static volatile uint32_t g_cb_count = 0u;
static volatile CbEvent g_cb_events[kMaxCallbacks];

static void reset_cb_log(SndChannelPtr chan)
{
    uint32_t i;
    g_expected_chan = chan;
    g_cb_count = 0u;
    for (i = 0u; i < (uint32_t)kMaxCallbacks; ++i) {
        g_cb_events[i].cmd = 0u;
        g_cb_events[i].param1 = 0u;
        g_cb_events[i].param2 = 0u;
        g_cb_events[i].chan_match = 0u;
    }
}

/* Runs at Sound Manager interrupt/deferred-task time: pure memory writes only. */
static pascal void snd_callback(SndChannel *chan, SndCommand *cmd)
{
    uint32_t idx = g_cb_count;
    if (idx < (uint32_t)kMaxCallbacks) {
        g_cb_events[idx].cmd = (cmd != NULL) ? (uint16_t)cmd->cmd : 0u;
        g_cb_events[idx].param1 = (cmd != NULL) ? (uint16_t)cmd->param1 : 0u;
        g_cb_events[idx].param2 = (cmd != NULL) ? (uint32_t)cmd->param2 : 0u;
        g_cb_events[idx].chan_match = (chan == g_expected_chan) ? 1u : 0u;
    }
    g_cb_count = idx + 1u;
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
            /* No host-native Sound Manager mixing path exists; stock Mac OS 9
             * Sound Manager runs in the guest over emulated Core99 AWACS. */
            route = "sheepstation-guest-fallback";
            strcpy(basis, "nr-guest-sound-manager:awacs");
        }
    }
    (void)RegistryEntryIDDispose(&node);
    jline(j, "video_model=%s", model[0] ? model : "unavailable");
    jline(j, "active_route=%s", route);
    jline(j, "route_basis=%s", basis);
    read_route_hint(hint, sizeof hint);
    jline(j, "declared_route=%s", hint[0] ? hint : "none");
}

/* ---- Sound Manager helpers ---- */
static Boolean wait_for_callbacks(SndChannelPtr chan, uint32_t want_count, uint32_t max_ticks)
{
    unsigned long deadline = TickCount() + max_ticks;
    EventRecord ev;

    while (g_cb_count < want_count) {
        if ((long)(TickCount() - deadline) >= 0) {
            return false;
        }
        (void)WaitNextEvent(0, &ev, 1, NULL);
    }
    /* Wait briefly for Sound Manager to mark the channel non-busy after the
     * final callback fires so SCStatus.scChannelBusy is deterministic. */
    deadline = TickCount() + kWaitIdleTicks;
    for (;;) {
        SCStatus st;
        memset(&st, 0, sizeof st);
        if (SndChannelStatus(chan, (INTEGER)sizeof st, &st) != noErr || !st.scChannelBusy) {
            break;
        }
        if ((long)(TickCount() - deadline) >= 0) {
            break;
        }
        (void)WaitNextEvent(0, &ev, 1, NULL);
    }
    return true;
}

static void format_callback_order(char *out, size_t cap)
{
    uint32_t count = g_cb_count;
    uint32_t shown = count < (uint32_t)kMaxCallbacks ? count : (uint32_t)kMaxCallbacks;
    size_t pos = 0u;
    uint32_t i;

    if (shown == 0u) {
        snprintf(out, cap, "none");
        return;
    }
    out[0] = '\0';
    for (i = 0u; i < shown; ++i) {
        int n = snprintf(out + pos, cap - pos, "%s%u:0x%04x:0x%08lx:%u",
                         (i == 0u) ? "" : ",",
                         (unsigned)g_cb_events[i].cmd,
                         (unsigned)g_cb_events[i].param1,
                         (unsigned long)g_cb_events[i].param2,
                         (unsigned)g_cb_events[i].chan_match);
        if (n < 0 || (size_t)n >= cap - pos) {
            break;
        }
        pos += (size_t)n;
    }
}

static void emit_buffer_audit(Journal *j, const char *name, const uint8_t *buf, uint32_t pcm_bytes,
                              const char pre_sha[65], int kind, Boolean *self_ok)
{
    static char hex[2u * kDumpRowBytes + 1u];
    char post_sha[65], head_sha[65], tail_sha[65];
    unsigned long pcm_changed = 0ul, head_changed = 0ul, tail_changed = 0ul;
    uint32_t i;
    uint32_t row = 0u;
    uint32_t pos = 0u;

    sha256_buffer_hex(buf, (uint32_t)kGuardBytes, head_sha);
    sha256_buffer_hex(buf + kGuardBytes, pcm_bytes, post_sha);
    sha256_buffer_hex(buf + kGuardBytes + pcm_bytes, (uint32_t)kGuardBytes, tail_sha);

    for (i = 0u; i < (uint32_t)kGuardBytes; ++i) {
        if (buf[i] != sentinel_byte(i)) {
            head_changed++;
        }
        if (buf[kGuardBytes + pcm_bytes + i] !=
            sentinel_byte((uint32_t)kGuardBytes + pcm_bytes + i)) {
            tail_changed++;
        }
    }
    if (kind == 16) {
        for (i = 0u; i < (uint32_t)kPcm16Frames; ++i) {
            int16_t left = pcm16_sample(i, 0u);
            int16_t right = pcm16_sample(i, 1u);
            uint32_t off = (uint32_t)kGuardBytes + i * 4u;
            if (buf[off + 0u] != (uint8_t)((uint16_t)left >> 8)) pcm_changed++;
            if (buf[off + 1u] != (uint8_t)((uint16_t)left & 0xFFu)) pcm_changed++;
            if (buf[off + 2u] != (uint8_t)((uint16_t)right >> 8)) pcm_changed++;
            if (buf[off + 3u] != (uint8_t)((uint16_t)right & 0xFFu)) pcm_changed++;
        }
    } else {
        Boolean is_flush = (kind == 82);
        for (i = 0u; i < pcm_bytes; ++i) {
            uint8_t want = is_flush ? pcm8_flush_sample(i) : pcm8_mono_sample(i);
            if (buf[kGuardBytes + i] != want) {
                pcm_changed++;
            }
        }
    }

    jline(j, "case.%s.pcm_bytes=%lu", name, (unsigned long)pcm_bytes);
    jline(j, "case.%s.guard_bytes=%d", name, (int)kGuardBytes);
    jline(j, "case.%s.pre_pcm_sha256=%s", name, pre_sha);
    jline(j, "case.%s.post_pcm_sha256=%s", name, post_sha);
    jline(j, "case.%s.head_guard_sha256=%s", name, head_sha);
    jline(j, "case.%s.tail_guard_sha256=%s", name, tail_sha);
    jline(j, "case.%s.self_pcm_changed_bytes=%lu", name, pcm_changed);
    jline(j, "case.%s.self_head_guard_changed_bytes=%lu", name, head_changed);
    jline(j, "case.%s.self_tail_guard_changed_bytes=%lu", name, tail_changed);

    /* Dump format: r00 = 64B head guard, r01..rNN = 256B PCM rows, tail = 64B tail guard. */
    hex_bytes(buf, (uint32_t)kGuardBytes, hex);
    jline(j, "dump.%s.r%02lu=%s", name, (unsigned long)row++, hex);
    while (pos < pcm_bytes) {
        uint32_t chunk = pcm_bytes - pos;
        if (chunk > (uint32_t)kDumpRowBytes) {
            chunk = (uint32_t)kDumpRowBytes;
        }
        hex_bytes(buf + kGuardBytes + pos, chunk, hex);
        jline(j, "dump.%s.r%02lu=%s", name, (unsigned long)row++, hex);
        pos += chunk;
    }
    hex_bytes(buf + kGuardBytes + pcm_bytes, (uint32_t)kGuardBytes, hex);
    jline(j, "dump.%s.tail=%s", name, hex);

    if (strcmp(pre_sha, post_sha) != 0 || pcm_changed != 0ul ||
        head_changed != 0ul || tail_changed != 0ul) {
        *self_ok = false;
    }
}

/* ---- Case 1: sequential 16-bit extSH + 8-bit stdSH playback + ordered callbacks ---- */
static void run_seq_playback(Journal *j, SndCallbackUPP cb_upp, Boolean *self_ok)
{
    SndChannelPtr chan = NULL;
    ExtSoundHeader hdr16;
    SoundHeader hdr8;
    SndCommand cmd;
    SCStatus status;
    char pre16[65], pre8[65];
    char order[512];
    OSErr err_new, err_cb1, err_b16, err_cb2, err_b8, err_cb3, err_cb4, err_st, err_disp;
    unsigned long t0, t1;
    Boolean done = false;

    fill_guarded_pcm16(g_pcm16_buf);
    fill_guarded_pcm8(g_pcm8_buf, (uint32_t)kPcm8Frames, false);
    sha256_buffer_hex(g_pcm16_buf + kGuardBytes, (uint32_t)kPcm16Bytes, pre16);
    sha256_buffer_hex(g_pcm8_buf + kGuardBytes, (uint32_t)kPcm8Bytes, pre8);

    memset(&hdr16, 0, sizeof hdr16);
    hdr16.samplePtr = (Ptr)(g_pcm16_buf + kGuardBytes);
    hdr16.numChannels = kPcm16Channels;
    hdr16.sampleRate = kSampleRate22050;
    hdr16.encode = extSH;
    hdr16.baseFrequency = kMiddleC;
    hdr16.numFrames = kPcm16Frames;
    hdr16.sampleSize = 16;

    memset(&hdr8, 0, sizeof hdr8);
    hdr8.samplePtr = (Ptr)(g_pcm8_buf + kGuardBytes);
    hdr8.length = kPcm8Frames;
    hdr8.sampleRate = kSampleRate22050;
    hdr8.encode = stdSH;
    hdr8.baseFrequency = kMiddleC;

    t0 = TickCount();
    err_new = SndNewChannel(&chan, sampledSynth, kInitStereo, cb_upp);
    reset_cb_log(chan);

    err_cb1 = err_b16 = err_cb2 = err_b8 = err_cb3 = err_cb4 = badChannel;
    err_st = err_disp = badChannel;
    memset(&status, 0, sizeof status);

    if (err_new == noErr && chan != NULL) {
        cmd.cmd = callBackCmd; cmd.param1 = kCbSeq1P1; cmd.param2 = kCbSeq1P2;
        err_cb1 = SndDoCommand(chan, &cmd, false);

        cmd.cmd = bufferCmd; cmd.param1 = 0; cmd.param2 = (LONGINT)(uintptr_t)&hdr16;
        err_b16 = SndDoCommand(chan, &cmd, false);

        cmd.cmd = callBackCmd; cmd.param1 = kCbSeq2P1; cmd.param2 = kCbSeq2P2;
        err_cb2 = SndDoCommand(chan, &cmd, false);

        cmd.cmd = bufferCmd; cmd.param1 = 0; cmd.param2 = (LONGINT)(uintptr_t)&hdr8;
        err_b8 = SndDoCommand(chan, &cmd, false);

        cmd.cmd = callBackCmd; cmd.param1 = kCbSeq3P1; cmd.param2 = kCbSeq3P2;
        err_cb3 = SndDoCommand(chan, &cmd, false);

        cmd.cmd = callBackCmd; cmd.param1 = kCbSeq4P1; cmd.param2 = kCbSeq4P2;
        err_cb4 = SndDoCommand(chan, &cmd, false);

        done = wait_for_callbacks(chan, 4u, kWaitSeqTicks);
        err_st = SndChannelStatus(chan, (INTEGER)sizeof status, &status);
        err_disp = SndDisposeChannel(chan, false);
    }
    t1 = TickCount();
    format_callback_order(order, sizeof order);

    jline(j, "case.seq_playback.new_channel_err=%d", (int)err_new);
    jline(j, "case.seq_playback.chan_addr=0x%08lx", (unsigned long)(uintptr_t)chan);
    jline(j, "case.seq_playback.pcm16_addr=0x%08lx", (unsigned long)(uintptr_t)(g_pcm16_buf + kGuardBytes));
    jline(j, "case.seq_playback.pcm8_addr=0x%08lx", (unsigned long)(uintptr_t)(g_pcm8_buf + kGuardBytes));
    jline(j, "case.seq_playback.pcm16_format=extSH/22050Hz/2ch/16bit/1024f");
    jline(j, "case.seq_playback.pcm8_format=stdSH/22050Hz/1ch/8bit/1024f");
    jline(j, "case.seq_playback.cmd_cb1_err=%d", (int)err_cb1);
    jline(j, "case.seq_playback.cmd_buf16_err=%d", (int)err_b16);
    jline(j, "case.seq_playback.cmd_cb2_err=%d", (int)err_cb2);
    jline(j, "case.seq_playback.cmd_buf8_err=%d", (int)err_b8);
    jline(j, "case.seq_playback.cmd_cb3_err=%d", (int)err_cb3);
    jline(j, "case.seq_playback.cmd_cb4_err=%d", (int)err_cb4);
    jline(j, "case.seq_playback.timed_out=%d", done ? 0 : 1);
    jline(j, "case.seq_playback.elapsed_ticks=%lu", (unsigned long)(t1 - t0));
    jline(j, "case.seq_playback.status_err=%d", (int)err_st);
    jline(j, "case.seq_playback.status_busy=%d", status.scChannelBusy ? 1 : 0);
    jline(j, "case.seq_playback.status_paused=%d", status.scChannelPaused ? 1 : 0);
    jline(j, "case.seq_playback.dispose_err=%d", (int)err_disp);
    jline(j, "case.seq_playback.callback_count=%lu", (unsigned long)g_cb_count);
    jline(j, "case.seq_playback.callback_order=%s", order);

    emit_buffer_audit(j, "pcm16_stereo", g_pcm16_buf, (uint32_t)kPcm16Bytes, pre16, 16, self_ok);
    emit_buffer_audit(j, "pcm8_mono", g_pcm8_buf, (uint32_t)kPcm8Bytes, pre8, 81, self_ok);

    if (err_new != noErr || err_cb1 != noErr || err_b16 != noErr || err_cb2 != noErr ||
        err_b8 != noErr || err_cb3 != noErr || err_cb4 != noErr || !done ||
        err_st != noErr || status.scChannelBusy || status.scChannelPaused ||
        err_disp != noErr || g_cb_count != 4u ||
        strcmp(order, "13:0x1001:0x534e4431:1,13:0x1002:0x534e4432:1,"
                      "13:0x1003:0x534e4433:1,13:0x1004:0x534e4434:1") != 0) {
        *self_ok = false;
    }
}

/* ---- Case 2: flushCmd + quietCmd cancels queued callback and stops playback ---- */
static void run_flush_quiet(Journal *j, SndCallbackUPP cb_upp, Boolean *self_ok)
{
    SndChannelPtr chan = NULL;
    SoundHeader hdr;
    SndCommand cmd;
    SCStatus status;
    char pre_sha[65];
    char order[512];
    OSErr err_new, err_buf, err_flushed_cb, err_flush, err_quiet, err_post_cb, err_st, err_disp;
    unsigned long t0, t1;
    Boolean done = false;

    fill_guarded_pcm8(g_pcm8_flush_buf, (uint32_t)kPcmFlushFrames, true);
    sha256_buffer_hex(g_pcm8_flush_buf + kGuardBytes, (uint32_t)kPcmFlushBytes, pre_sha);

    memset(&hdr, 0, sizeof hdr);
    hdr.samplePtr = (Ptr)(g_pcm8_flush_buf + kGuardBytes);
    hdr.length = kPcmFlushFrames;
    hdr.sampleRate = kSampleRate22050;
    hdr.encode = stdSH;
    hdr.baseFrequency = kMiddleC;

    t0 = TickCount();
    err_new = SndNewChannel(&chan, sampledSynth, kInitStereo, cb_upp);
    reset_cb_log(chan);

    err_buf = err_flushed_cb = err_flush = err_quiet = err_post_cb = badChannel;
    err_st = err_disp = badChannel;
    memset(&status, 0, sizeof status);

    if (err_new == noErr && chan != NULL) {
        cmd.cmd = bufferCmd; cmd.param1 = 0; cmd.param2 = (LONGINT)(uintptr_t)&hdr;
        err_buf = SndDoCommand(chan, &cmd, false);

        cmd.cmd = callBackCmd; cmd.param1 = kCbFlushedP1; cmd.param2 = kCbFlushedP2;
        err_flushed_cb = SndDoCommand(chan, &cmd, false);

        /* Immediately flush the queued callback and quiet the active buffer. */
        cmd.cmd = flushCmd; cmd.param1 = 0; cmd.param2 = 0;
        err_flush = SndDoImmediate(chan, &cmd);

        cmd.cmd = quietCmd; cmd.param1 = 0; cmd.param2 = 0;
        err_quiet = SndDoImmediate(chan, &cmd);

        /* Queue a post-quiet callback to prove the channel remains healthy. */
        cmd.cmd = callBackCmd; cmd.param1 = kCbPostQuietP1; cmd.param2 = kCbPostQuietP2;
        err_post_cb = SndDoCommand(chan, &cmd, false);

        done = wait_for_callbacks(chan, 1u, kWaitFlushTicks);
        err_st = SndChannelStatus(chan, (INTEGER)sizeof status, &status);
        err_disp = SndDisposeChannel(chan, true);
    }
    t1 = TickCount();
    format_callback_order(order, sizeof order);

    jline(j, "case.flush_quiet.new_channel_err=%d", (int)err_new);
    jline(j, "case.flush_quiet.chan_addr=0x%08lx", (unsigned long)(uintptr_t)chan);
    jline(j, "case.flush_quiet.pcm_flush_addr=0x%08lx",
          (unsigned long)(uintptr_t)(g_pcm8_flush_buf + kGuardBytes));
    jline(j, "case.flush_quiet.pcm_format=stdSH/22050Hz/1ch/8bit/8192f");
    jline(j, "case.flush_quiet.cmd_buf_err=%d", (int)err_buf);
    jline(j, "case.flush_quiet.cmd_flushed_cb_err=%d", (int)err_flushed_cb);
    jline(j, "case.flush_quiet.cmd_flush_err=%d", (int)err_flush);
    jline(j, "case.flush_quiet.cmd_quiet_err=%d", (int)err_quiet);
    jline(j, "case.flush_quiet.cmd_post_cb_err=%d", (int)err_post_cb);
    jline(j, "case.flush_quiet.timed_out=%d", done ? 0 : 1);
    jline(j, "case.flush_quiet.elapsed_ticks=%lu", (unsigned long)(t1 - t0));
    jline(j, "case.flush_quiet.status_err=%d", (int)err_st);
    jline(j, "case.flush_quiet.status_busy=%d", status.scChannelBusy ? 1 : 0);
    jline(j, "case.flush_quiet.dispose_err=%d", (int)err_disp);
    jline(j, "case.flush_quiet.callback_count=%lu", (unsigned long)g_cb_count);
    jline(j, "case.flush_quiet.callback_order=%s", order);

    emit_buffer_audit(j, "pcm8_flush", g_pcm8_flush_buf, (uint32_t)kPcmFlushBytes, pre_sha, 82, self_ok);

    if (err_new != noErr || err_buf != noErr || err_flushed_cb != noErr ||
        err_flush != noErr || err_quiet != noErr || err_post_cb != noErr ||
        !done || err_st != noErr || status.scChannelBusy || err_disp != noErr ||
        g_cb_count != 1u || strcmp(order, "13:0x2002:0x51554954:1") != 0) {
        *self_ok = false;
    }
}

/* ---- Case 3: safe non-crashing unsupported/invalid Sound Manager calls ---- */
static void run_invalid_calls(Journal *j, Boolean *self_ok)
{
    SndChannelPtr bad_chan = NULL;
    SndChannelPtr valid_chan = NULL;
    SndCommand null_cmd;
    LONGINT dummy_info = 0;
    OSErr err_bad_synth;
    OSErr err_open_valid;
    OSErr err_unknown_info = badChannel;
    OSErr err_null_cmd;
    OSErr err_null_dispose;
    OSErr err_close_valid = noErr;

    err_bad_synth = SndNewChannel(&bad_chan, 9999, 0, NULL);
    if (bad_chan != NULL) {
        (void)SndDisposeChannel(bad_chan, true);
    }

    err_open_valid = SndNewChannel(&valid_chan, sampledSynth, kInitStereo, NULL);
    if (err_open_valid == noErr && valid_chan != NULL) {
        err_unknown_info = SndGetInfo(valid_chan, 'ZZZZ', &dummy_info);
        err_close_valid = SndDisposeChannel(valid_chan, true);
    }

    null_cmd.cmd = nullCmd;
    null_cmd.param1 = 0;
    null_cmd.param2 = 0;
    err_null_cmd = SndDoCommand(NULL, &null_cmd, true);
    err_null_dispose = SndDisposeChannel(NULL, true);

    jline(j, "case.invalid_calls.bad_synth_err=%d", (int)err_bad_synth);
    jline(j, "case.invalid_calls.bad_synth_chan_null=%d", (bad_chan == NULL) ? 1 : 0);
    jline(j, "case.invalid_calls.valid_chan_open_err=%d", (int)err_open_valid);
    jline(j, "case.invalid_calls.valid_chan_dispose_err=%d", (int)err_close_valid);
    jline(j, "case.invalid_calls.unknown_info_err=%d", (int)err_unknown_info);
    jline(j, "case.invalid_calls.null_chan_cmd_err=%d", (int)err_null_cmd);
    jline(j, "case.invalid_calls.null_chan_dispose_err=%d", (int)err_null_dispose);

    if (err_bad_synth == noErr || bad_chan != NULL || err_open_valid != noErr ||
        err_close_valid != noErr || err_unknown_info == noErr ||
        err_null_cmd == noErr || err_null_dispose == noErr) {
        *self_ok = false;
    }
}

static void hold_result_window(Boolean ok)
{
    Rect r = {60, 40, 120, 320};
    WindowPtr w = NewCWindow(NULL, &r,
                             ok ? (ConstStringPtr)"\016API Sound Done"
                                : (ConstStringPtr)"\016API Sound Fail",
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
    SndCallbackUPP cb_upp = NULL;
    NumVersion sm_ver;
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

    jline(&j, "schema=%s", PROBE_SCHEMA);
    jline(&j, "probe_status=started");
    jline(&j, "probe_id=%s", PROBE_ID);
    emit_probe_sha256(&j);
    jline(&j, "input_seed=0x%08lx", (unsigned long)kInputSeed);
    jline(&j, "ticks_start=%lu", (unsigned long)TickCount());
    emit_gestalt(&j, "gestalt_machine", 'mach', 0);
    emit_gestalt(&j, "os_version", 'sysv', 4);
    emit_gestalt(&j, "rom_version", 'romv', 4);
    emit_gestalt(&j, "gestalt_sound", 'snd ', 8);
    sm_ver = SndSoundManagerVersion();
    jline(&j, "snd_mgr_version=0x%08lx", (unsigned long)sm_ver & 0xFFFFFFFFul);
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
    jline(&j, "case_count=3");

    cb_upp = NewSndCallbackUPP(snd_callback);
    if (cb_upp == NULL) {
        jline(&j, "callback_upp_error=1");
        complete = false;
        self_ok = false;
    } else {
        run_seq_playback(&j, cb_upp, &self_ok);
        run_flush_quiet(&j, cb_upp, &self_ok);
        run_invalid_calls(&j, &self_ok);
        DisposeSndCallbackUPP(cb_upp);
    }

    jline(&j, "ticks_end=%lu", (unsigned long)TickCount());
    jline(&j, "self_check=%s", self_ok ? "pass" : "fail");
    complete = complete && !j.io_failed;
    jline(&j, "probe_status=%s", complete ? "complete" : "incomplete");
    journal_close(&j);
    hold_result_window(complete && self_ok);
    return (complete && self_ok) ? 0 : 1;
}
