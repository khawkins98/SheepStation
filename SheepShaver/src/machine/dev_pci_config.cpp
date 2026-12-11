/*
 *  dev_pci_config.cpp - UniNorth PCI configuration-mechanism stub. See dev_pci_config.h
 *  for the full WHY/semantics/aperture rationale.
 */

#include "dev_pci_config.h"
#include "device_state_codec.h"

#include <stdio.h>

void PciConfigReset(PciConfigDevice *d, uint32_t bus_base)
{
	d->base = bus_base;
	d->config_addr_offset = 0xC00000u;
	d->config_data_offset = 0xE00000u;
	d->config_addr = 0;
	d->uninorth_cfa0 = false;
	d->agp_bridge_enabled = false;
	d->agp_bridge_command = 0;
	d->display_bus = PCI_DISPLAY_BUS;
	d->display_dev = PCI_DISPLAY_DEV;
	d->display_fn = PCI_DISPLAY_FN;
	d->display_enabled = false;
	d->display_ati_identity = false;
	d->display_ati_device_id = PCI_ATI_DISPLAY_DEVICE_ID;
	d->display_ati_apertures = false;
	d->display_command = 0x0002u;
	d->display_agp_command = 0;
	d->display_bar0_probe = false;
	d->display_bar1_probe = false;
	d->display_bar2_probe = false;
	d->usb_enabled = false;
	d->usb_command = 0x0006u;
	d->usb_bar0_probe = false;
	d->gmac_enabled = false;
	d->gmac_command = 0x0006u;
	d->gmac_bar0_probe = false;
	d->addr_reads = d->addr_writes = 0;
	d->data_reads = d->data_writes = 0;
	d->iack_reads = d->iack_writes = 0;
}

void PciConfigSetUniNorthCfa0(PciConfigDevice *d, bool enabled)
{
	/* PCILib programs a UniNorth root with a little-endian, one-hot CFA0
	 * selector, not PCI Mechanism #1. In plain terms: the same card address is
	 * spelled differently on this bridge; decoding it as a PC hides the card. */
	d->uninorth_cfa0 = enabled;
}

void PciConfigSetAgpBridgeEnabled(PciConfigDevice *d, bool enabled)
{
	/* OF and config space describe one bridge. In plain terms, do not tell
	 * AGPLib a bridge exists and then answer "no device" when it verifies it. */
	d->agp_bridge_enabled = enabled;
	if (enabled)
		d->agp_bridge_command = 0;
}

void PciConfigSetConfigPortOffsets(PciConfigDevice *d,
                                   uint32_t addr_offset, uint32_t data_offset)
{
	d->config_addr_offset = addr_offset;
	d->config_data_offset = data_offset;
}

void PciConfigSetDisplayBdf(PciConfigDevice *d,
                            unsigned bus, unsigned dev, unsigned fn)
{
	d->display_bus = bus & 0xFFu;
	d->display_dev = dev & 0x1Fu;
	d->display_fn = fn & 0x7u;
}

void PciConfigSetDisplayAtiIdentity(PciConfigDevice *d, bool enabled)
{
	/*
	 * #331's first controlled question is whether the real disk fragment is
	 * selected by an authentic OF/PCI identity. The follow-up measured the
	 * selected driver requesting BAR2 (config register 0x18); expose that
	 * aperture only with this same default-off identity. Its separate device
	 * remains a semantics-free traffic census, not a claim of ATI support.
	 */
	d->display_ati_identity = enabled;
	if (!enabled)
		d->display_ati_apertures = false;
	d->display_command = d->display_ati_apertures ? 0x0003u : 0x0002u;
	d->display_bar2_probe = false;
	d->display_agp_command = 0;
}

void PciConfigSetDisplayAtiDeviceId(PciConfigDevice *d, uint16_t device_id)
{
	/* Identity is intentionally independent of BAR/register behavior. This
	 * lets a bounded probe ask which disk NDRV matches 1002:5144 without
	 * silently claiming that the Rage128 carrier implements an R100. Only the
	 * researched ATI identities are accepted; an arbitrary ID would turn a
	 * diagnostic selector into a hardware-forging interface. */
	d->display_ati_device_id = device_id == PCI_ATI_R100_DISPLAY_DEVICE_ID
	    ? PCI_ATI_R100_DISPLAY_DEVICE_ID
	    : (device_id == PCI_ATI_RAGE128PF_DISPLAY_DEVICE_ID
	       ? PCI_ATI_RAGE128PF_DISPLAY_DEVICE_ID : PCI_ATI_DISPLAY_DEVICE_ID);
}

void PciConfigSetDisplayAtiApertures(PciConfigDevice *d, bool enabled)
{
	/* APER1 is the upper half of BAR0, never the synthetic NewSheep BAR1.
	 * ATI's separate I/O BAR1 remains present in this topology. Requiring the
	 * ATI identity keeps the production display byte-identical. */
	d->display_ati_apertures = enabled && d->display_ati_identity;
	/* BAR1 is a real PCI-I/O alias only in the coherent ATI resource graph.
	 * Keep decode policy atomic with that graph: identity-only census runs and
	 * the production Sheep display must not advertise an unbacked I/O cycle. */
	d->display_command = d->display_ati_apertures ? 0x0003u : 0x0002u;
	d->display_bar0_probe = false;
	d->display_bar1_probe = false;
}

void PciConfigSetUsbEnabled(PciConfigDevice *d, bool enabled)
{
	d->usb_enabled = enabled;
	if (enabled) {
		/* The UIM uses DMA schedules, so both memory and bus-master decode are live. */
		d->usb_command = 0x0006u;
		d->usb_bar0_probe = false;
	}
}

void PciConfigSetGmacEnabled(PciConfigDevice *d, bool enabled)
{
	d->gmac_enabled = enabled;
	if (enabled) {
		/* The lanLib's TX/RX descriptor rings are bus-master DMA. */
		d->gmac_command = 0x0006u;
		d->gmac_bar0_probe = false;
	}
}

void PciConfigSetDisplayEnabled(PciConfigDevice *d, bool enabled)
{
	d->display_enabled = enabled;
	if (enabled) {
		// Enabling the endpoint is equivalent to exposing a freshly reset PCI
		// function. The config-mechanism latch and its telemetry are bus state,
		// so the setter deliberately does not disturb either.
		d->display_command = d->display_ati_apertures ? 0x0003u : 0x0002u;
		d->display_bar0_probe = false;
		d->display_bar1_probe = false;
		d->display_bar2_probe = false;
		d->display_agp_command = 0;
	}
}

PciConfigAddrFields PciConfigDecodeAddr(uint32_t config_addr)
{
	PciConfigAddrFields f;
	f.enabled = (config_addr & 0x80000000u) != 0;
	if (!f.enabled) { f.bus = f.dev = f.fn = f.reg = 0; return f; }
	f.bus = (config_addr >> 16) & 0xFFu;
	f.dev = (config_addr >> 11) & 0x1Fu;
	f.fn  = (config_addr >> 8)  & 0x7u;
	f.reg = config_addr & 0xFCu;
	return f;
}

static uint32_t byte_swap_32(uint32_t v)
{
	return ((v & 0x000000ffu) << 24) | ((v & 0x0000ff00u) << 8) |
	       ((v & 0x00ff0000u) >> 8) | ((v & 0xff000000u) >> 24);
}

static PciConfigAddrFields decode_device_addr(const PciConfigDevice *d)
{
	if (!d->uninorth_cfa0)
		return PciConfigDecodeAddr(d->config_addr);

	PciConfigAddrFields f = { false, 0, 0, 0, 0 };
	if (d->display_bus != 0 || d->display_dev < 11 || d->display_dev > 31)
		return f;

	/* UniNorth's root-bus CFA0 is (1 << slot) | (fn << 8) | reg. Its index
	 * register is little-endian, hence the swap. We intentionally implement
	 * only the measured root display cycle; CFA1/secondary buses remain absent.
	 * This keeps a malformed selector from inventing a device. */
	const uint32_t logical = byte_swap_32(d->config_addr);
	const uint32_t selected_bit = logical & 0xfffff800u;
	const uint32_t display_bit = 1u << d->display_dev;
	const uint32_t bridge_bit = 1u << PCI_AGP_BRIDGE_DEV;
	const bool display = selected_bit == display_bit;
	const bool bridge = d->agp_bridge_enabled && selected_bit == bridge_bit;
	if ((!display && !bridge) || (logical & 3u) != 0)
		return f;
	f.enabled = true;
	f.bus = 0;
	f.dev = bridge ? PCI_AGP_BRIDGE_DEV : d->display_dev;
	f.fn = (logical >> 8) & 7u;
	f.reg = logical & 0xfcu;
	return f;
}

// Truncate a full-width value to the size the guest actually asked for
// (MMIODevice's size is 1/2/4/8 bytes; our state is native uint32/uint64).
static uint64_t mask_to_size(uint64_t v, unsigned size)
{
	switch (size) {
		case 1: return v & 0xFFu;
		case 2: return v & 0xFFFFu;
		case 4: return v & 0xFFFFFFFFu;
		default: return v;   // size==8: no mask needed
	}
}

static uint64_t uninorth_data_value(uint64_t v, unsigned size)
{
	/* UniNorth's 16/32-bit CONFIG_DATA operations are little-endian; byte
	 * operations are unchanged. PCILib uses byte-reverse loads/stores, so the
	 * MMIO side must expose the physical byte order, not the CPU-side value. */
	if (size == 2)
		return ((v & 0x00ffu) << 8) | ((v & 0xff00u) >> 8);
	if (size == 4)
		return byte_swap_32((uint32_t)v);
	return v;
}

static inline bool valid_config_access(uint32_t lane, unsigned size)
{
	return (size == 1 || size == 2 || size == 4) && lane + size <= 4;
}

static uint64_t dword_port_read(uint32_t value, uint32_t lane, unsigned size)
{
	if (!valid_config_access(lane, size))
		return mask_to_size(~0ULL, size);
	return mask_to_size(value >> (lane * 8), size);
}

static void dword_port_write(uint32_t *target, uint32_t lane, unsigned size, uint64_t value)
{
	if (!valid_config_access(lane, size))
		return;
	uint32_t access_mask = size == 4 ? 0xFFFFFFFFu : ((1u << (size * 8)) - 1u);
	uint32_t shifted_mask = access_mask << (lane * 8);
	*target = (*target & ~shifted_mask) | (((uint32_t)value & access_mask) << (lane * 8));
}

static inline bool display_selected(const PciConfigDevice *d, const PciConfigAddrFields &f)
{
	return d->display_enabled && f.enabled &&
	       f.bus == d->display_bus && f.dev == d->display_dev && f.fn == d->display_fn;
}

static inline bool agp_bridge_selected(const PciConfigDevice *d,
	                                   const PciConfigAddrFields &f)
{
	return d->agp_bridge_enabled && f.enabled &&
	       f.bus == PCI_AGP_BRIDGE_BUS && f.dev == PCI_AGP_BRIDGE_DEV &&
	       f.fn == PCI_AGP_BRIDGE_FN;
}

static uint32_t agp_bridge_config_dword(const PciConfigDevice *d, unsigned reg)
{
	switch (reg & 0xfcu) {
		case 0x00:
			return ((uint32_t)PCI_AGP_BRIDGE_DEVICE_ID << 16) |
			       PCI_AGP_BRIDGE_VENDOR_ID;
		case 0x04:
			return PCI_AGP_STATUS_CAP_LIST;
		case 0x08:
			return PCI_AGP_BRIDGE_CLASS_CODE << 8;
		case 0x0c:
			/* QEMU's UniNorth bridge uses cacheline 8 and latency 0x10. */
			return 0x00001008u;
		case 0x34:
			return PCI_AGP_BRIDGE_CAP_OFFSET;
		case PCI_AGP_BRIDGE_CAP_OFFSET:
			return PCI_AGP_CAP_VERSION_2_0 | PCI_AGP_CAP_ID;
		case PCI_AGP_BRIDGE_CAP_OFFSET + 4:
			return PCI_AGP_STATUS_ORACLE;
		case PCI_AGP_BRIDGE_CAP_OFFSET + 8:
			return d->agp_bridge_command;
		case 0x8c:
			return d->agp_gart_base_valid ? d->agp_gart_base_reg : 0;
		default:
			return 0;
	}
}

static uint64_t agp_bridge_config_read(const PciConfigDevice *d,
	                                   unsigned offset, unsigned size)
{
	unsigned lane = offset & 3u;
	if (!valid_config_access(lane, size))
		return mask_to_size(~0ULL, size);
	return dword_port_read(agp_bridge_config_dword(d, offset), lane, size);
}

static void agp_bridge_config_write(PciConfigDevice *d, unsigned offset,
	                                unsigned size, uint64_t value)
{
	/* The native driver writes one complete AGP command and immediately reads
	 * it back. Retain only that standard register; unknown bridge controls stay
	 * inert until their hardware effects are measured. */
	if (offset == PCI_AGP_BRIDGE_CAP_OFFSET + 8 && size == 4)
		d->agp_bridge_command = (uint32_t)value;
	/* Linux's UniNorth definition and the live Mac OS NDRV agree: config 0x8c
	 * holds the page-aligned GART address with its size code in the low bits.
	 * In plain terms, remember where the guest put its own translation table so
	 * the ATI observer can follow submissions without searching arbitrary RAM. */
	if (offset == 0x8cu && size == 4) {
		d->agp_gart_base_reg = (uint32_t)value;
		d->agp_gart_base_valid =
		    (d->agp_gart_base_reg & 0xfffff000u) != 0;
	}
}

bool PciConfigGetAgpGartBase(const PciConfigDevice *d, uint32_t *phys_addr)
{
	if (d == NULL || phys_addr == NULL || !d->agp_gart_base_valid)
		return false;
	*phys_addr = d->agp_gart_base_reg & 0xfffff000u;
	return true;
}

static inline bool usb_selected(const PciConfigDevice *d, const PciConfigAddrFields &f)
{
	return d->usb_enabled && f.enabled &&
	       f.bus == PCI_USB_BUS && f.dev == PCI_USB_DEV && f.fn == PCI_USB_FN;
}

static inline bool gmac_selected(const PciConfigDevice *d, const PciConfigAddrFields &f)
{
	return d->gmac_enabled && f.enabled &&
	       f.bus == PCI_GMAC_BUS && f.dev == PCI_GMAC_DEV && f.fn == PCI_GMAC_FN;
}

static uint32_t display_config_dword(const PciConfigDevice *d, unsigned reg)
{
	switch (reg & 0xFCu) {
		case 0x00:
			return d->display_ati_identity
			    ? ((uint32_t)d->display_ati_device_id << 16) |
			      PCI_ATI_DISPLAY_VENDOR_ID
			    : ((uint32_t)PCI_DISPLAY_DEVICE_ID << 16) |
			      PCI_DISPLAY_VENDOR_ID;
		case 0x04:
			return d->display_command |
			       (d->agp_bridge_enabled && d->display_ati_identity
			            ? PCI_AGP_STATUS_CAP_LIST : 0);
		case 0x08:
			return PCI_DISPLAY_CLASS_CODE << 8; // class/subclass/prog-if + revision 0
		case 0x0C:
			return 0; // BIST/header-type/latency/cacheline: type-0 endpoint
		case 0x10:
			return d->display_bar0_probe
			    ? (d->display_ati_apertures
			       ? (d->display_ati_device_id == PCI_ATI_R100_DISPLAY_DEVICE_ID
			          ? PCI_ATI_R100_BAR0_PROBE : PCI_ATI_DISPLAY_BAR0_PROBE)
			                                : PCI_DISPLAY_BAR0_PROBE)
			    : (d->display_ati_apertures ? PCI_ATI_DISPLAY_BAR0_VALUE
			                                : PCI_DISPLAY_BAR0_VALUE);
		case 0x14:
			if (d->display_ati_apertures)
				return d->display_bar1_probe
				    ? PCI_ATI_DISPLAY_BAR1_PROBE
				    : PCI_ATI_DISPLAY_BAR1_VALUE;
			return d->display_bar1_probe
			    ? PCI_DISPLAY_BAR1_PROBE
			    : PCI_DISPLAY_BAR1_VALUE;
		case 0x18:
			if (!d->display_ati_identity)
				return 0;
			return d->display_bar2_probe
			    ? (d->display_ati_device_id == PCI_ATI_R100_DISPLAY_DEVICE_ID
			       ? PCI_ATI_R100_BAR2_PROBE : PCI_ATI_DISPLAY_BAR2_PROBE)
			    : PCI_ATI_DISPLAY_BAR2_VALUE;
		case 0x34:
			return d->agp_bridge_enabled && d->display_ati_identity
			    ? PCI_ATI_DISPLAY_CAP_OFFSET : 0;
		case 0x3C:
			/* Line is firmware-unknown (0xff); pin byte advertises INTA. */
			return (PCI_DISPLAY_INTERRUPT_PIN << 8) | 0xffu;
		case PCI_ATI_DISPLAY_CAP_OFFSET:
			return d->agp_bridge_enabled && d->display_ati_identity
			    ? PCI_AGP_CAP_VERSION_2_0 | PCI_AGP_CAP_ID : 0;
		case PCI_ATI_DISPLAY_CAP_OFFSET + 4:
			return d->agp_bridge_enabled && d->display_ati_identity
			    ? PCI_AGP_STATUS_ORACLE : 0;
		case PCI_ATI_DISPLAY_CAP_OFFSET + 8:
			return d->agp_bridge_enabled && d->display_ati_identity
			    ? d->display_agp_command : 0;
		default:
			// The remaining basic type-0 header fields are implemented as
			// read-only zero: unused BARs, subsystem IDs, ROM BAR,
			// capabilities pointer, interrupt pin/line, grant and latency.
			return 0;
	}
}

static uint64_t display_config_read(const PciConfigDevice *d, unsigned offset, unsigned size)
{
	unsigned lane = offset & 3u;
	if (!valid_config_access(lane, size))
		return mask_to_size(~0ULL, size);
	return dword_port_read(display_config_dword(d, offset), lane, size);
}

static void display_config_write(PciConfigDevice *d, unsigned offset,
                                 unsigned size, uint64_t value)
{
	unsigned lane = offset & 3u;
	if (!valid_config_access(lane, size))
		return;

	if (offset >= 0x04 && offset + size <= 0x06) {
		// Fixed resources remain decoded. Coherent ATI additionally owns the
		// BAR1 I/O alias; neither layout implements bus mastering.
		d->display_command = d->display_ati_apertures ? 0x0003u : 0x0002u;
		return;
	}

	if (d->agp_bridge_enabled && d->display_ati_identity &&
	    offset == PCI_ATI_DISPLAY_CAP_OFFSET + 8 && size == 4) {
		d->display_agp_command = (uint32_t)value;
		return;
	}

	// A 32-bit command/status write is common during enumeration. Status is
	// RW1C in PCI; because this device never sets any status bit, its upper
	// half is simply ignored. The fixed memory-decode state is unchanged.
	if (offset == 0x04 && size == 4) {
		d->display_command = d->display_ati_apertures ? 0x0003u : 0x0002u;
		return;
	}

	if (offset >= 0x10 && offset + size <= 0x14) {
		// BAR0 is firmware-assigned and backed by a fixed direct-memory
		// aperture. Support standard sizing probes, but never let config-space
		// writes claim that the resource moved when the mapping did not.
		d->display_bar0_probe =
		    offset == 0x10 && size == 4 && (uint32_t)value == 0xFFFFFFFFu;
		return;
	}

	if (offset >= 0x14 && offset + size <= 0x18) {
		/* ATI BAR1 is the real 256-byte PCI-I/O alias; production BAR1 is
		 * NewSheep's fixed 4 KiB NSDP memory control aperture. Neither fixed
		 * model accepts relocation, but both answer standard sizing probes. */
		d->display_bar1_probe =
		    offset == 0x14 && size == 4 && (uint32_t)value == 0xFFFFFFFFu;
		return;
	}

	if (d->display_ati_identity &&
	    offset >= 0x18 && offset + size <= 0x1c) {
		/*
		 * The disk Rage128Pk fragment selects this BAR by its config-register
		 * tag. The fixed address is coherent with OF and the sparse MMIO
		 * aperture; relocation remains unsupported for the same reason as
		 * BAR0/BAR1.
		 */
		d->display_bar2_probe =
		    offset == 0x18 && size == 4 && (uint32_t)value == 0xFFFFFFFFu;
		return;
	}

	// Identity/class/header fields, unused BARs, status, and all other basic
	// header fields are read-only in this bounded model.
}

static uint32_t usb_config_dword(const PciConfigDevice *d, unsigned reg)
{
	switch (reg & 0xFCu) {
		case 0x00:
			return ((uint32_t)PCI_USB_DEVICE_ID << 16) | PCI_USB_VENDOR_ID;
		case 0x04:
			return d->usb_command;
		case 0x08:
			return PCI_USB_CLASS_CODE << 8;
		case 0x0C:
			return 0;
		case 0x10:
			return d->usb_bar0_probe ? PCI_USB_BAR0_PROBE : PCI_USB_BAR0_VALUE;
		case 0x3C:
			return (PCI_USB_INTERRUPT_PIN << 8) | 0xffu;
		default:
			return 0;
	}
}

static uint64_t usb_config_read(const PciConfigDevice *d, unsigned offset, unsigned size)
{
	unsigned lane = offset & 3u;
	if (!valid_config_access(lane, size))
		return mask_to_size(~0ULL, size);
	return dword_port_read(usb_config_dword(d, offset), lane, size);
}

static void usb_config_write(PciConfigDevice *d, unsigned offset,
                             unsigned size, uint64_t value)
{
	unsigned lane = offset & 3u;
	if (!valid_config_access(lane, size))
		return;

	if ((offset >= 0x04 && offset + size <= 0x06) ||
	    (offset == 0x04 && size == 4)) {
		/* The fixed endpoint always decodes its BAR and may bus-master OHCI lists. */
		d->usb_command = 0x0006u;
		return;
	}
	if (offset >= 0x10 && offset + size <= 0x14) {
		d->usb_bar0_probe =
		    offset == 0x10 && size == 4 && (uint32_t)value == 0xFFFFFFFFu;
	}
}

static uint32_t gmac_config_dword(const PciConfigDevice *d, unsigned reg)
{
	switch (reg & 0xFCu) {
		case 0x00:
			return ((uint32_t)PCI_GMAC_DEVICE_ID << 16) | PCI_GMAC_VENDOR_ID;
		case 0x04:
			return ((uint32_t)PCI_GMAC_STATUS << 16) | d->gmac_command;
		case 0x08:
			return (PCI_GMAC_CLASS_CODE << 8) | PCI_GMAC_REVISION;
		case 0x10:
			return d->gmac_bar0_probe ? PCI_GMAC_BAR0_PROBE : PCI_GMAC_BAR0_VALUE;
		case 0x3C:
			return (PCI_GMAC_MAX_LAT << 24) | (PCI_GMAC_MIN_GNT << 16) |
			       (PCI_GMAC_INTERRUPT_PIN << 8) | 0xffu;
		default:
			return 0;   /* subsystem IDs 0 (as QEMU), other BARs absent */
	}
}

static uint64_t gmac_config_read(const PciConfigDevice *d, unsigned offset, unsigned size)
{
	unsigned lane = offset & 3u;
	if (!valid_config_access(lane, size))
		return mask_to_size(~0ULL, size);
	return dword_port_read(gmac_config_dword(d, offset), lane, size);
}

static void gmac_config_write(PciConfigDevice *d, unsigned offset,
                              unsigned size, uint64_t value)
{
	unsigned lane = offset & 3u;
	if (!valid_config_access(lane, size))
		return;
	if ((offset >= 0x04 && offset + size <= 0x06) ||
	    (offset == 0x04 && size == 4)) {
		/* Fixed firmware resource: BAR decode and bus mastering stay enabled.
		 * Status (0x06) is not writable here: no error bit is ever raised. */
		d->gmac_command = 0x0006u;
		return;
	}
	if (offset >= 0x10 && offset + size <= 0x14) {
		/* Sizing probe only; the BAR cannot move (dev_pci_config.h FORGE LINE). */
		d->gmac_bar0_probe =
		    offset == 0x10 && size == 4 && (uint32_t)value == 0xFFFFFFFFu;
	}
}

// [PCI-CONF] flood guard: first 20 occurrences verbatim per site, then every
// 1000th with a running total -- same policy family as the #324 flood guards
// (sheepshaver_glue.cpp) and the #328 display bridge's [BRIDGE] diagnostic.
static inline bool pciconf_should_log(uint64_t n)
{
	return n <= 20 || (n % 1000) == 0;
}

uint64_t PciConfigAddrRead(void *opaque, uint32_t addr, unsigned size)
{
	PciConfigDevice *d = (PciConfigDevice *)opaque;
	++d->addr_reads;
	uint32_t lane = (addr - (d->base + d->config_addr_offset)) & 3u;
	uint64_t v = dword_port_read(d->config_addr, lane, size);
	if (pciconf_should_log(d->addr_reads)) {
		fprintf(stderr, "[PCI-CONF] ADDR read  #%llu addr=0x%08x size=%u -> 0x%08x (latch)%s\n",
		        (unsigned long long)d->addr_reads, addr, size, (unsigned)v,
		        d->addr_reads > 20 ? " [rate-limited, see total]" : "");
	}
	return v;
}

void PciConfigAddrWrite(void *opaque, uint32_t addr, unsigned size, uint64_t value)
{
	PciConfigDevice *d = (PciConfigDevice *)opaque;
	++d->addr_writes;
	uint32_t lane = (addr - (d->base + d->config_addr_offset)) & 3u;
	dword_port_write(&d->config_addr, lane, size, value);
	if (pciconf_should_log(d->addr_writes)) {
		PciConfigAddrFields f = decode_device_addr(d);
		fprintf(stderr, "[PCI-CONF] ADDR write #%llu addr=0x%08x size=%u value=0x%08x "
		        "-> latch=0x%08x (%s bus=%u dev=%u fn=%u reg=0x%02x)%s\n",
		        (unsigned long long)d->addr_writes, addr, size, (unsigned)value, d->config_addr,
		        f.enabled ? (d->uninorth_cfa0 ? "CFA0" : "ENABLED") : "disabled",
		        f.bus, f.dev, f.fn, f.reg,
		        d->addr_writes > 20 ? " [rate-limited, see total]" : "");
	}
}

uint64_t PciConfigDataRead(void *opaque, uint32_t addr, unsigned size)
{
	PciConfigDevice *d = (PciConfigDevice *)opaque;
	++d->data_reads;
	PciConfigAddrFields f = decode_device_addr(d);
	uint32_t lane = (addr - (d->base + d->config_data_offset)) & 3u;
	unsigned offset = f.reg + lane;
	bool display = display_selected(d, f);
	bool bridge = agp_bridge_selected(d, f);
	bool usb = usb_selected(d, f);
	bool gmac = gmac_selected(d, f);
	uint64_t v = display ? display_config_read(d, offset, size)
	             : bridge ? agp_bridge_config_read(d, offset, size)
	             : usb ? usb_config_read(d, offset, size)
	             : gmac ? gmac_config_read(d, offset, size)
	             : mask_to_size(~0ULL, size);
	if (d->uninorth_cfa0 && (display || bridge || usb || gmac))
		v = uninorth_data_value(v, size);
	if (pciconf_should_log(d->data_reads)) {
		fprintf(stderr, "[PCI-CONF] DATA read  #%llu addr=0x%08x size=%u -> 0x%llx (%s; "
		        "probed config_addr=0x%08x %s bus=%u dev=%u fn=%u reg=0x%02x)%s\n",
		        (unsigned long long)d->data_reads, addr, size, (unsigned long long)v,
		        display ? "display" : (bridge ? "agp-bridge" :
		                              (usb ? "usb-ohci" : (gmac ? "gmac" : "no-device"))),
		        d->config_addr,
		        f.enabled ? "ENABLED" : "disabled", f.bus, f.dev, f.fn, f.reg,
		        d->data_reads > 20 ? " [rate-limited, see total]" : "");
	}
	return v;
}

void PciConfigDataWrite(void *opaque, uint32_t addr, unsigned size, uint64_t value)
{
	PciConfigDevice *d = (PciConfigDevice *)opaque;
	++d->data_writes;
	const uint64_t raw_value = value;
	PciConfigAddrFields f = decode_device_addr(d);
	uint32_t lane = (addr - (d->base + d->config_data_offset)) & 3u;
	unsigned offset = f.reg + lane;
	bool display = display_selected(d, f);
	bool bridge = agp_bridge_selected(d, f);
	bool usb = usb_selected(d, f);
	bool gmac = gmac_selected(d, f);
	bool present = display || bridge || usb || gmac;
	if (d->uninorth_cfa0 && present)
		value = uninorth_data_value(value, size);
	if (display)
		display_config_write(d, offset, size, value);
	else if (bridge)
		agp_bridge_config_write(d, offset, size, value);
	else if (usb)
		usb_config_write(d, offset, size, value);
	else if (gmac)
		gmac_config_write(d, offset, size, value);
	if (pciconf_should_log(d->data_writes)) {
		fprintf(stderr, "[PCI-CONF] DATA write #%llu addr=0x%08x size=%u value=0x%llx "
		        "-> %s (config_addr=0x%08x %s bus=%u dev=%u fn=%u reg=0x%02x)%s\n",
		        (unsigned long long)d->data_writes, addr, size,
		        (unsigned long long)raw_value,
		        present ? "routed to device model" : "ignored (no device)",
		        d->config_addr,
		        f.enabled ? "ENABLED" : "disabled", f.bus, f.dev, f.fn, f.reg,
		        d->data_writes > 20 ? " [rate-limited, see total]" : "");
	}
}

uint64_t PciConfigIackRead(void *opaque, uint32_t addr, unsigned size)
{
	PciConfigDevice *d = (PciConfigDevice *)opaque;
	++d->iack_reads;
	uint64_t v = mask_to_size(~0ULL, size);
	if (pciconf_should_log(d->iack_reads)) {
		fprintf(stderr, "[PCI-CONF] IACK read  #%llu addr=0x%08x size=%u -> 0x%llx (no-device)%s\n",
		        (unsigned long long)d->iack_reads, addr, size, (unsigned long long)v,
		        d->iack_reads > 20 ? " [rate-limited, see total]" : "");
	}
	return v;
}

void PciConfigIackWrite(void *opaque, uint32_t addr, unsigned size, uint64_t value)
{
	PciConfigDevice *d = (PciConfigDevice *)opaque;
	++d->iack_writes;
	if (pciconf_should_log(d->iack_writes)) {
		fprintf(stderr, "[PCI-CONF] IACK write #%llu addr=0x%08x size=%u value=0x%llx -> ignored%s\n",
		        (unsigned long long)d->iack_writes, addr, size, (unsigned long long)value,
		        d->iack_writes > 20 ? " [rate-limited, see total]" : "");
	}
}

static const uint32_t kPciConfigStateTag = 0x43494350u; /* "PCIC" */
static const uint16_t kPciConfigStateVersion = 1u;

bool PciConfigDevice::SaveState(DeviceStateWriter &w) const
{
	if (!w.BeginBlock(kPciConfigStateTag, kPciConfigStateVersion))
		return false;
	if (!w.WriteU32(this->base) ||
	    !w.WriteU32(this->config_addr_offset) ||
	    !w.WriteU32(this->config_data_offset) ||
	    !w.WriteU32(this->config_addr) ||
	    !w.WriteBool(this->uninorth_cfa0) ||
	    !w.WriteBool(this->agp_bridge_enabled) ||
	    !w.WriteU32(this->agp_bridge_command) ||
	    !w.WriteBool(this->agp_gart_base_valid) ||
	    !w.WriteU32(this->agp_gart_base_reg) ||
	    !w.WriteU32(this->display_bus) ||
	    !w.WriteU32(this->display_dev) ||
	    !w.WriteU32(this->display_fn) ||
	    !w.WriteBool(this->display_enabled) ||
	    !w.WriteBool(this->display_ati_identity) ||
	    !w.WriteU16(this->display_ati_device_id) ||
	    !w.WriteBool(this->display_ati_apertures) ||
	    !w.WriteU16(this->display_command) ||
	    !w.WriteU32(this->display_agp_command) ||
	    !w.WriteBool(this->display_bar0_probe) ||
	    !w.WriteBool(this->display_bar1_probe) ||
	    !w.WriteBool(this->display_bar2_probe) ||
	    !w.WriteBool(this->usb_enabled) ||
	    !w.WriteU16(this->usb_command) ||
	    !w.WriteBool(this->usb_bar0_probe) ||
	    !w.WriteBool(this->gmac_enabled) ||
	    !w.WriteU16(this->gmac_command) ||
	    !w.WriteBool(this->gmac_bar0_probe) ||
	    !w.WriteU64(this->addr_reads) ||
	    !w.WriteU64(this->addr_writes) ||
	    !w.WriteU64(this->data_reads) ||
	    !w.WriteU64(this->data_writes) ||
	    !w.WriteU64(this->iack_reads) ||
	    !w.WriteU64(this->iack_writes))
		return false;
	return w.EndBlock();
}

bool PciConfigDevice::LoadState(DeviceStateReader &r)
{
	DeviceStateReader sub;
	if (!r.ReadBlock(kPciConfigStateTag, kPciConfigStateVersion, &sub))
		return false;

	PciConfigDevice tmp;
	memset(&tmp, 0, sizeof(tmp));
	uint32_t disp_bus = 0, disp_dev = 0, disp_fn = 0;

	if (!sub.ReadU32(&tmp.base) ||
	    !sub.ReadU32(&tmp.config_addr_offset) ||
	    !sub.ReadU32(&tmp.config_data_offset) ||
	    !sub.ReadU32(&tmp.config_addr) ||
	    !sub.ReadBool(&tmp.uninorth_cfa0) ||
	    !sub.ReadBool(&tmp.agp_bridge_enabled) ||
	    !sub.ReadU32(&tmp.agp_bridge_command) ||
	    !sub.ReadBool(&tmp.agp_gart_base_valid) ||
	    !sub.ReadU32(&tmp.agp_gart_base_reg) ||
	    !sub.ReadU32(&disp_bus) ||
	    !sub.ReadU32(&disp_dev) ||
	    !sub.ReadU32(&disp_fn) ||
	    !sub.ReadBool(&tmp.display_enabled) ||
	    !sub.ReadBool(&tmp.display_ati_identity) ||
	    !sub.ReadU16(&tmp.display_ati_device_id) ||
	    !sub.ReadBool(&tmp.display_ati_apertures) ||
	    !sub.ReadU16(&tmp.display_command) ||
	    !sub.ReadU32(&tmp.display_agp_command) ||
	    !sub.ReadBool(&tmp.display_bar0_probe) ||
	    !sub.ReadBool(&tmp.display_bar1_probe) ||
	    !sub.ReadBool(&tmp.display_bar2_probe) ||
	    !sub.ReadBool(&tmp.usb_enabled) ||
	    !sub.ReadU16(&tmp.usb_command) ||
	    !sub.ReadBool(&tmp.usb_bar0_probe) ||
	    !sub.ReadBool(&tmp.gmac_enabled) ||
	    !sub.ReadU16(&tmp.gmac_command) ||
	    !sub.ReadBool(&tmp.gmac_bar0_probe) ||
	    !sub.ReadU64(&tmp.addr_reads) ||
	    !sub.ReadU64(&tmp.addr_writes) ||
	    !sub.ReadU64(&tmp.data_reads) ||
	    !sub.ReadU64(&tmp.data_writes) ||
	    !sub.ReadU64(&tmp.iack_reads) ||
	    !sub.ReadU64(&tmp.iack_writes) ||
	    !sub.ExpectEOF())
		return false;

	if (disp_bus > 0xFFu || disp_dev > 0x1Fu || disp_fn > 0x7u)
		return false;
	tmp.display_bus = disp_bus;
	tmp.display_dev = disp_dev;
	tmp.display_fn = disp_fn;
	*this = tmp;
	return true;
}
