/*
 *  ether.h - SheepShaver Ethernet Device Driver
 *
 *  SheepShaver (C) 1997-2008 Marc Hellwig and Christian Bauer
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#ifndef ETHER_H
#define ETHER_H

#ifdef SHEEPSHAVER
#include <string.h>
#include "vm_guest_buffer.h"
extern uint32 RAMBase;
extern uint32 RAMSize;
#endif

struct queue;
struct msgb;
typedef struct queue queue_t;
typedef struct msgb mblk_t;

extern uint8 InitStreamModule(void *theID);
extern bool EtherGuestImportsEnabled(void);
extern bool EtherInstallGuestImports(uint32 dispatch, uint32 enter, uint32 leave, uint32 guest_ok);
extern void TerminateStreamModule(void);
extern int ether_open(queue_t *rdq, void *dev, int flag, int sflag, void *creds);
extern int ether_close(queue_t *rdq, int flag, void *creds);
extern int ether_wput(queue_t *q, mblk_t *mp);
extern int ether_rsrv(queue_t *q);

// System specific and internal functions/data
extern void EtherInit(void);
extern void EtherExit(void);
// Resolved backend class after EtherInit(); destinations are intentionally absent.
extern const char *EtherBackendName(void);
extern void EtherGetMacAddress(uint8 out[6]);
extern void EtherSetMacAddress(const uint8 mac[6]);
extern bool EtherSaveSnapshotState(uint8 *buf, size_t cap, size_t *out_len);
extern bool EtherLoadSnapshotState(const uint8 *buf, size_t len, const uint8 *mac_override);
// Explicit host-transport generation boundary; unlike ether_reset(), this retires VDE ownership.
extern void EtherResetHostTransport(void);
// Pre-guest, harness-only VDE lifecycle probe; false on non-VDE builds/backends.
extern bool EtherVdeReconnectProbe(uint32 timeout_ms);

/* #2670 B3: raw-frame bridge for a modelled NIC (the NewWorld GMAC, NS_NW_GMAC).
 * The NIC hands whole Ethernet frames (no FCS) to EtherHostSendFrame and receives
 * host frames through the attached consumer, instead of the HLE ENET driver's
 * EtherIRQ path. Only slirp and VDE are bridged; other backends report
 * "unsupported" and drop. Attach before EtherInit() (the GMAC registers first).
 * The consumer runs on a host thread and returns false to ask for the frame to be
 * held and retried (receiver disabled or ring full), true once it is consumed. */
typedef bool (*EtherFrameConsumer)(void *opaque, const uint8 *frame, size_t len);
extern void EtherAttachFrameConsumer(EtherFrameConsumer fn, void *opaque);
// Never blocks (callers hold an MMIO region lock). False = dropped and counted.
extern bool EtherHostSendFrame(const uint8 *frame, size_t len);
// Bridge counters plus any frame-sequence receipts not yet printed ([GMAC-NET]/[GMAC-FRAME]).
extern void EtherBridgeReport(void);

extern void ether_reset(void);
extern void EtherIRQ(void);

extern void AO_get_ethernet_address(uint32 addr);
extern void AO_enable_multicast(uint32 addr);
extern void AO_disable_multicast(uint32 addr);
extern void AO_transmit_packet(uint32 mp);

extern mblk_t *allocb(size_t size, int pri);
extern void OTEnterInterrupt(void);
extern void OTLeaveInterrupt(void);

extern void ether_dispatch_packet(uint32 p, uint32 length);
extern void ether_packet_received(mblk_t *mp);

extern void EtherResetCachedAllocation(void);

extern bool ether_driver_opened;

// Ethernet packet allocator (optimized for 32-bit platforms in real addressing mode)
class EthernetPacket {
#if SIZEOF_VOID_P == 4 && REAL_ADDRESSING
	uint8 packet[1516];
 public:
	uint32 addr(void) const { return (uint32)packet; }
#else
	uint32 packet;
 public:
	EthernetPacket();
	~EthernetPacket();
	uint32 addr(void) const { return packet; }
#endif
};

// Copy packet data from message block to linear buffer (must hold at
// least 1514 bytes), returns packet length, or -1 if the chain does not fit.
// The chain and its read/write pointers are guest-written, so the copy is
// bounded by that 1514-byte contract (the largest Ethernet frame without
// FCS) rather than by the chain: an over-long chain or a block with
// b_wptr < b_rptr (size wraps to ~4 GiB) used to overrun the caller's stack
// buffer.  The 64-block walk limit matches the guest-imports transmit path
// in ether_do_write and stops a self-referencing chain of empty blocks; an
// Ethernet frame never needs anything close to it.
// The two-argument signature is kept because host tests stub this function.
static inline int ether_msgb_to_buffer(uint32 mp, uint8 *p)
{
	const uint32 capacity = 1514;
	uint32 len = 0;
	for (unsigned blocks = 0; mp; ++blocks) {
		if (blocks >= 64)
			return -1;
#ifdef SHEEPSHAVER
		uint32 next_mp = 0, start = 0, end = 0;
		if (ns_m18_hle_guest_buffer_xlate_on()) {
			const uint8 *block = vm_guest_buffer_host_access_ex(
				mp, 20, VMGB_ACCESS_READ, NULL, NULL, NULL);
			if (!block)
				return -1;
			next_mp = ((uint32)block[8] << 24) | ((uint32)block[9] << 16) |
			          ((uint32)block[10] << 8) | (uint32)block[11];
			start = ((uint32)block[12] << 24) | ((uint32)block[13] << 16) |
			        ((uint32)block[14] << 8) | (uint32)block[15];
			end = ((uint32)block[16] << 24) | ((uint32)block[17] << 16) |
			      ((uint32)block[18] << 8) | (uint32)block[19];
		} else {
			if ((uint64)mp + 20u > UINT64_C(0x100000000) ||
			    (uint64)mp < (uint64)RAMBase ||
			    (uint64)mp + 20u > (uint64)RAMBase + (uint64)RAMSize)
				return -1;
			next_mp = ReadMacInt32(mp + 8);
			start = ReadMacInt32(mp + 12);
			end = ReadMacInt32(mp + 16);
		}
		if (end < start || end - start > capacity - len)
			return -1;
		const uint32 size = end - start;
		if (size > 0) {
			if (ns_m18_hle_guest_buffer_xlate_on()) {
				const uint8 *bytes = vm_guest_buffer_host_access_ex(
					start, size, VMGB_ACCESS_READ, NULL, NULL, NULL);
				if (!bytes)
					return -1;
				memcpy(p, bytes, size);
			} else {
				if ((uint64)start + (uint64)size > UINT64_C(0x100000000) ||
				    (uint64)start < (uint64)RAMBase ||
				    (uint64)start + (uint64)size > (uint64)RAMBase + (uint64)RAMSize)
					return -1;
				Mac2Host_memcpy(p, start, size);
			}
			len += size;
			p += size;
		}
		mp = next_mp;
#else
		const uint32 start = ReadMacInt32(mp + 12), end = ReadMacInt32(mp + 16);
		if (end < start || end - start > capacity - len)
			return -1;
		const uint32 size = end - start;
		if (size > 0) {
			Mac2Host_memcpy(p, start, size);
			len += size;
			p += size;
		}
		mp = ReadMacInt32(mp + 8);
#endif
	}
	return (int)len;
}

extern int32 num_wput;
extern int32 num_error_acks;
extern int32 num_tx_packets;
extern int32 num_tx_raw_packets;
extern int32 num_tx_normal_packets;
extern int32 num_tx_buffer_full;
extern int32 num_rx_packets;
extern int32 num_ether_irq;
extern int32 num_unitdata_ind;
extern int32 num_rx_fastpath;
extern int32 num_rx_no_mem;
extern int32 num_rx_dropped;
extern int32 num_rx_stream_not_ready;
extern int32 num_rx_no_unitdata_mem;

#endif
