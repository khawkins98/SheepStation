# Lightweight Mac OS 9.2.2 Virtual Memory control/treatment contract (#1148).
#
# Reuse the diagnostic-free product machine and its authentic guest-Restart relaunch policy,
# but keep the experiment on the built-in framebuffer. The Rage128 selectors are explicit
# zeroes because these mechanisms default on when absent; UNSET would silently admit ATI and
# make a supposed no-ATI control boot indistinguishable from the shipping product path.
INHERIT=newworld-product
ENV='NS_M18_DEV_ATI=0 NS_M18_ATI_APERTURES=0 NS_M18_ATI_AGP_TOPOLOGY=0 NS_M18_ATI_PM4_2D=0 NS_EXPERIMENTAL_ATI_RAGE128PS_IDENTITY=0 NS_M18_RAGE128PS_FINDER_HOSTDATA=0'
TIMEOUT=240
LABEL='newworld-vm-control'
EXPECT=''
