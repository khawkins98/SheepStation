/*
 * test_vm_snapshot.cpp - Portable unit tests for versioned VM snapshot bundle
 *                        format, TLV state container, disk binding, atomic
 *                        publication, canonical round-trip equality, and APFS
 *                        clone/copy helpers.
 */

#include "vm_snapshot.h"
#include "machine_profile.h"
#include "device_state_codec.h"
#include "dev_ata.h"
#include "dev_awacs.h"
#include "dev_dbdma.h"
#include "event_sched.h"
#include "mmio_bus.h"
#include "newworld_machine.h"
#include "virt_clock.h"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace {

int g_passed = 0;

#define CHECK(cond)                                                               \
	do {                                                                          \
		if (!(cond)) {                                                            \
			std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
			std::exit(1);                                                         \
		}                                                                         \
	} while (0)

void RemoveTree(const std::string &path)
{
	struct stat st;
	if (::lstat(path.c_str(), &st) != 0)
		return;
	if (!S_ISDIR(st.st_mode)) {
		::chmod(path.c_str(), 0644);
		::unlink(path.c_str());
		return;
	}
	DIR *d = ::opendir(path.c_str());
	if (d) {
		struct dirent *ent = nullptr;
		while ((ent = ::readdir(d)) != nullptr) {
			if (std::strcmp(ent->d_name, ".") == 0 ||
			    std::strcmp(ent->d_name, "..") == 0)
				continue;
			RemoveTree(path + "/" + ent->d_name);
		}
		::closedir(d);
	}
	::rmdir(path.c_str());
}

struct TempDirGuard {
	std::string path;
	TempDirGuard()
	{
		char tmpl[] = "/tmp/ss-vm-snapshot-test-XXXXXX";
		char *res = ::mkdtemp(tmpl);
		CHECK(res != nullptr);
		path = res;
	}
	~TempDirGuard() { RemoveTree(path); }
};

void WriteBytesFile(const std::string &path, const std::vector<uint8_t> &data)
{
	int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
	CHECK(fd >= 0);
	size_t off = 0;
	while (off < data.size()) {
		ssize_t n = ::write(fd, data.data() + off, data.size() - off);
		CHECK(n > 0);
		off += static_cast<size_t>(n);
	}
	CHECK(::close(fd) == 0);
}

void FlipSingleByteInFile(const std::string &path, size_t offset)
{
	int fd = ::open(path.c_str(), O_RDWR);
	CHECK(fd >= 0);
	uint8_t b = 0;
	CHECK(::pread(fd, &b, 1, static_cast<off_t>(offset)) == 1);
	b ^= 0x01u;
	CHECK(::pwrite(fd, &b, 1, static_cast<off_t>(offset)) == 1);
	CHECK(::close(fd) == 0);
}

void TestSha256AndCrc32()
{
	using namespace vm_snapshot;

	// Official FIPS 180-4 SHA-256 vectors.
	CHECK(Sha256Hex("", 0) ==
	      "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
	CHECK(Sha256Hex(nullptr, 0) ==
	      "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
	CHECK(Sha256Hex("abc", 3) ==
	      "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

	// Multi-chunk streaming across 64-byte block boundaries (448-bit NIST vector).
	const std::string msg =
		"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
	{
		Sha256 h;
		h.Update(nullptr, 0);
		for (size_t i = 0; i < msg.size(); i += 7) {
			const size_t n = (i + 7 <= msg.size()) ? 7 : (msg.size() - i);
			h.Update(msg.data() + i, n);
			h.Update("", 0);
		}
		CHECK(h.FinalHex() ==
		      "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
	}

	// 896-bit NIST vector with odd-boundary chunking (1, 3, 5, 17, 63, 64...).
	const std::string msg896 =
		"abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmno"
		"ijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu";
	CHECK(Sha256Hex(msg896.data(), msg896.size()) ==
	      "cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1");
	{
		Sha256 h;
		static const size_t kSteps[] = {1u, 3u, 5u, 17u, 63u, 64u, 7u, 13u};
		size_t pos = 0;
		size_t step_idx = 0;
		while (pos < msg896.size()) {
			const size_t step = kSteps[step_idx % (sizeof(kSteps) / sizeof(kSteps[0]))];
			const size_t n = (pos + step <= msg896.size()) ? step : (msg896.size() - pos);
			h.Update(msg896.data() + pos, n);
			pos += n;
			++step_idx;
		}
		CHECK(h.FinalHex() ==
		      "cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1");
		h.Reset();
		h.Update("abc", 3u);
		CHECK(h.FinalHex() ==
		      "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
	}

	// Multi-MiB Sha256File (> 4 MiB I/O chunk size) must match Sha256Hex.
	{
		TempDirGuard tmp;
		const std::string big_path = tmp.path + "/multi-mib.bin";
		const size_t big_size = 5u * 1024u * 1024u + 12345u;
		std::vector<uint8_t> big_buf(big_size);
		for (size_t i = 0; i < big_size; ++i)
			big_buf[i] = static_cast<uint8_t>((i * 137u + (i >> 9) + 19u) & 0xffu);
		WriteBytesFile(big_path, big_buf);

		const std::string expected_hex = Sha256Hex(big_buf.data(), big_buf.size());
		std::string file_hex, err;
		uint64_t file_size = 0;
		CHECK(Sha256File(big_path, &file_hex, &file_size, &err));
		CHECK(file_size == big_size);
		CHECK(file_hex == expected_hex);
	}

	// IEEE 802.3 CRC-32 standard check value.
	CHECK(Crc32("123456789", 9) == 0xcbf43926u);

	++g_passed;
	std::printf("  PASS test_sha256_and_crc32\n");
}

void TestTlvRoundTripAndCorruption()
{
	using namespace vm_snapshot;

	// Build two payloads using ByteWriter.
	ByteWriter cpu_w;
	cpu_w.WriteU32LE(0x50310040u); // PC
	cpu_w.WriteU64LE(0x1122334455667788ULL);
	cpu_w.WriteString("g4-7450");

	ByteWriter dev_w;
	dev_w.WriteU8(0x7fu);
	dev_w.WriteU16LE(0xabcd);
	dev_w.WriteU32LE(0xdeadbeefu);

	// Order 1: CPU then DEVICES then CLOCKS.
	StateTlvWriter w1;
	std::string err;
	CHECK(w1.AddSection(SectionId::kCpuPpc, 1u, cpu_w.Bytes(), &err));
	CHECK(w1.AddSection(SectionId::kDevices, 2u, dev_w.Bytes(), &err));
	CHECK(w1.AddSection(SectionId::kClocks, 1u, std::vector<uint8_t>{1, 2, 3, 4}, &err));
	// Duplicate section ID must be refused.
	CHECK(!w1.AddSection(SectionId::kCpuPpc, 1u, cpu_w.Bytes(), &err));
	// schema_version == 0 must be refused.
	CHECK(!w1.AddSection(SectionId::kMmuState, 0u, std::vector<uint8_t>{0}, &err));

	std::vector<uint8_t> bytes1;
	CHECK(w1.Finalize(&bytes1, &err));

	// Order 2: reverse insertion order must produce byte-identical state.bin!
	StateTlvWriter w2;
	CHECK(w2.AddSection(SectionId::kDevices, 2u, dev_w.Bytes(), &err));
	CHECK(w2.AddSection(SectionId::kClocks, 1u, std::vector<uint8_t>{1, 2, 3, 4}, &err));
	CHECK(w2.AddSection(SectionId::kCpuPpc, 1u, cpu_w.Bytes(), &err));
	std::vector<uint8_t> bytes2;
	CHECK(w2.Finalize(&bytes2, &err));
	CHECK(bytes1 == bytes2);

	// Decode and verify exact payloads.
	StateTlvReader r;
	CHECK(r.Parse(bytes1, &err));
	CHECK(r.Sections().size() == 3u);
	const TlvSection *cpu_sec = r.FindSection(SectionId::kCpuPpc);
	CHECK(cpu_sec != nullptr && cpu_sec->schema_version == 1u);
	ByteReader cpu_r(cpu_sec->payload);
	uint32_t pc = 0;
	uint64_t reg = 0;
	std::string model;
	CHECK(cpu_r.ReadU32LE(&pc) && pc == 0x50310040u);
	CHECK(cpu_r.ReadU64LE(&reg) && reg == 0x1122334455667788ULL);
	CHECK(cpu_r.ReadString(&model) && model == "g4-7450");
	CHECK(cpu_r.AtEnd());
	uint8_t extra = 0;
	CHECK(!cpu_r.ReadU8(&extra));

	// Flip 1 bit in payload -> whole-file SHA-256 refuses.
	std::vector<uint8_t> bad_sha = bytes1;
	bad_sha[24 + 16] ^= 0x80u;
	CHECK(!r.Parse(bad_sha, &err));
	CHECK(err.find("SHA-256") != std::string::npos);

	// Flip 1 bit in payload AND recompute whole-file SHA-256 trailer -> per-section CRC32 refuses!
	std::vector<uint8_t> bad_crc = bytes1;
	bad_crc[24 + 16] ^= 0x01u;
	Sha256 h;
	h.Update(bad_crc.data(), bad_crc.size() - 32u);
	h.FinalRaw(bad_crc.data() + bad_crc.size() - 32u);
	CHECK(!r.Parse(bad_crc, &err));
	CHECK(err.find("CRC32") != std::string::npos);

	// Corrupt magic -> refuses.
	std::vector<uint8_t> bad_magic = bytes1;
	bad_magic[0] = 'X';
	CHECK(!r.Parse(bad_magic, &err));

	// Truncated buffer -> refuses.
	std::vector<uint8_t> truncated(bytes1.begin(), bytes1.begin() + 20);
	CHECK(!r.Parse(truncated, &err));

	// Crafted valid-SHA256 headers with huge/out-of-bounds section_count must
	// fail closed before reserving parsed vector memory.
	auto make_crafted_tlv = [](uint32_t section_count, size_t extra_body_bytes) {
		std::vector<uint8_t> buf(24u + extra_body_bytes + 32u, 0u);
		static const uint8_t kMagic[8] = {'S', 'S', 'V', 'M', 'S', 'T', '0', '1'};
		std::memcpy(buf.data(), kMagic, sizeof(kMagic));
		buf[8] = 1u; // kFormatVersion = 1
		buf[16] = static_cast<uint8_t>(section_count & 0xffu);
		buf[17] = static_cast<uint8_t>((section_count >> 8) & 0xffu);
		buf[18] = static_cast<uint8_t>((section_count >> 16) & 0xffu);
		buf[19] = static_cast<uint8_t>((section_count >> 24) & 0xffu);
		Sha256 sh;
		sh.Update(buf.data(), buf.size() - 32u);
		sh.FinalRaw(buf.data() + buf.size() - 32u);
		return buf;
	};
	CHECK(!r.Parse(make_crafted_tlv(0xffffffffu, 0u), &err));
	CHECK(err.find("section_count") != std::string::npos);
	CHECK(!r.Parse(make_crafted_tlv(9u, 9u * 16u), &err));
	CHECK(err.find("section_count") != std::string::npos);
	CHECK(!r.Parse(make_crafted_tlv(2u, 0u), &err));
	CHECK(err.find("section_count") != std::string::npos);

	// All 8 known sections in one state.bin still parse cleanly.
	StateTlvWriter w_all;
	const SectionId all_ids[8] = {
		SectionId::kCpuPpc, SectionId::kMmuState, SectionId::kNkPk, SectionId::kClocks,
		SectionId::kDevices, SectionId::kHleDrivers, SectionId::kStorageMeta, SectionId::kNativeNvram
	};
	for (size_t i = 0; i < 8u; ++i)
		CHECK(w_all.AddSection(all_ids[i], 1u, std::vector<uint8_t>{static_cast<uint8_t>(i)}, &err));
	std::vector<uint8_t> all_bytes;
	CHECK(w_all.Finalize(&all_bytes, &err));
	CHECK(r.Parse(all_bytes, &err));
	CHECK(r.Sections().size() == 8u);

	++g_passed;
	std::printf("  PASS test_tlv_roundtrip_and_corruption\n");
}

vm_snapshot::BundleWriteInput MakeSampleBundleInput(const std::string &disk_path,
                                                    const std::string &disk_sha,
                                                    uint64_t disk_size,
                                                    std::vector<uint8_t> &ram,
                                                    std::vector<uint8_t> &emu,
                                                    std::vector<uint8_t> &nvram,
                                                    std::vector<uint8_t> &vram)
{
	using namespace vm_snapshot;

	ram.resize(4u * 16384u); // 64 KiB (4 pages)
	for (size_t i = 0; i < ram.size(); ++i)
		ram[i] = static_cast<uint8_t>((i * 131u + 17u) & 0xffu);

	emu.resize(kEmuLowmemPayloadBytes);
	for (size_t i = 0; i < emu.size(); ++i)
		emu[i] = static_cast<uint8_t>((i * 73u + 5u) & 0xffu);

	nvram.resize(kNvramBytes);
	for (size_t i = 0; i < nvram.size(); ++i)
		nvram[i] = static_cast<uint8_t>((i * 29u + 3u) & 0xffu);

	vram.resize(16u * 1024u);
	for (size_t i = 0; i < vram.size(); ++i)
		vram[i] = static_cast<uint8_t>((i * 19u + 11u) & 0xffu);

	BundleWriteInput in;
	in.ram_data = ram.data();
	in.ram_size = ram.size();
	in.emu_lowmem_data = emu.data();
	in.emu_lowmem_size = emu.size();
	in.pad_emu_lowmem_to_page = true;
	in.nvram_data = nvram.data();
	in.nvram_size = nvram.size();
	in.vram_data = vram.data();
	in.vram_size = vram.size();

	SnapshotManifest &m = in.manifest_template;
	m.build_id = "git-481929fa-test";
	m.profile = "newworld-native-product-v0228";
	m.rom_digest_sha256 =
		"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
	m.rom_version = "v02.28";
	m.machine_form_factor = "desktop";
	m.ram_page_size = 16384u;
	m.ram_offset = 0u;

	m.ram_layout.vram.width = 1024u;
	m.ram_layout.vram.height = 768u;
	m.ram_layout.vram.depth = 32u;
	m.ram_layout.vram.bytes_per_row = 4096u;

	DiskDescriptor hd;
	hd.role = "hd0";
	hd.path = disk_path;
	hd.size_bytes = disk_size;
	hd.sha256 = disk_sha;
	hd.read_only = false;
	hd.mounted = true;
	m.disks.push_back(hd);

	m.clock_policy.mode = ClockPolicyMode::kFrozen;
	m.clock_policy.ticks_16a = 0x00012345u;
	m.clock_policy.mac_time_20c = 0xbc123456u;
	m.clock_policy.tb_raw = 0x0000112233445566ULL;

	m.network.mac_address = {{0x02u, 0x53u, 0x53u, 0x10u, 0x20u, 0x30u}};
	m.network.mode = "vde";

	in.state_sections.push_back(TlvSection(SectionId::kCpuPpc, 1u, {0x01, 0x02, 0x03, 0x04}));
	in.state_sections.push_back(TlvSection(SectionId::kMmuState, 1u, {0xaa, 0xbb}));
	in.state_sections.push_back(TlvSection(SectionId::kNkPk, 1u, {0x10, 0x20, 0x30}));
	in.state_sections.push_back(TlvSection(SectionId::kClocks, 1u, {0xde, 0xad}));
	in.state_sections.push_back(TlvSection(SectionId::kDevices, 1u, {0xbe, 0xef}));
	in.state_sections.push_back(TlvSection(SectionId::kHleDrivers, 1u, {0xca, 0xfe}));
	in.state_sections.push_back(TlvSection(SectionId::kStorageMeta, 1u, {0x42}));

	return in;
}

void TestBundleCompatAndRefusals()
{
	using namespace vm_snapshot;
	TempDirGuard tmp;

	// Create a real backing disk image on disk.
	const std::string disk_path = tmp.path + "/os922.dsk";
	std::vector<uint8_t> disk_bytes(32768u, 0x5au);
	disk_bytes[1234] = 0x99u;
	WriteBytesFile(disk_path, disk_bytes);

	std::string disk_sha, err;
	uint64_t disk_size = 0;
	CHECK(Sha256File(disk_path, &disk_sha, &disk_size, &err));
	CHECK(disk_size == disk_bytes.size());

	std::vector<uint8_t> ram, emu, nvram, vram;
	BundleWriteInput in = MakeSampleBundleInput(disk_path, disk_sha, disk_size,
	                                            ram, emu, nvram, vram);

	const std::string bundle_dir = tmp.path + "/golden-bundle";
	SnapshotManifest written;
	CHECK(VmSnapshotWriteBundle(bundle_dir, in, &written, &err));

	// Verify bundle integrity and manifest reload.
	SnapshotManifest loaded;
	std::vector<TlvSection> sections;
	CHECK(VmSnapshotVerifyBundleIntegrity(bundle_dir, &loaded, &sections, &err));
	CHECK(sections.size() == 7u);
	CHECK(loaded.snapshot_digest == written.snapshot_digest);
	CHECK(loaded.ram_layout.emu_lowmem.size_bytes == 16384u);
	CHECK(loaded.ram_layout.emu_lowmem.payload_bytes == kEmuLowmemPayloadBytes);

	// Exact runtime compat check (letting VmSnapshotVerifyCompat hash disk_path directly).
	RuntimeCompatExpectation rt;
	rt.build_id = written.build_id;
	rt.profile = written.profile;
	rt.rom_digest_sha256 = written.rom_digest_sha256;
	rt.rom_version = written.rom_version;
	rt.machine_form_factor = written.machine_form_factor;
	rt.ram_size_bytes = written.ram_size_bytes;
	rt.host_page_size = 16384u;
	DiskDescriptor rt_disk;
	rt_disk.role = "hd0";
	rt_disk.path = disk_path; // sha256 left empty -> hashed on disk!
	rt_disk.size_bytes = disk_size;
	rt_disk.read_only = false;
	rt_disk.mounted = true;
	rt.disks.push_back(rt_disk);

	CHECK(VmSnapshotVerifyCompat(loaded, rt, &err));

	// 1) Cross-build compat: different build_id passes by default when
	//    format_version + hardware/ROM/disk state match, fails when exact
	//    build_id matching is requested, and empty/wrong format_version fail closed.
	{
		RuntimeCompatExpectation cross = rt;
		cross.build_id = "git-different";
		CHECK(VmSnapshotVerifyCompat(loaded, cross, &err));

		RuntimeCompatExpectation strict = cross;
		strict.require_exact_build_id = true;
		CHECK(!VmSnapshotVerifyCompat(loaded, strict, &err));
		CHECK(err.find("build_id") != std::string::npos);

		SnapshotManifest empty_bid = loaded;
		empty_bid.build_id.clear();
		CHECK(!VmSnapshotVerifyCompat(empty_bid, rt, &err));
		CHECK(err.find("build_id") != std::string::npos);

		SnapshotManifest bad_fmt = loaded;
		bad_fmt.format_version = kFormatVersion + 1u;
		CHECK(!VmSnapshotVerifyCompat(bad_fmt, rt, &err));
		CHECK(err.find("format_version") != std::string::npos);
	}
	// 2) ROM digest mismatch refused.
	{
		RuntimeCompatExpectation bad = rt;
		bad.rom_digest_sha256[0] = 'f';
		CHECK(!VmSnapshotVerifyCompat(loaded, bad, &err));
		CHECK(err.find("rom_digest_sha256") != std::string::npos);
	}
	// 3) Profile mismatch refused.
	{
		RuntimeCompatExpectation bad = rt;
		bad.profile = "oldworld-86";
		CHECK(!VmSnapshotVerifyCompat(loaded, bad, &err));
		CHECK(err.find("profile") != std::string::npos);
	}
	// 4) Machine form factor mismatch refused.
	{
		RuntimeCompatExpectation bad = rt;
		bad.machine_form_factor = "laptop";
		CHECK(!VmSnapshotVerifyCompat(loaded, bad, &err));
		CHECK(err.find("machine_form_factor") != std::string::npos);
	}
	// 5) RAM size mismatch refused.
	{
		RuntimeCompatExpectation bad = rt;
		bad.ram_size_bytes = written.ram_size_bytes * 2u;
		CHECK(!VmSnapshotVerifyCompat(loaded, bad, &err));
		CHECK(err.find("ram_size_bytes") != std::string::npos);
	}
	// 6) Same-size modified disk MUST be refused!
	FlipSingleByteInFile(disk_path, 4096u);
	CHECK(!VmSnapshotVerifyCompat(loaded, rt, &err));
	CHECK(err.find("sha256 mismatch") != std::string::npos);

	// 7) Corrupting 1 byte in ram.bin -> integrity check refuses.
	FlipSingleByteInFile(bundle_dir + "/ram.bin", 100u);
	CHECK(!VmSnapshotVerifyBundleIntegrity(bundle_dir, nullptr, nullptr, &err));
	CHECK(err.find("ram.bin") != std::string::npos);
	FlipSingleByteInFile(bundle_dir + "/ram.bin", 100u); // restore
	CHECK(VmSnapshotVerifyBundleIntegrity(bundle_dir, nullptr, nullptr, &err));

	// 8) Corrupting 1 byte in state.bin -> integrity check refuses.
	FlipSingleByteInFile(bundle_dir + "/state.bin", 30u);
	CHECK(!VmSnapshotVerifyBundleIntegrity(bundle_dir, nullptr, nullptr, &err));

	++g_passed;
	std::printf("  PASS test_bundle_compat_and_refusals\n");
}

void TestCanonicalSaveRestoreSaveEquality()
{
	using namespace vm_snapshot;
	TempDirGuard tmp;

	const std::string disk_a = tmp.path + "/template-hd0.dsk";
	const std::string disk_b = tmp.path + "/instance-hd0.dsk";
	std::vector<uint8_t> disk_bytes(16384u, 0x33u);
	WriteBytesFile(disk_a, disk_bytes);
	WriteBytesFile(disk_b, disk_bytes);

	std::string disk_sha, err;
	uint64_t disk_size = 0;
	CHECK(Sha256File(disk_a, &disk_sha, &disk_size, &err));

	std::vector<uint8_t> ram, emu, nvram, vram;
	BundleWriteInput in_a = MakeSampleBundleInput(disk_a, disk_sha, disk_size,
	                                              ram, emu, nvram, vram);
	in_a.manifest_template.snapshot_uuid = "11111111-1111-4111-8111-111111111111";
	in_a.manifest_template.created_unix_ms = 1700000000001ULL;

	const std::string dir_a = tmp.path + "/snap-a";
	SnapshotManifest ma;
	CHECK(VmSnapshotWriteBundle(dir_a, in_a, &ma, &err));

	// Simulate restore -> re-save into snap-b with different envelope metadata,
	// reversed TLV insertion order, and cloned disk path.
	SnapshotManifest restored_m;
	std::vector<TlvSection> restored_sections;
	CHECK(VmSnapshotVerifyBundleIntegrity(dir_a, &restored_m, &restored_sections, &err));

	BundleWriteInput in_b = MakeSampleBundleInput(disk_b, disk_sha, disk_size,
	                                              ram, emu, nvram, vram);
	in_b.manifest_template.snapshot_uuid = "22222222-2222-4222-8222-222222222222";
	in_b.manifest_template.created_unix_ms = 1799999999999ULL;
	in_b.state_sections.assign(restored_sections.rbegin(), restored_sections.rend());

	const std::string dir_b = tmp.path + "/snap-b";
	SnapshotManifest mb;
	CHECK(VmSnapshotWriteBundle(dir_b, in_b, &mb, &err));

	// Envelope differs, canonical digest & payload files match!
	CHECK(ma.snapshot_uuid != mb.snapshot_uuid);
	CHECK(ma.created_unix_ms != mb.created_unix_ms);
	CHECK(ma.snapshot_digest == mb.snapshot_digest);
	CHECK(VmSnapshotBundlesCanonicallyEqual(dir_a, dir_b, &err));

	// Cloned disk at new path still passes compatibility against Bundle A.
	RuntimeCompatExpectation rt;
	rt.build_id = ma.build_id;
	rt.profile = ma.profile;
	rt.rom_digest_sha256 = ma.rom_digest_sha256;
	rt.rom_version = ma.rom_version;
	rt.machine_form_factor = ma.machine_form_factor;
	rt.ram_size_bytes = ma.ram_size_bytes;
	rt.host_page_size = 16384u;
	DiskDescriptor rd;
	rd.role = "hd0";
	rd.path = disk_b;
	rd.read_only = false;
	rd.mounted = true;
	rt.disks.push_back(rd);
	CHECK(VmSnapshotVerifyCompat(ma, rt, &err));

	// Mutating 1 byte of RAM in snap-c must break canonical equality.
	BundleWriteInput in_c = MakeSampleBundleInput(disk_b, disk_sha, disk_size,
	                                              ram, emu, nvram, vram);
	ram[0x4000] ^= 0xffu;
	in_c.ram_data = ram.data();
	const std::string dir_c = tmp.path + "/snap-c";
	CHECK(VmSnapshotWriteBundle(dir_c, in_c, nullptr, &err));
	CHECK(!VmSnapshotBundlesCanonicallyEqual(dir_a, dir_c, &err));

	++g_passed;
	std::printf("  PASS test_canonical_save_restore_save_equality\n");
}

void TestAtomicPublishAndCleanup()
{
	using namespace vm_snapshot;
	TempDirGuard tmp;

	const std::string stage1 = tmp.path + "/stage1";
	const std::string final_dir = tmp.path + "/published";
	CHECK(::mkdir(stage1.c_str(), 0755) == 0);
	WriteBytesFile(stage1 + "/marker.bin", {1, 2, 3, 4});

	std::string err;
	CHECK(VmSnapshotPublishAtomic(stage1, final_dir, &err));

	struct stat st;
	CHECK(::lstat(stage1.c_str(), &st) != 0 && errno == ENOENT);
	CHECK(::lstat((final_dir + "/marker.bin").c_str(), &st) == 0);

	// Second publish to the same existing final_dir MUST fail closed AND clean up stage2.
	const std::string stage2 = tmp.path + "/stage2";
	CHECK(::mkdir(stage2.c_str(), 0755) == 0);
	WriteBytesFile(stage2 + "/marker.bin", {9, 9, 9, 9});
	CHECK(!VmSnapshotPublishAtomic(stage2, final_dir, &err));
	CHECK(::lstat(stage2.c_str(), &st) != 0 && errno == ENOENT);
	// Original published bundle remains intact.
	CHECK(::lstat((final_dir + "/marker.bin").c_str(), &st) == 0);

	++g_passed;
	std::printf("  PASS test_atomic_publish_and_cleanup\n");
}

void TestCloneDiskOrCopy()
{
	using namespace vm_snapshot;
	TempDirGuard tmp;

	const std::string src = tmp.path + "/golden-template.dsk";
	const std::string dst = tmp.path + "/instance-clone.dsk";
	std::vector<uint8_t> orig(128u * 1024u);
	for (size_t i = 0; i < orig.size(); ++i)
		orig[i] = static_cast<uint8_t>((i * 41u + 7u) & 0xffu);
	WriteBytesFile(src, orig);
	// Lock template read-only like an immutable golden template.
	CHECK(::chmod(src.c_str(), 0444) == 0);

	std::string orig_sha, err;
	uint64_t orig_size = 0;
	CHECK(Sha256File(src, &orig_sha, &orig_size, &err));

	struct stat st_src_before;
	CHECK(::lstat(src.c_str(), &st_src_before) == 0);

	CloneMethod method = CloneMethod::kNone;
	CHECK(VmSnapshotCloneDiskOrCopy(src, dst, &method, &err));
	CHECK(method == CloneMethod::kApfsClonefile || method == CloneMethod::kByteCopy);

	std::string dst_sha;
	uint64_t dst_size = 0;
	CHECK(Sha256File(dst, &dst_sha, &dst_size, &err));
	CHECK(dst_size == orig_size && dst_sha == orig_sha);

	// Distinct inode (not a hard link) and owner-only writable mode (0600).
	struct stat st_dst;
	CHECK(::lstat(dst.c_str(), &st_dst) == 0);
	CHECK(st_dst.st_ino != st_src_before.st_ino);
	CHECK((st_dst.st_mode & 0777u) == 0600u);

	// Cloning a group/world-readable source must still yield 0600 on dst.
	const std::string src_wide = tmp.path + "/wide-src.dsk";
	const std::string dst_narrow = tmp.path + "/narrow-dst.dsk";
	WriteBytesFile(src_wide, orig);
	CHECK(::chmod(src_wide.c_str(), 0644) == 0);
	CHECK(VmSnapshotCloneDiskOrCopy(src_wide, dst_narrow, nullptr, &err));
	struct stat st_narrow = {};
	CHECK(::lstat(dst_narrow.c_str(), &st_narrow) == 0);
	CHECK((st_narrow.st_mode & 0777u) == 0600u);

	// Mutating the clone MUST NOT alter the read-only template!
	FlipSingleByteInFile(dst, 65536u);
	std::string src_sha_after, dst_sha_after;
	CHECK(Sha256File(src, &src_sha_after, nullptr, &err));
	CHECK(Sha256File(dst, &dst_sha_after, nullptr, &err));
	CHECK(src_sha_after == orig_sha);
	CHECK(dst_sha_after != orig_sha);

	// Source template permissions must stay read-only (0444).
	struct stat st_src_after;
	CHECK(::lstat(src.c_str(), &st_src_after) == 0);
	CHECK((st_src_after.st_mode & 0777u) == 0444u);

	// Refuses to overwrite existing destination.
	CloneMethod refuse_method = CloneMethod::kNone;
	CHECK(!VmSnapshotCloneDiskOrCopy(src, dst, &refuse_method, &err));
	CHECK(refuse_method == CloneMethod::kNone);

	++g_passed;
	std::printf("  PASS test_clone_disk_or_copy (method=%s)\n",
	            method == CloneMethod::kApfsClonefile ? "apfs-clonefile" :
	            (method == CloneMethod::kByteCopy ? "byte-copy" : "none"));
}

void TestBundledDiskClonesAndCompat()
{
	using namespace vm_snapshot;
	TempDirGuard tmp;

	const std::string src_ata0 = tmp.path + "/live-ata0.dsk";
	const std::string src_cd = tmp.path + "/installer.iso";
	std::vector<uint8_t> ata_bytes(65536u, 0xa5u);
	ata_bytes[4096] = 0x42u;
	WriteBytesFile(src_ata0, ata_bytes);

	std::vector<uint8_t> cd_bytes(32768u, 0x7eu);
	cd_bytes[2048] = 0x19u;
	WriteBytesFile(src_cd, cd_bytes);

	std::string cd_sha, ata_sha, err;
	uint64_t cd_size = 0, ata_size = 0;
	CHECK(Sha256File(src_cd, &cd_sha, &cd_size, &err));
	CHECK(Sha256File(src_ata0, &ata_sha, &ata_size, &err));

	std::vector<uint8_t> ram, emu, nvram, vram;
	BundleWriteInput in = MakeSampleBundleInput(src_cd, cd_sha, cd_size,
	                                            ram, emu, nvram, vram);
	// Replace manifest_template.disks with only the read-only CD; supply writable
	// ata0 via disk_clones so VmSnapshotWriteBundle clones it into disks/ata0.img.
	in.manifest_template.disks.clear();
	DiskDescriptor cd_desc;
	cd_desc.role = "atapi0";
	cd_desc.path = src_cd;
	cd_desc.size_bytes = cd_size;
	cd_desc.sha256 = cd_sha;
	cd_desc.read_only = true;
	cd_desc.mounted = true;
	in.manifest_template.disks.push_back(cd_desc);

	DiskCloneSpec clone_spec;
	clone_spec.src_host_path = src_ata0;
	clone_spec.bundle_rel_path = "disks/ata0.img";
	clone_spec.role = "ata0";
	clone_spec.read_only = false;
	clone_spec.mounted = true;
	in.disk_clones.push_back(clone_spec);

	const std::string bundle_dir = tmp.path + "/bundled-snap";
	SnapshotManifest written;
	CHECK(VmSnapshotWriteBundle(bundle_dir, in, &written, &err));
	CHECK(written.disks.size() == 2u);

	// Verify bundled disks/ata0.img exists, matches hash, and is independent of live src.
	const std::string bundled_ata = bundle_dir + "/disks/ata0.img";
	struct stat st;
	CHECK(::lstat(bundled_ata.c_str(), &st) == 0 && S_ISREG(st.st_mode));
	std::string bundled_sha;
	uint64_t bundled_size = 0;
	CHECK(Sha256File(bundled_ata, &bundled_sha, &bundled_size, &err));
	CHECK(bundled_size == ata_size && bundled_sha == ata_sha);

	// Mutating the original live disk must NOT affect the bundled snapshot disk!
	FlipSingleByteInFile(src_ata0, 12345u);
	CHECK(VmSnapshotVerifyBundleIntegrity(bundle_dir, nullptr, nullptr, &err));

	// Compat check against a cloned working disk passes.
	const std::string working_ata = tmp.path + "/working-clone-ata0.img";
	CHECK(VmSnapshotCloneDiskOrCopy(bundled_ata, working_ata, nullptr, &err));

	RuntimeCompatExpectation rt;
	rt.build_id = written.build_id;
	rt.profile = written.profile;
	rt.rom_digest_sha256 = written.rom_digest_sha256;
	rt.rom_version = written.rom_version;
	rt.machine_form_factor = written.machine_form_factor;
	rt.ram_size_bytes = written.ram_size_bytes;
	rt.host_page_size = 16384u;

	DiskDescriptor rt_cd = cd_desc;
	rt_cd.sha256.clear();
	rt.disks.push_back(rt_cd);

	DiskDescriptor rt_ata;
	rt_ata.role = "ata0";
	rt_ata.path = working_ata;
	rt_ata.read_only = false;
	rt_ata.mounted = true;
	rt.disks.push_back(rt_ata);

	CHECK(VmSnapshotVerifyCompat(written, rt, &err));

	// Mutating working_ata (same size!) must be refused by VmSnapshotVerifyCompat.
	FlipSingleByteInFile(working_ata, 8192u);
	CHECK(!VmSnapshotVerifyCompat(written, rt, &err));
	CHECK(err.find("sha256 mismatch") != std::string::npos);

	// Bundled golden disk image must be owner-only read-only (0400) at rest,
	// bundle/disks directories must be 0700, and bundle files must be 0600.
	struct stat st_dir = {};
	CHECK(::lstat(bundle_dir.c_str(), &st_dir) == 0 && S_ISDIR(st_dir.st_mode));
	CHECK((st_dir.st_mode & 0777u) == 0700u);
	struct stat st_disks_dir = {};
	CHECK(::lstat((bundle_dir + "/disks").c_str(), &st_disks_dir) == 0 && S_ISDIR(st_disks_dir.st_mode));
	CHECK((st_disks_dir.st_mode & 0777u) == 0700u);
	const char *const kBundleFiles[] = {
		"ram.bin", "emu_lowmem.bin", "nvram.bin", "state.bin", "manifest.json"
	};
	for (size_t i = 0; i < sizeof(kBundleFiles) / sizeof(kBundleFiles[0]); ++i) {
		struct stat st_file = {};
		CHECK(::lstat((bundle_dir + "/" + kBundleFiles[i]).c_str(), &st_file) == 0);
		CHECK((st_file.st_mode & 0777u) == 0600u);
	}
	struct stat st_bundled = {};
	CHECK(::stat(bundled_ata.c_str(), &st_bundled) == 0);
	CHECK((st_bundled.st_mode & 0777u) == 0400u);

	// Tampering with ram.bin, state.bin, or manifest.json must STILL be caught
	// even when verify_bundled_disks=false.
	FlipSingleByteInFile(bundle_dir + "/ram.bin", 64u);
	CHECK(!VmSnapshotVerifyBundleIntegrity(bundle_dir, nullptr, nullptr, &err, false));
	CHECK(err.find("ram.bin") != std::string::npos);
	FlipSingleByteInFile(bundle_dir + "/ram.bin", 64u);

	FlipSingleByteInFile(bundle_dir + "/state.bin", 30u);
	CHECK(!VmSnapshotVerifyBundleIntegrity(bundle_dir, nullptr, nullptr, &err, false));
	FlipSingleByteInFile(bundle_dir + "/state.bin", 30u);

	{
		const std::string manifest_path = bundle_dir + "/manifest.json";
		int mfd = ::open(manifest_path.c_str(), O_RDONLY);
		CHECK(mfd >= 0);
		struct stat mst = {};
		CHECK(::fstat(mfd, &mst) == 0 && mst.st_size > 0);
		std::vector<uint8_t> orig_manifest(static_cast<size_t>(mst.st_size));
		CHECK(::read(mfd, orig_manifest.data(), orig_manifest.size()) == mst.st_size);
		::close(mfd);

		std::string tampered(reinterpret_cast<const char *>(orig_manifest.data()), orig_manifest.size());
		const size_t pos = tampered.find(written.profile);
		CHECK(pos != std::string::npos);
		tampered[pos] = (tampered[pos] == 'n') ? 'x' : 'n';
		WriteBytesFile(manifest_path, std::vector<uint8_t>(tampered.begin(), tampered.end()));
		CHECK(!VmSnapshotVerifyBundleIntegrity(bundle_dir, nullptr, nullptr, &err, false));
		CHECK(err.find("snapshot_digest") != std::string::npos);

		WriteBytesFile(manifest_path, orig_manifest);
	}

	// Tampering with bundled disks/ata0.img: skipped when verify_bundled_disks=false,
	// refused when verify_bundled_disks=true (the default).
	CHECK(::chmod(bundled_ata.c_str(), 0644) == 0);
	FlipSingleByteInFile(bundled_ata, 16u);
	CHECK(VmSnapshotVerifyBundleIntegrity(bundle_dir, nullptr, nullptr, &err, false));
	CHECK(!VmSnapshotVerifyBundleIntegrity(bundle_dir, nullptr, nullptr, &err));
	CHECK(err.find("sha256 mismatch") != std::string::npos);

	++g_passed;
	std::printf("  PASS test_bundled_disk_clones_and_compat\n");
}

void TestParallelMultiDiskCompat()
{
	using namespace vm_snapshot;
	TempDirGuard tmp;

	struct DiskSpec {
		const char *role;
		const char *filename;
		bool read_only;
		size_t size;
		uint8_t fill;
	};
	static const DiskSpec kSpecs[5] = {
		{"ata0", "ata0.dsk", false, 64u * 1024u, 0x11u},
		{"ata1", "ata1.dsk", false, 48u * 1024u, 0x22u},
		{"atapi0", "cd0.iso", true, 32u * 1024u, 0x33u},
		{"usb_msd0", "usb0.dsk", false, 40u * 1024u, 0x44u},
		{"hle_disk_0", "hle0.dsk", true, 24u * 1024u, 0x55u},
	};

	std::vector<std::string> host_paths;
	for (size_t i = 0; i < 5u; ++i) {
		const std::string p = tmp.path + "/" + kSpecs[i].filename;
		std::vector<uint8_t> bytes(kSpecs[i].size, kSpecs[i].fill);
		bytes[1024u + i * 17u] ^= 0xaau;
		WriteBytesFile(p, bytes);
		host_paths.push_back(p);
	}

	std::vector<uint8_t> ram, emu, nvram, vram;
	BundleWriteInput in = MakeSampleBundleInput(host_paths[0], std::string(64u, '0'), 0,
	                                            ram, emu, nvram, vram);
	in.manifest_template.disks.clear();
	for (size_t i = 0; i < 5u; ++i) {
		DiskCloneSpec spec;
		spec.role = kSpecs[i].role;
		spec.src_host_path = host_paths[i];
		spec.read_only = kSpecs[i].read_only;
		spec.mounted = true;
		if (!kSpecs[i].read_only)
			spec.bundle_rel_path = std::string("disks/") + kSpecs[i].role + ".img";
		in.disk_clones.push_back(spec);
	}

	const std::string bundle_dir = tmp.path + "/multi-disk-snap";
	SnapshotManifest written;
	std::string err;
	CHECK(VmSnapshotWriteBundle(bundle_dir, in, &written, &err));
	CHECK(written.disks.size() == 5u);

	SnapshotManifest verified;
	CHECK(VmSnapshotVerifyBundleIntegrity(bundle_dir, &verified, nullptr, &err));
	CHECK(verified.snapshot_digest == written.snapshot_digest);

	RuntimeCompatExpectation rt;
	rt.build_id = written.build_id;
	rt.profile = written.profile;
	rt.rom_digest_sha256 = written.rom_digest_sha256;
	rt.rom_version = written.rom_version;
	rt.machine_form_factor = written.machine_form_factor;
	rt.ram_size_bytes = written.ram_size_bytes;
	rt.host_page_size = written.ram_page_size;
	for (size_t i = 0; i < 5u; ++i) {
		DiskDescriptor dd;
		dd.role = kSpecs[i].role;
		dd.path = host_paths[i];
		dd.read_only = kSpecs[i].read_only;
		dd.mounted = true;
		// Leave dd.sha256 empty to exercise parallel Sha256File in VmSnapshotVerifyCompat.
		rt.disks.push_back(dd);
	}
	CHECK(VmSnapshotVerifyCompat(written, rt, &err));

	// #169: a Work Disk (hle_disk_0) the snapshot holds and the runtime lacks is
	// refused BY NAME, not as a bare count the user cannot act on.
	{
		RuntimeCompatExpectation without_work = rt;
		without_work.disks.pop_back();
		CHECK(!VmSnapshotVerifyCompat(written, without_work, &err));
		CHECK(err.find("missing runtime disk for snapshot role 'hle_disk_0'") != std::string::npos);
		CHECK(err.find("disk count mismatch") == std::string::npos);

		// A runtime disk the snapshot never saw is still refused by the count.
		RuntimeCompatExpectation extra = rt;
		DiskDescriptor stray = rt.disks[4];
		stray.role = "hle_disk_1";
		extra.disks.push_back(stray);
		CHECK(!VmSnapshotVerifyCompat(written, extra, &err));
		CHECK(err.find("disk count mismatch: snapshot=5 runtime=6") != std::string::npos);

		// The per-disk flags and size are refused by name too.  `mounted` matters
		// to #169: the restore asserts it from host media before the bind.
		RuntimeCompatExpectation flags = rt;
		flags.disks[4].mounted = false;
		CHECK(!VmSnapshotVerifyCompat(written, flags, &err));
		CHECK(err.find("disk 'hle_disk_0' mounted flag mismatch") != std::string::npos);
		flags = rt;
		flags.disks[4].read_only = false;
		CHECK(!VmSnapshotVerifyCompat(written, flags, &err));
		CHECK(err.find("disk 'hle_disk_0' read_only flag mismatch") != std::string::npos);
		{
			const std::string resized = tmp.path + "/hle0-resized.dsk";
			WriteBytesFile(resized, std::vector<uint8_t>(kSpecs[4].size + 512u, kSpecs[4].fill));
			flags = rt;
			flags.disks[4].path = resized;
			CHECK(!VmSnapshotVerifyCompat(written, flags, &err));
			CHECK(err.find("disk 'hle_disk_0' size mismatch") != std::string::npos);
		}
		// A changed Work Disk is refused by name; flipping the byte back restores it.
		FlipSingleByteInFile(host_paths[4], 4321u);
		CHECK(!VmSnapshotVerifyCompat(written, rt, &err));
		CHECK(err.find("'hle_disk_0' sha256 mismatch") != std::string::npos);
		FlipSingleByteInFile(host_paths[4], 4321u);
		CHECK(VmSnapshotVerifyCompat(written, rt, &err));
	}

	// Tamper 1 byte in disk 3 (usb_msd0) -> parallel compat check must refuse!
	FlipSingleByteInFile(host_paths[3], 12345u);
	CHECK(!VmSnapshotVerifyCompat(written, rt, &err));
	CHECK(err.find("usb_msd0") != std::string::npos);
	CHECK(err.find("sha256 mismatch") != std::string::npos);

	++g_passed;
	std::printf("  PASS test_parallel_multi_disk_compat\n");
}

static void TestRedTeamCompatAndFilenameRefusals()
{
	using namespace vm_snapshot;
	TempDirGuard tmp;
	const std::string bundle_dir = tmp.path + "/bundle";
	const std::string iso_path = tmp.path + "/cd.iso";
	std::vector<uint8_t> iso_bytes(4096u, 0x3Cu);
	WriteBytesFile(iso_path, iso_bytes);

	std::string cd_sha, err;
	uint64_t cd_size = 0;
	CHECK(Sha256File(iso_path, &cd_sha, &cd_size, &err));

	std::vector<uint8_t> ram, emu, nvram, vram;
	BundleWriteInput in = MakeSampleBundleInput(iso_path, cd_sha, cd_size,
	                                            ram, emu, nvram, vram);
	in.manifest_template.pvr = 0x000c0000u;
	in.manifest_template.ram_offset = 0x00000000u;
	in.manifest_template.network.mode = "slirp";

	SnapshotManifest written;
	CHECK(VmSnapshotWriteBundle(bundle_dir, in, &written, &err));

	RuntimeCompatExpectation rt;
	rt.build_id = written.build_id;
	rt.profile = written.profile;
	rt.rom_digest_sha256 = written.rom_digest_sha256;
	rt.rom_version = written.rom_version;
	rt.machine_form_factor = written.machine_form_factor;
	rt.pvr = 0x000c0000u;
	rt.ram_size_bytes = written.ram_size_bytes;
	rt.ram_offset = 0x00000000u;
	rt.check_ram_offset = true;
	rt.host_page_size = written.ram_page_size;
	rt.network_mode = "slirp";
	DiskDescriptor cd = written.disks[0];
	cd.sha256.clear();
	rt.disks.push_back(cd);
	CHECK(VmSnapshotVerifyCompat(written, rt, &err));

	// PVR mismatch (e.g. G4 snapshot on G3 host) must refuse fail-closed.
	rt.pvr = 0x00080000u;
	CHECK(!VmSnapshotVerifyCompat(written, rt, &err));
	CHECK(err.find("PVR") != std::string::npos);
	rt.pvr = 0x000c0000u;

	// RAM offset mismatch must refuse fail-closed.
	rt.ram_offset = 0x10000000u;
	CHECK(!VmSnapshotVerifyCompat(written, rt, &err));
	CHECK(err.find("ram_offset") != std::string::npos);
	rt.ram_offset = 0x00000000u;

	// network.mode mismatch must refuse fail-closed.
	rt.network_mode = "vde";
	CHECK(!VmSnapshotVerifyCompat(written, rt, &err));
	CHECK(err.find("network.mode") != std::string::npos);
	rt.network_mode = "slirp";

	// Non-canonical ram.filename (even with valid recomputed digest) must refuse.
	const std::string evil_bundle = tmp.path + "/evil";
	CHECK(::mkdir(evil_bundle.c_str(), 0755) == 0);
	const std::string evil_alt = evil_bundle + "/alt.bin";
	WriteBytesFile(evil_alt, ram);
	WriteBytesFile(evil_bundle + "/ram.bin", std::vector<uint8_t>(ram.size(), 0x99u));
	SnapshotManifest evil_m = written;
	evil_m.ram_layout.ram.filename = "alt.bin";
	evil_m.snapshot_digest = ComputeCanonicalSnapshotDigest(evil_m);
	std::string evil_json;
	CHECK(SerializeManifestJson(evil_m, &evil_json, &err));
	CHECK(::link((bundle_dir + "/emu_lowmem.bin").c_str(), (evil_bundle + "/emu_lowmem.bin").c_str()) == 0);
	CHECK(::link((bundle_dir + "/nvram.bin").c_str(), (evil_bundle + "/nvram.bin").c_str()) == 0);
	CHECK(::link((bundle_dir + "/vram.bin").c_str(), (evil_bundle + "/vram.bin").c_str()) == 0);
	CHECK(::link((bundle_dir + "/state.bin").c_str(), (evil_bundle + "/state.bin").c_str()) == 0);
	WriteBytesFile(evil_bundle + "/manifest.json",
	               std::vector<uint8_t>(evil_json.begin(), evil_json.end()));
	CHECK(!VmSnapshotVerifyBundleIntegrity(evil_bundle, nullptr, nullptr, &err));
	CHECK(err.find("non-canonical region filename") != std::string::npos);

	++g_passed;
	std::printf("  PASS test_red_team_compat_and_filename_refusals\n");
}

static int StubDbdmaMem(void *, uint32_t, void *buf, size_t len, int write)
{
	if (!write && buf && len)
		memset(buf, 0, len);
	return 0;
}
static uint64_t StubNowNs(void *) { return 1000000000ull; }
static uint64_t StubViaTicks(void *) { return 783360ull; }
static uint32_t StubMacSec(void *) { return 3800000000u; }
static bool StubLockedCall(uint32_t, void (*fn)(void *), void *opaque)
{
	fn(opaque);
	return true;
}

void TestAtaOverlayV1RestoreDisarmsAndV2Mismatch()
{
	TempDirGuard tmp;
	const std::string disk_path = tmp.path + "/disk.img";
	const unsigned kSectors = 160u;
	std::vector<uint8_t> raw_disk(kSectors * ATA_SECTOR_SIZE, 0x11u);
	raw_disk[0] = 0x45u;
	raw_disk[1] = 0x52u;
	raw_disk[2 * ATA_SECTOR_SIZE] = 0x50u;
	raw_disk[64 * ATA_SECTOR_SIZE] = 0x22u;
	WriteBytesFile(disk_path, raw_disk);

	// 1. Capture an "ATA0" v1 snapshot from a device with no overlay active.
	DeviceStateWriter w_v1;
	{
		AtaBackend be_raw = {};
		CHECK(AtaBackendOpenFile(disk_path.c_str(), &be_raw) == 0);
		CHECK(!AtaBackendOverlayActive(&be_raw));
		AtaDevice dev_raw = {};
		AtaReset(&dev_raw, 0xf301f000u, &be_raw);
		CHECK(dev_raw.SaveState(w_v1));
		CHECK(w_v1.Size() >= 5u && w_v1.Bytes()[4] == 1u);
		AtaBackendCloseFile(&be_raw);
	}

	// 2. Restore that v1 snapshot onto a device whose backend initially armed
	//    an overlay (simulating a newer build's auto-armed ATA overlay).
	std::vector<uint8_t> overlay_a(80u * ATA_SECTOR_SIZE, 0xA5u);
	overlay_a[0] = 0x99u;
	overlay_a[2 * ATA_SECTOR_SIZE] = 0x88u;
	overlay_a[64 * ATA_SECTOR_SIZE] = 0x77u;

	AtaBackend be_armed = {};
	CHECK(AtaBackendOpenFile(disk_path.c_str(), &be_armed) == 0);
	CHECK(AtaBackendArmTestOverlay(&be_armed, overlay_a.data(), 80u));
	CHECK(AtaBackendOverlayActive(&be_armed));

	uint8_t sector[ATA_SECTOR_SIZE] = {};
	CHECK(be_armed.read_sector(be_armed.opaque, 64u, sector) == 0);
	CHECK(sector[0] == 0x77u);

	AtaDevice dev_armed = {};
	AtaReset(&dev_armed, 0xf301f000u, &be_armed);
	{
		DeviceStateReader r_v1(w_v1.Data());
		CHECK(dev_armed.LoadState(r_v1));
		CHECK(r_v1.ExpectEOF());
	}
	// Overlay must be disarmed so guest sees raw on-disk sectors matching its
	// already-loaded in-RAM driver, and re-saving emits v1 again.
	CHECK(!AtaBackendOverlayActive(&dev_armed.backend));
	CHECK(dev_armed.backend.read_sector(dev_armed.backend.opaque, 0u, sector) == 0);
	CHECK(sector[0] == 0x45u && sector[1] == 0x52u);
	CHECK(dev_armed.backend.read_sector(dev_armed.backend.opaque, 64u, sector) == 0);
	CHECK(sector[0] == 0x22u);

	DeviceStateWriter w_resaved;
	CHECK(dev_armed.SaveState(w_resaved));
	CHECK(w_resaved.Size() >= 5u && w_resaved.Bytes()[4] == 1u);

	// 3. v2 overlay checks: exact digest succeeds; absent or mismatched digest refuses.
	CHECK(AtaBackendArmTestOverlay(&dev_armed.backend, overlay_a.data(), 80u));
	CHECK(AtaBackendOverlayActive(&dev_armed.backend));
	DeviceStateWriter w_v2;
	CHECK(dev_armed.SaveState(w_v2));
	CHECK(w_v2.Size() >= 5u && w_v2.Bytes()[4] == 2u);

	{
		DeviceStateReader r_match(w_v2.Data());
		CHECK(dev_armed.LoadState(r_match));
		CHECK(r_match.ExpectEOF());
		CHECK(AtaBackendOverlayActive(&dev_armed.backend));
	}
	{
		std::vector<uint8_t> overlay_b = overlay_a;
		overlay_b[65u * ATA_SECTOR_SIZE] ^= 0x01u;
		CHECK(AtaBackendArmTestOverlay(&dev_armed.backend, overlay_b.data(), 80u));
		DeviceStateReader r_diff(w_v2.Data());
		CHECK(!dev_armed.LoadState(r_diff));
	}
	{
		AtaBackendDisarmOverlay(&dev_armed.backend);
		CHECK(!AtaBackendOverlayActive(&dev_armed.backend));
		DeviceStateReader r_raw(w_v2.Data());
		CHECK(!dev_armed.LoadState(r_raw));
	}

	AtaBackendCloseFile(&dev_armed.backend);

	++g_passed;
	std::printf("  PASS test_ata_overlay_v1_restore_disarms_and_v2_mismatch\n");
}

void ConfigureSnapshotMachine(NewWorldMachine &m, EventScheduler &sched, bool use_pmu = false)
{
	NewWorldCoreConfig core = {};
	core.openpic_enabled = true;
	core.use_pmu = use_pmu;
	core.via_now_ticks = StubViaTicks;
	core.cuda_now_mac = StubMacSec;
	core.scheduler = &sched;
	core.locked_call = StubLockedCall;
	CHECK(m.ConfigureCore(core));
	NewWorldStorageConfig st = {};
	CHECK(m.ConfigureStorage(st));
	NewWorldUSBConfig uc = {};
	uc.enabled = true;
	uc.now_ns = StubNowNs;
	uc.memory = StubDbdmaMem;
	CHECK(m.ConfigureUSB(uc));
	NewWorldDisplayConfig dc = {};
	dc.enabled = true;
	CHECK(m.ConfigureDisplay(dc));
	NewWorldAwacsConfig ac = {};
	ac.enabled = true;
	ac.dbdma_memory = StubDbdmaMem;
	CHECK(m.ConfigureAwacs(ac));
	NewWorldProducerConfig pc = {};
	pc.scheduler = &sched;
	pc.now_ns = StubNowNs;
	pc.locked_call = StubLockedCall;
	CHECK(m.ConfigureProducers(pc));
	NewWorldRuntimeConfig rc = {};
	CHECK(m.ConfigureRuntime(rc));
	m.BindRuntime();
}

void TestMouseProtocolRestore()
{
	for (int protocol : {0, 1}) {
		EventScheduler sched;
		sched.set_clock_source([]() -> uint64_t { return 1000000000ull; });
		NewWorldMachine before, after;
		ConfigureSnapshotMachine(before, sched);
		before.usb_hid_mouse().protocol = protocol;
		usb_hid_mouse_motion(&before.usb_hid_mouse(), 300, -250);
		DeviceStateWriter w;
		CHECK(before.SaveState(w));
		ConfigureSnapshotMachine(after, sched);
		after.usb_hid_mouse().protocol = !protocol;
		DeviceStateReader r(w.Data());
		CHECK(after.LoadState(r, StubNowNs(nullptr)) && r.ExpectEOF());
		auto &mouse = after.usb_hid_mouse();
		CHECK(mouse.protocol == protocol);
		uint8_t report[5];
		const bool wide = protocol && usb_hid_mouse_wide();
		CHECK(usb_hid_mouse_report(&mouse, report, sizeof report) == (wide ? 5 : 3));
		CHECK(mouse.dx == (wide ? 0 : 173) && mouse.dy == (wide ? 0 : -123));
	}
	++g_passed;
	std::printf("  PASS test_mouse_protocol_restore\n");
}

void TestAdbBridgeSaveRestore()
{
	for (bool portable : {false, true}) {
		EventScheduler sched;
		sched.set_clock_source([]() -> uint64_t { return 1000000000ull; });
		NewWorldMachine before, after;
		ConfigureSnapshotMachine(before, sched, portable);
		CHECK(!before.HasEnumeratedAdbBridge());
		if (portable)
			PmuSyncADBFromHLE(&before.pmu(), 1, 0x0c);
		else
			CudaSyncADBFromHLE(&before.cuda(), 1, 0x0c);
		CHECK(before.HasEnumeratedAdbBridge());
		DeviceStateWriter w;
		CHECK(before.SaveState(w));
		ConfigureSnapshotMachine(after, sched, portable);
		DeviceStateReader r(w.Data());
		CHECK(after.LoadState(r, StubNowNs(nullptr)) && r.ExpectEOF());
		CHECK(after.HasEnumeratedAdbBridge());
		after.adb().kbd_addr = 16;
		CHECK(!after.HasEnumeratedAdbBridge());
		after.adb().kbd_addr = 3;
		CHECK(!after.HasEnumeratedAdbBridge());
		after.adb().kbd_addr = 4;
		CHECK(!after.HasEnumeratedAdbBridge());
		after.adb().kbd_addr = 2;
		after.pmu().hle_adb_active = 0;
		after.cuda().hle_adb_syncs = 0;
		CHECK(!after.HasEnumeratedAdbBridge());
	}
	++g_passed;
	std::printf("  PASS test_adb_bridge_save_restore\n");
}

void TestAwacsDbdmaCircularRingAndBudgetSaveRestore()
{
	EventScheduler sched;
	sched.set_clock_source([]() -> uint64_t { return 1000000000ull; });

	NewWorldMachine m1;
	ConfigureSnapshotMachine(m1, sched);

	// Sound Manager keeps AWACS TX circular ring in RUN | ACTIVE whenever audio
	// output is open; snapshot admission must NOT reject it as in-flight DMA.
	m1.awacs_tx_dbdma().regs[DBDMA_REG_STATUS >> 2] = DBDMA_RUN | DBDMA_ACTIVE;
	m1.awacs_tx_dbdma().executing = false;
	m1.awacs_rx_dbdma().executing = false;
	CHECK(!m1.HasInFlightDMA());

	// Transient mid-callback execution must still quiesce before capture.
	m1.awacs_tx_dbdma().executing = true;
	CHECK(m1.HasInFlightDMA());
	m1.awacs_tx_dbdma().executing = false;
	m1.awacs_rx_dbdma().executing = true;
	CHECK(m1.HasInFlightDMA());
	m1.awacs_rx_dbdma().executing = false;
	CHECK(!m1.HasInFlightDMA());

	m1.awacs().tx_byte_budget = -512;
	m1.awacs().tx_budget_rem = 333u;
	m1.awacs().rx_burst_pending = 0u;

	DeviceStateWriter w;
	CHECK(m1.SaveState(w));

	NewWorldMachine m2;
	ConfigureSnapshotMachine(m2, sched);
	DeviceStateReader r(w.Data());
	CHECK(m2.LoadState(r, StubNowNs(nullptr)));
	CHECK(r.ExpectEOF());
	CHECK((m2.awacs_tx_dbdma().regs[DBDMA_REG_STATUS >> 2] & (DBDMA_RUN | DBDMA_ACTIVE)) ==
	      (DBDMA_RUN | DBDMA_ACTIVE));
	CHECK(m2.awacs().tx_byte_budget == -512);
	CHECK(m2.awacs().tx_budget_rem == 333u);
	CHECK(m2.awacs().rx_burst_pending == 0u);

	// Legacy "AWAC" v1 payload (no pacing fields) still restores cleanly with Reset defaults.
	DeviceStateWriter w_v1;
	CHECK(w_v1.BeginBlock(0x43415741u /* "AWAC" */, 1u));
	CHECK(w_v1.WriteU32(AWACS_CORE99_BASE) &&
	      w_v1.WriteU32(0x100u) &&
	      w_v1.WriteU32(0x200u) &&
	      w_v1.WriteU32(3u) &&
	      w_v1.WriteU32(1u) &&
	      w_v1.WriteU32(4096u) &&
	      w_v1.WriteU8(0u));
	for (int i = 0; i < 8; ++i)
		CHECK(w_v1.WriteU16(static_cast<uint16_t>(i)));
	CHECK(w_v1.EndBlock());

	AwacsDevice legacy_awacs = {};
	DevAwacsReset(&legacy_awacs, AWACS_CORE99_BASE);
	legacy_awacs.tx_byte_budget = -999;
	DeviceStateReader r_v1(w_v1.Data());
	CHECK(legacy_awacs.LoadState(r_v1));
	CHECK(r_v1.ExpectEOF());
	CHECK(legacy_awacs.frame_count == 4096u);
	CHECK(legacy_awacs.tx_byte_budget == AWACS_TX_MAX_CREDIT_BYTES);

	++g_passed;
	std::printf("  PASS test_awacs_dbdma_circular_ring_and_budget_save_restore\n");
}

void TestOpenPicSharedIrqRestorePreservesCountersAndEdgeLatches()
{
	OpenPICDevice pic1 = {};
	OpenPICReset(&pic1, OPENPIC_CORE99_BASE);
	OpenPICWrite(&pic1, OPENPIC_CORE99_BASE + 0x20080u, 4u, 0u); // CTPR = 0

	// Configure OPENPIC_IRQ_DISPLAY as edge-triggered (SENSE=0) and retire one IRQ
	// so raises[0x1d] == 1 while pending[0x1d] == 0 before capture.
	const uint32_t disp_ivpr = OPENPIC_CORE99_BASE + 0x10000u + OPENPIC_IRQ_DISPLAY * 0x20u;
	const uint32_t disp_idr  = disp_ivpr + 0x10u;
	OpenPICWrite(&pic1, disp_idr, 4u, 1u);
	OpenPICWrite(&pic1, disp_ivpr, 4u, (8u << OPENPIC_IVPR_PRIO_SHIFT) | 0x1du);
	OpenPICRaiseInput(&pic1, OPENPIC_IRQ_DISPLAY);
	CHECK(OpenPICOutputAsserted(&pic1));
	const uint64_t vec = OpenPICRead(&pic1, OPENPIC_CORE99_BASE + 0x200A0u, 4u); // IACK
	CHECK((vec & OPENPIC_VECTOR_MASK) == 0x1du);
	OpenPICWrite(&pic1, OPENPIC_CORE99_BASE + 0x200B0u, 4u, 0u); // EOI
	CHECK(!OpenPICOutputAsserted(&pic1));
	CHECK(pic1.raises[OPENPIC_IRQ_DISPLAY] == 1u);
	CHECK(pic1.pending[OPENPIC_IRQ_DISPLAY] == 0u);
	CHECK(pic1.lowers == 0u);

	// Keep another source asserted (level-triggered) across save/restore.
	const uint32_t awacs_ivpr = OPENPIC_CORE99_BASE + 0x10000u + OPENPIC_IRQ_AWACS * 0x20u;
	const uint32_t awacs_idr  = awacs_ivpr + 0x10u;
	OpenPICWrite(&pic1, awacs_idr, 4u, 1u);
	OpenPICWrite(&pic1, awacs_ivpr, 4u, OPENPIC_IVPR_SENSE | (6u << OPENPIC_IVPR_PRIO_SHIFT) | 0x18u);
	OpenPICRaiseInput(&pic1, OPENPIC_IRQ_AWACS);
	CHECK(OpenPICOutputAsserted(&pic1));

	DeviceStateWriter w;
	CHECK(pic1.SaveState(w));

	OpenPICDevice pic2 = {};
	OpenPICReset(&pic2, OPENPIC_CORE99_BASE);
	DeviceStateReader r(w.Data());
	CHECK(pic2.LoadState(r));
	CHECK(r.ExpectEOF());

	// LoadState() already restores pending[], ivpr[], out_asserted, and counters verbatim;
	// syncing only host wire-OR levels leaves all OpenPIC state untouched.
	CHECK(pic2.raises[OPENPIC_IRQ_DISPLAY] == 1u);
	CHECK(pic2.lowers == 0u);
	CHECK(pic2.pending[OPENPIC_IRQ_DISPLAY] == 0u);
	CHECK(pic2.ivpr[OPENPIC_IRQ_DISPLAY] == pic1.ivpr[OPENPIC_IRQ_DISPLAY]);
	CHECK(pic2.out_asserted == 1u);
	CHECK(pic2.out_raises == pic1.out_raises);
	CHECK(pic2.out_lowers == pic1.out_lowers);

	// Prove why pci_shared_irq_sync_locked() must NOT invoke OpenPICRaiseInput/LowerInput:
	// calling them on restore would double-count and spuriously latch edge sources.
	OpenPICRaiseInput(&pic2, OPENPIC_IRQ_DISPLAY);
	CHECK(pic2.raises[OPENPIC_IRQ_DISPLAY] == 2u);
	CHECK(pic2.pending[OPENPIC_IRQ_DISPLAY] == 1u);

	++g_passed;
	std::printf("  PASS test_openpic_shared_irq_restore_preserves_counters_and_edge_latches\n");
}

void TestGraphicsAdapterAndCapabilityCompat()
{
	using namespace vm_snapshot;

	TempDirGuard tmp;
	const std::string disk_path = tmp.path + "/ata0.img";
	std::vector<uint8_t> disk_bytes(4096u, 0x42u);
	WriteBytesFile(disk_path, disk_bytes);
	std::string disk_sha, err;
	uint64_t disk_size = 0;
	CHECK(Sha256File(disk_path, &disk_sha, &disk_size, &err));

	// 1. Legacy v1 bundle (empty graphics_adapter, graphics_capability_version == 0).
	std::vector<uint8_t> ram, emu, nvram, vram;
	BundleWriteInput legacy_in = MakeSampleBundleInput(disk_path, disk_sha, disk_size,
	                                                   ram, emu, nvram, vram);
	CHECK(legacy_in.manifest_template.graphics_adapter.empty());
	CHECK(legacy_in.manifest_template.graphics_capability_version == 0u);
	const std::string legacy_dir = tmp.path + "/snap-legacy";
	SnapshotManifest legacy_written;
	CHECK(VmSnapshotWriteBundle(legacy_dir, legacy_in, &legacy_written, &err));
	CHECK(legacy_written.format_version == 1u);
	CHECK(legacy_written.graphics_adapter.empty());
	CHECK(legacy_written.graphics_capability_version == 0u);

	std::string legacy_json;
	CHECK(SerializeManifestJson(legacy_written, &legacy_json, &err));
	CHECK(legacy_json.find("graphics_adapter") == std::string::npos);
	CHECK(legacy_json.find("graphics_capability_version") == std::string::npos);

	RuntimeCompatExpectation exp;
	exp.build_id = legacy_written.build_id;
	exp.profile = legacy_written.profile;
	exp.rom_digest_sha256 = legacy_written.rom_digest_sha256;
	exp.rom_version = legacy_written.rom_version;
	exp.machine_form_factor = legacy_written.machine_form_factor;
	exp.pvr = legacy_written.pvr;
	exp.ram_size_bytes = legacy_written.ram_size_bytes;
	exp.ram_offset = legacy_written.ram_offset;
	exp.check_ram_offset = true;
	exp.host_page_size = legacy_written.ram_page_size;
	exp.network_mode = legacy_written.network.mode;
	exp.disks = legacy_written.disks;

	// Legacy v1 bundle passes on unspecified, default, and rage128, and is refused on sheepstation.
	CHECK(VmSnapshotVerifyCompat(legacy_written, exp, &err));
	exp.graphics_adapter = "default";
	exp.graphics_capability_version = 0u;
	CHECK(VmSnapshotVerifyCompat(legacy_written, exp, &err));
	exp.graphics_adapter = "rage128";
	CHECK(VmSnapshotVerifyCompat(legacy_written, exp, &err));
	exp.graphics_adapter = "sheepstation";
	exp.graphics_capability_version = kSheepStationDisplayCapabilityVersion;
	CHECK(!VmSnapshotVerifyCompat(legacy_written, exp, &err));
	CHECK(err.find("graphics_adapter mismatch") != std::string::npos);
	// Non-destructive refusal: legacy bundle remains intact on disk.
	CHECK(VmSnapshotVerifyBundleIntegrity(legacy_dir, nullptr, nullptr, &err));

	// 2. SheepStation Display bundle records graphics_adapter + graphics_capability_version.
	BundleWriteInput ss_in = legacy_in;
	ss_in.manifest_template.graphics_adapter = "sheepstation";
	ss_in.manifest_template.graphics_capability_version = kSheepStationDisplayCapabilityVersion;
	const std::string ss_dir = tmp.path + "/snap-sheepstation";
	SnapshotManifest ss_written;
	CHECK(VmSnapshotWriteBundle(ss_dir, ss_in, &ss_written, &err));
	CHECK(ss_written.format_version == 1u);
	CHECK(ss_written.graphics_adapter == "sheepstation");
	CHECK(ss_written.graphics_capability_version == kSheepStationDisplayCapabilityVersion);
	CHECK(ss_written.snapshot_digest != legacy_written.snapshot_digest);

	// Passes when runtime is sheepstation v1.
	exp.graphics_adapter = "sheepstation";
	exp.graphics_capability_version = kSheepStationDisplayCapabilityVersion;
	CHECK(VmSnapshotVerifyCompat(ss_written, exp, &err));

	// Refuses cross-adapter restore onto default, rage128, r100, or unspecified runtime.
	for (const char *other : {"", "default", "rage128", "r100"}) {
		exp.graphics_adapter = other;
		exp.graphics_capability_version = 0u;
		CHECK(!VmSnapshotVerifyCompat(ss_written, exp, &err));
		CHECK(err.find("graphics_adapter mismatch") != std::string::npos);
	}

	// Refuses mismatched capability version without deleting the bundle.
	exp.graphics_adapter = "sheepstation";
	exp.graphics_capability_version = 2u;
	CHECK(!VmSnapshotVerifyCompat(ss_written, exp, &err));
	CHECK(err.find("graphics_capability_version mismatch") != std::string::npos);
	CHECK(VmSnapshotVerifyBundleIntegrity(ss_dir, nullptr, nullptr, &err));

	// Tampering with graphics_adapter or graphics_capability_version invalidates snapshot_digest.
	SnapshotManifest tampered = ss_written;
	tampered.graphics_adapter = "default";
	exp.graphics_adapter = "default";
	exp.graphics_capability_version = 1u;
	CHECK(!VmSnapshotVerifyCompat(tampered, exp, &err));
	CHECK(err.find("snapshot_digest") != std::string::npos);

	// Setting graphics_capability_version without graphics_adapter is rejected on parse.
	SnapshotManifest orphan_cap = legacy_written;
	orphan_cap.graphics_capability_version = 1u;
	std::string bad_out;
	CHECK(!SerializeManifestJson(orphan_cap, &bad_out, &err));

	++g_passed;
	std::printf("  PASS test_graphics_adapter_and_capability_compat\n");
}

void TestExperimentalTauPolicy()
{
	unsetenv("NS_EXPERIMENTAL_TAU");
	CHECK(MachineExperimentalTauEnabled() == false);

	// Enabling TAU policy via env is visible to snapshot runtime guards even
	// before MachineConfigInit().
	setenv("NS_EXPERIMENTAL_TAU", "1", 1);
	CHECK(MachineExperimentalTauEnabled() == true);

	setenv("NS_EXPERIMENTAL_TAU", "0", 1);
	CHECK(MachineExperimentalTauEnabled() == false);

	unsetenv("NS_EXPERIMENTAL_TAU");
	CHECK(MachineExperimentalTauEnabled() == false);

	++g_passed;
	std::printf("  PASS test_experimental_tau_policy\n");
}

void TestExperimentalCore99G4Policy()
{
	unsetenv("NS_MACHINE");
	unsetenv("NS_NW_TRAMPOLINE");
	unsetenv("NS_ARCHITECTURE");
	unsetenv("NS_MACHINE_CAPABILITY");
	unsetenv("NS_EXPERIMENTAL_CORE99_G4");
	unsetenv("NS_EXPERIMENTAL_TAU");
	CHECK(MachineExperimentalCore99G4Enabled() == false);

	// Double-gate: faithful or unset capability refuses Core99 G4 and keeps TAU off.
	setenv("NS_MACHINE", "newworld", 1);
	setenv("NS_EXPERIMENTAL_CORE99_G4", "1", 1);
	CHECK(MachineExperimentalCore99G4Enabled() == false);
	CHECK(MachineExperimentalTauEnabled() == false);
	setenv("NS_MACHINE_CAPABILITY", "faithful", 1);
	CHECK(MachineExperimentalCore99G4Enabled() == false);

	// Enhanced + lab switch enables Core99 G4 (and coupled TAU) for snapshot guards.
	setenv("NS_MACHINE_CAPABILITY", "enhanced", 1);
	CHECK(MachineExperimentalCore99G4Enabled() == true);
	CHECK(MachineExperimentalTauEnabled() == true);

	// NewClassic refuses Core99 G4 even with enhanced + lab switch.
	setenv("NS_ARCHITECTURE", "newclassic", 1);
	CHECK(MachineExperimentalCore99G4Enabled() == false);
	unsetenv("NS_ARCHITECTURE");

	setenv("NS_EXPERIMENTAL_CORE99_G4", "0", 1);
	CHECK(MachineExperimentalCore99G4Enabled() == false);
	CHECK(MachineExperimentalTauEnabled() == false);

	unsetenv("NS_MACHINE");
	unsetenv("NS_MACHINE_CAPABILITY");
	unsetenv("NS_EXPERIMENTAL_CORE99_G4");

	++g_passed;
	std::printf("  PASS test_experimental_core99_g4_policy\n");
}

void TestMachineCapabilityCompat()
{
	using namespace vm_snapshot;

	TempDirGuard tmp;
	const std::string disk_path = tmp.path + "/disk0.img";
	std::vector<uint8_t> disk_bytes(4096, 0x3cu);
	WriteBytesFile(disk_path, disk_bytes);
	std::string disk_sha, err;
	uint64_t disk_size = 0;
	CHECK(Sha256File(disk_path, &disk_sha, &disk_size, &err));

	// 1. Legacy/faithful bundle omits machine_capability and preserves canonical digest.
	std::vector<uint8_t> ram, emu, nvram, vram;
	BundleWriteInput legacy_in = MakeSampleBundleInput(disk_path, disk_sha, disk_size,
	                                                   ram, emu, nvram, vram);
	CHECK(legacy_in.manifest_template.machine_capability.empty());
	const std::string legacy_dir = tmp.path + "/snap-faithful";
	SnapshotManifest legacy_written;
	CHECK(VmSnapshotWriteBundle(legacy_dir, legacy_in, &legacy_written, &err));
	CHECK(legacy_written.machine_capability.empty());

	std::string legacy_json;
	CHECK(SerializeManifestJson(legacy_written, &legacy_json, &err));
	CHECK(legacy_json.find("machine_capability") == std::string::npos);

	RuntimeCompatExpectation exp;
	exp.build_id = legacy_written.build_id;
	exp.profile = legacy_written.profile;
	exp.rom_digest_sha256 = legacy_written.rom_digest_sha256;
	exp.rom_version = legacy_written.rom_version;
	exp.machine_form_factor = legacy_written.machine_form_factor;
	exp.pvr = legacy_written.pvr;
	exp.ram_size_bytes = legacy_written.ram_size_bytes;
	exp.ram_offset = legacy_written.ram_offset;
	exp.check_ram_offset = true;
	exp.host_page_size = legacy_written.ram_page_size;
	exp.network_mode = legacy_written.network.mode;
	exp.disks = legacy_written.disks;

	// Legacy/faithful save restores on unspecified and explicit faithful, refuses enhanced.
	CHECK(VmSnapshotVerifyCompat(legacy_written, exp, &err));
	exp.machine_capability = "faithful";
	CHECK(VmSnapshotVerifyCompat(legacy_written, exp, &err));
	exp.machine_capability = "enhanced";
	CHECK(!VmSnapshotVerifyCompat(legacy_written, exp, &err));
	CHECK(err.find("machine_capability mismatch") != std::string::npos);
	CHECK(VmSnapshotVerifyBundleIntegrity(legacy_dir, nullptr, nullptr, &err));

	// 2. Enhanced bundle records machine_capability="enhanced" and changes canonical digest.
	BundleWriteInput enh_in = legacy_in;
	enh_in.manifest_template.machine_capability = "enhanced";
	const std::string enh_dir = tmp.path + "/snap-enhanced";
	SnapshotManifest enh_written;
	CHECK(VmSnapshotWriteBundle(enh_dir, enh_in, &enh_written, &err));
	CHECK(enh_written.machine_capability == "enhanced");
	CHECK(enh_written.snapshot_digest != legacy_written.snapshot_digest);

	exp.machine_capability = "enhanced";
	CHECK(VmSnapshotVerifyCompat(enh_written, exp, &err));
	for (const char *other : {"", "faithful"}) {
		exp.machine_capability = other;
		CHECK(!VmSnapshotVerifyCompat(enh_written, exp, &err));
		CHECK(err.find("machine_capability mismatch") != std::string::npos);
	}
	CHECK(VmSnapshotVerifyBundleIntegrity(enh_dir, nullptr, nullptr, &err));

	// 3. Tampering with machine_capability invalidates snapshot_digest.
	SnapshotManifest tampered = enh_written;
	tampered.machine_capability = "faithful";
	exp.machine_capability = "faithful";
	CHECK(!VmSnapshotVerifyCompat(tampered, exp, &err));
	CHECK(err.find("snapshot_digest") != std::string::npos);

	// 4. Malformed or non-string machine_capability in manifest JSON is rejected on parse.
	std::string enh_json;
	CHECK(SerializeManifestJson(enh_written, &enh_json, &err));
	const size_t pos = enh_json.find("\"enhanced\"");
	CHECK(pos != std::string::npos);
	for (const char *bad_tok : {"\"bogus\"", "\"\"", "null", "1"}) {
		std::string bad_json = enh_json;
		bad_json.replace(pos, std::strlen("\"enhanced\""), bad_tok);
		SnapshotManifest parsed;
		CHECK(!ParseManifestJson(bad_json, &parsed, &err));
	}

	++g_passed;
	std::printf("  PASS test_machine_capability_compat\n");
}

void TestAtapi0ContentAddressedRetentionCompat()
{
	using namespace vm_snapshot;
	TempDirGuard tmp;

	const std::string bundled_cd = tmp.path + "/app-v1/SheepStation.img";
	const std::string retained_dir = tmp.path + "/mac/snapshot-optical";
	CHECK(::mkdir((tmp.path + "/app-v1").c_str(), 0755) == 0);
	CHECK(::mkdir((tmp.path + "/mac").c_str(), 0755) == 0);
	CHECK(::mkdir(retained_dir.c_str(), 0755) == 0);

	std::vector<uint8_t> cd_bytes(32768u, 0x4cu);
	cd_bytes[4096] = 0x5au;
	WriteBytesFile(bundled_cd, cd_bytes);

	std::string cd_sha, err;
	uint64_t cd_size = 0;
	CHECK(Sha256File(bundled_cd, &cd_sha, &cd_size, &err));

	std::vector<uint8_t> ram, emu, nvram, vram;
	BundleWriteInput in = MakeSampleBundleInput(bundled_cd, cd_sha, cd_size,
	                                            ram, emu, nvram, vram);
	in.manifest_template.disks.clear();
	DiskDescriptor cd_desc;
	cd_desc.role = "atapi0";
	cd_desc.path = bundled_cd;
	cd_desc.size_bytes = cd_size;
	cd_desc.sha256 = cd_sha;
	cd_desc.read_only = true;
	cd_desc.mounted = true;
	in.manifest_template.disks.push_back(cd_desc);

	const std::string bundle_dir = tmp.path + "/snap-atapi";
	SnapshotManifest written;
	CHECK(VmSnapshotWriteBundle(bundle_dir, in, &written, &err));

	// Retain content-addressed copy and simulate an app update mutating/deleting the original path.
	const std::string retained_cd = retained_dir + "/" + cd_sha + ".img";
	CHECK(VmSnapshotCloneDiskOrCopy(bundled_cd, retained_cd, nullptr, &err));
	std::vector<uint8_t> new_cd_bytes(32768u, 0x77u);
	WriteBytesFile(bundled_cd, new_cd_bytes);

	RuntimeCompatExpectation rt;
	rt.build_id = written.build_id;
	rt.profile = written.profile;
	rt.rom_digest_sha256 = written.rom_digest_sha256;
	rt.rom_version = written.rom_version;
	rt.machine_form_factor = written.machine_form_factor;
	rt.ram_size_bytes = written.ram_size_bytes;
	rt.host_page_size = written.ram_page_size;

	// Using the updated bundled CD path fails SHA-256 check cleanly.
	DiskDescriptor rt_new_cd = cd_desc;
	rt_new_cd.path = bundled_cd;
	rt_new_cd.sha256.clear();
	rt.disks.push_back(rt_new_cd);
	CHECK(!VmSnapshotVerifyCompat(written, rt, &err));
	CHECK(err.find("'atapi0' sha256 mismatch") != std::string::npos);

	// Using the retained content-addressed path succeeds despite original path changing.
	rt.disks[0].path = retained_cd;
	CHECK(VmSnapshotVerifyCompat(written, rt, &err));

	// Missing atapi0 fails cleanly by role name.
	rt.disks.clear();
	CHECK(!VmSnapshotVerifyCompat(written, rt, &err));
	CHECK(err.find("missing runtime disk for snapshot role 'atapi0'") != std::string::npos);

	++g_passed;
	std::printf("  PASS test_atapi0_content_addressed_retention_compat\n");
}

} // namespace

int main()
{
	std::printf("=== test_vm_snapshot ===\n");
	TestSha256AndCrc32();
	TestTlvRoundTripAndCorruption();
	TestBundleCompatAndRefusals();
	TestCanonicalSaveRestoreSaveEquality();
	TestAtomicPublishAndCleanup();
	TestCloneDiskOrCopy();
	TestBundledDiskClonesAndCompat();
	TestParallelMultiDiskCompat();
	TestRedTeamCompatAndFilenameRefusals();
	TestAtaOverlayV1RestoreDisarmsAndV2Mismatch();
	TestMouseProtocolRestore();
	TestAdbBridgeSaveRestore();
	TestAwacsDbdmaCircularRingAndBudgetSaveRestore();
	TestOpenPicSharedIrqRestorePreservesCountersAndEdgeLatches();
	TestGraphicsAdapterAndCapabilityCompat();
	TestExperimentalTauPolicy();
	TestExperimentalCore99G4Policy();
	TestMachineCapabilityCompat();
	TestAtapi0ContentAddressedRetentionCompat();
	std::printf("=== test_vm_snapshot: PASS (%d/%d groups) ===\n", g_passed, g_passed);
	return 0;
}
