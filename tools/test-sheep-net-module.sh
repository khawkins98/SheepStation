#!/usr/bin/env bash
# Build, load, transmit through, and unload sheep_net on the running Linux kernel.
# SPDX-License-Identifier: GPL-2.0-or-later

set -euo pipefail

if [[ $(uname -s) != Linux ]]; then
	echo "SKIP-LOUD: sheep_net is a Linux kernel module" >&2
	exit 2
fi

if [[ ${EUID} -ne 0 ]]; then
	echo "ERROR: run this isolated-network gate as root" >&2
	exit 2
fi

repo_root=$(git rev-parse --show-toplevel)
driver_dir="$repo_root/SheepShaver/src/Unix/Linux/NetDriver"
kernel_build="/lib/modules/$(uname -r)/build"
test_interface="sn-test-wire"
capture_interface="sn-test-host"
device_path=/dev/sheep_net
work_dir=$(mktemp -d "${TMPDIR:-/tmp}/newsheep-sheep-net.XXXXXX")
created_device=0
loaded_module=0

cleanup() {
	set +e
	if (( loaded_module )); then
		rmmod sheep_net 2>/dev/null
	fi
	ip link delete "$capture_interface" 2>/dev/null
	if (( created_device )); then
		rm -f "$device_path"
	fi
	rm -rf "$work_dir"
}
trap cleanup EXIT

for command_name in cc dmesg ip insmod lsmod make mknod modinfo rmmod; do
	if ! command -v "$command_name" >/dev/null; then
		echo "ERROR: required command is missing: $command_name" >&2
		exit 2
	fi
done
if [[ ! -d $kernel_build ]]; then
	echo "ERROR: matching kernel build tree is missing: $kernel_build" >&2
	exit 2
fi
if [[ -e $device_path ]] || lsmod | grep -q '^sheep_net '; then
	echo "ERROR: refusing to disturb an existing sheep_net device or module" >&2
	exit 2
fi
if ip link show "$capture_interface" >/dev/null 2>&1 ||
   ip link show "$test_interface" >/dev/null 2>&1; then
	echo "ERROR: refusing to disturb an existing sheep_net test interface" >&2
	exit 2
fi

cp "$driver_dir/Makefile" "$driver_dir/sheep_net.c" "$work_dir/"
make -C "$work_dir" KERNEL_SOURCE="$kernel_build" sheep_net.ko

# The transmit path must not hand a packet to a socket it holds no reference to.
# sheep_net_close() sk_free()s v->skt without waiting for queued packets, so any
# surviving `skb->sk = v->skt` on a kernel that no longer does the paired
# pre-2.6.31 accounting is an unowned reference. Preprocessing for the *running*
# kernel is the only way to see which branch is really compiled; a successful
# build proves nothing about it. The control below forces the guard open so a
# silently-broken check cannot pass by finding nothing.
ownership_dir="$work_dir/ownership"
mkdir -p "$ownership_dir/actual" "$ownership_dir/control"
cp "$driver_dir/Makefile" "$driver_dir/sheep_net.c" "$ownership_dir/actual/"
cp "$driver_dir/Makefile" "$driver_dir/sheep_net.c" "$ownership_dir/control/"
sed -i 's|^#if LINUX_VERSION_CODE < KERNEL_VERSION(2,6,31)$|#if 1|' \
	"$ownership_dir/control/sheep_net.c"
if cmp -s "$ownership_dir/actual/sheep_net.c" "$ownership_dir/control/sheep_net.c"; then
	echo "FAIL: the ownership control could not open the pre-2.6.31 guard" >&2
	exit 1
fi
for variant in actual control; do
	make -C "$kernel_build" M="$ownership_dir/$variant" sheep_net.i >/dev/null
done
if ! grep -q 'skb->sk = v->skt;' "$ownership_dir/control/sheep_net.i"; then
	echo "FAIL: the ownership control did not compile the unguarded assignment" >&2
	exit 1
fi
if grep -q 'skb->sk = v->skt;' "$ownership_dir/actual/sheep_net.i"; then
	echo "FAIL: the transmit path attaches an unreferenced socket on this kernel" >&2
	grep -n 'skb->sk = v->skt;' "$ownership_dir/actual/sheep_net.i" >&2
	exit 1
fi

cc -std=c11 -Wall -Wextra -Werror -O2 \
	"$driver_dir/test_sheep_net_tx.c" -o "$work_dir/test_sheep_net_tx"
if ! modinfo -F vermagic "$work_dir/sheep_net.ko" | grep -q "^$(uname -r) "; then
	echo "FAIL: module vermagic does not match the running kernel" >&2
	exit 1
fi
dmesg >"$work_dir/dmesg.before"

insmod "$work_dir/sheep_net.ko"
loaded_module=1
if [[ ! -e $device_path ]]; then
	mknod "$device_path" c 10 198
	created_device=1
fi
if [[ $(cat /sys/class/misc/sheep_net/dev) != 10:198 ]]; then
	echo "FAIL: sheep_net did not register the expected misc device 10:198" >&2
	exit 1
fi

# A private veth makes the wire observable without touching the runner's network.
ip link add "$capture_interface" type veth peer name "$test_interface"
ip link set dev "$capture_interface" address 02:89:00:00:00:02
ip link set dev "$test_interface" address 02:89:00:00:00:01
ip link set dev "$capture_interface" up
ip link set dev "$test_interface" up

tx_before=$(cat "/sys/class/net/$test_interface/statistics/tx_packets")
"$work_dir/test_sheep_net_tx" "$device_path" "$test_interface" "$capture_interface"
tx_after=$(cat "/sys/class/net/$test_interface/statistics/tx_packets")
if (( tx_after <= tx_before )); then
	echo "FAIL: attached veth transmit counter did not increase" >&2
	exit 1
fi

rmmod sheep_net
loaded_module=0
dmesg >"$work_dir/dmesg.after"
before_lines=$(wc -l <"$work_dir/dmesg.before")
tail -n "+$((before_lines + 1))" "$work_dir/dmesg.after" >"$work_dir/dmesg.delta"
if grep -Eiq 'BUG:|Oops:|KASAN:|general protection fault|Kernel panic|sheep_net.*warn' \
	"$work_dir/dmesg.delta"; then
	echo "FAIL: kernel log reported a transmit-path fault" >&2
	cat "$work_dir/dmesg.delta" >&2
	exit 1
fi
echo "SHEEP_NET_GATE_PASS kernel=$(uname -r) interface=$test_interface unowned_socket=0 control=red captured=1 demasqueraded=1 tx_delta=$((tx_after - tx_before)) unloaded=1"
