#!/usr/bin/env python3
"""lane-visibility-audit.py -- DERIVED instrument/engine visibility for ppc-cpu.cpp.

WHY THIS EXISTS
---------------
On 2026-09-02 (#1151) one session retracted roughly twenty claims; about two
thirds because an instrument measured something other than what its consumers
believed.  Most share one structural fault: an observer is called only from the
two legacy-JIT block-entry seams inside `ns_m18_block_observers_armed()`, so once
the VM shadow publishes and execution routes elsewhere the observer never runs.
Its zero is a NON-MEASUREMENT, not a measurement of zero.

WHY IT WAS REWRITTEN (2026-09-03)
---------------------------------
v1 of this tool TRUSTED a hand-written `hosted_by` field to say where an
instrument was called from.  In one night two of its declarations were found
wrong -- by humans reading source, not by the audit:

  * `r24stream_emit` was entirely UNDECLARED.  v1's discovery predicate was a
    hardcoded name-prefix list ("ns_", "probe", "r24ring", ...) and
    "r24stream_emit" matches none of them, so the tool could not see the gap.
  * `ns_systraj_record` declared `hosted_by: probe68k_state` with
    `block_observers_gated: true`.  Both wrong: it is called from inside
    `probe68k_check()`, which is invoked OUTSIDE the observers bank under
    `if (s_probe68k_state != 0)`.  v1 resolved `hosted_by` by looking up the
    NAMED host's lanes -- it never checked that the named host actually calls
    the instrument -- so a wrong name that happened to live in the legacy-JIT
    lane produced a green audit.

A green audit was therefore not evidence that a row was correct, which is worse
than useless because people cite its greenness.

WHAT v2 DERIVES (a checked fact) vs WHAT IT TRUSTS (nothing, by design)
----------------------------------------------------------------------
Everything below is computed from ppc-cpu.cpp by `lane_source_model.py` (a
comment/string stripper + brace-scope model, NOT a C++ parser) and the manifest
is compared against it.  A declaration that disagrees is a FAILURE:

  * LANE of every call site       -- which dispatcher lane the site is in
  * HOSTING, transitively         -- the real enclosing function of every call
                                     site, chained until it reaches execute().
                                     `hosted_by` is now a CHECKED ASSERTION.
  * BLOCK-OBSERVER GATING         -- whether a site sits lexically inside a
                                     region controlled by an `if` whose condition
                                     reads `ns_m18_block_observers_armed()`,
                                     directly or through a local bool alias.
                                     Other `__builtin_expect(pred,false)` guards
                                     are NOT the observers bank and are not
                                     confused with it.
  * PER-SITE records              -- a single boolean cannot describe
                                     `r24stream_emit`, which has one gated
                                     legacy-JIT site (inside `r24ring_record`)
                                     and one ungated `interp` site.  The schema
                                     is a list of sites, not one row.
  * LANE PRECONDITIONS            -- the enclosing `if` conditions of each site,
                                     so `lane_conditions` is checked against the
                                     real guards rather than a 40-line text window.
  * UNDECLARED INSTRUMENTS        -- see the discovery predicate below.

WHAT IT STILL CANNOT DO -- the UNVERIFIED class
-----------------------------------------------
C++ is not parseable by regex, and this tool does not pretend otherwise.  The
following are reported as UNVERIFIED, printed on EVERY run, and never silently
resolved.  A row with unverified components must say so in the manifest.

  * a symbol with no call site in ppc-cpu.cpp (defined elsewhere, or reached
    only from another translation unit / a function pointer / a macro)
  * a call chain that leaves ppc-cpu.cpp and does not come back
  * a name that resolves to more than one function definition in the file
    (overloads / `#if` variants): the hop is ambiguous
  * a chain deeper than MAX_CHAIN hops
  * anything reached through a function pointer, virtual dispatch, or a macro
    that hides the call -- this tool sees none of those, ANYWHERE, and a call it
    cannot see is a call it will not report.  Absence of a site is therefore not
    proof of absence of a call.

And, as before: this is a STATIC audit of call-site PLACEMENT.  "Declared in
lane X" means "has a call site in lane X", nothing more.  It says nothing about
whether the instrument's own env gate is armed, whether the lane is reached at
runtime, or whether the instrument is semantically correct.  Runtime liveness is
the job of a positive control (see `ns_instrument_guard.h`).

THE DISCOVERY PREDICATE ("looks like an instrument")
----------------------------------------------------
A symbol MUST be TRIAGED into exactly one of three manifest buckets if it
satisfies any of the criteria below.  A symbol in NONE of them fails the audit.

  `instruments`      lane facts derived and checked against the declaration
  `not_instruments`  a REASONED opt-out -- name -> a sentence saying why this is
                     not an observer.  A stale entry (symbol gone from the
                     source) fails, so it cannot rot into a bare allowlist.
  `unreviewed`       an ACKNOWLEDGED BACKLOG -- instrument-shaped symbols nobody
                     has lane-audited.  A reading from one of these is NOT
                     lane-checked.  The audit prints the count on every run and
                     an entry that no longer matches the predicate fails, so the
                     list can only shrink.  Parking a REAL instrument here is a
                     legitimate downgrade, not a fix -- it is the one mutation
                     the harness records as SURVIVED BY DESIGN.

The criteria:

  A. it has a call site directly inside `powerpc_cpu::execute(uint32)`, is
     DEFINED in ppc-cpu.cpp, and returns void  (an observer is called for its
     side effect, so a void return is the shape; predicates like
     `..._armed()`/`..._enabled()` return bool and are excluded)
  B. it is transitively reachable from `execute(uint32)` within this file and
     its body directly contains a bracketed diagnostic tag literal
     (`"[SOMETAG] ..."`) -- i.e. it owns a log tag a consumer can grep for
  C. it has a call site directly inside `execute(uint32)` and its name matches
     the legacy prefix list (kept so v2 is STRICTLY STRONGER than v1, never
     weaker)

Honest error behaviour of that predicate:
  * FALSE NEGATIVES (real instruments it will not demand): an instrument that
    neither is a direct void callee nor owns its own tag literal -- e.g. one
    that only mutates a static ring later dumped by an atexit handler, or whose
    tag string is a shared constant.  11 of the 30 originally-declared
    instruments own no tag literal themselves (they delegate), so criterion B
    alone would have missed them; criterion A is what carries those.  A helper
    called ONLY from another helper, emitting no tag, is invisible to all three.
  * FALSE POSITIVES (things it flags that are not instruments): void setup and
    parse helpers that happen to print a banner -- `jit_diag_log_open`,
    `parse_probes`, `seed_apply`, ... These are why `not_instruments` exists.
    It is a REASONED opt-out: every entry carries a sentence saying why, and an
    entry whose symbol no longer exists in the file is a failure, so the list
    cannot rot into a bare allowlist.

USAGE
  lane-visibility-audit.py                    # audit; exit 1 on drift OR a grown backlog
                                              #   bucket, 2 on structural failure
  lane-visibility-audit.py --emit             # derived Markdown table (for DIAGNOSTICS.md)
  lane-visibility-audit.py --list-undeclared  # instrument-shaped symbols in no bucket
  lane-visibility-audit.py --triage           # the UNREVIEWED backlog + why each was flagged
  lane-visibility-audit.py --show NAME        # everything derived about one symbol
  lane-visibility-audit.py --update-ratchet   # re-record the unreviewed/domain_deferred
                                              #   ceilings after working the backlog DOWN
  lane-visibility-audit-test.py               # the mutation harness (run this too)
  lane-visibility-audit.py --rewrite-baseline --i-know-this-erases-the-drift-signal
"""

import argparse
import bisect
import collections
import json
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.realpath(__file__)))
import lane_source_model as LSM  # noqa: E402

REPO_TOOLS = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
DEFAULT_SRC = os.path.normpath(os.path.join(
    REPO_TOOLS, "..", "src", "kpx_cpu", "src", "cpu", "ppc", "ppc-cpu.cpp"))
DEFAULT_MANIFEST = os.path.join(REPO_TOOLS, "diagnostics/lane-visibility.json")
RATCHET = os.path.join(REPO_TOOLS, "diagnostics/lane-visibility-ratchet.json")

SCHEMA = 3
MAX_CHAIN = 6

# The dispatcher, pinned by SIGNATURE not by line number.  It is asserted to
# resolve to exactly one definition -- an overload set is a structural failure,
# because we would not know which body the lane map describes.
DISPATCHER_NAME = "powerpc_cpu::execute"
DISPATCHER_PARAM = "uint32"

OBSERVER_GUARD = "ns_m18_block_observers_armed"

# Ordered lane anchors inside the dispatcher.  Each regex must match EXACTLY ONE
# line inside the function and the matches must appear in this order -- both are
# asserted, so a refactor that moves or renames a lane fails loudly instead of
# silently re-classifying every site.
LANE_ANCHORS = [
    ("dispatch-prologue", None),                       # implicit: function start
    ("legacy-jit",        re.compile(r"^\s*if \(use_jit\) \{")),
    ("decode-cache",      re.compile(r"^\s*skip_jit:")),
    ("postpublish-ijit",  re.compile(r"^\s*do_instruction_jit:")),
    ("interp",            re.compile(r"^\s*do_interpret:")),
]

# Criterion C: v1's discovery prefixes.  Kept ONLY as an additional inclusion
# rule so v2 can never demand less than v1 did.  It is not a filter.
LEGACY_PREFIXES = ("ns_", "probe", "dtrace_", "reach_", "snap", "r24ring",
                   "a7trace", "t68k_", "iring_", "hb_", "store_tracedb",
                   "v0213_", "cikdp_")

# --------------------------------------------------------------------------
# DOMAIN DECLARATIONS (schema 3)
#
# Traps 1/4/6 of the #1151 instrument-defect set are LIVENESS errors: the
# instrument did not run, or never armed, and its silence was read as a zero.
# ns_instrument_guard.h's Control/Measure/Arming address those at runtime.
#
# Traps 2/5/7 are DOMAIN errors and NO liveness witness catches them.  The
# instrument was alive, armed and counting something real -- just not the thing
# its consumers believed:
#   * r24 presents the EXTENSION WORD, not the callee entry     (UNIT/CONVENTION)
#   * NS_PROBE_PC counts DISPATCHED BLOCK ENTRIES, so it reads 0 on an address
#     whose enclosing function returns 62,813 times              (GRANULARITY)
#   * a QEMU write-probe read back a different PHYSICAL PAGE for the same VA
#                                                                (ADDRESS DOMAIN)
# The countermeasure is a declared, machine-checked DOMAIN per instrument.  Two
# of its four fields are DERIVED from source and checked; two are prose and are
# printed as UNDERIVED on every run, because a field nobody can check must not
# be able to hide inside a green audit.
#
# GRANULARITY is derived from the lane a call site is in.  This is the trap-5
# fact stated once, structurally: a site in the JIT block-entry banks observes a
# DISPATCHED BLOCK ENTRY.  Chaining and fall-through skip it, so it is neither an
# instruction execution nor a function entry, and an instrument whose only sites
# are there structurally CANNOT declare that it counts either.
LANE_GRANULARITY = {
    "dispatch-prologue": "execute-call",
    "legacy-jit":        "jit-block-entry",
    "postpublish-ijit":  "jit-block-entry",
    "decode-cache":      "decode-cache-block",
    "interp":            "interpreted-instruction",
}

DOMAIN_REQUIRED = ("counts", "granularity", "arming")
DOMAIN_ARMING_REQUIRED = ("env", "precondition")
PROSE_MIN = 20

TAG_LITERAL_RE = re.compile(r'"\s*\[[A-Za-z0-9][A-Za-z0-9 _.\-]*\]')
VOID_HEAD_RE = re.compile(r"\bvoid\s*$")


def short_name(name):
    """`powerpc_cpu::execute` -> `execute`.  A call site never carries the
    class qualifier, so every resolution key is the unqualified name."""
    return name.split("::")[-1]


class AuditError(Exception):
    """Structural failure: nothing was checked.  Exit 2, never 0 or 1."""


# ==========================================================================
# Source model
# ==========================================================================

class Site(object):
    """One resolved call site of an instrument, expressed in dispatcher terms."""
    __slots__ = ("lane", "via", "gated", "offset", "conditions")

    def __init__(self, lane, via, gated, offset, conditions):
        self.lane = lane
        self.via = tuple(via)
        self.gated = bool(gated)
        self.offset = offset
        self.conditions = tuple(conditions)

    def key(self):
        return {"lane": self.lane, "via": list(self.via), "gated": self.gated}

    def canon(self):
        return (self.lane, self.via, self.gated)


class Model(object):
    def __init__(self, path):
        self.path = path
        with open(path, "r", errors="replace") as fh:
            raw = fh.read()
        obs_path = os.path.join(os.path.dirname(path), "ppc-cpu-observers.cpp")
        if os.path.isfile(obs_path):
            with open(obs_path, "r", errors="replace") as fh:
                raw = raw + "\n" + fh.read()
        self.raw = raw
        self.code = LSM.strip_noncode(raw)
        self.line_starts = LSM.line_index(self.code)
        _, self.scopes = LSM.parse_scopes(self.code)
        self.functions = [s for s in self.scopes if s.kind == "function"]
        # Two indices.  `by_name` is keyed on the declarator as written
        # (`powerpc_cpu::execute`); `by_short` on the unqualified name, because
        # a CALL site never carries the class qualifier.  Resolution uses the
        # short key throughout and treats any short-name collision as an
        # ambiguous hop rather than picking one.
        self.by_name = collections.defaultdict(list)
        self.by_short = collections.defaultdict(list)
        for f in self.functions:
            self.by_name[f.name].append(f)
            self.by_short[short_name(f.name)].append(f)
        self._build_calls()
        self._find_dispatcher()
        self._build_lanes()
        self._build_observer_regions()
        self.if_regions = LSM.find_if_regions(self.code, lambda c, o: True)
        self._build_env_readers()

    # -- env gates --------------------------------------------------------
    def _build_env_readers(self):
        """literal -> {function identifiers it is passed to}, from a
        comments-stripped-but-strings-KEPT view.

        A declared gate that appears only in a comment is not a gate.  Deriving
        the READER as well as the presence is what makes the check say something:
        a name nothing passes to a function is read by nobody.
        """
        self.code_strings = LSM.strip_comments(self.raw)
        self.env_readers = collections.defaultdict(set)
        for m in re.finditer(r'([A-Za-z_][A-Za-z0-9_:]*)\s*\(\s*"([^"\\]{1,120})"',
                             self.code_strings):
            self.env_readers[m.group(2)].add(m.group(1))
        self.literals = set(
            m.group(1) for m in re.finditer(r'"([^"\\\n]{0,200})"',
                                            self.code_strings))

    # -- offsets/lines ----------------------------------------------------
    def line(self, offset):
        return bisect.bisect_right(self.line_starts, offset)

    def lines_of(self, scope):
        return (self.line(scope.start), self.line(scope.end))

    # -- calls ------------------------------------------------------------
    def _build_calls(self):
        """call_sites[name] -> [(offset, enclosing_function_scope_or_None)]"""
        calls = sorted(LSM.find_calls(self.code), key=lambda t: t[1])
        events = []
        for s in self.scopes:
            events.append((s.start, 0, s))
            events.append((s.end, 1, s))
        events.sort(key=lambda e: (e[0], e[1]))
        stack = []
        ci = 0
        self.call_sites = collections.defaultdict(list)
        self.callees = collections.defaultdict(set)   # func name -> callee names
        for off, typ, sc in events:
            while ci < len(calls) and calls[ci][1] < off:
                name, coff = calls[ci]
                fn = None
                for x in reversed(stack):
                    if x.kind == "function":
                        fn = x
                        break
                self.call_sites[name].append((coff, fn))
                if fn is not None and name in self.by_short:
                    self.callees[short_name(fn.name)].add(name)
                ci += 1
            if typ == 0:
                stack.append(sc)
            elif stack and stack[-1] is sc:
                stack.pop()
        while ci < len(calls):
            name, coff = calls[ci]
            self.call_sites[name].append((coff, None))
            ci += 1

    # -- dispatcher -------------------------------------------------------
    def _find_dispatcher(self):
        cands = [f for f in self.by_name.get(DISPATCHER_NAME, [])
                 if DISPATCHER_PARAM in f.decl]
        if len(cands) != 1:
            raise AuditError(
                "expected exactly one definition of %s(%s ...), found %d -- the "
                "dispatcher was renamed, overloaded or moved, and the whole lane "
                "map below would be attributed to the wrong body"
                % (DISPATCHER_NAME, DISPATCHER_PARAM, len(cands)))
        self.dispatcher = cands[0]

    def _build_lanes(self):
        d = self.dispatcher
        lo_line, hi_line = self.line(d.start), self.line(d.end)
        lines = self.code.splitlines()
        positions = [("dispatch-prologue", d.start)]
        for name, rx in LANE_ANCHORS[1:]:
            hits = [i for i in range(lo_line - 1, hi_line) if rx.match(lines[i])]
            if len(hits) != 1:
                raise AuditError(
                    "lane anchor %r matched %d lines inside %s() (expected exactly 1). "
                    "The dispatcher was restructured; the lane map is no longer "
                    "trustworthy and every classification would be wrong."
                    % (name, len(hits), DISPATCHER_NAME))
            positions.append((name, self.line_starts[hits[0]]))
        for (an, ai), (bn, bi) in zip(positions, positions[1:]):
            if ai >= bi:
                raise AuditError("lane anchors out of order: %s(line %d) >= %s(line %d)"
                                 % (an, self.line(ai), bn, self.line(bi)))
        self.lane_bounds = {}
        for idx, (name, lo) in enumerate(positions):
            hi = positions[idx + 1][1] if idx + 1 < len(positions) else d.end
            self.lane_bounds[name] = (lo, hi)
        self._lane_order = [n for n, _ in positions]

    def lane_of(self, offset):
        for name in self._lane_order:
            lo, hi = self.lane_bounds[name]
            if lo <= offset < hi:
                return name
        return None

    # -- observers bank ---------------------------------------------------
    def _build_observer_regions(self):
        """Regions controlled by an `if` reading ns_m18_block_observers_armed().

        Two idioms are recognised and NOTHING else:
          1. the call appears directly in the if-condition
          2. a local `bool NAME = ns_m18_block_observers_armed();` alias appears
             as a whole word in the if-condition, within the SAME function
        `if (__builtin_expect(<other predicate>, false))` is a different idiom
        and is deliberately not matched.  An alias reassigned from anything else
        is a structural failure, not a silent guess.
        """
        alias_re = re.compile(
            r"\b(?:const\s+)?bool\s+([A-Za-z_][A-Za-z0-9_]*)\s*=\s*%s\s*\(\s*\)"
            % OBSERVER_GUARD)
        self.aliases = []            # (name, function_scope)
        for m in alias_re.finditer(self.code):
            fn = self._enclosing_function(m.start())
            if fn is None:
                raise AuditError("observers alias %r declared at file scope (line %d)"
                                 % (m.group(1), self.line(m.start())))
            self.aliases.append((m.group(1), fn))
        for name, fn in self.aliases:
            body = self.code[fn.start:fn.end]
            for am in re.finditer(r"\b%s\b\s*(?:=[^=]|\+\+|--)" % re.escape(name), body):
                head = body[max(0, am.start() - 24):am.start()]
                if not re.search(r"\bbool\s*$", head):
                    raise AuditError(
                        "observers alias %r is reassigned at line %d inside %s() -- "
                        "the alias no longer tracks %s() and every gating verdict "
                        "derived from it would be a guess"
                        % (name, self.line(fn.start + am.start()), fn.name,
                           OBSERVER_GUARD))

        def pred(cond, open_off):
            if OBSERVER_GUARD in cond:
                return True
            for name, fn in self.aliases:
                if fn.start <= open_off < fn.end and re.search(
                        r"\b%s\b" % re.escape(name), cond):
                    return True
            return False

        self.observer_regions = [(a, b) for _, a, b in
                                 LSM.find_if_regions(self.code, pred)]
        if not self.observer_regions:
            raise AuditError(
                "found no `if` controlled by %s() anywhere in %s -- the observers "
                "bank is the single most load-bearing fact this tool derives, and "
                "an empty result means the idiom changed, not that the bank is gone"
                % (OBSERVER_GUARD, os.path.basename(self.path)))

    def gated(self, offset):
        return any(a <= offset < b for a, b in self.observer_regions)

    def conditions_at(self, offset):
        return tuple(re.sub(r"\s+", " ", c).strip()
                     for c, a, b in self.if_regions if a <= offset < b)

    def _enclosing_function(self, offset):
        best = None
        for sc in self.functions:
            if sc.start <= offset < sc.end:
                if best is None or sc.start > best.start:
                    best = sc
        return best

    # -- resolution -------------------------------------------------------
    def resolve(self, name, chain=(), gated_so_far=False, seen=()):
        """-> (sites, unverified_reasons).  `chain` is the host path so far."""
        sites, unver = [], []
        if name in seen:
            return sites, ["cyclic call chain %s -> %s" % (" -> ".join(seen), name)]
        if len(chain) > MAX_CHAIN:
            return sites, ["call chain deeper than %d hops via %s"
                           % (MAX_CHAIN, " -> ".join(chain))]
        entries = [(o, f) for o, f in self.call_sites.get(name, [])
                   if not self._is_definition_site(name, o)]
        if not entries:
            return sites, ["%r has no call site in %s (defined elsewhere, reached "
                           "from another translation unit, via a function pointer, "
                           "or through a macro this tool cannot see)"
                           % (name, os.path.basename(self.path))]
        seen = tuple(seen) + (name,)
        for off, fn in entries:
            here = gated_so_far or self.gated(off)
            if fn is None:
                unver.append("call site of %r at line %d is at file scope"
                             % (name, self.line(off)))
                continue
            if fn is self.dispatcher:
                lane = self.lane_of(off)
                if lane is None:
                    unver.append("call site of %r at line %d is inside the dispatcher "
                                 "but before the first lane anchor"
                                 % (name, self.line(off)))
                    continue
                sites.append(Site(lane, chain, here, off, self.conditions_at(off)))
                continue
            host = short_name(fn.name)
            defs = self.by_short.get(host, [])
            if len(defs) > 1:
                unver.append("host %r of %r has %d definitions in this file; the "
                             "hop is ambiguous" % (fn.name, name, len(defs)))
                continue
            sub, subun = self.resolve(host, tuple(chain) + (host,), here, seen)
            sites.extend(sub)
            unver.extend(subun)
        return sites, unver

    def _is_definition_site(self, name, offset):
        """True when `offset` is the name in a definition's own declarator."""
        for f in self.by_short.get(short_name(name), []):
            if f.decl_start <= offset < f.start:
                return True
        return False

    # -- discovery --------------------------------------------------------
    def returns_void(self, name):
        for f in self.by_short.get(short_name(name), []):
            d = f.decl
            k = d.rfind(")")
            if k < 0:
                continue
            depth, i = 0, k
            while i >= 0:
                if d[i] == ")":
                    depth += 1
                elif d[i] == "(":
                    depth -= 1
                    if depth == 0:
                        break
                i -= 1
            head = re.sub(
                r"[A-Za-z_~][A-Za-z0-9_]*(\s*::\s*[A-Za-z_~][A-Za-z0-9_]*)*\s*$",
                "", d[:i])
            if VOID_HEAD_RE.search(head.rstrip()):
                return True
        return False

    def owns_tag_literal(self, name):
        for f in self.by_short.get(short_name(name), []):
            if TAG_LITERAL_RE.search(self.raw[f.start:f.end]):
                return True
        return False

    def direct_callees(self):
        out = set()
        for name, entries in self.call_sites.items():
            for off, fn in entries:
                if fn is self.dispatcher and not self._is_definition_site(name, off):
                    out.add(name)
                    break
        return out

    def reachable_from_dispatcher(self):
        seen = set(n for n in self.direct_callees() if n in self.by_short)
        work = list(seen)
        while work:
            x = work.pop()
            for y in self.callees.get(x, ()):
                if y not in seen:
                    seen.add(y)
                    work.append(y)
        return seen

    def must_classify(self):
        """-> {name: [criteria]} for the discovery predicate (A/B/C above)."""
        direct = self.direct_callees()
        reach = self.reachable_from_dispatcher()
        out = collections.defaultdict(list)
        for n in sorted(direct):
            if n in self.by_short and self.returns_void(n):
                out[n].append("A:direct-void-callee")
            if n.startswith(LEGACY_PREFIXES):
                out[n].append("C:legacy-prefix")
        for n in sorted(reach):
            if self.owns_tag_literal(n):
                out[n].append("B:owns-log-tag")
        return dict(out)


# ==========================================================================
# Manifest audit
# ==========================================================================

def canon_sites(sites):
    return sorted({s.canon() for s in sites})


def canon_declared(decl_sites):
    return sorted({(s["lane"], tuple(s.get("via", [])), bool(s["gated"]))
                   for s in decl_sites})


def fmt_site(c):
    lane, via, gated = c
    return "%s%s%s" % (lane,
                       " via " + "->".join(via) if via else "",
                       " [GATED]" if gated else "")


def aggregate_gate(sites):
    if not sites:
        return None
    g = [s.gated for s in sites]
    return True if all(g) else (False if not any(g) else "mixed")


def derived_granularity(sites):
    """The set of observation granularities implied by an instrument's lanes."""
    return sorted({LANE_GRANULARITY[s.lane] for s in sites if s.lane in LANE_GRANULARITY})


def check_domain(model, name, decl, sites, problems, underived):
    """The DOMAIN contract.  Two derived-and-checked fields, two prose fields
    that are reported as UNDERIVED on every run."""
    dom = decl.get("domain")
    if dom is None:
        return
    if not isinstance(dom, dict):
        problems.append("%s: 'domain' must be an object" % name)
        return
    for k in DOMAIN_REQUIRED:
        if k not in dom:
            problems.append("%s: domain is missing required key %r -- a partial "
                            "domain declaration is worse than none, because it "
                            "reads as complete" % (name, k))
    # -- counts: PROSE, underived ----------------------------------------
    counts = dom.get("counts")
    if not isinstance(counts, str) or len(counts.strip()) < PROSE_MIN:
        problems.append("%s: domain.counts must be a sentence saying exactly what "
                        "ONE increment means (>=%d chars), got %r"
                        % (name, PROSE_MIN, counts))
    else:
        underived.setdefault(name, []).append("counts: %s" % counts.strip())
    # -- granularity: DERIVED and checked --------------------------------
    got = derived_granularity(sites)
    want = dom.get("granularity")
    if not isinstance(want, list) or sorted(want) != got:
        problems.append(
            "%s: DECLARED granularity %r but its call sites are in lanes implying "
            "%r. This is the NS_PROBE_PC trap: a site in a JIT block-entry bank "
            "observes a DISPATCHED BLOCK ENTRY, which chaining and fall-through "
            "skip -- it is neither an instruction execution nor a function entry, "
            "and a reading of 0 from it does not mean the address was never reached."
            % (name, want, got))
    # -- arming.env: DERIVED presence + reader ---------------------------
    arm = dom.get("arming")
    if not isinstance(arm, dict):
        problems.append("%s: domain.arming must be an object with %s"
                        % (name, list(DOMAIN_ARMING_REQUIRED)))
        return
    for k in DOMAIN_ARMING_REQUIRED:
        if k not in arm:
            problems.append("%s: domain.arming is missing %r" % (name, k))
    envs = arm.get("env", [])
    if not isinstance(envs, list):
        problems.append("%s: domain.arming.env must be a list (possibly empty, for "
                        "an always-on instrument)" % name)
        envs = []
    for ev in envs:
        readers = model.env_readers.get(ev)
        if not readers:
            in_comment_only = (ev in model.raw)
            problems.append(
                "%s: declared gate %r is passed to NO function in %s%s -- nothing "
                "reads it, so the instrument is UNARMABLE and a run that 'set' it "
                "produced no measurement at all. (This is the MachineFrontierGate "
                "shape: a gate that cannot arm must be loud, not silent.)"
                % (name, ev, os.path.basename(model.path),
                   " (it appears only in a comment)" if in_comment_only else ""))
        else:
            underived.setdefault(name, []).append(
                "gate %s read by %s" % (ev, "/".join(sorted(readers))))
    pre = arm.get("precondition")
    if not isinstance(pre, str) or len(pre.strip()) < PROSE_MIN:
        problems.append(
            "%s: domain.arming.precondition must be a sentence naming what must "
            "already have happened for this instrument to arm (>=%d chars), got %r. "
            "This is the 'flmp' trap: an arming gate downstream of the very thing "
            "the instrument measures can never arm on the arm that matters."
            % (name, PROSE_MIN, pre))
    else:
        underived.setdefault(name, []).append("arms when: %s" % pre.strip())


def audit(model, manifest):
    problems = []
    unverified = {}
    derived = {}
    underived = {}
    instruments = manifest["instruments"]
    if manifest.get("_schema") != SCHEMA:
        problems.append("manifest _schema is %r, expected %d -- v1 rows do not "
                        "carry per-site records and cannot be checked"
                        % (manifest.get("_schema"), SCHEMA))
        return problems, unverified, derived, underived

    for name, decl in sorted(instruments.items()):
        sites, unver = model.resolve(name)
        derived[name] = sites
        if unver:
            unverified[name] = unver

        # 1. per-site records (the fact a single boolean cannot express)
        got = canon_sites(sites)
        want = canon_declared(decl.get("sites", []))
        if got != want:
            problems.append(
                "%s: DECLARED sites %s but derived sites are %s"
                % (name, [fmt_site(c) for c in want] or ["<none>"],
                   [fmt_site(c) for c in got] or ["<none>"]))
            continue

        # 2. lane union
        got_lanes = sorted({s.lane for s in sites})
        if got_lanes != sorted(decl.get("lanes", [])):
            problems.append("%s: DECLARED lanes %s but call sites are in %s"
                            % (name, sorted(decl.get("lanes", [])), got_lanes))

        # 3. hosting -- the ns_systraj_record failure.  Derived hosts are the
        #    real enclosing functions, not a name the manifest asserts.
        got_hosts = sorted({s.via[0] for s in sites if s.via})
        want_hosts = sorted(decl.get("hosted_by", []))
        if got_hosts != want_hosts:
            problems.append(
                "%s: DECLARED hosted_by %s but its call sites are actually inside "
                "%s -- a hosted_by that names the wrong function makes every lane "
                "and gating verdict below it fiction"
                % (name, want_hosts or ["<none>"], got_hosts or ["<none, direct>"]))

        # 4. observers gating
        got_gate = aggregate_gate(sites)
        if got_gate != decl.get("block_observers_gated"):
            problems.append(
                "%s: DECLARED block_observers_gated=%r but derived %r (a gated site "
                "is blind whenever %s() is false)"
                % (name, decl.get("block_observers_gated"), got_gate, OBSERVER_GUARD))

        # 5. lane preconditions, checked against the real enclosing `if`s
        for lane, ident in sorted(decl.get("lane_conditions", {}).items()):
            lane_sites = [s for s in sites if s.lane == lane]
            if not lane_sites:
                problems.append("%s: declares a lane_condition for %r but has no "
                                "call site in that lane" % (name, lane))
                continue
            for s in lane_sites:
                if not any(re.search(r"\b%s\b" % re.escape(ident), c)
                           for c in s.conditions):
                    problems.append(
                        "%s: lane %s site at line %d is no longer under its declared "
                        "precondition %r -- enclosing conditions are %s (the guard "
                        "moved or was renamed; the instrument may now fire "
                        "unconditionally)"
                        % (name, lane, model.line(s.offset), ident,
                           list(s.conditions) or ["<none>"]))

        # 6. the UNVERIFIED contract: a row with unresolvable components must say so
        if unver and not decl.get("unverified"):
            problems.append(
                "%s: derivation is INCOMPLETE (%s) but the row claims no "
                "'unverified' reason -- an unverifiable row must be labelled, not "
                "presented as checked" % (name, unver[0]))
        if decl.get("unverified") and not unver:
            problems.append(
                "%s: row carries an 'unverified' reason but the derivation now "
                "resolves completely -- drop the field so the UNVERIFIED count "
                "stays honest" % name)

        # 6b. DOMAIN -- what it counts, at what granularity, armed how.
        check_domain(model, name, decl, sites, problems, underived)

    # 7. discovery: every instrument-shaped symbol must be TRIAGED into exactly
    #    one of three buckets.  A symbol in none of them is NEW and fails -- that
    #    is the r24stream_emit guard.  `unreviewed` is an acknowledgement, not an
    #    allowlist: it is counted out loud on every run and cannot hold a stale
    #    or no-longer-matching name.
    not_inst = manifest.get("not_instruments", {})
    if not isinstance(not_inst, dict):
        problems.append("not_instruments must be a map name->reason, not a bare list")
        not_inst = {}
    unreviewed = manifest.get("unreviewed", [])
    if not isinstance(unreviewed, list):
        problems.append("unreviewed must be a list of symbol names")
        unreviewed = []
    shaped = model.must_classify()
    known = set(instruments) | set(not_inst) | set(unreviewed)
    for name, why in sorted(shaped.items()):
        if name not in known:
            problems.append(
                "%s: matches the discovery predicate (%s) but is in NONE of "
                "instruments / not_instruments / unreviewed. This is the "
                "r24stream_emit gap: an undeclared instrument cannot be audited, "
                "and its silence reads as a zero. Triage it."
                % (name, ", ".join(why)))
    # 8. neither opt-out list may rot
    for name, reason in sorted(not_inst.items()):
        if not isinstance(reason, str) or len(reason.strip()) < 20:
            problems.append("not_instruments[%r] needs a real reason string, not %r"
                            % (name, reason))
        if name not in model.call_sites and name not in model.by_name:
            problems.append("not_instruments[%r] no longer exists in the source -- "
                            "stale opt-out, delete it" % name)
    for name in sorted(set(unreviewed)):
        if name not in shaped:
            problems.append(
                "unreviewed[%r] no longer matches the discovery predicate (renamed, "
                "deleted, or no longer reachable from the dispatcher) -- delete it "
                "so the unreviewed count stays a real backlog" % name)
    dups = [n for n in unreviewed if unreviewed.count(n) > 1]
    if dups:
        problems.append("unreviewed contains duplicates: %s" % sorted(set(dups)))
    for name in sorted(instruments):
        for other, label in ((not_inst, "not_instruments"), (set(unreviewed),
                                                             "unreviewed")):
            if name in other:
                problems.append("%s is in BOTH instruments and %s" % (name, label))
    for name in sorted(not_inst):
        if name in set(unreviewed):
            problems.append("%s is in BOTH not_instruments and unreviewed" % name)

    # 9. DOMAIN triage: every declared instrument either carries a domain or is
    #    an explicit, named deferral.  The deferral list can only shrink -- a
    #    name that is no longer an instrument, or that has since grown a domain,
    #    is a failure.  Same shape as `unreviewed`, for the same reason: a
    #    backlog that cannot rot is a backlog; an allowlist is not.
    deferred = manifest.get("domain_deferred", [])
    if not isinstance(deferred, list):
        problems.append("domain_deferred must be a list of instrument names")
        deferred = []
    dset = set(deferred)
    if len(dset) != len(deferred):
        problems.append("domain_deferred contains duplicates: %s"
                        % sorted({n for n in deferred if deferred.count(n) > 1}))
    for name in sorted(dset):
        if name not in instruments:
            problems.append(
                "domain_deferred[%r] is not a declared instrument -- stale entry, "
                "delete it so the deferral count stays a real backlog" % name)
        elif instruments[name].get("domain") is not None:
            problems.append(
                "%s is in domain_deferred but now declares a domain -- remove it "
                "from the deferral list" % name)
    for name in sorted(instruments):
        if instruments[name].get("domain") is None and name not in dset:
            problems.append(
                "%s: no 'domain' block and not in domain_deferred. An instrument "
                "with no declared domain has no machine-checkable statement of "
                "WHAT it counts, at what GRANULARITY, or under what ARMING "
                "precondition -- and those are exactly the errors no liveness "
                "witness catches (r24 word+2; NS_PROBE_PC block-entry counting; "
                "the 'flmp' downstream arming gate). Declare one or defer it "
                "explicitly." % name)
    return problems, unverified, derived, underived


# ==========================================================================
# Reporting
# ==========================================================================

def emit_markdown(model, manifest, derived):
    print("| Instrument | Hosting lanes | via | `block_observers` gated | "
          "Blind after VM publish? | Derivation |")
    print("|---|---|---|---|---|---|")
    for name, decl in sorted(manifest["instruments"].items()):
        sites = derived.get(name, [])
        lanes = sorted({s.lane for s in sites})
        via = sorted({"->".join(s.via) for s in sites if s.via})
        gate = aggregate_gate(sites)
        survives = bool({"postpublish-ijit", "interp"} & set(lanes))
        cond = decl.get("lane_conditions", {})
        if survives and ({"postpublish-ijit", "interp"} & set(cond)):
            verdict = "**only if %s**" % ", ".join(sorted(set(cond.values())))
        elif survives:
            verdict = "no"
        else:
            verdict = "**YES -- blind**"
        print("| `%s` | %s | %s | %s | %s | %s |"
              % (name, ", ".join("`%s`" % l for l in lanes) or "**none**",
                 ", ".join("`%s`" % v for v in via) or "-",
                 {True: "yes", False: "no", "mixed": "mixed", None: "-"}[gate],
                 verdict,
                 "UNVERIFIED" if decl.get("unverified") else "derived"))


def show(model, name):
    sites, unver = model.resolve(name)
    print("symbol: %s" % name)
    defs = model.by_short.get(short_name(name), [])
    print("  defined in this file: %s" % (
        ", ".join("lines %d-%d" % model.lines_of(f) for f in defs) or "NO"))
    print("  raw call sites: %d" % len(model.call_sites.get(name, [])))
    for s in sites:
        print("  SITE line %d lane=%s via=%s gated=%s"
              % (model.line(s.offset), s.lane, "->".join(s.via) or "-", s.gated))
        for c in s.conditions:
            print("        under if(%s)" % (c[:110] + ("..." if len(c) > 110 else "")))
    for u in unver:
        print("  UNVERIFIED: %s" % u)


def rewrite_baseline(model, manifest, path):
    for name, decl in manifest["instruments"].items():
        sites, unver = model.resolve(name)
        uniq = {}
        for s in sites:
            uniq.setdefault(s.canon(), s)
        decl["sites"] = [uniq[k].key() for k in sorted(uniq)]
        decl["lanes"] = sorted({s.lane for s in sites})
        hosts = sorted({s.via[0] for s in sites if s.via})
        if hosts:
            decl["hosted_by"] = hosts
        else:
            decl.pop("hosted_by", None)
        decl["block_observers_gated"] = aggregate_gate(sites)
        if not unver:
            decl.pop("unverified", None)
    manifest["_schema"] = SCHEMA
    with open(path, "w") as fh:
        json.dump(manifest, fh, indent=1)
        fh.write("\n")


# BACKLOG RATCHET (#1256 hardening). `unreviewed` and `domain_deferred` are the two
# buckets an instrument can be parked in and stay green forever -- the audit accepted
# any size -- which is how they reached 132 and 31. A ceiling per bucket makes them
# one-way: they may shrink freely (each shrink tightens its own ceiling on the next
# --update-ratchet) but never grow, so a NEW instrument cannot be parked. Modelled on
# tools/check_doc_budgets.py, the local precedent for a recorded baseline plus an
# --update escape hatch.
#
# DELIBERATELY INDEPENDENT of the DECLARATION DRIFT verdict. The 14 drifts standing
# today are an older, separate signal; folding them together would let either one
# mask the other, and would turn those 14 into a second hard failure they are not.
def check_ratchet(manifest, update):
    counts = {"unreviewed": len(set(manifest.get("unreviewed", []))),
              "domain_deferred": len(set(manifest.get("domain_deferred", [])))}
    if update:
        try:
            with open(RATCHET) as fh:
                previous = json.load(fh)
        except (IOError, OSError, ValueError):
            previous = {}
        for bucket, n in sorted(counts.items()):
            if bucket in previous and n > previous[bucket]:
                print("lane-visibility-audit: ⚠ RAISING the %s ceiling %d -> %d. A "
                      "ratchet that is raised is not a ratchet; do this only when the "
                      "growth is already reviewed and say so in the commit."
                      % (bucket, previous[bucket], n))
        with open(RATCHET, "w") as fh:
            json.dump(counts, fh, indent=2, sort_keys=True)
            fh.write("\n")
        print("lane-visibility-audit: ratchet recorded %s" % counts)
        return True
    try:
        with open(RATCHET) as fh:
            ceilings = json.load(fh)
    except (IOError, OSError, ValueError) as exc:
        print("lane-visibility-audit: RATCHET UNREADABLE (%s: %s) -- the two backlog "
              "buckets are unbounded again, which is not a pass. Restore the file or "
              "run --update-ratchet." % (RATCHET, exc))
        return False
    ok = True
    for bucket, n in sorted(counts.items()):
        ceiling = ceilings.get(bucket)
        if ceiling is None:
            print("  RATCHET %s: no ceiling recorded -- run --update-ratchet" % bucket)
            ok = False
        elif n > ceiling:
            print("  RATCHET FAIL %s grew %d -> %d. This bucket may only shrink: an "
                  "entry added here is an instrument whose lane nobody has checked, "
                  "and it would stay green forever. Audit the new symbol into "
                  "`instruments` (or `not_instruments` with a reason) instead of "
                  "parking it." % (bucket, ceiling, n))
            ok = False
        elif n < ceiling:
            print("  RATCHET %s shrank %d -> %d; run --update-ratchet to lock the gain "
                  "in" % (bucket, ceiling, n))
        else:
            print("  RATCHET OK %s at its recorded ceiling of %d" % (bucket, ceiling))
    return ok


def main(argv=None):
    ap = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--source", default=DEFAULT_SRC)
    ap.add_argument("--manifest", default=DEFAULT_MANIFEST)
    ap.add_argument("--emit", action="store_true",
                    help="print the DERIVED table as Markdown (for DIAGNOSTICS.md)")
    ap.add_argument("--list-undeclared", action="store_true",
                    help="symbols the discovery predicate demands a classification for")
    ap.add_argument("--triage", action="store_true",
                    help="list the UNREVIEWED backlog with the criteria that flagged it")
    ap.add_argument("--show", metavar="NAME", help="dump everything derived about NAME")
    ap.add_argument("--update-ratchet", action="store_true",
                    help="re-record the unreviewed/domain_deferred ceilings "
                         "(after genuinely working the backlog down)")
    ap.add_argument("--rewrite-baseline", action="store_true",
                    help="regenerate derived fields in the manifest (maintenance only)")
    ap.add_argument("--i-know-this-erases-the-drift-signal", action="store_true",
                    help=argparse.SUPPRESS)
    args = ap.parse_args(argv)

    try:
        with open(args.manifest) as fh:
            manifest = json.load(fh)
        model = Model(args.source)
    except (LSM.SourceModelError, AuditError) as exc:
        print("lane-visibility-audit: STRUCTURAL FAILURE: %s" % exc, file=sys.stderr)
        print("lane-visibility-audit: this is NOT a passing audit -- nothing was "
              "checked.", file=sys.stderr)
        return 2
    except (IOError, OSError, ValueError) as exc:
        print("lane-visibility-audit: cannot load inputs: %s" % exc, file=sys.stderr)
        return 2

    if args.update_ratchet:
        check_ratchet(manifest, True)
        return 0

    try:
        if args.show:
            show(model, args.show)
            return 0

        if args.list_undeclared or args.triage:
            shaped = model.must_classify()
            if args.triage:
                for name in sorted(set(manifest.get("unreviewed", []))):
                    print("%s\t%s" % (name, ",".join(shaped.get(name, ["<STALE>"]))))
                return 0
            known = (set(manifest["instruments"])
                     | set(manifest.get("not_instruments", {}))
                     | set(manifest.get("unreviewed", [])))
            for name, why in sorted(shaped.items()):
                if name not in known:
                    print("%s\t%s" % (name, ",".join(why)))
            return 0

        problems, unverified, derived, underived = audit(model, manifest)

        if args.rewrite_baseline:
            if not args.i_know_this_erases_the_drift_signal:
                print("--rewrite-baseline overwrites the declarations with whatever "
                      "the source currently says, which DESTROYS the drift signal "
                      "this tool exists to produce. If an audit is red, fix the code "
                      "or review the row by hand; regenerate only when you have "
                      "already read the diff. Re-run with "
                      "--i-know-this-erases-the-drift-signal.", file=sys.stderr)
                return 2
            rewrite_baseline(model, manifest, args.manifest)
            print("rewrote %s" % args.manifest)
            return 0

        if args.emit:
            emit_markdown(model, manifest, derived)
            return 0
    except (LSM.SourceModelError, AuditError) as exc:
        print("lane-visibility-audit: STRUCTURAL FAILURE: %s" % exc, file=sys.stderr)
        print("lane-visibility-audit: this is NOT a passing audit -- nothing was "
              "checked.", file=sys.stderr)
        return 2

    print("lane-visibility-audit: dispatcher %s at lines %d-%d; lanes %s"
          % (DISPATCHER_NAME, model.line(model.dispatcher.start),
             model.line(model.dispatcher.end),
             ", ".join("%s[%d-%d]" % (k, model.line(v[0]), model.line(v[1]))
                       for k, v in model.lane_bounds.items())))
    print("lane-visibility-audit: %d observers bank(s) derived from %s(): %s"
          % (len(model.observer_regions), OBSERVER_GUARD,
             ", ".join("%d-%d" % (model.line(a), model.line(b))
                       for a, b in model.observer_regions)))

    total = len(manifest["instruments"])
    n_unver = len(unverified)
    print("lane-visibility-audit: %d/%d declarations FULLY DERIVED from source; "
          "%d carry UNVERIFIED components (listed below, every run)"
          % (total - n_unver, total, n_unver))
    for name in sorted(unverified):
        for reason in unverified[name]:
            print("  UNVERIFIED %s: %s" % (name, reason))
    excluded = sorted(manifest.get("not_instruments", {}))
    print("lane-visibility-audit: EXCLUDED by reasoned opt-out (%d): %s"
          % (len(excluded), ", ".join(excluded) if excluded else "<none>"))
    backlog = sorted(set(manifest.get("unreviewed", [])))
    print("lane-visibility-audit: UNREVIEWED backlog (%d): symbols that match the "
          "discovery predicate and have NEVER been lane-audited. A reading from any "
          "of these is NOT lane-checked -- run --triage to list them. A symbol in "
          "none of the three buckets FAILS this audit." % len(backlog))
    print("lane-visibility-audit: NOT AUDITED: anything reached through a function "
          "pointer, virtual dispatch, or a macro -- this tool cannot see those calls, "
          "so an empty result is not proof that none exist.")

    dom_declared = sorted(n for n, d in manifest["instruments"].items()
                          if d.get("domain") is not None)
    dom_deferred = sorted(set(manifest.get("domain_deferred", [])))
    print("lane-visibility-audit: DOMAIN declared %d/%d; DEFERRED %d. An instrument "
          "in the deferral list has NO machine-checked statement of what it counts, "
          "at what granularity, or how it arms -- the three error classes no "
          "liveness witness catches. The list can only shrink."
          % (len(dom_declared), total, len(dom_deferred)))
    if dom_deferred:
        print("  DOMAIN-DEFERRED: %s" % ", ".join(dom_deferred))
    print("lane-visibility-audit: UNDERIVED domain fields (prose; NOT checked "
          "against source -- read them, do not trust them):")
    if not underived:
        print("  <none>")
    for name in sorted(underived):
        for line in underived[name]:
            print("  UNDERIVED %s: %s" % (name, line))

    print("lane-visibility-audit: BACKLOG RATCHET -- these two buckets may shrink, "
          "never grow (%s):" % os.path.basename(RATCHET))
    ratchet_ok = check_ratchet(manifest, False)

    if problems:
        print("lane-visibility-audit: %d DECLARATION DRIFT(S)" % len(problems))
        for p in problems:
            print("  DRIFT %s" % p)
        print("lane-visibility-audit: an instrument whose declaration does not match "
              "its derived call sites is measuring something other than what its "
              "consumers believe.")
    else:
        print("lane-visibility-audit: all %d declared instruments match their derived "
              "call sites, hosts and gating" % total)
    # Two independent verdicts, one exit code. Both are named above, so a red run
    # always says WHICH gate is red rather than leaving the reader to guess.
    return 1 if (problems or not ratchet_ok) else 0


if __name__ == "__main__":
    sys.exit(main())
