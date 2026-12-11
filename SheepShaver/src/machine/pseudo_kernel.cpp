/*
 *  pseudo_kernel.cpp - New Classic: the host-side PseudoKernel (#2851, part of #2847)
 *
 *  See pseudo_kernel.h for the contract. Two independent parts live here:
 *
 *   1. NS_PK_REF_DUMP (step 0): a default-off, read-only capture of the live
 *      NanoKernel's hand-off to the 68k emulator on the PRODUCT boot. It is the
 *      oracle the PK-0 forge table is diffed against. It never writes guest
 *      state and runs on any profile.
 *
 *   2. The New Classic PseudoKernel itself: kernel-state builder, cold entry,
 *      the KCall/`sc` dispatcher, the MP object model and scheduler, and the
 *      host device answers. `machine newclassic` only.
 *
 *  Sources and licensing (#2851 audit, 2026-11-07). This is an independent
 *  implementation (CONTRIBUTING "Sources and donor policy", Tier 1/2). Its
 *  inputs are: (a) the live v02.28 NanoKernel's own behaviour on the product
 *  boot, captured by the NS_PK_KTRACE kernel-boundary trace and the
 *  NS_PK_REF_DUMP hand-off dump (private packet spikes/PK-1/oracle-ref2,
 *  oracle-ref3 and later PK-n runs); (b) Apple's public interfaces:
 *  Multiprocessing.h (API names, Duration, MPOpaqueIDClass, timer options),
 *  MacErrors.h (kMP* codes), and the MPLibrary export names; (c) the kernel
 *  record layouts named by NKPublic.a, InfoRecords.a and EmulatorPublic.a; and
 *  (d) Apple's open-source XNU PseudoKernel.c (APSL) for the two-context
 *  system/alternate model Classic used. Elliot Nunn's reverse-engineered
 *  NanoKernel notes were read as a behavioural cross-check only: no code,
 *  tables, comments or internal label names were taken from them. Where a
 *  behaviour below has no trace citation, the comment says what guest
 *  behaviour exercises it and tags it REASON.
 */

#include "sysdeps.h"
#include "vm_alloc.h"
#include "cpu/vm.hpp"
#include "cpu/ppc/ppc-cpu.hpp"   /* powerpc_registers; same include order as ppc-cpu.cpp */
#include "cpu_emulation.h"
#include "machine_profile.h"
#include "pseudo_kernel.h"
#include "pk_device_tree.h"
#include "pk_diagnostics.h"
#include "pk_vec_state.h"
#include "nk_kdp.h"
#include "main.h"
#include "mmio_bus.h"
#include <sys/mman.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <set>
#include <deque>
#include <string>
#include <vector>
#include "cpu_mmu_snapshot.h"
#include "prefs.h"
#include "rom_patches.h"
#include "emul_op.h"
#include "guest_clock.h"
#include "video.h"
#include "adb.h"

/* --------------------------------------------------------------------------
 *  Guarded guest reads. Mac2HostAddr is a plain offset with no bounds check,
 *  so a dump of an unmapped page would fault the host. Every read below is
 *  restricted to RAM, ROM and the two kernel-data aliases. Plain terms: the
 *  instrument must never be the thing that crashes the boot it measures.
 * -------------------------------------------------------------------------- */
bool pk_mapped(uint32 addr, uint32 len)
{
	const uint64 a = addr, e = (uint64)addr + len;
	if (a >= RAMBase && e <= (uint64)RAMBase + RAMSize) return true;
	/* Paravirtual-class profiles map low memory separately (>= 0x3000 bytes). */
	if (e <= 0x3000) return true;
	if (a >= ROMBase && e <= (uint64)ROMBase + ROM_AREA_SIZE) return true;
	if (a >= KERNEL_DATA_BASE && e <= KERNEL_DATA_BASE + KERNEL_AREA_SIZE) return true;
	if (a >= KERNEL_DATA2_BASE && e <= KERNEL_DATA2_BASE + KERNEL_AREA_SIZE) return true;
	/* Product low memory (RAMBase 0) is inside RAM above; the newclassic arena
	 * is mapped by PkPrepareArena and is covered here once it exists. */
	extern bool g_pk_arena_mapped;
	if (pk_dt_mapped() && a >= PK_DT_BASE && e <= (uint64)PK_DT_BASE + PK_DT_SIZE)
		return true;
	if (g_pk_arena_mapped && a >= PK_ARENA_BASE && e <= (uint64)PK_ARENA_BASE + PK_ARENA_SIZE)
		return true;
	return false;
}

bool PkGuestRangeMapped(uint32 addr, uint32 len)
{
	return pk_mapped(addr, len);
}

bool g_pk_arena_mapped = false;

/* #2851: the capability hook main_unix.cpp declares weak (#2871 architecture setting).
 * This build carries New Classic, so `architecture newclassic` / NS_ARCHITECTURE=newclassic
 * is admitted instead of refused; MachineConfigResolve maps it to the newclassic profile. */
extern "C" bool ns_architecture_newclassic_available(void)
{
	return true;
}

/* ==========================================================================
 *  Part 2: the newclassic PseudoKernel (PK-0)
 *
 *  Scope, deliberately narrow (S-K section 7): build the kernel words the 68k
 *  emulator reads, enter it the way the NK's InitEmulator does, serve exactly
 *  one KCall (slot 0 ReturnFromException, r3 == 0 arm), and stop with a named
 *  [PK] UNIMPLEMENTED line at the first anything-else. Every authored word
 *  prints one [PK-FORGE] receipt naming its source. It does NOT establish that
 *  any other slot, selector, interrupt or scheduler behaviour is right; the
 *  first UNIMPLEMENTED line is the PK-1 work list, not a defect.
 * ========================================================================== */

static unsigned g_pk_forges = 0;
static uint64   g_pk_slot_counts[17];
static uint32   g_pk_slot0_resumes = 0;
static uint64   g_pk_sc_counts[256];      /* PK-1: sc selectors served, by (r0 & 0xff) */

/* Source tags, so the receipt table is greppable by provenance class:
 *   HDR   - named by NKPublic.a / EmulatorPublic.a / ConfigInfo (base forge)
 *   REF   - value taken from the step-0 live-NK reference (counts toward K-A's 10)
 *   REASON- reasoning only (also counts toward K-A) */
static void pk_forge(const char *field, uint32 addr, uint32 value, const char *cls,
                     const char *source)
{
	WriteMacInt32(addr, value);
	g_pk_forges++;
	fprintf(stderr, "[PK-FORGE] #%u field=%s addr=%08x value=%08x class=%s source=%s\n",
	        g_pk_forges, field, addr, value, cls, source);
}

static uint32 rom_be32(uint32 rom_off)
{
	const uint8 *p = ROMBaseHost + rom_off;
	return ((uint32)p[0] << 24) | ((uint32)p[1] << 16) | ((uint32)p[2] << 8) | p[3];
}

/* ConfigInfo field check. The constants in pseudo_kernel.h are VERIFIED for
 * v02.28; refusing here keeps a different ROM from silently running with the
 * wrong geometry. */
static bool pk_check_cfg(uint32 off, uint32 expect, const char *name)
{
	const uint32 v = rom_be32(0x30d000 + off);
	if (v == expect)
		return true;
	fprintf(stderr, "[PK] REFUSED: ConfigInfo+0x%03x %s=%08x, expected %08x (v02.28 geometry)\n",
	        off, name, v, expect);
	return false;
}

bool PkBuildKernelState(void)
{
	if (!MachineProfileIsNewClassic())
		return true;
	bool ok = true;
	ok &= pk_check_cfg(0x078, PK_ECB_OFFSET, "ECBOffset");
	ok &= pk_check_cfg(0x07c, PK_IPL_VALUE_OFFSET, "IplValueOffset");
	ok &= pk_check_cfg(0x080, PK_ENTRY_OFFSET, "EmulatorEntryOffset");
	ok &= pk_check_cfg(0x084, PK_TRAP_TABLE_OFFSET, "KernelTrapTableOffset");
	ok &= pk_check_cfg(0x0a0, PK_LA_KERNEL_DATA, "LA_KernelData");
	ok &= pk_check_cfg(0x0a4, PK_LA_EMULATOR_DATA, "LA_EmulatorData");
	ok &= pk_check_cfg(0x0a8, PK_LA_DISPATCH_TABLE, "LA_DispatchTable");
	ok &= pk_check_cfg(0x0ac, PK_LA_EMULATOR_CODE, "LA_EmulatorCode");
	if (!ok || KernelDataAddr != PK_LA_KERNEL_DATA)
		return false;

	const uint32 kdp = PK_LA_KERNEL_DATA, edp = PK_LA_EMULATOR_DATA;
	const uint32 ecb = edp + PK_ECB_OFFSET;
	const uint32 trap_table = PK_LA_EMULATOR_CODE + PK_TRAP_TABLE_OFFSET;
	/* Both kernel pages start zeroed (InitAll memsets the KernelData struct;
	 * this repeats it for the whole 8 KiB so nothing stale survives). The page
	 * is also mapped at KERNEL_DATA2_BASE 0x5fffe000 = ConfigInfo LA_InfoRecord,
	 * so the IRP and KDP share one page here; see the InfoRecord note below. */
	Mac_memset(kdp, 0, KERNEL_AREA_SIZE);
	fprintf(stderr, "[PK] kernel pages [%08x..%08x) zeroed; also aliased at %08x (LA_InfoRecord)\n",
	        kdp, kdp + KERNEL_AREA_SIZE, (uint32)KERNEL_DATA2_BASE);

	/* --- KDP: the cells NKPublic.a names and the emulator/host paths read. --- */
	pk_forge("KDP+0x630 PA_ConfigInfo", kdp + 0x630, ROMBase + 0x30d000, "HDR",
	         "NKPublic.a:607; V=P, ConfigInfo read in place in ROM (ref 00003000 is the "
	         "Trampoline's physical copy)");
	pk_forge("KDP+0x634 PA_EmulatorData", kdp + 0x634, edp, "HDR",
	         "NKPublic.a:608 + ConfigInfo+0xa4; V=P (ref 0fdff000 physical)");
	pk_forge("KDP+0x648 LA_EmulatorKernelTrapTable", kdp + 0x648, trap_table, "HDR",
	         "NKPublic.a:613 = ConfigInfo LA_EmulatorCode+KernelTrapTableOffset (ref 6806e8c0)");
	pk_forge("KDP+0x654 LA_ECB", kdp + 0x654, ecb, "HDR",
	         "NKPublic.a:616 = EDP+ConfigInfo.ECBOffset (ref 68fff100 before NK relocation)");
	pk_forge("KDP+0x658 PA_ECB", kdp + 0x658, ecb, "HDR",
	         "NKPublic.a:617; V=P (ref 0fdff100 physical)");
	pk_forge("KDP+0x670 TestIntMaskInit", kdp + 0x670, rom_be32(0x30d088), "HDR",
	         "NKPublic.a:623 copied from ConfigInfo+0x88 (ref 00200000)");
	pk_forge("KDP+0x674 PostIntMaskInit", kdp + 0x674, rom_be32(0x30d090), "HDR",
	         "NKPublic.a:624 copied from ConfigInfo+0x90 (ref 00e00000); paravirtual "
	         "HandleInterrupt ORs this into CR, Classic bbSetRupt's postIntMask");
	pk_forge("KDP+0x678 ClearIntMaskInit", kdp + 0x678, rom_be32(0x30d08c), "HDR",
	         "NKPublic.a:625 copied from ConfigInfo+0x8c (ref ff9fffff)");
	pk_forge("KDP+0x67c PA_EmulatorIplValue", kdp + 0x67c, edp + PK_IPL_VALUE_OFFSET, "HDR",
	         "NKPublic.a:626 = EDP+ConfigInfo.IplValueOffset (ref 0fdff070 physical); "
	         "paravirtual HandleInterrupt writes the 68k level here");

	/* --- InfoRecord (NKPublic.a:50-93, the public 0x40 bytes at +0xfc0). Values
	 * from the step-0 reference KDP+0xfc0 row. The PSA-resident records
	 * (ProcessorState, DiagInfo) live in the page BELOW the KDP, which this
	 * profile does not map, so their pointers are left 0 rather than pointing
	 * at an unmapped host page. SystemInfo (IRP+0xdc0) and HWInfo (IRP+0xf00)
	 * alias KDP+0xdc0/+0xf00 here (one shared page); their bodies are not
	 * authored in PK-0 (contents UNMEASURED: the reference dumped the KDP page,
	 * not the product's separate IRP page). --- */
	static const struct { uint32 off; uint32 v; const char *name; } info[] = {
		{ 0xfc0, 0x68ffefc0, "InfoRecordPtr" },
		{ 0xfd0, 0x5fffef00, "NKHWInfoPtr (IRP+0xf00)" },
		{ 0xfd4, 0x010800c0, "NKHWInfoVer/Len" },
		{ 0xfd8, 0x68ffef20, "NKProcessorInfoPtr (KDP+0xf20)" },
		{ 0xfdc, 0x011200a0, "NKProcessorInfoVer/Len" },
		{ 0xfe0, 0x68ffedc0, "NKNanoKernelInfoPtr (KDP+0xdc0)" },
		{ 0xfe4, 0x02280160, "NKNanoKernelInfoVer/Len (v02.28)" },
		{ 0xff0, 0x5fffedc0, "NKSystemInfoPtr (IRP+0xdc0)" },
		{ 0xff4, 0x01070140, "NKSystemInfoVer/Len" },
		{ 0xff8, 0x68ffef20, "NKProcessorInfoPtr2" },
		{ 0xffc, 0x011200a0, "NKProcessorInfoVer2/Len2" },
	};
	for (size_t i = 0; i < sizeof(info) / sizeof(info[0]); i++) {
		char field[96];
		snprintf(field, sizeof field, "KDP+0x%03x %s", info[i].off, info[i].name);
		pk_forge(field, kdp + info[i].off, info[i].v, "HDR",
		         "NKPublic.a InfoRecord slot; value = step-0 reference KDP+0xfc0 row");
	}
	/* PK-1 run6: MPLibrary's init (0x500cf078..0x500cf098) reads
	 * NanoKernelInfo+0x100 and fails with -29298 unless it is 1. InfoRecords.a
	 * names the v2 fields; values from the step-0 reference KDP+0xec0 row.
	 * The IDs must match the host kernel's object table (pk_objs_init). */
	pk_forge("NanoKernelInfo+0x100 blueProcessID", kdp + 0xec0, 0x00000001, "HDR",
	         "InfoRecords.a NKNanoKernelInfo.blueProcessID; ref KDP+0xec0 = 00000001");
	pk_forge("NanoKernelInfo+0x104 blueTaskID", kdp + 0xec4, 0x00050001, "HDR",
	         "InfoRecords.a NKNanoKernelInfo.blueTaskID; ref KDP+0xec4 = 00050001");
	pk_forge("NanoKernelInfo+0x108 pageQueueID", kdp + 0xec8, 0x00040001, "HDR",
	         "InfoRecords.a NKNanoKernelInfo.pageQueueID; ref KDP+0xec8 = 00040001");
	pk_forge("NanoKernelInfo+0x10c TaskCount", kdp + 0xecc, 0x00000002, "HDR",
	         "InfoRecords.a NKNanoKernelInfo.TaskCount; ref KDP+0xecc = 00000002");
	/* PK-1 item 4: the InfoRecord page 0x5fffe000 is now its own page
	 * (main_unix kernel_data_init), so HWInfo (IRP+0xf00) and SystemInfo
	 * (IRP+0xdc0) no longer collide with ProcessorInfo/NanoKernelInfo in the
	 * KDP. NKPublic.a marks the InfoRecord as living at "kdp/irp+fc0", so the
	 * same 11 words are mirrored to IRP+0xfc0 (class HDR, same source).
	 * HWInfo body: only the fields the 68k reset path reads before T1
	 * (static census of [$68ffefd0] od-displacements in decoded v02.28:
	 * +0x18 x15, +0x70, +0x76, +0x80, +0x10, ...). Field names from
	 * InfoRecords.a:428 (main_unix.cpp field map). */
	const uint32 irp = (uint32)KERNEL_DATA2_BASE;
	for (size_t i = 0; i < sizeof(info) / sizeof(info[0]); i++) {
		char field[96];
		snprintf(field, sizeof field, "IRP+0x%03x %s (mirror)", info[i].off, info[i].name);
		pk_forge(field, irp + info[i].off, info[i].v, "HDR",
		         "NKPublic.a InfoRecord 'kdp/irp+fc0'; mirror of the KDP row");
	}
	/* PK-9: NKSystemInfo (IRP+0xdc0, the KDP+0xff0 pointer) sizes. Gestalt init
	 * (v02.28 0x50049c40..0x50049c7e) answers 'ram ' from +0x00 and, with VM off
	 * ($B78 < 0), 'lram' from the same value; with $2400 bit 6 set it first walks
	 * the bank table from +0x34 for the first nonzero size and adds the word
	 * before it. Left zero, 'ram ' and 'lram' read 0 (run1 RAM dump: Gestalt
	 * globals +8/+0xc = 0), and Boot3 +0xf44..+0xf8e compares 'lram' with its
	 * 24 MB floor ('mlrm' 1 or 0x1800000) and raises ALRT -16506, "not enough
	 * Virtual Memory to continue booting with extensions enabled", clearing
	 * $B20 bit 5 (PK-8 run4, PK-9 run1). Fields REF: the product publishes the
	 * same three size words (+0x00/+0x04/+0x08) from its NK (#397 [SYSINFO-PUB]
	 * phys=0fffc000 usable=logical=0fa23000 on this disk) and authors Bank0 at
	 * +0x30/+0x34 in the firmware record. Values: newclassic has no NK carve or
	 * reserved top, so all of RAM is physical, usable and logical (REASON for
	 * the value; the product's are smaller by its NK's reservations). Not
	 * established: other NKSystemInfo fields (cache sizes etc.) stay 0. */
	{
		const uint32 si = irp + 0xdc0;
		pk_forge("NKSystemInfo+0x00 PhysicalMemorySize", si + 0x00, RAMSize, "REF",
		         "field: product #397 public NKSystemInfo; value = newclassic RAMSize (no NK carve)");
		pk_forge("NKSystemInfo+0x04 UsableMemorySize", si + 0x04, RAMSize, "REF",
		         "field: product #397 public NKSystemInfo; value = RAMSize (nothing reserved)");
		pk_forge("NKSystemInfo+0x08 LogicalMemorySize", si + 0x08, RAMSize, "REF",
		         "field: product #397 public NKSystemInfo; value = RAMSize (V=P, no VM)");
		pk_forge("NKSystemInfo+0x30 Bank0Start", si + 0x30, RAMBase, "REF",
		         "field: product firmware NKSystemInfo Bank0Start (sheepshaver_glue.cpp NW-TRAMP)");
		pk_forge("NKSystemInfo+0x34 Bank0Size", si + 0x34, RAMSize, "REF",
		         "field: product firmware NKSystemInfo Bank0Size; one bank, the whole of RAM");
	}
	const uint32 hw = irp + 0xf00;
	pk_forge("HWInfo+0x70 'Hnfo' signature", hw + 0x70, 0x486e666f, "REF",
	         "ROM check 0x5000ab68/0x5000afb4; addresses.tsv:15-17 (Trampoline-built record)");
	pk_forge("HWInfo+0x74 (+0x76 id 0x3035)", hw + 0x74, 0x00003035, "REF",
	         "addresses.tsv:15 Hnfo +0x76 id 0x3035 (authentic NewWorld machine key)");
	pk_forge("HWInfo+0x18 OpenPICBaseAddr", hw + 0x18, 0xf3040000, "REF",
	         "InfoRecords.a:428 field; product value addresses.tsv:15 (0xf3040000); answered "
	         "by the [PK-DEV] mac-io latch region, not an OpenPIC model");
	pk_forge("HWInfo+0x80 VIAIntVect", hw + 0x80, 0x00190002, "REF",
	         "addresses.tsv:39 product NKHWInfo +0x80 (src 0x19 = VIA/Cuda)");
	/* PK-1: ProductInfo (HWInfo+0x08 UniversalInfoTableBase). With the
	 * authentic identity, +0x1c bit 30 of the ROM's UniversalInfo record is SET
	 * and the reset path (0x5000ac0a..0x5000ad6c) MERGES that record into the
	 * RAM ProductInfo the Trampoline normally builds, at [HWInfo+0x08]. With
	 * +0x08 = 0 the merge writes low memory 0x10..0x64 (PK-1 run1 parked in the
	 * generic SysError spin 0x500047ae). The host authors the same shape the
	 * merge expects: a RAM copy of the ROM record (0x80 bytes) whose +0x00
	 * offset names a RAM copy of the AddrMap (the decoder base table, incl.
	 * its -0x28 flag words), both in the otherwise unused low part of the
	 * InfoRecord page. Class ROM-COPY: every word is the ROM's own (post-
	 * PatchROM) bytes except the one +0x00 link. NOT established: that the
	 * Trampoline's ProductInfo carries no further OF-derived fields. */
	{
		uint32 rec = 0;
		for (uint32 off = 0x14; off < 0x30000; off += 2)
			if (rom_be32(off) == 0x3fff0400u && (rom_be32(off - 0x14 + 0x58) >> 16) == 0x3035u) {
				rec = off - 0x14;
				break;
			}
		if (!rec) {
			fprintf(stderr, "[PK] REFUSED: authentic UniversalInfo record (sig 3fff0400, key 3035) "
			        "not found in the patched ROM\n");
			return false;
		}
		const uint32 pi = irp + 0x000, am_lo = irp + 0x100, am = am_lo + 0x28;
		const uint32 rom_am = rec + (uint32)(int32)rom_be32(rec);   /* record+[record] */
		for (uint32 i = 0; i < 0x80; i += 4)
			WriteMacInt32(pi + i, rom_be32(rec + i));
		for (uint32 i = 0; i < 0x128; i += 4)
			WriteMacInt32(am_lo + i, rom_be32(rom_am - 0x28 + i));
		pk_forge("ProductInfo+0x00 AddrMap link", pi, am - pi, "ROM-COPY",
		         "link to the RAM AddrMap copy (record+[record] in ROM)");
		fprintf(stderr, "[PK-FORGE] ROM-COPY ProductInfo %08x <- ROM UniversalInfo %08x (0x80 bytes); "
		        "AddrMap %08x <- ROM %08x (-0x28..+0x100)\n", pi, ROMBase + rec, am,
		        ROMBase + rom_am);
		/* PK-2 run4: ProductInfo+0x28 is the ExtValid1 machine-flags word the
		 * reset code publishes to $2408 (0x5000aeac/0x5000016e). The Trampoline
		 * builds it by OR-ing one bit per special device-tree node; its case 19
		 * (a {name='usb'} node) sets 0x04000000 (addresses.tsv:516). The product
		 * tree and QEMU's (0x0784886f) both carry it; the ROM's static record does
		 * not. Without it 0x5002b6c2 skips the ExpandMem+0x294 callback install,
		 * and the native keyboard init at 0x50225f90 calls a 68k proc at 0 (run4:
		 * SysError dsChkErr 5). Only this one Trampoline bit is authored: the PK
		 * models no other OF node, so every other ExtValid1 bit stays as the ROM
		 * record has it. */
		pk_forge("ProductInfo+0x28 ExtValid1 |= 0x04000000 (Trampoline 'usb' node)", pi + 0x28,
		         rom_be32(rec + 0x28) | 0x04000000u, "REF",
		         "Trampoline HandleSpecialNode case 19 (addresses.tsv:516); QEMU publishes 0x0784886f "
		         "(addresses.tsv:254); bit gates 0x5002b6c2 (addresses.tsv:256)");
		/* PK-9 run1: ProductInfo+0x24 (ExtValid0) is published to $DD4. The ROM
		 * record has 0xc001bf00: ADB-transport byte 0x00 and machine-variant bits
		 * 24-26 = 0. StartBoot's gate 0x50001132 then skips the Cuda/Egret init
		 * 0x50009bb0, whose 0x5000a166 is the ONLY installer of OS trap $A092
		 * (_EgretDispatch -> 0x500098ac, VERIFIED offline in v02.28). OSTable[$92]
		 * stays the moveq #12/_SysError stub, so the System's power-off call at
		 * Shut Down raised SysError 12 (dsCoreErr) and then ran wild (run1
		 * [PK-LOWMEM]: $AF0 0000 -> 000c via 0x00122b90; RAM dump OSTable[$92] =
		 * 00122b90). The product's Trampoline derives this word from the via-cuda
		 * ADB child it publishes: 0xc301bf06 (codex row 0x00102e80, "byte-identical
		 * to the known-good record"). newclassic serves Cuda through the Egret
		 * veneer and 0x9bfa send EMUL_OPs (PK-8), so the word describes a
		 * transport this machine answers. Not established: every other consumer
		 * of the variant bits (e.g. 0x50006f90, 0x5000a1a4) behaves as on the
		 * product. */
		pk_forge("ProductInfo+0x24 ExtValid0 = 0xc301bf06 (Trampoline via-cuda ADB merge)", pi + 0x24,
		         0xc301bf06u, "REF",
		         "Trampoline ExtValid0 with the ADB bus published (codex 0x00102e80); gates StartBoot "
		         "0x50001132 -> Cuda init 0x50009bb0 -> $A092 install 0x5000a166");
		pk_forge("HWInfo+0x08 UniversalInfoTableBase", hw + 0x08, pi, "HDR",
		         "InfoRecords.a:428 field; points at the host ProductInfo above");
	}
	/* ProcessorInfo body at KDP+0xf20 (len 0xa0): the nonzero reference words.
	 * NKPublic.a names only the record, not its fields, so these are REF-class.
	 * They are host constants (PVR 7400-class, 100 MHz clocks, 4 KiB pages,
	 * cache geometry), which the ROM itself later rewrites via sc 107-113. */
	static const uint32 procinfo[] = {
		0x000c0000, 0x05f5e100, 0x05f5b704, 0x017d6dc1, 0x00001000, 0x00008000, 0x00008000, 0x00200020,
		0x00000020, 0x00200020, 0x00200020, 0x00080008, 0x00800002, 0x00100000, 0x00100000, 0x00010040,
		0x00400002, 0x00020000, 0x0000001f, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
		0x05f5e100, 0x05f5b704, 0x017d6dc1,
	};
	for (size_t i = 0; i < sizeof(procinfo) / sizeof(procinfo[0]); i++) {
		if (!procinfo[i]) continue;
		char field[64];
		snprintf(field, sizeof field, "KDP+0x%03x ProcessorInfo+0x%02x", (unsigned)(0xf20 + 4 * i),
		         (unsigned)(4 * i));
		pk_forge(field, kdp + 0xf20 + 4 * i, procinfo[i], "REF",
		         "step-0 reference KDP+0xf20..0xf8b (ProcessorInfo body)");
	}

	/* --- ECB = EDP+ECBOffset: the four ContextBlock cells InitEmulator primes
	 * (EmulatorPublic.a ContextBlock; reference e8b0 rows EDP+0x15c/0x184/0x194/
	 * 0x19c). The emulator's own init then rewrites +0x84 to its reset
	 * continuation (0x6806e964) before its first KCall. --- */
	pk_forge("ECB+0x5c LA_EmulatorKernelTrapTable", ecb + 0x5c, trap_table, "HDR",
	         "EmulatorPublic.a ContextBlock+0x5c (ref EDP+0x15c=6806e8c0); the brief's "
	         "'ECB+0x15c' is this cell, EDP+0x15c");
	pk_forge("ECB+0x84 LA_EmulatorEntry (FaultSrcPC)", ecb + 0x84,
	         PK_LA_EMULATOR_CODE + PK_ENTRY_OFFSET, "HDR",
	         "EmulatorPublic.a ContextBlock+0x84 = ConfigInfo LA_EmulatorCode+EmulatorEntryOffset "
	         "(ref EDP+0x184=6806e8b0)");
	pk_forge("ECB+0x94 LA_EmulatorData (FaultSrcR3)", ecb + 0x94, edp, "HDR",
	         "EmulatorPublic.a ContextBlock+0x94 (ref EDP+0x194=68fff000)");
	pk_forge("ECB+0x9c LA_DispatchTable (FaultSrcR4)", ecb + 0x9c, PK_LA_DISPATCH_TABLE, "HDR",
	         "EmulatorPublic.a ContextBlock+0x9c (ref EDP+0x19c=68080000)");

	/* --- 68k low memory. ConfigInfo+0xb0 MacLowMemInitOffset names one pair at
	 * +0xff4: (4, ffc0002a), the reset PC at the ROM's physical base 0xffc00000.
	 * The product boot's host seeds [0]=00100000 and [4]=5000002a (reference
	 * boot.log:595, [HEAVY-68K] re-seed), i.e. the same reset offset rebased to
	 * where SheepShaver maps the ROM. newclassic uses those two reference
	 * values. Plain terms: the emulator's first 68k fetch is `[4]`. --- */
	const uint32 lm_addr = rom_be32(0x30dff4), lm_val = rom_be32(0x30dff8);
	if (lm_addr != 4 || (lm_val & 0xfff00000u) != 0xffc00000u) {
		fprintf(stderr, "[PK] REFUSED: MacLowMemInit pair (%08x,%08x) is not (4, ffc0xxxx)\n",
		        lm_addr, lm_val);
		return false;
	}
	pk_forge("LOWMEM[0] 68k initial SSP", 0x0, 0x00100000, "REF",
	         "step-0 reference LOWMEM+0x000 at e964 (product host [HEAVY-68K] seed); "
	         "ConfigInfo MacLowMemInit names no [0]");
	pk_forge("LOWMEM[4] 68k reset PC", 0x4, ROMBase + (lm_val - 0xffc00000u), "REF",
	         "ConfigInfo+0xff4 MacLowMemInit (4,ffc0002a) rebased 0xffc00000->ROMBase; equals "
	         "step-0 reference LOWMEM+0x004 5000002a");

	/* PK-3 run2: the Cuda transaction primitive (decoded 0x9bfa, the $A092
	 * EgretDispatch send path: a0 = Cuda packet) polls VIA1 TREQ with no
	 * timeout; newclassic has no VIA/Cuda model (the mac-io latch). It is
	 * answered the way SheepShaver's classic egret_dat patch answers the Egret
	 * veneer (rom_patches.cpp: `moveq #0,d0; rts`): every request returns noErr
	 * with no transfer. That classic pattern does not match v02.28's layout
	 * (the primitive sits below its 0xa000 search window), so this is the same
	 * answer at the retail entry. Byte-checked; NOT established: that no caller
	 * waits for a completion routine (a later spin would name it). */
	{
		static const uint8 want[8] = { 0x61, 0x00, 0x00, 0xe6, 0x66, 0x00, 0x00, 0xde };
		if (!memcmp(ROMBaseHost + 0x9bfa, want, 8)) {
			/* PK-8 run4: the guest's Shut Down sent nothing through the $A092 veneer, so
			 * its POWERDOWN reaches this primitive directly. Same noErr answer, now via
			 * the OP_POWEROFF EMUL_OP (told apart by PC, emul_op.cpp) so the packet is
			 * receipted and a PSEUDO/POWERDOWN becomes the host power-off intent. */
			ROMBaseHost[0x9bfa] = M68K_EMUL_OP_POWEROFF >> 8;
			ROMBaseHost[0x9bfb] = M68K_EMUL_OP_POWEROFF & 0xff;
			ROMBaseHost[0x9bfc] = 0x4e; ROMBaseHost[0x9bfd] = 0x75;   /* rts */
			g_pk_cuda_send = ROMBase + 0x9bfa;
			fprintf(stderr, "[PK-DEV] Cuda send primitive @%08x -> EMUL_OP; rts (classic egret_dat "
			        "answer: noErr, no transfer; PSEUDO/POWERDOWN -> host power-off intent)\n", ROMBase + 0x9bfa);
		} else
			fprintf(stderr, "[PK-DEV] Cuda send primitive @%08x NOT patched (bytes differ)\n", ROMBase + 0x9bfa);
	}
	/* PK-4 run6: PRAM byte read/write glue (decoded 0x76bc / 0x76d4: d1 = PRAM
	 * address, read returns the byte in d1, write takes it in d2, both return
	 * via jmp (a3); S-A PATCH-MAP row 2). Behind it the ROM talks to Cuda, which
	 * newclassic answers with noErr and NO data (above), so _GetOSDefault fed
	 * the boot-device loop (0x5000367c) a garbage startup delay and the loop
	 * never took its fallback. Served from the host XPRAM image with
	 * SheepShaver's own OP_XPRAM2/OP_XPRAM3 (the classic nvram2/nvram3 patch
	 * bodies, whose patterns do not match v02.28). Byte-checked. */
	{
		static const uint8 rd[8] = { 0x2f, 0x00, 0x02, 0x81, 0x00, 0x00, 0x00, 0xff };
		static const uint8 wr[8] = { 0x2f, 0x00, 0x02, 0x82, 0x00, 0x00, 0x00, 0xff };
		if (!memcmp(ROMBaseHost + 0x76bc, rd, 8) && !memcmp(ROMBaseHost + 0x76d4, wr, 8)) {
			uint16 *wp = (uint16 *)(ROMBaseHost + 0x76bc);
			wp[0] = htons(M68K_EMUL_OP_XPRAM2); wp[1] = htons(0x4ed3);   /* jmp (a3) */
			wp = (uint16 *)(ROMBaseHost + 0x76d4);
			wp[0] = htons(M68K_EMUL_OP_XPRAM3); wp[1] = htons(0x4ed3);
			fprintf(stderr, "[PK-DEV] PRAM byte glue @%08x/@%08x -> EMUL_OP XPRAM2/XPRAM3 (host XPRAM "
			        "image; S-A row 2)\n", ROMBase + 0x76bc, ROMBase + 0x76d4);
		} else
			fprintf(stderr, "[PK-DEV] PRAM byte glue NOT patched (bytes differ)\n");
	}
	/* PK-3: the boot-disk .Disk seam (D's #2849 seam; the sealed path that calls
	 * it on newworld is bypassed on newclassic). Runs after PatchROM so no
	 * legacy patch rewrites the call site; no-op unless NS_II_BOOT_DISK_HLE=1. */
	NsIiBootDiskPatchSeam();
	/* Host Execute68k (the seam's nested 68k traps) loads the emulator's r29/r30
	 * from [KDP+0x1074]/[KDP+0x1078]; the live NK publishes LA_DispatchTable and
	 * LA_EmulatorCode there (sheepshaver_glue.cpp execute_68k notes). PK-1 run9's
	 * PatchNameRegistry hang was exactly these two cells being 0. */
	pk_forge("KDP+0x1074 Execute68k opcode table (LA_DispatchTable)", kdp + 0x1074, PK_LA_DISPATCH_TABLE,
	         "HDR", "ConfigInfo+0xa8; the NK's live value read by execute_68k gpr(29)");
	pk_forge("KDP+0x1078 Execute68k emulator base (LA_EmulatorCode)", kdp + 0x1078, PK_LA_EMULATOR_CODE,
	         "HDR", "ConfigInfo+0xac; the NK's live value read by execute_68k gpr(30)");
	/* PK-3 F2: the packed device tree (HWInfo+0x04). */
	if (!PkBuildDeviceTree(irp + 0xf00, pk_forge))
		return false;
	fprintf(stderr, "[PK] kdp=%08x edp=%08x ecb=%08x built (%u words authored; "
	        "HDR/REF/REASON tags above)\n", kdp, edp, ecb, g_pk_forges);
	return true;
}

uint32 PkPrepareArena(void)
{
	if (!MachineProfileIsNewClassic())
		return 0;
	/* The emulator's code addresses itself through LA_EmulatorCode (it derives
	 * r30 from its own LR, 0x36e924) and its 512 KiB opcode table through
	 * LA_DispatchTable, so it must run where ConfigInfo says: the arena, holding
	 * decoded ROM 0x300000..0x400000 (the product's DBAT1 0x68000000 -> phys
	 * 0x00f00000 copy). The copy is taken AFTER PatchROM so the 68k-side EMUL_OP
	 * dispatch entries at decoded 0x380000+ are present. It is a plain RW host
	 * mapping; the NK bytes at +0x10000..+0x29b40 come along but are never
	 * entered, which the [PK] NK-entered tripwire in PkBlockHook checks. */
	if (vm_acquire_fixed(Mac2HostAddr(PK_ARENA_BASE), PK_ARENA_SIZE) < 0) {
		fprintf(stderr, "[PK] FATAL: cannot map arena [%08x..%08x)\n", PK_ARENA_BASE,
		        PK_ARENA_BASE + PK_ARENA_SIZE);
		return 0;
	}
	memcpy(Mac2HostAddr(PK_ARENA_BASE), ROMBaseHost + PK_ARENA_ROM_OFFSET, PK_ARENA_SIZE);
	g_pk_arena_mapped = true;
	const uint32 entry = PK_LA_EMULATOR_CODE + PK_ENTRY_OFFSET;
	fprintf(stderr, "[PK] arena [%08x..%08x) <- decoded ROM [%06x..%06x); entry word %08x, "
	        "trap table slot0 %08x\n", PK_ARENA_BASE, PK_ARENA_BASE + PK_ARENA_SIZE,
	        PK_ARENA_ROM_OFFSET, PK_ARENA_ROM_OFFSET + PK_ARENA_SIZE, ReadMacInt32(entry),
	        ReadMacInt32(PK_LA_EMULATOR_CODE + PK_TRAP_TABLE_OFFSET));
	g_pk_t0 = pk_now();
	atexit(pk_trail_atexit);
	fprintf(stderr, "[PK] dispatch pc=%08x r3=%08x r4=%08x (cold entry, NK never entered)\n",
	        entry, PK_LA_EMULATOR_DATA, PK_LA_DISPATCH_TABLE);
	fflush(stderr);
	return entry;
}

void PkColdEntryGprs(uint32 gpr[32])
{
	/* Step-0 reference, stage e8b0-cold-entry: r3=68fff000, r4=68080000,
	 * r5=01182000 (the NK's Trampoline source page, never read by the emulator
	 * init), all others 0. The emulator computes r1 = r3+0x1000 and r31 = r3
	 * itself (0x36e8b0, 0x36e914), so r1/r31 are 0 on entry, as in the reference. */
	memset(gpr, 0, 32 * sizeof(uint32));
	gpr[3] = PK_LA_EMULATOR_DATA;
	gpr[4] = PK_LA_DISPATCH_TABLE;
}

/* ==========================================================================
 *  PK-1 host kernel: KCall slots 0/1/3/4/8 and the `sc` surface reached
 *  before T1 on the product boot (spikes/PK-1/oracle-ref2, events #1..#6818).
 *
 *  Semantics are those the live v02.28 NK showed at its call boundary in the
 *  NS_PK_KTRACE trace of the product boot (register and KDP/ECB word changes
 *  per call), plus Apple's Multiprocessing.h contracts for each MP call. The
 *  two-context (system/alternate) state machine is the one Apple's own Classic
 *  PseudoKernel implements (XNU PseudoKernel.c / atomic_switch.s, APSL). See
 *  the licensing note at the top of this file.
 *
 *  Deliberate limits (plain terms: what this kernel does NOT do yet):
 *   - ONE schedulable task, the blue task. MPCreateTask records a task and
 *     MPStartTask marks it started, but no MP task ever runs. A blue wait that
 *     would block returns kMPBlueBlockingErr exactly as the real NK does for
 *     blue; a non-blue wait cannot happen because no other task runs.
 *   - No interrupts are posted by the kernel itself (the paravirtual tick
 *     thread still posts the 68k level through [KDP+0x67c]/[KDP+0x674]).
 *   - V=P, no VM, no page lists, no address spaces beyond one area.
 *   - AltiVec state (v0-v31, vscr, vrsave) is saved on the host across CB and
 *     MP task switches unless NS_PK_VEC_SAVE=0 (no lazy MSR[VEC] fault traps).
 *   Any call outside the implemented set prints [PK] UNIMPLEMENTED and halts.
 * ========================================================================== */
extern "C" uint64_t pk_guest_tb(void);   /* ppc-execute.cpp */
extern "C" void ns_ui_auth_owner_poll(void);   /* ppc-cpu.cpp, PK-8 */

enum { PK_ECB = PK_LA_EMULATOR_DATA + PK_ECB_OFFSET };
enum PkCtx { PK_CTX_SYSTEM = 0, PK_CTX_ALT = 1 };
static PkCtx  g_pk_ctx = PK_CTX_SYSTEM;
static uint32 g_pk_cur_cb = PK_ECB;
static uint64 g_pk_ctx_switches = 0;

/* MP error codes (Apple MacErrors.h) used by the kernel return paths. */
enum {
	kMPBlueBlockingErr = -29293, kMPDeletedErr = -29295, kMPTimeoutErr = -29296,
	kMPInsufficientResourcesErr = -29298, kMPInvalidIDErr = -29299, kParamErr = -50
};
/* Object classes. The numbers are guest-visible: MPGetNextID (sel 37) and the
 * owned-ID walk (sel 116) take the class from the caller, and these are Apple's
 * public MPOpaqueIDClass values (Multiprocessing.h: kOpaqueProcessID = 1 ...
 * kOpaqueNotificationID = 12); oracle-ref3 shows MPLibrary walking class 11. */
enum { IDC_PROCESS = 1, IDC_TASK = 2, IDC_TIMER = 3, IDC_QUEUE = 4, IDC_SEMAPHORE = 5,
       IDC_CRITREGION = 6, IDC_ADDRSPACE = 8, IDC_EVENT = 9, IDC_AREA = 11, IDC_NOTIFY = 12 };

struct PkMsg { uint32 w1, w2, w3; };
/* One kernel object. Field meaning per class (plain fields, not the NK's
 * opaque layouts; only the behaviour visible at the sc boundary is kept):
 *   EVENT:     a = pending flags, b = SWI word (0x10 | level, MPCall 54)
 *   SEMAPHORE: a = max, b = value
 *   CRITREGION:a = depth, b = owner task, c = owner key
 *   QUEUE:     q = messages, e = reserve
 *   TIMER:     tq/tm1..3 queue target + message, tsem, tev/tflags; deadline;
 *              keep = MPArmTimer kMPPreserveTimerIDMask; ttime = last armed time
 *   TASK:      d = label (set by MPCall 63, returned by sc -2 and MPCurrentTaskID r4)
 *   PROCESS:   b = flags (0x2 = terminated by MPCall 5)                        */
struct PkObj {
	int cls;
	uint32 owner;          /* PK-11: owning process (the creating task's ProcessID, REF) */
	uint32 a, b, c, d, e;
	uint32 tq, tm1, tm2, tm3, tsem, tev, tflags;
	bool keep;
	uint64 deadline, ttime;
	std::deque<PkMsg> q;
};
static std::map<uint32, PkObj> g_pk_objs;
/* REF (PK-2): the product's first ID-returning call (oracle-ref2 #15, sc 25)
 * returns index 0x1a, and each MPCreateTask consumes two indices (the task and
 * its page-fault semaphore, oracle #62..#64). Matching both keeps every later ID
 * equal to the product's, so the two traces diff by value. */
static uint32 g_pk_next_index = 0x1a;
enum { PK_BLUE_TASK = 0x00050001u, PK_PROCESS = 0x00000001u, PK_RAM_AREA = 0x000a0001u };
static bool g_pk_objs_ready = false;
static uint64 g_pk_mp_counts[256];
static uint64 g_pk_blue_blocking = 0, g_pk_timer_fires = 0;

/* ---- PK-2 item 3: tasks. Blue is task PK_BLUE_TASK and never blocks on an MP
 * wait (kMPBlueBlockingErr, as the NK does); it is suspended only inside
 * MPDelayUntilSys/MPYieldWithHint. MP tasks are host-scheduled coroutines on the
 * one CPU thread: a task runs until it blocks (a wait with a timeout), yields, or
 * delays; then the next READY task runs, else blue resumes. No preemption timer
 * (a task that spins without a kernel call starves blue: reasoning-only limit,
 * reported). AltiVec state (v0-v31, vscr, vrsave) is saved/restored across both
 * MP task switches and ContextBlock switches unless NS_PK_VEC_SAVE=0. ---- */
enum PkTaskState { PK_T_CREATED = 0, PK_T_READY, PK_T_BLOCKED, PK_T_RUNNING, PK_T_DELAYED };
struct PkTask {
	uint32 id;
	PkTaskState state;
	uint32 gpr[32];
	uint64 fpr[32];
	uint32 cr, xer, lr, ctr, pc, msr, fpscr;
	PkVecState vec;
	int wait_cls;          /* IDC_* the task waits on, 0 = none */
	uint32 wait_id;
	uint64 wait_deadline;  /* 0 = forever */
	uint32 code, toc, r12, lr0;
	uint32 term_q;         /* PK-8: MPCall 7 r4, the queue the NK posts this task's end to */
	uint64 runs;
};
static std::map<uint32, PkTask> g_pk_tasks;
static uint32 g_pk_cur = PK_BLUE_TASK;          /* task whose registers are live */
static PkTask g_pk_blue;                        /* blue's registers while an MP task runs */
static bool   g_pk_blue_suspended = false;
static uint64 g_pk_blue_deadline = 0;           /* MPDelayUntilSys deadline (TB) */
static int64  g_pk_blue_spinning = 0;           /* ID blue's last refused wait named; -1 = it became available */
static uint64 g_pk_task_switches = 0, g_pk_mp_task_runs = 0;
static uint32 g_pk_rr_last = 0;

/* #2851: host-side AltiVec save area keyed by ContextBlock guest address
 * (implementation and bounds documented in pk_vec_state.h). */
static_assert(sizeof(((powerpc_registers *)0)->vr) == sizeof(((PkVecState *)0)->vr),
              "PkVecState::vr size must match powerpc_registers::vr");
static PkCbVecStore g_pk_cb_vec;
static std::set<uint32> g_pk_cb_vec_keys;
static PkVecStats   g_pk_vec_stats = {};
static int          g_pk_vec_save_on = -1;

static bool pk_vec_save_enabled(void)
{
	if (g_pk_vec_save_on < 0) {
		g_pk_vec_save_on = pk_vec_save_env_enabled(getenv("NS_PK_VEC_SAVE")) ? 1 : 0;
		fprintf(stderr, "[PK-DEV] AltiVec context save/restore: %s\n",
		        g_pk_vec_save_on ? "ON (v0-v31, vscr, vrsave across CB & MP switches)"
		                         : "off (NS_PK_VEC_SAVE=0)");
	}
	return g_pk_vec_save_on > 0;
}

/* ---- PK-2 item 2: software-interrupt (SWI) posting. ---- */
static uint32 g_pk_mcr = 0;                     /* pending interrupt CR bits to OR into blue's system CR */
static uint64 g_pk_swi_posted = 0, g_pk_swi_acked = 0, g_pk_mcr_delivered = 0;
static bool   g_pk_first_ack = false;

static void pk_objs_init(void)
{
	if (g_pk_objs_ready) return;
	g_pk_objs_ready = true;
	/* The NK creates these before the emulator runs; their IDs are REF (the
	 * oracle passes 00000001 as the process to MPCreateTask, 00050001 is
	 * MPCurrentTaskID's answer, 000a0001 is MPGetAreaFromAddress's area). */
	PkObj p = {}; p.cls = IDC_PROCESS; p.owner = PK_PROCESS; g_pk_objs[PK_PROCESS] = p;
	PkObj t = {}; t.cls = IDC_TASK; t.a = PK_PROCESS; t.e = 1; g_pk_objs[PK_BLUE_TASK] = t;
	PkObj ar = {}; ar.cls = IDC_AREA; ar.owner = PK_PROCESS; g_pk_objs[PK_RAM_AREA] = ar;
	PkObj pq = {}; pq.cls = IDC_QUEUE; pq.owner = PK_PROCESS; g_pk_objs[0x00040001u] = pq;   /* pageQueueID */
	fprintf(stderr, "[PK-FORGE] object table: process %08x, blue task %08x, RAM area %08x, next "
	        "index 0x%x, MPCreateTask uses 2 indices (class REF: oracle-ref2 IDs)\n", PK_PROCESS,
	        PK_BLUE_TASK, PK_RAM_AREA, g_pk_next_index);
}
/* #2851 PK-11: process ownership. Behaviour (REF: product trace, PK-11): every object records the
 * creating task's ProcessID; blue's ProcessID is whatever MPSetBlueProcessID
 * (sc 99) last set, and the owned-ID walk (sc 116) returns only objects
 * whose owner matches (the blue task itself counts as owned by blue's current
 * process). WHY (plain): the PK used to say every object belonged to every
 * process, so when an application's MP process was torn down after READY (g1d,
 * g1f) the System terminated every MP task and deleted every semaphore, the Time
 * Manager's NK timer stopped firing at that moment (g1f: timer_fires frozen at
 * 4312 from 61.6 s) and the Finder waited for ever on a thread that a Time
 * Manager task should have woken. */
static uint32 g_pk_blue_pid = PK_PROCESS;
static uint32 pk_cur_process(void)
{
	if (g_pk_cur == PK_BLUE_TASK) return g_pk_blue_pid;
	std::map<uint32, PkObj>::const_iterator it = g_pk_objs.find(g_pk_cur);
	return it != g_pk_objs.end() ? it->second.a : PK_PROCESS;
}
static uint32 pk_make_id(int cls)
{
	PkObj o = {}; o.cls = cls; o.owner = pk_cur_process();
	const uint32 id = (g_pk_next_index++ << 16) | 1u;
	g_pk_objs[id] = o;
	return id;
}
static PkObj *pk_lookup(uint32 id, int cls)
{
	std::map<uint32, PkObj>::iterator it = g_pk_objs.find(id);
	return (it == g_pk_objs.end() || it->second.cls != cls) ? NULL : &it->second;
}

static void pk_set_cr0(powerpc_registers *r, int32 v)
{
	uint32 f = v < 0 ? 8u : v > 0 ? 4u : 2u;
	if (r->xer.get_so()) f |= 1u;
	r->cr.set((r->cr.get() & 0x0fffffffu) | (f << 28));
}

static void pk_save_cb(uint32 cb, const powerpc_registers *r, uint32 resume_pc)
{
	for (int n = 0; n < 32; n++)
		WriteMacInt32(cb + 0x104 + 8 * n, r->gpr[n]);
	for (int n = 0; n < 32; n++) {
		WriteMacInt32(cb + 0x200 + 8 * n, (uint32)(r->fpr[n].j >> 32));
		WriteMacInt32(cb + 0x204 + 8 * n, (uint32)r->fpr[n].j);
	}
	WriteMacInt32(cb + 0xa4, r->msr);
	WriteMacInt32(cb + 0xd4, r->xer.get());
	WriteMacInt32(cb + 0xdc, r->cr.get());
	WriteMacInt32(cb + 0xec, r->lr);
	WriteMacInt32(cb + 0xf4, r->ctr);
	WriteMacInt32(cb + 0xfc, resume_pc);
	if (pk_vec_save_enabled()) {
		g_pk_cb_vec.save(cb, PK_ECB, g_pk_cur_cb, r->vr, r->vscr.get(), r->vrsave, &g_pk_vec_stats);
		g_pk_cb_vec_keys.insert(cb);
	}
}
static void pk_load_cb(uint32 cb, powerpc_registers *r)
{
	for (int n = 0; n < 32; n++)
		r->gpr[n] = ReadMacInt32(cb + 0x104 + 8 * n);
	for (int n = 0; n < 32; n++)
		r->fpr[n].j = ((uint64)ReadMacInt32(cb + 0x200 + 8 * n) << 32) | ReadMacInt32(cb + 0x204 + 8 * n);
	r->xer.set(ReadMacInt32(cb + 0xd4));
	r->cr.set(ReadMacInt32(cb + 0xdc));
	r->lr = ReadMacInt32(cb + 0xec);
	r->ctr = ReadMacInt32(cb + 0xf4);
	r->pc = ReadMacInt32(cb + 0xfc);
	if (pk_vec_save_enabled()) {
		uint32_t vscr = 0, vrsave = 0;
		g_pk_cb_vec.load(cb, r->vr, &vscr, &vrsave, &g_pk_vec_stats);
		r->vscr.set(vscr);
		r->vrsave = vrsave;
	}
}

static void pk_task_save(PkTask &t, const powerpc_registers *r, uint32 pc)
{
	memcpy(t.gpr, r->gpr, sizeof t.gpr);
	for (int n = 0; n < 32; n++) t.fpr[n] = r->fpr[n].j;
	t.cr = r->cr.get(); t.xer = r->xer.get(); t.lr = r->lr; t.ctr = r->ctr; t.pc = pc;
	t.msr = r->msr; t.fpscr = r->fpscr;
	if (pk_vec_save_enabled()) {
		pk_vec_capture_raw(t.vec, r->vr, r->vscr.get(), r->vrsave, &g_pk_vec_stats);
		g_pk_vec_stats.task_saves++;
	}
}
static void pk_task_load(const PkTask &t, powerpc_registers *r)
{
	memcpy(r->gpr, t.gpr, sizeof t.gpr);
	for (int n = 0; n < 32; n++) r->fpr[n].j = t.fpr[n];
	r->cr.set(t.cr); r->xer.set(t.xer); r->lr = t.lr; r->ctr = t.ctr; r->pc = t.pc;
	r->msr = t.msr; r->fpscr = t.fpscr;
	if (pk_vec_save_enabled()) {
		uint32_t vscr = 0, vrsave = 0;
		pk_vec_restore_raw(t.vec, r->vr, &vscr, &vrsave);
		r->vscr.set(vscr);
		r->vrsave = vrsave;
		g_pk_vec_stats.task_restores++;
	}
}

/* Duration (Multiprocessing.h): 0x7fffffff forever, > 0 milliseconds, < 0
 * -microseconds. Returns an absolute TB deadline, 0 for forever. */
static uint64 pk_duration_deadline(uint32 dur)
{
	if (dur == 0x7fffffffu) return 0;
	const int32 d = (int32)dur;
	const uint64 tps = TimebaseSpeed > 0 ? (uint64)TimebaseSpeed : 25000000ull;
	const uint64 ticks = d >= 0 ? (uint64)d * tps / 1000ull : (uint64)(-(int64)d) * tps / 1000000ull;
	return pk_guest_tb() + (ticks ? ticks : 1);
}

/* Blue never blocks: a wait it cannot satisfy returns kMPBlueBlockingErr and
 * blue polls (MPDelayUntilSys). When the object it named becomes available,
 * its next delay returns at once (see sel 55). */
static void pk_unblock_blue(uint32 id)
{
	if (g_pk_blue_spinning != 0 && (uint32)g_pk_blue_spinning == id)
		g_pk_blue_spinning = -1;
}

/* Wake the first MP task blocked on (cls, id) with the given result words. */
static PkTask *pk_first_waiter(int cls, uint32 id)
{
	for (std::map<uint32, PkTask>::iterator it = g_pk_tasks.begin(); it != g_pk_tasks.end(); ++it)
		if (it->second.state == PK_T_BLOCKED && it->second.wait_cls == cls && it->second.wait_id == id)
			return &it->second;
	return NULL;
}
static void pk_ready(PkTask *t, uint32 r3)
{
	t->gpr[3] = r3; t->state = PK_T_READY; t->wait_cls = 0; t->wait_id = 0; t->wait_deadline = 0;
}

static void pk_queue_notify(uint32 qid, PkObj *q, const PkMsg &m)
{
	pk_unblock_blue(qid);
	if (PkTask *t = pk_first_waiter(IDC_QUEUE, qid)) {
		t->gpr[4] = m.w1; t->gpr[5] = m.w2; t->gpr[6] = m.w3;
		pk_ready(t, 0);
		return;
	}
	q->q.push_back(m);
}
static void pk_sem_signal(uint32 sid, PkObj *s)
{
	pk_unblock_blue(sid);
	if (PkTask *t = pk_first_waiter(IDC_SEMAPHORE, sid)) { pk_ready(t, 0); return; }
	if (s->b < s->a) s->b++;
}

/* An SWI-flagged event group (MPSetSWIEvent) posts a 68k software interrupt to
 * blue. With ECB+0xc8 (the emulator's SWI table offset in the EDP)
 * zero the ECB+0xd0 cell takes the group ID; otherwise the per-level EDP table
 * takes it and ECB+0xd0 the highest posted level. Then blue's posted-CR mask
 * PostIntMask & ClearIntMask is queued (delivered at the next return to the
 * emulator in system context). Behaviour as observed in the live-NK trace
 * (oracle-ref2 #6981: ECB+0xd0 1 -> 0 at the 68k's MPWaitForEvent). */
static void pk_post_swi(uint32 evid, PkObj *e)
{
	const uint32 ecb = PK_LA_EMULATOR_DATA + PK_ECB_OFFSET;
	const uint32 off = ReadMacInt32(ecb + 0xc8);
	const uint32 level = e->b & 0xf;
	if (off == 0) {
		if (ReadMacInt32(ecb + 0xd0) != 0) return;
		WriteMacInt32(ecb + 0xd0, evid);
	} else {
		const uint32 tbl = PK_LA_EMULATOR_DATA + off;
		if (ReadMacInt32(tbl + 4 * level) != 0) return;
		WriteMacInt32(tbl + 4 * level, evid);
		uint32 hi = 7;
		while (hi > 0 && ReadMacInt32(tbl + 4 * hi) == 0) hi--;
		if (level < hi) return;
		WriteMacInt32(ecb + 0xd0, level);
	}
	g_pk_mcr |= ReadMacInt32(PK_LA_KERNEL_DATA + 0x674) & ReadMacInt32(PK_LA_KERNEL_DATA + 0x678);
	g_pk_swi_posted++;
	if (g_pk_swi_posted <= 4)
		fprintf(stderr, "[PK-IRQ] post swi #%llu event=%08x level=%u ecb_c8=%08x ecb_d0=%08x mcr=%08x "
		        "t=%.3fs\n", (unsigned long long)g_pk_swi_posted, evid, level, off,
		        ReadMacInt32(ecb + 0xd0), g_pk_mcr, pk_now() - g_pk_t0);
}
static void pk_set_event(uint32 evid, PkObj *e, uint32 flags)
{
	e->a |= flags;
	pk_unblock_blue(evid);
	if (PkTask *t = pk_first_waiter(IDC_EVENT, evid)) {
		t->gpr[4] = e->a; e->a = 0;
		pk_ready(t, 0);
	}
	if (e->b & 0x10)
		pk_post_swi(evid, e);
}

/* Fire every armed timer whose deadline passed, and time out expired waits.
 * Polled at every kernel entry and from the host interrupt poll (~60 Hz), so a
 * timer fires up to one poll late (the NK fires from its DEC handler:
 * reasoning-only granularity limit, reported). */
/* #2851 PK-13: earliest armed deadline (TB) seen by the last full scan, lowered by every arming
 * site (pk_note_deadline). 0 = unknown, scan; UINT64_MAX = nothing armed.
 * WHY (technical): pk_timers_poll runs on every MPCall and every pk_schedule pass and walked the
 * whole object map (~430 entries, almost none timers) each time; PK-13's host profile put 7% of the
 * CPU thread's busy samples on that walk once the arena ran in the JIT. The early-out is exact: a
 * timer or task wait can only become due at a deadline some arming site wrote, and both arming sites
 * (MPArmTimer, pk_mp_block) lower this bound, so no due item is skipped. An early (stale) bound only
 * costs one extra scan. WHY (plain): stop re-reading every kernel object hundreds of thousands of
 * times a boot just to learn that no timer is due yet. */
static uint64 g_pk_next_due = 0;
static inline void pk_note_deadline(uint64 d)
{
	if (d && g_pk_next_due != 0 && d < g_pk_next_due)   /* 0 stays 0: the next poll scans anyway */
		g_pk_next_due = d;
}

static void pk_timers_poll(void)
{
	const uint64 now = pk_guest_tb();
	if (g_pk_next_due != 0 && now < g_pk_next_due)
		return;
	uint64 next_due = UINT64_MAX;
	for (std::map<uint32, PkObj>::iterator it = g_pk_objs.begin(); it != g_pk_objs.end();) {
		PkObj &t = it->second;
		const uint32 tid = it->first;
		if (t.cls == IDC_TIMER && t.deadline && now < t.deadline && t.deadline < next_due)
			next_due = t.deadline;
		if (t.cls != IDC_TIMER || !t.deadline || now < t.deadline) { ++it; continue; }
		t.deadline = 0;
		g_pk_timer_fires++;
		if (g_pk_timer_fires <= 8)
			fprintf(stderr, "[PK] timer %08x fired -> queue %08x sem %08x event %08x/%08x\n", tid,
			        t.tq, t.tsem, t.tev, t.tflags);
		const uint32 tq = t.tq, tsem = t.tsem, tev = t.tev, tfl = t.tflags;
		const PkMsg m = { t.tm1, t.tm2, t.tm3 };
		const bool keep = t.keep;
		if (PkObj *q = pk_lookup(tq, IDC_QUEUE)) pk_queue_notify(tq, q, m);
		if (PkObj *s = pk_lookup(tsem, IDC_SEMAPHORE)) pk_sem_signal(tsem, s);
		if (PkObj *e = pk_lookup(tev, IDC_EVENT)) pk_set_event(tev, e, tfl);
		/* map iterators stay valid across inserts; only this element may go */
		std::map<uint32, PkObj>::iterator cur = it++;
		if (!keep) g_pk_objs.erase(cur);
	}
	for (std::map<uint32, PkTask>::iterator it = g_pk_tasks.begin(); it != g_pk_tasks.end(); ++it) {
		PkTask &t = it->second;
		if (t.state == PK_T_BLOCKED && t.wait_deadline && now >= t.wait_deadline) pk_ready(&t, (uint32)kMPTimeoutErr);
		if (t.state == PK_T_DELAYED && now >= t.wait_deadline) pk_ready(&t, 0);
		if ((t.state == PK_T_BLOCKED || t.state == PK_T_DELAYED) && t.wait_deadline &&
		    t.wait_deadline < next_due)
			next_due = t.wait_deadline;
	}
	/* A timer the first loop fired may have been re-armed by nothing here (the notify helpers only
	 * wake), so next_due covers every armed deadline left after this scan. */
	g_pk_next_due = next_due;
}

/* OR the queued SWI CR bits into blue's live CR, only when blue's 68k
 * emulator context is the live one (the NK does it on resuming blue's system
 * context; PK-2 defers while blue runs native code: reasoning-only). */
static void pk_deliver_mcr(powerpc_registers *r)
{
	if (!g_pk_mcr || g_pk_cur != PK_BLUE_TASK || g_pk_ctx != PK_CTX_SYSTEM) return;
	r->cr.set(r->cr.get() | g_pk_mcr);
	g_pk_mcr = 0;
	g_pk_mcr_delivered++;
}

static bool pk_task_runnable(void)
{
	for (std::map<uint32, PkTask>::iterator it = g_pk_tasks.begin(); it != g_pk_tasks.end(); ++it)
		if (it->second.state == PK_T_READY) return true;
	return false;
}

/* ---- PK-10: the 60 Hz VBL rail (newclassic; NS_PK_VBL=0 opts out). ----
 * PK-9 runs 6-9 / PK-10 run1: with extensions on, AppleTalk startup's .MPP open
 * waits in OTNativeClientLib TSTREAM::WaitForSignal (MPDelayFor(16) loop) for a
 * signal the SCC LocalTalk driver ('SCC LocalTalk B v58.6.4') gives only after its
 * VBL task (VInstall, count 20) runs; newclassic ran no guest VBL tasks, so the
 * task sat in VBLQueue with its count untouched and the boot never left Starting
 * Up. The only ROM code that walks VBLQueue is the classic 60 Hz VIA body at
 * 0x5000bbd0 (Ticks++, VBL walk), which SheepShaver's via_int2 patch fronts with
 * EMUL_OP_IRQ at 0x5000bbc8. So: every 1/60.15 s of wall time the PK posts a 68k
 * hardware level 1 to blue (the [KDP+0x67c] IPL halfword plus PostIntMask CR
 * bits, as paravirtual HandleInterrupt does); the level-1 autovector chain's
 * dispatcher entry 0x5000ed08 is fronted by a
 * stub that calls 0x5000bbc8; OP_IRQ (PkVblIrqService) retires the posted level
 * and says whether a tick is due; then the ROM's own dispatcher runs unchanged
 * (PendingInts, then the interrupt-exit SIH/deferred-task pass). This is the
 * paravirtual VIA tick (REASON: the hardware 60 Hz source is not modelled), not
 * the product's VIA/OpenPIC path. Ticks owed while blue cannot take interrupts
 * coalesce into one (as a masked VIA does); the wall-clock Ticks writer stays as
 * a floor. It does NOT model other VIA sources, slot VBLs or the cursor task
 * beyond what the ROM body does. */
static int    g_pk_vbl_on = -1;                  /* PK-10 VBL rail state (see PkVblRailEnabled) */
static double g_pk_vbl_next = 0;
static bool   g_pk_vbl_due = false, g_pk_vbl_posted = false;
static uint64 g_pk_vbl_posts = 0, g_pk_vbl_served = 0, g_pk_vbl_irq = 0;
static int    g_pk_preempt_on = -1;              /* PK-10 alt-context preempt (pk_alt_preempt) */
static int    g_pk_preempt_poll = -1;            /* PK-11: also at the host poll (NS_PK_ALT_PREEMPT=delay: no) */
static bool   g_pk_preempt_site_poll = false;    /* receipt wording only */
static uint64 g_pk_poll_preempts = 0;
static uint64 g_pk_preempts = 0;
static bool pk_alt_preempt(powerpc_registers *r, uint32 resume_pc);
bool PkVblRailEnabled(void)
{
	if (g_pk_vbl_on < 0) {
		const char *e = getenv("NS_PK_VBL");
		g_pk_vbl_on = (MachineProfileIsNewClassic() && !(e && strcmp(e, "0") == 0)) ? 1 : 0;
	}
	return g_pk_vbl_on > 0;
}
/* Post 68k hardware level 1 via [KDP+0x67c] and PostIntMask CR bits
 * (shared by the VBL rail and New Classic Ethernet RX IRQ rail). */
static bool pk_post_level1_hw(void)
{
	const uint32 ipl = ReadMacInt32(PK_LA_KERNEL_DATA + 0x67c);
	if (!ipl) return false;
	if (ReadMacInt16(ipl) == 0) WriteMacInt16(ipl, 1);
	g_pk_mcr |= ReadMacInt32(PK_LA_KERNEL_DATA + 0x674);
	return true;
}
/* Post a VBL tick when one is due. Returns true when it posted. */
static bool pk_vbl_poll(void)
{
	if (!PkVblRailEnabled() || !g_pk_t0) return false;
	/* PK-10 run2: posting from t=0 hit StartBoot's VIA calibration, which owns
	 * [$64] (0x50000530) while it spins; the boot took the spurious vector and
	 * SysError 0x0b'd at 2.8 s. Arm only once the guest has acknowledged a
	 * level-1 software interrupt through its own dispatcher (FIRST-ACK), i.e.
	 * the OS's level-1 chain is installed. */
	if (!g_pk_first_ack) return false;
	const double now = pk_now();
	if (g_pk_vbl_next == 0)
		fprintf(stderr, "[PK-DEV] VBL rail armed at FIRST-ACK: posting 68k level 1 at 60.15 Hz t=%.3fs\n",
		        now - g_pk_t0);
	if (now < g_pk_vbl_next) return false;
	g_pk_vbl_next = (g_pk_vbl_next == 0 || now - g_pk_vbl_next > 0.1) ? now + 1.0 / 60.15
	                                                                   : g_pk_vbl_next + 1.0 / 60.15;
	g_pk_vbl_due = true;
	/* Hardware level, not a software one (PK-10 run3): ECB+0xd0 and the
	 * per-level table are the SWI cells, and a level there with no event made
	 * the guest's SWI handler (0x5000e4a0) call MPWaitForEvent(0) and raise
	 * SysError 13 (dsIrqErr). The hardware IPL is the halfword at [KDP+0x67c]
	 * (forge #9, EDP+0x70), taken through the [$64] autovector chain to
	 * 0x5000ed08, the cell paravirtual HandleInterrupt writes; PostIntMask
	 * makes the emulator look. OP_IRQ clears it (PkVblIrqService). */
	if (!pk_post_level1_hw()) return false;
	g_pk_vbl_posted = true;
	g_pk_vbl_posts++;
	return true;
}
/* #3739: post 68k hardware level-1 when INTFLAG_ETHER is pending, armed only
 * after FIRST-ACK so early boot calibration on [$64] is never interrupted. */
static bool pk_ether_poll(void)
{
	if (!PkEthernetEnabled() || !g_pk_t0 || !g_pk_first_ack) return false;
	if (!(InterruptFlags & INTFLAG_ETHER)) return false;
	if (!pk_post_level1_hw()) return false;
	static bool once = false;
	if (!once) {
		once = true;
		fprintf(stderr, "[PK-DEV] Ether IRQ rail armed: posting 68k level 1 on INTFLAG_ETHER t=%.3fs\n",
		        pk_now() - g_pk_t0);
	}
	return true;
}
uint32 PkVblIrqService(void)
{
	g_pk_vbl_irq++;
	/* Clear the hardware IPL as classic OP_IRQ does ("Clear interrupt"); the
	 * only hardware poster on newclassic is this rail. */
	if (const uint32 ipl = ReadMacInt32(PK_LA_KERNEL_DATA + 0x67c)) WriteMacInt16(ipl, 0);
	g_pk_vbl_posted = false;
	if (!g_pk_vbl_due) return 0;
	g_pk_vbl_due = false;
	g_pk_vbl_served++;
	if (g_pk_vbl_served == 1 || g_pk_vbl_served == 600)
		fprintf(stderr, "[PK-DEV] VBL rail: tick #%llu served at 68k level 1 (posts=%llu level-1 entries=%llu) "
		        "VBLQueue head=%08x Ticks=%u t=%.3fs\n", (unsigned long long)g_pk_vbl_served,
		        (unsigned long long)g_pk_vbl_posts, (unsigned long long)g_pk_vbl_irq, ReadMacInt32(0x162),
		        ReadMacInt32(0x16a), pk_now() - g_pk_t0);
	return 1;
}

/* #2851: the cursor task on the VBL rail. WHY (technical): Mac OS moves the
 * cursor only in JCrsrTask ($08EE, the ROM routine at 0x50008992 on v02.28),
 * which reads and clears CrsrNew ($08CE) and carries the Cursor Device
 * Manager's position (CursorInfo.where, what the ADB mouse handler and the HLE
 * CursorDeviceDispatch MoveTo write) into MTemp/RawMouse/Mouse ($0828/$082C/
 * $0830). On a PCI Mac the display's VBL interrupt calls it: VideoServicesLib's
 * VSLDoInterruptService calls $08EE directly for the display whose VBL queue is
 * ScrnVBLPtr ($0D10). New Classic has no driver-ist, so the Sheep video ndrv
 * opens without interrupts (open_stage=14/complete-no-interrupts), no VSL
 * service exists, and the ROM 60 Hz body this rail runs (0x5000bbd4) walks
 * VBLQueue but never calls the cursor task. Measured 2026-11-08 (v02.28, VM
 * off, ISO): VNC moves reached ADBInterrupt and MoveTo updated CursorInfo, but
 * MTemp/RawMouse/Mouse stayed at (15,15) with guestVSLDo calls=0; calling
 * $08EE here moved all three to the target within one tick.
 * In plain terms: without this the keyboard works but the pointer never moves
 * and every click lands at the top-left corner.
 * WHAT IT IS: a thin host service standing in for the absent display VBL
 * interrupt, run from OP_IRQ at the genuine 68k level-1 entry where the ADB
 * drain also runs, once per due 60 Hz tick.
 * LIMITS (deliberate): it runs only while no display driver owns a VBL
 * interrupt service (VideoDriverOwnsVBL), so a future New Classic display with
 * a real VSL service is not double-served; it does NOT run the display's slot
 * VBL queue (SlotVInstall tasks stay unserved, as before); and it calls only a
 * vector that points into guest RAM or ROM, so an uninitialised $08EE is never
 * entered. It does not establish pointer acceleration parity with the product
 * or that every application's tracking works. */
static uint64 g_pk_crsr_runs = 0, g_pk_crsr_settles = 0;
static void pk_cursor_task_run(void);
void PkVblCursorService(void)
{
	pk_cursor_task_run();
}
/* ADB settle hook (ADBSetPointerSettleHook, registered in PkRegisterDevices):
 * ADBInterrupt calls it when an absolute move and a button transition are
 * drained together, so the press is stamped with the new point. Same task, same
 * guards; it may run at task level from the idle-hook drain as well as at
 * level 1 -- the ROM cursor task takes its own CrsrBusy ($08CD) guard. */
static void pk_cursor_settle(void)
{
	g_pk_crsr_settles++;
	if (g_pk_crsr_settles == 1)
		fprintf(stderr, "[PK-DEV] cursor task: run before a button transition (move and press drained together)\n");
	pk_cursor_task_run();
}
static void pk_cursor_task_run(void)
{
	if (VideoDriverOwnsVBL()) {
		static bool rx = false;
		if (!rx) {
			rx = true;
			fprintf(stderr, "[PK-DEV] cursor task: display driver owns a VBL service; JCrsrTask left to it\n");
		}
		return;
	}
	const uint32 task = ReadMacInt32(0x8ee);
	const bool in_ram = task >= RAMBase && task - RAMBase < RAMSize;
	const bool in_rom = task >= ROMBase && task - ROMBase < ROM_AREA_SIZE;
	if ((task & 1) || !(in_ram || in_rom)) {
		static bool rx = false;
		if (!rx) {
			rx = true;
			fprintf(stderr, "[PK-DEV] cursor task: JCrsrTask [$08EE]=%08x not in RAM/ROM yet; skipped\n", task);
		}
		return;
	}
	M68kRegisters r;
	memset(&r, 0, sizeof(r));
	Execute68k(task, &r);
	g_pk_crsr_runs++;
	extern void NsCursorObserversSample(void);	/* main_unix.cpp: census + guest-cursor feed */
	NsCursorObserversSample();
	if (g_pk_crsr_runs == 1 || g_pk_crsr_runs == 600)
		fprintf(stderr, "[PK-DEV] cursor task: JCrsrTask [$08EE]=%08x run #%llu at 68k level 1 from the VBL rail "
		        "(no display VBL service) Mouse=(%d,%d) t=%.3fs\n", task, (unsigned long long)g_pk_crsr_runs,
		        (int)(int16)ReadMacInt16(0x832), (int)(int16)ReadMacInt16(0x830), pk_now() - g_pk_t0);
}

/* The scheduler. Called with the current task already saved (or blue saved
 * into g_pk_blue). Loads the next READY MP task (round-robin by ID), else
 * blue once its delay ended or it was unblocked; otherwise waits on the host
 * for the guest timebase, firing timers. Bounded at 2 s per blue delay so a
 * wild deadline cannot wedge a run silently (receipted). */
static void pk_schedule(powerpc_registers *r)
{
	const double t0 = pk_now();
	static unsigned capped = 0;
	for (;;) {
		pk_timers_poll();
		PkTask *next = NULL;
		std::map<uint32, PkTask>::iterator it = g_pk_tasks.upper_bound(g_pk_rr_last);
		for (unsigned pass = 0; pass < 2 && !next; pass++) {
			for (; it != g_pk_tasks.end(); ++it)
				if (it->second.state == PK_T_READY) { next = &it->second; break; }
			if (!next) it = g_pk_tasks.begin();
		}
		if (next) {
			g_pk_rr_last = next->id;
			next->state = PK_T_RUNNING;
			next->runs++;
			g_pk_mp_task_runs++;
			if (next->runs == 1 || g_pk_mp_task_runs <= 8)
				fprintf(stderr, "[PK-TASK] run %08x (run #%llu) pc=%08x r1=%08x r3=%08x t=%.3fs\n",
				        next->id, (unsigned long long)next->runs, next->pc, next->gpr[1],
				        next->gpr[3], pk_now() - g_pk_t0);
			pk_task_load(*next, r);
			g_pk_cur = next->id;
			g_pk_task_switches++;
			return;
		}
		/* PK-10: keep the VBL rail posting while blue sleeps. It does NOT wake
		 * blue: a 68k level is taken only when blue next runs the emulator, so
		 * an early return would shorten the delay and deliver nothing sooner. */
		pk_vbl_poll();
		const bool ether_wake = pk_ether_poll();
		const bool woke = g_pk_blue_spinning == -1;
		/* #2851: pending ADB input ends blue's delay once a VBL level is
		 * posted, as a hardware interrupt ends an idle CPU's wait. WHY: the
		 * Finder idles in WaitNextEvent -> MPDelayUntil, and input is drained
		 * only when blue next runs (the level-1 rail or the idle hook), so a
		 * click or move waited out the whole delay. Measured 2026-11-08 (v02.28,
		 * ISO, load5 ~7): host-to-guest click latency 12-352 ms (median ~130),
		 * and two clicks of a double-click arriving in different bursts were
		 * not seen as a double-click. Blue returns from the delay early (r3=0),
		 * the same early return the 2 s cap already makes; the Event Manager
		 * re-checks its queue and sleeps again if nothing is there. LIMIT: only
		 * ADB input wakes blue; other device sources keep their cadence. */
		const bool input_wake = (InterruptFlags & INTFLAG_ADB) && g_pk_vbl_posted;
		if (input_wake) {
			static bool rx = false;
			if (!rx) {
				rx = true;
				fprintf(stderr, "[PK-DEV] ADB input ends blue's delay (VBL level posted; input drained without waiting the delay out)\n");
			}
		}
		if (woke || input_wake || ether_wake || !g_pk_blue_deadline || pk_guest_tb() >= g_pk_blue_deadline || pk_now() - t0 > 2.0) {
			if (!woke && !input_wake && !ether_wake && g_pk_blue_deadline && pk_guest_tb() < g_pk_blue_deadline && capped++ < 4)
				fprintf(stderr, "[PK] blue delay capped at 2 s (deadline %016llx now %016llx) spinning_on=%08llx\n",
				        (unsigned long long)g_pk_blue_deadline, (unsigned long long)pk_guest_tb(),
				        (unsigned long long)g_pk_blue_spinning);
			if (woke) g_pk_blue_spinning = 0;
			g_pk_blue_deadline = 0;
			g_pk_blue_suspended = false;
			pk_task_load(g_pk_blue, r);
			if (g_pk_cur != PK_BLUE_TASK) g_pk_task_switches++;
			g_pk_cur = PK_BLUE_TASK;
			pk_deliver_mcr(r);
			return;
		}
		/* PK-8: blue is waiting for a delay and no MP task is ready, so this
		 * loop IS the machine's idle. Under NS_GUEST_CLOCK (clamp by default)
		 * the 60 Hz tick thread sleeps on the CPU thread's PUBLISHED guest
		 * clock, which moves only at a CPU checkpoint; a bare nanosleep here
		 * ran no checkpoint, so the published clock stood still for the whole
		 * wait (PK-7: [GCLK] nap_notes=0, gaps to 500 ms, [TICK-HEALTH] 8 Hz).
		 * Sleep the same slice the way the product's POW nap does
		 * (ns_guest_clock_nap_sleep: note it as guest idle, checkpoint), so
		 * the tick, Disk First Aid's auto-confirm poll and VBL keep their
		 * rate. Also let the UI-AUTH reporter collect its snapshot: the owner
		 * publishes only from the CPU thread, which runs no blocks here.
		 * Does NOT change when blue wakes (its deadline is guest TB). */
		ns_ui_auth_owner_poll();
		if (ns_guest_clock_armed()) {
			ns_guest_clock_nap_sleep(200000);
		} else {
			struct timespec ts = { 0, 200000 };
			nanosleep(&ts, NULL);
		}
	}
}

/* Suspend blue at a delay/yield (resume at resume_pc with r3 = 0). */
static void pk_blue_suspend(powerpc_registers *r, uint32 resume_pc, uint64 deadline)
{
	r->gpr[3] = 0;
	pk_task_save(g_pk_blue, r, resume_pc);
	g_pk_blue_suspended = true;
	g_pk_blue_deadline = deadline;
	pk_schedule(r);
}
/* Block (or delay) the running MP task; its result registers are filled by
 * whoever wakes it, and it resumes after the sc. */
static void pk_mp_block(powerpc_registers *r, int cls, uint32 id, uint64 deadline, PkTaskState st)
{
	PkTask &t = g_pk_tasks[g_pk_cur];
	pk_task_save(t, r, r->pc + 4);
	t.state = st; t.wait_cls = cls; t.wait_id = id; t.wait_deadline = deadline;
	pk_note_deadline(deadline);   /* PK-13: keep pk_timers_poll's early-out exact */
	pk_schedule(r);
}

static uint32 pk_cur_label(void)
{
	PkObj *t = pk_lookup(g_pk_cur, IDC_TASK);
	return t ? t->d : 0;
}

/* Outcome of one MPCall. */
enum PkCallResult { PK_CALL_UNIMPL = 0, PK_CALL_DONE, PK_CALL_SWITCHED };

/* A wait that cannot be satisfied now: timeout 0 -> kMPTimeoutErr; blue ->
 * kMPBlueBlockingErr (the code MacErrors.h defines for exactly this: the blue
 * task may not block; its callers poll) and the ID is remembered; an MP task
 * blocks. */
static PkCallResult pk_wait_or_block(powerpc_registers *r, int cls, uint32 id, uint32 dur)
{
	uint32 *g = r->gpr;
	if (dur == 0) { g[3] = (uint32)kMPTimeoutErr; return PK_CALL_DONE; }
	if (g_pk_cur == PK_BLUE_TASK) {
		g_pk_blue_blocking++;
		g_pk_blue_spinning = id;
		g[3] = (uint32)kMPBlueBlockingErr;
		return PK_CALL_DONE;
	}
	pk_mp_block(r, cls, id, pk_duration_deadline(dur), PK_T_BLOCKED);
	return PK_CALL_SWITCHED;
}

/* One MPCall (sc r0 or KCall slot 8). Outputs go to the live registers the
 * NK's handlers write (r3 status, r4..r10 values). For the sc path the caller
 * advances pc unless the call switched tasks (then pc is already the next
 * task's). */
static PkCallResult pk_mpcall(powerpc_registers *r, uint32 sel)
{
	pk_objs_init();
	pk_timers_poll();
	uint32 *g = r->gpr;
	g_pk_mp_counts[sel & 0xff]++;
	switch (sel) {
	case 3:  g[3] = 1; return PK_CALL_DONE;                       /* MPProcessors */
	case 7: {                                                      /* MPCreateTask */
		if (!pk_lookup(g[3], IDC_PROCESS)) { g[3] = (uint32)kMPInvalidIDErr; return PK_CALL_DONE; }
		const uint32 id = pk_make_id(IDC_TASK);
		(void)pk_make_id(IDC_SEMAPHORE);   /* the task's page-fault semaphore (2nd index, REF) */
		g_pk_objs[id].a = g[3];
		PkTask t; memset(&t, 0, sizeof t);
		t.id = id; t.state = PK_T_CREATED;
		/* Register roles as MPLibrary's MPCreateTask caller passes them (oracle-ref2
		 * #62..#64 registers) and as the created tasks then run (PK-2): r6 = the
		 * task's initial LR, r7 = its r12, r8 = code entry, r9 = TOC (r2); the task
		 * inherits the caller's MSR. */
		t.lr0 = g[6]; t.r12 = g[7]; t.code = g[8]; t.toc = g[9]; t.msr = r->msr;
		t.term_q = g[4];   /* PK-8 REF (oracle run7): every task gets 00280001, MPLibrary's helper queue */
		g_pk_tasks[id] = t;
		g[10] = id; g[3] = 0;
		fprintf(stderr, "[PK-TASK] MPCreateTask -> %08x code=%08x toc=%08x r12=%08x lr=%08x (caller r4=%08x "
		        "r5=%08x r10=%08x)\n", id, t.code, t.toc, t.r12, t.lr0, g[4], g[5], g[10]);
		return PK_CALL_DONE;
	}
	case 8: {                                                      /* start task */
		std::map<uint32, PkTask>::iterator it = g_pk_tasks.find(g[3]);
		if (it == g_pk_tasks.end()) { g[3] = (uint32)kMPInvalidIDErr; return PK_CALL_DONE; }
		PkTask &t = it->second;
		if (t.state != PK_T_CREATED) { g[3] = (uint32)kMPInsufficientResourcesErr; return PK_CALL_DONE; }
		/* MPCall 8: r5 -> the task's r3 (its parameter), r8 -> its r1 (stack), as
		 * the started tasks run (PK-2). r4 is not used here. */
		t.gpr[1] = g[8]; t.gpr[2] = t.toc; t.gpr[3] = g[5]; t.gpr[12] = t.r12;
		t.lr = t.lr0; t.pc = t.code; t.cr = 0;
		t.state = PK_T_READY;
		fprintf(stderr, "[PK-TASK] start %08x pc=%08x r1=%08x r3=%08x: READY (cooperative)\n",
		        g[3], t.pc, t.gpr[1], t.gpr[3]);
		g[3] = 0;
		return PK_CALL_DONE;
	}
	case 9: {                                                      /* MPTerminateTask(task r3, status r4) */
		/* PK-8 run3: first seen at guest Shut Down, an MP task ending itself
		 * (r3 = its own ID, r4 = status 0) after the dialog was confirmed. The
		 * task and its ID are retired; if it was running, the scheduler picks the
		 * next one (nothing to save); blue cannot be terminated.
		 * Termination notice, REF (product live-NK trace, PK-8 run7 #8273683..85):
		 * after sc 9 the MPLibrary helper's MPWaitOnQueue on the task's MPCall 7 r4
		 * queue (00280001) returned (r4, r5, r6) = (the task's MPCall 7 r6, 0, 0),
		 * and the helper then notified the creator's own queue. Posted the same
		 * way here. NOT established: the words for a nonzero status, or for a task
		 * ended by another task (the product run showed only self, status 0). */
		std::map<uint32, PkTask>::iterator it = g_pk_tasks.find(g[3]);
		if (it == g_pk_tasks.end()) { g[3] = (uint32)kMPInvalidIDErr; return PK_CALL_DONE; }
		const bool self = g[3] == g_pk_cur;
		const uint32 tq = it->second.term_q;
		const PkMsg note = { it->second.lr0, 0, 0 };
		PkObj *q = pk_lookup(tq, IDC_QUEUE);
		fprintf(stderr, "[PK-TASK] MPTerminateTask %08x status=%08x by %08x%s t=%.3fs -> notify queue %08x "
		        "(%08x,0,0)%s\n", g[3], g[4], g_pk_cur, self ? " (self)" : "", pk_now() - g_pk_t0, tq,
		        note.w1, q ? "" : " NOT A QUEUE: no notice");
		g_pk_tasks.erase(it);
		if (q) pk_queue_notify(tq, q, note);
		g_pk_objs.erase(g[3]);
		g[3] = 0;
		if (!self) return PK_CALL_DONE;
		pk_schedule(r);
		return PK_CALL_SWITCHED;
	}
	case 10:                                                       /* after-termination call (r3 = ended task) */
		/* REF (PK-8 run7 #8273686): the helper calls it with the ended task's ID
		 * right after forwarding its notice; the product returns r3 = 0. Its
		 * kernel-side effect is not visible in the trace; nothing is kept here
		 * (sc 9 already retired the task). */
		g[3] = 0; return PK_CALL_DONE;
	case 16:                                                       /* MPDeleteQueue (15 creates) */
	case 21:                                                       /* MPDeleteSemaphore (20 creates) */
	case 26:                                                       /* MPDeleteCriticalRegion (25 creates) */
	case 50:                                                       /* MPDeleteEvent (49 creates) */
	case 65: {                                                     /* MPDeleteNotification (64 creates) */
		/* #2851 PK-11 g1c: sc 21 follows MPTerminateProcess (sc 5) post-READY.
		 * Behaviour for 21 (Multiprocessing.h: deleting releases waiters with
		 * kMPDeletedErr): wrong class -> kMPInvalidIDErr; each
		 * blocked task is readied with kMPDeletedErr; blue is unblocked if it
		 * could be polling; the ID is retired; 0. 65 is the same without
		 * waiters (a notification has none). */
		/* REF (PK-8 run7): the shutdown deletes 3 queues, 16 critical regions and
		 * 16 events, each returning r3 = 0 (PK-8 run9: the IDs sc 26 deletes are
		 * the ones sc 25 created). REASON: a task still waiting on the object is
		 * released with kMPDeletedErr (none waited in that run). */
		const int cls = sel == 16 ? IDC_QUEUE : sel == 21 ? IDC_SEMAPHORE : sel == 26 ? IDC_CRITREGION
		              : sel == 65 ? IDC_NOTIFY : IDC_EVENT;
		if (!pk_lookup(g[3], cls)) { g[3] = (uint32)kMPInvalidIDErr; return PK_CALL_DONE; }
		while (PkTask *t = pk_first_waiter(cls, g[3])) pk_ready(t, (uint32)kMPDeletedErr);
		pk_unblock_blue(g[3]);
		g_pk_objs.erase(g[3]);
		g[3] = 0; return PK_CALL_DONE;
	}
	case 12: g[3] = g_pk_cur; g[4] = pk_cur_label(); return PK_CALL_DONE;   /* MPCurrentTaskID */
	case 13:                                                       /* MPYieldWithHint */
		g[3] = 0;
		if (!pk_task_runnable()) return PK_CALL_DONE;
		if (g_pk_cur == PK_BLUE_TASK) { pk_blue_suspend(r, r->pc + 4, 0); return PK_CALL_SWITCHED; }
		pk_mp_block(r, 0, 0, 0, PK_T_READY);
		return PK_CALL_SWITCHED;
	case 15: g[4] = pk_make_id(IDC_QUEUE); g[3] = 0; return PK_CALL_DONE; /* MPCreateQueue */
	case 17: {                                                     /* MPNotifyQueue */
		PkObj *q = pk_lookup(g[3], IDC_QUEUE);
		if (!q) { g[3] = (uint32)kMPInvalidIDErr; return PK_CALL_DONE; }
		PkMsg m = { g[4], g[5], g[6] }; pk_queue_notify(g[3], q, m); g[3] = 0; return PK_CALL_DONE;
	}
	case 18: {                                                     /* MPWaitOnQueue(q, -> r4..r6, timeout r7) */
		PkObj *q = pk_lookup(g[3], IDC_QUEUE);
		if (!q) { g[3] = (uint32)kMPInvalidIDErr; return PK_CALL_DONE; }
		if (!q->q.empty()) {
			PkMsg m = q->q.front(); q->q.pop_front();
			g[4] = m.w1; g[5] = m.w2; g[6] = m.w3; g[3] = 0; return PK_CALL_DONE;
		}
		return pk_wait_or_block(r, IDC_QUEUE, g[3], g[7]);
	}
	case 20: {                                                     /* MPCreateSemaphore(max r3, init r4) */
		if ((int32)g[4] > (int32)g[3]) { g[3] = (uint32)kMPInsufficientResourcesErr; return PK_CALL_DONE; }
		const uint32 id = pk_make_id(IDC_SEMAPHORE);
		g_pk_objs[id].a = g[3]; g_pk_objs[id].b = g[4];
		g[5] = id; g[3] = 0; return PK_CALL_DONE;
	}
	case 22: {                                                     /* MPSignalSemaphore */
		PkObj *s = pk_lookup(g[3], IDC_SEMAPHORE);
		if (!s) { g[3] = (uint32)kMPInvalidIDErr; return PK_CALL_DONE; }
		pk_sem_signal(g[3], s); g[3] = 0; return PK_CALL_DONE;
	}
	case 23: {                                                     /* MPWaitOnSemaphore(id, timeout r4) */
		PkObj *s = pk_lookup(g[3], IDC_SEMAPHORE);
		if (!s) { g[3] = (uint32)kMPInvalidIDErr; return PK_CALL_DONE; }
		if (s->b > 0) { s->b--; g[3] = 0; return PK_CALL_DONE; }
		return pk_wait_or_block(r, IDC_SEMAPHORE, g[3], g[4]);
	}
	case 25: g[4] = pk_make_id(IDC_CRITREGION); g[3] = 0; return PK_CALL_DONE;  /* MPCreateCriticalRegion */
	case 27: {                                                     /* MPEnterCriticalRegion(id, timeout r4, key r5) */
		PkObj *c = pk_lookup(g[3], IDC_CRITREGION);
		if (!c) { g[3] = (uint32)kMPInvalidIDErr; return PK_CALL_DONE; }
		/* Owner = current task; the same owner and key re-enters (count+1). A
		 * region held by another task is a wait (cooperative: the holder only
		 * releases after it runs again). */
		if (c->a && (c->b != g_pk_cur || c->c != g[5]))
			return pk_wait_or_block(r, IDC_CRITREGION, g[3], g[4]);
		c->a++; c->b = g_pk_cur; c->c = g[5]; g[3] = 0; return PK_CALL_DONE;
	}
	case 28: {                                                     /* MPExitCriticalRegion(id, key r4) */
		PkObj *c = pk_lookup(g[3], IDC_CRITREGION);
		if (!c) { g[3] = (uint32)kMPInvalidIDErr; return PK_CALL_DONE; }
		if (!c->a || c->c != g[4]) { g[3] = (uint32)kMPInsufficientResourcesErr; return PK_CALL_DONE; }
		if (--c->a == 0) {
			pk_unblock_blue(g[3]);
			if (PkTask *t = pk_first_waiter(IDC_CRITREGION, g[3])) {
				c->a = 1; c->b = t->id; c->c = t->gpr[5]; pk_ready(t, 0);
			}
		}
		g[3] = 0; return PK_CALL_DONE;
	}
	case 30: {                                                     /* MPSetTimerNotify(timer, target, r5..r7) */
		PkObj *t = pk_lookup(g[3], IDC_TIMER);
		if (!t) { g[3] = (uint32)kMPInvalidIDErr; return PK_CALL_DONE; }
		/* A timer keeps one target per class (queue + message, semaphore,
		 * event + flags); oracle #2953/#2955 set a queue and an event on one
		 * timer. */
		if (pk_lookup(g[4], IDC_QUEUE)) { t->tq = g[4]; t->tm1 = g[5]; t->tm2 = g[6]; t->tm3 = g[7]; }
		else if (pk_lookup(g[4], IDC_SEMAPHORE)) t->tsem = g[4];
		else if (pk_lookup(g[4], IDC_EVENT)) { t->tev = g[4]; t->tflags = g[5]; }
		else { g[3] = (uint32)kMPInvalidIDErr; return PK_CALL_DONE; }
		g[3] = 0; return PK_CALL_DONE;
	}
	case 31: {                                                     /* MPArmTimer(timer, r4:r5, options r6) */
		PkObj *t = pk_lookup(g[3], IDC_TIMER);
		if (!t) { g[3] = (uint32)kMPInvalidIDErr; return PK_CALL_DONE; }
		/* options (Multiprocessing.h): 1 kMPPreserveTimerID, 2 kMPTimeIsDelta
		 * (added to the previously armed time), 4 kMPTimeIsDuration (r4 is a
		 * Duration). */
		uint64 when = ((uint64)g[4] << 32) | g[5];
		if (g[6] & 4u) when = pk_duration_deadline(g[4]) - pk_guest_tb();
		if (g[6] & 2u) when += t->ttime;
		else if (g[6] & 4u) when += pk_guest_tb();
		t->ttime = when;
		t->deadline = when ? when : 1;
		pk_note_deadline(t->deadline);   /* PK-13: keep pk_timers_poll's early-out exact */
		t->keep = (g[6] & 1u) != 0;
		g[3] = 0; return PK_CALL_DONE;
	}
	case 32: {                                                     /* MPCancelTimer -> r4:r5 remaining */
		PkObj *t = pk_lookup(g[3], IDC_TIMER);
		if (!t) { g[3] = (uint32)kMPInvalidIDErr; return PK_CALL_DONE; }
		const uint64 now = pk_guest_tb();
		const uint64 rem = (t->deadline && t->deadline > now) ? t->deadline - now : 0;
		t->deadline = 0; g[4] = (uint32)(rem >> 32); g[5] = (uint32)rem; g[3] = 0; return PK_CALL_DONE;
	}
	case 39: {                                                     /* MPSetQueueReserve */
		if ((int32)g[4] < 0) { g[3] = (uint32)kMPInsufficientResourcesErr; return PK_CALL_DONE; }
		PkObj *q = pk_lookup(g[3], IDC_QUEUE);
		if (!q) { g[3] = (uint32)kMPInvalidIDErr; return PK_CALL_DONE; }
		q->e = g[4]; g[3] = 0; return PK_CALL_DONE;
	}
	case 40: g[4] = pk_make_id(IDC_TIMER); g[3] = 0; return PK_CALL_DONE; /* MPCreateTimer */
	case 41: g_pk_objs.erase(g[3]); g[3] = 0; return PK_CALL_DONE;        /* MPDeleteTimer */
	case 49: g[4] = pk_make_id(IDC_EVENT); g[3] = 0; return PK_CALL_DONE; /* MPCreateEvent */
	case 51: {                                                     /* MPSetEvent(id, flags) */
		PkObj *e = pk_lookup(g[3], IDC_EVENT);
		if (!e) { g[3] = (uint32)kMPInvalidIDErr; return PK_CALL_DONE; }
		pk_set_event(g[3], e, g[4]); g[3] = 0; return PK_CALL_DONE;
	}
	case 52: {                                                     /* MPWaitForEvent(id, -> r4 flags, timeout r5) */
		PkObj *e = pk_lookup(g[3], IDC_EVENT);
		if (!e) { g[3] = (uint32)kMPInvalidIDErr; return PK_CALL_DONE; }
		if (e->a) {
			g[4] = e->a; e->a = 0;
			if (e->b & 0x10) {
				/* SWI retirement, as observed in the live-NK trace: the posted
				 * level's cell is cleared and ECB+0xd0 drops to the highest level
				 * still posted (0 when none). */
				const uint32 ecb = PK_LA_EMULATOR_DATA + PK_ECB_OFFSET;
				const uint32 off = ReadMacInt32(ecb + 0xc8);
				const uint32 before = ReadMacInt32(ecb + 0xd0);
				bool acked = false;
				if (off == 0) {
					if (before == g[3]) { WriteMacInt32(ecb + 0xd0, 0); acked = true; }
				} else {
					const uint32 tbl = PK_LA_EMULATOR_DATA + off;
					const uint32 lvl = e->b & 0xf;
					if (ReadMacInt32(tbl + 4 * lvl) == g[3]) {
						WriteMacInt32(tbl + 4 * lvl, 0);
						uint32 hi = 7;
						while (hi > 0 && ReadMacInt32(tbl + 4 * hi) == 0) hi--;
						WriteMacInt32(ecb + 0xd0, hi);
						acked = true;
					}
				}
				if (acked) {
					g_pk_swi_acked++;
					if (!g_pk_first_ack) {
						g_pk_first_ack = true;
						const uint16 dserr = ReadMacInt16(0xaf0);
						fprintf(stderr, "[PK-IRQ] FIRST-ACK kind=swi level=%u event=%08x flags=%08x "
						        "ecb_d0 %08x->%08x by guest MPWaitForEvent ctx=%s 68k_pc(r24)=%08x "
						        "DSErr[$AF0]=%04x t=%.3fs\n", e->b & 0xf, g[3], g[4], before,
						        ReadMacInt32(ecb + 0xd0), g_pk_ctx == PK_CTX_ALT ? "alt" : "system",
						        r->gpr[24], dserr, pk_now() - g_pk_t0);
					}
				}
			}
			g[3] = 0; return PK_CALL_DONE;
		}
		return pk_wait_or_block(r, IDC_EVENT, g[3], g[5]);
	}
	case 54: {                                                     /* MPSetSWIEvent(id, level) */
		PkObj *e = pk_lookup(g[3], IDC_EVENT);
		if (!e) { g[3] = (uint32)kMPInvalidIDErr; return PK_CALL_DONE; }
		e->b = 0x10 | ((g[4] == 0 || g[4] > 8) ? 1 : g[4]); g[3] = 0; return PK_CALL_DONE;
	}
	case 33:                                                       /* MPDelayUntil (MP only) */
	case 55: {                                                     /* MPDelayUntilSys(r3:r4) */
		/* PK-10: a pending interrupt for blue in native code is taken here, and
		 * the sc re-runs afterwards (see pk_alt_preempt). */
		if (sel == 55 && g_pk_cur == PK_BLUE_TASK && pk_alt_preempt(r, r->pc)) return PK_CALL_SWITCHED;
		const uint64 deadline = ((uint64)(g[3] & 0x7fffffffu) << 32) | g[4];
		g[3] = 0;
		if (g_pk_cur != PK_BLUE_TASK) {
			pk_mp_block(r, 0, 0, deadline ? deadline : 1, PK_T_DELAYED);
			return PK_CALL_SWITCHED;
		}
		if (sel == 33) { g[3] = (uint32)kMPBlueBlockingErr; return PK_CALL_DONE; }
		/* Blue's delay: return at once when the object its last refused wait named
		 * became available (g_pk_blue_spinning == -1); else blue sleeps until the
		 * deadline and MP tasks run. REASON: this is the polling contract
		 * kMPBlueBlockingErr implies; the live trace shows blue's delays returning
		 * early after the matching signal. */
		if (g_pk_blue_spinning == -1) { g_pk_blue_spinning = 0; return PK_CALL_DONE; }
		pk_blue_suspend(r, r->pc + 4, deadline ? deadline : 1);
		return PK_CALL_SWITCHED;
	}
	case 46:                                                       /* MPCpuPlugin(selector r3, ...) */
		/* The product forwards this to a registered CPU plugin. New Classic is one
		 * CPU with no plugin; every product call before [SYSV] returns r3 =
		 * -29286 (oracle-ref3, all 46s), the answer given here (REF). r4 (a
		 * plugin value on the product) is returned 0: REASON. */
		g[3] = 0xffff8d9au; g[4] = 0; return PK_CALL_DONE;
	case 5: {                                                      /* MPTerminateProcess(id r3) */
		/* #2851 PK-11 (g1b: first seen ~6.6 s after [READY], from blue, r3 = a
		 * process MPCall 4 created). Behaviour (REF: product trace returns for 5/6,
		 * Multiprocessing.h contract): a non-process ID
		 * -> kMPInvalidIDErr; already terminated -> kMPInsufficientResourcesErr;
		 * else set the process's terminated flag (0x2) and return 0. It does NOT
		 * end the process's tasks; MPDeleteProcess (6) refuses until they are
		 * gone. */
		PkObj *pr = pk_lookup(g[3], IDC_PROCESS);
		if (!pr) { g[3] = (uint32)kMPInvalidIDErr; return PK_CALL_DONE; }
		if (pr->b & 2u) { g[3] = (uint32)kMPInsufficientResourcesErr; return PK_CALL_DONE; }
		pr->b |= 2u;
		fprintf(stderr, "[PK-TASK] MPTerminateProcess %08x t=%.3fs\n", g[3], pk_now() - g_pk_t0);
		g[3] = 0; return PK_CALL_DONE;
	}
	case 6: {                                                      /* MPDeleteProcess(id r3) */
		/* REF (same source): only a terminated process with no tasks left is
		 * deleted (else kMPInsufficientResourcesErr); its ID is retired. Tasks
		 * count by the process MPCreateTask recorded in the task object (.a). */
		PkObj *pr = pk_lookup(g[3], IDC_PROCESS);
		if (!pr) { g[3] = (uint32)kMPInvalidIDErr; return PK_CALL_DONE; }
		unsigned ntask = 0;
		for (std::map<uint32, PkObj>::const_iterator it = g_pk_objs.begin(); it != g_pk_objs.end(); ++it)
			if (it->second.cls == IDC_TASK && it->second.a == g[3]) ntask++;
		fprintf(stderr, "[PK-TASK] MPDeleteProcess %08x terminated=%d tasks=%u t=%.3fs\n", g[3],
		        (pr->b & 2u) ? 1 : 0, ntask, pk_now() - g_pk_t0);
		if (!(pr->b & 2u) || ntask) { g[3] = (uint32)kMPInsufficientResourcesErr; return PK_CALL_DONE; }
		g_pk_objs.erase(g[3]);
		g[3] = 0; return PK_CALL_DONE;
	}
	case 4: {                                                      /* MPCreateProcess -> r5 id */
		const uint32 id = pk_make_id(IDC_PROCESS);
		g[5] = id; g[3] = 0; return PK_CALL_DONE;
	}
	case 37: {                                                     /* MPGetNextID(class r3, prev r4 -> r4) */
		/* oracle-ref3: class 11 (areas) walked from 0 until -29299. */
		std::map<uint32, PkObj>::iterator it = g[4] ? g_pk_objs.upper_bound(g[4]) : g_pk_objs.begin();
		for (; it != g_pk_objs.end(); ++it)
			if (it->second.cls == (int)g[3]) break;
		if (it == g_pk_objs.end()) { g[4] = 0; g[3] = (uint32)kMPInvalidIDErr; return PK_CALL_DONE; }
		g[4] = it->first; g[3] = 0; return PK_CALL_DONE;
	}
	case 62:                                                       /* MPGetNextCpuID(prev r4 -> r4) */
		/* One CPU, ID 00020001 as on the product (oracle-ref3: 0 -> 00020001, then -29299). */
		if (g[4] == 0) { g[4] = 0x00020001u; g[3] = 0; }
		else g[3] = (uint32)kMPInvalidIDErr;
		return PK_CALL_DONE;
	case 67:                                                       /* MPCauseNotification */
		/* REASON: notification targets (MPModifyNotification) are not modelled. */
		if (!pk_lookup(g[3], IDC_NOTIFY)) { g[3] = (uint32)kMPInvalidIDErr; return PK_CALL_DONE; }
		g[3] = 0; return PK_CALL_DONE;
	case 95:                                                       /* MPFindVictimPage(-> r4 area, r5 page) */
		/* Shape as observed in oracle-ref3 (8 calls before [SYSV], all from the
		 * MPLibrary 'ager' task): r4 = the blue RAM area, r5 = the page after the
		 * cursor in r7 (0 on the first call, r6 != 1), r9 = 1. No VM: any page is
		 * as good as another, so the walk is linear and wraps at the RAM size. */
		g[4] = PK_RAM_AREA;
		g[5] = (g[6] == 1) ? ((g[7] + 0x1000u) % RAMSize) : 0;
		g[9] = 1; g[10] = 0; g[3] = 0; return PK_CALL_DONE;
	case 128:                                                      /* set notification parameters (kind r4 4 or 9) */
		/* Records message words on a notification; nothing here fires it
		 * (MPCauseNotification is a REASON no-op). oracle-ref3: 8 calls, r3=0. */
		if (!pk_lookup(g[3], IDC_NOTIFY)) { g[3] = (uint32)kMPInvalidIDErr; return PK_CALL_DONE; }
		g[3] = (g[4] == 4 || g[4] == 9) ? 0 : (uint32)kParamErr;
		return PK_CALL_DONE;
	case 93: g[5] = 0x7fff; g[3] = 0; return PK_CALL_DONE;        /* MPGetPageAge: product answers 0x7fff */
	case 94: g[3] = 0; return PK_CALL_DONE;                        /* MPSetPageAge */
	case 99: {                                                     /* MPSetBlueProcessID(id r3, label r4) */
		/* PK-11 (REF): only blue may call it (else kMPInsufficientResourcesErr);
		 * r3 must be a process; it becomes blue's ProcessID for ownership. */
		if (g_pk_cur != PK_BLUE_TASK) { g[3] = (uint32)kMPInsufficientResourcesErr; return PK_CALL_DONE; }
		if (!pk_lookup(g[3], IDC_PROCESS)) { g[3] = (uint32)kMPInvalidIDErr; return PK_CALL_DONE; }
		static unsigned n99 = 0;
		if (n99++ < 16)
			fprintf(stderr, "[PK-TASK] MPSetBlueProcessID %08x (was %08x) label=%08x t=%.3fs\n", g[3],
			        g_pk_blue_pid, g[4], pk_now() - g_pk_t0);
		g_pk_blue_pid = g[3];
		g[3] = 0; return PK_CALL_DONE;
	}
	case 132: g[3] = 0; return PK_CALL_DONE;                       /* NKSetClockDriftCorrection: host TB has no drift */
	case 59: g[3] = 0; return PK_CALL_DONE;                        /* records a queue id in the PSA */
	case 63: {                                                     /* set task label */
		PkObj *t = pk_lookup(g[3], IDC_TASK);
		if (!t) { g[3] = (uint32)kMPInvalidIDErr; return PK_CALL_DONE; }
		t->d = g[4]; g[3] = 0; return PK_CALL_DONE;
	}
	case 64: g[4] = pk_make_id(IDC_NOTIFY); g[3] = 0; return PK_CALL_DONE; /* MPCreateNotification */
	case 66: {                                                     /* MPModifyNotification */
		if (!pk_lookup(g[3], IDC_NOTIFY)) { g[3] = (uint32)kMPInvalidIDErr; return PK_CALL_DONE; }
		g[3] = 0; return PK_CALL_DONE;
	}
	case 72: {                                                     /* MPCreateArea(space, pteconfig, len, sep, flags, base r8 -> r8, r9 id) */
		/* PK-2 item 1. One flat V=P address space: the area is recorded at the
		 * caller's logical base (r8) and no pages are mapped, as the NK's own
		 * MPCreateArea maps none. Reached on newclassic from 0x501940c0 (the
		 * I/O-window fallback taken when a registry lookup at 0x50193ef4 fails;
		 * the product never calls 72 before [SYSV], oracle-ref3). */
		if (g[3] != 0 && !pk_lookup(g[3], IDC_ADDRSPACE)) { g[3] = (uint32)kMPInvalidIDErr; return PK_CALL_DONE; }
		const uint32 id = pk_make_id(IDC_AREA);
		g_pk_objs[id].a = g[8]; g_pk_objs[id].b = g[5]; g_pk_objs[id].c = g[4];
		fprintf(stderr, "[PK-AREA] MPCreateArea -> %08x base=%08x len=%08x pte=%08x flags=%08x (V=P, "
		        "nothing mapped)\n", id, g[8], g[5], g[4], g[7]);
		g[9] = id; g[3] = 0; return PK_CALL_DONE;
	}
	case 85:                                                       /* MPMapPage(area, logical r4, physical r5, ...) */
	case 86: {                                                     /* MPUnmapPages(area, logical r4, count r5) */
		/* V=P: the host already backs (or faults) every guest address at its
		 * physical value, so a mapping changes nothing. A logical != physical
		 * mapping cannot be honoured on the flat host and halts instead. */
		if (!pk_lookup(g[3], IDC_AREA)) { g[3] = (uint32)kMPInvalidIDErr; return PK_CALL_DONE; }
		if (sel == 85 && g[4] != g[5]) return PK_CALL_UNIMPL;
		static unsigned n = 0;
		if (n++ < 4)
			fprintf(stderr, "[PK-AREA] MPCall %u area=%08x logical=%08x arg=%08x: V=P, nothing to do\n",
			        sel, g[3], g[4], g[5]);
		g[3] = 0; return PK_CALL_DONE;
	}
	case 77: {                                                     /* MPSetAreaBackingProvider(area, provider r4) */
		PkObj *a = pk_lookup(g[3], IDC_AREA);
		if (!a) { g[3] = (uint32)kMPInvalidIDErr; return PK_CALL_DONE; }
		a->d = g[4]; g[3] = 0; return PK_CALL_DONE;
	}
	case 78: {                                                     /* area info: 16 bytes at offset r5 -> r6..r9, count r10 */
		/* The record and its delivery as observed in oracle-ref3 (every 78 before
		 * [SYSV]; MPLibrary's caller 0x500d5ae0 copies r10 bytes per call and stops
		 * at r10 = 0): 0x3c bytes = {1, 1, address space 00030001, 0 | provider
		 * (MPCall 77), PTE config, flags (blue RAM 0x600c, others 0xe00c), logical
		 * base | length, 0, 0, length | page size 0x1000, 0, 0}. PK-5 run3: leaving
		 * r10 unset made the copy loop run off the end of RAM. */
		PkObj *a = pk_lookup(g[3], IDC_AREA);
		if (!a) { g[3] = (uint32)kMPInvalidIDErr; return PK_CALL_DONE; }
		const bool ram = g[3] == PK_RAM_AREA;
		const uint32 len = ram ? RAMSize : a->b;
		const uint32 rec[15] = { 1, 1, 0x00030001u, 0, a->d, ram ? 7u : a->c, ram ? 0x600cu : 0xe00cu,
		                         ram ? 0u : a->a, len, 0, 0, len, 0x1000, 0, 0 };
		const uint32 off = g[5];
		if (off >= sizeof rec || (off & 3)) { g[10] = 0; g[3] = 0; return PK_CALL_DONE; }
		const uint32 n = (uint32)sizeof rec - off < 16 ? (uint32)sizeof rec - off : 16;
		for (uint32 k = 0; k < n / 4; k++) g[6 + k] = rec[off / 4 + k];
		g[10] = n; g[3] = 0; return PK_CALL_DONE;
	}
	case 80: g[5] = PK_RAM_AREA; g[3] = 0; return PK_CALL_DONE;   /* MPGetAreaFromAddress: one V=P area */
	case 82: g[3] = 0; return PK_CALL_DONE;                        /* MPRegisterAger */
	case 100: g[3] = 0; return PK_CALL_DONE;                       /* MPGetFreePageCount: no VM pages */
	case 116: {                                                    /* next ID of a class owned by a process (proc, class r4, prev r5) */
		if (!pk_lookup(g[3], IDC_PROCESS)) { g[3] = (uint32)kMPInvalidIDErr; return PK_CALL_DONE; }
		std::map<uint32, PkObj>::iterator it = g[5] ? g_pk_objs.upper_bound(g[5]) : g_pk_objs.begin();
		for (; it != g_pk_objs.end(); ++it) {
			if (it->second.cls != (int)g[4]) continue;
			/* PK-11 (REF): a task is owned by its ProcessID (MPCreateTask r3, kept
			 * in .a); blue by blue's current process; anything else by its creator. */
			const uint32 pid = it->second.cls != IDC_TASK ? it->second.owner
			                 : it->first == PK_BLUE_TASK ? g_pk_blue_pid : it->second.a;
			if (pid == g[3]) break;
		}
		if (it == g_pk_objs.end()) { g[5] = 0; g[3] = (uint32)kMPInvalidIDErr; return PK_CALL_DONE; }
		g[5] = it->first; g[3] = 0; return PK_CALL_DONE;
	}
	case 126: {                                                    /* MPSetTaskType (type r4) */
		PkObj *t = pk_lookup(g[3], IDC_TASK);
		if (!t) { g[3] = (uint32)kMPInvalidIDErr; return PK_CALL_DONE; }
		g[3] = 0; return PK_CALL_DONE;
	}
	default:
		return PK_CALL_UNIMPL;
	}
}

/* PK-10: return blue to its system (emulator) context for a pending interrupt,
 * at blue's delay.
 * PK-10 run5 (VERIFIED): blue spent the AppleTalk startup in a native loop in the
 * alternate context (ctx=alt, slot0/slot1 counts frozen, so no 68k excursion),
 * with the hardware IPL and the CR bits pending; no 68k interrupt ran, the new
 * VBL task ran once (count 20 -> 19) and the signal it gives never came. The NK
 * leaves a native context for a pending blue interrupt: the emulator's
 * RunAlternateContext return (0x6806e1a0, v02.28 arena) reads the CB flags byte,
 * and flags 0 with cr2 interrupt bits set builds the $E frame that wraps the
 * native context (0x6806e2a0), takes the 68k interrupt, and later resumes the
 * native code through RunAlternateContext (VERIFIED static). So: save the
 * native registers into the current CB with resume PC = the `sc` itself (the
 * delay re-runs with its original deadline afterwards), flags byte 0, and
 * resume the emulator from the ECB exactly as the slot-0 forced-exception arm
 * does, then OR the bits.
 * Deliberate limit: only at blue's MPDelayUntilSys, a kernel-call boundary.
 * PK-10 run6 preempted at any host-poll block boundary and later took a wild
 * 68k store (a5 ~ -0x220) in a freshly loaded extension; whether that was the
 * preemption point is UNMEASURED, so the narrow form is kept. A native loop that
 * never calls MPDelayUntilSys still starves blue's interrupts (REASON-class
 * limit). AltiVec registers are saved via pk_save_cb unless NS_PK_VEC_SAVE=0.
 * NS_PK_ALT_PREEMPT=0 opts out. */
static bool pk_alt_preempt(powerpc_registers *r, uint32 resume_pc)
{
	if (!g_pk_mcr || g_pk_cur != PK_BLUE_TASK || g_pk_ctx != PK_CTX_ALT) return false;
	if (g_pk_preempt_on < 0) {
		const char *e = getenv("NS_PK_ALT_PREEMPT");
		g_pk_preempt_on = (e && strcmp(e, "0") == 0) ? 0 : 1;
	}
	if (!g_pk_preempt_on) return false;
	const uint32 cb = g_pk_cur_cb;
	if (++g_pk_preempts <= 4 || (g_pk_preempts & (g_pk_preempts - 1)) == 0)
		fprintf(stderr, "[PK-DEV] alt-context preempt #%llu at %s: native resume pc=%08x lr=%08x "
		        "CB=%08x mcr=%08x -> emulator resume %08x (flags 0) t=%.3fs\n", (unsigned long long)g_pk_preempts,
		        resume_pc == r->pc && g_pk_preempt_site_poll ? "the host poll" : "blue's delay",
		        resume_pc, r->lr, cb, g_pk_mcr, ReadMacInt32(PK_ECB + 0xfc), pk_now() - g_pk_t0);
	PkKtraceEvent("EXT", 0, resume_pc, r->lr, r->gpr, PK_LA_KERNEL_DATA, PK_ECB);
	pk_save_cb(cb, r, resume_pc);
	WriteMacInt8(cb + 0, 0);
	pk_load_cb(PK_ECB, r);
	g_pk_ctx = PK_CTX_SYSTEM; g_pk_cur_cb = PK_ECB; g_pk_ctx_switches++;
	pk_deliver_mcr(r);
	return true;
}

/* PK-6: Ticks ($16A) at 60.15 Hz of wall time since the cold dispatch, the
 * rate the hardware VIA tick has; it only ever moves forward. Replaces the
 * paravirtual one-per-poll increment on this profile (receipted once).
 * #2851: also called right before each ADB drain. WHY: a mouse event's `when`
 * is Ticks at the moment the ADB handler posts it, and the Finder calls two
 * clicks a double-click only if their `when`s are within DoubleTime. The poll
 * can lag under host load; measured 2026-11-08 (load5 ~50): the first click of
 * a pair was posted with Ticks 0.43 s stale, the second with a fresh value, so
 * they read 31 ticks apart and the double-click opened nothing. In plain terms:
 * without this, double-clicks fail at random on a busy Mac. Writing the same
 * wall-clock value earlier changes nothing else; it never moves Ticks back. */
void PkTicksRefresh(void)
{
	if (!MachineProfileIsNewClassic() || !g_pk_t0) return;
	static bool rx = false;
	const uint32 want = (uint32)((pk_now() - g_pk_t0) * 60.15);
	const uint32 cur = ReadMacInt32(0x16a);
	if (want > cur) WriteMacInt32(0x16a, want);
	if (!rx) {
		rx = true;
		fprintf(stderr, "[PK-DEV] Ticks ($16A) advanced from the wall clock at 60.15 Hz (not per poll)\n");
	}
}

/* newclassic host interrupt poll (glue HandleInterrupt, CPU thread, block
 * boundary): fire due timers and deliver queued SWI CR bits to blue's 68k
 * context. Posts no hardware level (PK-1 run10's livelock). */
void PkHandleInterrupt(powerpc_registers *r)
{
	if (!MachineProfileIsNewClassic() || !g_pk_t0) return;
	static bool once = false;
	if (!once) {
		once = true;
		fprintf(stderr, "[PK-DEV] host interrupt poll: fires MP timers, delivers SWI CR bits to blue's "
		        "system context; no hardware 68k level posted\n");
	}
	PkTicksRefresh();
	/* PK-6 item 1: SheepShaver presents the guest framebuffer (and starts its
	 * VNC listener) only from VideoVBL(), which the paravirtual boot reaches
	 * through OP_IRQ's 60 Hz NATIVE_VIDEO_VBL; newclassic has no OP_IRQ
	 * (PK-6 run5: the guest draws, [NATIVE-OP-CENSUS] video_vbl=0, no present).
	 * Call it here at ~60 Hz on the CPU thread. With the import-table ndrv the
	 * VSL VBL service is not run from VideoVBL (interruptsEnabled is false), so
	 * this is the present only: guest VBL tasks stay unserved (reasoning-only). */
	{
		extern void VideoVBL(void);
		static double next_vbl = 0;
		const double now = pk_now();
		if (now >= next_vbl) {
			next_vbl = now + 1.0 / 60.15;
			VideoVBL();
		}
	}
	pk_timers_poll();
	pk_vbl_poll();
	pk_ether_poll();
	/* #2851 PK-11: leave blue's native context for a pending interrupt at the
	 * host poll too, not only at its MPDelayUntilSys. WHY (technical): g1d sat
	 * in a native RAM loop from 75 s (jRAM grew 10.6M blocks/s, no kernel call,
	 * no 68k excursion, screen frozen, the SIGUSR1 shutdown never reached the
	 * guest): the NK takes an external interrupt in native code at any
	 * instruction with MSR[EE] set, and the delay-only form never did. PK-10
	 * narrowed to the delay because run6 (this form) died on a wild 68k store;
	 * PK-11 named that store as Apple Menu Options' a5 = 0 glue, which runs on
	 * every boot whatever the preemption form, so the reason for the narrowing
	 * is gone. LIMITS: block-boundary granularity at the ~60 Hz poll (REASON);
	 * only blue, only in the alternate context; AltiVec registers are saved via
	 * pk_save_cb unless NS_PK_VEC_SAVE=0.
	 * WHY (plain): a program spinning in PowerPC code never let the clock or
	 * the mouse through. NS_PK_ALT_PREEMPT=delay keeps the PK-10 form. */
	if (g_pk_preempt_poll < 0) {
		const char *e = getenv("NS_PK_ALT_PREEMPT");
		g_pk_preempt_poll = (e && (strcmp(e, "0") == 0 || strcmp(e, "delay") == 0)) ? 0 : 1;
		fprintf(stderr, "[PK-DEV] alt-context preempt at the host poll: %s\n",
		        g_pk_preempt_poll ? "ON (blue, alternate context)" : "off (NS_PK_ALT_PREEMPT)");
	}
	{
		/* Poll-side heartbeat: the block-hook heartbeat is silent while blue runs
		 * native RAM code, so name where it is every 5 s (first 64). */
		static double next_pb = 0; static unsigned n_pb = 0;
		const double now = pk_now();
		if (now >= next_pb && n_pb < 64) {
			next_pb = now + 5.0; n_pb++;
			fprintf(stderr, "[PK-POLL] t=%.1fs pc=%08x lr=%08x msr=%08x ctx=%s cur=%08x mcr=%08x "
			        "preempts=%llu (poll %llu) $AF0=%04x Ticks=%u\n", now - g_pk_t0, r->pc, r->lr, r->msr,
			        g_pk_ctx == PK_CTX_ALT ? "alt" : "system", g_pk_cur, g_pk_mcr,
			        (unsigned long long)g_pk_preempts, (unsigned long long)g_pk_poll_preempts,
			        ReadMacInt16(0xaf0), ReadMacInt32(0x16a));
		}
	}
	/* NS_PK_POLL_DUMP=path (diagnostic): once, at the first poll at or after
	 * NS_PK_POLL_DUMP_AT seconds (default 120), print blue's registers and PPC
	 * back chain and write all of RAM, to name a native loop offline. */
	{
		static int armed = -1; static double at = 120;
		if (armed < 0) {
			const char *e = getenv("NS_PK_POLL_DUMP");
			armed = (e && *e) ? 1 : 0;
			const char *a = getenv("NS_PK_POLL_DUMP_AT");
			if (a && *a) at = atof(a);
		}
		if (armed == 1 && pk_now() - g_pk_t0 >= at) {
			armed = 0;
			fprintf(stderr, "[PK-POLL] DUMP t=%.1fs pc=%08x lr=%08x ctr=%08x ctx=%s cur=%08x\n",
			        pk_now() - g_pk_t0, r->pc, r->lr, r->ctr, g_pk_ctx == PK_CTX_ALT ? "alt" : "system", g_pk_cur);
			for (unsigned i = 0; i < 32; i += 8)
				fprintf(stderr, "[PK-POLL]   r%-2u: %08x %08x %08x %08x %08x %08x %08x %08x\n", i, r->gpr[i],
				        r->gpr[i + 1], r->gpr[i + 2], r->gpr[i + 3], r->gpr[i + 4], r->gpr[i + 5], r->gpr[i + 6],
				        r->gpr[i + 7]);
			uint32 sp = r->gpr[1];
			for (unsigned f = 0; f < 24 && pk_mapped(sp, 0x20); f++) {
				fprintf(stderr, "[PK-POLL]   frame %2u sp=%08x saved_lr=%08x toc=%08x\n", f, sp,
				        ReadMacInt32(sp + 8), ReadMacInt32(sp + 0x14));
				const uint32 nsp = ReadMacInt32(sp);
				if (nsp <= sp || nsp - sp > 0x100000) break;
				sp = nsp;
			}
			const char *path = getenv("NS_PK_POLL_DUMP");
			FILE *f = fopen(path, "wb");
			const size_t w = f ? fwrite(Mac2HostAddr(RAMBase), 1, RAMSize, f) : 0;
			if (f) fclose(f);
			fprintf(stderr, "[PK-POLL] RAM dump %s wrote=%zu of %u\n", path, w, RAMSize);
		}
	}
	/* No MSR[EE] test: g1e measured the register image's msr field at the poll
	 * as garbage (a rising counter), so it cannot gate. Blue's alternate-context
	 * code is user-mode native code, which runs with EE set (REASON). */
	if (g_pk_preempt_poll) {
		g_pk_preempt_site_poll = true;
		if (pk_alt_preempt(r, r->pc)) { g_pk_poll_preempts++; g_pk_preempt_site_poll = false; return; }
		g_pk_preempt_site_poll = false;
	}
	pk_deliver_mcr(r);
}

bool PkHandleTrap(powerpc_registers *r, uint32 opcode)
{
	if (!MachineProfileIsNewClassic())
		return false;
	const uint32 table = PK_LA_EMULATOR_CODE + PK_TRAP_TABLE_OFFSET;
	char what[160];
	/* Decode the slot from the trap's PC, as TBE's TrapVector does from SRR0:
	 * slot 14 is encoded `twi 31,r31,0xd` in both ROMs (S-C), so the immediate
	 * alone would misname it. A taken trap anywhere else is not a KCall. */
	if (r->pc - table > 0x40u || (r->pc & 3u) != 0) {
		snprintf(what, sizeof what, "trap word=%08x (not in the KCall table) task=%08x", opcode, g_pk_cur);
		pk_halt(what, r);
		return true;
	}
	const unsigned slot = (r->pc - table) >> 2;
	g_pk_slot_counts[slot]++;
	PkKtraceEvent("KCALL", slot, r->pc, r->lr, r->gpr, PK_LA_KERNEL_DATA, PK_ECB);
	if (g_pk_cur != PK_BLUE_TASK) {
		snprintf(what, sizeof what, "slot=%u KCall from MP task %08x (only blue owns the trap table)",
		         slot, g_pk_cur);
		pk_halt(what, r);
		return true;
	}
	if (slot == 0 && r->gpr[3] == 0 && g_pk_ctx == PK_CTX_SYSTEM) {
		/* ReturnFromException, r3 = 0 (resume the emulator): PC = [CB+0x84],
		 * r3 = [CB+0x94], r4 = [CB+0x9c]; every other GPR as the trap left it.
		 * REF: the step-0 hand-off dump (e8c0 -> e964 rows) and the KTRACE
		 * register changes across slot 0 on the product boot. */
		const uint32 to = ReadMacInt32(g_pk_cur_cb + 0x84);
		g_pk_slot0_resumes++;
		if (g_pk_slot0_resumes <= 4)
			fprintf(stderr, "[PK] slot0 ReturnFromException #%u r3=0 from %08x -> pc=%08x "
			        "r3=%08x r4=%08x t=%.3fs\n", g_pk_slot0_resumes, r->pc, to,
			        ReadMacInt32(g_pk_cur_cb + 0x94), ReadMacInt32(g_pk_cur_cb + 0x9c), pk_now() - g_pk_t0);
		r->gpr[3] = ReadMacInt32(g_pk_cur_cb + 0x94);
		r->gpr[4] = ReadMacInt32(g_pk_cur_cb + 0x9c);
		r->pc = to;
		pk_deliver_mcr(r);
		return true;
	}
	if (slot == 0 && r->gpr[3] >= 32 && r->gpr[3] < 256 && g_pk_ctx == PK_CTX_ALT) {
		/* ReturnFromException from the alternate context with an exception code
		 * (32..255): save the native context into its CB with the code in the
		 * Flags top byte and resume the emulator from the ECB, which then reads
		 * that byte. MixedMode uses r3=0xff for "native code calls 68k" (KTRACE:
		 * every slot-0 call from native code carries 0xff). */
		pk_save_cb(g_pk_cur_cb, r, r->lr);
		WriteMacInt8(g_pk_cur_cb + 0, (uint8)r->gpr[3]);
		pk_load_cb(PK_ECB, r);
		g_pk_ctx = PK_CTX_SYSTEM; g_pk_cur_cb = PK_ECB; g_pk_ctx_switches++;
		pk_deliver_mcr(r);
		return true;
	}
	if (slot == 1 && g_pk_ctx == PK_CTX_SYSTEM) {
		/* RunAlternateContext(r3 = CB, r4 = interrupt test mask): if CR has a
		 * pending-interrupt bit under r4, return to LR without switching;
		 * else save the emulator into the ECB (resume at LR, Flags top byte 0),
		 * point the new CB's trap-table cell at ours, load it (V=P: LA = PA). */
		if (r->cr.get() & r->gpr[4]) { r->pc = r->lr; return true; }
		const uint32 ncb = r->gpr[3];
		if (!pk_mapped(ncb, 0x300)) {
			snprintf(what, sizeof what, "slot=1 RunAlternateContext CB=%08x unmapped", ncb);
			pk_halt(what, r);
			return true;
		}
		/* PK-4 diagnostic (NS_PK_TRAPHIST): which 68k code calls into native
		 * (68k PC r24 at RunAlternateContext, and the native target CB pc). */
		if (pk_traphist_armed())
			pk_traphist_record_k1(r->gpr[24], r->gpr[1]);
		pk_save_cb(PK_ECB, r, r->lr);
		WriteMacInt8(PK_ECB + 0, 0);
		WriteMacInt32(ncb + 0x5c, table);
		pk_load_cb(ncb, r);
		g_pk_ctx = PK_CTX_ALT; g_pk_cur_cb = ncb; g_pk_ctx_switches++;
		return true;
	}
	if (slot == 3 && r->gpr[3] == 0x0a) {
		/* VMDispatch VMGetPhysicalPage(r4 = logical page): V=P, the same answer
		 * SheepShaver's fe0a_0a patch gives (`mr r3,r4`). Returns to LR. */
		r->gpr[3] = r->gpr[4];
		r->pc = r->lr;
		return true;
	}
	if (slot == 3 && r->gpr[3] == 0x02) {
		/* VMFinalInit: on the NK it write-protects the NK's own pages and
		 * returns 1. newclassic has no NK pages to protect; return 1 so the
		 * caller sees the same status (product: 1 call before [SYSV]). */
		fprintf(stderr, "[PK] slot3 VMFinalInit: no NK pages to protect, r3=1\n");
		r->gpr[3] = 1;
		r->pc = r->lr;
		return true;
	}
	if (slot == 3 && (r->gpr[3] == 0x11 || r->gpr[3] == 0x12)) {
		/* VMMakePageCacheable / VMMakePageNonCacheable(r4 = page). The host
		 * guest memory has no cache attributes (flat V=P, no HTAB), so the call
		 * changes nothing; the NK's VMReturn leaves r3 as passed and the 68k
		 * caller (0x5000a9e0) discards it. The product makes 32,780 of these
		 * before [SYSV] (oracle-ref3). REASON-class: no attribute is modelled. */
		static uint64 n = 0;
		if (n++ < 2)
			fprintf(stderr, "[PK] slot3 VMDispatch %#x (page cache attribute) page=%08x: no-op on the "
			        "flat host (receipt; further calls counted in slot3)\n", r->gpr[3], r->gpr[4]);
		r->pc = r->lr;
		return true;
	}
	if (slot == 4) {
		/* PrioritizeInterrupts: the emulator calls it (0x6806c4f0) when a posted
		 * hardware level carries the 0x80 "re-rank" flag. PK-2 posts no
		 * hardware level, so there is nothing to re-rank: return to the caller.
		 * REASON-class behaviour. */
		r->pc = r->lr;
		pk_deliver_mcr(r);
		return true;
	}
	if (slot == 8) {
		/* MPDispatch by trap (selector r0), the 68k-side path; returns to LR. */
		const uint32 lr = r->lr;
		const PkCallResult res = pk_mpcall(r, r->gpr[0]);
		if (res == PK_CALL_DONE) { r->pc = lr; pk_deliver_mcr(r); return true; }
		if (res == PK_CALL_SWITCHED) {
			/* blue suspended inside a 68k-side MPCall: it resumes at LR. */
			if (g_pk_blue_suspended) g_pk_blue.pc = lr;
			else if (g_pk_cur == PK_BLUE_TASK) r->pc = lr;
			return true;
		}
		snprintf(what, sizeof what, "slot=8 MPDispatch MPCall %u r3=%08x r4=%08x r5=%08x",
		         r->gpr[0], r->gpr[3], r->gpr[4], r->gpr[5]);
		pk_halt(what, r);
		return true;
	}
	snprintf(what, sizeof what, "slot=%u (%s) word=%08x r3=%08x r4=%08x r5=%08x ctx=%s", slot,
	         pk_slot_name(slot), opcode, r->gpr[3], r->gpr[4], r->gpr[5],
	         g_pk_ctx == PK_CTX_ALT ? "alt" : "system");
	pk_halt(what, r);
	return true;
}

bool PkHandleSyscall(powerpc_registers *r)
{
	if (!MachineProfileIsNewClassic())
		return false;
	g_pk_sc_counts[r->gpr[0] & 0xff]++;
	PkKtraceEvent("SC", r->gpr[0], r->pc + 4, r->lr, r->gpr, PK_LA_KERNEL_DATA, PK_ECB);
	const int32 sel = (int32)r->gpr[0];
	if (sel == -1) {
		/* PK-3/PK-4 diagnostic, NS_PK_TRAPHIST only: MixedMode native->68k call sites
		 * and native caller chain. WHY gated: a map insert on each of ~900k calls
		 * to READY is a measurable cost on the default New Classic path. */
		if (pk_traphist_armed())
			pk_traphist_record_mixed_and_chain(r->lr, r->gpr[3], r->gpr[1]);
		/* sc -1 (MixedMode's "am I blue?" query): r0 nonzero (0x00010000) for the
		 * blue task, 0 otherwise, cr0 set from r0. MixedMode's native caller
		 * branches on it to choose the 68k path; every boot from PK-1 on
		 * exercises it (~900k calls to READY, PK-12). */
		r->gpr[0] = g_pk_cur == PK_BLUE_TASK ? 0x00010000u : 0;
		pk_set_cr0(r, (int32)r->gpr[0]);
		r->pc += 4;
		return true;
	}
	if (sel == -2) {
		/* sc -2: r0 = the current task's label, the word MPCall 63 sets and
		 * MPCurrentTaskID returns in r4. MPLibrary's caller (0x500cf4f0) treats
		 * it as its per-task environment pointer and fails with -29298 when it is
		 * 0 (PK-1 run7). cr0 is returned clear (INFERRED; the caller at
		 * 0x500d6d20 ignores cr0). */
		pk_objs_init();
		pk_set_cr0(r, 0);
		r->gpr[0] = pk_cur_label();
		r->pc += 4;
		return true;
	}
	if (sel >= 0) {
		const PkCallResult res = pk_mpcall(r, (uint32)sel);
		if (res == PK_CALL_DONE) { r->pc += 4; return true; }
		if (res == PK_CALL_SWITCHED) return true;
	}
	char what[160];
	snprintf(what, sizeof what, "sel=%d (sc r0=%08x) r3=%08x r4=%08x r5=%08x r6=%08x r7=%08x ctx=%s task=%08x",
	         sel, r->gpr[0], r->gpr[3], r->gpr[4], r->gpr[5], r->gpr[6], r->gpr[7],
	         g_pk_ctx == PK_CTX_ALT ? "alt" : "system", g_pk_cur);
	pk_halt(what, r);
	return true;
}

/* ==========================================================================
 *  PK-1 item 1: defined-answer device region (newclassic only)
 *
 *  The retail reset code writes VIA1 through $1D4 on every identity arm
 *  (0x50000402 -> 0x500004a8) and the authentic identity programs the
 *  interrupt controller at HWInfo+0x18. newclassic has no device models.
 *  The mac-io container [0xf3000000, 0xf3080000) is answered by ONE latch
 *  region on the existing MMIO bus routing: a write stores the bytes, a read
 *  returns the last bytes written (initially 0). It is deliberately NOT a
 *  6522, Cuda or OpenPIC model: no timers, no interrupt flags, no shift
 *  register handshake. Plain terms: hardware the ROM writes but never needs
 *  an answer from is absorbed and counted; a ROM loop that waits on a device
 *  status bit will spin, and the [PK-HB] heartbeat names its 68k PC, which is
 *  the next decision (HLE at that hook site), not a silent pass.
 *  Every first touch of a sub-block and the first 48 distinct (68k pc, reg)
 *  accesses print [PK-DEV]; per-sub-block counts print at halt/fault/exit.
 * ========================================================================== */
enum { PK_MACIO_BASE = 0xf3000000u, PK_MACIO_SIZE = 0x80000u };
static uint8 g_pk_macio[PK_MACIO_SIZE];
static uint64 g_pk_romhi_reads = 0, g_pk_romhi_writes = 0;	/* PK-11 ROM high shadow, below */
struct PkDevBlock { const char *name; uint32 lo, hi; uint64 rd, wr; bool seen; };
static PkDevBlock g_pk_dev_blocks[] = {
	{ "via1(cuda)",  0x16000, 0x18000, 0, 0, false },
	{ "openpic",     0x40000, 0x80000, 0, 0, false },
	{ "macio-other", 0x00000, 0x80000, 0, 0, false },   /* catch-all, keep last */
};
static unsigned g_pk_dev_logged = 0;
static PkDevBlock *pk_dev_block(uint32 off)
{
	for (size_t i = 0; i + 1 < sizeof(g_pk_dev_blocks) / sizeof(g_pk_dev_blocks[0]); i++)
		if (off >= g_pk_dev_blocks[i].lo && off < g_pk_dev_blocks[i].hi)
			return &g_pk_dev_blocks[i];
	return &g_pk_dev_blocks[sizeof(g_pk_dev_blocks) / sizeof(g_pk_dev_blocks[0]) - 1];
}
static void pk_dev_note(PkDevBlock *b, bool wr, uint32 addr, unsigned size, uint64 v)
{
	const uint32 last_r24 = pk_last_68k_pc();
	if (!b->seen) {
		b->seen = true;
		fprintf(stderr, "[PK-DEV] first touch of %s by %s at %08x size=%u value=%llx "
		        "68k_pc~%08x (latch answer)\n", b->name, wr ? "write" : "read", addr, size,
		        (unsigned long long)v, last_r24);
	}
	if (g_pk_dev_logged < 48) {
		g_pk_dev_logged++;
		fprintf(stderr, "[PK-DEV] #%u %s %s %08x size=%u value=%llx 68k_pc~%08x\n",
		        g_pk_dev_logged, b->name, wr ? "W" : "R", addr, size,
		        (unsigned long long)v, last_r24);
	}
}
static uint64_t pk_macio_read(void *, uint32_t addr, unsigned size)
{
	const uint32 off = addr - PK_MACIO_BASE;
	uint64 v = 0;
	for (unsigned i = 0; i < size && off + i < PK_MACIO_SIZE; i++)
		v = (v << 8) | g_pk_macio[off + i];
	PkDevBlock *b = pk_dev_block(off);
	b->rd++;
	pk_dev_note(b, false, addr, size, v);
	return v;
}
static void pk_macio_write(void *, uint32_t addr, unsigned size, uint64_t v)
{
	const uint32 off = addr - PK_MACIO_BASE;
	for (unsigned i = 0; i < size && off + i < PK_MACIO_SIZE; i++)
		g_pk_macio[off + i] = (uint8)(v >> (8 * (size - 1 - i)));
	PkDevBlock *b = pk_dev_block(off);
	b->wr++;
	pk_dev_note(b, true, addr, size, v);
}

void pk_snapshot_kernel_stats(PkKernelStatsSnapshot *out)
{
	out->ctx_is_alt = (g_pk_ctx == PK_CTX_ALT);
	out->cur_task = g_pk_cur;
	out->ctx_switches = g_pk_ctx_switches;
	out->task_switches = g_pk_task_switches;
	out->mp_task_runs = g_pk_mp_task_runs;
	out->objects_count = g_pk_objs.size();
	out->next_index = g_pk_next_index;
	out->blue_blocking = g_pk_blue_blocking;
	out->timer_fires = g_pk_timer_fires;
	memcpy(out->mp_counts, g_pk_mp_counts, sizeof out->mp_counts);
	out->swi_posted = g_pk_swi_posted;
	out->swi_acked = g_pk_swi_acked;
	out->mcr_delivered = g_pk_mcr_delivered;
	out->mcr_pending = g_pk_mcr;
	out->vec_enabled = g_pk_vec_save_on;
	out->vec_cb_entries = g_pk_cb_vec.size();
	out->vec_stats = g_pk_vec_stats;
	out->tasks.clear();
	for (std::map<uint32, PkTask>::const_iterator it = g_pk_tasks.begin(); it != g_pk_tasks.end(); ++it) {
		PkTaskSummary s;
		s.id = it->first;
		s.state = (int)it->second.state;
		s.runs = it->second.runs;
		s.pc = it->second.pc;
		s.wait_cls = it->second.wait_cls;
		s.wait_id = it->second.wait_id;
		out->tasks.push_back(s);
	}
	out->forges = g_pk_forges;
	memcpy(out->slot_counts, g_pk_slot_counts, sizeof out->slot_counts);
	out->slot0_resumes = g_pk_slot0_resumes;
	memcpy(out->sc_counts, g_pk_sc_counts, sizeof out->sc_counts);
	out->preempts = g_pk_preempts;
	out->romhi_reads = g_pk_romhi_reads;
	out->romhi_writes = g_pk_romhi_writes;
	out->macio_base = PK_MACIO_BASE;
	out->dev_blocks.clear();
	for (size_t i = 0; i < sizeof(g_pk_dev_blocks) / sizeof(g_pk_dev_blocks[0]); i++) {
		PkDevBlockSnapshot d;
		d.name = g_pk_dev_blocks[i].name;
		d.lo = g_pk_dev_blocks[i].lo;
		d.hi = g_pk_dev_blocks[i].hi;
		d.rd = g_pk_dev_blocks[i].rd;
		d.wr = g_pk_dev_blocks[i].wr;
		out->dev_blocks.push_back(d);
	}
}

/* #2851 PK-11: the ROM high shadow [0xFFC00000, 0xFFFFFFF0).
 *
 * WHY (technical): Apple Menu Options' INIT (System 9.2.2, disk-apps-922) calls
 * its own A5 glue (load a5 from a code cell the INIT fills only later in the
 * same install routine) on every boot, before that cell is set, so its
 * default-prefs code runs with a5 = 0 and stores to -0x21c(a5) = 0xfffffde4 and
 * nearby (VERIFIED static on the PK-10 run13 dump: glue 0x00ef6fb0, cell
 * 0x00ef6588 = 0 on disk and in RAM; the store is 0x00efc1b2). On a Power Mac
 * that address is the top of the 4 MB ROM window at 0xFFC00000; the product
 * maps the same window (main_unix.cpp NATMEM_EMU "ROM high-shadow mirror", ROM@
 * 0x50000000) and newclassic did not, so the store killed the host.
 * Semantics here: reads return the ROM bytes (the window IS the ROM, REF: the
 * product's alias and LOWMEM[4]'s 0xffc00000 ROM base); writes are DROPPED and
 * counted, as the emulator's always-on ROM write-protection drops ROM writes
 * (sheepshaver_glue.cpp "Ignore writes to ROM"). The product's alias is
 * writable, so the product lets these bytes land in its ROM image tail: that
 * difference is REASON, named in the receipt.
 * WHY (plain): one old extension writes through a null pointer into ROM space
 * at every startup; real Macs and the product shrug it off, newclassic died.
 * LIMITS (do not widen without evidence): only this window; the last 16 bytes
 * stay unmapped because a region may not end at 2^32 in this bus; nothing below
 * 0xFFC00000 changes; NS_PK_ROM_HISHADOW=0 restores the fatal host fault. It does
 * not make the guest's pointer right: the INIT still reads ROM where it wrote. */
enum : uint32 { PK_ROMHI_BASE = 0xffc00000u, PK_ROMHI_SIZE = 0x003ffff0u };
static uint64_t pk_romhi_read(void *, uint32_t addr, unsigned size)
{
	uint64_t v = 0;
	for (unsigned i = 0; i < size; i++)
		v = (v << 8) | ReadMacInt8(ROMBase + (addr - PK_ROMHI_BASE) + i);
	g_pk_romhi_reads++;
	return v;
}
static void pk_romhi_write(void *, uint32_t addr, unsigned size, uint64_t v)
{
	const uint64 n = ++g_pk_romhi_writes;
	if (n <= 8 || (n & (n - 1)) == 0)
		fprintf(stderr, "[PK-ROMHI] write DROPPED ea=%08x size=%u value=%llx #%llu "
		        "(ROM is read-only here; the product's alias would keep it)\n", addr, size,
		        (unsigned long long)v, (unsigned long long)n);
}
static bool pk_romhi_enabled(void)
{
	const char *e = getenv("NS_PK_ROM_HISHADOW");
	return !(e && strcmp(e, "0") == 0);
}

bool PkRegisterDevices(void)
{
	if (!MachineProfileIsNewClassic())
		return true;
	ADBSetPointerSettleHook(pk_cursor_settle);	/* #2851: see pk_cursor_settle */
	/* Same reservation the newworld bus makes: the container stays PROT_NONE
	 * so JIT accesses Mach-fault into the bus; the interpreter routes through
	 * ppc_data_mmio_* directly. */
	void *want = Mac2HostAddr(PK_MACIO_BASE);
	void *got = mmap(want, PK_MACIO_SIZE, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	if (got != want) {
		fprintf(stderr, "[PK-DEV] FATAL: cannot reserve mac-io container at %p\n", want);
		return false;
	}
	static const MMIODevice dev = { "pk-macio-latch", NULL, pk_macio_read, pk_macio_write, NULL };
	if (!MMIOBusRegister(PK_MACIO_BASE, PK_MACIO_SIZE, MMIO_TRAPPED, &dev)) {
		fprintf(stderr, "[PK-DEV] FATAL: MMIO region registration failed\n");
		return false;
	}
	if (pk_romhi_enabled()) {
		/* Hint, not MAP_FIXED: an existing mapping there is left alone and the
		 * window stays absent (fail-closed: the old fatal fault). */
		void *rwant = Mac2HostAddr(PK_ROMHI_BASE);
		void *rgot = mmap(rwant, PK_ROMHI_SIZE, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		static const MMIODevice romhi = { "pk-rom-hishadow", NULL, pk_romhi_read, pk_romhi_write, NULL };
		if (rgot != rwant) {
			if (rgot != MAP_FAILED) munmap(rgot, PK_ROMHI_SIZE);
			fprintf(stderr, "[PK-ROMHI] NOT INSTALLED: host range at %p is taken\n", rwant);
		} else if (!MMIOBusRegister(PK_ROMHI_BASE, PK_ROMHI_SIZE, MMIO_TRAPPED_SPARSE, &romhi)) {
			fprintf(stderr, "[PK-ROMHI] NOT INSTALLED: MMIO registration refused\n");
		} else {
			fprintf(stderr, "[PK-ROMHI] ROM high shadow [%08x..%08x) INSTALLED: reads = ROM@%08x, "
			        "writes dropped (NS_PK_ROM_HISHADOW=0 opts out)\n", PK_ROMHI_BASE,
			        PK_ROMHI_BASE + PK_ROMHI_SIZE, (uint32)ROMBase);
		}
	} else {
		fprintf(stderr, "[PK-ROMHI] off (NS_PK_ROM_HISHADOW=0)\n");
	}
	MMIOBusActivate();
	fprintf(stderr, "[PK-DEV] mac-io [%08x..%08x) = LATCH (reads return last write, init 0; "
	        "no 6522/Cuda/OpenPIC semantics); sub-blocks counted: via1 f3016000, openpic "
	        "f3040000, other\n", PK_MACIO_BASE, PK_MACIO_BASE + PK_MACIO_SIZE);
	return true;
}

/* ---- Whole-machine VM snapshot serialization for PseudoKernel ---- */

static void pk_task_to_snapshot(const PkTask &src, SsPkTaskSnapshot *dst)
{
	memset(dst, 0, sizeof(*dst));
	dst->id = src.id;
	dst->state = (uint32_t)src.state;
	for (unsigned i = 0; i < 32u; ++i) {
		dst->gpr[i] = src.gpr[i];
		dst->fpr[i] = src.fpr[i];
	}
	dst->cr = src.cr;
	dst->xer = src.xer;
	dst->lr = src.lr;
	dst->ctr = src.ctr;
	dst->pc = src.pc;
	dst->msr = src.msr;
	dst->fpscr = src.fpscr;
	for (unsigned i = 0; i < 32u; ++i) {
		dst->vr[i][0] = src.vec.vr[i][0];
		dst->vr[i][1] = src.vec.vr[i][1];
	}
	dst->vscr = src.vec.vscr;
	dst->vrsave = src.vec.vrsave;
	dst->wait_cls = src.wait_cls;
	dst->wait_id = src.wait_id;
	dst->wait_deadline = src.wait_deadline;
	dst->code = src.code;
	dst->toc = src.toc;
	dst->r12 = src.r12;
	dst->lr0 = src.lr0;
	dst->term_q = src.term_q;
	dst->runs = src.runs;
}

static void pk_task_from_snapshot(const SsPkTaskSnapshot &src, PkTask *dst)
{
	*dst = PkTask();
	dst->id = src.id;
	dst->state = (PkTaskState)src.state;
	for (unsigned i = 0; i < 32u; ++i) {
		dst->gpr[i] = src.gpr[i];
		dst->fpr[i] = src.fpr[i];
	}
	dst->cr = src.cr;
	dst->xer = src.xer;
	dst->lr = src.lr;
	dst->ctr = src.ctr;
	dst->pc = src.pc;
	dst->msr = src.msr;
	dst->fpscr = src.fpscr;
	for (unsigned i = 0; i < 32u; ++i) {
		dst->vec.vr[i][0] = src.vr[i][0];
		dst->vec.vr[i][1] = src.vr[i][1];
	}
	dst->vec.vscr = src.vscr;
	dst->vec.vrsave = src.vrsave;
	dst->wait_cls = src.wait_cls;
	dst->wait_id = src.wait_id;
	dst->wait_deadline = src.wait_deadline;
	dst->code = src.code;
	dst->toc = src.toc;
	dst->r12 = src.r12;
	dst->lr0 = src.lr0;
	dst->term_q = src.term_q;
	dst->runs = src.runs;
}

bool ss_pk_capture_struct(SsPseudoKernelSnapshot *out)
{
	if (!out)
		return false;
	*out = SsPseudoKernelSnapshot();
	const bool active = MachineProfileIsNewClassic();
	out->active = active ? 1u : 0u;
	out->arena_mapped = g_pk_arena_mapped ? 1u : 0u;
	out->kdp_addr = PK_LA_KERNEL_DATA;
	out->edp_addr = PK_LA_EMULATOR_DATA;
	out->ecb_addr = PK_ECB;
	out->arena_base = PK_ARENA_BASE;
	out->arena_size = PK_ARENA_SIZE;
	if (!active)
		return true;

	out->objs_ready = g_pk_objs_ready ? 1u : 0u;
	out->blue_suspended = g_pk_blue_suspended ? 1u : 0u;
	out->vbl_due = g_pk_vbl_due ? 1u : 0u;
	out->vbl_posted = g_pk_vbl_posted ? 1u : 0u;
	out->ctx = (g_pk_ctx == PK_CTX_ALT) ? 1u : 0u;
	out->cur_cb = g_pk_cur_cb;
	out->cur_task = g_pk_cur;
	out->blue_pid = g_pk_blue_pid;
	out->next_index = g_pk_next_index;
	out->rr_last = g_pk_rr_last;
	out->mcr = g_pk_mcr;
	out->blue_deadline = g_pk_blue_deadline;
	out->blue_spinning = g_pk_blue_spinning;
	out->next_due = g_pk_next_due;
	pk_task_to_snapshot(g_pk_blue, &out->blue_task);

	/* Capture live CB vector entries in sorted cb_addr order, pruning any keys
	 * evicted by PkCbVecStore's capacity cap. */
	for (std::set<uint32>::iterator it = g_pk_cb_vec_keys.begin();
	     it != g_pk_cb_vec_keys.end(); ) {
		if (!g_pk_cb_vec.contains(*it)) {
			std::set<uint32>::iterator dead = it++;
			g_pk_cb_vec_keys.erase(dead);
			continue;
		}
		SsPkVecEntry entry;
		memset(&entry, 0, sizeof(entry));
		entry.cb_addr = *it;
		if (g_pk_cb_vec.load(*it, entry.vr, &entry.vscr, &entry.vrsave, NULL))
			out->cb_vecs.push_back(entry);
		++it;
	}

	out->tasks.reserve(g_pk_tasks.size());
	for (std::map<uint32, PkTask>::const_iterator it = g_pk_tasks.begin();
	     it != g_pk_tasks.end(); ++it) {
		SsPkTaskSnapshot ts;
		pk_task_to_snapshot(it->second, &ts);
		ts.id = it->first;
		out->tasks.push_back(ts);
	}

	out->objs.reserve(g_pk_objs.size());
	for (std::map<uint32, PkObj>::const_iterator it = g_pk_objs.begin();
	     it != g_pk_objs.end(); ++it) {
		const PkObj &src = it->second;
		SsPkObjSnapshot dst;
		dst.id = it->first;
		dst.cls = src.cls;
		dst.owner = src.owner;
		dst.a = src.a;
		dst.b = src.b;
		dst.c = src.c;
		dst.d = src.d;
		dst.e = src.e;
		dst.tq = src.tq;
		dst.tm1 = src.tm1;
		dst.tm2 = src.tm2;
		dst.tm3 = src.tm3;
		dst.tsem = src.tsem;
		dst.tev = src.tev;
		dst.tflags = src.tflags;
		dst.keep = src.keep ? 1u : 0u;
		dst.deadline = src.deadline;
		dst.ttime = src.ttime;
		dst.msgs.reserve(src.q.size());
		for (size_t m = 0; m < src.q.size(); ++m) {
			SsPkMsgSnapshot msg;
			msg.w1 = src.q[m].w1;
			msg.w2 = src.q[m].w2;
			msg.w3 = src.q[m].w3;
			dst.msgs.push_back(msg);
		}
		out->objs.push_back(dst);
	}

	out->macio.assign(g_pk_macio, g_pk_macio + PK_MACIO_SIZE);
	return ss_snapshot_pk_validate(out);
}

bool ss_pk_restore_struct(const SsPseudoKernelSnapshot *in)
{
	if (!in || !ss_snapshot_pk_validate(in))
		return false;
	const bool active = MachineProfileIsNewClassic();
	if ((in->active != 0u) != active)
		return false;
	if (!active)
		return true;
	if (in->kdp_addr != PK_LA_KERNEL_DATA ||
	    in->edp_addr != PK_LA_EMULATOR_DATA ||
	    in->ecb_addr != PK_ECB ||
	    in->arena_base != PK_ARENA_BASE ||
	    in->arena_size != PK_ARENA_SIZE)
		return false;

	g_pk_arena_mapped = (in->arena_mapped != 0u);
	g_pk_objs_ready = (in->objs_ready != 0u);
	g_pk_blue_suspended = (in->blue_suspended != 0u);
	g_pk_vbl_due = (in->vbl_due != 0u);
	g_pk_vbl_posted = (in->vbl_posted != 0u);
	g_pk_ctx = (in->ctx != 0u) ? PK_CTX_ALT : PK_CTX_SYSTEM;
	g_pk_cur_cb = in->cur_cb;
	g_pk_cur = in->cur_task;
	g_pk_blue_pid = in->blue_pid;
	g_pk_next_index = in->next_index;
	g_pk_rr_last = in->rr_last;
	g_pk_mcr = in->mcr;
	g_pk_blue_deadline = in->blue_deadline;
	g_pk_blue_spinning = in->blue_spinning;
	g_pk_next_due = in->next_due;
	pk_task_from_snapshot(in->blue_task, &g_pk_blue);

	g_pk_cb_vec = PkCbVecStore();
	g_pk_cb_vec_keys.clear();
	for (size_t i = 0; i < in->cb_vecs.size(); ++i) {
		const SsPkVecEntry &v = in->cb_vecs[i];
		g_pk_cb_vec.save(v.cb_addr, PK_ECB, g_pk_cur_cb,
		                 v.vr, v.vscr, v.vrsave, NULL);
		g_pk_cb_vec_keys.insert(v.cb_addr);
	}

	g_pk_tasks.clear();
	for (size_t i = 0; i < in->tasks.size(); ++i) {
		PkTask t;
		pk_task_from_snapshot(in->tasks[i], &t);
		g_pk_tasks[in->tasks[i].id] = t;
	}

	g_pk_objs.clear();
	for (size_t i = 0; i < in->objs.size(); ++i) {
		const SsPkObjSnapshot &src = in->objs[i];
		PkObj o = {};
		o.cls = src.cls;
		o.owner = src.owner;
		o.a = src.a;
		o.b = src.b;
		o.c = src.c;
		o.d = src.d;
		o.e = src.e;
		o.tq = src.tq;
		o.tm1 = src.tm1;
		o.tm2 = src.tm2;
		o.tm3 = src.tm3;
		o.tsem = src.tsem;
		o.tev = src.tev;
		o.tflags = src.tflags;
		o.keep = (src.keep != 0u);
		o.deadline = src.deadline;
		o.ttime = src.ttime;
		for (size_t m = 0; m < src.msgs.size(); ++m) {
			PkMsg msg;
			msg.w1 = src.msgs[m].w1;
			msg.w2 = src.msgs[m].w2;
			msg.w3 = src.msgs[m].w3;
			o.q.push_back(msg);
		}
		g_pk_objs[src.id] = o;
	}

	if (in->macio.size() == PK_MACIO_SIZE)
		memcpy(g_pk_macio, &in->macio[0], PK_MACIO_SIZE);
	else
		memset(g_pk_macio, 0, PK_MACIO_SIZE);
	return true;
}

extern "C" bool ss_pk_save(uint8_t *buf, size_t cap, size_t *out_len)
{
	SsPseudoKernelSnapshot snap;
	if (!ss_pk_capture_struct(&snap))
		return false;
	return ss_snapshot_pk_encode(&snap, buf, cap, out_len);
}

extern "C" bool ss_pk_load(const uint8_t *buf, size_t len)
{
	SsPseudoKernelSnapshot snap;
	if (!ss_snapshot_pk_decode(buf, len, &snap))
		return false;
	return ss_pk_restore_struct(&snap);
}
