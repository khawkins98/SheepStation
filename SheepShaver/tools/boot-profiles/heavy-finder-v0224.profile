# WHAT: heavy-finder paired with the Mac OS ROM the 9.2.1 boot medium's own System Folder
#       carries — NanoKernel family v02.24 (`rom-newworld-921`, container md5
#       f97d43821fea307578697a64b1705f8b, admitted `header=ed26a1ef`). This is the MATCHED
#       ROM/System pair a real NewWorld Mac runs: a NewWorld Mac takes its Mac OS ROM from
#       the System Folder on its boot volume. Its sibling `heavy-finder-v0227` runs the
#       SAME medium against the 9.0.1 ROM (v02.27) — a combination no user media produces —
#       and is the pairing every pre-2026-09 #1151 finding was measured on.
#
# WHY THIS FILE EXISTS (#1165): until 2026-09-04 there was NO named v02.24 HEAVY profile.
# The v02.24 arm in `docs/newworld-boot/I1165-V0224-MMU-AUTHORIZATION.md` §4 was
# hand-assembled ("heavy-finder-v0227 + v02.24 prefs") and therefore not reproducible by
# name, and three documents implied `heavy-finder` was v02.24 (it is v02.27). A cold-read
# audit lost time to that and only caught the wrong-ROM boot by reading `rom_md5` back out
# of <RUNDIR>/launch. Use this profile instead of hand-assembling an arm.
#
# ⚠ TRUST THE RECORD, NEVER THE LABEL. Confirm the family from the run itself:
#     grep 'S2B-ROM-ADMITTED' <RUNDIR>/boot.log     # expect: family=v02.24 header=ed26a1ef
#     grep rom_md5 <RUNDIR>/launch                  # expect: f97d43821fea307578697a64b1705f8b
#   and confirm the resolved config with
#     ss-slot-boot.sh --print-resolved --profile heavy-finder-v0224
#
# ── The ROM is selected by PREFS=, not by ASSETS= ───────────────────────────────────────
# `ASSETS=` alone does NOT change the ROM the emulator opens: `sheep boot` sets NS_SLOT_ROM
# from the asset named literally `rom-newworld` (tools/sheep:1112) and ss-slot-boot.sh's
# built-in prefs otherwise hardcodes the 9.0.1 path. Measured 2026-09-02: a heavy-finder run
# with ASSETS='rom-newworld-921 ...' still admitted family=v02.27. The PREFS= template below
# is what actually selects the ROM; ASSETS= is the preflight declaration that goes with it.
# The template differs from the wrapper's built-in block ONLY in its `rom` line, so a
# heavy-finder-v0224 vs heavy-finder-v0227 comparison has exactly one variable.
#
# ── ⚠ `trampoline-elf` IS DELIBERATELY ABSENT FROM ASSETS ───────────────────────────────
# Exactly as in the siblings `heavy-ata-aim-addbus-v0213-904` and
# `heavy-ata-aim-addbus-v0221-91`. Listing it makes `sheep boot` set NS_M18_ASSET to the
# STAGED 9.0.1 MacOS.elf, and an EXPLICIT NS_M18_ASSET is then the ONLY source the loader
# will consider -- a mismatch is fatal, with no fallback:
#   [S2B-ASSET-MISMATCH] MacOS.elf identity does not match the admitted ROM
#
# With NS_M18_ASSET unset, TrampolineLoaderRun() (SheepShaver/src/machine/trampoline_loader.cpp,
# see TrampolineLoaderRun / extract_asset_from_rom) does this instead:
#   1. try the staged default path TRAMP_ASSET_DEFAULT_PATH = /tmp/newsheep/dump-9.0.1/MacOS.elf;
#   2. if it is present AND matches the ADMITTED ROM's manifest (size + FNV-1a-64), USE IT;
#   3. otherwise print `[S2B-ASSET-STALE]` and extract the payload from the configured ROM
#      (`[S2B-ASSET-FROM-ROM]`, #357); if that also fails, hard-fatal.
#
# ⚠ SO DO NOT EXPECT `[S2B-ASSET-FROM-ROM]` UNDER THIS PROFILE. Measured 2026-09-04: the
# v02.24 run loaded `[S2B-LOADER] placed 2 PT_LOAD from '/tmp/newsheep/dump-9.0.1/MacOS.elf'`
# -- step 2, not step 3 -- and that is CORRECT, because the v02.24 and v02.27 ROMs carry a
# BYTE-IDENTICAL 94,144-byte Trampoline: `2001-07-30-MacOS-921.rom.src/MacOS.elf`,
# `2001-12-19 - Mac OS ROM 9.0.1.rom.src/MacOS.elf` and the staged /tmp copy are all md5
# 1300a95e1a243c582c6c7d619075075a. The manifest check passed on the real bytes.
# The thing to assert is the NEGATIVE plus the loader line:
#   grep 'S2B-ASSET-MISMATCH' <RUNDIR>/boot.log    # must be EMPTY
#   grep 'S2B-LOADER'         <RUNDIR>/boot.log    # names the file actually loaded
# On a host where /tmp has been purged, step 3 runs instead and `[S2B-ASSET-FROM-ROM]`
# appears -- also correct, and the reason omitting the asset is the right choice here.
#
# ⚠ The byte-identity above is a v02.24/v02.27 FACT, not a general one: v02.13's Trampoline
# is 74,552 bytes and its sibling profile's header documents a real hard rejection. And do
# not reason from md5 equality alone -- the emulator's own manifest check is the authority.
#
# ── VM-ON ARMS NEED A GATE THIS PROFILE DOES NOT SET ────────────────────────────────────
# This profile is ROM-ONLY. It deliberately does NOT set `NS_M18_V0224_MMU_AUTH`.
# That gate (#1165) authorizes the live guest DSI/ISI route for the v02.24 family; it is
# DEFAULT-OFF BY OWNER DECISION, and baking it into a profile would flip that default for
# everyone who launches by this name. Without it, a v02.24 arm that reaches a post-publish
# canonical-slow access aborts:
#   [GUEST-DATA-MMU] FATAL pc=000abcf8 op=b4df0020 ea=3f91c000 status=1 reject=1
# A VM-ON arm must therefore add the gate explicitly, e.g.
#   sheep boot --profile heavy-finder-v0224 --env NS_M18_V0224_MMU_AUTH=1
# With the gate on, v02.24 reaches the SAME #1151 park as the v02.27 control on the park
# medium — closing the authorization gap did not by itself pass that wall. Receipts and the
# blind edges of that measurement: docs/newworld-boot/I1165-V0224-MMU-AUTHORIZATION.md §4.
#
# ── MEASURED ON THE DEFAULT MEDIUM ──────────────────────────────────────────────────────
# On the profile's own inherited boot disk (`ATA_IMAGE=disk-ata-921`, the locked q314 APM
# image, cloned per run) this profile reaches a settled Finder desktop with the guest VM
# off -- which is what EXPECT below asserts. Measured 2026-09-04, `sheep boot --profile
# heavy-finder-v0224` (slot0/20260904-120356.1063), with the matched `heavy-finder-v0227`
# control launched into slot1 in the SAME batch (20260904-120401.1188):
#
#   this profile   [S2B-ROM-ADMITTED] family=v02.24 header=ed26a1ef
#                  launch rom_md5=f97d43821fea307578697a64b1705f8b
#                  [SYSV] osVersion=0x0921 (9.2.1)
#                  [READY] desktop settled frontApp='Finder' ticks=836 (13.9s)
#                  grep -c 'EXC-NK] FATAL' = 0 ; BOOT-VERDICT: PASS (EXPECT 2/2)
#   v0227 control  family=v02.27 header=ec86128e, rom_md5=66210b4f71df8a580eb175f52b9d0f88
#                  [READY] ... ticks=695 (11.6s), FATAL=0, BOOT-VERDICT: PASS
#
# So BOTH families reach Finder on this medium; the two runs were CONCURRENT in different
# slots, so treat the 13.9 s / 11.6 s figures as indicative, not as a timing comparison.
#
# ⚠ EXPECT is MEDIUM-SPECIFIC. The #1151 park disk (target-921-classic-hfs.dsk) reaches
# Finder in NO configuration measured to date, on either family and either VM state. A run
# of this profile with `--env 'NS_M18_ATA_IMAGE=<park disk>'` will fail EXPECT, and that is
# the park, not a regression in the profile.
#
# ── `--gui` IS DEGRADED (NOT BROKEN) UNDER THIS PROFILE ─────────────────────────────────
# `--gui`'s window/timeout/EXPECT handling still applies (ss-slot-boot.sh strips vnc keys,
# sets TIMEOUT=0 and clears EXPECT regardless of prefs source), and this template sets no
# vncserver, so an SDL window does open. What a PREFS= profile bypasses is the BUILT-IN
# prefs block's GUI extras -- `hardcursor true`, `screen win/1024/768`,
# `displaycolordepth 32`, `nosound false`. So a GUI run here is 640x480-less (no screen line
# at all), soundless, and without the SDL hard cursor. Same limitation as every other PREFS=
# profile in this tree (newworld-e2e*, heavy-ata-aim-addbus-v0213-904). For a full
# interactive session use `heavy-finder` (built-in prefs) -- at the cost of it being v02.27.

INHERIT=heavy-ata-aim-addbus
PREFS=SheepShaver/tools/prefs-templates/heavy-finder-v0224.prefs
ENV='NS_M18_NW_DISK_AUTOMOUNT=1'
UNSET='NS_M18_ATA_ACCEPT'
TIMEOUT=150
LABEL='heavy-finder-v0224'
EXPECT='[SYSV] osVersion=0x0921;;[READY]'
ASSETS='rom-newworld-921 iso-921'

# ATA_IMAGE=disk-ata-921 is INHERITED from heavy-ata-aim-addbus and deliberately not
# restated (restating it would reintroduce the hand-sync duplication #355 removed).
# `sheep boot` copies it per-run WRITABLE and sets NS_M18_ATA_IMAGE itself — pointing the
# emulator at the shared asset corrupts it.
