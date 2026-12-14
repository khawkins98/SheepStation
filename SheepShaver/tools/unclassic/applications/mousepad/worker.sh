#!/bin/bash
# Compile the same capture loop for both editors. Only the library worker
# receives the reviewed executable table, never desktop command lines.
set -euo pipefail
out=$1
shift
cd "$(dirname "$0")"
profiles=$PWD/profiles.py
mkdir "$out/source"
cp ../../waylinux/{go.mod,pointer.go,keyboard.go,damage.go,damage_test.go,sway.go,sway_test.go} editor{,_test}.go "$out/source/"
cd "$out/source"
for helper in "$@"; do
    case "$helper" in
        helper) printf 'package main\nvar approved map[string]string\n' >profiles.go ;;
        library-helper) python3 "$profiles" >profiles.go ;;
        *) exit 2 ;;
    esac
    go test ./...
    (
        export GOOS=linux GOARCH=arm64 CGO_ENABLED=0
        go vet ./...
        go build -trimpath -buildvcs=false -ldflags="-s -w" -o "$out/$helper" .
    )
done
