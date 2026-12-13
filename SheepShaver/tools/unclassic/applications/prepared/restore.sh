#!/bin/sh
# AbiWord 3.0.8-r0 on the pinned Alpine live boot only. The caller must
# verify the private layer digest before exposing it as a block device.
set -eu
cd /
test "$(cat /sys/block/vdb/ro)" = 1
test ! -e /dev/vdd
test ! -e /repo
tar -xf /dev/vdb
test "$(apk info --who-owns /usr/bin/abiword)" = '/usr/bin/abiword is owned by abiword-3.0.8-r0'
apk info -e sway grim dbus abiword font-dejavu xkeyboard-config >/dev/null
test ! -e /var/lib/dbus/machine-id
mkdir -p /var/lib/dbus
dbus-uuidgen --ensure
