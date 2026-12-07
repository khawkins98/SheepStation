"""#2017: the VM-off e2e runners' reading of the [HLE-GUEST-SPAN] exit REPORT.

The row format is pinned against the emulator's own fprintf in
SheepShaver/src/machine/hle_guest_span.cpp, so a format change there that this
parser would silently stop matching (every site absent -> "ABSENT") fails here.
"""
from pathlib import Path
import re

from sse2e import hle_span

ROW = ("[HLE-GUEST-SPAN] REPORT site={site} calls={calls} served={served} translated=0 "
       "refused={refused} above-ram=0 above-ram-served=0 pagewise=0")


def _log(*rows):
    return "\n".join(["[BOOT] idle", *rows, "[NVRAM] PRAM settings preserved"])


def test_clean_report_passes():
    log = _log(ROW.format(site="checkload-native", calls=24, served=24, refused=0),
               ROW.format(site="disk-prime-buf", calls=900, served=900, refused=0))
    rep = hle_span.parse(log)
    assert rep.present and not rep.none
    assert (rep.calls, rep.refused) == (924, 0)
    assert hle_span.refusal_error(log) is None
    assert "refused=0" in rep.summary()


def test_any_refusal_fails_and_names_the_site():
    log = _log(ROW.format(site="checkload-native", calls=24, served=23, refused=1),
               ROW.format(site="disk-prime-buf", calls=9, served=9, refused=0))
    err = hle_span.refusal_error(log)
    assert err is not None
    assert "refused 1 span" in err and "checkload-native" in err
    assert "disk-prime-buf" not in err


def test_absent_report_is_not_zero():
    err = hle_span.refusal_error(_log())
    assert err is not None and "ABSENT" in err and "not zero" in err


def test_none_line_is_present_but_not_a_count():
    log = _log("[HLE-GUEST-SPAN] REPORT NONE: no #1958 site was called on this run")
    rep = hle_span.parse(log)
    assert rep.present and rep.none and rep.refused == 0
    assert hle_span.refusal_error(log) is None
    assert "not a zero count" in rep.summary()


def test_witness_lines_are_not_report_rows():
    log = _log("[HLE-GUEST-SPAN] site=disk-prime-buf mode=span addr=00001000 len=512 "
               "verdict=REFUSED reason=mmio pa=00000000 arch=-1 pagewise=0 n=1")
    assert not hle_span.parse(log).present


def test_row_format_matches_the_emulator_printer():
    src = (Path(__file__).resolve().parents[2] / "src/machine/hle_guest_span.cpp").read_text()
    m = re.search(r'"\[HLE-GUEST-SPAN\] REPORT site=%s calls=%llu served=%llu "\s*'
                  r'"translated=%llu refused=%llu above-ram=%llu above-ram-served=%llu "\s*'
                  r'"pagewise=%llu\\n"', src)
    assert m, "the REPORT printer changed; update hle_span._ROW and this pin together"
    assert "[HLE-GUEST-SPAN] REPORT NONE:" in src
