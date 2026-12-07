# heavy-ata-aim-addbus — #316 all-guest ATA Manager/AddBus acceptance profile.
#
# WHAT: heavy-frontier's NewWorld gates plus the ATA device, real KeyLargo ATA AIM parcel,
# full DT mirror, canonical relocated V=P fix, and the measured Hnfo/interrupt-table
# publication needed by the real handler path. The IRP page
# alias and faithful ESCC topology expose one coherent guest-authored interrupt context;
# guest PIC-window replay remains active while POKE #14's synthetic source-19 drive is off.
# This profile intentionally has no DT_BLOB and no host-authored driver-ist.
#
# ACCEPTANCE (#316): the ROM's own .ATALoad/NativeATAMgr path registers the bus/device.
# The retired host CFM/DriverLoader/AddBus scheduler is absent, as is DT_BLOB. With a bootable
# locked APM disk the read-only observer proves PB v2/selector 0x93, then the guest executes
# IDENTIFY -> 0x91 -> READ SECTORS, assigns BootDrive 8,
# links its DQE, creates the boot VCB, and reaches Finder with balanced ATA IRQs.
# The profile omits media so it remains safe and portable. For the exact medium arm append
#   --env 'NS_M18_ATA_IMAGE=/dev/fd/9' 9<'/path/to/read-only-apm.raw'
# and judge IDENTIFY completion, EOI/lower, enumeration, and mount separately. Bus ID 0 is valid.
# NS_M18_HEAVY_68K is intentionally absent: NewWorld's graduated HEAVY path is
# default-on through MachineFrontierGate, and this acceptance profile exercises
# that production default. USB/HID are likewise absent after #480 graduation; explicit
# `NS_M18_DEV_USB=0 NS_M18_USB_HID_MOUSE=0` supplies their off arm.
# light-contingency.profile pins the explicit HEAVY =0 control.

ENV='NS_M18_TRAMPOLINE=1 NS_M18_NK_SUPERVISOR=1 NS_M18_PAGED_MMU=1 NS_M18_LIVE_KDP=1 NS_NW_PIC=1 NS_NW_HOST_IRQ=1 NS_NW_IRQ_CONSUME=1 NS_M18_DTBASE_PROPAGATE=1 NS_M18_UNIVTABLE_PROPAGATE=1 NS_M18_DEV_ATA=1 NS_M18_DISK_BOOTDEV=1 NS_M18_DISK_SERVE=1 NS_M18_KEYLARGO_ATA_PARCEL=1 NS_M18_DT_MIRROR_FULL=1 NS_M18_OFCI_AAPL_INTERRUPTS=0 NS_M18_OFCI_ESCC_TOPOLOGY=1 NS_M18_ATA_ACCEPT=1 NS_M18_NW_DISK_AUTOMOUNT=0 NS_M18_HWINFO_PUBLISH=1 NS_M18_LOWMEM_ALIAS=1 NS_M18_IRP_ALIAS=1 NS_M18_PIC_VWIN=1 NS_M18_IPL_MIRROR=1 NS_M18_SYNTH_PIC_TICK=0 NS_M18_OFCI_BOOTPATH=/pci/mac-io/ata-3/ata-disk@0:6'
TIMEOUT=115
LABEL='heavy-ata-aim-addbus'
EXPECT='[ATA-ACCEPT] NativeATAMgr(AddATABus) guest call;;version=2 selector=0x93;;order=EC@;;>91@;;>20@;;:PASS;;[ATA-ACCEPT] boot-vcb=PASS;;[ATA-ACCEPT] summary native_addbus=PASS;;[SYSV] osVersion=0x0921;;[READY]'

# ── Asset needs (#355; consumed by `sheep`, accepted-and-ignored by ss-slot-boot.sh) ─────
# Logical names from SheepShaver/tools/assets.toml. `sheep boot` preflights these BEFORE
# launching, so a missing asset fails in ~2s naming its remedy instead of failing mid-boot
# (`trampoline-elf` is optional validation/override; a wrong ROM is [S2B-ROM-MISMATCH]).
ASSETS='rom-newworld trampoline-elf iso-921'
# The faithful-ATA boot disk this recipe mounts (NS_M18_DEV_ATA + DISK_BOOTDEV + the :6
# bootpath above). `sheep boot` copies it per-run WRITABLE and sets NS_M18_ATA_IMAGE itself —
# pointing the emulator at the shared asset corrupts it. heavy-finder INHERITS this line.
ATA_IMAGE=disk-ata-921
