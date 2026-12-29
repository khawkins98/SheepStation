"""Offline unit tests for sse2e/driver.py (UiDriver) and four-layer import invariants (#3537)."""
from __future__ import annotations

import ast
import json
from importlib.util import resolve_name
from pathlib import Path
from types import SimpleNamespace

import pytest
from PIL import Image, ImageDraw

from sse2e import driver as driver_mod, guards, ocr, session as session_mod, uidump, vnc as vnc_mod

E2E_DIR = Path(__file__).resolve().parents[1]
SSE2E_DIR = E2E_DIR / "sse2e"


class _FakeClock:
    def __init__(self, start: float = 0.0) -> None:
        self.now = start

    def __call__(self) -> float:
        return self.now

    def sleep(self, seconds: float) -> None:
        self.now += max(0.0, seconds)


class _FakeSession:
    def __init__(
        self,
        *,
        snapshots=None,
        log_text: str = "",
        alive: bool = True,
        lease_ok: bool = True,
        artifacts_dir: Path | None = None,
    ) -> None:
        self._snapshots = list(snapshots or [])
        self._snap_idx = 0
        self._log_text = log_text
        self._alive = alive
        self.lease_ok = lease_ok
        self.artifacts_dir = artifacts_dir
        self.profile = "newworld-e2e"
        self.verify_calls = 0
        self.action_calls = 0
        self.lease_identity = {
            "emu_pid": 4321,
            "start": "1732946400",
            "rundir": "/tmp/ss-slot-1/runs/r1",
            "wrapper_pid": 4320,
            "label": "slot-1",
            "valid": True,
        }

    def verify(self, *, require_live: bool = True) -> None:
        del require_live
        self.verify_calls += 1
        if not self.lease_ok:
            raise session_mod.LifecycleLeaseExited("emulator exited")

    def action(self, cb):
        self.action_calls += 1
        self.verify()
        out = cb()
        self.verify()
        return out

    def snapshot(self, timeout: float = 5.0) -> uidump.Snapshot:
        del timeout

        def _get():
            if not self._snapshots:
                raise TimeoutError("no scripted snapshots")
            idx = min(self._snap_idx, len(self._snapshots) - 1)
            self._snap_idx += 1
            item = self._snapshots[idx]
            if isinstance(item, BaseException):
                raise item
            return item

        return self.action(_get)

    def log_text(self) -> str:
        return self._log_text

    def is_running(self) -> bool:
        return self._alive


class _FakeVnc:
    def __init__(self, *, canvas_size: tuple[int, int] = (640, 480), frame_drawer=None) -> None:
        self._client = SimpleNamespace(
            protocol=SimpleNamespace(width=canvas_size[0], height=canvas_size[1])
        )
        self._guest_geometry: tuple[int, int] | None = None
        self.events: list[tuple] = []
        self.frame_drawer = frame_drawer
        self.joined_capture_enabled = False

    def set_guest_geometry(self, width, height) -> None:
        self._guest_geometry = (int(width), int(height)) if width and height else None

    def canvas_point(self, x: int, y: int) -> tuple[int, int]:
        if self._guest_geometry is None:
            return x, y
        gw, gh = self._guest_geometry
        cw = self._client.protocol.width
        ch = self._client.protocol.height
        if (cw, ch) == (gw, gh):
            return x, y
        return (
            vnc_mod.map_display_axis(x, gw, cw),
            vnc_mod.map_display_axis(y, gh, ch),
        )

    def click(self, x: int, y: int, settle: float = 0.2) -> None:
        cx, cy = self.canvas_point(x, y)
        self.events.append(("click", x, y, cx, cy, settle))

    def click_when_converged(self, x: int, y: int, settle: float = 3.0) -> None:
        cx, cy = self.canvas_point(x, y)
        self.events.append(("click_converged", x, y, cx, cy, settle))

    def type_text(self, text: str, delay: float = 0.0) -> None:
        self.events.append(("type_text", text, delay))

    def key(self, name: str) -> None:
        self.events.append(("key", name))

    def capture(self, path: str) -> None:
        self.events.append(("capture", path))
        w = self._client.protocol.width
        h = self._client.protocol.height
        img = Image.new("RGB", (w, h), (221, 221, 221))
        if self.frame_drawer is not None:
            self.frame_drawer(img)
        img.save(path)


def _desktop_snapshot(*, width: int = 640, height: int = 480, extra_windows=(), dserr="0000") -> uidump.Snapshot:
    windows = [
        {
            "index": 0,
            "title": "Desktop",
            "windowClass": "document",
            "isDialog": False,
            "active": not extra_windows,
            "visible": True,
            "collapsed": False,
            "role": "desktop",
            "contentBounds": {"left": 0, "top": 20, "right": width, "bottom": height},
            "structBounds": {"left": 0, "top": 20, "right": width, "bottom": height},
            "items": [],
        }
    ]
    windows.extend(extra_windows)
    return uidump.Snapshot({
        "schemaVersion": 1,
        "backend": "A",
        "nonce": "s1",
        "ticks": 100,
        "sysVersion": "9.2.2",
        "screen": {"width": width, "height": height, "depth": 32},
        "dserrCode": {
            "address": "0x00000af0",
            "source": "typed guest READ2",
            "view": "guest-low-memory",
            "status": "readable",
            "valueHex": dserr,
        },
        "modalActive": False,
        "frontWindowIsDialogRecord": False,
        "frontWindowIndex": len(windows) - 1,
        "windows": windows,
    })


# ARCHITECTURE.md §1. Classify each new source before accepting its imports.
LAYERS = {
    1: (
        "__init__ _rpc_schema adb_tail altivec_census app_data_isolation audio_receipt bench_export bootvol classic_ui_visual config console_frame disk "
        "disk_probe expected_failure fast_path finder_memory finder_presentation finder_visual flush_wake "
        "guest_clock guest_ie_homepage guest_software_update harness harness_boot hfs_extract hfs_replace host_pasteboard hfs_catalog hle_disk hle_span imagecmp "
        "input_consumer_evidence install_ownership install_patch_receipt install_stall jit_native_map "
        "launch_custody layout_fidelity library_manifest makefile_text memory_navigation_evidence "
        "media_preflight modal_alert modifier_fidelity mountseq native_nvram native_phase_map newworld "
        "nvram_storage observe offline_guard persistence phase_attempt phase_profile ports "
        "process_census q1a_review_handshake qemu_key_client qemu_simpletrace_evidence "
        "qemu_ui qmp_frame_evidence repair rpc runner rust_witness session sfx_capsule shutdown_wait "
        "siliconsheep system_alert uidump visual_evidence vm_policy vnc volumes wp3_phase "
    ).split(),
    2: (
        "failure_bundle finder_shadow guards hilite install_evidence waits work_count "
    ).split(),
    3: (
        "app_ui drive driver file_dialog finder inspect_ui install_lifecycle menus ocr "
    ).split(),
    4: (
        "app_runner install_stages journey nvram_app nvram_golden nvram_lane nvram_reset_lane "
        "photoshop_evidence photoshop_finder photoshop_workload probe_launch scenario workload "
    ).split(),
}

# Exact shipped exceptions. Comments identify the facility consumed at each edge.
EXCEPTIONS = {
    ("app_runner", "journey"),  # Runs the typed journey and consumes its result.
    ("__init__", "offline_guard"),  # Installs offline guard at package initialization.
    ("console_frame", "_rpc_schema"),  # Generated SHM ConsoleFrameHeader constants.
    ("rpc", "_rpc_schema"),  # Generated RPC wire/method constants and tier specs.
    ("rpc", "uidump"),  # RpcUnavailableError inherits SnapshotUnavailable for UiDriver compatibility.
    ("session", "_rpc_schema"),  # Uses generated METHOD_UI_SNAPSHOT.
    ("volumes", "_rpc_schema"),  # Uses generated METHOD_OPTICAL_* and METHOD_VOLUME_*.
    ("session", "harness_boot"),  # SlotRunner passes TEST_BOOT_ARG (#3741 clipboard default).
    ("classic_ui_visual", "finder_visual"),  # Uses _find_windows.
    ("classic_ui_visual", "qemu_ui"),  # Uses QmpError, decode_frame, read_frame_blob.
    ("driver", "ocr"),  # Uses read.
    ("fast_path", "session"),  # SlotRunner annotation under TYPE_CHECKING in journey_receipts.
    ("guards", "failure_bundle"),  # Uses DSERR_NAMES, FailureBundle, analyze_dserr.
    ("harness", "config"),  # Uses require_asset, resolve_assets.
    ("harness", "runner"),  # Uses binary_build_info, gui_session_ok, is_configured.
    ("hilite", "nvram_lane"),  # Wraps VNC input with GuardedVnc.
    ("install_ownership", "library_manifest"),  # Identifies the claimed disk by VM ID.
    ("install_ownership", "session"),  # Binds process custody to the lifecycle lease.
    ("install_ownership", "siliconsheep"),  # Claims a packaged installation via PackagedAcceptance.
    ("launch_custody", "__init__"),  # Worker imports the package to install the offline guard.
    ("install_patch_receipt", "install_stall"),  # Uses FIX_APPLIED_STATUSES, FIX_STATUSES, ISSUE_REF.
    ("layout_fidelity", "bootvol"),  # Uses HfsVolume, identify_block0.
    ("memory_navigation_evidence", "qemu_ui"),  # Uses decode_frame, read_frame_blob.
    ("modal_alert", "uidump"),  # Uses Snapshot, snapshot, sync_guest_geometry.
    ("mountseq", "bootvol"),  # Uses HfsVolume, parse_boot_block.
    ("native_nvram", "nvram_lane"),  # Uses handoff.
    ("native_nvram", "nvram_storage"),  # Uses inspect.
    ("newworld", "imagecmp"),  # Uses phash_masked.
    ("nvram_app", "nvram_lane"),  # Uses Monitor.
    ("nvram_app", "nvram_reset_lane"),  # Uses worker.
    ("nvram_reset_lane", "nvram_app"),  # Uses AppRun, app_refusal, app_result_judge.
    ("nvram_reset_lane", "nvram_golden"),  # Uses read_json.
    ("nvram_reset_lane", "nvram_lane"),  # Uses Monitor.
    ("photoshop_evidence", "journey"),  # Reuses workload and provenance helpers.
    ("photoshop_evidence", "scenario"),  # Reuses shared scenario helpers.
    ("photoshop_finder", "journey"),  # Reuses provenance/capture helpers.
    ("photoshop_finder", "photoshop_evidence"),  # Uses extracted Photoshop evidence/guard helpers.
    ("photoshop_finder", "scenario"),  # Reuses shared scenario helpers.
    ("photoshop_workload", "journey"),  # Reuses capture_state/host_contention helpers.
    ("photoshop_workload", "photoshop_evidence"),  # Uses extracted Photoshop evidence/guard helpers.
    ("photoshop_workload", "scenario"),  # Reuses shared scenario helpers.
    ("runner", "rpc"),  # Lazy console transport attach for Runner.attach_console (#156).
    ("runner", "session"),  # Lazy transport resolution for Runner.attach_console (#156).
    ("runner", "vnc"),  # Lazy VNC console fallback until Step 4 VNC test retirement (#156).
    ("persistence", "bootvol"),  # Uses HfsVolume, PM_SIG, identify_block0.
    ("phase_profile", "rpc"),  # Uses METHOD_GET_PHASE_PROFILE, METHOD_GET_STATS, METHOD_PROFILE_PHASE.
    ("q1a_review_handshake", "memory_navigation_evidence"),  # Uses ReviewedRegion.
    ("qmp_frame_evidence", "classic_ui_visual"),  # Uses authenticate_memory_region, read_radio_pair.
    ("qmp_frame_evidence", "finder_visual"),  # Uses FinderFrame, analyze_finder_image.
    ("qmp_frame_evidence", "qemu_ui"),  # Uses decode_frame.
    ("repair", "uidump"),  # Uses Snapshot, find_item, snapshot.
    ("rpc", "console_frame"),  # Re-exports ConsoleFrameClient, RpcConsole, RpcInputUnsupportedError, peer_credentials.
    ("scenario", "workload"),  # Uses WorkloadResult, WorkloadSpec.
    ("session", "config"),  # Uses resolve_assets.
    ("session", "guest_software_update"),  # Uses Report, ScheduleError, apply_off.
    ("session", "native_nvram"),  # Uses LaunchInputs, store_witness, witness.
    ("session", "newworld"),  # Uses key_value_file, launch_log_from_line.
    ("session", "ports"),  # Uses vnc_port.
    ("session", "rpc"),  # Uses RpcClient, RpcError, socket_path_from_log.
    ("session", "shutdown_wait"),  # Uses LogTail, WaitPolicy, popen_poll.
    ("session", "uidump"),  # Uses Snapshot, foreground_snapshots, snapshot.
    ("session", "vm_policy"),  # Uses PIN_HYBRID_ASSIGNMENT, profile_sets_vm, read.
    ("session", "vnc"),  # Uses Vnc.
    ("sfx_capsule", "rpc"),  # Uses METHOD_GET_SFX_CAPSULE, METHOD_SFX_CAPSULE_CONTROL, RpcClient.
    ("system_alert", "modal_alert"),  # Uses _collect_text.
    ("uidump", "nvram_lane"),  # GuardedVnc rechecks the deadline inside the verified action.
    ("uidump", "process_census"),  # Uses integer, psn, require.
    ("visual_evidence", "finder_visual"),  # Uses FinderFrame, analyze_finder_image, closed_window.
    ("visual_evidence", "qemu_ui"),  # Uses QmpError, decode_frame, read_frame_blob.
    ("vnc", "console_frame"),  # Shares frame_rgb_fnv1a64, map_display_axis, RpcConsole, RpcInputUnsupportedError.
    ("vnc", "nvram_lane"),  # guarded_keyboard wraps wire key presses with GuardedVnc custody checks.
    ("volumes", "rpc"),  # Uses RPC_MESSAGE_ACK, RPC_MESSAGE_END, RPC_MESSAGE_REPLY.
    ("waits", "failure_bundle"),  # Uses FailureBundle, capture_failure_bundle.
    ("waits", "guards"),  # Uses GuardContext, GuardFinding, GuardPipeline.
    ("wp3_phase", "uidump"),  # Uses ProcessCensusRequest.
}


def _targets(source, tree, ranks):
    """Resolve explicit import statements only. Dynamic loading is outside this contract."""
    # Use the repository-qualified package so parent-relative runner imports resolve too.
    package = "SheepShaver.e2e"
    if source in ranks:
        package += ".sse2e"
        parent = source.rpartition("/")[0]
        if parent:
            package += "." + parent.replace("/", ".")

    for node in ast.walk(tree):
        if isinstance(node, ast.Import):
            yield from (alias.name for alias in node.names)
        elif isinstance(node, ast.ImportFrom):
            base = resolve_name("." * node.level + (node.module or ""), package)
            local = _local_module(base)
            # Inventory keys name source files. A package path has no module file
            # of its own, whether its directory contains __init__.py or not.
            if local is not None and local not in ranks:
                for alias in node.names:
                    child = f"{base}.{alias.name}"
                    name = _local_module(child)
                    # A package member can be a child module or an exported attribute.
                    if alias.name.startswith("run_") or name in ranks or _has_children(name, ranks):
                        yield child
                    else:
                        yield base
            elif base in {"e2e", "SheepShaver.e2e", "SheepShaver"}:
                for alias in node.names:
                    yield f"{base}.{alias.name}"
            else:
                yield base


def _has_children(name, ranks):
    return any(path.startswith(name + "/") for path in ranks)


def _initializer(name):
    return f"{name}/__init__" if name else "__init__"


def _local_module(target):
    for package in ("SheepShaver.e2e.sse2e", "e2e.sse2e", "sse2e"):
        if target == package:
            return ""
        if target.startswith(package + "."):
            return target[len(package) + 1:].replace(".", "/")
    return None


def _violations(source, tree, ranks):
    for target in _targets(source, tree, ranks):
        if any(part.startswith("run_") for part in target.split(".")):
            yield source, target
            continue
        name = _local_module(target)
        if source in ranks and name is not None:
            if _initializer(name) in ranks:
                name = _initializer(name)
            elif name not in ranks and _has_children(name, ranks):
                # Importing just a namespace executes no harness source file.
                continue
            if ranks.get(name, 5) >= ranks[source]:
                yield source, name


def test_static_import_boundaries():
    ranks = {module: layer for layer, modules in LAYERS.items() for module in modules}
    paths = {p.relative_to(SSE2E_DIR).with_suffix("").as_posix(): p
             for p in SSE2E_DIR.rglob("*.py")}
    assert len(ranks) == sum(map(len, LAYERS.values()))
    assert paths.keys() == ranks.keys()
    for runner in ("run_newworld_workload", "run_apps_922", "run_appleworks_smoke",
                   "run_net_fetch_922", "run_photoshop_smoke", "run_audion_workload"):
        paths[runner] = E2E_DIR / (runner + ".py")
    observed = set()
    for source, path in paths.items():
        observed.update(_violations(source, ast.parse(path.read_text(), str(path)), ranks))
    _check_exceptions(observed, EXCEPTIONS)


def _check_exceptions(observed, exceptions):
    assert observed == exceptions, (
        f"unexpected dependencies: {sorted(observed - exceptions)}; "
        f"stale exceptions: {sorted(exceptions - observed)}"
    )


def test_removed_legacy_import_requires_retiring_exception():
    with pytest.raises(AssertionError, match="stale exceptions.*driver.*ocr"):
        _check_exceptions(set(), {("driver", "ocr")})


@pytest.mark.parametrize(("statement", "expected"), [
    ("from . import journey as j", "journey"),
    ("from sse2e import journey as j", "journey"),
    ("import sse2e.journey as j", "journey"),
    ("from .journey import Journey", "journey"),
    ("from . import run_bad", "SheepShaver.e2e.sse2e.run_bad"),
    ("if TYPE_CHECKING:\n from .. import run_bad as bad", "SheepShaver.e2e.run_bad"),
    ("def helper():\n import run_bad as bad", "run_bad"),
    ("from e2e import run_bad", "e2e.run_bad"),
    ("from sse2e import session as owner", None),
    ("from .session import GuestSession", None),
    ("from pathlib import Path", None),
])
def test_static_import_controls(statement, expected):
    ranks = {"__init__": 1, "driver": 3, "session": 1, "journey": 4}
    assert list(_violations("driver", ast.parse(statement), ranks)) == (
        [("driver", expected)] if expected else [])


@pytest.mark.parametrize("source", ["hilite", "install_ownership"])
def test_custody_and_highlight_cannot_import_ui_driver(source):
    ranks = {module: layer for layer, modules in LAYERS.items() for module in modules}
    edges = set(_violations(source, ast.parse("from . import driver"), ranks))
    assert edges - EXCEPTIONS == {(source, "driver")}


@pytest.mark.parametrize(("source", "statement", "expected"), [
    ("pkg/driver", "from . import journey", "pkg/journey"),
    ("pkg/__init__", "from .journey import build", "pkg/journey"),
    ("pkg/driver", "from .. import journey", None),
    ("pkg/driver", "from sse2e.pkg import journey as j", "pkg/journey"),
    ("pkg/driver", "from ..pkg import journey", "pkg/journey"),
    ("pkg/driver", "from sse2e.pkg import exported_attribute", "pkg/__init__"),
    ("pkg/driver", "from importlib import import_module; import_module('sse2e.pkg.journey')", None),
])
def test_nested_static_imports(source, statement, expected):
    ranks = {"__init__": 1, "journey": 1, "pkg/__init__": 2, "pkg/driver": 2, "pkg/journey": 4}
    assert list(_violations(source, ast.parse(statement), ranks)) == (
        [(source, expected)] if expected else [])


@pytest.mark.parametrize("spelling", [
    "from . import {module} as sibling",
    "from ..pkg import {module} as sibling",
    "from sse2e.pkg import {module} as sibling",
    "import sse2e.pkg.{module} as sibling",
    "from .{module} import helper as alias",
])
def test_namespace_package_imports_identify_the_child(spelling):
    # No pkg/__init__.py. The namespace contributes no executable dependency.
    ranks = {"__init__": 1, "pkg/client": 2, "pkg/session": 1, "pkg/journey": 4}
    for module, expected in (("session", []), ("journey", [("pkg/client", "pkg/journey")])):
        tree = ast.parse(spelling.format(module=module))
        assert list(_violations("pkg/client", tree, ranks)) == expected
    for statement in ("import sse2e.pkg", "from sse2e import pkg as namespace"):
        assert list(_violations("pkg/client", ast.parse(statement), ranks)) == []


def _imported_names(path: Path) -> tuple[set[str], set[str]]:
    tree = ast.parse(path.read_text(encoding="utf-8"), filename=str(path))
    top_mods: set[str] = set()
    sse2e_mods: set[str] = set()
    for node in ast.walk(tree):
        if isinstance(node, ast.Import):
            for alias in node.names:
                parts = alias.name.split(".")
                top_mods.add(parts[0])
                if parts[0] == "sse2e" and len(parts) > 1:
                    sse2e_mods.add(parts[1])
        elif isinstance(node, ast.ImportFrom):
            mod = node.module or ""
            if node.level == 1:
                if mod:
                    sse2e_mods.add(mod.split(".")[0])
                else:
                    for alias in node.names:
                        sse2e_mods.add(alias.name.split(".")[0])
            else:
                parts = mod.split(".")
                if parts[0]:
                    top_mods.add(parts[0])
                if parts[0] == "sse2e" and len(parts) > 1:
                    sse2e_mods.add(parts[1])
    return top_mods, sse2e_mods


def test_layer3_and_sse2e_ast_import_boundaries():
    """Enforce ARCHITECTURE.md §1: zero sse2e -> run_* and Layer 1/3/4 downward imports."""
    for path in sorted(SSE2E_DIR.rglob("*.py")):
        top_mods, _ = _imported_names(path)
        assert not any(m.startswith("run_") for m in top_mods), str(path)

    higher_than_layer1 = {
        "guards",
        "failure_bundle",
        "waits",
        "driver",
        "menus",
        "finder",
        "file_dialog",
        "app_ui",
        "ocr",
        "journey",
        "app_runner",
    }
    for layer1_name in ("altivec_census.py", "hfs_extract.py", "audio_receipt.py"):
        _, l1_sse2e = _imported_names(SSE2E_DIR / layer1_name)
        assert l1_sse2e.isdisjoint(higher_than_layer1), (layer1_name, l1_sse2e)

    higher_than_layer2 = {"driver", "menus", "finder", "file_dialog", "app_ui", "journey", "app_runner"}
    _, menus_sse2e = _imported_names(SSE2E_DIR / "menus.py")
    assert menus_sse2e.isdisjoint(higher_than_layer2), menus_sse2e

    _, app_ui_sse2e = _imported_names(SSE2E_DIR / "app_ui.py")
    assert app_ui_sse2e.isdisjoint(higher_than_layer2), app_ui_sse2e

    _, driver_sse2e = _imported_names(SSE2E_DIR / "driver.py")
    # driver.py composes ocr.py fallback; must never import menus/finder/file_dialog/app_ui/journey/app_runner.
    assert (driver_sse2e - {"ocr"}).isdisjoint(higher_than_layer2), driver_sse2e

    _, journey_sse2e = _imported_names(SSE2E_DIR / "journey.py")
    assert "app_runner" not in journey_sse2e, journey_sse2e


def test_uidriver_snapshot_transports_and_auto_geometry_sync(tmp_path, monkeypatch):
    snap = _desktop_snapshot(width=640, height=480)
    vnc = _FakeVnc(canvas_size=(800, 600))
    sess = _FakeSession(snapshots=[snap], artifacts_dir=tmp_path)
    drv = driver_mod.UiDriver(sess, vnc=vnc, artifacts_dir=tmp_path)

    got = drv.snapshot()
    assert got is snap
    assert vnc._guest_geometry == (640, 480)
    assert sess.action_calls == 1

    # Click scales guest (320, 240) to 800x600 canvas automatically.
    drv.click(320, 240)
    assert vnc.events[-1][0] == "click"
    assert vnc.events[-1][1:3] == (320, 240)
    assert vnc.events[-1][3:5] == (
        vnc_mod.map_display_axis(320, 640, 800),
        vnc_mod.map_display_axis(240, 480, 600),
    )

    # Switch to RpcClient transport with nonce round-trip.
    seen_nonces: list[str | None] = []

    class _FakeRpc:
        def ui_snapshot(self, nonce: str | None = None) -> dict:
            seen_nonces.append(nonce)
            return {
                "schemaVersion": 1,
                "backend": "A",
                "nonce": nonce or "rpc",
                "screen": {"width": 1024, "height": 768, "depth": 32},
                "windows": [],
            }

    drv.use_rpc_snapshots(_FakeRpc())
    rpc_snap = drv.snapshot()
    assert len(seen_nonces) == 1 and isinstance(seen_nonces[0], str) and len(seen_nonces[0]) == 16
    assert rpc_snap.nonce == seen_nonces[0]
    assert vnc._guest_geometry == (1024, 768)

    # Switch to FilePollSnapshotTransport.
    monkeypatch.setattr(uidump, "snapshot", lambda d, timeout=5.0: _desktop_snapshot(width=800, height=600))
    drv.use_file_snapshots(tmp_path / "dump")
    fp_snap = drv.snapshot()
    assert fp_snap.raw["screen"]["width"] == 800
    assert vnc._guest_geometry == (800, 600)


def test_uidriver_enforces_lease_on_snapshot_and_input_edges(tmp_path):
    snap = _desktop_snapshot()
    vnc = _FakeVnc()
    sess = _FakeSession(snapshots=[snap], lease_ok=False, artifacts_dir=tmp_path)
    drv = driver_mod.UiDriver(sess, vnc=vnc, artifacts_dir=tmp_path)

    with pytest.raises(session_mod.LifecycleLeaseExited):
        drv.snapshot()
    with pytest.raises(session_mod.LifecycleLeaseExited):
        drv.click(10, 10)
    with pytest.raises(session_mod.LifecycleLeaseExited):
        drv.key("enter")
    with pytest.raises(session_mod.LifecycleLeaseExited):
        drv.type_text("abc")
    # No input events (click/key/type_text) were emitted; only failure-bundle screenshots.
    assert all(ev[0] == "capture" for ev in vnc.events)
    bundles = list((tmp_path / "failure-bundles").iterdir())
    assert bundles


def test_uidriver_wait_for_window_and_guard_propagation_with_bundle(tmp_path):
    clock = _FakeClock()
    idle = _desktop_snapshot()
    target_win = {
        "index": 1,
        "title": "Save",
        "windowClass": "dialog",
        "isDialog": True,
        "active": True,
        "visible": True,
        "collapsed": False,
        "contentBounds": {"left": 100, "top": 100, "right": 400, "bottom": 300},
        "structBounds": {"left": 100, "top": 100, "right": 400, "bottom": 300},
        "items": [
            {
                "index": 1,
                "type": "button",
                "text": "Save",
                "enabled": True,
                "actionable": True,
                "rect": {"left": 300, "top": 260, "right": 380, "bottom": 280},
            }
        ],
    }
    with_win = _desktop_snapshot(extra_windows=[target_win])
    sess = _FakeSession(snapshots=[idle, with_win], artifacts_dir=tmp_path)
    vnc = _FakeVnc()
    drv = driver_mod.UiDriver(
        sess, vnc=vnc, artifacts_dir=tmp_path, clock=clock, sleep=clock.sleep
    )

    got = drv.wait_for_window(title="Save", timeout=5.0, poll=0.1, enforce_guards=False)
    assert got.find(title="Save")
    pt = drv.click_item(snap=got, text="Save")
    assert pt == (340, 270)
    assert vnc.events[-1][:3] == ("click", 340, 270)

    # Fatal DSErrCode [$AF0] trips guards immediately on poll 1 without spinning to deadline.
    bomb_snap = _desktop_snapshot(dserr="000a")
    sess_bomb = _FakeSession(snapshots=[bomb_snap], artifacts_dir=tmp_path)
    drv_bomb = driver_mod.UiDriver(
        sess_bomb, vnc=vnc, artifacts_dir=tmp_path, clock=clock, sleep=clock.sleep
    )
    with pytest.raises(guards.GuardTrippedError) as caught:
        drv_bomb.wait_for(lambda s: s.find(title="Never"), timeout=30.0, poll=0.5)
    assert caught.value.primary.guard == "dserr"
    assert caught.value.bundle is not None
    meta = json.loads(caught.value.bundle.bundle_json_path.read_text())
    assert meta["dserr"]["codes"] == ["000a"]
    assert meta["lease"]["emu_pid"] == 4321


def test_uidriver_wait_window_absent_requires_consecutive_samples(tmp_path):
    clock = _FakeClock()
    dlg = {
        "index": 1,
        "title": "Progress",
        "windowClass": "dialog",
        "isDialog": True,
        "active": True,
        "visible": True,
        "collapsed": False,
        "contentBounds": {"left": 50, "top": 50, "right": 300, "bottom": 150},
        "structBounds": {"left": 50, "top": 50, "right": 300, "bottom": 150},
        "items": [],
    }
    present = _desktop_snapshot(extra_windows=[dlg])
    absent = _desktop_snapshot()
    # One transient absent frame followed by present again, then two consecutive absent frames.
    sess = _FakeSession(snapshots=[present, absent, present, absent, absent], artifacts_dir=tmp_path)
    drv = driver_mod.UiDriver(
        sess, vnc=_FakeVnc(), artifacts_dir=tmp_path, clock=clock, sleep=clock.sleep
    )

    settled = drv.wait_window_absent("Progress", samples=2, timeout=10.0, poll=0.1, enforce_guards=False)
    assert settled is absent
    assert sess._snap_idx == 5


def test_uidriver_capture_region_scaling_and_ocr_fallback(tmp_path, monkeypatch):
    # Guest is 640x480, VNC canvas is 800x600. Draw a red box in the scaled guest region.
    snap = _desktop_snapshot(width=640, height=480)
    guest_box = (100, 100, 200, 160)
    c_left = vnc_mod.map_display_axis(100, 640, 800)
    c_top = vnc_mod.map_display_axis(100, 480, 600)
    c_right = vnc_mod.map_display_axis(199, 640, 800) + 1
    c_bottom = vnc_mod.map_display_axis(159, 480, 600) + 1

    def _draw(img: Image.Image) -> None:
        d = ImageDraw.Draw(img)
        d.rectangle([c_left, c_top, c_right - 1, c_bottom - 1], fill=(200, 30, 30))

    vnc = _FakeVnc(canvas_size=(800, 600), frame_drawer=_draw)
    sess = _FakeSession(snapshots=[snap], artifacts_dir=tmp_path)
    drv = driver_mod.UiDriver(sess, vnc=vnc, artifacts_dir=tmp_path)
    drv.snapshot()

    out_png = tmp_path / "crop.png"
    cropped = drv.capture_region(guest_box, path=out_png)
    assert out_png.is_file()
    assert cropped.size == (c_right - c_left, c_bottom - c_top)
    assert cropped.getpixel((5, 5)) == (200, 30, 30)

    # ocr_region delegates strictly to sse2e.ocr.read and propagates OcrUnavailable.
    monkeypatch.setattr(ocr.shutil, "which", lambda _name: None)
    with pytest.raises(ocr.OcrUnavailable):
        drv.ocr_region(guest_box, psm=7)

    monkeypatch.setattr(ocr, "read", lambda p, psm=None, timeout=60.0: f"OK:{psm}")
    assert drv.ocr_region(guest_box, psm=7) == "OK:7"


def test_uidriver_close_and_context_manager():
    """R1 Minor 4: UiDriver supports close(), __enter__(), and __exit__() cleanly."""
    events: list[str] = []

    class _Closeable:
        def __init__(self, name: str, *, fail: bool = False) -> None:
            self.name = name
            self.fail = fail
            self.calls = 0

        def close(self) -> None:
            self.calls += 1
            events.append(self.name)
            if self.fail:
                raise RuntimeError(f"close failed for {self.name}")

    vnc = _Closeable("vnc", fail=True)
    rpc_client = _Closeable("rpc")
    transport = _Closeable("transport")

    with driver_mod.UiDriver(vnc=vnc, rpc_client=rpc_client, snapshot_transport=transport) as drv:
        assert isinstance(drv, driver_mod.UiDriver)
    assert events == ["vnc", "rpc", "transport"]
    assert vnc.calls == 1 and rpc_client.calls == 1 and transport.calls == 1
    # Idempotent repeated close() must not re-close already released handles.
    drv.close()
    assert vnc.calls == 1 and rpc_client.calls == 1 and transport.calls == 1

    # Lazy attach_vnc()/attach_rpc() through session closes clients without closing session by default.
    events.clear()
    sess_vnc = _Closeable("sess_vnc")
    sess_rpc = _Closeable("sess_rpc")

    class _AttachSession:
        def __init__(self) -> None:
            self._vnc_client = None
            self._rpc_client = None
            self.session_closed = 0

        def attach_vnc(self):
            self._vnc_client = sess_vnc
            return sess_vnc

        def attach_rpc(self):
            self._rpc_client = sess_rpc
            return sess_rpc

        def close(self) -> None:
            self.session_closed += 1
            events.append("session")

    sess = _AttachSession()
    with driver_mod.UiDriver(sess) as drv2:
        assert drv2.vnc is sess_vnc
        drv2.use_rpc_snapshots()
    assert sess_vnc.calls == 1 and sess_rpc.calls == 1
    assert sess.session_closed == 0
    assert sess._vnc_client is None and sess._rpc_client is None

    # close_session=True opts in to closing the bound session as well.
    sess2 = _AttachSession()
    with driver_mod.UiDriver(sess2, close_session=True) as drv3:
        assert drv3.session is sess2
    assert sess2.session_closed == 1


def test_uidriver_snapshot_raises_snapshot_unavailable_immediately_without_retrying(tmp_path):
    calls = 0

    class _UnavailableTransport:
        def snapshot(self, timeout: float = 5.0) -> uidump.Snapshot:
            del timeout
            nonlocal calls
            calls += 1
            return uidump.Snapshot({
                "schemaVersion": 1,
                "nonce": "unavail1",
                "snapshotStatus": "UNAVAILABLE",
                "snapshotReason": "guest-read-refused",
            })

    sess = _FakeSession(artifacts_dir=tmp_path)
    vnc = _FakeVnc()
    drv = driver_mod.UiDriver(
        sess,
        vnc=vnc,
        snapshot_transport=_UnavailableTransport(),
        artifacts_dir=tmp_path,
        capture_bundle_on_failure=False,
    )
    with pytest.raises(uidump.SnapshotUnavailable, match="guest-read-refused") as caught:
        drv.snapshot()
    assert isinstance(caught.value, RuntimeError)
    assert caught.value.reason == "guest-read-refused"
    assert calls == 1
    assert sess.action_calls == 1

    # With failure-bundle capture enabled, it still does not retry the transport.
    drv_with_bundle = driver_mod.UiDriver(
        sess, vnc=vnc, snapshot_transport=_UnavailableTransport(), artifacts_dir=tmp_path
    )
    with pytest.raises(uidump.SnapshotUnavailable, match="guest-read-refused"):
        drv_with_bundle.snapshot()
    assert calls == 2
    bundles = list((tmp_path / "failure-bundles").iterdir())
    assert len(bundles) == 1
    assert (bundles[0] / "screenshot.png").is_file()


def test_foreground_qualified_session_transport_and_driver_inheritance(tmp_path, monkeypatch):
    seen_fg_states: list[bool] = []
    dump_dir = tmp_path / "ui"
    dump_dir.mkdir()

    def _fake_uidump_snap(d, timeout=5.0):
        del d, timeout
        seen_fg_states.append(bool(uidump._foreground_requests.get()))
        return _desktop_snapshot()

    monkeypatch.setattr(uidump, "snapshot", _fake_uidump_snap)
    assert not uidump._foreground_requests.get()

    fp_qual = session_mod.FilePollSnapshotTransport(dump_dir, qualified=True)
    fp_qual.snapshot(timeout=1.0)
    assert seen_fg_states == [True]
    assert not uidump._foreground_requests.get()

    sess = session_mod.GuestSession(
        tmp_path / "disk.dsk",
        dump_dir,
        slot=0,
        foreground_qualified=True,
    )
    assert sess.extra_env["NS_UI_FOREGROUND_SNAPSHOT"] == "1"
    assert isinstance(sess.snapshot_transport, session_mod.FilePollSnapshotTransport)
    assert sess.snapshot_transport.qualified is True

    # Verify drv.snapshot() honors both session inheritance and explicit overrides.
    monkeypatch.setattr(sess, "verify", lambda *, require_live=True: None)
    monkeypatch.setattr(sess, "action", lambda cb: cb())
    seen_fg_states.clear()
    drv = driver_mod.UiDriver(sess, vnc=_FakeVnc())
    assert drv._foreground_qualified is True
    drv.snapshot(enforce_guards=False)
    assert seen_fg_states[-1] is True

    drv_disable = driver_mod.UiDriver(sess, vnc=_FakeVnc(), foreground_qualified=False)
    drv_disable.snapshot(enforce_guards=False)
    assert seen_fg_states[-1] is False

    sess_unqual = session_mod.GuestSession(tmp_path / "disk2.dsk", dump_dir, slot=0)
    monkeypatch.setattr(sess_unqual, "verify", lambda *, require_live=True: None)
    monkeypatch.setattr(sess_unqual, "action", lambda cb: cb())
    drv_enable = driver_mod.UiDriver(sess_unqual, vnc=_FakeVnc(), foreground_qualified=True)
    drv_enable.snapshot(enforce_guards=False)
    assert seen_fg_states[-1] is True

    drv.use_file_snapshots(tmp_path / "ui2")
    assert isinstance(drv._explicit_transport, session_mod.FilePollSnapshotTransport)
    assert drv._explicit_transport.qualified is True

    drv.use_file_snapshots(tmp_path / "ui3", qualified=False)
    assert isinstance(drv._explicit_transport, session_mod.FilePollSnapshotTransport)
    assert drv._explicit_transport.qualified is False
    assert drv._foreground_qualified is False


def test_uidriver_capture_region_delegates_to_console_for_vnc_and_rpc_console(tmp_path):
    from sse2e.console_frame import CONSOLE_FRAME_VERSION, RpcConsole
    from test_rpc_console_frame import _bgra_test_image, _make_readonly_shm_or_file, _send_frame_over_unix
    import os
    import threading

    # 1. VNC-shaped console with capture_region(path, x, y, width, height) and known protocol size.
    snap = _desktop_snapshot(width=640, height=480)
    vnc_calls: list[tuple] = []

    class _RegionCapableVnc(_FakeVnc):
        def capture(self, path: str) -> None:
            raise AssertionError("UiDriver.capture_region should delegate via console.capture_region")

        def capture_region(self, path: str, x: int, y: int, width: int, height: int) -> None:
            vnc_calls.append(("capture_region", path, x, y, width, height))
            img = Image.new("RGB", (width, height), (30, 140, 210))
            img.save(path)

    vnc_console = _RegionCapableVnc(canvas_size=(800, 600))
    sess_vnc = _FakeSession(snapshots=[snap], artifacts_dir=tmp_path)
    drv_vnc = driver_mod.UiDriver(sess_vnc, console=vnc_console, artifacts_dir=tmp_path)
    drv_vnc.snapshot(enforce_guards=False)
    vnc_out = tmp_path / "vnc-region.png"
    cropped_vnc = drv_vnc.capture_region((100, 100, 200, 160), path=vnc_out)
    assert len(vnc_calls) == 1
    assert vnc_calls[0][2:] == (125, 125, 125, 75)
    assert cropped_vnc.size == (125, 75)
    assert cropped_vnc.getpixel((0, 0)) == (30, 140, 210)
    assert vnc_out.is_file()

    # 2. RpcConsole SHM rect capture_region through UiDriver.
    bgra, expected_rgb = _bgra_test_image(800, 600)

    class _FakeShmRpc:
        def peer_pid(self) -> int:
            return os.getpid()

        def invoke_console_frame(self, session: int, sock_path: Path) -> int:
            fd = _make_readonly_shm_or_file(tmp_path, bgra, f"drv-shm-{session}")

            def _send() -> None:
                try:
                    _send_frame_over_unix(
                        sock_path,
                        (CONSOLE_FRAME_VERSION, session, 1, 1, 800, 600, 800 * 4, len(bgra)),
                        [fd],
                    )
                finally:
                    os.close(fd)

            threading.Thread(target=_send, daemon=True).start()
            return 1

    with RpcConsole(_FakeShmRpc(), session_id=1, timeout=2.0) as rpc_console:
        sess_shm = _FakeSession(snapshots=[snap], artifacts_dir=tmp_path)
        drv_shm = driver_mod.UiDriver(sess_shm, console=rpc_console, artifacts_dir=tmp_path)
        drv_shm.snapshot(enforce_guards=False)
        shm_out = tmp_path / "shm-region.png"
        cropped_shm = drv_shm.capture_region((100, 100, 200, 160), path=shm_out)
        assert cropped_shm.size == (125, 75)
        expected_crop = Image.frombytes("RGB", (800, 600), expected_rgb).crop((125, 125, 250, 200))
        assert cropped_shm.tobytes() == expected_crop.tobytes()
        assert shm_out.is_file()
        with pytest.raises(ValueError, match="exceeds 640x480 bounds"):
            drv_shm.capture_region((600, 400, 700, 480))


def test_uidriver_reacquires_session_console_across_same_pid_restart(tmp_path):
    from sse2e.console_frame import CONSOLE_FRAME_VERSION
    from test_rpc_console_frame import _bgra_test_image, _make_readonly_shm_or_file, _send_frame_over_unix
    import os
    import threading

    media = tmp_path / "os922.dsk"
    media.write_bytes(b"disk")
    dump_dir = tmp_path / "ui"
    dump_dir.mkdir()
    run_dir = tmp_path / "slot" / "runs" / "r1"
    run_dir.mkdir(parents=True)
    sock_path = tmp_path / "c20.sock"
    boot_log = run_dir / "boot.log"
    gen0 = f"[SYSV] osVersion=0x0922\n[RPC] C2.0 server listening at {sock_path}\n{session_mod.READY_MARKER}\n"
    boot_log.write_text(gen0)
    binary = tmp_path / "SheepShaver"
    binary.write_text("bin")
    identity = session_mod.LifecycleLeaseIdentity(
        lease_path=tmp_path / "slot" / "lease",
        run_dir=run_dir.resolve(),
        rundir_text=str(run_dir.resolve()),
        label="drv-restart",
        emulator_pid=os.getpid(),
        wrapper_pid=os.getpid(),
        start=100,
        binary=binary,
    )

    class _FakeRunner:
        def __init__(self, *_a, **_kw):
            self.run_dir = run_dir
            self.boot_log = boot_log
            self.guard = SimpleNamespace(identity=identity)

        def start(self):
            pass

        def verify(self, *, require_live=True):
            del require_live

        def action(self, cb):
            return cb()

        def is_running(self):
            return True

        def log_text(self):
            return boot_log.read_text(encoding="utf-8")

        def guarded_client(self, client):
            return session_mod.LeaseBoundClient(self, client)

        def terminate(self):
            pass

    bgra, _ = _bgra_test_image(32, 32)
    seen_sessions: list[int] = []

    class _RestartRpc:
        def peer_pid(self) -> int:
            return os.getpid()

        def invoke_console_frame(self, session: int, frame_sock: Path) -> int:
            seen_sessions.append(session)
            fd = _make_readonly_shm_or_file(tmp_path, bgra, f"drv-rst-{session}")

            def _send() -> None:
                try:
                    _send_frame_over_unix(
                        frame_sock,
                        (CONSOLE_FRAME_VERSION, session, 1, 1, 32, 32, 32 * 4, len(bgra)),
                        [fd],
                    )
                finally:
                    os.close(fd)

            threading.Thread(target=_send, daemon=True).start()
            return 1

        def input_pointer(self, _x: int, _y: int) -> None:
            pass

        def input_button(self, _b: int, _d: bool) -> None:
            pass

        def cursor_point(self) -> tuple[int, int]:
            return (16, 16)

        def close(self) -> None:
            pass

    sess = session_mod.GuestSession(
        media,
        dump_dir,
        admission_mode="direct",
        console_transport="shm",
        runner_factory=_FakeRunner,
        rpc_factory=lambda _ep, _to: _RestartRpc(),
    )
    with sess:
        drv = driver_mod.UiDriver(sess, artifacts_dir=tmp_path)
        assert drv.capture_region((0, 0, 16, 16)).size == (16, 16)
        assert seen_sessions == [1]

        boot_log.write_text(
            gen0
            + f"{session_mod.RESET_ACK_MARKER}\n"
            + f"{session_mod.CUDA_UNWIND_MARKER}\n"
            + "[SYSV] osVersion=0x0922\n"
            + f"{session_mod.READY_MARKER}\n"
        )
        sess.await_same_pid_restart(unwind_timeout=1.0, ready_timeout=1.0)
        assert drv.capture_region((0, 0, 16, 16)).size == (16, 16)
        assert drv.click_when_converged(16, 16, settle=0.2, verify_cursor=True) == (16, 16)
        assert seen_sessions == [1, 2]

        # Reconnect explicitly via session.reconnect_console() before UiDriver runs next:
        # UiDriver must clear its stale session-owned handle and adopt the new console_client,
        # while an explicit UiDriver(..., console=...) keeps its pinned handle and rejects.
        stale_session_console = sess._console_client
        assert stale_session_console is not None
        reconnected = sess.reconnect_console()
        assert reconnected is not stale_session_console
        assert stale_session_console.client.is_stale is True
        assert drv.capture_region((0, 0, 16, 16)).size == (16, 16)
        assert drv.console is reconnected
        assert seen_sessions == [1, 2, 2]

        from sse2e.console_frame import StaleConsoleSessionError

        explicit_drv = driver_mod.UiDriver(sess, console=stale_session_console, artifacts_dir=tmp_path)
        with pytest.raises(StaleConsoleSessionError, match="reconnected") as caught_stale:
            explicit_drv.capture_region((0, 0, 16, 16))
        assert caught_stale.value.reason == "reconnect"

        drv.close()
