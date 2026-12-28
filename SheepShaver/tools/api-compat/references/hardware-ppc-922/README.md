# Hardware reference store (`hardware-ppc-922`)

Captures from a **physical PowerPC Mac running Mac OS 9.2.2** only. Emulator captures never belong
here, whatever route label they carry; `api_compat.py` rejects any file in this directory that
carries emulator provenance (`binary_sha256`, `binary_build_id`, `emulator`, `boot_sig`,
`lease_token`, `fastpath`, `qd2d`, `audio_out`, `opengl_spike`) or lacks an operator attestation
(`operator`, `machine`, `captured_on`, `medium`).

**Status: `UNMEASURED` for all five probes** (see the `UNMEASURED` marker). Synthetic fixtures in
unit tests and emulator-only captures never certify physical hardware parity. While no physical
PowerPC Mac OS 9.2.2 capture exists, every probe reports `hardware_ppc_922=UNMEASURED`,
`hardware_agreement=UNMEASURED`, and `overall=INCOMPLETE` (exit `2` under `--require-hardware`).

## Probe inventory (all five pilots)

Each probe is a standalone, trap-free Retro68 PEF binary (MacBinary `.bin`). Transfer the
unmodified `.bin` to the physical Mac, expand it there, run it twice in separate directories so
you collect two independent `api_compat_probe.txt` outputs (written to a volume named `TestOut`
if mounted, otherwise beside the application), and keep the exact `.bin` file so `stage-run` and
`ingest` can verify its SHA-256 and PEF data-fork SHA-256.

| Area | `probe_id` | Probe binary | Required routes (`contract=v1`) | `sheepstation-accelerated` | Done / fail window title |
|---|---|---|---|---|---|
| QuickDraw | `qd-srccopy-clipped-padded-v1` | `ApiCompatProbe.bin` | `hardware-ppc-922`, `sheepstation-guest-fallback`, `sheepstation-accelerated` | Required (`NS_SHEEPSTATION_DISPLAY_ACCEL=on`) | `API Compat Done` / `API Compat Fail` |
| Hosted GL | `gl-offscreen-compat-v1` | `ApiCompatGLProbe.bin` | `hardware-ppc-922`, `sheepstation-guest-fallback`, `sheepstation-accelerated` | Required (`NS_OPENGL_SPIKE=1`) | `API GL Done` / `API GL Fail` |
| Sound | `snd-mgr-channel-callback-v1` | `ApiCompatSoundProbe.bin` | `hardware-ppc-922`, `sheepstation-guest-fallback` | Declared `NOT_APPLICABLE` (stock guest Sound Manager over AWACS) | `API Sound Done` / `API Sound Fail` |
| File Manager | `filemgr-dual-fork-rsrc-v1` | `ApiCompatFileMgrProbe.bin` | `hardware-ppc-922`, `sheepstation-guest-fallback` | Declared `NOT_APPLICABLE` (stock guest File/Resource Manager over ATA HFS+) | `API FileMgr Done` / `API FileMgr Fail` |
| Event Manager | `evt-mgr-ordering-mask-v1` | `ApiCompatEventMgrProbe.bin` | `hardware-ppc-922`, `sheepstation-guest-fallback` | Declared `NOT_APPLICABLE` (stock guest Event Manager) | `API EventMgr Done` / `API EventMgr Fail` |

Route applicability comes strictly from each probe's versioned contract in `api_compat.py` (never
from a missing capture file). A missing capture on any declared required route stays `UNMEASURED`
and keeps `overall=INCOMPLETE`.

## Session attestation template (`attestation.json`)

Fill one `attestation.json` per physical capture session (record one per repeat if `captured_on`
differs between repeats; keep `operator`, `machine`, `medium`, `os_version`, `rom_version`,
`vm_state`, `extensions`, `drivers`, and `route` identical across the paired repeats so
`check-repeats` confirms the environment did not drift). Required validator keys are `operator`,
`machine`, `captured_on`, and `medium`; record all fields below for full session provenance:

```json
{
  "operator": "<name-or-handle>",
  "machine": "<exact Apple model, e.g. PowerMac3,1 / PowerBook3,5>",
  "captured_on": "<YYYY-MM-DD>",
  "medium": "<boot volume description, e.g. internal ATA HFS+ Mac OS 9.2.2 retail>",
  "os_version": "0x0922",
  "rom_version": "<exact Mac OS ROM version and file date>",
  "vm_state": "<on|off (Memory control panel setting)>",
  "extensions": "<Extensions folder description / count / disabled sets>",
  "drivers": {
    "display": "<GPU card + ATI/NVIDIA driver version + bit depth/resolution>",
    "opengl": "<OpenGL / DrawSprocket extension versions>",
    "sound": "<built-in audio / Sound Manager version>",
    "storage": "<ATA/SCSI controller + driver version>"
  },
  "route": "hardware-ppc-922"
}
```

## Capture workflow (stage two raw repeats, check, then ingest)

For each probe `<probe_id>` and its binary `<Probe>.bin`:

1. Record the exact binary hash on the host before transferring to the Mac, and verify the hash
   of the `.bin` staged on disk matches the copy transferred back with the logs:

   ```sh
   shasum -a 256 /path/to/<Probe>.bin
   ```

2. Run the unmodified probe **twice** on the physical Mac OS 9.2.2 machine, copying each output
   into its own empty directory (never reuse a directory across repeats). For the probe's
   `api_compat_probe.txt`, verify it reports `active_route=hardware-ppc-922`, the expected
   `os_version`, `rom_version`, `vm_state`, `extensions`, and `probe_sha256`.

3. Stage both raw repeats into separate run directories (staging never writes into `references/`
   and records both `probe_bin_sha256` and `probe_data_fork_sha256` inside `metadata.json`):

   ```sh
   python3 SheepShaver/tools/api-compat/api_compat.py stage-run \
     --run-dir /path/to/raw/<probe_id>/run-01 \
     --profile hardware-ppc-922 \
     --probe-output /path/to/mac-run1/api_compat_probe.txt \
     --probe-bin /path/to/<Probe>.bin \
     --attestation /path/to/attestation.json

   python3 SheepShaver/tools/api-compat/api_compat.py stage-run \
     --run-dir /path/to/raw/<probe_id>/run-02 \
     --profile hardware-ppc-922 \
     --probe-output /path/to/mac-run2/api_compat_probe.txt \
     --probe-bin /path/to/<Probe>.bin \
     --attestation /path/to/attestation.json
   ```

4. Compare the two staged repeats before ingestion:

   ```sh
   python3 SheepShaver/tools/api-compat/api_compat.py check-repeats \
     --profile hardware-ppc-922 \
     /path/to/raw/<probe_id>/run-01 \
     /path/to/raw/<probe_id>/run-02
   ```

   `check-repeats` enforces:
   - exact `probe_bin_sha256` and `probe_data_fork_sha256` agreement across both repeats
     (`REPEAT_BINARY_MATCH` on pass, `REPEAT_BINARY_MISMATCH` on mismatch);
   - exact match between the guest-reported `probe_sha256` and the host-staged PEF data fork
     (`PROBE_IDENTITY_MISMATCH` on mismatch);
   - consistent session attestation metadata (`operator`, `machine`, `medium`, `os_version`,
     `rom_version`, `vm_state`, `extensions`, `drivers`, `route`) across both repeats
     (`REPEAT_ATTESTATION_DRIFT` on mismatch);
   - exact agreement on every non-allowlisted probe field (`REPEAT_DRIFT` on mismatch; only
     timestamps, heap pointers, and lease/boot IDs in `normalization.json` may vary);
   - genuine hardware disagreements with the analytic model are **preserved, not rejected**: they
     print `ADVISORY MODEL_MISMATCH profile=hardware-ppc-922 ...` and still allow
     `REPEATABLE` when both physical runs agree.

5. Only after `check-repeats` exits `0` (`REPEATABLE`), ingest run-01 into
   `references/hardware-ppc-922/<probe_id>.json`:

   ```sh
   python3 SheepShaver/tools/api-compat/api_compat.py ingest \
     --profile hardware-ppc-922 \
     --probe-output /path/to/raw/<probe_id>/run-01/api_compat_probe.txt \
     --probe-bin /path/to/<Probe>.bin \
     --attestation /path/to/attestation.json
   ```

   If the hardware capture disagrees with the analytic model, `ingest` prints
   `ADVISORY MODEL_MISMATCH` and still writes the reference file (`INGESTED profile=hardware-ppc-922 advisories=N`).
   Do **not** edit the raw dump or catalogue away a hardware observation without root-cause review.
   Run `report --probe-id <probe_id> --require-hardware` afterward: genuine emulator differences
   against physical hardware surface as `UNEXPLAINED_DIFF` (exit `1`) until resolved or catalogued
   against `"baseline": "hardware-ppc-922"`.

6. Remove the `UNMEASURED` marker only in the same commit that lands an attested physical capture
   (leaving it beside a capture fails with `STORE_CONTAMINATED`). While any probe still lacks a
   physical capture, that probe continues to report `hardware_ppc_922=UNMEASURED` even after
   another probe's attested capture lands.

## Rehearsal status

- **Synthetic fixtures are dry-run plumbing checks only.** The unit tests in
  `SheepShaver/tools/tests/test_api_compat.py` rehearse `stage-run`, exact binary hash checks,
  attestation metadata consistency, `check-repeats`, advisory `MODEL_MISMATCH` preservation,
  `ingest`, and `report` inside temporary directories without writing to `references/`.
- **Do not commit fake or synthetic hardware captures** to this directory. Unavailable hardware
  remains explicitly `UNMEASURED`.
