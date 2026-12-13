#!/bin/bash
# Keep the companion in a separate read-only archive from the Alpine packages.
set -euo pipefail
umask 077
if [[ ($# != 1 && ($# != 2 || $2 != --browser)) || -e $1 || -L $1 ]]; then
    echo "Usage: $0 NEW_HELPER.tar [--browser]" >&2
    exit 2
fi
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
(
    cd "$(dirname "$0")"
    CGO_ENABLED=0 GOOS=linux GOARCH=arm64 go build -buildvcs=false -trimpath -ldflags="-s -w" -o "$work/helper" .
    cp sway.conf "$work/"
    if [[ ${2-} == --browser ]]; then
        sed 's/^app=galculator$/app=firefox/' start.sh > "$work/start.sh"
    else
        cp start.sh "$work/"
    fi
    chmod 755 "$work/helper"
    chmod 644 "$work/start.sh" "$work/sway.conf"
)
set -C
COPYFILE_DISABLE=1 tar -cf - -C "$work" start.sh sway.conf helper > "$1"
