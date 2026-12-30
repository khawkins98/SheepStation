/*
 * hybrid_broker_test.cpp - Offline frozen 1.0 integration test suite.
 *
 * Exercises HybridBroker + HybridApprovalStore + the REAL hardened-signed,
 * Seatbelt-sandboxed sheepstation-hybrid-worker binary across all 1.0
 * security, isolation, signing, revocation, kill-switch, stress, streaming,
 * and lifecycle criteria.
 */
#include "hybrid_broker.h"
#include "host_shm_surface.h"

#include <CommonCrypto/CommonDigest.h>
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#if defined(__APPLE__)
#include <libproc.h>
#include <sys/proc.h>
#endif
#include <cassert>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

std::string g_tmp_dir;
std::string g_store_path;
std::string g_worker_bin;
std::string g_worker_sb;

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

uint32_t rd_u32_be(const uint8_t *p) {
	return (static_cast<uint32_t>(p[0]) << 24) |
	       (static_cast<uint32_t>(p[1]) << 16) |
	       (static_cast<uint32_t>(p[2]) << 8) |
	       static_cast<uint32_t>(p[3]);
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

struct WasmOpts {
	uint32_t abi_version = NS_HYBRID_MODULE_ABI_VERSION;
	bool has_max_pages = true;
	uint32_t min_pages = 8;
	uint32_t max_pages = 16;
	bool include_import = false;
	bool include_start = false;
	bool omit_close_export = false;
	bool add_extra_export = false;
	bool wrong_alloc_sig = false;
	bool include_render_tile = false;
	bool include_streams = false;
	bool wrong_stream_commit_sig = false;
	bool wrong_stream_export_sig = false;
	bool growable_alloc = false;
	size_t data_pad_bytes = 0;
};

/*
 * Builds a deterministic Hybrid 1.0 Wasm module with a bump allocator,
 * mutable global dispatch counter, optional sh_render_tile, and optional
 * sh_stream_commit / sh_stream_export (preserving uploaded stream buffer so
 * download tests round-trip >16 MiB verbatim).
 *   op 1: echo request bytes into response (after incrementing counter; if req empty, returns 4-byte BE counter)
 *   op 2: trap (unreachable)
 *   op 3: infinite loop (for watchdog SIGKILL test)
 *   op 4: slow loop (~250ms-ish? Actually use op 3 for guaranteed timeout/cancel, op 1 for counter!)
 *   op 5: return 4-byte BE call counter
 */
std::vector<uint8_t> build_wasm(const WasmOpts &opts = WasmOpts{}) {
	std::vector<uint8_t> m = {0x00, 0x61, 0x73, 0x6D, 0x01, 0x00, 0x00, 0x00};

	uint32_t min_p = opts.min_pages;
	uint32_t max_p = opts.max_pages;
	if (opts.data_pad_bytes > 0) {
		uint32_t need = static_cast<uint32_t>((opts.data_pad_bytes + 65535u) / 65536u + 2u);
		if (min_p < need) min_p = need;
		if (max_p < need) max_p = need;
	}

	/* Type section */
	{
		std::vector<uint8_t> s;
		write_uleb(s, 8);
		s.insert(s.end(), {0x60, 0, 1, 0x7F});                                           /* 0: ()->i32 */
		s.insert(s.end(), {0x60, 1, 0x7F, 1, 0x7F});                                     /* 1: (i32)->i32 */
		s.insert(s.end(), {0x60, 2, 0x7F, 0x7F, 0});                                     /* 2: (i32,i32)->() */
		s.insert(s.end(), {0x60, 6, 0x7F,0x7F,0x7F,0x7F,0x7F,0x7F, 1, 0x7F});            /* 3: dispatch */
		s.insert(s.end(), {0x60, 7, 0x7F,0x7F,0x7F,0x7F,0x7F,0x7F,0x7F, 1, 0x7F});       /* 4: render_tile */
		s.insert(s.end(), {0x60, 0, 0});                                                 /* 5: ()->() */
		s.insert(s.end(), {0x60, 8, 0x7F,0x7F,0x7F,0x7F,0x7F,0x7F,0x7F,0x7F, 1, 0x7F});  /* 6: stream_commit */
		s.insert(s.end(), {0x60, 5, 0x7F,0x7F,0x7F,0x7F,0x7F, 1, 0x7F});                 /* 7: stream_export */
		write_sec(m, 1, s);
	}

	/* Optional Import section */
	uint32_t func_base = 0;
	if (opts.include_import) {
		std::vector<uint8_t> s;
		write_uleb(s, 1);
		s.push_back(3); s.insert(s.end(), {'e','n','v'});
		s.push_back(1); s.push_back('f');
		s.push_back(0); write_uleb(s, 5);
		write_sec(m, 2, s);
		func_base = 1;
	}

	/* Function section */
	uint32_t num_defined = 5u
		+ (opts.include_render_tile ? 1u : 0u)
		+ (opts.include_streams ? 2u : 0u)
		+ ((opts.include_start || opts.add_extra_export) ? 1u : 0u);
	{
		std::vector<uint8_t> s;
		write_uleb(s, num_defined);
		s.push_back(0);                                      /* sh_abi_version */
		s.push_back(opts.wrong_alloc_sig ? 0 : 1);           /* sh_alloc */
		s.push_back(2);                                      /* sh_free */
		s.push_back(3);                                      /* sh_dispatch */
		s.push_back(1);                                      /* sh_close */
		if (opts.include_render_tile) s.push_back(4);        /* sh_render_tile */
		if (opts.include_streams) {
			s.push_back(opts.wrong_stream_commit_sig ? 1 : 6); /* sh_stream_commit */
			s.push_back(opts.wrong_stream_export_sig ? 1 : 7); /* sh_stream_export */
		}
		if (opts.include_start || opts.add_extra_export) s.push_back(5);
		write_sec(m, 3, s);
	}

	/* Memory section */
	{
		std::vector<uint8_t> s;
		write_uleb(s, 1);
		s.push_back(opts.has_max_pages ? 0x01u : 0x00u);
		write_uleb(s, min_p);
		if (opts.has_max_pages) write_uleb(s, max_p);
		write_sec(m, 5, s);
	}

	/* Global section: g0=bump ptr, g1=dispatch count, g2=stream ptr, g3=stream len */
	{
		std::vector<uint8_t> s;
		write_uleb(s, 4);
		s.insert(s.end(), {0x7F, 0x01, 0x41, 0x10, 0x0B});
		s.insert(s.end(), {0x7F, 0x01, 0x41, 0x00, 0x0B});
		s.insert(s.end(), {0x7F, 0x01, 0x41, 0x00, 0x0B});
		s.insert(s.end(), {0x7F, 0x01, 0x41, 0x00, 0x0B});
		write_sec(m, 6, s);
	}

	/* Export section */
	{
		std::vector<uint8_t> s;
		uint32_t exp_count = 6;
		if (opts.omit_close_export) --exp_count;
		if (opts.include_render_tile) ++exp_count;
		if (opts.include_streams) exp_count += 2u;
		if (opts.add_extra_export) ++exp_count;
		write_uleb(s, exp_count);
		add_export(s, "memory", 2, 0);
		add_export(s, "sh_abi_version", 0, func_base + 0);
		add_export(s, "sh_alloc", 0, func_base + 1);
		add_export(s, "sh_free", 0, func_base + 2);
		add_export(s, "sh_dispatch", 0, func_base + 3);
		uint32_t next_idx = func_base + 5u;
		if (!opts.omit_close_export) add_export(s, "sh_close", 0, func_base + 4);
		if (opts.include_render_tile) add_export(s, "sh_render_tile", 0, next_idx++);
		if (opts.include_streams) {
			add_export(s, "sh_stream_commit", 0, next_idx++);
			add_export(s, "sh_stream_export", 0, next_idx++);
		}
		if (opts.add_extra_export) {
			add_export(s, "extra_fn", 0, next_idx++);
		}
		write_sec(m, 7, s);
	}

	/* Optional Start section */
	if (opts.include_start) {
		std::vector<uint8_t> s;
		uint32_t start_idx = func_base + 5u
			+ (opts.include_render_tile ? 1u : 0u)
			+ (opts.include_streams ? 2u : 0u);
		write_uleb(s, start_idx);
		write_sec(m, 8, s);
	}

	/* Code section */
	{
		std::vector<uint8_t> s;
		write_uleb(s, num_defined);
		auto add_body = [&](const std::vector<uint8_t> &body) {
			write_uleb(s, static_cast<uint32_t>(body.size()));
			s.insert(s.end(), body.begin(), body.end());
		};

		/* sh_abi_version */
		{
			std::vector<uint8_t> b = {0x00, 0x41};
			write_uleb(b, opts.abi_version);
			b.push_back(0x0B);
			add_body(b);
		}

		/* sh_alloc(len): if wrong_alloc_sig use dummy ()->i32 body */
		if (opts.wrong_alloc_sig) {
			add_body({0x00, 0x41, 0x10, 0x0B});
		} else if (opts.growable_alloc) {
			/* Monotonic bump allocator that invokes memory.grow() so tests exercise
			 * JSC WebAssembly.Memory.buffer relocation after every sh_alloc(). */
			std::vector<uint8_t> b = {
				0x01, 0x03, 0x7F, /* locals: 1=p, 2=next, 3=cur_bytes */
				0x23, 0x00, 0x21, 0x01,                                   /* p = g0 */
				0x20, 0x01, 0x20, 0x00, 0x6A,                             /* p + len */
				0x41, 0x07, 0x6A, 0x41, 0x78, 0x71, 0x21, 0x02,           /* next = align8(p + len) */
				0x3F, 0x00, 0x41, 0x80, 0x80, 0x04, 0x6C, 0x21, 0x03,     /* cur_bytes = mem.size * 65536 */
				0x20, 0x02, 0x20, 0x03, 0x4B,                             /* next >u cur_bytes */
				0x04, 0x40,
				  0x20, 0x02, 0x20, 0x03, 0x6B,                           /* next - cur_bytes */
				  0x41, 0xFF, 0xFF, 0x03, 0x6A,                           /* + 65535 */
				  0x41, 0x10, 0x76,                                       /* >> 16 (delta_pages) */
				  0x40, 0x00,                                             /* memory.grow */
				  0x41, 0x7F, 0x46,                                       /* == -1 */
				  0x04, 0x40, 0x41, 0x00, 0x0F, 0x0B,                     /* return 0 on OOM */
				0x0B,
				0x20, 0x02, 0x24, 0x00,                                   /* g0 = next */
				0x20, 0x01, 0x0B                                          /* return p */
			};
			add_body(b);
		} else {
			/* Bump allocator wrapping safely inside memory: */
			std::vector<uint8_t> b = {
				0x01, 0x01, 0x7F,
				0x23, 0x00, 0x21, 0x01,                     /* p = g0 */
				0x20, 0x01, 0x20, 0x00, 0x6A,               /* p + len */
				0x41, 0x07, 0x6A, 0x41, 0x78, 0x71,         /* align up 8 */
				0x24, 0x00,                                 /* g0 = next */
				0x23, 0x00, 0x3F, 0x00, 0x41, 0x80, 0x80, 0x04, 0x6C, /* mem_bytes */
				0x4B,                                       /* g0 >u mem_bytes */
				0x04, 0x40,                                 /* if overflow */
				  0x41, 0x10, 0x21, 0x01,                   /* p = 16 */
				  0x41, 0x10, 0x20, 0x00, 0x6A, 0x24, 0x00, /* g0 = 16 + len */
				0x0B,
				0x20, 0x01, 0x0B                            /* return p */
			};
			add_body(b);
		}

		/* sh_free */
		add_body({0x00, 0x0B});

		/* sh_dispatch(handle=0, op=1, req_ptr=2, req_len=3, resp_ptr=4, resp_cap=5) */
		{
			std::vector<uint8_t> b = {
				0x01, 0x01, 0x7F, /* local 6: i */
				/* Increment global dispatch counter g1 */
				0x23, 0x01, 0x41, 0x01, 0x6A, 0x24, 0x01,
				/* if (op == 2) unreachable */
				0x20, 0x01, 0x41, 0x02, 0x46,
				0x04, 0x40, 0x00, 0x0B,
				/* if (op == 3) infinite loop */
				0x20, 0x01, 0x41, 0x03, 0x46,
				0x04, 0x40, 0x03, 0x40, 0x0C, 0x00, 0x0B, 0x0B,
				/* if (op == 5) write 4-byte LE counter to resp_ptr and return 4 */
				0x20, 0x01, 0x41, 0x05, 0x46,
				0x04, 0x40,
				  0x20, 0x04, 0x23, 0x01, 0x36, 0x02, 0x00,
				  0x41, 0x04, 0x0F,
				0x0B,
				/* op 1 (default): copy req_len bytes from req_ptr to resp_ptr */
				0x02, 0x40, /* block */
				  0x03, 0x40, /* loop */
				    0x20, 0x06, 0x20, 0x03, 0x4F, 0x0D, 0x01, /* i >=u req_len => break */
				    0x20, 0x04, 0x20, 0x06, 0x6A,
				    0x20, 0x02, 0x20, 0x06, 0x6A, 0x2D, 0x00, 0x00,
				    0x3A, 0x00, 0x00,
				    0x20, 0x06, 0x41, 0x01, 0x6A, 0x21, 0x06,
				    0x0C, 0x00,
				  0x0B,
				0x0B,
				0x20, 0x03, /* return req_len */
				0x0B
			};
			add_body(b);
		}

		/* sh_close(handle) -> 0 */
		add_body({0x00, 0x41, 0x00, 0x0B});

		/* Optional sh_render_tile(h=0,x=1,y=2,w=3,ht=4,out_ptr=5,out_cap=6) -> w*ht*4 */
		if (opts.include_render_tile) {
			/* Fill first pixel with RGBA (0x11,0x22,0x33,0xFF) and return out_cap */
			std::vector<uint8_t> b = {
				0x00,
				0x20, 0x05, 0x41, 0x11, 0x3A, 0x00, 0x00,
				0x20, 0x05, 0x41, 0x01, 0x6A, 0x41, 0x22, 0x3A, 0x00, 0x00,
				0x20, 0x05, 0x41, 0x02, 0x6A, 0x41, 0x33, 0x3A, 0x00, 0x00,
				0x20, 0x05, 0x41, 0x03, 0x6A, 0x41, 0x7F, 0x3A, 0x00, 0x00,
				0x20, 0x03, 0x20, 0x04, 0x6C, 0x41, 0x04, 0x6C,
				0x0B
			};
			add_body(b);
		}

		/* Optional sh_stream_commit(handle=0,kind=1,meta_ptr=2,meta_len=3,data_ptr=4,data_len=5,resp_ptr=6,resp_cap=7) -> i32 */
		if (opts.include_streams) {
			if (opts.wrong_stream_commit_sig) {
				add_body({0x00, 0x41, 0x00, 0x0B});
			} else {
				/* if (kind == 99) return -1;
				 * g2 = data_ptr; g3 = data_len;
				 * hash = 17; for i in 0..data_len: hash = hash * 31 + byte[data_ptr + i];
				 * resp[0..20] = LE u32 {handle, kind, meta_len, data_len, hash}; return 20; */
				std::vector<uint8_t> b = {
					0x01, 0x02, 0x7F, /* locals: 8=i, 9=hash */
					0x20, 0x01, 0x41, 0xE3, 0x00, 0x46,       /* kind == 99 (99 = 0xE3 0x00 in SLEB128) */
					0x04, 0x40, 0x41, 0x7F, 0x0F, 0x0B,       /* return -1 */
					0x20, 0x04, 0x24, 0x02,                   /* g2 = data_ptr */
					0x20, 0x05, 0x24, 0x03,                   /* g3 = data_len */
					0x41, 0x11, 0x21, 0x09,                   /* hash = 17 */
					0x02, 0x40,
					  0x03, 0x40,
					    0x20, 0x08, 0x20, 0x05, 0x4F, 0x0D, 0x01, /* i >=u data_len => break */
					    0x20, 0x09, 0x41, 0x1F, 0x6C,             /* hash * 31 */
					    0x20, 0x04, 0x20, 0x08, 0x6A, 0x2D, 0x00, 0x00, /* byte */
					    0x6A, 0x21, 0x09,                         /* hash = hash*31 + byte */
					    0x20, 0x08, 0x41, 0x01, 0x6A, 0x21, 0x08, /* i++ */
					    0x0C, 0x00,
					  0x0B,
					0x0B,
					0x20, 0x06, 0x20, 0x00, 0x36, 0x02, 0x00,       /* resp[0] = handle */
					0x20, 0x06, 0x20, 0x01, 0x36, 0x02, 0x04,       /* resp[4] = kind */
					0x20, 0x06, 0x20, 0x03, 0x36, 0x02, 0x08,       /* resp[8] = meta_len */
					0x20, 0x06, 0x20, 0x05, 0x36, 0x02, 0x0C,       /* resp[12] = data_len */
					0x20, 0x06, 0x20, 0x09, 0x36, 0x02, 0x10,       /* resp[16] = hash */
					0x41, 0x14,                                     /* return 20 */
					0x0B
				};
				add_body(b);
			}
			/* Optional sh_stream_export(handle=0,kind=1,meta_ptr=2,meta_len=3,out_len_ptr=4) -> i32 */
			if (opts.wrong_stream_export_sig) {
				add_body({0x00, 0x41, 0x00, 0x0B});
			} else {
				/* if (kind == 99) return -2;
				 * if (kind == 98) { *out_len_ptr = 0; return 16; }
				 * if (g2 == 0) return -3;
				 * *out_len_ptr = g3; return g2; */
				std::vector<uint8_t> b = {
					0x00,
					0x20, 0x01, 0x41, 0xE3, 0x00, 0x46,       /* kind == 99 */
					0x04, 0x40, 0x41, 0x7E, 0x0F, 0x0B,       /* return -2 */
					0x20, 0x01, 0x41, 0xE2, 0x00, 0x46,       /* kind == 98 */
					0x04, 0x40,
					  0x20, 0x04, 0x41, 0x00, 0x36, 0x02, 0x00,
					  0x41, 0x10, 0x0F,
					0x0B,
					0x23, 0x02, 0x41, 0x00, 0x46,             /* g2 == 0 */
					0x04, 0x40, 0x41, 0x7D, 0x0F, 0x0B,       /* return -3 */
					0x20, 0x04, 0x23, 0x03, 0x36, 0x02, 0x00, /* *out_len_ptr = g3 */
					0x23, 0x02,                               /* return g2 */
					0x0B
				};
				add_body(b);
			}
		}

		/* Optional dummy func for start or extra export */
		if (opts.include_start || opts.add_extra_export) {
			add_body({0x00, 0x0B});
		}
		write_sec(m, 10, s);
	}

	/* Optional large data section for 128 MiB stress module */
	if (opts.data_pad_bytes > 0) {
		m.push_back(11);
		std::vector<uint8_t> hdr;
		write_uleb(hdr, 1);
		hdr.push_back(0x00);
		hdr.insert(hdr.end(), {0x41, 0x80, 0x80, 0x04, 0x0B}); /* offset 65536 */
		write_uleb(hdr, static_cast<uint32_t>(opts.data_pad_bytes));
		write_uleb(m, static_cast<uint32_t>(hdr.size() + opts.data_pad_bytes));
		m.insert(m.end(), hdr.begin(), hdr.end());
		m.resize(m.size() + opts.data_pad_bytes, 0xA5);
	}

	return m;
}

struct TestPkg {
	uint8_t manifest[220] = {};
	std::vector<uint8_t> data_fork;
	uint32_t pef_len = 0;
	uint32_t payload_offset = 0;
	uint32_t payload_len = 0;
	std::string canonical_hex;
	std::string package_id;
};

TestPkg build_package(const std::string &pkg_id, const std::vector<uint8_t> &wasm,
                      uint16_t opt_features = 0, uint32_t req_mem_mib = 64,
                      uint32_t req_timeout_ms = 2000, size_t pef_total_len = 0) {
	TestPkg pkg;
	pkg.package_id = pkg_id;
	std::vector<uint8_t> pef = {'J', 'o', 'y', '!', 'p', 'e', 'f', 'f', 'p', 'w', 'p', 'c', 0x01};
	if (pef_total_len > pef.size()) pef.resize(pef_total_len, 0x5Au);
	pkg.pef_len = static_cast<uint32_t>(pef.size());
	pkg.payload_offset = (pkg.pef_len + 7u) & ~7u;
	pkg.payload_len = static_cast<uint32_t>(wasm.size());

	pkg.data_fork.reserve(pkg.payload_offset + pkg.payload_len);
	pkg.data_fork.insert(pkg.data_fork.end(), pef.begin(), pef.end());
	pkg.data_fork.resize(pkg.payload_offset, 0x00);
	pkg.data_fork.insert(pkg.data_fork.end(), wasm.begin(), wasm.end());

	uint8_t pef_sha[32] = {}, pay_sha[32] = {}, canon[32] = {};
	sha256_buf(pef.data(), pef.size(), pef_sha);
	sha256_buf(wasm.data(), wasm.size(), pay_sha);

	std::memcpy(pkg.manifest + NS_HYBRID_MAN_OFF_MAGIC, "SHM1", 4);
	wr_u16_be(pkg.manifest + NS_HYBRID_MAN_OFF_FORMAT_MAJOR, NS_HYBRID_MANIFEST_FORMAT_MAJ);
	wr_u16_be(pkg.manifest + NS_HYBRID_MAN_OFF_FORMAT_MINOR, NS_HYBRID_MANIFEST_FORMAT_MIN);
	wr_u16_be(pkg.manifest + NS_HYBRID_MAN_OFF_HEADER_LEN, 220);
	wr_u16_be(pkg.manifest + NS_HYBRID_MAN_OFF_FLAGS, 0);
	wr_u16_be(pkg.manifest + NS_HYBRID_MAN_OFF_REQ_FEATURES, 0);
	wr_u16_be(pkg.manifest + NS_HYBRID_MAN_OFF_OPT_FEATURES, opt_features);
	wr_u16_be(pkg.manifest + NS_HYBRID_MAN_OFF_MIN_SDK_MAJ, 1);
	wr_u16_be(pkg.manifest + NS_HYBRID_MAN_OFF_MIN_SDK_MIN, 0);
	wr_u16_be(pkg.manifest + NS_HYBRID_MAN_OFF_MIN_RT_MAJ, 1);
	wr_u16_be(pkg.manifest + NS_HYBRID_MAN_OFF_MIN_RT_MIN, 0);
	wr_u16_be(pkg.manifest + NS_HYBRID_MAN_OFF_MOD_ABI_MAJ, NS_HYBRID_MODULE_ABI_MAJOR);
	wr_u16_be(pkg.manifest + NS_HYBRID_MAN_OFF_MOD_ABI_MIN, NS_HYBRID_MODULE_ABI_MINOR);
	wr_u32_be(pkg.manifest + NS_HYBRID_MAN_OFF_PEF_OFFSET, 0);
	wr_u32_be(pkg.manifest + NS_HYBRID_MAN_OFF_PEF_LENGTH, pkg.pef_len);
	wr_u32_be(pkg.manifest + NS_HYBRID_MAN_OFF_PAYLOAD_OFFSET, pkg.payload_offset);
	wr_u32_be(pkg.manifest + NS_HYBRID_MAN_OFF_PAYLOAD_LENGTH, pkg.payload_len);
	wr_u32_be(pkg.manifest + NS_HYBRID_MAN_OFF_REQ_MEM_MIB, req_mem_mib);
	wr_u32_be(pkg.manifest + NS_HYBRID_MAN_OFF_REQ_TIMEOUT_MS, req_timeout_ms);
	std::memcpy(pkg.manifest + NS_HYBRID_MAN_OFF_PEF_SHA256, pef_sha, 32);
	std::memcpy(pkg.manifest + NS_HYBRID_MAN_OFF_PAYLOAD_SHA256, pay_sha, 32);
	std::memcpy(pkg.manifest + NS_HYBRID_MAN_OFF_PACKAGE_ID, pkg_id.data(), pkg_id.size());
	const char *ver = "1.0.0";
	std::memcpy(pkg.manifest + NS_HYBRID_MAN_OFF_APP_VERSION, ver, std::strlen(ver));
	wr_u32_be(pkg.manifest + NS_HYBRID_MAN_OFF_SIG_OFFSET, 0);
	wr_u32_be(pkg.manifest + NS_HYBRID_MAN_OFF_SIG_LENGTH, 0);

	HybridBroker::compute_canonical_digest(pkg.manifest, pef_sha, pay_sha, canon);
	pkg.canonical_hex = HybridBroker::hex_encode(canon, 32);
	return pkg;
}

struct StoreEntry {
	std::string digest;
	std::string package_id;
	std::string status;
	std::string tier = "local_dev";
	uint32_t max_mem_mib = 256;
	uint32_t max_timeout_ms = 5000;
	bool allow_tiles = false;
};

void write_store(const std::vector<StoreEntry> &entries) {
	std::string tmp = g_store_path + ".tmp";
	std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
	ofs << "{\"entries\":[";
	for (size_t i = 0; i < entries.size(); ++i) {
		const auto &e = entries[i];
		if (i) ofs << ",";
		ofs << "{\"package_digest\":\"" << e.digest << "\","
		    << "\"package_id\":\"" << e.package_id << "\","
		    << "\"status\":\"" << e.status << "\","
		    << "\"trust_tier\":\"" << e.tier << "\","
		    << "\"max_mem_mib\":" << e.max_mem_mib << ","
		    << "\"max_timeout_ms\":" << e.max_timeout_ms << ","
		    << "\"allow_tiles\":" << (e.allow_tiles ? "true" : "false") << "}";
	}
	ofs << "]}\n";
	ofs.close();
	assert(std::rename(tmp.c_str(), g_store_path.c_str()) == 0);
}

void upload_slice(HybridBroker &broker, uint32_t epoch, uint32_t sid, uint32_t sgen,
                  uint16_t flags, const uint8_t *bytes, size_t len) {
	size_t off = 0;
	while (off < len) {
		size_t chunk = std::min<size_t>(NS_HYBRID_MAX_CHUNK_BYTES, len - off);
		auto r = broker.open_chunk(epoch, sid, sgen, flags, static_cast<uint32_t>(off),
		                           bytes + off, static_cast<uint32_t>(chunk));
		assert(r.d0 == NS_HYBRID_REPLY_OK_BASE);
		off += chunk;
	}
}

void upload_all(HybridBroker &broker, uint32_t epoch, uint32_t sid, uint32_t sgen,
                const TestPkg &pkg, const uint8_t *pef_override = nullptr,
                const uint8_t *payload_override = nullptr) {
	const uint8_t *pef_ptr = pef_override ? pef_override : pkg.data_fork.data();
	const uint8_t *pay_ptr = payload_override ? payload_override : (pkg.data_fork.data() + pkg.payload_offset);
	upload_slice(broker, epoch, sid, sgen, 0u, pef_ptr, pkg.pef_len);
	upload_slice(broker, epoch, sid, sgen, 1u, pay_ptr, pkg.payload_len);
}

HybridBrokerReply wait_poll_event(HybridBroker &broker, uint32_t epoch, uint32_t sid,
                                  uint32_t sgen, uint32_t out_cap, int timeout_ms = 10000) {
	auto dl = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
	while (std::chrono::steady_clock::now() < dl) {
		auto r = broker.poll(epoch, sid, sgen, out_cap);
		if (r.d0 != HYBRID_ERR_NO_DATA) return r;
		usleep(2000);
	}
	assert(!"wait_poll_event timed out");
	return {};
}

bool wait_pid_dead(pid_t pid, int timeout_ms = 2000) {
	if (pid <= 0) return true;
	auto dl = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
	while (std::chrono::steady_clock::now() < dl) {
		if (::kill(pid, 0) < 0 && errno == ESRCH) return true;
		usleep(2000);
	}
	return ::kill(pid, 0) < 0 && errno == ESRCH;
}

HybridBrokerConfig make_cfg(uint32_t max_upload_bytes = 0) {
	HybridBrokerConfig cfg;
	cfg.initial_boot_epoch = 1;
	cfg.approval_store_path = g_store_path;
	cfg.worker_bin_path = g_worker_bin;
	cfg.worker_sb_path = g_worker_sb;
	cfg.max_upload_bytes = max_upload_bytes;
	return cfg;
}

std::pair<uint32_t, uint32_t> open_and_wait_ready(HybridBroker &broker, uint32_t epoch,
                                                  const TestPkg &pkg) {
	auto ob = broker.open_begin(epoch, pkg.manifest, pkg.pef_len, pkg.payload_len);
	assert(ob.d0 == NS_HYBRID_REPLY_OK_BASE);
	uint32_t sid = ob.d1, sgen = ob.d2;
	upload_all(broker, epoch, sid, sgen, pkg);
	auto oc = broker.open_commit(epoch, sid, sgen);
	assert(oc.d0 == NS_HYBRID_REPLY_OK_BASE);
	auto ev = wait_poll_event(broker, epoch, sid, sgen, 4096, 15000);
	assert(ev.d0 == HYBRID_EVT_OPEN_READY);
	assert(ev.d1 == sid);
	assert(ev.d2 == NS_HYBRID_S1_MODULE_ABI_VER);
	assert(ev.d3 == 0u);
	return {sid, sgen};
}

void test_rejections_before_exec() {
	std::vector<StoreEntry> store;
	HybridBroker broker(make_cfg());
	const uint32_t epoch = 1;

	/* 1. Malformed manifests */
	{
		auto pkg = build_package("test.app", build_wasm());
		uint8_t bad_magic[220]; std::memcpy(bad_magic, pkg.manifest, 220);
		bad_magic[0] = 'X';
		assert(broker.open_begin(epoch, bad_magic, pkg.pef_len, pkg.payload_len).d0 == HYBRID_ERR_MALFORMED);

		uint8_t bad_ver_v4[220]; std::memcpy(bad_ver_v4, pkg.manifest, 220);
		wr_u16_be(bad_ver_v4 + NS_HYBRID_MAN_OFF_FORMAT_MAJOR, 0);
		wr_u16_be(bad_ver_v4 + NS_HYBRID_MAN_OFF_FORMAT_MINOR, 4);
		assert(broker.open_begin(epoch, bad_ver_v4, pkg.pef_len, pkg.payload_len).d0 == HYBRID_ERR_BAD_VERSION);

		uint8_t bad_ver_v3[220]; std::memcpy(bad_ver_v3, pkg.manifest, 220);
		wr_u16_be(bad_ver_v3 + NS_HYBRID_MAN_OFF_FORMAT_MAJOR, 0);
		wr_u16_be(bad_ver_v3 + NS_HYBRID_MAN_OFF_FORMAT_MINOR, 3);
		assert(broker.open_begin(epoch, bad_ver_v3, pkg.pef_len, pkg.payload_len).d0 == HYBRID_ERR_BAD_VERSION);

		uint8_t bad_ver[220]; std::memcpy(bad_ver, pkg.manifest, 220);
		wr_u16_be(bad_ver + NS_HYBRID_MAN_OFF_FORMAT_MAJOR, 0);
		wr_u16_be(bad_ver + NS_HYBRID_MAN_OFF_FORMAT_MINOR, 2);
		assert(broker.open_begin(epoch, bad_ver, pkg.pef_len, pkg.payload_len).d0 == HYBRID_ERR_BAD_VERSION);

		uint8_t bad_ver_v1[220]; std::memcpy(bad_ver_v1, pkg.manifest, 220);
		wr_u16_be(bad_ver_v1 + NS_HYBRID_MAN_OFF_FORMAT_MAJOR, 0);
		wr_u16_be(bad_ver_v1 + NS_HYBRID_MAN_OFF_FORMAT_MINOR, 1);
		assert(broker.open_begin(epoch, bad_ver_v1, pkg.pef_len, pkg.payload_len).d0 == HYBRID_ERR_BAD_VERSION);

		uint8_t bad_opt[220]; std::memcpy(bad_opt, pkg.manifest, 220);
		wr_u16_be(bad_opt + NS_HYBRID_MAN_OFF_OPT_FEATURES, 0x0004u);
		assert(broker.open_begin(epoch, bad_opt, pkg.pef_len, pkg.payload_len).d0 == HYBRID_ERR_MALFORMED);

		uint8_t bad_sig[220]; std::memcpy(bad_sig, pkg.manifest, 220);
		wr_u32_be(bad_sig + NS_HYBRID_MAN_OFF_SIG_LENGTH, 16);
		assert(broker.open_begin(epoch, bad_sig, pkg.pef_len, pkg.payload_len).d0 == HYBRID_ERR_MALFORMED);

		uint8_t bad_req[220]; std::memcpy(bad_req, pkg.manifest, 220);
		wr_u16_be(bad_req + NS_HYBRID_MAN_OFF_REQ_FEATURES, 1);
		assert(broker.open_begin(epoch, bad_req, pkg.pef_len, pkg.payload_len).d0 == HYBRID_ERR_MALFORMED);
	}

	/* 2. Altered PEF byte and altered payload byte */
	{
		auto pkg = build_package("test.app", build_wasm());
		store = {{pkg.canonical_hex, pkg.package_id, "approved"}};
		write_store(store);

		auto ob1 = broker.open_begin(epoch, pkg.manifest, pkg.pef_len, pkg.payload_len);
		assert(ob1.d0 == NS_HYBRID_REPLY_OK_BASE);
		auto bad_pef = pkg.data_fork; bad_pef[0] ^= 0x01;
		upload_all(broker, epoch, ob1.d1, ob1.d2, pkg, bad_pef.data(), nullptr);
		assert(broker.open_commit(epoch, ob1.d1, ob1.d2).d0 == HYBRID_ERR_MALFORMED);
		assert(broker.worker_pid_for_test(ob1.d1, ob1.d2) == -1);

		auto ob2 = broker.open_begin(epoch, pkg.manifest, pkg.pef_len, pkg.payload_len);
		assert(ob2.d0 == NS_HYBRID_REPLY_OK_BASE);
		auto bad_pay = pkg.data_fork; bad_pay.back() ^= 0x01;
		upload_all(broker, epoch, ob2.d1, ob2.d2, pkg, nullptr, bad_pay.data() + pkg.payload_offset);
		assert(broker.open_commit(epoch, ob2.d1, ob2.d2).d0 == HYBRID_ERR_MALFORMED);
		assert(broker.worker_pid_for_test(ob2.d1, ob2.d2) == -1);

		/* open_chunk flags validation: reject unknown flags (2), out-of-order offset, missing payload */
		auto ob3 = broker.open_begin(epoch, pkg.manifest, pkg.pef_len, pkg.payload_len);
		assert(ob3.d0 == NS_HYBRID_REPLY_OK_BASE);
		assert(broker.open_chunk(epoch, ob3.d1, ob3.d2, 2u, 0, pkg.data_fork.data(), 1).d0 == HYBRID_ERR_MALFORMED);
		assert(broker.open_chunk(epoch, ob3.d1, ob3.d2, 0u, 1, pkg.data_fork.data(), 1).d0 == HYBRID_ERR_MALFORMED);
		upload_slice(broker, epoch, ob3.d1, ob3.d2, 0u, pkg.data_fork.data(), pkg.pef_len);
		assert(broker.open_commit(epoch, ob3.d1, ob3.d2).d0 == HYBRID_ERR_MALFORMED);
	}

	/* 3. Unapproved, pending, and revoked digests rejected BEFORE spawning worker */
	{
		auto pkg_u = build_package("test.unapproved", build_wasm());
		auto pkg_p = build_package("test.pending", build_wasm());
		auto pkg_r = build_package("test.revoked", build_wasm());
		write_store({
			{pkg_p.canonical_hex, pkg_p.package_id, "pending"},
			{pkg_r.canonical_hex, pkg_r.package_id, "revoked"},
		});

		auto try_commit = [&](const TestPkg &p) {
			auto ob = broker.open_begin(epoch, p.manifest, p.pef_len, p.payload_len);
			assert(ob.d0 == NS_HYBRID_REPLY_OK_BASE);
			upload_all(broker, epoch, ob.d1, ob.d2, p);
			auto r = broker.open_commit(epoch, ob.d1, ob.d2);
			assert(broker.worker_pid_for_test(ob.d1, ob.d2) == -1);
			return r.d0;
		};
		assert(try_commit(pkg_u) == HYBRID_ERR_UNAPPROVED);
		assert(try_commit(pkg_p) == HYBRID_ERR_PENDING_APPROVAL);
		assert(try_commit(pkg_r) == HYBRID_ERR_REVOKED);
	}

	/* 4. Static Wasm validator rejections (all approved in store, rejected by worker validator) */
	auto expect_open_error = [&](const char *name, const WasmOpts &opts, uint32_t expected_code) {
		uint16_t feats = (opts.include_render_tile ? HYBRID_FEAT_VIEWPORT_TILES : 0u) |
		                 (opts.include_streams ? HYBRID_FEAT_STREAMS : 0u);
		auto pkg = build_package(std::string("test.") + name, build_wasm(opts), feats);
		write_store({{pkg.canonical_hex, pkg.package_id, "approved", "local_dev", 256, 5000, opts.include_render_tile}});
		auto ob = broker.open_begin(epoch, pkg.manifest, pkg.pef_len, pkg.payload_len);
		assert(ob.d0 == NS_HYBRID_REPLY_OK_BASE);
		upload_all(broker, epoch, ob.d1, ob.d2, pkg);
		auto oc = broker.open_commit(epoch, ob.d1, ob.d2);
		assert(oc.d0 == NS_HYBRID_REPLY_OK_BASE);
		auto ev = wait_poll_event(broker, epoch, ob.d1, ob.d2, 1024);
		assert(ev.d0 == HYBRID_EVT_JOB_ERROR);
		assert(ev.d2 == expected_code);
		auto ev2 = wait_poll_event(broker, epoch, ob.d1, ob.d2, 1024);
		assert(ev2.d0 == HYBRID_EVT_SESSION_CLOSED);
		assert(broker.close_session(epoch, ob.d1, ob.d2).d0 == NS_HYBRID_REPLY_OK_BASE);
	};

	{ WasmOpts o; o.include_import = true;    expect_open_error("import", o, HYBRID_ERR_CODE_MALFORMED); }
	{ WasmOpts o; o.include_start = true;     expect_open_error("start", o, HYBRID_ERR_CODE_MALFORMED); }
	{ WasmOpts o; o.omit_close_export = true; expect_open_error("miss_exp", o, HYBRID_ERR_CODE_MALFORMED); }
	{ WasmOpts o; o.add_extra_export = true;  expect_open_error("extra_exp", o, HYBRID_ERR_CODE_MALFORMED); }
	{ WasmOpts o; o.wrong_alloc_sig = true;   expect_open_error("bad_sig", o, HYBRID_ERR_CODE_MALFORMED); }
	{ WasmOpts o; o.has_max_pages = false;    expect_open_error("no_max", o, HYBRID_ERR_CODE_MALFORMED); }
	{ WasmOpts o; o.abi_version = 4;          expect_open_error("bad_abi_v4", o, HYBRID_ERR_CODE_BAD_VERSION); }
	{ WasmOpts o; o.abi_version = 3;          expect_open_error("bad_abi_v3", o, HYBRID_ERR_CODE_BAD_VERSION); }
	{ WasmOpts o; o.include_streams = true; o.wrong_stream_commit_sig = true;
	  expect_open_error("bad_sc_sig", o, HYBRID_ERR_CODE_MALFORMED); }
	{ WasmOpts o; o.include_streams = true; o.wrong_stream_export_sig = true;
	  expect_open_error("bad_se_sig", o, HYBRID_ERR_CODE_MALFORMED); }

	/* 5. Exact feature export matrix: feat=0 (6), feat=1 (7), feat=2 (8), feat=3 (9). */
	for (uint16_t feat = 0; feat <= 3; ++feat) {
		WasmOpts o;
		o.include_render_tile = (feat & HYBRID_FEAT_VIEWPORT_TILES) != 0;
		o.include_streams = (feat & HYBRID_FEAT_STREAMS) != 0;
		auto pkg = build_package(std::string("test.feat") + std::to_string(feat), build_wasm(o), feat);
		write_store({{pkg.canonical_hex, pkg.package_id, "approved", "local_dev", 256, 5000, o.include_render_tile}});
		auto [sid, sgen] = open_and_wait_ready(broker, epoch, pkg);
		assert(broker.close_session(epoch, sid, sgen).d0 == NS_HYBRID_REPLY_OK_BASE);
	}

	std::printf("PASS hybrid_broker_test: pre-exec_and_static_wasm_rejections (22 cases)\n");
}

void test_dynamic_approval_and_tiles() {
	write_store({}); /* Start empty */
	HybridBroker broker(make_cfg());
	const uint32_t epoch = 1;

	WasmOpts opts;
	opts.include_render_tile = true;
	auto pkg = build_package("test.dynamic", build_wasm(opts), NS_HYBRID_MANIFEST_OPT_TILES);

	/* Unapproved at first */
	auto ob = broker.open_begin(epoch, pkg.manifest, pkg.pef_len, pkg.payload_len);
	assert(ob.d0 == NS_HYBRID_REPLY_OK_BASE);
	upload_all(broker, epoch, ob.d1, ob.d2, pkg);
	assert(broker.open_commit(epoch, ob.d1, ob.d2).d0 == HYBRID_ERR_UNAPPROVED);

	/* Approve digest on disk WITHOUT rebuilding host */
	write_store({{pkg.canonical_hex, pkg.package_id, "approved", "local_dev", 256, 5000, true}});
	auto [sid, sgen] = open_and_wait_ready(broker, epoch, pkg);

	/* Execute dispatch echo */
	const uint8_t msg[] = "HelloHybrid02";
	auto sub = broker.submit(epoch, sid, sgen, 1, 10, 0, 1, msg, sizeof(msg) - 1);
	assert(sub.d0 == NS_HYBRID_REPLY_OK_BASE);
	auto ev = wait_poll_event(broker, epoch, sid, sgen, 1024);
	if (ev.d0 != HYBRID_EVT_JOB_REPLY) {
		std::fprintf(stderr, "dispatch failed: d0=0x%08x d1=%u d2=%u d3=%u\n", ev.d0, ev.d1, ev.d2, ev.d3);
	}
	assert(ev.d0 == HYBRID_EVT_JOB_REPLY);
	assert(ev.d1 == 1 && ev.d2 == 1); /* rev 1 */
	assert(ev.guest_write_bytes.size() == sizeof(msg) - 1);
	assert(std::memcmp(ev.guest_write_bytes.data(), msg, sizeof(msg) - 1) == 0);

	/* poll out_cap > 262144 must be rejected */
	assert(broker.poll(epoch, sid, sgen, 262145u).d0 == HYBRID_ERR_MALFORMED);

	/* Pre-open RENDER_TILE (viewport_gen == 0) must be rejected with STALE_SESSION. */
	assert(broker.render_tile(epoch, sid, sgen, 0u, 88, 10, 0, 0, 256, 256).d0 == HYBRID_ERR_STALE_SESSION);
	assert(broker.render_tile(epoch, sid, sgen, 1u, 89, 10, 0, 0, 256, 256).d0 == HYBRID_ERR_STALE_SESSION);

	/* Render 4 sequential 256x256 RGBA8 tiles with max_inflight=2, proving credits replenish. */
	auto vp = broker.viewport_open(epoch, sid, sgen, 512, 512, 256, 2);
	assert(vp.d0 == NS_HYBRID_REPLY_OK_BASE && vp.d1 == 1u && vp.d2 == 2u);
	const uint32_t vp_gen = vp.d1;
	/* Stale/wrong viewport_gen on RENDER_TILE rejected with STALE_SESSION. */
	assert(broker.render_tile(epoch, sid, sgen, 0u, 87, 10, 0, 0, 256, 256).d0 == HYBRID_ERR_STALE_SESSION);
	assert(broker.render_tile(epoch, sid, sgen, vp_gen + 1u, 86, 10, 0, 0, 256, 256).d0 == HYBRID_ERR_STALE_SESSION);
	/* Invalid dimensions rejected with MALFORMED. */
	assert(broker.render_tile(epoch, sid, sgen, vp_gen, 90, 10, 0, 0, 0, 256).d0 == HYBRID_ERR_MALFORMED);
	assert(broker.render_tile(epoch, sid, sgen, vp_gen, 91, 10, 0, 0, 257, 256).d0 == HYBRID_ERR_MALFORMED);

	/* Fill both inflight slots; 3rd before ACK must return BUSY. */
	auto rt1 = broker.render_tile(epoch, sid, sgen, vp_gen, 2, 10, 0, 0, 256, 256);
	assert(rt1.d0 == NS_HYBRID_REPLY_OK_BASE && rt1.d1 == 2u && rt1.d2 == vp_gen && rt1.d3 == 0u);
	auto rt2 = broker.render_tile(epoch, sid, sgen, vp_gen, 3, 10, 256, 0, 256, 256);
	assert(rt2.d0 == NS_HYBRID_REPLY_OK_BASE && rt2.d1 == 3u && rt2.d2 == vp_gen && rt2.d3 == 0u);
	assert(broker.render_tile(epoch, sid, sgen, vp_gen, 4, 10, 0, 256, 256, 256).d0 == HYBRID_ERR_BUSY);

	/* Bogus TILE_ACK before any frame is issued must fail MALFORMED and not free credits. */
	assert(broker.tile_ack(epoch, sid, sgen, vp_gen, 999u).d0 == HYBRID_ERR_MALFORMED);
	assert(broker.render_tile(epoch, sid, sgen, vp_gen, 4, 10, 0, 256, 256, 256).d0 == HYBRID_ERR_BUSY);

	auto tev1 = wait_poll_event(broker, epoch, sid, sgen, NS_HYBRID_POLL_MAX_CAP);
	assert(tev1.d0 == HYBRID_EVT_TILE_FRAME && tev1.d1 == vp_gen && tev1.d2 == 1u &&
	       tev1.d3 == NS_HYBRID_TILE_RGBA8_BYTES &&
	       tev1.guest_write_bytes.size() == NS_HYBRID_TILE_RGBA8_BYTES);
	assert(tev1.guest_write_bytes[0] == 0x11 && tev1.guest_write_bytes[1] == 0x22 &&
	       tev1.guest_write_bytes[2] == 0x33 && tev1.guest_write_bytes[3] == 0xFF);
	auto ack1 = broker.tile_ack(epoch, sid, sgen, tev1.d1, tev1.d2);
	assert(ack1.d0 == NS_HYBRID_REPLY_OK_BASE && ack1.d1 == 1u);
	/* Duplicate TILE_ACK rejected with MALFORMED and does NOT decrement tile_inflight. */
	assert(broker.tile_ack(epoch, sid, sgen, tev1.d1, tev1.d2).d0 == HYBRID_ERR_MALFORMED);

	/* Credit replenished: tile 3 succeeds. */
	auto rt3 = broker.render_tile(epoch, sid, sgen, vp_gen, 4, 10, 0, 256, 256, 256);
	assert(rt3.d0 == NS_HYBRID_REPLY_OK_BASE && rt3.d1 == 4u && rt3.d2 == vp_gen);
	/* Still at max_inflight=2 (proves duplicate ack1 did not free an extra slot). */
	assert(broker.render_tile(epoch, sid, sgen, vp_gen, 5, 10, 256, 256, 256, 256).d0 == HYBRID_ERR_BUSY);

	auto tev2 = wait_poll_event(broker, epoch, sid, sgen, NS_HYBRID_POLL_MAX_CAP);
	assert(tev2.d0 == HYBRID_EVT_TILE_FRAME && tev2.d1 == vp_gen && tev2.d2 == 2u &&
	       tev2.d3 == NS_HYBRID_TILE_RGBA8_BYTES);
	auto ack2 = broker.tile_ack(epoch, sid, sgen, tev2.d1, tev2.d2);
	assert(ack2.d0 == NS_HYBRID_REPLY_OK_BASE && ack2.d1 == 1u);

	/* Credit replenished again: tile 4 succeeds. */
	auto rt4 = broker.render_tile(epoch, sid, sgen, vp_gen, 5, 10, 256, 256, 256, 256);
	assert(rt4.d0 == NS_HYBRID_REPLY_OK_BASE && rt4.d1 == 5u && rt4.d2 == vp_gen);

	auto tev3 = wait_poll_event(broker, epoch, sid, sgen, NS_HYBRID_POLL_MAX_CAP);
	assert(tev3.d0 == HYBRID_EVT_TILE_FRAME && tev3.d1 == vp_gen && tev3.d2 == 3u &&
	       tev3.d3 == NS_HYBRID_TILE_RGBA8_BYTES);
	assert(broker.tile_ack(epoch, sid, sgen, tev3.d1, tev3.d2).d1 == 1u);
	auto tev4 = wait_poll_event(broker, epoch, sid, sgen, NS_HYBRID_POLL_MAX_CAP);
	assert(tev4.d0 == HYBRID_EVT_TILE_FRAME && tev4.d1 == vp_gen && tev4.d2 == 4u &&
	       tev4.d3 == NS_HYBRID_TILE_RGBA8_BYTES);
	assert(broker.tile_ack(epoch, sid, sgen, tev4.d1, tev4.d2).d1 == 2u);

	/* Resize (VIEWPORT_OPEN bumping gen 1->2): in-flight gen-1 tile is dropped cleanly
	 * without touching gen-2 credits or emitting a stale TILE_FRAME. */
	assert(broker.render_tile(epoch, sid, sgen, vp_gen, 6, 10, 0, 0, 256, 256).d0 == NS_HYBRID_REPLY_OK_BASE);
	auto vp2 = broker.viewport_open(epoch, sid, sgen, 1024, 1024, 256, 2);
	assert(vp2.d0 == NS_HYBRID_REPLY_OK_BASE && vp2.d1 == vp_gen + 1u);
	const uint32_t vp2_gen = vp2.d1;
	assert(broker.render_tile(epoch, sid, sgen, vp2_gen, 7, 10, 0, 0, 256, 256).d0 == NS_HYBRID_REPLY_OK_BASE);
	assert(broker.render_tile(epoch, sid, sgen, vp2_gen, 8, 10, 256, 0, 256, 256).d0 == NS_HYBRID_REPLY_OK_BASE);
	/* Both gen-2 slots are full (stale gen-1 drop must not touch them). */
	auto tev_g2_a = wait_poll_event(broker, epoch, sid, sgen, NS_HYBRID_POLL_MAX_CAP);
	assert(tev_g2_a.d0 == HYBRID_EVT_TILE_FRAME && tev_g2_a.d1 == vp2_gen);
	auto tev_g2_b = wait_poll_event(broker, epoch, sid, sgen, NS_HYBRID_POLL_MAX_CAP);
	assert(tev_g2_b.d0 == HYBRID_EVT_TILE_FRAME && tev_g2_b.d1 == vp2_gen);
	/* Stale gen-1 ACK is rejected. */
	assert(broker.tile_ack(epoch, sid, sgen, vp_gen, 1u).d0 == HYBRID_ERR_STALE_SESSION);
	/* Still BUSY until gen-2 tiles are acked. */
	assert(broker.render_tile(epoch, sid, sgen, vp2_gen, 9, 10, 0, 256, 256, 256).d0 == HYBRID_ERR_BUSY);
	assert(broker.tile_ack(epoch, sid, sgen, vp2_gen, tev_g2_a.d2).d1 == 1u);
	assert(broker.tile_ack(epoch, sid, sgen, vp2_gen, tev_g2_b.d2).d1 == 2u);

	/* Ensure viewport_open tightened bounds match bridge. */
	assert(broker.viewport_open(epoch, sid, sgen, 512, 512, 128, 2).d0 == HYBRID_ERR_MALFORMED);
	assert(broker.viewport_open(epoch, sid, sgen, 512, 512, 256, 3).d0 == HYBRID_ERR_MALFORMED);

	assert(broker.close_session(epoch, sid, sgen).d0 == NS_HYBRID_REPLY_OK_BASE);
	std::printf("PASS hybrid_broker_test: dynamic_approval_without_rebuild_and_4seq_tile_credits\n");
}

void test_concurrent_mixed_sessions() {
	WasmOpts tile_opts;
	tile_opts.include_render_tile = true;
	auto pkg_tile = build_package("test.mixed.tiles", build_wasm(tile_opts), NS_HYBRID_MANIFEST_OPT_TILES);

	WasmOpts echo_opts;
	echo_opts.include_render_tile = false;
	auto pkg_echo = build_package("test.mixed.echo", build_wasm(echo_opts), 0);

	write_store({
		{pkg_tile.canonical_hex, pkg_tile.package_id, "approved", "local_dev", 256, 5000, true},
		{pkg_echo.canonical_hex, pkg_echo.package_id, "approved", "local_dev", 256, 5000, false},
	});

	HybridBroker broker(make_cfg());
	const uint32_t epoch = 1;
	auto [s1, g1] = open_and_wait_ready(broker, epoch, pkg_tile);
	auto [s2, g2] = open_and_wait_ready(broker, epoch, pkg_echo);
	assert(s1 != s2);

	/* Session 1 (allow_tiles=true): open viewport + render 256x256 RGBA8 tile. */
	auto vp = broker.viewport_open(epoch, s1, g1, 256, 256, 256, 2);
	assert(vp.d0 == NS_HYBRID_REPLY_OK_BASE);
	auto rt = broker.render_tile(epoch, s1, g1, vp.d1, 10, 1, 0, 0, 256, 256);
	assert(rt.d0 == NS_HYBRID_REPLY_OK_BASE && rt.d1 == 10u && rt.d2 == vp.d1 && rt.d3 == 0u);

	/* Session 2 (allow_tiles=false): text/byte reply works, RENDER_TILE refused with UNAPPROVED. */
	const uint8_t msg[] = "mixed-session-echo-0.3";
	assert(broker.submit(epoch, s2, g2, 20, 2, 0, 1, msg, sizeof(msg) - 1).d0 == NS_HYBRID_REPLY_OK_BASE);
	assert(broker.render_tile(epoch, s2, g2, 0u, 21, 2, 0, 0, 256, 256).d0 == HYBRID_ERR_UNAPPROVED);

	auto tev = wait_poll_event(broker, epoch, s1, g1, NS_HYBRID_POLL_MAX_CAP);
	assert(tev.d0 == HYBRID_EVT_TILE_FRAME && tev.d1 == vp.d1 && tev.d2 == 1u &&
	       tev.d3 == NS_HYBRID_TILE_RGBA8_BYTES &&
	       tev.guest_write_bytes.size() == NS_HYBRID_TILE_RGBA8_BYTES);
	assert(broker.tile_ack(epoch, s1, g1, tev.d1, tev.d2).d1 == 2u);

	auto eev = wait_poll_event(broker, epoch, s2, g2, 1024);
	assert(eev.d0 == HYBRID_EVT_JOB_REPLY && eev.d1 == 20u && eev.d2 == 1u &&
	       eev.d3 == sizeof(msg) - 1 &&
	       std::memcmp(eev.guest_write_bytes.data(), msg, sizeof(msg) - 1) == 0);

	assert(broker.close_session(epoch, s1, g1).d0 == NS_HYBRID_REPLY_OK_BASE);
	assert(broker.close_session(epoch, s2, g2).d0 == NS_HYBRID_REPLY_OK_BASE);
	std::printf("PASS hybrid_broker_test: concurrent_mixed_sessions_tiles_and_echo\n");
}

void test_stress_128mib() {
	/* Match HybridProbe-s1-128m.dsk: 88,890-byte PEF + exact 134,217,728-byte (128 MiB) Wasm. */
	WasmOpts opts;
	opts.data_pad_bytes = 128u * 1024u * 1024u - 1024u;
	auto wasm = build_wasm(opts);
	if (wasm.size() < NS_HYBRID_UPLOAD_CAP_STRESS) {
		opts.data_pad_bytes += (NS_HYBRID_UPLOAD_CAP_STRESS - wasm.size());
		wasm = build_wasm(opts);
		assert(wasm.size() == NS_HYBRID_UPLOAD_CAP_STRESS);
	}
	auto pkg = build_package("test.stress128", wasm, 0, 256, 15000, 88890u);
	assert(pkg.pef_len == 88890u);
	assert(pkg.payload_len == NS_HYBRID_UPLOAD_CAP_STRESS);
	assert(pkg.data_fork.size() > NS_HYBRID_UPLOAD_CAP_STRESS);
	write_store({{pkg.canonical_hex, pkg.package_id, "approved", "local_dev", 256, 15000, false}});

	/* 1. Default 32 MiB cap MUST reject 128 MiB payload, and invalid env values fall back to 32 MiB */
	assert(HybridBroker::parse_max_upload_bytes_env("-1") == NS_HYBRID_UPLOAD_CAP_DEFAULT);
	assert(HybridBroker::parse_max_upload_bytes_env("+1000") == NS_HYBRID_UPLOAD_CAP_DEFAULT);
	assert(HybridBroker::parse_max_upload_bytes_env(" 1000") == NS_HYBRID_UPLOAD_CAP_DEFAULT);
	assert(HybridBroker::parse_max_upload_bytes_env("999999999999") == NS_HYBRID_UPLOAD_CAP_STRESS);
	{
		setenv("NS_HYBRID_MAX_UPLOAD_BYTES", "-1", 1);
		HybridBroker broker_neg(make_cfg());
		unsetenv("NS_HYBRID_MAX_UPLOAD_BYTES");
		assert(broker_neg.max_upload_bytes() == NS_HYBRID_UPLOAD_CAP_DEFAULT);
		assert(broker_neg.open_begin(1, pkg.manifest, pkg.pef_len, pkg.payload_len).d0 == HYBRID_ERR_QUOTA_EXCEEDED);
	}

	/* 2. Stress override via NS_HYBRID_MAX_UPLOAD_BYTES=134217728 */
	setenv("NS_HYBRID_MAX_UPLOAD_BYTES", "134217728", 1);
	HybridBroker broker_stress(make_cfg());
	unsetenv("NS_HYBRID_MAX_UPLOAD_BYTES");
	assert(broker_stress.max_upload_bytes() == 134217728u);

	auto t0 = std::chrono::steady_clock::now();
	auto [sid, sgen] = open_and_wait_ready(broker_stress, 1, pkg);
	auto t1 = std::chrono::steady_clock::now();
	double open_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

	const uint8_t msg[] = "stress-ok";
	assert(broker_stress.submit(1, sid, sgen, 1, 1, 0, 1, msg, sizeof(msg) - 1).d0 == NS_HYBRID_REPLY_OK_BASE);
	auto ev = wait_poll_event(broker_stress, 1, sid, sgen, 1024);
	assert(ev.d0 == HYBRID_EVT_JOB_REPLY);
	assert(std::memcmp(ev.guest_write_bytes.data(), msg, sizeof(msg) - 1) == 0);

	pid_t pid = broker_stress.worker_pid_for_test(sid, sgen);
	assert(broker_stress.close_session(1, sid, sgen).d0 == NS_HYBRID_REPLY_OK_BASE);
	assert(wait_pid_dead(pid));
	std::printf("PASS hybrid_broker_test: stress_128mib_rejected_at_32mib_accepted_at_128mib open_ms=%.1f\n", open_ms);
}

void test_isolation_trap_timeout_sigkill() {
	auto pkg = build_package("test.iso", build_wasm(), 0, 64, 300); /* 300ms watchdog timeout */
	write_store({{pkg.canonical_hex, pkg.package_id, "approved", "local_dev", 64, 300, false}});
	HybridBroker broker(make_cfg());

	/* Open unaffected peer client 2 */
	auto [s2, g2] = open_and_wait_ready(broker, 1, pkg);

	/* 1. Wasm trap (unreachable) in client 1 */
	{
		auto [s1, g1] = open_and_wait_ready(broker, 1, pkg);
		assert(broker.submit(1, s1, g1, 1, 1, 0, 2, nullptr, 0).d0 == NS_HYBRID_REPLY_OK_BASE);
		auto ev = wait_poll_event(broker, 1, s1, g1, 1024);
		assert(ev.d0 == HYBRID_EVT_JOB_ERROR);
		assert(ev.d2 == HYBRID_ERR_CODE_WORKER_TRAP);
		pid_t p1 = broker.worker_pid_for_test(s1, g1);
		assert(broker.close_session(1, s1, g1).d0 == NS_HYBRID_REPLY_OK_BASE);
		assert(wait_pid_dead(p1));
	}

	/* 2. Infinite loop timeout (watchdog SIGKILL) in client 1 */
	{
		auto [s1, g1] = open_and_wait_ready(broker, 1, pkg);
		pid_t p1 = broker.worker_pid_for_test(s1, g1);
		assert(broker.submit(1, s1, g1, 1, 1, 0, 3, nullptr, 0).d0 == NS_HYBRID_REPLY_OK_BASE);
		auto ev = wait_poll_event(broker, 1, s1, g1, 1024, 5000);
		assert(ev.d0 == HYBRID_EVT_JOB_ERROR);
		assert(ev.d2 == HYBRID_ERR_CODE_TIMEOUT);
		auto ev_c = wait_poll_event(broker, 1, s1, g1, 1024);
		assert(ev_c.d0 == HYBRID_EVT_SESSION_CLOSED);
		assert(wait_pid_dead(p1));
		assert(broker.close_session(1, s1, g1).d0 == NS_HYBRID_REPLY_OK_BASE);
	}

	/* 3. External SIGKILL of worker 1 + SIGPIPE-safe write (with SIG_DFL!) */
	{
		auto [s1, g1] = open_and_wait_ready(broker, 1, pkg);
		pid_t p1 = broker.worker_pid_for_test(s1, g1);
		assert(p1 > 0);
		assert(::kill(p1, SIGKILL) == 0);
		std::vector<uint8_t> big(32768, 0x55);
		assert(broker.submit(1, s1, g1, 1, 1, 0, 1, big.data(), static_cast<uint32_t>(big.size())).d0 == NS_HYBRID_REPLY_OK_BASE);
		auto ev = wait_poll_event(broker, 1, s1, g1, 1024, 5000);
		assert(ev.d0 == HYBRID_EVT_JOB_ERROR);
		assert(ev.d2 == HYBRID_ERR_CODE_WORKER_EXITED);
		assert(wait_pid_dead(p1));
		assert(broker.close_session(1, s1, g1).d0 == NS_HYBRID_REPLY_OK_BASE);
	}

	/* Verify concurrent peer client 2 is COMPLETELY unaffected! */
	const uint8_t ping[] = "peer2-alive";
	assert(broker.submit(1, s2, g2, 99, 2, 0, 1, ping, sizeof(ping) - 1).d0 == NS_HYBRID_REPLY_OK_BASE);
	auto ev2 = wait_poll_event(broker, 1, s2, g2, 1024);
	assert(ev2.d0 == HYBRID_EVT_JOB_REPLY);
	assert(ev2.d1 == 99);
	assert(std::memcmp(ev2.guest_write_bytes.data(), ping, sizeof(ping) - 1) == 0);
	assert(broker.close_session(1, s2, g2).d0 == NS_HYBRID_REPLY_OK_BASE);
	std::printf("PASS hybrid_broker_test: trap_timeout_sigkill_isolation_and_peer_health\n");
}

void test_streams_dedup_queue_killswitch_reset() {
	auto pkg = build_package("test.features", build_wasm(), 0, 64, 5000);
	write_store({{pkg.canonical_hex, pkg.package_id, "approved", "local_dev", 64, 5000, false}});
	HybridBroker broker(make_cfg());
	auto [sid, sgen] = open_and_wait_ready(broker, 1, pkg);

	/* 1. Credit-paced stream upload + SHA-256 verification */
	{
		std::vector<uint8_t> blob(100000, 0x42);
		for (size_t i = 0; i < blob.size(); ++i) blob[i] = static_cast<uint8_t>(i * 13 + 7);
		uint8_t sha[32]; sha256_buf(blob.data(), blob.size(), sha);

		auto sb = broker.stream_begin(1, sid, sgen, 0, 1, 1, static_cast<uint32_t>(blob.size()), nullptr, 0);
		assert(sb.d0 == NS_HYBRID_REPLY_OK_BASE && sb.d2 == NS_HYBRID_S1_INITIAL_CREDITS);
		uint32_t stid = sb.d1;
		auto evb = wait_poll_event(broker, 1, sid, sgen, 1024);
		assert(evb.d0 == HYBRID_EVT_STREAM_CREDIT);

		uint32_t seq = 0;
		size_t off = 0;
		while (off < blob.size()) {
			size_t n = std::min<size_t>(NS_HYBRID_MAX_CHUNK_BYTES, blob.size() - off);
			auto sc = broker.stream_chunk(1, sid, sgen, 0, stid, seq++, blob.data() + off, static_cast<uint32_t>(n));
			assert(sc.d0 == NS_HYBRID_REPLY_OK_BASE);
			auto cr = wait_poll_event(broker, 1, sid, sgen, 1024);
			assert(cr.d0 == HYBRID_EVT_STREAM_CREDIT);
			off += n;
		}
		assert(broker.stream_commit(1, sid, sgen, 0, 1, stid, sha).d0 == NS_HYBRID_REPLY_OK_BASE);
		auto cm = wait_poll_event(broker, 1, sid, sgen, 1024);
		assert(cm.d0 == HYBRID_EVT_JOB_REPLY);
		assert(cm.guest_write_bytes.size() == 32 && std::memcmp(cm.guest_write_bytes.data(), sha, 32) == 0);

		/* Download stream rejected with UNAPPROVED when module lacks HYBRID_FEAT_STREAMS. */
		assert(broker.stream_begin(1, sid, sgen, NS_HYBRID_FLAG_STREAM_DOWNLOAD, 1, 1, 0, nullptr, 0).d0 == HYBRID_ERR_UNAPPROVED);
	}

	/* 2. Stream SHA-256 mismatch rejection + repeated cancel idempotency */
	{
		std::vector<uint8_t> blob(1024, 0x77);
		uint8_t bad_sha[32] = {0xDE, 0xAD};
		auto sb = broker.stream_begin(1, sid, sgen, 0, 1, 1, 1024, nullptr, 0);
		uint32_t stid = sb.d1;
		wait_poll_event(broker, 1, sid, sgen, 1024);
		assert(broker.stream_chunk(1, sid, sgen, 0, stid, 0, blob.data(), 1024).d0 == NS_HYBRID_REPLY_OK_BASE);
		wait_poll_event(broker, 1, sid, sgen, 1024);
		assert(broker.stream_commit(1, sid, sgen, 0, 1, stid, bad_sha).d0 == NS_HYBRID_REPLY_OK_BASE);
		auto ev = wait_poll_event(broker, 1, sid, sgen, 1024);
		assert(ev.d0 == HYBRID_EVT_JOB_ERROR);
		assert(ev.d2 == HYBRID_ERR_CODE_MALFORMED);

		auto sb2 = broker.stream_begin(1, sid, sgen, 0, 1, 1, 1024, nullptr, 0);
		wait_poll_event(broker, 1, sid, sgen, 1024);
		assert(broker.cancel(1, sid, sgen, sb2.d1).d2 == 1u);
		assert(broker.cancel(1, sid, sgen, sb2.d1).d2 == 0u);
	}

	/* 3. Duplicate retry dedup + conflicting retry rejection + stale_rev */
	{
		const uint8_t req[] = "dedup";
		assert(broker.submit(1, sid, sgen, 101, 5, 0, 5, req, 5).d0 == NS_HYBRID_REPLY_OK_BASE);
		auto r1 = wait_poll_event(broker, 1, sid, sgen, 1024);
		assert(r1.d0 == HYBRID_EVT_JOB_REPLY);
		assert(r1.guest_write_bytes.size() == 4);
		uint32_t c1 = r1.guest_write_bytes[0];

		/* Identical retry returns recorded outcome WITHOUT re-execution */
		auto retry = broker.submit(1, sid, sgen, 101, 5, 0, 5, req, 5);
		assert(retry.d0 == NS_HYBRID_REPLY_OK_BASE && retry.d2 == 1u);
		auto r1_rep = wait_poll_event(broker, 1, sid, sgen, 1024);
		assert(r1_rep.d0 == HYBRID_EVT_JOB_REPLY);
		assert(r1_rep.guest_write_bytes[0] == c1);

		/* Conflicting payload with same req_id rejected with MALFORMED */
		const uint8_t bad_req[] = "XXXXX";
		assert(broker.submit(1, sid, sgen, 101, 5, 0, 5, bad_req, 5).d0 == HYBRID_ERR_MALFORMED);

		/* Stale expected_rev rejected */
		assert(broker.submit(1, sid, sgen, 102, 5, 999, 5, req, 5).d0 == HYBRID_ERR_STALE_REV);

		/* Next distinct req increments counter by exactly 1 (proves retry did NOT re-execute) */
		assert(broker.submit(1, sid, sgen, 103, 5, 0, 5, req, 5).d0 == NS_HYBRID_REPLY_OK_BASE);
		auto r2 = wait_poll_event(broker, 1, sid, sgen, 1024);
		assert(r2.guest_write_bytes[0] == c1 + 1);
	}

	/* 4. CANCEL & CLOSE succeed even under a full queue (16 items) */
	{
		/* Start an infinite loop to pin the worker thread so queue stays full */
		assert(broker.submit(1, sid, sgen, 200, 1, 0, 3, nullptr, 0).d0 == NS_HYBRID_REPLY_OK_BASE);
		usleep(20000);
		for (uint32_t i = 0; i < NS_HYBRID_S1_MAX_QUEUE_DEPTH; ++i) {
			assert(broker.submit(1, sid, sgen, 300 + i, 1, 0, 1, nullptr, 0).d0 == NS_HYBRID_REPLY_OK_BASE);
		}
		assert(broker.submit(1, sid, sgen, 999, 1, 0, 1, nullptr, 0).d0 == HYBRID_ERR_BUSY);
		assert(broker.cancel(1, sid, sgen, 305).d0 == NS_HYBRID_REPLY_OK_BASE);
		pid_t pid = broker.worker_pid_for_test(sid, sgen);
		assert(broker.close_session(1, sid, sgen).d0 == NS_HYBRID_REPLY_OK_BASE);
		assert(wait_pid_dead(pid));
	}

	/* 5. Kill switch blocks new launches (including unknown non-empty values = fail closed) */
	{
		setenv("NS_HYBRID_KILL_SWITCH", "1", 1);
		assert(broker.open_begin(1, pkg.manifest, pkg.pef_len, pkg.payload_len).d0 == HYBRID_ERR_DISABLED);
		setenv("NS_HYBRID_KILL_SWITCH", "bogus", 1);
		assert(broker.open_begin(1, pkg.manifest, pkg.pef_len, pkg.payload_len).d0 == HYBRID_ERR_DISABLED);
		setenv("NS_HYBRID_KILL_SWITCH", "0", 1);
		assert(!HybridApprovalStore::is_kill_switch_active());
		unsetenv("NS_HYBRID_KILL_SWITCH");
	}

	/* 6. reset_all_sessions tears down active worker and advances epoch */
	{
		auto [s3, g3] = open_and_wait_ready(broker, 1, pkg);
		pid_t p3 = broker.worker_pid_for_test(s3, g3);
		broker.reset_all_sessions(2);
		assert(wait_pid_dead(p3));
		assert(!broker.has_active_sessions());
		assert(broker.current_boot_epoch() == 2);
		assert(broker.poll(1, s3, g3, 1024).d0 == HYBRID_ERR_STALE_EPOCH);
		assert(broker.poll(2, s3, g3, 1024).d0 == HYBRID_ERR_STALE_SESSION);
	}

	std::printf("PASS hybrid_broker_test: streams_dedup_fullqueue_cancel_killswitch_reset\n");
}

void test_streaming_v04_18mib_upload_download_and_cancel() {
	WasmOpts opts;
	opts.include_streams = true;
	opts.growable_alloc = true;
	opts.min_pages = 8;
	opts.max_pages = 1024; /* 64 MiB max linear memory; forces memory.grow() on 18 MiB */
	auto pkg = build_package("test.stream04", build_wasm(opts), HYBRID_FEAT_STREAMS, 128, 15000);
	write_store({{pkg.canonical_hex, pkg.package_id, "approved", "local_dev", 128, 15000, false}});
	HybridBroker broker(make_cfg());
	auto [sid, sgen] = open_and_wait_ready(broker, 1, pkg);

	constexpr uint32_t kBlobBytes = 18u * 1024u * 1024u;
	std::vector<uint8_t> blob(kBlobBytes);
	uint32_t expected_hash = 17u;
	for (uint32_t i = 0; i < kBlobBytes; ++i) {
		uint8_t b = static_cast<uint8_t>((i * 37u + (i >> 9) * 13u + 5u) & 0xFFu);
		blob[i] = b;
		expected_hash = expected_hash * 31u + b;
	}
	uint8_t sha[32] = {};
	sha256_buf(blob.data(), blob.size(), sha);
	const uint8_t meta_up[] = "meta-18m";
	const uint32_t doc_handle = 7u;

	/* 1. 18 MiB credit-paced upload (flags=0) -> sh_stream_commit receives exact bytes. */
	{
		auto sb = broker.stream_begin(1, sid, sgen, 0, doc_handle, 1, kBlobBytes, meta_up, sizeof(meta_up) - 1);
		assert(sb.d0 == NS_HYBRID_REPLY_OK_BASE && sb.d2 == NS_HYBRID_S1_INITIAL_CREDITS && sb.d3 == NS_HYBRID_MAX_CHUNK_BYTES);
		const uint32_t stid = sb.d1;
		auto evb = wait_poll_event(broker, 1, sid, sgen, 1024);
		assert(evb.d0 == HYBRID_EVT_STREAM_CREDIT && evb.d1 == stid);

		uint32_t inflight = 0;
		uint32_t seq = 0;
		size_t off = 0;
		while (off < blob.size()) {
			while (inflight >= NS_HYBRID_S1_INITIAL_CREDITS) {
				auto cr = wait_poll_event(broker, 1, sid, sgen, 1024);
				assert(cr.d0 == HYBRID_EVT_STREAM_CREDIT && cr.d1 == stid);
				--inflight;
			}
			size_t n = std::min<size_t>(NS_HYBRID_MAX_CHUNK_BYTES, blob.size() - off);
			auto sc = broker.stream_chunk(1, sid, sgen, 0, stid, seq++, blob.data() + off, static_cast<uint32_t>(n));
			if (sc.d0 != NS_HYBRID_REPLY_OK_BASE) {
				std::fprintf(stderr, "upload stream_chunk failed: d0=0x%08x seq=%u off=%zu inflight=%u\n",
				             sc.d0, seq - 1, off, inflight);
			}
			assert(sc.d0 == NS_HYBRID_REPLY_OK_BASE);
			++inflight;
			off += n;
		}
		while (inflight > 0) {
			auto cr = wait_poll_event(broker, 1, sid, sgen, 1024);
			assert(cr.d0 == HYBRID_EVT_STREAM_CREDIT && cr.d1 == stid);
			--inflight;
		}
		assert(broker.stream_commit(1, sid, sgen, 0, doc_handle, stid, sha).d0 == NS_HYBRID_REPLY_OK_BASE);
		HybridBrokerReply cm;
		do {
			cm = wait_poll_event(broker, 1, sid, sgen, 65536, 15000);
		} while (cm.d0 == HYBRID_EVT_STREAM_CREDIT);
		assert(cm.d0 == HYBRID_EVT_JOB_REPLY && cm.d1 == stid && cm.d2 == kBlobBytes && cm.d3 == 20u);
		const uint8_t *rp = cm.guest_write_bytes.data();
		auto rd_le32 = [](const uint8_t *p) -> uint32_t {
			return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
			       (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
		};
		assert(rd_le32(rp + 0) == doc_handle);
		assert(rd_le32(rp + 4) == 1u);
		assert(rd_le32(rp + 8) == sizeof(meta_up) - 1);
		assert(rd_le32(rp + 12) == kBlobBytes);
		assert(rd_le32(rp + 16) == expected_hash);
	}

	/* 2. 18 MiB credit-paced download (flags=1) -> exact bytes + SHA-256 verified. */
	auto run_download = [&, sid = sid, sgen = sgen](bool corrupt_sha) {
		const uint8_t meta_dl[] = "exp-18m";
		auto sb = broker.stream_begin(1, sid, sgen, NS_HYBRID_FLAG_STREAM_DOWNLOAD, doc_handle, 1, 0, meta_dl, sizeof(meta_dl) - 1);
		assert(sb.d0 == NS_HYBRID_REPLY_OK_BASE && sb.d2 == NS_HYBRID_S1_INITIAL_CREDITS && sb.d3 == NS_HYBRID_MAX_CHUNK_BYTES);
		const uint32_t stid = sb.d1;
		auto evb = wait_poll_event(broker, 1, sid, sgen, 1024, 15000);
		assert(evb.d0 == HYBRID_EVT_STREAM_CREDIT && evb.d1 == stid && evb.d2 == kBlobBytes && evb.d3 == 0u);

		if (!corrupt_sha) {
			/* Reject bad credit grants (0, 5, or overflowing unpolled window). */
			assert(broker.stream_chunk(1, sid, sgen, NS_HYBRID_FLAG_STREAM_DOWNLOAD, stid, 0, nullptr, 0).d0 == HYBRID_ERR_MALFORMED);
			assert(broker.stream_chunk(1, sid, sgen, NS_HYBRID_FLAG_STREAM_DOWNLOAD, stid, 5, nullptr, 0).d0 == HYBRID_ERR_MALFORMED);
			assert(broker.stream_chunk(1, sid, sgen, NS_HYBRID_FLAG_STREAM_DOWNLOAD, stid, 1, nullptr, 0).d0 == HYBRID_ERR_BUSY);
		}

		std::vector<uint8_t> got;
		got.reserve(kBlobBytes);
		uint32_t expected_seq = 0;
		bool tested_busy_overflow = corrupt_sha;
		while (got.size() < kBlobBytes) {
			auto ch = wait_poll_event(broker, 1, sid, sgen, NS_HYBRID_MAX_CHUNK_BYTES, 15000);
			assert(ch.d0 == HYBRID_EVT_STREAM_CHUNK && ch.d1 == stid && ch.d2 == expected_seq++);
			got.insert(got.end(), ch.guest_write_bytes.begin(), ch.guest_write_bytes.end());
			if (!tested_busy_overflow) {
				tested_busy_overflow = true;
				assert(broker.stream_chunk(1, sid, sgen, NS_HYBRID_FLAG_STREAM_DOWNLOAD, stid, 2, nullptr, 0).d0 == HYBRID_ERR_BUSY);
			}
			auto gr = broker.stream_chunk(1, sid, sgen, NS_HYBRID_FLAG_STREAM_DOWNLOAD, stid, 1, nullptr, 0);
			assert(gr.d0 == NS_HYBRID_REPLY_OK_BASE && gr.d1 == stid);
		}
		assert(got.size() == kBlobBytes);
		assert(std::memcmp(got.data(), blob.data(), kBlobBytes) == 0);

		uint8_t check_sha[32];
		sha256_buf(got.data(), got.size(), check_sha);
		if (corrupt_sha) check_sha[0] ^= 0xFFu;
		auto cm = broker.stream_commit(1, sid, sgen, NS_HYBRID_FLAG_STREAM_DOWNLOAD, doc_handle, stid, check_sha);
		if (corrupt_sha) {
			assert(cm.d0 == HYBRID_ERR_MALFORMED);
			assert(broker.cancel(1, sid, sgen, stid).d2 == 0u);
		} else {
			assert(cm.d0 == NS_HYBRID_REPLY_OK_BASE && cm.d1 == stid && cm.d2 == kBlobBytes);
			auto ev = wait_poll_event(broker, 1, sid, sgen, 1024, 15000);
			assert(ev.d0 == HYBRID_EVT_JOB_REPLY && ev.d1 == stid && ev.d2 == kBlobBytes && ev.d3 == 32u);
			assert(std::memcmp(ev.guest_write_bytes.data(), sha, 32) == 0);
		}
	};
	run_download(false);
	run_download(true);

	/* 3. Negative return codes from sh_stream_commit / sh_stream_export -> JOB_ERROR INTERNAL. */
	{
		auto sb = broker.stream_begin(1, sid, sgen, 0, doc_handle, 99, 0, nullptr, 0);
		assert(sb.d0 == NS_HYBRID_REPLY_OK_BASE);
		wait_poll_event(broker, 1, sid, sgen, 1024);
		assert(broker.stream_commit(1, sid, sgen, 0, doc_handle, sb.d1, nullptr).d0 == NS_HYBRID_REPLY_OK_BASE);
		auto ev = wait_poll_event(broker, 1, sid, sgen, 1024);
		assert(ev.d0 == HYBRID_EVT_JOB_ERROR && ev.d1 == sb.d1 && ev.d2 == HYBRID_ERR_CODE_INTERNAL && ev.d3 == 0u);

		auto sb_dl = broker.stream_begin(1, sid, sgen, NS_HYBRID_FLAG_STREAM_DOWNLOAD, doc_handle, 99, 0, nullptr, 0);
		assert(sb_dl.d0 == NS_HYBRID_REPLY_OK_BASE);
		auto ev_dl = wait_poll_event(broker, 1, sid, sgen, 1024);
		assert(ev_dl.d0 == HYBRID_EVT_JOB_ERROR && ev_dl.d1 == sb_dl.d1 && ev_dl.d2 == HYBRID_ERR_CODE_INTERNAL && ev_dl.d3 == 0u);
	}

	/* 4. Empty download export (kind=98) works end-to-end. */
	{
		auto sbe = broker.stream_begin(1, sid, sgen, NS_HYBRID_FLAG_STREAM_DOWNLOAD, doc_handle, 98, 0, nullptr, 0);
		assert(sbe.d0 == NS_HYBRID_REPLY_OK_BASE);
		auto eve = wait_poll_event(broker, 1, sid, sgen, 1024);
		assert(eve.d0 == HYBRID_EVT_STREAM_CREDIT && eve.d1 == sbe.d1 && eve.d2 == 0u);
		uint8_t empty_sha[32] = {};
		sha256_buf(nullptr, 0, empty_sha);
		assert(broker.stream_commit(1, sid, sgen, NS_HYBRID_FLAG_STREAM_DOWNLOAD, doc_handle, sbe.d1, empty_sha).d0 == NS_HYBRID_REPLY_OK_BASE);
		auto cm = wait_poll_event(broker, 1, sid, sgen, 1024);
		assert(cm.d0 == HYBRID_EVT_JOB_REPLY && cm.d1 == sbe.d1 && cm.d2 == 0u && cm.d3 == 32u);
		assert(std::memcmp(cm.guest_write_bytes.data(), empty_sha, 32) == 0);
	}

	/* 5. CANCEL mid-upload and mid-download frees state cleanly. */
	{
		auto sbu = broker.stream_begin(1, sid, sgen, 0, doc_handle, 1, 1024u * 1024u, nullptr, 0);
		assert(sbu.d0 == NS_HYBRID_REPLY_OK_BASE);
		wait_poll_event(broker, 1, sid, sgen, 1024);
		std::vector<uint8_t> chunk(NS_HYBRID_MAX_CHUNK_BYTES, 0x33);
		assert(broker.stream_chunk(1, sid, sgen, 0, sbu.d1, 0, chunk.data(), NS_HYBRID_MAX_CHUNK_BYTES).d0 == NS_HYBRID_REPLY_OK_BASE);
		assert(broker.cancel(1, sid, sgen, sbu.d1).d2 == 1u);
		assert(broker.cancel(1, sid, sgen, sbu.d1).d2 == 0u);

		auto sbd = broker.stream_begin(1, sid, sgen, NS_HYBRID_FLAG_STREAM_DOWNLOAD, doc_handle, 1, 0, nullptr, 0);
		assert(sbd.d0 == NS_HYBRID_REPLY_OK_BASE);
		auto evd = wait_poll_event(broker, 1, sid, sgen, 1024, 15000);
		assert(evd.d0 == HYBRID_EVT_STREAM_CREDIT && evd.d2 == kBlobBytes);
		assert(broker.cancel(1, sid, sgen, sbd.d1).d2 == 1u);
		assert(broker.cancel(1, sid, sgen, sbd.d1).d2 == 0u);
		/* Ensure unpolled download chunks were purged cleanly. */
		auto after = broker.poll(1, sid, sgen, NS_HYBRID_MAX_CHUNK_BYTES);
		assert(after.d0 == HYBRID_ERR_NO_DATA || after.d0 == HYBRID_EVT_JOB_ERROR || after.d0 == HYBRID_EVT_SESSION_CLOSED);
	}

	assert(broker.close_session(1, sid, sgen).d0 == NS_HYBRID_REPLY_OK_BASE);
	std::printf("PASS hybrid_broker_test: streaming_v04_18mib_upload_download_and_cancel\n");
}

struct EphemeralKeypair {
	SecKeyRef priv = nullptr;
	SecKeyRef pub = nullptr;
	uint8_t pub_bytes[NS_HYBRID_SIG_PUBKEY_LEN] = {};
	std::string pubkey_sha256_hex;

	EphemeralKeypair() {
		int bits = 256;
		CFNumberRef bits_num = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &bits);
		const void *keys[] = { kSecAttrKeyType, kSecAttrKeySizeInBits };
		const void *vals[] = { kSecAttrKeyTypeECSECPrimeRandom, bits_num };
		CFDictionaryRef attrs = CFDictionaryCreate(
		    kCFAllocatorDefault, keys, vals, 2,
		    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
		CFErrorRef err = nullptr;
		priv = SecKeyCreateRandomKey(attrs, &err);
		assert(priv != nullptr && err == nullptr);
		pub = SecKeyCopyPublicKey(priv);
		assert(pub != nullptr);
		CFDataRef ext = SecKeyCopyExternalRepresentation(pub, &err);
		assert(ext != nullptr && err == nullptr);
		assert(CFDataGetLength(ext) == NS_HYBRID_SIG_PUBKEY_LEN);
		std::memcpy(pub_bytes, CFDataGetBytePtr(ext), NS_HYBRID_SIG_PUBKEY_LEN);
		assert(pub_bytes[0] == 0x04u);
		uint8_t sha[32] = {};
		sha256_buf(pub_bytes, NS_HYBRID_SIG_PUBKEY_LEN, sha);
		pubkey_sha256_hex = HybridBroker::hex_encode(sha, 32);
		CFRelease(ext);
		CFRelease(attrs);
		CFRelease(bits_num);
	}

	~EphemeralKeypair() {
		if (pub) CFRelease(pub);
		if (priv) CFRelease(priv);
	}

	std::vector<uint8_t> sign_digest(const uint8_t digest32[32]) const {
		CFDataRef d = CFDataCreate(kCFAllocatorDefault, digest32, 32);
		CFErrorRef err = nullptr;
		CFDataRef sig = SecKeyCreateSignature(
		    priv, kSecKeyAlgorithmECDSASignatureDigestX962SHA256, d, &err);
		assert(sig != nullptr && err == nullptr);
		const uint8_t *p = CFDataGetBytePtr(sig);
		std::vector<uint8_t> out(p, p + CFDataGetLength(sig));
		CFRelease(sig);
		CFRelease(d);
		return out;
	}
};

std::vector<uint8_t> build_shsg_v1(const std::string &publisher_id,
                                   const uint8_t pub_bytes[NS_HYBRID_SIG_PUBKEY_LEN],
                                   const std::vector<uint8_t> &der_sig) {
	std::vector<uint8_t> out;
	out.resize(NS_HYBRID_SIG_HEADER_LEN, 0);
	std::memcpy(out.data(), NS_HYBRID_SIG_MAGIC, 4);
	wr_u16_be(out.data() + 4, NS_HYBRID_SIG_VERSION_1);
	wr_u16_be(out.data() + 6, NS_HYBRID_SIG_ALG_P256_SHA256);
	wr_u16_be(out.data() + 8, static_cast<uint16_t>(publisher_id.size()));
	wr_u16_be(out.data() + 10, NS_HYBRID_SIG_PUBKEY_LEN);
	wr_u16_be(out.data() + 12, static_cast<uint16_t>(der_sig.size()));
	wr_u16_be(out.data() + 14, 0u);
	out.insert(out.end(), publisher_id.begin(), publisher_id.end());
	out.insert(out.end(), pub_bytes, pub_bytes + NS_HYBRID_SIG_PUBKEY_LEN);
	out.insert(out.end(), der_sig.begin(), der_sig.end());
	return out;
}

TestPkg sign_package(const TestPkg &unsigned_pkg, const EphemeralKeypair &kp,
                     const std::string &publisher_id) {
	uint8_t pef_sha[32] = {}, pay_sha[32] = {}, canon[32] = {};
	std::memcpy(pef_sha, unsigned_pkg.manifest + NS_HYBRID_MAN_OFF_PEF_SHA256, 32);
	std::memcpy(pay_sha, unsigned_pkg.manifest + NS_HYBRID_MAN_OFF_PAYLOAD_SHA256, 32);
	HybridBroker::compute_canonical_digest(unsigned_pkg.manifest, pef_sha, pay_sha, canon);
	auto der_sig = kp.sign_digest(canon);
	auto shsg = build_shsg_v1(publisher_id, kp.pub_bytes, der_sig);

	TestPkg sp = unsigned_pkg;
	const uint32_t wasm_len = unsigned_pkg.payload_len;
	sp.data_fork.insert(sp.data_fork.end(), shsg.begin(), shsg.end());
	sp.payload_len = wasm_len + static_cast<uint32_t>(shsg.size());
	wr_u32_be(sp.manifest + NS_HYBRID_MAN_OFF_PAYLOAD_LENGTH, sp.payload_len);
	wr_u32_be(sp.manifest + NS_HYBRID_MAN_OFF_SIG_OFFSET, sp.payload_offset + wasm_len);
	wr_u32_be(sp.manifest + NS_HYBRID_MAN_OFF_SIG_LENGTH, static_cast<uint32_t>(shsg.size()));
	return sp;
}

void write_full_store(const std::string &json) {
	std::string tmp = g_store_path + ".tmp";
	std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
	ofs << json;
	ofs.close();
	assert(std::rename(tmp.c_str(), g_store_path.c_str()) == 0);
}

void test_shsg_v1_signing_revocation_and_json_killswitch() {
	EphemeralKeypair kp_good;
	EphemeralKeypair kp_other;
	const std::string pub_id = "org.example.Publisher_1";

	WasmOpts opts;
	opts.include_render_tile = false;
	auto unsigned_pkg = build_package("org.example.signed-app", build_wasm(opts), 0);
	auto signed_pkg = sign_package(unsigned_pkg, kp_good, pub_id);

	HybridBroker broker(make_cfg());
	const uint32_t epoch = 1;

	/* 1. Signed package approved purely via trusted_publishers (NO per-digest entry!). */
	write_full_store(
		std::string("{\"trusted_publishers\":[{\"publisher_id\":\"") + pub_id +
		"\",\"pubkey_sha256\":\"" + kp_good.pubkey_sha256_hex +
		"\",\"trust_tier\":\"third_party\",\"max_mem_mib\":128,\"max_timeout_ms\":5000,\"allow_tiles\":false}]}\n");
	{
		auto [sid, sgen] = open_and_wait_ready(broker, epoch, signed_pkg);
		const uint8_t msg[] = "signed-v1.0-ok";
		assert(broker.submit(epoch, sid, sgen, 1, 1, 0, 1, msg, sizeof(msg) - 1).d0 == NS_HYBRID_REPLY_OK_BASE);
		auto ev = wait_poll_event(broker, epoch, sid, sgen, 1024);
		assert(ev.d0 == HYBRID_EVT_JOB_REPLY);
		assert(ev.guest_write_bytes.size() == sizeof(msg) - 1);
		assert(std::memcmp(ev.guest_write_bytes.data(), msg, sizeof(msg) - 1) == 0);
		assert(broker.close_session(epoch, sid, sgen).d0 == NS_HYBRID_REPLY_OK_BASE);
	}

	/* 2. Tampered signature byte rejected pre-execution with HYBRID_ERR_UNAPPROVED. */
	{
		auto ob = broker.open_begin(epoch, signed_pkg.manifest, signed_pkg.pef_len, signed_pkg.payload_len);
		assert(ob.d0 == NS_HYBRID_REPLY_OK_BASE);
		auto bad_fork = signed_pkg.data_fork;
		bad_fork.back() ^= 0x01u;
		upload_all(broker, epoch, ob.d1, ob.d2, signed_pkg, nullptr, bad_fork.data() + signed_pkg.payload_offset);
		assert(broker.open_commit(epoch, ob.d1, ob.d2).d0 == HYBRID_ERR_UNAPPROVED);
		assert(broker.worker_pid_for_test(ob.d1, ob.d2) == -1);
	}

	/* 3. Tampered manifest field (requested_mem_mib) invalidates signature. */
	{
		TestPkg bad_man = signed_pkg;
		wr_u32_be(bad_man.manifest + NS_HYBRID_MAN_OFF_REQ_MEM_MIB, 65u);
		auto ob = broker.open_begin(epoch, bad_man.manifest, bad_man.pef_len, bad_man.payload_len);
		assert(ob.d0 == NS_HYBRID_REPLY_OK_BASE);
		upload_all(broker, epoch, ob.d1, ob.d2, bad_man);
		assert(broker.open_commit(epoch, ob.d1, ob.d2).d0 == HYBRID_ERR_UNAPPROVED);
		assert(broker.worker_pid_for_test(ob.d1, ob.d2) == -1);
	}

	/* 4. Wrong pubkey_sha256 (signed by untrusted key claiming trusted publisher_id). */
	{
		auto wrong_key_pkg = sign_package(unsigned_pkg, kp_other, pub_id);
		auto ob = broker.open_begin(epoch, wrong_key_pkg.manifest, wrong_key_pkg.pef_len, wrong_key_pkg.payload_len);
		assert(ob.d0 == NS_HYBRID_REPLY_OK_BASE);
		upload_all(broker, epoch, ob.d1, ob.d2, wrong_key_pkg);
		assert(broker.open_commit(epoch, ob.d1, ob.d2).d0 == HYBRID_ERR_UNAPPROVED);
		assert(broker.worker_pid_for_test(ob.d1, ob.d2) == -1);
	}

	/* 5. Malformed SHSG block (bad reserved field) rejected with HYBRID_ERR_MALFORMED. */
	{
		auto ob = broker.open_begin(epoch, signed_pkg.manifest, signed_pkg.pef_len, signed_pkg.payload_len);
		assert(ob.d0 == NS_HYBRID_REPLY_OK_BASE);
		auto bad_fork = signed_pkg.data_fork;
		uint32_t sig_off = signed_pkg.payload_offset + unsigned_pkg.payload_len;
		bad_fork[sig_off + 15] = 1u; /* reserved != 0 */
		upload_all(broker, epoch, ob.d1, ob.d2, signed_pkg, nullptr, bad_fork.data() + signed_pkg.payload_offset);
		assert(broker.open_commit(epoch, ob.d1, ob.d2).d0 == HYBRID_ERR_MALFORMED);
	}

	/* 6. revoked_publishers by publisher_id overrides BOTH trusted_publishers AND explicit digest entry! */
	write_full_store(
		std::string("{\"entries\":[{\"package_digest\":\"") + unsigned_pkg.canonical_hex +
		"\",\"package_id\":\"" + unsigned_pkg.package_id +
		"\",\"status\":\"approved\",\"trust_tier\":\"official\",\"max_mem_mib\":256,\"max_timeout_ms\":5000,\"allow_tiles\":false}],"
		"\"trusted_publishers\":[{\"publisher_id\":\"" + pub_id +
		"\",\"pubkey_sha256\":\"" + kp_good.pubkey_sha256_hex +
		"\",\"trust_tier\":\"third_party\",\"max_mem_mib\":128,\"max_timeout_ms\":5000,\"allow_tiles\":false}],"
		"\"revoked_publishers\":[\"" + pub_id + "\"]}\n");
	{
		auto ob = broker.open_begin(epoch, signed_pkg.manifest, signed_pkg.pef_len, signed_pkg.payload_len);
		assert(ob.d0 == NS_HYBRID_REPLY_OK_BASE);
		upload_all(broker, epoch, ob.d1, ob.d2, signed_pkg);
		assert(broker.open_commit(epoch, ob.d1, ob.d2).d0 == HYBRID_ERR_REVOKED);
	}

	/* 7. revoked_publishers by pubkey_sha256 (uppercase hex normalized) overrides BOTH! */
	std::string upper_pk = kp_good.pubkey_sha256_hex;
	for (char &c : upper_pk) if (c >= 'a' && c <= 'f') c = static_cast<char>(c - 'a' + 'A');
	write_full_store(
		std::string("{\"entries\":[{\"package_digest\":\"") + unsigned_pkg.canonical_hex +
		"\",\"package_id\":\"" + unsigned_pkg.package_id +
		"\",\"status\":\"approved\",\"trust_tier\":\"official\",\"max_mem_mib\":256,\"max_timeout_ms\":5000,\"allow_tiles\":false}],"
		"\"trusted_publishers\":[{\"publisher_id\":\"" + pub_id +
		"\",\"pubkey_sha256\":\"" + kp_good.pubkey_sha256_hex +
		"\",\"trust_tier\":\"third_party\",\"max_mem_mib\":128,\"max_timeout_ms\":5000,\"allow_tiles\":false}],"
		"\"revoked_publishers\":[\"" + upper_pk + "\"]}\n");
	{
		auto ob = broker.open_begin(epoch, signed_pkg.manifest, signed_pkg.pef_len, signed_pkg.payload_len);
		assert(ob.d0 == NS_HYBRID_REPLY_OK_BASE);
		upload_all(broker, epoch, ob.d1, ob.d2, signed_pkg);
		assert(broker.open_commit(epoch, ob.d1, ob.d2).d0 == HYBRID_ERR_REVOKED);
	}

	/* 8. JSON kill_switch live reload blocks launches without restart, and unblocks when set false. */
	write_full_store(
		std::string("{\"kill_switch\":true,"
		"\"trusted_publishers\":[{\"publisher_id\":\"") + pub_id +
		"\",\"pubkey_sha256\":\"" + kp_good.pubkey_sha256_hex +
		"\",\"trust_tier\":\"third_party\",\"max_mem_mib\":128,\"max_timeout_ms\":5000,\"allow_tiles\":false}]}\n");
	assert(broker.open_begin(epoch, signed_pkg.manifest, signed_pkg.pef_len, signed_pkg.payload_len).d0 == HYBRID_ERR_DISABLED);

	write_full_store(
		std::string("{\"kill_switch\":false,"
		"\"trusted_publishers\":[{\"publisher_id\":\"") + pub_id +
		"\",\"pubkey_sha256\":\"" + kp_good.pubkey_sha256_hex +
		"\",\"trust_tier\":\"third_party\",\"max_mem_mib\":128,\"max_timeout_ms\":5000,\"allow_tiles\":false}]}\n");
	{
		auto [sid, sgen] = open_and_wait_ready(broker, epoch, signed_pkg);
		assert(broker.close_session(epoch, sid, sgen).d0 == NS_HYBRID_REPLY_OK_BASE);
	}

	std::printf("PASS hybrid_broker_test: shsg_v1_signing_revocation_and_json_killswitch\n");
}

void test_seatbelt_selftest() {
	char real_bin[PATH_MAX], real_sb[PATH_MAX];
	assert(::realpath(g_worker_bin.c_str(), real_bin));
	assert(::realpath(g_worker_sb.c_str(), real_sb));
	std::string param = std::string("WORKER_BIN=") + real_bin;
	std::string home_probe = std::string(std::getenv("HOME") ? std::getenv("HOME") : "/Users") + "/.zshrc";

	pid_t pid = ::fork();
	assert(pid >= 0);
	if (pid == 0) {
		char *argv[] = {
			const_cast<char *>("/usr/bin/sandbox-exec"),
			const_cast<char *>("-D"),
			const_cast<char *>(param.c_str()),
			const_cast<char *>("-f"),
			real_sb,
			real_bin,
			const_cast<char *>("--selftest-sandbox"),
			const_cast<char *>(home_probe.c_str()),
			nullptr
		};
		char *envp[] = {nullptr};
		::execve("/usr/bin/sandbox-exec", argv, envp);
		_exit(127);
	}
	int status = 0;
	assert(::waitpid(pid, &status, 0) == pid);
	assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
	assert(::access("/tmp/hybrid-sb-escape-test", F_OK) != 0);
	std::printf("PASS hybrid_broker_test: seatbelt_sandbox_denied_write_net_home_exec\n");
}

void test_pending_approval_event_format_and_ratelimit() {
	/* Escaping neutralizes quotes, backslashes, newlines, tabs, and control chars. */
	std::string evil("a\"b\\c\nd\re\tf\x01\x1f\x7f");
	std::string escaped = HybridBroker::escape_json_string(evil);
	assert(escaped == "a\\\"b\\\\c\\nd\\re\\tf\\u0001\\u001f\\u007f");
	assert(escaped.find('\n') == std::string::npos);
	assert(escaped.find('\r') == std::string::npos);

	const std::string digest(64, 'a');
	const std::string pubkey(64, 'b');

	std::string unsigned_line = HybridBroker::format_pending_approval_event(
	    digest, "com.example.calc", false, "ignored.pub", pubkey, 128u, true);
	std::string expected_unsigned =
	    "[HYBRID-PENDING-APPROVAL] {\"package_digest\":\"" + digest +
	    "\",\"package_id\":\"com.example.calc\",\"has_valid_sig\":false,"
	    "\"publisher_id\":\"\",\"pubkey_sha256\":\"\",\"requested_mem_mib\":128,\"allow_tiles\":true}";
	assert(unsigned_line == expected_unsigned);

	std::string signed_line = HybridBroker::format_pending_approval_event(
	    digest, "com.example.calc", true, "acme.dev", pubkey, 256u, false);
	std::string expected_signed =
	    "[HYBRID-PENDING-APPROVAL] {\"package_digest\":\"" + digest +
	    "\",\"package_id\":\"com.example.calc\",\"has_valid_sig\":true,"
	    "\"publisher_id\":\"acme.dev\",\"pubkey_sha256\":\"" + pubkey +
	    "\",\"requested_mem_mib\":256,\"allow_tiles\":false}";
	assert(signed_line == expected_signed);

	/* Injection attempt in package_id stays strictly escaped on one line. */
	std::string inj_line = HybridBroker::format_pending_approval_event(
	    digest, "evil\"\n[HYBRID-PENDING-APPROVAL] {}", false, "", "", 64u, false);
	assert(inj_line.find('\n') == std::string::npos);
	assert(inj_line.find("\\n") != std::string::npos);

	/* requested_mem_mib is clamped to [1, 4096] so valid prompts are never dropped. */
	std::string mem_low = HybridBroker::format_pending_approval_event(
	    digest, "com.example.calc", false, "", "", 0u, false);
	assert(mem_low.find("\"requested_mem_mib\":1,") != std::string::npos);
	std::string mem_high = HybridBroker::format_pending_approval_event(
	    digest, "com.example.calc", false, "", "", 8192u, false);
	assert(mem_high.find("\"requested_mem_mib\":4096,") != std::string::npos);

	/* Deduplication (10s cooldown per digest) and bounded map size (<= 64). */
	std::unordered_map<std::string, std::chrono::steady_clock::time_point> tracker;
	auto t0 = std::chrono::steady_clock::now();
	assert(HybridBroker::check_and_record_pending_emit(tracker, digest, t0) == true);
	assert(HybridBroker::check_and_record_pending_emit(tracker, digest, t0 + std::chrono::seconds(9)) == false);
	assert(HybridBroker::check_and_record_pending_emit(tracker, digest, t0 + std::chrono::seconds(10)) == true);

	tracker.clear();
	for (int i = 0; i < 64; ++i) {
		assert(HybridBroker::check_and_record_pending_emit(tracker, "d" + std::to_string(i), t0) == true);
	}
	assert(tracker.size() == 64u);
	assert(HybridBroker::check_and_record_pending_emit(tracker, "d64", t0 + std::chrono::seconds(5)) == false);
	assert(tracker.size() == 64u);
	/* After cooldown expires, stale slots are pruned and new digests emit again. */
	assert(HybridBroker::check_and_record_pending_emit(tracker, "d64", t0 + std::chrono::seconds(10)) == true);
	assert(tracker.size() == 1u);

	/* Concurrent calls to should_emit_pending_approval must be race-free and emit once. */
	HybridBrokerConfig cfg;
	cfg.approval_store_path = g_store_path;
	HybridBroker broker(cfg);
	std::atomic<int> emits{0};
	std::vector<std::thread> threads;
	for (int i = 0; i < 8; ++i) {
		threads.emplace_back([&]() {
			if (broker.should_emit_pending_approval(digest, t0)) {
				emits.fetch_add(1, std::memory_order_relaxed);
			}
		});
	}
	for (auto &th : threads) th.join();
	assert(emits.load() == 1);

	std::printf("PASS hybrid_broker_test: pending_approval_event_format_and_ratelimit\n");
}

void test_review_hardening_guards() {
	WasmOpts tile_opts;
	tile_opts.include_render_tile = true;
	auto pkg = build_package("test.hardening", build_wasm(tile_opts), NS_HYBRID_MANIFEST_OPT_TILES);
	write_store({{pkg.canonical_hex, pkg.package_id, "approved", "local_dev", 64, 5000, true}});

	/* 1. Approval store rejects group/world-writable permissions (fail closed). */
	{
		assert(::chmod(g_store_path.c_str(), 0666) == 0);
		HybridApprovalStore bad_store(g_store_path);
		auto dec = bad_store.evaluate_package(pkg.canonical_hex, pkg.package_id, false, "", "");
		assert(dec.state == HybridApprovalLookupState::StoreError);
		assert(dec.detail.find("writable") != std::string::npos);
		assert(::chmod(g_store_path.c_str(), 0644) == 0);
		auto ok_dec = bad_store.evaluate_package(pkg.canonical_hex, pkg.package_id, false, "", "");
		assert(ok_dec.state == HybridApprovalLookupState::Approved);
	}

	/* 2. event_queue backpressure: 64 queued/completed events blocks 65th submit until poll(). */
	HybridBroker broker(make_cfg());
	{
		auto [sid, sgen] = open_and_wait_ready(broker, 1, pkg);
		const uint8_t req[] = "ok";
		for (uint32_t i = 0; i < static_cast<uint32_t>(kHybridMaxEventQueueDepth); ++i) {
			auto sr = broker.submit(1, sid, sgen, 500u + i, 1, 0, 1, req, 2);
			assert(sr.d0 == NS_HYBRID_REPLY_OK_BASE);
			/* Let worker drain every batch so event_queue (not work_queue) hits the cap. */
			if ((i + 1u) % 8u == 0u) usleep(30000);
		}
		assert(broker.submit(1, sid, sgen, 999, 1, 0, 1, req, 2).d0 == HYBRID_ERR_BUSY);
		auto ev = wait_poll_event(broker, 1, sid, sgen, 1024);
		assert(ev.d0 == HYBRID_EVT_JOB_REPLY);
		assert(broker.submit(1, sid, sgen, 1000, 1, 0, 1, req, 2).d0 == NS_HYBRID_REPLY_OK_BASE);
		assert(broker.close_session(1, sid, sgen).d0 == NS_HYBRID_REPLY_OK_BASE);
	}

	/* 3. Cancelling a queued RenderTile reclaims its tile_inflight credit immediately. */
	{
		auto [sid, sgen] = open_and_wait_ready(broker, 1, pkg);
		auto vp = broker.viewport_open(1, sid, sgen, 512, 512, 256, 2);
		assert(vp.d0 == NS_HYBRID_REPLY_OK_BASE);
		const uint32_t vp_gen = vp.d1;
		assert(broker.submit(1, sid, sgen, 700, 1, 0, 3, nullptr, 0).d0 == NS_HYBRID_REPLY_OK_BASE);
		usleep(20000);
		assert(broker.render_tile(1, sid, sgen, vp_gen, 701, 1, 0, 0, 256, 256).d0 == NS_HYBRID_REPLY_OK_BASE);
		assert(broker.render_tile(1, sid, sgen, vp_gen, 702, 1, 256, 0, 256, 256).d0 == NS_HYBRID_REPLY_OK_BASE);
		assert(broker.render_tile(1, sid, sgen, vp_gen, 703, 1, 0, 256, 256, 256).d0 == HYBRID_ERR_BUSY);
		auto cr = broker.cancel(1, sid, sgen, 702);
		assert(cr.d0 == NS_HYBRID_REPLY_OK_BASE && cr.d2 == 1u);
		assert(broker.render_tile(1, sid, sgen, vp_gen, 704, 1, 0, 256, 256, 256).d0 == NS_HYBRID_REPLY_OK_BASE);
		assert(broker.close_session(1, sid, sgen).d0 == NS_HYBRID_REPLY_OK_BASE);
	}

	std::printf("PASS hybrid_broker_test: review_hardening_guards\n");
}

void test_worker_terminates_promptly_on_sigterm() {
	auto pkg = build_package("test.sigterm", build_wasm(WasmOpts{}));
	write_store({{pkg.canonical_hex, pkg.package_id, "approved", "local_dev", 64, 5000, false}});

	/* Block SIGTERM in the caller thread (matching ns_term_route.h on macOS)
	 * so we prove posix_spawn unmasks SIGTERM in the sandboxed worker child. */
	sigset_t block_term;
	sigset_t old_mask;
	sigemptyset(&block_term);
	sigaddset(&block_term, SIGTERM);
	assert(::pthread_sigmask(SIG_BLOCK, &block_term, &old_mask) == 0);

	HybridBroker broker(make_cfg());
	auto [sid, sgen] = open_and_wait_ready(broker, 1, pkg);
	pid_t pid = broker.worker_pid_for_test(sid, sgen);
	assert(pid > 0);

	const auto t0 = std::chrono::steady_clock::now();
	assert(::kill(pid, SIGTERM) == 0);

#if defined(__APPLE__)
	/* Wait until the worker actually exits (zombie or gone) from SIGTERM alone,
	 * without reaping it out from under HybridBroker (avoids PID-reuse race). */
	bool exited_from_sigterm = false;
	while (std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(500)) {
		struct proc_bsdinfo bi {};
		const int n = ::proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &bi, sizeof(bi));
		if (n <= 0 || bi.pbi_status == SZOMB) {
			exited_from_sigterm = true;
			break;
		}
		::usleep(5000);
	}
	assert(exited_from_sigterm);
#endif
	const auto elapsed_ms =
	    std::chrono::duration_cast<std::chrono::milliseconds>(
	        std::chrono::steady_clock::now() - t0)
	        .count();
	assert(elapsed_ms < 500);

	/* Now wake the broker session thread; it must observe EOF/failure rather than
	 * a live worker reply, and reap the terminated worker cleanly. */
	const uint8_t req[] = "ping";
	auto sr = broker.submit(1, sid, sgen, 1, 1, 0, 1, req, 4);
	assert(sr.d0 == NS_HYBRID_REPLY_OK_BASE);
	auto ev = wait_poll_event(broker, 1, sid, sgen, 1024);
	assert(ev.d0 == HYBRID_EVT_JOB_ERROR || ev.d0 == HYBRID_EVT_SESSION_CLOSED);
	assert(broker.close_session(1, sid, sgen).d0 == NS_HYBRID_REPLY_OK_BASE);
	assert(wait_pid_dead(pid, 500));

	assert(::pthread_sigmask(SIG_SETMASK, &old_mask, nullptr) == 0);
	std::printf("PASS hybrid_broker_test: worker_terminates_promptly_on_sigterm (%lld ms)\n",
	            static_cast<long long>(elapsed_ms));
}

void test_v11_surface_60fps_coalescing_diag_and_linker_exports() {
	/* Helper to build a v1.1 surface module with optional benign/bad linker exports. */
	auto build_v11_wasm = [](bool with_benign_exports,
	                         bool bad_data_end_kind,
	                         bool bad_table_kind,
	                         bool with_extra_fn) -> std::vector<uint8_t> {
		std::vector<uint8_t> m = {0x00, 0x61, 0x73, 0x6D, 0x01, 0x00, 0x00, 0x00};
		{
			std::vector<uint8_t> s;
			write_uleb(s, 5u);
			s.insert(s.end(), {0x60, 0, 1, 0x7F});                                     /* 0: ()->i32 */
			s.insert(s.end(), {0x60, 1, 0x7F, 1, 0x7F});                               /* 1: (i32)->i32 */
			s.insert(s.end(), {0x60, 2, 0x7F, 0x7F, 0});                               /* 2: (i32,i32)->() */
			s.insert(s.end(), {0x60, 6, 0x7F,0x7F,0x7F,0x7F,0x7F,0x7F, 1, 0x7F});      /* 3: dispatch/surface */
			s.insert(s.end(), {0x60, 0, 0});                                           /* 4: extra */
			write_sec(m, 1, s);
		}
		const uint32_t nfuncs = 6u + (with_extra_fn ? 1u : 0u) + (bad_data_end_kind ? 1u : 0u);
		{
			std::vector<uint8_t> s;
			write_uleb(s, nfuncs);
			s.push_back(0); /* sh_abi_version */
			s.push_back(1); /* sh_alloc */
			s.push_back(2); /* sh_free */
			s.push_back(3); /* sh_dispatch */
			s.push_back(1); /* sh_close */
			s.push_back(3); /* sh_render_surface */
			if (with_extra_fn) s.push_back(4);
			if (bad_data_end_kind) s.push_back(4);
			write_sec(m, 3, s);
		}
		if (with_benign_exports || bad_table_kind) {
			std::vector<uint8_t> s;
			write_uleb(s, 1u);
			s.push_back(0x70); s.push_back(0x00); write_uleb(s, 1u);
			write_sec(m, 4, s);
		}
		{
			/* 32..64 pages (2..4 MiB) covers 640x480x4 = 1.2 MiB easily. */
			std::vector<uint8_t> s;
			write_uleb(s, 1u);
			s.push_back(0x01);
			write_uleb(s, 32u);
			write_uleb(s, 64u);
			write_sec(m, 5, s);
		}
		{
			std::vector<uint8_t> s;
			write_uleb(s, 3u);
			s.insert(s.end(), {0x7F, 0x01, 0x41, 0x80, 0x08, 0x0B});
			s.insert(s.end(), {0x7F, 0x00, 0x41, 0x80, 0x08, 0x0B});
			s.insert(s.end(), {0x7F, 0x00, 0x41, 0x80, 0x10, 0x0B});
			write_sec(m, 6, s);
		}
		{
			uint32_t exp_n = 7u + (with_benign_exports ? 3u : 0u) +
			                 (bad_data_end_kind ? 1u : 0u) +
			                 (bad_table_kind ? 1u : 0u) +
			                 (with_extra_fn ? 1u : 0u);
			std::vector<uint8_t> s;
			write_uleb(s, exp_n);
			add_export(s, "memory", 2, 0);
			add_export(s, "sh_abi_version", 0, 0);
			add_export(s, "sh_alloc", 0, 1);
			add_export(s, "sh_free", 0, 2);
			add_export(s, "sh_dispatch", 0, 3);
			add_export(s, "sh_close", 0, 4);
			add_export(s, "sh_render_surface", 0, 5);
			uint32_t next_fn = 6u;
			if (with_benign_exports) {
				add_export(s, "__data_end", 3, 1);
				add_export(s, "__heap_base", 3, 2);
				add_export(s, "__indirect_function_table", 1, 0);
			}
			if (with_extra_fn) add_export(s, "extra_fn", 0, next_fn++);
			if (bad_data_end_kind) add_export(s, "__data_end", 0, next_fn++);
			if (bad_table_kind) add_export(s, "__indirect_function_table", 3, 1);
			write_sec(m, 7, s);
		}
		{
			std::vector<uint8_t> s;
			write_uleb(s, nfuncs);
			auto add_body = [&](const std::vector<uint8_t> &body) {
				write_uleb(s, static_cast<uint32_t>(body.size()));
				s.insert(s.end(), body.begin(), body.end());
			};
			{
				std::vector<uint8_t> b = {0x00, 0x41};
				write_uleb(b, NS_HYBRID_MODULE_ABI_V11_VERSION);
				b.push_back(0x0B);
				add_body(b);
			}
			add_body({0x00, 0x41, 0x80, 0x10, 0x0B}); /* sh_alloc */
			add_body({0x00, 0x0B});                   /* sh_free */
			/* sh_dispatch: op==3 infinite loop (for coalescing test), else return 0 */
			add_body({
				0x00,
				0x20, 0x01, 0x41, 0x03, 0x46,
				0x04, 0x40, 0x03, 0x40, 0x0C, 0x00, 0x0B, 0x0B,
				0x41, 0x00, 0x0B
			});
			add_body({0x00, 0x41, 0x00, 0x0B});       /* sh_close */
			/* sh_render_surface(doc, w, h, arg0, arg1, ts_ms):
			 *   arg0 == -1 => return -7 (error)
			 *   arg0 == -2 => return 0 (no-op)
			 *   else fill w*h*4 at 65536 with (arg0&0x7F, arg1&0x7F, ts&0x7F, 0xFE) and return 65536. */
			add_body({
				0x01, 0x03, 0x7F,
				0x20, 0x03, 0x41, 0x7F, 0x46,
				0x04, 0x40, 0x41, 0x79, 0x0F, 0x0B, /* return -7 */
				0x20, 0x03, 0x41, 0x7E, 0x46,
				0x04, 0x40, 0x41, 0x00, 0x0F, 0x0B, /* return 0 */
				0x20, 0x03, 0x41, 0x7F, 0x71,
				0x20, 0x04, 0x41, 0x7F, 0x71, 0x41, 0x08, 0x74, 0x72,
				0x20, 0x05, 0x41, 0x7F, 0x71, 0x41, 0x10, 0x74, 0x72,
				0x41, 0xFE, 0x01, 0x41, 0x18, 0x74, 0x72,
				0x21, 0x08,
				0x41, 0x80, 0x80, 0x04, 0x21, 0x06,
				0x20, 0x06, 0x20, 0x01, 0x20, 0x02, 0x6C, 0x41, 0x04, 0x6C, 0x6A, 0x21, 0x07,
				0x02, 0x40,
				  0x03, 0x40,
				    0x20, 0x06, 0x20, 0x07, 0x4F, 0x0D, 0x01,
				    0x20, 0x06, 0x20, 0x08, 0x36, 0x02, 0x00,
				    0x20, 0x06, 0x41, 0x04, 0x6A, 0x21, 0x06,
				    0x0C, 0x00,
				  0x0B,
				0x0B,
				0x41, 0x80, 0x80, 0x04,
				0x0B
			});
			if (with_extra_fn) add_body({0x00, 0x0B});
			if (bad_data_end_kind) add_body({0x00, 0x0B});
			write_sec(m, 10, s);
		}
		return m;
	};

	auto build_v11_pkg = [&](const std::string &id, const std::vector<uint8_t> &wasm,
	                         uint16_t req_feat = NS_HYBRID_FEAT_SURFACE) -> TestPkg {
		TestPkg pkg = build_package(id, wasm, 0u, 64u, 5000u);
		wr_u16_be(pkg.manifest + NS_HYBRID_MAN_OFF_FORMAT_MINOR, NS_HYBRID_PROTO_V11_MINOR);
		wr_u16_be(pkg.manifest + NS_HYBRID_MAN_OFF_REQ_FEATURES, req_feat);
		wr_u16_be(pkg.manifest + NS_HYBRID_MAN_OFF_MOD_ABI_MIN, NS_HYBRID_MODULE_ABI_V11_MINOR);
		uint8_t pef_sha[32] = {}, pay_sha[32] = {}, canon[32] = {};
		sha256_buf(pkg.data_fork.data(), pkg.pef_len, pef_sha);
		sha256_buf(pkg.data_fork.data() + pkg.payload_offset, pkg.payload_len, pay_sha);
		HybridBroker::compute_canonical_digest(pkg.manifest, pef_sha, pay_sha, canon);
		pkg.canonical_hex = HybridBroker::hex_encode(canon, 32);
		return pkg;
	};

	auto pkg_ok = build_v11_pkg("test.v11.surface", build_v11_wasm(true, false, false, false));
	auto pkg_extra = build_v11_pkg("test.v11.extra", build_v11_wasm(false, false, false, true));
	auto pkg_bad_de = build_v11_pkg("test.v11.badde", build_v11_wasm(false, true, false, false));
	auto pkg_bad_tbl = build_v11_pkg("test.v11.badtbl", build_v11_wasm(false, false, true, false));
	auto pkg_bad_feat = build_v11_pkg("test.v11.badfeat", build_v11_wasm(false, false, false, false), 0x0008u);

	/* 1. Unknown required_features bit (>= 0x08) rejected at manifest parse. */
	{
		HybridParsedManifest parsed;
		assert(HybridBroker::parse_manifest_02(pkg_bad_feat.manifest, parsed) == HYBRID_ERR_MALFORMED);
	}

	/* 2. Sanitizer scrubs newlines/injection strings to spaces and clamps <= 256 B. */
	{
		const std::string raw = "oops\n[HYBRID-PENDING-APPROVAL] {\"x\":1}\r\t\x01\x7f";
		const std::string clean = HybridBroker::sanitize_diag_msg(
		    reinterpret_cast<const uint8_t *>(raw.data()), raw.size());
		assert(clean.find('\n') == std::string::npos);
		assert(clean.find('\r') == std::string::npos);
		assert(clean.find('\t') == std::string::npos);
		assert(clean.find("[HYBRID-PENDING-APPROVAL]") != std::string::npos);
		for (unsigned char c : clean) assert(c >= 0x20u && c < 0x7Fu);

		std::string huge(400u, 'A');
		assert(HybridBroker::sanitize_diag_msg(
		    reinterpret_cast<const uint8_t *>(huge.data()), huge.size()).size() == NS_HYBRID_DIAG_ERR_MAX_LEN);
	}

	write_store({
		{pkg_ok.canonical_hex, pkg_ok.package_id, "approved", "local_dev", 64, 5000, false},
		{pkg_extra.canonical_hex, pkg_extra.package_id, "approved", "local_dev", 64, 5000, false},
		{pkg_bad_de.canonical_hex, pkg_bad_de.package_id, "approved", "local_dev", 64, 5000, false},
		{pkg_bad_tbl.canonical_hex, pkg_bad_tbl.package_id, "approved", "local_dev", 64, 5000, false},
	});

	HybridBroker broker(make_cfg());

	/* 3. Extra unknown export, wrong-kind __data_end, wrong-kind table all rejected by worker. */
	for (const auto *bad : {&pkg_extra, &pkg_bad_de, &pkg_bad_tbl}) {
		auto ob = broker.open_begin(1, bad->manifest, bad->pef_len, bad->payload_len);
		assert(ob.d0 == NS_HYBRID_REPLY_OK_BASE);
		upload_all(broker, 1, ob.d1, ob.d2, *bad);
		assert(broker.open_commit(1, ob.d1, ob.d2).d0 == NS_HYBRID_REPLY_OK_BASE);
		auto ev = wait_poll_event(broker, 1, ob.d1, ob.d2, 4096);
		assert(ev.d0 == HYBRID_EVT_JOB_ERROR);
		assert(broker.close_session(1, ob.d1, ob.d2).d0 == NS_HYBRID_REPLY_OK_BASE);
	}

	/* 4. Valid v1.1 module with benign linker exports opens cleanly! */
	uint32_t sid = 0u, sgen = 0u;
	{
		auto ob = broker.open_begin(1, pkg_ok.manifest, pkg_ok.pef_len, pkg_ok.payload_len);
		assert(ob.d0 == NS_HYBRID_REPLY_OK_BASE);
		sid = ob.d1;
		sgen = ob.d2;
		upload_all(broker, 1, sid, sgen, pkg_ok);
		assert(broker.open_commit(1, sid, sgen).d0 == NS_HYBRID_REPLY_OK_BASE);
		auto ev = wait_poll_event(broker, 1, sid, sgen, 4096, 15000);
		assert(ev.d0 == HYBRID_EVT_OPEN_READY && ev.d2 == NS_HYBRID_MODULE_ABI_V11_VERSION);
	}

	/* 5. Open 640x480 HostShmSurface and run 60 consecutive frames. */
	constexpr uint32_t kW = 640u, kH = 480u, kRb = kW * 4u;
	auto so = broker.surface_open(1, sid, sgen, kW, kH);
	assert(so.d0 == NS_HYBRID_REPLY_OK_BASE && so.d1 >= 1u && so.d2 == kW && so.d3 == kH);
	const uint32_t sgen_surf = so.d1;

	std::vector<uint8_t> dst(static_cast<size_t>(kRb) * kH, 0u);
	HostGuestChunk chunk{dst.data(), 0u, static_cast<uint32_t>(dst.size())};
	std::vector<double> frame_ms;
	frame_ms.reserve(60u);
	uint32_t last_seq = 0u;

	for (uint32_t i = 0u; i < 60u; ++i) {
		const int32_t r = static_cast<int32_t>((i * 3u + 1u) & 0x7Fu);
		const int32_t g = static_cast<int32_t>((i * 5u + 2u) & 0x7Fu);
		const uint32_t b = (i * 7u + 3u) & 0x7Fu;
		const auto t0 = std::chrono::steady_clock::now();
		auto sr = broker.surface_render(1, sid, sgen, sgen_surf, 1000u + i, 1u, r, g, b);
		assert(sr.d0 == NS_HYBRID_REPLY_OK_BASE);

		bool got_frame = false;
		const auto dl = t0 + std::chrono::seconds(2);
		while (std::chrono::steady_clock::now() < dl) {
			auto acq = broker.surface_acquire(1, sid, sgen, sgen_surf, kW, kH, kRb, last_seq, &chunk, 1u);
			assert(acq.d0 == NS_HYBRID_REPLY_OK_BASE);
			if (acq.d3 == 1u) {
				assert(acq.d1 != last_seq && acq.d2 == ((kW << 16) | kH));
				last_seq = acq.d1;
				got_frame = true;
				break;
			}
			::usleep(100);
		}
		assert(got_frame);
		const double ms = std::chrono::duration<double, std::milli>(
		    std::chrono::steady_clock::now() - t0).count();
		frame_ms.push_back(ms);

		/* Exact RGBA8 -> BE ARGB32 parity on first, middle, and last pixel. */
		const uint8_t exp[4] = {0xFEu, static_cast<uint8_t>(r), static_cast<uint8_t>(g), static_cast<uint8_t>(b)};
		assert(std::memcmp(dst.data(), exp, 4u) == 0);
		assert(std::memcmp(dst.data() + (static_cast<size_t>(kH / 2u) * kRb + (kW / 2u) * 4u), exp, 4u) == 0);
		assert(std::memcmp(dst.data() + (static_cast<size_t>(kH) * kRb - 4u), exp, 4u) == 0);
	}

	std::sort(frame_ms.begin(), frame_ms.end());
	const double p50 = frame_ms[frame_ms.size() / 2u];
	const double p95 = frame_ms[(frame_ms.size() * 95u) / 100u];
	std::printf("[perf] 60x 640x480 HostShmSurface frames: p50=%.3f ms, p95=%.3f ms, max=%.3f ms\n",
	            p50, p95, frame_ms.back());
	assert(p95 < 16.6);

	/* 6. No-op render (arg0 == -2) does not advance seq. */
	{
		assert(broker.surface_render(1, sid, sgen, sgen_surf, 2000u, 1u, -2, 0, 0u).d0 == NS_HYBRID_REPLY_OK_BASE);
		::usleep(20000);
		auto acq = broker.surface_acquire(1, sid, sgen, sgen_surf, kW, kH, kRb, last_seq, &chunk, 1u);
		assert(acq.d0 == NS_HYBRID_REPLY_OK_BASE && acq.d1 == last_seq && acq.d3 == 0u);
	}

	/* 7. Stale surface_gen rejected cleanly. */
	assert(broker.surface_render(1, sid, sgen, sgen_surf + 99u, 2001u, 1u, 1, 2, 3u).d0 == HYBRID_ERR_STALE_SESSION);

	/* 8. Error render (arg0 == -1) populates GET_LAST_ERROR cleanly. */
	{
		assert(broker.surface_render(1, sid, sgen, sgen_surf, 2002u, 1u, -1, 0, 0u).d0 == NS_HYBRID_REPLY_OK_BASE);
		auto dl = std::chrono::steady_clock::now() + std::chrono::seconds(2);
		std::string err_msg;
		uint32_t err_code = 0u;
		while (std::chrono::steady_clock::now() < dl) {
			auto gle = broker.get_last_error(1, sid, sgen, 256u);
			assert(gle.d0 == NS_HYBRID_REPLY_OK_BASE);
			if (gle.d1 > 0u) {
				err_msg.assign(gle.guest_write_bytes.begin(), gle.guest_write_bytes.end());
				err_code = gle.d2;
				break;
			}
			::usleep(1000);
		}
		assert(err_code == HYBRID_ERR_CODE_INTERNAL);
		assert(err_msg.find("sh_render_surface returned error -7") != std::string::npos);
		for (unsigned char c : err_msg) assert(c >= 0x20u && c < 0x7Fu);
	}

	/* 9. Latest-frame coalescing: replace pending SurfaceRender in place without backlog. */
	{
		/* Pause worker briefly with a valid render, then flood 25 rapid renders and confirm
		 * coalescing fires (d3 == 1) and the queue never hits BUSY. */
		int coalesced_count = 0;
		for (uint32_t i = 0u; i < 25u; ++i) {
			auto sr = broker.surface_render(1, sid, sgen, sgen_surf, 3000u + i, 1u,
			                                static_cast<int32_t>(i + 1u), 0x22, 0x33u);
			assert(sr.d0 == NS_HYBRID_REPLY_OK_BASE);
			if (sr.d3 == 1u) ++coalesced_count;
		}
		/* Wait for final frame and verify it reflects the latest args (r=25, g=0x22, b=0x33). */
		bool saw_latest = false;
		auto dl = std::chrono::steady_clock::now() + std::chrono::seconds(2);
		while (std::chrono::steady_clock::now() < dl) {
			auto acq = broker.surface_acquire(1, sid, sgen, sgen_surf, kW, kH, kRb, last_seq, &chunk, 1u);
			if (acq.d0 == NS_HYBRID_REPLY_OK_BASE && acq.d3 == 1u) {
				last_seq = acq.d1;
				if (dst[0] == 0xFEu && dst[1] == 25u && dst[2] == 0x22u && dst[3] == 0x33u) {
					saw_latest = true;
					break;
				}
			}
			::usleep(200);
		}
		assert(saw_latest);
		assert(coalesced_count >= 1);
		std::printf("[test] v1.1 coalescing confirmed: %d/25 updates coalesced in place\n", coalesced_count);
	}

	/* 10. Clean close & PID reap. */
	const pid_t pid = broker.worker_pid_for_test(sid, sgen);
	assert(pid > 0);
	assert(broker.close_session(1, sid, sgen).d0 == NS_HYBRID_REPLY_OK_BASE);
	assert(wait_pid_dead(pid, 2000));
	std::printf("PASS hybrid_broker_test: v11_surface_60fps_coalescing_diag_and_linker_exports\n");
}

void test_resolve_worker_sb_preference_and_fallback() {
	const std::string base = g_tmp_dir + "/sb_resolve_test";
	const std::string contents_dir = base + "/Contents";
	const std::string macos_dir = contents_dir + "/MacOS";
	const std::string resources_dir = contents_dir + "/Resources";
	assert(::mkdir(base.c_str(), 0755) == 0);
	assert(::mkdir(contents_dir.c_str(), 0755) == 0);
	assert(::mkdir(macos_dir.c_str(), 0755) == 0);
	assert(::mkdir(resources_dir.c_str(), 0755) == 0);

	const std::string sibling_sb = macos_dir + "/hybrid_worker.sb";
	const std::string resources_sb = resources_dir + "/hybrid_worker.sb";
	const std::string expected_resources = macos_dir + "/../Resources/hybrid_worker.sb";

	/* 1. Empty when neither sibling nor ../Resources/hybrid_worker.sb exists (and empty exec_dir). */
	assert(HybridBroker::resolve_worker_sb_for_dir("", nullptr, "").empty());
	assert(HybridBroker::resolve_worker_sb_for_dir("", "", macos_dir).empty());

	/* 2. A directory at sibling path is ignored (requires regular file). */
	assert(::mkdir(sibling_sb.c_str(), 0755) == 0);
	assert(HybridBroker::resolve_worker_sb_for_dir("", nullptr, macos_dir).empty());

	/* 3. Packaged bundle fallback: ../Resources/hybrid_worker.sb when sibling file is absent. */
	{
		std::ifstream src(g_worker_sb, std::ios::binary);
		assert(src.good());
		std::ofstream dst(resources_sb, std::ios::binary | std::ios::trunc);
		assert(dst.good());
		dst << src.rdbuf();
		dst.close();
		assert(dst.good());
	}
	assert(HybridBroker::resolve_worker_sb_for_dir("", nullptr, macos_dir) == expected_resources);
	assert(HybridBroker::resolve_worker_sb_for_dir("", "", macos_dir) == expected_resources);
	assert(::rmdir(sibling_sb.c_str()) == 0);
	assert(HybridBroker::resolve_worker_sb_for_dir("", nullptr, macos_dir) == expected_resources);

	/* 4. Sibling hybrid_worker.sb (dev/build tree) wins over ../Resources/hybrid_worker.sb. */
	{
		std::ofstream dst(sibling_sb, std::ios::binary | std::ios::trunc);
		dst << "(version 1)\n(deny default)\n";
		dst.close();
		assert(dst.good());
	}
	assert(HybridBroker::resolve_worker_sb_for_dir("", nullptr, macos_dir) == sibling_sb);

	/* 5. NS_HYBRID_WORKER_SB env beats sibling and ../Resources; override beats env. */
	assert(HybridBroker::resolve_worker_sb_for_dir("", "/env/hybrid_worker.sb", macos_dir) ==
	       "/env/hybrid_worker.sb");
	assert(HybridBroker::resolve_worker_sb_for_dir("/override/hybrid_worker.sb",
	                                             "/env/hybrid_worker.sb", macos_dir) ==
	       "/override/hybrid_worker.sb");

	/* 6. Live HybridBroker::resolve_worker_sb() respects override > NS_HYBRID_WORKER_SB. */
	{
		assert(::setenv("NS_HYBRID_WORKER_SB", "/env/live_worker.sb", 1) == 0);
		HybridBrokerConfig cfg_override = make_cfg();
		cfg_override.worker_sb_path = "/override/live_worker.sb";
		HybridBroker broker_override(cfg_override);
		assert(broker_override.resolve_worker_sb() == "/override/live_worker.sb");

		HybridBrokerConfig cfg_env = make_cfg();
		cfg_env.worker_sb_path.clear();
		HybridBroker broker_env(cfg_env);
		assert(broker_env.resolve_worker_sb() == "/env/live_worker.sb");
		assert(::setenv("NS_HYBRID_WORKER_SB", g_worker_sb.c_str(), 1) == 0);
	}

	/* 7. End-to-end launch using the resolved ../Resources/hybrid_worker.sb path, plus
	 *    fail-closed rejection when the resolved profile path does not exist. */
	{
		auto pkg = build_package("test.sb.resources", build_wasm(WasmOpts{}));
		write_store({{pkg.canonical_hex, pkg.package_id, "approved", "local_dev", 64, 5000, false}});

		HybridBrokerConfig cfg_res = make_cfg();
		assert(::unlink(sibling_sb.c_str()) == 0);
		cfg_res.worker_sb_path = HybridBroker::resolve_worker_sb_for_dir("", nullptr, macos_dir);
		assert(cfg_res.worker_sb_path == expected_resources);
		HybridBroker broker_res(cfg_res);
		auto [sid, sgen] = open_and_wait_ready(broker_res, 1, pkg);
		assert(broker_res.close_session(1, sid, sgen).d0 == NS_HYBRID_REPLY_OK_BASE);

		HybridBrokerConfig cfg_missing = make_cfg();
		cfg_missing.worker_sb_path = base + "/missing_hybrid_worker.sb";
		HybridBroker broker_missing(cfg_missing);
		auto ob = broker_missing.open_begin(1, pkg.manifest, pkg.pef_len, pkg.payload_len);
		assert(ob.d0 == NS_HYBRID_REPLY_OK_BASE);
		upload_all(broker_missing, 1, ob.d1, ob.d2, pkg);
		assert(broker_missing.open_commit(1, ob.d1, ob.d2).d0 == NS_HYBRID_REPLY_OK_BASE);
		auto ev = wait_poll_event(broker_missing, 1, ob.d1, ob.d2, 1024);
		assert(ev.d0 == HYBRID_EVT_JOB_ERROR && ev.d2 == HYBRID_ERR_CODE_INTERNAL);
		auto ev2 = wait_poll_event(broker_missing, 1, ob.d1, ob.d2, 1024);
		assert(ev2.d0 == HYBRID_EVT_SESSION_CLOSED);
		assert(broker_missing.close_session(1, ob.d1, ob.d2).d0 == NS_HYBRID_REPLY_OK_BASE);
	}

	assert(::unlink(resources_sb.c_str()) == 0);
	assert(::rmdir(resources_dir.c_str()) == 0);
	assert(::rmdir(macos_dir.c_str()) == 0);
	assert(::rmdir(contents_dir.c_str()) == 0);
	assert(::rmdir(base.c_str()) == 0);
	std::printf("PASS hybrid_broker_test: resolve_worker_sb_preference_and_fallback\n");
}

} // namespace

int main() {
	(void)rd_u32_be;
	/* Keep SIGPIPE at SIG_DFL so SO_NOSIGPIPE on socketpair is genuinely proven! */
	std::signal(SIGPIPE, SIG_DFL);
	char tmpl[] = "/tmp/hybrid_broker_test.XXXXXX";
	char *dir = ::mkdtemp(tmpl);
	assert(dir != nullptr);
	g_tmp_dir = dir;
	g_store_path = g_tmp_dir + "/hybrid-approvals.json";

	const char *wb = std::getenv("NS_HYBRID_WORKER_BIN");
	const char *ws = std::getenv("NS_HYBRID_WORKER_SB");
	assert(wb && *wb && ws && *ws);
	g_worker_bin = wb;
	g_worker_sb = ws;

	test_pending_approval_event_format_and_ratelimit();
	test_seatbelt_selftest();
	test_rejections_before_exec();
	test_dynamic_approval_and_tiles();
	test_concurrent_mixed_sessions();
	test_stress_128mib();
	test_isolation_trap_timeout_sigkill();
	test_streams_dedup_queue_killswitch_reset();
	test_streaming_v04_18mib_upload_download_and_cancel();
	test_shsg_v1_signing_revocation_and_json_killswitch();
	test_review_hardening_guards();
	test_worker_terminates_promptly_on_sigterm();
	test_v11_surface_60fps_coalescing_diag_and_linker_exports();
	test_resolve_worker_sb_preference_and_fallback();

	::unlink(g_store_path.c_str());
	::rmdir(g_tmp_dir.c_str());
	std::printf("PASS hybrid_broker_test: ALL 14 SUITES PASSED\n");
	return 0;
}
