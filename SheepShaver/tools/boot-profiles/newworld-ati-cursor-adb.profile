# ATI cursor control arm (#681), with mouse transport pinned to ADB.
#
#   SheepShaver/tools/sheep boot --profile newworld-ati-cursor-adb \
#       --system /Users/Shared/macemu/macos922-games-installed.dsk
#
# This profile exists only for an observable ATI-on/off transport comparison:
# without ADB, the control arm publishes no guest cursor position. The low-memory
# trace samples on ADB Talk cadence and distinguishes an unstaged cursor from a
# stale sensor. Other gates intentionally match newworld-ati-cursor.
INHERIT=newworld-native-product
HARNESS_DIAGNOSTICS=1
PREFS=SheepShaver/tools/prefs-templates/newworld-ati-hardcursor-adb.prefs
ENV='NS_M18_DEV_ATI=1 NS_M18_ATI_APERTURES=1 NS_M18_ATI_AGP_TOPOLOGY=1 NS_M18_ATI_PM4_TRACE=1 NS_M18_ATI_PM4_2D=1 NS_INPUT_MOTION_TRACE=1 NS_M18_CURSOR_LOWMEM_TRACE=1'
TIMEOUT=300
LABEL='newworld-ati-cursor-adb'
EXPECT=''
