#!/bin/sh
set -eu
mkdir /repo
tar -C /repo -xf /dev/vdb
# Only these closed profiles can select packages and user accounts.
case "$(cat /tmp/profile)" in
    WCN) slots="W C N"; apps="firefox galculator";;
    WC) slots="W C"; apps="firefox galculator";;
    W) slots=W; apps=firefox;;
    C) slots=C; apps=galculator;;
    *) exit 1;;
esac
apk --no-progress --no-network --repositories-file /dev/null -X /repo/main -X /repo/community add sway grim $apps font-dejavu xkeyboard-config
modprobe virtio_console || true
for slot in $slots; do
    case "$slot" in W) user=webapp;; C) user=calcapp;; N) user=notesapp;; esac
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
    chown "$user" "/run/uc-$slot"
done
if test -c /run/uc-W; then
echo '{"policies":{"DisableTelemetry":true}}' > /usr/lib/firefox/distribution/policies.json
mkdir -m 700 /tmp/www
chown webapp /tmp/www
su -s /bin/sh webapp -c 'tar -C /tmp/www -xf -' < /dev/vdd
test -f /tmp/www/index.html
fi
cat >/tmp/user.js <<'PREFS'
user_pref("browser.aboutwelcome.enabled", false);
user_pref("datareporting.policy.firstRunURL", "");
user_pref("browser.shell.checkDefaultBrowser", false);
user_pref("browser.startup.homepage_override.mstone", "ignore");
user_pref("browser.startup.homepage", "file:///tmp/www/index.html");
user_pref("browser.toolbars.bookmarks.visibility", "never");
PREFS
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
printf '\nUC SHARED READY\n'
wait
