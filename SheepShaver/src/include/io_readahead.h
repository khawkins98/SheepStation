/*
 *  io_readahead.h - speculative sector readahead on a helper thread (#911)
 *
 *  What this is. After the guest reads sectors [pos, pos+len), the next request
 *  is very often [pos+len, ...). This module lets a helper thread pull that
 *  following range through the host page cache so the emulator thread's next
 *  pread() is served from memory.
 *
 *  What this deliberately is NOT. It does not change, defer, or reorder any
 *  guest-visible operation. There is no async Device Manager path here: every
 *  guest read still completes synchronously, in order, on the emulator thread,
 *  exactly as before. The helper thread reads into a private scratch buffer and
 *  throws the bytes away; the only effect it can have is on host cache state.
 *  That is what makes it safe to add without an IODone protocol.
 *
 *  Expected value is small and is expected to be MEASURED, not assumed. #864
 *  attributes at most 4.95% of the repair interval and 1.53% of the install
 *  copy interval to host file I/O, which caps what any readahead can recover.
 *  It is therefore DEFAULT OFF, behind NS_IO_READAHEAD, and ships with counters
 *  so a run can state whether it did anything at all.
 *
 *  Hand-off is a single-slot mailbox, not a queue: if the emulator thread issues
 *  a second hint before the helper consumed the first, the newer hint wins. A
 *  stale prefetch has no value, so dropping it is correct rather than lossy --
 *  but the drop is still counted, because a silent zero is not a measured zero.
 */

#ifndef IO_READAHEAD_H
#define IO_READAHEAD_H

#include <stdint.h>
#ifndef __cplusplus
#include <stdbool.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Start the helper thread. Returns false if disabled, already running, or the
 * thread could not be created -- in every case the caller simply carries on
 * with unaccelerated reads. */
bool io_readahead_start(uint32_t window_bytes);

/* Stop and join. Safe when not started. */
void io_readahead_stop(void);

bool io_readahead_active(void);

/* Producer -- emulator thread only. `fd` must be a raw descriptor whose access
 * is entirely positional (see Sys_raw_fd). `next_offset` is the host byte
 * offset just past the read that was served. Bounded work: a few stores. */
void io_readahead_hint(int fd, uint64_t next_offset, uint32_t length);

/* Counters. Report hints and prefetches together: hints far above prefetches
 * means the helper never kept up, and equal-but-zero means it never ran. */
uint64_t io_readahead_hints(void);        /* hints accepted from the producer */
uint64_t io_readahead_superseded(void);   /* hints replaced before being taken */
uint64_t io_readahead_prefetches(void);   /* pread() calls the helper issued  */
uint64_t io_readahead_bytes(void);        /* bytes the helper pulled through   */
uint64_t io_readahead_errors(void);       /* pread() failures (counted, ignored) */

void io_readahead_report(const char *tag);

#ifdef __cplusplus
}
#endif

#endif /* IO_READAHEAD_H */
