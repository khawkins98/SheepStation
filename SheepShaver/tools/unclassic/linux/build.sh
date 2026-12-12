#!/bin/bash
# Add the demo to a separate initramfs. Never modify the source image.
set -euo pipefail
umask 077
if [[ $# != 2 || ! -f $1 || -e $2 || -L $2 ]]; then
    echo "Usage: $0 INPUT_INITRAMFS NEW_OUTPUT_INITRAMFS" >&2
    exit 2
fi
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
(
    cd "$(dirname "$0")"
    CGO_ENABLED=0 GOOS=linux GOARCH=arm64 go build -buildvcs=false -trimpath -ldflags="-s -w" -o "$work/unclassic" .
)
(
    cd "$work"
    echo unclassic | cpio -o -H newc | gzip -n > extra.gz
)
# The Linux initramfs format supports concatenated compressed archives.
set -C
cat "$1" "$work/extra.gz" > "$2"
