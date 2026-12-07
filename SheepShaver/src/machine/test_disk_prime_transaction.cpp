/* #2381: actual guest_tlb + paged_mmu integration, synthetic physical RAM.
 * No scripted logical resolver and no production DiskPrime wiring/guest boot.
 * PTE/BAT inputs and expected physical bytes are authored independently here.
 */
#include "disk_prime_transaction.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace newsheep::diskprime;
static const uint32_t ram_size = 0x100000, htab = 0x10000;
static uint8_t ram[ram_size], before[ram_size];
static guest_tlb_t tlb;
static Context context;
static Services services;
static Drive drive;
struct Mapping { uint32_t ea, pa, pte; };
static std::vector<Mapping> maps;
static uint32_t pb = 0x4000, dce = 0x6000, status = 0x8000, data = 0xa000;
static unsigned io_calls, cas_calls, fail_cas, lease_calls, lose_lease_at;
static size_t io_actual;
static uint32_t last_length;
static uint64_t last_offset;
static int16_t last_drive;
static uint8_t first_source_byte;
static uint32_t page_list_ea, page_list_pa;
static bool page_list_writable, physical_hole;
static unsigned cases;

static uint32_t be32(uint32_t pa)
{
	assert(pa <= ram_size - 4);
	return (uint32_t(ram[pa]) << 24) | (uint32_t(ram[pa + 1]) << 16) |
		(uint32_t(ram[pa + 2]) << 8) | ram[pa + 3];
}
static void put32(uint32_t pa, uint32_t value)
{
	assert(pa <= ram_size - 4);
	for (unsigned i = 0; i < 4; ++i) ram[pa + i] = value >> (24 - i * 8);
}
static bool read_word(void *, uint32_t pa, uint32_t *out)
{
	if (pa > ram_size - 4) return false;
	*out = be32(pa); return true;
}
static bool cas_word(void *, uint32_t pa, uint32_t expected, uint32_t wanted, uint32_t *out)
{
	++cas_calls;
	if (pa > ram_size - 4 || (fail_cas && cas_calls == fail_cas)) return false;
	*out = be32(pa);
	if (*out != expected) return false;
	put32(pa, wanted); return true;
}
static guest_tlb_page_list_status_t page_list(void *, uint32_t ea, uint32_t *frame, bool *write)
{
	if (page_list_ea == (ea & ~4095u)) {
		*frame = page_list_pa; *write = page_list_writable;
		return GUEST_TLB_PAGE_LIST_RESIDENT;
	}
	return GUEST_TLB_PAGE_LIST_NONRESIDENT;
}
static uint8_t *physical_ram(void *, uint32_t pa, uint32_t len, bool write)
{
	if (uint64_t(pa) + len > ram_size) return NULL;
	if (physical_hole && pa < 0x45000 && uint64_t(pa) + len > 0x44000) return NULL;
	// Physical ownership also denies mapping metadata as a write destination.
	// A matching lease token cannot protect a map from our own aliasing stores.
	if (write && pa < htab + 0x10000 && uint64_t(pa) + len > htab) return NULL;
	return ram + pa;
}
static bool lease(void *, uint64_t token)
{
	++lease_calls;
	return token == 17 && (!lose_lease_at || lease_calls < lose_lease_at);
}
static bool lookup(void *, int16_t number, Drive *out)
{
	last_drive = number;
	if (number != 7) return false;
	*out = drive; return true;
}
static size_t backend_read(void *, void *, void *dst, uint64_t offset, size_t len)
{
	++io_calls; last_offset = offset; last_length = len;
	const size_t actual = io_actual < len ? io_actual : len;
	memset(dst, 0xa5, actual); return actual;
}
static size_t backend_write(void *, void *, const void *src, uint64_t offset, size_t len)
{
	++io_calls; last_offset = offset; last_length = len;
	if (len) first_source_byte = static_cast<const uint8_t *>(src)[0];
	return io_actual < len ? io_actual : len;
}
static Mapping map(uint32_t ea, uint32_t pa, uint32_t attrs = 2)
{
	ea &= ~4095u; pa &= ~4095u;
	const uint32_t vsid = context.state.sr[ea >> 28] & 0xffffffu;
	const uint32_t page_index = (ea >> 12) & 0xffffu;
	const uint32_t pte0 = 0x80000000u | (vsid << 7) | ((page_index >> 10) & 0x3fu);
	const uint32_t group = htab | (((vsid ^ page_index) & 0x3ffu) << 6);
	uint32_t pte = group;
	while (be32(pte) & 0x80000000u) { pte += 8; assert(pte < group + 64); }
	put32(pte, pte0); put32(pte + 4, pa | attrs);
	const Mapping m = {ea, pa, pte + 4}; maps.push_back(m); return m;
}
static uint32_t expected_pa(uint32_t ea)
{
	for (auto m = maps.rbegin(); m != maps.rend(); ++m)
		if ((ea & ~4095u) == m->ea) return m->pa | (ea & 4095u);
	assert(false); return 0;
}
static void guest_put(uint32_t ea, uint64_t value, unsigned len)
{
	for (unsigned i = 0; i < len; ++i)
		ram[expected_pa(ea + i)] = value >> ((len - i - 1) * 8);
}
static uint64_t guest_get(uint32_t ea, unsigned len)
{
	uint64_t value = 0;
	for (unsigned i = 0; i < len; ++i) value = (value << 8) | ram[expected_pa(ea + i)];
	return value;
}
static void reset(bool disk_read = true, uint32_t buffer_pp = 2)
{
	memset(ram, 0xcc, sizeof(ram)); memset(ram + htab, 0, 0x10000);
	guest_tlb_init(&tlb); context = Context{};
	context.tlb = &tlb; context.state.msr = 0x10; context.state.sdr1 = htab;
	for (unsigned i = 0; i < 16; ++i) context.state.sr[i] = 0x100 + i;
	context.state.mapping_generation = 9;
	context.read_be32 = read_word; context.cas_be32 = cas_word; context.page_list = page_list;
	context.physical_ram = physical_ram; context.lease_token = 17; context.lease_current = lease;
	services = Services{NULL, lookup, backend_read, backend_write};
	drive = Drive{reinterpret_cast<void *>(1), status, 0x2000, false, false};
	maps.clear(); map(pb, 0x40000); map(dce, 0x41000); map(status, 0x42000);
	map(data, 0x43000, buffer_pp);
	if ((pb & 4095u) + kWideParamBytes > 4096) map((pb & ~4095u) + 4096, 0x49000);
	if ((dce & 4095u) + kDcePosition + 4 > 4096) map((dce & ~4095u) + 4096, 0x4b000);
	guest_put(pb + kIoTrap, disk_read ? 2 : 3, 2);
	guest_put(pb + kIoVRefNum, 7, 2);
	guest_put(pb + kIoBuffer, data, 4); guest_put(pb + kIoReqCount, 512, 4);
	guest_put(pb + kIoActCount, 0x12345678, 4); guest_put(pb + kIoPosMode, 0, 2);
	guest_put(dce + kDcePosition, 0x200, 4); guest_put(status + kDiskInPlace, 8, 1);
	memset(ram + 0x43000, 0x7b, 4096);
	io_calls = cas_calls = fail_cas = lease_calls = lose_lease_at = 0;
	last_length = 0; last_offset = 0; last_drive = 0; first_source_byte = 0;
	io_actual = kMaxTransfer; page_list_ea = 0xffffffffu;
	page_list_pa = 0; page_list_writable = true; physical_hole = false;
}
static void baseline() { memcpy(before, ram, sizeof(ram)); }
static void no_guest_stores()
{
	// Translation metadata inside the HTAB is explicitly allowed to change.
	assert(memcmp(ram, before, htab) == 0);
	assert(memcmp(ram + htab + 0x10000, before + htab + 0x10000,
		ram_size - htab - 0x10000) == 0);
}
static Result refused(Refusal why)
{
	baseline(); const Result r = run(context, services, pb, dce);
	assert(r.outcome == Outcome::Refused && r.refusal == why && !r.backend_called);
	assert(io_calls == 0); no_guest_stores(); return r;
}
static void done(const char *name) { ++cases; printf("PRIME-TRANSACTION PASS: %s\n", name); }
static void remove_pte(uint32_t ea)
{
	for (const Mapping &m : maps) if (m.ea == (ea & ~4095u)) put32(m.pte - 4, 0);
	guest_tlb_flush_all(&tlb);
}
static void protection(uint32_t ea, uint32_t pp)
{
	for (const Mapping &m : maps) if (m.ea == (ea & ~4095u)) put32(m.pte, m.pa | pp);
	guest_tlb_flush_all(&tlb);
}

int main()
{
	reset(); baseline(); Result r = run(context, services, pb, dce);
	assert(r.outcome == Outcome::Completed && r.os_error == 0 && r.actual == 512);
	assert(r.snapshot_valid && r.request.drive_number == 7 && r.request.length == 512);
	assert(io_calls == 1 && last_drive == 7 && last_offset == 0x2200 && last_length == 512);
	assert(guest_get(pb + kIoActCount, 4) == 512 && guest_get(dce + kDcePosition, 4) == 0x400);
	assert(ram[0x43000] == 0xa5 && ram[data] == before[data]);
	assert(memcmp(ram + pb, before + pb, 54) == 0 && memcmp(ram + dce, before + dce, 24) == 0);
	assert(ram[status + 3] == before[status + 3]);
	assert((be32(maps[3].pte) & 0x180) == 0x180 && r.rc_updates > 0);
	done("nonidentity PB/DCE/status/data, positive backend and flat decoys");

	pb = 0x10004000; reset(); r = run(context, services, pb, dce);
	assert(r.outcome == Outcome::Completed && guest_get(pb + kIoActCount, 4) == 512);
	done("above-RAM logical PB is served through actual hashed PTE"); pb = 0x4000;

	reset(true, 3); r = refused(Refusal::Protection);
	assert((be32(maps[3].pte) & 0x180) == 0x100 && r.rc_updates > 0);
	done("readonly PTE destination refuses I/O, sets R but no C");
	reset(false, 3); r = run(context, services, pb, dce);
	assert(r.outcome == Outcome::Completed && first_source_byte == 0x7b);
	assert((be32(maps[3].pte) & 0x180) == 0x100);
	done("readonly PTE source permits disk write with no source C bit");

	reset(); protection(data, 0); context.state.sr[0] |= 0x40000000u;
	refused(Refusal::Protection); done("supervisor PTE key denies PP0 destination");
	reset(); protection(pb, 3); refused(Refusal::Protection);
	done("readonly PB result field refused before data/result stores");
	reset(); protection(dce, 3); refused(Refusal::Protection);
	done("readonly DCE result field refused before I/O");

	reset(); guest_put(pb + kIoBuffer, data + 0xf00, 4); guest_put(pb + kIoReqCount, 1024, 4);
	r = refused(Refusal::Nonresident);
	assert((be32(maps[3].pte) & 0x180) == 0x180 && r.rc_updates > 0);
	done("unavailable later buffer page: no guest stores; prior R/C retained");
	reset(); map(data + 4096, 0x47000);
	guest_put(pb + kIoBuffer, data + 0xf00, 4); guest_put(pb + kIoReqCount, 1024, 4);
	refused(Refusal::DiscontiguousBuffer); done("discontiguous later page refused before host I/O");
	reset(); map(data + 4096, 0x44000); physical_hole = true;
	guest_put(pb + kIoBuffer, data + 0xf00, 4); guest_put(pb + kIoReqCount, 1024, 4);
	refused(Refusal::UnbackedPhysical); done("mapped but unbacked later physical page refused");

	reset(); guest_put(pb + kIoBuffer, 0xffffff00, 4); refused(Refusal::Overflow);
	done("overflowing data extent refused");
	reset(); guest_put(pb + kIoReqCount, kMaxTransfer + 512, 4);
	refused(Refusal::ExperimentalLimit); done("explicit experimental 64KiB transfer limit");

	reset(); remove_pte(data); page_list_ea = data; page_list_pa = 0x43000;
	refused(Refusal::PageListWrite); done("writable page-list destination refused without dirty contract");
	reset(false); remove_pte(data); page_list_ea = data; page_list_pa = 0x43000;
	page_list_writable = false; r = run(context, services, pb, dce);
	assert(r.outcome == Outcome::Completed && first_source_byte == 0x7b && tlb.stats.hle_page_list == 1);
	done("readonly resident page-list source allowed");
	reset(); remove_pte(pb); page_list_ea = pb; page_list_pa = 0x40000;
	refused(Refusal::PageListWrite); done("page-list PB result write also refused");

	reset(); guest_tlb_add_aperture(&tlb, "test-owner", data, 4096);
	refused(Refusal::Aperture); done("translated host aperture never becomes flat buffer");
	reset(); context.state.msr = 0;
	// REAL identity records placed at their direct physical addresses.
	memcpy(ram + pb, ram + 0x40000, 54); memcpy(ram + dce, ram + 0x41000, 24);
	memcpy(ram + status, ram + 0x42000, 8);
	guest_tlb_add_aperture(&tlb, "real-owner", data, 4096);
	refused(Refusal::Aperture); done("REAL mode still rejects declared host aperture");
	reset(); context.state.msr = 0;
	memcpy(ram + pb, ram + 0x40000, 54); memcpy(ram + dce, ram + 0x41000, 24);
	memcpy(ram + status, ram + 0x42000, 8); put32(pb + kIoBuffer, 0x50000000);
	refused(Refusal::UnbackedPhysical); done("REAL unowned physical range refused");

	reset(); remove_pte(data); map(data, htab + 0x3000);
	refused(Refusal::UnbackedPhysical);
	done("writable buffer alias of mapping metadata rejected by physical owner");

	reset(); fail_cas = 2; r = refused(Refusal::ResolveFailed);
	assert(r.rc_updates == 1 && (be32(maps[0].pte) & 0x100) && !(be32(maps[1].pte) & 0x180));
	done("later CAS failure retains earlier R publication; no rollback claim");
	reset(); lose_lease_at = 2; refused(Refusal::ContextLost);
	done("lease loss before backend prevents I/O and result writes");
	reset(); baseline(); lose_lease_at = 3; r = run(context, services, pb, dce);
	assert(r.outcome == Outcome::ContextLostAfterIo && r.backend_called && io_calls == 1);
	assert(guest_get(pb + kIoActCount, 4) == 0x12345678 && guest_get(dce + kDcePosition, 4) == 0x200);
	assert(ram[0x43000] == 0xa5); done("post-I/O lease violation distinguished from no-I/O refusal");

	reset(); io_actual = 128; r = run(context, services, pb, dce);
	assert(r.outcome == Outcome::IoError && r.os_error == -19 && r.actual == 0);
	assert(guest_get(pb + kIoActCount, 4) == 0 && guest_get(dce + kDcePosition, 4) == 0x200);
	assert(ram[0x43000 + 127] == 0xa5 && ram[0x43000 + 128] == 0x7b);
	done("short read changes prefix but publishes legacy zero count, no position advance");
	reset(); guest_put(pb + kIoReqCount, 0, 4); guest_put(pb + kIoBuffer, 0xffffffff, 4);
	r = run(context, services, pb, dce);
	assert(r.outcome == Outcome::Completed && !r.backend_called && io_calls == 0);
	assert(guest_get(pb + kIoActCount, 4) == 0 && guest_get(dce + kDcePosition, 4) == 0x200);
	done("zero length needs no data pointer or backend invocation");

	reset(); guest_put(pb + kIoBuffer, pb, 4); r = run(context, services, pb, dce);
	assert(r.outcome == Outcome::Completed && r.request.drive_number == 7 && r.request.length == 512);
	assert(last_drive == 7 && last_length == 512 && guest_get(pb + kIoVRefNum, 2) == 0xa5a5);
	done("input/buffer overlap cannot change captured dispatch or census fields");
	reset(); guest_put(pb + kIoBuffer, dce, 4); r = run(context, services, pb, dce);
	assert(r.outcome == Outcome::Completed && guest_get(dce + kDcePosition, 4) == 0x400);
	done("buffer/result overlap uses captured old position");

	dce = 0x6018; reset(); remove_pte(dce); map(dce, 0x40000);
	guest_put(dce + kDcePosition, 0x200, 4);
	refused(Refusal::OutputOverlap); done("aliased count/position result words refused"); dce = 0x6000;

	reset(); guest_put(pb + kIoBuffer, 0x00200000, 4);
	context.state.bat[8] = 0x00200002; context.state.bat[9] = 0x00080001;
	refused(Refusal::Protection); done("readonly DBAT destination requires write permission");
	reset(false); guest_put(pb + kIoBuffer, 0x00200000, 4);
	context.state.bat[8] = 0x00200002; context.state.bat[9] = 0x00080001;
	ram[0x80000] = 0x39; r = run(context, services, pb, dce);
	assert(r.outcome == Outcome::Completed && first_source_byte == 0x39);
	done("readonly DBAT source reaches backend with mapped bytes");


	// Records may straddle noncontiguous physical pages: only data needs one host span.
	pb = 0x4fe0; dce = 0x6fee; reset();
	
	guest_put(pb + kIoBuffer, data, 4); guest_put(pb + kIoReqCount, 512, 4);
	guest_put(pb + kIoActCount, 0x12345678, 4); guest_put(pb + kIoPosMode, 0, 2);
	guest_put(dce + kDcePosition, 0x200, 4);
	r = run(context, services, pb, dce);
	assert(r.outcome == Outcome::Completed && guest_get(pb + kIoActCount, 4) == 512);
	assert(guest_get(dce + kDcePosition, 4) == 0x400);
	done("PB and DCE straddle noncontiguous physical record pages");
	io_calls = 0; remove_pte(pb + 4096); refused(Refusal::Nonresident);
	done("unavailable later PB record page prevents I/O and stores");
	pb = 0x4000; dce = 0x6fee; reset();
	guest_put(dce + kDcePosition, 0x200, 4); remove_pte(dce + 4096);
	refused(Refusal::Nonresident);
	done("unavailable later DCE result/read page prevents I/O and stores"); dce = 0x6000;

	reset(); protection(data, 0); context.state.msr |= 0x4000;
	context.state.sr[0] |= 0x20000000u; refused(Refusal::Protection);
	done("problem-state Kp PTE key denies PP0 destination");
	reset(false); baseline(); io_actual = 128; r = run(context, services, pb, dce);
	assert(r.outcome == Outcome::IoError && r.os_error == -20 && r.actual == 0);
	assert(guest_get(pb + kIoActCount, 4) == 0 && guest_get(dce + kDcePosition, 4) == 0x200);
	assert(memcmp(ram + 0x43000, before + 0x43000, 512) == 0 && first_source_byte == 0x7b);
	done("short write keeps guest source unchanged and publishes zero result count; media unmodeled");

	printf("PRIME-TRANSACTION: %u cases PASS; live CPU binding UNMEASURED\n", cases);
}
