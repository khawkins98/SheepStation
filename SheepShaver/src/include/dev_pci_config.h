/*
 *  dev_pci_config.h - UniNorth PCI configuration-mechanism stub (Machine Layer, #328).
 *
 *  WHY THIS EXISTS (#328, the PCI scan substrate): the funnel disasm (the real
 *  "Read_ConfigSpace_Byte"-family PEF, guest 0x100511c0) computes three MMIO
 *  addresses at runtime as (bus base) + {0x800000, 0xC00000, 0xE00000} -- the
 *  classic PowerPC-Mac PCI host triad: interrupt-ack/special-cycle space,
 *  CONFIG_ADDR, CONFIG_DATA. With base=0xF2000000 (our pci@f2000000 node) that
 *  is 0xF2800000 / 0xF2C00000 / 0xF2E00000. NONE of those are backed by
 *  anything today: two watchpoint boots PROVED a raw touch there is an
 *  immediate, unrecoverable SIGSEGV (ea=0x4000f2800000-style), not a silent
 *  no-op -- so waking any PCI-Family bus scan on this node would crash the
 *  emulator before we ever learn what the scan probes. This device is the
 *  safety-critical half of the substrate: it gives those three ports real
 *  (if minimal) backing so the guest's scan can run to completion and be
 *  OBSERVED, instead of crashing on contact.
 *
 *  SEMANTICS:
 *    - CONFIG_ADDR is a plain 32-bit read/write LATCH (store the value, read
 *      it back unchanged). The main root decodes PCI Mechanism #1. The ATI
 *      AGP root explicitly selects MacRISC CFA0: a byte-swapped, one-hot slot
 *      selector measured from PCILib. The different spelling matters because
 *      treating the Mac selector as a PC address makes a present card vanish.
 *      That root also presents 16/32-bit CONFIG_DATA in little-endian order;
 *      PCILib's byte-reverse operations convert it to ordinary PCI values.
 *    - The ATI AGP root also exposes the UniNorth bridge function at 00:0b.0
 *      when explicitly enabled. Its identity/basic header mirrors the same
 *      bridge published in OF. When this authentic AGP topology is enabled,
 *      both bridge and ATI functions expose the AGP 2.0 capability consumed
 *      by the ROM's real uni-north-agp NDRV. Its status fields are bounded by
 *      the real-machine IOAGPCommandValue oracle; command writes persist so
 *      the driver can verify what it enabled. In plain terms, the advertised
 *      AGP pair now has the standard handshake that makes it usable.
 *    - With no endpoint explicitly enabled, CONFIG_DATA retains v1's empty-bus
 *      behavior: every read is all-ones and every write is ignored.
 *    - PciConfigSetDisplayEnabled(true) exposes one type-0 display function.
 *      Each instance resets to 00:0e.0, whose identity and placement follow
 *      the QEMU oracle, but its display BDF and CONFIG_ADDR/DATA offsets are
 *      independently configurable for a distinct host bridge such as AGP.
 *      1234:1111 and VGA class 0x030000. The production display exposes the
 *      resources it implements: a prefetchable 16 MiB BAR0 framebuffer at
 *      0x81000000 and a non-prefetchable 4 KiB BAR1 control surface at
 *      0x82000000. The default-off coherent ATI-aperture gate instead exposes
 *      a 64 MiB BAR0, the authentic 256-byte PCI-I/O BAR1 alias, and BAR2 at
 *      0x88000000 because the selected disk driver was measured requesting
 *      config register 0x18. Only that tag selection is measured: the base and
 *      16 KiB span are a collision-free capture assignment pending real-iMac
 *      validation. BAR2 is backed only by a traffic census: it returns absent
 *      values and ignores writes, so it cannot forge hardware success. With
 *      coherent ATI apertures, BAR1 is translated through the owning UniNorth
 *      I/O window and dispatched to the first 256 bytes of that same BAR2
 *      model; command then reports both I/O and Memory Space Enable. The
 *      ordinary NewSheep display remains memory-only. Both layouts use fixed
 *      firmware assignments and implement no bus-master behavior. Status
 *      remains clear except for the AGP pair's standard capabilities-list bit;
 *      this bounded model raises none of the error/status conditions.
 *    - PciConfigSetUsbEnabled(true) independently exposes the real-Apple-shaped
 *      OHCI function at 00:1a.0 (106b:003f, class 0c0310), with one fixed 4 KiB
 *      BAR0 at the dev_usb_ohci aperture. Memory and bus-master enables remain set
 *      because the native UIM owns DMA schedule traversal.
 *    - PciConfigSetGmacEnabled(true) exposes the Apple GMAC function at 00:0d.0
 *      (106b:0021 rev 1, class 020000; #2670) with one fixed 2 MiB BAR0 at the
 *      dev_gmac aperture. Memory and bus-master enables stay set: the ROM gmac
 *      lanLib's descriptor rings are bus-master DMA.
 *    - All implemented BARs are fixed firmware-assigned resources. An all-ones
 *      dword write enters sizing-probe mode and returns that BAR's aperture
 *      mask with its attributes preserved. Any ordinary or partial write exits
 *      probe mode but cannot relocate the resource: accepting relocation here
 *      without moving the OF property and backing mapping would create two
 *      contradictory addresses for one device.
 *    - The interrupt-ack/special-cycle port mirrors CONFIG_DATA's read
 *      pattern (all-ones) and ignores writes (a broadcast special cycle has
 *      no reply to give).
 *  FORGE LINE (hard): no gate means no device. The config mechanism's
 *  NS_M18_PCI_SCAN gate does not itself create endpoints; the caller must
 *  separately resolve NS_M18_DISPLAY_DEVICE / NS_M18_DEV_USB and call the setters. The display
 *  defaults ON only for NewWorld after #336 acceptance; explicit =0 preserves
 *  an empty-bus recovery A/B. Every BDF other than the explicitly enabled
 *  00:0e.0, 00:0d.0 and 00:1a.0 functions, plus the explicitly enabled AGP bridge
 *  00:0b.0 and its routed ATI 00:10.0 peer, remains absent/all-ones.
 *
 *  THE LOG IS THE INSTRUMENT: every access is counted and rate-limited
 *  logged ([PCI-CONF] lines, first-20 + every-1000th -- the flood-guard
 *  policy already used elsewhere in this codebase, e.g. sheepshaver_glue.cpp
 *  #324 / the video bridge). CONFIG_ADDR values are decoded (enable bit /
 *  bus / device / function / register) so a scan's probe sequence is
 *  directly legible from the log -- this IS how we finally see what the
 *  scan does, once it can run without crashing.
 *
 *  APERTURE (OURS, computed from the funnel disasm, not an oracle's -- same
 *  Rule-0 caveat as dev_ata/dev_usb_ohci): base=0xF2000000 (our pci node) +
 *  0x800000 (int-ack, span 0x1000) / +0xC00000 (CONFIG_ADDR, span 0x1000) /
 *  +0xE00000 (CONFIG_DATA, span 0x1000) -- "generous page-sized regions" per
 *  spec, not the single 4/8-byte register a real UniNorth exposes, since we
 *  do not yet know the exact byte-lane/offset convention the guest uses
 *  within each port and a page absorbs any reasonable one. All three are
 *  registered directly under the pci@f2000000 node's own window (contained
 *  inside REG_PCI's 0xF2000000+0x02000000 span, mirroring the "most-specific
 *  wins" idiom mmio_bus.h documents for the scc/via/ata siblings inside the
 *  mac-io stub).
 *
 *  The mechanism is enabled by NS_M18_PCI_SCAN or either coherent endpoint.
 *  Reset preserves the original pci@f2000000 contract: display 00:0e.0 and
 *  CONFIG_ADDR/DATA at base + 0xc00000/+0xe00000. Setters opt an independent
 *  instance into another root's routing without changing those defaults.
 */

#ifndef DEV_PCI_CONFIG_H
#define DEV_PCI_CONFIG_H

#include "dev_ati_rage128_probe.h"
#include "mmio_bus.h"

class DeviceStateWriter;
class DeviceStateReader;

struct PciConfigDevice {
	uint32_t base;          // the bus base this instance was reset with (0xF2000000)
	uint32_t config_addr_offset; // CONFIG_ADDR offset from base (default 0xC00000)
	uint32_t config_data_offset; // CONFIG_DATA offset from base (default 0xE00000)
	uint32_t config_addr;   // raw CONFIG_ADDR latch; interpretation is root-specific
	bool uninorth_cfa0;     // MacRISC root-bus one-hot selector, byte-swapped on MMIO
	bool agp_bridge_enabled; // UniNorth AGP bridge identity at 00:0b.0
	uint32_t agp_bridge_command; // guest-selected AGP command, read back by NDRV
	bool agp_gart_base_valid;
	uint32_t agp_gart_base_reg; // UniNorth config 0x8c: page plus size code
	unsigned display_bus;   // independently routed display endpoint BDF
	unsigned display_dev;
	unsigned display_fn;
	bool display_enabled;   // explicit endpoint gate; reset false (empty bus)
	bool display_ati_identity; // #331: 1002:5052 plus capture-only BAR2
	uint16_t display_ati_device_id; // identity-spike override; reset to Rage128
	bool display_ati_apertures; // #331: coherent BAR0 plus authentic I/O BAR1
	uint16_t display_command;
	uint32_t display_agp_command; // guest-selected ATI AGP command
	bool display_bar0_probe;
	bool display_bar1_probe;
	bool display_bar2_probe; // ATI-only 16 KiB register-aperture sizing probe
	bool usb_enabled;       // Apple OHCI endpoint at 00:1a.0
	uint16_t usb_command;
	bool usb_bar0_probe;
	bool gmac_enabled;      // #2670 Apple UniNorth GMAC endpoint at 00:0d.0
	uint16_t gmac_command;
	bool gmac_bar0_probe;

	// Telemetry (bumped under the owning MMIO region's lock; safe to read/log
	// from the read/write callbacks themselves per the existing openpic_bus_*
	// precedent in main_unix.cpp -- rate-limited, not per-access, so the §2g
	// "no stdio on the Mach fault thread" tension stays bounded the same way).
	uint64_t addr_reads, addr_writes;
	uint64_t data_reads, data_writes;
	uint64_t iack_reads, iack_writes;

	bool SaveState(DeviceStateWriter &w) const;
	bool LoadState(DeviceStateReader &r);
};

// Issue #336 display-function identity and fixed-resource contract.
#define PCI_DISPLAY_BUS          0u
#define PCI_DISPLAY_DEV          0x0Eu
#define PCI_DISPLAY_FN           0u
#define PCI_DISPLAY_VENDOR_ID    0x1234u
#define PCI_DISPLAY_DEVICE_ID    0x1111u
#define PCI_ATI_DISPLAY_VENDOR_ID 0x1002u
#define PCI_ATI_DISPLAY_DEVICE_ID 0x5052u
/* Apple OEM Radeon AGP (R100). This ID is selectable only for the bounded
 * driver-attachment spike. Its PCI aperture geometry is source-backed below;
 * uncharacterized BAR2 registers deliberately retain the bounded census
 * behavior rather than pretending Rage128 defaults are R100 reset truth. */
#define PCI_ATI_R100_DISPLAY_DEVICE_ID 0x5144u
/* Apple OEM Rage 128 Pro PF AGP. This experimental identity retains the
 * existing Rage128Pro register and BAR model; it does not imply exact reset
 * behavior beyond that already documented model. */
#define PCI_ATI_RAGE128PF_DISPLAY_DEVICE_ID 0x5046u
#define PCI_DISPLAY_CLASS_CODE   0x030000u
#define PCI_DISPLAY_BAR0_BASE    0x81000000u
#define PCI_DISPLAY_BAR0_SIZE    0x01000000u
#define PCI_DISPLAY_BAR0_FLAGS   0x00000008u /* 32-bit memory, prefetchable */
#define PCI_DISPLAY_BAR0_VALUE   (PCI_DISPLAY_BAR0_BASE | PCI_DISPLAY_BAR0_FLAGS)
#define PCI_DISPLAY_BAR0_PROBE   \
	((~(PCI_DISPLAY_BAR0_SIZE - 1u) & 0xFFFFFFF0u) | PCI_DISPLAY_BAR0_FLAGS)
#define PCI_DISPLAY_BAR1_BASE    0x82000000u
#define PCI_DISPLAY_BAR1_SIZE    0x00001000u
#define PCI_DISPLAY_BAR1_FLAGS   0x00000000u /* 32-bit memory, non-prefetchable */
#define PCI_DISPLAY_BAR1_VALUE   (PCI_DISPLAY_BAR1_BASE | PCI_DISPLAY_BAR1_FLAGS)
#define PCI_DISPLAY_BAR1_PROBE   \
	((~(PCI_DISPLAY_BAR1_SIZE - 1u) & 0xFFFFFFF0u) | PCI_DISPLAY_BAR1_FLAGS)
/* Rage128 BAR0 is one 64 MiB-aligned family containing two 32 MiB views of
 * shared VRAM. APER1 is not PCI BAR1: the hardware's separate BAR1 is a
 * 256-byte PCI-I/O alias of the beginning of BAR2's register bank. Keep it in
 * config space and OF; main_unix.cpp translates it through the selected
 * UniNorth root and aliases it onto BAR2's first 256 bytes. Omitting it shifts
 * BAR2's resource ordinal and changes the driver's input. */
#define PCI_ATI_DISPLAY_BAR0_BASE   0x80000000u
#define PCI_ATI_DISPLAY_BAR0_SIZE   0x04000000u
#define PCI_ATI_DISPLAY_APER_SIZE   0x02000000u
#define PCI_ATI_DISPLAY_APER1_BASE  0x82000000u
#define PCI_ATI_DISPLAY_SCREEN_OFFSET 0x00008000u
#define PCI_ATI_DISPLAY_SCREEN_BASE \
	(PCI_ATI_DISPLAY_APER1_BASE + PCI_ATI_DISPLAY_SCREEN_OFFSET)
#define PCI_ATI_DISPLAY_BAR0_VALUE \
	(PCI_ATI_DISPLAY_BAR0_BASE | PCI_DISPLAY_BAR0_FLAGS)
#define PCI_ATI_DISPLAY_BAR0_PROBE \
	((~(PCI_ATI_DISPLAY_BAR0_SIZE - 1u) & 0xFFFFFFF0u) | \
	 PCI_DISPLAY_BAR0_FLAGS)
#define PCI_ATI_DISPLAY_BAR1_BASE  0x00000400u
#define PCI_ATI_DISPLAY_BAR1_SIZE  0x00000100u
#define PCI_ATI_DISPLAY_BAR1_FLAGS 0x00000001u /* PCI I/O-space BAR */
#define PCI_ATI_DISPLAY_BAR1_VALUE \
	(PCI_ATI_DISPLAY_BAR1_BASE | PCI_ATI_DISPLAY_BAR1_FLAGS)
#define PCI_ATI_DISPLAY_BAR1_PROBE \
	((~(PCI_ATI_DISPLAY_BAR1_SIZE - 1u) & 0xFFFFFFFCu) | \
	 PCI_ATI_DISPLAY_BAR1_FLAGS)
#define PCI_ATI_DISPLAY_BAR2_BASE  ATI_RAGE128_BAR2_BASE
#define PCI_ATI_DISPLAY_BAR2_SIZE  ATI_RAGE128_BAR2_SIZE
#define PCI_ATI_DISPLAY_BAR2_FLAGS 0x00000000u /* 32-bit memory, non-prefetchable */
#define PCI_ATI_DISPLAY_BAR2_VALUE \
	(PCI_ATI_DISPLAY_BAR2_BASE | PCI_ATI_DISPLAY_BAR2_FLAGS)
#define PCI_ATI_DISPLAY_BAR2_PROBE \
	((~(PCI_ATI_DISPLAY_BAR2_SIZE - 1u) & 0xFFFFFFF0u) | PCI_ATI_DISPLAY_BAR2_FLAGS)
/* Real-hardware-tested R100 QD masks differ from Rage128 even when the board
 * carries only 32 MiB VRAM: BAR0 decodes two 64 MiB apertures and BAR2 decodes
 * 512 KiB. Only BAR2's first 16 KiB register image is modeled. Keeping decode
 * size separate prevents the PCI resource claim from forging register state. */
#define PCI_ATI_R100_VRAM_SIZE       0x02000000u
#define PCI_ATI_R100_BAR0_SIZE       0x08000000u
#define PCI_ATI_R100_APER_SIZE       0x04000000u
#define PCI_ATI_R100_APER1_BASE      0x84000000u
/* Rage6ag derives the AGP window start from the two framebuffer apertures,
 * not from BAR2 even though this capture topology assigns both address spaces
 * the same numeric base. The authentic driver later writes this value into
 * MC_AGP_LOCATION; naming it keeps the firmware-entry read and CP translation
 * tied to the same resource graph. */
#define PCI_ATI_R100_AGP_BASE \
	(PCI_ATI_R100_APER1_BASE + PCI_ATI_R100_APER_SIZE)
#define PCI_ATI_R100_MC_AGP_LOCATION \
	(0xffff0000u | (PCI_ATI_R100_AGP_BASE >> 16))
#define PCI_ATI_R100_SCREEN_BASE \
	(PCI_ATI_R100_APER1_BASE + PCI_ATI_DISPLAY_SCREEN_OFFSET)
#define PCI_ATI_R100_BAR0_PROBE \
	((~(PCI_ATI_R100_BAR0_SIZE - 1u) & 0xFFFFFFF0u) | \
	 PCI_DISPLAY_BAR0_FLAGS)
#define PCI_ATI_R100_BAR2_SIZE       0x00080000u
#define PCI_ATI_R100_BAR2_PROBE \
	((~(PCI_ATI_R100_BAR2_SIZE - 1u) & 0xFFFFFFF0u) | \
	 PCI_ATI_DISPLAY_BAR2_FLAGS)
#define PCI_DISPLAY_INTERRUPT_PIN 1u /* INTA */

/* The bridge function is the config-space counterpart of OF's
 * uni-north-agp@b node. The real PowerBook6,4 oracle supplies 106b:0034. */
#define PCI_AGP_BRIDGE_BUS          0u
#define PCI_AGP_BRIDGE_DEV          0x0bu
#define PCI_AGP_BRIDGE_FN           0u
#define PCI_AGP_BRIDGE_VENDOR_ID    0x106bu
#define PCI_AGP_BRIDGE_DEVICE_ID    0x0034u
#define PCI_AGP_BRIDGE_CLASS_CODE   0x060000u

/* The ROM NDRV requires PCI capability ID 2 on both AGP peers. The real
 * PowerBook oracle reports IOAGPCommandValue 0x07000304: request depth 7,
 * sideband + AGP enabled, and 4x selected. Advertising the corresponding
 * common support mask makes that guest-selected value derivable, not forged. */
#define PCI_AGP_CAP_ID               0x02u
#define PCI_AGP_CAP_VERSION_2_0      0x00200000u
#define PCI_AGP_STATUS_CAP_LIST      0x00100000u
#define PCI_AGP_STATUS_ORACLE        0x07000207u
#define PCI_AGP_COMMAND_ORACLE       0x07000304u
#define PCI_AGP_BRIDGE_CAP_OFFSET    0x40u
#define PCI_ATI_DISPLAY_CAP_OFFSET   0x50u

/* Real-Apple-shaped OHCI identity/BDF; BAR0 backs dev_usb_ohci.cpp. */
#define PCI_USB_BUS              0u
#define PCI_USB_DEV              0x1Au
#define PCI_USB_FN               0u
#define PCI_USB_VENDOR_ID        0x106Bu
#define PCI_USB_DEVICE_ID        0x003Fu
#define PCI_USB_CLASS_CODE       0x0C0310u
#define PCI_USB_BAR0_BASE        0xF3030000u
#define PCI_USB_BAR0_SIZE        0x00001000u
#define PCI_USB_BAR0_VALUE       PCI_USB_BAR0_BASE
#define PCI_USB_BAR0_PROBE       0xFFFFF000u
#define PCI_USB_INTERRUPT_PIN    1u /* INTA */

/* #2670 B2: Apple UniNorth GMAC (Sun GEM) identity, the function QEMU mac99
 * instantiates as `sungem` (vendor/device/revision/class, status bits, MIN_GNT
 * and MAX_LAT copied from that model's config space, BAR0 decode 2 MiB). BDF
 * 00:0d.0 is QEMU's slot for it when no other device precedes it on the main
 * bus (the #2666 oracle's `info pci`); its INTA swizzles to UniNorth output 1
 * = OpenPIC source 0x1c, the GMAC source our open-pic map already carries.
 * BAR0's ADDRESS is ours: QEMU's OpenBIOS assigned 0x82200000, which lies inside
 * our ATI BAR0 family (0x80000000+64 MiB). 0x8A000000 is 2 MiB-aligned, inside
 * the bridge's 0x80000000+256 MiB memory window, and clear of every display,
 * ATI and R100 resource. BAR0 backs dev_gmac.cpp. */
#define PCI_GMAC_BUS             0u
#define PCI_GMAC_DEV             0x0Du
#define PCI_GMAC_FN              0u
#define PCI_GMAC_VENDOR_ID       0x106Bu
#define PCI_GMAC_DEVICE_ID       0x0021u
#define PCI_GMAC_REVISION        0x01u
#define PCI_GMAC_CLASS_CODE      0x020000u
#define PCI_GMAC_STATUS          0x02A0u /* fast back-to-back, DEVSEL medium, 66 MHz */
#define PCI_GMAC_MIN_GNT         0x40u
#define PCI_GMAC_MAX_LAT         0x40u
#define PCI_GMAC_BAR0_BASE       0x8A000000u
#define PCI_GMAC_BAR0_SIZE       0x00200000u
#define PCI_GMAC_BAR0_VALUE      PCI_GMAC_BAR0_BASE /* 32-bit, non-prefetchable */
#define PCI_GMAC_BAR0_PROBE      (~(PCI_GMAC_BAR0_SIZE - 1u))
#define PCI_GMAC_INTERRUPT_PIN   1u /* INTA */

extern void PciConfigReset(PciConfigDevice *d, uint32_t bus_base);
extern void PciConfigSetConfigPortOffsets(PciConfigDevice *d,
	uint32_t addr_offset, uint32_t data_offset);
extern void PciConfigSetUniNorthCfa0(PciConfigDevice *d, bool enabled);
extern void PciConfigSetAgpBridgeEnabled(PciConfigDevice *d, bool enabled);
extern void PciConfigSetDisplayBdf(PciConfigDevice *d,
	unsigned bus, unsigned dev, unsigned fn);
extern void PciConfigSetDisplayEnabled(PciConfigDevice *d, bool enabled);
extern void PciConfigSetDisplayAtiIdentity(PciConfigDevice *d, bool enabled);
extern void PciConfigSetDisplayAtiDeviceId(PciConfigDevice *d, uint16_t device_id);
extern void PciConfigSetDisplayAtiApertures(PciConfigDevice *d, bool enabled);
extern void PciConfigSetUsbEnabled(PciConfigDevice *d, bool enabled);
extern void PciConfigSetGmacEnabled(PciConfigDevice *d, bool enabled);
extern bool PciConfigGetAgpGartBase(const PciConfigDevice *d,
	uint32_t *phys_addr);

// CONFIG_ADDR port (bus_base + configured offset): callbacks for MMIOBusRegister.
extern uint64_t PciConfigAddrRead(void *opaque, uint32_t addr, unsigned size);
extern void     PciConfigAddrWrite(void *opaque, uint32_t addr, unsigned size, uint64_t value);

// CONFIG_DATA port (bus_base + configured offset): selected function or absent/all-ones.
extern uint64_t PciConfigDataRead(void *opaque, uint32_t addr, unsigned size);
extern void     PciConfigDataWrite(void *opaque, uint32_t addr, unsigned size, uint64_t value);

// Interrupt-ack / special-cycle port (bus_base + 0x800000): same all-ones/ignore shape.
extern uint64_t PciConfigIackRead(void *opaque, uint32_t addr, unsigned size);
extern void     PciConfigIackWrite(void *opaque, uint32_t addr, unsigned size, uint64_t value);

// Decode a CONFIG_ADDR (Mechanism #1: enable<<31 | bus<<16 | dev<<11 | fn<<8 | reg)
// into its fields. Returns false (all fields 0) if the enable bit isn't set.
struct PciConfigAddrFields { bool enabled; unsigned bus, dev, fn, reg; };
extern PciConfigAddrFields PciConfigDecodeAddr(uint32_t config_addr);

#endif
