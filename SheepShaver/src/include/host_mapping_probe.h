/*
 *  host_mapping_probe.h - does the host process have a readable mapping for a span?
 *
 *  Header-only so the emulator and the standalone machine-layer tests share it.
 *
 *  WHY (technical): two #1620/#1621 sites dereference host views whose backing is not
 *  guaranteed: (1) a post-publish arena operand served from NATMEM_EMU + ea, where the
 *  EMU view only mirrors [0,0x69000000), its top-ups and the ROM shadow; (2) the EDP
 *  redirect's exit report reading the live EmulatorData page after a crash exit.  Both
 *  need to ask "would this load fault?" without taking the fault.
 *  WHY (plain): the first one killed the emulator on a bad guest pointer, the second
 *  killed the crash report that would have explained it (#1620 T10).
 *
 *  macOS: mach_vm_region() walks the regions covering [addr, addr+len); a hole, or a
 *  region without VM_PROT_READ, is "not readable".  Other hosts: one byte per host page is
 *  written from the span into a private pipe; the kernel copies it with a fault-safe user
 *  copy and returns EFAULT for an unmapped OR unreadable (PROT_NONE) page, without raising
 *  SIGSEGV.  (The earlier msync() probe saw only unmapped pages, so PROT_NONE read as
 *  readable on Linux -- #2585's portable test caught it.)  Syscalls per call: callers on a
 *  hot path must cache.
 *  It does NOT establish that a later access succeeds if another thread unmaps between
 *  the probe and the access (nothing in this emulator unmaps these views while running).
 */
#ifndef HOST_MAPPING_PROBE_H
#define HOST_MAPPING_PROBE_H

#include <stddef.h>
#include <stdint.h>
#include <unistd.h>
#include <sys/mman.h>
#include <errno.h>
#include <fcntl.h>
#ifdef __APPLE__
#include <mach/mach.h>
#include <mach/mach_vm.h>
#endif

static inline bool ns_host_span_readable(uintptr_t addr, size_t len)
{
	if (len == 0) return true;
	if (addr + len < addr) return false;
#ifdef __APPLE__
	mach_vm_address_t cur = (mach_vm_address_t)addr;
	const mach_vm_address_t end = (mach_vm_address_t)addr + len;
	while (cur < end) {
		mach_vm_address_t ra = cur;
		mach_vm_size_t rsz = 0;
		vm_region_basic_info_data_64_t info;
		mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64;
		mach_port_t obj = MACH_PORT_NULL;
		kern_return_t kr = mach_vm_region(mach_task_self(), &ra, &rsz, VM_REGION_BASIC_INFO_64,
		                                  (vm_region_info_t)&info, &cnt, &obj);
		if (kr != KERN_SUCCESS || ra > cur) return false;   /* hole at cur */
		if (!(info.protection & VM_PROT_READ)) return false;
		cur = ra + rsz;
	}
	return true;
#else
	const uintptr_t pg = (uintptr_t)getpagesize();
	int fds[2];
	if (pipe(fds) != 0) return false;            /* cannot probe: report "not readable" */
	bool ok = true;
	/* First byte of the span, then the first byte of every later host page it touches:
	 * readability is per page, so one byte per page decides the whole page. */
	for (uintptr_t cur = addr; cur < addr + len; cur = (cur & ~(pg - 1)) + pg) {
		ssize_t w;
		do { w = write(fds[1], (const void *)cur, 1); } while (w < 0 && errno == EINTR);
		if (w != 1) { ok = false; break; }       /* EFAULT: unmapped or PROT_NONE */
		char sink;
		if (read(fds[0], &sink, 1) != 1) { ok = false; break; }
	}
	close(fds[0]);
	close(fds[1]);
	return ok;
#endif
}

#endif
