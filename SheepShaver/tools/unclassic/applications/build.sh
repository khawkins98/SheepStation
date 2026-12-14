#!/bin/bash
# Build outside the checkout. Use a fresh private output directory.
set -euo pipefail
umask 077
out=${1:?output directory}
toolchain=${2:?absolute Retro68 PPC toolchain file}
poll=OFF
case "${3-}" in
    "") ;;
    --poll-firefox) poll=ON ;;
    *) echo "Expected optional --poll-firefox" >&2; exit 2 ;;
esac
if (( $# > 3 )); then echo "Too many arguments" >&2; exit 2; fi
mkdir -p "$out"
out=$(cd "$out" && pwd)
cd "$(dirname "$0")"
# Override the cache on both arms so a repeat build cannot inherit a trial.
cmake -S mac -B "$out/build" -DCMAKE_TOOLCHAIN_FILE="$toolchain" -DUNCLASSIC_INPUT_POLL="$poll"
cmake --build "$out/build"
export GOOS=linux GOARCH=arm64 CGO_ENABLED=0
(cd ../waylinux && go build -trimpath -buildvcs=false -ldflags="-s -w" -o "$out/helper" .)
(cd terminal && go build -trimpath -buildvcs=false -ldflags="-s -w" -o "$out/terminal" .)
(cd volume && go build -trimpath -buildvcs=false -ldflags="-s -w" -o "$out/volume" .)
for v in 1 2; do
    (cd notes && go build -trimpath -buildvcs=false -ldflags="-s -w -X main.version=$v" -o "$out/Notes-$v" .)
done
(cd "$out" && shasum -a256 helper terminal volume Notes-{1,2} build/{VolumeShare,SoftwareCenter,Terminal,LinuxNotes,UnclassicWeb,UnclassicCalc,UnclassicApp}.bin > pins)
