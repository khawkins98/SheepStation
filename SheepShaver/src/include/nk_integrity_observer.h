#ifndef NS_NK_INTEGRITY_OBSERVER_H
#define NS_NK_INTEGRITY_OBSERVER_H

#include <stdint.h>

/* Decoded v02.27 provenance: [aca4,acb8) is the dispatcher head,
 * [acb8,aed0) is its 134-entry longword jump table (the adjacent code bounds
 * it with cmpwi 0x86), [aed0,af10) is the tail, and [af10,af14) is the
 * fallback branch belonging to the compound. This is the
 * smallest reviewed immutable band; nearby NanoKernel state remains excluded
 * because it is mutable or not yet classified. */
enum {
	NS_NK_INTEGRITY_LIVE_BEGIN = 0x00f1aca4u,
	NS_NK_INTEGRITY_TABLE_BEGIN = 0x00f1acb8u,
	NS_NK_INTEGRITY_TABLE_END = 0x00f1aed0u,
	NS_NK_INTEGRITY_LIVE_END = 0x00f1af14u,
	NS_NK_INTEGRITY_ROM_BEGIN = 0x5031aca4u,
	NS_NK_INTEGRITY_BYTES = NS_NK_INTEGRITY_LIVE_END - NS_NK_INTEGRITY_LIVE_BEGIN,
	NS_NK_INTEGRITY_FIRST_WORD = 0x81080018u,
	NS_NK_INTEGRITY_LAST_WORD = 0x48000214u
};

static const uint64_t NS_NK_INTEGRITY_EXPECTED_FNV1A = 0x956ed9a2d6376b1full;

enum NsNkIntegrityEpoch {
	NS_NK_INTEGRITY_INSTALL = 0,
	NS_NK_INTEGRITY_ATA856,
	NS_NK_INTEGRITY_PUBLISH,
	NS_NK_INTEGRITY_EXIT,
	NS_NK_INTEGRITY_EPOCH_COUNT
};

typedef bool (*NsNkIntegrityReadByte)(void *, uint32_t, uint8_t *);

struct NsNkIntegrityHash {
	uint64_t sequence, fnv1a, reference_fnv1a, duration_ns;
	uint32_t bytes_read, read_failures, seen;
	bool valid, matches_install;
};

struct NsNkIntegrityAta {
	uint64_t seen, ordinal;
	uint32_t lba;
	uint8_t command, seccount, status, error;
	bool valid;
};

struct NsNkIntegrityObserver {
	NsNkIntegrityReadByte live_reader, rom_reader;
	void *live_opaque, *rom_opaque;
	NsNkIntegrityHash epoch[NS_NK_INTEGRITY_EPOCH_COUNT];
	NsNkIntegrityAta ata856;
	uint64_t expected_reference_fnv1a;
	uint64_t dispatch_hits;
	uint64_t dispatch_duration_ns;
	uint64_t jit_callback_hits;
	uint64_t jit_callback_duration_ns;
	uint64_t ata_arrivals;
	uint32_t publish_seen;
	bool configured, rom_exact, install_seen, baseline_authenticated, exit_quiesced;
};

/* Live callbacks are serialized on the emulation thread. The EXIT read/report
 * runs only after the exit-dump barrier has quiesced it. This covers only
 * v02.27's 624-byte general-KCall dispatcher compound, never the whole NK. */
void ns_nk_integrity_init(NsNkIntegrityObserver *, NsNkIntegrityReadByte, void *,
	NsNkIntegrityReadByte, void *, bool, uint64_t);
void ns_nk_integrity_instruction_for(NsNkIntegrityObserver *, uint32_t);
void ns_nk_integrity_snapshot_for(NsNkIntegrityObserver *, NsNkIntegrityEpoch);
void ns_nk_integrity_ata_for(NsNkIntegrityObserver *, uint64_t, uint8_t, uint8_t,
	uint32_t, uint8_t, uint8_t);

bool ns_nk_integrity_enabled(void);
void ns_nk_integrity_configure(NsNkIntegrityReadByte, void *,
	NsNkIntegrityReadByte, void *, bool);
void ns_nk_integrity_reset(void);
extern "C" void ns_nk_integrity_instruction(uint32_t);
extern "C" void ns_nk_integrity_instruction_jit(uint32_t);
void ns_nk_integrity_publish(void);
void ns_nk_integrity_ata_terminal(uint64_t, uint8_t, uint8_t, uint32_t,
	uint8_t, uint8_t);
void ns_nk_integrity_quiesced_exit(void);
void ns_nk_integrity_safe_boundary(void);
bool ns_nk_integrity_term_request_and_wait(uint32_t);
const uint32_t *ns_nk_integrity_request_word_address(void);
const NsNkIntegrityObserver *ns_nk_integrity_state(void);
#ifdef MACHINE_PROFILE_STANDALONE_TEST
void ns_nk_integrity_test_set_enabled(int);
void ns_nk_integrity_test_configure(NsNkIntegrityReadByte, void *,
	NsNkIntegrityReadByte, void *, uint64_t);
bool ns_nk_integrity_test_report_safe(void);
unsigned ns_nk_integrity_test_exit_source(void);
#endif

#endif
