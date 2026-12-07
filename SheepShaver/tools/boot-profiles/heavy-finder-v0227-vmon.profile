# heavy-finder-v0227-vmon — THE VM-ON ARM, as a committed configuration.
#
# WHAT: heavy-finder-v0227 (v02.27 NanoKernel) with the guest's OWN virtual memory
#       actually switched ON, on the medium every recorded VM-on result was measured on,
#       with a VNC server so the screen can be classified by machine.
#
# WHY THIS FILE EXISTS — READ THIS BEFORE ADDING ANOTHER VM-ON DOCUMENT:
#   Historically (PR #1206) VM-OFF was the global NewWorld default via `NS_M18_GUEST_VM_OFF`
#   (before #3451 let the supported v02.28 Coherent Memory path honour the guest's Memory
#   setting, while v02.27 / legacy profiles still default VM-OFF unless `NS_M18_GUEST_VM_OFF=0`).
#   Before this profile, ZERO of the 40 committed boot-profiles set `NS_M18_GUEST_VM_OFF=0` — so every committed profile, INCLUDING
#   heavy-finder-v0227 itself, silently booted VM-OFF. 26 documents warned about that in
#   prose; the profile system mentioned it not once. Prose does not configure a boot.
#   Anyone who wants the VM-on arm should get it by NAME, not by remembering an --env string.
#
# THE TWO GATES (history; #2210 deleted the second, so only NS_M18_GUEST_VM_OFF=0 remains in
# ENV -- the lane was already default-off, so the guest VM choice is unchanged; signatures
# taken before 2026-11-27 carry the old ENV):
#   NS_M18_GUEST_VM_OFF=0  — stop stubbing StartVM; let the guest run its own VM bring-up.
#                            This is the entire point of the arm.
#   NS_M18_VECTOR_LANE=0   — PR #1287. Turns off vector-unavailable *SYNTHESIS*, NOT
#                            AltiVec. Without it a v02.27 VM-on boot SIGABRTs at ~2.4 s,
#                            i.e. the arm dies before it can be measured at all. It is
#                            here as a precondition of the experiment, not as a treatment.
#
# ★ EXPECTED OUTCOME CHANGED 2026-09-19 (#1712): THIS ARM REACHES A SETTLED FINDER.
# The GUARD block below said a FINDER verdict "is a FINDING — report it; it means the arm's
# outcome moved." It moved. Six runs reached `[READY] desktop settled`, each verified from
# its own boot.log, all six carrying canonical `[LOADGATE] verdict=` lines with
# `accept_high=0`:
#   400.8 s  i1691-fix-20260919/T            (#1703 binary)
#   430.4 s  i1704-composite-write-20260919/A (#1704 binary)
#   442.5 s  ken-visual-20260918/V
#   443.7 s  i1691-repro-20260918/S
#   472.5 s  i1690-composite-read-20260918/R
#   533.0 s  i1653-quiet-20260918/Q
# Guest is Mac OS 9.2.2 (`[SYSV] osVersion=0x0922`), NOT the 0x0921 the parent asserts.
#
# ⚠ IT IS NOT A BOOT, AND IT IS NOT RELIABLE. Every run so far dies AFTER the desktop
# settles — 52-100 s later, at `SIGSEGV ea 0x4000102d5ec0` in `ExtFSComm` (#1691, 5/5
# byte-identical). Other gate-QUIET runs abort BEFORE the desktop on the `stvx`
# composite-write wall (#1704). The success/attempt ratio is UNRECONCILED: the census in
# docs/newworld-boot/FINDER-VM-ON-RECIPE.md §6 does not close arithmetically and the
# definition of "gate-passing attempt" is unsettled. Do not quote a ratio from this file.
#
# ⚠ THE PREVIOUS TEXT SAID THIS ARM PARKS AT THE WELCOME SPLASH. It said so for two days
# after the arm first reached Finder, because docs-only PRs cannot touch a .profile:
# `tools/gates.sh docs` REFUSES any checkout touching a non-docs path, so the entire
# 2026-09-18/19 documentation sweep (#1707-#1711) was structurally unable to correct the
# configuration for the arm it was documenting. Same class as #1571. That is why this is a
# task-tier PR.
# `EXPECT=`/`ABSENT=` are deliberately NOT set: this profile is a measurement arm, not an
# acceptance gate, and a log-only assertion cannot see either of those two states. The
# screen verdict is what adjudicates it — see GUARD below.
#
# WHY PARK_LIVE AND NOT PARK (#1370, was PARK until 2026-09-12): #1369 fixed the VM-on
# video bridge, and a working bridge repaints. The guest has NOT moved — still the bare
# Welcome splash, no progress claimed — but the framebuffer is now live, so the arm no
# longer produces a byte-identical frame and `SCREEN_EXPECT=PARK` FAILED (exit 3) on every
# correct boot. Re-baselined over 2 boots x 13 samples to t=290 s: it repaints
# INDEFINITELY, it never settles, and every pixel OUTSIDE the rect declared below is
# byte-identical across all 26 frames — and identical to the pre-#1369 park frame
# `21be039ec42e` (now SUPERSEDED as this arm's whole-frame hash; several documents cite
# it, so it is recorded, not deleted). Masked hash across all 26: `e68e240641874bd3`.
# `CHANGING` was NOT available as the expectation: it exits 4 (INCONCLUSIVE) by design and
# is never a pass, deliberately, so a too-short capture cannot masquerade as a result.
#
# SCREEN_LIVE_RECT is the MEASURED repaint region (a white window frame drawn over the
# splash logo, redrawn forever, captured mid-draw at different phases). It is the union of
# every changed pixel across both re-baseline boots; it is 18.4% of a 640x480 frame, so
# 81.6% of the picture is still adjudicated. It is NOT a licence to ignore the screen: a
# too-short capture still reports CHANGING, anything that moves outside the rect reports
# CHANGING too, and a capture in which NOTHING moved reports PARK (#1380) — so neither a
# boot that actually progresses nor a boot whose screen is frozen can reach PARK_LIVE.
#
# GUARD (how to trust a run of this profile):
#   SheepShaver/tools/ss-visual-capture.py --profile heavy-finder-v0227-vmon \
#       --prefs SheepShaver/tools/prefs-templates/visual-park-v0227.prefs \
#       --label <unique> --out <dir> --schedule 8,15,25,40,60,85
#   which ends by printing `SCREEN-VERDICT: FINDER|PARK|PARK_LIVE|BOMB|CHANGING` and exits
#   0 / 3 / 4 against SCREEN_EXPECT, mirroring ss-slot-boot.sh's BOOT-VERDICT contract.
#   A SCREEN-VERDICT of BOMB or FINDER from this profile is a FINDING — report it; it means
#   the arm's outcome moved. So is a bare PARK: it means the repaint stopped, or never
#   started — the dead-video-bridge state #1369 fixed. PARK is a verdict this arm can
#   actually reach: since #1380, PARK_LIVE requires the capture to have WITNESSED a repaint
#   (two distinct whole-frame hashes among its usable frames), so a frozen capture with the
#   rect below declared exits 3 against SCREEN_EXPECT. Until #1380 it did not — a dead bridge
#   (39 video_doio, 514 ISI) and a fixed one (2,811, 0 ISI) both scored PARK_LIVE, exit 0
#   (#1379). CHANGING means either the capture window was too short to judge or something
#   moved OUTSIDE the declared rect — the verdict's REASON line says which.
#
# ⚠ MEDIUM IS PART OF THE EXPERIMENT. `ATA_IMAGE=disk-ata-921-photoshop` is restated here
#   rather than inherited because VM-on outcomes are medium-specific (see
#   docs/newworld-boot/BOOT-PAIRING-MATRIX.md, and memory i1151_matched_arms_medium_confound):
#   the parent's disk-ata-921 would produce a result that cannot be compared to any recorded
#   VM-on row. `sheep boot` makes the per-run WRITABLE copy itself; never point two guests at
#   one image.
INHERIT=heavy-finder-v0227
# NS_UI_AUTH=1 (#2235, maintainer decision 2026-09-30: VM-on profiles only). This is the
#   arm where DSErrCode [$AF0] system errors have hidden behind healthy-looking screens
#   (#1937, #2043), so its $AF0 is sampled by default: live `[UI-AUTH] AF0-LIVE` lines
#   (`sheep runs` shows them) plus the exit block ss-screen-verdict.py rule 0 reads.
#   ONLY while the guest runs DR-arena blocks the hook sees: on current main this bare
#   profile stalls ~15 s in and samples only its first 0.1 s unless the #1883 EDP-redirect
#   flags are added; `sheep runs` then shows "NO SAMPLE … stale", never a clean value.
#   Measured cost ~0.1-0.2% of a core; no longer needs NS_VM_SELECTOR_CENSUS (#2235).
#   It is an observer, not a treatment: it changes no guest-visible state. It does change
#   this profile's env_hash/BOOT-SIG, so compare signatures only within one side of #2235.
ENV='NS_M18_GUEST_VM_OFF=0 NS_UI_AUTH=1'
PREFS=SheepShaver/tools/prefs-templates/visual-park-v0227.prefs
ATA_IMAGE=disk-ata-921-photoshop
ASSETS='rom-newworld trampoline-elf'
# ⚠ TIMEOUT was 110 until 2026-09-19 (#1712) — set when this arm was believed to park at
# ~2.4-110 s. It is now 360, the standing 6-minute boot cap (docs/dev/HOW-WE-WORK.md §Boots).
# ⛔ 360 s STILL CANNOT REACH `[READY]`: the fastest recorded settle is 400.8 s, so a run at
# this default is CENSORED BY CONSTRUCTION — it cannot distinguish "did not reach Finder"
# from "was cut off before Finder". To score the Finder rung you MUST pass an explicit
# `--timeout 900` as a PRE-REGISTERED convergence run (the one sanctioned exception to the
# cap). The default is deliberately left at the cap rather than at 900 so that a casual run
# does not silently consume 15 minutes of a shared host.
TIMEOUT=360
LABEL='heavy-finder-v0227-vmon'
# Still restated as empty, but the REASON changed 2026-09-19 (#1712). The parent asserts
# '[SYSV] osVersion=0x0921;;[READY]'. This arm now DOES reach `[READY]` — but on 9.2.2
# (`osVersion=0x0922`, not 0x0921), and NOT on every run: gate-QUIET runs still abort before
# the desktop on #1704's wall. Asserting Finder here would make those runs report
# BOOT-VERDICT: FAIL for a known, tracked outcome — the same "teaches the next reader to
# ignore the verdict" trap the original note warned about, in the opposite direction.
# ⚠ CONSEQUENCE, STATED PLAINLY: with EXPECT empty and the screen verdict unauthenticated,
# THIS PROFILE ASSERTS NOTHING. It is a launch configuration, not an acceptance gate. Score
# runs from the log witnesses named under SCREEN_EXPECT below.
EXPECT=''
# ⛔ DEAD SETTING — RETAINED, NOT LIVE (2026-09-19, #1712). `ss-screen-verdict.py` now
# hard-refuses this profile BY NAME via PIXEL_VERDICT_UNAUTHENTICATED: it returns
# `SCREEN-VERDICT: NOT-AUTHENTICATED` and exit 4 BEFORE `--expect` is ever compared, and
# `ss-visual-capture.py` propagates that exit code. So this expectation CANNOT fire, and the
# header's old claim that the screen verdict "is the only assertion this profile makes" means
# the arm currently asserts NOTHING. Kept rather than deleted because several documents cite
# the value and the measured rect below.
# ★ The 2026-09-17 OPEN QUESTION recorded here — "did PARK_LIVE regress, or is the
# expectation stale?" — is ANSWERED: neither. #1653 showed the pixel verdict on this arm is
# CAPTURE NOISE (two controls with byte-identical counters returned opposite verdicts), which
# is why the verdict tool was made to refuse this profile outright.
# ⚠ SCORE THIS ARM FROM IN-BAND LOG WITNESSES ONLY: `[SYSV] osVersion=0x0922`,
# `[BOOT] idle frontApp='Finder'`, `[READY] desktop settled`. Never from pixels.
SCREEN_EXPECT=PARK_LIVE
# X,Y,W,H — see "WHY PARK_LIVE" above. Measured, not chosen: 2 boots x 13 frames to
# t=290 s (#1370, /Users/Shared/macemu/dumps/i1370-screen-verdict-20260912/{a1,a2}).
SCREEN_LIVE_RECT=96,89,448,126
