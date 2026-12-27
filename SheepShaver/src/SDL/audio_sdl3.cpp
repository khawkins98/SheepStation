/*
 *  audio_sdl3.cpp - Audio support, SDL implementation
 *
 *  Basilisk II (C) 1997-2008 Christian Bauer
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#include "sysdeps.h"

#include "my_sdl.h"
#if SDL_VERSION_ATLEAST(3, 0, 0)

#include "cpu_emulation.h"
#include "main.h"
#include "prefs.h"
#include "user_strings.h"
#include "audio.h"
#include "audio_defs.h"
#include "machine_profile.h"
#include "dev_awacs.h"
#include "hle_guest_span.h"
#include "vm_guest_buffer.h"
#include "vm_guest_buffer_policy.h"

#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <condition_variable>
#include <queue>
#include <string>
#include <vector>
#include <mutex>
#include <utility>

#define DEBUG 0
#include "debug.h"

#define MONITOR_MAIN_STREAM 0
#define MONITOR_INTERRUPT_STREAM 0
#define DISPLAY_EVERY 4

#if defined(BINCUE)
#include "bincue.h"
#endif


#define MAC_MAX_VOLUME 0x0100

#define MAIN_STREAM_EXTRA_DATA_MARGIN_MS 3
#define INTERRUPT_STREAM_QUEUE_TARGET_MS 5
#define INTERRUPT_RETRY_MS 5
#define NATIVE_STREAM_MAX_QUEUE_MS 45
#define NATIVE_STREAM_IDLE_DRAIN_MS 100

// The currently selected audio parameters (indices in audio_sample_rates[] etc. vectors)
static int audio_sample_rate_index = 0;
static int audio_sample_size_index = 0;
static int audio_channel_count_index = 0;

// Global variables
static SDL_Semaphore *audio_irq_done_sem = NULL;	// Signal from interrupt to streaming thread: data block read
static uint8 silence_byte;							// Byte value to use to fill sound buffers with silence
static int main_volume = MAC_MAX_VOLUME;
static int speaker_volume = MAC_MAX_VOLUME;
static std::atomic<bool> main_mute{false};
// #2560: host-only output silence, set by the emulator thread and read by the audio
// callback thread, hence atomic. Never reported to the guest (see audio_set_host_quiet).
static std::atomic<bool> host_quiet{false};
static std::atomic<bool> host_rpc_quiet{false};
static std::atomic<bool> vm_sleep_quiet{false};
static bool speaker_mute = false;

static SDL_Thread *startup_thread;
volatile static bool playing_startup, exit_startup;
SDL_AudioSpec audio_spec;

// Prototypes
static void SDLCALL stream_func(void *arg, SDL_AudioStream *stream, int additional_amount, int total_amount);
static float get_audio_volume();
static float get_audio_volume_unmuted();
static bool start_threads();
static void stop_threads();

static SDL_Thread * interrupt_thread = NULL;
static int interrupt_thread_func(void *data);
static std::atomic<bool> interrupt_thread_quit{false};
static std::mutex interrupt_wake_mutex;
static std::condition_variable interrupt_wake_cv;
static void wake_interrupt_thread()
{
	{
		std::lock_guard<std::mutex> lock(interrupt_wake_mutex);
	}
	interrupt_wake_cv.notify_all();
}
static SDL_AudioStream * interrupt_stream = NULL;
/* Native AWACS one-shots get their own stream. Sharing interrupt_stream means
 * the HLE pump's per-block SDL_SetAudioStreamFormat can reinterpret native PCM
 * that is still queued, replaying a 22.05 kHz mono buffer at the wrong rate. */
static SDL_AudioStream * native_stream = NULL;
// Set before opening the device. Only the SDL callback updates native_idle.
static bool awacs_output = false;
static bool native_idle = true;
/* #3630: native_stream queue cap and Stop/Pause synchronization.
 * Technique/precedent: Bill Cavalieri (sheepforce SheepBlaster, commits
 * c65c6ecb, cb4fa437, audio.cpp GPL-2.0-or-later): clear host-queued PCM on
 * StopSource/PauseSource and apply bounded back-pressure so QuickTime/Sound
 * Manager cannot run hundreds of ms ahead of speaker consumption. */
static std::mutex native_queue_mutex;
static std::condition_variable native_queue_cv;
static std::atomic<bool> native_stream_stopped{false};
static std::atomic<uint64_t> native_stream_epoch{0};
static std::atomic<uint64_t> native_drain_seq{0};
static std::atomic<uint64_t> audio_census_irq_requested{0};
static std::atomic<uint64_t> audio_census_irq_acked{0};
static std::atomic<uint64_t> audio_census_irq_serviced{0};
static std::atomic<uint64_t> audio_census_no_source_loops{0};
static bool audio_census_registered;
/* #2170 census of the original guest addresses whose samples were copied.
 * Both producers now validate and copy on the CPU thread; the interrupt
 * consumer receives owned host bytes. RAM/ROM/other describes the supplied
 * address, not the resolver's physical result or the guest's intended buffer.
 * An "other" span may be a served logical mapping; ROM startup samples remain
 * supported. A zero needs sound-producing liveness, not merely SDL callbacks. */
static std::atomic<uint64_t> audio_buf_ram{0}, audio_buf_rom{0}, audio_buf_other{0};
static std::atomic<uint32_t> audio_buf_other_last{0};
static void audio_buf_region_count(uint32 addr, uint32 size)
{
	const uint64_t end = (uint64_t)addr + size;
	if (addr >= RAMBase && end <= (uint64_t)RAMBase + RAMSize)
		audio_buf_ram.fetch_add(1, std::memory_order_relaxed);
	else if (addr >= ROMBase && end <= (uint64_t)ROMBase + ROM_AREA_SIZE)
		audio_buf_rom.fetch_add(1, std::memory_order_relaxed);
	else {
		audio_buf_other.fetch_add(1, std::memory_order_relaxed);
		audio_buf_other_last.store(addr, std::memory_order_relaxed);
	}
}
static uint64 audio_native_calls = 0;
static uint64 audio_native_accepted = 0;
static uint64 audio_native_reject_boundary = 0;
static uint64 audio_native_reject_format = 0;
static uint64 audio_native_reject_descriptor = 0;
static uint64 audio_native_reject_stream_format = 0;
static uint64 audio_native_reject_put = 0;
static uint64 audio_native_reject_full = 0;
static uint32 audio_native_last_sound_data = 0;
static uint32 audio_native_last_format = 0;
static uint16 audio_native_last_channels = 0;
static uint32 audio_native_last_frames = 0;
static uint32 audio_native_last_buffer = 0;
static uint32 audio_native_last_rate = 0;

extern "C" uint32 ns_sheepmem_data_base;
extern "C" uint32 ns_sheepmem_data_size;

/* The general HLE helper deliberately retains flat-no-MMU compatibility.
 * Audio must not turn that compatibility answer into an unbounded memcpy:
 * before there is an MMU, accept only the declared RAM/ROM/SheepMem storage.
 * With an MMU, retain the helper's alias/translation route rather than inventing
 * RAMBaseHost-relative addresses. This is host-backing admission, not proof of
 * guest intent or PP permission (#1621), and these helpers are CPU-thread-only. */
static bool audio_guest_extent_ok(int site, uint64 address, uint32 size)
{
	if (address > UINT32_MAX || (uint64)size + address > 0x100000000ULL) {
		ns_hle_guest_span_count(site, (uint32)address, 0, VMGB_REFUSED_WRAP);
		return false;
	}
	if (!g_paged_mmu_active &&
	    !vmgb_span_inside(RAMBase, RAMSize, (uint32)address, size) &&
	    !vmgb_span_inside(ROMBase, ROMBase ? ROM_AREA_SIZE : 0, (uint32)address, size) &&
	    !vmgb_span_inside(ns_sheepmem_data_base, ns_sheepmem_data_size,
	                      (uint32)address, size)) {
		ns_hle_guest_span_count(site, (uint32)address, 0, VMGB_REFUSED_PHYS_UNBACKED);
		return false;
	}
	return true;
}

static uint8 *audio_guest_span(int site, uint64 address, uint32 size, int access)
{
	return audio_guest_extent_ok(site, address, size)
	    ? ns_hle_guest_span_access(site, (uint32)address, size, access) : NULL;
}

static bool audio_guest_fields_ok(int site, uint64 address, uint32 size)
{
	return audio_guest_extent_ok(site, address, size) &&
	    ns_hle_guest_fields_ok_access(site, (uint32)address, size, VMGB_ACCESS_READ);
}

static bool audio_copy_guest_samples(uint8 *destination, uint32 address, uint32 size)
{
	/* Translated and multi-page VM-on spans copy via vm_guest_buffer_host_access_ex()
	 * (one fast memcpy when contiguous, 4 KiB page chunks when discontiguous). */
	const uint8 *const direct = vm_guest_buffer_host_access_ex(
	    address, size, VMGB_ACCESS_READ, NULL, NULL, NULL);
	if (direct) {
		memcpy(destination, direct, size);
		return true;
	}
	uint32 remaining = size;
	uint32 cur = address;
	uint8 *dst = destination;
	while (remaining > 0) {
		const uint32 page_rem = 0x1000u - (cur & 0xfffu);
		const uint32 chunk = remaining < page_rem ? remaining : page_rem;
		const uint8 *const host = vm_guest_buffer_host_access_ex(
		    cur, chunk, VMGB_ACCESS_READ, NULL, NULL, NULL);
		if (!host)
			return false;
		memcpy(dst, host, chunk);
		cur += chunk;
		dst += chunk;
		remaining -= chunk;
	}
	return true;
}

struct SDL3InterruptBlock {
	SDL_AudioSpec spec = {};
	std::vector<uint8> bytes;
	bool valid = false;
	bool clear_stream = true;
};

/* Only the CPU producer reads guest addresses. The handoff lock covers a
 * move/reset, never guest execution, conversion or SDL calls: the consumer
 * cannot hold it while waiting for the CPU. Owned bytes remain valid even if
 * the guest reuses/remaps its buffer after the acknowledgement. This does not
 * establish the guest's allocation lifetime or repair the resolver's #1621
 * producer-intent limits. AudioExit joins the consumer before RAM is released. */
static std::mutex interrupt_block_mutex;
static SDL3InterruptBlock pending_interrupt_block;

static SDL3InterruptBlock take_interrupt_audio_block()
{
	std::lock_guard<std::mutex> lock(interrupt_block_mutex);
	SDL3InterruptBlock block = std::move(pending_interrupt_block);
	pending_interrupt_block = SDL3InterruptBlock{};
	return block;
}

static uint64 audio_callback_count = 0;	// #1041: parity counter with audio_sdl.cpp's SDL2 census
// t_ms lets the offline PCM-phase harness map a printed sample to a byte
// offset in the disk-audio capture without guessing a wall-clock alignment:
// it is measured on the SAME clock (SDL_GetTicks, relative to the first
// callback) that drives the device's own byte production rate.
static uint32 audio_elapsed_ms_last = 0;

/* #1938 decision step 4: an underrun (refill-miss) receipt for the SDL3 device callback.
 *
 * WHY.  The guest-clock work asks "does audio still play in real time?", and until now
 * the only evidence was PCM RMS per phase in the audio e2e, which cannot tell a clean
 * stream from one padded with silence at every other callback.  These counters are the
 * direct observable: how often the device asked for bytes that the guest producers
 * (the HLE interrupt stream and the native AWACS stream) did not have.
 *
 * DEFINITIONS (all on the device callback thread, one writer; relaxed atomics so the
 * exit and census printers on other threads read whole values):
 *   refills       callbacks where SDL asked for more data (additional_amount > 0);
 *   underruns     refills where a guest producer was live (a Sound Manager source is
 *                 open, or either producer stream held bytes) but delivered FEWER bytes
 *                 than were asked for, so the remainder was padded with silence;
 *   idle_refills  refills with no live producer: silence by design, NOT an underrun;
 *   short_bytes   total silence padded across the underruns (short_ms converts it at
 *                 the device format).
 * NOT MEASURED: device-side (CoreAudio) glitches after SDL has its bytes, CD audio
 * (bincue mixes after this decision and is counted as idle when it is the only source),
 * and the SDL2 backend (audio_sdl.cpp prints no [AUDIO] line; absent means unmeasured).
 * The receipt is printed at exit whenever the device opened, and beside every periodic
 * [AUDIO-NATIVE-CENSUS] sample when NS_M18_AUDIO_CENSUS is set. */
static std::atomic<uint64_t> audio_refills{0};
static std::atomic<uint64_t> audio_underruns{0};
static std::atomic<uint64_t> audio_idle_refills{0};
static std::atomic<uint64_t> audio_short_bytes{0};
static bool audio_receipt_registered;

static void audio_underrun_receipt(const char *when)
{
	const int bytes_per_frame = audio_spec.channels *
	        (int)SDL_AUDIO_BYTESIZE(audio_spec.format);
	const double bytes_per_ms = bytes_per_frame > 0 && audio_spec.freq > 0
	        ? (double)audio_spec.freq * bytes_per_frame / 1000.0 : 0.0;
	const uint64_t short_bytes = audio_short_bytes.load(std::memory_order_relaxed);
	fprintf(stderr,
	        "[AUDIO] underruns=%llu refills=%llu idle_refills=%llu short_bytes=%llu "
	        "short_ms=%.1f callbacks=%llu driver=sdl3 when=%s\n",
	        (unsigned long long)audio_underruns.load(std::memory_order_relaxed),
	        (unsigned long long)audio_refills.load(std::memory_order_relaxed),
	        (unsigned long long)audio_idle_refills.load(std::memory_order_relaxed),
	        (unsigned long long)short_bytes,
	        bytes_per_ms > 0.0 ? (double)short_bytes / bytes_per_ms : 0.0,
	        (unsigned long long)audio_callback_count, when);
}

static void audio_underrun_receipt_atexit(void)
{
	audio_underrun_receipt("exit");
	fflush(stderr);
}

/* #2087: [AUDIO-OUT] receipt -- did NON-SILENT samples reach the host device, and from
 * which producer?  Default off; NS_AUDIO_OUT_RECEIPT=1 arms it.
 *
 * WHY.  The callback/refill counters above prove SDL kept asking for bytes, and the
 * native census proves the guest handed us buffers, but neither says the bytes SDL got
 * were audible: a muted mix, a zero volume, a host-quiet window (#2561) or an all-zero
 * guest buffer all look identical to a live beep in those counters.  This counts frames
 * in the FINAL mixed buffer handed to SDL (after volume, mute, host-quiet and CD mixing),
 * and separately in each producer's pre-volume input, so a reader can tell "the guest
 * played nothing" from "the guest played and we silenced it".
 *
 * DEFINITIONS (device callback thread is the only writer):
 *   a frame is non-silent when any channel differs from the format's silence value by
 *   more than AUDIO_OUT_SILENCE_S16 (16-bit) or AUDIO_OUT_SILENCE_U8 (8-bit);
 *   peak is in signed 16-bit units (8-bit samples are scaled by 256);
 *   a BURST opens on the first callback with a non-silent producer OR output frame and
 *   closes after AUDIO_OUT_BURST_GAP_MS of continuous silence in both.  One line per
 *   closed burst; src_frames counts frames with a non-silent producer, out_frames counts
 *   non-silent output frames; audible=0 means the guest produced sound the mix silenced.
 *   start_ms/end_ms are SDL_GetTicks() (ms since SDL init), so ordering against [READY]
 *   is by line position in boot.log (both are stderr), not by these numbers.
 * NOT MEASURED: what CoreAudio does after SDL takes the bytes (device routing, the host's
 * own volume or mute), and the SDL2 backend (no [AUDIO-OUT] line there: absent is
 * UNMEASURED, never zero).  A host-side sample the launcher plays itself, such as
 * SiliconSheep's afplay startup chime, never passes through this process at all. */
#define AUDIO_OUT_SILENCE_S16 64	/* about -54 dBFS: above int16 dither, far below any tone */
#define AUDIO_OUT_SILENCE_U8 1
#define AUDIO_OUT_BURST_GAP_MS 250
static bool audio_out_receipt_enabled = false;
static std::atomic<uint64_t> audio_out_frames{0};
static std::atomic<uint64_t> audio_out_nonsilent{0};
static std::atomic<uint64_t> audio_out_hle_nonsilent{0};
static std::atomic<uint64_t> audio_out_native_nonsilent{0};
static std::atomic<uint64_t> audio_out_suppressed{0};	// producer non-silent, output silent
static std::atomic<int> audio_out_peak{0};
static std::atomic<uint64_t> audio_out_bursts{0};
static std::atomic<uint64_t> audio_out_audible_bursts{0};
static bool audio_out_receipt_registered;
static bool audio_out_device_opened = false;	// any SDL device opened this process
// Burst state: callback thread only, except the exit printer (see its comment).
static bool audio_out_in_burst = false;
static uint32 audio_out_burst_start_ms, audio_out_burst_last_ms;
static uint64 audio_out_burst_src, audio_out_burst_out, audio_out_burst_silent_frames;
static int audio_out_burst_peak;
static unsigned audio_out_burst_sources;	// 1 = hle, 2 = native, 4 = output-only (CD)

/* Count non-silent frames in an interleaved buffer in the device format, and its peak. */
static uint64 audio_out_scan(const uint8 *buf, int len, std::vector<uint8> *mask, int *peak)
{
	const int channels = audio_spec.channels > 0 ? audio_spec.channels : 1;
	const bool s16 = audio_spec.format == SDL_AUDIO_S16BE;
	const int width = s16 ? 2 : 1;
	const int frames = len / (width * channels);
	uint64 count = 0;
	for (int f = 0; f < frames; f++) {
		int frame_peak = 0;
		for (int c = 0; c < channels; c++) {
			const uint8 *p = buf + (f * channels + c) * width;
			const int v = s16 ? std::abs((int)(int16)((p[0] << 8) | p[1]))
			                  : std::abs((int)p[0] - (int)silence_byte) * 256;
			frame_peak = std::max(frame_peak, v);
		}
		const bool loud = s16 ? frame_peak > AUDIO_OUT_SILENCE_S16
		                      : frame_peak > AUDIO_OUT_SILENCE_U8 * 256;
		if (loud) {
			++count;
			if (mask)
				(*mask)[f] = 1;
		}
		if (peak && frame_peak > *peak)
			*peak = frame_peak;
	}
	return count;
}

static void audio_out_burst_print(bool open_at_exit)
{
	const unsigned m = audio_out_burst_sources;
	fprintf(stderr,
	        "[AUDIO-OUT] burst=%llu start_ms=%u end_ms=%u src_frames=%llu out_frames=%llu "
	        "peak=%d sources=%s%s%s audible=%d rate=%d ch=%d driver=sdl3%s\n",
	        (unsigned long long)audio_out_bursts.load(std::memory_order_relaxed),
	        audio_out_burst_start_ms, audio_out_burst_last_ms,
	        (unsigned long long)audio_out_burst_src, (unsigned long long)audio_out_burst_out,
	        audio_out_burst_peak,
	        (m & 1) ? "hle," : "", (m & 2) ? "native," : "", (m & 4) ? "output-only," : "",
	        audio_out_burst_out > 0 ? 1 : 0, audio_spec.freq, audio_spec.channels,
	        open_at_exit ? " open_at_exit=1" : "");
}

/* Called once per refill on the device callback thread with the producer inputs as
 * read (pre-volume) and the final buffer handed to SDL. */
static void audio_out_account(const uint8 *hle, int hle_len, const uint8 *native, int native_len,
                              const uint8 *out, int out_len)
{
	const int channels = audio_spec.channels > 0 ? audio_spec.channels : 1;
	const int width = audio_spec.format == SDL_AUDIO_S16BE ? 2 : 1;
	const int frames = out_len / (width * channels);
	if (frames <= 0)
		return;
	std::vector<uint8> src_mask(frames, 0), out_mask(frames, 0);
	int peak = 0;
	const uint64 hle_n = hle_len > 0 ? audio_out_scan(hle, std::min(hle_len, out_len), &src_mask, NULL) : 0;
	const uint64 native_n = native_len > 0 ? audio_out_scan(native, std::min(native_len, out_len), &src_mask, NULL) : 0;
	const uint64 out_n = audio_out_scan(out, out_len, &out_mask, &peak);
	uint64 src_n = 0, suppressed = 0;
	for (int f = 0; f < frames; f++) {
		src_n += src_mask[f];
		suppressed += (src_mask[f] && !out_mask[f]) ? 1 : 0;
	}
	audio_out_frames.fetch_add((uint64)frames, std::memory_order_relaxed);
	audio_out_nonsilent.fetch_add(out_n, std::memory_order_relaxed);
	audio_out_hle_nonsilent.fetch_add(hle_n, std::memory_order_relaxed);
	audio_out_native_nonsilent.fetch_add(native_n, std::memory_order_relaxed);
	audio_out_suppressed.fetch_add(suppressed, std::memory_order_relaxed);
	if (peak > audio_out_peak.load(std::memory_order_relaxed))
		audio_out_peak.store(peak, std::memory_order_relaxed);

	const uint32 now = SDL_GetTicks();
	if (src_n || out_n) {
		if (!audio_out_in_burst) {
			audio_out_in_burst = true;
			audio_out_bursts.fetch_add(1, std::memory_order_relaxed);
			audio_out_burst_start_ms = now;
			audio_out_burst_src = audio_out_burst_out = 0;
			audio_out_burst_peak = 0;
			audio_out_burst_sources = 0;
		}
		audio_out_burst_silent_frames = 0;
		audio_out_burst_last_ms = now;
		audio_out_burst_src += src_n;
		audio_out_burst_out += out_n;
		audio_out_burst_peak = std::max(audio_out_burst_peak, peak);
		audio_out_burst_sources |= (hle_n ? 1u : 0u) | (native_n ? 2u : 0u) |
		                           (out_n && !src_n ? 4u : 0u);
	} else if (audio_out_in_burst) {
		audio_out_burst_silent_frames += (uint64)frames;
		const uint64 gap = audio_spec.freq > 0
		    ? (uint64)audio_spec.freq * AUDIO_OUT_BURST_GAP_MS / 1000 : 0;
		if (audio_out_burst_silent_frames >= gap) {
			if (audio_out_burst_out)
				audio_out_audible_bursts.fetch_add(1, std::memory_order_relaxed);
			audio_out_burst_print(false);
			audio_out_in_burst = false;
		}
	}
}

/* At exit the device callback has normally stopped (AudioExit closes the stream before
 * the process exits). If it has not, the burst fields can race with one last refill; this
 * is a diagnostic printer, so the cost is a possibly stale open-burst line, never a hang. */
static void audio_out_receipt_atexit(void)
{
	if (audio_out_in_burst) {
		if (audio_out_burst_out)
			audio_out_audible_bursts.fetch_add(1, std::memory_order_relaxed);
		audio_out_burst_print(true);
		audio_out_in_burst = false;
	}
	fprintf(stderr,
	        "[AUDIO-OUT] when=exit frames=%llu out_nonsilent=%llu peak=%d hle_nonsilent=%llu "
	        "native_nonsilent=%llu suppressed=%llu bursts=%llu audible_bursts=%llu "
	        "rate=%d ch=%d device_open=%d driver=sdl3\n",
	        (unsigned long long)audio_out_frames.load(std::memory_order_relaxed),
	        (unsigned long long)audio_out_nonsilent.load(std::memory_order_relaxed),
	        audio_out_peak.load(std::memory_order_relaxed),
	        (unsigned long long)audio_out_hle_nonsilent.load(std::memory_order_relaxed),
	        (unsigned long long)audio_out_native_nonsilent.load(std::memory_order_relaxed),
	        (unsigned long long)audio_out_suppressed.load(std::memory_order_relaxed),
	        (unsigned long long)audio_out_bursts.load(std::memory_order_relaxed),
	        (unsigned long long)audio_out_audible_bursts.load(std::memory_order_relaxed),
	        audio_spec.freq, audio_spec.channels, audio_out_device_opened ? 1 : 0);
	fflush(stderr);
}

static void audio_census_dump(void)
{
	fprintf(stderr,
	        "[AUDIO-CENSUS] requested=%llu acked=%llu serviced=%llu "
	        "no_source_loops=%llu num_sources=%d mixer=%08x audio_open=%d\n",
	        (unsigned long long)audio_census_irq_requested.load(),
	        (unsigned long long)audio_census_irq_acked.load(),
	        (unsigned long long)audio_census_irq_serviced.load(),
	        (unsigned long long)audio_census_no_source_loops.load(),
	        AudioStatus.num_sources, AudioStatus.mixer, audio_open ? 1 : 0);
	fprintf(stderr,
	        "[AUDIO-BUFFER-REGION] #2170 scd_buffer copies by guest region: ram=%llu rom=%llu other=%llu "
	        "last_other=%08x (counts copies, not validity; RAM=[%08x,+%08x) ROM=[%08x,+%08x))\n",
	        (unsigned long long)audio_buf_ram.load(), (unsigned long long)audio_buf_rom.load(),
	        (unsigned long long)audio_buf_other.load(), (unsigned)audio_buf_other_last.load(),
	        (unsigned)RAMBase, (unsigned)RAMSize, (unsigned)ROMBase, (unsigned)ROM_AREA_SIZE);
	fprintf(stderr,
	        "[AUDIO-NATIVE-CENSUS] driver=sdl3 t_ms=%u calls=%llu accepted=%llu reject={boundary:%llu,"
	        "format:%llu,descriptor:%llu,stream_format:%llu,put:%llu,full:%llu} callbacks=%llu "
	        "muted=%d last={data:%08x,format:%08x,channels:%u,frames:%u,buffer:%08x,rate:%u}\n",
	        audio_elapsed_ms_last,
	        (unsigned long long)audio_native_calls,
	        (unsigned long long)audio_native_accepted,
	        (unsigned long long)audio_native_reject_boundary,
	        (unsigned long long)audio_native_reject_format,
	        (unsigned long long)audio_native_reject_descriptor,
	        (unsigned long long)audio_native_reject_stream_format,
	        (unsigned long long)audio_native_reject_put,
	        (unsigned long long)audio_native_reject_full,
	        (unsigned long long)audio_callback_count,
	        (main_mute.load(std::memory_order_relaxed) || speaker_mute) ? 1 : 0,
	        audio_native_last_sound_data, audio_native_last_format,
	        unsigned(audio_native_last_channels), audio_native_last_frames,
	        audio_native_last_buffer, audio_native_last_rate);
}

/*
 *  Initialization
 */

// Set AudioStatus to reflect current audio stream format
static void set_audio_status_format(void)
{
	AudioStatus.sample_rate = audio_sample_rates[audio_sample_rate_index];
	AudioStatus.sample_size = audio_sample_sizes[audio_sample_size_index];
	AudioStatus.channels = audio_channel_counts[audio_channel_count_index];
}

static SDL_AudioStream * main_open_sdl_stream = NULL;

// Init SDL audio system
static bool open_sdl_audio(void)
{
	// SDL supports a variety of twisted little audio formats, all different
	if (audio_sample_sizes.empty()) {
		audio_sample_rates.push_back(11025 << 16);
		audio_sample_rates.push_back(22050 << 16);
		audio_sample_rates.push_back(44100 << 16);
		audio_sample_sizes.push_back(8);
		audio_sample_sizes.push_back(16);
		audio_channel_counts.push_back(1);
		audio_channel_counts.push_back(2);

		// Default to highest supported values
		audio_sample_rate_index = (int)audio_sample_rates.size() - 1;
		audio_sample_size_index = (int)audio_sample_sizes.size() - 1;
		audio_channel_count_index = (int)audio_channel_counts.size() - 1;
	}

	//memset(&audio_spec, 0, sizeof(audio_spec));
	audio_spec.format = (audio_sample_sizes[audio_sample_size_index] == 8) ? SDL_AUDIO_U8 : SDL_AUDIO_S16BE;
	audio_spec.channels = audio_channel_counts[audio_channel_count_index];
	audio_spec.freq = audio_sample_rates[audio_sample_rate_index] >> 16;

	D(bug("Opening SDL audio device stream, freq %d chan %d format %s\n", audio_spec.freq, audio_spec.channels,
		SDL_GetAudioFormatName(audio_spec.format)));

	assert(!main_open_sdl_stream);
	awacs_output = MachineProfileIsNewWorld() && MachineDevAwacsEnabled();
	native_idle = true;

	// Open the audio device, forcing the desired format
	SDL_AudioStream *stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &audio_spec, stream_func, NULL);
	if (stream == NULL) {
		fprintf(stderr, "WARNING: Cannot open audio: %s\n", SDL_GetError());
		return false;
	}
	main_open_sdl_stream = stream;
	audio_out_device_opened = true;
	if (!audio_receipt_registered) {	// #1938: one exit receipt per process, once a device opened
		audio_receipt_registered = true;
		atexit(audio_underrun_receipt_atexit);
	}
	silence_byte = SDL_GetSilenceValueForFormat(audio_spec.format);
#if defined(BINCUE)
	/* This volume is latched for the life of the bincue mixer -- there is no
	 * SetAudioVol_bincue -- so pass the unmuted level. Latching 0 on an open
	 * that happens to occur while muted would silence CD audio permanently. */
	OpenAudio_bincue(audio_spec.freq, audio_spec.format, audio_spec.channels, silence_byte, (int)(get_audio_volume_unmuted()*128));
#endif

	printf("Using SDL/%s audio output\n", SDL_GetCurrentAudioDriver());
	audio_frames_per_block = 4096 >> PrefsFindInt32("sound_buffer");
	// #1041: parity with audio_sdl.cpp's "Audio: N Hz, N-bit, N ch" line --
	// SDL2's harness parses it to know the disk-audio capture's exact PCM
	// format (this fork's SDL3 audio_spec.format is always S16BE/U8, matching
	// SDL2's AUDIO_S16MSB/AUDIO_U8) rather than assume it never renegotiates.
	printf("Audio: %d Hz, %d-bit, %d ch, %d frames/block\n",
	       audio_spec.freq, audio_sample_sizes[audio_sample_size_index],
	       audio_spec.channels, audio_frames_per_block);
	// A non-tty stdout is fully buffered, so a harness reading the log
	// mid-boot (rather than after process exit, when libc flushes everything)
	// would otherwise wait indefinitely for this line. Diagnostic only.
	fflush(stdout);
	if (!start_threads()) {
#if defined(BINCUE)
		CloseAudio_bincue();
#endif
		SDL_DestroyAudioStream(stream);
		main_open_sdl_stream = NULL;
		return false;
	}
	SDL_ResumeAudioDevice(SDL_GetAudioStreamDevice(stream));
	return true;
}

static bool start_threads() {
	interrupt_stream = SDL_CreateAudioStream(&audio_spec, &audio_spec);
	if (interrupt_stream == NULL) {
		fprintf(stderr, "WARNING: Cannot create SDL interrupt audio stream: %s\n", SDL_GetError());
		return false;
	}
	native_stream = SDL_CreateAudioStream(&audio_spec, &audio_spec);
	if (native_stream == NULL) {
		fprintf(stderr, "WARNING: Cannot create SDL native audio stream: %s\n", SDL_GetError());
		SDL_DestroyAudioStream(interrupt_stream);
		interrupt_stream = NULL;
		return false;
	}
	native_stream_stopped.store(false, std::memory_order_release);
	native_stream_epoch.fetch_add(1, std::memory_order_acq_rel);
	/* The semaphore outlives format-driven stream replacement. Drain any guest
	 * ACK racing the previous teardown so it cannot satisfy the new producer. */
	while (audio_irq_done_sem != NULL && SDL_TryWaitSemaphore(audio_irq_done_sem)) {}
	assert(interrupt_thread == NULL);
	interrupt_thread_quit.store(false, std::memory_order_release);
	interrupt_thread = SDL_CreateThread(interrupt_thread_func, "audio_sdl3_interrupt_thread", NULL);
	if (interrupt_thread == NULL) {
		fprintf(stderr, "WARNING: Cannot create SDL interrupt audio thread: %s\n", SDL_GetError());
		SDL_DestroyAudioStream(native_stream);
		native_stream = NULL;
		SDL_DestroyAudioStream(interrupt_stream);
		interrupt_stream = NULL;
		return false;
	}
	return true;
}

static void stop_threads() {
	exit_startup = true;
	if (startup_thread != NULL)
		SDL_WaitThread(startup_thread, NULL);
	startup_thread = NULL;
	//
	interrupt_thread_quit.store(true, std::memory_order_release);
	wake_interrupt_thread();
	/* The producer can be asleep waiting for a guest ACK when teardown starts.
	 * Wake it before join so a stopped CPU cannot strand host shutdown. */
	if (interrupt_thread != NULL && audio_irq_done_sem != NULL)
		SDL_SignalSemaphore(audio_irq_done_sem);
	if (interrupt_thread != NULL)
		SDL_WaitThread(interrupt_thread, NULL);
	interrupt_thread = NULL;
	// A reopen must not replay the previous device's unconsumed host snapshot.
	(void)take_interrupt_audio_block();
	if (interrupt_stream != NULL) {
		SDL_DestroyAudioStream(interrupt_stream);
		interrupt_stream = NULL;
	}
	SDL_AudioStream *stream_to_destroy = NULL;
	{
		std::lock_guard<std::mutex> lock(native_queue_mutex);
		if (native_stream != NULL) {
			stream_to_destroy = native_stream;
			native_stream = NULL;
			native_stream_epoch.fetch_add(1, std::memory_order_acq_rel);
		}
	}
	if (stream_to_destroy != NULL) {
		native_queue_cv.notify_all();
		SDL_DestroyAudioStream(stream_to_destroy);
	}
}

static bool close_sdl_audio() {
	/* stream_func reads both producer streams. Pause and destroy the callback
	 * owner first so SDL drains and fences any in-flight stream_func() before
	 * stop_threads() tears down interrupt_stream and native_stream. */
	bool had_stream = false;
	if (main_open_sdl_stream) {
		SDL_PauseAudioDevice(SDL_GetAudioStreamDevice(main_open_sdl_stream));
		SDL_DestroyAudioStream(main_open_sdl_stream);
		main_open_sdl_stream = NULL;
		had_stream = true;
	}
	stop_threads();
	return had_stream;
}

static bool open_audio(void)
{
	// Try to open SDL audio
	if (!open_sdl_audio()) {
		WarningAlert(GetString(STR_NO_AUDIO_WARN));
		return false;
	}

	// Device opened, set AudioStatus
	set_audio_status_format();

	// Everything went fine
	audio_open = true;
	return true;
}

/*
 *  Sound input: SDL3 recording backend + deterministic test-tone path (#11, #78)
 *
 *  Ported from cat7/macemu-cat7 (fba7fde7e2, GPL-2.0-or-later, Claude Opus 5.5)
 *  with SheepStation runtime enable/disable, named host device selection,
 *  and NS_SOUNDIN_TEST_TONE=1 synthetic 440 Hz capture.
 */

static std::mutex in_mutex;
static SDL_AudioStream *in_stream = NULL;
static bool in_runtime_mic_enabled = false;
static bool in_runtime_cam_enabled = false;
static std::string in_runtime_mic_device;
static std::string in_runtime_cam_device;
static bool in_tone_active = false;
static int in_tone_rate = 22254;
static int in_tone_bits = 8;
static int in_tone_channels = 1;
static bool in_tone_signed = false;
static double in_tone_phase = 0.0;
static float in_tone_gain = 1.0f;

static bool in_test_tone_enabled(void)
{
	static int cached = -1;
	if (cached < 0) {
		const char *env = getenv("NS_SOUNDIN_TEST_TONE");
		cached = (env != NULL && strcmp(env, "1") == 0) ? 1 : 0;
	}
	return cached == 1;
}

static SDL_AudioDeviceID resolve_recording_device_id(const std::string &requested)
{
	if (requested.empty() || requested == "default" || requested == "Default")
		return SDL_AUDIO_DEVICE_DEFAULT_RECORDING;
	int count = 0;
	SDL_AudioDeviceID *devs = SDL_GetAudioRecordingDevices(&count);
	if (!devs || count <= 0) {
		SDL_free(devs);
		return 0;
	}
	SDL_AudioDeviceID exact = 0;
	SDL_AudioDeviceID prefix_or_sub = 0;
	for (int i = 0; i < count; i++) {
		const char *name = SDL_GetAudioDeviceName(devs[i]);
		if (!name)
			continue;
		if (requested == name) {
			exact = devs[i];
			break;
		}
		if (!prefix_or_sub && strstr(name, requested.c_str()) != NULL)
			prefix_or_sub = devs[i];
	}
	SDL_free(devs);
	return exact ? exact : prefix_or_sub;
}

static void SDLCALL in_stream_func(void *, SDL_AudioStream *, int, int)
{
	SoundInDataArrived();
}

static bool in_start_locked(int rate, int bits, int channels, bool is_signed)
{
	if (!in_runtime_mic_enabled)
		return false;

	if (in_test_tone_enabled()) {
		in_tone_rate = rate > 0 ? rate : 22254;
		in_tone_bits = bits == 16 ? 16 : 8;
		in_tone_channels = channels == 2 ? 2 : 1;
		in_tone_signed = is_signed;
		in_tone_phase = 0.0;
		in_tone_active = true;
		SoundInDataArrived();
		return true;
	}

	if ((SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO) == 0 && !SDL_InitSubSystem(SDL_INIT_AUDIO)) {
		fprintf(stderr, "WARNING: Cannot init SDL audio subsystem for recording: %s\n", SDL_GetError());
		return false;
	}

	SDL_AudioSpec spec = {};
	spec.format = bits == 16 ? SDL_AUDIO_S16BE : (is_signed ? SDL_AUDIO_S8 : SDL_AUDIO_U8);
	spec.channels = channels;
	spec.freq = rate;

	if (in_stream) {
		in_tone_rate = rate;
		in_tone_bits = bits;
		in_tone_channels = channels;
		in_tone_signed = is_signed;
		if (!SDL_SetAudioStreamFormat(in_stream, NULL, &spec)) {
			D(bug("SDL_SetAudioStreamFormat (recording) failed: %s\n", SDL_GetError()));
			return false;
		}
		return true;
	}

	SDL_AudioDeviceID dev_id = resolve_recording_device_id(in_runtime_mic_device);
	if (dev_id == 0) {
		fprintf(stderr, "WARNING: Requested audio recording device not found: %s\n",
		        in_runtime_mic_device.c_str());
		return false;
	}
	in_stream = SDL_OpenAudioDeviceStream(dev_id, &spec, in_stream_func, NULL);
	if (in_stream == NULL) {
		fprintf(stderr, "WARNING: Cannot open audio recording device: %s\n", SDL_GetError());
		return false;
	}
	in_tone_rate = rate;
	in_tone_bits = bits;
	in_tone_channels = channels;
	in_tone_signed = is_signed;
	SDL_ResumeAudioStreamDevice(in_stream);
	return true;
}

static bool in_start(int rate, int bits, int channels, bool is_signed)
{
	std::lock_guard<std::mutex> lock(in_mutex);
	return in_start_locked(rate, bits, channels, is_signed);
}

static void in_stop_locked(void)
{
	in_tone_active = false;
	if (in_stream) {
		SDL_DestroyAudioStream(in_stream);
		in_stream = NULL;
	}
}

static void in_stop(void)
{
	std::lock_guard<std::mutex> lock(in_mutex);
	in_stop_locked();
}

static bool in_is_running(void)
{
	std::lock_guard<std::mutex> lock(in_mutex);
	return in_runtime_mic_enabled && (in_stream != NULL || in_tone_active);
}

static uint32 in_available(void)
{
	std::lock_guard<std::mutex> lock(in_mutex);
	if (!in_runtime_mic_enabled)
		return 0;
	if (in_tone_active)
		return 4096;
	int n = in_stream ? SDL_GetAudioStreamAvailable(in_stream) : 0;
	return n > 0 ? (uint32)n : 0;
}

static uint32 in_read(uint8 *buf, uint32 len)
{
	std::lock_guard<std::mutex> lock(in_mutex);
	if (!in_runtime_mic_enabled || len == 0)
		return 0;
	if (in_tone_active) {
		const uint32 frame_bytes = (uint32)((in_tone_bits / 8) * in_tone_channels);
		if (frame_bytes == 0)
			return 0;
		const uint32 frames = len / frame_bytes;
		if (frames == 0)
			return 0;
		const double step = 440.0 / (double)in_tone_rate;
		const float amp = std::min(1.0f, std::max(0.05f, 0.45f * in_tone_gain));
		uint32 out_ofs = 0;
		for (uint32 f = 0; f < frames; f++) {
			const double s = std::sin(in_tone_phase * 2.0 * M_PI) * amp;
			in_tone_phase += step;
			if (in_tone_phase >= 1.0)
				in_tone_phase -= 1.0;
			if (in_tone_bits == 16) {
				int16 v = (int16)std::lround(s * 32767.0);
				for (int ch = 0; ch < in_tone_channels; ch++) {
					buf[out_ofs++] = (uint8)((v >> 8) & 0xff);
					buf[out_ofs++] = (uint8)(v & 0xff);
				}
			} else if (in_tone_signed) {
				int8 v = (int8)std::lround(s * 127.0);
				for (int ch = 0; ch < in_tone_channels; ch++)
					buf[out_ofs++] = (uint8)v;
			} else {
				uint8 v = (uint8)std::lround((s * 127.0) + 128.0);
				for (int ch = 0; ch < in_tone_channels; ch++)
					buf[out_ofs++] = v;
			}
		}
		return out_ofs;
	}
	int n = in_stream ? SDL_GetAudioStreamData(in_stream, buf, len) : 0;
	return n > 0 ? (uint32)n : 0;
}

static void in_clear(void)
{
	std::lock_guard<std::mutex> lock(in_mutex);
	if (in_tone_active)
		in_tone_phase = 0.0;
	if (in_stream)
		SDL_ClearAudioStream(in_stream);
}

static void in_set_gain(float gain)
{
	std::lock_guard<std::mutex> lock(in_mutex);
	in_tone_gain = gain;
	if (in_stream)
		SDL_SetAudioStreamGain(in_stream, gain);
}

static const audio_in_backend sdl3_audio_in = {
	in_start, in_stop, in_is_running, in_available, in_read, in_clear, in_set_gain
};

bool audio_in_set_runtime_capture(bool mic_enabled, const char *mic_device,
                                  bool camera_enabled, const char *camera_device)
{
	bool need_notify = false;
	bool reopened = true;
	{
		std::lock_guard<std::mutex> lock(in_mutex);
		const std::string next_mic_dev = mic_device ? mic_device : "";
		const std::string next_cam_dev = camera_device ? camera_device : "";
		const bool device_changed = (next_mic_dev != in_runtime_mic_device);
		const bool was_active = (in_stream != NULL || in_tone_active);
		const int prev_rate = in_tone_rate;
		const int prev_bits = in_tone_bits;
		const int prev_ch = in_tone_channels;
		const bool prev_signed = in_tone_signed;
		in_runtime_mic_enabled = mic_enabled;
		in_runtime_mic_device = next_mic_dev;
		in_runtime_cam_enabled = camera_enabled;
		in_runtime_cam_device = next_cam_dev;
		if (!mic_enabled || device_changed) {
			if (was_active) {
				in_stop_locked();
				if (mic_enabled && device_changed) {
					reopened = in_start_locked(prev_rate, prev_bits, prev_ch, prev_signed);
				}
				need_notify = true;
			}
		}
	}
	if (need_notify)
		SoundInDataArrived();
	return reopened;
}

void audio_in_get_runtime_capture(bool *mic_enabled, bool *mic_active,
                                  char *mic_device, size_t mic_device_cap,
                                  bool *camera_enabled,
                                  char *camera_device, size_t camera_device_cap)
{
	std::lock_guard<std::mutex> lock(in_mutex);
	if (mic_enabled)
		*mic_enabled = in_runtime_mic_enabled;
	if (mic_active)
		*mic_active = in_runtime_mic_enabled && (in_stream != NULL || in_tone_active);
	if (mic_device && mic_device_cap > 0)
		snprintf(mic_device, mic_device_cap, "%s", in_runtime_mic_device.c_str());
	if (camera_enabled)
		*camera_enabled = in_runtime_cam_enabled;
	if (camera_device && camera_device_cap > 0)
		snprintf(camera_device, camera_device_cap, "%s", in_runtime_cam_device.c_str());
}

void AudioInit(void)
{
	{
		std::lock_guard<std::mutex> lock(in_mutex);
		in_runtime_mic_enabled = SoundInFeatureEnabled();
		const char *dev = PrefsFindString("soundindevice");
		in_runtime_mic_device = dev ? dev : "";
		in_runtime_cam_enabled = false;
		in_runtime_cam_device.clear();
	}
	// Sound input is independent of output (and of "nosound")
	__atomic_store_n(&AudioInBackend, &sdl3_audio_in, __ATOMIC_RELEASE);

	/* Real games may wait on work performed by the Apple Mixer callback. This
	 * default-off census distinguishes a lost interrupt from the last source
	 * being removed; either can otherwise look like an unrelated render hang. */
	const char *census = getenv("NS_M18_AUDIO_CENSUS");
	if (!audio_census_registered && census && *census && *census != '0') {
		audio_census_registered = true;
		atexit(audio_census_dump);
	}
	/* #2087: armed before the nosound early return, so an armed run whose device never
	 * opened still prints device_open=0 at exit; a gate must read that as UNMEASURED. */
	const char *out_receipt = getenv("NS_AUDIO_OUT_RECEIPT");
	if (out_receipt && *out_receipt && *out_receipt != '0') {
		audio_out_receipt_enabled = true;
		if (!audio_out_receipt_registered) {
			audio_out_receipt_registered = true;
			atexit(audio_out_receipt_atexit);
		}
	}
	// Init audio status and feature flags
	AudioStatus.sample_rate = 44100 << 16;
	AudioStatus.sample_size = 16;
	AudioStatus.channels = 2;
	AudioStatus.mixer = 0;
	AudioStatus.num_sources = 0;
	audio_component_flags = cmpWantsRegisterMessage | kStereoOut | k16BitOut;

	// Sound disabled in prefs? Then do nothing
	if (PrefsFindBool("nosound"))
		return;

	// Init semaphore
	audio_irq_done_sem = SDL_CreateSemaphore(0);
	if (audio_irq_done_sem == NULL) {
		fprintf(stderr, "WARNING: Cannot create SDL audio semaphore: %s\n", SDL_GetError());
		return;
	}
#ifdef BINCUE
	InitBinCue();
#endif
	// Open and initialize audio device
	open_audio();
}


/*
 *  Deinitialization
 */

static void close_audio(void)
{
	exit_startup = true;
	while (playing_startup)
		SDL_Delay(10);
	exit_startup = false;
	// Close audio device
	close_sdl_audio();
	audio_open = false;
}

void AudioExit(void)
{
	{
		std::lock_guard<std::mutex> lock(in_mutex);
		in_runtime_mic_enabled = false;
		in_stop_locked();
	}
	__atomic_store_n(&AudioInBackend, (const audio_in_backend *)NULL, __ATOMIC_RELEASE);
	// Close audio device
	close_audio();
#ifdef BINCUE
	ExitBinCue();
#endif
	// Delete semaphore
	if (audio_irq_done_sem) {
		SDL_DestroySemaphore(audio_irq_done_sem);
		audio_irq_done_sem = NULL;
	}
}


/*
 *  First source added, start audio stream
 */

void audio_enter_stream()
{
	wake_interrupt_thread();
}


/*
 *  Last source removed, stop audio stream
 */

void audio_exit_stream()
{
}

static int native_stream_max_queue_bytes(void)
{
	const int bytes_per_frame = audio_spec.channels *
		(int)SDL_AUDIO_BYTESIZE(audio_spec.format);
	if (audio_spec.freq <= 0 || bytes_per_frame <= 0)
		return 0;
	return (int)(((int64_t)audio_spec.freq * bytes_per_frame *
	              NATIVE_STREAM_MAX_QUEUE_MS) / 1000);
}

void audio_start_native_stream(void)
{
	native_stream_stopped.store(false, std::memory_order_release);
}

void audio_stop_native_stream(void)
{
	{
		std::lock_guard<std::mutex> lock(native_queue_mutex);
		native_stream_stopped.store(true, std::memory_order_release);
		native_stream_epoch.fetch_add(1, std::memory_order_acq_rel);
		if (native_stream != NULL)
			SDL_ClearAudioStream(native_stream);
	}
	native_queue_cv.notify_all();
}

// Queue the guest descriptor at the AWACS hardware boundary. SDL_AudioStream owns
// rate/channel conversion here; copying raw bytes into the device-format stream
// would make valid 22.05 kHz mono sounds play at the wrong speed and channel layout.
bool audio_enqueue_native_buffer(uint32 sound_data)
{
	++audio_native_calls;
	audio_native_last_sound_data = sound_data;
	if (!native_stream || !sound_data) {
		++audio_native_reject_boundary;
		return false;
	}
	if (native_stream_stopped.load(std::memory_order_acquire)) {
		++audio_native_reject_full;
		return false;
	}
	// Only fields through scd_buffer are consumed; the reserved tail is unused.
	if (!audio_guest_fields_ok(NS_HLE_SITE_AUDIO_NATIVE_DESCRIPTOR,
	                           sound_data, scd_buffer + 4)) {
		++audio_native_reject_descriptor;
		return false;
	}

	const uint32 format = ReadMacInt32(sound_data + scd_format);
	audio_native_last_format = format;
	SDL_AudioFormat source_format;
	int sample_size;
	if (format == FOURCC('t','w','o','s')) {
		source_format = SDL_AUDIO_S16BE;
		sample_size = 2;
	} else if (format == FOURCC('r','a','w',' ')) {
		source_format = SDL_AUDIO_U8;
		sample_size = 1;
	} else {
		++audio_native_reject_format;
		return false;
	}

	static constexpr uint16 kMaxAudioChannels = 8u;
	static constexpr uint32 kMaxAudioBlockBytes = 4u * 1024u * 1024u;
	static constexpr uint32 kMinAudioRateHz = 4000u;
	static constexpr uint32 kMaxAudioRateHz = 96000u;
	const uint16 channels = ReadMacInt16(sound_data + scd_numChannels);
	const uint32 frames = ReadMacInt32(sound_data + scd_sampleCount);
	const uint32 buffer = ReadMacInt32(sound_data + scd_buffer);
	const uint32 rate = ReadMacInt32(sound_data + scd_sampleRate) >> 16;
	audio_native_last_channels = channels;
	audio_native_last_frames = frames;
	audio_native_last_buffer = buffer;
	audio_native_last_rate = rate;
	if (!channels || channels > kMaxAudioChannels || !frames || !buffer ||
	    frames > kMaxAudioBlockBytes / (uint32)(sample_size * channels)) {
		++audio_native_reject_descriptor;
		return false;
	}
	if (rate < kMinAudioRateHz || rate > kMaxAudioRateHz) {
		++audio_native_reject_stream_format;
		return false;
	}

	const int size = frames * sample_size * channels;
	if (!audio_guest_fields_ok(NS_HLE_SITE_AUDIO_NATIVE_SAMPLES,
	                           buffer, (uint32)size)) {
		++audio_native_reject_boundary;
		return false;
	}
	std::vector<uint8> data(size);
	audio_buf_region_count(buffer, (uint32)size);
	if (!audio_copy_guest_samples(data.data(), buffer, (uint32)size)) {
		++audio_native_reject_boundary;
		return false;
	}
	SDL_AudioSpec source_spec = { source_format, channels, (int)rate };
	/* Convert up front rather than retuning a shared stream's input format: the
	 * HLE pump owns interrupt_stream's format, so a native block left queued
	 * there would be re-read under whichever spec the pump set last. */
	uint8 *converted = NULL;
	int converted_size = 0;
	if (!source_spec.freq ||
	    !SDL_ConvertAudioSamples(&source_spec, data.data(), size, &audio_spec,
	                             &converted, &converted_size) ||
	    !converted || converted_size <= 0) {
		++audio_native_reject_stream_format;
		if (converted)
			SDL_free(converted);
		return false;
	}
	const int max_queue = native_stream_max_queue_bytes();
	bool put = false;
	bool rejected_full = false;
	{
		std::unique_lock<std::mutex> lock(native_queue_mutex);
		const uint64_t start_epoch = native_stream_epoch.load(std::memory_order_acquire);
		uint64_t last_drain = native_drain_seq.load(std::memory_order_acquire);
		auto idle_deadline = std::chrono::steady_clock::now() +
			std::chrono::milliseconds(NATIVE_STREAM_IDLE_DRAIN_MS);
		while (max_queue > 0 &&
		       native_stream != NULL &&
		       !interrupt_thread_quit.load(std::memory_order_acquire) &&
		       !native_stream_stopped.load(std::memory_order_acquire) &&
		       native_stream_epoch.load(std::memory_order_acquire) == start_epoch &&
		       SDL_GetAudioStreamQueued(native_stream) >= max_queue) {
			const std::cv_status st = native_queue_cv.wait_until(lock, idle_deadline);
			const uint64_t cur_drain = native_drain_seq.load(std::memory_order_acquire);
			if (cur_drain != last_drain) {
				last_drain = cur_drain;
				idle_deadline = std::chrono::steady_clock::now() +
					std::chrono::milliseconds(NATIVE_STREAM_IDLE_DRAIN_MS);
			} else if (st == std::cv_status::timeout) {
				break;
			}
		}
		if (!native_stream ||
		    interrupt_thread_quit.load(std::memory_order_acquire) ||
		    native_stream_stopped.load(std::memory_order_acquire) ||
		    native_stream_epoch.load(std::memory_order_acquire) != start_epoch ||
		    (max_queue > 0 && SDL_GetAudioStreamQueued(native_stream) >= max_queue)) {
			rejected_full = true;
		} else {
			put = SDL_PutAudioStreamData(native_stream, converted, converted_size);
		}
	}
	SDL_free(converted);
	if (rejected_full) {
		++audio_native_reject_full;
		return false;
	}
	if (!put) {
		++audio_native_reject_put;
		return false;
	}
	++audio_native_accepted;
	return true;
}

void audio_enqueue_awacs_pcm(const int16 *samples, size_t frame_count, int sample_rate_hz)
{
	if (!samples || frame_count == 0 || sample_rate_hz <= 0)
		return;
	if (frame_count > (size_t)INT_MAX / (2u * sizeof(int16)))
		return;
	SDL_AudioSpec dst_spec = {};
	{
		std::lock_guard<std::mutex> lock(native_queue_mutex);
		if (!native_stream || interrupt_thread_quit.load(std::memory_order_acquire))
			return;
		dst_spec = audio_spec;
	}
	const int src_bytes = (int)(frame_count * 2u * sizeof(int16));
	SDL_AudioSpec source_spec = { SDL_AUDIO_S16, 2, sample_rate_hz };
	uint8 *converted = NULL;
	int converted_size = 0;
	if (!SDL_ConvertAudioSamples(&source_spec, (const Uint8 *)samples, src_bytes, &dst_spec,
	                             &converted, &converted_size) ||
	    !converted || converted_size <= 0) {
		if (converted)
			SDL_free(converted);
		return;
	}
	bool put = false;
	{
		std::lock_guard<std::mutex> lock(native_queue_mutex);
		if (native_stream != NULL &&
		    !interrupt_thread_quit.load(std::memory_order_acquire))
			put = SDL_PutAudioStreamData(native_stream, converted, converted_size);
	}
	SDL_free(converted);
	if (put)
		++audio_native_accepted;
}

int audio_awacs_queued_ms(void)
{
	std::lock_guard<std::mutex> lock(native_queue_mutex);
	const int bytes_per_frame = audio_spec.channels * (int)SDL_AUDIO_BYTESIZE(audio_spec.format);
	if (!native_stream || audio_spec.freq <= 0 || bytes_per_frame <= 0)
		return -1;
	const int queued = SDL_GetAudioStreamQueued(native_stream);
	if (queued < 0)
		return -1;
	return (int)(((int64_t)queued * 1000) / ((int64_t)audio_spec.freq * bytes_per_frame));
}

void audio_clear_awacs_stream(void)
{
	{
		std::lock_guard<std::mutex> lock(native_queue_mutex);
		native_stream_epoch.fetch_add(1, std::memory_order_acq_rel);
		if (native_stream != NULL)
			SDL_ClearAudioStream(native_stream);
	}
	native_queue_cv.notify_all();
}


/*
 *  Streaming function
 */

static int time_to_stream_bytes(int time_ms) {
	// The caller supplies milliseconds. Dividing by 100 made every queue target
	// ten times too large, hiding underruns behind excessive latency and over-pulls.
	int time_numerator = time_ms;
	int time_denominator = 1000;

	// sample size across all channels
	int sample_size = AudioStatus.channels * (AudioStatus.sample_size >> 3); // bytes
	// Take care with data types
	// - AudioStatus.sample_rate Hz is in 16.16 fixed point and will overflow if we multiply its uint32 by even 2
	int time_samples = ((int)(((uint64)AudioStatus.sample_rate * time_numerator) >> 16) / time_denominator);
	// - We want a number of bytes that is an integer multiple of a sample for each channel
	return time_samples * sample_size;
}

static SDL3InterruptBlock prepare_interrupt_audio_block()
{
	SDL3InterruptBlock block;
	if (!audio_data)
		return block;
	// Reacquire after Execute68k: the mixer may have changed the result mapping.
	const uint8 *state = audio_guest_span(NS_HLE_SITE_AUDIO_INTERRUPT_STATE,
	                                    (uint64)audio_data + adatStreamInfo, 4,
	                                    VMGB_ACCESS_READ);
	if (!state)
		return block;
	const uint32 info = (uint32(state[0]) << 24) | (uint32(state[1]) << 16) |
	                    (uint32(state[2]) << 8) | state[3];
	if (!info || !audio_guest_fields_ok(NS_HLE_SITE_AUDIO_INTERRUPT_DESCRIPTOR,
	                                  info, scd_buffer + 4))
		return block;

	const uint32 format = ReadMacInt32(info + scd_format);
	const bool known_format = format == FOURCC('t','w','o','s') ||
	                          format == FOURCC('r','a','w',' ');
	const SDL_AudioFormat source_format = format == FOURCC('t','w','o','s')
	    ? SDL_AUDIO_S16BE : SDL_AUDIO_U8;
	static constexpr uint16 kMaxAudioChannels = 8u;
	static constexpr uint32 kMaxAudioBlockBytes = 4u * 1024u * 1024u;
	static constexpr uint32 kMinAudioRateHz = 4000u;
	static constexpr uint32 kMaxAudioRateHz = 96000u;
	const uint16 channels = ReadMacInt16(info + scd_numChannels);
	const uint32 frames = ReadMacInt32(info + scd_sampleCount);
	const uint32 bytes_per_frame = (source_format == SDL_AUDIO_S16BE ? 2u : 1u) * channels;
	if (!frames || !bytes_per_frame) {
		// An exhausted source used to stop refilling without discarding its tail.
		block.clear_stream = false;
		return block;
	}
	if (channels > kMaxAudioChannels || frames > kMaxAudioBlockBytes / bytes_per_frame)
		return block;
	const uint32 size = frames * bytes_per_frame;
	const uint32 rate_hz = ReadMacInt32(info + scd_sampleRate) >> 16;
	if (rate_hz < kMinAudioRateHz || rate_hz > kMaxAudioRateHz)
		return block;
	const bool copy_samples = known_format && !main_mute.load(std::memory_order_relaxed) && !speaker_mute;
	uint32 buffer = 0;
	if (copy_samples) {
		buffer = ReadMacInt32(info + scd_buffer);
		if (!audio_guest_fields_ok(NS_HLE_SITE_AUDIO_INTERRUPT_SAMPLES,
		                           buffer, size))
			return block;
	}
	block.spec = {source_format, channels, (int)rate_hz};
	block.bytes.resize(size);
	if (copy_samples) {
		audio_buf_region_count(buffer, size);
		if (!audio_copy_guest_samples(block.bytes.data(), buffer, size))
			return SDL3InterruptBlock{};
	} else {
		// An unsupported format or a muted source never dereferences scd_buffer.
		memset(block.bytes.data(), SDL_GetSilenceValueForFormat(source_format), size);
	}
	block.valid = true;
	return block;
}

static int interrupt_thread_func(void *data)
{
	while (!interrupt_thread_quit.load(std::memory_order_acquire)) {

	int target_queue_size = time_to_stream_bytes(INTERRUPT_STREAM_QUEUE_TARGET_MS);

#if MONITOR_INTERRUPT_STREAM
		static int monitor_stream_count = 0;
		if (monitor_stream_count++ % DISPLAY_EVERY == 0)
			bug("audio mac interrupt thread: target_queue_size %5d q %6d\n",
				target_queue_size, SDL_GetAudioStreamQueued(interrupt_stream));
#endif

	if (__atomic_load_n(&AudioStatus.num_sources, __ATOMIC_ACQUIRE) > 0) {
		while (!interrupt_thread_quit.load(std::memory_order_acquire) &&
		       SDL_GetAudioStreamQueued(interrupt_stream) < target_queue_size) {
			// Trigger audio interrupt to get new buffer
			D(bug("stream: triggering irq\n"));
			audio_census_irq_requested.fetch_add(1, std::memory_order_relaxed);
			SetInterruptFlag(INTFLAG_AUDIO);
			TriggerInterrupt();
			D(bug("stream: waiting for ack\n"));
			SDL_WaitSemaphore(audio_irq_done_sem);
			if (interrupt_thread_quit.load(std::memory_order_acquire))
				break;
			audio_census_irq_acked.fetch_add(1, std::memory_order_relaxed);
			D(bug("stream: ack received\n"));
			
			SDL3InterruptBlock block = take_interrupt_audio_block();
			if (!block.valid) {
				if (block.clear_stream)
					SDL_ClearAudioStream(interrupt_stream);
				break;
			}
			SDL_SetAudioStreamFormat(interrupt_stream, &block.spec, NULL);
			SDL_PutAudioStreamData(interrupt_stream, block.bytes.data(), (int)block.bytes.size());
		}

		// Audio source is active: poll queue headroom at INTERRUPT_RETRY_MS.
		SDL_Delay(INTERRUPT_RETRY_MS);
	} else {
		audio_census_no_source_loops.fetch_add(1, std::memory_order_relaxed);
		// No HLE Sound Manager sources are open (the steady state on NewWorld
		// 9.2.2 where native AWACS handles playback). Sleep until a source opens
		// (audio_enter_stream) or teardown signals (stop_threads) instead of
		// waking at 200 Hz forever.
		std::unique_lock<std::mutex> lock(interrupt_wake_mutex);
		interrupt_wake_cv.wait(lock, []() {
			return interrupt_thread_quit.load(std::memory_order_acquire) ||
			       __atomic_load_n(&AudioStatus.num_sources, __ATOMIC_ACQUIRE) > 0;
		});
	}

	} // while
	return 0;
}

static void SDLCALL stream_func(void *, SDL_AudioStream *stream, int stream_len, int total_amount)
{
	++audio_callback_count;
	// #1041: apply the deterministic test-only mute schedule and, every 50
	// callbacks, retain a [AUDIO-NATIVE-CENSUS] sample so a log reader can
	// prove the callback and refill counters kept advancing THROUGH a mute
	// window, not just at exit -- and so the SDL3 control run carries the
	// exact same evidence shape the SDL2 acceptance criteria require.
	{
		static uint32 first_callback_ticks = 0;
		if (first_callback_ticks == 0)
			first_callback_ticks = SDL_GetTicks();
		if (first_callback_ticks == 0)
			first_callback_ticks = 1;	// SDL_GetTicks()==0 is indistinguishable from "unset"
		audio_elapsed_ms_last = SDL_GetTicks() - first_callback_ticks;
	}
	{
		static const bool census_enabled = []() {
			const char *census = getenv("NS_M18_AUDIO_CENSUS");
			return census && *census && *census != '0';
		}();
		if (census_enabled && (audio_callback_count % 50) == 0) {
			audio_census_dump();
			/* #1938: here rather than inside audio_census_dump, which also runs at exit
			 * and would print a second, mislabelled receipt after the when=exit one. */
			audio_underrun_receipt("periodic");
		}
	}
	int target_queue_size;
	int margin;
	/* #1938: what SDL asked for, before stream_len is widened to push extra bytes. */
	const int requested = stream_len;
	if (stream_len <= 0) {
		// This indicates that SDL3 really has all the data it wants right now.
		// This is our backpressure state, where we avoid pushing even more
		// which prevents non-real-time audio situations (like playing media with audio)
		// from getting unnecessarily ahead
		return;
	} else {
		// We want to supply a little more data than was requested to prevent underruns
		// Figure out a fraction of a second of data to use
		margin = time_to_stream_bytes(MAIN_STREAM_EXTRA_DATA_MARGIN_MS);
		target_queue_size = stream_len + margin;
	}

	int bytes_available = SDL_GetAudioStreamAvailable(interrupt_stream);
	const int native_bytes_available = native_stream
		? SDL_GetAudioStreamAvailable(native_stream) : 0;
	/* #1938: a producer is live if the guest has a Sound Manager source open or either
	 * stream holds bytes; only then is a short delivery a miss rather than idle silence. */
	const bool producer_live = AudioStatus.num_sources > 0 || bytes_available > 0 ||
	                           native_bytes_available > 0;
	bytes_available = std::max(bytes_available, native_bytes_available);
	if (bytes_available > stream_len) {
		// push any extra bytes, up to the target number, right away
		stream_len = std::min(bytes_available, target_queue_size);
	} else if (bytes_available == 0) {
#if defined(BINCUE)
		if (HaveAudioToMix_bincue()) {
			// we are driving the rate entirely on behalf of the CD audio
			stream_len = target_queue_size;
		}
#endif
	}

#if MONITOR_MAIN_STREAM
		static int monitor_stream_count = 0;
		if (monitor_stream_count++ % DISPLAY_EVERY == 0)
			bug("audio main sdl3 stream callback: stream_len %5d already sent %5d margin %5d target_q %5d q %6ld\n",
				stream_len, total_amount, margin, target_queue_size, bytes_available);
#endif

	std::vector<uint8> src(stream_len), dst(stream_len);
	int i = SDL_GetAudioStreamData(interrupt_stream, src.data(), stream_len);
	if (i < 0)
		i = 0;
	if (i < stream_len)
		memset(src.data() + i, silence_byte, stream_len - i);
	memset(dst.data(), silence_byte, stream_len);
	//SDL_AudioSpec audio_spec;
	//int r = SDL_GetAudioStreamFormat(stream, NULL, &audio_spec);// little endianが帰ってくる
	SDL_MixAudio(dst.data(), src.data(), audio_spec.format, stream_len, get_audio_volume());
	/* Only touched when native audio is actually flowing. This runs on the
	 * realtime callback thread, so the buffer is not allocated at all in the
	 * common case where no native one-shot is queued. */
	int native_i = 0;
	std::vector<uint8> native_src;
	// AWACS supplies one service tick at a time. At startup a partial
	// device request padded at the end splits a continuous guest waveform.
	// Put the padding before the onset and retain one tick for phase skew
	// between the DMA and device clocks. Apply only on the first refill
	// after idle: even a one-shot shorter than a tick drains on the next.
	int lead = 0;
	if (awacs_output && native_idle && native_bytes_available > 0) {
		const int frame_bytes = audio_spec.channels * SDL_AUDIO_BYTESIZE(audio_spec.format);
		const int tick = ((audio_spec.freq * AWACS_SERVICE_MS + 999) / 1000) * frame_bytes;
		lead = std::max(0, stream_len - std::max(0, native_bytes_available - tick));
	}
	native_idle = native_bytes_available <= 0;
	if (native_bytes_available > 0 && lead < stream_len) {
		native_src.resize(stream_len, silence_byte);
		native_i = SDL_GetAudioStreamData(native_stream, native_src.data() + lead, stream_len - lead);
		if (native_i > 0) {
			{
				std::lock_guard<std::mutex> lock(native_queue_mutex);
				native_drain_seq.fetch_add(1, std::memory_order_relaxed);
			}
			native_queue_cv.notify_all();
			SDL_MixAudio(dst.data(), native_src.data(), audio_spec.format,
			             stream_len, get_audio_volume());
		}
	}
	/* #1938 underrun accounting (see audio_refills).  The two producers are MIXED, so the
	 * bytes of real guest audio in this refill are the larger of the two reads. */
	audio_refills.fetch_add(1, std::memory_order_relaxed);
	if (!producer_live) {
		audio_idle_refills.fetch_add(1, std::memory_order_relaxed);
	} else {
		const int delivered = std::max(i, native_i > 0 ? native_i : 0);
		if (delivered < requested) {
			audio_underruns.fetch_add(1, std::memory_order_relaxed);
			audio_short_bytes.fetch_add((uint64_t)(requested - delivered),
			                            std::memory_order_relaxed);
		}
	}
#if defined(BINCUE)
	MixAudio_bincue(dst.data(), stream_len);
#endif
	if (audio_out_receipt_enabled)	// #2087: after every mix stage, before SDL takes it
		audio_out_account(src.data(), i, native_i > 0 ? native_src.data() : NULL,
		                  native_i > 0 ? lead + native_i : 0, dst.data(), stream_len);
	SDL_PutAudioStreamData(stream, dst.data(), stream_len);
}


/*
 *  MacOS audio interrupt, read next data block
 */

void AudioInterrupt(void)
{
	audio_census_irq_serviced.fetch_add(1, std::memory_order_relaxed);
	D(bug("AudioInterrupt\n"));

	// Get data from apple mixer
	const bool state_available = audio_data && audio_guest_span(
	    NS_HLE_SITE_AUDIO_INTERRUPT_STATE, (uint64)audio_data + adatStreamInfo, 4,
	    VMGB_ACCESS_READWRITE);
	if (state_available && AudioStatus.mixer) {
		M68kRegisters r = {};
		r.a[0] = audio_data + adatStreamInfo;
		r.a[1] = AudioStatus.mixer;
		Execute68k(audio_data + adatGetSourceData, &r);
		D(bug(" GetSourceData() returns %08lx\n", r.d[0]));
	} else if (state_available)
		WriteMacInt32(audio_data + adatStreamInfo, 0);

	SDL3InterruptBlock block = state_available
	    ? prepare_interrupt_audio_block() : SDL3InterruptBlock{};
	{
		std::lock_guard<std::mutex> lock(interrupt_block_mutex);
		pending_interrupt_block = std::move(block);
	}

	// Signal stream function
	SDL_SignalSemaphore(audio_irq_done_sem);
	D(bug("AudioInterrupt done\n"));
}


/*
 *  Set sampling parameters
 *  "index" is an index into the audio_sample_rates[] etc. vectors
 *  It is guaranteed that AudioStatus.num_sources == 0
 */

bool audio_set_sample_rate(int index)
{
	close_audio();
	audio_sample_rate_index = index;
	return open_audio();
}

bool audio_set_sample_size(int index)
{
	close_audio();
	audio_sample_size_index = index;
	return open_audio();
}

bool audio_set_channels(int index)
{
	close_audio();
	audio_channel_count_index = index;
	return open_audio();
}


/*
 *  Get/set volume controls (volume values received/returned have the left channel
 *  volume in the upper 16 bits and the right channel volume in the lower 16 bits;
 *  both volumes are 8.8 fixed point values with 0x0100 meaning "maximum volume"))
 */

bool audio_get_main_mute(void)
{
	return main_mute.load(std::memory_order_relaxed);
}

uint32 audio_get_main_volume(void)
{
	uint32 chan = main_volume;
	return (chan << 16) + chan;
}

bool audio_get_speaker_mute(void)
{
	return speaker_mute;
}

uint32 audio_get_speaker_volume(void)
{
	uint32 chan = speaker_volume;
	return (chan << 16) + chan;
}

void audio_set_main_mute(bool mute)
{
	main_mute.store(mute, std::memory_order_relaxed);
}

void audio_set_host_quiet(bool quiet)
{
	host_quiet.store(quiet, std::memory_order_relaxed);
}

void audio_set_host_rpc_quiet(bool quiet)
{
	host_rpc_quiet.store(quiet, std::memory_order_relaxed);
}

bool audio_get_host_rpc_quiet(void)
{
	return host_rpc_quiet.load(std::memory_order_relaxed);
}

void audio_set_vm_sleep_quiet(bool quiet)
{
	vm_sleep_quiet.store(quiet, std::memory_order_relaxed);
}

void audio_set_main_volume(uint32 vol)
{
	// We only have one-channel volume right now.
	main_volume = ((vol >> 16) + (vol & 0xffff)) / 2;
	if (main_volume > MAC_MAX_VOLUME)
		main_volume = MAC_MAX_VOLUME;
}

void audio_set_speaker_mute(bool mute)
{
	speaker_mute = mute;
}

void audio_set_speaker_volume(uint32 vol)
{
	// We only have one-channel volume right now.
	speaker_volume = ((vol >> 16) + (vol & 0xffff)) / 2;
	if (speaker_volume > MAC_MAX_VOLUME)
		speaker_volume = MAC_MAX_VOLUME;
}

static float get_audio_volume_unmuted() {
	return (float) main_volume * speaker_volume / (MAC_MAX_VOLUME * MAC_MAX_VOLUME);
}

static float get_audio_volume() {
	/* Mute is applied where the HLE pump copies guest PCM, which native AWACS
	 * blocks never pass through. Enforce it at the mix so both producers obey. */
	if (main_mute.load(std::memory_order_relaxed) || speaker_mute ||
	    host_quiet.load(std::memory_order_relaxed) ||
	    host_rpc_quiet.load(std::memory_order_relaxed) ||
	    vm_sleep_quiet.load(std::memory_order_relaxed))
		return 0.0f;
	return get_audio_volume_unmuted();
}

static int play_startup(void *arg) {
	SDL_AudioSpec wav_spec;
	Uint8 *wav_buffer;
	Uint32 wav_length;
	if (!playing_startup && SDL_LoadWAV("startup.wav", &wav_spec, &wav_buffer, &wav_length)) {
		SDL_AudioStream *stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &wav_spec, NULL, NULL);
		if (stream) {
			SDL_ResumeAudioDevice(SDL_GetAudioStreamDevice(stream));
			SDL_PutAudioStreamData(stream, wav_buffer, wav_length);
			playing_startup = true;
			while (!exit_startup && SDL_GetAudioStreamAvailable(stream)) SDL_Delay(10);
			if (!exit_startup) SDL_Delay(500);
			SDL_DestroyAudioStream(stream);
		}
		else printf("play_startup: Audio driver failed to initialize\n");
		SDL_free(wav_buffer);
		playing_startup = false;
	}
	return 0;
}

void PlayStartupSound() {
	if (startup_thread != NULL)
		return;
	startup_thread = SDL_CreateThread(play_startup, "play_startup", NULL);
	if (startup_thread == NULL)
		fprintf(stderr, "WARNING: Cannot create startup sound thread: %s\n", SDL_GetError());
}

#endif	// SDL_VERSION_ATLEAST
