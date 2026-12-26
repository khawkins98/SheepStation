"""RaveGlWitness-specific checks, independent of the GUI harness."""
from __future__ import annotations

import re

import test_testbench_io as tb_io

REQUIRED_RECEIPTS = (
    "NEG_CONTROL",
    "RAVE_GOURAUD",
    "RAVE_ZTEST",
    "RAVE_ALPHA",
    "RAVE_HAZE",
    "RAVE_T1555",
    "RAVE_T555",
    "RAVE_T8888",
    "GL_GOURAUD",
    "GL_ZTEST",
    "GL_ALPHA",
    "GL_FOG",
    "GL_TEX_NEAREST",
    "GL_TEX_BILINEAR",
    "GL_TEX_MIPMAP",
    "GL_TEX_WRAP_CLAMP",
    "GL_STRIP_FAN",
)

# rave_gl_witness.c zero-initializes the worst block and first bad pixel.
# A successful comparison never updates either. The negative control flips
# pixel (32,32) in a 64x64 image divided into 16x16 blocks.
_CLEAN_TAIL = "blk=(0,0):0 p0=(0,0):0,0,0/0,0,0"


def _valid_metrics(tag: str, detail: str) -> bool:
    if tag == "NEG_CONTROL":
        return detail == "bad=1 max=255 blk=(2,2):1"
    if not detail.endswith(" " + _CLEAN_TAIL):
        return False
    metrics = detail.removesuffix(" " + _CLEAN_TAIL)
    # The host can audit only the printed RAVE mean (rounded to hundredths).
    # GL reports bad/max pairs only. The guest owns the full-precision checks.
    if tag.startswith("RAVE_"):
        match = re.fullmatch(r"bad=0 max=([0-9]) mean=([0-9]\.[0-9]{2})", metrics)
        return bool(match and float(match[2]) <= min(4, int(match[1])))
    if tag.startswith("GL_"):
        match = re.fullmatch(
            r"hw_kat=0/([0-9]{1,2}) sw_kat=0/([0-9]{1,2}) hw_sw=0/([0-9]{1,2})",
            metrics,
        )
        return bool(match and all(int(value) <= 12 for value in match.groups()))
    return False


def verify_ati_journal(text: str) -> tuple[bool, tb_io.JournalParseResult, list[str]]:
    """Retain the common interrupt/failure checks and audit the ATI receipts."""
    _, parsed, errors = tb_io.verify_pixel_witness_journal(text, REQUIRED_RECEIPTS)
    seen = set()
    start = "INFO START RaveGlWitness win=64x64"
    summary = f"INFO SUMMARY passed={len(REQUIRED_RECEIPTS)} failed=0"
    lines = [line.strip() for line in text.splitlines() if line.strip()]
    # The 64x64 geometry fixes the location of the negative control. Do not
    # accept a second run or a conflicting summary as generic diagnostics.
    if not lines or lines[0] != start or lines[-1] != summary:
        errors.append("missing or inconsistent ATI start or summary")
    for line in lines[1:-1]:
        if line.split()[:2] in (["INFO", "START"], ["INFO", "SUMMARY"]):
            errors.append(f"unexpected ATI lifecycle record: {line}")
        if line.startswith(("INFO ", "FAIL ")):
            continue
        status, _, receipt = line.partition(" ")
        tag, _, detail = receipt.partition(" ")
        if status != "PASS" or tag not in REQUIRED_RECEIPTS:
            errors.append(f"unexpected ATI record: {line}")
            continue
        if tag in seen:
            errors.append(f"duplicate ATI PASS: {tag}")
        seen.add(tag)
        if not _valid_metrics(tag, detail):
            errors.append(f"inconsistent ATI metrics for {tag}: {detail}")
    return not errors, parsed, errors
