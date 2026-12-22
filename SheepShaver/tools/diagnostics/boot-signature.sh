#!/usr/bin/env bash
# boot-signature.sh — emit a short md5-like provenance signature for a SheepShaver
# boot, computed from (binary build + ROM + launch flags/env + prefs). Two boots
# with the same SIG were launched from an identical build+config; a differing SIG is
# the first thing to check when two runs disagree (the "are we on the same build?" gate).
#
# Usage:
#   boot-signature.sh [--binary PATH] [--rom PATH] [--prefs PATH]
#                     [--env "NS_A=1 NS_B=2"] [--env-item "NS_PATH=a path"]
#                     [--run-dir PATH] [--ata-identity ID]
#   boot-signature.sh --compare RUNDIR_A RUNDIR_B
#   boot-signature.sh --self-test
#
# All args optional for the default invocation; sensible defaults for this repo's layout.
# Prints a human-readable breakdown + a single [BOOT-SIG]=<12hex> line (grep-friendly).
#
# --compare RUNDIR_A RUNDIR_B
#   Read boot_sig= from each run's launch file (or recompute using stored env/binary/prefs)
#   and print MATCH/MISMATCH with a component-level diff (binary/rom/env/prefs), the
#   SAME-CODE verdict (src_tree_hash), and the instrument-env delta key by key.
#
# WAS THIS THE SAME CODE? (#1357, from #1351)
#   `binary_md5` cannot answer that. Before #1957 the build was not bit-reproducible: #1351
#   found FOUR distinct binary md5s built from ONE `SheepShaver/src` tree, so "different
#   binary" does not mean "different code" and comparing two runs on binary_md5 alone
#   mis-attributes the difference. Since #1957 a clean rebuild in the same directory
#   reproduces the md5; a rebuild in another directory still differs (absolute debug-map
#   paths), which `binary_build_id` ignores -- see "SAME BUILD" in --compare. `src_tree_hash` covers WORKING repository sources, including uncommitted
#   edits. `src_tree_scope=ss-src-shared-v2` means SheepShaver/src AND shared: 93 source
#   symlinks resolve into shared, whose contents the old subtree hash never read.
#   This is source-set identity, not binary attestation: ignored generated files, build
#   flags, external SDKs/libraries and whether the binary was rebuilt are not certified.
#   An absent scope is legacy SheepShaver/src-only; old/new scopes are incomparable.
#   `src_tree_from` says whether that hash describes the repository the BINARY lives in or
#   only the launcher's own checkout; never read the hash without it.
#
# --self-test
#   Run on a synthetic fixed input and assert the output has the expected shape.
#   Exits 0 on pass, 1 on fail.
set -euo pipefail

_SIG_TOOLS_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
REPO="$(cd "$_SIG_TOOLS_DIR/../.." && pwd)"
BIN="${REPO}/SheepShaver/src/Unix/SheepShaver"
ROM=""            # auto-detect from prefs if not given
PREFS=""          # optional prefs/template file
ENVSTR="${NS_BOOT_ENV:-}"   # the NS_* launch flags; or pass --env
ENV_ITEMS=()                 # repeated --env-item preserves values containing spaces
RUN_DIR=""                   # normalize generated per-run prefs paths
ATA_IDENTITY=""             # canonical source identity for disposable ATA copies
MODE="sign"       # sign | compare | self-test

# ---------------------------------------------------------------------------
# Portable md5 helper: prefer md5 (macOS), fall back to md5sum (Linux/GNU).
# ---------------------------------------------------------------------------
_md5_cmd=""
_find_md5() {
    if command -v md5 >/dev/null 2>&1; then
        _md5_cmd="md5"
    elif command -v md5sum >/dev/null 2>&1; then
        _md5_cmd="md5sum"
    else
        echo "boot-signature: ERROR: neither 'md5' nor 'md5sum' found in PATH" >&2
        exit 1
    fi
}
_find_md5

_md5_string() {
    # Hash a string, return the hex digest.
    if [ "$_md5_cmd" = "md5" ]; then
        printf '%s' "$1" | md5 -q 2>/dev/null
    else
        printf '%s' "$1" | md5sum 2>/dev/null | awk '{print $1}'
    fi
}

_md5_file() {
    # Hash a file, return the hex digest, or "MISSING:<path>" if absent.
    if [ ! -f "$1" ]; then
        echo "MISSING:$1"
        return
    fi
    if [ "$_md5_cmd" = "md5" ]; then
        md5 -q "$1" 2>/dev/null
    else
        md5sum "$1" 2>/dev/null | awk '{print $1}'
    fi
}

md5of() { _md5_file "$1"; }
short()  { _md5_string "$1" | cut -c1-12; }

# ---------------------------------------------------------------------------
# Source-tree provenance (#1357) — the "was this the same code?" field.
#
# The hash is computed over the WORKING tree, not over HEAD: two of the ten boots
# behind #1340's published number ran at `git_head=fe9035a15` with the whole census
# patch applied and uncommitted, and a HEAD-only field describes those runs as the
# commit BEFORE the patch. A working-tree hash equals `git rev-parse HEAD:SheepShaver/src`
# exactly when the subtree is clean, so nothing is lost by including the dirt.
# Implemented with a THROWAWAY index (GIT_INDEX_FILE): the caller's index, worktree
# and HEAD are never touched, which matters because this runs inside a boot launch.
# ---------------------------------------------------------------------------
# #2556: the same no-git predicate as ss-slot-boot.sh's _ns_git_skip_reason (keep the two in
# step; test_slot_boot_dry_run.py runs both through a bundle copy). The release app signs its
# boots with this script outside any checkout, and on a Mac without the Command Line Tools
# running /usr/bin/git (the xcrun stub) can raise the "install developer tools" dialog. With no
# checkout or no usable git, no git runs and the src_tree_* fields stay "unknown", which is what
# the git calls would have produced anyway.
_ns_git_skip_reason() {
    local d g dev
    # Match the wrapper: a bundle inside a worktree must not read protected checkout
    # metadata just to describe an artifact, including an external development engine.
    case "${BASH_SOURCE[0]}" in *.app/Contents/*) echo app-bundle; return 0 ;; esac
    if [[ -z "${GIT_DIR:-}" ]]; then
        d="$(cd "$1" 2>/dev/null && pwd -P)" || d=""
        while [[ -n "$d" && ! -e "$d/.git" ]]; do
            [[ "$d" == / ]] && d="" || d="$(dirname "$d")"
        done
        [[ -n "$d" ]] || { echo no-checkout; return 0; }
    fi
    g="$(command -v git 2>/dev/null)" || g=""
    [[ -n "$g" ]] || { echo no-git; return 0; }
    if [[ "$(uname -s)" == Darwin && "$g" == "${NS_SLOT_GIT_STUB:-/usr/bin/git}" ]]; then
        dev="$(xcode-select -p 2>/dev/null)" || dev=""
        [[ -n "$dev" && -d "$dev" ]] || { echo no-clt; return 0; }
    fi
    return 0
}
_git_toplevel() {
    [ -n "${1:-}" ] || return 0
    [ -z "$(_ns_git_skip_reason "$1")" ] || return 0
    git -C "$1" rev-parse --show-toplevel 2>/dev/null || true
}

# v2 is a canonical Git tree with two entries: SheepShaver-src and shared. The names
# and both subtrees participate, so no concatenation ambiguity or unrelated docs enter.
# Makefile.in/configure.ac resolve compiled sources within these trees (shared through
# symlinks); headers in shared/include also enter directly. Changing this set requires
# another scope version, otherwise archived hashes silently change their meaning.
SRC_TREE_SCOPE="ss-src-shared-v2"
_src_tree_scope_hash() {
    local repo="$1" tree="$2" src shared empty
    git -C "$repo" cat-file -e "$tree^{tree}" 2>/dev/null || return 0
    empty="$(git -C "$repo" mktree </dev/null 2>/dev/null)" || return 0
    # Removing the last tracked file removes its Git subtree. Encode it as empty,
    # rather than falling back to HEAD and concealing that deletion.
    src="$(git -C "$repo" rev-parse -q --verify "$tree:SheepShaver/src" 2>/dev/null || true)"
    shared="$(git -C "$repo" rev-parse -q --verify "$tree:shared" 2>/dev/null || true)"
    src="${src:-$empty}"; shared="${shared:-$empty}"
    printf '040000 tree %s\tSheepShaver-src\n040000 tree %s\tshared\n' "$src" "$shared" |
        git -C "$repo" mktree 2>/dev/null || true
}

# Hash both source roots as they exist now without touching the user's index.
_src_tree_worktree_hash() {
    local repo="$1" idx out="" paths=(SheepShaver/src)
    if [ -e "$repo/shared" ] || git -C "$repo" cat-file -e "HEAD:shared" 2>/dev/null; then
        paths+=(shared)
    fi
    idx="$(mktemp -u "${TMPDIR:-/tmp}/boot-sig-index.XXXXXX")"
    if GIT_INDEX_FILE="$idx" git -C "$repo" read-tree HEAD 2>/dev/null &&
       GIT_INDEX_FILE="$idx" git -C "$repo" add -A -- "${paths[@]}" 2>/dev/null; then
        out="$(GIT_INDEX_FILE="$idx" git -C "$repo" write-tree 2>/dev/null || true)"
        [ -z "$out" ] || out="$(_src_tree_scope_hash "$repo" "$out")"
    fi
    rm -f "$idx"
    printf '%s' "$out"
}

# ---------------------------------------------------------------------------
# Argument parsing
# ---------------------------------------------------------------------------
COMPARE_A=""
COMPARE_B=""

while [ $# -gt 0 ]; do
  case "$1" in
    --binary)    BIN="$2"; shift 2;;
    --rom)       ROM="$2"; shift 2;;
    --prefs)     PREFS="$2"; shift 2;;
    --env)       ENVSTR="$2"; shift 2;;
    --env-item)  ENV_ITEMS+=("$2"); shift 2;;
    --run-dir)   RUN_DIR="$2"; shift 2;;
    --ata-identity) ATA_IDENTITY="$2"; shift 2;;
    --compare)   MODE="compare"; COMPARE_A="$2"; COMPARE_B="$3"; shift 3;;
    --self-test) MODE="self-test"; shift;;
    -h|--help)   grep '^#' "$0" | sed 's/^# \{0,1\}//'; exit 0;;
    *) echo "boot-signature: unknown arg $1" >&2; exit 2;;
  esac
done

# ---------------------------------------------------------------------------
# Self-test mode
# ---------------------------------------------------------------------------
if [ "$MODE" = "self-test" ]; then
    echo "boot-signature: running self-test..."
    # Fixed synthetic inputs that require no real files.
    OUT="$("$0" --binary /dev/null --rom /dev/null \
               --env "NS_M18_TRAMPOLINE=1 NS_M18_HEAVY_68K=1" 2>&1)"
    # Check the [BOOT-SIG]=<12hex> line is present and well-formed.
    SIG_LINE="$(echo "$OUT" | grep '^\[BOOT-SIG\]=' || true)"
    if [ -z "$SIG_LINE" ]; then
        echo "FAIL: no [BOOT-SIG]= line in output" >&2
        echo "$OUT" >&2
        exit 1
    fi
    SIG_VAL="$(echo "$SIG_LINE" | sed 's/\[BOOT-SIG\]=//')"
    if ! echo "$SIG_VAL" | grep -qE '^[0-9a-f]{12}$'; then
        echo "FAIL: SIG value '${SIG_VAL}' is not 12 lowercase hex chars" >&2
        exit 1
    fi
    # Stability: run twice, must produce identical SIG.
    OUT2="$("$0" --binary /dev/null --rom /dev/null \
                --env "NS_M18_TRAMPOLINE=1 NS_M18_HEAVY_68K=1" 2>&1)"
    SIG2="$(echo "$OUT2" | grep '^\[BOOT-SIG\]=' | sed 's/\[BOOT-SIG\]=//')"
    if [ "$SIG_VAL" != "$SIG2" ]; then
        echo "FAIL: SIG is not stable across two runs ($SIG_VAL vs $SIG2)" >&2
        exit 1
    fi
    # Read-only overlays must not manufacture a behavioral mismatch. Pin the
    # #1148 observer family here because its bounded-PC value contains semicolons
    # that are easy to omit or accidentally split while canonicalizing.
    CLASS_BASE="$("$0" --binary /dev/null --rom /dev/null \
        --env-item 'NS_M18_TRAMPOLINE=1' | awk -F= '/^\[BOOT-SIG\]=/{print $2}')"
    CLASS_DIAG="$("$0" --binary /dev/null --rom /dev/null \
        --env-item 'NS_M18_TRAMPOLINE=1' \
        --env-item 'NS_M18_VM_SHADOW_HANDOFF_TRACE=1' \
        --env-item 'NS_M18_VM_RETURN_LEDGER=1' \
        --env-item 'NS_GUEST_INSTRUCTION_A64_TRACE=1' \
        --env-item 'NS_GUEST_INSTRUCTION_A64_TRACE_PCS=0x00f18a4c;0x00f18c28;0x00f2391c' \
        | awk -F= '/^\[BOOT-SIG\]=/{print $2}')"
    if [ "$CLASS_BASE" != "$CLASS_DIAG" ]; then
        echo "FAIL: read-only observer changed SIG ($CLASS_BASE vs $CLASS_DIAG)" >&2
        exit 1
    fi
    CLASS_BEHAV="$("$0" --binary /dev/null --rom /dev/null \
        --env-item 'NS_M18_TRAMPOLINE=1' \
        --env-item 'NS_JIT_NO_CHAIN=1' \
        | awk -F= '/^\[BOOT-SIG\]=/{print $2}')"
    if [ "$CLASS_BASE" = "$CLASS_BEHAV" ]; then
        echo "FAIL: behavioral flag did not change SIG ($CLASS_BASE)" >&2
        exit 1
    fi
    # Isolation coordinates must not turn equivalent launches into mismatches. Exercise
    # repeated --env-item with a space-containing value at the same time: this is the path
    # the slot launcher uses, and must never be reconstructed with eval or word splitting.
    TEST_TMP="$(mktemp -d "${TMPDIR:-/tmp}/boot-signature-test.XXXXXX")"
    trap 'rm -rf "${TEST_TMP:?}"' EXIT
    mkdir -p "$TEST_TMP/a" "$TEST_TMP/b"
    printf 'binary\n' > "$TEST_TMP/bin"
    printf 'rom\n' > "$TEST_TMP/rom"
    printf 'rom %s\ndisk %s/a/disk.dsk\nvncserver true\nvncport 5900\n' \
        "$TEST_TMP/rom" "$TEST_TMP" > "$TEST_TMP/a/prefs"
    printf 'rom %s\ndisk %s/b/disk.dsk\nvncserver true\nvncport 5901\n' \
        "$TEST_TMP/rom" "$TEST_TMP" > "$TEST_TMP/b/prefs"
    ISO_A="$("$0" --binary "$TEST_TMP/bin" --prefs "$TEST_TMP/a/prefs" \
        --run-dir "$TEST_TMP/a" --ata-identity 'asset:disk-ata:test' \
        --env-item "HOME=$TEST_TMP/a" --env-item "NS_JIT_DIAG_LOG=$TEST_TMP/a/diag log" \
        --env-item 'NS_WINDOW_TITLE=slot 0' --env-item "NS_M18_ATA_IMAGE=$TEST_TMP/a/ata" \
        --env-item 'NS_BEHAVIOR=value with spaces' | awk -F= '/^\[BOOT-SIG\]=/{print $2}')"
    ISO_B="$("$0" --binary "$TEST_TMP/bin" --prefs "$TEST_TMP/b/prefs" \
        --run-dir "$TEST_TMP/b" --ata-identity 'asset:disk-ata:test' \
        --env-item "HOME=$TEST_TMP/b" --env-item "NS_JIT_DIAG_LOG=$TEST_TMP/b/diag log" \
        --env-item 'NS_WINDOW_TITLE=slot 1' --env-item "NS_M18_ATA_IMAGE=$TEST_TMP/b/ata" \
        --env-item 'NS_BEHAVIOR=value with spaces' | awk -F= '/^\[BOOT-SIG\]=/{print $2}')"
    if [ "$ISO_A" != "$ISO_B" ]; then
        echo "FAIL: per-run isolation paths changed SIG ($ISO_A vs $ISO_B)" >&2
        exit 1
    fi
    # #1357: the same source tree signed with two DIFFERENT binaries must be identifiable
    # as the same code. This is the case the field exists for — a different checkout path,
    # toolchain or flags (and any pre-#1957 build) changes the binary without changing code.
    _sig_field() { printf '%s\n' "$1" | awk -F= -v k="$2" '$0 ~ "^\\[BOOT-SIG-COMPONENT\\] " k "=" {sub(/^[^=]*=/,""); print}'; }
    printf 'binary one\n' > "$TEST_TMP/bin1"
    printf 'binary two -- different bytes, same source\n' > "$TEST_TMP/bin2"
    OUT_B1="$("$0" --binary "$TEST_TMP/bin1" --rom /dev/null)"
    OUT_B2="$("$0" --binary "$TEST_TMP/bin2" --rom /dev/null)"
    T1="$(_sig_field "$OUT_B1" src_tree_hash)"; T2="$(_sig_field "$OUT_B2" src_tree_hash)"
    M1="$(_sig_field "$OUT_B1" binary_md5)";    M2="$(_sig_field "$OUT_B2" binary_md5)"
    if [ "$M1" = "$M2" ]; then
        echo "FAIL: the two test binaries hash the same; the case is not being exercised" >&2
        exit 1
    fi
    if [ -z "$T1" ] || [ "$T1" != "$T2" ]; then
        echo "FAIL: same source tree, different binaries did not report one src_tree_hash ('$T1' vs '$T2')" >&2
        exit 1
    fi
    if ! echo "$T1" | grep -qE '^(unknown|[0-9a-f]{40})$'; then
        echo "FAIL: src_tree_hash '$T1' is neither 40-hex nor 'unknown'" >&2
        exit 1
    fi
    # ...and a DIFFERENT tree must not read as the same code. Signed from a throwaway repo
    # holding a one-file SheepShaver/src, so the assertion does not depend on this checkout.
    OTHER_REPO="$TEST_TMP/other-repo"
    mkdir -p "$OTHER_REPO/SheepShaver/src/Unix" "$OTHER_REPO/shared"
    printf 'shared source\n' > "$OTHER_REPO/shared/marker.c"
    printf 'not the real source\n' > "$OTHER_REPO/SheepShaver/src/marker.c"
    printf 'x\n' > "$OTHER_REPO/SheepShaver/src/Unix/SheepShaver"
    (
        cd "$OTHER_REPO"
        git init -q . && git config user.email t@t && git config user.name t &&
        git add -A && git -c commit.gpgsign=false commit -qm init
    ) >/dev/null 2>&1
    OUT_OTHER="$("$0" --binary "$OTHER_REPO/SheepShaver/src/Unix/SheepShaver" --rom /dev/null)"
    T_OTHER="$(_sig_field "$OUT_OTHER" src_tree_hash)"
    if [ "$T_OTHER" = "$T1" ]; then
        echo "FAIL: a different source tree reported the same src_tree_hash ($T_OTHER)" >&2
        exit 1
    fi
    if [ "$(_sig_field "$OUT_OTHER" src_tree_from)" != "binary-repo" ]; then
        echo "FAIL: a binary inside a checkout must be signed from its OWN repo" >&2
        exit 1
    fi
    # A dirty subtree must be BOTH visible and inside the hash.
    printf '/* uncommitted */\n' >> "$OTHER_REPO/SheepShaver/src/marker.c"
    OUT_DIRTY="$("$0" --binary "$OTHER_REPO/SheepShaver/src/Unix/SheepShaver" --rom /dev/null)"
    if [ "$(_sig_field "$OUT_DIRTY" src_tree_dirty)" != "yes" ]; then
        echo "FAIL: an uncommitted SheepShaver/src change did not set src_tree_dirty=yes" >&2
        exit 1
    fi
    if [ "$(_sig_field "$OUT_DIRTY" src_tree_hash)" = "$T_OTHER" ]; then
        echo "FAIL: src_tree_hash did not move when the working tree changed" >&2
        exit 1
    fi
    # #1357 gap 3: the instrument hash must ignore HOME and per-run paths, and must NOT
    # ignore a read-only probe (env_hash does, which is why it cannot answer this).
    IE_A="$(_sig_field "$("$0" --binary /dev/null --rom /dev/null --run-dir "$TEST_TMP/a" \
        --env-item "HOME=$TEST_TMP/a" --env-item 'NS_M18_TRAMPOLINE=1' \
        --env-item "NS_JIT_DIAG_LOG=$TEST_TMP/a/diag" \
        --env-item "NS_M18_DUMP_DIR=$TEST_TMP/a/dump")" instr_env_hash)"
    IE_B="$(_sig_field "$("$0" --binary /dev/null --rom /dev/null --run-dir "$TEST_TMP/b" \
        --env-item "HOME=$TEST_TMP/b" --env-item 'NS_M18_TRAMPOLINE=1' \
        --env-item "NS_JIT_DIAG_LOG=$TEST_TMP/b/diag" \
        --env-item "NS_M18_DUMP_DIR=$TEST_TMP/b/dump")" instr_env_hash)"
    if [ "$IE_A" != "$IE_B" ]; then
        echo "FAIL: instr_env_hash varies with HOME / per-run paths ($IE_A vs $IE_B)" >&2
        exit 1
    fi
    IE_PROBE="$(_sig_field "$("$0" --binary /dev/null --rom /dev/null --run-dir "$TEST_TMP/a" \
        --env-item "HOME=$TEST_TMP/a" --env-item 'NS_M18_TRAMPOLINE=1' \
        --env-item "NS_JIT_DIAG_LOG=$TEST_TMP/a/diag" \
        --env-item "NS_M18_DUMP_DIR=$TEST_TMP/a/dump" \
        --env-item 'NS_M18_REACH=0x5031abcd')" instr_env_hash)"
    if [ "$IE_PROBE" = "$IE_A" ]; then
        echo "FAIL: instr_env_hash ignored a read-only probe — it would miss an instrument delta" >&2
        exit 1
    fi
    echo "PASS: [BOOT-SIG]=${SIG_VAL} (stable, well-formed)"
    echo "PASS: same tree + different binaries = one src_tree_hash; different tree differs; dirty visible"
    echo "PASS: instr_env_hash is HOME/run-dir independent and probe-sensitive"
    echo "PASS: isolation paths normalized; space-containing env preserved"
    echo "PASS: read-only observers excluded; behavioral flags retained"
    exit 0
fi

# ---------------------------------------------------------------------------
# Compare mode: diff two run dirs
# ---------------------------------------------------------------------------
if [ "$MODE" = "compare" ]; then
    if [ -z "$COMPARE_A" ] || [ -z "$COMPARE_B" ]; then
        echo "boot-signature: --compare requires two RUNDIR arguments" >&2
        exit 2
    fi
    LA="${COMPARE_A}/launch"
    LB="${COMPARE_B}/launch"
    for F in "$LA" "$LB"; do
        if [ ! -f "$F" ]; then
            echo "boot-signature: launch file not found: $F" >&2
            exit 1
        fi
    done

    _read_field() { awk -F= "/^${2}=/{sub(/^${2}=/,\"\"); found=\$0} END{print found}" "$1"; }

    SIG_A="$(_read_field "$LA" boot_sig)"
    SIG_B="$(_read_field "$LB" boot_sig)"

    BIN_A="$(_read_field "$LA" binary)"
    BIN_B="$(_read_field "$LB" binary)"
    ENV_A="$(_read_field "$LA" env)"
    ENV_B="$(_read_field "$LB" env)"

    echo "boot-signature --compare:"
    echo "  A: $COMPARE_A"
    echo "     boot_sig=${SIG_A:-<not recorded>}"
    echo "  B: $COMPARE_B"
    echo "     boot_sig=${SIG_B:-<not recorded>}"

    # ---- SAME CODE? (#1357) ------------------------------------------------
    # Printed BEFORE the MATCH/MISMATCH verdict and printed on BOTH branches, because
    # this is the question a differing SIG makes people ask and the one binary_md5
    # answers wrongly. A run archived before #1357 has no src_tree_hash= line; that is
    # UNRECORDED, and saying so is the whole point — it is not "same" and not "differs".
    TREE_A="$(_read_field "$LA" src_tree_hash)"
    TREE_B="$(_read_field "$LB" src_tree_hash)"
    SCOPE_A="$(_read_field "$LA" src_tree_scope)"
    SCOPE_B="$(_read_field "$LB" src_tree_scope)"
    SCOPE_A="${SCOPE_A:-legacy-ss-src-v1}"
    SCOPE_B="${SCOPE_B:-legacy-ss-src-v1}"
    DIRTY_A="$(_read_field "$LA" src_tree_dirty)"
    DIRTY_B="$(_read_field "$LB" src_tree_dirty)"
    BINMD5_A="$(_read_field "$LA" binary_md5)"
    BINMD5_B="$(_read_field "$LB" binary_md5)"
    FROM_A="$(_read_field "$LA" src_tree_from)"
    FROM_B="$(_read_field "$LB" src_tree_from)"
    # A hash signed `launcher-repo` describes the REPO THE LAUNCHER RAN FROM, not the
    # binary -- see the src_tree_from contract above. Two unrelated binaries outside any
    # checkout therefore carry the SAME hash, and comparing hashes alone declares them
    # the same code. Measured: /bin/echo and /bin/cat, different binary_md5, identical
    # src_tree_hash, both `launcher-repo`. That is UNKNOWN, not SAME -- and it is worse
    # than UNRECORDED, because the reassuring answer is the wrong one.
    # Only an EXPLICIT non-binary-repo origin is the defect. An ABSENT src_tree_from is a
    # pre-#1357 record, which the UNRECORDED branch below already speaks to -- treating
    # absence as launcher-repo made three legitimate same-tree-different-binary cases
    # read as UNKNOWN and broke main. Versioned v2 records must carry an explicit
    # binary-repo origin; that compatibility exception applies only to legacy records.
    if [ -n "$TREE_A" ] && [ -n "$TREE_B" ] &&
       { { [ -n "$FROM_A" ] && [ "$FROM_A" != "binary-repo" ]; } ||
         { [ -n "$FROM_B" ] && [ "$FROM_B" != "binary-repo" ]; } ||
         { [ "$SCOPE_A" = "$SRC_TREE_SCOPE" ] && [ -z "$FROM_A" ]; } ||
         { [ "$SCOPE_B" = "$SRC_TREE_SCOPE" ] && [ -z "$FROM_B" ]; }; }; then
        echo "  SAME CODE: UNKNOWN -- src_tree_from=${FROM_A:-absent}/${FROM_B:-absent};" \
             "a hash not signed 'binary-repo' describes the launcher, not the binary"
        if [ -n "$BINMD5_A" ] && [ -n "$BINMD5_B" ] && [ "$BINMD5_A" != "$BINMD5_B" ]; then
            echo "    binary_md5 differs ($BINMD5_A vs $BINMD5_B) and nothing here can say why"
        fi
    elif [ -n "$TREE_A" ] && [ -n "$TREE_B" ] &&
         { [ "$SCOPE_A" != "$SCOPE_B" ] ||
           { [ "$SCOPE_A" != "$SRC_TREE_SCOPE" ] && [ "$SCOPE_A" != "legacy-ss-src-v1" ]; }; }; then
        echo "  SAME CODE: UNKNOWN -- incomparable source scopes $SCOPE_A vs $SCOPE_B"
    elif [ -n "$TREE_A" ] && [ -n "$TREE_B" ] &&
         { ! [[ "$TREE_A" =~ ^[0-9a-f]{40}$ ]] || ! [[ "$TREE_B" =~ ^[0-9a-f]{40}$ ]]; }; then
        echo "  SAME CODE: UNKNOWN -- source hash unavailable or malformed"
    elif [ -n "$TREE_A" ] && [ -n "$TREE_B" ]; then
        echo "    source scope: $SCOPE_A (repository sources only; build freshness/flags/SDKs unverified)"
        if [ "$SCOPE_A" = "legacy-ss-src-v1" ]; then
            echo "    LIMITED: legacy comparison covers SheepShaver/src only; shared/ was NOT measured"
        fi
        if [ "$TREE_A" = "$TREE_B" ]; then
            echo "  SAME CODE: src_tree_hash=$TREE_A on both"
            if [ -n "$BINMD5_A" ] && [ -n "$BINMD5_B" ] && [ "$BINMD5_A" != "$BINMD5_B" ]; then
                echo "    (binary_md5 differs — NOT a code difference: pre-#1957 builds were not bit-reproducible, and a different checkout path, toolchain or flags still change it; see SAME BUILD)"
            fi
        else
            echo "  DIFFERENT CODE: src_tree_hash $TREE_A vs $TREE_B"
        fi
        for _pair in "A:$DIRTY_A" "B:$DIRTY_B"; do
            case "${_pair#*:}" in
                yes) echo "    ⚠ ${_pair%%:*} ran a DIRTY source set (uncommitted changes are inside the hash above, but not in git)";;
                unknown|"") echo "    ⚠ ${_pair%%:*} tree cleanliness UNRECORDED";;
            esac
        done
    else
        _missing="A and B"
        [ -n "$TREE_A" ] && _missing="B"
        [ -n "$TREE_B" ] && _missing="A"
        echo "  SAME CODE: UNRECORDED (no src_tree_hash= in $_missing; pre-#1357 launch record)"
        echo "    binary_md5 CANNOT substitute: #1351 found four md5s built from one tree."
    fi

    # ---- SAME BUILD? (#1957) -------------------------------------------------
    # binary_build_id hashes the loaded Mach-O content and ignores the checkout-path debug
    # map, so it can say "same build" where binary_md5 differs only by build directory.
    # Absent (pre-#1957 record) or `unmeasured` is UNRECORDED -- never "same".
    BID_A="$(_read_field "$LA" binary_build_id)"
    BID_B="$(_read_field "$LB" binary_build_id)"
    if [ -z "$BID_A" ] || [ -z "$BID_B" ] || [ "$BID_A" = unmeasured ] || [ "$BID_B" = unmeasured ]; then
        echo "  SAME BUILD: UNRECORDED (binary_build_id A=${BID_A:-absent} B=${BID_B:-absent})"
    elif [ "$BID_A" = "$BID_B" ]; then
        echo "  SAME BUILD: binary_build_id=$BID_A on both (loaded content identical)"
        if [ -n "$BINMD5_A" ] && [ -n "$BINMD5_B" ] && [ "$BINMD5_A" != "$BINMD5_B" ]; then
            echo "    (binary_md5 differs: debug-map paths/UUID/signature only -- e.g. another checkout directory)"
        fi
    else
        echo "  DIFFERENT BUILD: binary_build_id $BID_A vs $BID_B"
    fi

    # ---- instrument-env delta, key by key (#1357) ---------------------------
    # The evidence directories in #1351 differed by NS_VM_PAGE_CENSUS=1 with nothing
    # flagging it. An aggregate hash says "different"; this says WHICH KNOB.
    _instr_kv() {
        # Emit the NS_* key=value pairs of a launch record's env= line, one per line.
        _read_field "$1" env | tr ' ' '\n' | grep -E '^NS_[A-Z0-9_]*=' \
            | grep -Ev '^(NS_JIT_DIAG_LOG|NS_JIT_RING_DUMP_PATH|NS_WINDOW_TITLE)=' | LC_ALL=C sort -u || true
    }
    IHA="$(_read_field "$LA" instr_env_hash)"
    IHB="$(_read_field "$LB" instr_env_hash)"
    _ia="$(_instr_kv "$LA")"; _ib="$(_instr_kv "$LB")"
    if [ -n "$IHA" ] && [ -n "$IHB" ] && [ "$IHA" = "$IHB" ]; then
        echo "  SAME INSTRUMENTS: instr_env_hash=$IHA"
    elif [ "$_ia" = "$_ib" ]; then
        echo "  SAME INSTRUMENTS: identical NS_* surface in both launch records${IHA:+ (hash A=$IHA B=$IHB)}"
    else
        echo "  INSTRUMENT DELTA:"
        diff <(printf '%s\n' "$_ia") <(printf '%s\n' "$_ib") \
            | grep -E '^[<>]' | sed 's/^< */    only in A: /; s/^> */    only in B: /' || true
    fi

    if [ -n "$SIG_A" ] && [ -n "$SIG_B" ]; then
        if [ "$SIG_A" = "$SIG_B" ]; then
            echo "  MATCH: identical boot provenance"
        else
            echo "  MISMATCH: boot provenance differs"
            # Historical runs must be compared from launch-time evidence. Re-hashing
            # `binary=` here measures today's file at that path twice, not either boot.
            # New launch records persist every component below; older records retain only
            # their aggregate BOOT-SIG and literal launch fields.
            for component in binary_md5 binary_build_id rom_md5 env_hash instr_env_hash prefs_md5 \
                             ata_identity_hash src_tree_scope src_tree_hash src_tree_dirty; do
                VA="$(_read_field "$LA" "$component")"
                VB="$(_read_field "$LB" "$component")"
                if [ -n "$VA" ] && [ -n "$VB" ] && [ "$VA" != "$VB" ]; then
                    echo "    ${component} differs: $VA vs $VB"
                fi
            done
            if [ "$BIN_A" != "$BIN_B" ]; then echo "    binary path differs: $BIN_A vs $BIN_B"; fi
            if [ "$ENV_A" != "$ENV_B" ]; then echo "    literal env differs (see env_hash for behavior)"; fi
        fi
    else
        echo "  (boot_sig not recorded in one or both launch files; manual comparison only)"
        [ "$BIN_A" != "$BIN_B" ] && echo "  binary differs: $BIN_A vs $BIN_B"
        [ "$ENV_A" != "$ENV_B" ] && echo "  env differs"
    fi
    exit 0
fi

# ---------------------------------------------------------------------------
# Default: sign mode
# ---------------------------------------------------------------------------

# ROM: from --rom, else the `rom ...` line of the prefs/template, else the repo default template.
if [ -z "$ROM" ] && [ -n "$PREFS" ] && [ -f "$PREFS" ]; then
  ROM="$(awk '/^rom /{ $1=""; sub(/^ /,""); print; exit }' "$PREFS")"
fi
if [ -z "$ROM" ]; then
  ROM="$(awk '/^rom /{ $1=""; sub(/^ /,""); print; exit }' "${REPO}/SheepShaver/tools/ss-slot-boot.sh" 2>/dev/null || true)"
fi

BIN_MD5="$(md5of "$BIN")"
ROM_MD5="$(md5of "$ROM")"
# #1957: path-independent build identity (scheme `macho-loaded-v1`, see
# sheeplib/build_identity.py). Recorded BESIDE binary_md5 and NOT folded into SIG, so every
# archived boot_sig stays comparable. A same-directory clean rebuild now reproduces
# binary_md5 exactly; this field additionally matches a rebuild in another checkout path,
# whose absolute debug-map paths change the whole-file hash but nothing dyld loads.
# `unmeasured` (non-Mach-O, missing file, no python3) is a third state, never a match.
BIN_BUILD_ID="$(python3 "$_SIG_TOOLS_DIR/core/build-identity" "$BIN" 2>/dev/null \
    | awk '$1 ~ /^macho-loaded-v1:[0-9a-f]{64}$/ {print $1; exit}' || true)"
BIN_BUILD_ID="${BIN_BUILD_ID:-unmeasured}"
# Normalize env: drop READ-ONLY diagnostic probes (they don't change boot BEHAVIOR, only
# what's observed), then split on whitespace, sort, rejoin — order-independent behavioral
# flag hash. Two boots with the same behavioral config but different probes share a SIG.
DIAG_RE='^(NS_M18_REACH|NS_PROBE_PC|NS_PROBE_68K|NS_M18_PAGED_READ|NS_M18_DECODE_TRACE|NS_M18_PROBE68K_MEM|NS_M18_PC_PROF|NS_M18_PC_PROF_HALT|NS_M18_TRACE_68K|NS_JIT_WATCH_ADDR|NS_JIT_WATCH_DUMPS|NS_JIT_TRACE_RING|NS_SEED_MEM|NS_M18_NR_DUMP|NS_M18_NDRV_TRACE|NS_M18_V0213_BOOT3_TRACE|NS_M18_VM_SHADOW_HANDOFF_TRACE|NS_M18_VM_RETURN_LEDGER|NS_GUEST_INSTRUCTION_A64_TRACE|NS_GUEST_INSTRUCTION_A64_TRACE_PCS)='

# Parse the legacy space-separated form without unquoted expansion (which also expands
# globs in values). Launchers use repeated --env-item, so a value containing spaces stays
# one token. Canonicalization applies env(1)'s last-assignment-wins rule before sorting.
if [ -n "$ENVSTR" ]; then
    read -r -a _legacy_items <<<"$ENVSTR"
    ENV_ITEMS+=("${_legacy_items[@]}")
fi
_env_behavior_lines() {
    for _kv in "${ENV_ITEMS[@]:-}"; do
        [ -n "$_kv" ] || continue
        _key="${_kv%%=*}"
        case "$_key" in
            HOME|NS_JIT_DIAG_LOG|NS_JIT_RING_DUMP_PATH|NS_WINDOW_TITLE) continue ;;
            NS_M18_ATA_IMAGE) [ -n "$ATA_IDENTITY" ] && continue ;;
        esac
        printf '%s\n' "$_kv"
    done
}
ENV_BEHAV="$(_env_behavior_lines | grep -Ev "$DIAG_RE" | awk '
    /=/ { key=$0; sub(/=.*/, "", key); value[key]=$0 }
    END { for (key in value) print value[key] }
' | LC_ALL=C sort || true)"
ENV_NORM="$(printf '%s\n' "$ENV_BEHAV" | sed '/^$/d' | tr '\n' ' ' | sed 's/ *$//')"
ENV_HASH="$(short "$ENV_NORM")"
if [ -n "$PREFS" ] && [ -f "$PREFS" ]; then
    # Generated prefs contain per-slot VNC ports and may contain run-local copies of
    # template disks. Those are isolation coordinates, not guest configuration.
    _run_token='<rundir>'
    _slot_token='vncport <per-slot>'
    PREFS_NORM="$(while IFS= read -r _line || [ -n "$_line" ]; do
        if [ "${_line%% *}" = vncport ]; then
            printf '%s\n' "$_slot_token"
        elif [ -n "$RUN_DIR" ]; then
            printf '%s\n' "${_line//$RUN_DIR/$_run_token}"
        else
            printf '%s\n' "$_line"
        fi
    done < "$PREFS")"
    PREFS_MD5="$(_md5_string "$PREFS_NORM")"
else
    PREFS_MD5="$([ -n "$PREFS" ] && md5of "$PREFS" || echo 'none')"
fi
# prefs_md5 deliberately identifies equivalent guest configuration after removing
# run-local isolation coordinates. Consumers which need the exact generated bytes
# must use this separate digest; conflating the two rejected valid slot launches.
PREFS_FILE_MD5="$([ -n "$PREFS" ] && [ -f "$PREFS" ] && md5of "$PREFS" || echo 'none')"
ATA_IDENTITY_HASH="$(short "${ATA_IDENTITY:-none}")"

# --- instrument-env hash (#1357) -------------------------------------------
# env_hash answers "same BEHAVIOUR?" and therefore drops the read-only probes; it also
# folds in every non-NS_ variable a launcher happens to pass. Neither property lets it
# answer "same INSTRUMENTS?" across campaigns — #1351 had to recover a real
# `NS_VM_PAGE_CENSUS=1` difference between two campaigns from launch lines by hand.
# This hash covers exactly the NS_* surface, read-only probes INCLUDED, with the
# per-run isolation coordinates removed (HOME is not NS_*, so it cannot enter here at
# all) and run-local paths tokenized, so two campaigns that armed the same instruments
# hash the same no matter which slot, HOME or run directory they used.
_instr_env_lines() {
    local _kv _key _val
    for _kv in "${ENV_ITEMS[@]:-}"; do
        [ -n "$_kv" ] || continue
        _key="${_kv%%=*}"
        case "$_key" in
            NS_*) ;;
            *) continue ;;
        esac
        case "$_key" in
            # Isolation coordinates: they name WHERE this run wrote, not WHAT it measured.
            NS_JIT_DIAG_LOG|NS_JIT_RING_DUMP_PATH|NS_WINDOW_TITLE) continue ;;
            NS_M18_ATA_IMAGE) [ -n "$ATA_IDENTITY" ] && continue ;;
        esac
        _val="$_kv"
        [ -n "$RUN_DIR" ] && _val="${_val//$RUN_DIR/<rundir>}"
        printf '%s\n' "$_val"
    done
}
INSTR_ENV_NORM="$(_instr_env_lines | awk '
    /=/ { key=$0; sub(/=.*/, "", key); value[key]=$0 }
    END { for (key in value) print value[key] }
' | LC_ALL=C sort | sed '/^$/d' | tr '\n' ' ' | sed 's/ *$//' || true)"
INSTR_ENV_HASH="$(short "$INSTR_ENV_NORM")"

# --- source tree (#1357) ----------------------------------------------------
# Prefer the repository that CONTAINS THE BINARY: #1351's `e685748a` binary was built in
# a different worktree from the launcher that would sign it, and a launcher-derived hash
# would have described the wrong tree. When the binary is not inside a checkout (an
# archived artefact, a copy under /Users/Shared) the launcher's own tree is reported and
# `src_tree_from=launcher-repo` says so — that is provenance for the LAUNCHER, and a
# reader must not attribute it to the binary.
SRC_TREE_HASH="unknown"
SRC_TREE_DIRTY="unknown"
SRC_TREE_FROM="unknown"
_bin_dir="$(cd "$(dirname "$BIN")" 2>/dev/null && pwd || true)"
_tree_repo="$(_git_toplevel "$_bin_dir")"
if [ -n "$_tree_repo" ] && [ -d "$_tree_repo/SheepShaver/src" ]; then
    SRC_TREE_FROM="binary-repo"
else
    _tree_repo="$(_git_toplevel "$REPO")"
    [ -n "$_tree_repo" ] && [ -d "$_tree_repo/SheepShaver/src" ] && SRC_TREE_FROM="launcher-repo"
fi
if [ "$SRC_TREE_FROM" != "unknown" ]; then
    _tree_now="$(_src_tree_worktree_hash "$_tree_repo")"
    _tree_head="$(_src_tree_scope_hash "$_tree_repo" HEAD)"
    if [ -n "$_tree_now" ]; then
        SRC_TREE_HASH="$_tree_now"
        if [ -n "$_tree_head" ]; then
            [ "$_tree_now" = "$_tree_head" ] && SRC_TREE_DIRTY="no" || SRC_TREE_DIRTY="yes"
        fi
    else
        # A readable HEAD does not authenticate unread working files. In v2, failure
        # stays unknown so two failed reads cannot compare as the same source set.
        SRC_TREE_HASH="unknown"
        SRC_TREE_DIRTY="unknown"
    fi
fi

# Composite signature = launch-time components. ATA identity is separate from env so a
# disposable copy's random directory cannot make equivalent isolated boots mismatch.
SIG="$(short "${BIN_MD5}|${ROM_MD5}|${ENV_NORM}|${PREFS_MD5}|${ATA_IDENTITY:-none}")"

echo "boot-signature:"
echo "  binary : $BIN"
echo "           md5=$BIN_MD5"
echo "           build_id=$BIN_BUILD_ID"
echo "  rom    : ${ROM:-<none>}"
echo "           md5=$ROM_MD5"
echo "  env    : ${ENV_NORM:-<none>}  (hash=$ENV_HASH)"
echo "  prefs  : ${PREFS:-<none>}  (md5=$PREFS_MD5)"
echo "  ata    : ${ATA_IDENTITY:-<env path>}  (hash=$ATA_IDENTITY_HASH)"
echo "  src    : ${SRC_TREE_HASH}  (scope=$SRC_TREE_SCOPE dirty=$SRC_TREE_DIRTY from=$SRC_TREE_FROM${_tree_repo:+ repo=$_tree_repo})"
echo "  instr  : ${INSTR_ENV_NORM:-<none>}  (hash=$INSTR_ENV_HASH)"
echo "[BOOT-SIG-COMPONENT] binary_md5=$BIN_MD5"
echo "[BOOT-SIG-COMPONENT] binary_build_id=$BIN_BUILD_ID"
echo "[BOOT-SIG-COMPONENT] rom_md5=$ROM_MD5"
echo "[BOOT-SIG-COMPONENT] env_hash=$ENV_HASH"
echo "[BOOT-SIG-COMPONENT] prefs_md5=$PREFS_MD5"
echo "[BOOT-SIG-COMPONENT] prefs_file_md5=$PREFS_FILE_MD5"
echo "[BOOT-SIG-COMPONENT] ata_identity_hash=$ATA_IDENTITY_HASH"
# The versioned source fields are recorded, NOT folded into SIG. SIG stays "same build+config?"
# so it remains comparable with every boot_sig already archived; src_tree_hash answers the
# different question "same code?", which two runs can answer YES to while their SIGs differ.
echo "[BOOT-SIG-COMPONENT] src_tree_scope=$SRC_TREE_SCOPE"
echo "[BOOT-SIG-COMPONENT] src_tree_hash=$SRC_TREE_HASH"
echo "[BOOT-SIG-COMPONENT] src_tree_dirty=$SRC_TREE_DIRTY"
echo "[BOOT-SIG-COMPONENT] src_tree_from=$SRC_TREE_FROM"
echo "[BOOT-SIG-COMPONENT] instr_env_hash=$INSTR_ENV_HASH"
echo "[BOOT-SIG-COMPONENT] instr_env=$INSTR_ENV_NORM"
echo "[BOOT-SIG]=${SIG}"
