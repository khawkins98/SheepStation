# `ApiCompatSoundProbe`: portable Mac OS 9 Sound Manager compatibility probe

Issue [#205](https://github.com/khawkins98/NewSheep/issues/205) Section 9B second API compatibility
pilot. This trap-free Retro68 guest probe captures deterministic Mac OS 9 Sound Manager behavior
for comparison by [`SheepShaver/tools/api-compat/`](../api-compat/README.md) under probe ID
`snd-mgr-channel-callback-v1`.

## Portability contract

The **same binary** must run unmodified on a physical PowerPC Mac with Mac OS 9.2.2 and inside
SheepStation. To keep that true, `api_compat_sound_probe.c`:

- uses only documented Toolbox, Sound Manager, File Manager, Gestalt, Process Manager, Mixed Mode
  and Name Registry (`NameRegistryLib`) calls;
- includes nothing from `guest-tools-launcher/` or the testbench headers;
- reads no SheepStation low-memory signature;
- contains no inline assembly.

`SheepShaver/tools/tests/test_api_compat.py` enforces this with a static audit of every source in
this directory, plus a positive control proving the audit catches planted traps. When a build is
present, the same test checks that the binary's PEF data fork carries no testbench EmulOp stub.

## What it tests

The probe builds three deterministic synthetic PCM buffers from seed `0x5EED500D`, each surrounded
by 64-byte head and tail sentinel guards:

1. **`seq_playback`:** Opens a `sampledSynth` stereo channel (`SndNewChannel`) with a Mixed Mode
   `SndCallbackUPP` (`NewSndCallbackUPP`), queues `callBackCmd` (`0x1001`/`'SND1'`), `bufferCmd`
   with a 16-bit signed stereo `ExtSoundHeader` (`extSH`, 22050 Hz, 2ch, 16-bit, 1024 frames),
   `callBackCmd` (`0x1002`/`'SND2'`), `bufferCmd` with an 8-bit offset-binary mono `SoundHeader`
   (`stdSH`, 22050 Hz, 1ch, 8-bit, 1024 frames), `callBackCmd` (`0x1003`/`'SND3'`), and
   `callBackCmd` (`0x1004`/`'SND4'`). Checks exact callback delivery order and tokens, `SCStatus`
   non-busy state, `SndDisposeChannel(chan, false)`, and pre/post PCM + guard SHA-256 digests.
2. **`flush_quiet`:** Opens a fresh `sampledSynth` channel, queues an 8-bit mono `SoundHeader`
   (22050 Hz, 8192 frames) followed by `callBackCmd` (`0x2001`/`'FLSH'`), immediately sends
   `flushCmd` and `quietCmd` via `SndDoImmediate`, and then queues `callBackCmd`
   (`0x2002`/`'QUIT'`). Verifies that `0x2001` was flushed, `0x2002` still delivered, the PCM
   buffer and guards remain uncorrupted, and `SndDisposeChannel(chan, true)` returns `noErr`.
3. **`invalid_calls`:** Exercises safe, non-crashing unsupported/invalid calls and records exact
   `OSErr` codes: `SndNewChannel(&bad, 9999, 0, NULL)`, `SndGetInfo(valid_chan, 'ZZZZ', &dummy)`,
   `SndDoCommand(NULL, &null_cmd, true)`, and `SndDisposeChannel(NULL, true)`.

The probe records `SndSoundManagerVersion` (`snd_mgr_version`), `Gestalt('snd ')`
(`gestalt_sound`), and full raw buffer dumps so the host comparator can recompute every SHA-256
digest independently. No exact wall-clock duration assertions are made: `ticks_start`, `ticks_end`,
and `case.*.elapsed_ticks` are strictly non-compared (`timestamp` allowlist entries).

Output goes to `api_compat_probe.txt` on a volume named `TestOut` when mounted, otherwise beside
the application. After writing, the probe shows a window titled `API Sound Done` (or
`API Sound Fail`) and exits on any key or click, or after 30 seconds.

## Route classification

SheepStation has no host-native Sound Manager mixing service today; Mac OS 9.2.2 runs stock Sound
Manager in the guest over emulated Core99 AWACS (`dev_awacs.cpp`) and SDL3 output. When public
Name Registry video properties identify SheepStation, the probe reports
`active_route=sheepstation-guest-fallback` (`route_basis=nr-guest-sound-manager:awacs`). Otherwise
it reports `hardware-ppc-922`. The host comparator requires an operator attestation for
`hardware-ppc-922`, and keeps both `hardware-ppc-922` and `sheepstation-accelerated` explicitly
`UNMEASURED` until real captures exist.

## Build

From `SheepShaver/`, with the pinned Retro68 image:

```sh
RETRO68_IMAGE="ghcr.io/autc04/retro68@sha256:e8b6cc8ac3c0cf26dcb299d5396cc7055c102b6bc46b67e2df960453af8ae92b"
mkdir -p build/api-compat-sound-probe
docker run --rm --platform linux/amd64 \
  -v "$PWD/tools/api-compat-sound-probe:/src:ro" \
  -v "$PWD/build/api-compat-sound-probe:/out" "$RETRO68_IMAGE" sh -lc \
  'set -e; rm -rf /out/* && cmake -S /src -B /out -DCMAKE_BUILD_TYPE=Release \
   -DCMAKE_TOOLCHAIN_FILE=/Retro68-build/toolchain/powerpc-apple-macos/cmake/retroppc.toolchain.cmake \
   && cmake --build /out'
```

The output is `build/api-compat-sound-probe/ApiCompatSoundProbe.bin` (MacBinary). Never commit
built binaries.
