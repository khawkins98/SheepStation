/*
 * hybrid_e2e_bridge_broker_test.cpp - Full frozen 1.0 end-to-end offline test.
 *
 * Exercises the complete host chain in one process:
 *   0xfe67 envelope -> ns_hybrid_dispatch_0xfe67_ex -> Uc3GuestMem page validation
 *   + live UnclassicBridge peer page isolation -> real HybridBroker ->
 *   HybridApprovalStore -> hardened-signed Seatbelt sheepstation-hybrid-worker.
 *
 * Verifies:
 *   - 0.2 wire/package rejected with HYBRID_ERR_BAD_VERSION (no legacy shims)
 *   - Concurrent mixed sessions in one broker:
 *       * Session 1 (allow_tiles=true): VIEWPORT_OPEN -> 4 sequential 256x256
 *         RENDER_TILE -> POLL(TILE_FRAME) -> TILE_ACK (proving credit replenishment)
 *       * Session 2 (allow_tiles=false): echo text/byte reply works; RENDER_TILE
 *         refused with HYBRID_ERR_UNAPPROVED
 *   - Explicit POLL D1/D2/D3 register contracts on OPEN_READY, JOB_REPLY, TILE_FRAME
 */
#ifdef NDEBUG
#error "hybrid_e2e_bridge_broker_test requires assertions"
#endif

#include "include/hybrid_bridge.h"
#include "include/hybrid_broker.h"
#include "include/unclassic_bridge.h"

#include <CommonCrypto/CommonDigest.h>
#include <algorithm>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

namespace {

void push_be16(std::vector<uint8_t> &v, uint16_t x) {
	v.push_back(static_cast<uint8_t>((x >> 8) & 0xFFu));
	v.push_back(static_cast<uint8_t>(x & 0xFFu));
}

void push_be32(std::vector<uint8_t> &v, uint32_t x) {
	v.push_back(static_cast<uint8_t>((x >> 24) & 0xFFu));
	v.push_back(static_cast<uint8_t>((x >> 16) & 0xFFu));
	v.push_back(static_cast<uint8_t>((x >> 8) & 0xFFu));
	v.push_back(static_cast<uint8_t>(x & 0xFFu));
}

void wr_u16_be(uint8_t *p, uint16_t v) {
	p[0] = static_cast<uint8_t>((v >> 8) & 0xFFu);
	p[1] = static_cast<uint8_t>(v & 0xFFu);
}

void wr_u32_be(uint8_t *p, uint32_t v) {
	p[0] = static_cast<uint8_t>((v >> 24) & 0xFFu);
	p[1] = static_cast<uint8_t>((v >> 16) & 0xFFu);
	p[2] = static_cast<uint8_t>((v >> 8) & 0xFFu);
	p[3] = static_cast<uint8_t>(v & 0xFFu);
}

void sha256_buf(const uint8_t *d, size_t n, uint8_t out[32]) {
	CC_SHA256(d, static_cast<CC_LONG>(n), out);
}

void write_uleb(std::vector<uint8_t> &out, uint32_t v) {
	do {
		uint8_t b = static_cast<uint8_t>(v & 0x7Fu);
		v >>= 7;
		if (v) b |= 0x80u;
		out.push_back(b);
	} while (v);
}

void write_sec(std::vector<uint8_t> &out, uint8_t id, const std::vector<uint8_t> &body) {
	out.push_back(id);
	write_uleb(out, static_cast<uint32_t>(body.size()));
	out.insert(out.end(), body.begin(), body.end());
}

void add_export(std::vector<uint8_t> &s, const char *name, uint8_t kind, uint32_t idx) {
	size_t n = std::strlen(name);
	write_uleb(s, static_cast<uint32_t>(n));
	s.insert(s.end(), name, name + n);
	s.push_back(kind);
	write_uleb(s, idx);
}

/* Minimal valid zero-import Hybrid 1.0 Wasm module (explicit max_pages).
 * sh_dispatch echoes request bytes into response buffer and returns req_len.
 * When with_render_tile is true, exports sh_render_tile and reserves 8..16 pages
 * so a full 256x256 RGBA8 tile (262144 bytes) fits comfortably. */
std::vector<uint8_t> build_test_wasm(bool with_render_tile) {
	std::vector<uint8_t> m = {0x00, 0x61, 0x73, 0x6D, 0x01, 0x00, 0x00, 0x00};

	/* Type section */
	{
		std::vector<uint8_t> s;
		write_uleb(s, with_render_tile ? 5u : 4u);
		s.insert(s.end(), {0x60, 0, 1, 0x7F});                                 /* 0: ()->i32 */
		s.insert(s.end(), {0x60, 1, 0x7F, 1, 0x7F});                           /* 1: (i32)->i32 */
		s.insert(s.end(), {0x60, 2, 0x7F, 0x7F, 0});                           /* 2: (i32,i32)->() */
		s.insert(s.end(), {0x60, 6, 0x7F,0x7F,0x7F,0x7F,0x7F,0x7F, 1, 0x7F});  /* 3: dispatch */
		if (with_render_tile) {
			s.insert(s.end(), {0x60, 7, 0x7F,0x7F,0x7F,0x7F,0x7F,0x7F,0x7F, 1, 0x7F}); /* 4: render_tile */
		}
		write_sec(m, 1, s);
	}

	/* Function section */
	{
		std::vector<uint8_t> s;
		write_uleb(s, with_render_tile ? 6u : 5u);
		s.push_back(0); /* sh_abi_version */
		s.push_back(1); /* sh_alloc */
		s.push_back(2); /* sh_free */
		s.push_back(3); /* sh_dispatch */
		s.push_back(1); /* sh_close */
		if (with_render_tile) s.push_back(4); /* sh_render_tile */
		write_sec(m, 3, s);
	}

	/* Memory section: min=8, max=16 */
	{
		std::vector<uint8_t> s;
		write_uleb(s, 1);
		s.push_back(0x01);
		write_uleb(s, 8);
		write_uleb(s, 16);
		write_sec(m, 5, s);
	}

	/* Global section: bump ptr at 1024 */
	{
		std::vector<uint8_t> s;
		write_uleb(s, 1);
		s.push_back(0x7F); s.push_back(0x01);
		s.push_back(0x41); write_uleb(s, 1024); s.push_back(0x0B);
		write_sec(m, 6, s);
	}

	/* Export section */
	{
		std::vector<uint8_t> s;
		write_uleb(s, with_render_tile ? 7u : 6u);
		add_export(s, "memory", 2, 0);
		add_export(s, "sh_abi_version", 0, 0);
		add_export(s, "sh_alloc", 0, 1);
		add_export(s, "sh_free", 0, 2);
		add_export(s, "sh_dispatch", 0, 3);
		add_export(s, "sh_close", 0, 4);
		if (with_render_tile) add_export(s, "sh_render_tile", 0, 5);
		write_sec(m, 7, s);
	}

	/* Code section */
	{
		auto mk = [](const std::vector<uint8_t> &body) {
			std::vector<uint8_t> f;
			write_uleb(f, static_cast<uint32_t>(body.size()));
			f.insert(f.end(), body.begin(), body.end());
			return f;
		};
		std::vector<uint8_t> s;
		write_uleb(s, with_render_tile ? 6u : 5u);

		/* 0: sh_abi_version -> 0x00010000 (65536) */
		auto f0 = mk({0x00, 0x41, 0x80, 0x80, 0x04, 0x0B});
		/* 1: sh_alloc(n) -> bump global 0 aligned to 8, wrapping cleanly inside memory */
		auto f1 = mk({
			0x01, 0x01, 0x7F,
			0x23, 0x00, 0x21, 0x01,
			0x20, 0x01, 0x20, 0x00, 0x6A,
			0x41, 0x07, 0x6A, 0x41, 0x78, 0x71,
			0x24, 0x00,
			0x23, 0x00, 0x3F, 0x00, 0x41, 0x80, 0x80, 0x04, 0x6C,
			0x4B,
			0x04, 0x40,
			  0x41, 0x10, 0x21, 0x01,
			  0x41, 0x10, 0x20, 0x00, 0x6A, 0x24, 0x00,
			0x0B,
			0x20, 0x01, 0x0B
		});
		/* 2: sh_free */
		auto f2 = mk({0x00, 0x0B});
		/* 3: sh_dispatch(doc, op, req_ptr, req_len, rsp_ptr, rsp_cap) -> echo min(req_len, rsp_cap) */
		std::vector<uint8_t> b3 = {
			0x02, 0x01, 0x7F, 0x01, 0x7F, /* locals: i=6, n=7 */
			0x20, 0x03, 0x20, 0x05, 0x4F, /* req_len >= rsp_cap? */
			0x04, 0x7F, 0x20, 0x05, 0x05, 0x20, 0x03, 0x0B,
			0x21, 0x07,
			0x02, 0x40,
			0x03, 0x40,
			0x20, 0x06, 0x20, 0x07, 0x4F, 0x0D, 0x01,
			0x20, 0x04, 0x20, 0x06, 0x6A,
			0x20, 0x02, 0x20, 0x06, 0x6A, 0x2D, 0x00, 0x00,
			0x3A, 0x00, 0x00,
			0x20, 0x06, 0x41, 0x01, 0x6A, 0x21, 0x06,
			0x0C, 0x00,
			0x0B, 0x0B,
			0x20, 0x07,
			0x0B
		};
		auto f3 = mk(b3);
		/* 4: sh_close -> 0 */
		auto f4 = mk({0x00, 0x41, 0x00, 0x0B});

		for (auto *f : {&f0, &f1, &f2, &f3, &f4}) s.insert(s.end(), f->begin(), f->end());
		if (with_render_tile) {
			/* 5: sh_render_tile(h, x, y, w, ht, out_ptr, out_cap) -> stamp RGBA(x&0x7F, y&0x7F, 0x33, 0x7F) */
			auto f5 = mk({
				0x00,
				0x20, 0x05, 0x20, 0x01, 0x41, 0x7F, 0x71, 0x3A, 0x00, 0x00,
				0x20, 0x05, 0x41, 0x01, 0x6A, 0x20, 0x02, 0x41, 0x7F, 0x71, 0x3A, 0x00, 0x00,
				0x20, 0x05, 0x41, 0x02, 0x6A, 0x41, 0x33, 0x3A, 0x00, 0x00,
				0x20, 0x05, 0x41, 0x03, 0x6A, 0x41, 0x7F, 0x3A, 0x00, 0x00,
				0x20, 0x03, 0x20, 0x04, 0x6C, 0x41, 0x04, 0x6C,
				0x0B
			});
			s.insert(s.end(), f5.begin(), f5.end());
		}
		write_sec(m, 10, s);
	}
	return m;
}

/* Minimal valid Hybrid 1.1 Wasm module with sh_render_surface and benign linker exports.
 * sh_render_surface(doc, w, h, arg0, arg1, ts_ms) -> i32:
 *   arg0 == -1 => returns -5 (diagnostic error test)
 *   arg0 == -2 => returns 0 (no-op)
 *   otherwise  => fills w*h*4 at linear addr 65536 with RGBA(arg0&0x7F, arg1&0x7F, ts_ms&0x7F, 0x7E)
 *                 and returns 65536. */
std::vector<uint8_t> build_test_wasm_v11_surface() {
	std::vector<uint8_t> m = {0x00, 0x61, 0x73, 0x6D, 0x01, 0x00, 0x00, 0x00};
	{
		std::vector<uint8_t> s;
		write_uleb(s, 5u);
		s.insert(s.end(), {0x60, 0, 1, 0x7F});                                     /* 0: ()->i32 */
		s.insert(s.end(), {0x60, 1, 0x7F, 1, 0x7F});                               /* 1: (i32)->i32 */
		s.insert(s.end(), {0x60, 2, 0x7F, 0x7F, 0});                               /* 2: (i32,i32)->() */
		s.insert(s.end(), {0x60, 6, 0x7F,0x7F,0x7F,0x7F,0x7F,0x7F, 1, 0x7F});      /* 3: dispatch / surface */
		s.insert(s.end(), {0x60, 0, 0});                                           /* 4: unused */
		write_sec(m, 1, s);
	}
	{
		std::vector<uint8_t> s;
		write_uleb(s, 6u);
		s.push_back(0); /* sh_abi_version */
		s.push_back(1); /* sh_alloc */
		s.push_back(2); /* sh_free */
		s.push_back(3); /* sh_dispatch */
		s.push_back(1); /* sh_close */
		s.push_back(3); /* sh_render_surface */
		write_sec(m, 3, s);
	}
	{
		/* Table section for __indirect_function_table */
		std::vector<uint8_t> s;
		write_uleb(s, 1u);
		s.push_back(0x70); s.push_back(0x00); write_uleb(s, 1u);
		write_sec(m, 4, s);
	}
	{
		/* Memory min=8, max=16 (512 KiB..1 MiB) */
		std::vector<uint8_t> s;
		write_uleb(s, 1u);
		s.push_back(0x01);
		write_uleb(s, 8u);
		write_uleb(s, 16u);
		write_sec(m, 5, s);
	}
	{
		/* Globals: g0=bump, g1=__data_end, g2=__heap_base */
		std::vector<uint8_t> s;
		write_uleb(s, 3u);
		s.insert(s.end(), {0x7F, 0x01, 0x41, 0x80, 0x08, 0x0B});
		s.insert(s.end(), {0x7F, 0x00, 0x41, 0x80, 0x08, 0x0B});
		s.insert(s.end(), {0x7F, 0x00, 0x41, 0x80, 0x10, 0x0B});
		write_sec(m, 6, s);
	}
	{
		std::vector<uint8_t> s;
		write_uleb(s, 10u);
		add_export(s, "memory", 2, 0);
		add_export(s, "sh_abi_version", 0, 0);
		add_export(s, "sh_alloc", 0, 1);
		add_export(s, "sh_free", 0, 2);
		add_export(s, "sh_dispatch", 0, 3);
		add_export(s, "sh_close", 0, 4);
		add_export(s, "sh_render_surface", 0, 5);
		add_export(s, "__data_end", 3, 1);
		add_export(s, "__heap_base", 3, 2);
		add_export(s, "__indirect_function_table", 1, 0);
		write_sec(m, 7, s);
	}
	{
		auto mk = [](const std::vector<uint8_t> &body) {
			std::vector<uint8_t> f;
			write_uleb(f, static_cast<uint32_t>(body.size()));
			f.insert(f.end(), body.begin(), body.end());
			return f;
		};
		std::vector<uint8_t> s;
		write_uleb(s, 6u);
		/* 0: sh_abi_version -> 0x00010001 (65537) */
		std::vector<uint8_t> b0 = {0x00, 0x41};
		write_uleb(b0, NS_HYBRID_MODULE_ABI_V11_VERSION);
		b0.push_back(0x0B);
		auto f0 = mk(b0);
		/* 1: sh_alloc */
		auto f1 = mk({0x00, 0x41, 0x80, 0x10, 0x0B});
		/* 2: sh_free */
		auto f2 = mk({0x00, 0x0B});
		/* 3: sh_dispatch -> 0 */
		auto f3 = mk({0x00, 0x41, 0x00, 0x0B});
		/* 4: sh_close -> 0 */
		auto f4 = mk({0x00, 0x41, 0x00, 0x0B});
		/* 5: sh_render_surface(doc=0, w=1, h=2, arg0=3, arg1=4, ts=5) -> i32 */
		auto f5 = mk({
			0x01, 0x03, 0x7F, /* locals: 6=off, 7=end, 8=px */
			0x20, 0x03, 0x41, 0x7F, 0x46,       /* arg0 == -1 */
			0x04, 0x40, 0x41, 0x7B, 0x0F, 0x0B, /* return -5 */
			0x20, 0x03, 0x41, 0x7E, 0x46,       /* arg0 == -2 */
			0x04, 0x40, 0x41, 0x00, 0x0F, 0x0B, /* return 0 */
			/* px = (arg0&0x7F) | ((arg1&0x7F)<<8) | ((ts&0x7F)<<16) | (0x7E<<24) */
			0x20, 0x03, 0x41, 0x7F, 0x71,
			0x20, 0x04, 0x41, 0x7F, 0x71, 0x41, 0x08, 0x74, 0x72,
			0x20, 0x05, 0x41, 0x7F, 0x71, 0x41, 0x10, 0x74, 0x72,
			0x41, 0xFE, 0x00, 0x41, 0x18, 0x74, 0x72,
			0x21, 0x08,
			0x41, 0x80, 0x80, 0x04, 0x21, 0x06,                 /* off = 65536 */
			0x20, 0x06, 0x20, 0x01, 0x20, 0x02, 0x6C, 0x41, 0x04, 0x6C, 0x6A, 0x21, 0x07, /* end = 65536 + w*h*4 */
			0x02, 0x40,
			  0x03, 0x40,
			    0x20, 0x06, 0x20, 0x07, 0x4F, 0x0D, 0x01,
			    0x20, 0x06, 0x20, 0x08, 0x36, 0x02, 0x00,
			    0x20, 0x06, 0x41, 0x04, 0x6A, 0x21, 0x06,
			    0x0C, 0x00,
			  0x0B,
			0x0B,
			0x41, 0x80, 0x80, 0x04, /* return 65536 */
			0x0B
		});
		for (auto *f : {&f0, &f1, &f2, &f3, &f4, &f5}) s.insert(s.end(), f->begin(), f->end());
		write_sec(m, 10, s);
	}
	return m;
}

struct E2eGuestMem {
	static constexpr uint32_t kPageSize = 0x1000u;
	static constexpr uint32_t kRamSize = 0x01000000u; /* 16 MiB */
	static constexpr uint32_t kRomBase = 0x50000000u;
	static constexpr uint32_t kRomSize = 0x00500000u;
	static constexpr uint32_t kMmioBase = 0x02000000u;
	static constexpr uint32_t kMmioSize = 0x00010000u;
	static constexpr uint32_t kSheepMemBase = 0x51000000u;
	static constexpr uint32_t kSheepMemSize = 0x00100000u;
	static constexpr uint32_t kKernelBase = 0x68FFE000u;
	static constexpr uint32_t kKernel2Base = 0x5FFFE000u;
	static constexpr uint32_t kKernelSize = 0x00002000u;

	std::vector<uint8_t> ram;
	std::unordered_map<uint32_t, uint32_t> va_to_pa_page;

	E2eGuestMem() : ram(kRamSize, 0u) {}

	static E2eGuestMem *&active() {
		static E2eGuestMem *ptr = nullptr;
		return ptr;
	}

	void map_page(uint32_t va_page, uint32_t pa_page) {
		va_to_pa_page[va_page & ~(kPageSize - 1u)] = pa_page & ~(kPageSize - 1u);
	}

	void write_va(uint32_t va, const uint8_t *src, size_t len) {
		for (size_t i = 0; i < len; ++i) {
			const uint32_t cur = va + static_cast<uint32_t>(i);
			const uint32_t page = cur & ~(kPageSize - 1u);
			const uint32_t off = cur & (kPageSize - 1u);
			auto it = va_to_pa_page.find(page);
			assert(it != va_to_pa_page.end());
			assert(it->second + off < ram.size());
			ram[it->second + off] = src[i];
		}
	}

	std::vector<uint8_t> read_va(uint32_t va, size_t len) const {
		std::vector<uint8_t> out(len, 0u);
		for (size_t i = 0; i < len; ++i) {
			const uint32_t cur = va + static_cast<uint32_t>(i);
			const uint32_t page = cur & ~(kPageSize - 1u);
			const uint32_t off = cur & (kPageSize - 1u);
			auto it = va_to_pa_page.find(page);
			assert(it != va_to_pa_page.end());
			assert(it->second + off < ram.size());
			out[i] = ram[it->second + off];
		}
		return out;
	}

	static uint8_t *access_ex_cb(uint32_t addr, uint32_t len, int /*access*/,
	                             int *out_reason, uint32_t *out_pa, int *out_arch) {
		E2eGuestMem *m = active();
		if (!m || len == 0u) return nullptr;
		const uint32_t page = addr & ~(kPageSize - 1u);
		const uint32_t off = addr & (kPageSize - 1u);
		if (off + len > kPageSize) return nullptr;
		auto it = m->va_to_pa_page.find(page);
		if (it == m->va_to_pa_page.end()) return nullptr;
		const uint32_t pa = it->second + off;
		if (pa + len > m->ram.size()) return nullptr;
		if (out_reason) *out_reason = 1; /* translated */
		if (out_pa) *out_pa = pa;
		if (out_arch) *out_arch = 0;
		return m->ram.data() + pa;
	}

	static bool is_mmio_cb(uint32_t addr) {
		return addr >= kMmioBase && addr < kMmioBase + kMmioSize;
	}

	static bool mmio_intersects_cb(uint32_t addr, uint32_t len) {
		if (len == 0u) return false;
		const uint64_t end = static_cast<uint64_t>(addr) + len;
		return addr < kMmioBase + kMmioSize && end > kMmioBase;
	}

	static uint32_t ram_base_cb() { return 0u; }
	static uint32_t ram_size_cb() { return kRamSize; }
	static uintptr_t ram_host_base_cb() {
		return active() ? reinterpret_cast<uintptr_t>(active()->ram.data()) : 0u;
	}
	static uint32_t rom_base_cb() { return kRomBase; }
	static uint32_t sheepmem_base_cb() { return kSheepMemBase; }
	static uint32_t sheepmem_size_cb() { return kSheepMemSize; }
	static uint32_t kernel_data_addr_cb() { return 0x00FDE000u; }

	Uc3GuestMemOps make_ops() const {
		Uc3GuestMemOps ops{};
		ops.access_ex = access_ex_cb;
		ops.is_mmio = is_mmio_cb;
		ops.mmio_intersects = mmio_intersects_cb;
		ops.ram_base = ram_base_cb;
		ops.ram_size = ram_size_cb;
		ops.ram_host_base = ram_host_base_cb;
		ops.rom_base = rom_base_cb;
		ops.rom_size = kRomSize;
		ops.sheepmem_base = sheepmem_base_cb;
		ops.sheepmem_size = sheepmem_size_cb;
		ops.kernel_data_addr = kernel_data_addr_cb;
		ops.kernel_data_base = kKernelBase;
		ops.kernel_data2_base = kKernel2Base;
		ops.kernel_area_size = kKernelSize;
		ops.access_read = 1;
		ops.access_write = 2;
		ops.reason_served_host_region = 0;
		ops.reason_served_translated = 1;
		ops.reason_served_flat_no_mmu = 10;
		return ops;
	}
};

NsHybridWireHeader make_hdr(uint16_t op, uint32_t boot_epoch, uint16_t flags = 0u,
                            uint32_t sid = 0u, uint32_t sgen = 0u,
                            uint32_t req_id = 0u, uint32_t doc = 0u, uint32_t rev = 0u) {
	NsHybridWireHeader h{};
	h.proto_major = NS_HYBRID_PROTO_MAJOR;
	h.proto_minor = NS_HYBRID_PROTO_MINOR;
	h.op = op;
	h.flags = flags;
	h.boot_epoch = boot_epoch;
	h.session_id = sid;
	h.session_gen = sgen;
	h.request_id = req_id;
	h.doc_handle = doc;
	h.expected_rev = rev;
	return h;
}

std::vector<uint8_t> pack_frame(const NsHybridWireHeader &hdr,
                                const std::vector<uint8_t> &pl = {}) {
	NsHybridWireHeader h = hdr;
	h.payload_len = static_cast<uint32_t>(pl.size());
	std::vector<uint8_t> out(NS_HYBRID_WIRE_MIN_FRAME_LEN + pl.size(), 0u);
	size_t n = ns_hybrid_pack_envelope(
	    &h, pl.empty() ? nullptr : pl.data(), pl.size(), out.data(), out.size());
	assert(n == out.size());
	return out;
}

int make_uc3_listener(const std::string &dir) {
	int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
	assert(fd >= 0);
	sockaddr_un addr{};
	addr.sun_family = AF_UNIX;
	std::string path = dir + "/" + UC3_SOCKET_NAME;
	assert(path.size() < sizeof(addr.sun_path));
	std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
	::unlink(path.c_str());
	assert(::bind(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0);
	assert(::listen(fd, 4) == 0);
	return fd;
}

std::vector<uint8_t> build_uc3_open_frame(uint32_t fb_addr, uint32_t fb_len,
                                          uint16_t w, uint16_t h, uint16_t rb,
                                          uint8_t bpp, const char *app_id) {
	const size_t id_len = std::strlen(app_id);
	std::vector<uint8_t> pl;
	push_be32(pl, fb_addr);
	push_be32(pl, fb_len);
	push_be16(pl, w);
	push_be16(pl, h);
	push_be16(pl, rb);
	pl.push_back(bpp);
	pl.push_back(static_cast<uint8_t>(id_len));
	pl.insert(pl.end(), app_id, app_id + id_len);

	std::vector<uint8_t> req(UC3_HDR_LEN + pl.size(), 0u);
	std::memcpy(req.data(), UC3_MAGIC, UC3_MAGIC_LEN);
	req[12] = UC3_ABI_VERSION;
	req[13] = static_cast<uint8_t>(UC3_OP_OPEN);
	wr_u16_be(req.data() + 14, 0u);
	wr_u32_be(req.data() + 16, 0u);
	wr_u32_be(req.data() + 20, 0u);
	wr_u32_be(req.data() + 24, 0u);
	std::memcpy(req.data() + UC3_HDR_LEN, pl.data(), pl.size());
	return req;
}

std::vector<uint8_t> build_uc3_close_frame(uint32_t sid, uint32_t sgen) {
	std::vector<uint8_t> req(UC3_HDR_LEN, 0u);
	std::memcpy(req.data(), UC3_MAGIC, UC3_MAGIC_LEN);
	req[12] = UC3_ABI_VERSION;
	req[13] = static_cast<uint8_t>(UC3_OP_CLOSE);
	wr_u16_be(req.data() + 14, 0u);
	wr_u32_be(req.data() + 16, sid);
	wr_u32_be(req.data() + 20, sgen);
	wr_u32_be(req.data() + 24, 0u);
	return req;
}

bool wait_pid_dead(pid_t pid, int timeout_ms = 2000) {
	if (pid <= 0) return true;
	auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
	while (std::chrono::steady_clock::now() < deadline) {
		if (::kill(pid, 0) != 0 && errno == ESRCH) return true;
		usleep(5000);
	}
	return false;
}

void build_manifest_03(uint8_t man[220], const std::vector<uint8_t> &pef,
                       const std::vector<uint8_t> &payload,
                       const char *pkg_id, const char *app_ver,
                       uint16_t opt_features,
                       std::string &out_canonical_hex) {
	std::memset(man, 0, 220);
	std::memcpy(man + NS_HYBRID_MAN_OFF_MAGIC, NS_HYBRID_MANIFEST_MAGIC, 4);
	wr_u16_be(man + NS_HYBRID_MAN_OFF_FORMAT_MAJOR, NS_HYBRID_MANIFEST_FORMAT_MAJ);
	wr_u16_be(man + NS_HYBRID_MAN_OFF_FORMAT_MINOR, NS_HYBRID_MANIFEST_FORMAT_MIN);
	wr_u16_be(man + NS_HYBRID_MAN_OFF_HEADER_LEN, NS_HYBRID_MANIFEST_HEADER_LEN);
	wr_u16_be(man + NS_HYBRID_MAN_OFF_OPT_FEATURES, opt_features);
	wr_u16_be(man + NS_HYBRID_MAN_OFF_MOD_ABI_MAJ, NS_HYBRID_MODULE_ABI_MAJOR);
	wr_u16_be(man + NS_HYBRID_MAN_OFF_MOD_ABI_MIN, NS_HYBRID_MODULE_ABI_MINOR);
	const uint32_t payload_off = (static_cast<uint32_t>(pef.size()) + 7u) & ~7u;
	wr_u32_be(man + NS_HYBRID_MAN_OFF_PEF_OFFSET, 0u);
	wr_u32_be(man + NS_HYBRID_MAN_OFF_PEF_LENGTH, static_cast<uint32_t>(pef.size()));
	wr_u32_be(man + NS_HYBRID_MAN_OFF_PAYLOAD_OFFSET, payload_off);
	wr_u32_be(man + NS_HYBRID_MAN_OFF_PAYLOAD_LENGTH, static_cast<uint32_t>(payload.size()));
	wr_u32_be(man + NS_HYBRID_MAN_OFF_REQ_MEM_MIB, 64u);
	wr_u32_be(man + NS_HYBRID_MAN_OFF_REQ_TIMEOUT_MS, 5000u);

	uint8_t pef_sha[32] = {};
	uint8_t payload_sha[32] = {};
	sha256_buf(pef.data(), pef.size(), pef_sha);
	sha256_buf(payload.data(), payload.size(), payload_sha);
	std::memcpy(man + NS_HYBRID_MAN_OFF_PEF_SHA256, pef_sha, 32);
	std::memcpy(man + NS_HYBRID_MAN_OFF_PAYLOAD_SHA256, payload_sha, 32);
	std::memcpy(man + NS_HYBRID_MAN_OFF_PACKAGE_ID, pkg_id, std::strlen(pkg_id));
	std::memcpy(man + NS_HYBRID_MAN_OFF_APP_VERSION, app_ver, std::strlen(app_ver));

	uint8_t canonical[32] = {};
	HybridBroker::compute_canonical_digest(man, pef_sha, payload_sha, canonical);
	out_canonical_hex = HybridBroker::hex_encode(canonical, 32);
}

struct ApprovalSpec {
	std::string digest_hex;
	const char *pkg_id;
	bool allow_tiles;
};

void write_approval_store(const std::string &path, const std::vector<ApprovalSpec> &entries) {
	std::ofstream f(path, std::ios::trunc);
	assert(f.is_open());
	f << "{\n  \"entries\": [\n";
	for (size_t i = 0; i < entries.size(); ++i) {
		const auto &e = entries[i];
		if (i > 0) f << ",\n";
		f << "    {\n"
		  << "      \"package_digest\": \"" << e.digest_hex << "\",\n"
		  << "      \"package_id\": \"" << e.pkg_id << "\",\n"
		  << "      \"status\": \"approved\",\n"
		  << "      \"trust_tier\": \"local_dev\",\n"
		  << "      \"max_mem_mib\": 64,\n"
		  << "      \"max_timeout_ms\": 5000,\n"
		  << "      \"allow_tiles\": " << (e.allow_tiles ? "true" : "false") << "\n"
		  << "    }";
	}
	f << "\n  ]\n}\n";
	f.close();
}

void poll_until_event(const Uc3GuestMemOps &ops, const Uc3PeerPageFilter &uc_pages,
                      uint32_t epoch, uint32_t sid, uint32_t sgen,
                      uint32_t out_va, uint32_t out_cap,
                      uint32_t expected_evt, uint32_t (&out_d)[4]) {
	auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
	std::vector<uint8_t> pl;
	push_be32(pl, out_va);
	push_be32(pl, out_cap);
	auto frame = pack_frame(make_hdr(NS_HYBRID_OP_POLL, epoch, 0u, sid, sgen), pl);
	while (std::chrono::steady_clock::now() < deadline) {
		std::memset(out_d, 0, sizeof(out_d));
		int consumed = ns_hybrid_dispatch_0xfe67_ex(
		    reinterpret_cast<const char *>(frame.data()), frame.size(),
		    &ops, &uc_pages, &out_d[0], &out_d[1], &out_d[2], &out_d[3]);
		assert(consumed == 1);
		if (out_d[0] == HYBRID_ERR_NO_DATA) {
			usleep(5000);
			continue;
		}
		assert(out_d[0] == expected_evt);
		return;
	}
	std::fprintf(stderr, "FAIL: timed out waiting for poll event 0x%08x\n", expected_evt);
	std::abort();
}

} // namespace

int main() {
	/* Keep SIGPIPE at default so SO_NOSIGPIPE is exercised honestly. */
	std::signal(SIGPIPE, SIG_DFL);

	const char *worker_bin = std::getenv("NS_HYBRID_WORKER_BIN");
	const char *worker_sb = std::getenv("NS_HYBRID_WORKER_SB");
	assert(worker_bin && *worker_bin && worker_sb && *worker_sb);

	char tmpl[] = "/tmp/hybrid_e2e_bb.XXXXXX";
	char *tmp = ::mkdtemp(tmpl);
	assert(tmp != nullptr);
	std::string tmp_dir(tmp);
	std::string store_path = tmp_dir + "/hybrid-approvals.json";

	/* 1. Build two unrelated approval-eligible Hybrid 1.0 packages (tile + echo). */
	std::vector<uint8_t> pef(5000, 0xA5u);
	std::memcpy(pef.data(), "Joy!peffpwpc", 12);
	std::vector<uint8_t> wasm_tile = build_test_wasm(true);
	std::vector<uint8_t> wasm_echo = build_test_wasm(false);
	std::vector<uint8_t> wasm_surf = build_test_wasm_v11_surface();
	uint8_t manifest_tile[220];
	uint8_t manifest_echo[220];
	uint8_t manifest_surf[220];
	uint8_t manifest_v04[220];
	std::string digest_tile, digest_echo, digest_surf;
	const char *pkg_tile_id = "org.sheepstation.e2e-tile";
	const char *pkg_echo_id = "org.sheepstation.e2e-echo";
	const char *pkg_surf_id = "org.sheepstation.e2e-surf-v11";
	build_manifest_03(manifest_tile, pef, wasm_tile, pkg_tile_id, "1.0.0", NS_HYBRID_MANIFEST_OPT_TILES, digest_tile);
	build_manifest_03(manifest_echo, pef, wasm_echo, pkg_echo_id, "1.0.0", 0u, digest_echo);
	{
		build_manifest_03(manifest_surf, pef, wasm_surf, pkg_surf_id, "1.1.0", 0u, digest_surf);
		wr_u16_be(manifest_surf + NS_HYBRID_MAN_OFF_FORMAT_MINOR, NS_HYBRID_PROTO_V11_MINOR);
		wr_u16_be(manifest_surf + NS_HYBRID_MAN_OFF_REQ_FEATURES, NS_HYBRID_FEAT_SURFACE);
		wr_u16_be(manifest_surf + NS_HYBRID_MAN_OFF_MOD_ABI_MIN, NS_HYBRID_MODULE_ABI_V11_MINOR);
		uint8_t pef_sha[32] = {}, pay_sha[32] = {}, canon[32] = {};
		sha256_buf(pef.data(), pef.size(), pef_sha);
		sha256_buf(wasm_surf.data(), wasm_surf.size(), pay_sha);
		HybridBroker::compute_canonical_digest(manifest_surf, pef_sha, pay_sha, canon);
		digest_surf = HybridBroker::hex_encode(canon, 32);
	}
	std::memcpy(manifest_v04, manifest_echo, sizeof(manifest_v04));
	wr_u16_be(manifest_v04 + NS_HYBRID_MAN_OFF_FORMAT_MAJOR, 0u);
	wr_u16_be(manifest_v04 + NS_HYBRID_MAN_OFF_FORMAT_MINOR, 4u);
	wr_u16_be(manifest_v04 + NS_HYBRID_MAN_OFF_MOD_ABI_MAJ, 0u);
	wr_u16_be(manifest_v04 + NS_HYBRID_MAN_OFF_MOD_ABI_MIN, 4u);
	write_approval_store(store_path, {
		{digest_tile, pkg_tile_id, true},
		{digest_echo, pkg_echo_id, false},
		{digest_surf, pkg_surf_id, false},
	});

	/* 2. Set up discontiguous VM-on guest memory (Uc3GuestMem). */
	E2eGuestMem mem;
	E2eGuestMem::active() = &mem;
	const Uc3GuestMemOps ops = mem.make_ops();

	/* UnClassic framebuffer: 64x64 RGBA8 = 16 KiB (4 pages) at VA 0x00800000. */
	constexpr uint16_t kUcW = 64, kUcH = 64, kUcRb = 64 * 4;
	constexpr uint32_t kUcFbVa = 0x00800000u;
	constexpr uint32_t kUcFbLen = kUcRb * kUcH;
	constexpr uint32_t kUcPaBase = 0x00300000u;
	for (uint32_t i = 0; i < 4u; ++i) {
		/* Discontiguous physical frames separated by 0x2000. */
		mem.map_page(kUcFbVa + i * 0x1000u, kUcPaBase + i * 0x2000u);
		mem.ram[kUcPaBase + i * 0x2000u] = static_cast<uint8_t>(0xC0u + i);
	}

	/* Alias VA pointing to UnClassic physical frame 0 (must be blocked for Hybrid). */
	constexpr uint32_t kAliasVa = 0x00900000u;
	mem.map_page(kAliasVa, kUcPaBase);

	/* Hybrid guest buffers intentionally crossing page boundaries onto discontiguous PAs. */
	constexpr uint32_t kManifestTileVa = 0x00100F80u; /* crosses 0x00100000 -> 0x00101000 */
	mem.map_page(0x00100000u, 0x00200000u);
	mem.map_page(0x00101000u, 0x00205000u);
	mem.write_va(kManifestTileVa, manifest_tile, sizeof(manifest_tile));

	constexpr uint32_t kManifestEchoVa = 0x00102000u;
	constexpr uint32_t kManifestV02Va = 0x00102200u;
	mem.map_page(0x00102000u, 0x00206000u);
	mem.write_va(kManifestEchoVa, manifest_echo, sizeof(manifest_echo));
	mem.write_va(kManifestV02Va, manifest_v04, sizeof(manifest_v04));

	constexpr uint32_t kPefVa = 0x00110000u; /* 2 discontiguous pages (5000 B) */
	mem.map_page(0x00110000u, 0x00210000u);
	mem.map_page(0x00111000u, 0x00214000u);
	mem.write_va(kPefVa, pef.data(), pef.size());

	constexpr uint32_t kWasmTileVa = 0x00120000u; /* 2 discontiguous pages */
	assert(wasm_tile.size() <= 8192u);
	mem.map_page(0x00120000u, 0x00220000u);
	mem.map_page(0x00121000u, 0x00224000u);
	mem.write_va(kWasmTileVa, wasm_tile.data(), wasm_tile.size());

	constexpr uint32_t kWasmEchoVa = 0x00122000u; /* 2 discontiguous pages */
	assert(wasm_echo.size() <= 8192u);
	mem.map_page(0x00122000u, 0x00228000u);
	mem.map_page(0x00123000u, 0x0022C000u);
	mem.write_va(kWasmEchoVa, wasm_echo.data(), wasm_echo.size());

	constexpr uint32_t kReqVa = 0x00130FF6u; /* crosses 0x00130000 -> 0x00131000 */
	const char *msg = "hello-hybrid-0.3-e2e";
	const uint32_t msg_len = static_cast<uint32_t>(std::strlen(msg));
	mem.map_page(0x00130000u, 0x00230000u);
	mem.map_page(0x00131000u, 0x00234000u);
	mem.write_va(kReqVa, reinterpret_cast<const uint8_t *>(msg), msg_len);

	constexpr uint32_t kOutVa = 0x00140FF6u; /* crosses 0x00140000 -> 0x00141000 */
	mem.map_page(0x00140000u, 0x00240000u);
	mem.map_page(0x00141000u, 0x00244000u);

	/* 65 discontiguous pages for a full 256x256 RGBA8 (262144B) cross-page tile write. */
	constexpr uint32_t kTileOutVa = 0x00400800u;
	for (uint32_t i = 0; i < 65u; ++i) {
		mem.map_page(0x00400000u + i * 0x1000u, 0x00500000u + i * 0x2000u);
	}

	/* 3. Stand up a live UnclassicBridge peer session and collect active peer pages. */
	int listener = make_uc3_listener(tmp_dir);
	setenv("NS_UNCLASSIC_DIR", tmp_dir.c_str(), 1);
	unsetenv("NS_UNCLASSIC_SOCKET");

	UnclassicBridge uc_bridge;
	uc_bridge.set_mem_ops(ops);
	uint32_t uc_regs[4] = {};
	auto uc_open = build_uc3_open_frame(kUcFbVa, kUcFbLen, kUcW, kUcH, kUcRb, 32, "org.test.peer");
	assert(uc_bridge.dispatch(reinterpret_cast<const char *>(uc_open.data()), uc_open.size(), uc_regs));
	assert(uc_regs[0] == uc3_make_ok(0));
	const uint32_t uc_sid = uc_regs[1];
	const uint32_t uc_sgen = uc_regs[2];
	int uc_peer_fd = ::accept(listener, nullptr, nullptr);
	assert(uc_peer_fd >= 0);
	assert(uc_bridge.active_sessions() == 1u);

	Uc3PeerPageFilter uc_pages;
	uc_bridge.collectActivePeerPages(uc_pages);
	assert(!uc_pages.empty());
	assert(uc_pages.contains(kUcPaBase >> 12));

	/* 4. Wire real HybridBroker into ns_hybrid_set_backend(). */
	assert(ns_hybrid_configure_enabled("1", 0) == 1);
	HybridBrokerConfig cfg;
	cfg.initial_boot_epoch = ns_hybrid_current_boot_epoch();
	cfg.approval_store_path = store_path;
	cfg.worker_bin_path = worker_bin;
	cfg.worker_sb_path = worker_sb;
	HybridBroker broker(cfg);
	ns_hybrid_set_backend(&broker);

	uint32_t d[4] = {};

	/* 5. HELLO (advertises 1.1 + HYBRID_CAPS_V11; 0.4 rejected with BAD_VERSION). */
	{
		auto f = pack_frame(make_hdr(NS_HYBRID_OP_HELLO, 0u));
		assert(ns_hybrid_dispatch_0xfe67_ex(reinterpret_cast<const char *>(f.data()), f.size(),
		                                    &ops, &uc_pages, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == (NS_HYBRID_REPLY_OK_BASE | HYBRID_CAPS_V11));
		assert(d[1] == 0x00010001u);
		assert(d[2] == ns_hybrid_current_boot_epoch());
		assert(d[3] == NS_HYBRID_MAX_CHUNK_BYTES);

		NsHybridWireHeader h04 = make_hdr(NS_HYBRID_OP_HELLO, 0u);
		h04.proto_major = 0u;
		h04.proto_minor = 4u;
		auto f04 = pack_frame(h04);
		assert(ns_hybrid_dispatch_0xfe67_ex(reinterpret_cast<const char *>(f04.data()), f04.size(),
		                                    &ops, &uc_pages, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == HYBRID_ERR_BAD_VERSION);
	}
	const uint32_t epoch = ns_hybrid_current_boot_epoch();

	/* 6. Alias into live UnclassicBridge peer page and v0.2 package manifest MUST be rejected. */
	{
		std::vector<uint8_t> pl;
		push_be32(pl, kAliasVa);
		push_be32(pl, NS_HYBRID_MANIFEST_HEADER_LEN);
		push_be32(pl, static_cast<uint32_t>(pef.size()));
		push_be32(pl, static_cast<uint32_t>(wasm_tile.size()));
		auto f = pack_frame(make_hdr(NS_HYBRID_OP_OPEN_BEGIN, epoch), pl);
		assert(ns_hybrid_dispatch_0xfe67_ex(reinterpret_cast<const char *>(f.data()), f.size(),
		                                    &ops, &uc_pages, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == HYBRID_ERR_FORBIDDEN_MEM);
		assert(mem.ram[kUcPaBase] == 0xC0u);

		pl.clear();
		push_be32(pl, kManifestV02Va);
		push_be32(pl, NS_HYBRID_MANIFEST_HEADER_LEN);
		push_be32(pl, static_cast<uint32_t>(pef.size()));
		push_be32(pl, static_cast<uint32_t>(wasm_echo.size()));
		f = pack_frame(make_hdr(NS_HYBRID_OP_OPEN_BEGIN, epoch), pl);
		assert(ns_hybrid_dispatch_0xfe67_ex(reinterpret_cast<const char *>(f.data()), f.size(),
		                                    &ops, &uc_pages, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == HYBRID_ERR_BAD_VERSION);
	}

	auto open_session_via_wire = [&](uint32_t man_va, uint32_t wasm_va, uint32_t wasm_len,
	                                 uint32_t &out_sid, uint32_t &out_sgen) {
		std::vector<uint8_t> pl;
		push_be32(pl, man_va);
		push_be32(pl, NS_HYBRID_MANIFEST_HEADER_LEN);
		push_be32(pl, static_cast<uint32_t>(pef.size()));
		push_be32(pl, wasm_len);
		auto f = pack_frame(make_hdr(NS_HYBRID_OP_OPEN_BEGIN, epoch), pl);
		assert(ns_hybrid_dispatch_0xfe67_ex(reinterpret_cast<const char *>(f.data()), f.size(),
		                                    &ops, &uc_pages, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == NS_HYBRID_REPLY_OK_BASE);
		out_sid = d[1];
		out_sgen = d[2];
		assert(out_sid >= 1u && out_sgen >= 1u);
		assert(ns_hybrid_snapshot_blocked() == 1);

		for (uint32_t off = 0u; off < pef.size(); ) {
			const uint32_t n = std::min<uint32_t>(3000u, static_cast<uint32_t>(pef.size()) - off);
			pl.clear();
			push_be32(pl, off);
			push_be32(pl, kPefVa + off);
			push_be32(pl, n);
			f = pack_frame(make_hdr(NS_HYBRID_OP_OPEN_CHUNK, epoch, 0u, out_sid, out_sgen), pl);
			assert(ns_hybrid_dispatch_0xfe67_ex(reinterpret_cast<const char *>(f.data()), f.size(),
			                                    &ops, &uc_pages, &d[0], &d[1], &d[2], &d[3]) == 1);
			assert(d[0] == NS_HYBRID_REPLY_OK_BASE);
			off += n;
		}
		pl.clear();
		push_be32(pl, 0u);
		push_be32(pl, wasm_va);
		push_be32(pl, wasm_len);
		f = pack_frame(make_hdr(NS_HYBRID_OP_OPEN_CHUNK, epoch,
		                        NS_HYBRID_FLAG_OPEN_CHUNK_PAYLOAD, out_sid, out_sgen), pl);
		assert(ns_hybrid_dispatch_0xfe67_ex(reinterpret_cast<const char *>(f.data()), f.size(),
		                                    &ops, &uc_pages, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == NS_HYBRID_REPLY_OK_BASE);

		f = pack_frame(make_hdr(NS_HYBRID_OP_OPEN_COMMIT, epoch, 0u, out_sid, out_sgen));
		assert(ns_hybrid_dispatch_0xfe67_ex(reinterpret_cast<const char *>(f.data()), f.size(),
		                                    &ops, &uc_pages, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == NS_HYBRID_REPLY_OK_BASE);
		poll_until_event(ops, uc_pages, epoch, out_sid, out_sgen, kOutVa, 1024u, HYBRID_EVT_OPEN_READY, d);
		assert(d[1] == out_sid && d[2] == NS_HYBRID_MODULE_ABI_VERSION && d[3] == 0u);
	};

	/* 7. Open TWO concurrent unrelated sessions in one broker:
	 *    Session 1: allow_tiles=true (256x256 RGBA8 tile render)
	 *    Session 2: allow_tiles=false (text/byte reply only; RENDER_TILE -> UNAPPROVED) */
	uint32_t s1 = 0u, g1 = 0u, s2 = 0u, g2 = 0u;
	open_session_via_wire(kManifestTileVa, kWasmTileVa, static_cast<uint32_t>(wasm_tile.size()), s1, g1);
	open_session_via_wire(kManifestEchoVa, kWasmEchoVa, static_cast<uint32_t>(wasm_echo.size()), s2, g2);
	assert(s1 != s2);
	const pid_t pid1 = broker.worker_pid_for_test(s1, g1);
	const pid_t pid2 = broker.worker_pid_for_test(s2, g2);
	assert(pid1 > 0 && pid2 > 0 && pid1 != pid2);

	/* 8. Session 2: SUBMIT echo works, RENDER_TILE refused with HYBRID_ERR_UNAPPROVED. */
	{
		std::vector<uint8_t> pl;
		push_be32(pl, 1u);
		push_be32(pl, kReqVa);
		push_be32(pl, msg_len);
		auto f = pack_frame(make_hdr(NS_HYBRID_OP_SUBMIT, epoch, 0u, s2, g2, 42u, 1u, 0u), pl);
		assert(ns_hybrid_dispatch_0xfe67_ex(reinterpret_cast<const char *>(f.data()), f.size(),
		                                    &ops, &uc_pages, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == NS_HYBRID_REPLY_OK_BASE && d[1] == 42u);

		pl.clear();
		push_be32(pl, 0u);
		push_be32(pl, 0u);
		push_be16(pl, 256u);
		push_be16(pl, 256u);
		f = pack_frame(make_hdr(NS_HYBRID_OP_RENDER_TILE, epoch, 0u, s2, g2, 99u, 1u, 0u), pl);
		assert(ns_hybrid_dispatch_0xfe67_ex(reinterpret_cast<const char *>(f.data()), f.size(),
		                                    &ops, &uc_pages, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == HYBRID_ERR_UNAPPROVED);
	}

	/* 9. Session 1: VIEWPORT_OPEN -> 4 sequential 256x256 RENDER_TILE -> POLL(TILE_FRAME) -> TILE_ACK. */
	uint32_t vp_gen = 0u;
	{
		std::vector<uint8_t> pl;
		push_be16(pl, 512u);
		push_be16(pl, 512u);
		push_be16(pl, 256u);
		push_be16(pl, 2u);
		auto f = pack_frame(make_hdr(NS_HYBRID_OP_VIEWPORT_OPEN, epoch, 0u, s1, g1), pl);
		assert(ns_hybrid_dispatch_0xfe67_ex(reinterpret_cast<const char *>(f.data()), f.size(),
		                                    &ops, &uc_pages, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == NS_HYBRID_REPLY_OK_BASE && d[1] == 1u && d[2] == 2u && d[3] == 0u);
		vp_gen = d[1];
	}
	auto send_render_tile = [&](uint32_t req_id, int32_t x, int32_t y) {
		std::vector<uint8_t> pl;
		push_be32(pl, static_cast<uint32_t>(x));
		push_be32(pl, static_cast<uint32_t>(y));
		push_be16(pl, 256u);
		push_be16(pl, 256u);
		NsHybridWireHeader h = make_hdr(NS_HYBRID_OP_RENDER_TILE, epoch, 0u, s1, g1, req_id, 1u, 0u);
		h.viewport_gen = vp_gen;
		auto f = pack_frame(h, pl);
		assert(ns_hybrid_dispatch_0xfe67_ex(reinterpret_cast<const char *>(f.data()), f.size(),
		                                    &ops, &uc_pages, &d[0], &d[1], &d[2], &d[3]) == 1);
	};
	auto send_tile_ack = [&](uint32_t tile_seq, uint32_t expect_credits) {
		std::vector<uint8_t> pl;
		push_be32(pl, vp_gen);
		push_be32(pl, tile_seq);
		auto f = pack_frame(make_hdr(NS_HYBRID_OP_TILE_ACK, epoch, 0u, s1, g1), pl);
		assert(ns_hybrid_dispatch_0xfe67_ex(reinterpret_cast<const char *>(f.data()), f.size(),
		                                    &ops, &uc_pages, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == NS_HYBRID_REPLY_OK_BASE && d[1] == expect_credits && d[2] == tile_seq);
	};

	send_render_tile(101u, 10, 20);
	assert(d[0] == NS_HYBRID_REPLY_OK_BASE && d[1] == 101u && d[2] == vp_gen && d[3] == 0u);
	send_render_tile(102u, 30, 40);
	assert(d[0] == NS_HYBRID_REPLY_OK_BASE && d[1] == 102u && d[2] == vp_gen && d[3] == 0u);
	/* 3rd tile before ACK must return BUSY. */
	send_render_tile(103u, 50, 60);
	assert(d[0] == HYBRID_ERR_BUSY);

	poll_until_event(ops, uc_pages, epoch, s1, g1, kTileOutVa, NS_HYBRID_POLL_MAX_CAP, HYBRID_EVT_TILE_FRAME, d);
	assert(d[1] == vp_gen && d[2] == 1u && d[3] == NS_HYBRID_TILE_RGBA8_BYTES);
	auto px1 = mem.read_va(kTileOutVa, 4u);
	assert(px1[0] == 10 && px1[1] == 20 && px1[2] == 0x33 && px1[3] == 0xFF);
	send_tile_ack(1u, 1u);

	send_render_tile(103u, 50, 60);
	assert(d[0] == NS_HYBRID_REPLY_OK_BASE && d[1] == 103u && d[2] == vp_gen && d[3] == 0u);

	poll_until_event(ops, uc_pages, epoch, s1, g1, kTileOutVa, NS_HYBRID_POLL_MAX_CAP, HYBRID_EVT_TILE_FRAME, d);
	assert(d[1] == vp_gen && d[2] == 2u && d[3] == NS_HYBRID_TILE_RGBA8_BYTES);
	send_tile_ack(2u, 1u);

	send_render_tile(104u, 70, 80);
	assert(d[0] == NS_HYBRID_REPLY_OK_BASE && d[1] == 104u && d[2] == vp_gen && d[3] == 0u);

	poll_until_event(ops, uc_pages, epoch, s1, g1, kTileOutVa, NS_HYBRID_POLL_MAX_CAP, HYBRID_EVT_TILE_FRAME, d);
	assert(d[1] == vp_gen && d[2] == 3u && d[3] == NS_HYBRID_TILE_RGBA8_BYTES);
	send_tile_ack(3u, 1u);

	poll_until_event(ops, uc_pages, epoch, s1, g1, kTileOutVa, NS_HYBRID_POLL_MAX_CAP, HYBRID_EVT_TILE_FRAME, d);
	assert(d[1] == vp_gen && d[2] == 4u && d[3] == NS_HYBRID_TILE_RGBA8_BYTES);
	auto px4 = mem.read_va(kTileOutVa, 4u);
	assert(px4[0] == 70 && px4[1] == 80 && px4[2] == 0x33 && px4[3] == 0xFF);
	send_tile_ack(4u, 2u);

	/* 10. Collect Session 2's JOB_REPLY (cross-page write). */
	poll_until_event(ops, uc_pages, epoch, s2, g2, kOutVa, 1024u, HYBRID_EVT_JOB_REPLY, d);
	assert(d[1] == 42u && d[2] == 1u && d[3] == msg_len);
	auto got = mem.read_va(kOutVa, msg_len);
	assert(std::memcmp(got.data(), msg, msg_len) == 0);
	assert(mem.ram[kUcPaBase] == 0xC0u); /* UnClassic peer page untouched */

	/* 11. CLOSE both sessions -> workers reaped cleanly, snapshot unblocked. */
	for (auto pair : {std::make_pair(s1, g1), std::make_pair(s2, g2)}) {
		auto f = pack_frame(make_hdr(NS_HYBRID_OP_CLOSE, epoch, 0u, pair.first, pair.second));
		assert(ns_hybrid_dispatch_0xfe67_ex(reinterpret_cast<const char *>(f.data()), f.size(),
		                                    &ops, &uc_pages, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == NS_HYBRID_REPLY_OK_BASE);
	}
	assert(wait_pid_dead(pid1));
	assert(wait_pid_dead(pid2));
	assert(ns_hybrid_snapshot_blocked() == 0);

	/* 12. Hybrid 1.1 E2E: SURFACE_OPEN -> SURFACE_RENDER -> SURFACE_ACQUIRE -> GET_LAST_ERROR. */
	{
		constexpr uint32_t kManifestSurfVa = 0x00102400u;
		constexpr uint32_t kWasmSurfVa = 0x00124000u;
		constexpr uint32_t kSurfOutVa = 0x00450800u; /* 5 discontiguous pages for 64x64x4 = 16384B */
		mem.write_va(kManifestSurfVa, manifest_surf, sizeof(manifest_surf));
		assert(wasm_surf.size() <= 8192u);
		mem.map_page(0x00124000u, 0x00260000u);
		mem.map_page(0x00125000u, 0x00264000u);
		mem.write_va(kWasmSurfVa, wasm_surf.data(), wasm_surf.size());
		for (uint32_t i = 0; i < 5u; ++i) {
			mem.map_page(0x00450000u + i * 0x1000u, 0x00700000u + i * 0x2000u);
		}

		auto make_v11 = [&](uint16_t op, uint32_t sid, uint32_t sgen, uint32_t vgen = 0u, uint32_t req = 0u) {
			NsHybridWireHeader h = make_hdr(op, epoch, 0u, sid, sgen, req, 1u, 0u);
			h.proto_minor = NS_HYBRID_PROTO_V11_MINOR;
			h.viewport_gen = vgen;
			return h;
		};

		/* Open v1.1 session using v1.1 wire header. */
		uint32_t s3 = 0u, g3 = 0u;
		{
			std::vector<uint8_t> pl;
			push_be32(pl, kManifestSurfVa);
			push_be32(pl, NS_HYBRID_MANIFEST_HEADER_LEN);
			push_be32(pl, static_cast<uint32_t>(pef.size()));
			push_be32(pl, static_cast<uint32_t>(wasm_surf.size()));
			auto f = pack_frame(make_v11(NS_HYBRID_OP_OPEN_BEGIN, 0u, 0u), pl);
			assert(ns_hybrid_dispatch_0xfe67_ex(reinterpret_cast<const char *>(f.data()), f.size(),
			                                    &ops, &uc_pages, &d[0], &d[1], &d[2], &d[3]) == 1);
			assert(d[0] == NS_HYBRID_REPLY_OK_BASE);
			s3 = d[1];
			g3 = d[2];

			for (uint32_t off = 0u; off < pef.size(); ) {
				const uint32_t n = std::min<uint32_t>(3000u, static_cast<uint32_t>(pef.size()) - off);
				pl.clear();
				push_be32(pl, off);
				push_be32(pl, kPefVa + off);
				push_be32(pl, n);
				f = pack_frame(make_v11(NS_HYBRID_OP_OPEN_CHUNK, s3, g3), pl);
				assert(ns_hybrid_dispatch_0xfe67_ex(reinterpret_cast<const char *>(f.data()), f.size(),
				                                    &ops, &uc_pages, &d[0], &d[1], &d[2], &d[3]) == 1);
				assert(d[0] == NS_HYBRID_REPLY_OK_BASE);
				off += n;
			}
			pl.clear();
			push_be32(pl, 0u);
			push_be32(pl, kWasmSurfVa);
			push_be32(pl, static_cast<uint32_t>(wasm_surf.size()));
			NsHybridWireHeader ch = make_v11(NS_HYBRID_OP_OPEN_CHUNK, s3, g3);
			ch.flags = NS_HYBRID_FLAG_OPEN_CHUNK_PAYLOAD;
			f = pack_frame(ch, pl);
			assert(ns_hybrid_dispatch_0xfe67_ex(reinterpret_cast<const char *>(f.data()), f.size(),
			                                    &ops, &uc_pages, &d[0], &d[1], &d[2], &d[3]) == 1);
			assert(d[0] == NS_HYBRID_REPLY_OK_BASE);

			f = pack_frame(make_v11(NS_HYBRID_OP_OPEN_COMMIT, s3, g3));
			assert(ns_hybrid_dispatch_0xfe67_ex(reinterpret_cast<const char *>(f.data()), f.size(),
			                                    &ops, &uc_pages, &d[0], &d[1], &d[2], &d[3]) == 1);
			assert(d[0] == NS_HYBRID_REPLY_OK_BASE);
			poll_until_event(ops, uc_pages, epoch, s3, g3, kOutVa, 1024u, HYBRID_EVT_OPEN_READY, d);
			assert(d[1] == s3 && d[2] == NS_HYBRID_MODULE_ABI_V11_VERSION && d[3] == 0u);
		}
		const pid_t pid3 = broker.worker_pid_for_test(s3, g3);
		assert(pid3 > 0);

		/* SURFACE_OPEN 64x64 */
		uint32_t sg = 0u;
		{
			std::vector<uint8_t> pl;
			push_be32(pl, 64u);
			push_be32(pl, 64u);
			auto f = pack_frame(make_v11(NS_HYBRID_OP_SURFACE_OPEN, s3, g3), pl);
			assert(ns_hybrid_dispatch_0xfe67_ex(reinterpret_cast<const char *>(f.data()), f.size(),
			                                    &ops, &uc_pages, &d[0], &d[1], &d[2], &d[3]) == 1);
			assert(d[0] == NS_HYBRID_REPLY_OK_BASE && d[1] >= 1u && d[2] == 64u && d[3] == 64u);
			sg = d[1];
		}

		/* SURFACE_RENDER -> SURFACE_ACQUIRE verifies RGBA8 -> BE ARGB32 across discontiguous pages. */
		uint32_t seq = 0u;
		{
			std::vector<uint8_t> pl;
			push_be32(pl, 0x12u);
			push_be32(pl, 0x34u);
			push_be32(pl, 0x56u);
			auto f = pack_frame(make_v11(NS_HYBRID_OP_SURFACE_RENDER, s3, g3, sg, 1u), pl);
			assert(ns_hybrid_dispatch_0xfe67_ex(reinterpret_cast<const char *>(f.data()), f.size(),
			                                    &ops, &uc_pages, &d[0], &d[1], &d[2], &d[3]) == 1);
			assert(d[0] == NS_HYBRID_REPLY_OK_BASE);

			auto dl = std::chrono::steady_clock::now() + std::chrono::seconds(5);
			while (std::chrono::steady_clock::now() < dl) {
				pl.clear();
				push_be32(pl, kSurfOutVa);
				push_be32(pl, 64u * 4u);
				push_be32(pl, (64u << 16) | 64u);
				push_be32(pl, 0u);
				f = pack_frame(make_v11(NS_HYBRID_OP_SURFACE_ACQUIRE, s3, g3, sg), pl);
				assert(ns_hybrid_dispatch_0xfe67_ex(reinterpret_cast<const char *>(f.data()), f.size(),
				                                    &ops, &uc_pages, &d[0], &d[1], &d[2], &d[3]) == 1);
				assert(d[0] == NS_HYBRID_REPLY_OK_BASE);
				if (d[3] == 1u) {
					seq = d[1];
					break;
				}
				usleep(1000);
			}
			assert(seq >= 1u && d[2] == ((64u << 16) | 64u));
			auto px0 = mem.read_va(kSurfOutVa, 4u);
			auto px_last = mem.read_va(kSurfOutVa + (64u * 64u - 1u) * 4u, 4u);
			assert(px0[0] == 0x7Eu && px0[1] == 0x12u && px0[2] == 0x34u && px0[3] == 0x56u);
			assert(px_last == px0);

			/* Re-acquire with last_seq == seq returns d3 == 0 (no new frame). */
			pl.clear();
			push_be32(pl, kSurfOutVa);
			push_be32(pl, 64u * 4u);
			push_be32(pl, (64u << 16) | 64u);
			push_be32(pl, seq);
			f = pack_frame(make_v11(NS_HYBRID_OP_SURFACE_ACQUIRE, s3, g3, sg), pl);
			assert(ns_hybrid_dispatch_0xfe67_ex(reinterpret_cast<const char *>(f.data()), f.size(),
			                                    &ops, &uc_pages, &d[0], &d[1], &d[2], &d[3]) == 1);
			assert(d[0] == NS_HYBRID_REPLY_OK_BASE && d[1] == seq && d[3] == 0u);
		}

		/* SURFACE_RENDER error -> GET_LAST_ERROR retrieves sanitized message into discontiguous guest memory. */
		{
			std::vector<uint8_t> pl;
			push_be32(pl, static_cast<uint32_t>(-1));
			push_be32(pl, 0u);
			push_be32(pl, 0u);
			auto f = pack_frame(make_v11(NS_HYBRID_OP_SURFACE_RENDER, s3, g3, sg, 2u), pl);
			assert(ns_hybrid_dispatch_0xfe67_ex(reinterpret_cast<const char *>(f.data()), f.size(),
			                                    &ops, &uc_pages, &d[0], &d[1], &d[2], &d[3]) == 1);
			assert(d[0] == NS_HYBRID_REPLY_OK_BASE);

			auto dl = std::chrono::steady_clock::now() + std::chrono::seconds(5);
			std::string err_str;
			while (std::chrono::steady_clock::now() < dl) {
				pl.clear();
				push_be32(pl, kOutVa);
				push_be32(pl, NS_HYBRID_DIAG_ERR_MAX_LEN);
				f = pack_frame(make_v11(NS_HYBRID_OP_GET_LAST_ERROR, s3, g3), pl);
				assert(ns_hybrid_dispatch_0xfe67_ex(reinterpret_cast<const char *>(f.data()), f.size(),
				                                    &ops, &uc_pages, &d[0], &d[1], &d[2], &d[3]) == 1);
				assert(d[0] == NS_HYBRID_REPLY_OK_BASE);
				if (d[1] > 0u) {
					auto eb = mem.read_va(kOutVa, d[1]);
					err_str.assign(eb.begin(), eb.end());
					break;
				}
				usleep(1000);
			}
			assert(err_str.find("sh_render_surface returned error -5") != std::string::npos);
			assert(d[2] == HYBRID_ERR_CODE_INTERNAL);
		}

		auto cf = pack_frame(make_v11(NS_HYBRID_OP_CLOSE, s3, g3));
		assert(ns_hybrid_dispatch_0xfe67_ex(reinterpret_cast<const char *>(cf.data()), cf.size(),
		                                    &ops, &uc_pages, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == NS_HYBRID_REPLY_OK_BASE);
		assert(wait_pid_dead(pid3));
		assert(ns_hybrid_snapshot_blocked() == 0);
	}

	/* 13. Warm restart bumps epoch and rejects stale epoch HELLO. */
	const uint32_t next_epoch = ns_hybrid_reset_on_guest_restart();
	assert(next_epoch > epoch && broker.current_boot_epoch() == next_epoch);
	{
		auto f = pack_frame(make_hdr(NS_HYBRID_OP_HELLO, epoch));
		assert(ns_hybrid_dispatch_0xfe67_ex(reinterpret_cast<const char *>(f.data()), f.size(),
		                                    &ops, &uc_pages, &d[0], &d[1], &d[2], &d[3]) == 1);
		assert(d[0] == HYBRID_ERR_STALE_EPOCH);
	}

	/* Tear down cleanly. */
	auto uc_close = build_uc3_close_frame(uc_sid, uc_sgen);
	assert(uc_bridge.dispatch(reinterpret_cast<const char *>(uc_close.data()), uc_close.size(), uc_regs));
	assert(uc_bridge.active_sessions() == 0u);
	::close(uc_peer_fd);
	::close(listener);
	unsetenv("NS_UNCLASSIC_DIR");
	ns_hybrid_set_backend(nullptr);
	E2eGuestMem::active() = nullptr;

	::unlink((tmp_dir + "/" + UC3_SOCKET_NAME).c_str());
	::unlink(store_path.c_str());
	::rmdir(tmp_dir.c_str());

	std::printf("PASS hybrid_e2e_bridge_broker_test: full 1.0+1.1 bridge+broker+mixed-sessions+4seq-tiles+shm-surface+diag-err+uc3-isolation\n");
	return 0;
}
