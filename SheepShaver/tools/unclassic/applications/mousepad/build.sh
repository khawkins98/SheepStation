#!/bin/bash
# Build both native templates against the shared frame client.
set -euo pipefail
umask 077
out=${1:?fresh external output directory}
toolchain=${2:?absolute Retro68 PPC toolchain file}
library=OFF
templates=(build/Mousepad.bin)
helpers=(helper)
if [[ $# == 3 && $3 == --library ]]; then
    library=ON
    templates+=(build/Library.bin)
    helpers+=(library-helper)
elif [[ $# != 2 ]]; then
    echo 'Usage: build.sh OUT TOOLCHAIN [--library]' >&2
    exit 2
fi
mkdir -p "$out"
out=$(cd "$out" && pwd -P)
cd "$(dirname "$0")"
case "$out/" in
    "$(git rev-parse --show-toplevel)/"*) echo 'Use a directory outside the checkout' >&2; exit 2 ;;
esac
bash worker.sh "$out" "${helpers[@]}"
cmake -S . -B "$out/build" -DUNCLASSIC_LIBRARY="$library" -DCMAKE_TOOLCHAIN_FILE="$toolchain"
cmake --build "$out/build"
# Retro68 stamps both MacBinary dates with the build time. Normalise
# only the wrapping header so independent builds have identical pins.
for template in "${templates[@]}"; do
python3 - "$out/$template" <<'PY'
import binascii
from pathlib import Path
import sys

p = Path(sys.argv[1])
data = bytearray(p.read_bytes())
def crc():
    return binascii.crc_hqx(data[:124], 0).to_bytes(2, "big")

if len(data) < 128 or crc() != data[124:126]:
    raise ValueError("unexpected MacBinary header")
data[91:99] = (3029529600).to_bytes(4, "big") * 2  # 2000-01-01 UTC
data[124:126] = crc()
p.write_bytes(data)
PY
done
(cd "$out" && shasum -a256 "${helpers[@]}" "${templates[@]}" >pins)
