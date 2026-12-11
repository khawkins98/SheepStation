import json

import pytest
from PIL import Image, ImageDraw

import run_siliconsheep_install as installer
from sse2e import siliconsheep


def test_parse_events_ignores_launcher_output_and_partial_json():
    text = "\n".join([
        "ss-slot-boot: acquired slot0",
        json.dumps({"event": "launched", "id": "fresh", "vncPort": 5900}),
        '{"event":',
        json.dumps({"event": "restarted", "id": "fresh"}),
    ])
    assert siliconsheep.parse_events(text) == [
        {"event": "launched", "id": "fresh", "vncPort": 5900},
        {"event": "restarted", "id": "fresh"},
    ]


def test_command_always_carries_explicit_isolated_library(tmp_path):
    binary = tmp_path / "SheepStation"
    emulator = tmp_path / "SheepShaver"
    binary.write_text("")
    emulator.write_text("")
    library = tmp_path / "isolated-vms"
    adapter = siliconsheep.PackagedAcceptance(binary, library, emulator=emulator)
    assert adapter.command("profile", "--id", "fresh") == [
        str(binary.resolve()), "--acceptance", "profile",
        "--library", str(library.resolve()), "--id", "fresh",
    ]
    assert adapter.command(
        "set-shared-folder", "--id", "fresh", "--path", "/tmp/shared",
    ) == [
        str(binary.resolve()), "--acceptance", "set-shared-folder",
        "--library", str(library.resolve()), "--id", "fresh",
        "--path", "/tmp/shared",
    ]
    assert adapter.command("set-sheepssl", "--id", "fresh", "--choice", "off") == [
        str(binary.resolve()), "--acceptance", "set-sheepssl",
        "--library", str(library.resolve()), "--id", "fresh",
        "--choice", "off",
    ]
    assert adapter.command("insert-guest-tools", "--id", "fresh") == [
        str(binary.resolve()), "--acceptance", "insert-guest-tools",
        "--library", str(library.resolve()), "--id", "fresh",
    ]
    assert adapter.environment()["NS_SHEEPSSL_DIR"] == str(library.resolve().parent / "sheepssl")


class _FakeProc:
    def poll(self):
        return None


class _FakeVnc:
    def __init__(self, restored_image: Image.Image):
        self._img = restored_image

    def move(self, _x: int, _y: int, settle: float = 0.0):
        return None

    def capture(self, output: str):
        self._img.save(output)


@pytest.mark.parametrize(
    "icon_rect",
    [
        (430, 93, 498, 137),   # column 2, row 2 (measured on 640x480 combined VM)
        (430, 150, 498, 194),  # column 2, row 3 (previous fixed slot)
    ],
)
def test_combined_optical_icon_box_accepts_column2_row2_and_row3(tmp_path, icon_rect):
    empty_img = Image.new("RGB", (640, 480), (102, 102, 153))
    mounted_img = empty_img.copy()
    ImageDraw.Draw(mounted_img).rectangle(icon_rect, fill=(235, 235, 235))
    empty = tmp_path / "empty.png"
    mounted = tmp_path / "mounted.png"
    ejected = tmp_path / "ejected.png"
    empty_img.save(empty)
    mounted_img.save(mounted)

    restoration = installer.wait_for_guest_desktop_restoration(
        _FakeVnc(empty_img), ejected, empty, mounted, _FakeProc(),
        timeout=5.0, box=installer.COMBINED_OPTICAL_ICON_BOX,
    )
    assert restoration >= 0.99


def test_combined_optical_icon_box_excludes_column1_fixed_disk_icons(tmp_path):
    assert installer.COMBINED_OPTICAL_ICON_BOX[2] < 560
    empty_img = Image.new("RGB", (640, 480), (102, 102, 153))
    col1_only = empty_img.copy()
    ImageDraw.Draw(col1_only).rectangle((560, 90, 625, 210), fill=(235, 235, 235))
    empty = tmp_path / "empty.png"
    mounted = tmp_path / "col1.png"
    ejected = tmp_path / "ejected.png"
    empty_img.save(empty)
    col1_only.save(mounted)

    with pytest.raises(siliconsheep.AcceptanceError, match="did not change the measured guest desktop"):
        installer.wait_for_guest_desktop_restoration(
            _FakeVnc(empty_img), ejected, empty, mounted, _FakeProc(),
            timeout=5.0, box=installer.COMBINED_OPTICAL_ICON_BOX,
        )


def test_packaged_rpc_socket_requires_exactly_one_listener():
    # #29: the packaged console attaches only to the one RPC endpoint this run announced.
    line = "[RPC] C2.0 server listening at /tmp/ss-rpc/slot0.sock"
    assert installer.packaged_rpc_socket(f"boot\n{line}\n[SYSV] osVersion=0x0922\n") == \
        installer.Path("/tmp/ss-rpc/slot0.sock")
    assert installer.packaged_rpc_socket("boot\n[SYSV] osVersion=0x0922\n") is None
    assert installer.packaged_rpc_socket(f"{line}\n{line.replace('slot0', 'slot1')}\n") is None


def test_packaged_launch_names_console_owner_only_when_asked(tmp_path):
    binary = tmp_path / "SheepStation"
    emulator = tmp_path / "SheepShaver"
    binary.write_text("")
    emulator.write_text("")
    seen = []

    def launcher(cmd, **_kwargs):
        seen.append(cmd)
        return object()

    adapter = siliconsheep.PackagedAcceptance(binary, tmp_path / "VMs", emulator=emulator)
    adapter.launch("vm", {"A": "1"}, launcher=launcher)
    assert "--console-owner-pid" not in seen[-1]
    adapter.console_owner_pid = 4242
    adapter.launch("vm", {"A": "1"}, launcher=launcher)
    assert seen[-1][-2:] == ["--console-owner-pid", "4242"]
    assert seen[-1][seen[-1].index("--env") + 1] == "A=1"
