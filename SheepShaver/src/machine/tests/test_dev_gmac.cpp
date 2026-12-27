/* test_dev_gmac.cpp - #2670 B1: GMAC (Sun GEM) register, PHY and ring semantics.
 *
 * Expected values are QEMU hw/net/sungem.c's observable behaviour (the #2666 oracle
 * networks Mac OS 9.2.2 on that model), except the five divergences dev_gmac.h
 * documents; each divergence has its own block below so a later edit cannot drift
 * back silently. */
#include "dev_gmac.h"
#include "device_state_codec.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static int n_pass = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); assert(cond); } n_pass++; } while (0)

#define BASE 0x80000000u
static const uint8_t MAC[6] = { 0x00, 0x05, 0x02, 0x12, 0x34, 0x56 };

/* ---- fake guest-physical memory + host bindings ---- */
static uint8_t ram[0x20000];
static int mem_fn(void *, uint32_t pa, void *buf, size_t len, int write)
{
	if ((uint64_t)pa + len > sizeof(ram))
		return -1;
	if (write) memcpy(&ram[pa], buf, len);
	else memcpy(buf, &ram[pa], len);
	return 0;
}
static bool irq_level;
static int irq_calls;
static void irq_fn(void *, bool level) { irq_level = level; irq_calls++; }
static uint8_t tx_last[GMAC_MAX_PACKET];
static size_t tx_last_len;
static int tx_count;
static void tx_fn(void *, const uint8_t *f, size_t n) { memcpy(tx_last, f, n); tx_last_len = n; tx_count++; }

static Gmac g;
static uint32_t rd(uint32_t off) { return (uint32_t)GmacRead(&g, BASE + off, 4); }
static void wr(uint32_t off, uint32_t v) { GmacWrite(&g, BASE + off, 4, v); }
static void put64(uint32_t pa, uint64_t v) { for (int i = 0; i < 8; i++) ram[pa + i] = (uint8_t)(v >> (8 * i)); }
static uint64_t get64(uint32_t pa) { uint64_t v = 0; for (int i = 7; i >= 0; i--) v = (v << 8) | ram[pa + i]; return v; }

static uint32_t mif_read(uint8_t phy, uint8_t reg)
{
	wr(GMAC_MIF_BASE + MIF_FRAME, (1u << 30) | (2u << 28) | ((uint32_t)phy << 23) | ((uint32_t)reg << 18));
	return rd(GMAC_MIF_BASE + MIF_FRAME);
}

static void fresh(void)
{
	GmacReset(&g, BASE, MAC);
	memset(ram, 0, sizeof(ram));
	GmacBindMemory(&g, mem_fn, NULL);
	irq_calls = 0;
	GmacBindIRQOutput(&g, irq_fn, NULL);
	GmacBindTx(&g, tx_fn, NULL);
	tx_count = 0; tx_last_len = 0;
}

/* Bring up TX+RX the way a GEM driver does: 32-entry rings at 0x1000/0x2000. */
static void bring_up(void)
{
	wr(GMAC_TXDMA_BASE + TXDMA_DBLOW, 0x1000);
	wr(GMAC_TXDMA_BASE + TXDMA_DBHI, 0);
	wr(GMAC_TXDMA_BASE + TXDMA_CFG, TXDMA_CFG_ENABLE);      /* RINGSZ code 0 -> 32 */
	wr(GMAC_MAC_BASE + MAC_TXCFG, MAC_TXCFG_ENAB);
	wr(GMAC_RXDMA_BASE + RXDMA_DBLOW, 0x2000);
	wr(GMAC_RXDMA_BASE + RXDMA_DBHI, 0);
	wr(GMAC_RXDMA_BASE + RXDMA_CFG, RXDMA_CFG_ENABLE | (2u << 10)); /* FBOFF 2 */
	wr(GMAC_MAC_BASE + MAC_MAXFSZ, 0x5EE);
	wr(GMAC_MAC_BASE + MAC_RXCFG, MAC_RXCFG_ENAB | MAC_RXCFG_SFCS);
	for (uint32_t i = 0; i < 32; i++) put64(0x2000 + i * 16 + 8, 0x4000 + i * 0x800);
	wr(GMAC_RXDMA_BASE + RXDMA_KICK, 31);  /* 31 buffers posted (one slot kept empty) */
}

int main()
{
	/* ---- 1. power-on reset values ---- */
	fresh();
	CHECK(rd(GREG_IMASK) == 0x0FFFFFFFu);
	CHECK(rd(GREG_SWRST) == 0);
	CHECK(rd(GMAC_MAC_BASE + MAC_ADDR0) == 0x3456);
	CHECK(rd(GMAC_MAC_BASE + MAC_ADDR1) == 0x0212);
	CHECK(rd(GMAC_MAC_BASE + MAC_ADDR2) == 0x0005);
	CHECK(rd(GMAC_MIF_BASE + MIF_CFG) == MIF_CFG_MDI0);
	CHECK(rd(GMAC_RXDMA_BASE + RXDMA_CFG) == 0x1000010u);
	CHECK(rd(GMAC_RXDMA_BASE + RXDMA_FSZ) == 0x140);
	CHECK(rd(GMAC_RXDMA_BASE + RXDMA_PTHRESH) == 0xF8);
	CHECK(rd(GMAC_TXDMA_BASE + TXDMA_CFG) == 0x118010u);
	CHECK(rd(GMAC_TXDMA_BASE + TXDMA_FSZ) == 0x90);
	CHECK(g.rx_mask == 8191 && g.tx_mask == 8191);           /* RINGSZ code 8 */
	CHECK(rd(GMAC_MAC_BASE + MAC_MAXFSZ) == 0);
	CHECK(!irq_level && g.irq_raises == 0);
	CHECK(rd(GMAC_WOL_BASE + 0x10) == 0xFFFFFFFFu);           /* WOL unimplemented */

	/* ---- 2. MIF frame mode + BCM5201 PHY at address 0 ---- */
	CHECK(mif_read(0, GMAC_MII_PHYID1) == (0x0040u | MIF_FRAME_TALSB));
	CHECK(mif_read(0, GMAC_MII_PHYID2) == (0x6210u | MIF_FRAME_TALSB));
	CHECK(mif_read(0, GMAC_MII_BMSR) == (0x402Cu | MIF_FRAME_TALSB));  /* link, AN done, 100FD */
	CHECK(mif_read(0, GMAC_MII_BMCR) == MIF_FRAME_TALSB);
	CHECK(mif_read(0, GMAC_MII_ANAR) == (0x0100u | MIF_FRAME_TALSB));
	CHECK(mif_read(0, GMAC_MII_ANLPAR) == (0x0100u | MIF_FRAME_TALSB));
	CHECK(mif_read(0, GMAC_MII_BCM5201_AUXSTAT) == (3u | MIF_FRAME_TALSB));
	CHECK(mif_read(0, 0x1F) == MIF_FRAME_TALSB);
	CHECK(mif_read(1, GMAC_MII_PHYID1) == (0xFFFFu | MIF_FRAME_TALSB)); /* no PHY at 1 */
	GmacSetLinkUp(&g, false);
	CHECK(mif_read(0, GMAC_MII_BMSR) == (0x4008u | MIF_FRAME_TALSB));
	GmacSetLinkUp(&g, true);
	{
		uint32_t w = (1u << 30) | (1u << 28) | (0u << 23) | (0u << 18) | 0x8000; /* BMCR reset */
		wr(GMAC_MIF_BASE + MIF_FRAME, w);
		CHECK(rd(GMAC_MIF_BASE + MIF_FRAME) == (w | MIF_FRAME_TALSB));
		CHECK(g.mif_phy_writes == 1);
		CHECK(mif_read(0, GMAC_MII_BMCR) == MIF_FRAME_TALSB);       /* writes not retained */
	}
	wr(GMAC_MIF_BASE + MIF_FRAME, 0x00000000u);                   /* bad start delimiter */
	CHECK(rd(GMAC_MIF_BASE + MIF_FRAME) == 0xFFFFu);
	wr(GMAC_MIF_BASE + MIF_FRAME, (1u << 30) | (3u << 28));        /* bad opcode */
	CHECK(rd(GMAC_MIF_BASE + MIF_FRAME) == (0xFFFFu | MIF_FRAME_TALSB));
	wr(GMAC_MIF_BASE + MIF_CFG, MIF_CFG_MDI1 | 0x1);
	CHECK(rd(GMAC_MIF_BASE + MIF_CFG) == (MIF_CFG_MDI0 | 0x1));    /* MDI bits read-only */
	wr(GMAC_MIF_BASE + MIF_STATUS, 0x1234);
	CHECK(rd(GMAC_MIF_BASE + MIF_STATUS) == 0);
	CHECK(g.mif_trace_count >= 10 && g.mif_phy_reads >= 9);

	/* ---- 3. global software reset ---- */
	fresh();
	wr(GMAC_RXDMA_BASE + RXDMA_CFG, 0x5);
	wr(GMAC_TXDMA_BASE + TXDMA_CFG, 0x3);
	wr(GMAC_MAC_BASE + MAC_ADDR0, 0x1111);
	wr(GREG_IMASK, 0);
	wr(GREG_SWRST, GREG_SWRST_TXRST | GREG_SWRST_RXRST | GREG_SWRST_RSTOUT);
	CHECK(rd(GREG_SWRST) == GREG_SWRST_RSTOUT);                    /* reset bits self-clear */
	CHECK(rd(GMAC_RXDMA_BASE + RXDMA_CFG) == 0x1000010u);
	CHECK(rd(GMAC_TXDMA_BASE + TXDMA_CFG) == 0x118010u);
	CHECK(rd(GREG_IMASK) == 0x0FFFFFFFu);
	CHECK(rd(GMAC_MAC_BASE + MAC_ADDR0) == 0x1111);               /* soft reset keeps MAC addr */
	CHECK(g.sw_resets == 1);
	/* Divergence 2: a single-channel reset also self-clears (QEMU leaves it set). */
	wr(GMAC_RXDMA_BASE + RXDMA_CFG, 0x5);
	wr(GMAC_TXDMA_BASE + TXDMA_CFG, 0x3);
	wr(GREG_SWRST, GREG_SWRST_RXRST);
	CHECK(rd(GREG_SWRST) == 0);
	CHECK(rd(GMAC_RXDMA_BASE + RXDMA_CFG) == 0x1000010u);
	CHECK(rd(GMAC_TXDMA_BASE + TXDMA_CFG) == 0x3);                 /* TX untouched */
	wr(GREG_SWRST, GREG_SWRST_TXRST);
	CHECK(rd(GREG_SWRST) == 0 && rd(GMAC_TXDMA_BASE + TXDMA_CFG) == 0x118010u);
	/* MAC reset commands complete at once and read 0. */
	wr(GMAC_MAC_BASE + MAC_TXRST, 1);
	CHECK(rd(GMAC_MAC_BASE + MAC_TXRST) == 0);
	wr(GMAC_MAC_BASE + MAC_MINFSZ, 0xFFFF);
	CHECK(rd(GMAC_MAC_BASE + MAC_MINFSZ) == 0x3FF);
	wr(GREG_PCIEMASK, 0xFF);
	CHECK(rd(GREG_PCIEMASK) == 0x7);

	/* ---- 4. TX path: two-fragment frame, completion, interrupts ---- */
	fresh();
	bring_up();
	wr(GREG_IMASK, ~(GREG_STAT_TXALL | GREG_STAT_RXDONE));
	CHECK(!irq_level);
	for (int i = 0; i < 60; i++) ram[0x8000 + i] = (uint8_t)i;
	put64(0x1000, GMAC_TXD_SOF | 20);
	put64(0x1008, 0x8000);
	put64(0x1010, GMAC_TXD_EOF | GMAC_TXD_INTME | 40);
	put64(0x1018, 0x8014);
	wr(GMAC_TXDMA_BASE + TXDMA_KICK, 2);
	CHECK(tx_count == 1 && tx_last_len == 60);
	CHECK(memcmp(tx_last, &ram[0x8000], 60) == 0);
	CHECK(rd(GMAC_TXDMA_BASE + TXDMA_TXDONE) == 2);
	CHECK(irq_level);                                              /* TXALL unmasked */
	CHECK(rd(GREG_STAT2) == (GREG_STAT_TXALL | GREG_STAT_TXINTME | GREG_STAT_TXDONE |
	                         (2u << GREG_STAT_TXNR_SHIFT)));         /* no side effect */
	CHECK(irq_level);
	{
		uint32_t s = rd(GREG_STAT);                                /* clears latches */
		CHECK((s >> GREG_STAT_TXNR_SHIFT) == 2 && (s & GREG_STAT_TXALL));
		CHECK(!irq_level);
		/* Divergence 5: TXDONE is a latch too, so it is gone after the read. */
		CHECK(rd(GREG_STAT2) == (2u << GREG_STAT_TXNR_SHIFT));
	}
	CHECK(g.tx_frames == 1 && g.tx_descs == 2);
	CHECK(g.irq_raises == 1 && g.rx_irq_raises == 0);              /* TX edge only */
	/* Kick while TX MAC disabled: index accepted, nothing sent. */
	wr(GMAC_MAC_BASE + MAC_TXCFG, 0);
	put64(0x1020, GMAC_TXD_SOF | GMAC_TXD_EOF | 60);
	put64(0x1028, 0x8000);
	wr(GMAC_TXDMA_BASE + TXDMA_KICK, 3);
	CHECK(tx_count == 1 && rd(GMAC_TXDMA_BASE + TXDMA_TXDONE) == 2);
	wr(GMAC_MAC_BASE + MAC_TXCFG, MAC_TXCFG_ENAB);
	wr(GMAC_TXDMA_BASE + TXDMA_KICK, 3);
	CHECK(tx_count == 2 && rd(GMAC_TXDMA_BASE + TXDMA_TXDONE) == 3);
	/* IACK clears latched bits too. */
	CHECK(irq_level);
	wr(GREG_IACK, GREG_STAT_TXALL);
	CHECK(!irq_level);
	/* Checksum offload: start 14, stuff at 24, over bytes 14..end, big-endian. */
	memset(&ram[0x8000], 0, 60);
	ram[0x8000 + 14] = 0x45; ram[0x8000 + 30] = 0x12; ram[0x8000 + 31] = 0x34;
	put64(0x1030, GMAC_TXD_SOF | GMAC_TXD_EOF | GMAC_TXD_CENAB |
	              (14ull << 15) | (24ull << 21) | 60);
	put64(0x1038, 0x8000);
	wr(GMAC_TXDMA_BASE + TXDMA_KICK, 4);
	{
		uint16_t want = GmacRawChecksum(&ram[0x8000 + 14], 46);
		CHECK(tx_last[24] == (uint8_t)(want >> 8) && tx_last[25] == (uint8_t)want);
		CHECK(want == (uint16_t)~(0x4500 + 0x1234));
	}
	/* Ring wrap: 32 entries, kick index masked. */
	CHECK(g.tx_mask == 31);
	/* A descriptor ring above 4 GiB cannot be served (divergence 3). */
	wr(GMAC_TXDMA_BASE + TXDMA_DBHI, 1);
	{
		uint64_t f = g.dma_failures;
		wr(GMAC_TXDMA_BASE + TXDMA_KICK, 5);
		CHECK(g.dma_failures == f + 1 && rd(GMAC_TXDMA_BASE + TXDMA_TXDONE) == 4);
	}
	/* No TX sink: counted, not lost silently. */
	wr(GMAC_TXDMA_BASE + TXDMA_DBHI, 0);
	GmacBindTx(&g, NULL, NULL);
	put64(0x1040, GMAC_TXD_SOF | GMAC_TXD_EOF | 60);
	put64(0x1048, 0x8000);
	wr(GMAC_TXDMA_BASE + TXDMA_KICK, 5);
	CHECK(g.tx_dropped_no_sink == 1);

	/* ---- 5. RX path ---- */
	fresh();
	{
		uint8_t f[64];
		memset(f, 0xAB, sizeof(f));
		memcpy(f, MAC, 6);
		CHECK(!GmacCanReceive(&g));
		CHECK(GmacReceive(&g, f, sizeof(f)) == 0);                 /* disabled: hold */
		bring_up();
		wr(GMAC_MAC_BASE + MAC_MAXFSZ, 0);
		CHECK(GmacReceive(&g, f, sizeof(f)) == sizeof(f));         /* consumed, dropped */
		CHECK(g.rx_dropped_size == 1 && g.rx_frames == 0);
		wr(GMAC_MAC_BASE + MAC_MAXFSZ, 0x5EE);
		wr(GREG_IMASK, ~GREG_STAT_RXDONE);
		CHECK(GmacCanReceive(&g));
		put64(0x2000, 0x8000000000000000ull);                      /* OWN set by driver */
		CHECK(GmacReceive(&g, f, sizeof(f)) == sizeof(f));
		CHECK(g.rx_frames == 1 && irq_level);
		CHECK(g.rx_irq_raises == 1 && g.irq_raises == 1);         /* B3 receipt */
		CHECK(rd(GMAC_RXDMA_BASE + RXDMA_DONE) == 1);
		CHECK(memcmp(&ram[0x4000 + 2], f, sizeof(f)) == 0);        /* FBOFF 2 */
		uint64_t st = get64(0x2000);
		CHECK((st >> 63) == 0);                                    /* OWN cleared */
		CHECK(((st >> 16) & 0x7FFF) == 64);                        /* SFCS: no FCS added */
		CHECK(((st >> 44) & 0xFFFF) == (GmacCrc32Le(MAC, 6) >> 16));
		CHECK((st & 0xFFFF) == GmacRawChecksum(f, sizeof(f)));     /* CSUMOFF 0 */
		CHECK((rd(GREG_STAT) & GREG_STAT_RXDONE) && !irq_level);
		/* FCS kept: length grows by 4. */
		wr(GMAC_MAC_BASE + MAC_RXCFG, MAC_RXCFG_ENAB);
		CHECK(GmacReceive(&g, f, sizeof(f)) == sizeof(f));
		CHECK(((get64(0x2010) >> 16) & 0x7FFF) == 68);
		/* Broadcast accepted; foreign unicast dropped; ALT MAC flagged. */
		uint8_t b[64]; memset(b, 0, sizeof(b)); memset(b, 0xFF, 6);
		CHECK(GmacReceive(&g, b, sizeof(b)) == sizeof(b) && g.rx_frames == 3);
		uint8_t o[64]; memset(o, 0, sizeof(o)); o[0] = 0x02; o[5] = 0x99;
		CHECK(GmacReceive(&g, o, sizeof(o)) == sizeof(o) && g.rx_dropped_filter == 1);
		wr(GMAC_MAC_BASE + MAC_ADDR3, 0x0099); wr(GMAC_MAC_BASE + MAC_ADDR4, 0);
		wr(GMAC_MAC_BASE + MAC_ADDR5, 0x0200);
		CHECK(GmacReceive(&g, o, sizeof(o)) == sizeof(o) && g.rx_frames == 4);
		CHECK(get64(0x2030) & GMAC_RXD_ALTMAC);
		/* Multicast: dropped without PGRP/HFE; accepted via PGRP; hash filter HPASS. */
		uint8_t m[64]; memset(m, 0, sizeof(m));
		m[0] = 0x01; m[1] = 0x00; m[2] = 0x5E; m[5] = 0x01;
		CHECK(GmacReceive(&g, m, sizeof(m)) == sizeof(m) && g.rx_dropped_filter == 2);
		uint32_t h = GmacCrc32Le(m, 6) >> 24;
		wr(GMAC_MAC_BASE + MAC_HASH0 + ((h >> 2) & 0x3C), 1u << (15 - (h & 0xF)));
		wr(GMAC_MAC_BASE + MAC_RXCFG, MAC_RXCFG_ENAB | MAC_RXCFG_HFE);
		CHECK(GmacReceive(&g, m, sizeof(m)) == sizeof(m) && g.rx_frames == 5);
		CHECK(get64(0x2040) & GMAC_RXD_HPASS);
		/* Promiscuous accepts the foreign unicast. */
		o[5] = 0x77;
		wr(GMAC_MAC_BASE + MAC_RXCFG, MAC_RXCFG_ENAB | MAC_RXCFG_PROM);
		CHECK(GmacReceive(&g, o, sizeof(o)) == sizeof(o) && g.rx_frames == 6);
		/* Ring full when kick == done+1 (one slot always stays empty): hold the frame
		 * (return 0); the delivery that makes it full raises RXNOBUF. done is 6 here. */
		wr(GMAC_RXDMA_BASE + RXDMA_KICK, 8);
		(void)rd(GREG_STAT);
		CHECK(GmacReceive(&g, f, sizeof(f)) == sizeof(f));         /* fills slot 6 */
		CHECK(rd(GREG_STAT2) & GREG_STAT_RXNOBUF);
		CHECK(!GmacCanReceive(&g));
		CHECK(GmacReceive(&g, f, sizeof(f)) == 0 && g.rx_ring_full == 1);
		/* Runt (< 6 bytes) consumed and dropped. */
		CHECK(GmacReceive(&g, f, 5) == 5);
	}

	/* ---- 6. loopback: TX frame re-enters RX ---- */
	fresh();
	bring_up();
	wr(GMAC_MAC_BASE + MAC_XIFCFG, MAC_XIFCFG_LBCK);
	memset(&ram[0x8000], 0x5A, 60);
	memcpy(&ram[0x8000], MAC, 6);
	put64(0x1000, GMAC_TXD_SOF | GMAC_TXD_EOF | 60);
	put64(0x1008, 0x8000);
	wr(GMAC_TXDMA_BASE + TXDMA_KICK, 1);
	CHECK(tx_count == 0 && g.rx_frames == 1);
	CHECK(memcmp(&ram[0x4000 + 2], &ram[0x8000], 60) == 0);

	/* ---- 7. Divergence 1: masking a MAC source does not raise its cascade bit ---- */
	fresh();
	wr(GREG_IMASK, 0);
	wr(GMAC_MAC_BASE + MAC_TXMASK, 0xFFFF);
	wr(GMAC_MAC_BASE + MAC_RXMASK, 0xFFFF);
	wr(GMAC_MAC_BASE + MAC_MCMASK, 0xFFFF);
	CHECK((rd(GREG_STAT2) & (GREG_STAT_TXMAC | GREG_STAT_RXMAC | GREG_STAT_MAC)) == 0);
	CHECK(!irq_level);
	/* MAC status registers are read-only to the driver. */
	wr(GMAC_MAC_BASE + MAC_TXSTAT, 0xFFFF);
	CHECK(rd(GMAC_MAC_BASE + MAC_TXSTAT) == 0);

	/* ---- 8. access shapes and undecoded space ---- */
	fresh();
	CHECK(GmacRead(&g, BASE + GMAC_MAC_BASE + MAC_ADDR0, 1) == 0x56);
	CHECK(GmacRead(&g, BASE + GMAC_MAC_BASE + MAC_ADDR0 + 1, 1) == 0x34);
	CHECK(GmacRead(&g, BASE + GMAC_MAC_BASE + MAC_ADDR0, 2) == 0x3456);
	GmacWrite(&g, BASE + GMAC_MAC_BASE + MAC_ADDR0 + 1, 1, 0x99);
	CHECK(rd(GMAC_MAC_BASE + MAC_ADDR0) == 0x9956);
	CHECK(g.odd_size_accesses == 4);
	{
		uint64_t u = g.unmapped_accesses;
		CHECK(rd(0x0020) == 0);                 /* GREG gap */
		CHECK(rd(0x5000) == 0);                 /* between RXDMA regs */
		CHECK(rd(0x8000) == 0);                 /* hole between MIF and PCS */
		wr(0x7000, 1);
		CHECK(GmacRead(&g, BASE + GMAC_MMIO_SIZE, 4) == 0);   /* outside BAR */
		CHECK(g.unmapped_accesses == u + 5);
	}
	wr(GMAC_PCS_BASE + 0x00, 0x1234);
	CHECK(rd(GMAC_PCS_BASE + 0x00) == 0x1234);
	wr(GMAC_PCS_BASE + PCS_MIISTAT, 0xFFFF);
	CHECK(rd(GMAC_PCS_BASE + PCS_MIISTAT) == 0);
	/* Write trace records BAR offsets in order. */
	CHECK(g.write_trace_count >= 3 && g.write_trace_off[0] == GMAC_MAC_BASE + MAC_ADDR0);

	/* ---- 9. reference helpers ---- */
	{
		const uint8_t z[2] = { 0x00, 0x01 };
		CHECK(GmacRawChecksum(z, 2) == 0xFFFE);
		const uint8_t odd[3] = { 0x01, 0x02, 0x03 };
		CHECK(GmacRawChecksum(odd, 3) == (uint16_t)~(0x0102 + 0x0300));
		const uint8_t bc[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
		/* Reflected CRC-32 of six 0xFF without final inversion (= ~standard CRC). */
		CHECK(GmacCrc32Le(bc, 6) == ~0x41D9ED00u);
	}

	/* ---- 10. Multicast join/leave/traffic lifecycle across machine restart ---- */
	{
		/* AppleTalk Phase 2 multicast (09:00:07:...) and IPv4 multicast (01:00:5e:...)
		 * are the real multicast classes Apple's ROM gmac lanLib filters through
		 * MAC_HASH0..15 + MAC_RXCFG_HFE on Mac OS 9.2.2 v02.28. */
		static const uint8_t m_atalk[6] = { 0x09, 0x00, 0x07, 0x00, 0x00, 0x42 };
		static const uint8_t m_ipv4_a[6] = { 0x01, 0x00, 0x5E, 0x00, 0x01, 0x4D };
		static const uint8_t m_ipv4_b[6] = { 0x01, 0x00, 0x5E, 0x00, 0x01, 0x4E };

		/* Ensure the three groups land on distinct 256-bit hash buckets so join/leave
		 * and post-restart rejection are independently observable. */
		const uint32_t h_atalk = GmacCrc32Le(m_atalk, 6) >> 24;
		const uint32_t h_a = GmacCrc32Le(m_ipv4_a, 6) >> 24;
		const uint32_t h_b = GmacCrc32Le(m_ipv4_b, 6) >> 24;
		CHECK(h_atalk != h_a && h_atalk != h_b && h_a != h_b);

		auto hash_off = [](uint32_t h) -> uint32_t {
			return GMAC_MAC_BASE + MAC_HASH0 + ((h >> 2) & 0x3Cu);
		};
		auto hash_bit = [](uint32_t h) -> uint32_t {
			return 1u << (15u - (h & 0xFu));
		};
		auto join_hash = [&](uint32_t h) {
			uint32_t off = hash_off(h);
			wr(off, rd(off) | hash_bit(h));
		};
		auto leave_hash = [&](uint32_t h) {
			uint32_t off = hash_off(h);
			wr(off, rd(off) & ~hash_bit(h));
		};
		auto make_mcast = [](const uint8_t dst[6], uint8_t tag, uint8_t out[64]) {
			memset(out, tag, 64);
			memcpy(out, dst, 6);
			memcpy(out + 6, MAC, 6);
			out[12] = 0x08;
			out[13] = 0x00;
		};

		uint8_t pkt_atalk[64], pkt_a[64], pkt_b[64];
		make_mcast(m_atalk, 0xA1, pkt_atalk);
		make_mcast(m_ipv4_a, 0xB2, pkt_a);
		make_mcast(m_ipv4_b, 0xC3, pkt_b);

		/* Gen 0: bring up rings, unmask RXDONE, verify pre-join drops. */
		fresh();
		bring_up();
		wr(GREG_IMASK, ~GREG_STAT_RXDONE);
		CHECK(GmacReceive(&g, pkt_atalk, sizeof(pkt_atalk)) == sizeof(pkt_atalk));
		CHECK(GmacReceive(&g, pkt_a, sizeof(pkt_a)) == sizeof(pkt_a));
		CHECK(g.rx_frames == 0 && g.rx_dropped_filter == 2 && !irq_level);

		/* Negative control / mutant kill 1: setting the right hash bit WITHOUT
		 * MAC_RXCFG_HFE must still reject multicast frames. */
		join_hash(h_atalk);
		CHECK(GmacReceive(&g, pkt_atalk, sizeof(pkt_atalk)) == sizeof(pkt_atalk));
		CHECK(g.rx_frames == 0 && g.rx_dropped_filter == 3 && !irq_level);

		/* Negative control / mutant kill 2: wrong bit in MAC_HASH with HFE on must
		 * reject the target group. */
		leave_hash(h_atalk);
		wr(GMAC_MAC_BASE + MAC_RXCFG, MAC_RXCFG_ENAB | MAC_RXCFG_SFCS | MAC_RXCFG_HFE);
		const uint32_t wrong_h = h_atalk ^ 1u;
		join_hash(wrong_h);
		CHECK(GmacReceive(&g, pkt_atalk, sizeof(pkt_atalk)) == sizeof(pkt_atalk));
		CHECK(g.rx_frames == 0 && g.rx_dropped_filter == 4 && !irq_level);
		leave_hash(wrong_h);

		/* Join AppleTalk + IPv4 group A: both deliver with HPASS, unjoined B drops. */
		join_hash(h_atalk);
		join_hash(h_a);
		CHECK(GmacReceive(&g, pkt_atalk, sizeof(pkt_atalk)) == sizeof(pkt_atalk));
		CHECK(g.rx_frames == 1 && (get64(0x2000) & GMAC_RXD_HPASS) != 0);
		CHECK(memcmp(&ram[0x4000 + 2], pkt_atalk, sizeof(pkt_atalk)) == 0);
		CHECK(irq_level);
		(void)rd(GREG_STAT);
		CHECK(!irq_level);

		CHECK(GmacReceive(&g, pkt_a, sizeof(pkt_a)) == sizeof(pkt_a));
		CHECK(g.rx_frames == 2 && (get64(0x2010) & GMAC_RXD_HPASS) != 0);
		CHECK(memcmp(&ram[0x4800 + 2], pkt_a, sizeof(pkt_a)) == 0);
		CHECK(irq_level);
		(void)rd(GREG_STAT);

		CHECK(GmacReceive(&g, pkt_b, sizeof(pkt_b)) == sizeof(pkt_b));
		CHECK(g.rx_frames == 2 && g.rx_dropped_filter == 5 && !irq_level);

		/* Leave group A while keeping AppleTalk: A drops, AppleTalk still delivers. */
		leave_hash(h_a);
		CHECK(GmacReceive(&g, pkt_a, sizeof(pkt_a)) == sizeof(pkt_a));
		CHECK(g.rx_frames == 2 && g.rx_dropped_filter == 6 && !irq_level);
		CHECK(GmacReceive(&g, pkt_atalk, sizeof(pkt_atalk)) == sizeof(pkt_atalk));
		CHECK(g.rx_frames == 3 && (get64(0x2020) & GMAC_RXD_HPASS) != 0 && irq_level);

		/* Re-join A and leave RXDONE latched right before Special -> Restart so the
		 * restart path must clear active hash state AND an asserted IRQ. */
		join_hash(h_a);
		CHECK(irq_level);

		/* Simulate ns_newworld_reset_machine -> NewWorldMachine::ResetRuntimeForRestart
		 * -> GmacResetLocked + BindRuntime (full PCI/device reset + RAM wipe). */
		GmacReset(&g, BASE, MAC);
		memset(ram, 0x5Au, sizeof(ram));
		GmacBindMemory(&g, mem_fn, NULL);
		irq_calls = 0;
		irq_level = true;
		GmacBindIRQOutput(&g, irq_fn, NULL);
		GmacBindTx(&g, tx_fn, NULL);
		tx_count = 0;

		/* Zero stale state & zero stale callbacks across the restart boundary. */
		CHECK(!irq_level && irq_calls == 1); /* BindIRQOutput explicitly deasserted */
		CHECK(!GmacCanReceive(&g));
		CHECK(rd(GREG_STAT) == 0 && rd(GREG_IMASK) == 0x0FFFFFFFu);
		CHECK(rd(GMAC_MAC_BASE + MAC_RXCFG) == 0);
		for (uint32_t i = 0; i < 16u; ++i)
			CHECK(rd(GMAC_MAC_BASE + MAC_HASH0 + i * 4u) == 0);

		/* Traffic arriving before Gen 1 enables RX must be held (return 0), write zero
		 * bytes into Gen-1 guest RAM, and invoke zero IRQ callbacks. */
		const int irq_before_disabled_rx = irq_calls;
		CHECK(GmacReceive(&g, pkt_atalk, sizeof(pkt_atalk)) == 0);
		CHECK(GmacReceive(&g, pkt_a, sizeof(pkt_a)) == 0);
		CHECK(GmacReceive(&g, pkt_b, sizeof(pkt_b)) == 0);
		CHECK(g.rx_dropped_disabled == 3 && g.rx_frames == 0);
		CHECK(irq_calls == irq_before_disabled_rx && !irq_level);
		for (uint32_t off = 0x4000; off < 0x5800; ++off)
			CHECK(ram[off] == 0x5Au);

		/* Gen 1 brings up rings at a NEW guest address (0x10000/0x11000/0x12000) and
		 * joins ONLY group B (NOT Gen 0's AppleTalk or group A). */
		wr(GMAC_TXDMA_BASE + TXDMA_DBLOW, 0x10000);
		wr(GMAC_TXDMA_BASE + TXDMA_DBHI, 0);
		wr(GMAC_TXDMA_BASE + TXDMA_CFG, TXDMA_CFG_ENABLE);
		wr(GMAC_MAC_BASE + MAC_TXCFG, MAC_TXCFG_ENAB);
		wr(GMAC_RXDMA_BASE + RXDMA_DBLOW, 0x11000);
		wr(GMAC_RXDMA_BASE + RXDMA_DBHI, 0);
		wr(GMAC_RXDMA_BASE + RXDMA_CFG, RXDMA_CFG_ENABLE | (2u << 10));
		wr(GMAC_MAC_BASE + MAC_MAXFSZ, 0x5EE);
		wr(GMAC_MAC_BASE + MAC_RXCFG, MAC_RXCFG_ENAB | MAC_RXCFG_SFCS | MAC_RXCFG_HFE);
		for (uint32_t i = 0; i < 32u; ++i)
			put64(0x11000 + i * 16u + 8u, 0x12000 + i * 0x400u);
		wr(GMAC_RXDMA_BASE + RXDMA_KICK, 31);
		wr(GREG_IMASK, ~GREG_STAT_RXDONE);
		join_hash(h_b);

		/* Gen-0 groups A & AppleTalk are rejected; Gen-1 group B delivers cleanly
		 * to the Gen-1 buffer while Gen-0's old buffer canary stays untouched. */
		CHECK(GmacReceive(&g, pkt_atalk, sizeof(pkt_atalk)) == sizeof(pkt_atalk));
		CHECK(GmacReceive(&g, pkt_a, sizeof(pkt_a)) == sizeof(pkt_a));
		CHECK(g.rx_frames == 0 && g.rx_dropped_filter == 2 && !irq_level);

		CHECK(GmacReceive(&g, pkt_b, sizeof(pkt_b)) == sizeof(pkt_b));
		CHECK(g.rx_frames == 1 && (get64(0x11000) & GMAC_RXD_HPASS) != 0 && irq_level);
		CHECK(memcmp(&ram[0x12000 + 2], pkt_b, sizeof(pkt_b)) == 0);
		for (uint32_t off = 0x4000; off < 0x5000; ++off)
			CHECK(ram[off] == 0x5Au);
		(void)rd(GREG_STAT);
		CHECK(!irq_level);

		/* Post-restart multicast TX path also works cleanly on Gen 1's ring. */
		memcpy(&ram[0x18000], pkt_b, sizeof(pkt_b));
		put64(0x10000, GMAC_TXD_SOF | GMAC_TXD_EOF | sizeof(pkt_b));
		put64(0x10008, 0x18000);
		wr(GMAC_TXDMA_BASE + TXDMA_KICK, 1);
		CHECK(tx_count == 1 && tx_last_len == sizeof(pkt_b));
		CHECK(memcmp(tx_last, pkt_b, sizeof(pkt_b)) == 0);

		/* Mutant kill 3: re-injecting Gen 0's stale hash bit causes Gen-0 group A
		 * to falsely pass after restart, proving the clean rejection above kills a
		 * stale-hash-table regression. */
		join_hash(h_a);
		CHECK(GmacReceive(&g, pkt_a, sizeof(pkt_a)) == sizeof(pkt_a));
		CHECK(g.rx_frames == 2 && (get64(0x11010) & GMAC_RXD_HPASS) != 0);
	}

	/* ---- 11. RINGSZ clamping and LoadState ring-mask validation ---- */
	{
		fresh();
		/* Valid max code n == 8 -> 8192 entries (mask 8191). */
		wr(GMAC_TXDMA_BASE + TXDMA_CFG, (8u << 1));
		wr(GMAC_RXDMA_BASE + RXDMA_CFG, (8u << 1));
		CHECK(g.tx_mask == 8191u && g.rx_mask == 8191u);
		/* Reserved codes n == 9..15 clamp to n == 8 (8192 entries, never 1M). */
		for (uint32_t code = 9u; code <= 15u; ++code) {
			wr(GMAC_TXDMA_BASE + TXDMA_CFG, (code << 1));
			wr(GMAC_RXDMA_BASE + RXDMA_CFG, (code << 1));
			CHECK(g.tx_mask == 8191u && g.rx_mask == 8191u);
		}

		/* Valid round-trip with clamped RINGSZ == 15 succeeds. */
		DeviceStateWriter w;
		CHECK(g.SaveState(w) && w.Finalized());
		Gmac restored;
		GmacReset(&restored, 0, MAC);
		DeviceStateReader r_ok(w.Data());
		CHECK(restored.LoadState(r_ok) && r_ok.ExpectEOF());
		CHECK(restored.tx_mask == 8191u && restored.rx_mask == 8191u);

		/* Tampered rx_mask or tx_mask (non-power-of-two or mismatched RINGSZ)
		 * must be rejected atomically without mutating destination state. */
		std::vector<uint8_t> good = w.Data();
		/* Header(12) + base(4) + mac(6) + phy(4) + link(1) + irq(1) = 28 -> rx_mask, 32 -> tx_mask */
		auto read_u32 = [](const std::vector<uint8_t> &b, size_t off) -> uint32_t {
			return (uint32_t)b[off] | ((uint32_t)b[off + 1] << 8) |
			       ((uint32_t)b[off + 2] << 16) | ((uint32_t)b[off + 3] << 24);
		};
		auto write_u32 = [](std::vector<uint8_t> &b, size_t off, uint32_t v) {
			b[off + 0] = (uint8_t)(v & 0xffu);
			b[off + 1] = (uint8_t)((v >> 8) & 0xffu);
			b[off + 2] = (uint8_t)((v >> 16) & 0xffu);
			b[off + 3] = (uint8_t)((v >> 24) & 0xffu);
		};
		CHECK(read_u32(good, 28) == 8191u && read_u32(good, 32) == 8191u);

		const uint32_t bad_masks[] = { 0u, 2u, 31u, 16383u, 0x000fffffu };
		for (uint32_t bm : bad_masks) {
			std::vector<uint8_t> bad_tx = good;
			write_u32(bad_tx, 32, bm);
			restored.tx_mask = 511u;
			DeviceStateReader r_tx(bad_tx);
			CHECK(!restored.LoadState(r_tx));
			CHECK(restored.tx_mask == 511u);

			std::vector<uint8_t> bad_rx = good;
			write_u32(bad_rx, 28, bm);
			restored.rx_mask = 511u;
			DeviceStateReader r_rx(bad_rx);
			CHECK(!restored.LoadState(r_rx));
			CHECK(restored.rx_mask == 511u);
		}
	}

	printf("test_dev_gmac: %d checks passed\n", n_pass);
	return 0;
}
