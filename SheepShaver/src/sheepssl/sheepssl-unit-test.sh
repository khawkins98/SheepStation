#!/bin/sh
# SheepSSL offline unit test plus mutation controls (#3725 step 2).
#
#   sh SheepShaver/src/sheepssl/sheepssl-unit-test.sh      (or: make -C SheepShaver sheepssl-unit-test)
#
# 1. Builds sheepssl_test.cpp against the real policy and DNS-map sources and
#    requires PASS.
# 2. Builds it again against copies with one deliberate defect each, and
#    requires every one to FAIL. A mutant that passes means the test no longer
#    guards that behaviour.
# 3. Checks that the slirp hooks are wired where the design says (hand-off
#    before connect() in tcp_fconnect, DNS observation in both reply paths),
#    each under ENABLE_SHEEPSSL so default builds compile none of them, and
#    that the bridge calls the unit-tested request, Host, ClientHello-scope and
#    receive-buffer decisions rather than copies of them.
# 4. Builds sheepssl_html_test.cpp (the #47 HTML simplifier) against
#    fixtures/html/ and requires PASS, then against copies of
#    sheepssl_html.cpp with one defect each, and requires every one to FAIL.
# 5. Builds sheepssl_simplify_test.cpp (#47 slice 3: the simplifier as the
#    bridge's second body transform, its switch, the "View original" marker,
#    the Accept-Encoding policy and the Off-mode byte-identity control) and
#    requires PASS, then against mutants of sheepssl_simplify.cpp.
# 6. Builds sheepssl_image_test.cpp (#47 slice 5: WebP/AVIF conversion) against
#    fixtures/image/ and requires PASS, then against mutants of
#    sheepssl_image.cpp (and of sheepssl_simplify.cpp's image wiring). The
#    pure checks and their mutants run everywhere; the ImageIO conversion and
#    its mutants run on macOS only (SheepSSL is macOS-only; the Linux CI
#    builds the non-ImageIO variant, which macOS also builds and runs here
#    with -DSHEEPSSL_NO_IMAGEIO).
# No TLS library, network or assets are needed.
set -eu
export LC_ALL=C # slirp sources hold Latin-1 bytes
HERE=$(cd "$(dirname "$0")" && pwd)
SLIRP=$HERE/../slirp
CXX=${CXX:-c++}
WORK=$(mktemp -d "${TMPDIR:-/tmp}/sheepssl-unit.XXXXXX")
WORKER_PIDS=""
cleanup_sheepssl_work() {
    if [ -n "$WORKER_PIDS" ]; then
        kill $WORKER_PIDS 2>/dev/null || true
        wait $WORKER_PIDS 2>/dev/null || true
        WORKER_PIDS=""
    fi
    rm -rf "$WORK"
}
trap 'cleanup_sheepssl_work' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
trap 'exit 129' HUP
FLAGS="-std=c++14 -Wall -Wextra -Werror" # the emulator compiles at its default, gnu++14
# What sheepssl_image.cpp links: ImageIO and CoreGraphics on macOS (configure
# adds the same to SHEEPSSL_LIBS), nothing elsewhere. -pthread for its
# DecodeGate and the test's waiter thread.
IMG_LIBS="-pthread"
IMAGEIO=0
if [ "$(uname -s)" = Darwin ]; then
    IMG_LIBS="-pthread -framework ImageIO -framework CoreGraphics -framework CoreFoundation"
    IMAGEIO=1
    # Stub out connection start and completions, keeping the real framework
    # parameters and endpoint conversions. No DNS or socket traffic.
    "$CXX" $FLAGS "$HERE/sheepssl_upstream_test.cpp" "$HERE/sheepssl_policy.cpp" \
        -framework Network -framework Security -framework CoreFoundation -o "$WORK/upstream"
    "$WORK/upstream"
    echo "SheepSSL offline upstream callbacks PASS"
fi

build() { # dir-with-policy-dnsmap-css-and-http out (also builds out.css, the #3756 CSS escape test, and
          # out.http, the #47 response-framing transform test)
    "$CXX" $FLAGS -I"$1" -I"$HERE" -o "$2" "$HERE/sheepssl_test.cpp" "$1/sheepssl_policy.cpp" "$1/sheepssl_dnsmap.cpp" &&
        "$CXX" $FLAGS -I"$1" -I"$HERE" -o "$2.css" "$HERE/sheepssl_css_test.cpp" "$1/sheepssl_css.cpp" \
            "$1/sheepssl_http.cpp" "$1/sheepssl_policy.cpp" &&
        "$CXX" $FLAGS -I"$1" -I"$HERE" -o "$2.http" "$HERE/sheepssl_http_test.cpp" "$1/sheepssl_http.cpp" \
            "$1/sheepssl_css.cpp" "$1/sheepssl_policy.cpp"
}
run() { "$1" && "$1.css" && "$1.http"; }

# Bounded worker count for parallel mutant compilation and execution.
# SHEEPSSL_TEST_JOBS=1 restores strict serial execution.
if [ -n "${SHEEPSSL_TEST_JOBS:-}" ]; then
    JOBS=$SHEEPSSL_TEST_JOBS
else
    JOBS=$(getconf _NPROCESSORS_ONLN 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)
    case "$JOBS" in ''|*[!0-9]*) JOBS=4 ;; esac
    [ "$JOBS" -lt 1 ] && JOBS=1
    [ "$JOBS" -gt 8 ] && JOBS=8
fi
case "$JOBS" in
    ''|0*|*[!0-9]*)
        echo "sheepssl-unit-test: invalid SHEEPSSL_TEST_JOBS='$JOBS' (expected integer >= 1)" >&2
        exit 2
        ;;
esac

record_verdict() { # res_prefix status message
    printf '%s\n' "$3" >"$1.msg"
    printf '%s\n' "$2" >"$1.status"
}

# Number non-empty mutant specs 1..N, partition across $JOBS POSIX subshells,
# and replay verdicts strictly in 1..N declaration order so stdout, stderr,
# `killed`, and `fails` match serial execution deterministically.
run_mutant_batch() { # block_id eval_fn <heredoc
    b_id=$1
    b_fn=$2
    b_dir="$WORK/batch-$b_id"
    mkdir -p "$b_dir/res"
    b_count=0
    : >"$b_dir/list"
    while IFS= read -r b_line; do
        [ -n "$b_line" ] || continue
        b_count=$((b_count + 1))
        printf '%s|%s\n' "$b_count" "$b_line" >>"$b_dir/list"
    done
    [ "$b_count" -gt 0 ] || { rm -rf "$b_dir"; return 0; }

    b_workers=$JOBS
    [ "$b_workers" -gt "$b_count" ] && b_workers=$b_count
    if [ "$b_workers" -le 1 ]; then
        while IFS= read -r b_row; do
            b_idx=${b_row%%|*}
            b_spec=${b_row#*|}
            b_m="$b_dir/m-$b_idx"
            mkdir -p "$b_m"
            "$b_fn" "$b_m" "$b_dir/res/$b_idx" "$b_spec"
            rm -rf "$b_m"
        done <"$b_dir/list"
    else
        WORKER_PIDS=""
        b_w=0
        while [ "$b_w" -lt "$b_workers" ]; do
            (
                while IFS= read -r b_row; do
                    b_idx=${b_row%%|*}
                    if [ $(( (b_idx - 1) % b_workers )) -eq "$b_w" ]; then
                        b_spec=${b_row#*|}
                        b_m="$b_dir/m-$b_idx"
                        mkdir -p "$b_m"
                        "$b_fn" "$b_m" "$b_dir/res/$b_idx" "$b_spec"
                        rm -rf "$b_m"
                    fi
                done <"$b_dir/list"
            ) &
            WORKER_PIDS="$WORKER_PIDS $!"
            b_w=$((b_w + 1))
        done
        wait
        WORKER_PIDS=""
    fi

    b_idx=1
    while [ "$b_idx" -le "$b_count" ]; do
        if [ ! -f "$b_dir/res/$b_idx.status" ]; then
            echo "MUTANT #$b_idx ($b_id): worker produced no verdict" >&2
            fails=$((fails + 1))
        elif [ "$(cat "$b_dir/res/$b_idx.status")" = "killed" ]; then
            cat "$b_dir/res/$b_idx.msg"
            killed=$((killed + 1))
        else
            cat "$b_dir/res/$b_idx.msg" >&2
            fails=$((fails + 1))
        fi
        b_idx=$((b_idx + 1))
    done
    rm -rf "$b_dir"
}

# Precompile shared unmodified objects once so each `.cpp` mutant compiles only
# its single mutated translation unit and links only the affected test binaries.
# Unrecognized or general header targets fall back to the full 3-binary `build`.
"$CXX" $FLAGS -I"$HERE" -c -o "$WORK/base_test.o" "$HERE/sheepssl_test.cpp"
"$CXX" $FLAGS -I"$HERE" -c -o "$WORK/base_css_test.o" "$HERE/sheepssl_css_test.cpp"
"$CXX" $FLAGS -I"$HERE" -c -o "$WORK/base_http_test.o" "$HERE/sheepssl_http_test.cpp"
"$CXX" $FLAGS -I"$HERE" -c -o "$WORK/base_dnsmap.o" "$HERE/sheepssl_dnsmap.cpp"
"$CXX" $FLAGS -I"$HERE" -c -o "$WORK/html_policy.o" "$HERE/sheepssl_policy.cpp"
"$CXX" $FLAGS -I"$HERE" -c -o "$WORK/html_css.o" "$HERE/sheepssl_css.cpp"
"$CXX" $FLAGS -I"$HERE" -c -o "$WORK/html_http.o" "$HERE/sheepssl_http.cpp"
"$CXX" $FLAGS -o "$WORK/t" "$WORK/base_test.o" "$WORK/html_policy.o" "$WORK/base_dnsmap.o"
"$CXX" $FLAGS -o "$WORK/t.css" "$WORK/base_css_test.o" "$WORK/html_css.o" "$WORK/html_http.o" "$WORK/html_policy.o"
"$CXX" $FLAGS -o "$WORK/t.http" "$WORK/base_http_test.o" "$WORK/html_http.o" "$WORK/html_css.o" "$WORK/html_policy.o"
run "$WORK/t"

eval_core_mutant() { # work_dir res_prefix "name|file|expr"
    m=$1; res=$2; spec=$3
    name=${spec%%|*}; rest=${spec#*|}
    file=${rest%%|*}; expr=${rest#*|}
    case "$file" in
        sheepssl_policy.cpp|sheepssl_dnsmap.cpp|sheepssl_css.cpp|sheepssl_http.cpp)
            cp "$HERE/$file" "$m/" ;;
        *)
            cp "$HERE/sheepssl_policy.cpp" "$HERE/sheepssl_dnsmap.cpp" "$HERE/sheepssl_dnsmap.h" "$HERE/sheepssl_policy.h" \
                "$HERE/sheepssl.h" "$HERE/sheepssl_guide.h" \
                "$HERE/sheepssl_css.cpp" "$HERE/sheepssl_css.h" "$HERE/sheepssl_http.cpp" "$HERE/sheepssl_http.h" "$m/" ;;
    esac
    sed -i.orig "$expr" "$m/$file"
    if cmp -s "$m/$file" "$m/$file.orig"; then
        record_verdict "$res" fail "MUTANT $name: sed did not change $file (stale mutation)"
        return
    fi
    # A mutant must compile: only a failing check counts as killing it.
    compile_ok=1
    case "$file" in
        sheepssl_policy.cpp)
            if "$CXX" $FLAGS -I"$HERE" -c -o "$m/policy.o" "$m/sheepssl_policy.cpp" 2>"$m/build.err" &&
                "$CXX" $FLAGS -o "$m/t" "$WORK/base_test.o" "$m/policy.o" "$WORK/base_dnsmap.o" 2>>"$m/build.err" &&
                "$CXX" $FLAGS -o "$m/t.css" "$WORK/base_css_test.o" "$WORK/html_css.o" "$WORK/html_http.o" "$m/policy.o" 2>>"$m/build.err" &&
                "$CXX" $FLAGS -o "$m/t.http" "$WORK/base_http_test.o" "$WORK/html_http.o" "$WORK/html_css.o" "$m/policy.o" 2>>"$m/build.err"; then
                run_mode=all
            else
                compile_ok=0
            fi ;;
        sheepssl_dnsmap.cpp)
            if "$CXX" $FLAGS -I"$HERE" -c -o "$m/dnsmap.o" "$m/sheepssl_dnsmap.cpp" 2>"$m/build.err" &&
                "$CXX" $FLAGS -o "$m/t" "$WORK/base_test.o" "$WORK/html_policy.o" "$m/dnsmap.o" 2>>"$m/build.err"; then
                run_mode=t_only
            else
                compile_ok=0
            fi ;;
        sheepssl_css.cpp)
            if "$CXX" $FLAGS -I"$HERE" -c -o "$m/css.o" "$m/sheepssl_css.cpp" 2>"$m/build.err" &&
                "$CXX" $FLAGS -o "$m/t.css" "$WORK/base_css_test.o" "$m/css.o" "$WORK/html_http.o" "$WORK/html_policy.o" 2>>"$m/build.err" &&
                "$CXX" $FLAGS -o "$m/t.http" "$WORK/base_http_test.o" "$WORK/html_http.o" "$m/css.o" "$WORK/html_policy.o" 2>>"$m/build.err"; then
                run_mode=css_http
            else
                compile_ok=0
            fi ;;
        sheepssl_http.cpp)
            if "$CXX" $FLAGS -I"$HERE" -c -o "$m/http.o" "$m/sheepssl_http.cpp" 2>"$m/build.err" &&
                "$CXX" $FLAGS -o "$m/t.css" "$WORK/base_css_test.o" "$WORK/html_css.o" "$m/http.o" "$WORK/html_policy.o" 2>>"$m/build.err" &&
                "$CXX" $FLAGS -o "$m/t.http" "$WORK/base_http_test.o" "$m/http.o" "$WORK/html_css.o" "$WORK/html_policy.o" 2>>"$m/build.err"; then
                run_mode=css_http
            else
                compile_ok=0
            fi ;;
        *)
            if build "$m" "$m/t" 2>"$m/build.err"; then
                run_mode=all
            else
                compile_ok=0
            fi ;;
    esac
    if [ "$compile_ok" = 0 ]; then
        record_verdict "$res" fail "MUTANT $name: does not compile (invalid control)"
        return
    fi
    survived=0
    case "$run_mode" in
        t_only)   "$m/t" >"$m/out" 2>&1 && survived=1 ;;
        css_http) { "$m/t.css" && "$m/t.http"; } >"$m/out" 2>&1 && survived=1 ;;
        *)        run "$m/t" >"$m/out" 2>&1 && survived=1 ;;
    esac
    if [ "$survived" = 1 ]; then
        record_verdict "$res" fail "MUTANT $name: SURVIVED (test passed against a broken $file)"
    else
        record_verdict "$res" killed "MUTANT $name: killed ($(grep -c '^FAIL' "$m/out" || true) check(s) failed)"
    fi
}

# name|file|sed expression
fails=0
killed=0
run_mutant_batch core eval_core_mutant <<'EOF'
off-switch-ignored|sheepssl_policy.cpp|s/if (!enabled) return/if (false \&\& !enabled) return/
alias-not-excluded|sheepssl_policy.cpp|s/if (alias) {/if (alias \&\& false) {/
any-port-intercepted|sheepssl_policy.cpp|s/if (fport == htons(SHEEPSSL_TLS_PORT)) return SHEEPSSL_ROUTE_TLS;/return SHEEPSSL_ROUTE_TLS;/
ca-on-any-alias|sheepssl_policy.cpp|s/(ntohl(faddr) \& 0xffu) == alias_lastbyte/(alias_lastbyte > 0)/
ca-wrong-type|sheepssl_policy.cpp|s#application/x-x509-ca-cert#text/plain#
backend-not-checked|sheepssl_policy.cpp|s/!backend [|][|] std::strcmp(backend, "slirp") != 0/!backend/
dns-records-cname-target|sheepssl_dnsmap.cpp|s/record(ip, qname, now);/record(ip, owner, now);/
dns-uncapped|sheepssl_dnsmap.h|s/kMaxAddresses = 1024/kMaxAddresses = 100000/
dns-non-ldh-recorded|sheepssl_dnsmap.cpp|s/if (n.empty()) return false;/if (!n.empty()) return true;/
host-fallback-any-name|sheepssl_policy.cpp|s/if (dns_names.size() == 1 \&\& /if (!dns_names.empty() \&\& /
host-change-allowed|sheepssl_policy.cpp|s/    return host == first_host;/    return !host.empty() || first_host.empty();/
content-length-ignored|sheepssl_policy.cpp|s/if (v.empty()) return true;/if (!v.empty() || v.empty()) return true;/
content-length-non-digit|sheepssl_policy.cpp|s/if (c < '0' || c > '9') return false;/if (c < '0' || c > 'z') return false;/
content-length-duplicate|sheepssl_policy.cpp|s/if (v.size() != 1) return false;/if (v.size() > 2) return false;/
hello-modern-version-bridged|sheepssl_policy.cpp|s/return h.legacy_version < 0x0303 \&\& /return /
hello-supported-versions-ignored|sheepssl_policy.cpp|s/v > h.max_supported) h.max_supported = v;/v > 0xffffu) h.max_supported = v;/
hello-sni-ignored|sheepssl_policy.cpp|s/if (type == 0) h.has_sni = true;/if (type == 0) h.has_sni = false;/
hello-unparsed-bridged|sheepssl_policy.cpp|s/if (!h.parsed) return false;/if (!h.parsed) return true;/
drain-waits-for-empty-eof|sheepssl_policy.cpp|s/live = !eof;/live = !(eof \&\& out.empty());/
log-query-by-default|sheepssl_policy.cpp|s/if (full) return "request_line=/if (full || !line.empty()) return "request_line=/
log-later-segments-kept|sheepssl_policy.cpp|s/if (path\[k\] == '\/') { end = k; break; }/if (path[k] == '\/' \&\& k == 0) { end = k; break; }/
log-percent-slash-kept|sheepssl_policy.cpp|s/path\[k + 1\] == '2' \&\&/path[k + 1] == 'X' \&\&/
log-segment-uncapped|sheepssl_policy.cpp|s/if (seg.size() > kLogSegmentMax)/if (seg.size() > 100000)/
log-query-kept|sheepssl_policy.cpp|s/std::string path = target.substr(0, target.find_first_of("?#"));/std::string path = target;/
log-site-dropped|sheepssl_policy.cpp|s/(site.empty() ? "-" : log_safe(site, 100))/std::string(site.empty() ? "-" : "-")/
hello-v2-any-version-bridged|sheepssl_policy.cpp|s/if (h.sslv2_format) return h.legacy_version < 0x0303;/if (h.sslv2_format) return h.legacy_version > 0;/
anchors-suffix-without-dot|sheepssl_policy.cpp|s/kSuffix = ".localhost";/kSuffix = "localhost";/
anchors-bare-localhost|sheepssl_policy.cpp|s/    static const std::string kSuffix = ".localhost";/    if (h == "localhost") { return true; } static const std::string kSuffix = ".localhost";/
anchors-case-sensitive|sheepssl_policy.cpp|s/std::string h = lower_s(host);/std::string h = host;/
anchors-trailing-dot-kept|sheepssl_policy.cpp|s/if (!h.empty() \&\& h.back() == '.') h.pop_back();//
anchors-substring-anywhere|sheepssl_policy.cpp|s/if (h.compare(h.size() - kSuffix.size(), kSuffix.size(), kSuffix) != 0) return false;/if (h.find("localhost") == std::string::npos) return false;/
anchors-empty-label|sheepssl_policy.cpp|s/front.find("..") != std::string::npos)/front.find("...") != std::string::npos)/
pem-unterminated-accepted|sheepssl_policy.cpp|s/if (e == std::string::npos) { why = "unterminated"; out.clear(); return out; }/if (e == std::string::npos) break;/
pem-bad-base64-accepted|sheepssl_policy.cpp|s/if (v < 0) return false;/if (v < 0) continue;/
host-ldh-unchecked|sheepssl_policy.cpp|s/if (!host_name_ok(h)) return HostField::invalid;/if (h.empty()) return HostField::invalid;/
host-underscore-allowed|sheepssl_policy.cpp|s/c == '-' || c == '.')) return false;/c == '-' || c == '_' || c == '.')) return false;/
host-invalid-falls-back|sheepssl_policy.cpp|s/case HostField::invalid: return {};/case HostField::invalid: break;/
host-port-unchecked|sheepssl_policy.cpp|s/if (c < '0' || c > '9') return HostField::invalid;/if (c < '0' || c > 'z') return HostField::invalid;/
request-host-invalid-allowed|sheepssl_policy.cpp|s/if (parse_host(head, host) == HostField::invalid) return false;/parse_host(head, host);/
anchors-scope-ldh-unchecked|sheepssl_policy.cpp|s/    if (!host_name_ok(h)) return false;//
log-param-kept|sheepssl_policy.cpp|s/if (path\[k\] == ';' || path\[k\] == '=')/if (path[k] == 1)/
switch-pref-before-env|sheepssl_policy.cpp|s/if (e == Choice::on || e == Choice::off) {/if (false \&\& (e == Choice::on || e == Choice::off)) {/
switch-env-auto-defers-to-pref|sheepssl_policy.cpp|s/} else if (e == Choice::auto_) {/} else if (e == Choice::auto_ \&\& p != Choice::on \&\& p != Choice::off) {/
switch-auto-misreads-default|sheepssl_policy.cpp|s/requested = product_default;/requested = !product_default;/
switch-default-beats-pref|sheepssl_policy.cpp|s/requested = p == Choice::on;/requested = product_default;/
switch-bool-alias-dropped|sheepssl_policy.cpp|s/ || s == "true"//
retry-bad-host|sheepssl_policy.cpp|s/if (error == "io:bad-host") return false;//
anchors-not-checked|sheepssl_policy.cpp|s/if (!anchors_loaded) return addr_be;/if (false \&\& !anchors_loaded) return addr_be;/
non-localhost-remapped|sheepssl_policy.cpp|s/if (!test_anchor_scope(qname)) return addr_be;/if (false \&\& !test_anchor_scope(qname)) return addr_be;/
non-loopback-remapped|sheepssl_policy.cpp|s/if (addr_be != htonl(0x7f000001u)) return addr_be;/if (false \&\& addr_be != htonl(0x7f000001u)) return addr_be;/
css-off-switch-ignored|sheepssl_css.cpp|s/return c != Choice::off;/return c != Choice::off || true;/
css-escape-short-form|sheepssl_css.cpp|s/"\\\\%06X"/"\\\\%X"/
css-no-space-after-escape|sheepssl_css.cpp|s/is_css_ws(static_cast<unsigned char>(body\[next\]))) out += ' ';/is_css_ws(static_cast<unsigned char>(body[next]))) out += "";/
css-space-not-only-for-whitespace|sheepssl_css.cpp|s/if (next < body.size() \&\& is_css_ws(/if (next < body.size() || is_css_ws(/
css-escaping-backslash-doubled|sheepssl_css.cpp|s/^        pending_bs = false;$/        if (pending_bs) { out += '\\\\'; } pending_bs = false;/
css-backslash-pairs-ignored|sheepssl_css.cpp|s/            if (pending_bs) {/            if (false) {/
css-invalid-undeclared-rewritten|sheepssl_css.cpp|s/if (c.invalid \&\& !d.declared) {/if (false) {/
css-bom-kept|sheepssl_css.cpp|s/size_t i = d.bom ? 3 : 0;/size_t i = 0;/
css-cp1252-c1-table-ignored|sheepssl_css.cpp|s/cp = b >= 0xA0 ? b : kCp1252\[b - 0x80\];/cp = b >= 0xA0 ? b : kCp1252[0];/
css-utf8-overlong-accepted|sheepssl_css.cpp|s/if (b == 0xE0) lo = 0xA0;//
css-utf8-truncation-swallows-next|sheepssl_css.cpp|s/if (c < lo || c > hi) return {0xFFFD, j, true};/if (c < lo || c > hi) return {0xFFFD, j + 1, true};/
css-ascii-rewritten|sheepssl_css.cpp|s/if (!high \&\& !d.bom) return false;/if (false) return false;/
css-content-type-charset-ignored|sheepssl_css.cpp|s/const std::string cs = charset_param(content_type);/const std::string cs = charset_param(content_type).substr(0, 0);/
css-at-charset-ignored|sheepssl_css.cpp|s/if (body.compare(0, sizeof kAt - 1, kAt) == 0) {/if (false) {/
css-unknown-label-as-utf8|sheepssl_css.cpp|s/    return CssCharset::unsupported;$/    return CssCharset::utf8;/
css-output-uncapped|sheepssl_css.cpp|s/if (out.size() > kCssOutMax) {/if (out.size() > 100 * kCssOutMax) {/
css-any-type-rewritten|sheepssl_css.cpp|s/media_type(ct.front()) == "text\/css"/media_type(ct.front()) != "x"/
css-any-status-rewritten|sheepssl_css.cpp|s/return status == 200 \&\& ct.size() == 1/return status > 0 \&\& ct.size() == 1/
css-body-max-unbounded|sheepssl_css.cpp|s/size_t body_max() const override { return kCssBodyMax; }/size_t body_max() const override { return 100 * kCssBodyMax; }/
css-request-hook-bypassed|sheepssl_css.cpp|s/        return css_request_head(head, stripped);/        (void)stripped; return head;/
css-rewrite-detail-dropped|sheepssl_css.cpp|s/fmt("escaped=%zu replaced=%zu", st.escaped, st.replaced)/fmt("escaped=%zu", st.escaped)/
css-compressed-rewritten|sheepssl_http.cpp|s/else if (coded) skip = "compressed";/else if (coded \&\& false) skip = "compressed";/
css-range-rewritten|sheepssl_http.cpp|s/else if (!values_of(head_, "content-range").empty()) skip = "range";//
css-length-cap-ignored|sheepssl_http.cpp|s/else if (framing_ == "length" \&\& left_ > owner->body_max()) skip = "too-large";//
css-held-cap-ignored|sheepssl_http.cpp|s/if (held_ \&\& raw_.size() > held_->body_max()) abandon_held(out, events, "too-large");//g
css-chunk-cap-ignored|sheepssl_http.cpp|s/if (held_ \&\& (body_.size() > held_->body_max() || raw_.size() > 2 \* held_->body_max()))/if (false)/
css-length-not-updated|sheepssl_http.cpp|s/h += "Content-Length: " + std::to_string(rw.body.size())/h += "Content-Length: " + std::to_string(b.size())/
css-transfer-encoding-kept|sheepssl_http.cpp|s/return n == "content-length" || n == "transfer-encoding" || n == "trailer";/return n == "content-length" || n == "trailer";/
css-head-response-has-body|sheepssl_http.cpp|s/const bool no_body = was_head || /const bool no_body = (was_head \&\& false) || /
css-te-and-length-accepted|sheepssl_http.cpp|s/        if (has_cl) return give_up(out);//
css-interim-pops-request|sheepssl_http.cpp|s/if (status >= 100 \&\& status < 200) {/if (status == 99) {/
css-chunk-ext-misread|sheepssl_http.cpp|s/trim(l.substr(0, l.find(';')))/trim(l)/
css-unsolicited-interpreted|sheepssl_http.cpp|s/if (pending_.empty()) return give_up(out);/if (pending_.empty()) pending_.push_back(Request());/
css-pending-unbounded|sheepssl_http.cpp|s/if (pending_.size() > kPendingMax) lost_ = true;//
css-close-body-not-finished|sheepssl_http.cpp|s/        end_response(out, events); \/\/ EOF is this body's end/        abandon_held(out, events, "incomplete");/
http-first-owner-not-final|sheepssl_http.cpp|s/if (t->wants(req_, status, head_)) { owner = t; break; }/if (t->wants(req_, status, head_)) { owner = t; }/
http-set-header-not-replaced|sheepssl_http.cpp|s/if (!replaced) h += line + "\\r\\n";/h += line + "\\r\\n";/
http-set-header-dup-kept|sheepssl_http.cpp|s/if (!used\[k\]) h += trim(rw.set_headers\[k\].first)/h += trim(rw.set_headers[k].first)/
http-set-header-not-appended|sheepssl_http.cpp|s/if (!used\[k\] \&\& !is_framing_field(/if (used[k] \&\& !is_framing_field(/
http-set-header-framing-accepted|sheepssl_http.cpp|s/!is_framing_field(norm_name(rw.set_headers\[k\].first))/!is_framing_field("x")/
http-set-header-name-untrimmed|sheepssl_http.cpp|s/std::string norm_name(const std::string \&n) { return lower_c(trim(n)); }/std::string norm_name(const std::string \&n) { return lower_c(n); }/
http-request-chain-skipped|sheepssl_http.cpp|s/        sent = t->request_head(sent, r);/        (void)t;/
http-request-flags-lost|sheepssl_http.cpp|s/if (on_request(sent)) pending_.back().flags = flags;/on_request(sent);/
http-url-origin-unvalidated|sheepssl_http.cpp|s/if (host_name_ok(upstream_host) \&\& /if (/
http-url-default-port-shown|sheepssl_http.cpp|s/(upstream_port == 443 ? "" : /(upstream_port == 1 ? "" : /
http-url-authority-kept|sheepssl_http.cpp|s/return t\[slash\] == '\/' ? t.substr(slash) : "\/" + t.substr(slash);/return t;/
http-url-scheme-unchecked|sheepssl_http.cpp|s/if (!std::isalpha(static_cast<unsigned char>(t\[k\]))) return {};/(void)k;/
http-url-empty-scheme-accepted|sheepssl_http.cpp|s/if (s == std::string::npos || s == 0) return {};/if (s == std::string::npos) return {};/
http-pending-after-lost|sheepssl_http.cpp|s/    if (lost_ || state_ == State::passthrough) {/    if (false) {/
http-pending-after-passthrough|sheepssl_http.cpp|s/    if (lost_ || state_ == State::passthrough) {/    if (lost_) {/
http-drop-headers-ignored|sheepssl_http.cpp|s/dropped |= norm_name(d) == n;/(void)d;/
http-bad-header-accepted|sheepssl_http.cpp|s/if (ok \&\& !set_headers_safe(rw)) {/if (false \&\& !set_headers_safe(rw)) {/
http-bad-header-nul-allowed|sheepssl_http.cpp|s/std::string("\\r\\n\\0", 3)/std::string("\\r\\n", 2)/
http-request-events-lost|sheepssl_http.cpp|s/for (size_t k = flags.size(); k < r.flags.size(); ++k)/for (size_t k = r.flags.size(); k < r.flags.size(); ++k)/
http-finish-head-skipped|sheepssl_http.cpp|s/if (ok) held_->finish_head(held_head_, rw);//
http-finish-head-after-checks|sheepssl_http.cpp|s/if (ok) held_->finish_head(held_head_, rw);//; s/        if (ok) {$/        if (ok) { held_->finish_head(held_head_, rw);/
http-budget-not-checked|sheepssl_http.cpp|s/if (held_ \&\& over_budget_) abandon_held(out, events, "budget");/if (false) abandon_held(out, events, "budget");/
http-budget-take-unbounded|sheepssl_http.cpp|s/if (n > max_ || cur > max_ - n) return false;/if (false) return false;/
http-budget-never-given-back|sheepssl_http.cpp|s/if (budget_ \&\& charged_) budget_->give(charged_);/if (false) budget_->give(charged_);/
http-budget-kept-on-passthrough|sheepssl_http.cpp|s/release(); \/\/ passthrough: nothing is held from now on//
http-budget-kept-on-abandon|sheepssl_http.cpp|s/release(); \/\/ abandoned: relayed as it stood//
http-budget-kept-on-end|sheepssl_http.cpp|s/release(); \/\/ ended: rewritten or relayed//
http-budget-kept-on-destroy|sheepssl_http.cpp|s/ResponseStream::~ResponseStream() { release(); }/ResponseStream::~ResponseStream() {}/
http-budget-chunk-body-free|sheepssl_http.cpp|s/if (!charge(take)) over_budget_ = true;/(void)take;/
http-out-max-ignored|sheepssl_http.cpp|s/if (ok \&\& rw.body.size() > held_->out_max()) {/if (false) {/
css-request-strip-any-path|sheepssl_css.cpp|s/if (path.size() < 4 || path.compare(path.size() - 4, 4, ".css") != 0) return head;//
css-request-query-counted|sheepssl_css.cpp|s/std::string path = lower_c(target.substr(0, target.find_first_of("?#")));/std::string path = lower_c(target);/
css-request-strip-none|sheepssl_css.cpp|s/            stripped = true;/            stripped = true; out += l;/
ca-fp-tbs-uses-whole-der|sheepssl_policy.cpp|s/sha1_raw(buf + outer_hdr, tbs_total, sha1_digest);/sha1_raw(buf, n, sha1_digest);/
ca-fp-md5-uses-tbs|sheepssl_policy.cpp|s/md5_raw(buf, n, md5_digest);/md5_raw(buf + outer_hdr, tbs_total, md5_digest);/
ca-fp-outer-len-unchecked|sheepssl_policy.cpp|s/if (outer_tag != 0x30u [|][|] outer_hdr + outer_val != n) return false;/if (outer_tag != 0x30u) return false;/
ca-fp-guide-omits-der|sheepssl_policy.cpp|s/guide_page(head, ca_der)/guide_page(head)/
EOF

# HTML simplifier (#47 slice 2). Its own test binary and mutant list: the test
# object and the CSS/policy/http objects it links (built above) are reused;
# each mutant recompiles only sheepssl_html.cpp.
FIX=$HERE/fixtures/html
"$CXX" $FLAGS -I"$HERE" -c -o "$WORK/html_test.o" "$HERE/sheepssl_html_test.cpp"
build_html() { # sheepssl_html.cpp out
    "$CXX" $FLAGS -I"$HERE" -o "$2" "$1" "$WORK/html_test.o" "$WORK/html_css.o" "$WORK/html_policy.o" "$WORK/html_http.o"
}
build_html "$HERE/sheepssl_html.cpp" "$WORK/h"
"$WORK/h" "$FIX"

eval_html_mutant() { # work_dir res_prefix "name|expr"
    m=$1; res=$2; spec=$3
    name=${spec%%|*}; expr=${spec#*|}
    cp "$HERE/sheepssl_html.cpp" "$m/"
    sed -i.orig "$expr" "$m/sheepssl_html.cpp"
    if cmp -s "$m/sheepssl_html.cpp" "$m/sheepssl_html.cpp.orig"; then
        record_verdict "$res" fail "MUTANT $name: sed did not change sheepssl_html.cpp (stale mutation)"
        return
    fi
    if ! build_html "$m/sheepssl_html.cpp" "$m/h" 2>"$m/build.err"; then
        record_verdict "$res" fail "MUTANT $name: does not compile (invalid control)"
    elif "$m/h" "$FIX" >"$m/out" 2>&1; then
        record_verdict "$res" fail "MUTANT $name: SURVIVED (test passed against a broken sheepssl_html.cpp)"
    else
        record_verdict "$res" killed "MUTANT $name: killed ($(grep -c '^FAIL' "$m/out" || true) check(s) failed)"
    fi
}

run_mutant_batch html eval_html_mutant <<'EOF'
html-script-kept|s/if (name == "script") { ++st_.scripts; content_model(name, false); return; }/if (name == "script") { emit_tag(name, t); content_model(name, true); return; }/
html-script-escape-ignored|s/if (s_.compare(p, 4, "<!--") == 0) { st = ESC_DASH_DASH; p += 4; continue; }//
html-script-double-escape-ignored|s/st = DBL; p += 7;/st = ESC; p += 7;/
html-end-tag-any-suffix|s/return is_ws(c) || c == '\/' || c == '>';/return is_ws(c) || c != 0;/
html-template-kept|s/if (name == "template") { ++st_.scripts; nest(template_); return; }/if (name == "template") { ++st_.scripts; return; }/
html-noscript-as-rawtext|s/if (name == "noscript") { ++noscript_; return; }/if (name == "noscript") { ++noscript_; i_ = rawtext_end(i_, "noscript"); return; }/
html-preload-kept|s/kDropLinkRel\[\] = {"preload", /kDropLinkRel[] = {"x-preload", /
html-rel-substring|s/is_ws(static_cast<unsigned char>(rel\[p + 1 + len\])))/true)/
html-csp-kept|s/if (he == "content-security-policy" || he == "content-security-policy-report-only") return;/if (false) return;/
html-refresh-dropped|s/if (he == "content-security-policy" ||/if (he == "refresh" || he == "content-security-policy" ||/
html-on-handlers-kept|s/if (n.size() > 2 \&\& n\[0\] == 'o' \&\& n\[1\] == 'n') return true;//
html-integrity-kept|s/kDropAttrs\[\] = {"integrity", /kDropAttrs[] = {"x-integrity", /
html-attr-name-unchecked|s/return in_list(n, kDropAttrs) || !name_ok(n);/return in_list(n, kDropAttrs);/
html-custom-element-kept|s/if (!name_ok(name) || name.find('-') != std::string::npos) {/if (!name_ok(name)) {/
html-section-kept|s/"article", "section",/"article", "x-section",/
html-summary-not-bold|s/emit_tag("div", t); raw("<b>"); }/emit_tag("div", t); }/
html-mark-kept|s/emit_tag("b", t); }/emit_tag("mark", t); }/
html-time-kept|s/kInlineToSpan\[\] = {"time", /kInlineToSpan[] = {"x-time", /
html-picture-type-ignored|s/type != "image\/gif") continue;/type != "image\/gif") {}/
html-picture-untyped-any|s/} else if (r < 2) {/} else if (r < 0) {/
html-source-outside-picture|s/if (name == "source") { if (picture_) sources_.push_back(t); return; }/if (name == "source") { sources_.push_back(t); return; }/
html-srcset-width-cap-ignored|s/if (w <= max_width \&\& (!fit || w > fw)) fit = \&c;/if (!fit || w > fw) fit = \&c;/
html-srcset-widest-fallback|s/if (!small || w < sw) small = \&c;/if (!small || w > sw) small = \&c;/
html-srcset-unknown-equals-classic|s/if (r > best_rank) best_rank = r;/if (r > 0 \&\& best_rank == 0) best_rank = r;/
html-src-not-1x|s/if (!w \&\& !one) set = tsrc + " 1x, " + set;/if (!w \&\& !one \&\& tsrc.empty()) set = tsrc + " 1x, " + set;/
html-lazy-src-ignored|s/if (ls.empty() || ls.compare(0, 5, "data:") == 0) {/if (ls.empty()) {/
html-data-url-usable|s/if (u.empty() || u.compare(0, 5, "data:") == 0) return 0;/if (u.empty()) return 0;/
html-svg-image-kept|s/kModern\[\] = {"webp", "avif", "svg", /kModern[] = {"webp", "avif", "x-svg", /
html-svg-renderer-path-kept|s/if (path.find("\/svg\/") != std::string::npos) return 0;//
html-alt-text-dropped|s/put_chars(alt, 0, alt.size(), TEXT_ESC);/(void)alt;/
html-svg-title-ignored|s/svg_collect_ = true;/svg_collect_ = false;/
html-svg-breakout-ignored|s/if (integration_ == 0 \&\& (in_list(name, kBreakout) ||/if (false \&\& (in_list(name, kBreakout) ||/
html-svg-self-closing-ignored|s/t.self_closing = true;/t.self_closing = false;/
html-media-not-linked|s/if (media_src_.empty()) return;/return;/
html-media-last-source|s/if (name == "source" \&\& media_src_.empty()) media_src_/if (name == "source") media_src_/
html-media-fallback-kept|s/ || media_ > 0; }/; }/
html-latin1-wrong-name|s/out_ += kLatin1Names\[cp - 0xA0\];/out_ += kLatin1Names[0];/
html-latin-ext-a-unknown|s/if (cp >= 0x0100 \&\& cp <= 0x017F \&\& kLatinExtA/if (cp == 0x0100 \&\& kLatinExtA/
html-macroman-fallback-ignored|s/if (const char \*f = latin1_fallback(cp)) {/if (const char *f = cp > 0x10FFFF ? latin1_fallback(cp) : nullptr) {/
html-macroman-half-wrong|s/case 0xBD: return "1\/2";/case 0xBD: return "?";/
html-macroman-currency-missing|s/    case 0xA4: return "(currency)";//
html-macroman-thorn-missing|s/    case 0xFE: return "th";//
html-fraction-no-space|s/if (cp >= 0xBC \&\& cp <= 0xBE \&\& !out_.empty() \&\& is_digit(out_.back())) out_ += ' ';//
html-fraction-space-always|s/ \&\& !out_.empty() \&\& is_digit(out_.back())) out_ += ' ';/) out_ += ' ';/
html-macroman-named-ref-kept|s/if ((ctx == URL_ATTR || latin1_fallback(0xA0 + i)) \&\& name == kLatin1Names\[i\]) {/if (false) {/
html-soft-hyphen-kept|s/if (cp == 0xAD) return; \/\/ soft hyphen: invisible//
html-smart-quote-unmapped|s/case 0x02BC: return "'";/case 0x02BC: return nullptr;/
html-unknown-not-collapsed|s/if (!unknown_run_) out_ += "\[?\]";/out_ += "[?]";/
html-zero-width-splits-run|s/++st_.ascii_fallbacks;/++st_.ascii_fallbacks; unknown_run_ = false;/
html-cp1252-c1-table-ignored|s/cp = c >= 0xA0 ? c : kCp1252\[c - 0x80\];/cp = c;/
html-numeric-c1-not-cp1252|s/if (v >= 0x80 \&\& v <= 0x9F) v = kCp1252\[v - 0x80\];//
html-named-refs-ignored|s/if (name == r.name) {/if (false) {/
html-apos-kept|s/if (r.cp == 0x27) raw("\&#39;");/if (r.cp == 0x27) raw("\&apos;");/
html-bare-amp-kept|s/^                out_ += "\&amp;";$/                out_ += '\&';/
html-attr-quote-unescaped|s/if (is_attr_ctx(ctx) \&\& c == '"') out_ += "\&quot;";/if (false) out_ += "\&quot;";/
html-attr-nul-dropped|s/if (ctx == ATTR \&\& !unknown_run_) out_ += "\[?\]";//
html-lone-lt-raw|s/raw("\&lt;");/raw("<");/
html-duplicate-attr-kept|s/\&\& !t.find(a.name.c_str())) t.attrs.push_back(a);/) t.attrs.push_back(a);/
html-comment-kept|s/if (!dropping() \&\& s_.compare(i_, end - i_, kMarker) == 0) raw(kMarker);/if (!dropping()) raw(s_.substr(i_, end - i_));/
html-doctype-kept|s/if (!dropping()) raw(kDoctype);/if (!dropping()) raw(std::string(kDoctype, 15) + ">");/
html-meta-charset-kept|s/if (t.find("charset") || he == "content-type") { raw(kMetaCharset); return; }/if (false) { raw(kMetaCharset); return; }/
html-content-type-wrong|s/out_content_type = "text\/html; charset=iso-8859-1";/out_content_type = "text\/html";/
html-style-not-escaped|s/if (css_escape_body(u8, "text\/css; charset=utf-8", esc, cst, why)) u8.swap(esc);/if (css_escape_body(u8, "text\/css; charset=utf-8", esc, cst, why) \&\& false) u8.swap(esc);/
html-rcdata-not-escaped|s/if (keep) put_chars(s_, i_, e, TEXT_ESC);/if (keep) put_chars(s_, i_, e, TEXT);/
html-rawtext-left-open|s/if (keep \&\& e == n_) raw("<\/" + name + ">");//
html-banner-option-ignored|s/return opts_.banner \&\& !banner_done_ \&\& !frameset_;/return !banner_done_ \&\& !frameset_;/
html-banner-link-always|s/if (!opts_.original_url.empty()) {/if (true) {/
html-banner-not-after-body|s/if (name == "body" \&\& banner_wanted()) {/if (false) {/
html-banner-in-frameset|s/if (name == "frameset") frameset_ = true;//
html-input-cap-ignored|s/if (body.size() > kHtmlBodyMax) { why = "too-large"; return false; }//
html-output-cap-ignored|s/out_.size() > kHtmlOutMax/out_.size() > 100 * kHtmlOutMax/g
html-nesting-uncapped|s/if (++depth > kHtmlNestMax) {/if (++depth > 100000) {/
html-unknown-label-as-utf8|s/^    return HtmlCharset::unsupported;$/    return HtmlCharset::utf8;/
html-utf16-bom-accepted|s/"\\xFE\\xFF") == 0 ||/"\\xFE\\xFF") == 9 ||/; s/"\\xFF\\xFE") == 0) {/"\\xFF\\xFE") == 9) {/
html-bom-ignored|s/{ bom = true; return HtmlCharset::utf8; }/{ bom = true; }/
html-label-ignored|s/if (!trim(charset_label).empty()) {/if (false) {/
html-meta-prescan-ignored|s/const std::string meta = lower_ascii(prescan_charset(body));/const std::string meta = lower_ascii(prescan_charset(body).substr(0, 0));/
html-sniff-always-utf8|s/return valid_utf8(body) ? HtmlCharset::utf8 : HtmlCharset::windows1252;/return valid_utf8(body) ? HtmlCharset::utf8 : HtmlCharset::utf8;/
html-attr-cap-ignored|s/if (t.attrs.size() < kHtmlAttrMax \&\& !t.find(a.name.c_str()))/if (!t.find(a.name.c_str()))/
html-iframe-content-kept|s/} else if (name == "iframe" || name == "noembed" || name == "noframes") {/} else if (name == "x-iframe") {/
html-noscript-iframe-kept|s/if (name == "iframe" \&\& noscript_ > 0) { content_model(name, false); return; }//
html-integration-no-content-model|s/if (html_ns \&\& name != "svg" \&\& name != "math") content_model(name, false);/if (html_ns \&\& name != "svg" \&\& name != "math") {}/
html-picture-not-ended-by-tag|s/if (picture_ \&\& name != "source" \&\& name != "img") { picture_ = false; sources_.clear(); }//
html-picture-not-ended-by-img|s/^        picture_ = false; \/\/ one <img> per <picture>.*$//
html-rule-refs-not-decoded|s/if (c > 0 \&\& c < 0x80) {/if (false \&\& c > 0) {/
html-out-cap-checked-late|s/if (out_.size() > kHtmlOutMax) { cap_check(); return; } \/\/ per byte: bounded growth//
html-raw-crosses-cap|s/if (out_.size() + m.size() > kHtmlOutMax) {/if (out_.size() > 100 * kHtmlOutMax + m.size()) {/
html-rule-ref-search-unbounded|s/j < v.size() \&\& j <= k + kRefMax; ++j/j < v.size() \&\& kRefMax > 0; ++j/
html-rule-ref-digits-lax|s/^                            else c = -1;$/                            else c = c + 0;/
html-noscript-not-reset-at-body|s/if (name == "body") noscript_ = 0;//
html-convertible-ignored|s/if (rank == 0 \&\& opts_.images_convertible) convertible_image/if (false) convertible_image/
html-convertible-always|s/if (rank == 0 \&\& opts_.images_convertible) convertible_image/if (rank == 0) convertible_image/
html-convertible-beats-classic|s/if (rank == 0 \&\& opts_.images_convertible) convertible_image/if (opts_.images_convertible) convertible_image/
html-convertible-known-ext-ignored|s/if (in_list(ext, kKnown)) return false;/(void)kKnown;/
html-convertible-query-ignored|s/(v == "webp" || v == "avif")) return true;/(v == "webp" || v == "avif")) return false;/
html-convertible-query-substring|s/            if ((k == "fm" || k == "format" || k == "f") \&\& (v == "webp" || v == "avif")) return true;/            (void)k; (void)v; if (kv.find("webp") != std::string::npos || kv.find("avif") != std::string::npos) return true;/
html-convertible-query-first-only|s/        p = e + 1; \/\/ next query parameter/        p = query.size() + 1;/
html-convertible-svg-path|s/    if (path.find("\/svg\/") != std::string::npos) return false;//
html-convertible-srcset-before-src|s/std::string u = widths ? html_pick_convertible/std::string u = widths || true ? html_pick_convertible/
html-convertible-amp-not-separator|s/        if (kv.compare(0, 4, "amp;") == 0) kv.erase(0, 4);//
html-convertible-xset-ignored|s/if (u.empty() \&\& !widths) u = html_pick_convertible/if (u.empty() \&\& false \&\& !widths) u = html_pick_convertible/
html-convertible-src-ignored|s/if (u.empty() \&\& html_image_convertible(trim(src))) u = trim(src);/(void)src;/
html-convertible-sources-ignored|s/            u = html_pick_convertible(ss, opts_.max_image_width, typed);/            (void)ss;/
html-convertible-source-type-ignored|s/if (!typed \&\& !type.empty()) continue;//
html-convertible-any-format-ignored|s/!(any_format \&\& html_image_rank(c.url) > 0)/!(any_format \&\& false)/
html-convertible-width-cap-ignored|s/if (w <= max_width \&\& (!best || w > best_w))/if (!best || w > best_w)/
html-convertible-widest|s/if (!narrow || w < narrow_w)/if (!narrow || w > narrow_w)/
html-url-attrs-use-text-writer|s/if (ctx == URL_ATTR) {/if (ctx == URL_ATTR \&\& false) {/
html-url-latin1-entity-kept|s/if ((ctx == URL_ATTR [|][|] latin1_fallback(0xA0 + i))/if (latin1_fallback(0xA0 + i)/
html-url-action-ignored|s/"action", /"x-action", /
html-url-background-ignored|s/"background", /"x-background", /
html-url-longdesc-ignored|s/"longdesc", /"x-longdesc", /
html-url-usemap-ignored|s/"usemap", /"x-usemap", /
html-url-img-src-uses-attr|s/        put_url_attr_value(url);/        put_attr_value(url);/
html-url-media-href-uses-attr|s/        put_url_attr_value(media_src_);/        put_attr_value(media_src_);/
html-url-attrs-uses-attr|s/if (in_list(a.name, kUrlAttrs)) put_url_attr_value(a.value);/if (false \&\& in_list(a.name, kUrlAttrs)) put_url_attr_value(a.value);/g
EOF

# The simplifier as a bridge transform (#47 slice 3). Its own test binary and
# mutant list; each mutant recompiles only sheepssl_simplify.cpp.
"$CXX" $FLAGS -I"$HERE" -c -o "$WORK/simp_test.o" "$HERE/sheepssl_simplify_test.cpp"
"$CXX" $FLAGS -I"$HERE" -c -o "$WORK/simp_html.o" "$HERE/sheepssl_html.cpp"
"$CXX" $FLAGS -I"$HERE" -c -o "$WORK/simp_image.o" "$HERE/sheepssl_image.cpp"
build_simp() { # sheepssl_simplify.cpp out
    "$CXX" $FLAGS -I"$HERE" -o "$2" "$1" "$WORK/simp_test.o" "$WORK/simp_html.o" "$WORK/html_css.o" \
        "$WORK/html_policy.o" "$WORK/html_http.o" "$WORK/simp_image.o" $IMG_LIBS
}
build_simp "$HERE/sheepssl_simplify.cpp" "$WORK/s"
"$WORK/s"

eval_simp_mutant() { # work_dir res_prefix "name|expr"
    m=$1; res=$2; spec=$3
    name=${spec%%|*}; expr=${spec#*|}
    cp "$HERE/sheepssl_simplify.cpp" "$m/"
    sed -i.orig "$expr" "$m/sheepssl_simplify.cpp"
    if cmp -s "$m/sheepssl_simplify.cpp" "$m/sheepssl_simplify.cpp.orig"; then
        record_verdict "$res" fail "MUTANT $name: sed did not change sheepssl_simplify.cpp (stale mutation)"
        return
    fi
    if ! build_simp "$m/sheepssl_simplify.cpp" "$m/s" 2>"$m/build.err"; then
        record_verdict "$res" fail "MUTANT $name: does not compile (invalid control)"
    elif "$m/s" >"$m/out" 2>&1; then
        record_verdict "$res" fail "MUTANT $name: SURVIVED (test passed against a broken sheepssl_simplify.cpp)"
    else
        record_verdict "$res" killed "MUTANT $name: killed ($(grep -c '^FAIL' "$m/out" || true) check(s) failed)"
    fi
}

run_mutant_batch simp eval_simp_mutant <<'EOF'
simplify-env-not-first|s/    if (e == Choice::on || e == Choice::off) {/    if (false) {/
simplify-env-auto-reads-pref|s/    } else if (e == Choice::auto_) {/    } else if (false) {/
simplify-env-auto-unmarked|s/        d.source = "default(auto)";/        d.source = "default";/
simplify-pref-ignored|s/    } else if (p == Choice::on || p == Choice::off) {/    } else if (false) {/
simplify-pref-before-env|s/    if (e == Choice::on || e == Choice::off) {/    if ((e == Choice::on || e == Choice::off) \&\& p != Choice::on \&\& p != Choice::off) {/
simplify-default-forced-on|s/^        d.on = product_default;$/        d.on = product_default || true;/
simplify-default-forced-off|s/^        d.on = product_default;$/        d.on = product_default \&\& false;/
simplify-env-refusal-unmarked|s/d.env_refused = e == Choice::invalid;/d.env_refused = false;/
simplify-pref-refusal-unmarked|s/d.pref_refused = p == Choice::invalid;/d.pref_refused = false;/
simplify-witness-source-dropped|s/+ " source=" + d.source;/+ " source=default";/
simplify-witness-refusal-dropped|s/if (d.pref_refused) s += " pref=refused";//
marker-always-question|s/(url.find('?') == std::string::npos ? "?" : "\&")/("?")/
marker-link-on-empty-url|s/if (url.empty()) return {};//
marker-not-stripped|s/if (strip_original_marker(target)) {/if (false) {/
marker-strip-suffix-lax|s/if (ends_with(target, "\&" + m)) {/if (ends_with(target, m)) {/
marker-strip-whole-query-lax|s/if (target.size() == q + 1 + m.size() \&\& ends_with(target, m)) {/if (ends_with(target, m)) {/
marker-flag-not-set|s/if (original) req.flags.push_back(kOriginalFlag);/(void)original; (void)req;/
marker-flag-ignored|s/if (req.head() || req.has_flag(kOriginalFlag)) return false;/if (req.head()) return false;/
accept-encoding-kept|s/if (!folded \&\& field_name(l) == "accept-encoding") {/if (false) {/
accept-encoding-fold-kept|s/if (folded \&\& dropping) continue;//
html-head-request-simplified|s/if (req.head() || req.has_flag(kOriginalFlag)) return false;/if (req.has_flag(kOriginalFlag)) return false;/
html-any-status|s/return status == 200 \&\& ct.size() == 1/return status > 0 \&\& ct.size() == 1/
html-any-type|s/media_type(ct.front()) == "text\/html"/media_type(ct.front()) != "x"/
html-two-types-owned|s/status == 200 \&\& ct.size() == 1 \&\&/status == 200 \&\& !ct.empty() \&\&/
html-body-max-unbounded|s/size_t body_max() const override { return kHtmlBodyMax; }/size_t body_max() const override { return 100 * kHtmlBodyMax; }/
html-banner-off|s/opts.banner = true;/opts.banner = false;/
html-link-without-marker|s/opts.original_url = original_view_url(req.url);/opts.original_url = req.url;/
html-charset-label-ignored|s/simplify_html(body, charset_param(content_type), /simplify_html(body, std::string(content_type, 0, 0), /
html-content-type-not-set|s/rw.set_headers.push_back({"Content-Type", ct});//
html-cache-control-kept|s/rw.set_headers.push_back({"Cache-Control", simplified_cache_control(received_head)});/do { (void)received_head; (void)rw; } while (false);/
cache-no-store-dropped|s/        out.push_back(d);/        if (directive_name(d) != "no-store") out.push_back(d);/
cache-private-dropped|s/        out.push_back(d);/        if (directive_name(d) != "private") out.push_back(d);/
cache-no-cache-not-added|s/if (!plain_no_cache) out.insert/if (!plain_no_cache \&\& false) out.insert/
cache-qualified-no-cache-counts|s/plain_no_cache |= lower_c(d) == "no-cache";/plain_no_cache |= directive_name(d) == "no-cache";/
cache-plain-no-cache-from-sent|s/for (auto \&d : out) plain_no_cache/for (auto \&d : cc) plain_no_cache/
cache-pragma-ignored|s/if (pragma_no_store \&\& !has("no-store"))/if (false \&\& pragma_no_store \&\& !has("no-store"))/
cache-duplicates-kept|s/        if (seen) continue;/        if (seen \&\& false) continue;/
html-validators-kept|s/for (const char \*h : kHtmlDropHeaders) rw.drop_headers.push_back(h);/(void)kHtmlDropHeaders;/
html-etag-kept|s/= {"ETag", /= {"X-ETag", /
html-expires-kept|s/rw.set_headers.push_back({"Expires", kHtmlExpires});//
html-detail-dropped|s/rw.detail = fmt(/rw.detail = std::string(); (void)fmt(/
transforms-css-always|s/if (css_on) ts.push_back/if (css_on || true) ts.push_back/
transforms-html-always|s/if (html_on) ts.push_back/if (html_on || true) ts.push_back/
transforms-html-needs-css|s/if (html_on) ts.push_back/if (html_on \&\& css_on) ts.push_back/
transforms-html-first|s/if (html_on) ts.push_back(\&html_simplify_transform());/if (html_on) ts.insert(ts.begin(), \&html_simplify_transform());/
EOF

# WebP/AVIF conversion (#47 slice 5). Its own test binary; each mutant
# recompiles only the mutated file (sheepssl_image.cpp, or
# sheepssl_simplify.cpp for the wiring). Two mutant lists: the pure
# container/size/gate logic everywhere; the ImageIO path and the wiring (which
# exists only where ImageIO decodes both formats) on macOS only.
IFIX=$HERE/fixtures/image
"$CXX" $FLAGS -pthread -I"$HERE" -c -o "$WORK/img_test.o" "$HERE/sheepssl_image_test.cpp"
"$CXX" $FLAGS -I"$HERE" -c -o "$WORK/img_simp.o" "$HERE/sheepssl_simplify.cpp"
build_img() { # sheepssl_image.cpp sheepssl_simplify.o out
    "$CXX" $FLAGS -I"$HERE" -o "$3" "$1" "$2" "$WORK/img_test.o" "$WORK/simp_html.o" "$WORK/html_css.o" \
        "$WORK/html_policy.o" "$WORK/html_http.o" $IMG_LIBS
}
build_img "$HERE/sheepssl_image.cpp" "$WORK/img_simp.o" "$WORK/i"
"$WORK/i" "$IFIX"
if [ "$IMAGEIO" = 1 ]; then
    # The variant Linux CI builds (no ImageIO), on a Mac: nothing registered,
    # images_convertible false, the pure checks still pass.
    "$CXX" $FLAGS -pthread -DSHEEPSSL_NO_IMAGEIO -I"$HERE" -o "$WORK/i-noimageio" "$HERE/sheepssl_image_test.cpp" \
        "$HERE/sheepssl_image.cpp" "$HERE/sheepssl_simplify.cpp" "$WORK/simp_html.o" "$WORK/html_css.o" \
        "$WORK/html_policy.o" "$WORK/html_http.o"
    "$WORK/i-noimageio" "$IFIX"
fi

eval_img_mutant() { # work_dir res_prefix "name|file|expr"
    m=$1; res=$2; spec=$3
    name=${spec%%|*}; rest=${spec#*|}
    file=${rest%%|*}; expr=${rest#*|}
    cp "$HERE/$file" "$m/"
    sed -i.orig "$expr" "$m/$file"
    if cmp -s "$m/$file" "$m/$file.orig"; then
        record_verdict "$res" fail "MUTANT $name: sed did not change $file (stale mutation)"
        return
    fi
    img_src="$HERE/sheepssl_image.cpp"
    simp_obj="$WORK/img_simp.o"
    built=1
    if [ "$file" = sheepssl_image.cpp ]; then
        img_src="$m/$file"
    elif "$CXX" $FLAGS -I"$HERE" -c -o "$m/simp.o" "$m/$file" 2>"$m/build.err"; then
        simp_obj="$m/simp.o"
    else
        built=0
    fi
    if [ "$built" = 0 ] || ! build_img "$img_src" "$simp_obj" "$m/i" 2>>"$m/build.err"; then
        record_verdict "$res" fail "MUTANT $name: does not compile (invalid control)"
    elif "$m/i" "$IFIX" >"$m/out" 2>&1; then
        record_verdict "$res" fail "MUTANT $name: SURVIVED (test passed against a broken $file)"
    else
        record_verdict "$res" killed "MUTANT $name: killed ($(grep -c '^FAIL' "$m/out" || true) check(s) failed)"
    fi
}

IMG_BATCH=0
img_mutants() { # reads name|file|expr lines on stdin
    IMG_BATCH=$((IMG_BATCH + 1))
    run_mutant_batch "img-$IMG_BATCH" eval_img_mutant
}

img_mutants <<'EOF'
img-webp-riff-size-ignored|sheepssl_image.cpp|s/    if (riff_end > b.size()) {/    if (false) {/
img-webp-first-chunk-any|sheepssl_image.cpp|s/if (first \&\& tag != "VP8 "/if (first \&\& false \&\& tag != "VP8 "/
img-webp-chunk-overrun|sheepssl_image.cpp|s/        if (end > riff_end) {/        if (end > riff_end + 1000000) {/
img-webp-padding-ignored|sheepssl_image.cpp|s/ + size + (size \& 1);/ + size;/
img-webp-partial-chunk-header|sheepssl_image.cpp|s/if (riff_end - p < 8) {/if (riff_end < p) {/
img-avif-brand-ignored|sheepssl_image.cpp|s/            if (!brand) {/            if (!brand \&\& false) {/
img-avif-minor-version-brand|sheepssl_image.cpp|s/if (q == p + header + 4) continue;//
img-avif-box-overrun|sheepssl_image.cpp|s/        if (size > b.size() - p) {/        if (false) {/
img-avif-largesize-ignored|sheepssl_image.cpp|s/size = be(b, p + 8, 8);/size = 16;/
img-avif-no-image-box-ok|sheepssl_image.cpp|s/    if (!image_box) {/    if (!image_box \&\& false) {/
img-avif-ftyp-anywhere|sheepssl_image.cpp|s/if (type != "ftyp" || size < header + 8) {/if (size < header + 8) {/
img-side-cap-ignored|sheepssl_image.cpp|s/if (w > kImageSideMax || h > kImageSideMax) {/if (false) {/
img-pixel-cap-ignored|sheepssl_image.cpp|s/    if (w \* h > kImagePixelsMax) {/    if (false) {/
img-width-cap-ignored|sheepssl_image.cpp|s/    if (sw > max_width) {/    if (false) {/
img-out-pixels-ignored|sheepssl_image.cpp|s/if (sw \* sh > double(kImageOutPixelsMax)) {/if (false) {/
img-out-pixels-row-kept|sheepssl_image.cpp|s/ \&\& th > 1) --th;/ \&\& false) --th;/
img-charge-input-free|sheepssl_image.cpp|s/return size_t(w \* h \* 5 + /return size_t(0 * w * h + /
img-charge-four-bytes|sheepssl_image.cpp|s/return size_t(w \* h \* 5 + /return size_t(w * h * 4 + /
img-hold-not-released|sheepssl_image.cpp|s/    if (g_ \&\& ok_) g_->release(n_);/    if (g_ \&\& ok_ \&\& false) g_->release(n_);/
img-hold-releases-unheld|sheepssl_image.cpp|s/    if (g_ \&\& ok_) g_->release(n_);/    if (g_) g_->release(n_);/
img-gate-oversize-waits|sheepssl_image.cpp|s/    if (n > max_) return false;//
img-gate-no-wait|sheepssl_image.cpp|s/std::chrono::milliseconds(wait_ms)/std::chrono::milliseconds(wait_ms * 0)/
img-gate-no-notify|sheepssl_image.cpp|s/    cv_.notify_all();//
img-gate-release-wraps|sheepssl_image.cpp|s/used_ = n > used_ ? 0 : used_ - n;/used_ -= n;/
img-format-avif-unknown|sheepssl_image.cpp|s/if (media == "image\/avif") return ImageFormat::avif;//
EOF
if [ "$IMAGEIO" = 1 ]; then
    img_mutants <<'EOF'
img-type-sniff-ignored|sheepssl_image.cpp|s/if (!type || !CFEqual(type, uti_of(f))) {/if (!type) {/
img-container-skipped|sheepssl_image.cpp|s/    if (!image_container_ok(body, f, why)) return false;//
img-size-refusal-ignored|sheepssl_image.cpp|s/if (!image_target_size(uint64_t(w), uint64_t(h), max_width, tw, th, why)) return false;/image_target_size(uint64_t(w), uint64_t(h), max_width, tw, th, why); why.clear();/
img-body-cap-ignored|sheepssl_image.cpp|s/    if (body.size() > kImageBodyMax) {/    if (false) {/
img-gate-skipped|sheepssl_image.cpp|s/    if (!hold.held()) {/    if (false) {/
img-alpha-scan-ignored|sheepssl_image.cpp|s/alpha |= a != 0xFF;/alpha |= false;/
img-blank-frame-kept|sheepssl_image.cpp|s/    if (!visible) {/    if (!visible \&\& false) {/
img-png-not-matted|sheepssl_image.cpp|s/d\[k\] = uint8_t(std::min(255, s\[k\] + 255 - s\[3\]));/d[k] = s[k];/
img-alpha-flag-trusted|sheepssl_image.cpp|s/    bool alpha = false;/    bool alpha = true;/
img-orientation-ignored|sheepssl_image.cpp|s/if (orient >= 5 \&\& orient <= 8) std::swap(w, h);//
img-thumbnail-untransformed|sheepssl_image.cpp|s/const void \*tv\[\] = {kCFBooleanTrue, max_n.ref, kCFBooleanTrue,/const void *tv[] = {kCFBooleanTrue, max_n.ref, kCFBooleanFalse,/
img-frames-not-counted|sheepssl_image.cpp|s/out.frames = CGImageSourceGetCount(src.ref);/out.frames = 1;/
img-type-swapped|sheepssl_image.cpp|s/out.content_type = alpha ? "image\/png" : "image\/jpeg";/out.content_type = alpha ? "image\/jpeg" : "image\/png";/
img-accept-ranges-kept|sheepssl_image.cpp|s/^\( *\)"Accept-Ranges"};$/\1"X-Accept-Ranges"};/
img-etag-kept|sheepssl_image.cpp|s/kImageDropHeaders\[6\] = {"ETag",/kImageDropHeaders[6] = {"X-ETag",/
img-content-type-not-set|sheepssl_image.cpp|s/rw.set_headers.push_back({"Content-Type", c.content_type});//
img-width-not-800|sheepssl_image.cpp|s/image_convert(body, f, kHtmlImageWidthMax, /image_convert(body, f, 4 * kHtmlImageWidthMax, /
img-wants-head|sheepssl_image.cpp|s/if (req.head() || req.has_flag(kOriginalFlag) || status != 200) return false;/if (req.has_flag(kOriginalFlag) || status != 200) return false;/
img-wants-original|sheepssl_image.cpp|s/if (req.head() || req.has_flag(kOriginalFlag) || status != 200) return false;/if (req.head() || status != 200) return false;/
img-wants-any-status|sheepssl_image.cpp|s/|| status != 200) return false;/|| status >= 400) return false;/
img-wants-two-types|sheepssl_image.cpp|s/        if (ct.size() != 1) return false;/        if (ct.empty()) return false;/
img-unregistered|sheepssl_simplify.cpp|s/if (html_on \&\& images_convertible()) ts.push_back(\&image_convert_transform());//
img-registered-when-off|sheepssl_simplify.cpp|s/if (html_on \&\& images_convertible()) ts.push_back/if (images_convertible()) ts.push_back/
img-html-rule-off|sheepssl_simplify.cpp|s/opts.images_convertible = images_convertible();/opts.images_convertible = false;/
EOF
fi

# No mutable static state in the simplifier or its transform (#60 review):
# the bridge calls them from one thread per connection, so every static must
# be const data. Three patterns: a static that is not const; a static const
# pointer that is itself mutable (`static const char *p`); and a
# namespace-scope (column 0) variable definition that is not const/constexpr.
# A source-text check, so it covers the layout these files use, not every C++
# spelling.
for src in sheepssl_html.cpp sheepssl_simplify.cpp; do
    mutable_state=$(
        {
            grep -nE '\bstatic\b' "$HERE/$src" | grep -vE '\bstatic const(expr)?\b'
            grep -nE '\bstatic const[^=;(]*\*[[:space:]]*[A-Za-z_]' "$HERE/$src" |
                grep -vE '\*[[:space:]]*const\b'
            grep -nE '^[A-Za-z_][A-Za-z_0-9:<>, ]*[[:space:]][*&]?[A-Za-z_][A-Za-z_0-9]*[[:space:]]*(=|;|\[)' \
                "$HERE/$src" | grep -vE '^[0-9]+:(const|constexpr|struct|class|enum|namespace|using|typedef|return)\b'
        } || true
    )
    if [ -n "$mutable_state" ]; then
        echo "$mutable_state" >&2
        echo "WIRING: $src holds mutable static or global state (shared between connection threads)" >&2
        fails=$((fails + 1))
    fi
done

# Wiring of the slirp hooks (source contract).
need() { # file pattern what
    if ! grep -q -- "$2" "$1"; then echo "WIRING: missing $3 in $1" >&2; fails=$((fails + 1)); fi
}
need "$SLIRP/tcp_subr.c" 'sheepssl_attach(route, so->so_faddr.s_addr, so->so_fport)' "tcp_fconnect hand-off"
need "$SLIRP/socket.c" 'sheepssl_dns_observe((const uint8_t \*)m->m_data' "sorecvfrom DNS observation"
need "$SLIRP/socket.c" 'sheepssl_dns_observe((const uint8_t \*)response_packet' "resolve_dns_request DNS observation"
need "$SLIRP/socket.c" 'sheepssl_test_dns_addr(decoded_name_str' "resolve_dns_request loopback test remap"
# The tri-state pref (#3757): a string with NO registered default, so a saved
# prefs file never turns "auto" into an explicit Off; the product default and
# the only decide_switch call exist only in --with-sheepssl builds.
need "$HERE/../prefs_items.cpp" '{"sheepssl", TYPE_STRING,' "sheepssl as a string pref"
if grep -q 'PrefsAdd[A-Za-z]*("sheepssl"' "$HERE/../prefs_items.cpp"; then
    echo "WIRING: sheepssl has a registered default (it would be saved as an explicit value)" >&2; fails=$((fails + 1))
fi
need "$HERE/sheepssl.h" '#define SHEEPSSL_PRODUCT_DEFAULT_ON 1' "SheepSSL product default on (#3757)"
# The simplifier's pref (#47 slice 4): the same shape, default on (maintainer
# decision), decided once in ether_unix.cpp from the pref, the env override
# and that default, and handed to runtime_start.
need "$HERE/../prefs_items.cpp" '{"sheepssl_simplify", TYPE_STRING,' "sheepssl_simplify as a string pref"
if grep -q 'PrefsAdd[A-Za-z]*("sheepssl_simplify"' "$HERE/../prefs_items.cpp"; then
    echo "WIRING: sheepssl_simplify has a registered default (it would be saved as an explicit value)" >&2; fails=$((fails + 1))
fi
need "$HERE/sheepssl.h" '#define SHEEPSSL_SIMPLIFY_PRODUCT_DEFAULT_ON 1' "simplifier product default on (#47)"
need "$HERE/../Unix/ether_unix.cpp" 'PrefsFindString("sheepssl_simplify"), getenv("NS_SHEEPSSL_SIMPLIFY"),' "simplifier pref and env read once"
need "$HERE/../Unix/ether_unix.cpp" 'SHEEPSSL_SIMPLIFY_PRODUCT_DEFAULT_ON != 0);' "simplifier product default passed"
need "$HERE/../Unix/ether_unix.cpp" 'sheepssl::runtime_start(d, simplify, backend, dir);' "simplifier decision handed to the runtime"
need "$HERE/../Unix/user_strings_unix.cpp" '"NewSheep-Engine-Capability/sheepssl-simplify/1";' "simplifier capability marker"
need "$HERE/../Unix/user_strings_unix.cpp" '#if SHEEPSSL_SIMPLIFY_PRODUCT_DEFAULT_ON' "simplifier Auto marker from the product default"
for spec in "$HERE/sheepssl.h:SHEEPSSL_PRODUCT_DEFAULT_ON" "$HERE/../Unix/ether_unix.cpp:decide_switch(" \
    "$HERE/sheepssl.h:SHEEPSSL_SIMPLIFY_PRODUCT_DEFAULT_ON" "$HERE/../Unix/ether_unix.cpp:decide_html_simplify(" \
    "$HERE/../Unix/user_strings_unix.cpp:sheepssl-simplify/1"; do
    f=${spec%%:*}; pat=${spec#*:}
    grep -q -- "$pat" "$f" || { echo "WIRING: $pat missing from $f" >&2; fails=$((fails + 1)); continue; }
    awk -v pat="$pat" '/^#ifdef ENABLE_SHEEPSSL/ {g++; next} /^#if/ {if (g) g++} /^#endif/ {if (g) g--} index($0, pat) && !g {bad=1} END {exit bad}' "$f" ||
        { echo "WIRING: $pat in $f is outside #ifdef ENABLE_SHEEPSSL" >&2; fails=$((fails + 1)); }
done
# GnuTLS header pin (#3758): the pinned number is build-gnutls.sh's release,
# and every unit reaches <gnutls/...> only after sheepssl_gnutls.h (directly or
# through sheepssl_pki.h), so its static_assert always runs first. Makefile.in
# must put the prefix includes ahead of the user's CPPFLAGS.
gver=$(sed -n 's/^GNUTLS_VER=//p' "$HERE/build-gnutls.sh")
gpin=$(printf '0x%02x%02x%02x' $(echo "$gver" | tr '.' ' '))
need "$HERE/sheepssl_gnutls.h" "#define SHEEPSSL_GNUTLS_PINNED $gpin " "GnuTLS pin $gpin for $gver"
need "$HERE/sheepssl_gnutls.h" 'static_assert(GNUTLS_VERSION_NUMBER == SHEEPSSL_GNUTLS_PINNED' "GnuTLS version static_assert"
need "$HERE/../Unix/Makefile.in" 'sheepssl_%.o : CPPFLAGS := $(SHEEPSSL_CPPFLAGS) $(CPPFLAGS)' "prefix includes first"
for f in "$HERE"/sheepssl_*.cpp "$HERE"/sheepssl_*.h; do
    [ "$(basename "$f")" = sheepssl_gnutls.h ] && continue
    awk '/#include "sheepssl_(gnutls|pki)\.h"/ {ok=1} /#include <gnutls\// && !ok {bad=1} END {exit bad}' "$f" ||
        { echo "WIRING: $f includes a GnuTLS header before sheepssl_gnutls.h" >&2; fails=$((fails + 1)); }
done
# One canonical upstream name (#3749 re-review): connect() refuses a name that
# is not host_name_ok() before any c_str() use, and the bridge refuses an
# invalid Host with the bad-host page instead of falling back to DNS.
need "$HERE/sheepssl_upstream.cpp" 'if (!host_name_ok(host) ||' "connect() canonical-name guard"
need "$HERE/sheepssl_upstream.cpp" 'if (!upstream_host_allowed(host, has_test_anchors()))' "connect() target policy guard"
need "$HERE/sheepssl_bridge.cpp" '!upstream_host_allowed(host, g_test_anchors_loaded.load())' "bridge target policy guard"
need "$HERE/sheepssl_upstream.cpp" 'st_->tx_inflight_bytes += chunk;' "TX inflight accounting"
need "$HERE/sheepssl_upstream.cpp" 's->tx_inflight_bytes -= chunk;' "TX completion decrement"
need "$HERE/sheepssl_upstream.cpp" 's->cv.notify_all();' "TX completion wakeup"
need "$SLIRP/tcp_subr.c" 'slirp_allow_host_loopback()' "slirp loopback policy gate"
# TEST ONLY trust anchors: applied only through test_anchors_for(), which is
# gated by test_anchor_scope(), with "anchors only" set; the bridge refuses
# rather than fails open; and nothing in the module may touch a keychain or
# trust settings.
need "$HERE/sheepssl_upstream.cpp" 'if (!test_anchor_scope(server_name)) return nullptr;' "anchor scope gate"
need "$HERE/sheepssl_upstream.cpp" 'if (CFArrayRef anchors = test_anchors_for(server_name)) {' "anchors in the verify block"
need "$HERE/sheepssl_upstream.cpp" 'SecTrustSetAnchorCertificatesOnly(trust, true) == errSecSuccess' "anchors-only flag"
need "$HERE/sheepssl_bridge.cpp" 'format_test_anchors_refused(why)' "anchor refusal witness"
if [ "$(grep -c 'SecTrustSetAnchorCertificates' "$HERE/sheepssl_upstream.cpp")" -ne 2 ]; then
    echo "WIRING: SecTrustSetAnchorCertificates* used outside the one gated verify-block site" >&2; fails=$((fails + 1))
fi
if grep -n -E 'SecTrustSettings|SecKeychain|SecItemAdd|SecItemUpdate|SecCertificateAddToKeychain' "$HERE"/sheepssl_*.cpp "$HERE"/sheepssl_*.h; then
    echo "WIRING: SheepSSL must never touch a keychain or trust settings" >&2; fails=$((fails + 1))
fi
# The bridge and upstream (macOS only) must call the tested
# decisions, not private copies of them.
need "$HERE/sheepssl_bridge.cpp" 'choose_upstream_host(first_head, c.names)' "Host choice via policy, from the whole head"
need "$HERE/sheepssl_bridge.cpp" 'request_host_allowed(guest_host, it.bytes)' "per-request Host rule via policy"
need "$HERE/sheepssl_bridge.cpp" 'hello_wants_bridge(peek_client_hello(c))' "ClientHello scope via policy"
need "$HERE/sheepssl_bridge.cpp" 'request_log_fields(first_head, full_urls)' "request logging via policy"
need "$HERE/sheepssl_bridge.cpp" 'should_retry_upstream_error(e)' "upstream retry decision via policy"
need "$HERE/sheepssl_upstream.cpp" 'st_->buf.drain(out, live, resume)' "upstream drain via RxBuffer"
# #3756 CSS escape: every upstream head goes through the tested request rule
# and the response stream; every upstream byte through the tested framing.
# Since #47 both are the ResponseStream (sheepssl_http.cpp) with the CSS
# escape registered as its body transform; the request rule is reached
# through the transform's request_head hook (css_request_head). Slice 3 adds
# the HTML simplifier as the second transform: the bridge takes its list from
# the unit-tested bridge_transforms() (CSS first, each switch independent).
need "$HERE/sheepssl_bridge.cpp" 'ResponseStream stream(bridge_transforms(css_on, html_on), host, ntohs(c.fport), &g_hold_budget);' "transforms via bridge_transforms; url origin from the verified upstream host; shared hold budget"
# One process-wide hold budget, at the documented max, shared by every stream.
need "$HERE/sheepssl_bridge.cpp" 'HoldBudget g_hold_budget(kHoldBudgetMax);' "one process-wide HoldBudget"
need "$HERE/sheepssl_http.h" 'constexpr size_t kHoldBudgetMax = 64u << 20;' "64 MiB hold budget"
if [ "$(grep -c 'HoldBudget ' "$HERE/sheepssl_bridge.cpp")" -ne 1 ]; then
    echo "WIRING: expected exactly one HoldBudget in sheepssl_bridge.cpp" >&2; fails=$((fails + 1))
fi
# That `host` is the upstream name the bridge chose and verified, not a
# second variable a later edit could fill from the guest's Host field.
need "$HERE/sheepssl_bridge.cpp" 'const std::string host = choose_upstream_host(first_head, c.names);' "url host = the verified upstream choice"
need "$HERE/sheepssl_bridge.cpp" 'upp->connect(host, std::to_string(ntohs(c.fport))' "upstream connects to that host and port"
need "$HERE/sheepssl_bridge.cpp" 'stream_on ? stream.request(head, &events) : head' "request heads via the transforms' request hook"
# The stream runs when EITHER switch is on (before slice 3 it ran only with
# the CSS escape, so CSS off would have silently disabled the simplifier), and
# is bypassed, byte for byte, only when both are off.
need "$HERE/sheepssl_bridge.cpp" 'const bool stream_on = css_on || html_on;' "stream gated on either switch"
need "$HERE/sheepssl_bridge.cpp" 'const bool css_on = css_escape_on(), html_on = html_simplify_on();' "both switches read once per connection"
if [ "$(grep -c 'if (stream_on) {' "$HERE/sheepssl_bridge.cpp")" -ne 1 ] || grep -q 'if (css_on)' "$HERE/sheepssl_bridge.cpp"; then
    echo "WIRING: upstream bytes must go through the stream whenever stream_on (and never gated on css_on alone)" >&2
    fails=$((fails + 1))
fi
need "$HERE/sheepssl_css.cpp" 'return css_request_head(head, stripped);' "CSS request hook via css_request_head"
need "$HERE/sheepssl_bridge.cpp" 'stream.feed(data.data(), data.size(), out, events)' "response bytes via ResponseStream"
need "$HERE/sheepssl_bridge.cpp" 'if (!more) stream.finish(out, events)' "close-delimited sheets finished at EOF"
if grep -q 'class [A-Za-z]*ResponseStream' "$HERE/sheepssl_bridge.cpp"; then echo "WIRING: bridge defines its own ResponseStream" >&2; fails=$((fails + 1)); fi
# Exactly one stream per connection, built with the CSS escape, and every
# head and upstream byte through that one stream: no second instance or
# call site that a later edit could feed instead.
for spec in 'ResponseStream :1' 'stream\.request(:1' 'stream\.feed(:1' 'stream\.finish(:1' 'bridge_transforms(:1' \
    'css_escape_transform():0' 'html_simplify_transform():0'; do
    pat=${spec%:*}; want=${spec##*:}
    got=$(grep -c -- "$pat" "$HERE/sheepssl_bridge.cpp" || true)
    if [ "$got" -ne "$want" ]; then
        echo "WIRING: expected $want line(s) matching '$pat' in sheepssl_bridge.cpp, found $got" >&2; fails=$((fails + 1))
    fi
done
need "$HERE/sheepssl_bridge.cpp" 'css_escape_enabled(getenv("NS_SHEEPSSL_CSS_ESCAPE"))' "NS_SHEEPSSL_CSS_ESCAPE off switch"
# The switch the connections read is the decision the witness prints: one
# store at runtime_start, from the decision ether_unix.cpp made, and no other
# reader of NS_SHEEPSSL_SIMPLIFY in the bridge.
need "$HERE/sheepssl_bridge.cpp" 'g_html_simplify.store(simplify.on);' "simplifier switch from the runtime_start decision"
need "$HERE/sheepssl_bridge.cpp" 'format_html_simplify_witness(simplify)' "html_simplify witness at runtime_start"
if grep -q 'NS_SHEEPSSL_SIMPLIFY")' "$HERE/sheepssl_bridge.cpp"; then
    echo "WIRING: the bridge reads NS_SHEEPSSL_SIMPLIFY itself (the pref would be bypassed)" >&2; fails=$((fails + 1))
fi
if [ "$(grep -c 'g_html_simplify.store(' "$HERE/sheepssl_bridge.cpp")" -ne 1 ]; then
    echo "WIRING: expected exactly one g_html_simplify.store in sheepssl_bridge.cpp" >&2; fails=$((fails + 1))
fi
need "$HERE/sheepssl_simplify.cpp" 'std::string out = html_request_head(head, original, ae);' "HTML request hook via html_request_head"
# The simplifier and its transform are built into --with-sheepssl emulators.
need "$HERE/../Unix/configure.ac" '../sheepssl/sheepssl_html.cpp ../sheepssl/sheepssl_simplify.cpp' "simplifier sources in SHEEPSSL_SRCS"
if [ "$(grep -c 'up.send(' "$HERE/sheepssl_bridge.cpp")" -ne 2 ]; then
    echo "WIRING: a request head reaches upstream without send_head (expected 2 up.send: bodies and send_head)" >&2
    fails=$((fails + 1))
fi
if grep -q 'class RequestStream' "$HERE/sheepssl_bridge.cpp"; then echo "WIRING: bridge defines its own RequestStream" >&2; fails=$((fails + 1)); fi
# The hand-off must come before tcp_fconnect's own socket(): after it, a real
# connect() would already be in flight.
awk '/^int tcp_fconnect/ {f=1} f && /sheepssl_attach/ {a=NR} f && /socket\(AF_INET,SOCK_STREAM,0\)/ {s=NR; exit} END {exit !(a && s && a < s)}' \
    "$SLIRP/tcp_subr.c" || { echo "WIRING: hand-off is not before socket() in tcp_fconnect" >&2; fails=$((fails + 1)); }
# Every hook is compiled only --with-sheepssl.
for f in tcp_subr.c socket.c; do
    awk '/#ifdef ENABLE_SHEEPSSL/ {g++} /#endif/ {if (g) g--} /sheepssl_(attach|dns_observe|route|test_dns_addr)\(/ && !g {bad=1} END {exit bad}' \
        "$SLIRP/$f" || { echo "WIRING: a SheepSSL call in $f is outside #ifdef ENABLE_SHEEPSSL" >&2; fails=$((fails + 1)); }
done

# WebP/AVIF conversion (#47 slice 5): built and linked into --with-sheepssl
# emulators, and reached only through bridge_transforms (no second
# registration a later edit could leave on while the simplifier is off).
need "$HERE/../Unix/configure.ac" '../sheepssl/sheepssl_simplify.cpp ../sheepssl/sheepssl_image.cpp"' "image converter in SHEEPSSL_SRCS"
need "$HERE/../Unix/configure.ac" '-framework ImageIO -framework CoreGraphics"' "ImageIO and CoreGraphics in SHEEPSSL_LIBS"
if grep -q 'image_convert_transform()' "$HERE/sheepssl_bridge.cpp"; then
    echo "WIRING: the bridge registers the image converter itself (bypassing bridge_transforms)" >&2; fails=$((fails + 1))
fi
if [ "$(grep -c 'image_convert_transform()' "$HERE/sheepssl_simplify.cpp")" -ne 1 ]; then
    echo "WIRING: expected exactly one image_convert_transform() in sheepssl_simplify.cpp" >&2; fails=$((fails + 1))
fi

if [ "$fails" -ne 0 ]; then
    echo "sheepssl-unit-test: FAIL ($fails control(s))" >&2
    exit 1
fi
echo "sheepssl-unit-test: PASS (unit test, $killed mutants killed, slirp wiring present)"
