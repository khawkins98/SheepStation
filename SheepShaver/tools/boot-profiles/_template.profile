# WHAT: <one-paragraph description of what this profile boots, where it gets to, and
#        what it is for. Be specific about the frontier/region reached so a reader can
#        tell at a glance whether this is the profile they want.>
# BUILD: <any build prerequisite — e.g. "needs the #37 NameRegistry fix on main". A
#        profile only sets env; it cannot fix a binary that lacks a needed code change.>
# GUARD: <the liveness check to run BEFORE trusting any dynamic finding from this boot —
#        e.g. "confirm blocks>=6058 / the VIA region / 0x500009c4". Early-wedge boots
#        produce wrong dynamic results.>
#
# Profile file format (consumed by ss-slot-boot.sh --profile):
#   - Blank lines and lines starting with '#' are ignored.
#   - Recognized keys (KEY=VALUE, one per line):
#       ENV=...      space-separated K=V env tokens (SAME parse + anti-';' guard as --env)
#       TIMEOUT=...  integer seconds before SIGTERM
#       LABEL=...    free-text lease label
#       PREFS=...    optional prefs/machine template path (maps to --prefs). Omit to use the
#                    built-in newworld default; set it for a non-default machine (e.g. an
#                    e2e-disk config). One profile = the WHOLE launch (gates + machine).
#       EXPECT=...   optional ';;'-separated boot-log assertions (maps to --expect)
#       ABSENT=...   optional ';;'-separated must-not-appear patterns (maps to --absent)
#       REACHED=...  optional ';;'-separated liveness controls (maps to --reached)
#       HARNESS_DIAGNOSTICS=0|1  wrapper diagnostic presets/tips (default 1)
#   - Quote the VALUE if it contains spaces (ENV almost always does). Surrounding single
#     or double quotes are stripped.
#   - CLI flags given AFTER --profile overlay/override these (e.g. --env adds vars,
#     --timeout replaces TIMEOUT). Convention: --profile FIRST, then ad-hoc overrides.
ENV='NS_TERM_DUMP=1'
TIMEOUT=15
LABEL='template'
