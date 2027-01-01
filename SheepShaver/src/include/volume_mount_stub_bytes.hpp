// Runtime PBMountVol continuation. A runtime Work Disk request was measured
// stuck inside nested PBMountVol, with an async _Read consumer still observing
// ioResult == 1. Its authentic completion producer remains unproven: moving the
// call out of the host EmulOp does not establish an IRQ root cause or a live fix.
// This separate 0x80-byte reservation is above the 0x2fd840 IRQ stub and below
// the next 4 KiB ROM page. The planner and legacy writer both validate filler;
// it shares the established ROM fetch mapping, not clipboard-owned storage.
// The optional OS 9.3 installer CD eject also needs depth one. Its separate
// entry shares DONE and cleanup without changing any mount instructions.
// D3:D4 is the request ID, D5 the boot generation; A2 owns the guest PB. These
// are preserved by OS traps. The host saves the post-idle register continuation;
// this stub saves CCR on the guest stack and restores it before FINISH restores
// registers/PC. No host stack allocation survives an EmulOp return.
#ifndef NEWSHEEP_VOLUME_MOUNT_STUB_BYTES_HPP
#define NEWSHEEP_VOLUME_MOUNT_STUB_BYTES_HPP
#include <cstdint>
#include <vector>
static const uint32_t kVolumeMountStubOffset = 0x2fd900;
static const uint32_t kVolumeMountStubValidation = 0x80;
static const uint32_t kVolumeMountMagic = 0x4e53564d; // NSVM
static const uint32_t kVolumeMountStubSize = 0x44;
static const uint32_t kVolumeEjectOffset = 0x3e;
static const uint32_t kVolumeMountRefusalOffset = 0x38;
// A rejected callback has no authority over A2 or its heap generation. Return
// directly to ILLEGAL, bypassing every guest cleanup/stack-restore instruction.
inline void VolumeMountRedirectRefusal(uint32_t rom_base, uint32_t &pc)
{
 pc = rom_base + kVolumeMountStubOffset + kVolumeMountRefusalOffset;
}
static const uint32_t kVolumeMountStepPc[] = {0x12, 0x24, 0x38};
enum { kVolumeMountFill, kVolumeMountDone, kVolumeMountFinish };
// Shared by the production callback and the exact-byte model. No guest memory
// is accessed until all ownership predicates hold; restart changes generation.
inline bool VolumeMountOwnsStep(bool active, uint32_t phase, uint32_t step,
 uint32_t magic, uint64_t owner, uint64_t request, uint32_t generation,
 uint32_t observed_generation, uint32_t base, uint32_t pc,
 uint32_t saved_sp, uint32_t sp)
{
 return active && step <= kVolumeMountFinish && magic == kVolumeMountMagic &&
  owner == request && generation == observed_generation && phase == step &&
  pc == base + kVolumeMountStubOffset + kVolumeMountStepPc[step] &&
  saved_sp >= 2 && sp == saved_sp - (step == kVolumeMountFinish ? 0u : 2u);
}
inline std::vector<uint8_t> VolumeMountStubBytes(uint16_t op)
{
 const uint8_t h = op >> 8, l = op;
 const uint8_t bytes[] = {
  /* 00 */ 0x42,0xe7,                     // move.w ccr,-(sp)
  /* 02 */ 0x70,0x7a,                     // moveq #122,d0
  /* 04 */ 0xa7,0x1e,                     // NewPtrSysClear
  /* 06 */ 0x24,0x48,                     // movea.l a0,a2
  /* 08 */ 0x72,0x00,                     // FILL
  /* 0a */ 0x24,0x3c,0x4e,0x53,0x56,0x4d, // magic,d2
  /* 10 */ h,l,
  /* 12 */ 0x4a,0x80,                     // tst.l d0
  /* 14 */ 0x67,0x0e,                     // beq dispose (24)
  /* 16 */ 0x20,0x4a,                     // movea.l a2,a0
  /* 18 */ 0xa0,0x0f,                     // PBMountVol (synchronous)
  /* 1a */ 0x72,0x01,                     // DONE
  /* 1c */ 0x24,0x3c,0x4e,0x53,0x56,0x4d,
  /* 22 */ h,l,
  /* 24 */ 0x20,0x4a,                     // dispose: movea.l a2,a0
  /* 26 */ 0x20,0x08,                     // move.l a0,d0
  /* 28 */ 0x67,0x02,                     // beq finish (2c)
  /* 2a */ 0xa0,0x1f,                     // DisposePtr
  /* 2c */ 0x72,0x02,                     // FINISH
  /* 2e */ 0x24,0x3c,0x4e,0x53,0x56,0x4d,
  /* 34 */ 0x44,0xdf,                     // move.w (sp)+,ccr
  /* 36 */ h,l,                           // FINISH restores saved PC
  /* 38 */ 0x4a,0xfc,                     // illegal: rejected ownership must not fall through
  /* 3a */ 0x4e,0x71,0x4e,0x71,
  /* 3e */ 0x20,0x4a,                     // movea.l a2,a0
  /* 40 */ 0xa0,0x17,                     // PBEject (synchronous)
  /* 42 */ 0x60,0xd6                      // bra.s DONE (1a)
 };
 static_assert(sizeof bytes == kVolumeMountStubSize, "mount stub reservation");
 return std::vector<uint8_t>(bytes, bytes + sizeof bytes);
}
#endif
