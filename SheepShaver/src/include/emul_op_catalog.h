/* Shared contracts for the append-only SheepShaver 68k EmulOp catalog. */
#ifndef EMUL_OP_CATALOG_H
#define EMUL_OP_CATALOG_H

#define M68K_EMUL_OP_SELECTOR_COUNT 56u
#define M68K_EMUL_OPCODE_BASE 0xfe43u

/* Selectors consumed by the mutation-free ROM compatibility planner.  The
 * enum owner in emul_op.h asserts these indexes so a mid-catalog insertion
 * cannot silently change planned 68k stub bytes. */
#define M68K_EMUL_SELECTOR_ADBOP 28u
#define M68K_EMUL_SELECTOR_INSTIME 29u
#define M68K_EMUL_SELECTOR_RMVTIME 30u
#define M68K_EMUL_SELECTOR_PRIMETIME 31u
#define M68K_EMUL_SELECTOR_MICROSECONDS 32u
#define M68K_EMUL_SELECTOR_ZERO_SCRAP 33u
#define M68K_EMUL_SELECTOR_PUT_SCRAP 34u
#define M68K_EMUL_SELECTOR_GET_SCRAP 35u
#define M68K_EMUL_SELECTOR_SCSI_DISPATCH 41u
#define M68K_EMUL_SELECTOR_SCSI_ATOMIC 42u
#define M68K_EMUL_SELECTOR_CHECKLOAD 48u
#define M68K_EMUL_SELECTOR_IDLE_TIME 51u
#define M68K_EMUL_SELECTOR_IDLE_TIME_2 52u
#define M68K_EMUL_SELECTOR_POWEROFF 53u
#define M68K_EMUL_SELECTOR_VOLUME_MOUNT 55u

#endif /* EMUL_OP_CATALOG_H */
