#!/usr/bin/env bash
# Assert SheepStation's HOST menu bar -- the macOS menus, not the guest's.
#
# WHY THIS EXISTS SEPARATELY. The repo already automates the GUEST's menu bar (VNC injection,
# NS_UI_DUMP_DIR, the Backend-A window list). None of that reaches the HOST menu: WebDriver
# drives the WebView, and a macOS menu is AppKit, outside it. So the Devices submenus -- whose
# whole design point is that a refused device's parent still OPENS so its explanation can be
# read -- had no coverage of any kind and were a standing manual check.
#
# The failure mode this is written to catch is specific: `PredefinedMenuItem` exposes no
# `set_enabled`, so a submenu can only be disabled at the PARENT. A disabled parent cannot be
# opened on macOS, which would make the explanation inside it unreachable by construction --
# the change would be inert rather than wrong, and nothing else would notice.
#
# REQUIRES Accessibility permission for whatever runs this (System Settings > Privacy &
# Security > Accessibility). Without it System Events returns -1719 and this script says so
# rather than reporting a pass it did not measure.
#
# Usage:  ./test/host-menu-check.sh [--process <name>] [--pid <pid>] [--check-toolbar] [--json <path>]
set -euo pipefail

json_out=""
process_name="SheepStation"
app_pid=""
check_toolbar=0
while [ "$#" -gt 0 ]; do
  case "$1" in
    --json)
      json_out="${2:?--json needs a path}"
      shift 2
      ;;
    --pid)
      app_pid="${2:?--pid needs a process id}"
      shift 2
      ;;
    --process)
      process_name="${2:?--process needs a process name}"
      shift 2
      ;;
    --check-toolbar)
      check_toolbar=1
      shift
      ;;
    *)
      printf 'Unknown option: %s\n' "$1" >&2
      exit 2
      ;;
  esac
done

fail() { printf '%s\n' "FAIL: $*" >&2; exit 1; }

# Multiple VMs and headless test processes can share a binary name. Keep
# every AX query on the leased PID, including activation and toolbar reads.
app="$process_name"
if [ -z "$app_pid" ]; then
  app_pid=$(pgrep -x "$app" || true)
fi
[[ "$app_pid" =~ ^[1-9][0-9]*$ ]] || fail "Expected one running $app. Specify --pid if several are running."
target="(first application process whose unix id is $app_pid)"
actual=$(osascript -e "tell application \"System Events\" to return name of $target" 2>&1) || fail "$actual"
[ "$actual" = "$app" ] || fail "PID $app_pid is $actual, expected $app."
osascript -e "tell application \"System Events\" to set frontmost of $target to true" >/dev/null
sleep 1

probe=$(osascript -e "tell application \"System Events\" to tell $target to return name of every menu bar item of menu bar 1" 2>&1) || {
  # -1719 is reused by macOS for BOTH "not allowed assistive access" and "invalid index".
  # Matching the number alone told me to grant a permission that was already granted, while
  # the real cause was a menu bar that was not there yet. Match the words, not the code.
  case "$probe" in
    *"assistive access"*|*"not allowed"*)
      fail "no Accessibility permission. Grant it to this terminal in System Settings > Privacy & Security > Accessibility, then re-run. NOT a pass." ;;
    *"Invalid index"*|*"menu bar 1"*)
      fail "SheepStation has no menu bar right now (it may not be active). Accessibility itself is fine -- Finder's menus read OK. Raw: $probe" ;;
    *) fail "could not read the menu bar: $probe" ;;
  esac
}

for expected in File Machine View Devices Help; do
  case "$probe" in
    *"$expected"*) ;;
    *) fail "the menu bar has no \"$expected\" menu; got: $probe" ;;
  esac
done

# Each Devices child, its enabled state, and its items.
dump=$(APP_PID="$app_pid" osascript <<'APPLESCRIPT'
set app_pid to (system attribute "APP_PID") as integer
tell application "System Events" to tell (first application process whose unix id is app_pid)
  set out to ""
  tell menu bar item "Devices" of menu bar 1
    tell menu 1
      repeat with mi in menu items
        set n to name of mi
        if n is missing value then set n to "(separator)"
        if (count of menus of mi) > 0 then
          set out to out & "SUBMENU\t" & n & "\t" & (enabled of mi) & linefeed
          tell menu 1 of mi
            repeat with sub in menu items
              set sn to name of sub
              if sn is missing value then set sn to "(separator)"
              set out to out & "ITEM\t" & n & "\t" & sn & "\t" & (enabled of sub) & linefeed
            end repeat
          end tell
        end if
      end repeat
    end tell
  end tell
  return out
end tell
APPLESCRIPT
)

[ -n "$dump" ] || fail "the Devices menu has no submenus at all"

# THE invariant. A device that cannot be used must still be OPENABLE, or the explanation inside
# it can never be read -- which is the whole reason the parent carries no disabled state.
while IFS=$'\t' read -r kind name enabled; do
  [ "$kind" = "SUBMENU" ] || continue
  [ "$enabled" = "true" ] || fail "\"$name\" is a disabled parent submenu; its contents can never be read"
done <<< "$dump"

for required in "Optical Drive" "Work Disk" "Shared Folder"; do
  grep -q "^SUBMENU	$required	" <<< "$dump" || fail "Devices has no \"$required\" submenu"
done

# An explanation row must say something. A blank disabled row reads as a broken menu, and is
# what a removed-vs-blanked bug looks like from the outside.
while IFS=$'\t' read -r kind parent label enabled; do
  [ "$kind" = "ITEM" ] || continue
  [ "$enabled" = "false" ] || continue
  [ "$label" = "(separator)" ] && continue
  [ ${#label} -gt 0 ] || fail "\"$parent\" has an empty disabled row"
done <<< "$dump"

submenus=$(grep -c '^SUBMENU' <<< "$dump" || true)
items=$(grep -c '^ITEM' <<< "$dump" || true)

toolbar_count=0
toolbar_buttons=0
if [ "$check_toolbar" -eq 1 ]; then
  tb_probe=$(APP_PID="$app_pid" osascript <<'APPLESCRIPT'
set app_pid to (system attribute "APP_PID") as integer
tell application "System Events" to tell (first application process whose unix id is app_pid)
  if (count of windows) is 0 then return "NO_WINDOW"
  tell window 1
    set tc to count of toolbars
    if tc is 0 then return "NO_TOOLBAR"
    tell toolbar 1
      set bc to (count of buttons) + (count of menu buttons)
      return (tc as string) & tab & (bc as string)
    end tell
  end tell
end tell
APPLESCRIPT
  ) || fail "could not inspect toolbar on frontmost window of \"$app\": $tb_probe"
  case "$tb_probe" in
    NO_WINDOW) fail "\"$app\" has no frontmost window to inspect for a toolbar" ;;
    NO_TOOLBAR) fail "\"$app\" frontmost window has no NSToolbar" ;;
  esac
  IFS=$'\t' read -r toolbar_count toolbar_buttons <<< "$tb_probe"
  [ "${toolbar_count:-0}" -ge 1 ] || fail "expected >= 1 toolbar on \"$app\", got: $tb_probe"
  [ "${toolbar_buttons:-0}" -ge 1 ] || fail "toolbar on \"$app\" has no buttons/menu buttons, got: $tb_probe"
fi

printf 'PASS: %s device submenus, all openable; %s items; explanation rows non-empty%s.\n' \
  "$submenus" "$items" "$([ "$check_toolbar" -eq 1 ] && printf '; %s toolbar(s), %s button(s)' "$toolbar_count" "$toolbar_buttons" || true)"

if [ -n "$json_out" ]; then
  python3 - "$json_out" "$toolbar_count" "$toolbar_buttons" "$app" "$app_pid" "$probe" "$dump" <<'PY'
import json, sys
rows = [r.split("\t") for r in sys.argv[7].strip().split("\n") if r]
submenus = [{"device": r[1], "openable": r[2] == "true"} for r in rows if r[0] == "SUBMENU"]
items = [{"device": r[1], "label": r[2], "enabled": r[3] == "true"} for r in rows if r[0] == "ITEM"]
json.dump({
    "process": sys.argv[4],
    "pid": int(sys.argv[5]),
    "menuBar": sys.argv[6].strip(),
    "deviceSubmenus": submenus,
    "items": items,
    "everyParentOpenable": all(s["openable"] for s in submenus),
    "toolbarCount": int(sys.argv[2]),
    "toolbarButtons": int(sys.argv[3]),
}, open(sys.argv[1], "w"), indent=2)
PY
  printf 'evidence: %s\n' "$json_out"
fi
