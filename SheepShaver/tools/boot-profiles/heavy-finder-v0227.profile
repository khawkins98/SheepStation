# WHAT: heavy-finder paired with the 9.0.1 Mac OS ROM (NanoKernel v02.27) — the pairing
#       every #1151 finding is measured on, and the one to use for the historical record.
#
# ⛔ THIS HEADER USED TO SAY "the PREVIOUS default baseline … kept reachable after the
#    decision to move the default to v02.24". THAT IS STALE AND MISLEADING. The v02.24
#    default flip was REVERTED by 352dbe913 on 2026-09-02; heavy-finder is v02.27 again.
#    ⚠ heavy-finder and this profile are now functionally IDENTICAL apart from LABEL=,
#    and BOTH reproduce the VM-on park — measured by a cold-read audit on 2026-09-04
#    (family=v02.27, hash=f459f486, program_max=8, hwm ~19k, FATAL=0, no [SYSV]/[READY]).
#    hwm IS NOT DETERMINISTIC -- 18924 / 18965 / 18966 measured on three cold runs of this
#    same pairing, and [PROGRESS hwm] reports WHICH LANE IS RUNNING, not progress. Match it
#    to ~19k; anyone diffing it exactly will manufacture a divergence.
#    A stale label in a PROFILE HEADER is audited by nothing: the doc gates read docs/
#    only. This one misled two audits before it was caught. Confirm with
#    `ss-slot-boot.sh --print-resolved --profile <name>`, and read `rom_md5` back out of
#    <RUNDIR>/launch — trust the record, never the label.
#
# The VM-on park signature measured on this pairing, for comparison:
#   PROGRESS hwm ~19k, [NW-VM-SHADOW] ea=00375000 pa=00379000 hash=f459f486,
#   fatal=0, SIGSEGV=0, no [SYSV]/[READY] on target-921-classic-hfs.dsk.
#
# NOTE: this pairing runs the v02.27 ROM against the 9.2.1 System. A real NewWorld Mac
# takes its Mac OS ROM from the System Folder on its boot volume, so this is NOT the
# pairing the medium itself carries. That remains a real fidelity gap — but it is NOT a
# reason the default "moved to v02.24"; that move was reverted. Since 2026-09-04 the
# v02.24 VM-on route is authorized (default-off NS_M18_V0224_MMU_AUTH, #1165) and reaches
# THE SAME PARK, so the pairing gap is no longer what blocks a v02.24 arm.
INHERIT=heavy-ata-aim-addbus
# HISTORY (#2210, 2026-11-27): this profile used to set NS_M18_VECTOR_LANE=0. That research
# lane was flipped default-off and then DELETED by #2210, so the variable is gone from ENV
# (it would be ignored). Boot signatures/env_hash taken before this change carry it; compare
# signatures only within one side. The original rationale, kept as history:
#
# NS_M18_VECTOR_LANE=0 -- PR #1287. Turns off vector-unavailable SYNTHESIS, NOT AltiVec.
#
# WHY (technical): synthesis landed in fd47af7ca (#1225, 2026-09-10) and the escape reached
# only the VM-ON child profile a day later (eac439164, #1321). This parent never got it, so
# from 2026-09-10 onward a v02.27 boot on this arm hits
# `[VECTOR-UNAVAILABLE] unsupported=9 pc=500f0f48 msr=00001000` and SIGABRTs in
# powerpc_cpu::ns_m18_vector_stop at ~1.4 s -- before [SYSV], before anything measurable.
#
# WHY (plain): this profile is the project's known-good VM-off Finder anchor, and it had
# silently stopped booting. Nobody noticed because every measurement since has run the
# VM-on child, which carries the flag.
#
# This is a PRECONDITION of the arm, not a treatment. It does not make the boot better; it
# is what lets the boot happen at all, and it restores what FINDER-BASELINE-RECIPE.md
# measured on da9da88ec. The child heavy-finder-v0227-vmon sets it too; that stays, because
# a child must not depend on a parent's line for a precondition it needs (#1321).
ENV='NS_M18_NW_DISK_AUTOMOUNT=1'
UNSET='NS_M18_ATA_ACCEPT'
TIMEOUT=150
LABEL='heavy-finder-v0227'
EXPECT='[SYSV] osVersion=0x0921;;[READY]'
ASSETS='rom-newworld trampoline-elf iso-921'
