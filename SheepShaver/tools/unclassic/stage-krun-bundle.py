#!/usr/bin/env python3
"""Stage relocatable uc-krun helper, libkrun + Vulkan ICD dylibs, and rewritten ICD JSONs."""

from __future__ import annotations

import argparse
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess as sp
import sys


def _load_qemu_stager():
    mod_path = Path(__file__).resolve().with_name("stage-qemu-bundle.py")
    spec = importlib.util.spec_from_file_location("_stage_qemu_bundle_shared", mod_path)
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


_QEMU = _load_qemu_stager()

DEFAULT_MOLTEN_ICDS = (
    Path("/opt/homebrew/opt/molten-vk/etc/vulkan/icd.d/MoltenVK_icd.json"),
    Path("/opt/homebrew/share/vulkan/icd.d/MoltenVK_icd.json"),
)
DEFAULT_KOSMIC_ICDS = (
    Path("/opt/homebrew/share/vulkan/icd.d/kosmickrisp_mesa_icd.aarch64.json"),
    Path("/usr/local/share/vulkan/icd.d/kosmickrisp_mesa_icd.aarch64.json"),
)


def rewrite_icd_json(icd_src: Path, icd_dst: Path, staged_lib_name: str) -> Path:
    """Resolve the ICD dylib referenced by `icd_src` and write a relocatable JSON at `icd_dst`."""
    data = json.loads(icd_src.read_text(encoding="utf-8"))
    icd_tbl = data.get("ICD")
    if not isinstance(icd_tbl, dict) or not isinstance(icd_tbl.get("library_path"), str):
        raise ValueError(f"Malformed Vulkan ICD JSON at {icd_src}")
    raw_lib = Path(icd_tbl["library_path"])
    candidates = [raw_lib] if raw_lib.is_absolute() else [
        icd_src.parent / raw_lib,
        icd_src.resolve().parent / raw_lib,
    ]
    lib_real = next((c.resolve() for c in candidates if c.exists()), None)
    if lib_real is None:
        raise FileNotFoundError(f"Vulkan ICD library {raw_lib} not found relative to {icd_src}")
    icd_tbl["library_path"] = f"../../../lib/{staged_lib_name or lib_real.name}"
    icd_dst.parent.mkdir(parents=True, exist_ok=True)
    icd_dst.write_text(json.dumps(data, indent=4) + "\n", encoding="utf-8")
    os.chmod(icd_dst, 0o644)
    return lib_real


def _codesign_item(
    path: Path,
    *,
    identity: str,
    entitlements: Path | None = None,
) -> None:
    cmd = ["codesign", "-f", "-s", identity]
    if identity != "-":
        cmd.extend(["--options", "runtime", "--timestamp"])
    if entitlements is not None:
        cmd.extend(["--entitlements", str(entitlements)])
    cmd.append(str(path))
    sp.run(cmd, check=True)
    sp.run(["codesign", "--verify", "--strict", str(path)], check=True)


def stage_krun_bundle(
    *,
    out_kit: Path,
    uc_krun: Path,
    entitlements: Path,
    icd_jsons: list[Path],
    codesign_identity: str = "-",
) -> dict[str, object]:
    if not uc_krun.exists():
        raise FileNotFoundError(f"uc-krun helper not found at {uc_krun}")
    if not entitlements.is_file():
        raise FileNotFoundError(f"entitlements plist not found at {entitlements}")
    if not icd_jsons:
        raise ValueError("at least one Vulkan ICD JSON must be staged")

    helper_real = uc_krun.resolve()
    krun_dir = out_kit / "krun"
    lib_dir = krun_dir / "lib"
    icd_dir = krun_dir / "share" / "vulkan" / "icd.d"
    if krun_dir.exists():
        shutil.rmtree(krun_dir)
    out_kit.mkdir(parents=True, exist_ok=True)
    lib_dir.mkdir(parents=True, exist_ok=True)
    icd_dir.mkdir(parents=True, exist_ok=True)

    staged_helper = out_kit / "uc-krun"
    if staged_helper.is_symlink():
        staged_helper.unlink()
    shutil.copyfile(helper_real, staged_helper)
    os.chmod(staged_helper, 0o755)

    lib_sources: dict[str, Path] = {}
    queue: list[tuple[Path, Path, bool]] = [(staged_helper, helper_real, False)]
    visited: set[str] = {"uc-krun"}
    fallback_dirs = [
        helper_real.parent,
        helper_real.parent.parent / "lib",
        Path("/opt/homebrew/lib"),
    ]

    def enqueue_lib(lib_real: Path, canonical_name: str | None = None) -> None:
        name = canonical_name or lib_real.name
        if name in lib_sources:
            if lib_sources[name] != lib_real:
                raise RuntimeError(f"Conflicting dylib basename {name}: {lib_sources[name]} vs {lib_real}")
            return
        lib_sources[name] = lib_real
        dst_lib = lib_dir / name
        shutil.copyfile(lib_real, dst_lib)
        os.chmod(dst_lib, 0o755)
        if lib_real.parent not in fallback_dirs:
            fallback_dirs.append(lib_real.parent)
        if name not in visited:
            visited.add(name)
            queue.append((dst_lib, lib_real, True))

    staged_icds: list[str] = []
    for icd_src in icd_jsons:
        if not icd_src.is_file():
            raise FileNotFoundError(f"Vulkan ICD JSON not found at {icd_src}")
        icd_dst = icd_dir / icd_src.name
        # Preserve the SONAME/install-name basename if symlinked (e.g. libMoltenVK.dylib).
        raw_tbl = json.loads(icd_src.read_text(encoding="utf-8")).get("ICD", {})
        canon = Path(raw_tbl["library_path"]).name
        lib_real = rewrite_icd_json(icd_src, icd_dst, canon)
        enqueue_lib(lib_real, canonical_name=canon)
        staged_icds.append(icd_src.name)

    while queue:
        staged_path, src_real, _is_dylib = queue.pop(0)
        _, deps, rpaths = _QEMU.read_macho_metadata(staged_path)
        for dep in deps:
            if _QEMU.is_system_dep(dep):
                continue
            dep_name = os.path.basename(dep)
            dep_real = _QEMU.resolve_dep_path(
                dep,
                src_real,
                rpaths,
                fallback_lib_dirs=fallback_dirs,
            )
            enqueue_lib(dep_real, canonical_name=dep_name)

    all_targets: list[tuple[Path, bool, str]] = [(staged_helper, False, "uc-krun")]
    for lib_name in sorted(lib_sources):
        all_targets.append((lib_dir / lib_name, True, lib_name))

    for target_path, is_dylib, self_name in all_targets:
        _, deps, rpaths = _QEMU.read_macho_metadata(target_path)
        new_id, changes, del_rpaths = _QEMU.plan_dylib_rewrites(
            deps,
            is_dylib=is_dylib,
            self_name=self_name,
            rpaths=rpaths,
            bin_lib_prefix="@loader_path/krun/lib",
        )
        cmd = ["install_name_tool"]
        if new_id is not None:
            cmd.extend(["-id", new_id])
        for old_dep, new_dep in changes:
            cmd.extend(["-change", old_dep, new_dep])
        for rp in del_rpaths:
            cmd.extend(["-delete_rpath", rp])
        if len(cmd) > 1:
            cmd.append(str(target_path))
            sp.run(cmd, check=True)

    for lib_name in sorted(lib_sources):
        _codesign_item(lib_dir / lib_name, identity=codesign_identity)
    _codesign_item(staged_helper, identity=codesign_identity, entitlements=entitlements)

    if staged_helper.is_symlink():
        raise RuntimeError(f"Symlink prohibited at {staged_helper}")
    for root, dirs, files in os.walk(krun_dir, followlinks=False):
        for name in dirs + files:
            p = Path(root) / name
            if p.is_symlink():
                raise RuntimeError(f"Symlink prohibited in staged krun bundle: {p}")
    for target_path, is_dylib, _ in all_targets:
        prefixes = () if is_dylib else ("@loader_path/krun/lib/",)
        _QEMU.assert_clean_macho(target_path, extra_dep_prefixes=prefixes)

    return {
        "uc_krun": str(staged_helper),
        "krun_dir": str(krun_dir),
        "dylibs": sorted(lib_sources),
        "icds": staged_icds,
    }


def main(argv: list[str] | None = None) -> int:
    repo_root = Path(__file__).resolve().parents[3]
    default_ent = repo_root / "SheepShaver/src/MacOSX/UnClassicHelper.entitlements"

    ap = argparse.ArgumentParser(description="Stage relocatable uc-krun + Venus bundle for UnClassic.")
    ap.add_argument("--out-kit", required=True, type=Path, help="Destination UnClassic kit dir")
    ap.add_argument("--uc-krun", required=True, type=Path, help="Built uc-krun binary")
    ap.add_argument("--entitlements", type=Path, default=default_ent, help="Hypervisor entitlements plist")
    ap.add_argument("--moltenvk-icd", type=Path, default=None, help="Path to MoltenVK_icd.json")
    ap.add_argument("--kosmickrisp-icd", type=Path, default=None, help="Optional kosmickrisp ICD JSON")
    ap.add_argument("--codesign-identity", default="-", help="Signing identity ('-' for ad-hoc)")
    args = ap.parse_args(argv)

    icds: list[Path] = []
    if args.moltenvk_icd is not None:
        icds.append(args.moltenvk_icd)
    elif (found := next((p for p in DEFAULT_MOLTEN_ICDS if p.is_file()), None)) is not None:
        icds.append(found)
    if args.kosmickrisp_icd is not None:
        icds.append(args.kosmickrisp_icd)
    elif (found := next((p for p in DEFAULT_KOSMIC_ICDS if p.is_file()), None)) is not None:
        icds.append(found)

    info = stage_krun_bundle(
        out_kit=args.out_kit,
        uc_krun=args.uc_krun,
        entitlements=args.entitlements,
        icd_jsons=icds,
        codesign_identity=args.codesign_identity,
    )
    print(f"STAGED KRUN: helper={info['uc_krun']} libs={len(info['dylibs'])} icds={info['icds']}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
