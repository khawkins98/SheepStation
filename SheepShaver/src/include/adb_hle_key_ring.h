/*
 *  adb_hle_key_ring.h - Bounded keyboard-event ring for the legacy HLE ADB path (#2502).
 *
 *  Technical: ADBKeyDown()/ADBKeyUp() run on the host input thread (SDL drain of real and
 *  VNC-synthetic keys) and on the CPU thread (the e2e Power key, disk repair's Return);
 *  ADBInterrupt() drains on the CPU thread. Before #2502 the HLE ring was written after
 *  mouse_lock was released and drained with no lock at all, and it had no full check: on
 *  arm64 the reader could observe the advanced write index before the slot byte (a stale
 *  code delivered in place of the real one), and a 17th pending event made write == read,
 *  so the whole ring of 16 read as empty and every event in it was silently lost.
 *
 *  Plain terms: a lost key-UP leaves the guest believing the key is still held; #2502
 *  showed that a held Command turns the harness Power key into the ROM MicroBug prompt.
 *  Scope: this ring carries keys only while the NewWorld ADB bridge is NOT ready (early
 *  boot) and on paths without the bridge (OldWorld). Once `[ADB-BRIDGE] HLE input
 *  enabled` is logged, keys use the separate, already-locked hardware ring in adb.cpp, so
 *  this fix is not the explanation for #2502's golden-arm stall.
 *
 *  Contract: this header is the data structure only. The caller serialises every call
 *  with the same lock (adb.cpp uses its existing mouse_lock, as the #334 hardware-mode
 *  ring does). Capacity is SIZE-1 events; a raw push into a full ring is refused and
 *  counted, never overwritten, so earlier events keep their order. Producers use
 *  adb_hle_key_ring_offer(), which never refuses a key-up (see ADBOwedKeyUps below); the
 *  raw push's lost_up counter is kept as a regression witness and should stay 0. The
 *  counters establish what this ring accepted and handed on; they do not establish that
 *  the guest's keyboard driver processed a delivered packet.
 */
#ifndef ADB_HLE_KEY_RING_H
#define ADB_HLE_KEY_RING_H

#include <stdint.h>

/* 64 slots (63 usable). The 9.2.2 golden harness sends a 28-edge VNC key burst right after
 * boot; the 16-slot rings refused 2 of them (`overflow=2 peak=15`, #2502), and the two refused
 * edges were arrow key-UPs left held in the guest KeyMap. */
enum { ADB_HLE_KEY_RING_SIZE = 64 };

struct ADBHleKeyRing {
	uint8_t slot[ADB_HLE_KEY_RING_SIZE];
	unsigned read;
	unsigned write;
	uint64_t attempted;	// every push call
	uint64_t enqueued;	// pushes accepted
	uint64_t delivered;	// pops returned to the consumer
	uint64_t overflow;	// pushes refused because the ring was full
	uint64_t lost_up;	// the subset of overflow that were key-ups (bit 7 set)
	unsigned peak;		// highest pending count seen after a push
};

static inline unsigned adb_hle_key_ring_pending(const ADBHleKeyRing *r)
{
	return (r->write + ADB_HLE_KEY_RING_SIZE - r->read) % ADB_HLE_KEY_RING_SIZE;
}

// Returns false (and counts) when full; the event is dropped, never written over another.
static inline bool adb_hle_key_ring_push(ADBHleKeyRing *r, uint8_t code)
{
	r->attempted++;
	const unsigned next = (r->write + 1) % ADB_HLE_KEY_RING_SIZE;
	if (next == r->read) {
		r->overflow++;
		if (code & 0x80)
			r->lost_up++;
		return false;
	}
	r->slot[r->write] = code;
	r->write = next;
	r->enqueued++;
	const unsigned pending = adb_hle_key_ring_pending(r);
	if (pending > r->peak)
		r->peak = pending;
	return true;
}

static inline bool adb_hle_key_ring_pop(ADBHleKeyRing *r, uint8_t *out)
{
	if (r->read == r->write)
		return false;
	*out = r->slot[r->read];
	r->read = (r->read + 1) % ADB_HLE_KEY_RING_SIZE;
	r->delivered++;
	return true;
}

// attempted == enqueued + overflow, and enqueued == delivered + pending.
static inline bool adb_hle_key_ring_conserved(const ADBHleKeyRing *r)
{
	return r->attempted == r->enqueued + r->overflow &&
	       r->enqueued == r->delivered + adb_hle_key_ring_pending(r);
}

/* #2502: owed key-ups. A key-up is never dropped. When the ring is full it is recorded here
 * (one bit per Mac key code, so repeated ups for one key coalesce) and re-queued as soon as
 * the consumer frees a slot. While any key-up is owed, every new event waits behind it: a
 * new key-up is owed too, and a new key-down is refused and counted. That keeps a release
 * ahead of any later press of the same key, so the guest never sees press-before-release.
 * A key-down refused this way is a missed keystroke, which the guest can recover from; a
 * dropped key-up would leave the key held until its next edge, which it cannot.
 * Counters: deferred = flushed + coalesced + owed now. */
struct ADBOwedKeyUps {
	uint8_t bits[16];
	unsigned count;		// distinct key codes currently owed
	uint64_t deferred;	// key-up events that found the ring full or a queue ahead
	uint64_t coalesced;	// deferred key-ups for a code that was already owed
	uint64_t flushed;	// owed key-ups later queued
};

static inline void adb_owed_up_add(ADBOwedKeyUps *o, uint8_t code)
{
	const uint8_t key = code & 0x7f;
	o->deferred++;
	if (o->bits[key >> 3] & (1u << (key & 7))) {
		o->coalesced++;
		return;
	}
	o->bits[key >> 3] |= (uint8_t)(1u << (key & 7));
	o->count++;
}

// Lowest owed key code, as a key-up (bit 7 set). Order among owed codes is not preserved;
// they are all releases, so their relative order does not change the final key state.
static inline bool adb_owed_up_take(ADBOwedKeyUps *o, uint8_t *code)
{
	if (!o->count)
		return false;
	for (unsigned key = 0; key < 128; key++) {
		if (o->bits[key >> 3] & (1u << (key & 7))) {
			o->bits[key >> 3] &= (uint8_t)~(1u << (key & 7));
			o->count--;
			o->flushed++;
			*code = (uint8_t)(key | 0x80);
			return true;
		}
	}
	return false;
}

static inline bool adb_hle_key_ring_full(const ADBHleKeyRing *r)
{
	return (r->write + 1) % ADB_HLE_KEY_RING_SIZE == r->read;
}

// Move owed key-ups into the ring while it has room. Each counts as an attempted, enqueued
// push of the ring, so the ring's own conservation still holds.
static inline void adb_hle_key_ring_refill(ADBHleKeyRing *r, ADBOwedKeyUps *o)
{
	uint8_t code;
	while (o->count && !adb_hle_key_ring_full(r) && adb_owed_up_take(o, &code))
		adb_hle_key_ring_push(r, code);
}

// The producer entry point. Returns false only for a refused key-down.
static inline bool adb_hle_key_ring_offer(ADBHleKeyRing *r, ADBOwedKeyUps *o, uint8_t code)
{
	adb_hle_key_ring_refill(r, o);
	if (!o->count && !adb_hle_key_ring_full(r))
		return adb_hle_key_ring_push(r, code);
	if (code & 0x80) {
		adb_owed_up_add(o, code);
		return true;
	}
	r->attempted++;
	r->overflow++;
	return false;
}

#endif
