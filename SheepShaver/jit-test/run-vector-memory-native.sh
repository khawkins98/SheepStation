#!/bin/sh
# Native-arm64 regression for LVX/STVX seams the ordinary REGDUMP diff cannot see:
# hot MMIO backpatching and the armed inline store-trace observer.
set -eu

case "$(uname -m)" in
    arm64|aarch64) ;;
    *) echo "METRIC vector_memory_native=skipped (requires native arm64)"; exit 0 ;;
esac

script_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
sheep_dir=$(CDPATH= cd -- "$script_dir/.." && pwd)
binary="$sheep_dir/src/Unix/SheepShaver"
if [ ! -x "$binary" ]; then
    echo "METRIC vector_memory_native=0 reason=missing_binary"
    exit 1
fi

test_dir=$(mktemp -d "${TMPDIR:-/tmp}/ss-vector-memory-native.XXXXXX")
trap 'rm -rf "$test_dir"' EXIT HUP INT TERM

printf '%s\n' \
    'nogui true' \
    'nosound true' \
    'nocdrom true' \
    'noclipconversion true' \
    'ramsize 16777216' > "$test_dir/prefs"

# The env-gated native selftest emits the production four-word LVX/STVX helpers,
# backpatches all eight scalar memory sites, executes them against a fake MMIO
# device, and checks ordered addresses, values, and partial-update instruction order.
# Default production path: NS_JIT_MMIO_SITE_CENSUS unset so the !census_enabled
# thunk path is exercised under all default policies (#3216).
env NS_TEST_HEX=60000000 NS_TEST_JIT=1 NS_MMIO_THUNK_SELFTEST=1 \
    NS_JIT_MMIO_SITE_DIRECT=1 \
    SDL_VIDEODRIVER=dummy \
    "$binary" --config "$test_dir/prefs" > "$test_dir/mmio.log" 2>&1 || true
# (|| true: under set -e a failing selftest would otherwise end the script before
# the reason= line and the log tail below are printed.)
if [ "$(grep -c '^THUNK-SELFTEST: PASS$' "$test_dir/mmio.log" || true)" -ne 1 ]; then
    echo "METRIC vector_memory_native=0 reason=mmio_backpatch"
    tail -40 "$test_dir/mmio.log"
    exit 1
fi
# #3174 far lane: a site 200 MiB into the cache (beyond the base thunk's BL range)
# must patch to a near thunk copy and deliver a real REV16+STRH store and an
# LDRH load once each on the direct-guard hit and miss. The selftest itself
# checks the values, read address and width; require that the lane ran under the
# default policy.
if ! grep -q '^THUNK-SELFTEST: far lane policy=reach .* patched=2$' "$test_dir/mmio.log"; then
    echo "METRIC vector_memory_native=0 reason=mmio_far_site"
    tail -40 "$test_dir/mmio.log"
    exit 1
fi
# #3174 byte-reversed lanes: lwbrx/lhbrx-shaped loads (no REV after the LDR) and
# stwbrx/sthbrx-shaped stores, near and far, each patched and checked for value,
# address, width and access count on the device, direct-guard hit and miss, and
# the RAM guard miss against the unpatched instruction's own result; plus the
# in-band negative control (pre-change value convention) that must be caught.
for where in near far; do
    if ! grep -q "^THUNK-SELFTEST: brx lane $where raw_load=on patched=4\$" "$test_dir/mmio.log" ||
       ! grep -q "^THUNK-SELFTEST: brx $where negative control caught wrong-endian " "$test_dir/mmio.log"; then
        echo "METRIC vector_memory_native=0 reason=mmio_brx_$where"
        tail -40 "$test_dir/mmio.log"
        exit 1
    fi
done
# #3242 site id: the thunk's O(1) hint must survive a slot poisoned with another
# live site's index and one past the live count (each a miss with the correct
# device access), and the receipt line must announce the default.
if ! grep -q '^\[MMIO-SITE-PATCH\] site_id=on (default; NS_JIT_MMIO_SITE_ID=0 restores the search)$' "$test_dir/mmio.log" ||
   ! grep -q '^THUNK-SELFTEST: site id lane site_id=on identity_miss=caught bounds_miss=caught ' "$test_dir/mmio.log"; then
    echo "METRIC vector_memory_native=0 reason=mmio_site_id"
    tail -40 "$test_dir/mmio.log"
    exit 1
fi
# #3209 refusal-overlap lane: a site failing registry_full and swap_contract
# together must report registry_full as the primary bucket while counting the
# masked swap_contract reason in the overlap sidecar.
if ! grep -q '^THUNK-SELFTEST: refusal-overlap lane multi=caught swap_contract=counted$' "$test_dir/mmio.log"; then
    echo "METRIC vector_memory_native=0 reason=mmio_refusal_overlap"
    tail -40 "$test_dir/mmio.log"
    exit 1
fi
# #3216 end-to-end fault -> real backpatch -> real thunk execution lane (census off).
# Compiled under #if defined(_STRUCT_ARM_THREAD_STATE64) (Darwin arm64 only).
if [ "$(uname -s)" = "Darwin" ]; then
    if ! grep -q '^THUNK-SELFTEST: fault-to-thunk lane raw_load=on patched=3 faults=24 raw_load_patched=1 swap_contract=0 census=off$' "$test_dir/mmio.log"; then
        echo "METRIC vector_memory_native=0 reason=mmio_fault_to_thunk_census_off"
        tail -40 "$test_dir/mmio.log"
        exit 1
    fi
fi
# Census-armed control: NS_JIT_MMIO_SITE_CENSUS=1 must still record direct-path
# accesses and pass the full fault-to-thunk lane with census=on.
env NS_TEST_HEX=60000000 NS_TEST_JIT=1 NS_MMIO_THUNK_SELFTEST=1 \
    NS_JIT_MMIO_SITE_DIRECT=1 \
    NS_JIT_MMIO_SITE_CENSUS=1 \
    SDL_VIDEODRIVER=dummy \
    "$binary" --config "$test_dir/prefs" > "$test_dir/mmio-census.log" 2>&1 || true
if [ "$(grep -c '^THUNK-SELFTEST: PASS$' "$test_dir/mmio-census.log" || true)" -ne 1 ]; then
    echo "METRIC vector_memory_native=0 reason=mmio_census_armed"
    tail -40 "$test_dir/mmio-census.log"
    exit 1
fi
if [ "$(uname -s)" = "Darwin" ]; then
    if ! grep -q '^THUNK-SELFTEST: fault-to-thunk lane raw_load=on patched=3 faults=24 raw_load_patched=1 swap_contract=0 census=on$' "$test_dir/mmio-census.log"; then
        echo "METRIC vector_memory_native=0 reason=mmio_census_armed"
        tail -40 "$test_dir/mmio-census.log"
        exit 1
    fi
fi
# Rollback control: NS_JIT_MMIO_SITE_ID=0 must search on every call (no hint
# hits or misses) and still pass every other lane.
env NS_TEST_HEX=60000000 NS_TEST_JIT=1 NS_MMIO_THUNK_SELFTEST=1 \
    NS_JIT_MMIO_SITE_DIRECT=1 NS_JIT_MMIO_SITE_ID=0 \
    SDL_VIDEODRIVER=dummy \
    "$binary" --config "$test_dir/prefs" > "$test_dir/mmio-siteid-off.log" 2>&1 || true
if ! grep -q '^\[MMIO-SITE-PATCH\] site_id=off (NS_JIT_MMIO_SITE_ID=0)$' "$test_dir/mmio-siteid-off.log" ||
   ! grep -q '^THUNK-SELFTEST: site id lane site_id=off lookups=' "$test_dir/mmio-siteid-off.log" ||
   [ "$(grep -c '^THUNK-SELFTEST: PASS$' "$test_dir/mmio-siteid-off.log" || true)" -ne 1 ]; then
    echo "METRIC vector_memory_native=0 reason=mmio_site_id_rollback_control"
    tail -40 "$test_dir/mmio-siteid-off.log"
    exit 1
fi
# Rollback control: NS_JIT_MMIO_PATCH_RAW_LOAD=0 must refuse the same two load
# sites (swap_contract, the behaviour being changed) and still pass the stores.
env NS_TEST_HEX=60000000 NS_TEST_JIT=1 NS_MMIO_THUNK_SELFTEST=1 \
    NS_JIT_MMIO_SITE_DIRECT=1 NS_JIT_MMIO_PATCH_RAW_LOAD=0 \
    SDL_VIDEODRIVER=dummy \
    "$binary" --config "$test_dir/prefs" > "$test_dir/mmio-rawoff.log" 2>&1 || true
for where in near far; do
    if ! grep -q "^THUNK-SELFTEST: brx lane $where raw_load=off refused=swap_contract patched=2\$" \
            "$test_dir/mmio-rawoff.log"; then
        echo "METRIC vector_memory_native=0 reason=mmio_brx_rollback_control_$where"
        tail -40 "$test_dir/mmio-rawoff.log"
        exit 1
    fi
done
if [ "$(grep -c '^THUNK-SELFTEST: PASS$' "$test_dir/mmio-rawoff.log" || true)" -ne 1 ]; then
    echo "METRIC vector_memory_native=0 reason=mmio_brx_rollback_control"
    tail -40 "$test_dir/mmio-rawoff.log"
    exit 1
fi
if [ "$(uname -s)" = "Darwin" ]; then
    if ! grep -q '^THUNK-SELFTEST: fault-to-thunk lane raw_load=off patched=2 faults=24 raw_load_patched=0 swap_contract=1 census=off$' \
            "$test_dir/mmio-rawoff.log"; then
        echo "METRIC vector_memory_native=0 reason=mmio_brx_rollback_control"
        tail -40 "$test_dir/mmio-rawoff.log"
        exit 1
    fi
fi
# Rollback control: NS_JIT_MMIO_PATCH_REACH=0 must reproduce the pre-#3174
# refusal at the same site (otherwise the lane above proves nothing about range).
env NS_TEST_HEX=60000000 NS_TEST_JIT=1 NS_MMIO_THUNK_SELFTEST=1 \
    NS_JIT_MMIO_SITE_DIRECT=1 NS_JIT_MMIO_PATCH_REACH=0 \
    SDL_VIDEODRIVER=dummy \
    "$binary" --config "$test_dir/prefs" > "$test_dir/mmio-legacy.log" 2>&1
if ! grep -q '^THUNK-SELFTEST: far lane policy=legacy refused=out_of_range$' "$test_dir/mmio-legacy.log" ||
   [ "$(grep -c '^THUNK-SELFTEST: PASS$' "$test_dir/mmio-legacy.log" || true)" -ne 1 ]; then
    echo "METRIC vector_memory_native=0 reason=mmio_far_site_legacy_control"
    tail -40 "$test_dir/mmio-legacy.log"
    exit 1
fi

# #3259 session lane: patch a 2-byte load site, exit the JIT, init it again in the
# same process, and require that no record survived (live count 0, session-1 site
# not found). When the cache mapping is reused (usual on macOS) the lane also lays
# a 4-byte load at the same host address and requires a 4-byte device read; that
# strong half is reported as session_strong=, not required, because mmap address
# reuse is not guaranteed. Like the lanes above, NS_TEST_HEX does not resolve the
# graduated NS_JIT_MMIO_SITE_DIRECT gate, so only the generic dispatch row is
# exercised here; the direct row is cleared by the same code but UNMEASURED.
env NS_TEST_HEX=60000000 NS_TEST_JIT=1 NS_MMIO_THUNK_SELFTEST=session \
    NS_JIT_MMIO_SITE_CENSUS=1 \
    SDL_VIDEODRIVER=dummy \
    "$binary" --config "$test_dir/prefs" > "$test_dir/mmio-session.log" 2>&1 || true
if ! grep -q '^THUNK-SELFTEST: session live_before_exit=1 live_after_init=0 stale_site_found=0 ' \
        "$test_dir/mmio-session.log" ||
   [ "$(grep -c '^THUNK-SELFTEST: PASS$' "$test_dir/mmio-session.log" || true)" -ne 1 ]; then
    echo "METRIC vector_memory_native=0 reason=mmio_session_reinit"
    tail -40 "$test_dir/mmio-session.log"
    exit 1
fi
session_strong=0
if grep -q '^THUNK-SELFTEST: session strong lane same_address=1 width=4 PASS$' \
        "$test_dir/mmio-session.log"; then
    session_strong=1
fi

# #3161 access-time guest PC lane: verify exact non-zero block-offset PC across
# interpreter (+8/+12, with live NS_VIA_TRACE=1 output), Mach-fault warming,
# guarded direct site (direct=direct under NS_MACHINE=newworld), generic thunk,
# cache-flush reset + post-flush recompile, AND [JIT-FASTPATH] state=LIVE
# (held_now=none, probe_miss_mask=0) with all 5 device diagnostics armed.
if ! grep -q '^THUNK-SELFTEST: access-pc lane load=00f10008 store=00f1000c post_flush=00f20008 direct=' \
        "$test_dir/mmio.log"; then
    echo "METRIC vector_memory_native=0 reason=mmio_access_pc_default_lane"
    tail -40 "$test_dir/mmio.log"
    exit 1
fi
env NS_TEST_HEX=60000000 NS_USE_JIT=0 NS_MMIO_THUNK_SELFTEST=access_pc_interp \
    NS_VIA_TRACE=1 \
    SDL_VIDEODRIVER=dummy \
    "$binary" --config "$test_dir/prefs" > "$test_dir/mmio-access-pc-interp.log" 2>&1 || true
if ! grep -q '^ACCESS-PC-SELFTEST: interp load=10004008/interp store=1000400c/interp PASS$' \
        "$test_dir/mmio-access-pc-interp.log" ||
   ! grep -q '^\[VIA-TRACE\] W IER    = 0xc0  pc=0x1000400c (interp)' \
        "$test_dir/mmio-access-pc-interp.log"; then
    echo "METRIC vector_memory_native=0 reason=mmio_access_pc_interp"
    tail -50 "$test_dir/mmio-access-pc-interp.log"
    exit 1
fi
env NS_TEST_HEX=60000000 NS_TEST_JIT=1 NS_JIT_CACHE_KB=1024 \
    NS_MMIO_THUNK_SELFTEST=access_pc \
    NS_MACHINE=newworld NS_JIT_MMIO_SITE_DIRECT=1 \
    NS_PIC_TRACE=1 NS_M18_ATA_TRACE=1 NS_M18_ATA_CMD_RING=64 \
    NS_M18_ATA_ACCESS_RING=256 NS_VIA_TRACE=1 \
    SDL_VIDEODRIVER=dummy \
    "$binary" --config "$test_dir/prefs" > "$test_dir/mmio-access-pc.log" 2>&1 || true
if ! grep -q '^ACCESS-PC-SELFTEST: diag-armed pic=1 ata_trace=256 ata_cmd_ring=64 ata_access_ring=256$' \
        "$test_dir/mmio-access-pc.log" ||
   ! grep -q '^\[PIC-TRACE\] R off=0x01000 .* pc=0x00f10008 (direct)$' \
        "$test_dir/mmio-access-pc.log" ||
   ! grep -q '^\[PIC-TRACE\] W off=0x00080 .* pc=0x00f1000c (direct)$' \
        "$test_dir/mmio-access-pc.log" ||
   ! grep -q '^\[ATA-TRACE\] #1 R task+070 .* pc=00f10008 ' \
        "$test_dir/mmio-access-pc.log" ||
   ! grep -q '^\[ATA-TRACE\] #2 W task+070 .* pc=00f1000c ' \
        "$test_dir/mmio-access-pc.log" ||
   ! grep -q '^\[VIA-TRACE\] W IER    = 0xc0  pc=0x00f1000c (direct)' \
        "$test_dir/mmio-access-pc.log" ||
   ! grep -q '^\[ATA-CMD-RING\] writes=1 showing_last=1$' \
        "$test_dir/mmio-access-pc.log" ||
   ! grep -q '^\[ATA-CMD\] #1 .* pc=00f1000c ' \
        "$test_dir/mmio-access-pc.log" ||
   [ "$(grep -c '^\[ATA-ACCESS-RING-CONFIG\] limit=256$' "$test_dir/mmio-access-pc.log" || true)" -ne 1 ] ||
   ! grep -q '^\[ATA-ACCESS-RING\] accesses=2 runs=2 showing_last=2 pc_source=access$' \
        "$test_dir/mmio-access-pc.log" ||
   ! grep -q '^\[ATA-ACCESS\] #1\.\.1 x1 R task+070 .* pc=00f10008 ' \
        "$test_dir/mmio-access-pc.log" ||
   ! grep -q '^\[ATA-ACCESS\] #2\.\.2 x1 W task+070 .* pc=00f1000c ' \
        "$test_dir/mmio-access-pc.log" ||
   ! grep -q '^THUNK-SELFTEST: access-pc lane load=00f10008 store=00f1000c post_flush=00f20008 direct=direct$' \
        "$test_dir/mmio-access-pc.log" ||
   ! grep -q '^ACCESS-PC-SELFTEST: jit-fastpath settled_mask=0x0000000000000000 dispatches=1 probe_hits=1000004 probe_miss_mask=0 PASS$' \
        "$test_dir/mmio-access-pc.log" ||
   ! grep -q '^\[JIT-FASTPATH\] when=exit state=LIVE probe_hits=1000004 probe_miss_mask=0 mask_miss_pct=0\.0 held_now=none held_while_off=none off_checks=0$' \
        "$test_dir/mmio-access-pc.log" ||
   [ "$(grep -c '^ACCESS-PC-SELFTEST: PASS$' "$test_dir/mmio-access-pc.log" || true)" -ne 1 ]; then
    echo "METRIC vector_memory_native=0 reason=mmio_access_pc_live"
    tail -60 "$test_dir/mmio-access-pc.log"
    exit 1
fi
# #3242: keep every other observer in the same lane. A zero limit must be
# observed inside the ATA callback, the trace must still see the issuing PC,
# and the dispatcher must stay LIVE while only the access ring disappears.
env NS_TEST_HEX=60000000 NS_TEST_JIT=1 NS_JIT_CACHE_KB=1024 \
    NS_MMIO_THUNK_SELFTEST=access_pc \
    NS_MACHINE=newworld NS_JIT_MMIO_SITE_DIRECT=1 \
    NS_PIC_TRACE=1 NS_M18_ATA_TRACE=1 NS_M18_ATA_CMD_RING=64 \
    NS_M18_ATA_ACCESS_RING=0 NS_VIA_TRACE=1 \
    SDL_VIDEODRIVER=dummy \
    "$binary" --config "$test_dir/prefs" > "$test_dir/mmio-ata-ring-off.log" 2>&1 || true
if [ "$(grep -c '^\[ATA-ACCESS-RING-CONFIG\] limit=0$' "$test_dir/mmio-ata-ring-off.log" || true)" -ne 1 ] ||
   grep -q '^\[ATA-ACCESS-RING\]' "$test_dir/mmio-ata-ring-off.log" ||
   ! grep -q '^\[ATA-TRACE\] #2 W task+070 .* pc=00f1000c ' "$test_dir/mmio-ata-ring-off.log" ||
   ! grep -q '^\[JIT-FASTPATH\] when=exit state=LIVE ' "$test_dir/mmio-ata-ring-off.log" ||
   [ "$(grep -c '^ACCESS-PC-SELFTEST: PASS$' "$test_dir/mmio-ata-ring-off.log" || true)" -ne 1 ]; then
    echo "METRIC vector_memory_native=0 reason=mmio_ata_ring_off"
    tail -50 "$test_dir/mmio-ata-ring-off.log"
    exit 1
fi
# Negative control: forcing a dispatch observer bit on the same lane must flip
# [JIT-FASTPATH] to state=OFF held_now=FORCED (proving LIVE above is non-vacuous).
env NS_TEST_HEX=60000000 NS_TEST_JIT=1 NS_JIT_CACHE_KB=1024 \
    NS_MMIO_THUNK_SELFTEST=access_pc \
    NS_MACHINE=newworld NS_JIT_MMIO_SITE_DIRECT=1 \
    NS_DISPATCH_OBSERVE_FORCE=1 \
    SDL_VIDEODRIVER=dummy \
    "$binary" --config "$test_dir/prefs" > "$test_dir/mmio-access-pc-off.log" 2>&1 || true
if ! grep -q '^\[JIT-FASTPATH\] when=exit state=OFF probe_hits=0 probe_miss_mask=1000004 mask_miss_pct=100\.0 held_now=FORCED ' \
        "$test_dir/mmio-access-pc-off.log" ||
   [ "$(grep -c '^ACCESS-PC-SELFTEST: PASS$' "$test_dir/mmio-access-pc-off.log" || true)" -ne 1 ]; then
    echo "METRIC vector_memory_native=0 reason=mmio_access_pc_forced_off_control"
    tail -50 "$test_dir/mmio-access-pc-off.log"
    exit 1
fi

# stvx vector from gen-altivec-vectors.py. PC 0x10004040 is the stvx itself;
# the aligned destination is r1+0x620. Arming the observer must preserve the
# guest result and report the four consecutive architectural stores exactly.
# The real b+4 at instruction16 makes two complete blocks under the logger16
# cap. The harness deliberately refuses incomplete blocks; without this branch
# it could return correct interpreted values while measuring no native stores.
vector='3C600123 60634567 90610600 3C6089AB 6063CDEF 90610604 3C601032 60635476 90610608 3C6098BA 6063DCFE 9061060C 38600600 7C4118CE 3860062B 48000004 7C4119CE 80A10620 80C10624 80E10628 8101062C'
env NS_TEST_HEX="$vector" NS_TEST_DUMP=1 NS_TEST_JIT=1 \
    NS_M18_TRACEDB_JIT="$test_dir/stores.trace" \
    NS_M18_TRACEDB_REGIONS=10ffc000:1000 NS_M18_TRACEDB_JIT_CAP=100 \
    SDL_VIDEODRIVER=dummy \
    "$binary" --config "$test_dir/prefs" > "$test_dir/tracedb.log" 2>&1

if ! grep -q 'GPR5=01234567 GPR6=89abcdef GPR7=10325476 GPR8=98badcfe' "$test_dir/tracedb.log"; then
    echo "METRIC vector_memory_native=0 reason=armed_guest_result"
    tail -40 "$test_dir/tracedb.log"
    exit 1
fi
if [ "$(grep -c 'pc=0x10004040' "$test_dir/stores.trace" || true)" -ne 4 ]; then
    echo "METRIC vector_memory_native=0 reason=armed_store_count"
    cat "$test_dir/stores.trace"
    exit 1
fi

lane=0
for tuple in \
    '0x10ffc620 0x01234567' \
    '0x10ffc624 0x89abcdef' \
    '0x10ffc628 0x10325476' \
    '0x10ffc62c 0x98badcfe'
do
    addr=${tuple% *}
    value=${tuple#* }
    if ! grep -q "pc=0x10004040 addr=$addr val=$value sz=4" "$test_dir/stores.trace"; then
        echo "METRIC vector_memory_native=0 reason=armed_lane_$lane"
        cat "$test_dir/stores.trace"
        exit 1
    fi
    lane=$((lane + 1))
done

echo "METRIC vector_memory_native=1 mmio_words=8 far_sites=2 brx_sites=8 site_id_lanes=2 access_pc_routes=5 traced_stores=4 session_strong=$session_strong"
