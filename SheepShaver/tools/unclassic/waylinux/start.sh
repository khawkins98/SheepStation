#!/bin/sh
# Run once from diskless Alpine as root. The host supplies only read-only
# block devices. /dev/vdb holds signed repositories, /dev/vdc this helper.
set -eu
app=galculator
mkdir /repo
tar -C /repo -xf /dev/vdb
apk --no-progress --no-network --repositories-file /dev/null -X /repo/main -X /repo/community add \
    sway grim "$app" font-dejavu xkeyboard-config
adduser -D -s /bin/sh gallery
mkdir -m 700 /run/unclassic
chown gallery /run/unclassic
if [ "$app" = firefox ]; then
    # The disposable Linux installation has no network or data reporting.
    # Disable telemetry explicitly, without recording consent for anyone.
    echo '{"policies":{"DisableTelemetry":true}}' > /usr/lib/firefox/distribution/policies.json
    mkdir /tmp/www /home/gallery/profile
    chown gallery /tmp/www /home/gallery/profile
    # Avoid first-run pages in this ephemeral offline profile. Browser
    # sandboxing and the normal security settings remain at their defaults.
    cat > /home/gallery/profile/user.js <<'PREFS'
user_pref("browser.aboutwelcome.enabled", false);
user_pref("datareporting.policy.firstRunURL", "");
user_pref("browser.shell.checkDefaultBrowser", false);
user_pref("browser.startup.homepage_override.mstone", "ignore");
user_pref("browser.startup.homepage", "file:///tmp/www/index.html");
user_pref("browser.toolbars.bookmarks.visibility", "never");
PREFS
    chown gallery /home/gallery/profile/user.js
    # The optional fourth read-only disk is a tar of local website files.
    # Only the disposable account may unpack it.
    su -s /bin/sh gallery -c 'tar -C /tmp/www -xf -' < /dev/vdd
    test -f /tmp/www/index.html
else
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
fi
export app
stty raw -echo
exec su -s /bin/sh gallery -c '
    export XDG_RUNTIME_DIR=/run/unclassic
    export WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1
    export GDK_BACKEND=wayland NO_AT_BRIDGE=1 GTK_THEME=Adwaita
    if [ "$app" = firefox ]; then
        export MOZ_ENABLE_WAYLAND=1
        exec /tmp/helper --browser
    fi
    exec /tmp/helper
'
