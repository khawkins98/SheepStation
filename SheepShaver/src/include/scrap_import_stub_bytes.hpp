// #3741 trigger 2: the GetScrap trap stub that replays a host-staged clipboard
// import as ordinary guest code. Shared byte for byte by the sealed ROM-compat
// plan (rom_compat_plan.hpp) and the legacy PatchROM writer (rom_patches.cpp),
// so the two publication paths cannot drift.
//
// WHY. The old stub was `EMUL_OP GET_SCRAP; JMP <ROM GetScrap>`, and the
// EmulOp itself ran ZeroScrap/PutScrap (and Script Manager lookups) as nested
// Execute68k calls at execute depth 2. At that depth the NewWorld interrupt
// path defers DEC and external interrupts until the EmulOp returns. A large
// nested PutScrap (57,674 bytes of 'utxt' from a 28,837-character copy) waited
// on work that needs one of those deferred interrupts, so it never returned
// ([NESTED-STUCK] depth=2 pending dec=1 ext=1, PR #3746). This happened with
// guest VM on AND off (ns3741s before-vmoff-1), so it is not only a VM page-in;
// which service the PutScrap waited on is SUSPECTED, not measured.
//
// INVARIANT. Every OP_GET_SCRAP step below is host-only: it reads the host
// pasteboard, converts or copies bytes, and returns. ScriptUtil, ZeroScrap,
// NewPtrSysClear, PutScrap and DisposePtr are A-line traps executed by this
// stub at the GetScrap trap's own depth, with interrupts live. The clipboard
// import path runs no guest code inside an EmulOp; clip_macosx64.mm refuses
// (and logs) any nested call attempted while it converts.
//
// CONTRACT PRESERVED. GetScrap is a Pascal toolbox function
//   GetScrap(hDest: Handle; theType: ResType; VAR offset: LONGINT): LONGINT
// so the caller's arguments and result slot sit above the return address. The
// stub saves D0-D2/A0-A1 (the toolbox scratch set; saved anyway so no
// dispatcher-supplied value is lost), balances every push it makes, and
// restores SP to its entry value before `JMP <ROM GetScrap>`: the ROM routine
// sees exactly the stack and registers the trap dispatcher gave the stub.
//
// PROTOCOL. Each EmulOp is entered with D1 = step and D2 = kScrapImportMagic.
// The host refuses any OP_GET_SCRAP without the magic (fail closed: no import,
// no nested call), so a stray or legacy 8-byte stub can never run a step.
//   STAGE   -> D0 != 0 when the host pasteboard changed (nothing converted yet)
//   CONVERT (D0 = smSysScript, A0 = smRegionCode, fetched by this stub)
//           -> host converts the pasteboard into a staged list; D0 = count
//   NEXT    -> D0 = byte length of the next item, 0 when the list is exhausted
//   FILL    (A0 = NewPtrSysClear block or NIL) -> D0 = 1, D1 = length,
//           D2 = type when the bytes were copied; D0 = 0 when the item is
//           skipped (allocation failure or an unwritable page; bounded log)
//   DONE    (D0 = PutScrap result) -> host records the outcome
//   FINISH  -> host prints the [CLIPBOARD] host import receipt, clears state
// As before, a changed pasteboard always zeroes the guest scrap (ZeroScrap)
// even when nothing converts.
//
// BOUNDS / NOT ESTABLISHED. This covers only the GetScrap import path. Other
// EmulOps that still nest guest calls (the PutScrap export path among them)
// are listed in the #3741 PR body; this stub says nothing about them. A
// NewPtrSysClear failure skips that one item: PutScrap is never called for it,
// so no half-written scrap entry is created.
#ifndef NEWSHEEP_SCRAP_IMPORT_STUB_BYTES_HPP
#define NEWSHEEP_SCRAP_IMPORT_STUB_BYTES_HPP
#include <cstdint>
#include <vector>

// Relocated stub home: 0x2fd000..0x2fd100 is zero/'kckc' filler in every
// decoded ROM in the local inventory (NewWorld 1.1 through 10.2.1 and the 9.2.2
// universal image), lies between PUT_SCRAP's 0x40 window (ends 0x2fd000) and
// the old 8-byte GetScrap slot at 0x2fd100, and stays clear of the AddrMap
// allocation that starts at 0x2fd118.
static const uint32_t kScrapImportStubOffset = 0x2fd000u;
static const uint32_t kScrapImportStubValidation = 0x100u;
static const uint32_t kScrapImportStubSize = 0xa0u;

static const uint32_t kScrapImportMagic = 0x4e534350u;	// 'NSCP'
enum {
	kScrapImportStepStage = 0,
	kScrapImportStepConvert = 1,
	kScrapImportStepNext = 2,
	kScrapImportStepFill = 3,
	kScrapImportStepDone = 4,
	kScrapImportStepFinish = 5
};
// Offsets of the EmulOp words inside the stub (pinned by the plan test).
static const uint32_t kScrapImportEmulOpOffsets[6] = {0x0c, 0x3c, 0x4c, 0x60, 0x7e, 0x92};

// emul_opcode: the OP_GET_SCRAP EmulOp word. rom_get_scrap: absolute guest
// address of the ROM's own GetScrap routine (the stub's tail JMP target).
inline std::vector<uint8_t> ScrapImportStubBytes(uint16_t emul_opcode, uint32_t rom_get_scrap)
{
	const uint8_t eh = (uint8_t)(emul_opcode >> 8), el = (uint8_t)emul_opcode;
	const uint8_t m0 = (uint8_t)(kScrapImportMagic >> 24), m1 = (uint8_t)(kScrapImportMagic >> 16),
	              m2 = (uint8_t)(kScrapImportMagic >> 8), m3 = (uint8_t)kScrapImportMagic;
	const uint8_t j0 = (uint8_t)(rom_get_scrap >> 24), j1 = (uint8_t)(rom_get_scrap >> 16),
	              j2 = (uint8_t)(rom_get_scrap >> 8), j3 = (uint8_t)rom_get_scrap;
	const uint8_t body[] = {
		/* 00 */ 0x48,0xe7,0xe0,0xc0,             // movem.l d0-d2/a0-a1,-(sp)
		/* 04 */ 0x72,kScrapImportStepStage,      // moveq   #STAGE,d1
		/* 06 */ 0x24,0x3c,m0,m1,m2,m3,           // move.l  #'NSCP',d2
		/* 0c */ eh,el,                           // EMUL_OP: pasteboard changed?
		/* 0e */ 0x4a,0x80,                       // tst.l   d0
		/* 10 */ 0x67,0x00,0x00,0x82,             // beq.w   done (0x94)
		/* 14 */ 0x59,0x8f,                       // subq.l  #4,sp
		/* 16 */ 0x3f,0x3c,0x00,0x12,             // move.w  #smSysScript,-(sp)
		/* 1a */ 0x2f,0x3c,0x84,0x02,0x00,0x08,   // move.l  #$84020008,-(sp)
		/* 20 */ 0xa8,0xb5,                       // _ScriptUtil (GetScriptManagerVariable)
		/* 22 */ 0x59,0x8f,                       // subq.l  #4,sp
		/* 24 */ 0x3f,0x3c,0x00,0x28,             // move.w  #smRegionCode,-(sp)
		/* 28 */ 0x2f,0x3c,0x84,0x02,0x00,0x08,   // move.l  #$84020008,-(sp)
		/* 2e */ 0xa8,0xb5,                       // _ScriptUtil
		/* 30 */ 0x20,0x5f,                       // movea.l (sp)+,a0      ; region
		/* 32 */ 0x20,0x1f,                       // move.l  (sp)+,d0      ; system script
		/* 34 */ 0x72,kScrapImportStepConvert,    // moveq   #CONVERT,d1
		/* 36 */ 0x24,0x3c,m0,m1,m2,m3,           // move.l  #'NSCP',d2
		/* 3c */ eh,el,                           // EMUL_OP: host converts, stages list
		/* 3e */ 0x59,0x8f,                       // subq.l  #4,sp         ; ZeroScrap result
		/* 40 */ 0xa9,0xfc,                       // _ZeroScrap
		/* 42 */ 0x58,0x8f,                       // addq.l  #4,sp
		/* 44 loop: */
		/* 44 */ 0x72,kScrapImportStepNext,       // moveq   #NEXT,d1
		/* 46 */ 0x24,0x3c,m0,m1,m2,m3,           // move.l  #'NSCP',d2
		/* 4c */ eh,el,                           // EMUL_OP -> d0 = length or 0
		/* 4e */ 0x4a,0x80,                       // tst.l   d0
		/* 50 */ 0x67,0x00,0x00,0x38,             // beq.w   finish (0x8a)
		/* 54 */ 0xa7,0x1e,                       // _NewPtrSysClear (d0 size -> a0)
		/* 56 */ 0x2f,0x08,                       // move.l  a0,-(sp)      ; keep block
		/* 58 */ 0x72,kScrapImportStepFill,       // moveq   #FILL,d1
		/* 5a */ 0x24,0x3c,m0,m1,m2,m3,           // move.l  #'NSCP',d2
		/* 60 */ eh,el,                           // EMUL_OP -> d0 ok, d1 len, d2 type
		/* 62 */ 0x4a,0x80,                       // tst.l   d0
		/* 64 */ 0x67,0x00,0x00,0x1a,             // beq.w   dispose (0x80): skipped
		/* 68 */ 0x59,0x8f,                       // subq.l  #4,sp         ; PutScrap result
		/* 6a */ 0x2f,0x01,                       // move.l  d1,-(sp)      ; length
		/* 6c */ 0x2f,0x02,                       // move.l  d2,-(sp)      ; theType
		/* 6e */ 0x2f,0x2f,0x00,0x0c,             // move.l  12(sp),-(sp)  ; source = block
		/* 72 */ 0xa9,0xfe,                       // _PutScrap
		/* 74 */ 0x20,0x1f,                       // move.l  (sp)+,d0      ; result
		/* 76 */ 0x72,kScrapImportStepDone,       // moveq   #DONE,d1
		/* 78 */ 0x24,0x3c,m0,m1,m2,m3,           // move.l  #'NSCP',d2
		/* 7e */ eh,el,                           // EMUL_OP (record result)
		/* 80 dispose: */
		/* 80 */ 0x20,0x5f,                       // movea.l (sp)+,a0
		/* 82 */ 0x20,0x08,                       // move.l  a0,d0         ; NIL?
		/* 84 */ 0x67,0x02,                       // beq.s   0x88
		/* 86 */ 0xa0,0x1f,                       // _DisposePtr
		/* 88 */ 0x60,0xba,                       // bra.s   loop (0x44)
		/* 8a finish: */
		/* 8a */ 0x72,kScrapImportStepFinish,     // moveq   #FINISH,d1
		/* 8c */ 0x24,0x3c,m0,m1,m2,m3,           // move.l  #'NSCP',d2
		/* 92 */ eh,el,                           // EMUL_OP (receipt)
		/* 94 done: */
		/* 94 */ 0x4c,0xdf,0x03,0x07,             // movem.l (sp)+,d0-d2/a0-a1
		/* 98 */ 0x4e,0xf9,j0,j1,j2,j3,           // jmp     <ROM GetScrap>
		/* 9e */ 0x4e,0x71                        // nop (pads to a long boundary)
	};
	static_assert(sizeof body == kScrapImportStubSize, "GetScrap import stub reservation");
	static_assert(kScrapImportStubSize <= kScrapImportStubValidation, "stub fits its window");
	return std::vector<uint8_t>(body, body + sizeof body);
}
#endif
