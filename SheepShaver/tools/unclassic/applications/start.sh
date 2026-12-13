#!/bin/sh
set -eu
mkdir /repo
tar -C /repo -xf /dev/vdb
# Only these closed profiles can select packages and user accounts.
case "$(cat /tmp/profile)" in
    WCN) slots="W C N"; apps="firefox galculator";;
    TD) slots="T D"; apps="";;
    WCTD) slots="W C T D"; apps="firefox galculator";;
    WTD) slots="W T D"; apps=firefox;;
    CTD) slots="C T D"; apps=galculator;;
    T) slots=T; apps="";;
    WCT) slots="W C T"; apps="firefox galculator";;
    WT) slots="W T"; apps=firefox;;
    CT) slots="C T"; apps=galculator;;
    WC) slots="W C"; apps="firefox galculator";;
    W) slots=W; apps=firefox;;
    C) slots=C; apps=galculator;;
    *) exit 1;;
esac
apk --no-progress --no-network --repositories-file /dev/null -X /repo/main -X /repo/community add sway grim $apps font-dejavu xkeyboard-config
# Only library sessions with an independently approved shell archive get
# Readline. Install before starting any unprivileged user processes.
if test -f /tmp/shell.tar; then
    mkdir /shell
    mv /tmp/inputrc /shell/inputrc
    tar -C /shell -xf /tmp/shell.tar
    apk --no-progress --no-network --repositories-file /dev/null -X /shell/main -X /shell/community add bash
    test -x /bin/bash
fi
modprobe virtio_console || true
for slot in $slots; do
    case "$slot" in W) user=webapp;; C) user=calcapp;; N) user=notesapp;; T) user=termapp;; D) user=volumeapp;; esac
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
    if [ "$slot" != D ]; then chown "$user" "/run/uc-$slot"; fi
done
if test -c /run/uc-W; then
echo '{"policies":{"DisableTelemetry":true}}' > /usr/lib/firefox/distribution/policies.json
mkdir -m 700 /tmp/www
chown webapp /tmp/www
su -s /bin/sh webapp -c 'tar -C /tmp/www -xf -' < /dev/vdd
test -f /tmp/www/index.html
if test -c /run/uc-D; then
    # The demo keyboard deliberately omits URL punctuation. Put a fixed
    # local link in the disposable page without widening the input protocol.
    su -s /bin/sh webapp -c 'sed -i "s|<nav>|<nav><a href=\"file:///mac/\">Mac files</a>|" /tmp/www/index.html'
fi
fi
cat >/tmp/user.js <<'PREFS'
user_pref("browser.aboutwelcome.enabled", false);
user_pref("datareporting.policy.firstRunURL", "");
user_pref("browser.shell.checkDefaultBrowser", false);
user_pref("browser.startup.homepage_override.mstone", "ignore");
user_pref("browser.startup.homepage", "file:///tmp/www/index.html");
user_pref("browser.toolbars.bookmarks.visibility", "never");
PREFS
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
if test -c /run/uc-W; then
    su -s /bin/sh webapp -c 'exec /tmp/helper --manager W' </dev/null >/tmp/web.log 2>&1 &
fi
if test -c /run/uc-C; then
    su -s /bin/sh calcapp -c 'exec /tmp/helper --manager C' </dev/null >/tmp/calc.log 2>&1 &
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
    su -s /bin/sh termapp -c 'ulimit -n 128 && ulimit -u 128 && exec /tmp/terminal' </dev/null >/dev/null 2>&1 || :
fi
# With no GUI packages selected there is no background manager to wait
# for. Keep the offline companion alive after the one-shot terminal exits.
if test "$slots" = T || test "$slots" = "T D"; then
    while :; do sleep 3600; done
fi
wait
