"""#3741: every e2e launch is marked as a test boot; hands-on launches are not touched here."""
import re
from pathlib import Path

import pytest

from sse2e.harness_boot import TEST_BOOT_ARG, mark_test_boot

E2E = Path(__file__).resolve().parents[1]


@pytest.mark.parametrize(("command", "expected"), [
    (["/r/tools/sheep", "boot", "--profile", "p"],
     ["/r/tools/sheep", "boot", "--profile", "p", "--", TEST_BOOT_ARG]),
    (["/r/tools/sheep", "boot", "--profile", "p", "--", "--prefs", "x"],
     ["/r/tools/sheep", "boot", "--profile", "p", "--", TEST_BOOT_ARG, "--prefs", "x"]),
    (["/r/tools/sheep", "boot", "--profile", "p", "--", "--", "--mousebus", "adb"],
     ["/r/tools/sheep", "boot", "--profile", "p", "--", TEST_BOOT_ARG, "--", "--mousebus", "adb"]),
    (["/r/tools/ss-slot-boot.sh", "--profile", "p"],
     ["/r/tools/ss-slot-boot.sh", "--profile", "p", TEST_BOOT_ARG]),
    (["/r/tools/ss-slot-boot.sh", "--profile", "p", "--", "--nvram-x", "3"],
     ["/r/tools/ss-slot-boot.sh", "--profile", "p", TEST_BOOT_ARG, "--", "--nvram-x", "3"]),
    # A lock/lease prefix that ends in `--` before the launcher is left alone.
    (["/r/tools/ns-boot-lock.sh", "shared", "--", "/r/tools/sheep", "boot", "--profile", "p"],
     ["/r/tools/ns-boot-lock.sh", "shared", "--", "/r/tools/sheep", "boot", "--profile", "p",
      "--", TEST_BOOT_ARG]),
    # bash + ns-boot-lock.sh prefix with sheep boot wrapper options (--prefs ...) and trailing args.
    (["bash", "/r/tools/ns-boot-lock.sh", "shared", "--purpose", "p", "--",
      "/r/tools/sheep", "boot", "--profile", "p", "--", "--prefs", "x"],
     ["bash", "/r/tools/ns-boot-lock.sh", "shared", "--purpose", "p", "--",
      "/r/tools/sheep", "boot", "--profile", "p", "--", TEST_BOOT_ARG, "--prefs", "x"]),
    (["bash", "/r/tools/ns-boot-lock.sh", "shared", "--purpose", "p", "--",
      "/r/tools/sheep", "boot", "--profile", "p", "--", "--prefs", "x", "--", "--nvram-x", "3"],
     ["bash", "/r/tools/ns-boot-lock.sh", "shared", "--purpose", "p", "--",
      "/r/tools/sheep", "boot", "--profile", "p", "--", TEST_BOOT_ARG, "--prefs", "x",
      "--", "--nvram-x", "3"]),
    # A selection query launches nothing.
    (["/r/tools/sheep", "boot", "--system", "d", "--dry-run"],
     ["/r/tools/sheep", "boot", "--system", "d", "--dry-run"]),
])
def test_mark_test_boot_places_the_flag_in_the_slot_wrapper_segment(command, expected):
    assert mark_test_boot(command) == expected
    assert mark_test_boot(expected) == expected, "idempotent"


def test_mark_test_boot_refuses_a_command_it_cannot_mark():
    with pytest.raises(ValueError):
        mark_test_boot(["/r/tools/sheep", "reap"])
    with pytest.raises(ValueError):
        mark_test_boot(["/usr/bin/true"])


# A launch construction: `sheep` followed by "boot" (same line or next), or ss-slot-boot.sh /
# its SLOT_BOOT/BOOT constant opening an argv list. Comments and docstrings that merely name
# the wrapper do not match, because they are not followed by a list element.
_LAUNCH = re.compile(
    r"(?:(?:SHEEP|sheep)\)|tools/sheep\"\)|tools\" / \"sheep\"\))\s*,\s*\"boot\"\s*,(?!\s*\"--system\", str\(disk\), \"--dry-run\")"
    r"|\[\s*str\(\s*(?:SLOT_BOOT|BOOT)\s*\)\s*,"
    r"|^\s*\"boot\",\s*$", re.M)


KNOWN_LAUNCHERS = {
    "session.py", "run_newworld.py", "run_ati_video.py", "run_disk_repair.py",
    "run_input_at_failure.py", "run_hle_disk.py", "run_installed_target_check.py",
    "run_newclassic_volumes.py", "run_newworld_922_coexistence.py",
    "run_newworld_persistence.py", "run_pointer_transport.py",
    "run_newworld_restart.py", "run_native_atapi_install.py", "run_newworld_virtual_memory.py",
    "run_volume_rust_client.py", "run_writable_volumes.py", "hilite.py",
}


def test_every_e2e_launch_site_marks_a_test_boot():
    """A new runner that boots through sheep/ss-slot-boot must pass --test-boot (#3741).

    Without it the run silently shares the host pasteboard with the person at the Mac and with
    other lanes (#561). SheepStation-launched lanes go through the app and are exempt there.
    """
    missing, launchers = [], set()
    for path in sorted([*E2E.glob("*.py"), *(E2E / "sse2e").glob("*.py")]):
        if path.name == "harness_boot.py":
            continue
        text = path.read_text(encoding="utf-8")
        if _LAUNCH.search(text):
            launchers.add(path.name)
            # The import line alone does not count: the flag has to reach an argv.
            body = "\n".join(line for line in text.splitlines()
                             if not line.startswith("from sse2e.harness_boot import"))
            if "mark_test_boot(" not in body and "TEST_BOOT_ARG" not in body:
                missing.append(path.name)
    assert missing == []
    # In-band control: the scan must actually recognise the known launch shapes, or an
    # empty `missing` would only mean the pattern stopped matching.
    assert KNOWN_LAUNCHERS <= launchers, sorted(KNOWN_LAUNCHERS - launchers)
