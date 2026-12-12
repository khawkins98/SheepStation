/*
 *  host_page_prot.h - temporarily make write-protected host pages writable
 *
 *  Header-only so both the emulator and the standalone machine-layer test suite can
 *  use it without new build wiring.
 *
 *  WHY THIS EXISTS: the ROM area is vm_protect()ed read-only before the guest
 *  starts (main_unix.cpp, "write protect ROM": VM_PAGE_READ under EMULATED_PPC,
 *  VM_PAGE_READ | VM_PAGE_EXECUTE on native PPC). A host-side developer poke
 *  into that range (NS_SEED_MEM) therefore never lands — the store faults, the
 *  memory-fault handler skips it, and the poke silently does nothing while
 *  reporting success.
 *
 *  THE arm64 TRAP THIS ENCODES: do NOT ask for WRITE|EXECUTE (W^X refuses RWX),
 *  and under EMULATED_PPC do NOT restore PROT_EXEC either (Hardened Runtime
 *  allow-jit-only SIGKILLs non-MAP_JIT PROT_EXEC pages on first fault, and the
 *  emulator only reads ROM bytes as data). Ask for READ|WRITE, then restore
 *  READ (or READ|EXECUTE when !EMULATED_PPC).
 *
 *  Callers MUST still verify the write by reading the location back. This helper
 *  makes the write possible; it does not make it certain.
 */

#ifndef HOST_PAGE_PROT_H
#define HOST_PAGE_PROT_H

#include <stddef.h>
#include <stdint.h>
#include <sys/mman.h>
#include <unistd.h>

/* Page range covering [addr, addr+len), as handed back to ns_page_write_end(). */
struct host_page_span {
	void  *base;
	size_t len;
	bool   granted;   /* false => the unprotect was refused; the write will not land */
};

/*
 *  Grant write access to the host pages covering [addr, addr+len).
 *  Returns a span to pass to ns_page_write_end(); check .granted before trusting
 *  a subsequent store.
 */
static inline host_page_span ns_page_write_begin(void *addr, size_t len)
{
	host_page_span span;
	span.base    = NULL;
	span.len     = 0;
	span.granted = false;
	if (!addr || len == 0)
		return span;

	const uintptr_t pgsz  = (uintptr_t)getpagesize();
	const uintptr_t start = (uintptr_t)addr & ~(pgsz - 1);
	const uintptr_t end   = ((uintptr_t)addr + len + pgsz - 1) & ~(pgsz - 1);
	span.base = (void *)start;
	span.len  = (size_t)(end - start);
	/* READ|WRITE, never |PROT_EXEC — see the W^X note above. */
	span.granted = (mprotect(span.base, span.len, PROT_READ | PROT_WRITE) == 0);
	return span;
}

/* Restore the write-protected protection the ROM area normally carries. */
static inline void ns_page_write_end(const host_page_span &span)
{
	if (span.granted && span.base) {
#if defined(EMULATED_PPC) && !EMULATED_PPC
		mprotect(span.base, span.len, PROT_READ | PROT_EXEC);
#else
		mprotect(span.base, span.len, PROT_READ);
#endif
	}
}

#endif /* HOST_PAGE_PROT_H */
