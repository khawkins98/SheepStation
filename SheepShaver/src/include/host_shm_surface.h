/*
 * host_shm_surface.h - Shared double-buffered POSIX SHM surface helpers.
 *
 * Provides the canonical 64-byte header layout, overflow-safe sizing math,
 * fstat-before-mmap validation (macOS shm_open S_IFMT==0 and Linux S_IFREG),
 * O_CREAT|O_EXCL immediate-unlink creation, and BGRA32-LE -> BE ARGB32
 * scatter copy into validated HostGuestChunk spans.
 *
 * Header is C++11 and C++17 compatible.
 */
#ifndef HOST_SHM_SURFACE_H
#define HOST_SHM_SURFACE_H

#include <stddef.h>
#include <stdint.h>

#include "host_guest_mem.h"

/* Double-buffered BGRA32 LE shared-memory header (64-byte aligned). */
struct HostShmSurfaceHeader {
	uint32_t magic;       /* caller-defined wire magic */
	uint32_t seq;         /* atomic monotonic frame counter */
	uint32_t active_idx;  /* 0 or 1: front buffer written last */
	uint32_t width;       /* pixels */
	uint32_t height;      /* pixels */
	uint32_t rowbytes;    /* width * 4 */
	uint32_t buf_bytes;   /* rowbytes * height */
	uint32_t reserved[9]; /* pad to 64 bytes */
};
static_assert(sizeof(HostShmSurfaceHeader) == 64u, "HostShmSurfaceHeader must be 64 bytes");

enum class HostShmScatterStatus : uint32_t {
	Ok = 0u,
	BadArg = 1u,
	ForbiddenMem = 2u
};

/* Round n up to 16 KiB (safe on both 4 KiB Linux and 16 KiB Apple Silicon pages).
 * Returns 0 on size_t overflow. */
inline size_t ns_shm_round_page(size_t n) {
	static const size_t kPage = 16384u;
	if (n > SIZE_MAX - (kPage - 1u)) return 0u;
	return (n + (kPage - 1u)) & ~(kPage - 1u);
}

/* Total page-rounded byte size for header + two w*h*4 pixel buffers.
 * Uses overflow-safe 64-bit arithmetic; returns 0 on zero dims or overflow. */
inline size_t ns_shm_total_bytes(uint32_t w, uint32_t h) {
	if (w == 0u || h == 0u) return 0u;
	const uint64_t rowbytes = static_cast<uint64_t>(w) * 4ull;
	if (rowbytes > UINT32_MAX || static_cast<uint64_t>(h) > UINT32_MAX / rowbytes) return 0u;
	const uint64_t buf = rowbytes * static_cast<uint64_t>(h);
	const uint64_t raw = static_cast<uint64_t>(sizeof(HostShmSurfaceHeader)) + buf * 2ull;
	if (raw > SIZE_MAX) return 0u;
	return ns_shm_round_page(static_cast<size_t>(raw));
}

/* Verify SHM fd backing size and file type before mmap so a truncated fd can never SIGBUS.
 * Accepts macOS shm_open() fds ((st_mode & S_IFMT) == 0) and Linux regular files (S_ISREG). */
bool ns_shm_validate_fd(int shm_fd, uint32_t w, uint32_t h,
                        uint32_t max_w, uint32_t max_h,
                        uint32_t claimed_size);

/* Create a new double-buffered POSIX SHM object with O_CREAT | O_EXCL | O_RDWR (0600),
 * ftruncate to ns_shm_total_bytes(w, h), mmap READ|WRITE, zero and initialize the header,
 * and unlink shm_name immediately so the backing object lives only via open fds. */
bool ns_shm_create_and_map(const char *shm_name, uint32_t magic,
                           uint32_t w, uint32_t h,
                           int *out_fd, void **out_map, size_t *out_size);

/* Scatter BGRA32 LE ([B,G,R,A]) pixels into validated guest chunks as BE ARGB32 ([A,R,G,B]).
 * Handles arbitrary mid-row and mid-pixel chunk splits; rejects gaps, overflow, or >65536 chunks. */
HostShmScatterStatus ns_shm_scatter_bgra_to_beargb(
    const uint8_t *src_bgra, uint32_t src_rowbytes,
    uint32_t copy_w, uint32_t copy_h,
    uint32_t dst_rowbytes,
    const HostGuestChunk *chunks, size_t chunk_count);

/* Scatter RGBA8 ([R,G,B,A]) pixels into validated guest chunks as BE ARGB32 ([A,R,G,B]).
 * Handles arbitrary mid-row and mid-pixel chunk splits; rejects gaps, overflow, or >65536 chunks. */
HostShmScatterStatus ns_shm_scatter_rgba_to_beargb(
    const uint8_t *src_rgba, uint32_t src_rowbytes,
    uint32_t copy_w, uint32_t copy_h,
    uint32_t dst_rowbytes,
    const HostGuestChunk *chunks, size_t chunk_count);

#endif /* HOST_SHM_SURFACE_H */
