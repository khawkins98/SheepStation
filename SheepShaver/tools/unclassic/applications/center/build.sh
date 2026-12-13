#!/bin/bash
set -euo pipefail
umask 077
out=${1:?supply an absolute private output directory outside the checkout}
[[ $out = /* ]] || exit 2
mkdir -p "$out"
out=$(cd "$out" && pwd -P)
cd "$(dirname "$0")"
case "$out/" in
    "$(git rev-parse --show-toplevel)/"*) echo 'Keep build products outside the checkout' >&2; exit 2 ;;
esac
xcrun swiftc -parse-as-library -O -warnings-as-errors Library.swift Center.swift -o "$out/Software Center"
