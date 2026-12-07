# Shared shipping machine contract for managed Mac OS 9.2.x.
#
# This deliberately does not inherit a `heavy-*` acceptance profile. Those
# profiles preserve investigation observers and explicit pre-graduation A/B
# arms; pulling them into SheepStation made an ordinary user launch carry
# diagnostic signal handling, clock/PM4 traces, and historical A/B overlays.
# NewWorld defaults own the reviewed graduated mechanisms, but the sealed ROM
# plan also requires their explicit selector values as its admission schema.
# ENV therefore keeps behavior/admission inputs and exact Rage128Ps only.
# Focused gates remain free to inherit this profile and add their own observers.
ENV='NS_M18_TRAMPOLINE=1 NS_M18_NK_SUPERVISOR=1 NS_M18_PAGED_MMU=1 NS_M18_LIVE_KDP=1 NS_NW_PIC=1 NS_NW_HOST_IRQ=1 NS_NW_IRQ_CONSUME=1 NS_M18_DTBASE_PROPAGATE=1 NS_M18_UNIVTABLE_PROPAGATE=1 NS_M18_DEV_ATA=1 NS_M18_DISK_BOOTDEV=1 NS_M18_DISK_SERVE=1 NS_M18_KEYLARGO_ATA_PARCEL=1 NS_M18_DT_MIRROR_FULL=1 NS_M18_OFCI_AAPL_INTERRUPTS=0 NS_M18_OFCI_ESCC_TOPOLOGY=1 NS_M18_NW_DISK_AUTOMOUNT=1 NS_M18_HWINFO_PUBLISH=1 NS_M18_LOWMEM_ALIAS=1 NS_M18_IRP_ALIAS=1 NS_M18_PIC_VWIN=1 NS_M18_IPL_MIRROR=1 NS_M18_SYNTH_PIC_TICK=0 NS_M18_OFCI_BOOTPATH=/pci/mac-io/ata-3/ata-disk@0:6 NS_M18_DEV_ATI=1 NS_M18_ATI_APERTURES=1 NS_M18_ATI_AGP_TOPOLOGY=1 NS_M18_ATI_PM4_2D=1 NS_EXPERIMENTAL_ATI_RAGE128PS_IDENTITY=1 NS_M18_RAGE128PS_FINDER_HOSTDATA=1'
# The slot wrapper is also the diagnostic harness, so its presets are intentionally
# evidence-heavy. Product launches opt out as one named policy; focused profiles can
# opt back in without reconstructing five raw flags. A caller's later --env/--setenv
# remains authoritative for an individual observer.
HARNESS_DIAGNOSTICS=0
ASSETS='rom-newworld trampoline-elf'
ATA_IMAGE=''
TIMEOUT=240
LABEL='newworld-product-base'
EXPECT=''
