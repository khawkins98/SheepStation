#!/usr/bin/env python3
"""Run the matched packaged installer launch-race canary (#3272)."""

import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys

import run_native_atapi_install as native
from sse2e import install_patch_receipt, install_stall, vm_policy


def check_arm(artifacts: Path, returncode: int, *, patched: bool) -> str:
    evidence = json.loads((artifacts / native.INSTALLER_RUN_EVIDENCE).read_text())
    boot_log = (artifacts / "installer-boot.log").read_text(errors="replace")
    # Verify the runtime clock configuration as well as the patch receipt. A timing
    # overlay dropped at launch could otherwise score an ordinary wall-paced install.
    for witness in (
        r"^\[TIME-MODE\] preset=deterministic\b",
        r"^\[VIRT-TICK\] ARMED mode=icount units_per_tick=400000\b",
        r"^\[VIRT-CLOCK\] ARMED mode=icount\b",
        r"^\[VIRT-EVENTS\] ARMED mode=cpu\b",
        # #3451: the installer profile is 256 MiB exact v02.28 Coherent, where the default VM
        # policy is guest-controlled; either policy is accepted below, with agreeing receipts.
        r"^\[ARCHITECTURE\] architecture=coherent source=default rom=v02\.28 vm=(?:on|off)\b",
        r"^\[SYSV\] osVersion=0x0922\b",
        r"^\[JIT-FASTPATH\] when=exit state=LIVE\b",
    ):
        if not re.search(witness, boot_log, re.MULTILINE):
            raise ValueError(f"missing installer boot witness {witness}")
    if "[TIME-MODE] UNSUPPORTED" in boot_log:
        raise ValueError("unsupported installer time-mode override")
    vm_fail = vm_policy.policy_failures(boot_log)
    if vm_fail:
        raise ValueError("installer boot VM receipts disagree: " + "; ".join(vm_fail))

    patch = evidence.get("installerPatchReceipt") or {}
    expected_patch = install_patch_receipt.OK if patched else install_patch_receipt.EXPECTED_OFF
    if patch.get("verdict") != expected_patch or patch.get("summarySource") != "exit":
        raise ValueError(f"expected exit patch receipt {expected_patch}, got {patch}")

    if patched:
        result = json.loads((artifacts / "copy-phase.json").read_text())
        verdict = result.get("verdict")
        expected, expected_rc = "PASS", 0
    else:
        stall = evidence.get("copyStageVerdict") or {}
        verdict = stall.get("verdict")
        expected, expected_rc = install_stall.DRIVER_UPDATE_STALL, 3
        if verdict == expected:
            ds_error = (stall.get("facts") or {}).get("dsErr") or {}
            # The shared classifier permits an unmeasured $AF0. This arm requests UI
            # auth, so require its clean receipt: a partial System Error can look stalled.
            if ds_error.get("status") != "clean":
                raise ValueError("patch-off stall requires measured clean DSErrCode [$AF0]")
    if (verdict, returncode) != (expected, expected_rc):
        raise ValueError(f"expected {expected} (rc={expected_rc}), got {verdict} (rc={returncode})")
    return verdict


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--seed", type=Path, required=True,
                        help="stopped, preformatted 2 GiB ATA disk to clone for each arm")
    parser.add_argument("--iso", type=Path, help="pinned universal 9.2.2 ISO (default: resolve it)")
    parser.add_argument("--work", type=Path, help="new directory for arm results")
    args = parser.parse_args()
    if not args.seed.is_file() or args.seed.stat().st_size != 2 * 1024**3:
        parser.error("--seed must be a preformatted 2 GiB disk image")
    if os.environ.get("NS_BOOT_ADMITTED") != "exclusive":
        parser.error("run under ns-boot-lock.sh exclusive (see make e2e-installer-canary)")

    work = native.fresh_work_dir(args.work).resolve()
    print(f"INSTALLER-CANARY: evidence={work}", flush=True)
    # Match the experimental arms without inheriting ambient emulator overrides. The
    # exclusive admission and its configuration must cross the packaged launch boundary.
    env = {
        key: value for key, value in os.environ.items()
        if not key.startswith("NS_") or key in {"NS_BOOT_ADMITTED", "NS_HOST_WAIT"}
        or key.startswith(("NS_BOOT_LOCK_", "NS_BOOT_SHARED_", "NS_HOST_EXCLUSIVE_"))
    }
    env.update(NS_PREFORMAT_SYSTEM_DISK="0", NS_E2E_INSTALL_UI_AUTH="1",
               NS_E2E_INSTALL_ATAPI_DMA="1", NS_E2E_INSTALL_CANARY="1")
    seed_sha = native.immutable_file_identity(args.seed)["sha256"]
    for name, fix, timeout in (("patch-off", "0", "180"), ("patch-on", "1", "420")):
        arm = work / name
        command = [
            sys.executable, "-u", str(Path(native.__file__).resolve()),
            "--packaged", "--copy-phase-only", "--packaged-seed", str(args.seed.resolve()),
            "--work", str(arm),
        ]
        if args.iso is not None:
            command.extend(("--iso", str(args.iso.resolve())))
        run = subprocess.run(command, env={
            **env, "NS_E2E_INSTALL_PSN_FIX": fix, "NS_E2E_INSTALLER_COPY_TIMEOUT": timeout,
        })
        artifacts = arm / "artifacts"
        try:
            verdict = check_arm(artifacts, run.returncode, patched=fix == "1")
            seed = json.loads((artifacts / "packaged-seed.json").read_text())
            if seed["sourceSha256"] != seed_sha:
                raise ValueError("arm did not start from the original seed bytes")
        except (OSError, ValueError, KeyError) as exc:
            print(f"INSTALLER-CANARY: FAIL {name}: {exc}; evidence={artifacts}", file=sys.stderr)
            return 3
        print(f"INSTALLER-CANARY: {name} {verdict}", flush=True)
    print(f"INSTALLER-CANARY: PASS seed_sha256={seed_sha}; evidence={work}", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
