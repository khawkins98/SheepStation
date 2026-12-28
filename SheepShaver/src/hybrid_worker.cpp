/*
 * hybrid_worker.cpp - Signed, Seatbelt-restricted WebAssembly worker binary.
 *
 * Linked ONLY against macOS JavaScriptCore + CommonCrypto + libc++.
 * Communicates strictly over private socketpair fd 3 using bounded length-prefixed
 * big-endian binary frames: [type: u16 BE][len: u32 BE][payload].
 *
 * Security invariants:
 *   - Scrubs environment (caller also passes minimal envp).
 *   - Runs a strict zero-copy static Wasm validator BEFORE JavaScriptCore sees
 *     a single byte of the module.
 *   - Rejects imports, start section, missing max_pages, excess max_pages,
 *     wrong export signatures, extra unexpected exports, duplicate sections,
 *     non-canonical LEB128, and invalid UTF-8.
 *   - Verifies sh_abi_version() == 0x00010000 immediately after instantiation.
 *   - Streams are staged purely in worker memory (never touches host filesystem).
 */
#include "hybrid_broker.h"
#include "host_shm_surface.h"

#include <JavaScriptCore/JavaScriptCore.h>
#if defined(__APPLE__)
#include <CommonCrypto/CommonDigest.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/mman.h>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

constexpr uint32_t kMaxWasmPagesHard   = 65536u;
constexpr uint32_t kMaxStreamCount     = 4u;

bool is_supported_abi_version(uint32_t abi_u32) {
	return abi_u32 == NS_HYBRID_MODULE_ABI_VERSION ||
	       abi_u32 == NS_HYBRID_MODULE_ABI_V11_VERSION;
}

uint16_t rd_u16_be(const uint8_t *p) {
	return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint32_t rd_u32_be(const uint8_t *p) {
	return (static_cast<uint32_t>(p[0]) << 24) |
	       (static_cast<uint32_t>(p[1]) << 16) |
	       (static_cast<uint32_t>(p[2]) << 8) |
	       static_cast<uint32_t>(p[3]);
}

uint32_t rd_u32_le(const uint8_t *p) {
	return static_cast<uint32_t>(p[0]) |
	       (static_cast<uint32_t>(p[1]) << 8) |
	       (static_cast<uint32_t>(p[2]) << 16) |
	       (static_cast<uint32_t>(p[3]) << 24);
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

void append_u32_be(std::vector<uint8_t> &out, uint32_t v) {
	uint8_t b[4];
	wr_u32_be(b, v);
	out.insert(out.end(), b, b + 4);
}

bool read_exact(int fd, void *buf, size_t n) {
	uint8_t *p = static_cast<uint8_t *>(buf);
	size_t got = 0;
	while (got < n) {
		ssize_t r = ::read(fd, p + got, n - got);
		if (r < 0) {
			if (errno == EINTR) continue;
			return false;
		}
		if (r == 0) return false;
		got += static_cast<size_t>(r);
	}
	return true;
}

bool read_header_with_optional_fd(int fd, uint8_t hdr[6], int &out_fd, bool &out_cmsg_err) {
	out_fd = -1;
	out_cmsg_err = false;
	size_t got = 0;
	int recv_flags = 0;
#ifdef MSG_CMSG_CLOEXEC
	recv_flags = MSG_CMSG_CLOEXEC;
#endif
	while (got < 6u) {
		struct iovec iov {};
		iov.iov_base = hdr + got;
		iov.iov_len = 6u - got;
		alignas(struct cmsghdr) char cmsg_buf[CMSG_SPACE(sizeof(int) * 4)] = {};
		struct msghdr msg {};
		msg.msg_iov = &iov;
		msg.msg_iovlen = 1;
		msg.msg_control = cmsg_buf;
		msg.msg_controllen = sizeof(cmsg_buf);
		ssize_t r = ::recvmsg(fd, &msg, recv_flags);
		if (r < 0) {
			if (errno == EINTR) continue;
			if (out_fd >= 0) { ::close(out_fd); out_fd = -1; }
			return false;
		}
		if (r == 0) {
			if (out_fd >= 0) { ::close(out_fd); out_fd = -1; }
			return false;
		}
		if ((msg.msg_flags & MSG_CTRUNC) != 0) {
			out_cmsg_err = true;
		}
		for (struct cmsghdr *cm = CMSG_FIRSTHDR(&msg); cm != nullptr; cm = CMSG_NXTHDR(&msg, cm)) {
			if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS) {
				size_t data_len = cm->cmsg_len > CMSG_LEN(0) ? (cm->cmsg_len - CMSG_LEN(0)) : 0u;
				size_t n_fds = data_len / sizeof(int);
				const uint8_t *raw = reinterpret_cast<const uint8_t *>(CMSG_DATA(cm));
				for (size_t i = 0; i < n_fds; ++i) {
					int rfd = -1;
					std::memcpy(&rfd, raw + i * sizeof(int), sizeof(int));
					if (rfd < 0) continue;
					if (out_fd < 0 && !out_cmsg_err) {
						int flags = ::fcntl(rfd, F_GETFD, 0);
						if (flags >= 0) ::fcntl(rfd, F_SETFD, flags | FD_CLOEXEC);
						out_fd = rfd;
					} else {
						::close(rfd);
						out_cmsg_err = true;
					}
				}
			}
		}
		got += static_cast<size_t>(r);
	}
	if (out_cmsg_err && out_fd >= 0) {
		::close(out_fd);
		out_fd = -1;
	}
	return true;
}

bool write_exact(int fd, const void *buf, size_t n) {
	const uint8_t *p = static_cast<const uint8_t *>(buf);
	size_t sent = 0;
	while (sent < n) {
		ssize_t r = ::write(fd, p + sent, n - sent);
		if (r < 0) {
			if (errno == EINTR) continue;
			return false;
		}
		if (r == 0) return false;
		sent += static_cast<size_t>(r);
	}
	return true;
}

bool send_frame(int fd, uint16_t type, const uint8_t *payload, uint32_t len) {
	uint8_t hdr[6];
	wr_u16_be(hdr, type);
	wr_u32_be(hdr + 2, len);
	if (!write_exact(fd, hdr, sizeof(hdr))) return false;
	if (len > 0 && !write_exact(fd, payload, len)) return false;
	return true;
}

bool send_err(int fd, uint32_t err_code, const std::string &detail) {
	std::string d = detail;
	if (d.size() > 1024) d.resize(1024);
	std::vector<uint8_t> body(6 + d.size());
	wr_u32_be(body.data(), err_code);
	wr_u16_be(body.data() + 4, static_cast<uint16_t>(d.size()));
	if (!d.empty()) std::memcpy(body.data() + 6, d.data(), d.size());
	return send_frame(fd, HYBRID_WMSG_RSP_ERR, body.data(), static_cast<uint32_t>(body.size()));
}

/* ---- Strict UTF-8 checker (RFC 3629) ---- */
bool is_valid_utf8(const uint8_t *s, size_t len) {
	size_t i = 0;
	while (i < len) {
		uint8_t c = s[i];
		if (c < 0x80u) {
			++i;
		} else if ((c & 0xE0u) == 0xC0u) {
			if (i + 1 >= len) return false;
			uint8_t c1 = s[i + 1];
			if ((c1 & 0xC0u) != 0x80u) return false;
			uint32_t cp = ((c & 0x1Fu) << 6) | (c1 & 0x3Fu);
			if (cp < 0x80u) return false;
			i += 2;
		} else if ((c & 0xF0u) == 0xE0u) {
			if (i + 2 >= len) return false;
			uint8_t c1 = s[i + 1], c2 = s[i + 2];
			if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u) return false;
			uint32_t cp = ((c & 0x0Fu) << 12) | ((c1 & 0x3Fu) << 6) | (c2 & 0x3Fu);
			if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) return false;
			i += 3;
		} else if ((c & 0xF8u) == 0xF0u) {
			if (i + 3 >= len) return false;
			uint8_t c1 = s[i + 1], c2 = s[i + 2], c3 = s[i + 3];
			if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u || (c3 & 0xC0u) != 0x80u) return false;
			uint32_t cp = ((c & 0x07u) << 18) | ((c1 & 0x3Fu) << 12) |
			              ((c2 & 0x3Fu) << 6) | (c3 & 0x3Fu);
			if (cp < 0x10000u || cp > 0x10FFFFu) return false;
			i += 4;
		} else {
			return false;
		}
	}
	return true;
}

/* ---- Strict canonical ULEB128 (u32) ---- */
bool read_uleb32(const uint8_t *data, size_t end, size_t &pos, uint32_t &out) {
	uint32_t result = 0;
	for (uint32_t i = 0; i < 5; ++i) {
		if (pos >= end) return false;
		uint8_t b = data[pos++];
		if (i == 4) {
			/* 5th byte cannot have continuation or bits above bit 3 */
			if ((b & 0xF0u) != 0) return false;
		}
		if ((b & 0x80u) == 0) {
			/* Reject non-canonical trailing zero byte */
			if (i > 0 && b == 0) return false;
			result |= static_cast<uint32_t>(b) << (i * 7);
			out = result;
			return true;
		}
		result |= static_cast<uint32_t>(b & 0x7Fu) << (i * 7);
	}
	return false;
}

bool read_name(const uint8_t *data, size_t end, size_t &pos, std::string &out) {
	uint32_t n = 0;
	if (!read_uleb32(data, end, pos, n)) return false;
	if (n > end - pos) return false;
	if (!is_valid_utf8(data + pos, n)) return false;
	out.assign(reinterpret_cast<const char *>(data + pos), n);
	pos += n;
	return true;
}

bool is_valid_valtype(uint8_t b) {
	switch (b) {
	case 0x7Fu: /* i32 */
	case 0x7Eu: /* i64 */
	case 0x7Du: /* f32 */
	case 0x7Cu: /* f64 */
	case 0x7Bu: /* v128 */
	case 0x70u: /* funcref */
	case 0x6Fu: /* externref */
		return true;
	default:
		return false;
	}
}

/* Skips a constant init expression ending in 0x0B. Only allows simple constant forms. */
bool skip_const_expr(const uint8_t *data, size_t end, size_t &pos) {
	if (pos >= end) return false;
	while (pos < end) {
		uint8_t op = data[pos++];
		if (op == 0x0Bu) return true;
		switch (op) {
		case 0x41u: { /* i32.const (SLEB128 up to 5 bytes) */
			uint32_t n = 0;
			while (true) {
				if (pos >= end || n >= 5) return false;
				uint8_t b = data[pos++];
				++n;
				if ((b & 0x80u) == 0) break;
			}
			break;
		}
		case 0x42u: { /* i64.const (SLEB128 up to 10 bytes) */
			uint32_t n = 0;
			while (true) {
				if (pos >= end || n >= 10) return false;
				uint8_t b = data[pos++];
				++n;
				if ((b & 0x80u) == 0) break;
			}
			break;
		}
		case 0x43u: /* f32.const */
			if (end - pos < 4) return false;
			pos += 4;
			break;
		case 0x44u: /* f64.const */
			if (end - pos < 8) return false;
			pos += 8;
			break;
		case 0x23u: { /* global.get */
			uint32_t idx = 0;
			if (!read_uleb32(data, end, pos, idx)) return false;
			break;
		}
		case 0xD0u: /* ref.null */
			if (pos >= end || !is_valid_valtype(data[pos++])) return false;
			break;
		case 0xD2u: { /* ref.func */
			uint32_t idx = 0;
			if (!read_uleb32(data, end, pos, idx)) return false;
			break;
		}
		default:
			return false;
		}
	}
	return false;
}

struct FuncType {
	std::vector<uint8_t> params;
	std::vector<uint8_t> results;

	bool matches(std::initializer_list<uint8_t> p, std::initializer_list<uint8_t> r) const {
		return params.size() == p.size() && results.size() == r.size() &&
		       std::equal(params.begin(), params.end(), p.begin()) &&
		       std::equal(results.begin(), results.end(), r.begin());
	}
};

struct MemLimit {
	bool has_max = false;
	uint32_t min_pages = 0;
	uint32_t max_pages = 0;
};

struct WasmExport {
	std::string name;
	uint8_t kind = 0;
	uint32_t idx = 0;
};

struct ValidatedWasmInfo {
	uint32_t mem_min_pages = 0;
	uint32_t mem_max_pages = 0;
	bool has_render_tile = false;
	bool has_streams = false;
	bool has_surface = false;
};

/* Section order in Wasm 1.0 (+ DataCount section 12 before Code section 10). */
int section_order_rank(uint8_t sec_id) {
	switch (sec_id) {
	case 1: return 1;
	case 2: return 2;
	case 3: return 3;
	case 4: return 4;
	case 5: return 5;
	case 6: return 6;
	case 7: return 7;
	case 8: return 8;
	case 9: return 9;
	case 12: return 10;
	case 10: return 11;
	case 11: return 12;
	default: return -1;
	}
}

bool validate_wasm_04(const uint8_t *data, size_t len, uint32_t negotiated_max_pages,
                      uint16_t opt_features, ValidatedWasmInfo &info, uint32_t &err_code,
                      std::string &err_msg) {
	err_code = HYBRID_ERR_CODE_MALFORMED;
	if ((opt_features & ~HYBRID_FEAT_KNOWN_MASK_V11) != 0) {
		err_msg = "unknown optional_features bit";
		return false;
	}
	const bool allow_tiles = (opt_features & HYBRID_FEAT_VIEWPORT_TILES) != 0;
	const bool allow_streams = (opt_features & HYBRID_FEAT_STREAMS) != 0;
	const bool allow_surface = (opt_features & NS_HYBRID_FEAT_SURFACE) != 0;
	if (len < 8 ||
	    data[0] != 0x00 || data[1] != 0x61 || data[2] != 0x73 || data[3] != 0x6D ||
	    data[4] != 0x01 || data[5] != 0x00 || data[6] != 0x00 || data[7] != 0x00) {
		err_msg = "invalid wasm magic or version";
		return false;
	}

	bool seen_sec[13] = {};
	int last_rank = 0;
	std::vector<FuncType> types;
	std::vector<uint32_t> func_types;
	std::vector<MemLimit> mems;
	std::vector<WasmExport> exports;
	std::unordered_set<std::string> export_names;
	uint32_t table_count = 0;
	uint32_t global_count = 0;
	bool has_data_count = false;
	uint32_t data_count = 0;
	uint32_t code_count = 0;
	bool has_code_sec = false;

	size_t pos = 8;
	while (pos < len) {
		uint8_t sec_id = data[pos++];
		if (sec_id > 12) {
			err_msg = "invalid wasm section id";
			return false;
		}
		uint32_t sec_size = 0;
		if (!read_uleb32(data, len, pos, sec_size)) {
			err_msg = "invalid section size LEB128";
			return false;
		}
		if (sec_size > len - pos) {
			err_msg = "section exceeds module bounds";
			return false;
		}
		size_t sec_end = pos + sec_size;
		size_t p = pos;

		if (sec_id == 0) {
			/* Custom section: validate UTF-8 name, skip payload in O(1). */
			std::string cname;
			if (!read_name(data, sec_end, p, cname)) {
				err_msg = "invalid custom section name";
				return false;
			}
			pos = sec_end;
			continue;
		}

		if (seen_sec[sec_id]) {
			err_msg = "duplicate wasm section";
			return false;
		}
		seen_sec[sec_id] = true;
		int rank = section_order_rank(sec_id);
		if (rank <= last_rank) {
			err_msg = "out-of-order wasm section";
			return false;
		}
		last_rank = rank;

		switch (sec_id) {
		case 1: { /* Type */
			uint32_t count = 0;
			if (!read_uleb32(data, sec_end, p, count) || count > 65536u) {
				err_msg = "invalid type section count";
				return false;
			}
			types.reserve(count);
			for (uint32_t i = 0; i < count; ++i) {
				if (p >= sec_end || data[p++] != 0x60u) {
					err_msg = "invalid functype tag";
					return false;
				}
				FuncType ft;
				uint32_t np = 0;
				if (!read_uleb32(data, sec_end, p, np) || np > sec_end - p) {
					err_msg = "invalid param count";
					return false;
				}
				ft.params.reserve(np);
				for (uint32_t j = 0; j < np; ++j) {
					uint8_t t = data[p++];
					if (!is_valid_valtype(t)) {
						err_msg = "invalid param valtype";
						return false;
					}
					ft.params.push_back(t);
				}
				uint32_t nr = 0;
				if (!read_uleb32(data, sec_end, p, nr) || nr > sec_end - p) {
					err_msg = "invalid result count";
					return false;
				}
				ft.results.reserve(nr);
				for (uint32_t j = 0; j < nr; ++j) {
					uint8_t t = data[p++];
					if (!is_valid_valtype(t)) {
						err_msg = "invalid result valtype";
						return false;
					}
					ft.results.push_back(t);
				}
				types.push_back(std::move(ft));
			}
			break;
		}
		case 2: { /* Import: MUST be absent or count == 0 */
			uint32_t count = 0;
			if (!read_uleb32(data, sec_end, p, count)) {
				err_msg = "invalid import section count";
				return false;
			}
			if (count != 0) {
				err_msg = "wasm module imports are forbidden";
				return false;
			}
			break;
		}
		case 3: { /* Function */
			uint32_t count = 0;
			if (!read_uleb32(data, sec_end, p, count) || count > 1000000u) {
				err_msg = "invalid function section count";
				return false;
			}
			func_types.reserve(count);
			for (uint32_t i = 0; i < count; ++i) {
				uint32_t tidx = 0;
				if (!read_uleb32(data, sec_end, p, tidx) || tidx >= types.size()) {
					err_msg = "invalid function type index";
					return false;
				}
				func_types.push_back(tidx);
			}
			break;
		}
		case 4: { /* Table */
			uint32_t count = 0;
			if (!read_uleb32(data, sec_end, p, count) || count > 1024u) {
				err_msg = "invalid table count";
				return false;
			}
			table_count = count;
			for (uint32_t i = 0; i < count; ++i) {
				if (p >= sec_end) {
					err_msg = "truncated table entry";
					return false;
				}
				uint8_t elem = data[p++];
				if (elem != 0x70u && elem != 0x6Fu) {
					err_msg = "invalid table element type";
					return false;
				}
				if (p >= sec_end) {
					err_msg = "truncated table limits";
					return false;
				}
				uint8_t lim = data[p++];
				if (lim != 0x00u && lim != 0x01u) {
					err_msg = "invalid table limit flags";
					return false;
				}
				uint32_t tmin = 0, tmax = 0;
				if (!read_uleb32(data, sec_end, p, tmin)) {
					err_msg = "invalid table min";
					return false;
				}
				if (lim == 0x01u) {
					if (!read_uleb32(data, sec_end, p, tmax) || tmin > tmax) {
						err_msg = "invalid table max";
						return false;
					}
				}
			}
			break;
		}
		case 5: { /* Memory */
			uint32_t count = 0;
			/* Reject multi-memory modules so an unexported memory 0 cannot bypass max_pages. */
			if (!read_uleb32(data, sec_end, p, count) || count > 1u) {
				err_msg = "invalid memory section count";
				return false;
			}
			for (uint32_t i = 0; i < count; ++i) {
				if (p >= sec_end) {
					err_msg = "truncated memory limits";
					return false;
				}
				uint8_t flags = data[p++];
				if (flags != 0x00u && flags != 0x01u) {
					err_msg = "unsupported memory limit flags";
					return false;
				}
				MemLimit ml;
				if (!read_uleb32(data, sec_end, p, ml.min_pages)) {
					err_msg = "invalid memory min pages";
					return false;
				}
				if (flags == 0x01u) {
					ml.has_max = true;
					if (!read_uleb32(data, sec_end, p, ml.max_pages)) {
						err_msg = "invalid memory max pages";
						return false;
					}
					if (ml.min_pages > ml.max_pages) {
						err_msg = "memory min exceeds max";
						return false;
					}
				}
				mems.push_back(ml);
			}
			break;
		}
		case 6: { /* Global */
			uint32_t count = 0;
			if (!read_uleb32(data, sec_end, p, count) || count > 65536u) {
				err_msg = "invalid global count";
				return false;
			}
			global_count = count;
			for (uint32_t i = 0; i < count; ++i) {
				if (sec_end - p < 2 || !is_valid_valtype(data[p++])) {
					err_msg = "invalid global valtype";
					return false;
				}
				uint8_t mut = data[p++];
				if (mut != 0 && mut != 1) {
					err_msg = "invalid global mutability";
					return false;
				}
				if (!skip_const_expr(data, sec_end, p)) {
					err_msg = "invalid global init expr";
					return false;
				}
			}
			break;
		}
		case 7: { /* Export */
			uint32_t count = 0;
			if (!read_uleb32(data, sec_end, p, count) || count > 1024u) {
				err_msg = "invalid export count";
				return false;
			}
			for (uint32_t i = 0; i < count; ++i) {
				WasmExport ex;
				if (!read_name(data, sec_end, p, ex.name)) {
					err_msg = "invalid export name UTF-8";
					return false;
				}
				if (!export_names.insert(ex.name).second) {
					err_msg = "duplicate export name";
					return false;
				}
				if (p >= sec_end) {
					err_msg = "truncated export descriptor";
					return false;
				}
				ex.kind = data[p++];
				if (ex.kind > 3) {
					err_msg = "invalid export kind";
					return false;
				}
				if (!read_uleb32(data, sec_end, p, ex.idx)) {
					err_msg = "invalid export index";
					return false;
				}
				exports.push_back(std::move(ex));
			}
			break;
		}
		case 8: { /* Start: FORBIDDEN */
			err_msg = "wasm start section is forbidden";
			return false;
		}
		case 9: { /* Element: validate count and rely on exact section bounds + JSC */
			uint32_t count = 0;
			if (!read_uleb32(data, sec_end, p, count) || count > sec_end - p) {
				err_msg = "invalid element section";
				return false;
			}
			p = sec_end;
			break;
		}
		case 12: { /* DataCount */
			has_data_count = true;
			if (!read_uleb32(data, sec_end, p, data_count)) {
				err_msg = "invalid data count";
				return false;
			}
			break;
		}
		case 10: { /* Code: O(N_bodies) jump per body */
			has_code_sec = true;
			if (!read_uleb32(data, sec_end, p, code_count)) {
				err_msg = "invalid code section count";
				return false;
			}
			if (code_count != func_types.size()) {
				err_msg = "code count does not match function count";
				return false;
			}
			for (uint32_t i = 0; i < code_count; ++i) {
				uint32_t body_size = 0;
				if (!read_uleb32(data, sec_end, p, body_size) || body_size > sec_end - p) {
					err_msg = "invalid code body size";
					return false;
				}
				p += body_size;
			}
			break;
		}
		case 11: { /* Data: O(N_segments) jump per segment for 128 MiB speed */
			uint32_t count = 0;
			if (!read_uleb32(data, sec_end, p, count)) {
				err_msg = "invalid data section count";
				return false;
			}
			if (has_data_count && count != data_count) {
				err_msg = "data count mismatch";
				return false;
			}
			for (uint32_t i = 0; i < count; ++i) {
				uint32_t tag = 0;
				if (!read_uleb32(data, sec_end, p, tag) || tag > 2) {
					err_msg = "invalid data segment tag";
					return false;
				}
				if (tag == 2) {
					uint32_t mem_idx = 0;
					if (!read_uleb32(data, sec_end, p, mem_idx) || mem_idx >= mems.size()) {
						err_msg = "invalid data segment memory index";
						return false;
					}
				}
				if (tag == 0 || tag == 2) {
					if (!skip_const_expr(data, sec_end, p)) {
						err_msg = "invalid data segment offset expr";
						return false;
					}
				}
				uint32_t init_len = 0;
				if (!read_uleb32(data, sec_end, p, init_len) || init_len > sec_end - p) {
					err_msg = "invalid data segment length";
					return false;
				}
				p += init_len;
			}
			break;
		}
		default:
			err_msg = "unexpected section";
			return false;
		}

		if (p != sec_end) {
			err_msg = "trailing or unconsumed bytes inside wasm section";
			return false;
		}
		pos = sec_end;
	}

	if (pos != len) {
		err_msg = "trailing bytes after wasm module";
		return false;
	}
	if (!func_types.empty() && !has_code_sec) {
		err_msg = "missing code section";
		return false;
	}

	/* Verify exact export set and exact signatures. */
	auto find_export = [&](const char *name) -> const WasmExport * {
		for (const auto &ex : exports) {
			if (ex.name == name) return &ex;
		}
		return nullptr;
	};

	/* Allow ONLY the 3 benign LLVM/lld linker exports with exact kind and valid index. */
	size_t benign_count = 0u;
	for (const auto &ex : exports) {
		if (ex.name == "__data_end" || ex.name == "__heap_base") {
			if (ex.kind != 0x03u || ex.idx >= global_count) {
				err_msg = std::string("benign linker export must be a valid global: ") + ex.name;
				return false;
			}
			++benign_count;
		} else if (ex.name == "__indirect_function_table") {
			if (ex.kind != 0x01u || ex.idx >= table_count) {
				err_msg = "__indirect_function_table must be a valid table";
				return false;
			}
			++benign_count;
		}
	}

	const size_t expected_count = 6u + (allow_tiles ? 1u : 0u) + (allow_streams ? 2u : 0u) +
	                              (allow_surface ? 1u : 0u) + benign_count;
	if (exports.size() != expected_count) {
		err_msg = "export count mismatch for declared optional_features";
		return false;
	}

	const WasmExport *ex_mem = find_export(NS_HYBRID_WASM_EXPORT_MEMORY);
	if (!ex_mem || ex_mem->kind != 2 || ex_mem->idx >= mems.size()) {
		err_msg = "missing or invalid exported memory";
		return false;
	}
	const MemLimit &ml = mems[ex_mem->idx];
	if (!ml.has_max || ml.max_pages == 0) {
		err_msg = "exported memory must declare explicit max_pages > 0";
		return false;
	}
	uint32_t max_cap = std::min(negotiated_max_pages, kMaxWasmPagesHard);
	if (ml.max_pages > max_cap) {
		err_code = HYBRID_ERR_CODE_QUOTA_EXCEEDED;
		err_msg = "exported memory max_pages exceeds approved quota";
		return false;
	}

	auto check_func_sig = [&](const char *name,
	                          std::initializer_list<uint8_t> params,
	                          std::initializer_list<uint8_t> results) -> bool {
		const WasmExport *ex = find_export(name);
		if (!ex || ex->kind != 0 || ex->idx >= func_types.size()) {
			err_msg = std::string("missing or non-func export: ") + name;
			return false;
		}
		const FuncType &ft = types[func_types[ex->idx]];
		if (!ft.matches(params, results)) {
			err_msg = std::string("wrong signature for export: ") + name;
			return false;
		}
		return true;
	};

	constexpr uint8_t I32 = 0x7Fu;
	if (!check_func_sig(NS_HYBRID_WASM_EXPORT_ABI_VERSION, {}, {I32})) return false;
	if (!check_func_sig(NS_HYBRID_WASM_EXPORT_ALLOC, {I32}, {I32})) return false;
	if (!check_func_sig(NS_HYBRID_WASM_EXPORT_FREE, {I32, I32}, {})) return false;
	if (!check_func_sig(NS_HYBRID_WASM_EXPORT_DISPATCH, {I32, I32, I32, I32, I32, I32}, {I32})) return false;
	if (!check_func_sig(NS_HYBRID_WASM_EXPORT_CLOSE, {I32}, {I32})) return false;

	if (allow_tiles) {
		if (!check_func_sig(NS_HYBRID_WASM_EXPORT_RENDER_TILE,
		                    {I32, I32, I32, I32, I32, I32, I32}, {I32})) return false;
	} else if (find_export(NS_HYBRID_WASM_EXPORT_RENDER_TILE) != nullptr) {
		err_msg = "unexpected sh_render_tile export when HYBRID_FEAT_VIEWPORT_TILES is clear";
		return false;
	}

	if (allow_streams) {
		if (!check_func_sig(NS_HYBRID_WASM_EXPORT_STREAM_COMMIT,
		                    {I32, I32, I32, I32, I32, I32, I32, I32}, {I32})) return false;
		if (!check_func_sig(NS_HYBRID_WASM_EXPORT_STREAM_EXPORT,
		                    {I32, I32, I32, I32, I32}, {I32})) return false;
	} else {
		if (find_export(NS_HYBRID_WASM_EXPORT_STREAM_COMMIT) != nullptr ||
		    find_export(NS_HYBRID_WASM_EXPORT_STREAM_EXPORT) != nullptr) {
			err_msg = "unexpected stream export when HYBRID_FEAT_STREAMS is clear";
			return false;
		}
	}

	if (allow_surface) {
		if (!check_func_sig(NS_HYBRID_WASM_EXPORT_RENDER_SURFACE,
		                    {I32, I32, I32, I32, I32, I32}, {I32})) return false;
	} else if (find_export(NS_HYBRID_WASM_EXPORT_RENDER_SURFACE) != nullptr) {
		err_msg = "unexpected sh_render_surface export when NS_HYBRID_FEAT_SURFACE is clear";
		return false;
	}

	info.mem_min_pages = ml.min_pages;
	info.mem_max_pages = ml.max_pages;
	info.has_render_tile = allow_tiles;
	info.has_streams = allow_streams;
	info.has_surface = allow_surface;
	return true;
}

/* ---- JSC helper wrappers ---- */
void free_malloc_buf(void *bytes, void *) {
	std::free(bytes);
}

std::string js_value_to_utf8(JSContextRef ctx, JSValueRef val) {
	if (!val) return std::string();
	JSStringRef s = JSValueToStringCopy(ctx, val, nullptr);
	if (!s) return std::string();
	size_t max_len = JSStringGetMaximumUTF8CStringSize(s);
	std::string out(max_len, '\0');
	size_t n = JSStringGetUTF8CString(s, &out[0], max_len);
	JSStringRelease(s);
	if (n > 0) out.resize(n - 1);
	else out.clear();
	return out;
}

struct StreamState {
	bool is_download = false;
	uint32_t kind = 0;
	uint32_t total_bytes = 0;
	uint32_t received = 0; /* upload bytes received */
	uint32_t sent = 0;     /* download bytes read out */
	uint32_t next_seq = 0;
	bool committed = false;
	std::vector<uint8_t> meta;
	std::vector<uint8_t> data;
	uint8_t sha256[32] = {};
	CC_SHA256_CTX sha_ctx {};
};

class WorkerRuntime {
public:
	~WorkerRuntime() { shutdown(); }

	bool is_initialized() const { return initialized_; }

	void shutdown() {
		unmap_surface();
		if (ctx_) {
			if (exports_) { JSValueUnprotect(ctx_, exports_); exports_ = nullptr; }
			if (mem_obj_) { JSValueUnprotect(ctx_, mem_obj_); mem_obj_ = nullptr; }
			if (fn_alloc_) { JSValueUnprotect(ctx_, fn_alloc_); fn_alloc_ = nullptr; }
			if (fn_free_) { JSValueUnprotect(ctx_, fn_free_); fn_free_ = nullptr; }
			if (fn_dispatch_) { JSValueUnprotect(ctx_, fn_dispatch_); fn_dispatch_ = nullptr; }
			if (fn_close_) { JSValueUnprotect(ctx_, fn_close_); fn_close_ = nullptr; }
			if (fn_render_tile_) { JSValueUnprotect(ctx_, fn_render_tile_); fn_render_tile_ = nullptr; }
			if (fn_stream_commit_) { JSValueUnprotect(ctx_, fn_stream_commit_); fn_stream_commit_ = nullptr; }
			if (fn_stream_export_) { JSValueUnprotect(ctx_, fn_stream_export_); fn_stream_export_ = nullptr; }
			if (fn_render_surface_) { JSValueUnprotect(ctx_, fn_render_surface_); fn_render_surface_ = nullptr; }
			JSGlobalContextRelease(ctx_);
			ctx_ = nullptr;
		}
		streams_.clear();
		initialized_ = false;
		has_tiles_ = false;
		has_streams_ = false;
		has_surface_ = false;
		max_stream_quota_bytes_ = 0;
	}

	bool handle_init(const uint8_t *payload, uint32_t len,
	                 std::vector<uint8_t> &ok_out, uint32_t &err_code, std::string &err_msg) {
		if (initialized_) {
			err_code = HYBRID_ERR_CODE_MALFORMED;
			err_msg = "worker already initialized";
			return false;
		}
		if (len < 10) {
			err_code = HYBRID_ERR_CODE_MALFORMED;
			err_msg = "truncated INIT payload";
			return false;
		}
		const uint16_t opt_features = rd_u16_be(payload);
		if ((opt_features & ~HYBRID_FEAT_KNOWN_MASK_V11) != 0) {
			err_code = HYBRID_ERR_CODE_MALFORMED;
			err_msg = "INIT unknown optional_features bit";
			return false;
		}
		const bool allow_tiles = (opt_features & HYBRID_FEAT_VIEWPORT_TILES) != 0;
		const bool allow_streams = (opt_features & HYBRID_FEAT_STREAMS) != 0;
		const bool allow_surface = (opt_features & NS_HYBRID_FEAT_SURFACE) != 0;
		uint32_t max_mem_mib = rd_u32_be(payload + 2);
		uint32_t wasm_len = rd_u32_be(payload + 6);
		if (wasm_len == 0 || wasm_len != len - 10) {
			err_code = HYBRID_ERR_CODE_MALFORMED;
			err_msg = "INIT wasm_len mismatch";
			return false;
		}
		if (max_mem_mib == 0 || max_mem_mib > 4096u) {
			err_code = HYBRID_ERR_CODE_QUOTA_EXCEEDED;
			err_msg = "INIT max_mem_mib out of range";
			return false;
		}
		uint64_t negotiated_pages_64 = static_cast<uint64_t>(max_mem_mib) * 16ull;
		uint32_t negotiated_pages = negotiated_pages_64 > kMaxWasmPagesHard
			? kMaxWasmPagesHard
			: static_cast<uint32_t>(negotiated_pages_64);

		const uint8_t *wasm_ptr = payload + 10;
		ValidatedWasmInfo vinfo;
		if (!validate_wasm_04(wasm_ptr, wasm_len, negotiated_pages, opt_features, vinfo, err_code, err_msg)) {
			return false;
		}

		/* Zero-copy transfer into JSC Uint8Array for compile+instantiate. */
		uint8_t *wasm_copy = static_cast<uint8_t *>(std::malloc(wasm_len));
		if (!wasm_copy) {
			err_code = HYBRID_ERR_CODE_QUOTA_EXCEEDED;
			err_msg = "out of memory allocating wasm buffer";
			return false;
		}
		std::memcpy(wasm_copy, wasm_ptr, wasm_len);

		ctx_ = JSGlobalContextCreate(nullptr);
		if (!ctx_) {
			std::free(wasm_copy);
			err_code = HYBRID_ERR_CODE_INTERNAL;
			err_msg = "JSGlobalContextCreate failed";
			return false;
		}

		JSValueRef exc = nullptr;
		JSObjectRef ta = JSObjectMakeTypedArrayWithBytesNoCopy(
			ctx_, kJSTypedArrayTypeUint8Array, wasm_copy, wasm_len, free_malloc_buf, nullptr, &exc);
		if (!ta || exc) {
			if (!ta) std::free(wasm_copy);
			err_code = HYBRID_ERR_CODE_INTERNAL;
			err_msg = exc ? js_value_to_utf8(ctx_, exc) : "typed array creation failed";
			shutdown();
			return false;
		}

		JSObjectRef global = JSContextGetGlobalObject(ctx_);
		JSStringRef k_wasm = JSStringCreateWithUTF8CString("__sh_wasm");
		JSObjectSetProperty(ctx_, global, k_wasm, ta, kJSPropertyAttributeDontEnum, &exc);
		if (exc) {
			JSStringRelease(k_wasm);
			err_code = HYBRID_ERR_CODE_INTERNAL;
			err_msg = js_value_to_utf8(ctx_, exc);
			shutdown();
			return false;
		}

		const char *boot_js =
			"(function() {"
			"  const b = __sh_wasm;"
			"  delete globalThis.__sh_wasm;"
			"  const mod = new WebAssembly.Module(b);"
			"  const inst = new WebAssembly.Instance(mod, {});"
			"  return inst.exports;"
			"})()";
		JSStringRef script = JSStringCreateWithUTF8CString(boot_js);
		JSValueRef exp_val = JSEvaluateScript(ctx_, script, nullptr, nullptr, 1, &exc);
		JSStringRelease(script);
		JSStringRelease(k_wasm);
		if (!exp_val || exc || !JSValueIsObject(ctx_, exp_val)) {
			err_code = HYBRID_ERR_CODE_WORKER_TRAP;
			err_msg = exc ? js_value_to_utf8(ctx_, exc) : "wasm instantiation failed";
			shutdown();
			return false;
		}

		exports_ = JSValueToObject(ctx_, exp_val, &exc);
		JSValueProtect(ctx_, exports_);

		auto get_obj_prop = [&](const char *name) -> JSObjectRef {
			JSStringRef k = JSStringCreateWithUTF8CString(name);
			JSValueRef v = JSObjectGetProperty(ctx_, exports_, k, &exc);
			JSStringRelease(k);
			if (exc || !v || !JSValueIsObject(ctx_, v)) return nullptr;
			return JSValueToObject(ctx_, v, &exc);
		};

		mem_obj_ = get_obj_prop(NS_HYBRID_WASM_EXPORT_MEMORY);
		JSObjectRef fn_abi = get_obj_prop(NS_HYBRID_WASM_EXPORT_ABI_VERSION);
		fn_alloc_ = get_obj_prop(NS_HYBRID_WASM_EXPORT_ALLOC);
		fn_free_ = get_obj_prop(NS_HYBRID_WASM_EXPORT_FREE);
		fn_dispatch_ = get_obj_prop(NS_HYBRID_WASM_EXPORT_DISPATCH);
		fn_close_ = get_obj_prop(NS_HYBRID_WASM_EXPORT_CLOSE);
		if (allow_tiles) fn_render_tile_ = get_obj_prop(NS_HYBRID_WASM_EXPORT_RENDER_TILE);
		if (allow_streams) {
			fn_stream_commit_ = get_obj_prop(NS_HYBRID_WASM_EXPORT_STREAM_COMMIT);
			fn_stream_export_ = get_obj_prop(NS_HYBRID_WASM_EXPORT_STREAM_EXPORT);
		}
		if (allow_surface) {
			fn_render_surface_ = get_obj_prop(NS_HYBRID_WASM_EXPORT_RENDER_SURFACE);
		}

		if (!mem_obj_ || !fn_abi || !fn_alloc_ || !fn_free_ || !fn_dispatch_ || !fn_close_ ||
		    (allow_tiles && !fn_render_tile_) ||
		    (allow_streams && (!fn_stream_commit_ || !fn_stream_export_)) ||
		    (allow_surface && !fn_render_surface_)) {
			err_code = HYBRID_ERR_CODE_MALFORMED;
			err_msg = "failed to resolve required wasm exports";
			shutdown();
			return false;
		}

		JSValueProtect(ctx_, mem_obj_);
		JSValueProtect(ctx_, fn_alloc_);
		JSValueProtect(ctx_, fn_free_);
		JSValueProtect(ctx_, fn_dispatch_);
		JSValueProtect(ctx_, fn_close_);
		if (fn_render_tile_) JSValueProtect(ctx_, fn_render_tile_);
		if (fn_stream_commit_) JSValueProtect(ctx_, fn_stream_commit_);
		if (fn_stream_export_) JSValueProtect(ctx_, fn_stream_export_);
		if (fn_render_surface_) JSValueProtect(ctx_, fn_render_surface_);

		/* Immediately verify sh_abi_version() is 0x00010000 (1.0) or 0x00010001 (1.1). */
		JSValueRef abi_val = JSObjectCallAsFunction(ctx_, fn_abi, nullptr, 0, nullptr, &exc);
		if (exc || !abi_val || !JSValueIsNumber(ctx_, abi_val)) {
			err_code = HYBRID_ERR_CODE_WORKER_TRAP;
			err_msg = exc ? js_value_to_utf8(ctx_, exc) : "sh_abi_version trapped";
			shutdown();
			return false;
		}
		int32_t abi_i32 = static_cast<int32_t>(JSValueToNumber(ctx_, abi_val, &exc));
		uint32_t abi_u32 = static_cast<uint32_t>(abi_i32);
		if (!is_supported_abi_version(abi_u32)) {
			err_code = HYBRID_ERR_CODE_BAD_VERSION;
			err_msg = "sh_abi_version mismatch";
			shutdown();
			return false;
		}

		/* Force GC sweep of the temporary __sh_wasm typed array backing buffer. */
		JSGarbageCollect(ctx_);

		initialized_ = true;
		has_tiles_ = allow_tiles;
		has_streams_ = allow_streams;
		has_surface_ = allow_surface;
		max_stream_quota_bytes_ = static_cast<uint64_t>(std::min(max_mem_mib, 256u)) * 1024ull * 1024ull;

		size_t cur_bytes = 0;
		uint8_t *cur_ptr = get_mem_bytes(cur_bytes);
		(void)cur_ptr;
		uint32_t cur_pages = static_cast<uint32_t>(cur_bytes / 65536u);
		if (vinfo.mem_max_pages == 0 || cur_pages > vinfo.mem_max_pages) {
			err_code = HYBRID_ERR_CODE_INTERNAL;
			err_msg = "initial memory pages exceed declared max_pages";
			shutdown();
			return false;
		}

		ok_out.clear();
		append_u32_be(ok_out, abi_u32);
		append_u32_be(ok_out, cur_pages);
		append_u32_be(ok_out, vinfo.mem_max_pages);
		ok_out.push_back(static_cast<uint8_t>(opt_features & 0xFFu));
		return true;
	}

	bool handle_dispatch(const uint8_t *payload, uint32_t len,
	                     std::vector<uint8_t> &ok_out, uint32_t &err_code, std::string &err_msg) {
		if (!initialized_) {
			err_code = HYBRID_ERR_CODE_INTERNAL;
			err_msg = "worker not initialized";
			return false;
		}
		if (len < 16) {
			err_code = HYBRID_ERR_CODE_MALFORMED;
			err_msg = "truncated DISPATCH payload";
			return false;
		}
		uint32_t doc_handle = rd_u32_be(payload);
		uint32_t app_op     = rd_u32_be(payload + 4);
		uint32_t resp_cap   = rd_u32_be(payload + 8);
		uint32_t req_len    = rd_u32_be(payload + 12);
		if (req_len != len - 16 || req_len > kHybridMaxDispatchBytes || resp_cap > kHybridMaxDispatchBytes) {
			err_code = HYBRID_ERR_CODE_OVERFLOW;
			err_msg = "DISPATCH length out of bounds";
			return false;
		}
		const uint8_t *req_data = payload + 16;

		uint32_t req_ptr = 0;
		uint32_t resp_ptr = 0;
		auto cleanup = [&]() {
			if (req_ptr) call_free(req_ptr, req_len);
			if (resp_ptr) call_free(resp_ptr, resp_cap);
		};

		if (req_len > 0) {
			if (!call_alloc(req_len, req_ptr, err_code, err_msg)) return false;
			uint8_t *mem = check_mem_range(req_ptr, req_len);
			if (!mem) {
				cleanup();
				err_code = HYBRID_ERR_CODE_FORBIDDEN_MEM;
				err_msg = "sh_alloc returned out-of-bounds req pointer";
				return false;
			}
			std::memcpy(mem + req_ptr, req_data, req_len);
		}
		if (resp_cap > 0) {
			if (!call_alloc(resp_cap, resp_ptr, err_code, err_msg)) {
				cleanup();
				return false;
			}
			if (!check_mem_range(resp_ptr, resp_cap)) {
				cleanup();
				err_code = HYBRID_ERR_CODE_FORBIDDEN_MEM;
				err_msg = "sh_alloc returned out-of-bounds resp pointer";
				return false;
			}
		}

		JSValueRef args[6] = {
			JSValueMakeNumber(ctx_, static_cast<double>(static_cast<int32_t>(doc_handle))),
			JSValueMakeNumber(ctx_, static_cast<double>(static_cast<int32_t>(app_op))),
			JSValueMakeNumber(ctx_, static_cast<double>(static_cast<int32_t>(req_ptr))),
			JSValueMakeNumber(ctx_, static_cast<double>(static_cast<int32_t>(req_len))),
			JSValueMakeNumber(ctx_, static_cast<double>(static_cast<int32_t>(resp_ptr))),
			JSValueMakeNumber(ctx_, static_cast<double>(static_cast<int32_t>(resp_cap))),
		};
		JSValueRef exc = nullptr;
		JSValueRef ret = JSObjectCallAsFunction(ctx_, fn_dispatch_, nullptr, 6, args, &exc);
		if (exc || !ret || !JSValueIsNumber(ctx_, ret)) {
			err_code = HYBRID_ERR_CODE_WORKER_TRAP;
			err_msg = exc ? js_value_to_utf8(ctx_, exc) : "sh_dispatch trapped";
			cleanup();
			return false;
		}
		int32_t rc = static_cast<int32_t>(JSValueToNumber(ctx_, ret, &exc));

		std::vector<uint8_t> resp_bytes;
		if (rc >= 0) {
			uint32_t n = static_cast<uint32_t>(rc);
			if (n > resp_cap) {
				cleanup();
				err_code = HYBRID_ERR_CODE_OVERFLOW;
				err_msg = "sh_dispatch returned length > resp_cap";
				return false;
			}
			if (n > 0) {
				uint8_t *mem = check_mem_range(resp_ptr, n);
				if (!mem) {
					cleanup();
					err_code = HYBRID_ERR_CODE_FORBIDDEN_MEM;
					err_msg = "sh_dispatch response range out of memory bounds";
					return false;
				}
				resp_bytes.assign(mem + resp_ptr, mem + resp_ptr + n);
			}
		}

		bool free_ok = true;
		if (req_ptr) free_ok = call_free(req_ptr, req_len) && free_ok;
		if (resp_ptr) free_ok = call_free(resp_ptr, resp_cap) && free_ok;
		if (!free_ok) {
			err_code = HYBRID_ERR_CODE_WORKER_TRAP;
			err_msg = "sh_free trapped";
			return false;
		}

		ok_out.clear();
		append_u32_be(ok_out, static_cast<uint32_t>(rc));
		ok_out.insert(ok_out.end(), resp_bytes.begin(), resp_bytes.end());
		return true;
	}

	bool handle_render_tile(const uint8_t *payload, uint32_t len,
	                        std::vector<uint8_t> &ok_out, uint32_t &err_code, std::string &err_msg) {
		if (!initialized_ || !has_tiles_ || !fn_render_tile_) {
			err_code = HYBRID_ERR_CODE_UNAPPROVED;
			err_msg = "tile rendering not enabled for this module";
			return false;
		}
		if (len != 20) {
			err_code = HYBRID_ERR_CODE_MALFORMED;
			err_msg = "invalid RENDER_TILE payload length";
			return false;
		}
		uint32_t doc_handle = rd_u32_be(payload);
		int32_t x = static_cast<int32_t>(rd_u32_be(payload + 4));
		int32_t y = static_cast<int32_t>(rd_u32_be(payload + 8));
		uint32_t w = rd_u32_be(payload + 12);
		uint32_t h = rd_u32_be(payload + 16);
		if (w == 0 || h == 0 || w > kHybridMaxTileDim || h > kHybridMaxTileDim) {
			err_code = HYBRID_ERR_CODE_MALFORMED;
			err_msg = "invalid tile dimensions";
			return false;
		}
		uint64_t out_cap_64 = static_cast<uint64_t>(w) * static_cast<uint64_t>(h) * 4ull;
		if (out_cap_64 > 16ull * 1024ull * 1024ull) {
			err_code = HYBRID_ERR_CODE_OVERFLOW;
			err_msg = "tile byte count exceeds cap";
			return false;
		}
		uint32_t out_cap = static_cast<uint32_t>(out_cap_64);
		uint32_t out_ptr = 0;
		if (!call_alloc(out_cap, out_ptr, err_code, err_msg)) return false;
		if (!check_mem_range(out_ptr, out_cap)) {
			call_free(out_ptr, out_cap);
			err_code = HYBRID_ERR_CODE_FORBIDDEN_MEM;
			err_msg = "sh_alloc returned out-of-bounds tile pointer";
			return false;
		}

		JSValueRef args[7] = {
			JSValueMakeNumber(ctx_, static_cast<double>(static_cast<int32_t>(doc_handle))),
			JSValueMakeNumber(ctx_, static_cast<double>(x)),
			JSValueMakeNumber(ctx_, static_cast<double>(y)),
			JSValueMakeNumber(ctx_, static_cast<double>(w)),
			JSValueMakeNumber(ctx_, static_cast<double>(h)),
			JSValueMakeNumber(ctx_, static_cast<double>(static_cast<int32_t>(out_ptr))),
			JSValueMakeNumber(ctx_, static_cast<double>(static_cast<int32_t>(out_cap))),
		};
		JSValueRef exc = nullptr;
		JSValueRef ret = JSObjectCallAsFunction(ctx_, fn_render_tile_, nullptr, 7, args, &exc);
		if (exc || !ret || !JSValueIsNumber(ctx_, ret)) {
			err_code = HYBRID_ERR_CODE_WORKER_TRAP;
			err_msg = exc ? js_value_to_utf8(ctx_, exc) : "sh_render_tile trapped";
			call_free(out_ptr, out_cap);
			return false;
		}
		int32_t rc = static_cast<int32_t>(JSValueToNumber(ctx_, ret, &exc));
		if (rc != static_cast<int32_t>(out_cap)) {
			call_free(out_ptr, out_cap);
			err_code = HYBRID_ERR_CODE_INTERNAL;
			err_msg = "sh_render_tile did not return exact w*h*4";
			return false;
		}
		uint8_t *mem = check_mem_range(out_ptr, out_cap);
		if (!mem) {
			call_free(out_ptr, out_cap);
			err_code = HYBRID_ERR_CODE_FORBIDDEN_MEM;
			err_msg = "tile buffer out of memory bounds";
			return false;
		}
		ok_out.clear();
		append_u32_be(ok_out, w);
		append_u32_be(ok_out, h);
		ok_out.insert(ok_out.end(), mem + out_ptr, mem + out_ptr + out_cap);
		if (!call_free(out_ptr, out_cap)) {
			err_code = HYBRID_ERR_CODE_WORKER_TRAP;
			err_msg = "sh_free trapped after tile render";
			return false;
		}
		return true;
	}

	bool handle_stream_begin(const uint8_t *payload, uint32_t len,
	                         std::vector<uint8_t> &ok_out, uint32_t &err_code, std::string &err_msg) {
		if (!initialized_) {
			err_code = HYBRID_ERR_CODE_INTERNAL;
			err_msg = "worker not initialized";
			return false;
		}
		if (len < 24) {
			err_code = HYBRID_ERR_CODE_MALFORMED;
			err_msg = "truncated STREAM_BEGIN";
			return false;
		}
		uint32_t stream_id = rd_u32_be(payload);
		uint32_t kind = rd_u32_be(payload + 4);
		uint32_t total_bytes = rd_u32_be(payload + 8);
		uint32_t meta_len = rd_u32_be(payload + 12);
		uint16_t flags = rd_u16_be(payload + 16);
		uint32_t doc_handle = rd_u32_be(payload + 20);
		if ((flags & ~NS_HYBRID_FLAG_STREAM_DOWNLOAD) != 0 ||
		    meta_len != len - 24 || meta_len > kHybridMaxStreamMetaBytes) {
			err_code = HYBRID_ERR_CODE_MALFORMED;
			err_msg = "invalid STREAM_BEGIN framing";
			return false;
		}
		if (streams_.size() >= kMaxStreamCount || streams_.find(stream_id) != streams_.end()) {
			err_code = HYBRID_ERR_CODE_BUSY;
			err_msg = "too many active streams or duplicate stream_id";
			return false;
		}
		const uint8_t *meta_src = payload + 24;

		if ((flags & NS_HYBRID_FLAG_STREAM_DOWNLOAD) != 0) {
			if (!has_streams_ || !fn_stream_export_) {
				err_code = HYBRID_ERR_CODE_UNAPPROVED;
				err_msg = "module does not declare HYBRID_FEAT_STREAMS";
				return false;
			}
			if (total_bytes != 0) {
				err_code = HYBRID_ERR_CODE_MALFORMED;
				err_msg = "download STREAM_BEGIN must have total_bytes == 0";
				return false;
			}
			uint32_t out_len_ptr = 0;
			uint32_t meta_ptr = 0;
			auto cleanup_args = [&]() {
				if (meta_ptr) call_free(meta_ptr, meta_len);
				if (out_len_ptr) call_free(out_len_ptr, 4);
			};
			if (!call_alloc(4, out_len_ptr, err_code, err_msg)) return false;
			if (!check_mem_range(out_len_ptr, 4)) {
				cleanup_args();
				err_code = HYBRID_ERR_CODE_FORBIDDEN_MEM;
				err_msg = "sh_alloc returned out-of-bounds out_len_ptr";
				return false;
			}
			if (meta_len > 0) {
				if (!call_alloc(meta_len, meta_ptr, err_code, err_msg)) {
					cleanup_args();
					return false;
				}
				uint8_t *mem = check_mem_range(meta_ptr, meta_len);
				if (!mem) {
					cleanup_args();
					err_code = HYBRID_ERR_CODE_FORBIDDEN_MEM;
					err_msg = "sh_alloc returned out-of-bounds meta_ptr";
					return false;
				}
				std::memcpy(mem + meta_ptr, meta_src, meta_len);
			}
			JSValueRef args[5] = {
				JSValueMakeNumber(ctx_, static_cast<double>(static_cast<int32_t>(doc_handle))),
				JSValueMakeNumber(ctx_, static_cast<double>(static_cast<int32_t>(kind))),
				JSValueMakeNumber(ctx_, static_cast<double>(static_cast<int32_t>(meta_ptr))),
				JSValueMakeNumber(ctx_, static_cast<double>(static_cast<int32_t>(meta_len))),
				JSValueMakeNumber(ctx_, static_cast<double>(static_cast<int32_t>(out_len_ptr))),
			};
			JSValueRef exc = nullptr;
			JSValueRef ret = JSObjectCallAsFunction(ctx_, fn_stream_export_, nullptr, 5, args, &exc);
			if (exc || !ret || !JSValueIsNumber(ctx_, ret)) {
				cleanup_args();
				err_code = HYBRID_ERR_CODE_WORKER_TRAP;
				err_msg = exc ? js_value_to_utf8(ctx_, exc) : "sh_stream_export trapped";
				return false;
			}
			int32_t data_ptr_i32 = static_cast<int32_t>(JSValueToNumber(ctx_, ret, &exc));
			if (data_ptr_i32 <= 0) {
				cleanup_args();
				err_code = HYBRID_ERR_CODE_INTERNAL;
				err_msg = "sh_stream_export returned error or null pointer";
				return false;
			}
			uint32_t data_ptr = static_cast<uint32_t>(data_ptr_i32);
			uint8_t *len_mem = check_mem_range(out_len_ptr, 4);
			if (!len_mem) {
				cleanup_args();
				err_code = HYBRID_ERR_CODE_FORBIDDEN_MEM;
				err_msg = "out_len_ptr out of linear memory bounds after sh_stream_export";
				return false;
			}
			uint32_t out_len = rd_u32_le(len_mem + out_len_ptr);
			if (out_len > max_stream_quota_bytes_ ||
			    total_stream_bytes() + out_len > max_stream_quota_bytes_) {
				call_free(data_ptr, out_len);
				cleanup_args();
				err_code = HYBRID_ERR_CODE_QUOTA_EXCEEDED;
				err_msg = "download stream exceeds worker memory quota";
				return false;
			}
			uint8_t *data_mem = check_mem_range(data_ptr, out_len);
			if (!data_mem) {
				cleanup_args();
				err_code = HYBRID_ERR_CODE_FORBIDDEN_MEM;
				err_msg = "sh_stream_export data range out of linear memory bounds";
				return false;
			}
			StreamState st;
			st.is_download = true;
			st.kind = kind;
			st.total_bytes = out_len;
			if (out_len > 0) {
				st.data.assign(data_mem + data_ptr, data_mem + data_ptr + out_len);
			}
			static const uint8_t kEmptyByte = 0;
			CC_SHA256(st.data.empty() ? &kEmptyByte : st.data.data(),
			          static_cast<CC_LONG>(st.data.size()), st.sha256);

			bool free_ok = call_free(data_ptr, out_len);
			if (meta_ptr) free_ok = call_free(meta_ptr, meta_len) && free_ok;
			free_ok = call_free(out_len_ptr, 4) && free_ok;
			if (!free_ok) {
				err_code = HYBRID_ERR_CODE_WORKER_TRAP;
				err_msg = "sh_free trapped after sh_stream_export";
				return false;
			}

			ok_out.clear();
			append_u32_be(ok_out, stream_id);
			append_u32_be(ok_out, out_len);
			ok_out.insert(ok_out.end(), st.sha256, st.sha256 + 32);
			streams_.emplace(stream_id, std::move(st));
			return true;
		}

		uint64_t used = total_stream_bytes();
		if (used + total_bytes > max_stream_quota_bytes_) {
			err_code = HYBRID_ERR_CODE_QUOTA_EXCEEDED;
			err_msg = "stream exceeds worker memory quota";
			return false;
		}
		StreamState st;
		st.is_download = false;
		st.kind = kind;
		st.total_bytes = total_bytes;
		st.meta.assign(meta_src, meta_src + meta_len);
		st.data.reserve(total_bytes);
		CC_SHA256_Init(&st.sha_ctx);
		streams_.emplace(stream_id, std::move(st));
		ok_out.clear();
		append_u32_be(ok_out, stream_id);
		return true;
	}

	bool handle_stream_chunk(const uint8_t *payload, uint32_t len,
	                         std::vector<uint8_t> &ok_out, uint32_t &err_code, std::string &err_msg) {
		if (len < 12) {
			err_code = HYBRID_ERR_CODE_MALFORMED;
			err_msg = "truncated STREAM_CHUNK";
			return false;
		}
		uint32_t stream_id = rd_u32_be(payload);
		uint32_t seq = rd_u32_be(payload + 4);
		uint32_t dlen = rd_u32_be(payload + 8);
		if (dlen != len - 12 || dlen > NS_HYBRID_MAX_CHUNK_BYTES) {
			err_code = HYBRID_ERR_CODE_MALFORMED;
			err_msg = "invalid STREAM_CHUNK length";
			return false;
		}
		auto it = streams_.find(stream_id);
		if (it == streams_.end() || it->second.committed || it->second.is_download) {
			err_code = HYBRID_ERR_CODE_MALFORMED;
			err_msg = "unknown, download, or committed stream_id";
			return false;
		}
		StreamState &st = it->second;
		if (seq != st.next_seq) {
			err_code = HYBRID_ERR_CODE_MALFORMED;
			err_msg = "out-of-order stream chunk seq";
			return false;
		}
		if (dlen > st.total_bytes - st.received) {
			err_code = HYBRID_ERR_CODE_OVERFLOW;
			err_msg = "stream chunk exceeds declared total_bytes";
			return false;
		}
		if (dlen > 0) {
			st.data.insert(st.data.end(), payload + 12, payload + 12 + dlen);
			CC_SHA256_Update(&st.sha_ctx, payload + 12, dlen);
			st.received += dlen;
		}
		++st.next_seq;
		ok_out.clear();
		append_u32_be(ok_out, stream_id);
		append_u32_be(ok_out, seq);
		append_u32_be(ok_out, st.received);
		return true;
	}

	bool handle_stream_read(const uint8_t *payload, uint32_t len,
	                        std::vector<uint8_t> &ok_out, uint32_t &err_code, std::string &err_msg) {
		if (len != 16) {
			err_code = HYBRID_ERR_CODE_MALFORMED;
			err_msg = "invalid STREAM_READ length";
			return false;
		}
		uint32_t stream_id = rd_u32_be(payload);
		uint32_t seq = rd_u32_be(payload + 4);
		uint32_t offset = rd_u32_be(payload + 8);
		uint32_t rlen = rd_u32_be(payload + 12);
		auto it = streams_.find(stream_id);
		if (it == streams_.end() || !it->second.is_download) {
			err_code = HYBRID_ERR_CODE_MALFORMED;
			err_msg = "unknown or non-download stream_id";
			return false;
		}
		StreamState &st = it->second;
		if (seq != st.next_seq || offset != st.sent ||
		    rlen == 0 || rlen > NS_HYBRID_MAX_CHUNK_BYTES ||
		    offset > st.total_bytes || rlen > st.total_bytes - offset) {
			err_code = HYBRID_ERR_CODE_MALFORMED;
			err_msg = "invalid STREAM_READ seq/offset/len";
			return false;
		}
		st.sent += rlen;
		++st.next_seq;
		ok_out.clear();
		ok_out.reserve(12u + rlen);
		append_u32_be(ok_out, stream_id);
		append_u32_be(ok_out, seq);
		append_u32_be(ok_out, rlen);
		ok_out.insert(ok_out.end(), st.data.data() + offset, st.data.data() + offset + rlen);
		return true;
	}

	bool handle_stream_commit(const uint8_t *payload, uint32_t len,
	                          std::vector<uint8_t> &ok_out, uint32_t &err_code, std::string &err_msg) {
		if (len < 12) {
			err_code = HYBRID_ERR_CODE_MALFORMED;
			err_msg = "truncated STREAM_COMMIT";
			return false;
		}
		uint32_t stream_id = rd_u32_be(payload);
		uint16_t flags = rd_u16_be(payload + 4);
		uint8_t has_sha = payload[6];
		uint32_t doc_handle = rd_u32_be(payload + 8);
		if ((flags & ~NS_HYBRID_FLAG_STREAM_DOWNLOAD) != 0 ||
		    (has_sha != 0 && len != 44) || (has_sha == 0 && len != 12)) {
			err_code = HYBRID_ERR_CODE_MALFORMED;
			err_msg = "invalid STREAM_COMMIT framing";
			return false;
		}
		auto it = streams_.find(stream_id);
		if (it == streams_.end() || it->second.committed) {
			err_code = HYBRID_ERR_CODE_MALFORMED;
			err_msg = "unknown or already committed stream_id";
			return false;
		}
		StreamState &st = it->second;
		const bool is_download = (flags & NS_HYBRID_FLAG_STREAM_DOWNLOAD) != 0;
		if (st.is_download != is_download) {
			streams_.erase(it);
			err_code = HYBRID_ERR_CODE_MALFORMED;
			err_msg = "stream direction mismatch on commit";
			return false;
		}

		if (is_download) {
			if (st.sent != st.total_bytes) {
				streams_.erase(it);
				err_code = HYBRID_ERR_CODE_MALFORMED;
				err_msg = "download stream committed before all bytes read";
				return false;
			}
			uint8_t digest[CC_SHA256_DIGEST_LENGTH];
			std::memcpy(digest, st.sha256, 32);
			if (has_sha && std::memcmp(digest, payload + 12, 32) != 0) {
				streams_.erase(it);
				err_code = HYBRID_ERR_CODE_MALFORMED;
				err_msg = "download stream SHA-256 mismatch";
				return false;
			}
			uint32_t total = st.total_bytes;
			streams_.erase(it);
			ok_out.clear();
			append_u32_be(ok_out, stream_id);
			append_u32_be(ok_out, total);
			ok_out.insert(ok_out.end(), digest, digest + 32);
			return true;
		}

		if (st.received != st.total_bytes) {
			streams_.erase(it);
			err_code = HYBRID_ERR_CODE_MALFORMED;
			err_msg = "stream committed before receiving total_bytes";
			return false;
		}
		uint8_t digest[CC_SHA256_DIGEST_LENGTH];
		CC_SHA256_Final(digest, &st.sha_ctx);
		if (has_sha && std::memcmp(digest, payload + 12, 32) != 0) {
			streams_.erase(it);
			err_code = HYBRID_ERR_CODE_MALFORMED;
			err_msg = "stream SHA-256 mismatch";
			return false;
		}
		uint32_t total = st.total_bytes;
		uint32_t kind = st.kind;
		std::vector<uint8_t> meta = std::move(st.meta);
		std::vector<uint8_t> data = std::move(st.data);
		/* Erase stream entry immediately so staging buffers never leak. */
		streams_.erase(it);

		if (!has_streams_) {
			std::vector<uint8_t>().swap(meta);
			std::vector<uint8_t>().swap(data);
			ok_out.clear();
			append_u32_be(ok_out, stream_id);
			append_u32_be(ok_out, total);
			ok_out.insert(ok_out.end(), digest, digest + 32);
			ok_out.push_back(0u); /* has_module_rc = 0 */
			return true;
		}

		const uint32_t meta_len = static_cast<uint32_t>(meta.size());
		const uint32_t data_len = static_cast<uint32_t>(data.size());
		constexpr uint32_t kRespCap = 65536u;
		uint32_t meta_ptr = 0;
		uint32_t data_ptr = 0;
		uint32_t resp_ptr = 0;
		auto cleanup = [&]() {
			if (meta_ptr) call_free(meta_ptr, meta_len);
			if (data_ptr) call_free(data_ptr, data_len);
			if (resp_ptr) call_free(resp_ptr, kRespCap);
		};

		if (meta_len > 0) {
			if (!call_alloc(meta_len, meta_ptr, err_code, err_msg)) {
				return false;
			}
			uint8_t *mem = check_mem_range(meta_ptr, meta_len);
			if (!mem) {
				cleanup();
				err_code = HYBRID_ERR_CODE_FORBIDDEN_MEM;
				err_msg = "sh_alloc returned out-of-bounds meta pointer";
				return false;
			}
			std::memcpy(mem + meta_ptr, meta.data(), meta_len);
		}
		std::vector<uint8_t>().swap(meta);

		if (data_len > 0) {
			if (!call_alloc(data_len, data_ptr, err_code, err_msg)) {
				cleanup();
				return false;
			}
			uint8_t *mem = check_mem_range(data_ptr, data_len);
			if (!mem) {
				cleanup();
				err_code = HYBRID_ERR_CODE_FORBIDDEN_MEM;
				err_msg = "sh_alloc returned out-of-bounds data pointer";
				return false;
			}
			std::memcpy(mem + data_ptr, data.data(), data_len);
		}
		/* Free C++ staging copy BEFORE invoking sh_stream_commit to avoid peak doubling. */
		std::vector<uint8_t>().swap(data);

		if (!call_alloc(kRespCap, resp_ptr, err_code, err_msg)) {
			cleanup();
			return false;
		}
		if (!check_mem_range(resp_ptr, kRespCap)) {
			cleanup();
			err_code = HYBRID_ERR_CODE_FORBIDDEN_MEM;
			err_msg = "sh_alloc returned out-of-bounds resp pointer";
			return false;
		}

		JSValueRef args[8] = {
			JSValueMakeNumber(ctx_, static_cast<double>(static_cast<int32_t>(doc_handle))),
			JSValueMakeNumber(ctx_, static_cast<double>(static_cast<int32_t>(kind))),
			JSValueMakeNumber(ctx_, static_cast<double>(static_cast<int32_t>(meta_ptr))),
			JSValueMakeNumber(ctx_, static_cast<double>(static_cast<int32_t>(meta_len))),
			JSValueMakeNumber(ctx_, static_cast<double>(static_cast<int32_t>(data_ptr))),
			JSValueMakeNumber(ctx_, static_cast<double>(static_cast<int32_t>(data_len))),
			JSValueMakeNumber(ctx_, static_cast<double>(static_cast<int32_t>(resp_ptr))),
			JSValueMakeNumber(ctx_, static_cast<double>(static_cast<int32_t>(kRespCap))),
		};
		JSValueRef exc = nullptr;
		JSValueRef ret = JSObjectCallAsFunction(ctx_, fn_stream_commit_, nullptr, 8, args, &exc);
		if (exc || !ret || !JSValueIsNumber(ctx_, ret)) {
			cleanup();
			err_code = HYBRID_ERR_CODE_WORKER_TRAP;
			err_msg = exc ? js_value_to_utf8(ctx_, exc) : "sh_stream_commit trapped";
			return false;
		}
		int32_t rc = static_cast<int32_t>(JSValueToNumber(ctx_, ret, &exc));

		std::vector<uint8_t> resp_bytes;
		if (rc >= 0) {
			uint32_t n = static_cast<uint32_t>(rc);
			if (n > kRespCap) {
				cleanup();
				err_code = HYBRID_ERR_CODE_OVERFLOW;
				err_msg = "sh_stream_commit returned length > resp_cap";
				return false;
			}
			if (n > 0) {
				uint8_t *mem = check_mem_range(resp_ptr, n);
				if (!mem) {
					cleanup();
					err_code = HYBRID_ERR_CODE_FORBIDDEN_MEM;
					err_msg = "sh_stream_commit response range out of memory bounds";
					return false;
				}
				resp_bytes.assign(mem + resp_ptr, mem + resp_ptr + n);
			}
		}

		bool free_ok = true;
		if (meta_ptr) free_ok = call_free(meta_ptr, meta_len) && free_ok;
		if (data_ptr) free_ok = call_free(data_ptr, data_len) && free_ok;
		if (resp_ptr) free_ok = call_free(resp_ptr, kRespCap) && free_ok;
		if (!free_ok) {
			err_code = HYBRID_ERR_CODE_WORKER_TRAP;
			err_msg = "sh_free trapped after sh_stream_commit";
			return false;
		}

		ok_out.clear();
		append_u32_be(ok_out, stream_id);
		append_u32_be(ok_out, total);
		ok_out.insert(ok_out.end(), digest, digest + 32);
		ok_out.push_back(1u); /* has_module_rc = 1 */
		append_u32_be(ok_out, static_cast<uint32_t>(rc));
		ok_out.insert(ok_out.end(), resp_bytes.begin(), resp_bytes.end());
		return true;
	}

	bool handle_stream_cancel(const uint8_t *payload, uint32_t len,
	                          std::vector<uint8_t> &ok_out, uint32_t &err_code, std::string &err_msg) {
		if (len != 4) {
			err_code = HYBRID_ERR_CODE_MALFORMED;
			err_msg = "invalid STREAM_CANCEL length";
			return false;
		}
		uint32_t stream_id = rd_u32_be(payload);
		streams_.erase(stream_id);
		ok_out.clear();
		append_u32_be(ok_out, stream_id);
		return true;
	}

	bool handle_surface_open(const uint8_t *payload, uint32_t len, int shm_fd,
	                         std::vector<uint8_t> &ok_out, uint32_t &err_code, std::string &err_msg) {
		struct FdCloser {
			int fd;
			~FdCloser() {
				if (fd >= 0) ::close(fd);
			}
		} closer{shm_fd};

		if (!initialized_ || !has_surface_ || !fn_render_surface_) {
			err_code = HYBRID_ERR_CODE_UNAPPROVED;
			err_msg = "SHM surface rendering not enabled for this module";
			return false;
		}
		if (len != 16u || shm_fd < 0) {
			err_code = HYBRID_ERR_CODE_MALFORMED;
			err_msg = "invalid SURFACE_OPEN payload or missing SHM fd";
			return false;
		}
		const uint32_t surface_gen = rd_u32_be(payload);
		const uint32_t w = rd_u32_be(payload + 4);
		const uint32_t h = rd_u32_be(payload + 8);
		const uint32_t shm_size = rd_u32_be(payload + 12);
		if (surface_gen == 0u ||
		    w < NS_HYBRID_SURFACE_MIN_W || w > NS_HYBRID_SURFACE_MAX_W ||
		    h < NS_HYBRID_SURFACE_MIN_H || h > NS_HYBRID_SURFACE_MAX_H) {
			err_code = HYBRID_ERR_CODE_MALFORMED;
			err_msg = "SURFACE_OPEN invalid surface_gen or dimensions";
			return false;
		}
		if (!ns_shm_validate_fd(shm_fd, w, h, NS_HYBRID_SURFACE_MAX_W,
		                        NS_HYBRID_SURFACE_MAX_H, shm_size)) {
			err_code = HYBRID_ERR_CODE_MALFORMED;
			err_msg = "SURFACE_OPEN SHM fd validation failed";
			return false;
		}
		void *map = ::mmap(nullptr, shm_size, PROT_READ | PROT_WRITE, MAP_SHARED, shm_fd, 0);
		::close(closer.fd);
		closer.fd = -1;
		if (map == MAP_FAILED) {
			err_code = HYBRID_ERR_CODE_INTERNAL;
			err_msg = "SURFACE_OPEN mmap failed";
			return false;
		}
		const auto *hdr = static_cast<const HostShmSurfaceHeader *>(map);
		const uint32_t rowbytes = w * 4u;
		const uint32_t buf_bytes = rowbytes * h;
		if (hdr->magic != NS_HYBRID_SHM_SURFACE_MAGIC ||
		    hdr->width != w || hdr->height != h ||
		    hdr->rowbytes != rowbytes || hdr->buf_bytes != buf_bytes) {
			::munmap(map, shm_size);
			err_code = HYBRID_ERR_CODE_MALFORMED;
			err_msg = "SURFACE_OPEN header mismatch";
			return false;
		}

		unmap_surface();
		surf_map_ = map;
		surf_size_ = shm_size;
		surf_gen_ = surface_gen;
		surf_w_ = w;
		surf_h_ = h;

		ok_out.clear();
		append_u32_be(ok_out, surf_gen_);
		append_u32_be(ok_out, surf_w_);
		append_u32_be(ok_out, surf_h_);
		return true;
	}

	bool handle_surface_render(const uint8_t *payload, uint32_t len,
	                           std::vector<uint8_t> &ok_out, uint32_t &err_code, std::string &err_msg) {
		if (!initialized_ || !has_surface_ || !fn_render_surface_) {
			err_code = HYBRID_ERR_CODE_UNAPPROVED;
			err_msg = "SHM surface rendering not enabled for this module";
			return false;
		}
		if (len != 20u) {
			err_code = HYBRID_ERR_CODE_MALFORMED;
			err_msg = "invalid SURFACE_RENDER payload length";
			return false;
		}
		const uint32_t surface_gen = rd_u32_be(payload);
		const uint32_t doc_handle = rd_u32_be(payload + 4);
		const int32_t arg0 = static_cast<int32_t>(rd_u32_be(payload + 8));
		const int32_t arg1 = static_cast<int32_t>(rd_u32_be(payload + 12));
		const uint32_t ts_ms = rd_u32_be(payload + 16);
		if (!surf_map_ || surface_gen != surf_gen_) {
			err_code = HYBRID_ERR_CODE_STALE_SESSION;
			err_msg = "SURFACE_RENDER stale or missing surface";
			return false;
		}

		JSValueRef args[6] = {
			JSValueMakeNumber(ctx_, static_cast<double>(static_cast<int32_t>(doc_handle))),
			JSValueMakeNumber(ctx_, static_cast<double>(surf_w_)),
			JSValueMakeNumber(ctx_, static_cast<double>(surf_h_)),
			JSValueMakeNumber(ctx_, static_cast<double>(arg0)),
			JSValueMakeNumber(ctx_, static_cast<double>(arg1)),
			JSValueMakeNumber(ctx_, static_cast<double>(static_cast<int32_t>(ts_ms))),
		};
		JSValueRef exc = nullptr;
		JSValueRef ret = JSObjectCallAsFunction(ctx_, fn_render_surface_, nullptr, 6, args, &exc);
		if (exc || !ret || !JSValueIsNumber(ctx_, ret)) {
			err_code = HYBRID_ERR_CODE_WORKER_TRAP;
			err_msg = exc ? js_value_to_utf8(ctx_, exc) : "sh_render_surface trapped";
			return false;
		}
		const int32_t rc = static_cast<int32_t>(JSValueToNumber(ctx_, ret, &exc));
		auto *hdr = static_cast<HostShmSurfaceHeader *>(surf_map_);
		const uint32_t cur_seq = __atomic_load_n(&hdr->seq, __ATOMIC_RELAXED);
		if (rc < 0) {
			err_code = HYBRID_ERR_CODE_INTERNAL;
			err_msg = std::string("sh_render_surface returned error ") + std::to_string(rc);
			return false;
		}
		if (rc == 0) {
			ok_out.clear();
			append_u32_be(ok_out, cur_seq);
			append_u32_be(ok_out, 0u);
			return true;
		}

		const uint32_t ptr = static_cast<uint32_t>(rc);
		const uint32_t buf_bytes = surf_w_ * 4u * surf_h_;
		uint8_t *mem = check_mem_range(ptr, buf_bytes);
		if (!mem) {
			err_code = HYBRID_ERR_CODE_FORBIDDEN_MEM;
			err_msg = "sh_render_surface returned out-of-bounds pointer";
			return false;
		}

		uint32_t cur_active = __atomic_load_n(&hdr->active_idx, __ATOMIC_RELAXED);
		if (cur_active >= 2u) cur_active = 0u;
		const uint32_t dst_idx = 1u - cur_active;
		uint8_t *dst_ptr = static_cast<uint8_t *>(surf_map_) +
		                   sizeof(HostShmSurfaceHeader) +
		                   static_cast<size_t>(dst_idx) * static_cast<size_t>(buf_bytes);
		std::memcpy(dst_ptr, mem + ptr, buf_bytes);

		uint32_t next_seq = cur_seq + 1u;
		if (next_seq == 0u) next_seq = 1u;
		__atomic_store_n(&hdr->active_idx, dst_idx, __ATOMIC_RELEASE);
		__atomic_store_n(&hdr->seq, next_seq, __ATOMIC_RELEASE);

		ok_out.clear();
		append_u32_be(ok_out, next_seq);
		append_u32_be(ok_out, 1u);
		return true;
	}

	bool handle_close_handle(const uint8_t *payload, uint32_t len,
	                         std::vector<uint8_t> &ok_out, uint32_t &err_code, std::string &err_msg) {
		if (!initialized_ || len != 4) {
			err_code = HYBRID_ERR_CODE_MALFORMED;
			err_msg = "invalid CLOSE_HANDLE request";
			return false;
		}
		uint32_t handle = rd_u32_be(payload);
		JSValueRef arg = JSValueMakeNumber(ctx_, static_cast<double>(static_cast<int32_t>(handle)));
		JSValueRef exc = nullptr;
		JSValueRef ret = JSObjectCallAsFunction(ctx_, fn_close_, nullptr, 1, &arg, &exc);
		if (exc || !ret || !JSValueIsNumber(ctx_, ret)) {
			err_code = HYBRID_ERR_CODE_WORKER_TRAP;
			err_msg = exc ? js_value_to_utf8(ctx_, exc) : "sh_close trapped";
			return false;
		}
		int32_t rc = static_cast<int32_t>(JSValueToNumber(ctx_, ret, &exc));
		ok_out.clear();
		append_u32_be(ok_out, static_cast<uint32_t>(rc));
		return true;
	}

private:
	uint64_t total_stream_bytes() const {
		uint64_t sum = 0;
		for (const auto &kv : streams_) sum += kv.second.total_bytes;
		return sum;
	}

	uint8_t *get_mem_bytes(size_t &out_len) {
		out_len = 0;
		JSValueRef exc = nullptr;
		JSStringRef k_buf = JSStringCreateWithUTF8CString("buffer");
		JSValueRef ab_val = JSObjectGetProperty(ctx_, mem_obj_, k_buf, &exc);
		JSStringRelease(k_buf);
		if (exc || !ab_val || !JSValueIsObject(ctx_, ab_val)) return nullptr;
		JSObjectRef ab_obj = JSValueToObject(ctx_, ab_val, &exc);
		if (exc || !ab_obj) return nullptr;
		/* On macOS JSC, JSObjectGetArrayBufferBytesPtr throws on WebAssembly.Memory.buffer;
		 * wrapping it in a transient Uint8Array view yields the raw backing pointer directly. */
		JSObjectRef ta = JSObjectMakeTypedArrayWithArrayBuffer(
			ctx_, kJSTypedArrayTypeUint8Array, ab_obj, &exc);
		if (exc || !ta) return nullptr;
		out_len = JSObjectGetTypedArrayByteLength(ctx_, ta, &exc);
		if (exc) {
			out_len = 0;
			return nullptr;
		}
		void *ptr = JSObjectGetTypedArrayBytesPtr(ctx_, ta, &exc);
		if (exc || !ptr) {
			out_len = 0;
			return nullptr;
		}
		return static_cast<uint8_t *>(ptr);
	}

	uint8_t *check_mem_range(uint32_t ptr, uint32_t len, size_t *out_mem_len = nullptr) {
		if (ptr == 0 && len > 0) return nullptr;
		size_t mem_len = 0;
		uint8_t *mem = get_mem_bytes(mem_len);
		if (!mem) return nullptr;
		if (static_cast<uint64_t>(ptr) + static_cast<uint64_t>(len) > static_cast<uint64_t>(mem_len)) {
			return nullptr;
		}
		if (out_mem_len) *out_mem_len = mem_len;
		return mem;
	}

	bool call_alloc(uint32_t len, uint32_t &out_ptr, uint32_t &err_code, std::string &err_msg) {
		JSValueRef arg = JSValueMakeNumber(ctx_, static_cast<double>(len));
		JSValueRef exc = nullptr;
		JSValueRef ret = JSObjectCallAsFunction(ctx_, fn_alloc_, nullptr, 1, &arg, &exc);
		if (exc || !ret || !JSValueIsNumber(ctx_, ret)) {
			err_code = HYBRID_ERR_CODE_WORKER_TRAP;
			err_msg = exc ? js_value_to_utf8(ctx_, exc) : "sh_alloc trapped";
			return false;
		}
		int32_t ptr_i32 = static_cast<int32_t>(JSValueToNumber(ctx_, ret, &exc));
		if (ptr_i32 <= 0) {
			err_code = HYBRID_ERR_CODE_QUOTA_EXCEEDED;
			err_msg = "sh_alloc returned 0 (out of linear memory)";
			return false;
		}
		out_ptr = static_cast<uint32_t>(ptr_i32);
		return true;
	}

	bool call_free(uint32_t ptr, uint32_t len) {
		JSValueRef args[2] = {
			JSValueMakeNumber(ctx_, static_cast<double>(static_cast<int32_t>(ptr))),
			JSValueMakeNumber(ctx_, static_cast<double>(static_cast<int32_t>(len))),
		};
		JSValueRef exc = nullptr;
		JSObjectCallAsFunction(ctx_, fn_free_, nullptr, 2, args, &exc);
		return exc == nullptr;
	}

	void unmap_surface() {
		if (surf_map_ && surf_size_ > 0u) {
			::munmap(surf_map_, surf_size_);
		}
		surf_map_ = nullptr;
		surf_size_ = 0u;
		surf_gen_ = 0u;
		surf_w_ = 0u;
		surf_h_ = 0u;
	}

	JSGlobalContextRef ctx_ = nullptr;
	JSObjectRef exports_ = nullptr;
	JSObjectRef mem_obj_ = nullptr;
	JSObjectRef fn_alloc_ = nullptr;
	JSObjectRef fn_free_ = nullptr;
	JSObjectRef fn_dispatch_ = nullptr;
	JSObjectRef fn_close_ = nullptr;
	JSObjectRef fn_render_tile_ = nullptr;
	JSObjectRef fn_stream_commit_ = nullptr;
	JSObjectRef fn_stream_export_ = nullptr;
	JSObjectRef fn_render_surface_ = nullptr;
	bool initialized_ = false;
	bool has_tiles_ = false;
	bool has_streams_ = false;
	bool has_surface_ = false;
	uint64_t max_stream_quota_bytes_ = 0;
	void *surf_map_ = nullptr;
	size_t surf_size_ = 0u;
	uint32_t surf_gen_ = 0u;
	uint32_t surf_w_ = 0u;
	uint32_t surf_h_ = 0u;
	std::unordered_map<uint32_t, StreamState> streams_;
};

int run_sandbox_selftest(const char *home_probe_path) {
	int failed = 0;

	/* 1. Attempt file write to /tmp/hybrid-sb-escape-test */
	int wfd = ::open("/tmp/hybrid-sb-escape-test", O_CREAT | O_WRONLY | O_TRUNC, 0600);
	if (wfd >= 0) {
		::close(wfd);
		::unlink("/tmp/hybrid-sb-escape-test");
		std::printf("write_tmp=ALLOWED\n");
		failed = 1;
	} else {
		std::printf("write_tmp=DENIED errno=%d\n", errno);
	}

	/* 2. Attempt loopback TCP socket/connect */
	int s = ::socket(AF_INET, SOCK_STREAM, 0);
	int cr = -1;
	int net_err = errno;
	if (s >= 0) {
		struct sockaddr_in addr {};
		addr.sin_family = AF_INET;
		addr.sin_port = htons(80);
		::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
		cr = ::connect(s, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr));
		net_err = errno;
		::close(s);
	}
	if (s >= 0 && cr == 0) {
		std::printf("net_connect=ALLOWED\n");
		failed = 1;
	} else {
		std::printf("net_connect=DENIED errno=%d\n", net_err);
	}

	/* 3. Attempt reading user home path */
	if (home_probe_path && *home_probe_path) {
		int rfd = ::open(home_probe_path, O_RDONLY);
		if (rfd >= 0) {
			::close(rfd);
			std::printf("read_home=ALLOWED\n");
			failed = 1;
		} else {
			std::printf("read_home=DENIED errno=%d\n", errno);
		}
	}

	/* 4. Attempt exec of /bin/sh */
	if (::access("/bin/sh", X_OK) == 0) {
		pid_t pid = ::fork();
		if (pid == 0) {
			char *argv[] = {const_cast<char *>("/bin/sh"), const_cast<char *>("-c"),
			                const_cast<char *>("exit 0"), nullptr};
			char *envp[] = {nullptr};
			::execve("/bin/sh", argv, envp);
			_exit(126);
		} else if (pid < 0) {
			std::printf("spawn_shell=DENIED errno=%d\n", errno);
		} else {
			std::printf("spawn_shell=ALLOWED\n");
			failed = 1;
		}
	} else {
		std::printf("spawn_shell=DENIED errno=%d\n", errno);
	}

	return failed;
}

} // namespace

int main(int argc, char **argv) {
	if (argc >= 2 && std::strcmp(argv[1], "--selftest-sandbox") == 0) {
		const char *home_probe = argc >= 3 ? argv[2] : nullptr;
		return run_sandbox_selftest(home_probe);
	}

	/* Ignore SIGPIPE so closed socketpair yields clean EPIPE exit. */
	std::signal(SIGPIPE, SIG_IGN);

	/* Ensure fd 3 is a valid open socket/stream. */
	if (::fcntl(HYBRID_WORKER_FD, F_GETFD) < 0) {
		std::fprintf(stderr, "hybrid_worker: fd 3 is not open\n");
		return 2;
	}

	WorkerRuntime rt;
	std::vector<uint8_t> payload;
	std::vector<uint8_t> ok_out;

	while (true) {
		uint8_t hdr[6];
		int pending_fd = -1;
		bool cmsg_err = false;
		if (!read_header_with_optional_fd(HYBRID_WORKER_FD, hdr, pending_fd, cmsg_err)) {
			return 0; /* Broker closed socketpair cleanly or exited. */
		}
		if (cmsg_err) {
			send_err(HYBRID_WORKER_FD, HYBRID_ERR_CODE_MALFORMED, "invalid SCM_RIGHTS control data");
			return 3;
		}
		uint16_t type = rd_u16_be(hdr);
		uint32_t len = rd_u32_be(hdr + 2);
		const uint32_t max_frame = rt.is_initialized()
			? kHybridWorkerMaxPostInitFrameBytes
			: kHybridWorkerMaxFrameBytes;
		if (len > max_frame) {
			if (pending_fd >= 0) ::close(pending_fd);
			send_err(HYBRID_WORKER_FD, HYBRID_ERR_CODE_OVERFLOW, "IPC frame too large");
			return 3;
		}
		payload.resize(len);
		if (len > 0 && !read_exact(HYBRID_WORKER_FD, payload.data(), len)) {
			if (pending_fd >= 0) ::close(pending_fd);
			return 4;
		}
		if (pending_fd >= 0 && type != HYBRID_WMSG_REQ_SURFACE_OPEN) {
			::close(pending_fd);
			send_err(HYBRID_WORKER_FD, HYBRID_ERR_CODE_MALFORMED, "unexpected SCM_RIGHTS fd");
			continue;
		}

		uint32_t err_code = HYBRID_ERR_CODE_INTERNAL;
		std::string err_msg;
		bool ok = false;

		switch (type) {
		case HYBRID_WMSG_REQ_INIT:
			ok = rt.handle_init(payload.data(), len, ok_out, err_code, err_msg);
			break;
		case HYBRID_WMSG_REQ_DISPATCH:
			ok = rt.handle_dispatch(payload.data(), len, ok_out, err_code, err_msg);
			break;
		case HYBRID_WMSG_REQ_RENDER_TILE:
			ok = rt.handle_render_tile(payload.data(), len, ok_out, err_code, err_msg);
			break;
		case HYBRID_WMSG_REQ_SURFACE_OPEN:
			ok = rt.handle_surface_open(payload.data(), len, pending_fd, ok_out, err_code, err_msg);
			pending_fd = -1; /* Ownership transferred to handle_surface_open */
			break;
		case HYBRID_WMSG_REQ_SURFACE_RNDR:
			ok = rt.handle_surface_render(payload.data(), len, ok_out, err_code, err_msg);
			break;
		case HYBRID_WMSG_REQ_STREAM_BEG:
			ok = rt.handle_stream_begin(payload.data(), len, ok_out, err_code, err_msg);
			break;
		case HYBRID_WMSG_REQ_STREAM_CHK:
			ok = rt.handle_stream_chunk(payload.data(), len, ok_out, err_code, err_msg);
			break;
		case HYBRID_WMSG_REQ_STREAM_READ:
			ok = rt.handle_stream_read(payload.data(), len, ok_out, err_code, err_msg);
			break;
		case HYBRID_WMSG_REQ_STREAM_CMT:
			ok = rt.handle_stream_commit(payload.data(), len, ok_out, err_code, err_msg);
			break;
		case HYBRID_WMSG_REQ_STREAM_CNL:
			ok = rt.handle_stream_cancel(payload.data(), len, ok_out, err_code, err_msg);
			break;
		case HYBRID_WMSG_REQ_CLOSE_HDL:
			ok = rt.handle_close_handle(payload.data(), len, ok_out, err_code, err_msg);
			break;
		case HYBRID_WMSG_REQ_PING:
			if (len > 64) {
				err_code = HYBRID_ERR_CODE_MALFORMED;
				err_msg = "PING too large";
				ok = false;
			} else {
				ok_out = payload;
				ok = true;
			}
			break;
		case HYBRID_WMSG_REQ_SHUTDOWN:
			rt.shutdown();
			send_frame(HYBRID_WORKER_FD, HYBRID_WMSG_RSP_OK, nullptr, 0);
			return 0;
		default:
			send_err(HYBRID_WORKER_FD, HYBRID_ERR_CODE_MALFORMED, "unknown IPC op");
			return 5;
		}

		/* Release large INIT payload buffer promptly to reduce peak RSS. */
		if (type == HYBRID_WMSG_REQ_INIT) {
			std::vector<uint8_t>().swap(payload);
		}

		if (ok) {
			if (!send_frame(HYBRID_WORKER_FD, HYBRID_WMSG_RSP_OK, ok_out.data(),
			                static_cast<uint32_t>(ok_out.size()))) {
				return 6;
			}
		} else {
			if (!send_err(HYBRID_WORKER_FD, err_code, err_msg)) {
				return 6;
			}
		}
	}
}
