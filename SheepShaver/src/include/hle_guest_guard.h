/*
 *  hle_guest_guard.h - #1967: call-site form of the #1958 per-site layer
 *  (hle_guest_span.h) for HLE code outside ExtFS and the Prime routines.
 *
 *  WHY (technical).  emul_op.cpp, shared/audio.cpp and shared/sony.cpp read guest
 *  pointers out of guest memory (the 68k stack, a component param block, a
 *  Device Manager csParam) and dereference them with flat accessors.  Under
 *  guest VM-on such a pointer can be a legal logical address above RAMSize whose
 *  translation pml_live_consult_ea() cannot see; the flat access then walks off
 *  the NATMEM mapping (#1691, #1758).  These two wrappers put the #1958 layer's
 *  gate check, opt-out and non-SheepShaver fallback in one place, so each call
 *  site is one line and a test can anchor on it.
 *  WHY (plain).  Same rule as ExtFS: if we cannot prove we can find the guest's
 *  bytes, refuse that one call instead of crashing the emulator.
 *
 *  - hle_guest_fields_ok(): PAGE-WISE admission for code that keeps its original
 *    per-field ReadMacInt/WriteMacInt accessors.  True when every page resolves.
 *  - hle_guest_span(): CONTIGUOUS host pointer for bytes that host code walks as a
 *    block (memcpy, a Pascal string, write()); NULL = refused.
 *
 *  len == 0: fields_ok admits without asking (nothing is touched); span returns
 *  the flat pointer without asking, because the helper refuses a zero length by
 *  contract and a caller that touches no byte must not be refused for it.
 *
 *  OPT-OUT (NS_M18_HLE_GUEST_BUFFER_XLATE=0) and non-SheepShaver builds: admit
 *  everything / return Mac2HostAddr(addr), i.e. the original flat code.
 *
 *  WHAT THIS DOES NOT ESTABLISH.  Everything hle_guest_span.h lists (no PP, no
 *  guarantee across a nested Execute68k), and in addition: an admitted address
 *  INSIDE RAM is served by the same flat path as before, so this does not detect
 *  the #1621 BLIND-REMAP case (an in-RAM logical page the NK maps elsewhere).
 */

#ifndef NS_HLE_GUEST_GUARD_H
#define NS_HLE_GUEST_GUARD_H

#ifdef SHEEPSHAVER
#include "vm_guest_buffer.h"
#include "hle_guest_span.h"
#define NS_HLE_SITE(s) NS_HLE_SITE_##s
static inline bool hle_guest_fields_ok(int site, uint32 addr, uint32 len)
{
	if (len == 0 || !ns_m18_hle_guest_buffer_xlate_on())
		return true;
	return ns_hle_guest_fields_ok(site, addr, len) != 0;
}
static inline bool hle_guest_fields_ok_access(int site, uint32 addr, uint32 len, int access)
{
    if (len == 0 || !ns_m18_hle_guest_buffer_xlate_on()) return true;
    return ns_hle_guest_fields_ok_access(site, addr, len, access) != 0;
}
static inline uint8 *hle_guest_span(int site, uint32 addr, uint32 len)
{
	if (len == 0 || !ns_m18_hle_guest_buffer_xlate_on())
		return Mac2HostAddr(addr);
	return ns_hle_guest_span(site, addr, len);
}
static inline uint8 *hle_guest_span_access(int site, uint32 addr, uint32 len, int access)
{
	if (len == 0 || !ns_m18_hle_guest_buffer_xlate_on())
		return Mac2HostAddr(addr);
	return ns_hle_guest_span_access(site, addr, len, access);
}
#else
#define NS_HLE_SITE(s) 0
static inline bool hle_guest_fields_ok(int, uint32, uint32) { return true; }
static inline bool hle_guest_fields_ok_access(int, uint32, uint32, int) { return true; }
static inline uint8 *hle_guest_span(int, uint32 addr, uint32) { return Mac2HostAddr(addr); }
static inline uint8 *hle_guest_span_access(int, uint32 addr, uint32, int) { return Mac2HostAddr(addr); }
#endif

#endif
