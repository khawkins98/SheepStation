/*
 * test_dev_pci_config.cpp - Focused PCI config-space tests for issues #336/#331.
 *
 * This is a register-level test: no emulator, OF node, framebuffer MMIO, or
 * control-register model participates. It pins the endpoint gate/absence
 * boundary, QEMU-proven identity and BDF, type-0 header shape, command/status
 * behavior, the fixed prefetchable BAR0 probe contract, and independent PCI
 * versus AGP root routing.
 */
#include "dev_pci_config.h"

#include <assert.h>
#include <stdio.h>

static int n_pass;
#define CHECK(cond) do { assert(cond); n_pass++; } while (0)

#define BASE      0xF2000000u
#define ADDR_PORT (BASE + 0xC00000u)
#define DATA_PORT (BASE + 0xE00000u)
#define AGP_BASE      0xF0000000u
#define AGP_ADDR_PORT 0xF0800000u
#define AGP_DATA_PORT 0xF0C00000u

static PciConfigDevice pci;
static PciConfigDevice agp;

static uint32_t config_addr(unsigned bus, unsigned dev, unsigned fn, unsigned reg)
{
	return 0x80000000u | ((bus & 0xFFu) << 16) | ((dev & 0x1Fu) << 11) |
	       ((fn & 7u) << 8) | (reg & 0xFCu);
}

static uint32_t uninorth_cfa0(unsigned dev, unsigned fn, unsigned reg)
{
	uint32_t logical = (1u << dev) | ((fn & 7u) << 8) | (reg & 0xfcu);
	return ((logical & 0x000000ffu) << 24) | ((logical & 0x0000ff00u) << 8) |
	       ((logical & 0x00ff0000u) >> 8) | ((logical & 0xff000000u) >> 24);
}

static void select_config(unsigned bus, unsigned dev, unsigned fn, unsigned reg)
{
	PciConfigAddrWrite(&pci, ADDR_PORT, 4, config_addr(bus, dev, fn, reg));
}

static uint32_t rd32(unsigned reg)
{
	select_config(PCI_DISPLAY_BUS, PCI_DISPLAY_DEV, PCI_DISPLAY_FN, reg);
	return (uint32_t)PciConfigDataRead(&pci, DATA_PORT, 4);
}

static uint16_t rd16(unsigned reg)
{
	select_config(PCI_DISPLAY_BUS, PCI_DISPLAY_DEV, PCI_DISPLAY_FN, reg);
	return (uint16_t)PciConfigDataRead(&pci, DATA_PORT + (reg & 3u), 2);
}

static uint8_t rd8(unsigned reg)
{
	select_config(PCI_DISPLAY_BUS, PCI_DISPLAY_DEV, PCI_DISPLAY_FN, reg);
	return (uint8_t)PciConfigDataRead(&pci, DATA_PORT + (reg & 3u), 1);
}

static void wr32(unsigned reg, uint32_t value)
{
	select_config(PCI_DISPLAY_BUS, PCI_DISPLAY_DEV, PCI_DISPLAY_FN, reg);
	PciConfigDataWrite(&pci, DATA_PORT, 4, value);
}

static void wr16(unsigned reg, uint16_t value)
{
	select_config(PCI_DISPLAY_BUS, PCI_DISPLAY_DEV, PCI_DISPLAY_FN, reg);
	PciConfigDataWrite(&pci, DATA_PORT + (reg & 3u), 2, value);
}

static uint32_t usb_rd32(unsigned reg)
{
	select_config(PCI_USB_BUS, PCI_USB_DEV, PCI_USB_FN, reg);
	return (uint32_t)PciConfigDataRead(&pci, DATA_PORT, 4);
}

static void usb_wr32(unsigned reg, uint32_t value)
{
	select_config(PCI_USB_BUS, PCI_USB_DEV, PCI_USB_FN, reg);
	PciConfigDataWrite(&pci, DATA_PORT, 4, value);
}

static uint32_t gmac_rd32(unsigned reg)
{
	select_config(PCI_GMAC_BUS, PCI_GMAC_DEV, PCI_GMAC_FN, reg);
	return (uint32_t)PciConfigDataRead(&pci, DATA_PORT, 4);
}

static void gmac_wr32(unsigned reg, uint32_t value)
{
	select_config(PCI_GMAC_BUS, PCI_GMAC_DEV, PCI_GMAC_FN, reg);
	PciConfigDataWrite(&pci, DATA_PORT, 4, value);
}

int main(void)
{
	PciConfigReset(&pci, BASE);

	/* Reset is an empty bus: the mechanism gate alone cannot forge hardware. */
	CHECK(!pci.display_enabled);
	select_config(PCI_DISPLAY_BUS, PCI_DISPLAY_DEV, PCI_DISPLAY_FN, 0);
	CHECK(PciConfigDataRead(&pci, DATA_PORT, 1) == 0xFFu);
	CHECK(PciConfigDataRead(&pci, DATA_PORT, 2) == 0xFFFFu);
	CHECK(PciConfigDataRead(&pci, DATA_PORT, 4) == 0xFFFFFFFFu);

	/* CONFIG_ADDR decoding follows mechanism #1 and dword-aligns the register. */
	{
		PciConfigAddrFields f = PciConfigDecodeAddr(config_addr(0x5A, 0x1D, 6, 0xAB));
		CHECK(f.enabled && f.bus == 0x5A && f.dev == 0x1D && f.fn == 6);
		CHECK(f.reg == 0xA8);
		f = PciConfigDecodeAddr(0x001234FFu);
		CHECK(!f.enabled && f.bus == 0 && f.dev == 0 && f.fn == 0 && f.reg == 0);
	}

	PciConfigSetDisplayEnabled(&pci, true);
	CHECK(pci.display_enabled);

	/* Exactly 00:0e.0 exists. Every other BDF (and disabled cycles) is absent. */
	select_config(0, PCI_DISPLAY_DEV - 1, 0, 0);
	CHECK(PciConfigDataRead(&pci, DATA_PORT, 4) == 0xFFFFFFFFu);
	select_config(1, PCI_DISPLAY_DEV, 0, 0);
	CHECK(PciConfigDataRead(&pci, DATA_PORT, 4) == 0xFFFFFFFFu);
	select_config(0, PCI_DISPLAY_DEV, 1, 0);
	CHECK(PciConfigDataRead(&pci, DATA_PORT, 4) == 0xFFFFFFFFu);
	PciConfigAddrWrite(&pci, ADDR_PORT, 4,
	                   config_addr(0, PCI_DISPLAY_DEV, 0, 0) & ~0x80000000u);
	CHECK(PciConfigDataRead(&pci, DATA_PORT, 4) == 0xFFFFFFFFu);

	/* QEMU-proven identity, plus byte/word lane behavior. */
	CHECK(rd32(0x00) == 0x11111234u);
	CHECK(rd16(0x00) == PCI_DISPLAY_VENDOR_ID);
	CHECK(rd16(0x02) == PCI_DISPLAY_DEVICE_ID);
	CHECK(rd8(0x00) == 0x34u);
	CHECK(rd8(0x01) == 0x12u);
	CHECK(rd8(0x02) == 0x11u);
	CHECK(rd8(0x03) == 0x11u);

	/*
	 * #331's measured follow-up adds only the BAR2 resource which the selected
	 * disk driver requests by config-register tag 0x18.
	 */
	PciConfigSetDisplayAtiIdentity(&pci, true);
	CHECK(rd32(0x00) == 0x50521002u);
	/* The R100 spike may alter identity, but it must not silently alter the
	 * still-Rage128 resource carrier. */
	PciConfigSetDisplayAtiDeviceId(&pci, PCI_ATI_R100_DISPLAY_DEVICE_ID);
	CHECK(rd32(0x00) == 0x51441002u);
	CHECK(rd32(0x18) == PCI_ATI_DISPLAY_BAR2_VALUE);
	PciConfigSetDisplayAtiApertures(&pci, true);
	wr32(0x10, 0xffffffffu);
	CHECK(rd32(0x10) == PCI_ATI_R100_BAR0_PROBE);
	wr32(0x10, PCI_ATI_DISPLAY_BAR0_BASE);
	wr32(0x18, 0xffffffffu);
	CHECK(rd32(0x18) == PCI_ATI_R100_BAR2_PROBE);
	wr32(0x18, PCI_ATI_DISPLAY_BAR2_BASE);
	PciConfigSetDisplayAtiApertures(&pci, false);
	PciConfigSetDisplayAtiDeviceId(&pci, PCI_ATI_RAGE128PF_DISPLAY_DEVICE_ID);
	CHECK(rd32(0x00) == 0x50461002u);
	CHECK(rd32(0x18) == PCI_ATI_DISPLAY_BAR2_VALUE);
	PciConfigSetDisplayAtiDeviceId(&pci, PCI_ATI_DISPLAY_DEVICE_ID);
	CHECK(rd32(0x00) == 0x50521002u);
	CHECK(rd32(0x10) == PCI_DISPLAY_BAR0_VALUE);
	CHECK(rd32(0x14) == PCI_DISPLAY_BAR1_VALUE);
	CHECK(rd32(0x18) == PCI_ATI_DISPLAY_BAR2_VALUE);
	CHECK(PCI_ATI_DISPLAY_BAR2_VALUE == 0x88000000u);
	CHECK(PCI_ATI_DISPLAY_BAR2_PROBE == 0xffffc000u);
	wr32(0x18, 0xffffffffu);
	CHECK(rd32(0x18) == PCI_ATI_DISPLAY_BAR2_PROBE);
	wr32(0x18, 0x90000000u);
	CHECK(rd32(0x18) == PCI_ATI_DISPLAY_BAR2_VALUE);
	/* A partial write exits sizing mode but cannot relocate the fixed BAR. */
	wr32(0x18, 0xffffffffu);
	select_config(PCI_DISPLAY_BUS, PCI_DISPLAY_DEV, PCI_DISPLAY_FN, 0x18);
	PciConfigDataWrite(&pci, DATA_PORT + 2, 1, 0x55);
	CHECK(rd32(0x18) == PCI_ATI_DISPLAY_BAR2_VALUE);

	/* The coherent Rage128 topology is a separate default-off step. BAR0
	 * becomes the complete 64 MiB APER family. APER1 is memory within BAR0;
	 * config BAR1 remains the authentic 256-byte PCI-I/O register alias. */
	PciConfigSetDisplayAtiApertures(&pci, true);
	CHECK(pci.display_ati_apertures);
	CHECK(rd16(0x04) == 0x0003u); /* fixed BAR1 I/O + BAR0/BAR2 memory decode */
	CHECK(PCI_ATI_DISPLAY_BAR0_VALUE == 0x80000008u);
	CHECK(PCI_ATI_DISPLAY_BAR0_PROBE == 0xfc000008u);
	CHECK(rd32(0x10) == PCI_ATI_DISPLAY_BAR0_VALUE);
	wr32(0x10, 0xffffffffu);
	CHECK(rd32(0x10) == PCI_ATI_DISPLAY_BAR0_PROBE);
	wr32(0x10, PCI_ATI_DISPLAY_BAR0_BASE);
	CHECK(rd32(0x10) == PCI_ATI_DISPLAY_BAR0_VALUE);
	CHECK(PCI_ATI_DISPLAY_BAR1_VALUE == 0x00000401u);
	CHECK(PCI_ATI_DISPLAY_BAR1_PROBE == 0xffffff01u);
	CHECK(rd32(0x14) == PCI_ATI_DISPLAY_BAR1_VALUE);
	wr32(0x14, 0xffffffffu);
	CHECK(rd32(0x14) == PCI_ATI_DISPLAY_BAR1_PROBE);
	wr32(0x14, PCI_ATI_DISPLAY_BAR1_BASE);
	CHECK(rd32(0x14) == PCI_ATI_DISPLAY_BAR1_VALUE);
	CHECK(rd32(0x18) == PCI_ATI_DISPLAY_BAR2_VALUE);
	PciConfigSetDisplayAtiApertures(&pci, false);
	CHECK(!pci.display_ati_apertures);
	CHECK(rd16(0x04) == 0x0002u);
	CHECK(rd32(0x10) == PCI_DISPLAY_BAR0_VALUE);
	CHECK(rd32(0x14) == PCI_DISPLAY_BAR1_VALUE);
	PciConfigSetDisplayAtiIdentity(&pci, false);
	CHECK(rd32(0x00) == 0x11111234u);
	CHECK(rd32(0x18) == 0);
	PciConfigSetDisplayAtiApertures(&pci, true);
	CHECK(!pci.display_ati_apertures); /* identity is a hard prerequisite */

	/* revision=0, prog-if=0, VGA subclass=0, display class=3, type-0 header. */
	CHECK(rd32(0x08) == 0x03000000u);
	CHECK(rd8(0x08) == 0);
	CHECK(rd8(0x09) == 0);
	CHECK(rd8(0x0A) == 0);
	CHECK(rd8(0x0B) == 3);
	CHECK(rd32(0x0C) == 0);
	CHECK(rd8(0x0E) == 0);

	/* Fixed scanout permanently decodes memory; no I/O/master claims. */
	CHECK(rd32(0x04) == 0x00000002u);
	wr16(0x04, 0xFFFFu);
	CHECK(rd16(0x04) == 0x0002u);
	CHECK(rd16(0x06) == 0);
	wr32(0x04, 0xFFFFFFFFu);
	CHECK(rd32(0x04) == 0x00000002u);
	wr16(0x06, 0xFFFFu);
	CHECK(rd16(0x06) == 0);
	wr16(0x04, 0);
	CHECK(rd16(0x04) == 0x0002u);

	/* BAR0: fixed prefetchable 16 MiB aperture and standard sizing probe. */
	CHECK(PCI_DISPLAY_BAR0_VALUE == 0x81000008u);
	CHECK(PCI_DISPLAY_BAR0_PROBE == 0xFF000008u);
	CHECK(rd32(0x10) == PCI_DISPLAY_BAR0_VALUE);
	wr32(0x10, 0xFFFFFFFFu);
	CHECK(rd32(0x10) == PCI_DISPLAY_BAR0_PROBE);
	wr32(0x10, PCI_DISPLAY_BAR0_BASE);
	CHECK(rd32(0x10) == PCI_DISPLAY_BAR0_VALUE);
	wr32(0x10, 0x83ABCDEFu);
	CHECK(rd32(0x10) == PCI_DISPLAY_BAR0_VALUE); /* relocation is ignored */
	/* Partial writes also exit probe mode without changing the fixed resource. */
	wr32(0x10, 0xFFFFFFFFu);
	select_config(PCI_DISPLAY_BUS, PCI_DISPLAY_DEV, PCI_DISPLAY_FN, 0x10);
	PciConfigDataWrite(&pci, DATA_PORT + 2, 1, 0x55);
	CHECK(rd32(0x10) == PCI_DISPLAY_BAR0_VALUE);

	/* BAR1: fixed non-prefetchable 4 KiB control aperture. */
	CHECK(PCI_DISPLAY_BAR1_VALUE == 0x82000000u);
	CHECK(PCI_DISPLAY_BAR1_PROBE == 0xfffff000u);
	CHECK(rd32(0x14) == PCI_DISPLAY_BAR1_VALUE);
	wr32(0x14, 0xFFFFFFFFu);
	CHECK(rd32(0x14) == PCI_DISPLAY_BAR1_PROBE);
	wr32(0x14, PCI_DISPLAY_BAR1_BASE);
	CHECK(rd32(0x14) == PCI_DISPLAY_BAR1_VALUE);
	wr32(0x14, 0x8abcdef0u);
	CHECK(rd32(0x14) == PCI_DISPLAY_BAR1_VALUE);

	/* BAR2 remains absent for the production NewSheep display identity. */
	CHECK(rd32(0x18) == 0);

	/* Firmware leaves Interrupt Line unknown and advertises the real INTA pin. */
	CHECK(rd8(0x3c) == 0xffu);
	CHECK(rd8(0x3d) == PCI_DISPLAY_INTERRUPT_PIN);
	CHECK(rd32(0x3c) == 0x000001ffu);
	wr32(0x18, 0xFFFFFFFFu);
	CHECK(rd32(0x18) == 0);

	/* The USB gate independently exposes a real-Apple-shaped OHCI function. */
	select_config(PCI_USB_BUS, PCI_USB_DEV, PCI_USB_FN, 0);
	CHECK(PciConfigDataRead(&pci, DATA_PORT, 4) == 0xFFFFFFFFu);
	PciConfigSetUsbEnabled(&pci, true);
	CHECK(usb_rd32(0x00) == 0x003F106Bu);
	CHECK(usb_rd32(0x04) == 0x00000006u);
	CHECK(usb_rd32(0x08) == 0x0C031000u);
	CHECK(usb_rd32(0x0C) == 0);
	CHECK(usb_rd32(0x10) == PCI_USB_BAR0_VALUE);
	usb_wr32(0x10, 0xFFFFFFFFu);
	CHECK(usb_rd32(0x10) == PCI_USB_BAR0_PROBE);
	usb_wr32(0x10, 0x90000000u);
	CHECK(usb_rd32(0x10) == PCI_USB_BAR0_VALUE);
	CHECK(usb_rd32(0x14) == 0);
	CHECK(usb_rd32(0x3C) == 0x000001FFu);
	usb_wr32(0x04, 0);
	CHECK(usb_rd32(0x04) == 0x00000006u);
	select_config(PCI_USB_BUS, PCI_USB_DEV, 1, 0);
	CHECK(PciConfigDataRead(&pci, DATA_PORT, 4) == 0xFFFFFFFFu);
	PciConfigSetUsbEnabled(&pci, false);
	select_config(PCI_USB_BUS, PCI_USB_DEV, PCI_USB_FN, 0);
	CHECK(PciConfigDataRead(&pci, DATA_PORT, 4) == 0xFFFFFFFFu);

	/* #2670 B2: the GMAC gate exposes QEMU sungem's config identity at 00:0d.0. */
	select_config(PCI_GMAC_BUS, PCI_GMAC_DEV, PCI_GMAC_FN, 0);
	CHECK(PciConfigDataRead(&pci, DATA_PORT, 4) == 0xFFFFFFFFu);   /* gate off: absent */
	PciConfigSetGmacEnabled(&pci, true);
	CHECK(gmac_rd32(0x00) == 0x0021106Bu);
	CHECK(gmac_rd32(0x04) == 0x02A00006u);          /* status | memory+bus-master */
	CHECK(gmac_rd32(0x08) == 0x02000001u);          /* class 020000, revision 1 */
	CHECK(gmac_rd32(0x0C) == 0);
	CHECK(gmac_rd32(0x10) == PCI_GMAC_BAR0_VALUE);
	gmac_wr32(0x10, 0xFFFFFFFFu);
	CHECK(gmac_rd32(0x10) == 0xFFE00000u);          /* 2 MiB, 32-bit, non-prefetchable */
	gmac_wr32(0x10, 0x90000000u);
	CHECK(gmac_rd32(0x10) == PCI_GMAC_BAR0_VALUE);  /* fixed resource: no relocation */
	CHECK(gmac_rd32(0x14) == 0 && gmac_rd32(0x2C) == 0);
	CHECK(gmac_rd32(0x3C) == 0x404001FFu);          /* MAX_LAT, MIN_GNT, INTA */
	gmac_wr32(0x04, 0);
	CHECK(gmac_rd32(0x04) == 0x02A00006u);
	CHECK(usb_rd32(0x00) == 0xFFFFFFFFu);           /* independent of the USB gate */
	select_config(PCI_GMAC_BUS, PCI_GMAC_DEV, 1, 0);
	CHECK(PciConfigDataRead(&pci, DATA_PORT, 4) == 0xFFFFFFFFu);
	PciConfigSetGmacEnabled(&pci, false);
	CHECK(gmac_rd32(0x00) == 0xFFFFFFFFu);

	/* Disabling the endpoint restores all-ones absence without touching the bus. */
	PciConfigSetDisplayEnabled(&pci, false);
	CHECK(!pci.display_enabled);
	select_config(PCI_DISPLAY_BUS, PCI_DISPLAY_DEV, PCI_DISPLAY_FN, 0);
	CHECK(PciConfigDataRead(&pci, DATA_PORT, 4) == 0xFFFFFFFFu);

	/* Re-enable is a device reset: default BAR assignments and command return. */
	PciConfigSetDisplayEnabled(&pci, true);
	CHECK(rd32(0x04) == 0x00000002u);
	CHECK(rd32(0x10) == PCI_DISPLAY_BAR0_VALUE);
	CHECK(rd32(0x14) == PCI_DISPLAY_BAR1_VALUE);
	CHECK(rd32(0x18) == 0);

	/*
	 * #331: the AGP root owns an independent config latch, port pair, and
	 * display BDF. The legacy root remains byte-for-byte at 00:0e.0 with
	 * +0xc00000/+0xe00000, while AGP routes ATI at 00:10.0 through the
	 * absolute 0xf0800000/0xf0c00000 index/data ports.
	 */
	PciConfigReset(&agp, AGP_BASE);
	PciConfigSetConfigPortOffsets(&agp, 0x00800000u, 0x00c00000u);
	PciConfigSetUniNorthCfa0(&agp, true);
	PciConfigSetAgpBridgeEnabled(&agp, true);
	PciConfigSetDisplayBdf(&agp, 0, 0x10, 0);
	PciConfigSetDisplayAtiIdentity(&agp, true);
	PciConfigSetDisplayAtiApertures(&agp, true);
	PciConfigSetDisplayEnabled(&agp, true);
	CHECK(pci.config_addr_offset == 0x00c00000u);
	CHECK(pci.config_data_offset == 0x00e00000u);
	CHECK(pci.display_bus == PCI_DISPLAY_BUS);
	CHECK(pci.display_dev == PCI_DISPLAY_DEV);
	CHECK(pci.display_fn == PCI_DISPLAY_FN);
	CHECK(agp.config_addr_offset == 0x00800000u);
	CHECK(agp.config_data_offset == 0x00c00000u);
	CHECK(!pci.uninorth_cfa0 && agp.uninorth_cfa0);
	CHECK(!pci.agp_bridge_enabled && agp.agp_bridge_enabled);
	CHECK(agp.display_bus == 0 && agp.display_dev == 0x10 && agp.display_fn == 0);

	/* Each root retains its own selection latch. */
	PciConfigAddrWrite(&pci, ADDR_PORT, 4,
	                   config_addr(0, PCI_DISPLAY_DEV, 0, 0x00));
	PciConfigAddrWrite(&agp, AGP_ADDR_PORT, 4,
	                   uninorth_cfa0(0x10, 0, 0x10));
	CHECK(PciConfigAddrRead(&pci, ADDR_PORT, 4) ==
	      config_addr(0, PCI_DISPLAY_DEV, 0, 0x00));
	CHECK(PciConfigAddrRead(&agp, AGP_ADDR_PORT, 4) ==
	      uninorth_cfa0(0x10, 0, 0x10));
	CHECK(PciConfigDataRead(&pci, DATA_PORT, 4) == 0x11111234u);
	CHECK(PciConfigDataRead(&agp, AGP_DATA_PORT, 4) == 0x08000080u);

	/* A BDF exists only behind the root instance configured to own it. */
	PciConfigAddrWrite(&pci, ADDR_PORT, 4, config_addr(0, 0x10, 0, 0));
	CHECK(PciConfigDataRead(&pci, DATA_PORT, 4) == 0xffffffffu);
	PciConfigAddrWrite(&agp, AGP_ADDR_PORT, 4,
	                   uninorth_cfa0(PCI_DISPLAY_DEV, 0, 0));
	CHECK(PciConfigDataRead(&agp, AGP_DATA_PORT, 4) == 0xffffffffu);
	PciConfigAddrWrite(&agp, AGP_ADDR_PORT, 4, uninorth_cfa0(0x10, 0, 0));
	/* These are raw MMIO values. PCILib's byte-reverse load turns them back
	 * into logical PCI 5052:1002 and device 5052 for the NDRV. */
	CHECK(PciConfigDataRead(&agp, AGP_DATA_PORT, 4) == 0x02105250u);
	CHECK(PciConfigDataRead(&agp, AGP_DATA_PORT + 2, 2) == 0x5250u);
	PciConfigAddrWrite(&agp, AGP_ADDR_PORT, 4, uninorth_cfa0(0x10, 0, 0x08));
	CHECK(PciConfigDataRead(&agp, AGP_DATA_PORT, 1) == 0u);
	PciConfigAddrWrite(&agp, AGP_ADDR_PORT, 4, uninorth_cfa0(0x10, 0, 0x04));
	CHECK(PciConfigDataRead(&agp, AGP_DATA_PORT + 4, 4) == 0x03001000u);
	PciConfigDataWrite(&agp, AGP_DATA_PORT + 4, 4, 0x02000003u);
	CHECK(PciConfigDataRead(&agp, AGP_DATA_PORT + 4, 4) == 0x03001000u);

	/* The OF bridge at @b must also exist in config space. Raw MMIO is byte
	 * swapped; PCILib converts these back to logical 106b:0034 and class 060000. */
	PciConfigAddrWrite(&agp, AGP_ADDR_PORT, 4,
	                   uninorth_cfa0(PCI_AGP_BRIDGE_DEV, 0, 0x00));
	CHECK(PciConfigDataRead(&agp, AGP_DATA_PORT, 4) == 0x6b103400u);
	PciConfigAddrWrite(&agp, AGP_ADDR_PORT, 4,
	                   uninorth_cfa0(PCI_AGP_BRIDGE_DEV, 0, 0x08));
	CHECK(PciConfigDataRead(&agp, AGP_DATA_PORT, 4) == 0x00000006u);
	PciConfigAddrWrite(&agp, AGP_ADDR_PORT, 4,
	                   uninorth_cfa0(PCI_AGP_BRIDGE_DEV, 0, 0x0c));
	CHECK(PciConfigDataRead(&agp, AGP_DATA_PORT, 4) == 0x08100000u);
	PciConfigAddrWrite(&agp, AGP_ADDR_PORT, 4,
	                   uninorth_cfa0(PCI_AGP_BRIDGE_DEV, 0, 0x34));
	CHECK(PciConfigDataRead(&agp, AGP_DATA_PORT, 4) == 0x40000000u);
	/* UniNorth config 0x8c carries the guest-owned GART page plus a low size
	 * code. Raw CFA0 data is byte-swapped; consumers receive only the page so
	 * command translation cannot mistake size bits for an address. */
	uint32_t gart_base = 0;
	CHECK(!PciConfigGetAgpGartBase(&agp, &gart_base));
	PciConfigAddrWrite(&agp, AGP_ADDR_PORT, 4,
	                   uninorth_cfa0(PCI_AGP_BRIDGE_DEV, 0, 0x8c));
	PciConfigDataWrite(&agp, AGP_DATA_PORT, 4, 0x08f0a610u);
	CHECK(PciConfigDataRead(&agp, AGP_DATA_PORT, 4) == 0x08f0a610u);
	CHECK(PciConfigGetAgpGartBase(&agp, &gart_base));
	CHECK(gart_base == 0x10a6f000u);

	/* The ROM's real uni-north-agp NDRV walks capability ID 2 on both peers,
	 * intersects their status masks, then writes the oracle-observed command.
	 * Raw MMIO is swapped; these expectations are the bytes PCILib sees. */
	PciConfigAddrWrite(&agp, AGP_ADDR_PORT, 4,
	                   uninorth_cfa0(PCI_AGP_BRIDGE_DEV, 0, 0x40));
	CHECK(PciConfigDataRead(&agp, AGP_DATA_PORT, 4) == 0x02002000u);
	PciConfigAddrWrite(&agp, AGP_ADDR_PORT, 4,
	                   uninorth_cfa0(PCI_AGP_BRIDGE_DEV, 0, 0x44));
	CHECK(PciConfigDataRead(&agp, AGP_DATA_PORT, 4) == 0x07020007u);
	PciConfigAddrWrite(&agp, AGP_ADDR_PORT, 4,
	                   uninorth_cfa0(PCI_AGP_BRIDGE_DEV, 0, 0x48));
	PciConfigDataWrite(&agp, AGP_DATA_PORT, 4, 0x04030007u);
	CHECK(PciConfigDataRead(&agp, AGP_DATA_PORT, 4) == 0x04030007u);
	PciConfigAddrWrite(&agp, AGP_ADDR_PORT, 4,
	                   uninorth_cfa0(0x10, 0, 0x34));
	CHECK(PciConfigDataRead(&agp, AGP_DATA_PORT, 4) == 0x50000000u);
	PciConfigAddrWrite(&agp, AGP_ADDR_PORT, 4,
	                   uninorth_cfa0(0x10, 0, 0x50));
	CHECK(PciConfigDataRead(&agp, AGP_DATA_PORT, 4) == 0x02002000u);
	PciConfigAddrWrite(&agp, AGP_ADDR_PORT, 4,
	                   uninorth_cfa0(0x10, 0, 0x54));
	CHECK(PciConfigDataRead(&agp, AGP_DATA_PORT, 4) == 0x07020007u);
	PciConfigAddrWrite(&agp, AGP_ADDR_PORT, 4,
	                   uninorth_cfa0(0x10, 0, 0x58));
	PciConfigDataWrite(&agp, AGP_DATA_PORT, 4, 0x04030007u);
	CHECK(PciConfigDataRead(&agp, AGP_DATA_PORT, 4) == 0x04030007u);

	/* These are the exact raw selectors observed from PCILib/NDRV. They select
	 * identity, command, and revision after the bridge's little-endian swap. */
	CHECK(uninorth_cfa0(0x10, 0, 0x00) == 0x00000100u);
	CHECK(uninorth_cfa0(0x10, 0, 0x04) == 0x04000100u);
	CHECK(uninorth_cfa0(0x10, 0, 0x08) == 0x08000100u);
	PciConfigAddrWrite(&agp, AGP_ADDR_PORT, 4, 0x00000300u);
	CHECK(PciConfigDataRead(&agp, AGP_DATA_PORT, 4) == 0xffffffffu);

	printf("test_dev_pci_config: %d checks passed\n", n_pass);
	return 0;
}
