#include "nk_integrity_observer.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <time.h>

#include "ns_exit_dumps.h"
#include "ofci_claim_epoch_observer.h"

static NsNkIntegrityObserver singleton;
static bool report_registered;
static std::atomic<uint64_t> term_request_generation(0);
static std::atomic<uint64_t> term_ack_generation(0);
static std::atomic<uint64_t> term_timeout_count(0);
static uint32_t term_snapshot_state; /* atomic builtins: idle/request/capture/ack/timeout */
static std::atomic<bool> observer_frozen(false);
static std::atomic<unsigned> active_writers(0);
static std::atomic<bool> report_safe(false);
static std::atomic<unsigned> exit_source(0); /* 0 none, 1 normal, 2 term */
static NsNkIntegrityHash term_exit_staging;
static int enabled_cache = -1;

struct SingletonWriter {
	SingletonWriter() { active_writers.fetch_add(1, std::memory_order_acq_rel); }
	~SingletonWriter() { active_writers.fetch_sub(1, std::memory_order_release); }
};

static uint64_t now_ns()
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000000000u + t.tv_nsec;
}

void ns_nk_integrity_init(NsNkIntegrityObserver *o,
	NsNkIntegrityReadByte live_reader, void *live_opaque,
	NsNkIntegrityReadByte rom_reader, void *rom_opaque, bool rom_exact,
	uint64_t expected_reference_fnv1a)
{
	if (!o) return;
	std::memset(o, 0, sizeof(*o));
	o->live_reader = live_reader;
	o->live_opaque = live_opaque;
	o->rom_reader = rom_reader;
	o->rom_opaque = rom_opaque;
	o->rom_exact = rom_exact;
	o->expected_reference_fnv1a = expected_reference_fnv1a;
	o->configured = true;
}

static void take(NsNkIntegrityObserver *o, NsNkIntegrityEpoch epoch, bool compare_rom)
{
	NsNkIntegrityHash &h = o->epoch[epoch];
	h.seen++;
	if (h.seen != 1) return;
	h.sequence = ofci_claim_epoch_next_sequence();
	h.fnv1a = 14695981039346656037ull;
	h.reference_fnv1a = compare_rom ? 14695981039346656037ull : 0;
	h.valid = o->configured && o->rom_exact && o->live_reader &&
		(!compare_rom || o->rom_reader);
	bool equal = h.valid;
	const uint64_t begin = now_ns();
	for (uint32_t i = 0; h.valid && i < NS_NK_INTEGRITY_BYTES; ++i) {
		uint8_t live = 0, reference = 0;
		if (!o->live_reader(o->live_opaque, NS_NK_INTEGRITY_LIVE_BEGIN + i,
		                    &live) ||
		    (compare_rom && !o->rom_reader(o->rom_opaque,
		                    NS_NK_INTEGRITY_ROM_BEGIN + i, &reference))) {
			h.valid = false;
			h.read_failures++;
			break;
		}
		if (compare_rom && live != reference) equal = false;
		h.fnv1a = (h.fnv1a ^ live) * 1099511628211ull;
		if (compare_rom)
			h.reference_fnv1a = (h.reference_fnv1a ^ reference) *
				1099511628211ull;
		h.bytes_read++;
	}
	h.duration_ns = now_ns() - begin;
	h.matches_install = h.valid && (compare_rom ? equal :
		(o->baseline_authenticated &&
		 h.fnv1a == o->epoch[NS_NK_INTEGRITY_INSTALL].fnv1a));
}

void ns_nk_integrity_instruction_for(NsNkIntegrityObserver *o, uint32_t pc)
{
	if (!o || !o->configured || o->exit_quiesced ||
	    pc != NS_NK_INTEGRITY_LIVE_BEGIN) return;
	const uint64_t begin = now_ns();
	o->dispatch_hits++;
	if (!o->install_seen) {
		o->install_seen = true;
		take(o, NS_NK_INTEGRITY_INSTALL, true);
		o->baseline_authenticated = o->epoch[NS_NK_INTEGRITY_INSTALL].valid &&
			o->epoch[NS_NK_INTEGRITY_INSTALL].matches_install;
		o->baseline_authenticated = o->baseline_authenticated &&
			o->epoch[NS_NK_INTEGRITY_INSTALL].reference_fnv1a ==
			o->expected_reference_fnv1a;
	}
	o->dispatch_duration_ns += now_ns() - begin;
}

void ns_nk_integrity_snapshot_for(NsNkIntegrityObserver *o,
	NsNkIntegrityEpoch epoch)
{
	if (!o || o->exit_quiesced || epoch <= NS_NK_INTEGRITY_INSTALL ||
	    epoch >= NS_NK_INTEGRITY_EPOCH_COUNT) return;
	if (epoch == NS_NK_INTEGRITY_PUBLISH) o->publish_seen++;
	if (!o->baseline_authenticated) return;
	take(o, epoch, false);
}

void ns_nk_integrity_ata_for(NsNkIntegrityObserver *o, uint64_t ordinal,
	uint8_t command, uint8_t seccount, uint32_t lba, uint8_t status,
	uint8_t error)
{
	if (!o || o->exit_quiesced || ordinal != 856) return;
	o->ata_arrivals++;
	NsNkIntegrityAta &a = o->ata856;
	a.seen++;
	a.ordinal = ordinal;
	a.command = command;
	a.seccount = seccount;
	a.lba = lba;
	a.status = status;
	a.error = error;
	a.valid = a.seen == 1 && command == 0x30 && seccount == 0x12 &&
		lba == 0x630 && (status & 0x89) == 0 && error == 0;
	if (a.valid) ns_nk_integrity_snapshot_for(o, NS_NK_INTEGRITY_ATA856);
}

bool ns_nk_integrity_enabled()
{
	if (enabled_cache < 0) {
		const char *e = std::getenv("NS_M18_NK_INTEGRITY");
		enabled_cache = e && *e && std::strcmp(e, "0") != 0;
	}
	return enabled_cache == 1;
}

static const char *epoch_name(unsigned epoch)
{
	static const char *const names[] = {"install", "ata856", "publish", "exit"};
	return epoch < NS_NK_INTEGRITY_EPOCH_COUNT ? names[epoch] : "invalid";
}

static void report()
{
	if (!ns_nk_integrity_enabled()) return;
	if (!report_safe.load(std::memory_order_acquire)) {
		std::fprintf(stderr, "[NK-INTEGRITY] FINAL INVALID no-stable-snapshot "
			"report_safe=0 active=%u term_requested=%llu term_ack=%llu "
			"term_timed_out=%llu\n",
			active_writers.load(std::memory_order_acquire),
			(unsigned long long)term_request_generation.load(std::memory_order_acquire),
			(unsigned long long)term_ack_generation.load(std::memory_order_acquire),
			(unsigned long long)term_timeout_count.load(std::memory_order_acquire));
		return;
	}
	std::fprintf(stderr,
		"[NK-INTEGRITY] FINAL scope=%08x:%08x bytes=%u table=%08x:%08x "
		"whole_nk=0 writer=UNATTRIBUTED transient=NOT_MEASURED vmoff=NOT_COMPARED "
		"rom_exact=%u install_seen=%u authenticated=%u dispatch_hits=%llu "
		"dispatch_duration_ns=%llu jit_callback_hits=%llu "
		"jit_callback_duration_ns=%llu ata_arrivals=%llu ata_seen=%llu ata_valid=%u ordinal=%llu cmd=%02x sc=%02x lba=%06x "
		"status=%02x error=%02x publish_seen=%u term_requested=%llu term_ack=%llu "
		"term_timed_out=%llu missing_install=%u missing_ata=%u "
		"missing_publish=%u missing_exit=%u exit_source=%s observer_frozen=%u report_safe=1 "
		"duplicate_ata=%u duplicate_publish=%u "
		"byte_read_cap=%u dispatch_cap=UNBOUNDED\n",
		NS_NK_INTEGRITY_LIVE_BEGIN, NS_NK_INTEGRITY_LIVE_END,
		NS_NK_INTEGRITY_BYTES, NS_NK_INTEGRITY_TABLE_BEGIN,
		NS_NK_INTEGRITY_TABLE_END, singleton.rom_exact ? 1u : 0u,
		singleton.install_seen ? 1u : 0u,
		singleton.baseline_authenticated ? 1u : 0u,
		(unsigned long long)singleton.dispatch_hits,
		(unsigned long long)singleton.dispatch_duration_ns,
		(unsigned long long)singleton.jit_callback_hits,
		(unsigned long long)singleton.jit_callback_duration_ns,
		(unsigned long long)singleton.ata_arrivals,
		(unsigned long long)singleton.ata856.seen,
		singleton.ata856.valid ? 1u : 0u,
		(unsigned long long)singleton.ata856.ordinal,
		singleton.ata856.command, singleton.ata856.seccount,
		singleton.ata856.lba, singleton.ata856.status,
		singleton.ata856.error, singleton.publish_seen,
		(unsigned long long)term_request_generation.load(std::memory_order_acquire),
		(unsigned long long)term_ack_generation.load(std::memory_order_acquire),
		(unsigned long long)term_timeout_count.load(std::memory_order_acquire),
		singleton.install_seen ? 0u : 1u,
		singleton.epoch[NS_NK_INTEGRITY_ATA856].seen == 1 &&
			singleton.epoch[NS_NK_INTEGRITY_ATA856].valid ? 0u : 1u,
		singleton.epoch[NS_NK_INTEGRITY_PUBLISH].seen == 1 &&
			singleton.epoch[NS_NK_INTEGRITY_PUBLISH].valid ? 0u : 1u,
		singleton.epoch[NS_NK_INTEGRITY_EXIT].seen == 1 &&
			singleton.epoch[NS_NK_INTEGRITY_EXIT].valid ? 0u : 1u,
		exit_source.load(std::memory_order_acquire) == 2 ? "term-boundary" : "normal",
		observer_frozen.load(std::memory_order_acquire) ? 1u : 0u,
		singleton.ata856.seen > 1 ? 1u : 0u,
		singleton.publish_seen > 1 ? 1u : 0u,
		NS_NK_INTEGRITY_BYTES * (NS_NK_INTEGRITY_EPOCH_COUNT + 1));
	for (unsigned i = 0; i < NS_NK_INTEGRITY_EPOCH_COUNT; ++i) {
		const NsNkIntegrityHash &h = singleton.epoch[i];
		std::fprintf(stderr,
			"[NK-INTEGRITY] epoch=%s seen=%u seq=%llu hash=%016llx expected=%016llx valid=%u "
			"matches_install=%u bytes=%u read_failures=%u duration_ns=%llu\n",
			epoch_name(i), h.seen, (unsigned long long)h.sequence,
			(unsigned long long)h.fnv1a,
			(unsigned long long)(i == NS_NK_INTEGRITY_INSTALL ?
				h.reference_fnv1a : singleton.epoch[NS_NK_INTEGRITY_INSTALL].fnv1a),
			h.valid ? 1u : 0u,
			h.matches_install ? 1u : 0u, h.bytes_read, h.read_failures,
			(unsigned long long)h.duration_ns);
	}
}

void ns_nk_integrity_configure(NsNkIntegrityReadByte live_reader,
	void *live_opaque, NsNkIntegrityReadByte rom_reader, void *rom_opaque,
	bool rom_exact)
{
	if (!ns_nk_integrity_enabled()) return;
	ns_nk_integrity_init(&singleton, live_reader, live_opaque, rom_reader,
	                     rom_opaque, rom_exact, NS_NK_INTEGRITY_EXPECTED_FNV1A);
	if (!report_registered) {
		NS_EXIT_DUMP(report);
		report_registered = true;
	}
	std::fprintf(stderr,
		"[NK-INTEGRITY] ARM scope=%08x:%08x bytes=%u table=%08x:%08x "
		"rom=v02.27 exact=%u expected=%016llx first=%08x last=%08x "
		"byte_read_cap=%u dispatch_cap=UNBOUNDED "
		"live_owner=emulation-thread exit_owner=term-boundary-or-normal-preteardown "
		"jit_guard=inline-every-block timing_equivalence=FORBIDDEN trajectory_equivalence=FORBIDDEN\n",
		NS_NK_INTEGRITY_LIVE_BEGIN, NS_NK_INTEGRITY_LIVE_END,
		NS_NK_INTEGRITY_BYTES, NS_NK_INTEGRITY_TABLE_BEGIN,
		NS_NK_INTEGRITY_TABLE_END, rom_exact ? 1u : 0u,
		(unsigned long long)NS_NK_INTEGRITY_EXPECTED_FNV1A,
		NS_NK_INTEGRITY_FIRST_WORD, NS_NK_INTEGRITY_LAST_WORD,
		NS_NK_INTEGRITY_BYTES * (NS_NK_INTEGRITY_EPOCH_COUNT + 1));
}

void ns_nk_integrity_reset()
{
	if (!ns_nk_integrity_enabled()) return;
	NsNkIntegrityReadByte live = singleton.live_reader;
	void *live_opaque = singleton.live_opaque;
	NsNkIntegrityReadByte rom = singleton.rom_reader;
	void *rom_opaque = singleton.rom_opaque;
	const bool exact = singleton.rom_exact;
	const uint64_t expected = singleton.expected_reference_fnv1a;
	ns_nk_integrity_init(&singleton, live, live_opaque, rom, rom_opaque, exact,
	                     expected);
	term_request_generation.store(0, std::memory_order_relaxed);
	term_ack_generation.store(0, std::memory_order_relaxed);
	term_timeout_count.store(0, std::memory_order_relaxed);
	__atomic_store_n(&term_snapshot_state, 0u, __ATOMIC_RELAXED);
	observer_frozen.store(false, std::memory_order_relaxed);
	active_writers.store(0, std::memory_order_relaxed);
	report_safe.store(false, std::memory_order_relaxed);
	exit_source.store(0, std::memory_order_relaxed);
}

extern "C" void ns_nk_integrity_instruction(uint32_t pc)
{
	SingletonWriter writer;
	if (ns_nk_integrity_enabled() && !observer_frozen.load(std::memory_order_acquire))
		ns_nk_integrity_instruction_for(&singleton, pc);
}

extern "C" void ns_nk_integrity_instruction_jit(uint32_t pc)
{
	SingletonWriter writer;
	if (!ns_nk_integrity_enabled() || observer_frozen.load(std::memory_order_acquire)) return;
	const uint64_t begin = now_ns();
	singleton.jit_callback_hits++;
	ns_nk_integrity_instruction_for(&singleton, pc);
	singleton.jit_callback_duration_ns += now_ns() - begin;
}

void ns_nk_integrity_publish()
{
	SingletonWriter writer;
	if (ns_nk_integrity_enabled() && !observer_frozen.load(std::memory_order_acquire))
		ns_nk_integrity_snapshot_for(&singleton, NS_NK_INTEGRITY_PUBLISH);
}

void ns_nk_integrity_ata_terminal(uint64_t ordinal, uint8_t command,
	uint8_t seccount, uint32_t lba, uint8_t status, uint8_t error)
{
	SingletonWriter writer;
	if (ns_nk_integrity_enabled() && !observer_frozen.load(std::memory_order_acquire))
		ns_nk_integrity_ata_for(&singleton, ordinal, command, seccount, lba,
		                        status, error);
}

void ns_nk_integrity_quiesced_exit()
{
	SingletonWriter writer;
	if (!ns_nk_integrity_enabled() || singleton.exit_quiesced) return;
	observer_frozen.store(true, std::memory_order_release);
	ns_nk_integrity_snapshot_for(&singleton, NS_NK_INTEGRITY_EXIT);
	singleton.exit_quiesced = true;
	exit_source.store(1, std::memory_order_release);
	report_safe.store(true, std::memory_order_release);
}

void ns_nk_integrity_safe_boundary()
{
	if (!ns_nk_integrity_enabled()) return;
	SingletonWriter writer;
	unsigned expected = 1;
	if (!__atomic_compare_exchange_n(&term_snapshot_state, &expected, 2u, false,
		__ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return;
	const uint64_t request = term_request_generation.load(std::memory_order_relaxed);
	/* CPU-thread ownership makes the bounded read coherent with guest stores;
	 * this hook deliberately performs no locking or output. */
	NsNkIntegrityObserver staged = singleton;
	staged.exit_quiesced = false;
	take(&staged, NS_NK_INTEGRITY_EXIT, false);
	term_exit_staging = staged.epoch[NS_NK_INTEGRITY_EXIT];
	expected = 2;
	if (!__atomic_compare_exchange_n(&term_snapshot_state, &expected, 3u, false,
		__ATOMIC_RELEASE, __ATOMIC_RELAXED)) return;
	term_ack_generation.store(request, std::memory_order_release);
}

bool ns_nk_integrity_term_request_and_wait(uint32_t timeout_ms)
{
	if (!ns_nk_integrity_enabled()) return true;
	const uint64_t request = term_request_generation.fetch_add(1,
		std::memory_order_acq_rel) + 1;
	observer_frozen.store(true, std::memory_order_release);
	__atomic_store_n(&term_snapshot_state, 1u, __ATOMIC_RELEASE);
	for (uint32_t elapsed = 0; elapsed < timeout_ms; ++elapsed) {
		if (__atomic_load_n(&term_snapshot_state, __ATOMIC_ACQUIRE) == 3 &&
		    term_ack_generation.load(std::memory_order_relaxed) >= request &&
		    active_writers.load(std::memory_order_acquire) == 0)
			{ singleton.epoch[NS_NK_INTEGRITY_EXIT] = term_exit_staging;
			  singleton.exit_quiesced = true;
			  exit_source.store(2, std::memory_order_release);
			  report_safe.store(true, std::memory_order_release); return true; }
		struct timespec delay = {0, 1000000};
		nanosleep(&delay, NULL);
	}
	unsigned expected = 1;
	(void)__atomic_compare_exchange_n(&term_snapshot_state, &expected, 4u, false,
		__ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
	term_timeout_count.fetch_add(1, std::memory_order_relaxed);
	return false;
}

const uint32_t *ns_nk_integrity_request_word_address() { return &term_snapshot_state; }

const NsNkIntegrityObserver *ns_nk_integrity_state() { return &singleton; }

#ifdef MACHINE_PROFILE_STANDALONE_TEST
void ns_nk_integrity_test_set_enabled(int enabled) { enabled_cache = enabled; }
void ns_nk_integrity_test_configure(NsNkIntegrityReadByte live, void *live_opaque,
	NsNkIntegrityReadByte rom, void *rom_opaque, uint64_t expected)
{
	ns_nk_integrity_init(&singleton, live, live_opaque, rom, rom_opaque, true,
	                     expected);
	term_request_generation.store(0, std::memory_order_relaxed);
	term_ack_generation.store(0, std::memory_order_relaxed);
	term_timeout_count.store(0, std::memory_order_relaxed);
	__atomic_store_n(&term_snapshot_state, 0u, __ATOMIC_RELAXED);
	observer_frozen.store(false, std::memory_order_relaxed);
	report_safe.store(false, std::memory_order_relaxed);
	exit_source.store(0, std::memory_order_relaxed);
}
bool ns_nk_integrity_test_report_safe() { return report_safe.load(std::memory_order_acquire); }
unsigned ns_nk_integrity_test_exit_source() { return exit_source.load(std::memory_order_acquire); }
#endif
