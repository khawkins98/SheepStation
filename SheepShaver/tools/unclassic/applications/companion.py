"""Private New Mac companion. SheepStation owns the Mac and retains stdin.

Only the inherited host kit and a random installation token locate the runtime.
The control reply is one line. The sole session reply is the Gallery's private
directory, after all Linux managers have acknowledged the same boot.
"""

import argparse
from contextlib import contextmanager, ExitStack
import os
from pathlib import Path
import secrets
import select
import signal
import shutil
import stat
import sys
import time

if __name__ == "__main__":
    sys.path.insert(0, str(Path(__file__).resolve().parent))

import catalog
import provision
import run
import trials
from store import Selection


def pin(kit):
    provision._canonical(kit)
    value = (
        provision._read(kit / "install.sha256", 65).decode("ascii").removesuffix("\n")
    )
    catalog._hex(value, provision.HEX)
    return value


def prerequisites():
    # A missing launcher dependency should be discovered while the user
    # can still opt out, not on the first boot after installing Mac OS.
    from PIL import Image  # noqa: F401

    if not all(
        shutil.which(name)
        for name in (
            "hformat",
            "hmkdir",
            "hcopy",
            "hls",
            "humount",
            "qemu-system-aarch64",
        )
    ):
        raise ValueError("missing UnClassic launch tools")


def install(kit):
    token = secrets.token_hex(16)
    with provision._locked(kit):
        directory = kit / "Macs"
        directory.mkdir(mode=0o700, exist_ok=True)
        with provision._locked(directory):
            provision.install(
                kit / "Media", directory / token, pin(kit), companion=True
            )
    return token


class MacOwner(run.Cancellation):
    """The host never writes data. EOF (or unexpected bytes) ends this session."""

    returncode = 0

    def __init__(self, pipe, reply):
        if not stat.S_ISFIFO(os.fstat(pipe).st_mode):
            raise ValueError("expected a host lifetime pipe")
        self.pipe = pipe
        self.reply = reply
        self.signal = 0
        self.starting = True

    def poll(self):
        return 0 if select.select([self.pipe], [], [], 0)[0] else None

    @property
    def signum(self):
        # Also notice an abandoned launch during the slow Alpine bootstrap.
        return self.signal or (
            signal.SIGTERM if self.starting and self.poll() is not None else 0
        )

    @signum.setter
    def signum(self, value):
        self.signal = value

    def ready(self, work):
        if self.signum:
            raise InterruptedError("Mac closed before companion startup")
        print(work, file=self.reply, flush=True)
        self.starting = False


def runtime(kit, build, root):
    # The host's independent manifest pin is authoritative, even if somebody
    # changed both a private helper and its local pins. Launch also hashes
    # the payloads under lock before handing any of them to the Linux VM.
    digest = pin(kit)
    if provision._read(build / "runtime.sha256", 64) != digest.encode():
        raise ValueError("runtime does not match this installer")
    files = provision._manifest(kit / "Media", digest)
    del files["system.dsk"]
    active = provision._active(root)
    inputs = provision._launch_inputs(build, root, active)
    for name in (*provision.ALPINE, "site.tar"):
        inputs[name] = (build / name, files[name]["sha256"])
    if inputs.keys() != files.keys():
        raise ValueError("unexpected runtime inventory")
    for name, (path, expected) in inputs.items():
        item = files[name]
        if (
            expected != item["sha256"]
            or provision._file(path, item["size"]) != item["size"]
        ):
            raise ValueError("runtime changed")
    base, _, apps = active
    return argparse.Namespace(
        action="companion",
        documents=True,
        expanded=all(name in files for name in provision.EXPANDED_PACKAGES),
        center=Selection(root, apps, base),
        build=build,
        state=build / "state",
        boot=build / "boot",
        live=build / "live.iso",
        repo=inputs["packages/base.tar"],
        site=inputs["site.tar"],
    )


@contextmanager
def runtime_locks(owner, *paths):
    # A quick restart can overtake teardown of the last session. Give
    # stop_linux its four-second TERM grace plus a little time to drain.
    # Retry only acquisition. Never replay a launch or hold a partial set.
    deadline = time.monotonic() + 6
    with ExitStack() as stack:
        while True:
            if owner.signum:
                raise InterruptedError("Mac closed before runtime admission")
            try:
                stack.enter_context(provision._locked(*paths))
                break
            except provision.InUse:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise
                select.select([owner.pipe], [], [], min(0.1, remaining))
        yield


def serve(kit, token, owner, *, runtime_dir=None):
    if os.environ.get("NS_BOOT_ADMITTED") not in ("shared", "exclusive"):
        raise ValueError("a host boot lease is required")
    catalog._hex(token, r"[a-f0-9]{32}")
    build = kit / "Macs" / token
    state = build / "state"
    root = state / ".uc-packages"
    with runtime_locks(owner, build, state, root):
        args = runtime(kit, build, root)
        args.runtime_dir = runtime_dir
        if owner.signum:
            return 130
        return trials.launch(args, root, args.repo[1], owner, owner=owner)


def main(argv, reply):
    prerequisites()
    match argv:
        case [directory, "probe"]:
            kit = Path(directory)
            with provision._locked(kit):
                provision.probe(kit / "Media", pin(kit))
            print("ready", file=reply)
        case [directory, "install"]:
            print(install(Path(directory)), file=reply)
        case [directory, "serve", token]:
            owner = MacOwner(sys.stdin.fileno(), reply)
            for sig in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
                signal.signal(sig, owner.request)
            return serve(Path(directory), token, owner)
        case [directory, "serve", token, "--runtime-dir", runtime_dir]:
            rt = Path(runtime_dir)
            provision._canonical(rt)
            owner = MacOwner(sys.stdin.fileno(), reply)
            for sig in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
                signal.signal(sig, owner.request)
            return serve(Path(directory), token, owner, runtime_dir=rt)
        case _:
            raise ValueError(
                "expected probe, install or serve TOKEN [--runtime-dir DIR]"
            )
    return 0


if __name__ == "__main__":
    os.umask(0o077)
    # Reserve the original stdout for the control reply. This also redirects
    # hfsutils and other child process diagnostics, unlike redirect_stdout.
    with os.fdopen(os.dup(1), "w") as reply:
        os.dup2(2, 1)
        sys.exit(main(sys.argv[1:], reply))
