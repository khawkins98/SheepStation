/*
 *  cpu_emulation.h - Definitions for CPU emulation and Mac memory access
 *
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#ifndef CPU_EMULATION_H
#define CPU_EMULATION_H


/*
 *  Memory system
 */

// Constants
const uint32  ROM_SIZE = 0x400000;				// Size of ROM file (4MB — what NS_DUMP_ROM writes)
const uint32  ROM_AREA_SIZE = 0x500000;			// Size of ROM area (5MB — ROM file + 1MB patch/mirror space)
// NOTE: ROM_AREA_SIZE > ROM_SIZE.  The extra 1MB (offsets 0x400000–0x4fffff from ROMBase)
// is NOT from the ROM file; it is populated at runtime by PatchROM (mirror copy of the last
// 1MB of the ROM file, plus patch tables).  NS_DUMP_ROM writes only ROM_SIZE bytes — any
// addresses above ROMBase+0x3fffff (e.g. trampoline at 0x429b40, DR mirror at 0x46e964)
// will NOT appear in the dump.  To inspect those, read from ROMBaseHost+offset in a debugger
// after PatchROM has run.
const uintptr DR_EMULATOR_BASE = 0x68070000;	// Address of DR emulator code
const uint32  DR_EMULATOR_SIZE = 0x10000;		// Size of DR emulator code
const uintptr DR_CACHE_BASE = 0x69000000;		// Address of DR cache
const uint32  DR_CACHE_SIZE = 0x80000;			// Size of DR Cache

const uintptr KERNEL_DATA_BASE = 0x68ffe000;	// Address of Kernel Data
const uintptr KERNEL_DATA2_BASE = 0x5fffe000;	// Alternate address of Kernel Data
const uint32  KERNEL_AREA_SIZE = 0x2000;		// Size of Kernel Data area

// MacOS 68k Emulator Data
struct EmulatorData {
	uint32	v[0x400];
};

// MacOS Kernel Data
struct KernelData {
	uint32	v[0x400];
	EmulatorData ed;
};

// RAM and ROM pointers (allocated and set by main_*.cpp)
extern uint32 RAMBase;			// Base address of Mac RAM
extern uint32 RAMSize;			// Size address of Mac RAM
extern uint8 *RAMBaseHost;		// Base address of Mac RAM (host address space)

extern uint32 ROMBase;			// Base address of Mac ROM
extern uint8 *ROMBaseHost;		// Base address of Mac ROM (host address space)

/* Default-off diagnostic phase arm. When NS_DR_R24_START_HOST_SHUTDOWN=1 is
 * paired with NS_DR_R24_STREAM, the e2e shutdown driver opens the stream at the
 * real host request instead of an earlier recurring guest PC. */
extern "C" void ns_dr_r24_stream_arm_host_shutdown(void);
/* Read-only diagnostic phase bit shared with generated-edge observers. */
extern "C" volatile uint32 ns_dr_host_shutdown_phase;
extern "C" void ns_dr_input_trace_phase_arm(uint32 phase);

// Mac memory access functions
#if EMULATED_PPC
#include "cpu/vm.hpp"
static inline uint32 ReadMacInt8(uint32 addr) {return vm_read_memory_1(addr);}
static inline void WriteMacInt8(uint32 addr, uint32 v) {vm_write_memory_1(addr, v);}
static inline uint32 ReadMacInt16(uint32 addr) {return vm_read_memory_2(addr);}
static inline void WriteMacInt16(uint32 addr, uint32 v) {vm_write_memory_2(addr, v);}
static inline uint32 ReadMacInt32(uint32 addr) {return vm_read_memory_4(addr);}
static inline void WriteMacInt32(uint32 addr, uint32 v) {vm_write_memory_4(addr, v);}
static inline uint64 ReadMacInt64(uint32 addr) {return vm_read_memory_8(addr);}
static inline void WriteMacInt64(uint32 addr, uint64 v) {vm_write_memory_8(addr, v);}
static inline uint32 Host2MacAddr(uint8 *addr) {return vm_do_get_virtual_address(addr);}
static inline uint8 *Mac2HostAddr(uint32 addr) {
	// Machine Layer M1 (MACHINE-LAYER-PLAN §2b host-accessor path): raw host
	// pointers into trapped device space are a contract violation - fail at the
	// source, not at a later undecodable compiler-generated fault. Out-of-line
	// abort helper (mmio_bus.cpp) keeps stdio/stdlib out of this header.
	extern void mmio_mac2host_abort(uint32 addr);
	if (vm_is_mmio(addr))
		mmio_mac2host_abort(addr);
	return vm_do_get_real_address(addr);
}
static inline void *Mac_memset(uint32 addr, int c, size_t n) {return vm_memset(addr, c, n);}
static inline void *Mac2Host_memcpy(void *dest, uint32 src, size_t n) {return vm_memcpy(dest, src, n);}
static inline void *Host2Mac_memcpy(uint32 dest, const void *src, size_t n) {return vm_memcpy(dest, src, n);}
static inline void *Mac2Mac_memcpy(uint32 dest, uint32 src, size_t n) {return vm_memcpy(dest, src, n);}
#else
static inline uint32 ReadMacInt8(uint32 addr) {return *(uint8 *)addr;}
static inline void WriteMacInt8(uint32 addr, uint32 b) {*(uint8 *)addr = b;}
static inline uint32 ReadMacInt16(uint32 addr) {return *(uint16 *)addr;}
static inline uint32 ReadMacInt32(uint32 addr) {return *(uint32 *)addr;}
static inline uint64 ReadMacInt64(uint32 addr) {return *(uint64 *)addr;}
static inline void WriteMacInt16(uint32 addr, uint32 w) {*(uint16 *)addr = w;}
static inline void WriteMacInt32(uint32 addr, uint32 l) {*(uint32 *)addr = l;}
static inline void WriteMacInt64(uint32 addr, uint64 ll) {*(uint64 *)addr = ll;}
static inline uint32 Host2MacAddr(uint8 *addr) {return (uint32)addr;}
static inline uint8 *Mac2HostAddr(uint32 addr) {return (uint8 *)addr;}
static inline void *Mac_memset(uint32 addr, int c, size_t n) {return memset(Mac2HostAddr(addr), c, n);}
static inline void *Mac2Host_memcpy(void *dest, uint32 src, size_t n) {return memcpy(dest, Mac2HostAddr(src), n);}
static inline void *Host2Mac_memcpy(uint32 dest, const void *src, size_t n) {return memcpy(Mac2HostAddr(dest), src, n);}
static inline void *Mac2Mac_memcpy(uint32 dest, uint32 src, size_t n) {return memcpy(Mac2HostAddr(dest), Mac2HostAddr(src), n);}
#endif


/*
 *  680x0 and PPC emulation
 */

// 68k procedure helper to write a big endian 16-bit word
#ifdef WORDS_BIGENDIAN
#define PW(W) W
#else
#define PW(X) ((((X) >> 8) & 0xff) | (((X) & 0xff) << 8))
#endif

// PowerPC procedure helper to write a big-endian 32-bit word
#ifdef WORDS_BIGENDIAN
#define PL(X) X
#else
#define PL(X)													\
     ((((X) & 0xff000000) >> 24) | (((X) & 0x00ff0000) >>  8) |	\
      (((X) & 0x0000ff00) <<  8) | (((X) & 0x000000ff) << 24))
#endif

struct M68kRegisters;
extern void Execute68k(uint32, M68kRegisters *r);			// Execute 68k subroutine from EMUL_OP routine, must be ended with RTS
extern void Execute68kTrap(uint16 trap, M68kRegisters *r);	// Execute 68k A-Trap from EMUL_OP routine
#if EMULATED_PPC
extern void FlushCodeCache(uintptr start, uintptr end);		// Invalidate emulator caches
#endif
extern void ExecuteNative(int selector);					// Execute native code from EMUL_OP routine (real mode switch)

#endif
