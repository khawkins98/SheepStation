#!/bin/sh
# The caller verifies the private layer digest before exposing it as a block
# device. The separate host bootstrap pins the requested executable.
set -eu
cd /
read -r app binary owner count digest extras </tmp/layer-profile
test "$app" = "${1:-abiword}"
# The final field contains only trusted, space-separated package IDs.
set -f
set -- "$app" $extras
set +f
test "$(cat /sys/block/vdb/ro)" = 1
test ! -e /dev/vdd
test ! -e /repo
tar -xf /dev/vdb
test "$(apk info --who-owns "$binary")" = "$binary is owned by $owner"
test "$(sha256sum "$binary")" = "$digest  $binary"
apk info -e sway grim dbus "$@" font-dejavu xkeyboard-config >/dev/null
test ! -e /var/lib/dbus/machine-id
mkdir -p /var/lib/dbus
dbus-uuidgen --ensure
