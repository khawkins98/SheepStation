#!/bin/bash
# Host alias-tail accesses under a FOREIGN SDR1 (Virtual PC 6.1's own HTAB),
# interpreter and JIT dispatch (NS_USE_JIT=0/1 through execute()).
#
# vpc12 stopped with host-access-to-alias-tail at 00bdd514 right after VPC's
# `mtsdr1`: the interpreter's raw fetch read every armed S1a low PC through the
# host accessor before re-reading it correctly, and under a foreign SDR1 that
# throwaway read's Mac OS page-list resolution is refused. A second stop came from
# a host ReadMacInt32 resolving through the live (foreign) map. The
# NS_TEST_FOREIGN_LOWFETCH fixture (sheepshaver_glue.cpp) recreates that state:
# S1a + XLATE armed (static low end 0x3000), NanoKernel identity at kernel SDR1
# 10e0001f / KDP 10dfe000 == SPRG0, live SDR1 00be0000, a Mac OS FlatPageList
# mapping logical 00800abc to frame 10b00abc (c0deface), and different bytes at
# PHYSICAL 00800abc (badbadba) next to IR=0 code at physical 00800000.
#
#   fetch      bctrl to physical 00800000 at IR=0 runs `addi r5,r5,1; blr` with
#              no alias-tail access (gpr5=1, back at the sentinel, no stop).
#   host-read  a host ReadMacInt32(00800abc) resolves through the kernel
#              identity's page list: c0deface, one HOST-KERNEL-RESOLVE receipt.
#   handler    inside a DR=1 HLE scope the same lookup keeps the live (foreign)
#              behaviour and refuses (-1); outside it resolves to 10b00abc.
#
# Not covered: a boot, Virtual PC's code, BAT- or HTAB-only Mac ranges (still
# unresolved under a foreign SDR1), host threads racing an SDR1 write.
set -uo pipefail
cd "$(dirname "$0")/.."
case "$(uname -m)" in
    arm64|aarch64) ;;
    *) echo "METRIC host_tail_foreign=skipped reason=requires_native_arm64"; exit 0 ;;
esac
BIN=./src/Unix/SheepShaver
[ -x "$BIN" ] || { echo "METRIC host_tail_foreign=0 reason=missing_binary"; exit 1; }
TMP="$(mktemp -d -t ss-host-tail.XXXXXX)"
trap 'rm -rf "$TMP"' EXIT
printf '%s\n' 'nogui true' 'nosound true' 'nocdrom true' 'noclipconversion true' \
    'ramsize 16777216' > "$TMP/prefs"
# mflr r11; lis r12,0x0080; mtctr r12; bctrl; mtlr r11  (harness appends blr)
HEX="7D6802A6 3D800080 7D8903A6 4E800421 7D6803A6"
pass=0; fail=0
ok()  { pass=$((pass + 1)); echo "HOST-TAIL-VECTOR $1 PASS"; }
bad() {
    fail=$((fail + 1)); echo "HOST-TAIL-VECTOR $1 FAIL $2"
    grep -E 'NK-KDP|XLATE\] (host|FAIL)|FAIL-STOP' "$TMP/$1.log" 2>/dev/null | head -12 | sed 's/^/    | /'
}
for mode in fetch host-read handler; do
    for lane in interp jit; do
        jit=0; [ $lane = jit ] && jit=1
        name=$mode.$lane
        env -u NS_TEST_HEX_FILE -u NS_TEST_JIT -u NS_NK_KDP_FROM_SDR1 -u NS_TEST_MSR \
            -u NS_TEST_INIT -u NS_SEED_MEM \
            NS_TEST_FOREIGN_LOWFETCH=$mode NS_M18_NK_KDP_LIVE=1 NS_USE_JIT=$jit \
            NS_TEST_HEX="$HEX" NS_TEST_DUMP=1 SDL_VIDEODRIVER=dummy \
            perl -e 'alarm 15; exec @ARGV' "$BIN" --config "$TMP/prefs" > "$TMP/$name.log" 2>&1
        rc=$?
        L="$TMP/$name.log"
        res=$(grep '^\[NK-KDP\] FIXTURE-LOWFETCH RESULT' "$L")
        if [ $rc -ne 0 ] || grep -q 'FAIL-STOP' "$L"; then bad "$name" "rc=${rc}_or_fail_stop"; continue; fi
        if [ "$(grep -c '^REGDUMP:' "$L")" -ne 1 ] || [ -z "$res" ]; then bad "$name" liveness; continue; fi
        if ! grep -Fq '[NK-KDP] FIXTURE-LOWFETCH mode='"$mode"' live_sdr1=00be0000 kernel_sdr1=10e0001f identity_kdp=10dfe000 kernel_context=0 s1=1 xlate=1 static_low_end=00003000' "$L"; then
            bad "$name" fixture_not_armed; continue
        fi
        case $res in *"gpr5=00000001 pc=10008000"*) ;; *) bad "$name" low_code_not_run; continue ;; esac
        case $mode in
            fetch)
                if grep -q 'host access to the alias tail\|HOST-KERNEL-RESOLVE' "$L"; then
                    bad "$name" fetch_touched_alias_tail; continue
                fi ;;
            host-read)
                case $res in *"host_word=c0deface"*) ;; *) bad "$name" host_read_not_kernel_frame; continue ;; esac
                grep -Fq '[NK-KDP] HOST-KERNEL-RESOLVE #1 ea=00800abc resolve=1 pa=10b00abc kernel_sdr1=10e0001f live_sdr1=00be0000' "$L" ||
                    { bad "$name" missing_kernel_resolve_receipt; continue; } ;;
            handler)
                case $res in *"handler_resolve=-1 handler_pa=00000000 outside_resolve=1 outside_pa=10b00abc"*) ;;
                    *) bad "$name" handler_scope_not_live; continue ;; esac ;;
        esac
        ok "$name"
    done
done
total=$((pass + fail))
score=0; [ $total -gt 0 ] && score=$((pass * 100 / total))
echo "METRIC host_tail_foreign pass=$pass fail=$fail total=$total score=$score"
[ $fail -eq 0 ] && [ $total -eq 6 ]
