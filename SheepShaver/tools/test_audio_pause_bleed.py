#!/usr/bin/env python3
"""Red/regression test for #3630: native AWACS audio pause bleed and queue back-pressure.

Drives the actual production bodies from shared/SDL/audio_sdl3.cpp and verifies
the StopSource/PauseSource/StartSource wiring in sheepshaver_glue.cpp and
shared/audio.cpp against a multi-threaded byte-buffer SDL_AudioStream simulation.
"""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
INC = ROOT / "SheepShaver/src/include"
AUDIO_SDL3 = ROOT / "shared/SDL/audio_sdl3.cpp"
AUDIO_CPP = ROOT / "shared/audio.cpp"
GLUE_CPP = ROOT / "SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp"


def function(source, signature):
    start = source.index(signature)
    brace = source.index("{", start)
    end, depth = brace + 1, 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


def optional_function(source, signature):
    return function(source, signature) if signature in source else None


def extract_sdl3_harness_bodies(source):
    pieces = []
    # Optional post-fix native stream helpers & constants.
    for macro in ("NATIVE_STREAM_MAX_QUEUE_MS", "NATIVE_STREAM_IDLE_DRAIN_MS"):
        m = re.search(rf"^#define\s+{macro}\s+\S+", source, re.M)
        if m:
            pieces.append(m.group(0))
    for fn in (
        "static int native_stream_max_queue_bytes(",
        "void audio_start_native_stream(",
        "void audio_stop_native_stream(",
    ):
        body = optional_function(source, fn)
        if body:
            pieces.append(body)
    for fn in (
        "static bool audio_guest_extent_ok(",
        "static uint8 *audio_guest_span(",
        "static bool audio_guest_fields_ok(",
        "static bool audio_copy_guest_samples(",
        "static int time_to_stream_bytes(",
        "bool audio_enqueue_native_buffer(",
        "static void SDLCALL stream_func(void *,",
    ):
        pieces.append(function(source, fn))
    return "\n\n".join(pieces)


PRELUDE = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>
#include "hle_guest_span.h"
#include "vm_guest_buffer.h"
#include "vm_guest_buffer_policy.h"
/* ACTUAL_AUDIO_LAYOUT */
using uint8=uint8_t; using uint16=uint16_t; using uint32=uint32_t; using uint64=uint64_t;
using int16=int16_t; using int32=int32_t;
#define FOURCC(a,b,c,d) ((uint32(a)<<24)|(uint32(b)<<16)|(uint32(c)<<8)|uint32(d))
#define D(x) do {} while(0)
#define SDLCALL
#define MONITOR_MAIN_STREAM 0
#define MAIN_STREAM_EXTRA_DATA_MARGIN_MS 3
#define AUDIO_OUT_SILENCE_S16 64

static std::atomic<unsigned> checks{0};
#define CHECK(x) do {++checks;if(!(x)){fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#x);exit(2);}}while(0)

using SDL_AudioFormat = int;
enum { SDL_AUDIO_U8 = 1, SDL_AUDIO_S16BE = 2 };
#define SDL_AUDIO_BYTESIZE(fmt) ((fmt) == SDL_AUDIO_U8 ? 1 : 2)
struct SDL_AudioSpec { SDL_AudioFormat format; int channels; int freq; };
struct SDL_AudioStream {
    std::mutex mu;
    std::deque<uint8> q;
};

#include "dev_awacs.h"
static bool awacs_output = false;
static bool native_idle = true;
static SDL_AudioStream g_interrupt_stream_obj;
static SDL_AudioStream g_native_stream_obj;
static SDL_AudioStream g_device_stream_obj;
static SDL_AudioStream *interrupt_stream = &g_interrupt_stream_obj;
static SDL_AudioStream *native_stream = &g_native_stream_obj;
static SDL_AudioSpec audio_spec = { SDL_AUDIO_S16BE, 2, 44100 };
static struct {
    uint32 sample_rate;
    int sample_size, channels, num_sources;
    uint32 mixer;
} AudioStatus = { 44100u << 16, 16, 2, 0, 0 };

static uint8 silence_byte = 0;
static int main_volume = 0x0100;
static int speaker_volume = 0x0100;
static std::atomic<bool> main_mute{false};
static bool speaker_mute = false;
static bool g_paged_mmu_active = false;
static std::atomic<bool> interrupt_thread_quit{false};
static bool audio_out_receipt_enabled = false;
static uint64 audio_callback_count = 0;
static uint32 audio_elapsed_ms_last = 0;
static std::atomic<uint64_t> audio_refills{0}, audio_underruns{0}, audio_idle_refills{0}, audio_short_bytes{0};
static std::atomic<uint64_t> audio_buf_ram{0}, audio_buf_rom{0}, audio_buf_other{0};
static std::atomic<uint32_t> audio_buf_other_last{0};
static uint64 audio_native_calls=0, audio_native_accepted=0, audio_native_reject_boundary=0;
static uint64 audio_native_reject_format=0, audio_native_reject_descriptor=0, audio_native_reject_stream_format=0;
static uint64 audio_native_reject_put=0, audio_native_reject_full=0;
static uint32 audio_native_last_sound_data=0, audio_native_last_format=0, audio_native_last_frames=0;
static uint32 audio_native_last_buffer=0, audio_native_last_rate=0;
static uint16 audio_native_last_channels=0;

static std::mutex native_queue_mutex;
static std::condition_variable native_queue_cv;
static std::atomic<bool> native_stream_stopped{false};
static std::atomic<uint64_t> native_stream_epoch{0};
static std::atomic<uint64_t> native_drain_seq{0};

static uint32 RAMBase = 0x1000, RAMSize = 0x20000, ROMBase = 0x50000000;
#define ROM_AREA_SIZE 0x100u
uint32 ns_sheepmem_data_base = 0x60000000, ns_sheepmem_data_size = 0x100;
static uint8 ram[0x20000];
static const uint32 descriptor = 0x1400;
static const uint32 sample_buf = 0x2000;

static void audio_buf_region_count(uint32, uint32) {}
static void audio_census_dump() {}
static void audio_underrun_receipt(const char *) {}
static void audio_out_account(const uint8 *, int, const uint8 *, int, const uint8 *, int) {}
static float get_audio_volume() { return (main_mute.load() || speaker_mute) ? 0.0f : 1.0f; }

static uint8 *storage(uint32 a, uint32 n) {
    if (!n || uint64(a) + n > 0x100000000ULL) return nullptr;
    if (vmgb_span_inside(RAMBase, RAMSize, a, n)) return ram + a - RAMBase;
    return nullptr;
}

extern "C" uint8_t *vm_guest_buffer_host_access_ex(uint32 a, uint32 n, int, int*, uint32*, int*) {
    return storage(a, n);
}
extern "C" uint8_t *ns_hle_guest_span_access(int, uint32 a, uint32 n, int) {
    return storage(a, n);
}
extern "C" int ns_hle_guest_fields_ok_access(int, uint32 a, uint32 n, int) {
    return storage(a, n) ? 1 : 0;
}
extern "C" void ns_hle_guest_span_count(int, uint32, int, int) {}

static uint8 ReadMacInt8(uint32 a) { uint8 *p = storage(a, 1); CHECK(p); return *p; }
static uint16 ReadMacInt16(uint32 a) { return (uint16(ReadMacInt8(a)) << 8) | ReadMacInt8(a + 1); }
static uint32 ReadMacInt32(uint32 a) { return (uint32(ReadMacInt16(a)) << 16) | ReadMacInt16(a + 2); }
static void WriteMacInt16(uint32 a, uint16 v) { uint8 *p = storage(a, 2); CHECK(p); p[0] = v >> 8; p[1] = v; }
static void WriteMacInt32(uint32 a, uint32 v) { uint8 *p = storage(a, 4); CHECK(p); p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }

static uint32 SDL_GetTicks() {
    using namespace std::chrono;
    return (uint32)duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}
static uint8 SDL_GetSilenceValueForFormat(SDL_AudioFormat f) { return f == SDL_AUDIO_U8 ? 0x80 : 0; }
static void SDL_free(void *p) { free(p); }
static bool SDL_ConvertAudioSamples(const SDL_AudioSpec *src, const uint8 *p, int n,
                                    const SDL_AudioSpec *dst, uint8 **out, int *size) {
    // Only test matching format or exact passthrough for unit speed/determinism.
    (void)src; (void)dst;
    *out = (uint8 *)malloc(n);
    if (!*out) return false;
    memcpy(*out, p, n);
    *size = n;
    return true;
}
static bool SDL_PutAudioStreamData(SDL_AudioStream *s, const void *p, int n) {
    if (!s || n < 0) return false;
    std::lock_guard<std::mutex> lk(s->mu);
    const uint8 *b = (const uint8 *)p;
    s->q.insert(s->q.end(), b, b + n);
    return true;
}
static int SDL_GetAudioStreamData(SDL_AudioStream *s, void *p, int n) {
    if (!s || n <= 0) return 0;
    std::lock_guard<std::mutex> lk(s->mu);
    int take = std::min<int>(n, (int)s->q.size());
    uint8 *dst = (uint8 *)p;
    for (int i = 0; i < take; ++i) {
        dst[i] = s->q.front();
        s->q.pop_front();
    }
    return take;
}
static int SDL_GetAudioStreamQueued(SDL_AudioStream *s) {
    if (!s) return 0;
    std::lock_guard<std::mutex> lk(s->mu);
    return (int)s->q.size();
}
static int SDL_GetAudioStreamAvailable(SDL_AudioStream *s) {
    return SDL_GetAudioStreamQueued(s);
}
static bool SDL_ClearAudioStream(SDL_AudioStream *s) {
    if (!s) return false;
    std::lock_guard<std::mutex> lk(s->mu);
    s->q.clear();
    return true;
}
static void SDL_MixAudio(uint8 *dst, const uint8 *src, SDL_AudioFormat, int len, float vol) {
    if (vol <= 0.0f) return;
    for (int i = 0; i + 1 < len; i += 2) {
        int16 a = (int16)((dst[i] << 8) | dst[i + 1]);
        int16 b = (int16)((src[i] << 8) | src[i + 1]);
        int sum = (int)a + (int)(b * vol);
        sum = std::max(-32768, std::min(32767, sum));
        dst[i] = (uint8)(sum >> 8);
        dst[i + 1] = (uint8)(sum & 0xff);
    }
}

static void write_tone_desc(uint32 frames, int16 amplitude) {
    WriteMacInt32(descriptor + scd_format, FOURCC('t','w','o','s'));
    WriteMacInt16(descriptor + scd_numChannels, 2);
    WriteMacInt16(descriptor + scd_sampleSize, 16);
    WriteMacInt32(descriptor + scd_sampleRate, 44100u << 16);
    WriteMacInt32(descriptor + scd_sampleCount, frames);
    WriteMacInt32(descriptor + scd_buffer, sample_buf);
    for (uint32 i = 0; i < frames * 2; ++i) {
        WriteMacInt16(sample_buf + i * 2, (i & 1) ? amplitude : -amplitude);
    }
}

static int count_nonzero_frames(const std::vector<uint8> &pcm) {
    int frames = 0;
    for (size_t i = 0; i + 3 < pcm.size(); i += 4) {
        if (pcm[i] || pcm[i+1] || pcm[i+2] || pcm[i+3])
            ++frames;
    }
    return frames;
}
'''

MAIN = r'''
static void test_stop_clears_bleed_and_caps_queue() {
    SDL_ClearAudioStream(native_stream);
    SDL_ClearAudioStream(&g_device_stream_obj);
    // 10ms chunks at 44100 Hz stereo S16BE = 441 frames = 1764 bytes.
    const int cb_bytes = 441 * 4;
    std::atomic<bool> consumer_stop{false};
    std::atomic<bool> post_stop_recording{false};
    std::mutex out_mu;
    std::vector<uint8> post_stop_pcm;

    std::thread consumer([&] {
        while (!consumer_stop.load(std::memory_order_acquire)) {
            int already_dev = SDL_GetAudioStreamQueued(&g_device_stream_obj);
            int additional = std::max(0, cb_bytes - already_dev);
            stream_func(nullptr, &g_device_stream_obj, additional, cb_bytes);
            std::vector<uint8> got(cb_bytes);
            int n = SDL_GetAudioStreamData(&g_device_stream_obj, got.data(), cb_bytes);
            if (n > 0 && post_stop_recording.load(std::memory_order_acquire)) {
                std::lock_guard<std::mutex> lk(out_mu);
                post_stop_pcm.insert(post_stop_pcm.end(), got.begin(), got.begin() + n);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    });

    // Feed 500 ms (10 x 50 ms = 10 x 2205 frames) rapidly, modelling #3630 spFdRes.mov.
    write_tone_desc(2205, 12000);
    int peak_queued = 0;
    for (int i = 0; i < 10; ++i) {
        bool ok = audio_enqueue_native_buffer(descriptor);
        CHECK(ok);
        int q = SDL_GetAudioStreamQueued(native_stream);
        if (q > peak_queued) peak_queued = q;
    }

    // Issue StopSource (or PauseSource) and record any trailing audio emitted afterwards.
#ifdef HAS_NATIVE_STOP_HOOK
    audio_stop_native_stream();
#endif
    post_stop_recording.store(true, std::memory_order_release);
    int queued_right_after_stop = SDL_GetAudioStreamQueued(native_stream);

    // Let consumer run 600 ms after StopSource to catch any un-cleared bleed.
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    consumer_stop.store(true, std::memory_order_release);
    consumer.join();

    int bleed_frames = 0;
    {
        std::lock_guard<std::mutex> lk(out_mu);
        bleed_frames = count_nonzero_frames(post_stop_pcm);
    }
    const double bleed_ms = bleed_frames * 1000.0 / 44100.0;
    printf("BLEED-TEST peak_queued=%d queued_after_stop=%d bleed_frames=%d bleed_ms=%.1f\n",
           peak_queued, queued_right_after_stop, bleed_frames, bleed_ms);

    // #3630 acceptance: <= 50 ms audio after StopSource, and queue depth capped (< 250 ms).
    CHECK(queued_right_after_stop == 0);
    CHECK(bleed_ms <= 50.0);
    CHECK(peak_queued <= 44100 * 4 / 4); // < 250 ms vs 500 ms unthrottled

#ifdef HAS_NATIVE_STOP_HOOK
    // Verify in-flight callback while stopped is rejected, and resume/pause works with no deadlock.
    write_tone_desc(441, 9000);
    CHECK(!audio_enqueue_native_buffer(descriptor));
    CHECK(SDL_GetAudioStreamQueued(native_stream) == 0);

    // Resume via StartSource/PlaySourceBuffer hook and play + pause again.
    audio_start_native_stream();
    CHECK(audio_enqueue_native_buffer(descriptor));
    CHECK(SDL_GetAudioStreamQueued(native_stream) > 0);
    audio_stop_native_stream();
    CHECK(SDL_GetAudioStreamQueued(native_stream) == 0);
#endif
}

static void test_no_consumer_bounded_no_deadlock() {
#ifdef HAS_NATIVE_STOP_HOOK
    SDL_ClearAudioStream(native_stream);
    audio_start_native_stream();
    // Fill past cap with 50ms chunks and prove enqueue returns boundedly instead of hanging or growing unbounded.
    write_tone_desc(2205, 8000);
    CHECK(audio_enqueue_native_buffer(descriptor)); // 1st chunk accepted (< cap before put)
    const int after_first = SDL_GetAudioStreamQueued(native_stream);
    const auto t0 = std::chrono::steady_clock::now();
    bool second = audio_enqueue_native_buffer(descriptor);
    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();
    const int after_second = SDL_GetAudioStreamQueued(native_stream);
    printf("BACKPRESSURE-TEST second=%d elapsed_ms=%lld q1=%d q2=%d\n",
           second ? 1 : 0, (long long)elapsed_ms, after_first, after_second);
    CHECK(!second);
    CHECK(elapsed_ms < 500);
    CHECK(after_second == after_first);
#endif
}

static void test_awacs_start() {
    // Reproduce a partial first refill, four 5ms DMA ticks and a short tail.
    // The device must see the exact contiguous source with only outer padding.
    for (bool awacs : {true, false}) {
        awacs_output = awacs;
        native_idle = true;
        const int request = 1024 * 4;
        std::vector<uint8> source((924 + 880) * 4);
        for (size_t i = 0; i < source.size(); ++i)
            source[i] = 1 + i % 127;
        std::vector<uint8> output(3 * request);
        int offset = 0, consumed = 0;
        for (int frames : {924, 880, 0}) {
            CHECK(SDL_PutAudioStreamData(native_stream, source.data() + offset, frames * 4));
            offset += frames * 4;
            int queued = SDL_GetAudioStreamQueued(&g_device_stream_obj);
            stream_func(nullptr, &g_device_stream_obj, request - queued, request);
            CHECK(SDL_GetAudioStreamData(&g_device_stream_obj, output.data() + consumed, request) == request);
            consumed += request;
        }
        CHECK(SDL_GetAudioStreamQueued(native_stream) == 0);
        if (awacs) {
            auto start = std::find_if(output.begin(), output.end(), [](uint8 b){ return b != 0; });
            CHECK(start < output.begin() + request);
            CHECK(std::equal(source.begin(), source.end(), start));
            CHECK(count_nonzero_frames(output) == (int)source.size() / 4);

            // An idle refill re-arms startup. A one-frame one-shot with
            // no subsequent DMA must still drain by the second callback.
            auto refill = [&]() {
                stream_func(nullptr, &g_device_stream_obj, request, request);
                std::vector<uint8> block(request);
                CHECK(SDL_GetAudioStreamData(&g_device_stream_obj, block.data(), request) == request);
                return count_nonzero_frames(block);
            };
            CHECK(refill() == 0);
            CHECK(SDL_PutAudioStreamData(native_stream, source.data(), 4));
            CHECK(refill() == 0);
            CHECK(refill() == 1);
            CHECK(SDL_GetAudioStreamQueued(native_stream) == 0);
        } else {
            CHECK(std::equal(source.begin(), source.begin() + 924 * 4, output.begin()));
            CHECK(output[924 * 4] == 0);
        }
    }
}

int main() {
    test_awacs_start();
    test_stop_clears_bleed_and_caps_queue();
    test_no_consumer_bounded_no_deadlock();
    printf("AUDIO-PAUSE-BLEED checks=%u PASS\n", checks.load());
    return 0;
}
'''


def execute(sdl3_src, glue_src, audio_src):
    with tempfile.TemporaryDirectory(prefix="audio-pause-bleed-") as directory:
        path = Path(directory)
        definitions = (ROOT / "shared/include/audio_defs.h").read_text()
        audio_h = (ROOT / "shared/include/audio.h").read_text()
        layout = function(definitions, "enum {\t// SoundComponentData struct") + ";\n"
        start = audio_h.rfind("enum {", 0, audio_h.index("adatStreamInfo"))
        layout += function(audio_h[start:], "enum {") + ";\n"
        has_hook = "#define HAS_NATIVE_STOP_HOOK 1\n" if "void audio_stop_native_stream(" in sdl3_src else ""
        cpp = (
            has_hook
            + PRELUDE.replace("/* ACTUAL_AUDIO_LAYOUT */", layout)
            + extract_sdl3_harness_bodies(sdl3_src)
            + MAIN
        )
        (path / "test.cpp").write_text(cpp)
        build = subprocess.run(
            [os.environ.get("CXX", "c++"), "-std=c++17", "-pthread",
             "-I", str(INC), "-I", str(ROOT / "shared/include"),
             str(path / "test.cpp"), "-o", str(path / "test")],
            capture_output=True, text=True, timeout=120,
        )
        if build.returncode:
            raise AssertionError(build.stderr)
        return subprocess.run([str(path / "test")], capture_output=True, text=True, timeout=30)


class AudioPauseBleedTest(unittest.TestCase):
    def test_glue_and_audio_wire_stop_pause_start(self):
        glue = GLUE_CPP.read_text()
        audio = AUDIO_CPP.read_text()
        dispatch_body = glue[glue.index("case NATIVE_AUDIO_DISPATCH:"):glue.index("case NATIVE_AUDIO_DISPATCH:") + 2000]
        self.assertIn("audio_stop_native_stream()", dispatch_body, "NATIVE_AUDIO_DISPATCH missing audio_stop_native_stream()")
        self.assertIn("audio_start_native_stream()", dispatch_body, "NATIVE_AUDIO_DISPATCH missing audio_start_native_stream()")
        stop_idx = dispatch_body.index("kSoundComponentStopSourceSelect")
        pause_idx = dispatch_body.index("kSoundComponentPauseSourceSelect", stop_idx)
        self.assertIn("audio_stop_native_stream()", dispatch_body[stop_idx:pause_idx + 120])
        self.assertIn("audio_stop_native_stream()", audio, "shared/audio.cpp missing audio_stop_native_stream()")
        self.assertIn("audio_start_native_stream()", audio, "shared/audio.cpp missing audio_start_native_stream()")

    def test_production_pause_bleed_and_backpressure(self):
        run = execute(AUDIO_SDL3.read_text(), GLUE_CPP.read_text(), AUDIO_CPP.read_text())
        if run.stdout:
            print(run.stdout.strip())
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

    def test_claim_breaking_mutations(self):
        orig_sdl3 = AUDIO_SDL3.read_text()
        orig_glue = GLUE_CPP.read_text()
        orig_audio = AUDIO_CPP.read_text()
        mutations = [
            ("drop_clear_stream", orig_sdl3.replace("SDL_ClearAudioStream(native_stream);", "(void)0;", 1)),
            ("drop_stopped_guard", orig_sdl3.replace("native_stream_stopped.store(true, std::memory_order_release);", "native_stream_stopped.store(false, std::memory_order_release);", 1)),
            ("drop_queue_cap", orig_sdl3.replace("const int max_queue = native_stream_max_queue_bytes();", "const int max_queue = 0;", 1)),
        ]
        for name, mutated in mutations:
            with self.subTest(mutation=name):
                self.assertNotEqual(mutated, orig_sdl3)
                run = execute(mutated, orig_glue, orig_audio)
                self.assertNotEqual(run.returncode, 0, f"mutation {name} survived: {run.stdout}")

    def test_close_sdl_audio_destroys_owner_before_producer_streams(self):
        sdl3 = AUDIO_SDL3.read_text()
        close_fn = function(sdl3, "static bool close_sdl_audio() {")
        stop_fn = function(sdl3, "static void stop_threads() {")
        stream_fn = function(sdl3, "static void SDLCALL stream_func(void *,")

        # 1. Source contract: SDL_DestroyAudioStream(main_open_sdl_stream) precedes stop_threads().
        destroy_pos = close_fn.find("SDL_DestroyAudioStream(main_open_sdl_stream);")
        stop_pos = close_fn.find("stop_threads();")
        self.assertGreater(destroy_pos, 0, "close_sdl_audio missing SDL_DestroyAudioStream(main_open_sdl_stream)")
        self.assertGreater(stop_pos, 0, "close_sdl_audio missing stop_threads()")
        self.assertLess(destroy_pos, stop_pos, "close_sdl_audio calls stop_threads() before destroying main_open_sdl_stream")

        # 2. ASan stress test: model async SDL_PauseAudioDevice vs synchronous SDL_DestroyAudioStream fence.
        stress_cpp = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

using uint8 = uint8_t; using uint16 = uint16_t; using uint32 = uint32_t; using uint64 = uint64_t;
using int16 = int16_t; using int32 = int32_t;
#define SDLCALL
#define MONITOR_MAIN_STREAM 0
#define MAIN_STREAM_EXTRA_DATA_MARGIN_MS 3

using SDL_AudioFormat = int;
using SDL_AudioDeviceID = uint32_t;
enum { SDL_AUDIO_U8 = 1, SDL_AUDIO_S16BE = 2 };
#define SDL_AUDIO_BYTESIZE(fmt) ((fmt) == SDL_AUDIO_U8 ? 1 : 2)
struct SDL_AudioSpec { SDL_AudioFormat format; int channels; int freq; };
struct SDL_Semaphore { int dummy; };
struct SDL_Thread { std::thread t; };
struct SDL_AudioStream {
    std::mutex mu;
    std::deque<uint8> q;
    bool is_owner = false;
    std::atomic<bool> stop_cb{false};
    std::atomic<bool> paused{false};
    std::thread cb_thread;
};

static SDL_AudioStream *interrupt_stream = nullptr;
static SDL_AudioStream *native_stream = nullptr;
static SDL_AudioStream *main_open_sdl_stream = nullptr;
static SDL_Thread *startup_thread = nullptr;
static SDL_Thread *interrupt_thread = nullptr;
static SDL_Semaphore *audio_irq_done_sem = nullptr;
static bool exit_startup = false;
static std::atomic<bool> interrupt_thread_quit{false};
static std::mutex native_queue_mutex;
static std::condition_variable native_queue_cv;
static std::atomic<bool> native_stream_stopped{false};
static std::atomic<uint64_t> native_stream_epoch{0};
static std::atomic<uint64_t> native_drain_seq{0};

static SDL_AudioSpec audio_spec = { SDL_AUDIO_S16BE, 2, 44100 };
static struct { int num_sources; } AudioStatus = { 0 };
static bool awacs_output = false;
static bool native_idle = true;
static uint8 silence_byte = 0;
static bool audio_out_receipt_enabled = false;
static uint64 audio_callback_count = 0;
static uint32 audio_elapsed_ms_last = 0;
static std::atomic<uint64_t> audio_refills{0}, audio_underruns{0}, audio_idle_refills{0}, audio_short_bytes{0};
static constexpr int AWACS_SERVICE_MS = 5;

static uint32 SDL_GetTicks() { return 1; }
static int time_to_stream_bytes(int ms) { return (44100 * 4 * ms) / 1000; }
static float get_audio_volume() { return 1.0f; }
static void audio_census_dump() {}
static void audio_underrun_receipt(const char *) {}
static void audio_out_account(const uint8 *, int, const uint8 *, int, const uint8 *, int) {}
static void wake_interrupt_thread() {}
static int take_interrupt_audio_block() { return 0; }
static void SDL_SignalSemaphore(SDL_Semaphore *) {}
static void SDL_WaitThread(SDL_Thread *t, int *) { if (t) { if (t->t.joinable()) t->t.join(); delete t; } }
static SDL_AudioDeviceID SDL_GetAudioStreamDevice(SDL_AudioStream *) { return 1; }
static void SDL_PauseAudioDevice(SDL_AudioDeviceID) {
    /* SDL3 pause is asynchronous: it does NOT wait for an active stream_func callback to exit. */
    if (main_open_sdl_stream)
        main_open_sdl_stream->paused.store(true, std::memory_order_release);
}
static int SDL_GetAudioStreamAvailable(SDL_AudioStream *s) {
    std::lock_guard<std::mutex> lk(s->mu);
    return (int)s->q.size();
}
static int SDL_GetAudioStreamData(SDL_AudioStream *s, void *p, int n) {
    std::lock_guard<std::mutex> lk(s->mu);
    int take = std::min<int>(n, (int)s->q.size());
    uint8 *dst = (uint8 *)p;
    for (int i = 0; i < take; ++i) { dst[i] = s->q.front(); s->q.pop_front(); }
    return take;
}
static bool SDL_PutAudioStreamData(SDL_AudioStream *s, const void *p, int n) {
    if (!s || n < 0) return false;
    if (s->is_owner) return true;
    std::lock_guard<std::mutex> lk(s->mu);
    const uint8 *b = (const uint8 *)p;
    s->q.insert(s->q.end(), b, b + n);
    return true;
}
static void SDL_MixAudio(uint8 *, const uint8 *, SDL_AudioFormat, int, float) {}
static void SDL_DestroyAudioStream(SDL_AudioStream *s) {
    if (!s) return;
    if (s->is_owner) {
        s->stop_cb.store(true, std::memory_order_release);
        if (s->cb_thread.joinable()) s->cb_thread.join();
    }
    delete s;
}
''' + "\n" + stream_fn + "\n" + stop_fn + "\n" + close_fn + r'''

int main() {
    for (int iter = 0; iter < 40; ++iter) {
        interrupt_stream = new SDL_AudioStream();
        native_stream = new SDL_AudioStream();
        std::vector<uint8> seed(1024, 0x5a);
        SDL_PutAudioStreamData(interrupt_stream, seed.data(), (int)seed.size());
        SDL_PutAudioStreamData(native_stream, seed.data(), (int)seed.size());

        SDL_AudioStream *owner = new SDL_AudioStream();
        owner->is_owner = true;
        main_open_sdl_stream = owner;
        std::atomic<bool> entered_cb{false};
        owner->cb_thread = std::thread([owner, &entered_cb]() {
            while (!owner->stop_cb.load(std::memory_order_acquire)) {
                entered_cb.store(true, std::memory_order_release);
                stream_func(nullptr, owner, 1764, 1764);
                std::this_thread::yield();
            }
        });
        while (!entered_cb.load(std::memory_order_acquire))
            std::this_thread::yield();
        close_sdl_audio();
    }
    printf("CLOSE-AUDIO-LIFECYCLE-OK\n");
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="audio-close-asan-") as td:
            p = Path(td)
            (p / "close_test.cpp").write_text(stress_cpp, encoding="utf-8")
            cxx = os.environ.get("CXX", "c++")
            cc = subprocess.run(
                [cxx, "-std=c++17", "-O1", "-g", "-fno-omit-frame-pointer",
                 "-fsanitize=address", "-pthread", str(p / "close_test.cpp"),
                 "-o", str(p / "close_test")],
                capture_output=True, text=True, timeout=120,
            )
            self.assertEqual(cc.returncode, 0, cc.stdout + cc.stderr)
            run = subprocess.run([str(p / "close_test")], capture_output=True, text=True, timeout=30)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertIn("CLOSE-AUDIO-LIFECYCLE-OK", run.stdout)

            # Verify the ASan stress test catches the UAF when stop_threads() precedes SDL_DestroyAudioStream.
            broken_close = """static bool close_sdl_audio() {
                if (main_open_sdl_stream) SDL_PauseAudioDevice(SDL_GetAudioStreamDevice(main_open_sdl_stream));
                stop_threads();
                if (main_open_sdl_stream) { SDL_DestroyAudioStream(main_open_sdl_stream); main_open_sdl_stream = NULL; return true; }
                return false;
            }"""
            (p / "close_broken.cpp").write_text(stress_cpp.replace(close_fn, broken_close), encoding="utf-8")
            cc_b = subprocess.run(
                [cxx, "-std=c++17", "-O1", "-g", "-fno-omit-frame-pointer",
                 "-fsanitize=address", "-pthread", str(p / "close_broken.cpp"),
                 "-o", str(p / "close_broken")],
                capture_output=True, text=True, timeout=120,
            )
            self.assertEqual(cc_b.returncode, 0, cc_b.stdout + cc_b.stderr)
            run_b = subprocess.run([str(p / "close_broken")], capture_output=True, text=True, timeout=30)
            self.assertNotEqual(run_b.returncode, 0, "ASan stress test did not catch UAF in broken close_sdl_audio")


if __name__ == "__main__":
    unittest.main()
