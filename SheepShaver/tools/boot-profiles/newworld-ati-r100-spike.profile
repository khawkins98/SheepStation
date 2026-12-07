# Identity/attachment spike for the Apple OEM Radeon AGP R100 (#331).
#
# This is a bounded R100 device model. It advertises the researched
# ATY,Rage6ag/ATY,Rage6/1002:5144 identity and executes only measured R100 CP
# families through the shared ATI carrier. A research arm must pass a user-owned
# standalone Rage6ag PEF with NS_EXPERIMENTAL_ATI_R100_NDRV=/path/to/fragment;
# NewSheep deliberately does not ship ATI's proprietary binary.
# Keep the inherited PM4 flags enabled: disabling PM4_2D lets the Finder shell
# appear but strands the NDRV in a synchronous fence wait, a false boot success.
INHERIT=newworld-ati-cursor
ENV='NS_EXPERIMENTAL_ATI_R100_IDENTITY=1'
TIMEOUT=180
LABEL='newworld-ati-r100-spike'
EXPECT=''
