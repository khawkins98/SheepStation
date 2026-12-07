# heavy-baseline — THE CANONICAL HEAVY BOOT (shipped defaults only; no frontier gates).
#
# WHAT: the 8-gate HEAVY NewWorld diagnostic boot with NOTHING experimental turned on.
#       This is the CONTROL. Any claim of the form "X changes the boot" must be measured
#       against THIS profile, not against a hand-typed env string.
#
# WHY THIS FILE EXISTS (2026-07-14): we had no standard boot. Every measurement was taken
#       against a bespoke env string, so no two agents booted the same machine, and a
#       "default" config was a fiction. Stale profiles (heavy-40-baseline) made it worse.
#       ONE control + ONE frontier profile (heavy-frontier) is the whole policy.
#
# ⚠ --env is SPACE-separated. Semicolons silently drop all but the first gate.
# The Trampoline payload comes from the admitted ROM; a staged MacOS.elf is an optional override.

ENV='NS_M18_TRAMPOLINE=1 NS_M18_NK_SUPERVISOR=1 NS_M18_PAGED_MMU=1 NS_M18_LIVE_KDP=1 NS_NW_PIC=1 NS_NW_HOST_IRQ=1 NS_NW_IRQ_CONSUME=1 NS_M18_HEAVY_68K=1 NS_M18_DTBASE_PROPAGATE=0'
TIMEOUT=50
LABEL='heavy-baseline'

# EXPECTED SIGNATURE — re-measured 2026-07-25 (#355), 3 independent boots:
#   dr68k=1                      the 68k world starts ([DR68K] first instruction fires)
#   68kPC(r24) = 0x500047b0      the SysError self-loop = THE PARK, and THE control signal
#   program_max=0                expected, and NOT a health indicator — see below
# If the spin PC or the [DR68K] marker do not hold, your build or assets are wrong — STOP and
# fix that before trusting any dynamic finding from this rig.
#
# ── Why this assertion changed (#355) ───────────────────────────────────────────────────
# Two bugs, both pre-dating #355, found while building the `sheep` front door:
#
#  1. THE SEPARATOR WAS WRONG. `--expect` splits on ';;', never on '|'. The old line
#     `EXPECT='program_max=8|[DR68K] first instruction'` was therefore ONE fixed-string
#     pattern containing a literal pipe, which cannot appear in any boot log — so THE CONTROL
#     PROFILE ALWAYS REPORTED `EXPECT: 0/1 present` / `BOOT-VERDICT: FAIL`, however healthy the
#     boot. A control whose verdict is constant carries no information.
#
#  2. `program_max=8` WAS STALE. Measured: program_max=0 with dr68k=1. Reason found, not
#     guessed: **program_max is a DEAD SENSOR** (it reports the max KCall trap-slot#,
#     `sheepshaver_glue.cpp:6691`) — banked as a KEY CORRECTION in
#     docs/newworld-boot/BOOT-PROGRESS-LADDER.md. It was a plausible progress metric when this signature was written on
#     2026-07-14 and was retired afterwards. So it is dropped from the assertion rather than
#     "fixed" to 0: asserting a dead sensor's value would just re-pin the same trap.
#
# Ruled out by measurement, so nobody re-chases them:
#   * NOT a #355 regression — origin/main's unmodified ss-slot-boot.sh against the same binary
#     produced byte-identical prefs and the identical program_max=0 / dr68k=1 / FAIL.
#   * NOT the DTBASE opt-out — booting this profile with `--env 'NS_M18_DTBASE_PROPAGATE=1'`
#     gives the SAME program_max=0. (That hypothesis was attractive because the gate became
#     default-ON on 2026-07-17, three days after this signature was recorded; it is wrong.)
#
# ⚠ Do NOT "fix" the ENV above by dropping `NS_M18_DTBASE_PROPAGATE=0`. That opt-out is
#   deliberate and load-bearing: it keeps heavy-baseline the pre-DTBASE reference for the
#   retired drift gate 1's byte-identical golden (gate1_fingerprint.py, removed in #3646;
#   the flip commit 031b0cc4d says so explicitly).
#
# The assertions below are the two markers that are BOTH present in 3/3 boots and actually
# mean something: the 68k world started, and it parked where the control is supposed to park.
# `make frontier-check` independently asserts the same spin PC (it greps the log itself and
# never reads this EXPECT line, which is why fixing the separator does not disturb it).
EXPECT='[DR68K] first instruction;;68kPC(r24)=500047b0'

# ⚠ HOT-PC is NOT a park classifier (it flips between 0x68067ed4 and 0x680b07f0 across
#   identical boots — a sampling artifact). Use program_max + the [DR68K] heartbeat r24.
# ⚠ The [ALARM] "model-rejection" wording is EXAMPLE TEXT in our own alarm, NOT a
#   measurement of guest state. It produced a false frontier on 2026-07-14. Ignore it.

# ── Asset needs (#355; consumed by `sheep`, accepted-and-ignored by ss-slot-boot.sh) ─────
# Logical names from SheepShaver/tools/assets.toml. `sheep boot` preflights these BEFORE
# launching, so a missing asset fails in ~2s naming its remedy instead of failing mid-boot
# (`trampoline-elf` is optional validation/override; a wrong ROM is [S2B-ROM-MISMATCH]).
ASSETS='rom-newworld trampoline-elf iso-921'
