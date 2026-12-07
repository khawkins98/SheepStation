#!/usr/bin/env python3
"""Reproduce SheepStation's original, bundled NewSheep startup chime.

The output is synthesized entirely from the parameters below.  It contains no
recording, waveform, or extracted data from Apple, a ROM, or another sound
library.  Keep this focused source beside the product so the shipped binary is
auditable and can be regenerated without a DAW or third-party Python package.
"""

from __future__ import annotations

import argparse
import math
import struct
import wave
from dataclasses import dataclass
from pathlib import Path


SAMPLE_RATE = 48_000
DURATION_SECONDS = 3.0
PEAK_DBFS = -0.4


@dataclass(frozen=True)
class Voice:
    midi: float
    amplitude: float
    pan: float
    phase_cycles: float
    start: float = 0.0
    attack: float = 0.030
    decay: float = 6.0
    glide_semitones: float = -0.10
    glide_time: float = 0.28


# The roughly 53 Hz centre deliberately differs from the approximately 47.7 Hz
# fundamental measured in the user-supplied PCI Power Mac reference.  It gives
# the original NewSheep sound more depth without copying that reference or
# losing all of its weight on small speakers.  The detuned side pair produces
# width and slow beating; the quiet centre voice preserves a stable mono image
# without collapsing the stereo field.
VOICES = (
    Voice(32.20, 0.72, -0.78, 0.00),
    Voice(32.50, 0.72, +0.78, 0.29),
    Voice(32.35, 0.18, 0.00, 0.47, start=0.002, attack=0.055, glide_semitones=-0.06, glide_time=0.32),
)


# Independently chosen harmonics keep the low fundamental perceptible on laptop
# speakers: 85% of the rendered mid-channel power lands below about 327 Hz.  A
# plain sub-bass sine would disappear on small hardware and falsely sound quiet.
PARTIALS = (
    (1.0, 1.00),
    (2.0, 0.58),
    (3.0, 0.76),
    (4.0, 0.28),
    (5.0, 0.36),
    (6.0, 0.52),
    (8.0, 0.20),
    (10.0, 0.10),
    (12.0, 0.12),
    (15.0, 0.06),
)

# A short mono-safe resonator supplies the immediate physical "machine alive"
# impact that a slow macro envelope cannot.  Its warmer upper partials remain
# audible on laptop speakers, while its 380 ms decay merges into the stereo
# bloom instead of sounding like a separate notification note.
IMPACT_VOICE = Voice(
    32.35,
    0.38,
    0.0,
    0.12,
    attack=0.008,
    decay=0.38,
    glide_semitones=0.0,
    glide_time=0.10,
)
IMPACT_PARTIALS = (
    (1.0, 0.60),
    (2.0, 1.00),
    (3.0, 0.55),
    (4.0, 0.18),
    (5.0, 0.10),
)

# These deliberately inharmonic low-mid modes act like a struck enclosure, not
# another note.  Their 82--280 Hz range survives laptop speakers, while their
# independent phases create the brief physical "thunk" a harmonic oscillator
# alone cannot; no noise recording or sampled impulse is involved.
THUNK_MODES = (
    (1.55, 0.45, 0.11),
    (1.91, 0.62, 0.43),
    (2.27, 0.70, 0.71),
    (2.73, 0.56, 0.29),
    (3.19, 0.42, 0.83),
    (3.77, 0.28, 0.57),
    (4.46, 0.17, 0.18),
    (5.28, 0.09, 0.66),
)


def midi_hz(note: float) -> float:
    return 440.0 * 2.0 ** ((note - 69.0) / 12.0)


def voice_sample(
    voice: Voice,
    now: float,
    partials: tuple[tuple[float, float], ...] = PARTIALS,
) -> float:
    age = now - voice.start
    if age < 0.0:
        return 0.0

    envelope = (1.0 - math.exp(-age / voice.attack)) * math.exp(-age / voice.decay)
    frequency = midi_hz(voice.midi)
    start_frequency = midi_hz(voice.midi + voice.glide_semitones)
    if age < voice.glide_time:
        # Integrate the linear pitch settle rather than changing instantaneous
        # frequency in the sine expression; this keeps phase continuous and
        # prevents a synthetic click at the end of the glide.
        phase_age = (
            start_frequency * age
            + 0.5 * (frequency - start_frequency) * age * age / voice.glide_time
        ) / frequency
    else:
        glide_cycles = 0.5 * (start_frequency + frequency) * voice.glide_time
        phase_age = (glide_cycles + frequency * (age - voice.glide_time)) / frequency

    value = 0.0
    for ratio, level in partials:
        value += level * math.sin(
            2.0 * math.pi * (frequency * ratio * phase_age + voice.phase_cycles * ratio)
        )
    return voice.amplitude * envelope * value


def thunk_sample(now: float) -> float:
    """Synthesize a short, warm modal strike for the opening impact."""
    # Six milliseconds prevents a digital click; the 180 ms decay makes this
    # an exciter that disappears into the bloom, not a drum hit or second note.
    envelope = (1.0 - math.exp(-now / 0.006)) * math.exp(-now / 0.180)
    root = midi_hz(32.35)
    value = 0.0
    for ratio, level, phase in THUNK_MODES:
        value += level * math.sin(2.0 * math.pi * (root * ratio * now + phase))
    return 0.18 * envelope * value


def bloom_gain(position: float) -> float:
    """Shape one immediate boom into a broad, late machine-awakening bloom."""
    # This envelope belongs only to the broad body: the independent impact
    # above confirms startup immediately, freeing the body to grow through its
    # first second and decay earlier without making the whole chime sound weak.
    points = (
        (0.00, 0.00),
        (0.03, 0.24),
        (0.14, 0.42),
        (0.28, 0.72),
        (0.34, 1.00),
        (0.52, 0.62),
        (0.64, 0.32),
        (0.76, 0.10),
        (0.90, 0.00),
        (1.00, 0.00),
    )
    position = max(0.0, min(1.0, position))
    for (left_x, left_y), (right_x, right_y) in zip(points, points[1:], strict=True):
        if position <= right_x:
            local = (position - left_x) / (right_x - left_x)
            smooth = 0.5 - 0.5 * math.cos(math.pi * local)
            return left_y + (right_y - left_y) * smooth
    return 0.0


def render() -> tuple[list[float], list[float]]:
    frame_count = round(DURATION_SECONDS * SAMPLE_RATE)
    left = [0.0] * frame_count
    right = [0.0] * frame_count

    for index in range(frame_count):
        now = index / SAMPLE_RATE
        for voice in VOICES:
            sample = voice_sample(voice, now)
            # Constant-power panning prevents width from changing loudness merely
            # because a voice moves away from the centre.
            angle = (voice.pan + 1.0) * math.pi / 4.0
            left[index] += sample * math.cos(angle)
            right[index] += sample * math.sin(angle)

    # Two quiet asymmetric reflections add room without a convolution impulse or
    # third-party asset.  Cross-feed stays restrained so the deliberate 0.35-ish
    # channel correlation survives and mono fold-down remains non-destructive.
    room = 1.10
    for delay_seconds, gain, crossfeed in ((0.043, 0.115, True), (0.067, 0.075, False)):
        delay = round(delay_seconds * SAMPLE_RATE)
        dry_left = left[:]
        dry_right = right[:]
        gain *= room
        for index in range(delay, frame_count):
            if crossfeed:
                left[index] += dry_right[index - delay] * gain
                right[index] += dry_left[index - delay] * gain
            else:
                left[index] += dry_left[index - delay] * gain
                right[index] += dry_right[index - delay] * gain

    for index in range(frame_count):
        gain = bloom_gain(index / (frame_count - 1))
        left[index] *= gain
        right[index] *= gain

        # Add the impact after the room and macro envelope so it stays focused,
        # arrives immediately, and cannot flatten the body's audible crescendo.
        now = index / SAMPLE_RATE
        impact = voice_sample(IMPACT_VOICE, now, IMPACT_PARTIALS) + thunk_sample(now)
        left[index] += impact * math.sqrt(0.5)
        right[index] += impact * math.sqrt(0.5)

    # The macro envelope already reaches zero, but a final 180 ms cosine guard
    # makes that file boundary click-proof if the envelope is edited later.
    fade_frames = round(0.180 * SAMPLE_RATE)
    fade_start = frame_count - fade_frames
    for index in range(fade_start, frame_count):
        position = (index - fade_start) / (fade_frames - 1)
        gain = 0.5 * (1.0 + math.cos(math.pi * position))
        left[index] *= gain
        right[index] *= gain

    # Gentle symmetric saturation increases density, not the output ceiling.
    # This recovers the authority lost to the growing body while avoiding PCM
    # clipping or a fragile true peak above the deliberate -0.4 dBFS margin.
    peak = max(max(abs(value) for value in left), max(abs(value) for value in right))
    drive = 1.0
    denominator = math.tanh(drive)
    left = [math.tanh(drive * value / peak) / denominator for value in left]
    right = [math.tanh(drive * value / peak) / denominator for value in right]

    peak = max(max(abs(value) for value in left), max(abs(value) for value in right))
    scale = 10 ** (PEAK_DBFS / 20.0) / peak
    return ([value * scale for value in left], [value * scale for value in right])


def write_wav(path: Path, left: list[float], right: list[float]) -> None:
    frames = bytearray()
    for left_sample, right_sample in zip(left, right, strict=True):
        frames.extend(struct.pack("<hh", round(left_sample * 32767), round(right_sample * 32767)))
    path.parent.mkdir(parents=True, exist_ok=True)
    with wave.open(str(path), "wb") as output:
        output.setnchannels(2)
        output.setsampwidth(2)
        output.setframerate(SAMPLE_RATE)
        output.writeframes(frames)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "output",
        nargs="?",
        type=Path,
        default=Path(__file__).resolve().parent.parent
        / "src-tauri/resources/newsheep-startup-chime.wav",
    )
    args = parser.parse_args()
    write_wav(args.output, *render())
    print(args.output)


if __name__ == "__main__":
    main()
