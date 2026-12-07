# WHAT:  #2871/#2851 SheepStation's New Classic launch (Settings -> Advanced -> System architecture).
#        Retail v02.28 ROM, NO NanoKernel (newclassic host PseudoKernel), booting the Mac's
#        installed 9.2.2 system disk through the boot-time .Disk HLE seam (NS_II_BOOT_DISK_HLE).
#        The caller supplies the disk with --system: sheep sets NS_M18_ATA_IMAGE to that file
#        (no copy), and NS_PK_DISK_RW=1 attaches it READ-WRITE, so guest changes persist.
#        Before each New Classic session SheepStation takes an APFS clone of the disk and
#        refuses the launch if it cannot (Ken 2026-11-07, "middle path"); a direct
#        `sheep boot --system` takes no snapshot. With --media instead, sheep boots its own
#        disposable per-run copy and writes land only there.
#        The caller's --prefs (the Mac's own, carrying `architecture newclassic`) replaces PREFS
#        below, as for every SheepStation launch. No ISO/disk asset is pinned: the medium is
#        always the caller's. The research profiles newclassic-iso-922 / newclassic-disk-922
#        keep their per-run copies (ATA_IMAGE) and are not affected.
# BUILD: any build with machine/pseudo_kernel.cpp (New Classic, #2851).
# GUARD: [ARCHITECTURE] architecture=newclassic; [II-DISK] newclassic attach READ-WRITE;
#        [II-DISK] seam RETURNED installed=1; [PK-HB].
PREFS=SheepShaver/tools/prefs-templates/newclassic-v0228.prefs
ASSETS='rom-newworld-922'
ENV='NS_II_BOOT_DISK_HLE=1 NS_PK_DISK_RW=1'
# A product launch: no harness diagnostic presets (same policy as newworld-product-base).
HARNESS_DIAGNOSTICS=0
TIMEOUT=240
LABEL='newclassic-product-v0228'
EXPECT=''
