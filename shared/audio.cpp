/*
 *  audio.cpp - Audio support
 *
 *  Basilisk II (C) 1997-2008 Christian Bauer
 *  Portions written by Marc Hellwig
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

/*
 *  SEE ALSO
 *    Inside Macintosh: Sound, chapter 5 "Sound Components"
 */

#include "sysdeps.h"
#include "cpu_emulation.h"
#include "macos_util.h"
#include "emul_op.h"
#include "main.h"
#include "prefs.h"
#include "audio.h"
#include "audio_defs.h"
#include "user_strings.h"
#include "cdrom.h"
#include "rom_patches.h"	// ROMType: #2328 NewWorld InitOutputDevice decline
#include "hle_guest_guard.h"	// #1967: resolve-or-refuse for guest output pointers

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>

#define DEBUG 0
#include "debug.h"

/*
 *  #1967 -- the sound output component writes its answers through pointers the
 *  guest stored in the component param block (GetSource's *source, GetInfo's
 *  infoPtr) and through the master pointer of a handle it just allocated.  All
 *  three are dereferenced with flat accessors, and under guest VM-on each can
 *  be a legal logical address above RAMSize that the flat consult cannot
 *  translate (#1759 Class A, the #1691 shape).  Reach: AudioDispatch (fe59) is
 *  a post-publish depth-1 arrival in 59 of 249 retained VM-on HIST logs (max 3
 *  per run); which selectors those were is not recorded, so the per-site
 *  witnesses below are the first measurement of it.
 *  REFUSAL = paramErr, which the Sound Manager already handles as an ordinary
 *  component error, before any byte is written.  Not a finding that the
 *  pointer is bogus (vm_guest_buffer.h).
 *  NOT COVERED: the param block itself (params arrives in A3, #1759 Class B),
 *  and the sound-input driver's csParam buffer in SoundInStatus (fe5d: zero
 *  depth-1 arrivals in the same 249 logs; listed on #1967).
 */

/* The bytes AudioGetInfo() itself writes at infoPtr for one selector: the LAST
 * byte touched, not the size of the Sound Manager structure, so an unused tail
 * on an unresolvable page is not refused.  0 = the host writes nothing there
 * (the selector is delegated to the Apple Mixer, which is guest code). */
static uint32 audio_info_extent(uint32 selector)
{
	switch (selector) {
		case siSampleSize:
		case siNumberChannels:
		case siSpeakerMute:
		case siHardwareMute:
		case siHardwareVolumeSteps:
		case siHardwareBusy:
			return 2;
		case siSampleRate:
		case siSpeakerVolume:
		case siHardwareVolume:
			return 4;
		case siSampleSizeAvailable:
		case siChannelAvailable:
		case siSampleRateAvailable:
			return sil_infoHandle + 4;
		case siHardwareFormat:
			return scd_reserved + 4;
		case siCompressionFactor:
			return SIZEOF_ci;
		default:
			return 0;
	}
}

/* The block of a handle AudioGetInfo() just allocated, admitted for `bytes`;
 * false after disposing of the handle.  The handle came from the guest's
 * NewHandle (Class B), but its master pointer is read OUT of guest memory and
 * then written through -- the Class-A step.  Disposing on refusal keeps a
 * refused call from leaking a handle the guest was never told about. */
static bool audio_info_list_block(uint32 h, uint32 bytes, uint32 *block)
{
	if (hle_guest_fields_ok(NS_HLE_SITE(AUDIO_INFO_LIST), h, 4)) {
		*block = ReadMacInt32(h);
		if (hle_guest_fields_ok(NS_HLE_SITE(AUDIO_INFO_LIST), *block, bytes))
			return true;
	}
	M68kRegisters r = {};
	r.a[0] = h;
	Execute68kTrap(0xa023, &r);	// DisposeHandle()
	return false;
}


// Supported sample rates, sizes and channels
vector<uint32> audio_sample_rates;
vector<uint16> audio_sample_sizes;
vector<uint8> audio_channel_counts;

// Global variables
struct audio_status AudioStatus;	// Current audio status (sample rate etc.)
bool audio_open = false;			// Flag: audio is initialized and ready
int audio_frames_per_block;			// Number of audio frames per block
uint32 audio_component_flags;		// Component feature flags
uint32 audio_data = 0;				// Mac address of global data area
static int open_count = 0;			// Open/close nesting count

bool AudioAvailable = false;		// Flag: audio output available (from the software point of view)

int SoundInSource = 2;
int SoundInPlaythrough = 7;
int SoundInGain = 65536; // FIXED 4-byte from 0.5 to 1.5; this is middle value (1) as int

/*
 *  Reset audio emulation
 */

void AudioReset(void)
{
	audio_data = 0;
	SoundInReset();
}


/*
 *  Get audio info
 */

static int32 AudioGetInfo(uint32 infoPtr, uint32 selector, uint32 sourceID)
{
	D(bug(" AudioGetInfo %c%c%c%c, infoPtr %08lx, source ID %08lx\n", selector >> 24, (selector >> 16) & 0xff, (selector >> 8) & 0xff, selector & 0xff, infoPtr, sourceID));
	M68kRegisters r = {};

	/* #1967: checked before NewHandle so a refusal allocates nothing. */
	if (!hle_guest_fields_ok(NS_HLE_SITE(AUDIO_INFO_OUT), infoPtr, audio_info_extent(selector)))
		return paramErr;

	switch (selector) {
		case siSampleSize:
			WriteMacInt16(infoPtr, AudioStatus.sample_size);
			break;

		case siSampleSizeAvailable: {
			r.d[0] = audio_sample_sizes.size() * 2;
			Execute68kTrap(0xa122, &r);	// NewHandle()
			uint32 h = r.a[0];
			if (h == 0)
				return memFullErr;
			uint32 sp;
			if (!audio_info_list_block(h, audio_sample_sizes.size() * 2, &sp))
				return paramErr;
			WriteMacInt16(infoPtr + sil_count, audio_sample_sizes.size());
			WriteMacInt32(infoPtr + sil_infoHandle, h);
			for (unsigned i=0; i<audio_sample_sizes.size(); i++)
				WriteMacInt16(sp + i*2, audio_sample_sizes[i]);
			break;
		}

		case siNumberChannels:
			WriteMacInt16(infoPtr, AudioStatus.channels);
			break;

		case siChannelAvailable: {
			r.d[0] = audio_channel_counts.size() * 2;
			Execute68kTrap(0xa122, &r);	// NewHandle()
			uint32 h = r.a[0];
			if (h == 0)
				return memFullErr;
			uint32 sp;
			if (!audio_info_list_block(h, audio_channel_counts.size() * 2, &sp))
				return paramErr;
			WriteMacInt16(infoPtr + sil_count, audio_channel_counts.size());
			WriteMacInt32(infoPtr + sil_infoHandle, h);
			for (unsigned i=0; i<audio_channel_counts.size(); i++)
				WriteMacInt16(sp + i*2, audio_channel_counts[i]);
			break;
		}

		case siSampleRate:
			WriteMacInt32(infoPtr, AudioStatus.sample_rate);
			break;

		case siSampleRateAvailable: {
			r.d[0] = audio_sample_rates.size() * 4;
			Execute68kTrap(0xa122, &r);	// NewHandle()
			uint32 h = r.a[0];
			if (h == 0)
				return memFullErr;
			uint32 lp;
			if (!audio_info_list_block(h, audio_sample_rates.size() * 4, &lp))
				return paramErr;
			WriteMacInt16(infoPtr + sil_count, audio_sample_rates.size());
			WriteMacInt32(infoPtr + sil_infoHandle, h);
			for (unsigned i=0; i<audio_sample_rates.size(); i++)
				WriteMacInt32(lp + i*4, audio_sample_rates[i]);
			break;
		}

		case siSpeakerMute:
			WriteMacInt16(infoPtr, audio_get_speaker_mute());
			break;

		case siSpeakerVolume:
			WriteMacInt32(infoPtr, audio_get_speaker_volume());
			break;

		case siHardwareMute:
			WriteMacInt16(infoPtr, audio_get_main_mute());
			break;

		case siHardwareVolume:
			WriteMacInt32(infoPtr, audio_get_main_volume());
			break;

		case siHardwareVolumeSteps:
			WriteMacInt16(infoPtr, 7);
			break;

		case siHardwareBusy:
			WriteMacInt16(infoPtr, AudioStatus.num_sources != 0);
			break;

		case siHardwareFormat:
			WriteMacInt32(infoPtr + scd_flags, 0);
			WriteMacInt32(infoPtr + scd_format, AudioStatus.sample_size == 16 ? FOURCC('t','w','o','s') : FOURCC('r','a','w',' '));
			WriteMacInt16(infoPtr + scd_numChannels, AudioStatus.channels);
			WriteMacInt16(infoPtr + scd_sampleSize, AudioStatus.sample_size);
			WriteMacInt32(infoPtr + scd_sampleRate, AudioStatus.sample_rate);
			WriteMacInt32(infoPtr + scd_sampleCount, audio_frames_per_block);
			WriteMacInt32(infoPtr + scd_buffer, 0);
			WriteMacInt32(infoPtr + scd_reserved, 0);
			break;

		case siCompressionFactor: {
			// Answer siCompressionFactor ('cmfa') directly instead of delegating to
			// the Apple Mixer, which returns badComponentSelector (0x80008002) when
			// AudioStatus.mixer == 0. Precedent: Sierra Burkhart (sierra760),
			// PocketShaver 89e8932167; reimplemented from Inside Macintosh: Sound.
			const uint16 bytes_per_sample = (AudioStatus.sample_size == 8) ? 1 : 2;
			const uint16 channels = AudioStatus.channels ? (uint16)AudioStatus.channels : 2;
			WriteMacInt32(infoPtr + ci_recordSize, SIZEOF_ci);
			WriteMacInt32(infoPtr + ci_format, AudioStatus.sample_size == 16 ? FOURCC('t','w','o','s') : FOURCC('r','a','w',' '));
			WriteMacInt16(infoPtr + ci_compressionID, 0);	// notCompressed
			WriteMacInt16(infoPtr + ci_samplesPerPacket, 1);
			WriteMacInt16(infoPtr + ci_bytesPerPacket, bytes_per_sample);
			WriteMacInt16(infoPtr + ci_bytesPerFrame, bytes_per_sample * channels);
			WriteMacInt16(infoPtr + ci_bytesPerSample, bytes_per_sample);
			WriteMacInt16(infoPtr + ci_futureUse1, 0);
			break;
		}

		default:	// Delegate to Apple Mixer
			if (AudioStatus.mixer == 0)
				return badComponentSelector;
			M68kRegisters r = {};
			r.a[0] = infoPtr;
			r.d[0] = selector;
			r.a[1] = sourceID;
			r.a[2] = AudioStatus.mixer;
			Execute68k(audio_data + adatGetInfo, &r);
			D(bug("  delegated to Apple Mixer, returns %08lx\n", r.d[0]));
			return r.d[0];
	}
	return noErr;
}


/*
 *  Set audio info
 */

static int32 AudioSetInfo(uint32 infoPtr, uint32 selector, uint32 sourceID)
{
	D(bug(" AudioSetInfo %c%c%c%c, infoPtr %08lx, source ID %08lx\n", selector >> 24, (selector >> 16) & 0xff, (selector >> 8) & 0xff, selector & 0xff, infoPtr, sourceID));
	M68kRegisters r = {};

	switch (selector) {
		case siSampleSize:
			D(bug("  set sample size %08lx\n", infoPtr));
			if (AudioStatus.num_sources)
				return siDeviceBusyErr;
			if (infoPtr == AudioStatus.sample_size)
				return noErr;
			for (unsigned i=0; i<audio_sample_sizes.size(); i++)
				if (audio_sample_sizes[i] == infoPtr) {
					if (audio_set_sample_size(i))
						return noErr;
					else
						return siInvalidSampleSize;
				}
			return siInvalidSampleSize;

		case siSampleRate:
			D(bug("  set sample rate %08lx\n", infoPtr));
			if (AudioStatus.num_sources)
				return siDeviceBusyErr;
			if (infoPtr == AudioStatus.sample_rate)
				return noErr;
			for (unsigned i=0; i<audio_sample_rates.size(); i++)
				if (audio_sample_rates[i] == infoPtr) {
					if (audio_set_sample_rate(i))
						return noErr;
					else
						return siInvalidSampleRate;
				}
			return siInvalidSampleRate;

		case siNumberChannels:
			D(bug("  set number of channels %08lx\n", infoPtr));
			if (AudioStatus.num_sources)
				return siDeviceBusyErr;
			if (infoPtr == AudioStatus.channels)
				return noErr;
			for (unsigned i=0; i<audio_channel_counts.size(); i++)
				if (audio_channel_counts[i] == infoPtr) {
					if (audio_set_channels(i))
						return noErr;
					else
						return badChannel;
				}
			return badChannel;

		case siSpeakerMute:
			audio_set_speaker_mute(uint16(infoPtr) != 0);
			break;

		case siSpeakerVolume:
			D(bug("  set speaker volume %08lx\n", infoPtr));
			audio_set_speaker_volume(infoPtr);
			break;

		case siHardwareMute:
			audio_set_main_mute(uint16(infoPtr) != 0);
			break;

		case siHardwareVolume:
			D(bug("  set hardware volume %08lx\n", infoPtr));
			audio_set_main_volume(infoPtr);
			break;

		default:	// Delegate to Apple Mixer
			if (AudioStatus.mixer == 0)
				return badComponentSelector;
			r.a[0] = infoPtr;
			r.d[0] = selector;
			r.a[1] = sourceID;
			r.a[2] = AudioStatus.mixer;
			Execute68k(audio_data + adatSetInfo, &r);
			D(bug("  delegated to Apple Mixer, returns %08lx\n", r.d[0]));
			return r.d[0];
	}
	return noErr;
}


/*
 *  Sound output component dispatch
 */

static uint32 audio_dispatch_arg_bytes(int16 selector)
{
	if (selector == kComponentCanDoSelect)
		return 2;
	if (selector == kSoundComponentGetSourceSelect)
		return 4;
	if (selector == kSoundComponentStartSourceSelect)
		return 6;
	if (selector == kSoundComponentGetInfoSelect ||
	    selector == kSoundComponentSetInfoSelect ||
	    selector == kSoundComponentPlaySourceBufferSelect)
		return 12;
	return 0;
}

int32 AudioDispatch(uint32 params, uint32 globals)
{
	if (params > UINT32_MAX - (uint32)cp_params ||
	    !hle_guest_fields_ok_access(NS_HLE_SITE(AUDIO_PARAMS), params, cp_params, VMGB_ACCESS_READ))
		return paramErr;
	const uint8 param_size = ReadMacInt8(params + cp_paramSize);
	if (param_size > 0 &&
	    !hle_guest_fields_ok_access(NS_HLE_SITE(AUDIO_PARAMS), params, cp_params + (uint32)param_size, VMGB_ACCESS_READ))
		return paramErr;
	D(bug("AudioDispatch params %08lx (size %d), what %d\n", params, param_size, (int16)ReadMacInt16(params + cp_what)));
	M68kRegisters r = {};
	uint32 p = params + cp_params;
	int16 selector = (int16)ReadMacInt16(params + cp_what);
	const uint32 need_arg_bytes = audio_dispatch_arg_bytes(selector);
	if (need_arg_bytes > 0 &&
	    !hle_guest_fields_ok_access(NS_HLE_SITE(AUDIO_PARAMS), p, need_arg_bytes, VMGB_ACCESS_READ))
		return paramErr;

	switch (selector) {

		// General component functions
		case kComponentOpenSelect:
			if (audio_data == 0) {

				// Allocate global data area
				r.d[0] = SIZEOF_adat;
				Execute68kTrap(0xa040, &r);	// ResrvMem()
				r.d[0] = SIZEOF_adat;
				Execute68kTrap(0xa31e, &r);	// NewPtrClear()
				if (r.a[0] == 0)
					return memFullErr;
				audio_data = r.a[0];
				D(bug(" global data at %08lx\n", audio_data));

				// Put in 68k routines
				int p = audio_data + adatDelegateCall;
				WriteMacInt16(p, 0x598f); p += 2;	// subq.l	#4,sp
				WriteMacInt16(p, 0x2f09); p += 2;	// move.l	a1,-(sp)
				WriteMacInt16(p, 0x2f08); p += 2;	// move.l	a0,-(sp)
				WriteMacInt16(p, 0x7024); p += 2;	// moveq	#$24,d0
				WriteMacInt16(p, 0xa82a); p += 2;	// ComponentDispatch
				WriteMacInt16(p, 0x201f); p += 2;	// move.l	(sp)+,d0
				WriteMacInt16(p, M68K_RTS); p += 2;	// rts
				if (p - audio_data != adatOpenMixer)
					goto adat_error;
				WriteMacInt16(p, 0x558f); p += 2;	// subq.l	#2,sp
				WriteMacInt16(p, 0x2f09); p += 2;	// move.l	a1,-(sp)
				WriteMacInt16(p, 0x2f00); p += 2;	// move.l	d0,-(sp)
				WriteMacInt16(p, 0x2f08); p += 2;	// move.l	a0,-(sp)
				WriteMacInt16(p, 0x203c); p += 2;	// move.l	#$06140018,d0
				WriteMacInt32(p, 0x06140018); p+= 4;
				WriteMacInt16(p, 0xa800); p += 2;	// SoundDispatch
				WriteMacInt16(p, 0x301f); p += 2;	// move.w	(sp)+,d0
				WriteMacInt16(p, 0x48c0); p += 2;	// ext.l	d0
				WriteMacInt16(p, M68K_RTS); p += 2;	// rts
				if (p - audio_data != adatCloseMixer)
					goto adat_error;
				WriteMacInt16(p, 0x558f); p += 2;	// subq.l	#2,sp
				WriteMacInt16(p, 0x2f08); p += 2;	// move.l	a0,-(sp)
				WriteMacInt16(p, 0x203c); p += 2;	// move.l	#$02180018,d0
				WriteMacInt32(p, 0x02180018); p+= 4;
				WriteMacInt16(p, 0xa800); p += 2;	// SoundDispatch
				WriteMacInt16(p, 0x301f); p += 2;	// move.w	(sp)+,d0
				WriteMacInt16(p, 0x48c0); p += 2;	// ext.l	d0
				WriteMacInt16(p, M68K_RTS); p += 2;	// rts
				if (p - audio_data != adatGetInfo)
					goto adat_error;
				WriteMacInt16(p, 0x598f); p += 2;	// subq.l	#4,sp
				WriteMacInt16(p, 0x2f0a); p += 2;	// move.l	a2,-(sp)
				WriteMacInt16(p, 0x2f09); p += 2;	// move.l	a1,-(sp)
				WriteMacInt16(p, 0x2f00); p += 2;	// move.l	d0,-(sp)
				WriteMacInt16(p, 0x2f08); p += 2;	// move.l	a0,-(sp)
				WriteMacInt16(p, 0x2f3c); p += 2;	// move.l	#$000c0103,-(sp)
				WriteMacInt32(p, 0x000c0103); p+= 4;
				WriteMacInt16(p, 0x7000); p += 2;	// moveq	#0,d0
				WriteMacInt16(p, 0xa82a); p += 2;	// ComponentDispatch
				WriteMacInt16(p, 0x201f); p += 2;	// move.l	(sp)+,d0
				WriteMacInt16(p, M68K_RTS); p += 2;	// rts
				if (p - audio_data != adatSetInfo)
					goto adat_error;
				WriteMacInt16(p, 0x598f); p += 2;	// subq.l	#4,sp
				WriteMacInt16(p, 0x2f0a); p += 2;	// move.l	a2,-(sp)
				WriteMacInt16(p, 0x2f09); p += 2;	// move.l	a1,-(sp)
				WriteMacInt16(p, 0x2f00); p += 2;	// move.l	d0,-(sp)
				WriteMacInt16(p, 0x2f08); p += 2;	// move.l	a0,-(sp)
				WriteMacInt16(p, 0x2f3c); p += 2;	// move.l	#$000c0104,-(sp)
				WriteMacInt32(p, 0x000c0104); p+= 4;
				WriteMacInt16(p, 0x7000); p += 2;	// moveq	#0,d0
				WriteMacInt16(p, 0xa82a); p += 2;	// ComponentDispatch
				WriteMacInt16(p, 0x201f); p += 2;	// move.l	(sp)+,d0
				WriteMacInt16(p, M68K_RTS); p += 2;	// rts
				if (p - audio_data != adatPlaySourceBuffer)
					goto adat_error;
				WriteMacInt16(p, 0x598f); p += 2;	// subq.l	#4,sp
				WriteMacInt16(p, 0x2f0a); p += 2;	// move.l	a2,-(sp)
				WriteMacInt16(p, 0x2f09); p += 2;	// move.l	a1,-(sp)
				WriteMacInt16(p, 0x2f08); p += 2;	// move.l	a0,-(sp)
				WriteMacInt16(p, 0x2f00); p += 2;	// move.l	d0,-(sp)
				WriteMacInt16(p, 0x2f3c); p += 2;	// move.l	#$000c0108,-(sp)
				WriteMacInt32(p, 0x000c0108); p+= 4;
				WriteMacInt16(p, 0x7000); p += 2;	// moveq	#0,d0
				WriteMacInt16(p, 0xa82a); p += 2;	// ComponentDispatch
				WriteMacInt16(p, 0x201f); p += 2;	// move.l	(sp)+,d0
				WriteMacInt16(p, M68K_RTS); p += 2;	// rts
				if (p - audio_data != adatGetSourceData)
					goto adat_error;
				WriteMacInt16(p, 0x598f); p += 2;	// subq.l	#4,sp
				WriteMacInt16(p, 0x2f09); p += 2;	// move.l	a1,-(sp)
				WriteMacInt16(p, 0x2f08); p += 2;	// move.l	a0,-(sp)
				WriteMacInt16(p, 0x2f3c); p += 2;	// move.l	#$00040004,-(sp)
				WriteMacInt32(p, 0x00040004); p+= 4;
				WriteMacInt16(p, 0x7000); p += 2;	// moveq	#0,d0
				WriteMacInt16(p, 0xa82a); p += 2;	// ComponentDispatch
				WriteMacInt16(p, 0x201f); p += 2;	// move.l	(sp)+,d0
				WriteMacInt16(p, M68K_RTS); p += 2;	// rts
				if (p - audio_data != adatStartSource)
					goto adat_error;
				WriteMacInt16(p, 0x598f); p += 2;	// subq.l	#4,sp
				WriteMacInt16(p, 0x2f09); p += 2;	// move.l	a1,-(sp)
				WriteMacInt16(p, 0x3f00); p += 2;	// move.w	d0,-(sp)
				WriteMacInt16(p, 0x2f08); p += 2;	// move.l	a0,-(sp)
				WriteMacInt16(p, 0x2f3c); p += 2;	// move.l	#$00060105,-(sp)
				WriteMacInt32(p, 0x00060105); p+= 4;
				WriteMacInt16(p, 0x7000); p += 2;	// moveq	#0,d0
				WriteMacInt16(p, 0xa82a); p += 2;	// ComponentDispatch
				WriteMacInt16(p, 0x201f); p += 2;	// move.l	(sp)+,d0
				WriteMacInt16(p, M68K_RTS); p += 2;	// rts
				if (p - audio_data != adatData)
					goto adat_error;
			}
			AudioAvailable = true;
			if (open_count == 0)
				audio_enter_stream();
			open_count++;
			return noErr;

adat_error:	printf("FATAL: audio component data block initialization error\n");
			QuitEmulator();
			return openErr;

		case kComponentCloseSelect:
			open_count--;
			if (open_count == 0) {
				if (audio_data) {
					if (AudioStatus.mixer) {
						// Close Apple Mixer
						r.a[0] = AudioStatus.mixer;
						Execute68k(audio_data + adatCloseMixer, &r);
						D(bug(" CloseMixer() returns %08lx, mixer %08lx\n", r.d[0], AudioStatus.mixer));
						AudioStatus.mixer = 0;
					}
					r.a[0] = audio_data;
					Execute68kTrap(0xa01f, &r);	// DisposePtr()
					audio_data = 0;
				}
				__atomic_store_n(&AudioStatus.num_sources, 0, __ATOMIC_RELEASE);
				audio_exit_stream();
			}
			return noErr;

		case kComponentCanDoSelect:
			switch ((int16)ReadMacInt16(p)) {
				case kComponentOpenSelect:
				case kComponentCloseSelect:
				case kComponentCanDoSelect:
				case kComponentVersionSelect:
				case kComponentRegisterSelect:
				case kSoundComponentInitOutputDeviceSelect:
				case kSoundComponentGetSourceSelect:
				case kSoundComponentGetInfoSelect:
				case kSoundComponentSetInfoSelect:
				case kSoundComponentStartSourceSelect:
					return 1;
				default:
					return 0;
			}

		case kComponentVersionSelect:
			return 0x00010003;

		case kComponentRegisterSelect:
			return noErr;

		// Sound component functions (not delegated)
		case kSoundComponentInitOutputDeviceSelect:
			D(bug(" InitOutputDevice\n"));
			if (!audio_open)
				return noHardwareErr;
			if (AudioStatus.mixer)
				return noErr;

			// #2328: on a NewWorld ROM, decline to become an output device rather than open
			// Apple's mixer. WHY: the nested Execute68k(adatOpenMixer) below (_SoundDispatch
			// 0x06140018, OpenMixerSoundComponent) never returns there. A scratch trace showed
			// one InitOutputDevice at depth 0, then OpenMixer entered and never came back,
			// and the host spent every sample inside that nested execute. Packaged 9.2.2 lanes
			// with host sound on hung before Finder. Normal NewWorld sound goes through the
			// native AWACS component (#992); a healthy 9.2.1 sound-on boot never calls this
			// selector (measured: 0 calls, Finder at 28.9 s). So declining only affects a
			// fallback path that already hung. noHardwareErr is the same answer the
			// !audio_open case gives: Sound Manager treats this component as having no
			// output, and the guest boots silent instead of hanging.
			// What this does NOT establish: why OpenMixer spins, or whether the 9.2.2
			// fallback could play sound once that is fixed. NS_HLE_AUDIO_MIXER=1 restores
			// the old call so that question can still be measured.
			if (ROMType == ROMTYPE_NEWWORLD) {
				static int allow_mixer = -1;
				if (allow_mixer < 0) {
					const char *e = getenv("NS_HLE_AUDIO_MIXER");
					allow_mixer = (e && e[0] == '1') ? 1 : 0;
				}
				if (!allow_mixer) {
					static bool reported = false;
					if (!reported) {
						reported = true;
						fprintf(stderr, "[AUDIO-HLE] InitOutputDevice declined on NewWorld: noHardwareErr, mixer not opened (#2328; NS_HLE_AUDIO_MIXER=1 restores)\n");
					}
					return noHardwareErr;
				}
			}

			// Init sound component data
			WriteMacInt32(audio_data + adatData + scd_flags, 0);
			WriteMacInt32(audio_data + adatData + scd_format, AudioStatus.sample_size == 16 ? FOURCC('t','w','o','s') : FOURCC('r','a','w',' '));
			WriteMacInt16(audio_data + adatData + scd_numChannels, AudioStatus.channels);
			WriteMacInt16(audio_data + adatData + scd_sampleSize, AudioStatus.sample_size);
			WriteMacInt32(audio_data + adatData + scd_sampleRate, AudioStatus.sample_rate);
			WriteMacInt32(audio_data + adatData + scd_sampleCount, audio_frames_per_block);
			WriteMacInt32(audio_data + adatData + scd_buffer, 0);
			WriteMacInt32(audio_data + adatData + scd_reserved, 0);
			WriteMacInt32(audio_data + adatStreamInfo, 0);

			// Open Apple Mixer
			r.a[0] = audio_data + adatMixer;
			r.d[0] = 0;
			r.a[1] = audio_data + adatData;
			Execute68k(audio_data + adatOpenMixer, &r);
			AudioStatus.mixer = ReadMacInt32(audio_data + adatMixer);
			D(bug(" OpenMixer() returns %08lx, mixer %08lx\n", r.d[0], AudioStatus.mixer));
			return r.d[0];

		case kSoundComponentGetSourceSelect:
			D(bug(" GetSource source %08lx\n", ReadMacInt32(p)));
			{
				const uint32 source_out = ReadMacInt32(p);
				if (!hle_guest_fields_ok(NS_HLE_SITE(AUDIO_SOURCE_OUT), source_out, 4))
					return paramErr;	// #1967, see the top of this file
				WriteMacInt32(source_out, AudioStatus.mixer);
			}
			return noErr;

		// Sound component functions (delegated)
		case kSoundComponentAddSourceSelect:
			D(bug(" AddSource\n"));
			if (__atomic_add_fetch(&AudioStatus.num_sources, 1, __ATOMIC_RELEASE) == 1)
				audio_enter_stream();
			goto delegate;

		case kSoundComponentRemoveSourceSelect:
			D(bug(" RemoveSource\n"));
			__atomic_sub_fetch(&AudioStatus.num_sources, 1, __ATOMIC_RELEASE);
			goto delegate;

		case kSoundComponentGetInfoSelect:
			return AudioGetInfo(ReadMacInt32(p), ReadMacInt32(p + 4), ReadMacInt32(p + 8));

		case kSoundComponentSetInfoSelect:
			return AudioSetInfo(ReadMacInt32(p), ReadMacInt32(p + 4), ReadMacInt32(p + 8));

		case kSoundComponentStartSourceSelect:
			D(bug(" StartSource count %d\n", ReadMacInt16(p + 4)));
			D(bug(" starting Apple Mixer\n"));
			audio_start_native_stream();
			r.d[0] = ReadMacInt16(p + 4);
			r.a[0] = ReadMacInt32(p);
			r.a[1] = AudioStatus.mixer;
			Execute68k(audio_data + adatStartSource, &r);
			D(bug(" returns %08lx\n", r.d[0]));
			return noErr;

		case kSoundComponentStopSourceSelect:
			D(bug(" StopSource\n"));
			audio_stop_native_stream();
			goto delegate;

		case kSoundComponentPauseSourceSelect:
			D(bug(" PauseSource\n"));
			audio_stop_native_stream();
delegate:	// Delegate call to Apple Mixer
			D(bug(" delegating call to Apple Mixer\n"));
			r.a[0] = AudioStatus.mixer;
			r.a[1] = params;
			Execute68k(audio_data + adatDelegateCall, &r);
			D(bug(" returns %08lx\n", r.d[0]));
			return r.d[0];

		case kSoundComponentPlaySourceBufferSelect:
			D(bug(" PlaySourceBuffer flags %08lx\n", ReadMacInt32(p)));
			audio_start_native_stream();
			r.d[0] = ReadMacInt32(p);
			r.a[0] = ReadMacInt32(p + 4);
			r.a[1] = ReadMacInt32(p + 8);
			r.a[2] = AudioStatus.mixer;
			Execute68k(audio_data + adatPlaySourceBuffer, &r);
			D(bug(" returns %08lx\n", r.d[0]));
			return r.d[0];

		default:
			if (selector >= 0x100)
				goto delegate;
			else
				return badComponentSelector;
	}
}

/*
 *  Sound input driver (.AppleSoundInput replacement) (#11, #78)
 *
 *  Tier 3 compatible code port from cat7/macemu-cat7 (GPL-2.0-or-later):
 *    - Author: cat7, AI co-author: Claude Opus 5.5
 *    - Commits: fba7fde7e2 (driver + SDL3 capture), ac37c7685e ('inav'/'inpt'),
 *      2e99ca59a2 (match-by-name), f180f531 ("soundingain" pref pattern)
 *  Local adaptations in SheepStation:
 *    - Default-OFF opt-in gating (`SoundInFeatureEnabled()` via pref "soundin"
 *      or `NS_SOUND_INPUT=1`) and runtime enable/disable toggle (`#11`).
 *    - Coherent 9.2.2 VM-on HLE pointer safety (`hle_guest_fields_ok_access` /
 *      `hle_guest_span_access` on PB, ioBuffer page chunks, info buffer, and
 *      NewHandle blocks; returns `paramErr` on refused translation, `#1967`).
 *    - Returns `noHardwareErr` when host capture is denied/disabled/closed.
 *    - Deterministic host test tone (`NS_SOUNDIN_TEST_TONE=1`) in audio_sdl3.cpp.
 *
 *  SEE ALSO
 *    Inside Macintosh: Sound, chapter 3 "Writing a Sound Input Device Driver"
 */

const audio_in_backend *AudioInBackend = NULL;

bool SoundInFeatureEnabled(void)
{
	const char *env = getenv("NS_SOUND_INPUT");
	return PrefsFindBool("soundin") || (env != NULL && strcmp(env, "1") == 0);
}

static bool soundin_runtime_enabled(void)
{
	bool mic_enabled = false;
	audio_in_get_runtime_capture(&mic_enabled, NULL, NULL, 0, NULL, NULL, 0);
	return mic_enabled;
}

static const int16 siUnknownInfoType = -231;
static const int16 siDeviceBusyErrIn = -227;

// Deferred task that calls IODone (same layout as the serial driver's)
// plus a NewWorld Time Manager poll task (at +40) because NewWorld's OpenPIC
// rail bypasses OP_IRQ/OP_IRQ_NW (#11).
enum {
	sidtCode = 20,		// 68k DeferredTask code (10 bytes: 20..29)
	sidtResult = 30,	// result code for IODone (4 bytes: 30..33)
	sidtDCE = 34,		// DCE for IODone (4 bytes: 34..37)
	sidtTMTask = 40,	// Mac OS TMTask (22 bytes: 40..61; tmAddr at +6)
	sidtTMCode = 64,	// 68k Time Manager poll callback (40 bytes: 64..103)
	SIZEOF_sidt = 104
};

// Rates offered to the Mac (16.16 fixed); the backend converts from the host
static const uint32 soundin_rates[] = {
	0x1f400000,		//  8000 Hz
	0x2b110000,		// 11025 Hz
	0x2b7745d1,		// 11127 Hz (Mac 11 kHz)
	0x56220000,		// 22050 Hz
	0x56ee8ba3,		// 22254 Hz (Mac 22 kHz)
	0xac440000,		// 44100 Hz
	0xbb800000		// 48000 Hz
};
static const int NUM_SOUNDIN_RATES = sizeof(soundin_rates) / sizeof(soundin_rates[0]);

// Input sources, numbered from 1 (siInputSource) and as OSTypes
// (siOSTypeInputSource), in the order of siInputSourceNames
static const uint32 soundin_source_types[] = {
	FOURCC('i','m','i','c'),	// kIntMicSource
	FOURCC('c','d',' ',' ')		// kCDSource
};
static const int NUM_SOUNDIN_SOURCES = sizeof(soundin_source_types) / sizeof(soundin_source_types[0]);

static struct {
	// Driver settings
	uint32 sample_rate;			// 16.16 fixed
	int16 sample_size;			// 8 or 16
	int16 channels;				// 1 or 2
	bool twos_complement;		// 8-bit samples signed
	bool continuous;
	bool paused;
	bool agc;
	bool meter_on;
	uint32 quality;
	uint32 gain;				// 16.16 fixed, 0.5 .. 1.5
	uint32 user_proc;			// Sound Input Manager interrupt routine (not called)
	int16 source;
	int16 playthrough;

	// State
	uint32 dt;					// deferred task (Mac address)
	bool tm_installed;			// NewWorld Time Manager poll task armed in dt
	bool device_running;		// host capture is open
	bool recording;				// a recording session is active
	std::atomic<bool> read_pending{false};	// a Read is waiting for data
	uint32 read_pb, read_dce;
	uint32 read_done;			// bytes stored so far
	uint8 level;				// last peak level, 0..255
} si;

static void soundin_set_defaults(void)
{
	si.sample_rate = 0x56ee8ba3;	// "if possible: 22 kHz, 8 bit, mono, no compression, AGC on"
	si.sample_size = 8;
	si.channels = 1;
	si.twos_complement = false;
	si.continuous = false;
	si.paused = false;
	si.agc = true;
	si.meter_on = false;
	si.quality = siBestQuality;
	si.gain = 0x10000;
	si.user_proc = 0;
	si.source = 1;
	si.playthrough = 0;
}

static int soundin_rate_hz(void)
{
	return (int)((si.sample_rate + 0x8000) >> 16);
}

static int soundin_frame_size(void)
{
	return (si.sample_size / 8) * si.channels;
}

static float soundin_host_gain(void)
{
	int32 boost = PrefsFindInt32("soundingain");
	if (boost <= 0)
		boost = 100;
	return (si.gain / 65536.0f) * (boost / 100.0f);
}

static bool soundin_device_running(void)
{
	const audio_in_backend *backend = __atomic_load_n(&AudioInBackend, __ATOMIC_ACQUIRE);
	if (!si.device_running || backend == NULL || !soundin_runtime_enabled()) {
		si.device_running = false;
		return false;
	}
	if (!backend->is_running()) {
		si.device_running = false;
		return false;
	}
	return true;
}

static bool soundin_start_device(void)
{
	const audio_in_backend *backend = __atomic_load_n(&AudioInBackend, __ATOMIC_ACQUIRE);
	if (backend == NULL || !soundin_runtime_enabled()) {
		si.device_running = false;
		return false;
	}
	if (!backend->start(soundin_rate_hz(), si.sample_size, si.channels, si.sample_size == 16 || si.twos_complement)) {
		D(bug(" sound input: host capture failed to start\n"));
		si.device_running = false;
		return false;
	}
	backend->set_gain(soundin_host_gain());
	si.device_running = true;
	return true;
}

static void soundin_stop_device(void)
{
	const audio_in_backend *backend = __atomic_load_n(&AudioInBackend, __ATOMIC_ACQUIRE);
	if (si.device_running && backend)
		backend->stop();
	si.device_running = false;
}

static void soundin_format_changed(void)
{
	if (soundin_device_running())
		soundin_start_device();
}

static uint8 soundin_peak(const uint8 *p, uint32 len)
{
	int peak = 0;
	if (si.sample_size == 16) {
		for (uint32 i = 0; i + 1 < len; i += 2) {
			int v = (int16)((p[i] << 8) | p[i + 1]);
			if (v < 0) v = -v;
			if (v > peak) peak = v;
		}
		peak >>= 7;
	} else {
		for (uint32 i = 0; i < len; i++) {
			int v = si.twos_complement ? (int8)p[i] : (int)p[i] - 128;
			if (v < 0) v = -v;
			if (v > peak) peak = v;
		}
		peak <<= 1;
	}
	return peak > 255 ? 255 : peak;
}

static uint32 soundin_host_read(uint8 *buf, uint32 len)
{
	const audio_in_backend *backend = __atomic_load_n(&AudioInBackend, __ATOMIC_ACQUIRE);
	if (backend == NULL)
		return 0;
	uint32 frame = soundin_frame_size();
	if (frame == 0)
		return 0;
	len -= len % frame;
	if (len == 0)
		return 0;
	uint32 n = backend->read(buf, len);
	if (n)
		si.level = soundin_peak(buf, n);
	return n;
}

// Copy bytes into guest memory in single-4KiB-page chunks so multi-page guest
// buffers with non-adjacent physical frames under VM-on stay copyable (#1967).
static bool soundin_write_guest_bytes(uint32 guest_ea, const uint8 *src, uint32 len, int site)
{
	if (len == 0)
		return true;
	if (guest_ea == 0 || (uint64)guest_ea + len > 0x100000000ULL)
		return false;
	uint32 done = 0;
	while (done < len) {
		const uint32 addr = guest_ea + done;
		const uint32 page_rem = 4096u - (addr & 0xfffu);
		const uint32 chunk = std::min(len - done, page_rem);
		uint8 *host_dst = hle_guest_span_access(site, addr, chunk, VMGB_ACCESS_WRITE);
		if (host_dst == NULL)
			return false;
		memcpy(host_dst, src + done, chunk);
		done += chunk;
	}
	return true;
}

static uint32 new_handle(uint32 size)
{
	M68kRegisters r = {};
	r.d[0] = size;
	Execute68kTrap(0xa122, &r);	// NewHandle()
	return r.a[0];
}

// Allocate a guest Handle, validate master pointer & payload under VM-on, and
// re-validate `pb` after Execute68kTrap(NewHandle); dispose and return paramErr
// if any check fails so no handle leaks and no write touches unmapped memory.
static int16 soundin_alloc_write_handle(uint32 pb, uint32 bytes, const void *data, uint32 *out_handle)
{
	uint32 h = new_handle(bytes);
	if (h == 0)
		return memFullErr;
	if (hle_guest_fields_ok_access(NS_HLE_SITE(SOUNDIN_INFO_LIST), h, 4, VMGB_ACCESS_READ)) {
		uint32 sp = ReadMacInt32(h);
		if (sp != 0 &&
		    soundin_write_guest_bytes(sp, (const uint8 *)data, bytes, NS_HLE_SITE(SOUNDIN_INFO_LIST)) &&
		    hle_guest_fields_ok_access(NS_HLE_SITE(SOUNDIN_PB), pb, SIZEOF_IOParam, VMGB_ACCESS_READWRITE)) {
			*out_handle = h;
			return noErr;
		}
	}
	M68kRegisters r = {};
	r.a[0] = h;
	Execute68kTrap(0xa023, &r);	// DisposeHandle()
	return paramErr;
}

static void soundin_build_tm_poll_stub(uint16 out[20], uint16 prime_emul_op)
{
	out[0]  = 0x48e7; out[1]  = 0xc0c0;			/* movem.l d0-d1/a0-a1,-(sp) */
	out[2]  = 0x91c8;							/* suba.l  a0,a0 */
	out[3]  = 0x203c; out[4]  = 0x5349; out[5]  = 0x544d;	/* move.l #'SITM',d0 */
	out[6]  = prime_emul_op;					/* M68K_EMUL_OP_SOUNDIN_PRIME */
	out[7]  = 0x5340;							/* subq.w  #1,d0 */
	out[8]  = 0x6706;							/* beq.s   reprime (+0x18) */
	out[9]  = 0x5340;							/* subq.w  #1,d0 */
	out[10] = 0x670a;							/* beq.s   do_dt (+0x20) */
	out[11] = 0x600a;							/* bra.s   done (+0x22) */
	/* reprime (+0x18): */
	out[12] = 0x2049;							/* movea.l a1,a0 */
	out[13] = 0x700a;							/* moveq   #10,d0 (10 ms) */
	out[14] = 0xa05a;							/* _PrimeTime */
	out[15] = 0x6002;							/* bra.s   done (+0x22) */
	/* do_dt (+0x20): */
	out[16] = 0xa082;							/* _DTInstall (a0 = si.dt) */
	/* done (+0x22): */
	out[17] = 0x4cdf; out[18] = 0x0303;			/* movem.l (sp)+,d0-d1/a0-a1 */
	out[19] = 0x4e75;							/* rts */
}

static void soundin_complete_read_ex(int16 result, bool install_dt_now, bool *dt_ready_out)
{
	si.read_pending.store(false, std::memory_order_release);
	if (hle_guest_fields_ok_access(NS_HLE_SITE(SOUNDIN_PB), si.read_pb, SIZEOF_IOParam, VMGB_ACCESS_READWRITE))
		WriteMacInt32(si.read_pb + ioActCount, si.read_done);
	if (si.dt != 0 && hle_guest_fields_ok_access(NS_HLE_SITE(SOUNDIN_PB), si.dt, SIZEOF_sidt, VMGB_ACCESS_WRITE)) {
		WriteMacInt32(si.dt + sidtResult, result);
		WriteMacInt32(si.dt + sidtDCE, si.read_dce);
		if (install_dt_now) {
			M68kRegisters r = {};
			r.a[0] = si.dt;
			Execute68kTrap(0xa082, &r);		// DTInstall()
		} else if (dt_ready_out) {
			*dt_ready_out = true;
		}
	}
	D(bug(" sound input read complete (%d), %u bytes\n", result, si.read_done));
}

static void soundin_complete_read(int16 result)
{
	soundin_complete_read_ex(result, true, nullptr);
}

// Called by the host backend (or runtime RPC disable) from any thread.
void SoundInDataArrived(void)
{
	if (si.read_pending.load(std::memory_order_acquire) && ROMType != ROMTYPE_NEWWORLD) {
		SetInterruptFlag(INTFLAG_SOUNDIN);
		TriggerInterrupt();
	}
}

// Interrupt / depth-1 Time Manager service: move recorded data into pending Read on CPU thread.
static void soundin_service_pending(bool defer_dt, bool *dt_ready_out)
{
	if (!si.read_pending.load(std::memory_order_acquire))
		return;
	if (!soundin_device_running()) {
		soundin_complete_read_ex(noHardwareErr, !defer_dt, dt_ready_out);
		si.recording = false;
		soundin_stop_device();
		return;
	}
	if (!hle_guest_fields_ok_access(NS_HLE_SITE(SOUNDIN_PB), si.read_pb, SIZEOF_IOParam, VMGB_ACCESS_READWRITE)) {
		si.read_pending.store(false, std::memory_order_release);
		si.recording = false;
		soundin_stop_device();
		return;
	}

	uint32 buffer = ReadMacInt32(si.read_pb + ioBuffer);
	uint32 wanted = ReadMacInt32(si.read_pb + ioReqCount);
	uint32 frame = (uint32)soundin_frame_size();
	uint8 tmp[4096];

	while (si.read_done < wanted) {
		if (si.paused) {
			// Discard at most one bounded host buffer slice per interrupt so a
			// synchronous test tone or high-rate stream cannot spin the CPU thread.
			const audio_in_backend *backend = __atomic_load_n(&AudioInBackend, __ATOMIC_ACQUIRE);
			uint32 to_drop = backend ? std::min<uint32>(backend->available(), sizeof(tmp) * 4) : 0u;
			while (to_drop > 0) {
				uint32 chunk = std::min<uint32>(to_drop, sizeof(tmp));
				uint32 got = soundin_host_read(tmp, chunk);
				if (got == 0)
					break;
				to_drop -= got;
			}
			break;
		}
		uint32 n = wanted - si.read_done;
		if (frame > 0 && n < frame)
			break;
		if (n > sizeof(tmp))
			n = sizeof(tmp);
		n = soundin_host_read(tmp, n);
		if (n == 0)
			break;
		if (buffer) {
			if (!soundin_write_guest_bytes(buffer + si.read_done, tmp, n, NS_HLE_SITE(SOUNDIN_BUF))) {
				WriteMacInt32(si.read_pb + ioActCount, si.read_done);
				soundin_complete_read_ex(paramErr, !defer_dt, dt_ready_out);
				si.recording = false;
				if (!si.meter_on)
					soundin_stop_device();
				return;
			}
		}
		si.read_done += n;		// NIL buffer: record without saving
	}
	WriteMacInt32(si.read_pb + ioActCount, si.read_done);

	const bool sub_frame_tail = (frame > 0 && wanted > si.read_done && (wanted - si.read_done) < frame);
	if (si.read_done >= wanted || sub_frame_tail) {
		soundin_complete_read_ex(noErr, !defer_dt, dt_ready_out);
		if (!si.continuous) {
			// Next Read starts a new recording; stop capturing until then
			si.recording = false;
			if (!si.meter_on)
				soundin_stop_device();
		}
	}
}

void SoundInInterrupt(void)
{
	soundin_service_pending(false, nullptr);
}

uint32 SoundInTmPoll(uint32 *dt_out)
{
	if (!si.read_pending.load(std::memory_order_acquire))
		return 0u;
	bool dt_ready = false;
	soundin_service_pending(true, &dt_ready);
	if (dt_ready && si.dt != 0u) {
		if (dt_out)
			*dt_out = si.dt;
		return 2u;
	}
	return si.read_pending.load(std::memory_order_acquire) ? 1u : 0u;
}

static void soundin_stop_recording(void)
{
	if (si.read_pending.load(std::memory_order_acquire)) {
		SoundInInterrupt();		// take what has arrived
		si.read_pending.store(false, std::memory_order_release);
		if (hle_guest_fields_ok_access(NS_HLE_SITE(SOUNDIN_PB), si.read_pb, SIZEOF_IOParam, VMGB_ACCESS_READWRITE))
			WriteMacInt32(si.read_pb + ioActCount, si.read_done);
		D(bug(" sound input stopped, %u bytes recorded\n", si.read_done));
	}
	si.recording = false;
	if (!si.meter_on)
		soundin_stop_device();
}

void SoundInReset(void)
{
	soundin_stop_device();
	si.dt = 0;
	si.tm_installed = false;
	si.read_pending.store(false, std::memory_order_release);
	si.recording = false;
	si.meter_on = false;
}

/*
 *  Sound input driver Open() routine
 */

int16 SoundInOpen(uint32 pb, uint32 dce)
{
	D(bug("SoundInOpen\n"));
	si.meter_on = false;
	soundin_stop_recording();
	soundin_stop_device();

	if (si.dt == 0) {
		M68kRegisters r = {};
		r.d[0] = SIZEOF_sidt;
		Execute68kTrap(0xa71e, &r);	// NewPtrSysClear()
		if (r.a[0] == 0)
			return memFullErr;
		uint32 dt = r.a[0];
		if (!hle_guest_fields_ok_access(NS_HLE_SITE(SOUNDIN_PB), dt, SIZEOF_sidt, VMGB_ACCESS_WRITE)) {
			Execute68kTrap(0xa01f, &r);	// DisposePtr()
			return paramErr;
		}
		si.dt = dt;
		WriteMacInt16(dt + qType, dtQType);
		WriteMacInt32(dt + dtAddr, dt + sidtCode);
		WriteMacInt32(dt + dtParam, dt + sidtResult);
		WriteMacInt16(dt + sidtCode, 0x2019);			// move.l	(a1)+,d0	(result)
		WriteMacInt16(dt + sidtCode + 2, 0x2251);		// move.l	(a1),a1		(dce)
		WriteMacInt32(dt + sidtCode + 4, 0x207808fc);	// move.l	JIODone,a0
		WriteMacInt16(dt + sidtCode + 8, 0x4ed0);		// jmp		(a0)
		if (ROMType == ROMTYPE_NEWWORLD) {
			WriteMacInt32(dt + sidtTMTask + 6, dt + sidtTMCode);	// tmAddr
			uint16 tm_stub[20];
			soundin_build_tm_poll_stub(tm_stub, M68K_EMUL_OP_SOUNDIN_PRIME);
			for (size_t i = 0; i < sizeof(tm_stub) / sizeof(tm_stub[0]); ++i)
				WriteMacInt16(dt + sidtTMCode + (uint32)(i * 2u), tm_stub[i]);
			M68kRegisters tr = {};
			Execute68kTrap(0xa0bd, &tr);	// _FlushCodeCache()
			memset(&tr, 0, sizeof(tr));
			tr.a[0] = dt + sidtTMTask;
			Execute68kTrap(0xa058, &tr);	// _InsTime()
			si.tm_installed = true;
		}
	}

	soundin_set_defaults();
	si.recording = false;
	si.read_pending.store(false, std::memory_order_release);
	si.level = 0;
	return noErr;
}


/*
 *  Sound input driver Prime() routine (Read: record into ioBuffer)
 */

int16 SoundInPrime(uint32 pb, uint32 dce)
{
	if (!hle_guest_fields_ok_access(NS_HLE_SITE(SOUNDIN_PB), pb, SIZEOF_IOParam, VMGB_ACCESS_READWRITE))
		return paramErr;

	uint32 wanted = ReadMacInt32(pb + ioReqCount);
	D(bug("SoundInPrime %u bytes\n", wanted));

	const audio_in_backend *backend = __atomic_load_n(&AudioInBackend, __ATOMIC_ACQUIRE);
	if (backend == NULL || !soundin_runtime_enabled())
		return noHardwareErr;
	if (si.read_pending.load(std::memory_order_acquire))
		return siDeviceBusyErrIn;
	if (si.dt == 0 || !hle_guest_fields_ok_access(NS_HLE_SITE(SOUNDIN_PB), si.dt, SIZEOF_sidt, VMGB_ACCESS_WRITE))
		return paramErr;

	if (wanted == 0) {
		si.read_pb = pb;
		si.read_dce = dce;
		si.read_done = 0;
		WriteMacInt32(pb + ioActCount, 0);
		si.read_pending.store(true, std::memory_order_release);
		soundin_complete_read(noErr);
		si.recording = false;
		if (!si.continuous && !si.meter_on)
			soundin_stop_device();
		return 1;
	}

	if (!soundin_device_running() && !soundin_start_device())
		return noHardwareErr;

	if (!si.recording) {
		backend->clear();
		si.recording = true;
	}

	si.read_pb = pb;
	si.read_dce = dce;
	si.read_done = 0;
	WriteMacInt32(pb + ioActCount, 0);
	si.read_pending.store(true, std::memory_order_release);

	// Arm NewWorld Time Manager poll task (1 ms) or notify OldWorld OP_IRQ
	if (ROMType == ROMTYPE_NEWWORLD && si.tm_installed) {
		M68kRegisters tr = {};
		tr.a[0] = si.dt + sidtTMTask;
		tr.d[0] = 1;
		Execute68kTrap(0xa05a, &tr);	// _PrimeTime()
	} else {
		SetInterruptFlag(INTFLAG_SOUNDIN);
		TriggerInterrupt();
	}
	return 1;	// in progress, completed via IODone
}


/*
 *  Sound input driver Control() routine
 */

int16 SoundInControl(uint32 pb, uint32 dce)
{
	if (!hle_guest_fields_ok_access(NS_HLE_SITE(SOUNDIN_PB), pb, SIZEOF_IOParam, VMGB_ACCESS_READ))
		return paramErr;

	uint16 code = ReadMacInt16(pb + csCode);
	D(bug("SoundInControl %d\n", code));

	if (code == 1) {	// KillIO: stop copying, ioActCount holds the recorded length
		D(bug(" SoundInKillIO\n"));
		soundin_stop_recording();
		return noErr;
	}

	if (code != 2)
		return siUnknownInfoType;

	uint32 selector = ReadMacInt32(pb + csParam);
	uint32 data = pb + csParam + 4;
	D(bug(" selector %c%c%c%c\n", selector >> 24, (selector >> 16) & 0xff, (selector >> 8) & 0xff, selector & 0xff));

	switch (selector) {
		case siInitializeDriver:
			si.meter_on = false;
			soundin_stop_recording();
			soundin_stop_device();
			soundin_set_defaults();
			return noErr;

		case siCloseDriver:
			si.meter_on = false;
			soundin_stop_recording();
			soundin_stop_device();
			soundin_set_defaults();
			return noErr;

		case siSampleRate: {
			uint32 rate = ReadMacInt32(data);
			if (rate < 0x0fa00000 || rate > 0xbb800000)	// 4000 .. 48000 Hz
				return paramErr;
			si.sample_rate = rate;
			soundin_format_changed();
			return noErr;
		}

		case siSampleSize: {
			int16 size = ReadMacInt16(data);
			if (size != 8 && size != 16)
				return paramErr;
			si.sample_size = size;
			soundin_format_changed();
			return noErr;
		}

		case siNumberChannels: {
			int16 n = ReadMacInt16(data);
			if (n != 1 && n != 2)
				return paramErr;
			si.channels = n;
			soundin_format_changed();
			return noErr;
		}

		case siTwosComplementOnOff:
			si.twos_complement = ReadMacInt16(data) != 0;
			soundin_format_changed();
			return noErr;

		case siCompressionType: {
			uint32 type = ReadMacInt32(data);
			if (type != 0 && type != FOURCC('N','O','N','E') && type != FOURCC('r','a','w',' ') && type != FOURCC('t','w','o','s'))
				return paramErr;	// samples are always delivered uncompressed
			return noErr;
		}

		case siRecordingQuality:
			si.quality = ReadMacInt32(data);	// all qualities record uncompressed
			return noErr;

		case siContinuous:
			si.continuous = ReadMacInt16(data) != 0;
			return noErr;

		case siPauseRecording:
			si.paused = ReadMacInt16(data) != 0;
			return noErr;

		case siAGCOnOff:
			si.agc = ReadMacInt16(data) != 0;
			return noErr;

		case siLevelMeterOnOff:
			si.meter_on = ReadMacInt16(data) != 0;
			if (si.meter_on) {
				if (!soundin_device_running())
					soundin_start_device();
			} else if (!si.recording)
				soundin_stop_device();
			return noErr;

		case siInputGain: {
			si.gain = ReadMacInt32(data);
			if (si.gain < 0x8000) si.gain = 0x8000;
			if (si.gain > 0x18000) si.gain = 0x18000;
			const audio_in_backend *backend = __atomic_load_n(&AudioInBackend, __ATOMIC_ACQUIRE);
			if (soundin_device_running() && backend)
				backend->set_gain(soundin_host_gain());
			return noErr;
		}

		case siInputSource: {
			int16 s = ReadMacInt16(data);
			if (s < 1 || s > NUM_SOUNDIN_SOURCES)
				return paramErr;
			si.source = s;		// all sources record from the selected host device
			return noErr;
		}

		case siOSTypeInputSource: {
			uint32 type = ReadMacInt32(data);
			for (int i = 0; i < NUM_SOUNDIN_SOURCES; i++)
				if (soundin_source_types[i] == type) {
					si.source = i + 1;
					return noErr;
				}
			return paramErr;
		}

		case siPlayThruOnOff:
			si.playthrough = ReadMacInt16(data);	// accepted, not implemented
			return noErr;

		case siUserInterruptProc:
			si.user_proc = ReadMacInt32(data);	// stored, not called
			return noErr;

		case siOptionsDialog:
			return siUnknownInfoType;	// no options dialog

		default:
			return siUnknownInfoType;
	}
}


/*
 *  Sound input driver Status() routine
 */

static void status_int16(uint32 pb, int16 v)
{
	WriteMacInt32(pb + csParam, 2);
	WriteMacInt16(pb + csParam + 4, v);
}

static void status_int32(uint32 pb, uint32 v)
{
	WriteMacInt32(pb + csParam, 4);
	WriteMacInt32(pb + csParam + 4, v);
}

static void status_count_handle(uint32 pb, int16 count, uint32 h)
{
	WriteMacInt32(pb + csParam, 6);
	WriteMacInt16(pb + csParam + 4, count);
	WriteMacInt32(pb + csParam + 6, h);
}

int16 SoundInStatus(uint32 pb, uint32 dce)
{
	if (!hle_guest_fields_ok_access(NS_HLE_SITE(SOUNDIN_PB), pb, SIZEOF_IOParam, VMGB_ACCESS_READWRITE))
		return paramErr;

	uint16 code = ReadMacInt16(pb + csCode);
	D(bug("SoundInStatus %d\n", code));
	if (code != 2)
		return siUnknownInfoType;

	uint32 selector = ReadMacInt32(pb + csParam);
	D(bug(" selector %c%c%c%c\n", selector >> 24, (selector >> 16) & 0xff, (selector >> 8) & 0xff, selector & 0xff));

	switch (selector) {
		case siDeviceName: {	// Str255, longer than 18 bytes: copy to caller's buffer
			uint32 bufferptr = ReadMacInt32(pb + csParam + 4);
			static const uint8 str[] = { 8, 'B', 'u', 'i', 'l', 't', '-', 'i', 'n' };
			if (bufferptr == 0 ||
			    !soundin_write_guest_bytes(bufferptr, str, sizeof(str), NS_HLE_SITE(SOUNDIN_INFO_BUF)))
				return paramErr;
			WriteMacInt32(pb + csParam, 0);
			return noErr;
		}

		case siDeviceIcon: {
			uint32 h = 0;
			int16 err = soundin_alloc_write_handle(pb, sizeof(CDROMIcon), CDROMIcon, &h);
			if (err != noErr)
				return err;
			status_int32(pb, h);
			return noErr;
		}

		case siDeviceConnected: {
			const audio_in_backend *backend = __atomic_load_n(&AudioInBackend, __ATOMIC_ACQUIRE);
			status_int16(pb, (backend != NULL && soundin_runtime_enabled()) ? 1 : 0);
			return noErr;
		}

		case siAsync:
			status_int16(pb, 1);
			return noErr;

		case siContinuous:
			status_int16(pb, si.continuous);
			return noErr;

		case siPauseRecording:
			status_int16(pb, si.paused);
			return noErr;

		case siAGCOnOff:
			status_int16(pb, si.agc);
			return noErr;

		case siTwosComplementOnOff:
			status_int16(pb, si.twos_complement);
			return noErr;

		case siDeviceBufferInfo:
			status_int32(pb, 4096);
			return noErr;

		case siNumberChannels:
			status_int16(pb, si.channels);
			return noErr;

		case siChannelAvailable:
			status_int16(pb, 2);
			return noErr;

		case siActiveChannels:
			status_int32(pb, (1 << si.channels) - 1);
			return noErr;

		case siSampleSize:
			status_int16(pb, si.sample_size);
			return noErr;

		case siSampleSizeAvailable: {
			const uint8 sizes_be[] = { 0x00, 0x08, 0x00, 0x10 };
			uint32 h = 0;
			int16 err = soundin_alloc_write_handle(pb, sizeof(sizes_be), sizes_be, &h);
			if (err != noErr)
				return err;
			status_count_handle(pb, 2, h);
			return noErr;
		}

		case siSampleRate:
			status_int32(pb, si.sample_rate);
			return noErr;

		case siSampleRateAvailable: {
			uint8 rates_be[NUM_SOUNDIN_RATES * 4];
			for (int i = 0; i < NUM_SOUNDIN_RATES; i++) {
				uint32 v = soundin_rates[i];
				rates_be[i * 4 + 0] = (uint8)(v >> 24);
				rates_be[i * 4 + 1] = (uint8)(v >> 16);
				rates_be[i * 4 + 2] = (uint8)(v >> 8);
				rates_be[i * 4 + 3] = (uint8)(v & 0xff);
			}
			uint32 h = 0;
			int16 err = soundin_alloc_write_handle(pb, sizeof(rates_be), rates_be, &h);
			if (err != noErr)
				return err;
			status_count_handle(pb, NUM_SOUNDIN_RATES, h);
			return noErr;
		}

		case siCompressionType:
			status_int32(pb, FOURCC('N','O','N','E'));
			return noErr;

		case siCompressionFactor:
			status_int16(pb, 1);
			return noErr;

		case siCompressionAvailable: {
			const uint32 none_fourcc = FOURCC('N','O','N','E');
			const uint8 none_be[4] = {
				(uint8)(none_fourcc >> 24),
				(uint8)(none_fourcc >> 16),
				(uint8)(none_fourcc >> 8),
				(uint8)(none_fourcc & 0xff)
			};
			uint32 h = 0;
			int16 err = soundin_alloc_write_handle(pb, sizeof(none_be), none_be, &h);
			if (err != noErr)
				return err;
			status_count_handle(pb, 1, h);
			return noErr;
		}

		case siRecordingQuality:
			status_int32(pb, si.quality);
			return noErr;

		case siLevelMeterOnOff: {
			if (si.meter_on && soundin_device_running() && !si.read_pending.load(std::memory_order_acquire)) {
				uint8 tmp[4096];
				for (int i = 0; i < 64 && soundin_host_read(tmp, sizeof(tmp)); i++)
					;
			}
			WriteMacInt32(pb + csParam, 4);
			WriteMacInt16(pb + csParam + 4, si.meter_on);
			WriteMacInt16(pb + csParam + 6, si.meter_on ? si.level : 0);
			return noErr;
		}

		case siInputGain:
			status_int32(pb, si.gain);
			return noErr;

		case siInputAvailable: {
			uint8 types_be[NUM_SOUNDIN_SOURCES * 4];
			for (int i = 0; i < NUM_SOUNDIN_SOURCES; i++) {
				uint32 v = soundin_source_types[i];
				types_be[i * 4 + 0] = (uint8)(v >> 24);
				types_be[i * 4 + 1] = (uint8)(v >> 16);
				types_be[i * 4 + 2] = (uint8)(v >> 8);
				types_be[i * 4 + 3] = (uint8)(v & 0xff);
			}
			uint32 h = 0;
			int16 err = soundin_alloc_write_handle(pb, sizeof(types_be), types_be, &h);
			if (err != noErr)
				return err;
			status_count_handle(pb, NUM_SOUNDIN_SOURCES, h);
			return noErr;
		}

		case siInputSource:
			status_int16(pb, si.source);
			return noErr;

		case siOSTypeInputSource:
			status_int32(pb, soundin_source_types[si.source - 1]);
			return noErr;

		case siInputSourceNames: {	// handle to 'STR#' data
			static const uint8 str[] = {
				0x00, 0x02,
				10, 'M', 'i', 'c', 'r', 'o', 'p', 'h', 'o', 'n', 'e',
				11, 'I', 'n', 't', 'e', 'r', 'n', 'a', 'l', ' ', 'C', 'D'
			};
			uint32 h = 0;
			int16 err = soundin_alloc_write_handle(pb, sizeof(str), str, &h);
			if (err != noErr)
				return err;
			status_int32(pb, h);
			return noErr;
		}

		case siOptionsDialog:
			status_int16(pb, 0);	// no options dialog
			return noErr;

		case siPlayThruOnOff:
			status_int16(pb, si.playthrough);
			return noErr;

		default:
			return siUnknownInfoType;
	}
}


/*
 *  Sound input driver Close() routine
 */

int16 SoundInClose(uint32 pb, uint32 dce)
{
	D(bug("SoundInClose\n"));
	si.meter_on = false;
	soundin_stop_recording();
	soundin_stop_device();
	return noErr;
}
