# Compatibility name retained for the Rage128Ps game census. The inherited
# product ATI profile now owns this exact OF/PCI identity by default. Mac OS
# 9.2's installed ATI software attaches without a host-injected NDRV; the
# census may still inject its verified user-owned PEF as an oracle control.
# Preserve the parent's bounded PM4 trace/executor gates: the Ps control must
# measure the same drawing path as Rage128Pd or a quiet run is not comparable.
INHERIT=newworld-ati-cursor
# Ps uses the documented default-destination F.7/F.11 HOSTDATA form for
# Finder chrome. Its exact Ps-only executor prevents completed window draws
# from leaving the menu bar and scrollbars stale.
ENV='NS_EXPERIMENTAL_ATI_RAGE128PS_IDENTITY=1 NS_M18_RAGE128PS_FINDER_HOSTDATA=1'
TIMEOUT=180
LABEL='newworld-ati-rage128ps-spike'
EXPECT=''
