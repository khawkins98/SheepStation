#!/bin/sh
# Only a new, empty private output disk is writable. Never snapshot live
# homes, device files, /run, or a full system root with machine identity.
set -eu
cd /
mkdir /repo
tar -C /repo -xf /dev/vdb
apk --no-network --repositories-file /dev/null verify /repo/*/aarch64/*.apk > /tmp/verified
test "$(grep -c ': OK$' /tmp/verified)" = 121
apk info | sort >/tmp/original
find usr -type f -o -type l | sort >/tmp/before
apk --no-progress --no-network --repositories-file /dev/null -X /repo/main -X /repo/community add \
    sway grim dbus abiword font-dejavu xkeyboard-config >/tmp/install
test "$(apk info --who-owns /usr/bin/abiword)" = '/usr/bin/abiword is owned by abiword-3.0.8-r0'
apk info | sort >/tmp/installed
comm -13 /tmp/original /tmp/installed >/tmp/delta
test "$(wc -l </tmp/delta)" = 121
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
sha256sum /usr/bin/abiword
