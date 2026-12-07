/*
 *  ns_trace_buffer.h — VBL-safe in-memory trace ring for per-event probes (#194/#201)
 *
 *  PROBLEM this solves (investigation-tooling item 2, 2026-07-11): a per-call probe
 *  that fprintf(stderr)+fflush on the HEAVY/NewWorld boot DEFERS the 60Hz VBL timer
 *  and hangs the Trampoline at the /chosen `mmu` getprop (NS_OFCI_TRACE was exactly
 *  this trap). The census/atexit-counter workaround loses the per-event detail.
 *
 *  This is the generalization of that atexit-buffer pattern: ANY per-event probe
 *  (OF-CI calls, MemMgr events, connect events) appends a formatted line to a
 *  fixed-capacity in-memory ring with NO stderr write on the hot path, and the ring
 *  is drained on normal/term exit or explicit registered CPU-fatal rescue in the
 *  emulator (or when a channel's line-cap is hit). No
 *  per-call flush => not VBL-toxic.
 *
 *  Env:
 *    NS_M18_TRACEBUF_LINES=<n>   ring capacity in lines (default 65536; each line is
 *                                NS_TRACEBUF_LINE_MAX=192 bytes, so 64K lines ~= 12MB).
 *                                Rounded up to a power of two; clamped [1024 .. 4M].
 *    NS_M18_TRACEBUF_MODE=ring   (default) keep the LAST <n> lines (overwrite oldest);
 *                    =drain      auto-flush to stderr and clear whenever the ring fills
 *                                (use when you want EVERY line, not just the tail —
 *                                accepts the per-fill stderr burst, which is far rarer
 *                                than a per-call flush and so NOT VBL-toxic in practice).
 *
 *  DECOUPLED by design: no mandatory emulator/powerpc/registry link; standalone
 *  builds retain libc atexit. Production lazily uses the explicitly named registry
 *  callback for controlled CPU-thread fatal rescue, not arbitrary signal safety. A no-op
 *  (never allocates, never writes) until the first ns_tracebuf_printf() call, so a
 *  build that never traces is byte-identical to before.
 *
 *  Thread model: appends run on the CPU thread; the atexit flush may run on the
 *  NS_TERM_DUMP drain thread. The write index is advanced with an atomic fetch-add so a
 *  concurrent flush cannot corrupt it; a flush racing live appends may print a torn tail
 *  line, which is acceptable for a diagnostic (matches the existing atexit-dump race).
 */
#ifndef NS_TRACE_BUFFER_H
#define NS_TRACE_BUFFER_H

#include <stdint.h>
#include <stdarg.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NS_TRACEBUF_LINE_MAX 192

/* Append one formatted line under a short channel tag (e.g. "OFCI", "MM", "CONN").
 * The tag is printed as a "[<chan>] " prefix at flush. Lazily allocates the ring on
 * first call using the env config. Silently truncates lines to NS_TRACEBUF_LINE_MAX.
 * Cheap and lock-free; safe to call on the hot path. */
void ns_tracebuf_printf(const char *chan, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));
void ns_tracebuf_vprintf(const char *chan, const char *fmt, va_list ap);

/* Drain the ring to stderr in append order and reset the write cursor. Prints a
 * header/footer with the appended/capacity/dropped counts. Safe to call repeatedly
 * (a second call with no new appends prints an empty report). */
void ns_tracebuf_flush(void);

/* Register the exit flush exactly once (named when registry is linked, otherwise
 * libc atexit; idempotent). Call from emulator startup so
 * a killed/parked boot still drains the ring. Explicit init allocates the buffer;
 * its automatic exit callback stays silent unless lines were appended. */
void ns_tracebuf_init(void);

/* Non-zero once at least one line has been appended (i.e. the ring is live). */
int  ns_tracebuf_active(void);

/* Test-only: free the ring and clear all latches so one process can exercise multiple
 * configs. NOT called on any production path. */
void ns_tracebuf_reset_for_test(void);

#ifdef __cplusplus
}
#endif

#endif /* NS_TRACE_BUFFER_H */
