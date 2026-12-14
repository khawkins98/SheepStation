#!/bin/sh
# Run once from diskless Alpine as root. The host supplies only read-only
# block devices. /dev/vdb holds a signed repository or a host-verified
# application installation. /dev/vdc carries the trusted bootstrap files.
set -eu

# Only the fixed bootstrap can supply an ID. The guest application and
# .desktop metadata never select a package or supply install arguments.
app=mousepad
extras=
if [ -f /tmp/profile ]; then
    read -r app binary extras </tmp/install-profile
    test "$app" = "$(cat /tmp/profile)"
fi
if [ -f /tmp/restore.sh ]; then
    sh /tmp/restore.sh "$app"
    echo "UC RESTORED $app"
else
    mkdir /repo
    tar -C /repo -xf /dev/vdb
    # The validated dependency list is space separated. No shell
    # expansion or desktop metadata may add packages to this transaction.
    set -f
    set -- "$app" $extras
    set +f
    apk --no-progress --no-network --repositories-file /dev/null -X /repo/main -X /repo/community add \
        sway grim dbus "$@" font-dejavu xkeyboard-config
    if [ -f /tmp/profile ]; then
        apk --no-network --repositories-file /dev/null verify /repo/community/aarch64/"$app"-[0-9]*.apk
        owner=$(apk --no-network --repositories-file /dev/null info --who-owns "$binary")
        # Writer lives in the common package. The writer component
        # adds its document filter and the GTK plug-in supplies Wayland.
        provider=$app
        if [ "$app" = libreoffice-writer ]; then provider=libreoffice-common; fi
        case "$owner" in
            "$binary is owned by $provider-"[0-9]*) ;;
            *) exit 1 ;;
        esac
    fi
fi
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
if [ -x /tmp/volume ]; then
    # Port 2 belongs only to the privilege-dropping FUSE helper. The
    # gallery user can access /mac only after the Classic Share action.
    test -f /tmp/profile
    passwd -l root
    adduser -D -s /bin/sh volumeapp
    test "$(id -u volumeapp)" != "$(id -u gallery)"
    for i in 1 2 3 4 5; do
        for port in /sys/class/virtio-ports/vport*p2; do
            if [ -f "$port/name" ] && [ "$(cat "$port/name")" = uc.D ] && [ -c "/dev/${port##*/}" ]; then
                ln -s "/dev/${port##*/}" /run/uc-D
                break 2
            fi
        done
        sleep 1
    done
    test -c /run/uc-D || { echo "NO FRAME PORT"; exit 1; }
    chown root /run/uc-D
    chmod 600 /run/uc-D
    modprobe fuse || test -c /dev/fuse
    mkdir -m 000 /mac
    /tmp/volume "$(id -u volumeapp)" "$(id -g volumeapp)" </dev/null >/dev/null 2>&1 &
fi
stty raw -echo
printf '\nUC SHARED READY\n'
su -s /bin/sh gallery -c '
    set -eu
    if [ -f /tmp/profile ]; then
        mkdir -p "$HOME/.config/gtk-3.0"
        cp /tmp/platinum.css "$HOME/.config/gtk-3.0/gtk.css"
        if [ -x /tmp/volume ]; then
            echo "file:///mac Mac OS 9" > "$HOME/.config/gtk-3.0/bookmarks"
        fi
    fi
    export XDG_RUNTIME_DIR=/run/unclassic
    export WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1
    export GDK_BACKEND=wayland NO_AT_BRIDGE=1 GTK_THEME=Adwaita
    export GSETTINGS_BACKEND=memory XDG_CURRENT_DESKTOP=XFCE
    cd "$HOME"
    exec dbus-run-session -- /tmp/helper
' </dev/null >/tmp/editor.log 2>&1 || true
printf '\nUC EDITOR ENDED\n'
