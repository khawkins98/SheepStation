#!/bin/sh
# Standalone unit test + mutation/wiring checks for SheepStation PDF printer (Issue #13).
set -eu

HERE=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
SLIRP="$HERE/../slirp"
TMP=$(mktemp -d "${TMPDIR:-/tmp}/printer-unit.XXXXXX")
trap 'rm -rf "$TMP"' EXIT

CXX="${CXX:-c++}"
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I"$HERE" \
    "$HERE/printer_policy.cpp" "$HERE/printer_lpd.cpp" "$HERE/printer_unit_test.cpp" \
    -lpthread -o "$TMP/printer_unit_test"

"$TMP/printer_unit_test"

fails=0
need() {
    if ! grep -q -- "$2" "$1"; then
        echo "WIRING: missing $3 in $1" >&2
        fails=$((fails + 1))
    fi
}

# Security & wiring contracts checked only once integrated into emulator sources:
need "$HERE/printer_lpd.cpp" '"-dSAFER"' "Ghostscript -dSAFER flag"
need "$HERE/printer_lpd.cpp" '"-P-"' "Ghostscript -P- flag"
need "$HERE/printer_lpd.cpp" 'POSIX_SPAWN_CLOEXEC_DEFAULT' "macOS posix_spawn FD_CLOEXEC isolation"
need "$HERE/printer_lpd.cpp" 'setpgid(' "child process group isolation"
need "$HERE/printer_lpd.cpp" 'kill(-pid, SIGKILL)' "process-group kill on timeout"
need "$SLIRP/tcp_subr.c" 'HOST_SERVICE_ATTACH_REFUSED' "cap refusal without host loopback fallthrough"

if grep -q 'system(' "$HERE/printer_lpd.cpp"; then
    echo "WIRING: printer_lpd.cpp must never call system()" >&2
    fails=$((fails + 1))
fi

# Verify slirp & emulator wiring when check_wiring=1 (default)
if [ "${PRINTER_SKIP_WIRING:-0}" != "1" ]; then
    need "$SLIRP/tcp_subr.c" 'host_service_attach(so->so_faddr.s_addr, so->so_fport' "tcp_fconnect host_service_attach hook"
    need "$HERE/../prefs_items.cpp" '{"printer", TYPE_STRING,' "printer string pref"
    need "$HERE/../prefs_items.cpp" '{"printer_dir", TYPE_STRING,' "printer_dir string pref"
    need "$HERE/../Unix/user_strings_unix.cpp" 'NewSheep-Engine-Capability/printer/1' "printer capability marker"
    need "$HERE/../../../shared/Unix/ether_unix.cpp" 'printer::runtime_start_from_prefs(' "EtherInit printer start"
    need "$HERE/../../../shared/Unix/ether_unix.cpp" 'printer::runtime_restart(' "EtherResetHostTransport printer restart"
    need "$HERE/../../../shared/Unix/ether_unix.cpp" 'printer::runtime_stop(' "ether_exit printer stop"
    # Hand-off must precede tcp_fconnect's socket() call and be outside ENABLE_SHEEPSSL.
    awk '/^int tcp_fconnect/ {f=1} f && /host_service_attach/ {a=NR} f && /socket\(AF_INET,SOCK_STREAM,0\)/ {s=NR; exit} END {exit !(a && s && a < s)}' \
        "$SLIRP/tcp_subr.c" || { echo "WIRING: host_service_attach is not before socket() in tcp_fconnect" >&2; fails=$((fails + 1)); }
    awk '/#ifdef ENABLE_SHEEPSSL/ {g++} /#endif/ {if (g) g--} /host_service_attach\(/ && g {bad=1} END {exit bad}' \
        "$SLIRP/tcp_subr.c" || { echo "WIRING: host_service_attach must not be inside #ifdef ENABLE_SHEEPSSL" >&2; fails=$((fails + 1)); }
fi

if [ "$fails" -ne 0 ]; then
    echo "printer-unit-test: FAIL ($fails wiring check(s))" >&2
    exit 1
fi
echo "printer-unit-test: PASS"
