"""Guard #925's machine-composition ownership boundary.

Behavioral tests prove that registration dispatches. This source audit answers a
different architectural question: the Unix frontend must not regain descriptors
or placement calls for devices that ``NewWorldMachine`` already owns. Keeping the
allowlist explicit also prevents a later broad cleanup from accidentally pulling
display, ATI, or PCI into this bounded slice.
"""

import unittest
from pathlib import Path

from lane_source_model import strip_comments
from source_audit import SourceAuditCase, SourceText, read_source


class NewWorldMachineOwnershipCase(SourceAuditCase):
    def test_composed_registration_has_one_owner(self):
        frontend = SourceText(strip_comments(read_source(Path("../src/Unix/main_unix.cpp"))))
        machine = SourceText(strip_comments(read_source(Path("../src/machine/newworld_machine.cpp"))))

        self.assertSourceCount(frontend, "RegisterCoreMMIO(core_mmio)", 1)
        self.assertSourceCount(frontend, "RegisterStorageMMIO(storage_mmio)", 1)
        for descriptor in (
            '"macio-stub"',
            '"scc8530"',
            '"via6522"',
            '"openpic"',
            '"dev-ata"',
            '"ata-dbdma"',
            '"dev-atapi"',
            '"usb-ohci"',
            '"newsheep-display"',
        ):
            with self.subTest(descriptor=descriptor):
                self.assertNotIn(descriptor, frontend)
                self.assertIn(descriptor, machine)

    def test_unrelated_mmio_devices_remain_frontend_owned(self):
        frontend = SourceText(strip_comments(read_source(Path("../src/Unix/main_unix.cpp"))))
        machine = SourceText(strip_comments(read_source(Path("../src/machine/newworld_machine.cpp"))))
        for descriptor in (
            '"ati-rage128-bar2-census"',
            '"pci-config-addr"',
        ):
            with self.subTest(descriptor=descriptor):
                self.assertIn(descriptor, frontend)
                self.assertNotIn(descriptor, machine)

    def test_frontend_cannot_rebuild_or_mutate_owned_lifecycle(self):
        frontend = SourceText(strip_comments(read_source(Path("../src/Unix/main_unix.cpp"))))
        header = SourceText(strip_comments(read_source(Path("../src/include/newworld_machine.h"))))

        for stale_surface in (
            "NewWorldCoreReset",
            "NewWorldCoreBindings",
            ".ata_backend()",
            ".ata_slave_backend()",
            ".shared_atapi_backend()",
            ".standalone_atapi_backend()",
        ):
            with self.subTest(surface=stale_surface):
                self.assertNotIn(stale_surface, frontend)
                self.assertNotIn(stale_surface, header)

        self.assertSourceCount(frontend, "NewWorldCoreConfig bindings", 1)
        self.assertSourceCount(frontend, "ConfigureCore(bindings)", 1)
        self.assertSourceCount(frontend, "ConfigureStorage(config)", 1)
        self.assertNotIn("ResetCore(", frontend)
        self.assertNotIn("ResetCoreCold()", frontend)
        self.assertSourceCount(frontend, "ResetRuntimeForRestart()", 1)
        self.assertSourceCount(frontend, "BindRuntime()", 2)
        for per_device_lifecycle in (
            "ResetCoreForRestart()",
            "ResetDisplay()",
            "ResetStorage()",
            "ResetUSB()",
            "BindCore()",
            "BindDisplayIRQ(",
            "BindUSBIRQ(",
            "StartProducers()",
            "StopProducers()",
        ):
            with self.subTest(per_device_lifecycle=per_device_lifecycle):
                self.assertNotIn(per_device_lifecycle, frontend)
        self.assertNotIn("ns_display_vbl_timer", frontend)
        self.assertNotIn("ns_usb_hid_timer", frontend)
        self.assertNotIn("ns_usb_frame_timer", frontend)
        self.assertSourceCount(frontend, "StartRuntime()", 2)
        self.assertSourceCount(frontend, "StopRuntime()", 1)

        # Mutable device seams remain temporarily public for diagnostics and
        # adapters, but frontend code must not tunnel through them to borrow an
        # owning backend descriptor. Pin both direct and nested spellings.
        for borrowed_backend in (
            ".ata().backend",
            ".ata().slave_backend",
            ".ata().atapi.backend",
            ".atapi().backend",
            "ata.backend",
            "ata.slave_backend",
            "ata.atapi.backend",
            "atapi.backend",
        ):
            with self.subTest(borrowed_backend=borrowed_backend):
                self.assertNotIn(borrowed_backend, frontend)

    def test_comment_stripping_ignores_comments_while_catching_real_code(self):
        """Self-test ensuring comment stripping ignores mentions in comments but catches real code."""
        dummy_comment = "/* ResetStorage() */ // ResetStorage()\nvoid foo() {}"
        stripped = SourceText(strip_comments(dummy_comment))
        self.assertNotIn("ResetStorage()", stripped)

        dummy_code = "/* comment */ ResetStorage(); // line comment"
        stripped_code = SourceText(strip_comments(dummy_code))
        self.assertIn("ResetStorage()", stripped_code)


if __name__ == "__main__":
    unittest.main()
