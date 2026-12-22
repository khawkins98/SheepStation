#!/usr/bin/env bash
set -euo pipefail

script_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
[[ -d "$script_dir/sheeplib" ]] || script_dir=$(CDPATH= cd -- "$script_dir/.." && pwd)
unix_dir=$(CDPATH= cd -- "$script_dir/../src/Unix" && pwd)
control_log=$(mktemp "${TMPDIR:-/tmp}/newsheep-sdl3-stale-control.XXXXXX")
cleanup() {
	rm -f "$control_log"
}
trap cleanup EXIT

run_control() {
	local stale_polarity=$1
	local requested_polarity=$2
	shift 2
	local sentinel="$unix_dir/obj/.stale-${stale_polarity}-control"
	local expected_vosf=0
	[[ "$requested_polarity" == vosf ]] && expected_vosf=1

	touch "$sentinel"
	rm -f "$unix_dir/Makefile"
	"$script_dir/core/sdl3-link-gate.sh" "$@" 2>&1 | tee "$control_log"
	if [[ -e "$sentinel" ]]; then
		echo "FAIL: stale $stale_polarity object state survived the $requested_polarity gate" >&2
		exit 1
	fi
	grep -Eq "EVIDENCE: config.use_sdl3=1 config.vosf=$expected_vosf compile.objects=[1-9][0-9]* compile.fresh=[1-9][0-9]* link.commands=1" "$control_log" || {
		echo "FAIL: $requested_polarity gate omitted its fresh compile/link receipt" >&2
		exit 1
	}
	echo "CONTROL PASS: stale $stale_polarity objects cannot false-pass the $requested_polarity configuration"
}

"$script_dir/core/sdl3-link-gate.sh" --enable-vosf
run_control vosf normal
run_control normal vosf --enable-vosf
