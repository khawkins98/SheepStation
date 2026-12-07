# QEMU v11.0.2 ADB/CUDA observer fallback

Status: **built once, not live-validated**. The host-specific receipt is `build-receipt-2026-08-30.json`; its binary hash is evidence for that one build, never a portable expected hash. Use this only if the stock QEMU simpletrace feasibility arm cannot produce an unambiguous native receipt. Stock tracing remains the first arm because it avoids a donor patch and a custom oracle binary.

This is a deliberate Tier-3 diagnostic patch under the repository donor policy. It targets QEMU tag `v11.0.2`, peeled commit `e545d8bb9d63e9dd61542b88463183314cff9482`, and cites every affected upstream file through the exact manifest. QEMU and SheepStation are GPL-2.0-compatible. The patch is not SheepStation runtime code.

The patch adds only observer data:

- ADB mouse address, handler, `READREG` number, and returned `olen`; bytes beyond `olen` are reported as zero rather than reading the uninitialized output buffer.
- A per-CUDA-device diagnostic packet generation plus generation/index/length on packet and byte trace events.
- asserted-state `TIP`, `TACK`, and `TREQ` values at each guest receive handshake. CUDA defines these pins active-low; a logged `1` means the named signal is asserted.

It does not change packet bytes, indices used by the device, timers, interrupts, VIA/CUDA register state, handshake decisions, guest memory, or completion markers. The generation counter is not migrated and is not evidence across migration or snapshot restore. A live evidence arm must remain within one pinned process/epoch.

Verify an untouched source checkout without applying, building, or running anything:

```sh
git clone https://gitlab.com/qemu-project/qemu.git qemu-11.0.2-observer
git -C qemu-11.0.2-observer checkout e545d8bb9d63e9dd61542b88463183314cff9482
python3 SheepShaver/tools/qemu-observer-patches/verify_qemu_observer_patch.py qemu-11.0.2-observer
```

The same verifier accepts an exact patched worktree only when all five changed files match the manifest byte-for-byte and the reverse patch applies cleanly: add `--state patched`. Any extra, missing, staged, untracked, or differently modified source file is a NO-GO.

`verify_qemu_observer_build.py <source> <binary>` additionally verifies the recorded host-specific binary hash/size and the build logs' QEMU version, PPC target, and trace backends. It reads the binary but deliberately never executes it.

Only after that verifier passes, apply and verify the resulting bytes against `patched_sha256` in the manifest. The recorded minimal build recipe is `./configure --target-list=ppc-softmmu --enable-trace-backends=simple,log --disable-werror` followed by `ninja -C build qemu-system-ppc`. These commands are a recipe, not a claim that a build passed. Before any live arm, separately preregister the built binary SHA-256, actual `--version` output, source commit, patch SHA-256, patched trace-schema SHA-256, machine `mac99`, guest System version, and guest ROM SHA-256.

The patch does not solve QMP/trace stream joining by itself. It only removes packet-identity and handshake ambiguity inside QEMU's native trace backend. The campaign collector must still prove one process/epoch, reject lost or extra records, and bind verified QMP frames without sorting independent wall-clock logs. Until that receipt exists, Q1a remains **INCONCLUSIVE**.
