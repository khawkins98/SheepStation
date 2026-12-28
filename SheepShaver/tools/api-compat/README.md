# Mac OS 9 API compatibility comparator

Issue [#205](https://github.com/khawkins98/NewSheep/issues/205) Section 9 Workstream A/B API
compatibility harness. This directory compares captures of trap-free portable guest probes across
separated stores:

- [`ApiCompatProbe`](../api-compat-probe/README.md) (`qd-srccopy-clipped-padded-v1`): clipped
  offscreen QuickDraw `srcCopy` with padded rows;
- [`ApiCompatSoundProbe`](../api-compat-sound-probe/README.md) (`snd-mgr-channel-callback-v1`):
  Sound Manager version, channel lifecycle, 16-bit/8-bit PCM ownership, callback order,
  `flushCmd`/`quietCmd`, and invalid-call `OSErr` behavior;
- [`ApiCompatGLProbe`](../api-compat-gl-probe/README.md) (`gl-offscreen-compat-v1`): deterministic
  offscreen AGL/OpenGL clear + scissor, orthographic quads, clipped flat-shaded triangles,
  `glReadPixels` RGBA/BGRA readback, and `glGetError()` transitions with `GL_VENDOR` /
  `GL_RENDERER` / `GL_VERSION` / `GL_EXTENSIONS` isolated as renderer identity metadata;
- [`ApiCompatEventMgrProbe`](../api-compat-eventmgr-probe/README.md) (`evt-mgr-ordering-mask-v1`):
  Event Manager flush, synthetic `PostEvent`/`PPostEvent` FIFO ordering, non-destructive
  `EventAvail` peeking, selective mask filtering, modifier preservation, `FlushEvents(mask, stopMask)`,
  and `SetEventMask` / `evtNotEnb` `OSErr` behavior.

Each remaining difference must either be explained in a catalogue or fail. The structure follows the
"documented difference" approach that 32Silicon describes in
[`docs/lion.md`](https://github.com/JacksonDam/32Silicon/blob/c32c949ccf7595e0be7e7d2ee8a721cbffeffe29/docs/lion.md)
(see [`docs/dev/32SILICON-STUDY.md`](../../../docs/dev/32SILICON-STUDY.md)).

## Layout

| Path | Contents |
|---|---|
| `api_compat.py` | Parser, analytic QuickDraw `srcCopy`, Sound Manager, File Manager (`filemgr_compat.py`), OpenGL (`gl_compat.py`), and Event Manager (`eventmgr_compat.py`) models, per-capture checks, comparator, `stage-run`/`check-repeats`, report and `ingest` CLI |
| `gl_compat.py` | OpenGL compatibility pilot (`gl-offscreen-compat-v1`) pixel/error models and renderer-identity separation |
| `eventmgr_compat.py` | Event Manager compatibility pilot (`evt-mgr-ordering-mask-v1`) transcript model and queue/mask/OSErr checks |
| `references/hardware-ppc-922/` | Physical PowerPC Mac OS 9.2.2 captures only, each with an operator attestation. Currently an `UNMEASURED` marker for all five probes |
| `observations/sheepstation-guest-fallback/` | SheepStation guest fallback (`NS_SHEEPSTATION_DISPLAY_ACCEL=off` for QuickDraw; Apple SW OpenGL for GL; stock guest Sound, File, and Event Managers) |
| `observations/sheepstation-accelerated/` | SheepStation host-native accelerated path (`NS_SHEEPSTATION_DISPLAY_ACCEL=on` for QuickDraw; Hosted OpenGL for GL; declared `NOT_APPLICABLE` by `contract=v1` for Sound, File, and Event Manager pilots) |
| `normalization.json` | Explicit allowlist of fields that may differ: timestamps, heap base pointers, and lease or boot IDs |
| `catalogue.json` | Difference catalogue |

## Rules

**Stores stay separate.** A capture is accepted only when the probe's own `active_route` equals the
store it sits in. Any route the harness declared (`declared_route`) must also match. The hardware
store rejects any file that carries emulator provenance (`binary_sha256`, `binary_build_id`,
`boot_sig`, `lease_token`, `fastpath`, `qd2d`) or lacks an attestation (`operator`, `machine`,
`captured_on`, `medium`). An `UNMEASURED` marker beside a real capture is also an error.

**Each capture is checked on its own first:**

- the probe-reported digests must equal the digests recomputed from the raw dump
  (`SELF_DIGEST_MISMATCH`);
- the layout must equal the pinned spec (`LAYOUT_MISMATCH`);
- the probe's self-hash must equal the data fork of the staged binary (`PROBE_IDENTITY_MISMATCH`);
- the destination is checked against the analytic model of a 1:1 rectangular-clip `srcCopy`:
  copied ROI, every padding, guard and tail byte untouched (`MODEL_MISMATCH`, which names the first
  differing byte). `MODEL_MISMATCH` is a blocking error for emulator observations and advisory
  (`ADVISORY MODEL_MISMATCH`) for `hardware-ppc-922` so valid physical-hardware observations are
  preserved as the reference and surfaced for review, while malformed captures, digest mismatches,
  and store contamination remain blocked.

**Normalization is an allowlist only.** `api_compat.py` refuses an allowlist entry that is itself
protected, that is wildcard-only, or that matches any protected field the probe emits: pixel,
padding and guard digests, `qd_error`, self-check counts, dumps, `probe_id`, `input_seed` and
`probe_sha256`. Allowed classes are `timestamp`, `heap_pointer` and `lease_or_boot_id`.

**Every other field is compared exactly, environment fields included.** These are
`gestalt_machine`, `os_version`, `rom_version`, `vm_state`, `extensions`, `display_pixel_format`,
`machine_model` and `video_model`. The route fields (`active_route`, `route_basis` and
`declared_route`) are the comparison axis. They are checked against the store, not compared.

**The difference catalogue is keyed by `(probe_id, profile, baseline, field)`.** Each entry needs `baseline`
(the profile it is relative to), `expected`, `observed`, `evidence`, `rationale`,
`review_trigger` and `status`. Status is `accepted` (`EXPLAINED_DIFF`) or `open` (`OPEN_DIFF`,
which fails).

**Required routes are versioned per probe (`RouteContract`).** Inapplicability is never inferred
from a missing capture file: `sheepstation-accelerated` is declared `NOT_APPLICABLE` only for the
three guest-only `contract=v1` pilots (`snd-mgr-channel-callback-v1`, `filemgr-dual-fork-rsrc-v1`,
`evt-mgr-ordering-mask-v1`). `qd-srccopy-clipped-padded-v1` and `gl-offscreen-compat-v1` require all
three routes (`hardware-ppc-922`, `sheepstation-guest-fallback`, `sheepstation-accelerated`). If an
optional capture file is nonetheless present for a guest-only pilot, it is still compared so any
mismatch fails loudly.

Each report prints three distinct evidence dimensions before `VERDICT`:

- `hardware_agreement`: `PASS`, `FAIL`, `INCOMPLETE`, or `UNMEASURED` (never `PASS` without an
  attested physical hardware capture);
- `acceleration_coverage`: `PASS`, `GUEST_ONLY`, `PARTIAL`, `FAIL`, `UNMEASURED`, or
  `NOT_APPLICABLE` (from the versioned contract, never inferred from absence);
- `incomplete_evidence`: `none`, or the comma-separated list of missing/invalid required routes.

Synthetic fixtures in unit tests never certify physical hardware parity; unavailable hardware stays
explicitly `UNMEASURED`.

| Outcome | Verdict |
|---|---|
| Values equal, no entry | `MATCH` |
| Values differ, matching `accepted` entry | `EXPLAINED_DIFF` |
| Values differ, no entry or an entry for a different difference | `UNEXPLAINED_DIFF` (fails, exit `1`) |
| Entry whose difference no longer reproduces, or whose field is gone | `STALE_EXCEPTION` (fails, exit `1`) |
| Any contract-required route capture absent | `UNMEASURED` and `overall=INCOMPLETE` (`--require-hardware` exits `2`), never `PASS` |
| `sheepstation-accelerated` omitted by a guest-only pilot's `contract=v1` (and absent on disk) | `NOT_APPLICABLE` (does not block `overall=PASS` once `hardware-ppc-922` and `sheepstation-guest-fallback` match) |

## Use

To compare everything in the stores:

```sh
python3 SheepShaver/tools/api-compat/api_compat.py report                                         # QuickDraw (default)
python3 SheepShaver/tools/api-compat/api_compat.py report --probe-id snd-mgr-channel-callback-v1  # Sound Manager
python3 SheepShaver/tools/api-compat/api_compat.py report --probe-id gl-offscreen-compat-v1       # OpenGL (Apple SW vs Hosted GL)
python3 SheepShaver/tools/api-compat/api_compat.py report --probe-id evt-mgr-ordering-mask-v1     # Event Manager
python3 SheepShaver/tools/api-compat/api_compat.py report --require-hardware                      # exit 2 unless all 3 profiles match
```

Before ingesting a physical PowerPC Mac OS 9.2.2 reference, preserve at least two raw repeats and
their metadata in separate run directories and verify repeatability before selecting one for
`ingest`:

```sh
python3 SheepShaver/tools/api-compat/api_compat.py stage-run \
  --run-dir /path/to/raw/run-01 --profile hardware-ppc-922 \
  --probe-output /path/to/run1/api_compat_probe.txt --attestation /path/to/att.json
python3 SheepShaver/tools/api-compat/api_compat.py stage-run \
  --run-dir /path/to/raw/run-02 --profile hardware-ppc-922 \
  --probe-output /path/to/run2/api_compat_probe.txt --attestation /path/to/att.json
python3 SheepShaver/tools/api-compat/api_compat.py check-repeats \
  --profile hardware-ppc-922 /path/to/raw/run-01 /path/to/raw/run-02
```

To run the live 9.2.2 `v02.28` guest-to-guest capture, which boots both routes on private APFS
clones with `NS_RTC_EPOCH=3879103029` pinned, ingests both captures and prints the report:

```sh
SheepShaver/tools/ns-boot-lock.sh shared --purpose "api-compat pilot" -- \
  SheepShaver/e2e/.venv/bin/python SheepShaver/tools/api-compat/run_live_922.py --run-dir /path/to/private/run
```

The runner accepts a route only with these witnesses:

- `rom=v02.28` and `osVersion=0x0922`;
- guest-controlled VM policy;
- clean DSErrCode history;
- LIVE fast path (`ss-fastpath.py`);
- the arm's `[SHEEPSTATION-DISPLAY]` and `[SHEEPSTATION-QD2D]` witness;
- clean shutdown;
- a matching `binary_build_id`.

The QD2D counters cover the whole boot. They show that the accelerated route was armed and completed
BitBlts, but not that each probe `CopyBits` was admitted.

To run the live 9.2.2 `v02.28` Sound Manager capture (2 repeats staged via `stage-run` and verified
via `check-repeats`, capturing silent `SDL/disk` audio receipts, filing only
`observations/sheepstation-guest-fallback/snd-mgr-channel-callback-v1.json` while keeping
`hardware-ppc-922` and `sheepstation-accelerated` `UNMEASURED`):

```sh
SheepShaver/tools/ns-boot-lock.sh shared --purpose "api-compat sound pilot" -- \
  SheepShaver/e2e/.venv/bin/python SheepShaver/tools/api-compat/run_sound_live_922.py --run-dir /path/to/private/run
```

To run the live 9.2.2 `v02.28` OpenGL Apple SW vs Hosted OpenGL capture (2 repeats per route staged
via `stage-run` and verified via `check-repeats`, filing both
`observations/sheepstation-guest-fallback/gl-offscreen-compat-v1.json` and
`observations/sheepstation-accelerated/gl-offscreen-compat-v1.json` while keeping
`hardware-ppc-922` `UNMEASURED`):

```sh
SheepShaver/tools/ns-boot-lock.sh shared --purpose "api-compat gl pilot" -- \
  SheepShaver/e2e/.venv/bin/python SheepShaver/tools/api-compat/run_gl_live_922.py --run-dir /path/to/private/run
```

To run the live 9.2.2 `v02.28` Event Manager capture (2 repeats staged via `stage-run` and verified
via `check-repeats`, filing only `observations/sheepstation-guest-fallback/evt-mgr-ordering-mask-v1.json`
while keeping `hardware-ppc-922` and `sheepstation-accelerated` `UNMEASURED`):

```sh
SheepShaver/tools/ns-boot-lock.sh shared --purpose "api-compat eventmgr pilot" -- \
  SheepShaver/e2e/.venv/bin/python SheepShaver/tools/api-compat/run_eventmgr_live_922.py --run-dir /path/to/private/run
```

Tests: `SheepShaver/tools/tests/test_api_compat.py`,
`SheepShaver/tools/tests/test_api_compat_filemgr.py`,
`SheepShaver/tools/tests/test_api_compat_gl.py`, and
`SheepShaver/tools/tests/test_api_compat_eventmgr.py` (registered in
`SheepShaver/mk/test-tools-ci.txt`).
