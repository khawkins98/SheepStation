"""Stage a private Settings launcher from a trusted checkout and stopped build."""

import argparse
import os
from pathlib import Path
import shlex
import sys

if __name__ == "__main__":
    sys.path.insert(0, str(Path(__file__).resolve().parent))

import provision

ENGINE = Path(__file__).resolve().parents[3] / "src/Unix/SheepShaver"
SHEEP = Path(__file__).resolve().parents[2] / "sheep"

# Keep the normal app's preferences, WebKit and guest tools state separate.
# The Rust bridge independently clears its environment for workspace launch.
LAUNCHER = r"""#!/bin/zsh -f
set -eu
umask 077
cd -- "${0:A:h}"
engine=@ENGINE@
if [[ ! -x "$engine" || ! -x ./SheepStation || -L ./SheepStation || ! -d gui-home || -L gui-home ]]; then
    print -u2 'Check the original checkout and private installation folder.'
    exit 1
fi
print @INSTRUCTION@
print 'In Finder open Gallery > Linux Applications > Software Center.'
print 'Use test data only. Sharing gives every Linux app full access to the selected disk.'
print 'Save and quit apps, stop sharing, then choose Special > Shut Down in Finder.'
print 'Keep this Terminal window open until you quit SheepStation.'
exec /usr/bin/env -i HOME="$PWD/gui-home" CFFIXED_USER_HOME="$PWD/gui-home" \
    NS_SHEEPSSL_DIR="$PWD/gui-home/sheepssl" NS_UNCLASSIC_KIT="$PWD" \
    NS_SHEEP_CLI=@SHEEP@ NS_SLOT_BINARY="$engine" USER="$(/usr/bin/id -un)" LANG=en_US.UTF-8 \
    TMPDIR="${TMPDIR:-/tmp/}" PATH=/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin \
    ./SheepStation@ARGS@
"""


def write_launchers(destination):
    # Both entry points use the private library. Only the New Mac
    # assistant creates a normal Mac with a separate Linux runtime.
    for title, arguments, message in (
        ("New Mac", " --new-mac", "Choose your Mac OS 9.2.2 installer. Unclassic is selected on the next page after naming your Mac."),
        ("Unclassic Settings", "", "In SheepStation Settings, install or connect Unclassic, then open the separate workspace."),
    ):
        script = (
            LAUNCHER.replace("@ARGS@", arguments)
            .replace("@INSTRUCTION@", shlex.quote(message))
            .replace("@SHEEP@", shlex.quote(str(SHEEP)))
            .replace("@ENGINE@", shlex.quote(str(ENGINE)))
        )
        launcher = destination / (title + ".command")
        provision._publish(launcher, script.encode())
        launcher.chmod(0o700)


def prepare(
    source, destination, gui, system_sha256, *, boot=None, live=None, system=None
):
    provision._canonical(source)
    if not ENGINE.is_file() or not os.access(ENGINE, os.X_OK):
        raise ValueError("build the checkout's emulator first")
    # Pass a candidate to export without editing kit.json or changing the
    # identity of a workspace that Settings may already have registered.
    raw = None
    if boot is not None:
        site = source / "site.tar"
        digest, name = (
            provision._read(source / "site.pin", 4096).decode().split(maxsplit=1)
        )
        if name.rstrip("\n") != str(site):
            raise ValueError("expected one site.tar pin from this build")
        raw = provision._json(
            dict(
                boot=str(boot),
                live=str(live),
                system=str(system),
                site=str(site),
                sha256=digest,
                documents=True,
            )
        )

    provision._fresh(source, destination)
    provision.stage_gui(gui, destination)
    (destination / "gui-home").mkdir(mode=0o700)
    pin = provision.export(source, destination / "Media", system_sha256, raw=raw)
    provision._publish(destination / "install.sha256", (pin + "\n").encode())
    write_launchers(destination)
    return destination / "Unclassic Settings.command"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("source", "destination", "gui"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--system-sha256", required=True)
    parser.add_argument("--use-kit-json", action="store_true")
    for name in ("boot", "live", "system"):
        parser.add_argument("--" + name, type=Path)
    args = vars(parser.parse_args())
    use_record = args.pop("use_kit_json")
    if any((args[name] is None) != use_record for name in ("boot", "live", "system")):
        parser.error("choose --use-kit-json or supply --boot, --live and --system")
    try:
        print(prepare(**args))
    except (OSError, ValueError) as error:
        parser.exit(1, f"Could not prepare kit. {error}\n")


if __name__ == "__main__":
    os.umask(0o077)
    main()
