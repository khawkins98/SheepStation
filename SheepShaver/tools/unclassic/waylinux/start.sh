#!/bin/sh
# Run once from diskless Alpine as root. The host supplies only read-only
# block devices. /dev/vdb holds signed repositories, /dev/vdc this helper.
set -eu
mkdir /repo
tar -C /repo -xf /dev/vdb
apk --no-progress --no-network --repositories-file /dev/null -X /repo/main -X /repo/community add \
    sway grim galculator font-dejavu xkeyboard-config
adduser -D -s /bin/sh gallery
mkdir -m 700 /run/unclassic
chown gallery /run/unclassic
mkdir -p /home/gallery/.config/gtk-3.0 /home/gallery/.config/galculator
cat > /home/gallery/.config/gtk-3.0/gtk.css <<'STYLE'
button {
    border: 1px solid black;
    color: black;
    background: white;
    box-shadow: none;
    font: bold 16px "DejaVu Sans";
}
button:hover { border-width: 2px; }
button:active { background: black; color: white; }
STYLE
printf '[general]\nshow_menu_bar=FALSE\n' > /home/gallery/.config/galculator/galculator.conf
chown -R gallery /home/gallery/.config
stty raw -echo
exec su -s /bin/sh gallery -c '
    export XDG_RUNTIME_DIR=/run/unclassic
    export WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1
    export GDK_BACKEND=wayland NO_AT_BRIDGE=1 GTK_THEME=Adwaita
    exec /tmp/helper
'
