#!/usr/bin/env bash
set -euo pipefail

usage() {
	cat <<'EOF'
Usage: tools/core/sdl3-link-gate.sh [--enable-vosf]

Regenerate and configure the Unix build for the SDL3 API/ABI, compile every
object afresh, link the real SheepShaver executable, and inspect its direct SDL
load identity plus NATMEM/addressing macros in config.h. The optional leg also
requires ENABLE_VOSF in the resulting build.
EOF
}

vosf=0
case "${1:-}" in
	"") ;;
	--enable-vosf) vosf=1 ;;
	-h|--help) usage; exit 0 ;;
	*) usage >&2; exit 2 ;;
esac
if (( $# > 1 )); then
	usage >&2
	exit 2
fi

script_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
[[ -d "$script_dir/sheeplib" ]] || script_dir=$(CDPATH= cd -- "$script_dir/.." && pwd)
unix_dir=$(CDPATH= cd -- "$script_dir/../src/Unix" && pwd)
config_h="$unix_dir/config.h"
binary="$unix_dir/SheepShaver"
obj_dir="$unix_dir/obj"
build_log=$(mktemp "${TMPDIR:-/tmp}/newsheep-sdl3-link.XXXXXX")
fresh_marker=$(mktemp "${TMPDIR:-/tmp}/newsheep-sdl3-fresh.XXXXXX")
cleanup() {
	rm -f "$build_log" "$fresh_marker"
}
trap cleanup EXIT

cd "$unix_dir"
NO_CONFIGURE=1 ./autogen.sh
# Makefile is generated state and can be missing while objects from its prior
# configuration remain. Remove the bounded output directory unconditionally so
# config.h can never describe different flags from the objects being linked.
rm -rf "$obj_dir"
rm -f "$binary"

configure_args=(
	--enable-sdl-video
	--enable-sdl-audio
	--enable-jit
	--with-sdl3
	--without-gtk
	--without-x
	--without-esd
	--with-vdeplug
)
# The hosted Linux lane needs an explicit 64-bit NATMEM selection. macOS probes
# its own arm64 mapping contract, and forcing this selector bypasses that probe.
if [[ "$(uname -s)" == Linux ]]; then
	configure_args+=(--enable-addressing=direct)
fi
if (( vosf )); then
	configure_args+=(--enable-vosf)
fi
/bin/bash ./configure "${configure_args[@]}"

grep -Eq '^#define USE_SDL3 1$' "$config_h" || {
	echo "FAIL: configure did not select USE_SDL3" >&2
	exit 1
}
grep -Eq '^#define NATMEM_OFFSET ' "$config_h" || {
	echo "FAIL: configure did not define NATMEM_OFFSET" >&2
	exit 1
}
if [[ "$(uname -s)" == Linux ]]; then
	# configure.ac defines NATMEM_OFFSET in config.h, and sysdeps.h derives
	# DIRECT_ADDRESSING 1 from NATMEM_OFFSET when EMULATED_PPC is active.
	macros=$(printf '#include "sysdeps.h"\n' | "${CXX:-g++}" \
		-I "$unix_dir" -I "$unix_dir/../include" \
		-I "$unix_dir/../kpx_cpu/include" -I "$unix_dir/../kpx_cpu/src" \
		-DHAVE_CONFIG_H -dM -E -x c++ -)
	grep -Eq '^#define DIRECT_ADDRESSING 1$' <<<"$macros" || {
		echo "FAIL: Linux sysdeps.h did not derive DIRECT_ADDRESSING 1" >&2
		exit 1
	}
	if grep -Eq '^#define REAL_ADDRESSING 1$' <<<"$macros"; then
		echo "FAIL: Linux sysdeps.h unexpectedly selected REAL_ADDRESSING 1" >&2
		exit 1
	fi
fi
if (( vosf )); then
	grep -Eq '^#define ENABLE_VOSF 1$' "$config_h" || {
		echo "FAIL: --enable-vosf did not select ENABLE_VOSF" >&2
		exit 1
	}
elif grep -Eq '^#define ENABLE_VOSF 1$' "$config_h"; then
	echo "FAIL: normal SDL3 leg unexpectedly selected ENABLE_VOSF" >&2
	exit 1
fi

# Capture compile/link commands and require fresh objects plus one real link,
# leaving a reviewable receipt instead of trusting make's exit status alone.
make -j"${NS_BUILD_JOBS:-2}" SheepShaver 2>&1 | tee "$build_log"
[[ -x "$binary" ]] || {
	echo "FAIL: the real SheepShaver executable was not linked" >&2
	exit 1
}
object_count=$(find "$obj_dir" -type f \( -name '*.o' -o -name '*.guio' -o -name '*.dgo' \) | wc -l | tr -d ' ')
fresh_object_count=$(find "$obj_dir" -type f \( -name '*.o' -o -name '*.guio' -o -name '*.dgo' \) -newer "$fresh_marker" | wc -l | tr -d ' ')
if (( object_count == 0 || fresh_object_count != object_count )); then
	echo "FAIL: compile freshness receipt objects=$object_count fresh=$fresh_object_count" >&2
	exit 1
fi
if [[ ! "$binary" -nt "$fresh_marker" ]]; then
	echo "FAIL: linked executable is not newer than the freshness marker" >&2
	exit 1
fi
link_count=$(grep -Ec '^[^[:space:]].*[[:space:]]-o[[:space:]]+SheepShaver([[:space:]]|$)' "$build_log" || true)
if (( link_count != 1 )); then
	echo "FAIL: expected one visible SheepShaver link command, found $link_count" >&2
	exit 1
fi

case "$(uname -s)" in
	Darwin) linked=$(otool -L "$binary") ;;
	Linux)
		if command -v readelf >/dev/null 2>&1; then
			linked=$(readelf -d "$binary")
		else
			linked=$(ldd "$binary")
		fi
		;;
	*)
		echo "FAIL: unsupported host for linked SDL identity: $(uname -s)" >&2
		exit 1
		;;
esac
printf '%s\n' "$linked"
grep -Eqi 'libSDL3([.-]|$)|SDL3\.framework' <<<"$linked" || {
	echo "FAIL: linked executable does not expose an SDL3 API/ABI load identity" >&2
	exit 1
}
if grep -Eqi 'libSDL2([.-]|$)|SDL2\.framework' <<<"$linked"; then
	echo "FAIL: SDL3 executable unexpectedly has a direct SDL2 load command" >&2
	exit 1
fi

echo "EVIDENCE: config.use_sdl3=1 config.vosf=$vosf compile.objects=$object_count compile.fresh=$fresh_object_count link.commands=$link_count"
echo "EVIDENCE: sdl.api_abi=SDL3 sdl.direct_sdl2=absent"

if (( vosf )); then
	echo "PASS: freshly compiled and linked SheepShaver with USE_SDL3 and ENABLE_VOSF through the SDL3 API/ABI"
else
	echo "PASS: freshly compiled and linked SheepShaver with USE_SDL3, without ENABLE_VOSF, through the SDL3 API/ABI"
fi
