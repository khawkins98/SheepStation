#!/bin/sh
set -eu
mkdir /repo
tar -C /repo -xf /dev/vdb
# Only these closed profiles can select packages and user accounts.
profile=$(cat /tmp/profile)
managed_terminal=no
mux_mode=no
extra_apk=""
case "$profile" in
    MUX|MUXT|MUXD|MUXTD|MUXN|MUXNT|MUXND|MUXNTD|T|TD|N)
        case "$profile" in
            MUX*) mux_mode=yes;;
        esac
        case "$profile" in
            *N*T*D*) slots="N T D";;
            *N*T*) slots="N T";;
            *N*D*) slots="N D";;
            *T*D*) slots="T D";;
            *N*) slots="N";;
            *T*) slots="T";;
            *D*) slots="D";;
            *) slots="";;
        esac
        if [ -f /tmp/managed-terminal ]; then
            managed_terminal=yes
        fi
        apps=""
        if [ "$mux_mode" = yes ]; then
            apps=dbus
            set -f
            if [ -f /tmp/manifest-packages ]; then
                while read -r pkg; do
                    [ -n "$pkg" ] && apps="$apps $pkg"
                done </tmp/manifest-packages
            fi
            set +f
            case " $apps " in
                *" libreoffice-writer "*)
                    case " $apps " in
                        *" ristretto "*)
                            # libreoffice-common (qt6-qtmultimedia) + ristretto/tumbler
                            # (ffmpeg-libavcodec) jointly trigger optional qt6-qtmultimedia-ffmpeg
                            # via install_if even though neither staged archive contains it.
                            extra_apk="!qt6-qtmultimedia-ffmpeg"
                            ;;
                    esac
                    ;;
            esac
        fi
        ;;
    *) exit 1;;
esac
if [ "$mux_mode" = yes ]; then
    apk --no-progress --no-network --repositories-file /dev/null -X /repo/main -X /repo/community add sway wayvnc neatvnc aml $apps font-dejavu xkeyboard-config $extra_apk
elif [ -n "$apps" ]; then
    apk --no-progress --no-network --repositories-file /dev/null -X /repo/main -X /repo/community add $apps
fi
rm -rf /repo
# Only library or workspace sessions with an independently approved shell archive get
# Readline. Install before starting any unprivileged user processes.
if test -f /tmp/shell.tar; then
    mkdir /shell
    mv /tmp/inputrc /shell/inputrc
    tar -C /shell -xf /tmp/shell.tar
    apk --no-progress --no-network --repositories-file /dev/null -X /shell/main -X /shell/community add bash
    test -x /bin/bash
fi
modprobe virtio_console || true
modprobe virtio_net 2>/dev/null || true
if [ -e /sys/class/net/eth0 ]; then
    ip link set lo up 2>/dev/null || ifconfig lo up 2>/dev/null || true
    ip link set eth0 up 2>/dev/null || ifconfig eth0 up 2>/dev/null || true
    cat >/tmp/uc-dhcp.sh <<'DHCPEOF'
#!/bin/sh
case "$1" in
    deconfig)
        ip addr flush dev "$interface" 2>/dev/null || true
        ;;
    bound|renew)
        pfx=24
        case "${subnet:-255.255.255.0}" in
            255.255.255.0) pfx=24;;
            255.255.0.0) pfx=16;;
            255.0.0.0) pfx=8;;
        esac
        ip addr flush dev "$interface" 2>/dev/null || true
        ip addr add "$ip/$pfx" dev "$interface" 2>/dev/null || ifconfig "$interface" "$ip" netmask "${subnet:-255.255.255.0}" up
        for r in ${router:-}; do
            ip route replace default via "$r" dev "$interface" 2>/dev/null || route add default gw "$r" 2>/dev/null || true
            break
        done
        if [ -n "${dns:-}" ]; then
            : >/etc/resolv.conf
            for d in $dns; do
                echo "nameserver $d" >>/etc/resolv.conf
            done
        fi
        ;;
esac
DHCPEOF
    chmod 755 /tmp/uc-dhcp.sh
    udhcpc -i eth0 -n -q -t 5 -T 1 -s /tmp/uc-dhcp.sh >/tmp/uc-dhcp.log 2>&1 || true
fi
for slot in $slots; do
    case "$slot" in
        N) user=notesapp;; T) user=termapp;; D) user=volumeapp;; esac
    adduser -D -s /bin/sh "$user"
    chmod 700 "/home/$user"
    for i in 1 2 3 4 5; do
        for port in /sys/class/virtio-ports/vport*p*; do
            if [ -f "$port/name" ] && [ "$(cat "$port/name")" = "uc.$slot" ] && [ -c "/dev/${port##*/}" ]; then
                ln -s "/dev/${port##*/}" "/run/uc-$slot"
                break 2
            fi
        done
        sleep 1
    done
    test -c "/run/uc-$slot" || { echo "NO FRAME PORT"; exit 1; }
    chmod 600 "/run/uc-$slot"
    # Only the volume and reusable terminal helpers open a port as
    # root. The interactive UID must never be able to reopen their ports.
    if [ "$slot" = D ] || { [ "$slot" = T ] && [ "$managed_terminal" = yes ]; }; then
        chown root "/run/uc-$slot"
    else
        chown "$user" "/run/uc-$slot"
    fi
done
if [ "$mux_mode" = yes ]; then
    i=1
    while [ "$i" -le 32 ]; do
        adduser -D -H -s /bin/sh -u $((2000 + i)) "ucsess$i"
        i=$((i + 1))
    done
    for i in 1 2 3 4 5; do
        for port in /sys/class/virtio-ports/vport*p*; do
            if [ -f "$port/name" ] && [ "$(cat "$port/name")" = "uc.mux" ] && [ -c "/dev/${port##*/}" ]; then
                ln -s "/dev/${port##*/}" /run/uc-mux
                break 2
            fi
        done
        sleep 1
    done
    test -c /run/uc-mux || { echo "NO FRAME PORT"; exit 1; }
    chmod 600 /run/uc-mux
    chown root /run/uc-mux
    test -f /tmp/manifest && chmod 600 /tmp/manifest && chown root /tmp/manifest
    case " $apps " in
        *" firefox "*)
            mkdir -m 755 /tmp/www
            tar -C /tmp/www -xf /dev/vdd
            if test -c /run/uc-D; then
                sed -i "s|<nav>|<nav><a href=\"file:///mac/\">Mac files</a>|" /tmp/www/index.html
            fi
            chmod -R a+rX,go-w /tmp/www
            test -f /tmp/www/index.html
            if [ -d /usr/lib/firefox/distribution ]; then
                echo '{"policies":{"DisableTelemetry":true}}' > /usr/lib/firefox/distribution/policies.json
            fi
            ;;
    esac
fi
cat >/tmp/user.js <<'PREFS'
user_pref("browser.aboutwelcome.enabled", false);
user_pref("datareporting.policy.firstRunURL", "");
user_pref("browser.shell.checkDefaultBrowser", false);
user_pref("browser.startup.homepage_override.mstone", "ignore");
user_pref("browser.startup.homepage", "file:///tmp/www/index.html");
user_pref("browser.toolbars.bookmarks.visibility", "never");
PREFS
if [ -f /tmp/firefox-prefs.js ]; then
    cat /tmp/firefox-prefs.js >>/tmp/user.js
fi
# The calculator manager copies this file into each fresh launch home.
# Keep the original keypad label size and leave the browser profile alone.
if [ -f /tmp/platinum.css ]; then
    cat /tmp/platinum.css >/tmp/gtk.css
    echo 'button { font: bold 16px "DejaVu Sans"; }' >>/tmp/gtk.css
else
    cat >/tmp/gtk.css <<'STYLE'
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
fi
chmod 644 /tmp/user.js /tmp/gtk.css
export WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1
export GDK_BACKEND=wayland NO_AT_BRIDGE=1 GTK_THEME=Adwaita MOZ_ENABLE_WAYLAND=1
stty raw -echo
mux_pid=""
if [ "$mux_mode" = yes ]; then
    /tmp/uc-mux --port /run/uc-mux --manifest /tmp/manifest </dev/null >/tmp/uc-mux.log 2>&1 &
    mux_pid=$!
    trap '[ -n "$mux_pid" ] && kill "$mux_pid" 2>/dev/null || :; [ -n "$mux_pid" ] && wait "$mux_pid" 2>/dev/null || :' TERM INT EXIT
fi
if test -c /run/uc-N; then
    su -s /bin/sh notesapp -c 'exec /tmp/notes' </dev/null >/tmp/notes.log 2>&1 &
fi
if test -c /run/uc-T; then
    # The disposable ISO normally accepts a passwordless root login.
    # Lock it before the interactive user can run any commands.
    passwd -l root
fi
if test -c /run/uc-D; then
    modprobe fuse || test -c /dev/fuse
    mkdir -m 000 /mac
    /tmp/volume "$(id -u volumeapp)" "$(id -g volumeapp)" </dev/null >/dev/null 2>&1 &
fi
printf '\nUC SHARED READY\n'
if test -c /run/uc-T; then
    # In a background shell job ash ignores SIGINT across exec, so even
    # a real PTY cannot interrupt foreground commands. Keep su foreground.
    # A closed terminal must not take down the independent app managers.
    if [ "$managed_terminal" = yes ]; then
        (ulimit -n 128 && ulimit -u 128 &&
            exec /tmp/terminal --managed "$(id -u termapp)" "$(id -g termapp)") </dev/null >/dev/null 2>&1 || :
    else
        su -s /bin/sh termapp -c 'ulimit -n 128 && ulimit -u 128 && exec /tmp/terminal' </dev/null >/dev/null 2>&1 || :
    fi
fi
# With no GUI packages selected there is no background manager to wait
# for. Keep the offline companion alive after the one-shot terminal exits.
if test "$slots" = T || test "$slots" = "T D"; then
    while :; do sleep 3600; done
fi
wait
