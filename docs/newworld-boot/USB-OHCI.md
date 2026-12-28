# NewWorld USB OHCI contract

> **Status:** verified product contract · **Updated:** 2026-12-02
> **Why this exists:** Preserve the durable USB facts after archiving the completed [#480](https://github.com/khawkins98/NewSheep/issues/480)
> investigation. The full measurement trail is historical evidence, not a current work queue; it
> contained Apple ROM disassembly, so [its stub](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-08/planning/newsheep/2026-07-30-480-step2-binding-channel.md)
> names where the private copy survives.

NewSheep's NewWorld profile exposes a bounded PCI OHCI controller and a boot-compatible USB HID
mouse. Mac OS loads its real USB family and UIM, enumerates the emulated mouse, and owns the normal
control and periodic transfer path. USB is the NewWorld default; `mousebus=adb` remains the explicit
fallback. This is a narrow compatibility model, not general USB emulation.

## Machine contract

| Surface | Contract |
|---|---|
| Device tree | `/pci@f2000000/usb@1a` |
| PCI identity | BDF `00:1a.0`, Apple `106b:003f`, class `0c0310` |
| Registers | one 4 KiB BAR at guest aperture `0xF3030000`; OHCI little-endian semantics |
| Interrupt | PCI INTA / OpenPIC source `0x1d`, shared with display through DriverServices delegation |
| Guest owner | Mac OS ROM OHCI UIM reached through `GetDriverForDevice` and `USBAddBus` |
| Emulated device | one full-speed HID mouse, five-byte Report Protocol and three-byte Boot Protocol |

The `compatible` value `pciclass,0c0310` and coherent PCI `assigned-addresses` are both
load-bearing. A mac-io child or the earlier bare `ohci` identity does not satisfy the guest's driver
binding contract. The bus wrapper performs the PPC-to-OHCI value conversion; byte-reversed list
pointers leave HCFS in RESET.

## Implemented transfer boundary

The bounded engine supports the control and periodic ED/TD work required for enumeration and HID
reports. It implements HCCA FrameNumber and DoneHead writeback, WDH/RHSC/SF delivery,
HcCommandStatus write-to-set behavior, CurrentED/CLF resumption, the full three-bit
DelayInterrupt counter, and ACKed short-packet toggle carry.

Mac OS 9.2.2 uses signed 16-bit relative axes at the same 10 ms interval (#270).
Choose **8-bit (compatibility)** in Mouse & Keyboard (`usbmouse16bit false`) for
the legacy three-byte layout. An explicit `NS_USB_HID_16BIT` overrides that
preference at launch. Only the literal value `0` selects 8-bit reports.
Snapshot restore requires matching descriptor widths, including in Boot Protocol.
Use the rollback setting for legacy UHM0 v1 snapshots.

The verified enumeration reaches device, configuration, HID report, and `SET_PROTOCOL` requests.
VNC-driven motion and button reports reach the Mac cursor, including opening the Apple menu. The
explicit ADB arm reaches Finder without connecting the USB mouse.

## Experimental Mass Storage boundary ([#456](https://github.com/khawkins98/NewSheep/issues/456))

The controller also has a default-unbound Bulk-Only transport foundation for a generic removable
direct-access device. Its host backend, descriptors, CBW/CSW state machine, bounded READ(10) and
WRITE(10), SCSI sense, and OHCI bulk-list execution are native-tested. This is infrastructure, not
product support: SiliconSheep does not expose it and ordinary NewWorld boots attach no storage
device.

The exact diagnostic attachment requires both `NS_M18_USB_MASS_STORAGE=1` and a non-empty
`NS_M18_USB_MASS_STORAGE_IMAGE`. Media defaults to read-only; the separate
`NS_M18_USB_MASS_STORAGE_WRITABLE=1` experiment opts into host writes. Images must be non-empty and
an exact multiple of 512 bytes. These gates exist to measure the real guest driver frontier, not to
provide an undocumented alternative to SiliconSheep's supported removable ATA Exchange Disk.

On the q314 Mac OS 9.2.1 volume, the 2026-08-13 live probe reached Finder, reset port 2, and assigned
USB address 79. It did **not** select a configuration or send a CBW (`configured=0`, `cbw=0`). This
verifies controller routing and first-stage enumeration only. Whether a different installed guest
driver set or a more exact period device identity reaches Bulk-Only commands remains unresolved;
do not infer a working disk, a mount, or missing block transport from this result.

## Evidence boundary

Verified runs established Finder, complete HID setup, balanced interrupt service, zero
DMA/malformed-list failures, exact input-unit delivery, and visible cursor/button behavior. Those
measurements license the mouse path only. They do **not** license:

- arbitrary USB devices;
- general bulk or isochronous schedules beyond the default-off Mass Storage test seam;
- general OHCI conformance beyond exercised operations;
- invented guest completion, readiness, or driver state.

For current work, use [HANDOFF](../dev/HANDOFF.md). For pinned guest addresses and probe ownership, use
[ADDRESS-CODEX](ADDRESS-CODEX.md). The archived [#480](https://github.com/khawkins98/NewSheep/issues/480) trail is now a stub; its full text survives in
the private maintainer repository's history at commit `3e80ea4b12900260ae8c0400286cb925892d4baa`,
cited in the stub. Consult it only when checking a historical hypothesis or reproducing its exact
evidence.
