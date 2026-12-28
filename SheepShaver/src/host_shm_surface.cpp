/*
 * host_shm_surface.cpp - Shared double-buffered POSIX SHM surface implementation.
 */
#include "host_shm_surface.h"

#if defined(__aarch64__) || defined(__ARM_NEON)
#include <arm_neon.h>
#define NS_SHM_HAVE_NEON 1
#else
#define NS_SHM_HAVE_NEON 0
#endif

#include <algorithm>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace {

inline void convert_bgra_to_beargb_aligned(const uint8_t *src, uint8_t *dst, size_t pixels) {
	size_t i = 0;
#if NS_SHM_HAVE_NEON
	for (; i + 4u <= pixels; i += 4u) {
		uint8x16_t v = vld1q_u8(src + i * 4u);
		v = vrev32q_u8(v);
		vst1q_u8(dst + i * 4u, v);
	}
#endif
	for (; i < pixels; ++i) {
		uint32_t px = 0;
		std::memcpy(&px, src + i * 4u, sizeof(px));
		px = __builtin_bswap32(px);
		std::memcpy(dst + i * 4u, &px, sizeof(px));
	}
}

inline void convert_rgba_to_beargb_aligned(const uint8_t *src, uint8_t *dst, size_t pixels) {
	size_t i = 0;
#if NS_SHM_HAVE_NEON
	static const uint8_t kRgbaToBeArgbIdx[16] = {
		3, 0, 1, 2,  7, 4, 5, 6,  11, 8, 9, 10,  15, 12, 13, 14
	};
	const uint8x16_t perm = vld1q_u8(kRgbaToBeArgbIdx);
	for (; i + 4u <= pixels; i += 4u) {
		uint8x16_t v = vld1q_u8(src + i * 4u);
		v = vqtbl1q_u8(v, perm);
		vst1q_u8(dst + i * 4u, v);
	}
#endif
	for (; i < pixels; ++i) {
		const uint8_t *s = src + i * 4u;
		uint8_t *d = dst + i * 4u;
		d[0] = s[3];
		d[1] = s[0];
		d[2] = s[1];
		d[3] = s[2];
	}
}

template <bool IsRgba>
HostShmScatterStatus scatter_to_beargb_impl(
    const uint8_t *src_px, uint32_t src_rowbytes,
    uint32_t copy_w, uint32_t copy_h,
    uint32_t dst_rowbytes,
    const HostGuestChunk *chunks, size_t chunk_count) {
	if (copy_w == 0u || copy_h == 0u) return HostShmScatterStatus::Ok;
	if (!src_px) return HostShmScatterStatus::BadArg;
	if (!chunks || chunk_count == 0u) return HostShmScatterStatus::ForbiddenMem;
	if (chunk_count > 65536u) return HostShmScatterStatus::BadArg;

	const uint64_t row_copy_bytes = static_cast<uint64_t>(copy_w) * 4ull;
	if (static_cast<uint64_t>(dst_rowbytes) < row_copy_bytes ||
	    static_cast<uint64_t>(src_rowbytes) < row_copy_bytes) {
		return HostShmScatterStatus::BadArg;
	}

	const uint64_t last_row_end = static_cast<uint64_t>(copy_h - 1u) * dst_rowbytes + row_copy_bytes;
	if (last_row_end > UINT32_MAX) return HostShmScatterStatus::ForbiddenMem;

	struct NormChunk {
		uint8_t *ptr;
		uint64_t start;
		uint64_t end;
	};
	std::vector<NormChunk> norm;
	norm.reserve(chunk_count);
	for (size_t i = 0; i < chunk_count; ++i) {
		const HostGuestChunk &c = chunks[i];
		if (!c.host_ptr) return HostShmScatterStatus::ForbiddenMem;
		if (c.len == 0u) continue;
		const uint64_t end = static_cast<uint64_t>(c.offset) + static_cast<uint64_t>(c.len);
		if (end > UINT32_MAX) return HostShmScatterStatus::ForbiddenMem;
		norm.push_back(NormChunk{c.host_ptr, static_cast<uint64_t>(c.offset), end});
	}
	if (norm.empty()) return HostShmScatterStatus::ForbiddenMem;

	std::sort(norm.begin(), norm.end(), [](const NormChunk &a, const NormChunk &b) {
		return a.start < b.start || (a.start == b.start && a.end > b.end);
	});

	size_t first_idx = 0;
	for (uint32_t y = 0; y < copy_h; ++y) {
		const uint64_t row_start = static_cast<uint64_t>(y) * dst_rowbytes;
		const uint64_t row_end = row_start + row_copy_bytes;
		const uint8_t *src_row = src_px + static_cast<size_t>(y) * src_rowbytes;

		while (first_idx < norm.size() && norm[first_idx].end <= row_start) {
			++first_idx;
		}

		uint64_t covered_until = row_start;
		for (size_t i = first_idx; i < norm.size(); ++i) {
			const NormChunk &c = norm[i];
			if (c.start >= row_end) break;
			if (c.end <= row_start) continue;

			const uint64_t seg_start = std::max(row_start, c.start);
			const uint64_t seg_end = std::min(row_end, c.end);
			if (seg_start > covered_until) {
				/* Gap in guest chunk mapping inside active row pixels. */
				return HostShmScatterStatus::ForbiddenMem;
			}
			if (seg_end > covered_until) covered_until = seg_end;

			uint64_t rel = seg_start - row_start;
			uint64_t rem = seg_end - seg_start;
			uint8_t *dst = c.ptr + (seg_start - c.start);

			while (rem > 0u) {
				const uint64_t misalign = rel & 3u;
				if (misalign == 0u && rem >= 4u) {
					const size_t n_px = static_cast<size_t>(rem / 4u);
					if (IsRgba) {
						convert_rgba_to_beargb_aligned(src_row + rel, dst, n_px);
					} else {
						convert_bgra_to_beargb_aligned(src_row + rel, dst, n_px);
					}
					const uint64_t adv = static_cast<uint64_t>(n_px) * 4u;
					rel += adv;
					dst += adv;
					rem -= adv;
				} else {
					const uint64_t px_base = rel & ~uint64_t(3u);
					const uint8_t *s = src_row + px_base;
					const uint8_t be_px[4] = {
						s[3],
						IsRgba ? s[0] : s[2],
						s[1],
						IsRgba ? s[2] : s[0]
					};
					const uint64_t take = std::min<uint64_t>(rem, 4u - misalign);
					std::memcpy(dst, be_px + misalign, static_cast<size_t>(take));
					rel += take;
					dst += take;
					rem -= take;
				}
			}
		}

		if (covered_until < row_end) {
			return HostShmScatterStatus::ForbiddenMem;
		}
	}
	return HostShmScatterStatus::Ok;
}

} // namespace

bool ns_shm_validate_fd(int shm_fd, uint32_t w, uint32_t h,
                        uint32_t max_w, uint32_t max_h,
                        uint32_t claimed_size) {
	if (shm_fd < 0) return false;
	if (w == 0u || h == 0u || w > max_w || h > max_h) return false;
	const size_t expected = ns_shm_total_bytes(w, h);
	const size_t max_allowed = ns_shm_total_bytes(max_w, max_h);
	if (expected == 0u || max_allowed == 0u) return false;
	if (static_cast<size_t>(claimed_size) < expected ||
	    static_cast<size_t>(claimed_size) > max_allowed) {
		return false;
	}
	struct stat st {};
	if (::fstat(shm_fd, &st) != 0) return false;
	/* macOS shm_open() fds report S_IFMT == 0 (e.g. mode 0600); Linux reports S_IFREG. */
	if (!S_ISREG(st.st_mode) && (st.st_mode & S_IFMT) != 0) return false;
	if (st.st_size < 0 || static_cast<uint64_t>(st.st_size) < static_cast<uint64_t>(claimed_size)) {
		return false;
	}
	return true;
}

bool ns_shm_create_and_map(const char *shm_name, uint32_t magic,
                           uint32_t w, uint32_t h,
                           int *out_fd, void **out_map, size_t *out_size) {
	if (!shm_name || !*shm_name || !out_fd || !out_map || !out_size) return false;
	*out_fd = -1;
	*out_map = nullptr;
	*out_size = 0u;

	const size_t total = ns_shm_total_bytes(w, h);
	if (total == 0u) return false;

	const uint32_t rowbytes = w * 4u;
	const uint32_t buf_bytes = rowbytes * h;

	const int fd = ::shm_open(shm_name, O_CREAT | O_EXCL | O_RDWR, 0600);
	if (fd < 0) return false;

	const int fd_flags = ::fcntl(fd, F_GETFD, 0);
	if (fd_flags < 0 || ::fcntl(fd, F_SETFD, fd_flags | FD_CLOEXEC) != 0) {
		::close(fd);
		::shm_unlink(shm_name);
		return false;
	}

	if (::ftruncate(fd, static_cast<off_t>(total)) != 0) {
		::close(fd);
		::shm_unlink(shm_name);
		return false;
	}

	void *map = ::mmap(nullptr, total, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (map == MAP_FAILED) {
		::close(fd);
		::shm_unlink(shm_name);
		return false;
	}

	std::memset(map, 0, sizeof(HostShmSurfaceHeader));
	HostShmSurfaceHeader *hdr = static_cast<HostShmSurfaceHeader *>(map);
	hdr->magic = magic;
	hdr->seq = 0u;
	hdr->active_idx = 0u;
	hdr->width = w;
	hdr->height = h;
	hdr->rowbytes = rowbytes;
	hdr->buf_bytes = buf_bytes;

	/* Unlink immediately: on macOS/Linux open fds keep the SHM backing object alive
	 * across SCM_RIGHTS transfer while leaving zero stale /dev/shm or POSIX names. */
	::shm_unlink(shm_name);

	*out_fd = fd;
	*out_map = map;
	*out_size = total;
	return true;
}

HostShmScatterStatus ns_shm_scatter_bgra_to_beargb(
    const uint8_t *src_bgra, uint32_t src_rowbytes,
    uint32_t copy_w, uint32_t copy_h,
    uint32_t dst_rowbytes,
    const HostGuestChunk *chunks, size_t chunk_count) {
	return scatter_to_beargb_impl<false>(
	    src_bgra, src_rowbytes, copy_w, copy_h, dst_rowbytes, chunks, chunk_count);
}

HostShmScatterStatus ns_shm_scatter_rgba_to_beargb(
    const uint8_t *src_rgba, uint32_t src_rowbytes,
    uint32_t copy_w, uint32_t copy_h,
    uint32_t dst_rowbytes,
    const HostGuestChunk *chunks, size_t chunk_count) {
	return scatter_to_beargb_impl<true>(
	    src_rgba, src_rowbytes, copy_w, copy_h, dst_rowbytes, chunks, chunk_count);
}
