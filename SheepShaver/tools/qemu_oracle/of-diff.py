#!/usr/bin/env python3
# of-diff.py -- OF-CI faithfulness + completeness comparator (OF-diff harness).
#
# WHAT: turns OF-CI (Open Firmware client-interface) fidelity into a repeatable, gated
#   report. Two metrics, both measured -- not guessed:
#     COMPLETENESS  -- every (node, property) the ROM actually QUERIED that we returned
#                      NOT-FOUND for. Measured from the ROM's own demand (NS_OFCI_TRACE
#                      getprop/finddevice log). This is the PRIMARY metric: it is the set
#                      of gaps the guest genuinely feels, not a wishlist.
#     FAITHFULNESS  -- every property we SERVE whose value differs from the reference
#                      (real Apple OF preferred, QEMU/OpenBIOS fallback), with the
#                      IEEE-1275/Apple-binding expectation annotated. Machine-specific
#                      scalars (per-machine clocks, PVR) and OpenBIOS-only cells are
#                      flagged and NOT counted as our bugs.
#
# WHY: the #201/#194 arc kept descending one boot wall at a time. This makes the OF
#   foundation *systematically* testable -- one command names what the ROM still can't
#   get and what we serve wrong, ranked by boot-impact, as a regression gate on PR #211.
#   Mirrors the heap-diff harness (tools/qemu-heap-snapshot.py + oracle-corpus/*.json).
#   Spec: docs/archive/2026-07/planning/newsheep/2026-07-09-of-diff-harness-spec.md. Issue #194.
#
# INPUTS (all optional; offline-capable against the committed sample captures):
#   --heavy-dt   FILE   HEAVY [OFCI-DT] device-tree dump   (NS_OFCI_DT_DUMP=1 boot log)
#   --demand     FILE   HEAVY [OFCI] demand log            (NS_OFCI_TRACE=1 boot log)
#   --ref        FILE   reference corpus JSON (default: prefer realmac, fall back to 901)
#   --ref-901    FILE   OpenBIOS reference (fallback / shape cross-check)
#   Defaults point at tools/oracle-corpus/ so `make of-audit` runs with no arguments.
#
# CAVEAT (name the oracle): OpenBIOS is OF-INFIDEL for Apple bindings -- it gives real-OF
#   SHAPE but omits AAPL,* and reports QEMU's CPU/device layout. A faithfulness delta vs an
#   openbios_not_apple cell may be OpenBIOS being wrong, not us; the report labels these
#   [OPENBIOS?]. The real Apple PowerBook5,6 dump (of-devicetree-realmac.json) is the gold
#   reference for machine-INDEPENDENT facts (property names, cell encoding, cache geometry).
import sys, os, re, json, argparse

HERE = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
CORPUS = os.path.join(HERE, "oracle-corpus")

# ---- boot-impact ranking: which properties an early-setup path consumes -------------
# HIGH = consumed on the early/critical path (timing calibration, DT parse, memory).
# MED  = fidelity-relevant (CPU/cache Gestalt, device identity the ROM iterates).
# LOW  = cosmetic / ubiquitous-scaffolding-iteration misses.
IMPACT = {
    "timebase-frequency": "HIGH",  # Microseconds/DelayFor calibration
    "clock-frequency":    "HIGH",
    "bus-frequency":      "MED",
    "#address-cells":     "HIGH",   # DT walker needs it to parse child reg tuples
    "#size-cells":        "HIGH",
    "reg":                "HIGH",
    "available":          "MED",
    "cpu-version":        "MED",
    "device_type":        "MED",
    "interrupt-controller": "MED",
    "nvram":              "MED",
    "rtc":                "MED",
    "d-cache-size": "MED", "i-cache-size": "MED",
    "d-cache-block-size": "MED", "i-cache-block-size": "MED",
    "tlb-size": "MED", "tlb-sets": "MED", "reservation-granule-size": "MED",
    "model": "LOW", "compatible": "LOW", "name": "LOW",
}
def impact(prop):
    return IMPACT.get(prop, "LOW")
_RANK = {"HIGH": 0, "MED": 1, "LOW": 2}

# ---- parse the HEAVY [OFCI-DT] device-tree dump -------------------------------------
# Lines: [OFCI-DT] node=/cpus/PowerPC,G4@0 ph=7 prop=timebase-frequency len=4 val=017d7840
#        [OFCI-DT] node=/cpus/PowerPC,G4@0 ph=7 nprops=18   (node header)
DT_PROP = re.compile(r"\[OFCI-DT\] node=(\S+) ph=(\d+) prop=(\S+) len=(-?\d+) val=([0-9a-fA-F]*)")
DT_NODE = re.compile(r"\[OFCI-DT\] node=(\S+) ph=(\d+) nprops=(\d+)")
def parse_heavy_dt(path):
    served = {}          # path -> {prop: {"val": hex, "len": n}}
    ph2path = {}         # phandle -> path
    if not path or not os.path.exists(path):
        return served, ph2path
    for line in open(path, errors="replace"):
        m = DT_NODE.search(line)
        if m:
            ph2path[int(m.group(2))] = m.group(1); served.setdefault(m.group(1), {}); continue
        m = DT_PROP.search(line)
        if m:
            p, ph, prop, ln, val = m.group(1), int(m.group(2)), m.group(3), int(m.group(4)), m.group(5).lower()
            ph2path[ph] = p
            served.setdefault(p, {})[prop] = {"val": val, "len": ln}
    return served, ph2path

# ---- parse the HEAVY [OFCI] demand log (the ROM's actual queries + results) ----------
# [OFCI]   -> getprop(ph=7,'timebase-frequency') len=-1 NOT-FOUND
# [OFCI]   -> finddevice(/cpus/@0) = NOT-FOUND(-1)
GP = re.compile(r"getprop\(ph=(\d+),'([^']+)'\)\s+len=(-?\d+)(\s+NOT-FOUND)?")
FD = re.compile(r"finddevice\(([^)]*)\)\s*=\s*(NOT-FOUND|ok)")
def parse_demand(path, ph2path):
    getprop_missing = {}   # (path_or_ph, prop) -> count
    finddevice_miss = {}   # path -> count
    if not path or not os.path.exists(path):
        return getprop_missing, finddevice_miss
    for line in open(path, errors="replace"):
        m = GP.search(line)
        if m:
            ph, prop, ln, nf = int(m.group(1)), m.group(2), int(m.group(3)), m.group(4)
            if nf or ln < 0:
                node = ph2path.get(ph, "ph=%d(unknown)" % ph)
                getprop_missing[(node, prop)] = getprop_missing.get((node, prop), 0) + 1
            continue
        m = FD.search(line)
        if m and m.group(2) == "NOT-FOUND" and m.group(1).strip():
            finddevice_miss[m.group(1)] = finddevice_miss.get(m.group(1), 0) + 1
    return getprop_missing, finddevice_miss

# ---- reference corpus loader --------------------------------------------------------
def load_ref(path):
    if not path or not os.path.exists(path):
        return {}, {}
    doc = json.load(open(path))
    nodes = doc.get("nodes", {})
    # path -> {prop: {"val": hex_or_None, "machine_specific": bool, "openbios": bool, "note": str}}
    out = {}
    for p, nd in nodes.items():
        pr = {}
        for name, meta in (nd.get("props") or {}).items():
            pr[name] = {
                "val": (meta.get("value_hex") or None),
                "text": meta.get("text", None),   # string-valued props (model/compatible)
                "machine_specific": bool(meta.get("machine_specific")),
                "openbios": bool(meta.get("openbios_not_apple")),
                "note": meta.get("note", ""),
            }
        out[p] = pr
    return out, doc.get("_meta", {})

def merge_ref(base, override):
    """Merge two loaded refs ({path: {prop: meta}}), OVERRIDE winning per-(path,prop) on
    collision. Used to let the exact-machine PowerMac3,1 corpus take priority over the
    PowerBook5,6-sibling gold dump for any node/prop both happen to cover (#213)."""
    out = {p: dict(pr) for p, pr in base.items()}
    for p, pr in override.items():
        out.setdefault(p, {}).update(pr)
    return out

# ---- known-non-gap NOT-FOUNDs (each backed by a cited reason, not a guess; #212) ----
# IEEE 1275 §3.2 "special" / CHRP container nodes: they organize the tree but do not
# represent a physical device, so real Apple firmware never serves device_type on them
# (only their child *device* nodes do -- e.g. /cpus/PowerPC,G4@0 has device_type="cpu",
# but the /cpus container itself never does; ditto /aliases, /chosen, /openprom,
# /options). The ROM's generic tree-walker still getprops device_type on every node it
# visits -- same class of behavior as the ubiquitous model/compatible iteration below --
# so a NOT-FOUND here is the CORRECT, faithful answer, not a completeness gap. Verified
# 2026-07-11 against IEEE 1275 (special nodes are non-device by definition) and the
# in-repo precedent (openfirmware_ci.cpp already omits device_type on all five).
SPECIAL_NODES_NO_DEVICE_TYPE = {"/aliases", "/chosen", "/openprom", "/options", "/cpus"}

def is_special_devtype_miss(node, prop):
    return prop == "device_type" and node in SPECIAL_NODES_NO_DEVICE_TYPE

# /scratch* is OUR OWN finddevice unit-address-sensitivity test scaffolding
# (openfirmware_ci.cpp, the "ADV-1" comment) -- it has no real-hardware counterpart, so
# it is never meaningful to compare against a real-Apple/OpenBIOS reference. The ROM's
# generic tree-walker visits it only because it exists in the tree we publish (same
# class as the ubiquitous model/compatible iteration).
def is_scratch_node(node):
    return node == "/scratch" or node.startswith("/scratch/")

# A getprop on an unresolved/error phandle: parse_demand() falls back to
# "ph=%d(unknown)" (see parse_demand) when the phandle in the log has no matching
# [OFCI-DT] node header. The one observed instance is the ROM's own generic walker
# calling getprop(device_type) on the -1 (0xffffffff) result of an immediately-prior
# failed finddevice("") -- i.e. a ROM-side artifact of chaining an unchecked error
# return into the next call, not a real node. There is nothing to "serve" for a
# phandle that was never valid.
def is_unresolved_phandle(node):
    return node.startswith("ph=") and node.endswith("(unknown)")

# /rom/macos device_type: real /rom@ff800000/macos carries ONLY name (MEASURED, TIER-0 raw
# `ofctl -p` dump of a genuine PowerMac3,1 -- of-devicetree-powermac31-ofctl.json, /rom/macos
# note: "Real /rom@ff800000/macos has ONLY name='macos' -- NO other properties"). It is a
# data-carrier child (AAPL,toolbox-parcels locator on our tree), not an IEEE-1275 device, so a
# device_type NOT-FOUND here is the FAITHFUL answer, same class as the SPECIAL container nodes
# above -- not a completeness gap. The ROM's generic tree-walker getprops device_type on it
# anyway. Verified 2026-07-11 (#235 Track-2) against the raw dump. Keeping our /rom/macos
# WITHOUT a device_type is the correct behavior (openfirmware_ci.cpp /rom/macos node).
def is_datacarrier_devtype_miss(node, prop):
    return prop == "device_type" and node == "/rom/macos"


def norm(v):
    """Normalize a hex value for comparison: lowercase, strip leading zeros to compare
    numeric cells regardless of zero-padding width."""
    if v is None: return None
    v = v.lower().lstrip("0")
    return v or "0"

def hex_to_strlist(h):
    """Decode a hex-ASCII device-tree string property into its NUL-separated token
    list. OF string props are NUL-terminated; a `compatible` value is a NUL-separated
    LIST (e.g. 'PowerMac3,1\\0MacRISC\\0Power Macintosh\\0'). Returns [] on garbage."""
    if not h:
        return []
    try:
        raw = bytes.fromhex(h)
    except ValueError:
        return []
    return [t.decode("latin-1") for t in raw.split(b"\x00") if t]

# The generic last token every real Apple root `compatible` list ends with; also the
# value we historically (mis)served as `model`. Used to detect the convention drift.
GENERIC_MODEL = "Power Macintosh"

def check_string_convention(prop, served_tokens, ref_tokens):
    """Return (ok, message) for a root string prop (model/compatible) comparing our
    served tokens against the real-Apple CONVENTION the reference exhibits. The VALUES
    are machine-specific (PowerBook5,6 vs our PowerMac3,1) so we check STRUCTURE, which
    is machine-independent and is exactly the class of gap a pure hex-compare misses."""
    if prop == "model":
        # Real Apple: model = a single machine-id token (e.g. 'PowerBook5,6'), NOT the
        # generic 'Power Macintosh'. Ours is correct iff it is one machine-id token.
        ours = served_tokens[0] if served_tokens else "<none>"
        if ours == GENERIC_MODEL:
            return False, ("model='%s' is the GENERIC token, not a machine-id string; "
                           "real Apple serves the model (e.g. 'PowerMac3,1')" % ours)
        return True, "model='%s' (machine-id form, matches convention)" % ours
    if prop == "compatible":
        # Real Apple: NUL-separated list '<machine-id>\0<family>\0Power Macintosh'.
        if len(served_tokens) < 2 or served_tokens[-1] != GENERIC_MODEL:
            return False, ("compatible=%r is not the Apple NUL-list "
                           "'<machine-id>\\0<family>\\0Power Macintosh' (ref=%r)"
                           % (served_tokens, ref_tokens))
        return True, "compatible=%r (Apple NUL-list form, matches convention)" % served_tokens
    return True, ""

# ---- report -------------------------------------------------------------------------
def main():
    ap = argparse.ArgumentParser(description="OF-CI faithfulness+completeness comparator")
    ap.add_argument("--heavy-dt", default=os.path.join(CORPUS, "heavy-of-dt-901.sample.txt"))
    ap.add_argument("--demand",   default=os.path.join(CORPUS, "heavy-of-demand-901.sample.txt"))
    ap.add_argument("--ref",      default=os.path.join(CORPUS, "of-devicetree-realmac.json"))
    ap.add_argument("--ref-ofctl",default=os.path.join(CORPUS, "of-devicetree-powermac31-ofctl.json"))
    ap.add_argument("--ref-pm31", default=os.path.join(CORPUS, "of-devicetree-powermac31-sysinfo.json"))
    ap.add_argument("--ref-901",  default=os.path.join(CORPUS, "of-devicetree-901.json"))
    args = ap.parse_args()

    served, ph2path = parse_heavy_dt(args.heavy_dt)
    gp_miss, fd_miss = parse_demand(args.demand, ph2path)
    # GOLD-REF COVERAGE (#213/#212): FOUR tiers, highest-fidelity first.
    #  0. of-devicetree-powermac31-ofctl.json -- TIER-0, a genuine RAW `ofctl -p` OF dump of
    #     our EXACT machine (PowerMac3,1, 89 nodes/709 props). This is the literal boot-time
    #     OF property cache -- the single most authoritative reference. Outranks all below.
    #  1. of-devicetree-powermac31-sysinfo.json -- our EXACT machine but IOKit/ioreg-derived
    #     (one step removed from raw OF, see its _meta.CAVEAT_not_raw_OF); machine-identity
    #     values are EXACT-MATCH targets. Kept as a corroborating tier under tier-0.
    #  2. of-devicetree-realmac.json -- authentic Apple OF3 dump, but a DIFFERENT machine
    #     (PowerBook5,6, MacRISC3 sibling) -- structurally authoritative, value-machine-specific.
    #  3. of-devicetree-901.json -- OpenBIOS/QEMU, OF-infidel for Apple bindings, shape-only.
    # Higher tiers WIN on a (path,prop) collision -- see merge_ref(): realmac<-pm31<-ofctl.
    # Coverage is still partial (no exact mac-io child reg/interrupt encodings, /aliases/options
    # full contents) -- an absence of a FAITHFULNESS mismatch on uncovered nodes is
    # "no authoritative reference", not "verified byte-correct".
    ref_ofctl, meta_ofctl = load_ref(args.ref_ofctl)
    ref_pm31, meta_pm31 = load_ref(args.ref_pm31)
    ref_real, meta_real = load_ref(args.ref)
    ref_ob, meta_ob = load_ref(args.ref_901)
    ref_real = merge_ref(ref_real, ref_pm31)    # tier-1 (exact machine, IOKit) over tier-2 (sibling)
    ref_real = merge_ref(ref_real, ref_ofctl)   # tier-0 (exact machine, RAW OF) over everything

    print("=" * 78)
    print("OF-CI DIFFERENTIAL REPORT  (harness: of-diff.py, PR #211 / issue #194)")
    print("=" * 78)
    print("HEAVY DT dump : %s (%d nodes served)" % (args.heavy_dt, len(served)))
    print("demand log    : %s (%d unique getprop-miss)" % (args.demand, len(gp_miss)))
    print("reference     : ofctl(exact,RAW-OF)=%s  +  pm31(exact,IOKit)=%s  +  realmac(sibling)=%s  +  openbios-901=%s"
          % (os.path.basename(args.ref_ofctl), os.path.basename(args.ref_pm31), os.path.basename(args.ref), os.path.basename(args.ref_901)))
    print("CAVEAT: OpenBIOS is OF-infidel (marks [OPENBIOS?]); real Apple dumps preferred, RAW-OF exact-machine outranks IOKit/sibling.")

    # ---------- COMPLETENESS (primary) ----------
    print("\n" + "-" * 78)
    print("COMPLETENESS -- (node, prop) the ROM QUERIED and we returned NOT-FOUND")
    print("             (measured from the ROM's own demand; this is what the guest feels)")
    print("-" * 78)
    rows = sorted(gp_miss.items(), key=lambda kv: (_RANK[impact(kv[0][1])], kv[0][0], kv[0][1]))
    # exclude known-non-gap NOT-FOUNDs from the countable rows -- each is a cited,
    # verified non-bug (#212), not a silent drop: still reported below, just not
    # counted toward the HIGH/MED completeness gate.
    special = [r for r in rows if is_special_devtype_miss(*r[0])]
    scratch = [r for r in rows if is_scratch_node(r[0][0])]
    artifact = [r for r in rows if is_unresolved_phandle(r[0][0])]
    datacarrier = [r for r in rows if is_datacarrier_devtype_miss(*r[0])]
    excluded = {r[0] for r in special + scratch + artifact + datacarrier}
    rows = [r for r in rows if r[0] not in excluded]
    # collapse the ubiquitous model/compatible scaffolding iteration for readability
    ubiq = [r for r in rows if r[0][1] in ("model", "compatible")]
    main_rows = [r for r in rows if r[0][1] not in ("model", "compatible")]
    print("%-6s %-34s %-26s %s" % ("IMPACT", "node", "property", "hits"))
    for (node, prop), n in main_rows:
        print("%-6s %-34s %-26s %d" % (impact(prop), node, prop, n))
    if ubiq:
        nnodes = len(set(n for (n, p), _ in ubiq))
        print("%-6s %-34s %-26s %d (ubiquitous node-iteration; harmless)"
              % ("LOW", "<%d scaffolding nodes>" % nnodes, "model/compatible", sum(n for _, n in ubiq)))
    if special:
        print("%-6s %-34s %-26s %d (IEEE-1275 special/container nodes never carry device_type"
              " on real firmware -- correctly absent, not a gap; #212)"
              % ("LOW", "<%d special nodes>" % len(special), "device_type", sum(n for _, n in special)))
    if scratch:
        print("%-6s %-34s %-26s %d (OUR OWN finddevice unit-test scaffolding -- no real-hardware"
              " counterpart to compare against; #212)"
              % ("LOW", "<scratch test scaffolding>", "(various)", sum(n for _, n in scratch)))
    if artifact:
        print("%-6s %-34s %-26s %d (ROM getprop on an unresolved/error phandle from a prior"
              " failed finddevice(\"\") -- not a real node, nothing to serve; #212)"
              % ("LOW", "<unresolved phandle>", "(various)", sum(n for _, n in artifact)))
    if datacarrier:
        print("%-6s %-34s %-26s %d (data-carrier child; real /rom/macos carries ONLY name per"
              " TIER-0 raw-OF dump -- device_type correctly absent, not a gap; #235)"
              % ("LOW", "/rom/macos", "device_type", sum(n for _, n in datacarrier)))
    if fd_miss:
        print("\nfinddevice MISS (paths the ROM looked up and we do not have):")
        for path, n in sorted(fd_miss.items()):
            print("   %-40s %d" % (path, n))

    # ---------- FAITHFULNESS ----------
    print("\n" + "-" * 78)
    print("FAITHFULNESS -- props we SERVE whose value != reference (binding-annotated)")
    print("-" * 78)
    n_mismatch = 0
    n_flagged = 0
    n_convention = 0
    convention_rows = []   # (prop, path, ok, message)
    for path, pr in ref_real.items():
        for prop, meta in pr.items():
            sv = served.get(path, {}).get(prop)
            if sv is None:
                continue  # not served -> a completeness question, handled above
            rv = meta["val"]
            if rv is None:
                # String-valued reference prop (model/compatible): no hex to compare, but
                # we CAN check the machine-independent CONVENTION (#212 blind-spot fix — a
                # pure hex-compare silently passed a wrong model/compatible format).
                if meta.get("text") is not None and prop in ("model", "compatible"):
                    ours = hex_to_strlist(sv["val"])
                    # The corpus stores the NUL separator as the LITERAL two-char "\0"
                    # (JSON-authored), while our served value decodes to real NULs; split
                    # on both so ref tokenization is robust to either encoding.
                    reftext = (meta["text"] or "").replace("\\0", "\x00")
                    ref_tokens = [t for t in reftext.split("\x00") if t]
                    if not meta["machine_specific"]:
                        # EXACT-MACHINE tier (#213, e.g. of-devicetree-powermac31-sysinfo.json):
                        # this reference IS our target machine, not a sibling -- an exact
                        # token-list match is meaningful, not just format convention.
                        ok = (ours == ref_tokens)
                        msg = (("%s=%r matches the real PowerMac3,1 value exactly" % (prop, ours))
                               if ok else
                               ("%s=%r does NOT match the real PowerMac3,1 value %r (exact-machine"
                                " reference, #213)" % (prop, ours, ref_tokens)))
                    else:
                        ok, msg = check_string_convention(prop, ours, ref_tokens)
                    convention_rows.append((prop, path, ok, msg))
                    if not ok:
                        n_convention += 1
                continue  # reference value unknown (text-only); handled via convention
            if norm(sv["val"]) == norm(rv):
                continue  # match
            tag = "MACHINE-SPECIFIC" if meta["machine_specific"] else "MISMATCH"
            # cross-check OpenBIOS for an openbios-only caveat
            obm = ref_ob.get(path, {}).get(prop)
            ob_note = " [OPENBIOS?]" if (obm and obm.get("openbios")) else ""
            if meta["machine_specific"]:
                n_flagged += 1
                verdict = "expected-differ (per-machine)"
            else:
                n_mismatch += 1
                verdict = "REVIEW"
            print("%-6s %-30s %-22s ours=%s ref=%s  %s%s"
                  % (impact(prop), path, prop, sv["val"], rv, verdict, ob_note))
            if meta["note"]:
                print("        note: %s" % meta["note"])
    # ---- root string-prop CONVENTION (model/compatible) — #212 blind-spot fix ----
    # These are machine-SPECIFIC in value (our PowerMac3,1 != the gold PowerBook5,6) so a
    # value-compare is meaningless; we check the machine-INDEPENDENT format convention.
    if convention_rows:
        print("\nSTRING CONVENTION -- root model/compatible format vs real-Apple convention")
        for prop, path, ok, msg in convention_rows:
            print("%-6s %-30s %-22s %s  %s" % ("MED" if not ok else "ok", path, prop,
                                               "DIVERGES" if not ok else "conforms", msg))

    print("\nFAITHFULNESS summary: %d real value-mismatch(es) to REVIEW, "
          "%d machine-specific expected-differs, %d string-convention divergence(s)."
          % (n_mismatch, n_flagged, n_convention))

    # ---------- headline ----------
    print("\n" + "=" * 78)
    high = [r for r in main_rows if impact(r[0][1]) == "HIGH"]
    print("HEADLINE: %d completeness gaps (%d HIGH-impact), %d faithfulness mismatches to review."
          % (len(rows), len(high), n_mismatch))
    if high:
        print("  HIGH-impact completeness gaps:")
        for (node, prop), n in high:
            print("    %s %s" % (node, prop))
    print("=" * 78)
    return 0

if __name__ == "__main__":
    sys.exit(main())
