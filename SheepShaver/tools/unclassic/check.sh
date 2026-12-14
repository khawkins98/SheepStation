#!/bin/bash
# Fast host-only checks. No ROM, guest boots or media are needed.
set -euo pipefail
cd "$(dirname "$0")"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
flags=(-Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined)
clang++ -std=c++17 "${flags[@]}" test_bridge.cpp -o "$work/bridge"
"$work/bridge"
clang++ -std=c++17 "${flags[@]}" test_sessions.cpp -o "$work/sessions"
"$work/sessions"
for unit in frame screen calc; do
    source=$unit
    if [[ $unit == calc ]]; then source=calc_protocol; fi
    clang -std=c11 "${flags[@]}" "mac/test_$unit.c" "mac/$source.c" -o "$work/$unit"
    "$work/$unit"
done
clang -std=c11 "${flags[@]}" mac/test_web.c -o "$work/web"
"$work/web"
clang -std=c11 -fpascal-strings "${flags[@]}" mac/test_presence.c -o "$work/presence"
"$work/presence"
clang -std=c11 "${flags[@]}" applications/mac/test_profile.c -o "$work/profile"
"$work/profile"
clang -std=c11 "${flags[@]}" applications/mac/test_group_read.c -o "$work/group_read"
"$work/group_read"
clang -std=c11 "${flags[@]}" applications/mac/test_receive.c -o "$work/receive"
"$work/receive"
clang -std=c11 "${flags[@]}" applications/mac/test_volume.c -o "$work/volume"
"$work/volume"
clang -std=c11 "${flags[@]}" applications/mac/test_store_library.c -o "$work/library"
# Shared with the Finder resource and Linux manager tests.
"$work/library" applications/testdata/slots.txt
python3 test_supervisor.py
(cd alpine && python3 -m unittest test_stage)
(cd applications && python3 -m unittest test_catalog test_combined test_connection test_provision test_notebook test_shared test_packages test_console test_volumes test_store test_library_index test_trials test_app_prefs icons.test_icons)
(cd applications/prepared && python3 -m unittest test_cache)
(cd applications/mousepad && python3 -m unittest test_mousepad)
for module in linux waylinux applications/notes applications/terminal applications/volume; do
    (cd "$module" && go test ./... && GOOS=linux GOARCH=arm64 go vet ./...)
done
bash applications/mousepad/worker.sh "$work" helper library-helper
