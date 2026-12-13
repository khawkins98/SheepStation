#!/bin/sh
# Run once from diskless Alpine as root. The host supplies only read-only
# block devices. /dev/vdb holds signed repositories, /dev/vdc this helper.
set -eu

mkdir /repo
tar -C /repo -xf /dev/vdb
apk --no-progress --no-network --repositories-file /dev/null -X /repo/main -X /repo/community add \
    sway grim dbus mousepad font-dejavu xkeyboard-config
adduser -D -s /bin/sh gallery
mkdir -m 700 /run/unclassic
chown gallery /run/unclassic
modprobe virtio_console || true
for i in 1 2 3 4 5; do
    for port in /sys/class/virtio-ports/vport*p1; do
        if [ -f "$port/name" ] && [ "$(cat "$port/name")" = uc.frames ] && [ -c "/dev/${port##*/}" ]; then
            ln -s "/dev/${port##*/}" /run/uc-frames
            break 2
        fi
    done
    sleep 1
done
test -c /run/uc-frames || { echo "NO FRAME PORT"; exit 1; }
chmod 600 /run/uc-frames
chown gallery /run/uc-frames
stty raw -echo
printf '\nUC SHARED READY\n'
su -s /bin/sh gallery -c '
    export XDG_RUNTIME_DIR=/run/unclassic
    export WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1
    export GDK_BACKEND=wayland NO_AT_BRIDGE=1 GTK_THEME=Adwaita
    export GSETTINGS_BACKEND=memory XDG_CURRENT_DESKTOP=XFCE
    cd "$HOME"
    exec dbus-run-session -- /tmp/helper
' </dev/null >/tmp/editor.log 2>&1 || true
printf '\nUC EDITOR ENDED\n'
