/*
 *  hle_prime_buffer.h - #1958: the ioBuffer of a block-I/O Prime call
 *  (DiskPrime, CDROMPrime, SonyPrime in shared/), resolved or refused.
 *
 *  WHY (technical).  Each Prime routine hands Sys_read()/Sys_write() ONE host
 *  pointer computed as Mac2HostAddr(ioBuffer) and moves ioReqCount bytes through
 *  it.  ioBuffer is a pointer the guest stored in its param block (#1759's
 *  Class-A "block I/O" row, #1760 action 4).  Under guest VM-on it can be a legal
 *  logical address above RAMSize that the flat consult cannot translate, and
 *  host read()/write() would then walk off the NATMEM mapping -- or, for a span
 *  that crosses into a page mapped elsewhere, silently move the wrong bytes.
 *  WHY (plain).  A disk read into a buffer we cannot find must fail that read,
 *  not crash the emulator or scribble on the wrong memory.
 *
 *  REACH, as measured (#1958 inventory).  On the FINDER-VM-ON-RECIPE arm these
 *  three drivers have NO drive: the prefs carry no `disk`/`floppy` line and set
 *  `nocdrom true`, and the boot volume is the emulated ATA device, so each Prime
 *  returns nsDrvErr at get_drive_info() before this is reached, and 225 retained
 *  depth-1 HIST logs show zero post-publish Prime arrivals.  The hot user is the
 *  VM-off HLE .Disk boot (`make e2e`), where every buffer is in RAM and the answer
 *  is the flat pointer.  This guard is therefore fail-closed insurance for a
 *  VM-on arm that routes block I/O through these drivers, not a fix for a
 *  measured fault.
 *
 *  The caller has already passed its alignment checks.  len == 0 moves no bytes,
 *  so it keeps the original pointer rather than ask the helper (which refuses a
 *  zero length by contract).  With NS_M18_HLE_GUEST_BUFFER_XLATE=0 this is the
 *  original Mac2HostAddr() line.  A NULL return means REFUSED; the caller returns
 *  paramErr before any byte moves.
 *
 *  NOT COVERED: the param block and DCE themselves (register-supplied, #1759
 *  Class B / unit-table derived), and every Control/Status csParam pointer
 *  (sony.cpp's two csParam+2 pointers are guarded by #1967, hle_guest_guard.h).
 */

#ifndef NS_HLE_PRIME_BUFFER_H
#define NS_HLE_PRIME_BUFFER_H

#ifdef SHEEPSHAVER
#include "vm_guest_buffer.h"
#include "hle_guest_span.h"
#define NS_PRIME_SITE(s) NS_HLE_SITE_##s##_PRIME_BUF
static inline void *hle_prime_buffer(int site, uint32 addr, uint32 len)
{
	if (len != 0 && ns_m18_hle_guest_buffer_xlate_on())
		return ns_hle_guest_span(site, addr, len);
	return Mac2HostAddr(addr);
}
#else
#define NS_PRIME_SITE(s) 0
static inline void *hle_prime_buffer(int, uint32 addr, uint32)
{
	return Mac2HostAddr(addr);
}
#endif

#endif
