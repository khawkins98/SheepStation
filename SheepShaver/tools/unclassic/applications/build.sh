#!/bin/bash
# Build outside the checkout. Use a fresh private output directory.
set -euo pipefail
umask 077
out=${1:?output directory}
toolchain=${2:?absolute Retro68 PPC toolchain file}
poll=OFF
group=OFF
shift 2
for flag in "$@"; do
    case "$flag" in
        --poll-firefox) [[ $poll == OFF ]] || exit 2; poll=ON ;;
        --group-firefox) [[ $group == OFF ]] || exit 2; group=ON ;;
        *) echo "Expected --poll-firefox or --group-firefox" >&2; exit 2 ;;
    esac
done
mkdir -p "$out"
out=$(cd "$out" && pwd)
cd "$(dirname "$0")"
# Override the cache on both arms so a repeat build cannot inherit a trial.
cmake -S mac -B "$out/build" -DCMAKE_TOOLCHAIN_FILE="$toolchain" -DUNCLASSIC_INPUT_POLL="$poll" -DUNCLASSIC_GROUP_FIREFOX="$group"
cmake --build "$out/build"
export GOOS=linux GOARCH=arm64 CGO_ENABLED=0
(cd ../waylinux && go build -trimpath -buildvcs=false -ldflags="-s -w" -o "$out/helper" .)
(cd mux && go build -trimpath -buildvcs=false -ldflags="-s -w" -o "$out/uc-mux" .)
(cd terminal && go build -trimpath -buildvcs=false -ldflags="-s -w" -o "$out/terminal" .)
(cd volume && go build -trimpath -buildvcs=false -ldflags="-s -w" -o "$out/volume" .)
for v in 1 2; do
    (cd notes && go build -trimpath -buildvcs=false -ldflags="-s -w -X main.version=$v" -o "$out/Notes-$v" .)
done
(cd "$out" && shasum -a256 helper uc-mux terminal volume Notes-{1,2} build/{VolumeShare,SoftwareCenter,Terminal,LinuxNotes,UnclassicWeb,UnclassicCalc,UnclassicApp}.bin > pins)
