# =============================================================================
# DEFAULT REVERTED TO v02.27 on 2026-09-02 (was flipped to v02.24 the same day)
# =============================================================================
# The v02.24 flip is REVERTED -- but NOT because v02.24 cannot boot. Scope the
# failure precisely, because the first version of this box did not:
#
#   VM OFF  -- v02.24 REACHES A SETTLED FINDER DESKTOP on this rig. Measured
#              2026-09-02 on the same q314 COW-cloned ATA medium as the v02.27
#              baseline: `family=v02.24`, `[SYSV] osVersion=0x0921`, `[READY]
#              ... frontApp='Finder'` at 16.3 s, zero `EXC-NK] FATAL`. Both ROM
#              families reach Finder on this medium.
#   VM ON   -- v02.24 aborts. The live guest-DSI route is authorized ONLY for
#              v02.27/v02.28 (`guest_dsi_live_route_authorized()` in
#              SheepShaver/src/kpx_cpu/guest_dsi_live.cpp is literally
#              `RomCompatIsV0227() || RomCompatIsV0228() || <opcode-test lease>`),
#              so the FIRST POST-PUBLISH canonical-slow access declines to arm and
#              hits an unconditional abort() in ppc-execute.cpp:
#
#   [GUEST-DATA-MMU] FATAL pc=000abcf8 op=b4df0020 ea=3f91c000 status=1 reject=1
#
# That path exists only after the VM shadow publish, which is why the two results
# do not contradict each other. Decode the trailing fields before theorising about
# that address: status=1 is PreflightRejected, reject=1 is UnsupportedRuntime, and
# hasResult=0/hasPlan=0 mean THE MMU NEVER WALKED THE ADDRESS -- 0x3f91c000 was
# never translated. Reproduced 3/3 and 5/5 by two independent lanes INCLUDING bare
# uninstrumented runs, so the abort is not observer-induced.
#
# Cost of the unscoped flip: at least three lanes lost time, and one lane's entire
# measurement window turned out to be ~11 s before this abort rather than the park
# it believed it was measuring. Tracked as #1165. Re-flipping the default needs the
# v02.24 authorization gap closed first -- not another boot demonstration.
#
# Known-good recipe with receipts: docs/newworld-boot/FINDER-BASELINE-RECIPE.md
# =============================================================================
#
# WHAT: the 3x-reproduced "boots to a settled Finder desktop" recipe — Operation NewSheep's
# charter aim, reached on the HEAVY NewWorld diagnostic rig (#324/#326, PR #326, commit
# `8c3bd4eb7`, PINNED 2026-07-23). Since #316 this uses the ROM's all-guest
# .ATALoad/NativeATAMgr path; the host-scheduled CFM/DriverLoader/AddBus scaffold is retired.
# The two Finder fixes from PR #326 are `NS_M18_OFCI_MACIO_ADDR` (the missing
# `AAPL,address=0xF3000000` OF property on `mac-io`, #101-class OF-CI fix) and
# `NS_M18_NK_MEM_CARVE` (carve 4 MB off MemTop so the FW-handoff BootGlobs placement
# stops colliding with the live NK timer-queue pool — see
# docs/archive/2026-07/planning/newsheep/2026-07-23-324-memmgr-spin-recon.md §7-§10). Since #338 both
# are DEFAULT-ON for NewWorld and therefore are intentionally absent from ENV below.
#
# ONE COMMAND (#355): `sheep boot --profile heavy-finder` preflights the assets declared at
# the bottom of this file, makes the per-run WRITABLE copy of the boot disk, and sets
# NS_M18_ATA_IMAGE itself. The by-hand form still works and is unchanged — you need a
# bootable, LOCKED APM ATA disk (craft-bootable-ata-disk.py; see
# docs/newworld-boot/HEAVY-BOOT-GUIDE.md) and supply it yourself:
#   ss-slot-boot.sh --profile heavy-finder --env 'NS_M18_ATA_IMAGE=/abs/path/to/disk.dsk'
#
# BUILD: needs a clean `make build` in SheepShaver/ at or after commit `8c3bd4eb7` (the
# NS_M18_OFCI_MACIO_ADDR / NS_M18_NK_MEM_CARVE gates must exist in the binary).
#
# #338 UPDATE: those two gates are now DEFAULT-ON for the NewWorld profile
# (MachineFrontierGate; explicit env still wins, `=0` opts out), so this profile no
# longer sets them and a profile boot reaches Finder without listing them. The profile
# is kept because the rest of its HEAVY/ATA gate set is still what makes the recipe one flag.
# GUARD: before trusting any dynamic finding, confirm the boot actually reached Finder —
# `[SYSV] osVersion=0x0921` then `[BOOT] ... frontApp='Finder' win='Desktop'` then `[READY]`
# should all appear (observed @ ~91.4s / ~93.8s in the reference run, hwm~29908-30063). An
# early wedge (no `[READY]`) means the disk/asset/gate-flip prerequisites above weren't met —
# re-check docs/dev/HANDOFF.md's RIGHT-NOW box in case the frontier has moved since this profile
# was pinned.

# ── Inheritance (#355) ──────────────────────────────────────────────────────────────────
# This file used to carry a hand-copied duplicate of heavy-ata-aim-addbus's 35-token ENV=
# string, with a header telling whoever edited either file to hand-diff the two forever. It
# now inherits and states only its DELTA: the parent's ENV is applied first, ours overlays it.
#
# The delta is explicit: remove the parent's default-off acceptance observer, and select the
# automount treatment with =1 rather than relying on absence to mean default-on. Verify with
#   ss-slot-boot.sh --print-resolved --profile heavy-finder
#
#   NS_M18_ATA_ACCEPT         the parent sets =1 for its AddBus accept instrumentation (+ an
#                             atexit summary); the Finder recipe does not want it.
#   NS_M18_NW_DISK_AUTOMOUNT  the parent sets =0 to hold the pre-#332 A/B path; the Finder
#                             recipe explicitly selects the #332 treatment with =1.
# ── HISTORICAL: the 2026-09-02 v02.24 default flip (REVERTED by 352dbe913) ─────────────
# ⛔ EVERYTHING FROM HERE TO THE `INHERIT=` LINE DESCRIBES A FLIP THAT IS NO LONGER IN
# EFFECT. This profile carries NO `ASSETS=` line; it inherits the parent's
# ASSETS='rom-newworld trampoline-elf iso-921' (v02.27). Confirm, never assume:
#   ss-slot-boot.sh --print-resolved --profile heavy-finder
# The text below is kept because its reasoning (matched ROM/System pair, Trampoline
# extraction, the S2B-ASSET-MISMATCH trap) is what a future re-flip must satisfy. The
# blocker is the VM-on authorization gap in guest_dsi_live_route_authorized(), not a
# boot demonstration -- see docs/newworld-boot/BOOT-PAIRING-MATRIX.md.
# ── (historical text follows) ──────────────────────────────────────────────────────────
# The default ROM for this profile is now `rom-newworld-921` (= `2001-07-30 - Mac OS ROM
# 8.4.rom`, classifier-measured NanoKernel `0x0224000c` = v02.24), NOT the 9.0.1 ROM
# (`0x0227000c` = v02.27) this profile used until today.
#
# WHY: v02.24 is the ROM the boot medium's own System Folder carries, so this is the MATCHED
# pair a real NewWorld Mac runs — the v02.27 pairing was a ROM/System combination no user
# media produces. It also makes loaded-System addresses comparable with the QEMU oracle,
# which boots that same v02.24 ROM from the disk: measurement #974 (6 runs) found a v02.27
# arm and a v02.13 arm share 0.0% of their loaded-System PCs, because the ROM family — not
# the System file — decides where the System's code lands. A matched arm is the precondition
# for any instruction-level diff against a Finder-reaching oracle.
#
# ⚠ `trampoline-elf` is DELIBERATELY ABSENT from ASSETS below, exactly as in the sibling
# `heavy-ata-aim-addbus-v0213-904.profile`. Listing it makes `sheep boot` set NS_M18_ASSET
# to the staged 9.0.1 MacOS.elf, which a differently-admitted ROM rejects hard with
# `[S2B-ASSET-MISMATCH] MacOS.elf identity does not match the admitted ROM`. Omitting it
# lets the emulator extract the Trampoline the ROM itself carries (#357,
# `[S2B-ASSET-FROM-ROM]`) — for a matched pair that is the only correct source.
# ⚠ Do NOT be reassured by `md5` equality between the staged 9.0.1 MacOS.elf and the file
# under `newworld-roms/2001-07-30-MacOS-921.rom.src/`: identical bytes there are equally
# consistent with a stray copy. The emulator's own identity check is the authority.
#
# ⚠ (historical) UNVERIFIED AT THE TIME OF THE FLIP. This default was changed by explicit
# instruction before a v02.24 boot had been demonstrated on this rig. THAT UNVERIFIED CLAIM IS
# THE WHOLE INCIDENT: it was later read as "v02.24 does not boot" (#1165) when v02.24 in fact
# reaches a settled Finder with the VM off. Do not ship an unverified default again. If a boot
# under this profile fails early — no `PowerPC CPU emulator` banner, an `[S2B-ASSET-*]` line, or a patch abort
# — that is the expected shape of an unproven pairing, NOT a regression in your change.
# The previous, fully-characterized baseline is preserved at `heavy-finder-v0227` and every
# #1151 finding before 2026-09-02 was measured there (VM-on park: hwm ~19k, `[NW-VM-SHADOW]`
# ea=00375000 pa=00379000 hash=f459f486). Use it to reproduce the historical record.

INHERIT=heavy-ata-aim-addbus
ENV='NS_M18_NW_DISK_AUTOMOUNT=1'
UNSET='NS_M18_ATA_ACCEPT'
TIMEOUT=150
LABEL='heavy-finder'
EXPECT='[SYSV] osVersion=0x0921;;[READY]'

# ── Asset needs ──────────────────────────────────────────────────────────────────────────
# INHERITED from heavy-ata-aim-addbus, deliberately not restated here (restating them would
# reintroduce exactly the hand-sync duplication this refactor removed):
#   ASSETS='rom-newworld trampoline-elf iso-921'
#   ATA_IMAGE=disk-ata-921
# `sheep boot` preflights all four BEFORE launching and makes the per-run writable copy of
# the boot disk. Confirm with: sheep profiles   (or ss-slot-boot.sh --print-resolved)

# ── (removed) Asset override from the 2026-09-02 default-baseline flip ──────────────────
# The `ASSETS=` line that used to sit here was removed with the revert (352dbe913). It is
# named because its ADDITION silently reconfigured the child profile newworld-e2e (which does
# INHERIT=heavy-finder and restates only PREFS), breaking `make e2e-newworld` with
# "INCONCLUSIVE: baseline identity asset(s) are not declared by resolved profile". Any future
# edit to ASSETS=/PREFS= here must be --print-resolved-checked against every child.
