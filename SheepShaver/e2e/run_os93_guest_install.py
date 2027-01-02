#!/usr/bin/env python3
"""Exercise the two-disc Classic installer on a private target, then cold-boot it with empty and occupied optical drives."""
from __future__ import annotations

import argparse
from contextlib import contextmanager, ExitStack
import hashlib
import json
import os
import re
from pathlib import Path
import shutil
import signal
import subprocess
import sys
import time

from sse2e import failure_bundle, fast_path, install_patch_receipt, native_nvram, rpc, session, uidump, volumes
import run_siliconsheep_install as apple
from run_display_mode_matrix import STANDARD_DISPLAY_ENV
from run_newworld_922_coexistence import parse_dump_queues

from sheeplib import media, preformat
from sse2e.os93_guest_receipt import verify_install

CD = "Mac OS 9.2.2"
DISC = "SheepStation"
INSTALLER = "Install SheepStation OS 9.3"
ABOUT = "About SheepStation OS 9.3"
GT_PREINSTALL_LABEL = "Pre-install Guest Tools (Pointer, Hibernate, Webcam, Settings, Dock)"
READY = "[READY] desktop settled"
APPLE_EJECT = "[OS93] Apple CD eject drive=4 result=0"
GUEST_EJECT = "[ATAPI-MEDIA] guest-ejected"
SYSTEM = "[SYSV] osVersion=0x0922"
CD_SYSTEM = "[OS93] System file drive=4 generation=1"
HD_SYSTEM = "[OS93] System file drive=8 generation=2"
CD_PATH = "/pci/mac-io/ata-3/atapi-disk@1:8"


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def write_json(path, data):
    path.write_text(json.dumps(data, indent=2) + "\n")


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def split_restart(text):
    # Portable Macs acknowledge Restart through the PMU. Both controllers
    # must report a real guest reset followed by the same-process rebind.
    found = session._find_reset_unwind(text)
    return text.partition(found[1]) if found else (text, "", "")


def target_partition(target):
    # Read the private disk before launch. The Apple CD and an imported ATA
    # disk can both have their system volume at APM entry 8.
    info = media.inspect(target)
    require(info.ata_ready and info.partition_locked is False and info.partition_index,
            "expected a writable ATA target with an Apple_HFS partition")
    return info.partition_index


def hd_path(partition):
    return f"/pci/mac-io/ata-3/ata-disk@0:{partition}"


def redirects(text):
    return [line for line in text.splitlines() if line.startswith("[OF-BOOTDEV]") and " -> " in line]


def selected_cd(text):
    return f"/chosen bootpath '{CD_PATH}'" in text and not redirects(text)


def selected_target(text, partition):
    # The static /chosen path is logged before NVRAM is consulted. Require
    # the actual firmware choice, including the unit and the exact partition.
    choices = redirects(text)
    return (len(choices) == 1
            and choices[0].startswith("[OF-BOOTDEV] /chosen bootpath from NVRAM common boot-device='")
            and choices[0].endswith(f"' -> '{hd_path(partition)}'"))


def verify_boot(text, *, cold, partition, occupied=None):
    """A Finder on the CD or a second boot in a new emulator cannot stand in for Restart."""
    require(native_nvram.witness(text, "on")["ok"], "missing native NVRAM ownership")
    require("rom=v02.28" in text and SYSTEM in text and READY in text, "missing 9.2.2 boot")
    resets = session.reset_ack_count(text)
    require(resets == (0 if cold else 1), f"unexpected reset count {resets}")
    if cold:
        require(f"/chosen bootpath '{hd_path(partition)}'" in text
                and "[DISK-CLASSIC] MOUNTED" not in text, "missing standalone ATA boot")
        if occupied is not None:
            require(re.search(r"^\[ATAPI\] backend: " + re.escape(str(occupied)) +
                              r" \([1-9][0-9]* blocks x 2048 bytes", text, re.M),
                    "missing actual occupied ATAPI backend")
        else:
            require("[ATAPI] empty removable drive at device 1" in text and "[ATAPI] backend:" not in text,
                    "missing empty optical drive on unit 1")
        require(selected_target(text, partition), "wrong or missing NVRAM redirect to the target")
    else:
        before, boundary, after = split_restart(text)
        require(boundary and READY in before and SYSTEM in before and selected_cd(before),
                "missing CD boot or guest reset")
        require(session.NVRAM_RESTART_RETAINED_MARKER in after, "NVRAM owner lost on restart")
        require(session.RESTART_REBIND_MARKER in after, "machine did not restart in place")
        require(selected_target(after, partition),
                "firmware did not select the installed ATA partition")
        require(SYSTEM in after and READY in after, "new Finder did not start")
        require(CD_SYSTEM in before.partition(READY)[2].splitlines(),
                "missing running System on the Apple CD")
        require(HD_SYSTEM in after.partition(READY)[2].splitlines(),
                "missing running System on the installed hard disk")
        # A manual eject or a stale event from the installer cannot prove that
        # detaching this companion caused a guest-safe eject after HD startup.
        desktop = after.partition(HD_SYSTEM)[2]
        require(GUEST_EJECT in desktop and APPLE_EJECT in desktop.splitlines(),
                "missing automatic Apple CD eject after hard-disk Finder")
        # A healthy CD desktop alone says nothing about the installed system.
        for stage, segment in (("CD", before), ("hard disk", after)):
            require(failure_bundle.analyze_dserr(segment).status == "clean",
                    f"unhealthy or unmeasured guest on {stage}")
        require(session.powerdown_ack_count(after) == 1, "missing post-restart shutdown")
    require(session.powerdown_ack_count(text) == 1, "missing authentic shutdown")
    ds = failure_bundle.analyze_dserr(text)
    require(ds.status == "clean", f"unhealthy or unmeasured guest {ds.to_dict()}")
    return {"guest_resets": resets, "powerdowns": 1, "dserr": ds.to_dict(), "partition": partition}


class Desktop:
    def __init__(self, path, guard, proc, partition):
        self.path, self.guard, self.proc = path, guard, proc
        self.partition = partition
        self.ui = path / "ui"
        self.pid = guard.identity.emulator_pid
        self.boot = guard.identity.run_dir / "boot.log"

    def log(self):
        return self.guard.read_text(self.boot)

    def wait(self, marker, timeout, *, after=""):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            text = self.log()
            if marker in (text.partition(after)[2] if after else text):
                return text
            time.sleep(0.25)
        raise TimeoutError(f"did not see {marker!r} after {after!r}")

    def capture(self, name):
        self.console.capture(self.path / f"{name}.png")

    def snapshot(self):
        with uidump.foreground_snapshots():
            return self.guard.action(lambda: uidump.snapshot(self.ui, timeout=6))

    def finder(self):
        snap = self.snapshot()
        require(uidump.qualified_finder_owner(snap), "expected Finder\n" + snap.render())
        return snap

    def close_windows(self, target):
        allowed = (CD, DISC, target, "Applications (Mac OS 9)", "OS Upgrades")
        closing = None
        for _ in range(6):
            snap = self.finder()
            if uidump.finder_desktop_only(snap):
                return snap
            front = snap.front_window()
            at_desktop = front and front.role == "desktop" and front.title == "Desktop"
            if closing and at_desktop:
                return self._wait_for_closed_window(snap, closing)
            require(front and not at_desktop and front.visible and front.active
                    and not front.is_dialog and front.title in allowed
                    and all(w.title in allowed or (w.role == "desktop" and w.title == "Desktop")
                            for w in snap.windows),
                    "unexpected Finder window\n" + snap.render())
            self.console.key("super-w")
            closing = front
            time.sleep(0.6)
        raise RuntimeError("could not reach the Finder desktop")

    def _wait_for_closed_window(self, snap, closing):
        # Finder can activate Desktop before unlinking the hidden WindowRecord.
        # Only wait for the document we just closed. No more keys are safe here.
        for _ in range(8):
            front = snap.front_window()
            hidden = snap.find(visible=False)
            require(front and front.visible and front.active and front.role == "desktop"
                    and front.title == "Desktop" and len(snap.windows) == 2 and len(hidden) == 1
                    and not hidden[0].active and not hidden[0].is_dialog
                    and hidden[0].title == closing.title and closing._d.get("ptr")
                    and hidden[0]._d.get("ptr") == closing._d["ptr"],
                    "unexpected Finder window\n" + snap.render())
            time.sleep(0.25)
            snap = self.finder()
            if uidump.finder_desktop_only(snap):
                return snap
        raise RuntimeError("could not reach the Finder desktop\n" + snap.render())

    def open_item(self, name, parent=None, *, dialog=None):
        # Mac OS Install and our installer take keyboard ownership as they
        # launch. Send Open once, from an authenticated Finder window. Only
        # the caller's separate owner check authorizes input to the new app.
        with uidump.foreground_snapshots():
            return self.guard.action(lambda: uidump.finder_open_and_wait(
                self.console, self.ui, name, parent_title=parent, window_title=dialog,
                require_front_window=dialog is None, attempts=2, timeout=12,
                alive=lambda: self.proc.poll() is None))

    def install_apple(self, target=None):
        snap = self.finder()
        front = snap.front_window()
        if not front or front.title != CD:
            require(front and front.title in (CD, DISC), "installer CD not in front")
            if target is not None:
                self.close_windows(target)
                self.open_item(CD)
                snap = self.finder()
                front = snap.front_window()
        require(front and front.title == CD, "installer CD not in front")
        uidump.sync_guest_geometry(self.console, snap)
        self.guard.action(lambda: apple.finder_open_and_wait(
            self.console, self.ui, self.proc, "Mac OS Install", window_title="Install Macintosh Software"))
        self.capture("apple-welcome")
        result = self.guard.action(lambda: apple.drive_installer(
            self.console, self.ui, self.proc, self.path, timeout=900, emulator_pid=self.pid,
            boot_log=self.boot, read_boot_log=self.log))
        write_json(self.path / "apple.json", result)
        require(result.get("quitFinderUtc"), "Mac OS Install did not return to Finder")
        self.capture("apple-quit")

    def button(self, label, name, *, title=None, contains=None, kind="button", signature_hex="53533933"):
        deadline = time.monotonic() + 16
        while time.monotonic() < deadline:
            snap = self.snapshot()
            owner, win = snap.foreground_process, snap.front_window()
            if (owner and owner.signature_hex == signature_hex and owner.type_hex == "4150504c"
                    and win and (title is None or win.title == title)
                    and any(it.text == label and it.enabled for it in win.items)
                    and (contains is None or any(contains in it.text for it in win.items))):
                (self.path / f"{name}.txt").write_text(snap.render())
                self.capture(name)
                uidump.click_item(self.console, snap, win, text=label, type=kind)
                return
            time.sleep(0.3)
        raise RuntimeError(f"installer never offered {label}\n{snap.render()}")

    def open_setup_mode2(self):
        with uidump.foreground_snapshots():
            deadline = time.monotonic() + 16
            snap = None
            while time.monotonic() < deadline:
                cand = self.guard.action(lambda: uidump.snapshot(self.ui, timeout=6))
                front = cand.front_window()
                if uidump.qualified_finder_owner(cand) and front is not None and front.title == DISC:
                    snap = cand
                    break
                time.sleep(0.25)
            require(snap is not None, f"expected {DISC!r} window in front before opening SheepStation Setup")

            def _confirm_owner():
                check = uidump.retry_unavailable(self.ui, timeout=5)
                require(uidump.qualified_finder_owner(check), "keyboard owner left Finder before opening SheepStation Setup")

            self.guard.action(lambda: uidump.finder_open(
                self.console, "SheepStation Setup", before_open=_confirm_owner
            ))
        # Mode 2 in SheepStation Setup (creator NSGT = 0x4e534754) asks to launch Install SheepStation OS.
        self.button("Install OS 9.3...", "mode2-confirm", signature_hex="4e534754")

    def _assert_checkbox(self, label, *, checked, title=INSTALLER):
        deadline = time.monotonic() + 16
        while time.monotonic() < deadline:
            snap = self.snapshot()
            owner, win = snap.foreground_process, snap.front_window()
            if (owner and owner.signature_hex == "53533933" and owner.type_hex == "4150504c"
                    and win and win.title == title):
                matches = [it for it in win.items if it.text == label and it.type == "checkbox" and it.enabled]
                if matches:
                    require(bool(matches[0].value) is bool(checked),
                            f"expected checkbox {label!r} checked={checked}, got value={matches[0].value!r}")
                    return
            time.sleep(0.3)
        raise RuntimeError(f"installer never offered checkbox {label!r}\n{snap.render()}")

    def install_upgrade(self, image, fresh, *, cancel_first=False, include_app=True, gt_preinstall=False):
        text = self.wait("[DISK-CLASSIC] MOUNTED", 40)
        require(selected_cd(text), "setup did not start from the Apple CD on unit 1")
        status = self.guard.action(self.client.volume_list).by_path(str(image))
        require(status and status.read_only and status.mount_state == "mounted",
                "9.3 companion is not mounted read-only")
        _, vcbs = parse_dump_queues(self.log(), "post-mount")
        names = {v.drive: v.name for v in vcbs}
        require(names.get(4) == CD and names.get(status.drive) == DISC and 8 in names,
                f"incomplete CD, target and companion set {names}")
        target = names[8]
        print("Mounted", names, flush=True)
        self.capture("two-discs")
        if fresh:
            self.install_apple(target)
        self.close_windows(target)
        self.open_item(DISC)
        self.capture("companion")
        require(not session.reset_ack_count(self.log()), "unexpected restart before upgrade")
        self.open_setup_mode2()
        if cancel_first:
            self.button("Cancel", "cancel", title=INSTALLER, contains="One-way upgrade")
            deadline = time.monotonic() + 15
            while not uidump.qualified_finder_owner(self.snapshot()):
                require(time.monotonic() < deadline, "Cancel did not return to Finder")
                time.sleep(.25)
            self.close_windows(target)
            self.open_item(DISC)
            self.open_setup_mode2()
            require(not session.reset_ack_count(self.log()), "Cancel restarted the Mac")
        if not include_app:
            self.button("Also install SheepBatchImage", "uncheck-app", title=INSTALLER, kind="checkbox")
        if gt_preinstall:
            self._assert_checkbox(GT_PREINSTALL_LABEL, checked=True, title=INSTALLER)
        else:
            self.button(GT_PREINSTALL_LABEL, "uncheck-gt", title=INSTALLER, kind="checkbox")
            self._assert_checkbox(GT_PREINSTALL_LABEL, checked=False, title=INSTALLER)
        self.button("Install", "install", title=INSTALLER, contains="One-way upgrade")
        self.button("Restart", "restart")
        deadline = time.monotonic() + 30
        while not (marker := split_restart(self.log())[1]):
            if time.monotonic() >= deadline:
                raise TimeoutError("missing authentic guest reset")
            time.sleep(.25)
        self.restart_marker = marker
        print("Finder restarted this Mac", flush=True)
        # Take guest framebuffer samples for visual review. Only the new epoch's
        # firmware path, version, Finder and System volume can establish a successful boot.
        for n in range(28):
            if READY in split_restart(self.log())[2]:
                break
            self.capture(f"startup-{n:02}")
            time.sleep(0.6)
        text = self.wait(HD_SYSTEM, 65, after=self.restart_marker)
        require(selected_target(split_restart(text)[2], self.partition),
                "firmware did not select the installed ATA partition")
        return target

    def desktop(self, target, *, fresh=False):
        # The delayed startup item can first own the foreground well after
        # Finder READY. Allow the same positive handoff as Apple-only setup.
        self.guard.action(lambda: apple.quit_first_boot_assistant(
            self.console, self.ui, self.proc, self.boot, appearance_timeout=None,
            timeout=90, required=fresh))
        snap = self.close_windows(target)
        # Apple Menu Items can carry a two-byte script prefix in the menu record.
        require(any(it.enabled and it.text in (ABOUT, "\0\0" + ABOUT)
                    for menu in snap.menu_bar.menus if menu.role == "apple" for it in menu.items),
                "missing About SheepStation OS 9.3 in the Apple menu")
        write_json(self.path / "finder.json", snap.raw)
        self.capture("finder")

    def eject(self, image):
        # The Apple CD supplies the live System Folder until Restart. Never take
        # it away from the guest while Mac OS is running from it.
        if self.guard.action(self.client.volume_list).by_path(str(image)):
            status = self.guard.action(lambda: volumes.detach(self.client, str(image)))
            require(status.ok, f"could not eject the companion {status}")
        require(not self.guard.action(self.client.volume_list).by_path(str(image)),
                "companion still attached")
        self.wait(APPLE_EJECT, 20, after=self.restart_marker)
        self.wait(GUEST_EJECT, 20, after=self.restart_marker)
        self.capture("discs-ejected")

    def run_app(self, target):
        self.open_item(target)
        self.open_item("Applications (Mac OS 9)", target)
        self.open_item("SheepBatchImage", "Applications (Mac OS 9)")
        deadline = time.monotonic() + 25
        while time.monotonic() < deadline:
            snap = self.snapshot()
            owner, win = snap.foreground_process, snap.front_window()
            if (owner and owner.type_hex == "4150504c" and owner.signature_hex == "53624931"
                    and win and win.title.startswith("SheepBatchImage") and not snap.modal_active):
                self.capture("installed-app")
                self.console.key("super-q")
                time.sleep(2)
                self.close_windows(target)
                return
            time.sleep(0.4)
        raise RuntimeError("installed application did not open\n" + snap.render())


def boot_media(target, partition, *, iso=None, image=None, occupied=None):
    # --system places the prepared private disk at ATA0 even before Apple
    # installs a System Folder. --target would move that same disk to ATA1.
    args = ["--system", str(target)]
    if iso is not None:
        return args + ["--optical", str(iso)], dict(
            NS_OS93_STARTUP="installer", NS_M18_OFCI_BOOTPATH=CD_PATH,
            NS_M18_DISK_CLASSIC="1", NS_M18_DISK_CLASSIC_IMAGE=str(image),
            NS_M18_DISK_CLASSIC_RO="1", NS_M18_DISK_CLASSIC_DELAY="3")
    if occupied is not None:
        args += ["--optical", str(occupied)]
    return args, {"NS_M18_OFCI_BOOTPATH": hd_path(partition)}


@contextmanager
def boot(path, native, target, *, iso=None, image=None, occupied=None, display="sheepstation"):
    cold = iso is None
    label = "os93-proof-" + path.name
    ui = path / "ui"
    ui.mkdir(parents=True)
    env = {**STANDARD_DISPLAY_ENV, "NS_SHEEPSTATION_DISPLAY": "1",
           "NS_SHEEPSTATION_DISPLAY_ACCEL": "on", "NS_DYNAMIC_RESIZE": "1",
           "NS_MACHINE_CAPABILITY": "enhanced", "NS_UI_DUMP_DIR": str(ui),
           "NS_UI_FOREGROUND_SNAPSHOT": "1", "NS_UI_AUTH": "1", "NS_INPUT_LOCKOUT": "1",
           "NS_SDL_HIDE_WINDOW": "1", "NS_TIME_SCALE": "1", "NS_SHEEPSSL": "0"}
    partition = target_partition(target)
    media_args, startup = boot_media(target, partition, iso=iso, image=image, occupied=occupied)
    env.update(startup)
    if display == "rage128":
        env.update({key: "1" for key in STANDARD_DISPLAY_ENV
                    if key != "NS_EXPERIMENTAL_ATI_R100_IDENTITY"})
        env.update(NS_SHEEPSTATION_DISPLAY="0", NS_SHEEPSTATION_DISPLAY_ACCEL="off")
    session.apply_console_transport_env(env, "shm")
    args = [str(session.SHEEP), "boot", "--profile", "newworld-native-product-v0228",
            *media_args, "--timeout", "1200", "--label", label]
    for key, value in env.items():
        args += ["--env", key + "=" + value]
    for overlay in native.env:
        args += ["--env", overlay]
    args = session.mark_test_boot(args + ["--", "--", "--screen", "win/800/600", *native.trailing])
    write_json(path / "args.json", args)
    start, binary = int(time.time()), session.EMULATOR.resolve()
    with (path / "run.log").open("w") as log:
        child_env = {**os.environ, "NS_SLOT_BINARY": str(binary)}
        child_env.pop("NS_OS93_STARTUP", None)
        proc = subprocess.Popen(args, stdout=log, stderr=subprocess.STDOUT, pass_fds=native.pass_fds,
                                env=child_env, text=True)
        identity = session.wait_for_lifecycle_lease(
            proc, invocation_start=start, expected_binary=binary, expected_label=label, timeout=45)
        write_json(path / "lease.json", identity.to_dict())
        guard = session.LifecycleLeaseGuard(identity, proc.pid, start, binary, label)
        guest = Desktop(path, guard, proc, partition)
        try:
            with ExitStack() as stack:
                text = guest.wait(READY, 90)
                require(native_nvram.witness(text, "on")["ok"] and SYSTEM in text,
                        "expected the product OS and native NVRAM")
                sock = rpc.socket_path_from_log(text)
                client = guard.action(lambda: rpc.RpcClient.connect(sock, timeout=10))
                guest.client = client
                stack.callback(client.close)
                console = guard.action(lambda: session.attach_console(
                    client, expected_peer_pid=guest.pid, timeout=10))
                stack.callback(console.close)
                guest.console = session.LeaseBoundClient(guard, console)
                try:
                    yield guest
                except Exception:
                    if proc.poll() is None:
                        guest.capture("failure")
                    raise
        finally:
            if proc.poll() is None:
                guard.action(lambda: os.kill(guest.pid, signal.SIGUSR1), allow_clean_exit=True)
            rc = proc.wait(timeout=1210)
            for name in ("boot.log", "launch", "prefs"):
                shutil.copyfile(identity.run_dir / name, path / name)
        require(rc == 0, f"guest exited {rc}")
        text = (path / "boot.log").read_text(errors="replace")
        result = verify_boot(text, cold=cold, partition=partition, occupied=occupied)
        result["bootLogReceipts"] = fast_path.receipts(text, runner=label)
        result["nvram"] = native_nvram.store_witness(native)
        require(result["nvram"]["ok"], "missing valid NVRAM store")
        if (path / "apple.json").exists():
            ctx = install_patch_receipt.build_context(
                guest_release="922", copy_stage_outcome="completed",
                launch_text=(path / "launch").read_text(), environ=os.environ,
                packaged=False, runner="run_os93_guest_install")
            patch = install_patch_receipt.judge(text, ctx)
            write_json(path / "apple-patch.json", patch)
            require(patch["verdict"] == install_patch_receipt.OK, install_patch_receipt.summary(patch))
        write_json(path / "boot-proof.json", result)


def verify_files(path, target, catalog, *, include_app=True, gt_preinstalled=False):
    # Shutdown is authenticated by boot() before inspecting the stopped disk.
    # Neither a desktop nor a partial copy is sufficient for a lane PASS.
    result = verify_install(target, catalog, include_app=include_app, gt_preinstalled=gt_preinstalled)
    proof = json.loads((path / "boot-proof.json").read_text())
    require(result["partition"] == proof["partition"], "installed files are on a different partition")
    write_json(path / "files.json", result)
    print(f"{path.name} verdict=PASS shutdown=clean dserr={proof['dserr']['status']} "
          f"guest_resets={proof['guest_resets']} powerdowns={proof['powerdowns']}", flush=True)


def verify_cold_starts(root, native, target, iso, catalog, name, display, *, gt_preinstalled=False):
    for lane, optical in (("cold", None), ("occupied", iso)):
        with boot(root / lane, native, target, occupied=optical, display=display) as guest:
            guest.desktop(name)
            guest.run_app(name)
        verify_files(root / lane, target, catalog, gt_preinstalled=gt_preinstalled)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--iso", type=Path, required=True, help="universal Mac OS 9.2.2 CD")
    parser.add_argument("--disc", type=Path, required=True, help="experimental upgrade bundle directory")
    parser.add_argument("--out", type=Path, required=True, help="new directory for private evidence")
    parser.add_argument("--existing", type=Path, help="clone a stopped 9.2.2 image and skip Apple install")
    parser.add_argument("--display", choices=("sheepstation", "rage128"), default="sheepstation")
    parser.add_argument("--gt-preinstall", action="store_true", help="keep Pre-install Guest Tools checked")
    args = parser.parse_args()
    root = args.out.resolve()
    if not native_nvram.wrapped():
        require(not root.exists(), "choose a new evidence directory")
        return native_nvram.wrap(sys.argv[1:], Path(__file__).resolve(), root)
    native = native_nvram.launch_inputs("on")
    require(native.bundle == root / "vm.sheepvm", "unexpected NVRAM bundle")
    iso = args.iso.resolve(strict=True)
    disc = args.disc.resolve(strict=True)
    pin = json.loads((disc / "upgrade-disc-pin.json").read_text())
    catalog = disc / "upgrade-disc.json"
    image = (disc / pin["image_filename"]).resolve(strict=True)
    require(image.parent == disc and digest(image) == pin["image_sha256"]
            and digest(catalog) == pin["catalog_sha256"]
            and json.loads(catalog.read_bytes())["media"]["image_sha256"] == digest(image),
            "companion image and catalog do not match their build")
    target = root / "target.dsk"
    require(not target.exists(), "refusing to reuse a target")
    if args.existing:
        subprocess.run(["/bin/cp", "-c", str(args.existing.resolve(strict=True)), str(target)], check=True)
    else:
        preformat.build(iso, target, 4 * 1024**3)
    with boot(root / "install", native, target, iso=iso, image=image, display=args.display) as guest:
        name = guest.install_upgrade(image, not args.existing, gt_preinstall=args.gt_preinstall)
        guest.desktop(name, fresh=not args.existing)
        guest.eject(image)
    require(digest(image) == pin["image_sha256"], "companion changed")
    verify_files(root / "install", target, catalog, gt_preinstalled=args.gt_preinstall)
    verify_cold_starts(root, native, target, iso, catalog, name, args.display,
                       gt_preinstalled=args.gt_preinstall)
    print(f"PASS one guest restart, empty and occupied optical cold boots, installed app and files in {root}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
