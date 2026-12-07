# WHAT: Oracle boot against Mac OS 8.6 HD for CFM watchpoint observations.
#       Boots to early System init (CFM bootstrap fires ~record 1.5M), captures
#       NS_JIT_WATCH_ADDR hits, then times out. Disk is COPIED per-run (slot
#       wrapper isolation) -- original macos86_fresh.dsk is never written.
#       Use for differential-oracle questions about the CFM connection-list,
#       NRLib imports, or any other write that happens during normal 8.6 boot.
# BUILD: standard JIT build (no special gates needed)
# GUARD: confirm at least one [WATCH-SAMPLE] line appears in the log before
#        trusting any [WATCH] hits (proves JIT trace ring is active).
#
# Typical use:
#   ss-slot-boot.sh --profile oracle-86-cfm-watch --timeout 20 \
#       --env 'NS_JIT_WATCH_ADDR=100538d0,10053490 NS_JIT_WATCH_DUMPS=0'
ENV='NS_JIT_TRACE_RING=1 NS_JIT_WATCH_DUMPS=0 NS_TERM_DUMP=1'
# #481: drop the wrapper's default NS_ROM_LENIENT=1. Lenient patch mode is a NEWWORLD-ROM
# PORTING diagnostic -- it suppresses relocated-pattern patch aborts so a new ROM can be
# probed. Applied to this Mac OS 8.6 boot it let failed patches slide and the guest branched
# to PC=0 (isolated by bisect: every other preset env var boots fine, this one alone
# reproduces the crash). UNSET rather than =0 so the intent is explicit at the profile level.
UNSET='NS_ROM_LENIENT'
TIMEOUT=20
LABEL='oracle-86-cfm'
PREFS=SheepShaver/tools/prefs-templates/macos86-hd.prefs

# ── Asset needs (#355; consumed by `sheep`, accepted-and-ignored by ss-slot-boot.sh) ─────
# This profile boots the paravirtual 8.6 HD template above, not the NewWorld/HEAVY path,
# so it needs the OldWorld ROM + the 8.6 disk (which ss-slot-boot.sh copies per-run itself,
# since it arrives as a `disk` line in the prefs template rather than via NS_M18_ATA_IMAGE).
ASSETS='rom-oldworld disk-macos86'
