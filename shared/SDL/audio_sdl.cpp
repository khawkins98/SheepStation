/*
 *  audio_sdl.cpp - Audio support, SDL implementation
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

#include <atomic>
#include "sysdeps.h"

#include "my_sdl.h"
#if !SDL_VERSION_ATLEAST(3, 0, 0)

#include "cpu_emulation.h"
#include "main.h"
#include "prefs.h"
#include "user_strings.h"
#include "audio.h"
#include "audio_defs.h"

#define DEBUG 0
#include "debug.h"

#if defined(BINCUE)
#include "bincue.h"
#endif

#include <cstring>
#include <cstdlib>
#include <algorithm>
#include <climits>
#include <mutex>
#include <vector>

#define MAC_MAX_VOLUME 0x0100

// The currently selected audio parameters (indices in audio_sample_rates[] etc. vectors)
static int audio_sample_rate_index = 0;
static int audio_sample_size_index = 0;
static int audio_channel_count_index = 0;

// Global variables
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

// --- Lock-free ring buffer ---
// Written by the emulation thread (AudioInterrupt), read by the SDL callback.
// Single-producer, single-consumer — no locks needed.
static uint8 *ring_buffer = NULL;
static uint32 ring_write_pos = 0;	// Written by emulator, read by callback
static uint32 ring_read_pos = 0;	// Written by callback, read by emulator
static uint32 ring_size = 0;				// Total size in bytes (power of 2)
static uint32 ring_mask = 0;				// ring_size - 1
static int audio_block_size = 0;			// Size of one audio block in bytes
static std::mutex awacs_ring_mutex;		// Serializes AWACS producer & teardown around ring_buffer

// How many bytes are available to read from the ring
static inline uint32 ring_readable() {
	const uint32 wp = __atomic_load_n(&ring_write_pos, __ATOMIC_ACQUIRE);
	const uint32 rp = __atomic_load_n(&ring_read_pos, __ATOMIC_ACQUIRE);
	return (wp - rp) & ring_mask;
}

// How many bytes of free space in the ring
static inline uint32 ring_writable() {
	return ring_size - 1 - ring_readable();
}

// Write data into the ring buffer
static inline void ring_write(const uint8 *data, uint32 len) {
	uint32 wp = __atomic_load_n(&ring_write_pos, __ATOMIC_RELAXED);
	for (uint32 i = 0; i < len; i++) {
		ring_buffer[wp] = data[i];
		wp = (wp + 1) & ring_mask;
	}
	// Memory barrier: ensure data is written before advancing write_pos
	__atomic_store_n(&ring_write_pos, wp, __ATOMIC_RELEASE);
}

// Read data from the ring buffer
static inline void ring_read(uint8 *data, uint32 len) {
	uint32 rp = __atomic_load_n(&ring_read_pos, __ATOMIC_RELAXED);
	for (uint32 i = 0; i < len; i++) {
		data[i] = ring_buffer[rp];
		rp = (rp + 1) & ring_mask;
	}
	// Memory barrier: ensure data is read before advancing read_pos
	__atomic_store_n(&ring_read_pos, rp, __ATOMIC_RELEASE);
}

// Prototypes
static void stream_func(void *arg, uint8 *stream, int stream_len);
static int get_audio_volume();
static int get_audio_volume_unmuted();

// #1041: SDL2 native-buffer census, parity with audio_sdl3.cpp's existing
// [AUDIO-NATIVE-CENSUS]. SDL2 had no equivalent counter at all, so a muted
// run's "callback stopped producing sound" and "the pipeline is stuck" were
// indistinguishable from the log alone. Gated by the same NS_M18_AUDIO_CENSUS
// env var SDL3 already uses, so one flag gets equivalent evidence from either
// backend. Counters are CPU-thread-only writers (audio_enqueue_native_buffer
// runs off the emulated CPU thread's AudioInterrupt path or the direct native
// dispatch call), so plain uint64 is fine; the periodic dump below only reads.
static uint64 audio_native_calls = 0;
static uint64 audio_native_accepted = 0;
static uint64 audio_native_reject_boundary = 0;	// no ring / no sound_data
static uint64 audio_native_reject_format = 0;		// unrecognized FOURCC
static uint64 audio_native_reject_descriptor = 0;	// bad channels/frames/rate
static uint64 audio_native_reject_convert = 0;		// SDL_BuildAudioCVT/ConvertAudio failed
static uint64 audio_native_reject_full = 0;		// ring had no room (does not block the guest; see caller)
static uint64 audio_callback_count = 0;			// SDL callback invocations (refill-tick evidence)
static bool audio_census_registered = false;
// t_ms lets the offline PCM-phase harness map a printed sample to a byte
// offset in the disk-audio capture without guessing a wall-clock alignment:
// it is measured on the SAME clock (SDL_GetTicks, relative to the first
// callback) that drives the device's own byte production rate.
static uint32 audio_elapsed_ms_last = 0;

static bool audio_census_enabled(void)
{
	static const bool enabled = [] {
		const char *value = getenv("NS_M18_AUDIO_CENSUS");
		return value && *value && *value != '0';
	}();
	return enabled;
}

static void audio_native_census_dump(void)
{
	fprintf(stderr,
	        "[AUDIO-NATIVE-CENSUS] driver=sdl2 t_ms=%u calls=%llu accepted=%llu reject={boundary:%llu,"
	        "format:%llu,descriptor:%llu,convert:%llu,full:%llu} callbacks=%llu "
	        "ring_readable=%u muted=%d\n",
	        audio_elapsed_ms_last,
	        (unsigned long long)audio_native_calls, (unsigned long long)audio_native_accepted,
	        (unsigned long long)audio_native_reject_boundary,
	        (unsigned long long)audio_native_reject_format,
	        (unsigned long long)audio_native_reject_descriptor,
	        (unsigned long long)audio_native_reject_convert,
	        (unsigned long long)audio_native_reject_full,
	        (unsigned long long)audio_callback_count,
	        ring_buffer ? ring_readable() : 0u,
	        get_audio_volume() == 0 ? 1 : 0);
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
		audio_sample_rate_index = audio_sample_rates.size() - 1;
		audio_sample_size_index = audio_sample_sizes.size() - 1;
		audio_channel_count_index = audio_channel_counts.size() - 1;
	}

	SDL_AudioSpec audio_spec;
	memset(&audio_spec, 0, sizeof(audio_spec));
	audio_spec.freq = audio_sample_rates[audio_sample_rate_index] >> 16;
	audio_spec.format = (audio_sample_sizes[audio_sample_size_index] == 8) ? AUDIO_U8 : AUDIO_S16MSB;
	audio_spec.channels = audio_channel_counts[audio_channel_count_index];
	audio_spec.samples = 2048 >> PrefsFindInt32("sound_buffer");
	audio_spec.callback = stream_func;
	audio_spec.userdata = NULL;

	// Open the audio device, forcing the desired format
	if (SDL_OpenAudio(&audio_spec, NULL) < 0) {
		fprintf(stderr, "WARNING: Cannot open audio: %s\n", SDL_GetError());
		return false;
	}
	
#if SDL_VERSION_ATLEAST(2,0,0)
	// HACK: workaround a bug in SDL pre-2.0.6 (reported via https://bugzilla.libsdl.org/show_bug.cgi?id=3710 )
	// whereby SDL does not update audio_spec.size
	if (audio_spec.size == 0) {
		audio_spec.size = (SDL_AUDIO_BITSIZE(audio_spec.format) / 8) * audio_spec.channels * audio_spec.samples;
	}
#endif

#if defined(BINCUE)
	OpenAudio_bincue(audio_spec.freq, audio_spec.format, audio_spec.channels,
	/* Latched for the life of the bincue mixer; see the SDL3 note. */
	audio_spec.silence, get_audio_volume_unmuted());
#endif

#if SDL_VERSION_ATLEAST(2,0,0)
	const char * driver_name = SDL_GetCurrentAudioDriver();
#else
	char driver_name[32];
	SDL_AudioDriverName(driver_name, sizeof(driver_name) - 1);
#endif
	printf("Using SDL/%s audio output\n", driver_name ? driver_name : "");
	silence_byte = audio_spec.silence;
	SDL_PauseAudio(0);

	// Sound buffer size
	audio_frames_per_block = audio_spec.samples;
	audio_block_size = audio_spec.size;

	// Native NewWorld PlaySourceBuffer calls can contain more than four callback
	// blocks. 256 KiB holds about 1.48 seconds of 44.1 kHz, 16-bit stereo output
	// and gives the measured one-shot payload more than 6x headroom, while keeping
	// failure bounded for larger buffers. Capacity changes headroom, not callback
	// latency: the consumer still reads only one requested amount per invocation.
	uint32 desired = std::max((uint32)audio_block_size * 4, 256u * 1024u);
	uint32 new_ring_size = 1;
	while (new_ring_size < desired) new_ring_size <<= 1;
	uint8 *new_ring = (uint8 *)calloc(new_ring_size, 1);
	if (new_ring == NULL) {
		fprintf(stderr, "WARNING: Cannot allocate %u-byte audio ring buffer\n", new_ring_size);
#if defined(BINCUE)
		CloseAudio_bincue();
#endif
		SDL_CloseAudio();
		return false;
	}
	{
		std::lock_guard<std::mutex> lock(awacs_ring_mutex);
		ring_size = new_ring_size;
		ring_mask = new_ring_size - 1;
		ring_buffer = new_ring;
		ring_write_pos = 0;
		ring_read_pos = 0;
	}

	printf("Audio: %d Hz, %d-bit, %d ch, %d frames/block, ring %u bytes\n",
		   audio_spec.freq, audio_sample_sizes[audio_sample_size_index],
		   audio_spec.channels, audio_frames_per_block, ring_size);
	// #1041: a non-tty stdout is fully buffered, so a harness reading the log
	// mid-boot (rather than after process exit, when libc flushes everything)
	// would otherwise wait indefinitely for this line -- it measured 0 KB for
	// many seconds past [READY] in a live run. This line is diagnostic only;
	// flushing it costs nothing on the audio hot path (open, not per-callback).
	fflush(stdout);

	return true;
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

void AudioInit(void)
{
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
	// Close audio device
#if defined(BINCUE)
	CloseAudio_bincue();
#endif
	SDL_CloseAudio();
	uint8 *old_ring = NULL;
	{
		std::lock_guard<std::mutex> lock(awacs_ring_mutex);
		old_ring = ring_buffer;
		ring_buffer = NULL;
		ring_size = 0;
		ring_mask = 0;
		ring_write_pos = 0;
		ring_read_pos = 0;
		audio_block_size = 0;
		audio_open = false;
	}
	free(old_ring);
}

void AudioExit(void)
{
	// Close audio device
	close_audio();
#ifdef BINCUE
	ExitBinCue();
#endif
}

bool audio_in_set_runtime_capture(bool, const char *, bool, const char *)
{
	return false;
}

void audio_in_get_runtime_capture(bool *mic_enabled, bool *mic_active,
                                  char *mic_device, size_t mic_device_cap,
                                  bool *camera_enabled,
                                  char *camera_device, size_t camera_device_cap)
{
	if (mic_enabled) *mic_enabled = false;
	if (mic_active) *mic_active = false;
	if (mic_device && mic_device_cap > 0) mic_device[0] = '\0';
	if (camera_enabled) *camera_enabled = false;
	if (camera_device && camera_device_cap > 0) camera_device[0] = '\0';
}


/*
 *  First source added, start audio stream
 */

void audio_enter_stream()
{
}


/*
 *  Last source removed, stop audio stream
 */

void audio_exit_stream()
{
}

void audio_start_native_stream(void)
{
}

void audio_stop_native_stream(void)
{
	if (!ring_buffer)
		return;
	SDL_LockAudio();
	ring_read_pos = 0;
	ring_write_pos = 0;
	SDL_UnlockAudio();
}

void audio_enqueue_awacs_pcm(const int16 *samples, size_t frame_count, int sample_rate_hz)
{
	if (!samples || frame_count == 0 || sample_rate_hz <= 0)
		return;
	if (frame_count > (size_t)INT_MAX / (2u * sizeof(int16)))
		return;
	SDL_AudioFormat output_format;
	uint8 dst_channels;
	int dst_rate;
	{
		std::lock_guard<std::mutex> lock(awacs_ring_mutex);
		if (!ring_buffer || audio_block_size <= 0)
			return;
		output_format = AudioStatus.sample_size == 8 ? AUDIO_U8 : AUDIO_S16MSB;
		dst_channels = (uint8)AudioStatus.channels;
		dst_rate = (int)(AudioStatus.sample_rate >> 16);
	}
	if (!dst_channels || dst_rate <= 0)
		return;

	const int src_bytes = (int)(frame_count * 2u * sizeof(int16));
	SDL_AudioCVT cvt;
	if (SDL_BuildAudioCVT(&cvt, AUDIO_S16SYS, 2, sample_rate_hz,
	                      output_format, dst_channels, dst_rate) < 0) {
		return;
	}
	if (cvt.len_mult <= 0 || src_bytes > INT_MAX / cvt.len_mult)
		return;

	std::vector<uint8> data((size_t)src_bytes * (size_t)cvt.len_mult);
	memcpy(data.data(), samples, (size_t)src_bytes);
	int output_size = src_bytes;
	if (cvt.needed) {
		cvt.buf = data.data();
		cvt.len = src_bytes;
		if (SDL_ConvertAudio(&cvt) < 0)
			return;
		output_size = cvt.len_cvt;
	}
	if (output_size <= 0)
		return;

	std::lock_guard<std::mutex> lock(awacs_ring_mutex);
	if (!ring_buffer || (uint32)output_size > ring_writable())
		return;
	ring_write(data.data(), (uint32)output_size);
	++audio_native_accepted;
}

int audio_awacs_queued_ms(void)
{
	std::lock_guard<std::mutex> lock(awacs_ring_mutex);
	if (!ring_buffer || audio_block_size <= 0)
		return -1;
	const int bytes_per_sample = AudioStatus.sample_size == 8 ? 1 : 2;
	const int bytes_per_frame = (int)AudioStatus.channels * bytes_per_sample;
	const int rate = (int)(AudioStatus.sample_rate >> 16);
	if (rate <= 0 || bytes_per_frame <= 0)
		return -1;
	const uint32 queued = ring_readable();
	return (int)(((int64_t)queued * 1000) / ((int64_t)rate * bytes_per_frame));
}

void audio_clear_awacs_stream(void)
{
	std::lock_guard<std::mutex> lock(awacs_ring_mutex);
	if (!ring_buffer)
		return;
	SDL_LockAudio();
	ring_read_pos = 0;
	ring_write_pos = 0;
	SDL_UnlockAudio();
}

// SDL2 has no SDL3-style converting stream between the guest producer and our
// callback ring. Convert the complete SoundComponentData first, then publish it
// atomically through ring_write; partial publication would turn capacity pressure
// into truncated-but-apparently-successful guest playback.
bool audio_enqueue_native_buffer(uint32 sound_data)
{
	if (audio_census_enabled() && !audio_census_registered) {
		audio_census_registered = true;
		atexit(audio_native_census_dump);
	}
	++audio_native_calls;
	if (!ring_buffer || !sound_data) {
		++audio_native_reject_boundary;
		return false;
	}

	const uint32 format = ReadMacInt32(sound_data + scd_format);
	SDL_AudioFormat source_format;
	int sample_size;
	if (format == FOURCC('t','w','o','s')) {
		source_format = AUDIO_S16MSB;
		sample_size = 2;
	} else if (format == FOURCC('r','a','w',' ')) {
		source_format = AUDIO_U8;
		sample_size = 1;
	} else {
		++audio_native_reject_format;
		return false;
	}

	const uint16 channels = ReadMacInt16(sound_data + scd_numChannels);
	const uint32 frames = ReadMacInt32(sound_data + scd_sampleCount);
	const uint32 buffer = ReadMacInt32(sound_data + scd_buffer);
	const uint32 rate = ReadMacInt32(sound_data + scd_sampleRate) >> 16;
	/* SDL2's channel arguments are Uint8. Reject malformed guest descriptors
	 * instead of truncating (for example, 256 channels to zero) during CVT setup. */
	if (!channels || channels > UCHAR_MAX || !frames || !buffer || !rate ||
	    frames > (uint32)(INT_MAX / (sample_size * channels))) {
		++audio_native_reject_descriptor;
		return false;
	}

	const int source_size = frames * sample_size * channels;
	const SDL_AudioFormat output_format = AudioStatus.sample_size == 8 ? AUDIO_U8 : AUDIO_S16MSB;
	SDL_AudioCVT cvt;
	if (SDL_BuildAudioCVT(&cvt, source_format, channels, rate,
	                      output_format, AudioStatus.channels, AudioStatus.sample_rate >> 16) < 0) {
		++audio_native_reject_convert;
		return false;
	}
	if (cvt.len_mult <= 0 || source_size > INT_MAX / cvt.len_mult) {
		++audio_native_reject_convert;
		return false;
	}

	std::vector<uint8> data(source_size * cvt.len_mult);
	Mac2Host_memcpy(data.data(), buffer, source_size);
	int output_size = source_size;
	if (cvt.needed) {
		cvt.buf = data.data();
		cvt.len = source_size;
		if (SDL_ConvertAudio(&cvt) < 0) {
			++audio_native_reject_convert;
			return false;
		}
		output_size = cvt.len_cvt;
	}
	// Do not block the emulator waiting for real-time consumption. PlaySourceBuffer
	// gets noHardwareErr when one converted buffer cannot fit, instead of silently
	// overwriting unread samples or deadlocking the CPU thread behind the callback.
	if (output_size <= 0 || (uint32)output_size > ring_writable()) {
		++audio_native_reject_full;
		return false;
	}
	ring_write(data.data(), output_size);
	++audio_native_accepted;
	return true;
}


/*
 *  Streaming function — SDL audio callback (real-time thread)
 *  Reads pre-filled data from the lock-free ring buffer.
 *  Never blocks. Signals the emulator to produce more data asynchronously.
 */

static void stream_func(void *arg, uint8 *stream, int stream_len)
{
	++audio_callback_count;
	// #1041: apply the deterministic test-only mute schedule and, every 50
	// callbacks (roughly once a second at typical block sizes), retain a
	// [AUDIO-NATIVE-CENSUS] sample so a log reader can prove the callback and
	// refill counters kept advancing THROUGH a mute window, not just at exit.
	{
		static uint32 first_callback_ticks = 0;
		if (first_callback_ticks == 0)
			first_callback_ticks = SDL_GetTicks();
		if (first_callback_ticks == 0)
			first_callback_ticks = 1;	// SDL_GetTicks()==0 is indistinguishable from "unset"
		audio_elapsed_ms_last = SDL_GetTicks() - first_callback_ticks;
	}
	if (audio_census_enabled() && (audio_callback_count % 50) == 0)
		audio_native_census_dump();

	uint32 available = ring_readable();
	// A native one-shot buffer is queued directly and deliberately does not make
	// the legacy HLE mixer claim an active source. Drain queued bytes in either
	// ownership mode; otherwise SDL2 would accept the buffer and output silence.
	// Muting scales the mix to zero below, but must not stop this consumption
	// clock: real hardware still completes a silent buffer and releases its
	// guest owner. Returning here instead would let the ring fill, make
	// audio_enqueue_native_buffer start refusing, and stall the guest's own
	// refill pull chain for as long as the Mac stays muted.
	if (!AudioStatus.num_sources && available == 0) {
		memset(stream, silence_byte, stream_len);
#if defined(BINCUE)
		MixAudio_bincue(stream, stream_len);
#endif
		return;
	}

	uint32 to_read = std::min(available, (uint32)stream_len);

	if (to_read > 0) {
		// Read from ring buffer and apply volume via SDL_MixAudio
		int vol = get_audio_volume();
		memset(stream, silence_byte, stream_len);
		if (vol == SDL_MIX_MAXVOLUME && to_read == (uint32)stream_len) {
			// Fast path: full volume, full buffer — direct copy
			ring_read(stream, to_read);
		} else {
			// Need volume scaling — read into a fixed stack chunk and mix incrementally
			uint8 temp_stack[4096];
			uint32 remaining = to_read;
			uint32 offset = 0;
			while (remaining > 0) {
				uint32 chunk = std::min(remaining, (uint32)sizeof(temp_stack));
				ring_read(temp_stack, chunk);
				SDL_MixAudio(stream + offset, temp_stack, chunk, vol);
				offset += chunk;
				remaining -= chunk;
			}
		}
	} else {
		// Ring empty — underrun, play silence
		memset(stream, silence_byte, stream_len);
	}

	// Request more audio data from the emulator (non-blocking)
	if (AudioStatus.num_sources) {
		SetInterruptFlag(INTFLAG_AUDIO);
		TriggerInterrupt();
	}

#if defined(BINCUE)
	MixAudio_bincue(stream, stream_len);
#endif
}


/*
 *  MacOS audio interrupt, read next data block
 *  Called on the emulation thread — fills the ring buffer with new audio data
 */

void AudioInterrupt(void)
{
	D(bug("AudioInterrupt\n"));

	if (!ring_buffer || !AudioStatus.num_sources)
		return;

	// Get data from apple mixer
	if (AudioStatus.mixer) {
		M68kRegisters r = {};
		r.a[0] = audio_data + adatStreamInfo;
		r.a[1] = AudioStatus.mixer;
		Execute68k(audio_data + adatGetSourceData, &r);
		D(bug(" GetSourceData() returns %08lx\n", r.d[0]));
	} else {
		WriteMacInt32(audio_data + adatStreamInfo, 0);
	}

	// Read the stream info and copy data into the ring buffer
	uint32 apple_stream_info = ReadMacInt32(audio_data + adatStreamInfo);
	if (!apple_stream_info)
		return;

	int work_size = ReadMacInt32(apple_stream_info + scd_sampleCount) * (AudioStatus.sample_size >> 3) * AudioStatus.channels;
	if (work_size <= 0)
		return;

	// Cap to available ring space
	uint32 space = ring_writable();
	if ((uint32)work_size > space)
		work_size = space;
	if (work_size <= 0)
		return;

	uint8 *src = Mac2HostAddr(ReadMacInt32(apple_stream_info + scd_buffer));

	// Handle mono-to-stereo doubling for 8-bit sources
	bool dbl = AudioStatus.channels == 2 &&
		ReadMacInt16(apple_stream_info + scd_numChannels) == 1 &&
		ReadMacInt16(apple_stream_info + scd_sampleSize) == 8;

	if (dbl) {
		// Expand mono to stereo inline and write
		uint8 temp[8192];
		int src_size = work_size / 2;
		for (int chunk_start = 0; chunk_start < src_size; ) {
			int chunk = std::min(src_size - chunk_start, (int)sizeof(temp) / 2);
			for (int i = 0; i < chunk; i++) {
				temp[i * 2] = temp[i * 2 + 1] = src[chunk_start + i];
			}
			ring_write(temp, chunk * 2);
			chunk_start += chunk;
		}
	} else {
		ring_write(src, work_size);
	}

	D(bug("AudioInterrupt: wrote %d bytes to ring (readable=%u)\n", work_size, ring_readable()));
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
	return main_mute;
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
	main_mute = mute;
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

static int get_audio_volume_unmuted() {
	return main_volume * speaker_volume * SDL_MIX_MAXVOLUME / (MAC_MAX_VOLUME * MAC_MAX_VOLUME);
}

static int get_audio_volume() {
	if (main_mute || speaker_mute ||
	    host_quiet.load(std::memory_order_relaxed) ||
	    host_rpc_quiet.load(std::memory_order_relaxed) ||
	    vm_sleep_quiet.load(std::memory_order_relaxed))
		return 0;
	return get_audio_volume_unmuted();
}

#if SDL_VERSION_ATLEAST(2,0,0)
static int play_startup(void *arg) {
	SDL_AudioSpec wav_spec;
	Uint8 *wav_buffer;
	Uint32 wav_length;
	if (SDL_LoadWAV("startup.wav", &wav_spec, &wav_buffer, &wav_length)) {
		SDL_AudioSpec obtained;
		SDL_AudioDeviceID deviceId = SDL_OpenAudioDevice(NULL, 0, &wav_spec, &obtained, 0);
		if (deviceId) {
			SDL_QueueAudio(deviceId, wav_buffer, wav_length);
			SDL_PauseAudioDevice(deviceId, 0);
			while (SDL_GetQueuedAudioSize(deviceId)) SDL_Delay(10);
			SDL_Delay(500);
			SDL_CloseAudioDevice(deviceId);
		}
		else printf("play_startup: Audio driver failed to initialize\n");
		SDL_FreeWAV(wav_buffer);
	}
	return 0;
}

void PlayStartupSound() {
	SDL_CreateThread(play_startup, "", NULL);
}
#else
void PlayStartupSound() {
    // Not implemented
}
#endif
#endif	// SDL_VERSION_ATLEAST
