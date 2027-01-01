#!/bin/bash
# Runs INSIDE the new clean image as root, once (docs/dev/VIRTUAL-MAC.md). Never run it on a real Mac. The steps lume 0.11.18 skips when its updatePreboot call
# fails with -69854 seconds after boot, plus marker ownership and "seen" flags for Setup Assistant.
set -u
[ "$(sysctl -n kern.hv_vmm_present)" = 1 ] || { echo "not a virtual Mac; nothing changed"; exit 1; }
until /usr/sbin/diskutil info / >/dev/null 2>&1; do sleep 2; done
/usr/sbin/diskutil apfs updatePreboot / >/tmp/preboot.log 2>&1; echo "updatePreboot exit $?"
for f in .AppleSetupDone .AppleDiagnosticsSetupDone; do touch /var/db/$f; chown root:wheel /var/db/$f; chmod 644 /var/db/$f; done
defaults write /Library/Preferences/com.apple.loginwindow autoLoginUser -string lume
defaults write /Library/Preferences/com.apple.loginwindow GuestEnabled -bool false
launchctl enable system/com.openssh.sshd
B=$(sw_vers -buildVersion); P=$(sw_vers -productVersion)
apply() { d=$1; shift
  for k in DidSeeAccessibility DidSeeAppearanceSetup DidSeeCloudSetup DidSeePrivacy DidSeeScreenTime DidSeeSiriSetup \
           DidSeeTouchIDSetup DidSeeTrueToneSetup DidSeeiCloudLoginForStorageServices; do "$@" write "$d" $k -bool true; done
  "$@" write "$d" GestureMovieSeen -string none; "$@" write "$d" selectedFDEEscrowType -string DeclinedFDE
  for k in LastSeenAgeRangeSelectionProductVersion LastSeenCloudProductVersion LastSeenDiagnosticsProductVersion; do "$@" write "$d" $k -string "$P"; done
  "$@" write "$d" LastSeenBuddyBuildVersion -string "$B"; }
apply /Library/Preferences/com.apple.SetupAssistant defaults
apply com.apple.SetupAssistant sudo -u lume -H defaults
sudo -u lume -H defaults -currentHost write com.apple.loginwindow MiniBuddyLaunch -bool false
# A throwaway test Mac must not sleep, lock, or download an OS update behind our back.
pmset -a sleep 0 displaysleep 0 disksleep 0
sudo -u lume -H defaults -currentHost write com.apple.screensaver idleTime -int 0
defaults write /Library/Preferences/com.apple.SoftwareUpdate AutomaticDownload -bool false
defaults write /Library/Preferences/com.apple.SoftwareUpdate AutomaticallyInstallMacOSUpdates -bool false
ls -la /var/db/.Apple*Done; spctl --status; csrutil status; pmset -g | grep -E ' sleep|displaysleep'
