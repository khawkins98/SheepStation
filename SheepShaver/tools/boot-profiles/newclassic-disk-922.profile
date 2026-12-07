# WHAT:  #2851 New Classic (experimental, opt-in): retail v02.28 ROM, NO NanoKernel (newclassic), booting a
#        PRIVATE per-run copy of the installed 9.2.2 apps disk (ATA_IMAGE, copied by sheep)
#        through the .Disk HLE seam with writes allowed (NS_PK_DISK_RW=1). The shared
#        original image is never opened.
# BUILD: any build with machine/pseudo_kernel.cpp (New Classic, #2851).
# GUARD: [PK-DEV] cursor task (#2851: the pointer is serviced, see PkVblCursorService);
#        [II-DISK] seam RETURNED installed=1; [PK-SYSV] ... clean; [PK-HB] liveness.
PREFS=SheepShaver/tools/prefs-templates/newclassic-v0228.prefs
ASSETS='rom-newworld-922 disk-apps-922'
ATA_IMAGE=disk-apps-922
ENV='NS_II_BOOT_DISK_HLE=1 NS_PK_DISK_RW=1'
TIMEOUT=180
LABEL='newclassic-disk-922'
EXPECT='[PK-SYSV];;[PK-DEV] cursor task: JCrsrTask;;[SYSV] osVersion=0x0922;;[READY] desktop settled'
SCREEN_EXPECT=FINDER
