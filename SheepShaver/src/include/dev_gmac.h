/*
 *  dev_gmac.h - Apple UniNorth GMAC (Sun GEM) Ethernet controller (Machine Layer, #2670 B1).
 *
 *  WHY THIS EXISTS (#2670 route b):
 *    The supported Mac OS 9.2.2 guest has no network card. Route (a), publishing
 *    SheepShaver's HLE ENET ndrv on NewWorld, was killed: Open Transport's
 *    InitStreamModule faults on lookup TVECTs that only the skipped NewWorld
 *    PatchNameRegistry would fill (evidence: dumps/i2670-a1-*). The v02.28 ROM
 *    already carries Apple's own `gmac` lanLib, and QEMU mac99 networks this exact
 *    9.2.2 disk with its `sungem` model of the same chip (#2666 oracle). So we model
 *    the chip, the way dev_ata serves Apple's AIM and the ATI device serves Apple's
 *    NDRV, and let Apple's driver run unmodified.
 *
 *  SOURCE / LICENSING (CONTRIBUTING "Sources and donor policy", Tier 2):
 *    Behavioural reference: QEMU hw/net/sungem.c (Ben Herrenschmidt 2016, Mark
 *    Cave-Ayland 2017; GPL-2.0-or-later), read at qemu/qemu master 2026-10-27.
 *    This file is an independent re-implementation of that file's observable
 *    register semantics: register offsets, reset values, read/write side effects,
 *    descriptor layouts and the BCM5201 PHY answers. No code was copied. Register
 *    names follow the GEM/QEMU/Linux naming so a reader can cross-check offsets.
 *
 *  SCOPE (B1): register file + MIF/PHY + descriptor-ring engines, all host-free.
 *    - DMA goes through an injected callback (guest-physical, like dev_usb_ohci).
 *    - TX frames leave through an injected callback; RX frames enter through
 *      GmacReceive(). B3 binds these to ether_unix's frame bridge (slirp/VDE;
 *      main_unix.cpp gmac_host_tx/gmac_host_rx). With no TX sink the frame is
 *      counted and dropped, which is what a cable-less port does.
 *    - INTA leaves through an injected callback; B2 routes it to OpenPIC.
 *    The model stores NATURAL (host-order) 32-bit values. Like dev_usb_ohci, the
 *    caller swaps at the little-endian PCI MMIO boundary. Descriptors in guest RAM
 *    are little-endian 64-bit pairs and are swapped here.
 *
 *  DELIBERATE DIVERGENCES FROM QEMU (each pinned by a unit test):
 *    1. MAC cascade interrupts use hardware semantics, status & ~mask. QEMU's
 *       sungem_eval_cascade_irq swaps the operands (mask & ~status), which raises
 *       GREG_STAT_TXMAC/RXMAC/MAC whenever a driver *masks* a MAC source. Nothing in
 *       either model ever latches a MAC status bit, so the only effect of copying
 *       QEMU would be a spurious, never-clearing status bit.
 *    2. A single TXRST or RXRST in GREG_SWRST self-clears, as on the chip. QEMU
 *       clears the bits only when both are written together; a driver that resets
 *       one channel and polls for completion would spin forever there.
 *    3. A descriptor ring above 4 GiB (DBHI != 0) cannot exist in this 32-bit guest;
 *       the engine counts a DMA failure instead of truncating the address.
 *    4. Sub-word MMIO is folded to the containing aligned word (reads extract the
 *       lane, writes merge into the stored value, as PCI byte enables do) and
 *       counted in odd_size_accesses. QEMU instead zero-fills the other lanes of a
 *       sub-word write. MEASURED (#2670 B2, dumps/i2670-b2-diag5): the ROM gmac
 *       lanLib does use aligned 8- and 16-bit accesses (MIF_CFG, MAC_RANDSEED,
 *       MAC reset commands, PCS); every one it made wrote a register whose other
 *       lanes were zero, so the two rules gave identical register state there.
 *    5. GREG_STAT_TXDONE is an edge latch (cleared by a STAT read or IACK). QEMU's
 *       latch mask lists RXDONE twice and omits TXDONE, an evident typo that leaves
 *       TXDONE set forever after the first frame; a driver that unmasks it would
 *       see a stuck interrupt.
 *
 *  FORGE LINE: the PHY reports link-up only while the host side says the link is
 *  up (GmacSetLinkUp, default true as in QEMU with a connected -nic). No frame is
 *  ever fabricated; RX only carries bytes handed to GmacReceive.
 *
 *  §2g: register accesses run under the MMIO region lock, possibly on the Mach
 *  exception thread. No malloc and no stdio on any path here.
 */

#ifndef DEV_GMAC_H
#define DEV_GMAC_H

#include <stddef.h>
#include <stdint.h>

/* Machine gate (#2670 B2): PCI function, OF node and BAR live or die together on
 * this one switch (main_unix.cpp + openfirmware_ci.cpp). It stays default-OFF in
 * code; #2670 B4 turns it on for the managed 9.2.2 product only, through the
 * newworld-native-product boot profile (ENV NS_NW_GMAC=1), because the gate-on
 * evidence is v02.28 x 9.2.2 x VM declined. It does NOT establish anything for
 * research rigs, other ROMs or VM-on, which keep the gate-off machine. */
#define GMAC_ENV_GATE          "NS_NW_GMAC"

/* Station address published as OF `local-mac-address` AND loaded into MAC_ADDR0..2
 * at PCI reset; the two must agree or the driver filters out its own unicast.
 * QEMU's default NIC address (52:54:00:12:34:56, locally administered), so the
 * oracle and our guest see the same identity. B3 may source it from prefs. */
#define GMAC_DEFAULT_MAC_INIT  { 0x52, 0x54, 0x00, 0x12, 0x34, 0x56 }

/* BAR0 decode size QEMU publishes for sungem (2 MiB); register blocks below. */
#define GMAC_MMIO_SIZE         0x00200000u

/* Register block offsets within BAR0 and their decoded sizes. */
#define GMAC_GREG_BASE         0x0000u
#define GMAC_GREG_SIZE         0x2000u
#define GMAC_TXDMA_BASE        0x2000u
#define GMAC_TXDMA_SIZE        0x1000u
#define GMAC_WOL_BASE          0x3000u
#define GMAC_WOL_SIZE          0x0014u
#define GMAC_RXDMA_BASE        0x4000u
#define GMAC_RXDMA_SIZE        0x2000u
#define GMAC_MAC_BASE          0x6000u
#define GMAC_MAC_SIZE          0x0200u
#define GMAC_MIF_BASE          0x6200u
#define GMAC_MIF_SIZE          0x0020u
#define GMAC_PCS_BASE          0x9000u
#define GMAC_PCS_SIZE          0x0060u

/* Global registers (offsets within the GREG block). */
#define GREG_SEBSTATE          0x0000u
#define GREG_STAT              0x000Cu
#define GREG_IMASK             0x0010u
#define GREG_IACK              0x0014u
#define GREG_STAT2             0x001Cu
#define GREG_PCIESTAT          0x1000u
#define GREG_PCIEMASK          0x1004u
#define GREG_SWRST             0x1010u

#define GREG_STAT_TXINTME      0x00000001u
#define GREG_STAT_TXALL        0x00000002u
#define GREG_STAT_TXDONE       0x00000004u
#define GREG_STAT_RXDONE       0x00000010u
#define GREG_STAT_RXNOBUF      0x00000020u
#define GREG_STAT_RXTAGERR     0x00000040u
#define GREG_STAT_TXMAC        0x00004000u
#define GREG_STAT_RXMAC        0x00008000u
#define GREG_STAT_MAC          0x00010000u
#define GREG_STAT_TXNR         0xFFF80000u
#define GREG_STAT_TXNR_SHIFT   19
/* Edge latches cleared by a GREG_STAT read or an IACK write (divergence 5). */
#define GREG_STAT_LATCH        (GREG_STAT_TXALL | GREG_STAT_TXINTME | GREG_STAT_TXDONE | \
                                GREG_STAT_RXDONE | GREG_STAT_RXNOBUF | GREG_STAT_RXTAGERR)

#define GREG_SWRST_TXRST       0x00000001u
#define GREG_SWRST_RXRST       0x00000002u
#define GREG_SWRST_RSTOUT      0x00000004u

/* TX DMA registers. */
#define TXDMA_KICK             0x0000u
#define TXDMA_CFG              0x0004u
#define TXDMA_DBLOW            0x0008u
#define TXDMA_DBHI             0x000Cu
#define TXDMA_PCNT             0x0024u
#define TXDMA_SMACHINE         0x0028u
#define TXDMA_DPLOW            0x0030u
#define TXDMA_DPHI             0x0034u
#define TXDMA_TXDONE           0x0100u
#define TXDMA_FTAG             0x0108u
#define TXDMA_FSZ              0x0118u
#define TXDMA_CFG_ENABLE       0x00000001u
#define TXDMA_CFG_RINGSZ       0x0000001Eu

/* RX DMA registers. */
#define RXDMA_CFG              0x0000u
#define RXDMA_DBLOW            0x0004u
#define RXDMA_DBHI             0x0008u
#define RXDMA_PCNT             0x0018u
#define RXDMA_SMACHINE         0x001Cu
#define RXDMA_PTHRESH          0x0020u
#define RXDMA_DPLOW            0x0024u
#define RXDMA_DPHI             0x0028u
#define RXDMA_KICK             0x0100u
#define RXDMA_DONE             0x0104u
#define RXDMA_BLANK            0x0108u
#define RXDMA_FTAG             0x0110u
#define RXDMA_FSZ              0x0120u
#define RXDMA_CFG_ENABLE       0x00000001u
#define RXDMA_CFG_RINGSZ       0x0000001Eu
#define RXDMA_CFG_FBOFF        0x00001C00u
#define RXDMA_CFG_CSUMOFF      0x000FE000u

/* MAC registers. */
#define MAC_TXRST              0x0000u
#define MAC_RXRST              0x0004u
#define MAC_TXSTAT             0x0010u
#define MAC_RXSTAT             0x0014u
#define MAC_CSTAT              0x0018u
#define MAC_TXMASK             0x0020u
#define MAC_RXMASK             0x0024u
#define MAC_MCMASK             0x0028u
#define MAC_TXCFG              0x0030u
#define MAC_RXCFG              0x0034u
#define MAC_XIFCFG             0x003Cu
#define MAC_MINFSZ             0x0050u
#define MAC_MAXFSZ             0x0054u
#define MAC_ADDR0              0x0080u
#define MAC_ADDR1              0x0084u
#define MAC_ADDR2              0x0088u
#define MAC_ADDR3              0x008Cu
#define MAC_ADDR4              0x0090u
#define MAC_ADDR5              0x0094u
#define MAC_HASH0              0x00C0u
#define MAC_PATMPS             0x0114u
#define MAC_SMACHINE           0x0134u
#define MAC_CSTAT_PTR          0xFFFF0000u
#define MAC_TXCFG_ENAB         0x00000001u
#define MAC_RXCFG_ENAB         0x00000001u
#define MAC_RXCFG_SFCS         0x00000004u
#define MAC_RXCFG_PROM         0x00000008u
#define MAC_RXCFG_PGRP         0x00000010u
#define MAC_RXCFG_HFE          0x00000020u
#define MAC_XIFCFG_LBCK        0x00000002u

/* MIF registers and frame fields. */
#define MIF_FRAME              0x000Cu
#define MIF_CFG                0x0010u
#define MIF_STATUS             0x0018u
#define MIF_SMACHINE           0x001Cu
#define MIF_FRAME_OP           0x30000000u
#define MIF_FRAME_PHYAD        0x0F800000u
#define MIF_FRAME_REGAD        0x007C0000u
#define MIF_FRAME_TALSB        0x00010000u
#define MIF_FRAME_DATA         0x0000FFFFu
#define MIF_CFG_MDI0           0x00000100u
#define MIF_CFG_MDI1           0x00000200u

/* PCS registers (read-only ones). */
#define PCS_MIISTAT            0x0004u
#define PCS_ISTAT              0x0018u
#define PCS_SSTATE             0x005Cu

/* Descriptor control/status bits (little-endian 64-bit words in guest RAM). */
#define GMAC_TXD_BUFSZ         0x0000000000007FFFull
#define GMAC_TXD_CSTART        0x00000000001F8000ull
#define GMAC_TXD_COFF          0x000000001FE00000ull
#define GMAC_TXD_CENAB         0x0000000020000000ull
#define GMAC_TXD_EOF           0x0000000040000000ull
#define GMAC_TXD_SOF           0x0000000080000000ull
#define GMAC_TXD_INTME         0x0000000100000000ull
#define GMAC_RXD_HPASS         0x1000000000000000ull
#define GMAC_RXD_ALTMAC        0x2000000000000000ull

/* Largest frame the TX assembler holds (QEMU MAX_PACKET_SIZE: jumbo 9000 + headers). */
#define GMAC_MAX_PACKET        9016u

/* MII register numbers the PHY model answers. */
#define GMAC_MII_BMCR          0x00u
#define GMAC_MII_BMSR          0x01u
#define GMAC_MII_PHYID1        0x02u
#define GMAC_MII_PHYID2        0x03u
#define GMAC_MII_ANAR          0x04u
#define GMAC_MII_ANLPAR        0x05u
#define GMAC_MII_BCM5201_AUXSTAT 0x18u
#define GMAC_MII_BMSR_LINK_ST  0x0004u
#define GMAC_MII_BMSR_AUTONEG  0x0008u
#define GMAC_MII_BMSR_AN_COMP  0x0020u
#define GMAC_MII_BMSR_100TX_FD 0x4000u
#define GMAC_MII_ANLPAR_TXFD   0x0100u

typedef void (*GmacIRQFn)(void *opaque, bool asserted);
/* Guest-physical DMA. Returns 0 on success, nonzero if any byte is unbacked. */
typedef int (*GmacMemoryFn)(void *opaque, uint32_t physical_addr, void *buf,
                            size_t len, int write);
/* One complete frame leaving the wire side of the MAC. */
typedef void (*GmacTxFn)(void *opaque, const uint8_t *frame, size_t len);

#define GMAC_TRACE_CAP 64u

class DeviceStateWriter;
class DeviceStateReader;

struct Gmac {
	uint32_t base;            /* guest-physical BAR0 base (0 in pure unit tests) */
	uint8_t mac_addr[6];      /* factory address loaded into MAC_ADDR0..2 at PCI reset */
	uint32_t phy_addr;        /* MDIO address the PHY answers at (0 on Core99, as QEMU) */
	bool link_up;             /* host-side link state reflected in BMSR */

	uint32_t gregs[GMAC_GREG_SIZE >> 2];
	uint32_t txdma[GMAC_TXDMA_SIZE >> 2];
	uint32_t rxdma[GMAC_RXDMA_SIZE >> 2];
	uint32_t macregs[GMAC_MAC_SIZE >> 2];
	uint32_t mifregs[GMAC_MIF_SIZE >> 2];
	uint32_t pcsregs[GMAC_PCS_SIZE >> 2];

	uint32_t rx_mask, tx_mask; /* ring size - 1, derived from the CFG RINGSZ fields */
	uint8_t tx_data[GMAC_MAX_PACKET];
	uint32_t tx_size;
	uint64_t tx_first_ctl;     /* SOF descriptor's control word for the frame in progress */

	GmacIRQFn irq_fn;
	void *irq_opaque;
	bool irq_asserted;
	GmacMemoryFn memory;
	void *memory_opaque;
	GmacTxFn tx_fn;
	void *tx_opaque;

	/* Diagnostics: capture-only under the region lock, emitted from safe threads. */
	uint64_t reads, writes;
	uint64_t unmapped_accesses;   /* holes between blocks and undecoded offsets */
	uint64_t odd_size_accesses;   /* divergence 4 above */
	uint32_t sw_resets;           /* GREG_SWRST writes that reset a channel */
	uint64_t mif_frames;          /* MIF_FRAME writes */
	uint64_t mif_phy_reads;       /* well-formed read frames addressed to our PHY */
	uint64_t mif_phy_writes;
	uint64_t tx_kicks, tx_descs, tx_frames, tx_dropped_no_sink, tx_overflows;
	uint64_t rx_frames, rx_dropped_disabled, rx_dropped_size, rx_dropped_filter,
	         rx_ring_full;
	uint64_t dma_failures;
	uint64_t irq_raises;
	uint64_t rx_irq_raises;       /* raises with RXDONE/RXNOBUF unmasked in STAT (B3 receipt) */
	uint32_t write_trace_off[GMAC_TRACE_CAP];   /* first writes: BAR offset + value */
	uint32_t write_trace_value[GMAC_TRACE_CAP];
	uint32_t write_trace_count;
	uint32_t mif_trace[GMAC_TRACE_CAP];         /* first MIF frames as written */
	uint32_t mif_trace_count;

	bool SaveState(DeviceStateWriter &w) const;
	bool LoadState(DeviceStateReader &r, const uint8_t *mac_override = NULL);
};

/* Power-on/PCI reset. Loads mac into MAC_ADDR0..2, phy_addr=0, link up, clears
 * all bindings and counters. Call before bus registration (dev_openpic ordering). */
extern void GmacReset(Gmac *g, uint32_t base, const uint8_t mac[6]);
extern void GmacBindIRQOutput(Gmac *g, GmacIRQFn fn, void *opaque);
extern void GmacBindMemory(Gmac *g, GmacMemoryFn fn, void *opaque);
extern void GmacBindTx(Gmac *g, GmacTxFn fn, void *opaque);
extern void GmacSetLinkUp(Gmac *g, bool up);
/* Override the station MAC address for per-clone snapshot identity.
 * Updates both the factory address (reloaded on PCI reset) and live MAC_ADDR0..2
 * hardware filter registers. Caveat: a running Mac OS 9 Open Transport stack may
 * continue using its boot-time cached MAC address read from OF `local-mac-address`
 * or driver init until the guest network interface is reconfigured or restarted. */
extern void GmacSetMacAddress(Gmac *g, const uint8_t mac[6]);
extern bool GmacHasInFlightDMA(const Gmac *g);

/* MMIODevice trampolines: addr is guest-physical (base-relative decode inside). */
extern uint64_t GmacRead(void *opaque, uint32_t addr, unsigned size);
extern void     GmacWrite(void *opaque, uint32_t addr, unsigned size, uint64_t value);

/* RX side. CanReceive mirrors QEMU's can_receive: MAC+DMA enabled and ring not full.
 * Receive returns len when the frame was consumed (delivered OR filtered/dropped)
 * and 0 when the caller must hold it and retry (disabled or ring full). */
extern bool   GmacCanReceive(const Gmac *g);
extern size_t GmacReceive(Gmac *g, const uint8_t *frame, size_t len);

/* Exposed for tests: the PHY's answer to an MII read at (phy, reg). */
extern uint16_t GmacMiiRead(const Gmac *g, uint8_t phy, uint8_t reg);
/* Reflected CRC-32 of the destination address, no final inversion (hash filter). */
extern uint32_t GmacCrc32Le(const uint8_t *p, size_t len);
/* Internet ones'-complement checksum of big-endian 16-bit words, inverted. */
extern uint16_t GmacRawChecksum(const uint8_t *p, size_t len);

#endif /* DEV_GMAC_H */
