# Native exact Rage128Ps display path with hardware cursor and USB mouse (#331, #681).
#
#   SheepShaver/tools/sheep boot --profile newworld-ati-cursor \
#       --system /Users/Shared/macemu/macos922-games-installed.dsk
#
# Add --gui for an interactive window; headless runs serve VNC on 5900+slot.
# Keep this gate set canonical: the topology gates prevent the driver trap, PM4
# gates execute and count drawing, and MOTION records the host/guest input range.
INHERIT=newworld-native-product
HARNESS_DIAGNOSTICS=1
PREFS=SheepShaver/tools/prefs-templates/newworld-ati-hardcursor.prefs
# Graphics applications can wait on Sound Manager callback work even when audio
# is not the test subject. Keep the callback clock live, but discard automation
# output so a muted harness cannot manufacture an apparent GPU/application hang.
ENV='NS_M18_DEV_ATI=1 NS_M18_ATI_APERTURES=1 NS_M18_ATI_AGP_TOPOLOGY=1 NS_M18_ATI_PM4_TRACE=1 NS_M18_ATI_PM4_2D=1 NS_EXPERIMENTAL_ATI_RAGE128PS_IDENTITY=1 NS_M18_RAGE128PS_FINDER_HOSTDATA=1 NS_INPUT_MOTION_TRACE=1 NS_M18_SDL_CURSOR_TRACE=1 SDL_AUDIODRIVER=disk SDL_AUDIO_DISK_OUTPUT_FILE=/dev/null'
TIMEOUT=300
LABEL='newworld-ati-cursor'
EXPECT=''
