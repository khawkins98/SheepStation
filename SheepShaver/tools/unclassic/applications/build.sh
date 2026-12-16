#!/bin/bash
# Build outside the checkout. Use a fresh private output directory.
set -euo pipefail
umask 077
out=${1:?output directory}
toolchain=${2:?absolute Retro68 PPC toolchain file}
if (( $# > 2 )); then
    echo "Unexpected arguments: ${*:3}" >&2
    exit 2
fi
mkdir -p "$out"
out=$(cd "$out" && pwd)
cd "$(dirname "$0")"
cmake -S mac -B "$out/build" -DCMAKE_TOOLCHAIN_FILE="$toolchain"
cmake --build "$out/build"
(cd egress && CGO_ENABLED=0 go build -trimpath -buildvcs=false -ldflags="-s -w" -o "$out/uc-egress" .)
(cd ../supervisor && PATH="$HOME/.cargo/bin:$PATH" cargo build --offline --release --target-dir "$out/supervisor-target")
cp "$out/supervisor-target/release/uc-supervisor" "$out/uc-supervisor"
chmod 755 "$out/uc-supervisor"
KRUN_PREFIX="${UC_KRUN_PREFIX:-/opt/homebrew/opt/libkrun}"
if [ "$(uname -s)" = "Darwin" ] && [ "$(uname -m)" = "arm64" ] && \
   [ -f "$KRUN_PREFIX/include/libkrun.h" ] && \
   [ -f "$KRUN_PREFIX/lib/libkrun.1.dylib" ]; then
    clang -O2 -Wall -Wextra -I"$KRUN_PREFIX/include" \
        ../krun-helper/uc-krun.c "$KRUN_PREFIX/lib/libkrun.1.dylib" \
        -Wl,-rpath,"$KRUN_PREFIX/lib" -framework AudioToolbox -lpthread \
        -o "$out/uc-krun"
    codesign -f -s - --entitlements ../../../src/MacOSX/UnClassicHelper.entitlements "$out/uc-krun"
fi
export GOOS=linux GOARCH=arm64 CGO_ENABLED=0
(cd mux && go build -trimpath -buildvcs=false -ldflags="-s -w" -o "$out/uc-mux" .)
(cd pkgd && go build -trimpath -buildvcs=false -ldflags="-s -w" -o "$out/uc-pkgd" .)
(cd print && go build -trimpath -buildvcs=false -ldflags="-s -w" -o "$out/uc-print" .)
(cd terminal && go build -trimpath -buildvcs=false -ldflags="-s -w" -o "$out/terminal" .)
(cd volume && go build -trimpath -buildvcs=false -ldflags="-s -w" -o "$out/volume" .)
for v in 1 2; do
    (cd notes && go build -trimpath -buildvcs=false -ldflags="-s -w -X main.version=$v" -o "$out/Notes-$v" .)
done
(cd "$out" && shasum -a256 uc-egress uc-supervisor uc-mux uc-pkgd uc-print terminal volume Notes-{1,2} build/{VolumeShare,SoftwareCenter,Terminal,LinuxNotes,UnclassicApp}.bin > pins)
