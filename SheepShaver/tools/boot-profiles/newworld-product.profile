# NewWorld product launcher contract for SheepStation.
#
# Use the shared diagnostic-free product machine contract. Product VMs can contain a freshly
# installed 9.2.2 target, and their prefs are supplied by SheepStation after `--` rather than
# by this profile.
# Lifecycle truth remains in the guest's authentic READY/Cuda RESET/POWERDOWN records and the
# child exit status; release-specific acceptance stays in newworld-e2e*.profile.
INHERIT=newworld-product-base
TIMEOUT=240
LABEL='newworld-product'
EXPECT=''
