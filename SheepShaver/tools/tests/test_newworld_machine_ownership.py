"""Guard #925's machine-composition ownership boundary.

Behavioral tests prove that registration dispatches. This source audit answers a
different architectural question: the Unix frontend must not regain descriptors
or placement calls for devices that ``NewWorldMachine`` already owns. Keeping the
allowlist explicit also prevents a later broad cleanup from accidentally pulling
display, ATI, or PCI into this bounded slice.
"""

import re
import unittest
from pathlib import Path

from lane_source_model import strip_comments
from source_audit import SourceAuditCase, SourceText, read_source


SHEEPSHAVER_ROOT = Path(__file__).resolve().parents[2]

FRONTEND_FILES = (
    SHEEPSHAVER_ROOT / "src/Unix/main_unix.cpp",
    SHEEPSHAVER_ROOT / "src/Unix/ati_pm4_runtime.cpp",
    SHEEPSHAVER_ROOT / "src/Unix/newworld_bus_wiring.cpp",
    SHEEPSHAVER_ROOT / "src/Unix/machine_restart.cpp",
    SHEEPSHAVER_ROOT / "src/Unix/unix_lifecycle.cpp",
)


def read_frontend() -> SourceText:
    return SourceText("\n".join(strip_comments(read_source(p)) for p in FRONTEND_FILES))


class NewWorldMachineOwnershipCase(SourceAuditCase):
    def test_composed_registration_has_one_owner(self):
        frontend = read_frontend()
        machine = SourceText(
            strip_comments(read_source(SHEEPSHAVER_ROOT / "src/machine/newworld_machine.cpp"))
        )

        self.assertSourceCount(frontend, "RegisterCoreMMIO(core_mmio)", 1)
        self.assertSourceCount(frontend, "RegisterStorageMMIO(storage_mmio)", 1)
        self.assertSourceCount(frontend, "RegisterGmacMMIO(gmac_mmio)", 1)
        self.assertSourceCount(frontend, "RegisterPciMMIO(pci_mmio)", 1)
        self.assertSourceCount(frontend, "RegisterAtiMMIO(ati_mmio)", 1)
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
            '"ati-rage128-bar2-census"',
            '"pci-config-addr"',
            '"gmac"',
        ):
            with self.subTest(descriptor=descriptor):
                self.assertNotIn(descriptor, frontend)
                self.assertIn(descriptor, machine)

    def test_retired_frontend_device_aliases_and_splice_hooks(self):
        frontend = read_frontend()
        machine = SourceText(
            strip_comments(read_source(SHEEPSHAVER_ROOT / "src/machine/newworld_machine.cpp"))
        )
        for descriptor in (
            '"ati-rage128-bar2-census"',
            '"pci-config-addr"',
            '"gmac"',
        ):
            with self.subTest(descriptor=descriptor):
                self.assertNotIn(descriptor, frontend)
                self.assertIn(descriptor, machine)

        for retired_alias in (
            "SCC8530 &scc",
            "VIA6522 &via",
            "CudaDevice &cuda",
            "PmuDevice &pmu",
            "ADBStub &adb",
            "OpenPICDevice &openpic",
            "AtaDevice &ata",
            "DbdmaChannel &ata_dbdma",
            "AwacsDevice &awacs",
            "DbdmaChannel &awacs_tx_dbdma",
            "DbdmaChannel &awacs_rx_dbdma",
            "AtapiDevice &atapi",
            "UsbOhci &usb_ohci",
            "UsbHidMouse &usb_hid_mouse",
            "UsbHidGamepad &usb_hid_gamepad",
            "UsbMassStorage &usb_mass_storage",
            "NSDisplayDevice &ns_display",
            "AtiRage128ProbeDevice ns_ati_rage128_probe",
            "PciConfigDevice pci_config",
            "PciConfigDevice pci_agp_config",
            "Gmac gmac_state",
            "ns_ati_vblank_timer",
            "pci_shared_display_level",
            "pci_shared_usb_level",
        ):
            with self.subTest(retired_alias=retired_alias):
                self.assertNotIn(retired_alias, frontend)

    def test_frontend_cannot_rebuild_or_mutate_owned_lifecycle(self):
        frontend = read_frontend()
        header = SourceText(
            strip_comments(read_source(SHEEPSHAVER_ROOT / "src/include/newworld_machine.h"))
        )

        for stale_surface in (
            "NewWorldCoreReset",
            "NewWorldCoreBindings",
            "after_openpic_reset",
            "after_display_reset",
            "after_owned_reset",
            "after_display_bind",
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

    def test_bus_wiring_flags_resolved_before_device_config(self):
        """Regression guard for #98 / Wave 3 AWACS split: every *_on bus flag
        declared in newworld_bus_wiring.cpp must retain its resolver assignment
        before device configuration consumes it."""
        bus_wiring = SourceText(
            strip_comments(read_source(SHEEPSHAVER_ROOT / "src/Unix/newworld_bus_wiring.cpp"))
        )

        # Every file-scope bool/atomic<bool> *_on flag variable must be assigned
        # outside its declaration (no dead default-false bus gates).
        declared_flags = sorted(
            set(
                re.findall(
                    r"^(?:static\s+)?(?:std::atomic<\s*bool\s*>|bool)\s+([A-Za-z0-9_]+_on)\s*(?:=|\{)",
                    bus_wiring,
                    re.M,
                )
            )
        )
        self.assertGreater(len(declared_flags), 0)
        for flag in declared_flags:
            with self.subTest(declared_flag=flag):
                assign_pattern = (
                    rf"^(?!\s*(?:static\s+)?(?:std::atomic<\s*bool\s*>|bool)\s+{re.escape(flag)}\b)"
                    rf".*(?:\b{re.escape(flag)}\s*=(?!=)|\b{re.escape(flag)}\.store\()"
                )
                self.requireRegex(assign_pattern, bus_wiring, flags=re.M)

        bringup_start = bus_wiring.index("void ns_newworld_bringup_bus(")
        post_setup_start = bus_wiring.index("void ns_newworld_post_bus_setup(", bringup_start)
        bringup = bus_wiring[bringup_start:post_setup_start]
        post_setup = bus_wiring[post_setup_start:]

        # Explicit regression check for awacs_on = MachineDevAwacsEnabled();
        awacs_resolve = self.requireRegex(
            r"\bawacs_on\s*=\s*MachineDevAwacsEnabled\(\s*\)\s*;", bringup
        )
        awacs_cfg_pos = bringup.index("NewWorldAwacsConfig awacs_cfg = {};")
        awacs_apply_pos = bringup.index("ConfigureAwacs(awacs_cfg)")
        self.assertLess(awacs_resolve.end(), awacs_cfg_pos)
        self.assertLess(awacs_cfg_pos, awacs_apply_pos)

        # Every bring-up/setup *_on flag must be resolved before its consumer config.
        bringup_consumers = {
            "nw_pic_on": ("ns_newworld_configure_core(", "RegisterCoreMMIO("),
            "nw_pic_vwin_on": ("MMIOBusActivate();", "BindRuntime();"),
            "sr_timer_on": ("ns_newworld_configure_core(",),
            "ata_on": ("ns_newworld_configure_storage(", "RegisterStorageMMIO("),
            "atapi_on": ("ns_newworld_configure_storage(", "RegisterStorageMMIO("),
            "ata_dbdma_bind_on": ("RegisterStorageMMIO(",),
            "ata_atapi_dma_on": ("RegisterStorageMMIO(",),
            "ata_disk_dma_on": ("RegisterStorageMMIO(",),
            "usb_on": ("NewWorldUSBConfig usb = {};", "ConfigureUSB(usb)"),
            "usb_hid_mouse_on": ("NewWorldUSBConfig usb = {};", "ConfigureUSB(usb)"),
            "usb_mass_storage_on": ("NewWorldUSBConfig usb = {};", "ConfigureUSB(usb)"),
            "usb_hid_gamepad_virtual_on": ("NewWorldUSBConfig usb = {};", "ConfigureUSB(usb)"),
            "usb_hid_gamepad_on": ("NewWorldUSBConfig usb = {};", "ConfigureUSB(usb)"),
            "ns_native_pointer_trace_on": ("ConfigureUSB(usb)",),
            "usb_ohci_quiet_on": ("usb.quiet_enabled = usb_ohci_quiet_on;", "ConfigureUSB(usb)"),
            "gmac_on": ("NewWorldGmacConfig gmac_cfg = {};", "ConfigureGmac(gmac_cfg)"),
            "pci_scan_on": ("NewWorldPciConfig pci_cfg = {};", "ConfigurePci(pci_cfg)"),
            "awacs_on": ("NewWorldAwacsConfig awacs_cfg = {};", "ConfigureAwacs(awacs_cfg)"),
        }
        post_setup_consumers = {
            "nw_host_irq_on": ("SheepExcHostIrqConfigure();", "nw_host_irq_pic_configure();"),
        }
        helper_resolved_or_runtime = {
            "nw_host_irq_pic_on",  # set in nw_host_irq_pic_configure(), called from post-setup
            "g_pmu_backlight_on",  # runtime callback state updated via pmu_backlight_cb()
        }
        self.assertEqual(
            set(declared_flags),
            (set(bringup_consumers) - {"sr_timer_on"})
            | set(post_setup_consumers)
            | helper_resolved_or_runtime,
        )

        for flag, consumers in bringup_consumers.items():
            with self.subTest(bringup_flag=flag):
                match = self.requireRegex(rf"\b{re.escape(flag)}\s*=(?!=)", bringup)
                for consumer in consumers:
                    self.assertLess(match.end(), bringup.index(consumer))

        for flag, consumers in post_setup_consumers.items():
            with self.subTest(post_setup_flag=flag):
                match = self.requireRegex(rf"\b{re.escape(flag)}\s*=(?!=)", post_setup)
                for consumer in consumers:
                    self.assertLess(match.end(), post_setup.index(consumer))

        pic_cfg_fn_start = bus_wiring.index("void nw_host_irq_pic_configure(")
        pic_cfg_fn_end = bus_wiring.index("void nw_pic_vwin_shadow_reset(", pic_cfg_fn_start)
        pic_cfg_fn = bus_wiring[pic_cfg_fn_start:pic_cfg_fn_end]
        self.requireRegex(r"\bnw_host_irq_pic_on\s*=\s*true\s*;", pic_cfg_fn)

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
