#!/usr/bin/env python3
"""Product OS 9.3 create/install/restart/shutdown acceptance (live, opt-in).

Requires a ui-test silicon-sheep build for authenticated console ownership.
--existing must name a stopped source; the product must clone it. Offline tests
validate harness contracts only and never establish a live acceptance result.
"""
from __future__ import annotations

import argparse
from contextlib import ExitStack
import json
import os
from pathlib import Path
import tempfile
import time
from types import SimpleNamespace

import run_os93_guest_install as engine
import run_siliconsheep_install as apple
import run_newworld
from sse2e import fast_path, rpc, session, siliconsheep

require = engine.require
write_json = engine.write_json
UNIFIED_DISC = "SheepStation"


def contained(path, parent):
    resolved = Path(path).resolve(strict=True)
    require(resolved.is_relative_to(parent.resolve()) and resolved != parent.resolve(),
            f"path escapes private Library: {path}")
    return resolved


def verify_disc(disc):
    pin = json.loads((disc / "upgrade-disc-pin.json").read_text())
    image = contained(disc / pin["image_filename"], disc)
    catalog = contained(disc / "upgrade-disc.json", disc)
    require(engine.digest(image) == pin["image_sha256"]
            and engine.digest(catalog) == pin["catalog_sha256"]
            and json.loads(catalog.read_bytes())["media"]["image_sha256"] == pin["image_sha256"],
            "disc bundle pin mismatch")
    return image, catalog, pin


def create_request(iso, existing=None):
    return dict(name="OS 9.3 Product Acceptance", romPath="", romOverride="",
                ramMb=256, osTarget="macos922", machineTarget="newworld",
                machineCapability="enhanced", nativeNvram=True, systemDiskGib=4,
                diskMode="existing", diskSizeGb=0, diskPath=str(iso) if not existing else "",
                cdPath="", screen="win/800/600", targetDiskMode="existing" if existing else "create",
                targetDiskSizeGb=4, targetDiskPath=str(existing) if existing else "",
                confirmedFullCopy=bool(existing), os93Installer=str(iso), sheepssl="off")


class Product(siliconsheep.PackagedAcceptance):
    def __init__(self, *args, disc, **kwargs):
        super().__init__(*args, **kwargs)
        self.disc = disc

    def environment(self):
        # Ambient diagnostic flags cannot stand in for product staging or direct
        # state to a user's Library. Explicit launch overlays authorize observers.
        env = {k: v for k, v in os.environ.items() if not k.startswith("NS_")}
        # The host stages a run-specific companion in the process temp directory.
        env.update(TMPDIR=str(self.library.parent),
                   NS_SLOT_BINARY=str(self.emulator),
                   NS_UPGRADE_DISC_BUNDLE=str(self.disc),
                   NS_GUEST_TOOLS_BUNDLE=str(self.disc),
                   NS_SHEEPSSL_DIR=str(self.library.parent / "sheepssl"))
        return env


class OwnedLaunch:
    """Revalidate the product's exact VM/prefs owner before every RPC or UI action."""
    def __init__(self, home, proc, boot, partition):
        self.home, self.proc, self.boot = home, proc, boot
        self.pid, _ = apple.managed_emulator_lease(home)
        self.identity = SimpleNamespace(emulator_pid=self.pid, run_dir=boot.parent)
        self.stat = boot.stat()
        self.partition = partition

    def check(self):
        require(self.proc.poll() is None, "product launch exited")
        require(apple.managed_emulator_lease(self.home)[0] == self.pid, "product owner changed")
        now = self.boot.stat()
        require((now.st_dev, now.st_ino) == (self.stat.st_dev, self.stat.st_ino), "boot log replaced")

    def action(self, fn, **kwargs):
        self.check()
        return fn()

    def read_text(self, path):
        self.check()
        require(path == self.boot, "unexpected log")
        # Read the manifest first. A promotion between reads can otherwise
        # pair "checking" with a log sampled before the System volume report.
        profile = stored_profile(self.home.parent, self.home.name)
        text = path.read_text(errors="replace")
        verify_live_state(profile, text, self.partition)
        return text


def stored_profile(library, vm_id):
    raw = json.loads((library / "vms.json").read_bytes())
    profiles = raw["profiles"] if isinstance(raw, dict) else raw
    matches = [p for p in profiles if p["id"] == vm_id]
    require(len(matches) == 1, "missing or duplicate stored profile")
    return matches[0]


def setup_state(profile, expected):
    require(profile.get("os93_setup") == expected,
            f"expected setup {expected!r}, got {profile.get('os93_setup')!r}")


def camel(field):
    first, *rest = field.split("_")
    return first + "".join(word.title() for word in rest)


def verify_live_state(profile, text, partition):
    after = engine.split_restart(text)[2]
    reached = (engine.selected_target(after, partition) and engine.SYSTEM in after
               and engine.HD_SYSTEM in after.partition(engine.READY)[2].splitlines())
    if not reached:
        setup_state(profile, "pending")
    else:
        require(profile.get("os93_setup") in ("pending", "checking"),
                "setup cleared before actual clean shutdown")


def verify_receipts(home, profile, catalog, pin, *, include_app=True):
    packages = json.loads(catalog.read_bytes())["packages"]
    result = {}
    for package_id in ("org.sheepstation.os", "org.sheepstation.sheepbatchimage"):
        path = home / "sheeppkg-v2-installed" / (package_id + ".json")
        if not include_app and package_id == "org.sheepstation.sheepbatchimage":
            require(not path.exists(), "an unchecked app must not receive an installation receipt")
            continue
        entry, = [p for p in packages if p["package_id"] == package_id]
        receipt = json.loads(path.read_bytes())
        require(receipt["vmId"] == profile["id"] and receipt["diskName"] == Path(profile["system_disk"]).name
                and receipt["packageId"] == package_id and receipt["version"] == entry["version"]
                and receipt["imageSha256"] == pin["image_sha256"], "adopted receipt identity mismatch")
        expected = {p["install_path"]: p for p in entry["payloads"]}
        actual = {p["installPath"]: p for p in receipt["payloads"]}
        require(len(actual) == len(receipt["payloads"]) and actual.keys() == expected.keys(),
                "adopted payload set mismatch")
        for path, payload in expected.items():
            for field in ("data_fork_sha256", "resource_fork_sha256", "data_fork_bytes", "resource_fork_bytes"):
                require(actual[path][camel(field)] == payload[field], f"adopted receipt differs: {path} {field}")
            for field in ("file_type", "creator"):
                require(actual[path][camel(field)] == payload["finder_metadata"][field], "receipt Finder metadata mismatch")
        result[package_id] = receipt
    return result


def run(args):
    root = args.out.resolve()
    require(not root.exists(), "choose a new evidence directory")
    iso, disc = args.iso.resolve(strict=True), args.disc.resolve(strict=True)
    source = args.existing.resolve(strict=True) if args.existing else None
    image, catalog, pin = verify_disc(disc)
    source_hash = engine.digest(source) if source else None
    root.mkdir(parents=True)
    private = Path(tempfile.mkdtemp(prefix="os93-private-", dir=root))
    adapter = Product(args.package_binary, private / "Library", emulator=args.emulator, disc=disc)
    adapter.console_owner_pid = os.getpid()
    request = root / "create.json"
    write_json(request, create_request(iso, source))
    created = adapter.create(request)
    write_json(root / "created.json", created)
    profile = created["profile"]
    setup_state(profile, "pending")
    setup_state(stored_profile(adapter.library, profile["id"]), "pending")
    home = contained(adapter.library / profile["id"], adapter.library)
    target = contained(profile["system_disk"], home)
    require(source is None or not target.samefile(source), "product reused source disk")
    partition = engine.target_partition(target)
    if args.display:
        configured = adapter.set_graphics_adapter(profile["id"], args.display)
        require(configured.get("adapter") == args.display, "saved display selection changed")
        write_json(root / "display.json", configured)
    if args.shared_folder:
        folder = private / "Shared"
        folder.mkdir()
        adapter.set_shared_folder(profile["id"], folder)
    ui = root / "ui"
    ui.mkdir()
    overlays = {"NS_UI_DUMP_DIR": str(ui), "NS_UI_AUTH": "1", "NS_UI_FOREGROUND_SNAPSHOT": "1",
                "NS_INPUT_LOCKOUT": "1"}
    proc = adapter.launch(profile["id"], overlays)
    apple.ACTIVE_LAUNCHES.append((proc, home))
    reader = run_newworld.OutputReader(proc)
    try:
        boot = apple.wait_for_packaged_boot_log(home, proc, timeout=120)
        require(boot is not None, "missing product boot log")
        guard = OwnedLaunch(home, proc, boot, partition)
        guest = engine.Desktop(root, guard, proc, partition)
        guest.boot = boot
        guest.wait(engine.READY, 120)
        setup_state(adapter.profile(profile["id"])["profile"], "pending")
        with ExitStack() as stack:
            client = guard.action(lambda: rpc.RpcClient.connect(rpc.socket_path_from_log(guest.log()), timeout=10))
            stack.callback(client.close)
            guest.client = client
            console = guard.action(lambda: session.attach_console(client, expected_peer_pid=guard.pid, timeout=10))
            stack.callback(console.close)
            guest.console = session.LeaseBoundClient(guard, console)
            guest.wait("[DISK-CLASSIC] MOUNTED", 40)
            # Observe the actual product mount, never inject a companion path.
            mounted = guard.action(client.volume_list)
            candidates = [
                s for s in mounted.volumes
                if s.path and s.volume_name in (UNIFIED_DISC, engine.DISC)
            ]
            require(len(candidates) == 1, "expected one staged companion")
            status = candidates[0]
            staged = contained(status.path, private)
            require(staged.parent.name.startswith("os93-") and staged.parent.parent == private,
                    "staged disc outside the launch temporary directory")
            require(not staged.samefile(image) and engine.digest(staged) == pin["image_sha256"]
                    and status.read_only and status.mount_state == "mounted", "bad product companion staging")
            write_json(root / "staged.json", {"path": str(staged), "sha256": engine.digest(staged)})
            refused_snap = root / "refused-setup-snap"
            snap_reply = guard.action(lambda: rpc.rpc_save_snapshot(client, refused_snap))
            require(not snap_reply.get("ok"), f"snapshot save unexpectedly succeeded while RO .Disk attached: {snap_reply}")
            require(not (refused_snap / "manifest.json").exists(), "refused snapshot created manifest.json")
            name = guest.install_upgrade(staged, source is None, cancel_first=args.cancel_first,
                                         include_app=not args.without_app,
                                         gt_preinstall=args.gt_preinstall)
            deadline = time.monotonic() + 30
            while True:
                checking = adapter.profile(profile["id"])["profile"]
                if checking.get("os93_setup") == "checking" or time.monotonic() > deadline:
                    break
                time.sleep(.25)
            setup_state(checking, "checking")
            setup_state(stored_profile(adapter.library, profile["id"]), "checking")
            write_json(root / "checking.json", checking)
            guest.desktop(name, fresh=source is None)
            # Acceptance has no Tauri handle for auto-detach. Only detach the
            # authenticated path observed on this launch after the target boots.
            guest.eject(staged)
            if not args.without_app:
                guest.run_app(name)
            apple.stop_authentically(home, proc, boot_log=boot, owned_pid=lambda: guard.action(lambda: guard.pid))
        require(proc.wait(timeout=30) == 0, "product exited unsuccessfully")
        text = boot.read_text(errors="replace")
        (root / "boot.log").write_text(text)
        proof = engine.verify_boot(text, cold=False, partition=partition)
        final = adapter.profile(profile["id"])["profile"]
        setup_state(final, None)
        setup_state(stored_profile(adapter.library, profile["id"]), None)
        require(not final.get("stage_guest_tools_on_next_boot"),
                "unified two-disc OS 9.3 setup must complete in one Restart without second-boot ATAPI staging")
        write_json(root / "final.json", final)
        files = engine.verify_install(
            target,
            catalog,
            include_app=not args.without_app,
            gt_preinstalled=args.gt_preinstall,
        )
        require(files["partition"] == partition, "installed files are on a different partition")
        receipts = verify_receipts(home, final, catalog, pin, include_app=not args.without_app)
        if args.shared_folder:
            require(str(folder) in (home / "prefs").read_text(), "lost the saved Shared Folder")
        if source is None:
            patch = apple.installer_patch_receipt(boot, "completed")
            write_json(root / "apple-patch.json", patch)
            require(patch.get("verdict") == engine.install_patch_receipt.OK,
                    f"Apple installer patch verdict: {patch.get('verdict')} {patch.get('reasons')}")
        require(engine.digest(image) == pin["image_sha256"], "source companion changed")
        require(source is None or engine.digest(source) == source_hash, "import source changed")
        write_json(root / "result.json", dict(verdict="PASS", library=str(adapter.library), boot=proof,
                                              bootLogReceipts=fast_path.receipts(text, runner="os93-setup"),
                                              roDiskSnapshotRefusal=snap_reply,
                                              files=files, receipts=receipts))
        print(f"PASS product setup shutdown=clean dserr=clean evidence={root}")
    finally:
        if proc.poll() is None:
            apple.cleanup_active_launches()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for flag in ("package-binary", "emulator", "iso", "disc", "out"):
        parser.add_argument("--" + flag, type=Path, required=True)
    parser.add_argument("--existing", type=Path, help="stopped source image, copied by the product")
    parser.add_argument("--display", choices=("sheepstation", "default", "rage128"))
    parser.add_argument("--cancel-first", action="store_true", help="Cancel once, reopen and install")
    parser.add_argument("--without-app", action="store_true", help="Verify an OS-only installation")
    parser.add_argument("--gt-preinstall", action="store_true", help="Expect GT_PREINSTALLED=1 in SheepStation OS Receipt")
    parser.add_argument("--shared-folder", action="store_true", help="Keep a private Shared Folder configured")
    run(parser.parse_args())


if __name__ == "__main__":
    main()
