#!/bin/sh
# The app and compositor run under the same disposable unprivileged user.
# An exact PID match is a mapping witness, not authentication.
set -eu
test "$(id -u)" != 0
sway -c /tmp/sway.conf >sway.log 2>&1 &
for i in $(seq 1 50); do
    [ -S "$XDG_RUNTIME_DIR/wayland-1" ] && break
    sleep .1
done
export WAYLAND_DISPLAY=wayland-1
export SWAYSOCK="$(echo "$XDG_RUNTIME_DIR"/sway-ipc.*.sock)"
read -r app binary rest </tmp/layer-profile
"$binary" >app.log 2>&1 &
pid=$!
for i in $(seq 1 100); do
    if swaymsg -r -t get_tree | grep -Eq "\"pid\": *$pid,"; then
        test "$(readlink /proc/$pid/exe)" = "$binary"
        grim -g "0,0 512x384" -t ppm /tmp/shot.ppm
        test "$(head -n 2 /tmp/shot.ppm | tail -n 1)" = "512 384"
        test "$(wc -c </tmp/shot.ppm)" = 589839
        echo "UC-MAPPED $pid $(id -u)"
        exit 0
    fi
    sleep .1
done
exit 1
