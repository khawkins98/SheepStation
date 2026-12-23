/*
 *  jit-target-cache.hpp — AArch64 JIT code cache management
 *
 *  AArch64 requires explicit cache maintenance after writing code:
 *    1. DC CVAU  — clean data cache line to Point of Unification
 *    2. DSB ISH  — ensure clean completes
 *    3. IC IVAU  — invalidate instruction cache line
 *    4. DSB ISH  — ensure invalidation completes
 *    5. ISB      — synchronize instruction stream
 */

#ifndef JIT_TARGET_CACHE_HPP
#define JIT_TARGET_CACHE_HPP

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>

/* ---- W^X / write-protect policy ----------------------------------------
 *
 * macOS arm64 enforces W^X: anonymous RWX mappings are rejected with EPERM.
 * The supported route is MAP_JIT (no entitlement needed for ad-hoc-signed
 * builds) plus per-thread write-protect toggling: pthread_jit_write_protect_np(0)
 * before writing code, pthread_jit_write_protect_np(1) afterwards, then an
 * sys_icache_invalidate() for instruction-cache coherence.
 *
 * Linux arm64 keeps its existing behavior byte-for-byte: a plain
 * MAP_PRIVATE|MAP_ANONYMOUS RWX mapping and the manual DC CVAU / IC IVAU
 * cache maintenance in jit_cache_flush(). The begin/end-write hooks are
 * no-ops there, and jit_cache_flush() (called from the same write sites)
 * performs the icache maintenance exactly as before. */
#if defined(__APPLE__) && defined(__aarch64__)
#include <pthread.h>
#include <libkern/OSCacheControl.h>
#define JIT_CACHE_MAP_FLAGS (MAP_PRIVATE | MAP_ANONYMOUS | MAP_JIT)
static inline void jit_cache_begin_write(void) {
    pthread_jit_write_protect_np(0); /* make JIT region writable on this thread */
}
static inline void jit_cache_end_write(void *addr, size_t len) {
    pthread_jit_write_protect_np(1); /* make JIT region executable again */
    sys_icache_invalidate(addr, len);
}
static inline void jit_cache_end_write_only(void) {
    pthread_jit_write_protect_np(1); /* make JIT region executable again without flushing */
}
#else
#define JIT_CACHE_MAP_FLAGS (MAP_PRIVATE | MAP_ANONYMOUS)
static inline void jit_cache_begin_write(void) {}
static inline void jit_cache_end_write(void *addr, size_t len) {
    /* Linux arm64: icache maintenance is performed by jit_cache_flush(),
     * which the write sites already call. Nothing to do here. */
    (void)addr; (void)len;
}
static inline void jit_cache_end_write_only(void) {}
#endif

static inline void jit_cache_flush(void *start, size_t length) {
#if defined(__APPLE__) && defined(__aarch64__)
    /* On Apple, instruction-cache coherence is handled by sys_icache_invalidate()
     * inside jit_cache_end_write(). Avoid issuing the privileged DC CVAU / IC IVAU
     * maintenance here (and avoid double-flushing). */
    (void)start; (void)length;
    return;
#else
    uintptr_t addr = (uintptr_t)start;
    uintptr_t end = addr + length;

    /* AArch64 cache line size is typically 64 bytes, but query it at runtime
       for correctness. For now, use 64 as a safe default. */
    const uintptr_t line_size = 64;
    const uintptr_t line_mask = ~(line_size - 1);

    /* Clean data cache */
    for (uintptr_t a = addr & line_mask; a < end; a += line_size)
        __asm__ volatile("dc cvau, %0" :: "r"(a));

    __asm__ volatile("dsb ish");

    /* Invalidate instruction cache */
    for (uintptr_t a = addr & line_mask; a < end; a += line_size)
        __asm__ volatile("ic ivau, %0" :: "r"(a));

    __asm__ volatile("dsb ish");
    __asm__ volatile("isb");
#endif
}

/* Invalidate a specific code-cache byte range AFTER jit_cache_end_write_only()
 * has closed the W^X write window (Apple Silicon requires W->X before icache
 * invalidation; Linux arm64 delegates to DC CVAU / IC IVAU in jit_cache_flush). */
static inline void jit_cache_icache_invalidate(void *addr, size_t len) {
    if (!len)
        return;
#if defined(__APPLE__) && defined(__aarch64__)
    sys_icache_invalidate(addr, len);
#else
    jit_cache_flush(addr, len);
#endif
}

/* Startup W^X + icache self-test: proves MAP_JIT write/exec toggling and
 * icache invalidation across two distinct stub versions before emitting blocks.
 * Precedent: Sierra Burkhart (sierra760, PocketShaver b4290ecad7, jit-wx.hpp,
 * GPL-2.0-or-later) and Carl Björkman (carbjo, 6a6ca9e75d). */
#if defined(__aarch64__)
static inline bool jit_wx_selftest(void) {
    const size_t page_sz = (size_t)getpagesize();
    void *page = mmap(NULL, page_sz, PROT_READ | PROT_WRITE | PROT_EXEC,
                      JIT_CACHE_MAP_FLAGS, -1, 0);
    if (page == MAP_FAILED) {
        fprintf(stderr, "[JIT-WX-SELFTEST] fail (mmap errno=%d)\n", errno);
        return false;
    }
    typedef uint32_t (*wx_probe_fn)(void);
    volatile uint32_t *code = (volatile uint32_t *)page;
    jit_cache_begin_write();
    code[0] = 0x52824680u; /* mov w0, #0x1234 */
    code[1] = 0xD65F03C0u; /* ret */
    jit_cache_flush((void *)page, 8);
    jit_cache_end_write(page, 8);
    const uint32_t r1 = reinterpret_cast<wx_probe_fn>(page)();
    jit_cache_begin_write();
    code[0] = 0x528acf00u; /* mov w0, #0x5678 */
    jit_cache_flush((void *)page, 8);
    jit_cache_end_write(page, 8);
    const uint32_t r2 = reinterpret_cast<wx_probe_fn>(page)();
    munmap(page, page_sz);
    const bool ok = (r1 == 0x1234u && r2 == 0x5678u);
    fprintf(stderr, "[JIT-WX-SELFTEST] %s\n", ok ? "pass" : "fail");
    return ok;
}
#endif

static inline void *jit_cache_alloc(size_t size) {
#if defined(__aarch64__)
    static bool wx_checked = false;
    static bool wx_ok = false;
    if (!wx_checked) {
        wx_checked = true;
        wx_ok = jit_wx_selftest();
    }
    if (!wx_ok)
        return NULL;
#endif
#if defined(__linux__) && defined(__aarch64__)
    /* On 48-bit-VA Linux ASLR, mmap(NULL) lands near 0x0000ffff... while the
     * executable's .data/.bss globals sit near 0x0000aaaa... (>4 GiB apart),
     * forcing ADRP-eligible table/global loads onto 3-insn MOVZ/MOVK/MOVK.
     * Probe advisory (non-MAP_FIXED) page-aligned hints around .bss so the
     * entire mapping stays within ±2 GiB of .bss (well inside ADRP ±4 GiB). */
    static char bss_anchor = 0;
    const uintptr_t anchor = (uintptr_t)&bss_anchor;
    const size_t page_sz = (size_t)getpagesize();
    const uintptr_t page_mask = ~((uintptr_t)page_sz - 1u);
    const uintptr_t anchor_page = anchor & page_mask;
    static const int64_t kNearBssOffsets[] = {
         256LL << 20,
         512LL << 20,
         128LL << 20,
        1024LL << 20,
          64LL << 20,
        -(256LL << 20),
        -(512LL << 20),
    };
    auto within_2g = [anchor](uintptr_t addr) -> bool {
        const uintptr_t diff = (addr >= anchor) ? (addr - anchor) : (anchor - addr);
        return diff < (1ULL << 31);
    };
    if (size > 0 && page_sz > 0) {
        for (size_t i = 0; i < sizeof(kNearBssOffsets) / sizeof(kNearBssOffsets[0]); ++i) {
            const int64_t off = kNearBssOffsets[i];
            uintptr_t hint_addr = 0;
            if (off < 0) {
                const uintptr_t mag = (uintptr_t)(-off);
                if (mag >= anchor_page)
                    continue;
                hint_addr = (anchor_page - mag) & page_mask;
            } else {
                const uintptr_t mag = (uintptr_t)off;
                if (anchor_page > UINTPTR_MAX - mag)
                    continue;
                hint_addr = (anchor_page + mag) & page_mask;
            }
            if (!hint_addr)
                continue;
            void *p = mmap((void *)hint_addr, size,
                           PROT_READ | PROT_WRITE | PROT_EXEC,
                           JIT_CACHE_MAP_FLAGS, -1, 0);
            if (p != MAP_FAILED) {
                const uintptr_t base = (uintptr_t)p;
                if (base <= UINTPTR_MAX - size && within_2g(base) && within_2g(base + size))
                    return p;
                munmap(p, size);
            }
        }
    }
#endif
    void *p = mmap(NULL, size,
                   PROT_READ | PROT_WRITE | PROT_EXEC,
                   JIT_CACHE_MAP_FLAGS, -1, 0);
    return (p == MAP_FAILED) ? NULL : p;
}

static inline void jit_cache_free(void *p, size_t size) {
    if (p) munmap(p, size);
}

#endif /* JIT_TARGET_CACHE_HPP */
