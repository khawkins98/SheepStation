#!/usr/bin/env python3
"""Offline contracts for the File Mapping acceptance harness."""
from __future__ import annotations

import importlib.util
import json
import tempfile
import unittest
from pathlib import Path
from unittest import mock


HERE = Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location("fmap_acceptance", HERE / "run_acceptance.py")
assert SPEC and SPEC.loader
acceptance = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(acceptance)


class AcceptanceHarnessTests(unittest.TestCase):
    def test_command_uses_profile_private_media_exchange_and_vnc_template(self):
        command = acceptance.build_command(
            Path("/private/system.dsk"), Path("/private/exchange.dsk"),
            Path("/private/ui"), Path("/private/nvram"), 240,
        )
        self.assertEqual(command[:3], [str(acceptance.SLOT_BOOT), "--profile", "heavy-finder"])
        self.assertIn("--prefs", command)
        self.assertIn("NS_M18_ATA_IMAGE=/private/system.dsk", command)
        self.assertIn("NS_M18_ATA_SLAVE_IMAGE=/private/exchange.dsk", command)
        self.assertIn("NS_M18_ATA_SLAVE_REMOVABLE=1", command)
        self.assertIn("HOME=/private/nvram", command)
        self.assertIn("NS_FILE_MAPPING_GESTALT_OBSERVER=1", command)
        self.assertFalse(any("NS_M18_C5_PTCH" in item for item in command))
        self.assertNotIn("--gui", command)
        prefs = acceptance.PREFS.read_text()
        self.assertIn("vncserver true", prefs)
        self.assertIn("nocdrom true", prefs)
        self.assertNotIn("\ncdrom ", prefs)

    def test_private_clone_is_fail_closed_and_uses_clonefile(self):
        with tempfile.TemporaryDirectory() as td:
            source = Path(td) / "source"
            destination = Path(td) / "destination"
            source.write_bytes(b"disk")

            def fake_run(argv, **_kwargs):
                self.assertEqual(argv[:3], ["cp", "-c", "-n"])
                destination.write_bytes(source.read_bytes())
                return mock.Mock(returncode=0, stdout="", stderr="")

            with mock.patch.object(acceptance.subprocess, "run", side_effect=fake_run):
                self.assertEqual(acceptance.private_clone(source, destination), "cp-c")
            with self.assertRaises(acceptance.AcceptanceError):
                acceptance.private_clone(source, destination)

    def test_stopped_copy_refuses_non_exchange_media_before_hfsutils(self):
        with tempfile.TemporaryDirectory() as td:
            disk = Path(td) / "bad.dsk"
            disk.write_bytes(b"not an APM disk")
            with self.assertRaises((acceptance.AcceptanceError, ValueError)):
                acceptance.stopped_hfs_copy(
                    disk, Path(td) / "receipt",
                    volume="FileMappingProbe", hfs_ordinal=2,
                    expected=acceptance.HfsPartition(
                        2, 8, 100, 64, "FileMappingProbe"))

    def test_hfs_ordinal_is_derived_uniquely_or_validated_explicitly(self):
        parts = [
            acceptance.HfsPartition(1, 6, 100, 64, "System"),
            acceptance.HfsPartition(2, 8, 200, 64, "FileMappingProbe"),
        ]
        self.assertEqual(
            acceptance.select_hfs_partition(parts, "FileMappingProbe", None), parts[1])
        self.assertEqual(
            acceptance.select_hfs_partition(parts, "FileMappingProbe", 2), parts[1])
        with self.assertRaises(acceptance.AcceptanceError):
            acceptance.select_hfs_partition(parts, "FileMappingProbe", 1)
        with self.assertRaises(acceptance.AcceptanceError):
            acceptance.select_hfs_partition(
                parts + [acceptance.HfsPartition(
                    3, 9, 300, 64, "FileMappingProbe")], "FileMappingProbe", None)

    def test_hfs_census_owns_apm_index_geometry_and_hfs_volume(self):
        with tempfile.TemporaryDirectory() as td:
            disk = Path(td) / "exchange.dsk"
            image = bytearray(10 * acceptance.apm_mod.BS)
            image[0:2] = b"ER"
            image[2:4] = acceptance.apm_mod.BS.to_bytes(2, "big")
            entry = acceptance.apm_mod.BS
            image[entry:entry + 2] = b"PM"
            image[entry + 4:entry + 8] = (1).to_bytes(4, "big")
            image[entry + 8:entry + 12] = (2).to_bytes(4, "big")
            image[entry + 12:entry + 16] = (8).to_bytes(4, "big")
            image[entry + 0x30:entry + 0x30 + len(b"Apple_HFS")] = b"Apple_HFS"
            disk.write_bytes(image)
            with mock.patch.object(
                    acceptance.hfs_mod, "HfsVolume",
                    return_value=mock.Mock(volname="FileMappingProbe")) as reader:
                parts = acceptance.hfs_partitions(disk)
            self.assertEqual(parts, [acceptance.HfsPartition(
                1, 1, 2, 8, "FileMappingProbe")])
            self.assertEqual(reader.call_args.kwargs["base"], 2 * acceptance.apm_mod.BS)
            self.assertEqual(reader.call_args.kwargs["size"], 8 * acceptance.apm_mod.BS)

    def test_stopped_receipt_is_exact_root_read_only_and_records_identity(self):
        with tempfile.TemporaryDirectory() as td:
            disk = Path(td) / "exchange.dsk"
            disk.write_bytes(b"disk")
            output = Path(td) / "receipt.txt"
            partition = acceptance.HfsPartition(
                2, 8, 0, 64, "FileMappingProbe")
            record = acceptance.hfs_mod.FileRec(
                parent=2, name=acceptance.RECEIPT_NAME, cnid=42,
                dlen=11, rlen=0, ftype=b"TEXT", creator=b"ttxt")
            extent = mock.Mock(file_offset=0, image_offset=4096, length=12,
                               allocated_length=512)
            volume = mock.Mock(volname="FileMappingProbe")
            volume.catalog_records.return_value = ([record], [])
            volume.path_of.return_value = (acceptance.RECEIPT_NAME,)
            volume.read_fork.return_value = b"FMAP1 test\n"
            volume.fork_extents.return_value = [extent]
            info = mock.Mock(kind="apm-ata")
            with mock.patch.object(acceptance.media_mod, "inspect", return_value=info), \
                    mock.patch.object(acceptance, "hfs_partitions", return_value=[partition]), \
                    mock.patch.object(acceptance.hfs_mod, "HfsVolume", return_value=volume):
                evidence = acceptance.stopped_hfs_copy(
                    disk, output, volume="FileMappingProbe", hfs_ordinal=2,
                    expected=partition)
            self.assertEqual(output.read_bytes(), b"FMAP1 test\n")
            self.assertEqual(evidence["hfsOrdinal"], 2)
            self.assertEqual(evidence["apmIndex"], 8)
            self.assertEqual(evidence["rootPath"], ":" + acceptance.RECEIPT_NAME)
            self.assertEqual(evidence["bytes"], 11)
            self.assertEqual(evidence["sha256"], acceptance.hashlib.sha256(
                b"FMAP1 test\n").hexdigest())

    def test_stopped_receipt_refuses_nested_or_ambiguous_catalog_matches(self):
        with tempfile.TemporaryDirectory() as td:
            disk = Path(td) / "exchange.dsk"
            disk.write_bytes(b"disk")
            partition = acceptance.HfsPartition(1, 2, 0, 64, "FileMappingProbe")
            records = [acceptance.hfs_mod.FileRec(
                parent=2, name=acceptance.RECEIPT_NAME, cnid=cnid,
                dlen=1, rlen=0) for cnid in (42, 43)]
            volume = mock.Mock(volname="FileMappingProbe")
            volume.catalog_records.return_value = (records, [])
            volume.path_of.side_effect = [
                (acceptance.RECEIPT_NAME,), (acceptance.RECEIPT_NAME,)]
            with mock.patch.object(
                    acceptance.media_mod, "inspect", return_value=mock.Mock(kind="apm-ata")), \
                    mock.patch.object(acceptance, "hfs_partitions", return_value=[partition]), \
                    mock.patch.object(acceptance.hfs_mod, "HfsVolume", return_value=volume):
                with self.assertRaisesRegex(acceptance.AcceptanceError, "exactly one root"):
                    acceptance.stopped_hfs_copy(
                        disk, Path(td) / "receipt", volume="FileMappingProbe",
                        hfs_ordinal=1, expected=partition)

    def test_stopped_receipt_refuses_partition_identity_drift(self):
        with tempfile.TemporaryDirectory() as td:
            disk = Path(td) / "exchange.dsk"
            disk.write_bytes(b"disk")
            before = acceptance.HfsPartition(1, 8, 100, 64, "FileMappingProbe")
            after = acceptance.HfsPartition(1, 8, 101, 64, "FileMappingProbe")
            with mock.patch.object(
                    acceptance.media_mod, "inspect", return_value=mock.Mock(kind="apm-ata")), \
                    mock.patch.object(acceptance, "hfs_partitions", return_value=[after]):
                with self.assertRaisesRegex(acceptance.AcceptanceError, "identity drifted"):
                    acceptance.stopped_hfs_copy(
                        disk, Path(td) / "receipt", volume="FileMappingProbe",
                        hfs_ordinal=1, expected=before)

    def test_stopped_reader_source_bans_hfsutils(self):
        source = (HERE / "run_acceptance.py").read_text()
        stopped = source[source.index("def stopped_hfs_copy"):source.index(
            "def qualify_vm_terminal")]
        for command in ("hmount", "hcopy", "humount", "hvol"):
            self.assertNotIn(command, stopped)
            self.assertNotIn(f'["{command}"', source)
        self.assertIn('exchange.open("rb")', stopped)

    def test_main_censuses_before_popen_and_does_not_recensus_live_exchange(self):
        source = (HERE / "run_acceptance.py").read_text()
        main = source[source.index("def main("):]
        census = main.index("partitions = hfs_partitions(exchange)")
        launch = main.index("proc = subprocess.Popen")
        shutdown = main.index("guest lifecycle did not end in authentic clean shutdown")
        extraction = main.index("receipt_artifact = stopped_hfs_copy")
        self.assertLess(census, launch)
        self.assertLess(launch, shutdown)
        self.assertLess(shutdown, extraction)
        self.assertNotIn("hfs_partitions(exchange)", main[launch:shutdown])

    def test_popen_environment_scrubs_poisoned_parent_ns_variables(self):
        parent = {
            "PATH": "/bin", "HOME": "/private/home", "LANG": "C",
            "NS_M18_C5_PTCH": "1", "NS_FILE_MAPPING_GESTALT_OBSERVER": "poison",
            "NS_ARBITRARY_UNDECLARED_EXPERIMENT": "1",
        }
        scrubbed = acceptance.acceptance_subprocess_env(parent)
        self.assertEqual(scrubbed, {
            "PATH": "/bin", "HOME": "/private/home", "LANG": "C"})

    def test_vm_terminal_requires_one_stable_exact_vm3f_row(self):
        line = (
            "[FILE-MAPPING-GESTALT] generation=0 samples=2 "
            "flmp_err_raw=0000 flmp_oserr=0 flmp_attrs=00000003 "
            "api_present=1 multiple_files_fix=1 vm_err_raw=0000 vm_oserr=0 "
            "vm_attrs=0000003f vm_present=1 file_mapping_on=1 stable=1 integrity=PASS")
        exact = acceptance.qualify_vm_terminal(line)
        self.assertEqual(exact["status"], "PASS")
        self.assertTrue(exact["exactVm3f"])
        self.assertFalse(acceptance.qualify_vm_terminal(
            line.replace("vm_attrs=0000003f", "vm_attrs=0000000f"))["exactVm3f"])
        self.assertFalse(acceptance.qualify_vm_terminal(line + "\n" + line)["exactVm3f"])

    def test_exchange_open_focuses_desktop_before_type_to_select(self):
        calls = []
        proc = mock.Mock()
        proc.poll.return_value = None
        with mock.patch.object(
                acceptance.shared_gate, "finder_focus_desktop",
                side_effect=lambda *_args: calls.append("focus")), mock.patch.object(
                acceptance.uidump, "finder_open_and_wait",
                side_effect=lambda *_args, **_kwargs: calls.append("open") or "snapshot") as opened:
            result = acceptance.open_exchange_volume(
                mock.Mock(), Path("/private/ui"), proc, "FileMappingProbe")
        self.assertEqual(result, "snapshot")
        self.assertEqual(calls, ["focus", "open"])
        self.assertTrue(opened.call_args.kwargs["alive"]())

    def test_probe_modal_requires_latest_app_receipt(self):
        self.assertTrue(acceptance.probe_modal_owned(
            "[APP] frontApp='Finder' modal=0 win=1 title='Desktop' ticks=1\n"
            "[APP] frontApp='FileMappingProbe' modal=1 win=2 title='' ticks=2\n"))
        self.assertFalse(acceptance.probe_modal_owned(
            "[APP] frontApp='FileMappingProbe' modal=1 win=2 title='' ticks=2\n"
            "[APP] frontApp='Finder' modal=1 win=3 title='' ticks=3\n"))

    def test_owned_modal_cleanup_uses_return_and_proves_modal_gone(self):
        vnc = mock.Mock()
        proc = mock.Mock()
        proc.poll.return_value = None
        modal = mock.Mock()
        modal.front_window.return_value = mock.Mock(
            active=True, visible=True, is_dialog=True)
        clear = mock.Mock()
        clear.front_window.return_value = mock.Mock(
            active=True, visible=True, is_dialog=False)
        ticks = iter((0.0, 0.1, 0.2, 0.3))
        result = acceptance.dismiss_owned_probe_modal(
            vnc, Path("/private/ui"), proc,
            snapshot_fn=mock.Mock(side_effect=[modal, clear]),
            monotonic=lambda: next(ticks), sleep=lambda _seconds: None,
        )
        vnc.key.assert_called_once_with("return")
        self.assertIs(result, clear)

    def test_snapshot_persists_raw_and_rendered_modal_text(self):
        snap = mock.Mock()
        snap.raw = {"nonce": "abc", "windows": [{"title": "Failure"}]}
        snap.render.return_value = "Window Failure: mapping unavailable"
        with tempfile.TemporaryDirectory() as td:
            paths = acceptance.persist_snapshot(snap, Path(td), "modal")
            self.assertIn('"Failure"', Path(paths["raw"]).read_text())
            self.assertIn("mapping unavailable", Path(paths["rendered"]).read_text())

    def test_vm_media_accepts_locked_p6_and_large_driver_secondary(self):
        primary = mock.Mock(
            kind="apm-ata", partition_index=6, partition_locked=True,
            has_ata_driver=True, volume="Mac OS 9.2.1")
        secondary = mock.Mock(kind="apm-ata", has_ata_driver=True)
        system = mock.Mock()
        system.stat.return_value.st_size = 700 * 1024 * 1024
        exchange = mock.Mock()
        exchange.stat.return_value.st_size = 384 * 1024 * 1024
        with mock.patch.object(
                acceptance.media_mod, "inspect", side_effect=[primary, secondary]):
            evidence = acceptance.validate_vm_media(system, exchange)
        self.assertTrue(evidence["primary"]["locked"])
        self.assertEqual(evidence["primary"]["mode"], "locked-disk-ata-921")
        self.assertTrue(evidence["secondary"]["driverBacked"])

    def test_vm_media_accepts_fresh_writable_driver_backed_921_primary(self):
        primary = mock.Mock(
            kind="apm-ata", partition_index=6, partition_locked=False,
            has_ata_driver=True, volume="untitled")
        secondary = mock.Mock(kind="apm-ata", has_ata_driver=True)
        system = mock.Mock()
        system.stat.return_value.st_size = 2 * 1024 * 1024 * 1024
        exchange = mock.Mock()
        exchange.stat.return_value.st_size = 384 * 1024 * 1024
        with mock.patch.object(
                acceptance.media_mod, "inspect", side_effect=[primary, secondary]):
            evidence = acceptance.validate_vm_media(
                system, exchange, system_volume="untitled",
                writable_installed_system=True)
        self.assertFalse(evidence["primary"]["locked"])
        self.assertTrue(evidence["primary"]["driverBacked"])
        self.assertEqual(evidence["primary"]["mode"], "writable-installed-921")

    def test_vm_media_rejects_unsafe_writable_primary_shapes(self):
        exchange = mock.Mock()
        exchange.stat.return_value.st_size = 384 * 1024 * 1024
        system = mock.Mock()
        system.stat.return_value.st_size = 2 * 1024 * 1024 * 1024
        secondary = mock.Mock(kind="apm-ata", has_ata_driver=True)
        unsafe = (
            mock.Mock(kind="apm-ata", partition_index=6, partition_locked=False,
                      has_ata_driver=False, volume="Mac OS 9.2.1"),
            mock.Mock(kind="apm-ata", partition_index=5, partition_locked=False,
                      has_ata_driver=True, volume="Mac OS 9.2.1"),
            mock.Mock(kind="apm-ata", partition_index=6, partition_locked=False,
                      has_ata_driver=True, volume="Some Other System"),
        )
        for primary in unsafe:
            with self.subTest(primary=primary), mock.patch.object(
                    acceptance.media_mod, "inspect", side_effect=[primary, secondary]):
                with self.assertRaises(acceptance.AcceptanceError):
                    acceptance.validate_vm_media(system, exchange)

        primary = mock.Mock(
            kind="apm-ata", partition_index=6, partition_locked=False,
            has_ata_driver=True, volume="Mac OS 9.2.1")
        system.stat.return_value.st_size = 2 * 1024 * 1024 * 1024 - 1
        with mock.patch.object(
                acceptance.media_mod, "inspect", side_effect=[primary, secondary]):
            with self.assertRaises(acceptance.AcceptanceError):
                acceptance.validate_vm_media(
                    system, exchange, writable_installed_system=True)

    def test_vm_media_modes_are_mutually_exclusive(self):
        exchange = mock.Mock()
        exchange.stat.return_value.st_size = 384 * 1024 * 1024
        secondary = mock.Mock(kind="apm-ata", has_ata_driver=True)
        system = mock.Mock()
        system.stat.return_value.st_size = 2 * 1024 * 1024 * 1024
        for locked, opt_in in ((False, False), (True, True)):
            primary = mock.Mock(
                kind="apm-ata", partition_index=6, partition_locked=locked,
                has_ata_driver=True, volume="Mac OS 9.2.1")
            with self.subTest(locked=locked, opt_in=opt_in), mock.patch.object(
                    acceptance.media_mod, "inspect", side_effect=[primary, secondary]):
                with self.assertRaises(acceptance.AcceptanceError):
                    acceptance.validate_vm_media(
                        system, exchange, writable_installed_system=opt_in)

    @staticmethod
    def installed_endpoint(items, *, clean=True):
        return {
            "catalogInventory": items, "cleanUnmounted": clean,
            "identity": {"sha256": "abc"}, "volume": {"name": "untitled"},
            "_reader": mock.Mock(),
        }

    def test_installed_memory_provenance_requires_exact_complete_cdev(self):
        memory = {
            "type": "file", "path": "/System Folder/Control Panels/Memory",
            "cnid": 42, "parentCNID": 41, "dataFork": {"size": 1},
            "resourceFork": {"size": 4096, "extentCoverage": "full"},
        }
        endpoint = self.installed_endpoint([memory])
        with mock.patch.object(
                acceptance.hfs_delta, "produce_raw_endpoint", return_value=endpoint):
            evidence = acceptance.validate_installed_memory(Path("/private/system.dsk"))
        self.assertEqual(evidence["status"], "PASS")
        self.assertEqual(evidence["exactPath"], memory["path"])
        endpoint["_reader"].close.assert_called_once_with()

    def test_installed_memory_provenance_rejects_missing_or_unclean(self):
        memory = {
            "type": "file", "path": "/System Folder/Control Panels/Memory",
            "cnid": 42, "parentCNID": 41, "dataFork": {"size": 1},
            "resourceFork": {"size": 4096, "extentCoverage": "full"},
        }
        incomplete = {**memory, "resourceFork": {
            "size": 4096, "extentCoverage": "partial"}}
        for endpoint in (self.installed_endpoint([]),
                         self.installed_endpoint([incomplete]),
                         self.installed_endpoint([memory], clean=False)):
            with self.subTest(clean=endpoint["cleanUnmounted"]), mock.patch.object(
                    acceptance.hfs_delta, "produce_raw_endpoint", return_value=endpoint):
                evidence = acceptance.validate_installed_memory(
                    Path("/private/system.dsk"))
            self.assertEqual(evidence["status"], "INCONCLUSIVE")
            self.assertIn("reason", evidence)
            endpoint["_reader"].close.assert_called_once_with()

    def test_memory_inventory_retains_live_titles_and_rects(self):
        item = mock.Mock(index=7, type="control", text="", live_state="live",
                         actionable=True, value=0)
        item.live = mock.Mock(title="FileMappingProbe")
        item.rect = mock.Mock(left=10, top=20, right=30, bottom=40)
        front = mock.Mock(title="Memory", visible=True, suspect=False, items=[item])
        snap = mock.Mock()
        snap.front_window.return_value = front
        self.assertEqual(acceptance.memory_item_inventory(snap), [{
            "index": 7, "type": "control", "text": "",
            "liveTitle": "FileMappingProbe", "liveState": "live",
            "actionable": True, "value": 0, "rect": [10, 20, 30, 40],
        }])

    @staticmethod
    def vm_control(title, value, rect):
        item = mock.Mock(
            index={"On": 4, "Off": 5}.get(title, 9), type="control",
            live_state="live", actionable=True, hidden=False, value=value)
        item.live = mock.Mock(title=title, visible=True)
        item.rect = mock.Mock(
            left=rect[0], top=rect[1], right=rect[2], bottom=rect[3],
            center=((rect[0] + rect[2]) // 2, (rect[1] + rect[3]) // 2))
        return item

    def vm_snapshot(self, *, state="off", popup="untitled", nonce="n1", ticks=1):
        on = self.vm_control("On", state == "on", (100, 100, 140, 114))
        off = self.vm_control("Off", state == "off", (100, 116, 140, 130))
        volume = self.vm_control(popup, 1, (200, 100, 340, 120))
        front = mock.Mock(title="Memory", active=True, visible=True, suspect=False,
                          items=[on, off, volume])
        snap = mock.Mock(modal_active=False)
        snap.raw = {"sysVersion": "9.2.1", "nonce": nonce, "ticks": ticks}
        snap.front_window.return_value = front
        return snap

    def test_memory_921_controls_authenticate_unique_live_state(self):
        controls = acceptance.memory_921_controls(
            self.vm_snapshot(), system_volume="untitled",
            exchange_volume="FileMappingProbe")
        self.assertEqual(controls["state"], "off")
        self.assertEqual(controls["popupTitle"], "untitled")
        self.assertEqual(acceptance.memory_control_receipt(controls)["nonce"], "n1")

    def test_memory_921_controls_fail_closed_on_ambiguous_pair_or_popup(self):
        ambiguous = self.vm_snapshot()
        ambiguous.front_window().items.append(
            self.vm_control("On", 0, (300, 200, 340, 214)))
        with self.assertRaises(acceptance.AcceptanceError):
            acceptance.memory_921_controls(
                ambiguous, system_volume="untitled",
                exchange_volume="FileMappingProbe")
        missing_popup = self.vm_snapshot(popup="some other disk")
        with self.assertRaises(acceptance.AcceptanceError):
            acceptance.memory_921_controls(
                missing_popup, system_volume="untitled",
                exchange_volume="FileMappingProbe")
        missing_nonce = self.vm_snapshot()
        missing_nonce.raw["nonce"] = ""
        with self.assertRaisesRegex(acceptance.AcceptanceError, "nonempty nonce"):
            acceptance.memory_921_controls(
                missing_nonce, system_volume="untitled",
                exchange_volume="FileMappingProbe")

    def test_enable_vm_uses_derived_controls_and_fresh_confirmation(self):
        initial_snap = self.vm_snapshot(popup="FileMappingProbe")
        initial = acceptance.memory_921_controls(
            initial_snap, system_volume="untitled", exchange_volume="FileMappingProbe")
        confirmed = acceptance.memory_921_controls(
            self.vm_snapshot(state="on", popup="FileMappingProbe", nonce="n2", ticks=2),
            system_volume="untitled", exchange_volume="FileMappingProbe")
        vnc = mock.Mock()
        proc = mock.Mock()
        with tempfile.TemporaryDirectory() as td, mock.patch.object(
                acceptance, "calibrate_memory_921_open", return_value=initial_snap), \
                mock.patch.object(
                    acceptance, "wait_memory_controls",
                    return_value=confirmed):
            result = acceptance.enable_vm_921(
                vnc, Path("/private/ui"), proc, Path(td),
                system_volume="untitled", exchange_volume="FileMappingProbe")
            self.assertEqual(result["pendingOn"]["state"], "on")
            self.assertTrue((Path(td) / "memory-921-enable.json").is_file())
        vnc.click_when_converged.assert_called_once_with(*initial["onItem"].rect.center)
        vnc.type_text.assert_not_called()

    def test_enable_vm_refuses_unenumerable_popup_without_input(self):
        initial_snap = self.vm_snapshot(popup="untitled")
        vnc = mock.Mock()
        with tempfile.TemporaryDirectory() as td, mock.patch.object(
                acceptance, "calibrate_memory_921_open", return_value=initial_snap):
            with self.assertRaisesRegex(
                    acceptance.AcceptanceError, "immutable held-menu review channel"):
                acceptance.enable_vm_921(
                    vnc, Path("/private/ui"), mock.Mock(), Path(td),
                    system_volume="untitled", exchange_volume="FileMappingProbe")
        vnc.click_when_converged.assert_not_called()
        vnc.type_text.assert_not_called()
        vnc.key.assert_not_called()

    def test_enable_vm_selects_popup_with_one_held_frame_bound_review(self):
        initial_snap = self.vm_snapshot(popup="untitled", nonce="before", ticks=10)
        selected = acceptance.memory_921_controls(
            self.vm_snapshot(popup="FileMappingProbe", nonce="selected", ticks=11),
            system_volume="untitled", exchange_volume="FileMappingProbe")
        enabled = acceptance.memory_921_controls(
            self.vm_snapshot(state="on", popup="FileMappingProbe", nonce="on", ticks=12),
            system_volume="untitled", exchange_volume="FileMappingProbe")
        vnc = mock.Mock()

        def held(_x, _y, path, review):
            from PIL import Image
            Image.new("RGB", (640, 480), "white").save(path)
            return review(path)

        vnc.held_menu_review_select.side_effect = held
        region = mock.Mock(
            label="FileMappingProbe", frame_normalized_sha256=None,
            bounds=(190, 140, 350, 160))

        def reviewed(_request_path, _response_path, request, **_kwargs):
            region.frame_normalized_sha256 = request.frame_normalized_sha256
            return region

        with tempfile.TemporaryDirectory() as td, mock.patch.object(
                acceptance, "calibrate_memory_921_open", return_value=initial_snap), \
                mock.patch.object(
                    acceptance, "wait_memory_controls",
                    side_effect=[selected, enabled]), \
                mock.patch.object(
                    acceptance, "exact_lease_identity", return_value=(321, "lease")), \
                mock.patch.object(
                    acceptance.q1a_review_handshake,
                    "wait_for_held_menu_response", side_effect=reviewed):
            root = Path(td)
            result = acceptance.enable_vm_921(
                vnc, Path("/ui"), mock.Mock(), root,
                system_volume="untitled", exchange_volume="FileMappingProbe",
                run_dir=Path("/run"), review_dir=root / "review",
                review_timeout=0.1)
            recorded = json.loads((root / "memory-921-enable.json").read_text())
        select = next(row for row in recorded["actions"]
                      if row["action"] == "selectPagingVolume")
        self.assertEqual(select["inputStatus"], "SENT")
        self.assertTrue(select["confirmed"])
        self.assertEqual(select["confirmedNonce"], "selected")
        self.assertEqual(result["pendingOn"]["nonce"], "on")
        vnc.held_menu_review_select.assert_called_once()

    def test_held_review_timeout_cancels_without_claiming_selection(self):
        action = {}
        persisted = []
        vnc = mock.Mock()

        def held(_x, _y, path, review):
            from PIL import Image
            Image.new("RGB", (640, 480), "white").save(path)
            return review(path)

        vnc.held_menu_review_select.side_effect = held
        with tempfile.TemporaryDirectory() as td, mock.patch.object(
                acceptance, "exact_lease_identity", return_value=(321, "lease")), \
                mock.patch.object(
                    acceptance.q1a_review_handshake,
                    "wait_for_held_menu_response",
                    side_effect=acceptance.q1a_review_handshake.ReviewHandshakeError(
                        "timed out")):
            with self.assertRaisesRegex(
                    acceptance.VmSelectionUnavailable, "review refused"):
                acceptance.reviewed_held_menu_select(
                    vnc, origin_bounds=(200, 100, 340, 120),
                    role="paging-volume-menu-held", target_label="FileMappingProbe",
                    semantic_nonce="n1", frame_seq=1, epoch=0,
                    run_dir=Path("/run"), review_dir=Path(td), timeout=0.1,
                    action=action, persist=lambda: persisted.append(dict(action)))
        self.assertEqual(action["inputStatus"], "HELD_CANCELLED_REVIEW_REFUSED")
        self.assertFalse(action["confirmed"])

    def test_held_review_transport_exception_records_unknown_input(self):
        action = {}
        vnc = mock.Mock()
        vnc.held_menu_review_select.side_effect = OSError("transport lost")
        with tempfile.TemporaryDirectory() as td, mock.patch.object(
                acceptance, "exact_lease_identity", return_value=(321, "lease")):
            with self.assertRaises(OSError):
                acceptance.reviewed_held_menu_select(
                    vnc, origin_bounds=(200, 100, 340, 120),
                    role="paging-volume-menu-held", target_label="FileMappingProbe",
                    semantic_nonce="n2", frame_seq=2, epoch=0,
                    run_dir=Path("/run"), review_dir=Path(td), timeout=0.1,
                    action=action, persist=lambda: None)
        self.assertEqual(action["inputStatus"], "UNKNOWN_IF_SENT")
        self.assertFalse(action["confirmed"])

    def test_review_refusal_with_failed_mouseup_records_unknown_input(self):
        class Client:
            def mouseMove(self, *_args): pass
            def mouseDown(self, *_args): pass
            def captureScreen(self, path):
                from PIL import Image
                Image.new("RGB", (640, 480), "white").save(path)
            def mouseUp(self, *_args): raise OSError("release lost")

        action = {}
        vnc = acceptance.Vnc.__new__(acceptance.Vnc)
        vnc._client = Client()
        with tempfile.TemporaryDirectory() as td, mock.patch.object(
                acceptance, "exact_lease_identity", return_value=(321, "lease")), \
                mock.patch.object(
                    acceptance.q1a_review_handshake,
                    "wait_for_held_menu_response",
                    side_effect=acceptance.q1a_review_handshake.ReviewHandshakeError(
                        "timed out")):
            with self.assertRaisesRegex(RuntimeError, "button state is unknown"):
                acceptance.reviewed_held_menu_select(
                    vnc, origin_bounds=(200, 100, 340, 120),
                    role="paging-volume-menu-held", target_label="FileMappingProbe",
                    semantic_nonce="n3", frame_seq=3, epoch=0,
                    run_dir=Path("/run"), review_dir=Path(td), timeout=0.1,
                    action=action, persist=lambda: None)
        self.assertEqual(action["inputStatus"], "UNKNOWN_IF_SENT")

    def test_held_review_revalidates_atomic_lease_before_drag(self):
        class Client:
            def __init__(self): self.calls = []
            def mouseMove(self, x, y): self.calls.append(("move", x, y))
            def mouseDown(self, button): self.calls.append(("down", button))
            def captureScreen(self, path):
                from PIL import Image
                self.calls.append(("capture", path))
                Image.new("RGB", (640, 480), "white").save(path)
            def mouseDrag(self, *args, **kwargs): self.calls.append(("drag", args, kwargs))
            def mouseUp(self, button): self.calls.append(("up", button))

        action = {}
        vnc = acceptance.Vnc.__new__(acceptance.Vnc)
        vnc._client = Client()

        def reviewed(_request_path, _response_path, request, **_kwargs):
            return mock.Mock(label="FileMappingProbe",
                             frame_normalized_sha256=request.frame_normalized_sha256,
                             bounds=(190, 140, 350, 160))

        with tempfile.TemporaryDirectory() as td, mock.patch.object(
                acceptance, "exact_lease_identity",
                side_effect=[(321, "lease-a"), (321, "lease-a"),
                             (322, "lease-b")]), \
                mock.patch.object(
                    acceptance.q1a_review_handshake,
                    "wait_for_held_menu_response", side_effect=reviewed):
            with self.assertRaisesRegex(
                    acceptance.VmSelectionUnavailable, "identity changed"):
                acceptance.reviewed_held_menu_select(
                    vnc, origin_bounds=(200, 100, 340, 120),
                    role="paging-volume-menu-held", target_label="FileMappingProbe",
                    semantic_nonce="n4", frame_seq=4, epoch=0,
                    run_dir=Path("/run"), review_dir=Path(td), timeout=0.1,
                    action=action, persist=lambda: None)
        self.assertEqual(action["inputStatus"], "HELD_CANCELLED_IDENTITY_LOST")
        self.assertFalse(any(call[0] == "drag" for call in vnc._client.calls))
        self.assertEqual(vnc._client.calls[-2:], [("move", 270, 110), ("up", 1)])

    def test_held_review_rejects_turnover_before_request_publication(self):
        class Client:
            def __init__(self): self.calls = []
            def mouseMove(self, x, y): self.calls.append(("move", x, y))
            def mouseDown(self, button): self.calls.append(("down", button))
            def captureScreen(self, path):
                from PIL import Image
                self.calls.append(("capture", path))
                Image.new("RGB", (640, 480), "white").save(path)
            def mouseDrag(self, *args, **kwargs): self.calls.append(("drag", args, kwargs))
            def mouseUp(self, button): self.calls.append(("up", button))

        action = {}
        vnc = acceptance.Vnc.__new__(acceptance.Vnc)
        vnc._client = Client()
        with tempfile.TemporaryDirectory() as td, mock.patch.object(
                acceptance, "exact_lease_identity",
                side_effect=[(321, "lease-a"), (322, "lease-b")]), \
                mock.patch.object(
                    acceptance.q1a_review_handshake,
                    "publish_held_menu_request") as published:
            with self.assertRaisesRegex(
                    acceptance.VmSelectionUnavailable, "identity changed"):
                acceptance.reviewed_held_menu_select(
                    vnc, origin_bounds=(200, 100, 340, 120),
                    role="paging-volume-menu-held", target_label="FileMappingProbe",
                    semantic_nonce="n5", frame_seq=5, epoch=0,
                    run_dir=Path("/run"), review_dir=Path(td), timeout=0.1,
                    action=action, persist=lambda: None)
        published.assert_not_called()
        self.assertEqual(action["inputStatus"], "HELD_CANCELLED_IDENTITY_LOST")
        self.assertFalse(any(call[0] == "drag" for call in vnc._client.calls))

    def test_enable_vm_already_on_still_requires_fresh_pending_receipt(self):
        initial_snap = self.vm_snapshot(
            state="on", popup="FileMappingProbe", nonce="initial", ticks=4)
        confirmed = acceptance.memory_921_controls(
            self.vm_snapshot(
                state="on", popup="FileMappingProbe", nonce="pending", ticks=5),
            system_volume="untitled", exchange_volume="FileMappingProbe")
        vnc = mock.Mock()
        with tempfile.TemporaryDirectory() as td, mock.patch.object(
                acceptance, "calibrate_memory_921_open", return_value=initial_snap), \
                mock.patch.object(
                    acceptance, "wait_memory_controls", return_value=confirmed) as waited:
            result = acceptance.enable_vm_921(
                vnc, Path("/private/ui"), mock.Mock(), Path(td),
                system_volume="untitled", exchange_volume="FileMappingProbe")
        self.assertEqual(result["before"]["nonce"], "initial")
        self.assertEqual(result["pendingOn"]["nonce"], "pending")
        waited.assert_called_once()
        vnc.click_when_converged.assert_not_called()

    def test_build_command_omits_retired_restart_env(self):
        command = acceptance.build_command(
            Path("/system"), Path("/exchange"), Path("/ui"), Path("/home"), 240)
        self.assertFalse(
            any(arg.startswith("NS_NEWWORLD_RESTART=") for arg in command))

    def test_semantic_restart_without_command_binding_sends_no_input(self):
        front = mock.Mock(active=True, visible=True, is_dialog=False,
                          role="desktop", title="Desktop")
        snap = mock.Mock(modal_active=False, menu_bar=mock.Mock())
        snap.raw = {"sysVersion": "9.2.1"}
        snap.front_window.return_value = front
        restart = mock.Mock(enabled=True, cmd_key=None)
        vnc = mock.Mock()
        with mock.patch.object(acceptance.uidump, "snapshot", return_value=snap), \
                mock.patch.object(
                    acceptance.uidump, "find_menu_item", return_value=restart):
            with self.assertRaisesRegex(
                    acceptance.VmSelectionUnavailable, "authenticated menuTitleRect"):
                acceptance.request_semantic_restart_921(
                    vnc, Path("/ui"), mock.Mock(), confirm=lambda: False)
        vnc.key.assert_not_called()

    def test_semantic_restart_persists_sent_input_before_failed_confirmation(self):
        front = mock.Mock(active=True, visible=True, is_dialog=False,
                          role="desktop", title="Desktop")
        snap = mock.Mock(modal_active=False, menu_bar=mock.Mock())
        snap.raw = {"sysVersion": "9.2.1"}
        snap.front_window.return_value = front
        restart = mock.Mock(enabled=True, cmd_key="R")
        vnc = mock.Mock()
        proc = mock.Mock()
        proc.poll.return_value = 1
        with tempfile.TemporaryDirectory() as td, mock.patch.object(
                acceptance.uidump, "snapshot", return_value=snap), mock.patch.object(
                    acceptance.uidump, "find_menu_item", return_value=restart):
            evidence = Path(td) / "restart.json"
            with self.assertRaisesRegex(acceptance.AcceptanceError, "did not produce"):
                acceptance.request_semantic_restart_921(
                    vnc, Path("/ui"), proc, confirm=lambda: False,
                    evidence_path=evidence)
            recorded = json.loads(evidence.read_text())
        self.assertEqual(recorded["inputStatus"], "SENT")
        self.assertFalse(recorded["confirmed"])
        vnc.key.assert_called_once_with("super-r")

    def test_vm_on_timeout_retains_input_provenance(self):
        initial_snap = self.vm_snapshot(popup="FileMappingProbe")
        vnc = mock.Mock()
        with tempfile.TemporaryDirectory() as td, mock.patch.object(
                acceptance, "calibrate_memory_921_open", return_value=initial_snap), \
                mock.patch.object(
                    acceptance, "wait_memory_controls",
                    side_effect=acceptance.AcceptanceError("confirmation timeout")):
            evidence = Path(td) / "memory-921-enable.json"
            with self.assertRaisesRegex(acceptance.AcceptanceError, "confirmation timeout"):
                acceptance.enable_vm_921(
                    vnc, Path("/ui"), mock.Mock(), Path(td),
                    system_volume="untitled", exchange_volume="FileMappingProbe")
            recorded = json.loads(evidence.read_text())
        action = next(row for row in recorded["actions"]
                      if row["action"] == "requestVirtualMemoryOn")
        self.assertEqual(action["inputStatus"], "SENT")
        self.assertFalse(action["confirmed"])

    def test_vm_on_transport_exception_records_unknown_if_sent(self):
        initial_snap = self.vm_snapshot(popup="FileMappingProbe")
        vnc = mock.Mock()
        vnc.click_when_converged.side_effect = OSError("transport lost")
        with tempfile.TemporaryDirectory() as td, mock.patch.object(
                acceptance, "calibrate_memory_921_open", return_value=initial_snap):
            evidence = Path(td) / "memory-921-enable.json"
            with self.assertRaises(OSError):
                acceptance.enable_vm_921(
                    vnc, Path("/ui"), mock.Mock(), Path(td),
                    system_volume="untitled", exchange_volume="FileMappingProbe")
            recorded = json.loads(evidence.read_text())
        action = next(row for row in recorded["actions"]
                      if row["action"] == "requestVirtualMemoryOn")
        self.assertEqual(action["inputStatus"], "UNKNOWN_IF_SENT")

    def test_restart_transport_exception_records_unknown_if_sent(self):
        front = mock.Mock(active=True, visible=True, is_dialog=False,
                          role="desktop", title="Desktop")
        snap = mock.Mock(modal_active=False, menu_bar=mock.Mock())
        snap.raw = {"sysVersion": "9.2.1"}
        snap.front_window.return_value = front
        restart = mock.Mock(enabled=True, cmd_key="R")
        vnc = mock.Mock()
        vnc.key.side_effect = OSError("transport lost")
        with tempfile.TemporaryDirectory() as td, mock.patch.object(
                acceptance.uidump, "snapshot", return_value=snap), mock.patch.object(
                    acceptance.uidump, "find_menu_item", return_value=restart):
            evidence = Path(td) / "restart.json"
            with self.assertRaises(OSError):
                acceptance.request_semantic_restart_921(
                    vnc, Path("/ui"), mock.Mock(), confirm=lambda: False,
                    evidence_path=evidence)
            recorded = json.loads(evidence.read_text())
        self.assertEqual(recorded["inputStatus"], "UNKNOWN_IF_SENT")

    def test_authentic_shutdown_finishes_before_returning_evidence(self):
        proc = mock.Mock()
        proc.wait.return_value = 0
        reader = mock.Mock()
        vnc = mock.Mock()
        with tempfile.TemporaryDirectory() as td:
            log = Path(td) / "boot.log"
            log.write_text(
                "[CUDA] authentic guest POWERDOWN acknowledged; Shutdown complete.\n"
                "[DUMP-DONE] atexit dumps complete\n")
            with mock.patch.object(acceptance, "exact_lease_pid", return_value=321), \
                    mock.patch.object(acceptance.os, "kill") as killed:
                evidence, final = acceptance.authentic_guest_shutdown(
                    Path(td), proc, reader, vnc, log)
        self.assertTrue(evidence["authenticated"])
        self.assertEqual(evidence["emuPid"], 321)
        killed.assert_called_once_with(321, acceptance.signal.SIGUSR1)
        reader.thread.join.assert_called_once_with(timeout=2.0)
        vnc.close.assert_called_once_with()
        self.assertIn("DUMP-DONE", final)

    def test_authentic_shutdown_allows_pre_vnc_launch_failure(self):
        proc = mock.Mock()
        proc.wait.return_value = 0
        reader = mock.Mock()
        with tempfile.TemporaryDirectory() as td:
            log = Path(td) / "boot.log"
            log.write_text(
                "[CUDA] authentic guest POWERDOWN acknowledged; Shutdown complete.\n"
                "[DUMP-DONE] atexit dumps complete\n")
            with mock.patch.object(acceptance, "exact_lease_pid", return_value=654), \
                    mock.patch.object(acceptance.os, "kill") as killed:
                evidence, _ = acceptance.authentic_guest_shutdown(
                    Path(td), proc, reader, None, log)
        self.assertTrue(evidence["authenticated"])
        killed.assert_called_once_with(654, acceptance.signal.SIGUSR1)

    def test_main_vm_error_authentically_shuts_down_before_inconclusive_record(self):
        proc = mock.Mock()
        proc.poll.return_value = None
        reader = mock.Mock()
        snap = mock.Mock()
        snap.raw = {"sysVersion": "9.2.1"}
        selected = acceptance.HfsPartition(2, 8, 100, 64, "FileMappingProbe")
        shutdown = {
            "requested": True, "signal": "SIGUSR1", "emuPid": 321,
            "wrapperExit": 0, "requiredMarkers": ["powerdown", "dump"],
            "missingMarkers": [], "timedOut": False,
            "diagnosticFallback": None, "authenticated": True,
        }
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            system_source = root / "source-system.dsk"
            exchange_source = root / "source-exchange.dsk"
            system_source.write_bytes(b"system")
            exchange_source.write_bytes(b"exchange")
            work = root / "work"
            boot_log = root / "slot0" / "runs" / "r1" / "boot.log"
            boot_log.parent.mkdir(parents=True)
            boot_log.write_text("[SYSV] osVersion=0x0921\n[READY]\n")

            def clone(source, destination):
                destination.write_bytes(source.read_bytes())
                return "test-clone"

            with mock.patch.object(acceptance, "private_clone", side_effect=clone), \
                    mock.patch.object(acceptance, "validate_vm_media", return_value={}), \
                    mock.patch.object(
                        acceptance, "validate_installed_memory",
                        return_value={"status": "PASS"}), \
                    mock.patch.object(acceptance, "hfs_partitions", return_value=[selected]), \
                    mock.patch.object(
                        acceptance, "select_hfs_partition", return_value=selected), \
                    mock.patch.object(acceptance.subprocess, "Popen", return_value=proc), \
                    mock.patch.object(acceptance.run_newworld, "OutputReader", return_value=reader), \
                    mock.patch.object(
                        acceptance.run_newworld, "wait_for_launch", return_value=boot_log), \
                    mock.patch.object(
                        acceptance.run_newworld, "wait_for_text",
                        return_value=(boot_log.read_text(), 1.0)), \
                    mock.patch.object(acceptance.newworld, "pref_value", return_value="5901"), \
                    mock.patch.object(
                        acceptance.run_newworld, "wait_for_socket", return_value=True), \
                    mock.patch.object(acceptance, "Vnc", return_value=mock.Mock()), \
                    mock.patch.object(acceptance.uidump, "snapshot", return_value=snap), \
                    mock.patch.object(
                        acceptance, "enable_vm_921",
                        side_effect=TimeoutError("after-input timeout")), \
                    mock.patch.object(
                        acceptance, "authentic_guest_shutdown",
                        return_value=(shutdown, "clean final log")) as stopped:
                code = acceptance.main([
                    "--system", str(system_source), "--exchange", str(exchange_source),
                    "--volume", "FileMappingProbe", "--hfs-ordinal", "2",
                    "--vm-enable", "--writable-installed-system",
                    "--system-volume", "untitled", "--work", str(work),
                ])
            record = json.loads((work / "acceptance.json").read_text())
        self.assertEqual(code, 4)
        stopped.assert_called_once()
        self.assertTrue(record["authenticShutdown"]["authenticated"])
        self.assertEqual(record["verdict"], "INCONCLUSIVE")
        self.assertIn("after-input timeout", record["reason"])

    def test_main_unwrapped_vnc_error_tears_down_before_record(self):
        proc = mock.Mock()
        proc.poll.return_value = None
        reader = mock.Mock()
        selected = acceptance.HfsPartition(2, 8, 100, 64, "FileMappingProbe")
        shutdown = {"authenticated": True, "emuPid": 321}
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            system_source = root / "system.dsk"
            exchange_source = root / "exchange.dsk"
            system_source.write_bytes(b"system")
            exchange_source.write_bytes(b"exchange")
            work = root / "work"
            boot_log = root / "slot0" / "runs" / "r1" / "boot.log"
            boot_log.parent.mkdir(parents=True)
            boot_log.write_text("[SYSV] osVersion=0x0921\n[READY]\n")

            def clone(source, destination):
                destination.write_bytes(source.read_bytes())
                return "test-clone"

            with mock.patch.object(acceptance, "private_clone", side_effect=clone), \
                    mock.patch.object(acceptance, "hfs_partitions", return_value=[selected]), \
                    mock.patch.object(
                        acceptance, "select_hfs_partition", return_value=selected), \
                    mock.patch.object(acceptance.subprocess, "Popen", return_value=proc), \
                    mock.patch.object(acceptance.run_newworld, "OutputReader", return_value=reader), \
                    mock.patch.object(
                        acceptance.run_newworld, "wait_for_launch", return_value=boot_log), \
                    mock.patch.object(
                        acceptance.run_newworld, "wait_for_text",
                        return_value=(boot_log.read_text(), 1.0)), \
                    mock.patch.object(acceptance.newworld, "pref_value", return_value="5901"), \
                    mock.patch.object(
                        acceptance.run_newworld, "wait_for_socket", return_value=True), \
                    mock.patch.object(
                        acceptance, "Vnc", side_effect=OSError("VNC constructor failed")), \
                    mock.patch.object(
                        acceptance, "authentic_guest_shutdown",
                        return_value=(shutdown, "clean final log")) as stopped:
                code = acceptance.main([
                    "--system", str(system_source), "--exchange", str(exchange_source),
                    "--volume", "FileMappingProbe", "--hfs-ordinal", "2",
                    "--work", str(work),
                ])
            record = json.loads((work / "acceptance.json").read_text())
        self.assertEqual(code, 4)
        stopped.assert_called_once()
        self.assertTrue(record["authenticShutdown"]["authenticated"])
        self.assertIn("VNC constructor failed", record["reason"])

    def test_restart_requires_reset_second_ready_and_persisted_on(self):
        before = "[SYSV] osVersion=0x0921\n[READY] desktop settled\n"
        after = (before + "[CUDA] authentic guest RESET acknowledged; unwinding CPU\n"
                 "[SYSV] osVersion=0x0921\n[READY] desktop settled\n")
        old_vnc = mock.Mock()
        new_vnc = mock.Mock()
        proc = mock.Mock()
        proc.poll.return_value = None
        post = self.vm_snapshot(
            state="on", popup="FileMappingProbe", nonce="post", ticks=22)
        with tempfile.TemporaryDirectory() as td:
            log = Path(td) / "boot.log"
            log.write_text(before)

            def restart(_vnc, _ui, _proc, *, confirm, evidence_path, **_kwargs):
                log.write_text(after)
                self.assertTrue(confirm())
                return {"input": "test-semantic-restart"}

            with mock.patch.object(
                    acceptance, "request_semantic_restart_921",
                    side_effect=restart), mock.patch.object(
                    acceptance.shared_gate, "finder_focus_desktop"), mock.patch.object(
                    acceptance.run_newworld, "wait_for_socket", return_value=True), \
                    mock.patch.object(acceptance, "exact_lease_pid", return_value=321), \
                    mock.patch.object(acceptance, "Vnc", return_value=new_vnc), \
                    mock.patch.object(
                        acceptance, "calibrate_memory_921_open", return_value=post):
                returned, evidence = acceptance.restart_after_vm_enable(
                    old_vnc, Path("/private/ui"), proc, log, port=5901,
                    system_volume="untitled", exchange_volume="FileMappingProbe",
                    work=Path(td), run_dir=Path("/private/run"),
                    expected_emu_pid=321, initial_nonce="initial",
                    pending_nonce="pending")
            self.assertIs(returned, new_vnc)
            self.assertEqual(evidence["postRestart"]["state"], "on")
            self.assertTrue((Path(td) / "memory-921-post-restart.json").is_file())
        old_vnc.close.assert_called_once_with(shutdown_reactor=False)

    def test_restart_rejects_lease_pid_drift(self):
        before = "[SYSV] osVersion=0x0921\n[READY]\n"
        after = (before + "[CUDA] authentic guest RESET acknowledged\n"
                 "[SYSV] osVersion=0x0921\n[READY]\n")
        proc = mock.Mock()
        proc.poll.return_value = None
        with tempfile.TemporaryDirectory() as td:
            log = Path(td) / "boot.log"
            log.write_text(before)

            def restart(_vnc, _ui, _proc, *, confirm, evidence_path, **_kwargs):
                log.write_text(after)
                self.assertTrue(confirm())
                return {"input": "test"}

            with mock.patch.object(
                    acceptance, "request_semantic_restart_921", side_effect=restart), \
                    mock.patch.object(
                        acceptance.shared_gate, "finder_focus_desktop"), \
                    mock.patch.object(acceptance, "exact_lease_pid", return_value=999):
                with self.assertRaisesRegex(acceptance.AcceptanceError, "changed lease"):
                    acceptance.restart_after_vm_enable(
                        mock.Mock(), Path("/ui"), proc, log, port=5901,
                        system_volume="untitled", exchange_volume="FileMappingProbe",
                        work=Path(td), run_dir=Path("/run"), expected_emu_pid=321,
                        initial_nonce="initial", pending_nonce="pending")


if __name__ == "__main__":
    unittest.main()
