"""Pure-stdlib journal validators for OpenGL indexed and interleaved-pair probes.

Shared between the live 9.2.2 runner (`run_opengl_correctness_922.py`) and offline
unit tests (`SheepShaver/tools/tests/test_opengl_correctness.py`).

No MCP or Guest Agent imports; consumes only deterministic guest journals and
host-observed boot.log witness lines.
"""
from __future__ import annotations

import re

PAIR_UNINTERRUPTED_LINES = (
    "pair frame=0 port=0 rgb=ffff,0000,0000",
    "pair frame=0 port=1 rgb=0000,ffff,0000",
    "pair frame=1 port=0 rgb=0000,0000,ffff",
    "pair frame=1 port=1 rgb=ffff,ffff,0000",
)

PAIR_INTERLEAVED_STEPS = (
    (0, "A0/B0", "ffff,0000,0000", "0000,ffff,0000"),
    (1, "A1/B0", "0000,0000,ffff", "0000,ffff,0000"),
    (2, "A1/B1", "0000,0000,ffff", "ffff,ffff,0000"),
    (3, "A1/B2", "0000,0000,ffff", "0000,ffff,ffff"),
    (4, "A2/B2", "ffff,0000,ffff", "0000,ffff,ffff"),
)

PAIR_DELAYED_LINES = (
    (0, "A0/B0", 0, "ffff,0000,0000", 1),
    (0, "A0/B0", 1, "0000,ffff,0000", 1),
    # Step 1 (A1/B0) has left update delayed, so port 0 stays at A0 and MUST fail.
    (1, "A1/B0", 0, "ffff,0000,0000", 0),
    (1, "A1/B0", 1, "0000,ffff,0000", 1),
    (2, "A1/B1", 0, "ffff,0000,0000", 0),
    (2, "A1/B1", 1, "ffff,ffff,0000", 1),
    (3, "A1/B2", 0, "ffff,0000,0000", 0),
    (3, "A1/B2", 1, "0000,ffff,ffff", 1),
    # Step 4 (A2/B2) applies A2 normally so the final pair AGREES.
    (4, "A2/B2", 0, "ffff,0000,ffff", 1),
    (4, "A2/B2", 1, "0000,ffff,ffff", 1),
)

_INDEXED_BASE_CASES = (
    ("imm_a", "immediate"),
    ("imm_b", "immediate"),
    ("imm_c", "immediate"),
    ("imm_ab_col", "immediate"),
    ("idx_u16_a", "indexed-u16"),
    ("idx_u8_a", "indexed-u8"),
    ("idx_u32_a", "indexed-u32"),
    ("draw_arrays_a", "draw-arrays"),
    ("idx_varied_b", "indexed-u16"),
    ("idx_varied_c", "indexed-u16"),
    ("idx_discontig_b", "indexed-discontig"),
    ("idx_discontig_c", "indexed-discontig"),
    ("idx_strided_b", "indexed-strided"),
)

_INDEXED_CVA_CASES = (
    ("idx_cva_locked_a", "indexed-cva-locked"),
    ("idx_cva_rebind_col", "indexed-cva-rebind-col"),
    ("idx_cva_unlock_b", "indexed-cva-unlocked"),
    ("idx_cva_relock_b", "indexed-cva-relocked"),
    ("idx_cva_rebind_vtx_c", "indexed-cva-rebind-vtx"),
)

_CASE_RE = re.compile(
    r"^case=(?P<name>\S+) path=(?P<path>\S+) status=(?P<status>pass|fail) "
    r"diff=(?P<diff>\d+) max_d=(?P<max_d>\d+) bad_samples=(?P<bad_samples>\d+) "
    r"err=(?P<err>[0-9a-fA-F]+) tail=(?P<tail>[01]) hash=(?P<hash>[0-9a-f]{16})$"
)

_DISCONTIG_RE = re.compile(
    r"^discontig-geom vtx_pg=(?P<v0>[0-9a-f]+)-(?P<v1>[0-9a-f]+) "
    r"col_pg=(?P<c0>[0-9a-f]+)-(?P<c1>[0-9a-f]+) "
    r"idx_pg=(?P<i0>[0-9a-f]+)-(?P<i1>[0-9a-f]+) "
    r"cross=(?P<xv>[01]),(?P<xc>[01]),(?P<xi>[01]) gap_pages=(?P<gap>\d+)$"
)

_STALE_LOCKED_RE = re.compile(
    r"^cva_stale_locked path=indexed-cva-stale-locked status=(?P<status>pass|fail) "
    r"diff_vs_a=(?P<da>\d+) diff_vs_b=(?P<db>\d+) err=(?P<err>[0-9a-fA-F]+) tail=(?P<tail>[01])$"
)

_HOSTED_OPEN = (
    "getmemfragment=0",
    "findsymbol=0",
    "guest-query=2048",
    "triangle-metadata=pass agl=1.1 gpu=1 memory=33554432 depth=16 stencil=0 strings=1 lights=8",
)


_SPACED_KEYS = frozenset({"route_vendor", "route_renderer", "route_version", "route_extensions"})


def parse_kv_lines(journal: str) -> dict[str, str]:
    """Return single-token key=value lines plus known spaced metadata keys."""
    out: dict[str, str] = {}
    for line in journal.splitlines():
        if "=" not in line:
            continue
        k, v = line.split("=", 1)
        if " " not in line or k in _SPACED_KEYS:
            if k in out:
                raise RuntimeError(f"duplicate key {k!r} in journal")
            out[k] = v
    return out


def validate_indexed_journal(
    journal: str,
    *,
    expect_route: str,
    expect_cva: bool,
) -> dict[str, object]:
    """Validate an `OpenGLIndexedProbe` journal strictly against route and CVA expectations."""
    if expect_route not in ("apple-gl", "hosted-gl"):
        raise ValueError(f"unsupported expect_route: {expect_route!r}")
    lines = journal.splitlines()
    if not lines or lines[0] != "app-entry" or lines[-1] != "app-exit":
        raise RuntimeError("incomplete OpenGLIndexedProbe lifecycle (missing app-entry/app-exit)")
    if "app-entry" in lines[1:] or "app-exit" in lines[:-1]:
        raise RuntimeError("duplicate app-entry/app-exit in OpenGLIndexedProbe journal")

    kv = parse_kv_lines(journal)
    if kv.get("gl-load") != "pass":
        raise RuntimeError(f"gl-load failed: {kv.get('gl-load')!r}")
    if kv.get("indexed-probe") != "pass":
        raise RuntimeError(f"indexed-probe did not pass: {kv.get('indexed-probe')!r}")

    route_line = [ln for ln in lines if ln.startswith("route_class=")]
    if len(route_line) != 1:
        raise RuntimeError(f"expected exactly 1 route_class line, got {route_line}")
    rm = re.fullmatch(r"route_class=(apple-gl|hosted-gl|other) route_cva_ext=([01])", route_line[0])
    if not rm:
        raise RuntimeError(f"malformed route_class line: {route_line[0]!r}")
    route_class, cva_ext_raw = rm.group(1), rm.group(2)
    cva_ext = cva_ext_raw == "1"
    if route_class != expect_route:
        raise RuntimeError(f"route mismatch: expected {expect_route!r}, got {route_class!r}")
    if cva_ext != expect_cva:
        raise RuntimeError(f"CVA extension mismatch: expected {int(expect_cva)}, got {int(cva_ext)}")

    vendor = kv.get("route_vendor", "")
    if expect_route == "hosted-gl" and vendor != "SheepStation":
        raise RuntimeError(f"expected SheepStation vendor on hosted-gl, got {vendor!r}")
    if expect_route == "apple-gl" and "Apple" not in vendor:
        raise RuntimeError(f"expected Apple vendor on apple-gl, got {vendor!r}")

    exts = kv.get("route_extensions", "").split()
    has_cva_token = "GL_EXT_compiled_vertex_array" in exts
    if has_cva_token != expect_cva:
        raise RuntimeError(
            f"GL_EXTENSIONS mismatch for CVA={int(expect_cva)}: {kv.get('route_extensions', '')!r}"
        )

    # Discontiguous guest-page check.
    dlines = [ln for ln in lines if ln.startswith("discontig-geom ")]
    if len(dlines) != 1:
        raise RuntimeError(f"expected 1 discontig-geom line, got {dlines}")
    dm = _DISCONTIG_RE.fullmatch(dlines[0])
    if not dm:
        raise RuntimeError(f"malformed discontig-geom line: {dlines[0]!r}")
    v0, v1 = int(dm.group("v0"), 16), int(dm.group("v1"), 16)
    c0, c1 = int(dm.group("c0"), 16), int(dm.group("c1"), 16)
    i0, i1 = int(dm.group("i0"), 16), int(dm.group("i1"), 16)
    if (dm.group("xv"), dm.group("xc"), dm.group("xi")) != ("1", "1", "1"):
        raise RuntimeError(f"discontiguous arrays did not cross page boundaries: {dlines[0]}")
    if v0 == v1 or c0 == c1 or i0 == i1:
        raise RuntimeError(f"page range did not actually span two pages: {dlines[0]}")
    if not ({v0, v1}.isdisjoint({c0, c1}) and {v0, v1}.isdisjoint({i0, i1}) and {c0, c1}.isdisjoint({i0, i1})):
        raise RuntimeError(f"vertex/color/index pages overlap: {dlines[0]}")
    if int(dm.group("gap")) < 1:
        raise RuntimeError(f"expected gap_pages >= 1: {dlines[0]}")

    # Negative controls: changed-vertex and stale-array must both pass (i.e. detect non-zero diff).
    ch_lines = [ln for ln in lines if ln.startswith("negctrl_changed_vtx=")]
    if len(ch_lines) != 1:
        raise RuntimeError(f"expected 1 negctrl_changed_vtx line, got {ch_lines}")
    chm = re.fullmatch(r"negctrl_changed_vtx=pass diff_vs_a=(\d+)", ch_lines[0])
    if not chm or int(chm.group(1)) <= 0:
        raise RuntimeError(f"changed-vertex negative control failed: {ch_lines[0]!r}")

    st_lines = [ln for ln in lines if ln.startswith("negctrl_stale_array=")]
    if len(st_lines) != 1:
        raise RuntimeError(f"expected 1 negctrl_stale_array line, got {st_lines}")
    stm = re.fullmatch(r"negctrl_stale_array=pass diff_a_vs_b=(\d+)", st_lines[0])
    if not stm or int(stm.group(1)) <= 0:
        raise RuntimeError(f"stale-array negative control failed: {st_lines[0]!r}")

    dist_lines = [ln for ln in lines if ln.startswith("ref-distinct=")]
    if len(dist_lines) != 1 or not dist_lines[0].startswith("ref-distinct=pass "):
        raise RuntimeError(f"reference distinctness failed: {dist_lines}")

    # Parse every case=... line and verify exact path, pass, zero diff, zero errors, tail=1.
    expected_cases = list(_INDEXED_BASE_CASES)
    if expect_cva:
        expected_cases.extend(_INDEXED_CVA_CASES)
    cases: dict[str, dict[str, object]] = {}
    for ln in lines:
        if ln.startswith("case="):
            cm = _CASE_RE.fullmatch(ln)
            if not cm:
                raise RuntimeError(f"malformed case line: {ln!r}")
            name = cm.group("name")
            if name in cases:
                raise RuntimeError(f"duplicate case {name!r}")
            if (
                cm.group("status") != "pass"
                or int(cm.group("diff")) != 0
                or int(cm.group("max_d")) != 0
                or int(cm.group("bad_samples")) != 0
                or int(cm.group("err"), 16) != 0
                or cm.group("tail") != "1"
            ):
                raise RuntimeError(f"case failed: {ln!r}")
            cases[name] = {
                "path": cm.group("path"),
                "hash": cm.group("hash"),
                "diff": int(cm.group("diff")),
            }

    if list(cases.keys()) != [n for n, _ in expected_cases]:
        raise RuntimeError(
            f"unexpected case sequence: got {list(cases.keys())}, expected {[n for n, _ in expected_cases]}"
        )
    for name, exp_path in expected_cases:
        if cases[name]["path"] != exp_path:
            raise RuntimeError(f"case {name} ran wrong path: got {cases[name]['path']!r}, expected {exp_path!r}")

    # Within-route pixel hash equivalence: indexed/draw-arrays/discontig/strided/CVA must match immediate refs.
    ref_a = cases["imm_a"]["hash"]
    ref_b = cases["imm_b"]["hash"]
    ref_c = cases["imm_c"]["hash"]
    ref_ab_col = cases["imm_ab_col"]["hash"]
    if len({ref_a, ref_b, ref_c, ref_ab_col}) != 4:
        raise RuntimeError("reference frame hashes are not mutually distinct")
    for name in ("idx_u16_a", "idx_u8_a", "idx_u32_a", "draw_arrays_a"):
        if cases[name]["hash"] != ref_a:
            raise RuntimeError(f"{name} hash {cases[name]['hash']} != imm_a {ref_a}")
    for name in ("idx_varied_b", "idx_discontig_b", "idx_strided_b"):
        if cases[name]["hash"] != ref_b:
            raise RuntimeError(f"{name} hash {cases[name]['hash']} != imm_b {ref_b}")
    for name in ("idx_varied_c", "idx_discontig_c"):
        if cases[name]["hash"] != ref_c:
            raise RuntimeError(f"{name} hash {cases[name]['hash']} != imm_c {ref_c}")

    stale_locked_info: dict[str, int] | None = None
    if expect_cva:
        if kv.get("cva_bind") != "pass":
            raise RuntimeError(f"cva_bind failed: {kv.get('cva_bind')!r}")
        if "cva_cases" in kv:
            raise RuntimeError(f"unexpected cva_cases skip when CVA expected: {kv['cva_cases']!r}")
        sl_lines = [ln for ln in lines if ln.startswith("cva_stale_locked ")]
        if len(sl_lines) != 1:
            raise RuntimeError(f"expected 1 cva_stale_locked line, got {sl_lines}")
        slm = _STALE_LOCKED_RE.fullmatch(sl_lines[0])
        if not slm or slm.group("status") != "pass" or int(slm.group("err"), 16) != 0 or slm.group("tail") != "1":
            raise RuntimeError(f"cva_stale_locked failed: {sl_lines[0]!r}")
        da, db = int(slm.group("da")), int(slm.group("db"))
        if expect_route == "hosted-gl" and not (da == 0 and db > 0):
            raise RuntimeError(f"Hosted GL CVA cache did not hit stale Set A positions: da={da} db={db}")
        stale_locked_info = {"diff_vs_a": da, "diff_vs_b": db}
        if cases["idx_cva_locked_a"]["hash"] != ref_a:
            raise RuntimeError("idx_cva_locked_a hash != imm_a")
        if cases["idx_cva_rebind_col"]["hash"] != ref_ab_col:
            raise RuntimeError("idx_cva_rebind_col hash != imm_ab_col")
        if cases["idx_cva_unlock_b"]["hash"] != ref_b:
            raise RuntimeError("idx_cva_unlock_b hash != imm_b")
        if cases["idx_cva_relock_b"]["hash"] != ref_b:
            raise RuntimeError("idx_cva_relock_b hash != imm_b")
        if cases["idx_cva_rebind_vtx_c"]["hash"] != ref_c:
            raise RuntimeError("idx_cva_rebind_vtx_c hash != imm_c")
    else:
        if kv.get("cva_cases") != "skipped_not_advertised":
            raise RuntimeError(f"expected cva_cases=skipped_not_advertised, got {kv.get('cva_cases')!r}")
        if any(ln.startswith("cva_stale_locked ") for ln in lines):
            raise RuntimeError("unexpected cva_stale_locked line when CVA is off")

    expected_swaps = 19 if expect_cva else 13
    if int(kv.get("swaps", "-1")) != expected_swaps:
        raise RuntimeError(f"expected swaps={expected_swaps}, got {kv.get('swaps')!r}")

    samples: dict[str, str] = {}
    for ln in lines:
        if ln.startswith("samples="):
            sm = re.fullmatch(r"samples=(\S+) (t0=[0-9a-f]{6} t1=[0-9a-f]{6} t2=[0-9a-f]{6} t3=[0-9a-f]{6})", ln)
            if sm:
                samples[sm.group(1)] = sm.group(2)

    return {
        "route_class": route_class,
        "vendor": vendor,
        "renderer": kv.get("route_renderer", ""),
        "cva_ext": cva_ext,
        "swaps": expected_swaps,
        "hashes": {
            "imm_a": ref_a,
            "imm_b": ref_b,
            "imm_c": ref_c,
            "imm_ab_col": ref_ab_col,
        },
        "samples": samples,
        "changed_vtx_diff_vs_a": int(chm.group(1)),
        "stale_array_diff_a_vs_b": int(stm.group(1)),
        "cva_stale_locked": stale_locked_info,
        "discontig_geom": dlines[0],
    }


def compare_route_results(results: dict[str, dict[str, object]]) -> None:
    """Assert identical reference pixel hashes across Apple GL and Hosted GL runs."""
    if len(results) < 2:
        raise ValueError("need at least 2 route results to compare")
    names = sorted(results.keys())
    baseline_name = names[0]
    baseline_hashes = results[baseline_name]["hashes"]
    for name in names[1:]:
        if results[name]["hashes"] != baseline_hashes:
            raise RuntimeError(
                f"cross-route pixel hash mismatch between {baseline_name} and {name}: "
                f"{baseline_hashes} vs {results[name]['hashes']}"
            )


def validate_pair_interleaved_journal(journal: str) -> dict[str, object]:
    """Validate uninterrupted pair + interleaved A0/B0..A2/B2 + delayed-first negative control."""
    lines = journal.splitlines()
    first = 2 + len(_HOSTED_OPEN)
    last = len(lines) - 3
    if (
        last < first
        or lines[0] != "app-entry"
        or not re.fullmatch(r"entry-word=[0-9a-f]{8}", lines[1])
        or tuple(lines[2:first]) != _HOSTED_OPEN
        or tuple(lines[last:]) != ("triangle=pass", "closeconnection=0", "app-exit")
        or any("fail" in ln.lower() for ln in lines[:first])
        or any("fail" in ln.lower() for ln in lines[last:])
    ):
        raise RuntimeError("incomplete or failed OpenGLPairInterleavedProbe lifecycle journal")

    expected_body: list[str] = list(PAIR_UNINTERRUPTED_LINES)
    for step, label, exp_l, exp_r in PAIR_INTERLEAVED_STEPS:
        expected_body.append(f"pair-interleaved step={step} label={label} port=0 rgb={exp_l} ok=1")
        expected_body.append(f"pair-interleaved step={step} label={label} port=1 rgb={exp_r} ok=1")
    expected_body.append("pair-interleaved-summary ok=1 failed_step=-1 final_agreed=1")
    for step, label, port, rgb, matched in PAIR_DELAYED_LINES:
        expected_body.append(f"pair-delayed step={step} label={label} port={port} rgb={rgb} ok={matched}")
    expected_body.append("pair-delayed-negctrl=pass ok=0 failed_step=1 final_agreed=1")

    actual_body = lines[first:last]
    if actual_body != expected_body:
        for idx, (got, exp) in enumerate(zip(actual_body, expected_body)):
            if got != exp:
                raise RuntimeError(
                    f"interleaved pair mismatch at body line {idx}: got {got!r}, expected {exp!r}"
                )
        raise RuntimeError(
            f"interleaved pair line count mismatch: got {len(actual_body)}, expected {len(expected_body)}"
        )

    return {
        "uninterrupted_lines": len(PAIR_UNINTERRUPTED_LINES),
        "interleaved_steps": [s[1] for s in PAIR_INTERLEAVED_STEPS],
        "delayed_negctrl_failed_step": 1,
        "delayed_negctrl_final_agreed": True,
    }
