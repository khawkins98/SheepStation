# WHAT: #995 positive control: boot the preserved, freshly installed System 7.5.3 disk
#       with the period-correct TNT ROM and no synthetic startup modifier.
# GUARD: require guest-visible Finder and [SYSV] osVersion=0x0753 before using this disk
#        as the base of a Copland arm.
ENV='NS_TERM_DUMP=1'
UNSET='NS_ROM_LENIENT'
TIMEOUT=90
LABEL='copland-753-boot'
PREFS=SheepShaver/tools/prefs-templates/copland-753-boot.prefs
ASSETS='rom-copland-tnt disk-copland-753'
