#!/bin/bash
# Fast host-only checks. No ROM, guest boots or media are needed.
set -euo pipefail
cd "$(dirname "$0")"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
flags=(-Wall -Wextra -Werror -Wunused-function -Wunused-variable -fsanitize=address,undefined -fno-sanitize-recover=undefined)
clang++ -std=c++17 "${flags[@]}" test_bridge.cpp -o "$work/bridge"
"$work/bridge"
clang++ -std=c++17 "${flags[@]}" test_sessions.cpp -o "$work/sessions"
"$work/sessions"
clang -std=c11 "${flags[@]}" applications/mac/test_profile.c -o "$work/profile"
"$work/profile"
clang -std=c11 "${flags[@]}" applications/mac/test_client_retry.c -o "$work/client_retry"
"$work/client_retry"
clang -std=c11 "${flags[@]}" applications/mac/test_volume.c -o "$work/volume"
"$work/volume"
clang -std=c11 "${flags[@]}" mac/test_screen.c mac/screen.c -o "$work/screen"
"$work/screen"
clang -std=c11 "${flags[@]}" applications/mac/test_store_library.c -o "$work/library"
# Shared with the Finder resource and Linux manager tests.
"$work/library" applications/testdata/slots.txt
clang -std=c11 "${flags[@]}" applications/mac/test_store_clone.c -o "$work/store_clone"
"$work/store_clone"
python3 test_supervisor.py
(cd alpine && python3 -m unittest test_stage)
(cd debian && python3 -m unittest test_debian)
(cd applications && python3 -m unittest test_catalog test_combined test_connection test_provision test_notebook test_rfb_relay test_shared test_packages test_console test_volumes test_store test_library_index test_trials test_app_prefs icons.test_icons)
(cd applications/prepared && python3 -m unittest test_cache)
(cd applications/mousepad && python3 -m unittest test_mousepad)
(cd applications/egress && go test -count=1 -race ./... && go vet ./...)
for module in applications/mux applications/pkgd applications/notes applications/terminal applications/volume; do
    (cd "$module" && go test -count=1 -race ./... && GOOS=linux GOARCH=arm64 go vet ./...)
done
(cd supervisor && PATH="$HOME/.cargo/bin:$PATH" cargo test --offline && PATH="$HOME/.cargo/bin:$PATH" cargo clippy --offline --all-targets -- -D dead_code -D unused_imports -D warnings)
