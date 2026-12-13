#!/bin/sh
# Fresh RAM-only Alpine. /dev/vdb carries the pinned installed files, never APKs.
set -eu
read -r app binary rest </tmp/layer-profile
sh /tmp/restore.sh "$app"
test ! -e /usr/share/cache-probe
touch /usr/share/cache-probe
echo "UC-RESTORED"
sha256sum "$binary"
adduser -D -s /bin/sh gallery
mkdir -m 700 /run/unclassic
chown gallery /run/unclassic
su -s /bin/sh gallery -c '
    set -eu
    cd "$HOME"
    export XDG_RUNTIME_DIR=/run/unclassic
    export WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1
    export GDK_BACKEND=wayland NO_AT_BRIDGE=1 GTK_THEME=Adwaita
    export GSETTINGS_BACKEND=memory XDG_CURRENT_DESKTOP=XFCE
    exec dbus-run-session -- sh /tmp/window.sh
'
