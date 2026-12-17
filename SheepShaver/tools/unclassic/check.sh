#!/bin/bash
# Fast host-only checks. No ROM, guest boots or media are needed.
set -euo pipefail
cd "$(dirname "$0")"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
flags=(-O1 -fno-omit-frame-pointer -Wall -Wextra -Werror -Wunused-function -Wunused-variable -fsanitize=address,undefined -fno-sanitize-recover=undefined)
clang++ -std=c++17 "${flags[@]}" test_sessions.cpp -o "$work/sessions"
"$work/sessions"
clang -std=c11 "${flags[@]}" applications/mac/test_profile.c -o "$work/profile"
"$work/profile"
clang -std=c11 "${flags[@]}" applications/mac/test_client_retry.c -o "$work/client_retry"
"$work/client_retry"
clang -std=c11 "${flags[@]}" applications/mac/test_store_clone.c -o "$work/store_clone"
"$work/store_clone"
python3 -m unittest test_protocol_parity
python3 -m unittest test_package_runtime
(cd debian && python3 -m unittest test_debian)
(cd applications/egress && go test -count=1 -race ./... && go vet ./...)
for module in applications/mux applications/pkgd applications/print; do
    (cd "$module" && go test -count=1 -race ./... && GOOS=linux GOARCH=arm64 go vet ./...)
done
(cd supervisor && PATH="$HOME/.cargo/bin:$PATH" cargo test --offline && PATH="$HOME/.cargo/bin:$PATH" cargo clippy --offline --all-targets -- -D dead_code -D unused_imports -D warnings)
