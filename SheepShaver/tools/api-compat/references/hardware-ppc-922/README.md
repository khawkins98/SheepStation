# Hardware reference store (`hardware-ppc-922`)

Captures from a **physical PowerPC Mac running Mac OS 9.2.2** only. Emulator captures never belong
here, whatever route label they carry; `api_compat.py` rejects a file in this directory that carries
emulator provenance (`binary_sha256`, `binary_build_id`, `boot_sig`, `lease_token`, `fastpath`,
`qd2d`) or lacks an operator attestation (`operator`, `machine`, `captured_on`, `medium`).

Status: **UNMEASURED** (see the `UNMEASURED` marker). The comparator reports
`hardware_ppc_922=UNMEASURED` until an attested capture lands.

To add one, copy the unmodified `ApiCompatProbe` binary to the Mac, run it, and ingest the
`api_compat_probe.txt` it writes beside itself:

```sh
python3 SheepShaver/tools/api-compat/api_compat.py ingest --profile hardware-ppc-922 \
  --probe-output api_compat_probe.txt --probe-bin ApiCompatProbe.bin \
  --attestation attestation.json
```

Then delete the `UNMEASURED` marker in the same commit.
