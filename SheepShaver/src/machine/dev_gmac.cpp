/*
 *  dev_gmac.cpp - Apple UniNorth GMAC (Sun GEM) Ethernet controller (#2670 B1).
 *
 *  Adapted from QEMU hw/net/sungem.c (GPL-2.0-or-later; Copyright 2016 Ben
 *  Herrenschmidt, Copyright 2017 Mark Cave-Ayland). The header lists the scope and five deliberate
 *  divergences; each one is pinned by test_dev_gmac.cpp.
 *
 *  §2g: every entry point below can run under the MMIO region lock on the Mach
 *  exception thread. No malloc, no stdio.
 */

#include "dev_gmac.h"
#include "device_state_codec.h"

#include <string.h>

/* ---- small helpers -------------------------------------------------------- */

static inline uint64_t le64_load(const uint8_t *p)
{
	uint64_t v = 0;
	for (int i = 7; i >= 0; i--)
		v = (v << 8) | p[i];
	return v;
}

static inline void le64_store(uint8_t *p, uint64_t v)
{
	for (int i = 0; i < 8; i++) {
		p[i] = (uint8_t)v;
		v >>= 8;
	}
}

uint32_t GmacCrc32Le(const uint8_t *p, size_t len)
{
	/* Reflected CRC-32 (poly 0xEDB88320), init all-ones, NO final inversion: the
	 * GEM hash filter indexes on this raw remainder (QEMU net_crc32_le contract). */
	uint32_t crc = 0xFFFFFFFFu;
	for (size_t i = 0; i < len; i++) {
		crc ^= p[i];
		for (int b = 0; b < 8; b++)
			crc = (crc >> 1) ^ ((crc & 1u) ? 0xEDB88320u : 0u);
	}
	return crc;
}

uint16_t GmacRawChecksum(const uint8_t *p, size_t len)
{
	uint32_t sum = 0;
	for (size_t i = 0; i < len; i++)
		sum += (i & 1) ? p[i] : ((uint32_t)p[i] << 8);
	while (sum >> 16)
		sum = (sum & 0xFFFFu) + (sum >> 16);
	return (uint16_t)~sum;
}

static void gmac_trace_write(Gmac *g, uint32_t off, uint32_t value)
{
	if (g->write_trace_count < GMAC_TRACE_CAP) {
		g->write_trace_off[g->write_trace_count] = off;
		g->write_trace_value[g->write_trace_count] = value;
	}
	g->write_trace_count++;
}

static bool gmac_dma(Gmac *g, uint32_t addr, void *buf, size_t len, int write)
{
	if (len == 0)
		return true;
	if (g->memory == NULL || (uint64_t)addr + len > 0x100000000ull ||
	    g->memory(g->memory_opaque, addr, buf, len, write) != 0) {
		g->dma_failures++;
		return false;
	}
	return true;
}

/* ---- interrupt evaluation ------------------------------------------------- */

static void gmac_eval_irq(Gmac *g)
{
	/* INTA = any status bit (TX completion count excluded) that IMASK leaves open. */
	uint32_t stat = g->gregs[GREG_STAT >> 2] & ~GREG_STAT_TXNR;
	bool level = (stat & ~g->gregs[GREG_IMASK >> 2]) != 0;
	if (level == g->irq_asserted)
		return;
	g->irq_asserted = level;
	if (level) {
		g->irq_raises++;
		/* #2670 B3 receipt: an INTA edge that an unmasked RX source helped raise. */
		if (stat & ~g->gregs[GREG_IMASK >> 2] & (GREG_STAT_RXDONE | GREG_STAT_RXNOBUF))
			g->rx_irq_raises++;
	}
	if (g->irq_fn != NULL)
		g->irq_fn(g->irq_opaque, level);
}

static void gmac_set_status(Gmac *g, uint32_t bits, bool on)
{
	if (on)
		g->gregs[GREG_STAT >> 2] |= bits;
	else
		g->gregs[GREG_STAT >> 2] &= ~bits;
	gmac_eval_irq(g);
}

static void gmac_eval_cascade(Gmac *g)
{
	/* Divergence 1: hardware semantics, a MAC source cascades into GREG_STAT
	 * when its status bit is set and NOT masked. */
	const uint32_t *m = g->macregs;
	gmac_set_status(g, GREG_STAT_TXMAC, (m[MAC_TXSTAT >> 2] & ~m[MAC_TXMASK >> 2]) != 0);
	gmac_set_status(g, GREG_STAT_RXMAC, (m[MAC_RXSTAT >> 2] & ~m[MAC_RXMASK >> 2]) != 0);
	gmac_set_status(g, GREG_STAT_MAC,
	                (m[MAC_CSTAT >> 2] & ~MAC_CSTAT_PTR & ~m[MAC_MCMASK >> 2]) != 0);
}

/* ---- ring geometry and channel resets ------------------------------------- */

static uint32_t ring_entries(uint32_t cfg)
{
	/* RINGSZ code n in bits 1..4 selects 32 << n descriptors (32..8192 valid;
	 * clamp reserved codes n > 8 to 8192 to prevent 1M-descriptor stalls). */
	uint32_t n = (cfg & TXDMA_CFG_RINGSZ) >> 1;
	if (n > 8u)
		n = 8u;
	return 1u << (n + 5u);
}

static void gmac_update_masks(Gmac *g)
{
	g->rx_mask = ring_entries(g->rxdma[RXDMA_CFG >> 2]) - 1;
	g->tx_mask = ring_entries(g->txdma[TXDMA_CFG >> 2]) - 1;
}

static void gmac_reset_rx(Gmac *g)
{
	g->rxdma[RXDMA_FSZ >> 2] = 0x140;
	g->rxdma[RXDMA_DONE >> 2] = 0;
	g->rxdma[RXDMA_KICK >> 2] = 0;
	g->rxdma[RXDMA_CFG >> 2] = 0x1000010;
	g->rxdma[RXDMA_PTHRESH >> 2] = 0xF8;
	g->rxdma[RXDMA_BLANK >> 2] = 0;
	gmac_update_masks(g);
}

static void gmac_reset_tx(Gmac *g)
{
	g->txdma[TXDMA_FSZ >> 2] = 0x90;
	g->txdma[TXDMA_TXDONE >> 2] = 0;
	g->txdma[TXDMA_KICK >> 2] = 0;
	g->txdma[TXDMA_CFG >> 2] = 0x118010;
	gmac_update_masks(g);
	g->tx_size = 0;
	g->tx_first_ctl = 0;
}

static void gmac_reset_all(Gmac *g, bool pci_reset)
{
	gmac_reset_rx(g);
	gmac_reset_tx(g);
	/* IMASK resets to 0x0FFFFFFF exactly as QEMU: bits 28..31 lie inside TXNR,
	 * which never reaches the interrupt evaluation, so the value is equivalent
	 * to all-masked. */
	g->gregs[GREG_IMASK >> 2] = 0x0FFFFFFFu;
	g->gregs[GREG_STAT >> 2] = 0;
	if (pci_reset) {
		g->gregs[GREG_SWRST >> 2] = 0;
		g->macregs[MAC_ADDR0 >> 2] = ((uint32_t)g->mac_addr[4] << 8) | g->mac_addr[5];
		g->macregs[MAC_ADDR1 >> 2] = ((uint32_t)g->mac_addr[2] << 8) | g->mac_addr[3];
		g->macregs[MAC_ADDR2 >> 2] = ((uint32_t)g->mac_addr[0] << 8) | g->mac_addr[1];
	} else {
		g->gregs[GREG_SWRST >> 2] &= GREG_SWRST_RSTOUT;
	}
	g->mifregs[MIF_CFG >> 2] = MIF_CFG_MDI0;
	gmac_eval_irq(g);
}

/* ---- MIF / PHY ------------------------------------------------------------ */

uint16_t GmacMiiRead(const Gmac *g, uint8_t phy, uint8_t reg)
{
	/* A BCM5201-like 10/100 PHY (ID 0x0040:6210), autonegotiated to 100 full
	 * duplex, the same answers QEMU gives Apple's driver. Absent addresses read
	 * all-ones, the MDIO bus's pulled-up idle state. */
	if (phy != g->phy_addr)
		return 0xFFFF;
	switch (reg) {
	case GMAC_MII_BMCR:   return 0;
	case GMAC_MII_PHYID1: return 0x0040;
	case GMAC_MII_PHYID2: return 0x6210;
	case GMAC_MII_BMSR:
		return g->link_up
		     ? (GMAC_MII_BMSR_100TX_FD | GMAC_MII_BMSR_AN_COMP |
		        GMAC_MII_BMSR_AUTONEG | GMAC_MII_BMSR_LINK_ST)
		     : (GMAC_MII_BMSR_100TX_FD | GMAC_MII_BMSR_AUTONEG);
	case GMAC_MII_ANAR:
	case GMAC_MII_ANLPAR: return GMAC_MII_ANLPAR_TXFD;
	case GMAC_MII_BCM5201_AUXSTAT: return 3; /* 100 Mb/s, full duplex */
	default: return 0;
	}
}

static uint32_t gmac_mif_frame(Gmac *g, uint32_t val)
{
	/* Frame-mode MDIO: bits 31:30 must be the 01 start delimiter. The register
	 * then reads back with TA LSB set, which is the driver's "done" poll bit
	 * (frames complete instantly here). */
	if (g->mif_trace_count < GMAC_TRACE_CAP)
		g->mif_trace[g->mif_trace_count] = val;
	g->mif_trace_count++;
	g->mif_frames++;
	if ((val >> 30) != 1)
		return 0xFFFF;
	uint8_t phy = (uint8_t)((val & MIF_FRAME_PHYAD) >> 23);
	uint8_t reg = (uint8_t)((val & MIF_FRAME_REGAD) >> 18);
	switch ((val & MIF_FRAME_OP) >> 28) {
	case 1: /* write: PHY registers are not writable in this model */
		if (phy == g->phy_addr)
			g->mif_phy_writes++;
		return val | MIF_FRAME_TALSB;
	case 2:
		if (phy == g->phy_addr)
			g->mif_phy_reads++;
		return (uint32_t)GmacMiiRead(g, phy, reg) | MIF_FRAME_TALSB;
	default:
		return 0xFFFFu | MIF_FRAME_TALSB;
	}
}

/* ---- TX engine ------------------------------------------------------------ */

static void gmac_send(Gmac *g, const uint8_t *buf, size_t len)
{
	if (g->macregs[MAC_XIFCFG >> 2] & MAC_XIFCFG_LBCK) {
		GmacReceive(g, buf, len);
		return;
	}
	g->tx_frames++;
	if (g->tx_fn != NULL)
		g->tx_fn(g->tx_opaque, buf, len);
	else
		g->tx_dropped_no_sink++;
}

static void gmac_tx_desc(Gmac *g, uint64_t ctl, uint64_t buffer)
{
	if (ctl & GMAC_TXD_SOF) {
		/* SOF restarts assembly; an unfinished earlier frame is discarded. */
		g->tx_size = 0;
		g->tx_first_ctl = ctl;
	}
	uint32_t len = (uint32_t)(ctl & GMAC_TXD_BUFSZ);
	if (g->tx_size + len > GMAC_MAX_PACKET) {
		g->tx_overflows++;
		len = GMAC_MAX_PACKET - g->tx_size;
	}
	if (len != 0) {
		if (buffer >> 32)
			g->dma_failures++;
		else if (!gmac_dma(g, (uint32_t)buffer, &g->tx_data[g->tx_size], len, 0))
			memset(&g->tx_data[g->tx_size], 0, len);
		g->tx_size += len;
	}
	if (ctl & GMAC_TXD_EOF) {
		if (g->tx_first_ctl & GMAC_TXD_CENAB) {
			uint32_t start = (uint32_t)((g->tx_first_ctl & GMAC_TXD_CSTART) >> 15);
			uint32_t off = (uint32_t)((g->tx_first_ctl & GMAC_TXD_COFF) >> 21);
			if (g->tx_size >= 2 && start <= g->tx_size - 2 && off <= g->tx_size - 2) {
				uint16_t c = GmacRawChecksum(g->tx_data + start, g->tx_size - start);
				g->tx_data[off] = (uint8_t)(c >> 8);
				g->tx_data[off + 1] = (uint8_t)c;
			}
		}
		gmac_send(g, g->tx_data, g->tx_size);
		g->tx_size = 0;
		g->tx_first_ctl = 0;
	}
}

static void gmac_tx_kick(Gmac *g)
{
	g->tx_kicks++;
	/* Both TX DMA and TX MAC must be enabled; a kick while disabled is how drivers
	 * reposition the producer index, so it is accepted and nothing moves. */
	if (!(g->txdma[TXDMA_CFG >> 2] & TXDMA_CFG_ENABLE) ||
	    !(g->macregs[MAC_TXCFG >> 2] & MAC_TXCFG_ENAB))
		return;
	if (g->txdma[TXDMA_DBHI >> 2] != 0) { /* divergence 3 */
		g->dma_failures++;
		return;
	}
	uint32_t dbase = g->txdma[TXDMA_DBLOW >> 2];
	uint32_t comp = g->txdma[TXDMA_TXDONE >> 2] & g->tx_mask;
	uint32_t kick = g->txdma[TXDMA_KICK >> 2] & g->tx_mask;
	/* Bounded by the ring: comp advances by one per pass and reaches kick. */
	while (comp != kick) {
		uint8_t d[16];
		uint64_t ctl = 0, buffer = 0;
		if (gmac_dma(g, dbase + comp * 16u, d, sizeof(d), 0)) {
			ctl = le64_load(d);
			buffer = le64_load(d + 8);
		}
		g->tx_descs++;
		gmac_tx_desc(g, ctl, buffer);
		uint32_t ints = GREG_STAT_TXDONE;
		if (ctl & GMAC_TXD_INTME)
			ints |= GREG_STAT_TXINTME;
		gmac_set_status(g, ints, true);
		comp = (comp + 1) & g->tx_mask;
		g->txdma[TXDMA_TXDONE >> 2] = comp;
	}
	gmac_set_status(g, GREG_STAT_TXALL, true);
}

/* ---- RX engine ------------------------------------------------------------ */

static bool rx_full(const Gmac *g, uint32_t kick, uint32_t done)
{
	return kick == ((done + 1) & g->rx_mask);
}

bool GmacCanReceive(const Gmac *g)
{
	if (!(g->macregs[MAC_RXCFG >> 2] & MAC_RXCFG_ENAB) ||
	    !(g->rxdma[RXDMA_CFG >> 2] & RXDMA_CFG_ENABLE))
		return false;
	return !rx_full(g, g->rxdma[RXDMA_KICK >> 2], g->rxdma[RXDMA_DONE >> 2]);
}

enum { RX_NO_MATCH, RX_PROMISC, RX_BCAST, RX_ALLMCAST, RX_MCAST, RX_MAC, RX_ALTMAC };

static int gmac_rx_filter(const Gmac *g, const uint8_t *da, uint32_t crc)
{
	uint32_t rxcfg = g->macregs[MAC_RXCFG >> 2];
	if (rxcfg & MAC_RXCFG_PROM)
		return RX_PROMISC;
	uint32_t w0 = ((uint32_t)da[4] << 8) | da[5];
	uint32_t w1 = ((uint32_t)da[2] << 8) | da[3];
	uint32_t w2 = ((uint32_t)da[0] << 8) | da[1];
	if (w0 == 0xFFFF && w1 == 0xFFFF && w2 == 0xFFFF)
		return RX_BCAST;
	if (da[0] & 1) {
		if (rxcfg & MAC_RXCFG_PGRP)
			return RX_ALLMCAST;
		if (rxcfg & MAC_RXCFG_HFE) {
			/* 256-bit hash: top CRC byte; bits 7..4 pick one of 16 HASH words,
			 * bits 3..0 pick a bit counted from that word's MSB (bit 15). */
			uint32_t h = crc >> 24;
			uint32_t word = g->macregs[(MAC_HASH0 + ((h >> 2) & 0x3C)) >> 2];
			if (word & (1u << (15 - (h & 0xF))))
				return RX_MCAST;
		}
		return RX_NO_MATCH;
	}
	const uint32_t *m = g->macregs;
	if (w0 == m[MAC_ADDR0 >> 2] && w1 == m[MAC_ADDR1 >> 2] && w2 == m[MAC_ADDR2 >> 2])
		return RX_MAC;
	if (w0 == m[MAC_ADDR3 >> 2] && w1 == m[MAC_ADDR4 >> 2] && w2 == m[MAC_ADDR5 >> 2])
		return RX_ALTMAC;
	return RX_NO_MATCH;
}

size_t GmacReceive(Gmac *g, const uint8_t *frame, size_t len)
{
	uint32_t rxcfg = g->macregs[MAC_RXCFG >> 2];
	uint32_t dcfg = g->rxdma[RXDMA_CFG >> 2];
	if (!(dcfg & RXDMA_CFG_ENABLE) || !(rxcfg & MAC_RXCFG_ENAB)) {
		g->rx_dropped_disabled++;
		return 0;
	}
	uint32_t fcs = (rxcfg & MAC_RXCFG_SFCS) ? 0 : 4;
	/* MAXFSZ is driver-programmed and resets to 0, so nothing is received until
	 * the driver sets it (QEMU-identical; the frame is consumed, not retried). */
	uint32_t max_fsize = g->macregs[MAC_MAXFSZ >> 2] & 0x7FFF;
	if (len < 6 || len + 4 > max_fsize) {
		g->rx_dropped_size++;
		return len;
	}
	uint32_t crc = GmacCrc32Le(frame, 6);
	int cond = gmac_rx_filter(g, frame, crc);
	if (cond == RX_NO_MATCH) {
		g->rx_dropped_filter++;
		return len;
	}
	uint32_t kick = g->rxdma[RXDMA_KICK >> 2] & g->rx_mask;
	uint32_t done = g->rxdma[RXDMA_DONE >> 2] & g->rx_mask;
	if (rx_full(g, kick, done)) {
		g->rx_ring_full++;
		return 0;
	}
	if (g->rxdma[RXDMA_DBHI >> 2] != 0) { /* divergence 3 */
		g->dma_failures++;
		return 0;
	}
	uint32_t dbase = g->rxdma[RXDMA_DBLOW >> 2];
	uint8_t d[16];
	if (!gmac_dma(g, dbase + done * 16u, d, sizeof(d), 0))
		return 0;
	uint64_t buffer = le64_load(d + 8);
	/* Buffer is 8-byte aligned; FBOFF places the first byte 0..7 bytes in (drivers
	 * use 2 so the IP header lands 4-byte aligned). */
	uint64_t baddr = (buffer & ~7ull) | ((dcfg & RXDMA_CFG_FBOFF) >> 10);
	if ((baddr >> 32) != 0 || !gmac_dma(g, (uint32_t)baddr, (void *)frame, len, 1))
		return 0;
	uint32_t coff = (dcfg & RXDMA_CFG_CSUMOFF) >> 13;
	uint16_t csum = coff < len ? GmacRawChecksum(frame + coff, len - coff) : 0xFFFF;
	/* Completed status: OWN (bit 63) clear hands the slot back to the driver;
	 * length incl. FCS in 30:16, hash bits in 59:44, raw checksum in 15:0. */
	uint64_t status = ((uint64_t)(len + fcs) << 16) |
	                  ((uint64_t)(crc >> 16) << 44) | csum;
	if (cond == RX_MCAST)
		status |= GMAC_RXD_HPASS;
	if (cond == RX_ALTMAC)
		status |= GMAC_RXD_ALTMAC;
	le64_store(d, status);
	if (!gmac_dma(g, dbase + done * 16u, d, 8, 1))
		return 0;
	done = (done + 1) & g->rx_mask;
	g->rxdma[RXDMA_DONE >> 2] = done;
	g->rx_frames++;
	uint32_t ints = GREG_STAT_RXDONE;
	if (rx_full(g, kick, done))
		ints |= GREG_STAT_RXNOBUF;
	gmac_set_status(g, ints, true);
	return len;
}

/* ---- register blocks ------------------------------------------------------ */

static bool greg_decoded(uint32_t a) { return a < 0x20 || (a >= 0x1000 && a <= 0x1010); }
static bool txdma_decoded(uint32_t a) { return a < 0x38 || (a >= 0x100 && a <= 0x118); }
static bool rxdma_decoded(uint32_t a) { return a <= 0x28 || (a >= 0x100 && a <= 0x120); }
static bool pcs_decoded(uint32_t a) { return a <= 0x18 || (a >= 0x50 && a <= 0x5C); }

static uint32_t gmac_unmapped(Gmac *g)
{
	/* Holes and undecoded offsets read 0 and are counted, so a driver probing a
	 * register this model lacks shows up in the receipt instead of vanishing. */
	g->unmapped_accesses++;
	return 0;
}

static uint32_t gmac_read32(Gmac *g, uint32_t off)
{
	if (off < GMAC_GREG_BASE + GMAC_GREG_SIZE) {
		uint32_t a = off - GMAC_GREG_BASE;
		if (!greg_decoded(a))
			return gmac_unmapped(g);
		uint32_t v = g->gregs[a >> 2];
		uint32_t txnr = g->txdma[TXDMA_TXDONE >> 2] << GREG_STAT_TXNR_SHIFT;
		if (a == GREG_STAT) {
			g->gregs[GREG_STAT >> 2] &= ~GREG_STAT_LATCH;
			gmac_eval_irq(g);
			v = (v & ~GREG_STAT_TXNR) | txnr;
		} else if (a == GREG_STAT2) {
			v = (g->gregs[GREG_STAT >> 2] & ~GREG_STAT_TXNR) | txnr;
		}
		return v;
	}
	if (off >= GMAC_TXDMA_BASE && off < GMAC_TXDMA_BASE + GMAC_TXDMA_SIZE) {
		uint32_t a = off - GMAC_TXDMA_BASE;
		if (!txdma_decoded(a))
			return gmac_unmapped(g);
		return g->txdma[a >> 2];
	}
	if (off >= GMAC_WOL_BASE && off < GMAC_WOL_BASE + GMAC_WOL_SIZE)
		return 0xFFFFFFFFu; /* WOL unimplemented: reads float high, as QEMU */
	if (off >= GMAC_RXDMA_BASE && off < GMAC_RXDMA_BASE + GMAC_RXDMA_SIZE) {
		uint32_t a = off - GMAC_RXDMA_BASE;
		if (!rxdma_decoded(a))
			return gmac_unmapped(g);
		return g->rxdma[a >> 2];
	}
	if (off >= GMAC_MAC_BASE && off < GMAC_MAC_BASE + GMAC_MAC_SIZE) {
		uint32_t a = off - GMAC_MAC_BASE;
		if (a > MAC_SMACHINE)
			return gmac_unmapped(g);
		uint32_t v = g->macregs[a >> 2];
		if (a == MAC_TXSTAT || a == MAC_RXSTAT) {
			g->macregs[a >> 2] = 0;          /* clear-on-read */
			gmac_eval_cascade(g);
		} else if (a == MAC_CSTAT) {
			g->macregs[a >> 2] &= MAC_CSTAT_PTR; /* pause time survives */
			gmac_eval_cascade(g);
		}
		return v;
	}
	if (off >= GMAC_MIF_BASE && off < GMAC_MIF_BASE + GMAC_MIF_SIZE)
		return g->mifregs[(off - GMAC_MIF_BASE) >> 2];
	if (off >= GMAC_PCS_BASE && off < GMAC_PCS_BASE + GMAC_PCS_SIZE) {
		uint32_t a = off - GMAC_PCS_BASE;
		if (!pcs_decoded(a))
			return gmac_unmapped(g);
		return g->pcsregs[a >> 2];
	}
	return gmac_unmapped(g);
}

static void gmac_write32(Gmac *g, uint32_t off, uint32_t val)
{
	if (off < GMAC_GREG_BASE + GMAC_GREG_SIZE) {
		uint32_t a = off - GMAC_GREG_BASE;
		if (!greg_decoded(a)) {
			g->unmapped_accesses++;
			return;
		}
		switch (a) {
		case GREG_SEBSTATE: case GREG_STAT: case GREG_STAT2: case GREG_PCIESTAT:
			return; /* read-only */
		case GREG_IACK:
			g->gregs[GREG_STAT >> 2] &= ~(val & GREG_STAT_LATCH);
			gmac_eval_irq(g);
			return;
		case GREG_PCIEMASK:
			val &= 0x7;
			break;
		}
		g->gregs[a >> 2] = val;
		if (a == GREG_IMASK) {
			gmac_eval_irq(g);
		} else if (a == GREG_SWRST) {
			uint32_t which = val & (GREG_SWRST_TXRST | GREG_SWRST_RXRST);
			if (which != 0)
				g->sw_resets++;
			if (which == (GREG_SWRST_TXRST | GREG_SWRST_RXRST)) {
				gmac_reset_all(g, false);
			} else if (which != 0) {
				if (which == GREG_SWRST_RXRST)
					gmac_reset_rx(g);
				else
					gmac_reset_tx(g);
				g->gregs[GREG_SWRST >> 2] &= ~which; /* divergence 2: self-clear */
			}
		}
		return;
	}
	if (off >= GMAC_TXDMA_BASE && off < GMAC_TXDMA_BASE + GMAC_TXDMA_SIZE) {
		uint32_t a = off - GMAC_TXDMA_BASE;
		if (!txdma_decoded(a)) {
			g->unmapped_accesses++;
			return;
		}
		switch (a) {
		case TXDMA_TXDONE: case TXDMA_PCNT: case TXDMA_SMACHINE: case TXDMA_DPLOW:
		case TXDMA_DPHI: case TXDMA_FSZ: case TXDMA_FTAG:
			return;
		}
		g->txdma[a >> 2] = val;
		if (a == TXDMA_KICK)
			gmac_tx_kick(g);
		else if (a == TXDMA_CFG)
			gmac_update_masks(g);
		return;
	}
	if (off >= GMAC_WOL_BASE && off < GMAC_WOL_BASE + GMAC_WOL_SIZE)
		return; /* wake-on-LAN not modelled; writes ignored as QEMU */
	if (off >= GMAC_RXDMA_BASE && off < GMAC_RXDMA_BASE + GMAC_RXDMA_SIZE) {
		uint32_t a = off - GMAC_RXDMA_BASE;
		if (!rxdma_decoded(a)) {
			g->unmapped_accesses++;
			return;
		}
		switch (a) {
		case RXDMA_DONE: case RXDMA_PCNT: case RXDMA_SMACHINE: case RXDMA_DPLOW:
		case RXDMA_DPHI: case RXDMA_FSZ: case RXDMA_FTAG:
			return;
		}
		g->rxdma[a >> 2] = val;
		if (a == RXDMA_CFG)
			gmac_update_masks(g);
		return;
	}
	if (off >= GMAC_MAC_BASE && off < GMAC_MAC_BASE + GMAC_MAC_SIZE) {
		uint32_t a = off - GMAC_MAC_BASE;
		if (a > MAC_SMACHINE) {
			g->unmapped_accesses++;
			return;
		}
		switch (a) {
		/* TX/RX MAC reset commands complete instantly and read back 0 (done). */
		case MAC_TXRST: case MAC_RXRST: case MAC_TXSTAT: case MAC_RXSTAT:
		case MAC_CSTAT: case MAC_PATMPS: case MAC_SMACHINE:
			return;
		case MAC_MINFSZ:
			val &= 0x3FF;
			break;
		}
		g->macregs[a >> 2] = val;
		if (a == MAC_TXMASK || a == MAC_RXMASK || a == MAC_MCMASK)
			gmac_eval_cascade(g);
		else if (a == MAC_RXCFG)
			gmac_update_masks(g);
		return;
	}
	if (off >= GMAC_MIF_BASE && off < GMAC_MIF_BASE + GMAC_MIF_SIZE) {
		uint32_t a = off - GMAC_MIF_BASE;
		switch (a) {
		case MIF_STATUS: case MIF_SMACHINE:
			return;
		case MIF_CFG:
			/* One PHY, on MDIO_0: the "present" bits are read-only. */
			val = (val & ~MIF_CFG_MDI1) | MIF_CFG_MDI0;
			break;
		}
		g->mifregs[a >> 2] = (a == MIF_FRAME) ? gmac_mif_frame(g, val) : val;
		return;
	}
	if (off >= GMAC_PCS_BASE && off < GMAC_PCS_BASE + GMAC_PCS_SIZE) {
		uint32_t a = off - GMAC_PCS_BASE;
		if (!pcs_decoded(a)) {
			g->unmapped_accesses++;
			return;
		}
		if (a == PCS_MIISTAT || a == PCS_ISTAT || a == PCS_SSTATE)
			return;
		g->pcsregs[a >> 2] = val;
		return;
	}
	g->unmapped_accesses++;
}

/* ---- public entry points -------------------------------------------------- */

void GmacReset(Gmac *g, uint32_t base, const uint8_t mac[6])
{
	memset(g, 0, sizeof(*g));
	g->base = base;
	memcpy(g->mac_addr, mac, 6);
	g->phy_addr = 0;
	g->link_up = true;
	gmac_reset_all(g, true);
}

void GmacBindIRQOutput(Gmac *g, GmacIRQFn fn, void *opaque)
{
	g->irq_fn = fn;
	g->irq_opaque = opaque;
	if (fn != NULL)
		fn(opaque, g->irq_asserted);
}

void GmacBindMemory(Gmac *g, GmacMemoryFn fn, void *opaque)
{
	g->memory = fn;
	g->memory_opaque = opaque;
}

void GmacBindTx(Gmac *g, GmacTxFn fn, void *opaque)
{
	g->tx_fn = fn;
	g->tx_opaque = opaque;
}

void GmacSetLinkUp(Gmac *g, bool up)
{
	/* No MIF autopoll or PHY interrupt is modelled (none in QEMU either): the
	 * driver sees the new state on its next BMSR read. */
	g->link_up = up;
}

uint64_t GmacRead(void *opaque, uint32_t addr, unsigned size)
{
	Gmac *g = (Gmac *)opaque;
	uint32_t off = addr - g->base;
	g->reads++;
	if (off >= GMAC_MMIO_SIZE) {
		g->unmapped_accesses++;
		return 0;
	}
	if (size == 4 && (off & 3) == 0)
		return gmac_read32(g, off);
	/* Divergence 4: sub-word or misaligned access reads the containing word
	 * (in little-endian lane order, the register's PCI byte order). */
	g->odd_size_accesses++;
	uint32_t w = gmac_read32(g, off & ~3u);
	unsigned shift = (off & 3) * 8;
	uint64_t v = w >> shift;
	if (size == 1) return v & 0xFF;
	if (size == 2) return v & 0xFFFF;
	return v;
}

void GmacWrite(void *opaque, uint32_t addr, unsigned size, uint64_t value)
{
	Gmac *g = (Gmac *)opaque;
	uint32_t off = addr - g->base;
	g->writes++;
	if (off >= GMAC_MMIO_SIZE) {
		g->unmapped_accesses++;
		return;
	}
	uint32_t v = (uint32_t)value;
	if (!(size == 4 && (off & 3) == 0)) {
		/* Divergence 4: merge into the stored word without read side effects. */
		g->odd_size_accesses++;
		uint32_t aligned = off & ~3u;
		uint32_t cur = 0;
		if (aligned < GMAC_GREG_SIZE && greg_decoded(aligned))
			cur = g->gregs[aligned >> 2];
		else if (aligned >= GMAC_MAC_BASE && aligned < GMAC_MAC_BASE + GMAC_MAC_SIZE)
			cur = g->macregs[(aligned - GMAC_MAC_BASE) >> 2];
		unsigned shift = (off & 3) * 8;
		uint32_t mask = (size == 1 ? 0xFFu : size == 2 ? 0xFFFFu : 0xFFFFFFFFu) << shift;
		v = (cur & ~mask) | (((uint32_t)value << shift) & mask);
		off = aligned;
	}
	gmac_trace_write(g, off, v);
	gmac_write32(g, off, v);
}

void GmacSetMacAddress(Gmac *g, const uint8_t mac[6])
{
	if (!g || !mac)
		return;
	memcpy(g->mac_addr, mac, 6);
	g->macregs[MAC_ADDR0 >> 2] = ((uint32_t)mac[4] << 8) | mac[5];
	g->macregs[MAC_ADDR1 >> 2] = ((uint32_t)mac[2] << 8) | mac[3];
	g->macregs[MAC_ADDR2 >> 2] = ((uint32_t)mac[0] << 8) | mac[1];
}

bool GmacHasInFlightDMA(const Gmac *g)
{
	if (!g)
		return false;
	if (g->tx_size != 0)
		return true;
	if ((g->txdma[TXDMA_CFG >> 2] & TXDMA_CFG_ENABLE) != 0) {
		const uint32_t kick = g->txdma[TXDMA_KICK >> 2] & g->tx_mask;
		const uint32_t done = g->txdma[TXDMA_TXDONE >> 2] & g->tx_mask;
		if (kick != done)
			return true;
	}
	return false;
}

static const uint32_t kGmacStateTag = 0x43414D47u; /* "GMAC" */
static const uint16_t kGmacStateVersion = 1u;

bool Gmac::SaveState(DeviceStateWriter &w) const
{
	if (this->tx_size > GMAC_MAX_PACKET)
		return false;

	if (!w.BeginBlock(kGmacStateTag, kGmacStateVersion))
		return false;
	if (!w.WriteU32(this->base) ||
	    !w.WriteBytes(this->mac_addr, 6) ||
	    !w.WriteU32(this->phy_addr) ||
	    !w.WriteBool(this->link_up) ||
	    !w.WriteBool(this->irq_asserted) ||
	    !w.WriteU32(this->rx_mask) ||
	    !w.WriteU32(this->tx_mask) ||
	    !w.WriteU32(this->tx_size) ||
	    !w.WriteBytes(this->tx_data, this->tx_size) ||
	    !w.WriteU64(this->tx_first_ctl))
		return false;

	for (size_t i = 0; i < (GMAC_GREG_SIZE >> 2); ++i) {
		if (!w.WriteU32(this->gregs[i])) return false;
	}
	for (size_t i = 0; i < (GMAC_TXDMA_SIZE >> 2); ++i) {
		if (!w.WriteU32(this->txdma[i])) return false;
	}
	for (size_t i = 0; i < (GMAC_RXDMA_SIZE >> 2); ++i) {
		if (!w.WriteU32(this->rxdma[i])) return false;
	}
	for (size_t i = 0; i < (GMAC_MAC_SIZE >> 2); ++i) {
		if (!w.WriteU32(this->macregs[i])) return false;
	}
	for (size_t i = 0; i < (GMAC_MIF_SIZE >> 2); ++i) {
		if (!w.WriteU32(this->mifregs[i])) return false;
	}
	for (size_t i = 0; i < (GMAC_PCS_SIZE >> 2); ++i) {
		if (!w.WriteU32(this->pcsregs[i])) return false;
	}

	if (!w.WriteU64(this->reads) ||
	    !w.WriteU64(this->writes) ||
	    !w.WriteU64(this->unmapped_accesses) ||
	    !w.WriteU64(this->odd_size_accesses) ||
	    !w.WriteU32(this->sw_resets) ||
	    !w.WriteU64(this->mif_frames) ||
	    !w.WriteU64(this->mif_phy_reads) ||
	    !w.WriteU64(this->mif_phy_writes) ||
	    !w.WriteU64(this->tx_kicks) ||
	    !w.WriteU64(this->tx_descs) ||
	    !w.WriteU64(this->tx_frames) ||
	    !w.WriteU64(this->tx_dropped_no_sink) ||
	    !w.WriteU64(this->tx_overflows) ||
	    !w.WriteU64(this->rx_frames) ||
	    !w.WriteU64(this->rx_dropped_disabled) ||
	    !w.WriteU64(this->rx_dropped_size) ||
	    !w.WriteU64(this->rx_dropped_filter) ||
	    !w.WriteU64(this->rx_ring_full) ||
	    !w.WriteU64(this->dma_failures) ||
	    !w.WriteU64(this->irq_raises) ||
	    !w.WriteU64(this->rx_irq_raises))
		return false;
	return w.EndBlock();
}

bool Gmac::LoadState(DeviceStateReader &r, const uint8_t *mac_override)
{
	DeviceStateReader sub;
	if (!r.ReadBlock(kGmacStateTag, kGmacStateVersion, &sub))
		return false;

	uint32_t base_v = 0, phy_addr_v = 0, rx_mask_v = 0, tx_mask_v = 0, tx_size_v = 0;
	uint8_t mac_v[6];
	bool link_up_v = false, irq_asserted_v = false;
	uint64_t tx_first_ctl_v = 0;

	if (!sub.ReadU32(&base_v) ||
	    !sub.ReadBytes(mac_v, 6) ||
	    !sub.ReadU32(&phy_addr_v) ||
	    !sub.ReadBool(&link_up_v) ||
	    !sub.ReadBool(&irq_asserted_v) ||
	    !sub.ReadU32(&rx_mask_v) ||
	    !sub.ReadU32(&tx_mask_v) ||
	    !sub.ReadU32(&tx_size_v))
		return false;

	if (tx_size_v > GMAC_MAX_PACKET)
		return false;

	std::vector<uint8_t> tx_data_v(tx_size_v);
	if (tx_size_v > 0 && !sub.ReadBytes(&tx_data_v[0], tx_size_v))
		return false;
	if (!sub.ReadU64(&tx_first_ctl_v))
		return false;

	std::vector<uint32_t> gregs_v(GMAC_GREG_SIZE >> 2);
	std::vector<uint32_t> txdma_v(GMAC_TXDMA_SIZE >> 2);
	std::vector<uint32_t> rxdma_v(GMAC_RXDMA_SIZE >> 2);
	std::vector<uint32_t> macregs_v(GMAC_MAC_SIZE >> 2);
	std::vector<uint32_t> mifregs_v(GMAC_MIF_SIZE >> 2);
	std::vector<uint32_t> pcsregs_v(GMAC_PCS_SIZE >> 2);

	for (size_t i = 0; i < gregs_v.size(); ++i) {
		if (!sub.ReadU32(&gregs_v[i])) return false;
	}
	for (size_t i = 0; i < txdma_v.size(); ++i) {
		if (!sub.ReadU32(&txdma_v[i])) return false;
	}
	for (size_t i = 0; i < rxdma_v.size(); ++i) {
		if (!sub.ReadU32(&rxdma_v[i])) return false;
	}
	for (size_t i = 0; i < macregs_v.size(); ++i) {
		if (!sub.ReadU32(&macregs_v[i])) return false;
	}
	for (size_t i = 0; i < mifregs_v.size(); ++i) {
		if (!sub.ReadU32(&mifregs_v[i])) return false;
	}
	for (size_t i = 0; i < pcsregs_v.size(); ++i) {
		if (!sub.ReadU32(&pcsregs_v[i])) return false;
	}

	uint64_t c_reads = 0, c_writes = 0, c_unmap = 0, c_odd = 0;
	uint32_t c_swres = 0;
	uint64_t c_miff = 0, c_mipr = 0, c_mipw = 0;
	uint64_t c_txk = 0, c_txd = 0, c_txf = 0, c_txdn = 0, c_txov = 0;
	uint64_t c_rxf = 0, c_rxdd = 0, c_rxds = 0, c_rxdf = 0, c_rxrf = 0;
	uint64_t c_dmaf = 0, c_irqr = 0, c_rxirqr = 0;

	if (!sub.ReadU64(&c_reads) ||
	    !sub.ReadU64(&c_writes) ||
	    !sub.ReadU64(&c_unmap) ||
	    !sub.ReadU64(&c_odd) ||
	    !sub.ReadU32(&c_swres) ||
	    !sub.ReadU64(&c_miff) ||
	    !sub.ReadU64(&c_mipr) ||
	    !sub.ReadU64(&c_mipw) ||
	    !sub.ReadU64(&c_txk) ||
	    !sub.ReadU64(&c_txd) ||
	    !sub.ReadU64(&c_txf) ||
	    !sub.ReadU64(&c_txdn) ||
	    !sub.ReadU64(&c_txov) ||
	    !sub.ReadU64(&c_rxf) ||
	    !sub.ReadU64(&c_rxdd) ||
	    !sub.ReadU64(&c_rxds) ||
	    !sub.ReadU64(&c_rxdf) ||
	    !sub.ReadU64(&c_rxrf) ||
	    !sub.ReadU64(&c_dmaf) ||
	    !sub.ReadU64(&c_irqr) ||
	    !sub.ReadU64(&c_rxirqr) ||
	    !sub.ExpectEOF())
		return false;

	/* Ring masks must match the restored DMA RINGSZ configuration (power-of-two
	 * minus one in [31, 8191]); an inconsistent mask can cause an infinite loop
	 * in gmac_tx_kick. */
	if (rx_mask_v != ring_entries(rxdma_v[RXDMA_CFG >> 2]) - 1u ||
	    tx_mask_v != ring_entries(txdma_v[TXDMA_CFG >> 2]) - 1u)
		return false;

	/* Commit restored guest state; preserve host callbacks across restore. */
	this->base = base_v;
	memcpy(this->mac_addr, mac_v, 6);
	this->phy_addr = phy_addr_v;
	this->link_up = link_up_v;
	this->irq_asserted = irq_asserted_v;
	memcpy(this->gregs, &gregs_v[0], sizeof(this->gregs));
	memcpy(this->txdma, &txdma_v[0], sizeof(this->txdma));
	memcpy(this->rxdma, &rxdma_v[0], sizeof(this->rxdma));
	memcpy(this->macregs, &macregs_v[0], sizeof(this->macregs));
	memcpy(this->mifregs, &mifregs_v[0], sizeof(this->mifregs));
	memcpy(this->pcsregs, &pcsregs_v[0], sizeof(this->pcsregs));
	this->rx_mask = rx_mask_v;
	this->tx_mask = tx_mask_v;
	memset(this->tx_data, 0, sizeof(this->tx_data));
	if (tx_size_v > 0)
		memcpy(this->tx_data, &tx_data_v[0], tx_size_v);
	this->tx_size = tx_size_v;
	this->tx_first_ctl = tx_first_ctl_v;

	this->reads = c_reads;
	this->writes = c_writes;
	this->unmapped_accesses = c_unmap;
	this->odd_size_accesses = c_odd;
	this->sw_resets = c_swres;
	this->mif_frames = c_miff;
	this->mif_phy_reads = c_mipr;
	this->mif_phy_writes = c_mipw;
	this->tx_kicks = c_txk;
	this->tx_descs = c_txd;
	this->tx_frames = c_txf;
	this->tx_dropped_no_sink = c_txdn;
	this->tx_overflows = c_txov;
	this->rx_frames = c_rxf;
	this->rx_dropped_disabled = c_rxdd;
	this->rx_dropped_size = c_rxds;
	this->rx_dropped_filter = c_rxdf;
	this->rx_ring_full = c_rxrf;
	this->dma_failures = c_dmaf;
	this->irq_raises = c_irqr;
	this->rx_irq_raises = c_rxirqr;

	memset(this->write_trace_off, 0, sizeof(this->write_trace_off));
	memset(this->write_trace_value, 0, sizeof(this->write_trace_value));
	this->write_trace_count = 0;
	memset(this->mif_trace, 0, sizeof(this->mif_trace));
	this->mif_trace_count = 0;

	if (mac_override)
		GmacSetMacAddress(this, mac_override);
	return true;
}
