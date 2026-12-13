#!/bin/bash
set -euo pipefail
umask 077
cd "$(dirname "$0")"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
xcrun swiftc -parse-as-library -warnings-as-errors Library.swift Tests.swift -o "$work/Test Runner"
"$work/Test Runner"
bash build.sh "$work"
if "$work/Software Center" relative 2>/dev/null; then
    echo "Expected a relative launcher path to be rejected" >&2
    exit 1
else
    [[ $? == 2 ]]
fi
