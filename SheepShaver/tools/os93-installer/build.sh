#!/bin/sh
# Build the standalone proof of concept without touching the Guest Tools release.
set -eu
tools=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "${1:?pass an output directory}"
out=$(cd "$1" && pwd)
image=ghcr.io/autc04/retro68@sha256:e8b6cc8ac3c0cf26dcb299d5396cc7055c102b6bc46b67e2df960453af8ae92b
docker run --rm --platform linux/amd64 --network=none \
    -v "$tools/os93-installer:/src/os93-installer:ro" \
    -v "$tools/guest-tools-launcher:/src/guest-tools-launcher:ro" \
    -v "$out:/out" "$image" sh -ec '
        cmake -S /src/os93-installer -B /out -DCMAKE_BUILD_TYPE=Release \
            -DCMAKE_TOOLCHAIN_FILE=/Retro68-build/toolchain/powerpc-apple-macos/cmake/retroppc.toolchain.cmake
        cmake --build /out
    '
