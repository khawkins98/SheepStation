# WHAT: #995 staging path: boot the known-good Mac OS 8.6 maintenance system and run
#       Apple's complete System 7.5.3 installer onto the fresh 256 MiB Copland target.
# BUILD: standard JIT build; create/register disk-copland-spike and system-753-install.
# GUARD: preserve the run-local target only after the guest installer reports success.
ENV='NS_TERM_DUMP=1'
UNSET='NS_ROM_LENIENT'
TIMEOUT=900
LABEL='copland-753-install'
PREFS=SheepShaver/tools/prefs-templates/copland-753-install.prefs
ASSETS='rom-copland-tnt disk-macos86 disk-copland-spike system-753-install'
