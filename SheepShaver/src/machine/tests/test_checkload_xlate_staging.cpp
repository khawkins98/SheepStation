/*
 *  test_checkload_xlate_staging.cpp - Portable unit tests for CheckLoad XLATE
 *  staging transaction ordering and guest ROM-range identity (GitHub #2938).
 *
 *  Exercises the production CheckLoadXlateStage / ROM-range helpers in
 *  ../include/checkload_xlate_staging.h together with NSVMHybridInstall
 *  (../include/vm_hybrid_install.h) and ptch420_vm_off.h:
 *    1. Staged commit success: ptch-420 hybrid token & receipt are published
 *       strictly AFTER copy-back to guest memory succeeds.
 *    2. Staged commit failure/refusal: token & receipt are NOT published,
 *       pending authority is rolled back (abandoned), and staging state clears.
 *    3. Un-staged direct path: immediate publication and no-op commit behave
 *       identically to pre-staging behavior.
 *    4. ROM-range guard with staged host buffer: classifies guest ROM vs guest
 *       RAM accurately by guest identity (including RAM-to-ROM crossings and
 *       host-address collision controls), never by the staging vector's host
 *       pointer.
 *    5. Pointer-to-EA translation, stale-stage discard, and reset cleanup.
 */

#include "checkload_xlate_staging.h"
#include "../../ptch420_vm_off.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

static const uint32_t kGuestRomBase = 0x50000000u;
static const uint32_t kGuestRomSize = 0x00400000u;
static const uint16_t kEmulOpDebugStr = 0xfe67u;

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond, ...)                                                       \
	do {                                                                       \
		++g_checks;                                                            \
		if (!(cond)) {                                                         \
			++g_failures;                                                      \
			fprintf(stderr, "FAIL [%s:%d]: ", __FILE__, __LINE__);             \
			fprintf(stderr, __VA_ARGS__);                                      \
			fputc('\n', stderr);                                               \
		}                                                                      \
	} while (0)

static const uint16_t kStartVM[] = {
	0x4e56, 0xfebe, 0x48e7, 0x1f38, 0x4247, 0x7000, 0x41ee, 0xfebe,
	0xa030, 0x5240, 0x7000, 0x302e, 0xfecc, 0x323c, 0x0100, 0xc240,
	0x6716, 0x7000, 0x302e, 0xfecc, 0x323c, 0x0800, 0xc240, 0x6608,
	0x3e3c, 0xfd8a, 0x6000, 0x01d0,
	0x41ee, 0xffda, 0x4250, 0x7010, 0xa074,
};

static const uint16_t kEpilogue[] = {
	0x4a47, 0x660c, 0x206e, 0x0008, 0x202e, 0xffd6, 0xa024, 0x6006,
	0x206e, 0x0008, 0xa023, 0x4a47, 0x6704, 0x31c7, 0x0b78, 0x4cee,
	0x1cf8, 0xfe9e, 0x4e5e, 0x4e74, 0x0004,
};

static const uint16_t kDecisionToOnPath[] = {
	0x7000, 0x302c, 0x0002, 0x7201, 0xc240, 0x7000, 0x3001, 0x4a80, 0x6638,
	0x7000, 0x302c, 0x0002, 0x7202, 0xc240, 0x7000, 0x3001, 0x4a80, 0x671e,
	0x200a, 0x671a, 0x2f0a, 0x4eba, 0x023e, 0x3e00, 0x584f, 0x660e,
	0x026c, 0xfffd, 0x0002, 0x41ee, 0xffda, 0x7011, 0xa074,
	0x3e3c, 0xfd8a, 0x6000, 0x0136,
	0x486e, 0xfeca, 0x486e, 0xfec6, 0x4eba, 0x0154,
	0x4aac, 0x0004, 0x504f,
};

static std::vector<uint8_t> make_ptch420_fixture()
{
	std::vector<uint8_t> b(0x7c20, 0);
	for (size_t i = 0; i < sizeof(kStartVM) / sizeof(kStartVM[0]); ++i)
		ptch420_vm_off::put_word(&b[0], 0x6b8c / 2 + i, kStartVM[i]);
	for (size_t i = 0; i < sizeof(kEpilogue) / sizeof(kEpilogue[0]); ++i)
		ptch420_vm_off::put_word(&b[0], 0x6d92 / 2 + i, kEpilogue[i]);
	for (size_t i = 0; i < sizeof(kDecisionToOnPath) / sizeof(kDecisionToOnPath[0]); ++i)
		ptch420_vm_off::put_word(&b[0], 0x6c14 / 2 + i, kDecisionToOnPath[i]);
	return b;
}

static void test_staged_commit_success_publishes_only_after_copyback()
{
	std::vector<uint8_t> guest = make_ptch420_fixture();
	const std::vector<uint8_t> original = guest;
	std::vector<uint8_t> mock_rom(256, 0x55);
	const uint32_t guest_ea = 0x00104000u;

	CheckLoadXlateStage stage;
	NSVMHybridInstall install;
	unsigned copy_ins = 0;
	unsigned copy_backs = 0;
	unsigned receipts = 0;
	unsigned abandons = 0;
	bool saw_token_zero_during_copyback = false;
	bool saw_guest_patched_during_receipt = false;

	auto abandon_fn = [&](uint64_t attempt) {
		const unsigned before = install.state();
		install.abandon(attempt);
		if (!(before & 2u) && (install.state() & 2u))
			++abandons;
	};
	auto publish_fn = [&](int16_t id, uint64_t attempt) {
		checkload_publish_hybrid_install(
			install, id, attempt,
			[&](int16_t rid, uint64_t cookie, unsigned before, uint64_t before_token) {
				CHECK(rid == 420, "expected id=420, got %d", (int)rid);
				CHECK(cookie == attempt, "expected cookie=%llu, got %llu",
				      (unsigned long long)attempt, (unsigned long long)cookie);
				CHECK(before_token == 0, "expected before_token=0, got %llu",
				      (unsigned long long)before_token);
				CHECK((before & 4u) != 0, "expected pending bit before publish");
				CHECK(install.token() == attempt, "token not published in receipt");
				saw_guest_patched_during_receipt = (copy_backs == 1 && guest != original);
				++receipts;
			});
	};

	const uint64_t attempt = install.begin();
	CHECK(attempt != 0, "install.begin() returned 0");

	uint8_t *staged = stage.begin_stage(
		guest_ea, static_cast<uint32_t>(guest.size()),
		kGuestRomBase, kGuestRomSize, /*refuse_rom=*/true,
		[&](uint8_t *dst, uint32_t ea, uint32_t sz) -> bool {
			CHECK(ea == guest_ea && sz == guest.size(), "unexpected copy-in geometry");
			memcpy(dst, &guest[0], sz);
			++copy_ins;
			return true;
		},
		abandon_fn);
	CHECK(staged != NULL && copy_ins == 1, "staging guest RAM payload failed");
	CHECK(!stage.payload_in_rom(staged, static_cast<uint32_t>(guest.size()),
	                            guest_ea, true, kGuestRomBase, &mock_rom[0],
	                            static_cast<uint32_t>(mock_rom.size())),
	      "staged guest RAM payload was misclassified as ROM");

	const long gate = ptch420_vm_off::find_startvm_gate(staged, guest.size() / 2);
	CHECK(gate >= 0, "StartVM gate not found in fixture");
	ptch420_vm_off::HybridDecline h;
	const bool patched = ptch420_vm_off::apply_hybrid_decline(
		staged, guest.size() / 2, gate, kEmulOpDebugStr,
		ptch420_vm_off::kHybridDeclineReceipt, &h);
	CHECK(patched, "apply_hybrid_decline refused valid fixture");

	const bool published_now = stage.note_hybrid_patched(staged, 420, attempt, publish_fn);
	CHECK(!published_now, "staged ptch-420 must defer publication until commit");
	CHECK(stage.has_deferred_hybrid(), "deferred hybrid state should be recorded");
	CHECK(install.token() == 0, "token must remain 0 before copy-back");
	CHECK(install.pending() == attempt, "attempt must stay pending before copy-back");
	CHECK(receipts == 0, "receipt must not fire before copy-back");
	CHECK(copy_backs == 0, "copy-back must not have run yet");
	CHECK(guest == original, "guest bytes must still be unpatched before commit");
	CHECK(memcmp(staged, &original[0], original.size()) != 0,
	      "staged buffer should hold patched bytes");

	const bool committed = stage.commit(
		[&](uint32_t ea, const uint8_t *src, uint32_t sz) -> bool {
			CHECK(ea == guest_ea && sz == guest.size(), "unexpected copy-back geometry");
			saw_token_zero_during_copyback = (install.token() == 0 && receipts == 0);
			memcpy(&guest[0], src, sz);
			++copy_backs;
			return true;
		},
		publish_fn, abandon_fn);

	CHECK(committed, "staged commit should succeed");
	CHECK(saw_token_zero_during_copyback,
	      "token/receipt must still be unpublished while copy-back executes");
	CHECK(saw_guest_patched_during_receipt,
	      "guest bytes must already be copied back when receipt fires");
	CHECK(copy_backs == 1, "expected exactly 1 copy-back, got %u", copy_backs);
	CHECK(receipts == 1, "expected exactly 1 receipt, got %u", receipts);
	CHECK(abandons == 0, "expected 0 abandons on success, got %u", abandons);
	CHECK(install.token() == attempt, "token should be published after commit");
	CHECK(install.pending() == 0, "pending should clear after commit");
	CHECK(guest != original, "guest bytes must reflect patch after commit");
	CHECK(!stage.live() && !stage.has_deferred_hybrid(),
	      "staging state must clear after commit");

	// Simulating RAII ~NSVMHybridLoadScope / ~Abandon after successful commit.
	abandon_fn(attempt);
	CHECK(install.token() == attempt && abandons == 0,
	      "post-commit scope abandon must be a no-op");
}

static void test_staged_commit_failure_does_not_publish_and_rolls_back()
{
	std::vector<uint8_t> guest = make_ptch420_fixture();
	const std::vector<uint8_t> original = guest;
	const uint32_t guest_ea = 0x00108000u;

	CheckLoadXlateStage stage;
	NSVMHybridInstall install;
	unsigned receipts = 0;
	unsigned abandons = 0;
	unsigned copy_back_attempts = 0;

	auto abandon_fn = [&](uint64_t attempt) {
		const unsigned before = install.state();
		install.abandon(attempt);
		if (!(before & 2u) && (install.state() & 2u))
			++abandons;
	};
	auto publish_fn = [&](int16_t id, uint64_t attempt) {
		checkload_publish_hybrid_install(
			install, id, attempt,
			[&](int16_t, uint64_t, unsigned, uint64_t) { ++receipts; });
	};

	const uint64_t attempt = install.begin();
	CHECK(attempt != 0, "install.begin() returned 0");

	uint8_t *staged = stage.begin_stage(
		guest_ea, static_cast<uint32_t>(guest.size()),
		kGuestRomBase, kGuestRomSize, /*refuse_rom=*/true,
		[&](uint8_t *dst, uint32_t, uint32_t sz) -> bool {
			memcpy(dst, &guest[0], sz);
			return true;
		},
		abandon_fn);
	CHECK(staged != NULL, "begin_stage failed");

	const long gate = ptch420_vm_off::find_startvm_gate(staged, guest.size() / 2);
	ptch420_vm_off::HybridDecline h;
	CHECK(gate >= 0 && ptch420_vm_off::apply_hybrid_decline(
		staged, guest.size() / 2, gate, kEmulOpDebugStr,
		ptch420_vm_off::kHybridDeclineReceipt, &h),
	      "fixture patch failed");

	CHECK(!stage.note_hybrid_patched(staged, 420, attempt, publish_fn),
	      "staged patch must defer publication");

	// Simulate copy-back refusal/failure.
	const bool committed = stage.commit(
		[&](uint32_t, const uint8_t *, uint32_t) -> bool {
			++copy_back_attempts;
			return false;
		},
		publish_fn, abandon_fn);

	CHECK(!committed, "commit must return false when copy-back fails");
	CHECK(copy_back_attempts == 1, "expected 1 copy-back attempt");
	CHECK(guest == original, "failed copy-back must leave guest untouched");
	CHECK(receipts == 0, "failed copy-back must NOT emit hybrid-patched receipt");
	CHECK(install.token() == 0, "failed copy-back must NOT publish install token");
	CHECK(install.pending() == 0, "failed copy-back must clear pending attempt");
	CHECK((install.state() & 2u) != 0, "failed copy-back must taint/roll back install");
	CHECK(abandons == 1, "failed copy-back must roll back attempt once, got %u", abandons);
	CHECK(!stage.live() && !stage.has_deferred_hybrid(),
	      "failed commit must clear all staging state");

	// RAII scope exit after failed commit must be idempotent.
	abandon_fn(attempt);
	CHECK(abandons == 1 && install.token() == 0,
	      "duplicate abandon after failed commit must be a no-op");

	// Subsequent unrelated resource stage + commit must not inherit deferred state.
	std::vector<uint8_t> other(64, 0xaa);
	uint8_t *staged2 = stage.begin_stage(
		0x00200000u, static_cast<uint32_t>(other.size()),
		kGuestRomBase, kGuestRomSize, /*refuse_rom=*/true,
		[&](uint8_t *dst, uint32_t, uint32_t sz) -> bool {
			memcpy(dst, &other[0], sz);
			return true;
		},
		abandon_fn);
	CHECK(staged2 != NULL, "subsequent staging failed");
	const bool ok2 = stage.commit(
		[&](uint32_t, const uint8_t *src, uint32_t sz) -> bool {
			memcpy(&other[0], src, sz);
			return true;
		},
		publish_fn, abandon_fn);
	CHECK(ok2 && receipts == 0 && install.token() == 0,
	      "subsequent unrelated commit must not publish rolled-back attempt");
}

static void test_unstaged_direct_path_publishes_immediately()
{
	std::vector<uint8_t> guest = make_ptch420_fixture();
	const std::vector<uint8_t> original = guest;
	std::vector<uint8_t> mock_rom(256, 0x55);
	const uint32_t guest_ea = 0x0010c000u;

	CheckLoadXlateStage stage;
	NSVMHybridInstall install;
	unsigned receipts = 0;
	unsigned copy_backs = 0;
	unsigned abandons = 0;

	auto abandon_fn = [&](uint64_t attempt) {
		const unsigned before = install.state();
		install.abandon(attempt);
		if (!(before & 2u) && (install.state() & 2u))
			++abandons;
	};
	auto publish_fn = [&](int16_t id, uint64_t attempt) {
		checkload_publish_hybrid_install(
			install, id, attempt,
			[&](int16_t, uint64_t, unsigned, uint64_t) { ++receipts; });
	};

	const uint64_t attempt = install.begin();
	CHECK(attempt != 0, "install.begin() returned 0");

	CHECK(!stage.payload_in_rom(&guest[0], static_cast<uint32_t>(guest.size()),
	                            guest_ea, true, kGuestRomBase, &mock_rom[0],
	                            static_cast<uint32_t>(mock_rom.size())),
	      "un-staged RAM payload misclassified as ROM");

	const long gate = ptch420_vm_off::find_startvm_gate(&guest[0], guest.size() / 2);
	ptch420_vm_off::HybridDecline h;
	CHECK(gate >= 0 && ptch420_vm_off::apply_hybrid_decline(
		&guest[0], guest.size() / 2, gate, kEmulOpDebugStr,
		ptch420_vm_off::kHybridDeclineReceipt, &h),
	      "direct fixture patch failed");

	const bool published_now = stage.note_hybrid_patched(&guest[0], 420, attempt, publish_fn);
	CHECK(published_now, "un-staged direct path must publish immediately");
	CHECK(install.token() == attempt, "direct path token must be published immediately");
	CHECK(install.pending() == 0, "direct path pending must clear immediately");
	CHECK(receipts == 1, "direct path receipt must fire immediately");
	CHECK(guest != original, "direct guest bytes must already be patched");

	// Post-CheckLoad commit call is a clean no-op when un-staged.
	const bool committed = stage.commit(
		[&](uint32_t, const uint8_t *, uint32_t) -> bool {
			++copy_backs;
			return true;
		},
		publish_fn, abandon_fn);
	CHECK(committed && copy_backs == 0 && receipts == 1 && abandons == 0,
	      "un-staged commit must be a no-op without duplicate receipt");
}

static void test_rom_range_guard_with_staged_host_buffer()
{
	std::vector<uint8_t> guest_rom(4096, 0x33);
	const std::vector<uint8_t> rom_original = guest_rom;
	const uint8_t *rom_host = &guest_rom[0];
	const uint32_t rom_host_size = static_cast<uint32_t>(guest_rom.size());

	CheckLoadXlateStage stage;
	NSVMHybridInstall install;
	unsigned copy_backs = 0;
	unsigned receipts = 0;
	unsigned abandons = 0;

	auto noop_abandon = [&](uint64_t attempt) {
		const unsigned before = install.state();
		install.abandon(attempt);
		if (!(before & 2u) && (install.state() & 2u))
			++abandons;
	};
	auto noop_publish = [&](int16_t id, uint64_t attempt) {
		checkload_publish_hybrid_install(
			install, id, attempt,
			[&](int16_t, uint64_t, unsigned, uint64_t) { ++receipts; });
	};

	// Case A: guest resource inside [kGuestRomBase, kGuestRomBase + kGuestRomSize)
	// staged into a host vector outside [rom_host, rom_host + rom_host_size].
	const uint32_t rom_ea = kGuestRomBase + 0x1000u;
	uint8_t *refused_at_stage = stage.begin_stage(
		rom_ea, rom_host_size, kGuestRomBase, kGuestRomSize, /*refuse_rom=*/true,
		[&](uint8_t *dst, uint32_t, uint32_t sz) -> bool {
			memcpy(dst, &guest_rom[0], sz);
			return true;
		},
		noop_abandon);
	CHECK(refused_at_stage == NULL && !stage.live(),
	      "refuse_rom=true must decline staging a guest ROM span");

	// Even if a ROM span IS staged (refuse_rom=false), payload_in_rom() must
	// still classify it as ROM by guest identity, NOT by the host vector address,
	// and commit() must refuse write-back and roll back any deferred hybrid install.
	const uint64_t attempt = install.begin();
	uint8_t *staged_rom = stage.begin_stage(
		rom_ea, rom_host_size, kGuestRomBase, kGuestRomSize, /*refuse_rom=*/false,
		[&](uint8_t *dst, uint32_t, uint32_t sz) -> bool {
			memcpy(dst, &guest_rom[0], sz);
			return true;
		},
		noop_abandon);
	CHECK(staged_rom != NULL, "refuse_rom=false staging should succeed for guard test");
	CHECK(!checkload_host_ptr_in_rom(staged_rom, rom_host_size, rom_host, rom_host_size),
	      "precondition: staged vector lives outside mock ROMBaseHost");
	CHECK(stage.payload_in_rom(staged_rom, rom_host_size, rom_ea, true,
	                           kGuestRomBase, rom_host, kGuestRomSize),
	      "ROM guard must classify staged ROM buffer as ROM by guest identity");
	// Also test with has_resource_ea=false: staged metadata alone suffices.
	CHECK(stage.payload_in_rom(staged_rom, rom_host_size, 0, false,
	                           kGuestRomBase, rom_host, kGuestRomSize),
	      "ROM guard must classify staged ROM buffer even if resource_ea omitted");

	// Even if a buggy caller deferred an install on a staged ROM buffer, commit
	// refuses copy-back and rolls back the deferred install.
	stage.note_hybrid_patched(staged_rom, 420, attempt, noop_publish);
	staged_rom[0] ^= 0xffu;
	const bool rom_committed = stage.commit(
		[&](uint32_t, const uint8_t *src, uint32_t sz) -> bool {
			++copy_backs;
			memcpy(&guest_rom[0], src, sz);
			return true;
		},
		noop_publish, noop_abandon);
	CHECK(!rom_committed, "commit must refuse copy-back for staged ROM span");
	CHECK(copy_backs == 0, "copy_back_fn must not run for staged ROM span");
	CHECK(guest_rom == rom_original, "guest ROM bytes must remain unmodified");
	CHECK(receipts == 0 && install.token() == 0 && abandons == 1,
	      "refused ROM commit must roll back deferred hybrid install");

	// Case B: RAM-to-ROM crossing span [kGuestRomBase - 0x800, kGuestRomBase + 0x800).
	const uint32_t cross_ea = kGuestRomBase - 0x800u;
	CHECK(checkload_guest_span_in_rom(cross_ea, 0x1000u, kGuestRomBase, kGuestRomSize),
	      "RAM-to-ROM crossing span must be classified as intersecting ROM");
	CHECK(stage.begin_stage(
		cross_ea, 0x1000u, kGuestRomBase, kGuestRomSize, /*refuse_rom=*/true,
		[&](uint8_t *dst, uint32_t, uint32_t sz) -> bool {
			memset(dst, 0, sz);
			return true;
		},
		noop_abandon) == NULL,
	      "refuse_rom=true must decline RAM-to-ROM crossing span");

	// Case C: False-positive control -- guest RAM staged into a host buffer whose
	// host address is aliased as mock ROMBaseHost. Because the payload is staged,
	// payload_in_rom MUST ignore the staging vector's host address and classify it
	// as guest RAM (false), NOT ROM!
	std::vector<uint8_t> guest_ram(128, 0x77);
	const uint32_t ram_ea = 0x00102000u;
	uint8_t *staged_ram = stage.begin_stage(
		ram_ea, static_cast<uint32_t>(guest_ram.size()),
		kGuestRomBase, kGuestRomSize, /*refuse_rom=*/true,
		[&](uint8_t *dst, uint32_t, uint32_t sz) -> bool {
			memcpy(dst, &guest_ram[0], sz);
			return true;
		},
		noop_abandon);
	CHECK(staged_ram != NULL, "guest RAM staging failed");
	CHECK(checkload_host_ptr_in_rom(staged_ram, static_cast<uint32_t>(guest_ram.size()),
	                                staged_ram, kGuestRomSize),
	      "precondition: host-pointer check alone would falsely match staged_ram");
	CHECK(!stage.payload_in_rom(staged_ram, static_cast<uint32_t>(guest_ram.size()),
	                            ram_ea, true, kGuestRomBase, staged_ram, kGuestRomSize),
	      "ROM guard must NOT misclassify staged guest RAM via staging host pointer");
	stage.discard(noop_abandon);

	// Case D: Un-staged direct pointers & exact boundary conditions.
	CHECK(stage.payload_in_rom(rom_host, rom_host_size, rom_ea, true,
	                           kGuestRomBase, rom_host, rom_host_size),
	      "un-staged ROM host pointer must be rejected");
	CHECK(stage.payload_in_rom(rom_host, 16, 0, false,
	                           kGuestRomBase, rom_host, rom_host_size),
	      "un-staged ROM host pointer with resource_ea=0 must still be rejected");
	CHECK(stage.payload_in_rom(&guest_ram[0], 16, kGuestRomBase + 0x100u, true,
	                           kGuestRomBase, rom_host, rom_host_size),
	      "un-staged guest ROM EA must be rejected even if host ptr differs");
	CHECK(!stage.payload_in_rom(&guest_ram[0], 128, ram_ea, true,
	                            kGuestRomBase, rom_host, rom_host_size),
	      "un-staged guest RAM must be allowed");
	CHECK(!checkload_guest_span_in_rom(kGuestRomBase - 0x1000u, 0x1000u,
	                                   kGuestRomBase, kGuestRomSize),
	      "span ending exactly at ROMBase must not intersect ROM");
	CHECK(!checkload_guest_span_in_rom(kGuestRomBase + kGuestRomSize, 64u,
	                                   kGuestRomBase, kGuestRomSize),
	      "span starting at ROMBase+ROM_SIZE must not intersect ROM");
	CHECK(checkload_guest_span_in_rom(kGuestRomBase, 0u,
	                                  kGuestRomBase, kGuestRomSize),
	      "zero-length resource at ROMBase must be classified in ROM");
	CHECK(!checkload_guest_span_in_rom(kGuestRomBase, 64u, kGuestRomBase, 0u),
	      "empty ROM (rom_size=0) must never match");

	// Case E: Un-staged host span starting before ROMBaseHost and crossing into ROM.
	// Single contiguous arena keeps pointer arithmetic valid under ASan/UBSan.
	std::vector<uint8_t> arena(256, 0x44);
	const uint8_t *arena_rom = &arena[64];
	const uint32_t arena_rom_size = 64u;
	CHECK(!checkload_host_ptr_in_rom(&arena[48], 16u, arena_rom, arena_rom_size),
	      "host span ending exactly at ROMBaseHost must not intersect ROM");
	CHECK(checkload_host_ptr_in_rom(&arena[48], 17u, arena_rom, arena_rom_size),
	      "host span starting before ROMBaseHost and crossing into ROM must be rejected");
	CHECK(stage.payload_in_rom(&arena[48], 32u, ram_ea, true,
	                           kGuestRomBase, arena_rom, arena_rom_size),
	      "un-staged host span crossing into ROMBaseHost must be rejected");
	CHECK(stage.payload_in_rom(&arena[48], 32u, 0, false,
	                           kGuestRomBase, arena_rom, arena_rom_size),
	      "un-staged host crossing span must be rejected even with resource_ea=0");
	CHECK(!checkload_host_ptr_in_rom(&arena[64 + arena_rom_size], 16u,
	                                 arena_rom, arena_rom_size),
	      "host span starting at ROMBaseHost+ROM_SIZE must not intersect half-open ROM");
	CHECK(checkload_host_ptr_in_rom(arena_rom, 0u, arena_rom, arena_rom_size),
	      "zero-length host pointer at ROMBaseHost must be classified in ROM");
	CHECK(!checkload_host_ptr_in_rom(&arena[63], 0u, arena_rom, arena_rom_size),
	      "zero-length host pointer just before ROMBaseHost must not match ROM");
}

static void test_host_to_guest_ea_stale_discard_and_reset()
{
	CheckLoadXlateStage stage;
	NSVMHybridInstall install;
	unsigned abandons = 0;
	unsigned receipts = 0;
	unsigned copy_backs = 0;

	auto abandon_fn = [&](uint64_t attempt) {
		const unsigned before = install.state();
		install.abandon(attempt);
		if (!(before & 2u) && (install.state() & 2u))
			++abandons;
	};
	auto publish_fn = [&](int16_t id, uint64_t attempt) {
		checkload_publish_hybrid_install(
			install, id, attempt,
			[&](int16_t, uint64_t, unsigned, uint64_t) { ++receipts; });
	};

	const uint32_t ea1 = 0x00120000u;
	uint8_t *s1 = stage.begin_stage(
		ea1, 256, kGuestRomBase, kGuestRomSize, /*refuse_rom=*/true,
		[](uint8_t *dst, uint32_t, uint32_t sz) -> bool {
			memset(dst, 0x11, sz);
			return true;
		},
		abandon_fn);
	CHECK(s1 != NULL, "first stage failed");

	uint32_t mapped = 0;
	CHECK(stage.host_to_guest_ea(s1 + 42, &mapped) && mapped == ea1 + 42,
	      "host_to_guest_ea failed inside stage");
	uint8_t outside = 0;
	CHECK(!stage.host_to_guest_ea(&outside, &mapped),
	      "host_to_guest_ea must return false outside stage");

	// Defer a hybrid install on s1, then overwrite with a new stage without
	// committing s1 -> s1's stale deferred attempt must be rolled back.
	const uint64_t attempt1 = install.begin();
	stage.note_hybrid_patched(s1, 420, attempt1, publish_fn);
	CHECK(stage.has_deferred_hybrid(), "expected deferred hybrid on s1");

	uint8_t *s2 = stage.begin_stage(
		0x00130000u, 64, kGuestRomBase, kGuestRomSize, /*refuse_rom=*/true,
		[](uint8_t *dst, uint32_t, uint32_t sz) -> bool {
			memset(dst, 0x22, sz);
			return true;
		},
		abandon_fn);
	CHECK(s2 != NULL, "second stage failed");
	CHECK(abandons == 1 && install.token() == 0 && (install.state() & 2u) != 0,
	      "overwriting an uncommitted stage must roll back its deferred hybrid install");
	CHECK(!stage.has_deferred_hybrid(), "new stage must start with no deferred hybrid");

	// Full reset clears live stage AND deferred hybrid install without invoking
	// abandon_fn, so a post-reset commit() is a pure no-op (no copy_back, no
	// publish, no abandon).
	install.reset();
	const uint64_t attempt2 = install.begin();
	stage.note_hybrid_patched(s2, 420, attempt2, publish_fn);
	CHECK(stage.live() && stage.has_deferred_hybrid(),
	      "precondition: stage live and deferred hybrid pending before reset");
	install.reset();
	stage.reset();
	CHECK(!stage.live() && !stage.has_deferred_hybrid(),
	      "stage.reset() must clear both live stage and deferred hybrid state");
	CHECK(stage.guest_ea() == 0 && stage.size() == 0 && stage.data() == NULL,
	      "stage.reset() must clear metadata and buffer");
	CHECK(abandons == 1, "stage.reset() must not invoke abandon_fn");
	const bool ok = stage.commit(
		[&](uint32_t, const uint8_t *, uint32_t) -> bool {
			++copy_backs;
			return true;
		},
		publish_fn, abandon_fn);
	CHECK(ok && copy_backs == 0 && receipts == 0 && abandons == 1 &&
	      install.token() == 0 && install.state() == 0,
	      "post-reset commit must not run copy_back, publish, or abandon");
	CHECK(!stage.host_to_guest_ea(s2, &mapped),
	      "host_to_guest_ea must return false after reset");
}

}  // namespace

int main()
{
	test_staged_commit_success_publishes_only_after_copyback();
	test_staged_commit_failure_does_not_publish_and_rolls_back();
	test_unstaged_direct_path_publishes_immediately();
	test_rom_range_guard_with_staged_host_buffer();
	test_host_to_guest_ea_stale_discard_and_reset();

	if (g_failures != 0) {
		fprintf(stderr, "test_checkload_xlate_staging: %d/%d checks FAILED\n",
		        g_failures, g_checks);
		return 1;
	}
	printf("test_checkload_xlate_staging: all %d checks passed\n", g_checks);
	return 0;
}
