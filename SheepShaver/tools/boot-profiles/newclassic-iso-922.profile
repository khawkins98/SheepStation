# WHAT:  #2851 New Classic (experimental, opt-in): retail v02.28 ROM, NO NanoKernel (newclassic host
#        PseudoKernel), booting the universal 9.2.2 installer ISO through the boot-time
#        .Disk HLE seam to the Finder ([SYSV] at ~20 s, [READY] at ~42 s, PK-5).
#        sheep copies the ISO per run (ATA_IMAGE); newclassic attaches it READ-ONLY.
# BUILD: any build with machine/pseudo_kernel.cpp (New Classic, #2851).
# GUARD: [PK-DEV] cursor task (#2851: the pointer is serviced, see PkVblCursorService);
#        [PK-T1] REACHED ... clean, [PK-SYSV] ... clean, and [PK-HB] liveness lines.
PREFS=SheepShaver/tools/prefs-templates/newclassic-v0228.prefs
ASSETS='rom-newworld-922 iso-922'
ATA_IMAGE=iso-922
ENV='NS_II_BOOT_DISK_HLE=1'
TIMEOUT=120
LABEL='newclassic-iso-922'
EXPECT='[PK-SYSV];;[PK-DEV] cursor task: JCrsrTask;;[SYSV] osVersion=0x0922;;[READY] desktop settled'
SCREEN_EXPECT=FINDER
