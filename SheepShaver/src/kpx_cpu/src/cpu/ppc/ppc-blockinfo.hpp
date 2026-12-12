/*
 *  ppc-blockinfo.hpp - PowerPC basic block information
 *
 *  Kheperix (C) 2003-2005 Gwenole Beauchesne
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

#ifndef PPC_BLOCKINFO_H
#define PPC_BLOCKINFO_H

#include "cpu/jit/jit-config.hpp"
#include "nvmemfun.hpp"
#include "basic-blockinfo.hpp"

class powerpc_cpu;

struct powerpc_block_info
	: public basic_block_info
{
	typedef nv_mem_fun1_t< void, powerpc_cpu, uint32 > execute_fn;

	struct decode_info
	{
		execute_fn		execute;
		uint32			opcode;
	};

#if PPC_DECODE_CACHE
	decode_info *		di;
	bool wp3_has_mtmsr; // Precise LE redispatch and forced-interpreter WP3 interrupt boundaries.
#endif
#if PPC_ENABLE_JIT
	uint8 *				entry_point;
#if DYNGEN_DIRECT_BLOCK_CHAINING
	struct link_info {
		uint8 *			jmp_resolve_addr;				// Address of default code to resolve target addr
		uint8 *			jmp_addr;						// Address of target native branch offset to patch
		uint32			jmp_pc;							// Target jump addresses in emulated address space
	};
	static const uint32	INVALID_PC = 0xffffffff;		// An invalid PC address to mark jmp_pc[] as stale
	link_info			li[MAX_TARGETS];
#endif
#endif
	/* #3008: what these hold.  They are NOT this block's extent and nothing may use them as
	 * one.  The dyngen translator (ppc-translate.cpp, ENABLE_DYNGEN, not built on macOS
	 * arm64) stores the lowest and highest PC it translated.  The decode cache (ppc-cpu.cpp,
	 * the only creator in this build) has stored min_pc = the LAST decoded word and
	 * max_pc = the argument of the execute() call that decoded the block, since 2003.
	 * intersect() used to test them, so a block that started before an invalidated range
	 * and ended inside it was kept (the stale linker `bl` of #3006).  The extent is
	 * [pc, end_pc] below.  One reader remains, the precise-loop clause for ROM PCs
	 * 0x500f50f4/0x500f5108/0x50318230 in execute(): it reads max_pc as an end, so with
	 * execute(0x50310000) it selects every block below 0x500f50f4 and never one holding
	 * 0x50318230.  Left as is here (it changes which loop runs, not what is cached). */
	uintptr				min_pc, max_pc;
	/* #3008: the longest block the decode cache creates.  The decoder ends a straight-line
	 * run at this many words (ending a block without a control-flow instruction is safe:
	 * execution resumes at the next PC through the ordinary lookup) and checks it for every
	 * block it creates.  block_cache::clear_range() relies on it: every block that can
	 * overlap [start, end) begins at most DECODE_MAX_BYTES - 4 bytes before start, so it
	 * looks up only those start addresses.  Raising it raises the cost of every icbi
	 * (DECODE_MAX_INSNS more bucket probes per invalidated range). */
	static const uint32	DECODE_MAX_INSNS = 128;
	static const uint32	DECODE_MAX_BYTES = DECODE_MAX_INSNS * 4;
	/* #3008 NS_DECODE_CACHE_STALE_CENSUS (default off): the census's committed-invalidation
	 * sequence number when this block was decoded.  Written only while the census is armed. */
	uint32				census_seq;
	/* #1621 S3 (NS_M18_XLATE=1, default off): the translation this block was decoded
	 * under.  The block cache is keyed by EA alone, so two translations of one EA (IR=0
	 * vs IR=1, or one IR=1 EA remapped to another frame) would otherwise share a block.
	 * xl_mode is one of the NS_XL_* values (ppc-cpu.cpp): 0 = decoded while XLATE was
	 * not armed (never trusted once it is); xl_pa = guest physical address of the first
	 * word (= pc for IR=0 and for an IR=1 aperture).  Written once at decode, read only
	 * when XLATE is armed: unarmed, two dead stores per decoded block and nothing reads
	 * them, so behaviour is unchanged.  Plain terms: each cached block remembers which
	 * physical page its bytes came from, so it is not reused for a different page. */
	uint32				xl_pa;
	uint8				xl_mode;

	void init(uintptr start_pc);
	bool intersect(uintptr start, uintptr end);
	void invalidate();
};

inline void
powerpc_block_info::init(uintptr start_pc)
{
	basic_block_info::init(start_pc);
	xl_pa = 0;
	xl_mode = 0;
#if PPC_DECODE_CACHE
	di = NULL;
	wp3_has_mtmsr = false;
#endif
#if PPC_ENABLE_JIT
#if DYNGEN_DIRECT_BLOCK_CHAINING
	for (int i = 0; i < MAX_TARGETS; i++)
		li[i].jmp_pc = INVALID_PC;
#endif
#endif
}

/* #3008: true when this block's bytes [pc, end_pc + 4) (end_pc = address of its last word)
 * overlap the half-open range [start, end), which may be unaligned (a host caller passes
 * [match, match + 2)).  This is the whole test: a block
 * that starts before the range and ends inside it, one that starts inside and ends after
 * it, and one that strictly contains it all overlap.  What it does NOT establish: that
 * the caller looked at every block that could overlap (block_cache::clear_range bounds
 * that search with DECODE_MAX_BYTES); anything about a block whose words were not read
 * from contiguous PCs (only the dyngen translator, not built here, could make one); and
 * nothing about another name of the same bytes (an alias EA: the XLATE caller adds those
 * ranges itself). */
inline bool
powerpc_block_info::intersect(uintptr start, uintptr end)
{
	return pc < end && start < end_pc + 4;
}

#endif /* PPC_BLOCKINFO_H */
