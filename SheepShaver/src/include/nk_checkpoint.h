/*
 *  nk_checkpoint.h — guest-state checkpoint/restore at a block-entry PC (NS_M18 S1)
 *
 *  Snapshot (RAM + the powerpc_registers blob) at the NanoKernel-bringup point so
 *  S1 live-MMU iterations can RESTORE that state and skip OF + BootX + Trampoline —
 *  re-running only the MMU code in seconds instead of a full cold boot per attempt.
 *
 *  DECOUPLED by design: the caller passes raw (regs, ram) pointers + sizes, so this
 *  module has NO dependency on powerpc_registers / RAMBaseHost and unit-tests
 *  standalone. Gated entirely by env vars; a no-op (and byte-identical) when unset.
 *
 *  Env:
 *    NS_M18_SNAPSHOT_AT=0xPC[:VISIT]   snapshot at VISIT-th (default 1) block-entry
 *                                      of guest PC 0xPC.
 *    NS_M18_RESTORE=1                  restore at execute() entry, then disarm. (RED — see below.)
 *    NS_M18_CHECKPOINT_DIR=/path       file dir (default /tmp/ss-checkpoint).
 *
 *  Example (snapshot guest state at NK entry on the gated-ON 9.0.1 boot, via the slot protocol):
 *    ns_ckpt_dir="$(mktemp -d "${TMPDIR:-/tmp}/newsheep-ckpt.XXXXXX")"
 *    SheepShaver/tools/ss-slot-boot.sh --profile heavy-baseline --label ckpt --timeout 90 \
 *      --env 'NS_M18_SNAPSHOT_AT=0x00f10000' \
 *      --setenv "NS_M18_CHECKPOINT_DIR=$ns_ckpt_dir"
 *  (the both-gates-ON 9.0.1 boot is what reaches NK entry; the hook fires on the interpreter
 *  block-entry path, where the NK runs — NOT the JIT dispatch.)
 *
 *  Files in the dir: meta.txt (version, pc, regs_size, ram_size), regs.bin, ram.bin.
 *  Restore REFUSES (fail-loud, no partial write to guest state) on a size mismatch —
 *  guards against powerpc_registers struct drift between snapshot and restore builds.
 *  NOTE: the size guard catches struct *size* drift but NOT a same-size field *reorder*
 *  — you MUST re-snapshot if powerpc_registers field ORDER changes (a stale snapshot
 *  would restore mismatched fields silently). meta.txt records the build's regs_size only.
 *
 *  CAVEAT (honest NON-ACCEPTANCE — VALIDATED 2026-06-15): restores GUEST RAM + CPU
 *  registers only — NOT host-side emulator/device state (OF-CI context, Cuda/VIA timers,
 *  JIT block cache). A snapshot at NK entry (0xF10000) on the gated-ON 9.0.1 boot fires
 *  + captures correctly, BUT a restore-then-run DIVERGED from the cold-boot wall (cold
 *  boot faults at virtual 0x6806e8c0; the restored run ran further and faulted at a
 *  different PC). => the RAM+regs approach does NOT faithfully reproduce the NK MMU path,
 *  because the NK's execution depends on host-side state set up during OF/BootX/Trampoline
 *  that this snapshot does not capture. SNAPSHOT is usable (state capture for offline
 *  inspection); RESTORE-as-iteration-accelerator is NOT yet trustworthy — a restored-boot
 *  "bug" may be a checkpoint artifact, not a real S1 bug. Resolving the host-state gap
 *  (capture device/OF-CI state, or pick a snapshot point where host state is reproducible)
 *  is OWED before relying on restore. Round-trip acceptance gate: currently RED.
 *
 *  DISPOSITION (2026-06-15, decided with the REVIEWER): take (c) SNAPSHOT-ONLY. SNAPSHOT is
 *  BANKED — it has standalone value as an NK-entry guest-state oracle/fixture for the S1 work
 *  regardless of restore. RESTORE-as-accelerator is DEFERRED ("resume-when-S1-opens"): the loop
 *  it speeds (S1 integration) is HELD for the provider conversation, so closing the host-state
 *  gap now solves a problem we don't yet have. DURABLE LESSON: if/when checkpoint-RESUME of the
 *  full emulator is wanted, do it at the PROCESS level (fork/snapshot at the NK-entry PC), NOT
 *  field serialization — piecemeal serialization of a live emulator's host state will always
 *  miss something (which is exactly what the RED round-trip showed). The PREMISE (skip
 *  OF/BootX/Trampoline per iteration) is fine; the MECHANISM (RAM+regs files) was wrong.
 */
#ifndef NK_CHECKPOINT_H
#define NK_CHECKPOINT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Parse-once arming probes (return 1 if armed). Cheap to call on the hot path:
 * they latch a tri-state and never re-getenv. */
int  ns_checkpoint_snapshot_armed(void);
int  ns_checkpoint_restore_armed(void);

/* Snapshot if NS_M18_SNAPSHOT_AT matches (bpc, visit). Writes regs.bin + ram.bin +
 * meta.txt to the checkpoint dir. Self-disarms after the configured visit fires. */
void ns_checkpoint_maybe_snapshot(uint32_t bpc, const void *regs, uint32_t regs_size,
                                  const void *ram, uint32_t ram_size);

/* Restore once if NS_M18_RESTORE is set. Overwrites *regs and *ram from the dir,
 * validates sizes, and returns 1 (and self-disarms) on success so the caller can
 * re-dispatch from the restored PC. Returns 0 if not armed / already done / on a
 * size-mismatch refusal (a [CHECKPOINT] error is logged in the refusal case). */
int  ns_checkpoint_maybe_restore(void *regs, uint32_t regs_size,
                                 void *ram, uint32_t ram_size);

/* Test-only: clear the parse-once / one-shot latches so a single test process can
 * exercise multiple scenarios. NOT called on any production path. */
void ns_checkpoint_reset_for_test(void);

#ifdef __cplusplus
}
#endif

#endif /* NK_CHECKPOINT_H */
