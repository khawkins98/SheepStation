#!/usr/bin/env python3
"""Validate registered claim-reference markers; untagged prose is UNMEASURED."""
import json, re, subprocess, sys
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]
REG = ROOT / "tools/claim-reference-registry.json"
MARKER_TEXT = "CLAIM" + "-REF:"
MARKER = re.compile(MARKER_TEXT + r"\s+([A-Z0-9-]+)\s+status=([A-Z_]+)")
HEADING = re.compile(r"^### `([^`]+)` — .*?(PARTLY WITHDRAWN|WITHDRAWN|REFUTED|SUPPORTED|CONFIRMED)", re.M)
TABLE_ROW = re.compile(r"^\|\s*`([A-Z0-9-]+)`\s*\|.*?\|\s*\*\*WITHDRAWN \(the count\); the method limit is CONFIRMED\*\*\s*\|", re.M)
TABLE_ROW_CANDIDATE = re.compile(r"^\|\s*`([A-Z0-9-]+)`\s*\|.*\|.*\|$", re.M)
INDEX_POINTER = "Structured record below."
STATUS_WORD = re.compile(r"PARTLY WITHDRAWN|WITHDRAWN|REFUTED|SUPPORTED|CONFIRMED")
def fail(msg): print(f"claim-references: FAIL {msg}", file=sys.stderr); return 1
def index_row_summarises(line, heading_status):
    """True when a claim-index row only points at its heading and agrees with it.

    Why: most ledger claims have BOTH an index-table row (the one-line summary,
    whose last cell is "Structured record below.") and a `### ` heading that owns
    the status.  Before #1572's second pass, registering such a claim failed as
    "malformed canonical table-row authority", so three withdrawn claims could not
    be machine-checked at all.  The heading stays the ONLY authority; the index row
    is accepted as a summary only if its verdict cell names the SAME status word
    first.  What this does NOT do: it never lets a table row set or change a status,
    and a summary row that disagrees with its heading (for example "SUPPORTED" or a
    bare "WITHDRAWN" under a PARTLY WITHDRAWN heading) still fails closed.
    """
    cells = [c.strip() for c in line.strip().strip("|").split("|")]
    if len(cells) < 4 or cells[-1] != INDEX_POINTER:
        return False
    word = STATUS_WORD.search(cells[-2])
    return bool(word) and word.group(0).replace(" ", "_") == heading_status
def ledger_statuses(ledger, registered):
    """Read the two canonical ledger authority shapes, refusing loose table rows.

    Headings carry most claims.  The 1695 count is intentionally a table row: its
    exact status preserves the historical fact that the method limit still stands.
    Accepting a broad substring here would turn a malformed or reworded authority
    into a silent status change, so only that established row spelling maps to
    WITHDRAWN.  A heading-owned claim's index row is read only as a summary that
    must agree with its heading (see index_row_summarises).
    """
    statuses = {}
    for cid, raw in HEADING.findall(ledger):
        if cid in statuses: raise ValueError(f"duplicate ledger id {cid}")
        statuses[cid] = raw.replace(" ", "_")
    headed = dict(statuses)
    for line in ledger.splitlines():
        candidate = TABLE_ROW_CANDIDATE.match(line)
        if not candidate:
            continue
        cid = candidate.group(1)
        match = TABLE_ROW.match(line)
        if not match:
            if cid in registered:
                if cid in headed and index_row_summarises(line, headed[cid]):
                    continue
                raise ValueError(f"malformed canonical table-row authority for {cid}")
            continue
        if cid in statuses: raise ValueError(f"duplicate ledger id {cid}")
        statuses[cid] = "WITHDRAWN"
    return statuses
def main(root=ROOT, registry=REG):
    try: cfg=json.loads(registry.read_text()); ledger=(root/cfg["ledger"]).read_text()
    except (OSError, ValueError, KeyError) as e: return fail(f"input unavailable: {e}")
    if cfg.get("scope") != "tagged_references_only": return fail("registry scope must be tagged_references_only")
    if cfg.get("untagged_prose") != "UNMEASURED": return fail("registry must keep untagged prose UNMEASURED")
    claims=cfg.get("claims", {})
    if not claims: return fail("registry has zero claims")
    try: headings=ledger_statuses(ledger, claims)
    except ValueError as e: return fail(str(e))
    # #1572 item 2, the WITHDRAWN ratchet.  Technical: every ledger heading whose status is
    # WITHDRAWN or PARTLY_WITHDRAWN must have a registry entry, or an `exempt_withdrawn` entry
    # with a non-blank reason.  Plain terms: without this, a new withdrawal can land in the
    # ledger while its restatements elsewhere keep teaching the old conclusion -- five did
    # between 2026-09-22 and 2026-09-29 before anyone noticed.  What this does NOT establish:
    # that every restatement is tagged (untagged prose stays UNMEASURED); REFUTED and SUPPORTED
    # headings are not ratcheted, because #1572 scoped the ratchet to withdrawals.
    exempt=cfg.get("exempt_withdrawn", {})
    if not isinstance(exempt, dict): return fail("exempt_withdrawn must be an object of id -> reason")
    for cid, reason in exempt.items():
        if cid in claims: return fail(f"{cid} is both registered and exempt")
        if cid not in headings: return fail(f"exempt id {cid} is not a ledger id")
        if not isinstance(reason, str) or not reason.strip(): return fail(f"exemption for {cid} needs a reason")
    for cid, status in headings.items():
        if status in ("WITHDRAWN", "PARTLY_WITHDRAWN") and cid not in claims and cid not in exempt:
            return fail(f"ledger id {cid} is {status} but has no registry entry or exemption "
                        f"(#1572 ratchet: register it with its restating files, or exempt it with a reason)")
    expected={}
    for cid, record in claims.items():
        if cid not in headings: return fail(f"missing ledger id {cid}")
        if record.get("status") != headings[cid]: return fail(f"registry status for {cid} differs from ledger {headings[cid]}")
        refs=record.get("required_references", [])
        if not refs: return fail(f"zero required references for {cid}")
        for rel in refs: expected[(cid,rel)]=record["status"]
    probe=subprocess.run(["git","-C",str(root),"grep","-Il","-e",MARKER_TEXT,"--"], capture_output=True, text=True, timeout=60)
    if probe.returncode not in (0,1): return fail(f"cannot discover tagged files: git grep exit {probe.returncode}")
    paths=set(probe.stdout.splitlines()) | {rel for _,rel in expected}
    found={}
    for rel in sorted(paths):
        path=root/rel
        try: text=path.read_text(errors="strict")
        except (OSError,UnicodeError) as e: return fail(f"cannot read tagged/required file {rel}: {e}")
        parsed=MARKER.findall(text)
        if text.count(MARKER_TEXT) != len(parsed): return fail(f"malformed claim-reference marker in {rel}")
        for cid,status in parsed:
            key=(cid,rel)
            if cid not in claims: return fail(f"unknown tagged id {cid} in {rel}")
            if key in found: return fail(f"duplicate marker for {cid} in {rel}")
            found[key]=status
            if status != headings[cid]: return fail(f"stale status {status} for {cid} in {rel}; ledger={headings[cid]}")
    missing=sorted(set(expected)-set(found))
    extra=sorted(set(found)-set(expected))
    if missing: return fail("missing required marker(s): "+", ".join(f"{i}@{p}" for i,p in missing))
    if extra: return fail("unregistered marker location(s): "+", ".join(f"{i}@{p}" for i,p in extra))
    print(f"claim-references: PASS claims={len(claims)} tagged_references={len(found)} scope=tagged_references_only untagged_prose=UNMEASURED")
    return 0
if __name__ == '__main__': raise SystemExit(main())
