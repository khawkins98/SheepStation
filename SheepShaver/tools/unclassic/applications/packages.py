"""Install curated Alpine apps into a private, offline Finder library."""

import argparse
import base64
import configparser
import json
import os
from pathlib import Path
import re
import tempfile

import catalog
import shared
import run
from alpine import stage

# Package -> slot, expected desktop identity. Neither Exec
# nor Icon ever supplies a command, argument or pathname.
APPS = {
    "firefox": ("W", "Firefox", "/usr/lib/firefox/firefox %u"),
    "galculator": ("C", "Galculator", "galculator"),
}


def receipt(name, plan, reply):
    _, label, command = APPS[name]
    versions = [
        m[1]
        for path in plan
        if (
            m := re.fullmatch(
                rf"(?:main|community)/aarch64/{name}-([0-9][A-Za-z0-9._+-]{{0,80}}-r[0-9]+)\.apk",
                path,
            )
        )
    ]
    blocks = re.findall(
        rb"^UC-BEGIN-" + name.encode() + rb"\n([a-zA-Z0-9+/=\n]+?)^UC-DONE$",
        reply,
        re.M,
    )
    if len(versions) != 1 or len(blocks) != 1 or len(blocks[0]) > 131072:
        raise ValueError("missing or ambiguous package identity")
    owner = f"/usr/share/applications/{name}.desktop is owned by {name}-{versions[0]}"
    if reply.splitlines().count(owner.encode()) != 1:
        raise ValueError(f"unverified {name} desktop owner")
    desktop = base64.b64decode(blocks[0].replace(b"\n", b""), validate=True)
    parser = configparser.ConfigParser(
        interpolation=None, delimiters=("=",), default_section=""
    )
    parser.optionxform = str
    parser.read_string(desktop.decode())
    entry = parser["Desktop Entry"]
    required = dict(Type="Application", Name=label, Exec=command, Icon=name)
    if (
        any(entry.get(k) != v for k, v in required.items())
        or any(
            entry.get(k, "false") != "false"
            for k in ("Hidden", "NoDisplay", "Terminal", "DBusActivatable")
        )
        or any(k in entry for k in ("OnlyShowIn", "NotShowIn", "TryExec", "Path"))
    ):
        raise ValueError("unexpected installed desktop entry")
    return versions[0]


def current(root):
    file = root / "active.json"
    if not file.exists():
        return {}, None
    data = json.loads(catalog._read(file, 4096))
    apps, digest = data["apps"], data["sha256"]
    if (
        not isinstance(apps, dict)
        or not apps.keys() <= APPS.keys()
        or not re.fullmatch("[a-f0-9]{64}", digest)
    ):
        raise ValueError("invalid package catalogue")
    for version in apps.values():
        if not re.fullmatch(r"[0-9][A-Za-z0-9._+-]{0,80}-r[0-9]+", version):
            raise ValueError("invalid package version")
    return apps, digest


def publish(root, apps, digest):
    data = json.dumps(dict(apps=apps, sha256=digest), sort_keys=True).encode()
    catalog._replace(root / "active.json", data, 0o600)


def selected(apps):
    return "".join(slot for name, (slot, *_) in APPS.items() if name in apps)


def install(args, root, previous, cancel):
    names = set(args.names) | previous.keys()
    args.applications = len(names) == 2
    args.browser = names == {"firefox"}
    args.mousepad = False
    with tempfile.TemporaryDirectory(dir=root) as scratch:
        work = Path(scratch)
        args.out = work / "verified.tar"
        digest, plan, reply = stage.stage(args, work, cancel, desktop_receipt=True)
        apps = {name: receipt(name, plan, reply) for name in names}
        if any(apps[name] != version for name, version in previous.items()):
            raise SystemExit(
                "Existing app version changed upstream. Remove it before upgrading."
            )
        shared.shortcuts(
            work,
            args.build,
            [args.out, digest],
            selected(apps),
            shared.build_pins(args.build),
        )
        if cancel.signum:
            raise SystemExit(128 + cancel.signum)
        with args.out.open("rb") as stream:
            os.fsync(stream.fileno())
        os.replace(args.out, root / (digest + ".tar"))
        directory = os.open(root, os.O_RDONLY | os.O_DIRECTORY)
        try:
            os.fsync(directory)
        finally:
            os.close(directory)
        publish(root, apps, digest)
        return apps


def main():
    os.umask(0o077)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--state", type=Path, required=True)
    for name in ("boot", "live", "build", "system"):
        parser.add_argument("--" + name, type=Path)
    parser.add_argument("--site", nargs=2)
    parser.add_argument(
        "--documents",
        action="store_true",
        help="run all four approved editors in a shared workspace",
    )
    parser.add_argument("--vnc", action="store_true")
    parser.add_argument("--connection", help=argparse.SUPPRESS)
    parser.add_argument("--workspace-id", help="require the registered workspace disk")
    parser.add_argument("--timeout", type=int)
    actions = parser.add_subparsers(dest="action", required=True)
    for action in ("install", "remove"):
        actions.add_parser(action).add_argument("names", nargs="+", choices=APPS)
    from mousepad.profiles import PROFILES

    launches = ("open", "shell", "center", "volumes", "library", "workspace")
    actions.add_parser("prepare").add_argument(
        "names", nargs="+", choices=(*PROFILES, "bash")
    )
    actions.add_parser("cache").add_argument("names", nargs="+", choices=PROFILES)
    for action in ("list", "discover", "cancel-trial", "cache-abiword", *launches):
        actions.add_parser(action)
    args = parser.parse_args()
    if args.documents and args.action != "workspace":
        parser.error("--documents requires workspace")
    # Killing an interactive workspace at the demonstration time limit
    # risks leaving a persistent HFS volume mid-write.
    if args.timeout is None:
        args.timeout = 0 if args.action == "workspace" and not args.vnc else 900
    if args.action in ("install", "prepare", "cache", "cache-abiword", *launches):
        if not args.boot or not args.live or not args.build:
            parser.error("--boot, --live and --build required")
        if args.action in launches and not (args.build and args.system and args.site):
            parser.error("--build, --system and --site required")
        cancel = run.admission(gui=args.action in launches and not args.vnc)
    with catalog._locked(
        args.state,
        packages=True,
        write=args.action not in ("list", "discover", "open", "shell"),
    ) as root:
        apps, digest = current(root)
        if args.action == "discover":
            import trials

            if digest:
                for name, entry in trials.discoveries(
                    trials.approved(root, digest)
                ).items():
                    print(name, entry.label, entry.desktop_id)
            return
        if args.action in ("prepare", "cache", "cancel-trial", "cache-abiword"):
            if set(apps) != set(APPS):
                parser.error("install both featured apps first")
            if args.action == "cancel-trial":
                catalog._replace(root / ("next-" + digest), b"F", 0o600)
                return
            import trials

            if args.action in ("cache", "cache-abiword"):
                names = ["abiword"] if args.action == "cache-abiword" else args.names
                for name in dict.fromkeys(names):
                    trials.cache_install(args, root, digest, cancel, name)
                return
            for name in dict.fromkeys(args.names):
                trials.prepare(args, root, digest, name, cancel)
            return
        if args.action == "install":
            # Reinstall is a local no-op only for an intact archive. A new
            # resolution still cannot upgrade any currently selected app.
            archive = root / (digest + ".tar") if digest else None
            if (
                not set(args.names) <= apps.keys()
                or not archive.is_file()
                or shared.digest(archive) != digest
            ):
                apps = install(args, root, apps, cancel)
        elif args.action == "remove" and apps:
            apps = {k: v for k, v in apps.items() if k not in args.names}
            publish(root, apps, digest)
        elif args.action in launches:
            if not apps:
                parser.error("install an application first")
            args.repo = [root / (digest + ".tar"), digest]
            args.site[0] = Path(args.site[0])
            if args.action in ("center", "volumes", "library", "workspace"):
                args.volumes = args.action == "volumes"
                from store import Selection

                args.center = Selection(root, apps, digest)
                if args.action in ("library", "workspace"):
                    import trials

                    if args.action == "workspace":
                        from workspace import in_use

                        with in_use(root):
                            if args.connection is not None:
                                from connection import admitted

                                if not admitted(args.build, args.connection):
                                    return
                            return trials.launch(args, root, digest, cancel)
                    return trials.launch(args, root, digest, cancel)
                return shared.launch(args, cancel, args.center.slots)
            return shared.launch(
                args, cancel, selected(apps) + ("T" if args.action == "shell" else "")
            )
        for name in sorted(apps):
            print(name, apps[name])


if __name__ == "__main__":
    raise SystemExit(main())
