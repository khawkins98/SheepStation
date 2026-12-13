#!/bin/sh
# Only a new, empty private output disk is writable. Never snapshot live
# homes, device files, /run, or a full system root with machine identity.
set -eu
cd /
read -r app binary owner count digest extras </tmp/layer-profile
# The final field contains only trusted, space-separated package IDs.
set -f
set -- "$app" $extras
set +f
mkdir /repo
tar -C /repo -xf /dev/vdb
apk --no-network --repositories-file /dev/null verify /repo/*/aarch64/*.apk > /tmp/verified
test "$(grep -c ': OK$' /tmp/verified)" = "$count"
apk info | sort >/tmp/original
find usr -type f -o -type l | sort >/tmp/before
apk --no-progress --no-network --repositories-file /dev/null -X /repo/main -X /repo/community add \
    sway grim dbus "$@" font-dejavu xkeyboard-config >/tmp/install
test "$(apk info --who-owns "$binary")" = "$binary is owned by $owner"
test "$(sha256sum "$binary")" = "$digest  $binary"
apk info | sort >/tmp/installed
comm -13 /tmp/original /tmp/installed >/tmp/delta
test "$(wc -l </tmp/delta)" = "$count"
xargs apk info --contents </tmp/delta >/tmp/all
grep -v -e ' contains:$' -e '^$' /tmp/all >/tmp/files
# Include generated GTK and GLib caches absent from the APK file list.
find usr -type f -o -type l | sort >/tmp/after
comm -13 /tmp/before /tmp/after >>/tmp/files
sort -u /tmp/files >/tmp/paths
while IFS= read -r path; do
    case "$path" in
        */../*|*/./*|*//*|*/machine-id) exit 1 ;;
        usr/bin/*|usr/lib/*|usr/libexec/*|usr/share/*|etc/fonts/*|etc/gtk-3.0/*|etc/dbus-1/*|etc/xdg/*|etc/pkcs11/*|etc/sway/*|etc/conf.d/dbus|etc/init.d/dbus|etc/user/*) ;;
        # Scope the extra files to the exact profiles that need them.
        usr/sbin/xfce4-kiosk-query) test "$app" = mousepad || test "$app" = ristretto ;;
        usr/include/python3.14/pyconfig.h|etc/inputrc|etc/terminfo/*) test "$app" = gnumeric ;;
        etc/apk/protected_paths.d/ca-certificates.list|etc/ca-certificates.conf|etc/ca-certificates/update.d/certhash|etc/vdpau_wrapper.cfg|usr/sbin/update-ca-certificates) test "$app" = ristretto ;;
        usr/sbin/faillock|usr/sbin/mkhomedir_helper|usr/sbin/pam_namespace_helper|usr/sbin/pam_timestamp_check|usr/sbin/pwhistory_helper|usr/sbin/unix_chkpwd) test "$app" = ristretto ;;
        *) echo "Unexpected package file"; exit 1 ;;
    esac
    test -f "$path" || test -L "$path"
done </tmp/paths
# Keep the signed package inventory so apk can answer ownership queries.
# Passwords, service state and device identity must stay in the builder.
tar -cf /dev/vdd --numeric-owner --no-recursion -T /tmp/paths \
    etc/apk/world lib/apk/db/installed lib/apk/db/scripts.tar.gz lib/apk/db/triggers
sync
echo "UC-PREPARED $(wc -l </tmp/paths)"
sha256sum "$binary"
