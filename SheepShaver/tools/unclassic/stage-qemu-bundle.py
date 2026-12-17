#!/usr/bin/env python3
"""Stage a relocatable, zero-Homebrew qemu-system-aarch64 bundle for macOS arm64."""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import shutil
import subprocess as sp
import sys

SYSTEM_PREFIXES = ("/System/", "/usr/lib/")
LOAD_CMDS = {"LC_LOAD_DYLIB", "LC_LOAD_WEAK_DYLIB", "LC_REEXPORT_DYLIB"}
REQUIRED_ROM_FILES = ("efi-virtio.rom",)


def is_system_dep(dep: str) -> bool:
    return dep.startswith(SYSTEM_PREFIXES)


def parse_otool_macho(text: str) -> tuple[str | None, list[str], list[str]]:
    """Parse `otool -l` output into (id_dylib, load_deps, rpaths)."""
    id_dylib: str | None = None
    deps: list[str] = []
    rpaths: list[str] = []
    cur_cmd: str | None = None

    for raw in text.splitlines():
        line = raw.strip()
        if line.startswith("cmd "):
            cur_cmd = line[4:].strip()
            continue
        if cur_cmd == "LC_ID_DYLIB" and line.startswith("name "):
            id_dylib = line[5:].split(" (offset", 1)[0].strip()
        elif cur_cmd in LOAD_CMDS and line.startswith("name "):
            deps.append(line[5:].split(" (offset", 1)[0].strip())
        elif cur_cmd == "LC_RPATH" and line.startswith("path "):
            rpaths.append(line[5:].split(" (offset", 1)[0].strip())
    return id_dylib, deps, rpaths


def read_macho_metadata(path: Path) -> tuple[str | None, list[str], list[str]]:
    res = sp.run(
        ["otool", "-l", str(path)],
        check=True,
        capture_output=True,
        text=True,
    )
    return parse_otool_macho(res.stdout)


def resolve_dep_path(
    dep: str,
    requester_real: Path,
    requester_rpaths: list[str],
    fallback_lib_dirs: list[Path] | None = None,
) -> Path:
    """Resolve an LC_LOAD_DYLIB entry to an existing real Mach-O file on disk."""
    candidates: list[Path] = []
    if dep.startswith("@loader_path/"):
        rel = dep[len("@loader_path/") :]
        candidates.append(requester_real.parent / rel)
    elif dep.startswith("@executable_path/"):
        rel = dep[len("@executable_path/") :]
        candidates.append(requester_real.parent / rel)
    elif dep.startswith("@rpath/"):
        rel = dep[len("@rpath/") :]
        for rp in requester_rpaths:
            expanded = rp.replace("@loader_path", str(requester_real.parent)).replace(
                "@executable_path", str(requester_real.parent)
            )
            candidates.append(Path(expanded) / rel)
        for d in fallback_lib_dirs or ():
            candidates.append(d / rel)
    else:
        candidates.append(Path(dep))

    for cand in candidates:
        if cand.exists():
            return cand.resolve()
    raise FileNotFoundError(
        f"Cannot resolve Mach-O dependency {dep!r} referenced from {requester_real}"
    )


def plan_dylib_rewrites(
    deps: list[str],
    *,
    is_dylib: bool,
    self_name: str,
    rpaths: list[str],
    bin_lib_prefix: str = "@loader_path/../lib",
) -> tuple[str | None, list[tuple[str, str]], list[str]]:
    """Return (new_id, [(old_dep, new_dep), ...], rpaths_to_delete) for install_name_tool."""
    new_id = f"@loader_path/{self_name}" if is_dylib else None
    prefix = "@loader_path" if is_dylib else bin_lib_prefix
    changes: list[tuple[str, str]] = []
    for dep in deps:
        if is_system_dep(dep):
            continue
        base = os.path.basename(dep)
        target = f"{prefix}/{base}"
        if dep != target:
            changes.append((dep, target))
    del_rpaths = [rp for rp in rpaths if not rp.startswith("@loader_path")]
    return new_id, changes, del_rpaths


def assert_clean_macho(path: Path, *, extra_dep_prefixes: tuple[str, ...] = ()) -> None:
    id_dylib, deps, rpaths = read_macho_metadata(path)
    bad: list[str] = []
    if id_dylib and not id_dylib.startswith("@loader_path/"):
        bad.append(f"LC_ID_DYLIB={id_dylib}")
    allowed_prefixes = ("@loader_path/", "@loader_path/../lib/") + extra_dep_prefixes
    for dep in deps:
        if is_system_dep(dep):
            continue
        if not any(dep.startswith(p) for p in allowed_prefixes):
            bad.append(f"dep={dep}")
        if "/opt/homebrew" in dep or "/usr/local" in dep or dep.startswith("@rpath"):
            bad.append(f"unpinned_dep={dep}")
    for rp in rpaths:
        if not rp.startswith("@loader_path"):
            bad.append(f"rpath={rp}")
    if bad:
        raise RuntimeError(f"Mach-O relocation check failed for {path}: {', '.join(bad)}")


def stage_qemu_bundle(
    out_dir: Path,
    qemu_bin: Path,
    entitlements: Path,
) -> dict[str, object]:
    if not qemu_bin.exists():
        raise FileNotFoundError(f"qemu-system-aarch64 not found at {qemu_bin}")
    if not entitlements.is_file():
        raise FileNotFoundError(f"entitlements plist not found at {entitlements}")

    qemu_real = qemu_bin.resolve()
    bin_dir = out_dir / "bin"
    lib_dir = out_dir / "lib"
    if out_dir.exists():
        shutil.rmtree(out_dir)
    bin_dir.mkdir(parents=True, exist_ok=True)
    lib_dir.mkdir(parents=True, exist_ok=True)

    staged_bin = bin_dir / "qemu-system-aarch64"
    shutil.copyfile(qemu_real, staged_bin)
    os.chmod(staged_bin, 0o755)

    # QEMU loads virtio-net-pci PCI option ROMs from ../share/qemu relative to bin/.
    share_dir = out_dir / "share" / "qemu"
    share_dir.mkdir(parents=True, exist_ok=True)
    share_candidates = [
        qemu_real.parent.parent / "share" / "qemu",
        Path("/opt/homebrew/share/qemu"),
    ]
    for rom_name in REQUIRED_ROM_FILES:
        rom_src = next((d / rom_name for d in share_candidates if (d / rom_name).is_file()), None)
        if rom_src is None:
            raise FileNotFoundError(
                f"Required QEMU ROM file {rom_name!r} not found in {share_candidates}"
            )
        rom_dst = share_dir / rom_name
        shutil.copyfile(rom_src.resolve(), rom_dst)
        os.chmod(rom_dst, 0o644)

    # Walk the transitive non-system dependency closure via BFS.
    lib_sources: dict[str, Path] = {}
    queue: list[tuple[Path, Path]] = [(staged_bin, qemu_real)]
    visited_names: set[str] = {"qemu-system-aarch64"}

    while queue:
        staged_path, src_real = queue.pop(0)
        _, deps, rpaths = read_macho_metadata(staged_path)
        for dep in deps:
            if is_system_dep(dep):
                continue
            dep_name = os.path.basename(dep)
            dep_real = resolve_dep_path(
                dep,
                src_real,
                rpaths,
                fallback_lib_dirs=[qemu_real.parent.parent / "lib", Path("/opt/homebrew/lib")],
            )
            if dep_name in lib_sources:
                if lib_sources[dep_name] != dep_real:
                    raise RuntimeError(
                        f"Conflicting dylib basename {dep_name}: {lib_sources[dep_name]} vs {dep_real}"
                    )
                continue
            lib_sources[dep_name] = dep_real
            dst_lib = lib_dir / dep_name
            shutil.copyfile(dep_real, dst_lib)
            os.chmod(dst_lib, 0o755)
            if dep_name not in visited_names:
                visited_names.add(dep_name)
                queue.append((dst_lib, dep_real))

    # Rewrite install names and clear non-relocatable rpaths, then codesign.
    all_targets: list[tuple[Path, bool, str]] = [(staged_bin, False, "qemu-system-aarch64")]
    for lib_name in sorted(lib_sources):
        all_targets.append((lib_dir / lib_name, True, lib_name))

    for target_path, is_dylib, self_name in all_targets:
        _, deps, rpaths = read_macho_metadata(target_path)
        new_id, changes, del_rpaths = plan_dylib_rewrites(
            deps,
            is_dylib=is_dylib,
            self_name=self_name,
            rpaths=rpaths,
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

    # Sign libraries first, then sign qemu-system-aarch64 with Hypervisor entitlement.
    for lib_name in sorted(lib_sources):
        lib_path = lib_dir / lib_name
        sp.run(["codesign", "-f", "-s", "-", str(lib_path)], check=True)
        sp.run(["codesign", "--verify", "--strict", str(lib_path)], check=True)

    sp.run(
        [
            "codesign",
            "-f",
            "-s",
            "-",
            "--entitlements",
            str(entitlements),
            str(staged_bin),
        ],
        check=True,
    )
    sp.run(["codesign", "--verify", "--strict", str(staged_bin)], check=True)

    # Verify zero symlinks and zero Homebrew / @rpath references anywhere under out_dir.
    for root, dirs, files in os.walk(out_dir, followlinks=False):
        for name in dirs + files:
            p = Path(root) / name
            if p.is_symlink():
                raise RuntimeError(f"Symlink prohibited in staged QEMU bundle: {p}")
    for target_path, _, _ in all_targets:
        assert_clean_macho(target_path)

    ver_out = sp.run(
        [str(staged_bin), "--version"],
        check=True,
        capture_output=True,
        text=True,
        env={"PATH": f"{bin_dir}:/usr/bin:/bin"},
    )
    return {
        "qemu_bin": str(staged_bin),
        "dylib_count": len(lib_sources),
        "dylibs": sorted(lib_sources),
        "version_line": ver_out.stdout.splitlines()[0] if ver_out.stdout else "",
    }


def main(argv: list[str] | None = None) -> int:
    repo_root = Path(__file__).resolve().parents[3]
    default_ent = repo_root / "SheepShaver/src/MacOSX/UnClassicHelper.entitlements"
    default_qemu = shutil.which("qemu-system-aarch64")

    ap = argparse.ArgumentParser(description="Stage relocatable QEMU bundle for UnClassic.")
    ap.add_argument("--out", required=True, type=Path, help="Destination qemu/ directory")
    ap.add_argument(
        "--qemu-bin",
        type=Path,
        default=Path(default_qemu) if default_qemu else None,
        help="Path to qemu-system-aarch64 binary",
    )
    ap.add_argument(
        "--entitlements",
        type=Path,
        default=default_ent,
        help="Entitlements plist granting com.apple.security.hypervisor",
    )
    args = ap.parse_args(argv)
    if args.qemu_bin is None:
        ap.error("qemu-system-aarch64 not found on PATH; pass --qemu-bin")

    info = stage_qemu_bundle(args.out, args.qemu_bin, args.entitlements)
    print(
        f"STAGED QEMU: {info['qemu_bin']} libs={info['dylib_count']} "
        f"version={info['version_line']!r}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
