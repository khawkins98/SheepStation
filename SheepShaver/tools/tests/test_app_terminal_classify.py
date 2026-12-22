#!/usr/bin/env python3
import subprocess
import tempfile
from pathlib import Path

TOOL = Path(__file__).resolve().parents[1] / "diagnostics" / "ss-app-terminal-classify.py"
SOURCE = (Path(__file__).resolve().parents[2] /
          "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text()
APP = "app0=07444320 app1=44656d6f"
SUMMARY = ("[EXIT-TO-SHELL-SUMMARY] armed=1 live=9 readable=9 aline=2 "
           "dm_lost=0 exception_dropped=0 positive_control=PASS vector_source=r6-format-vector-prepush\n")
REQUEST = f"[APP-DISPLAY-REQUEST] seq=1 {APP} selector=00000001 pc=00123456\n"
RESULT_ZERO = (f"[APP-DISPLAY-RESULT] seq=1 {APP} selector=00000001 "
               "result=00000000 pc=00123458\n")
EXCEPTION = (f"[APP-TERMINAL-EXCEPTION] seq=1 {APP} vector=4 "
             "vector_source=r6-format-vector-prepush fault_pc=00123456 a7=00130000 r6=00000010 r7=00000010 "
             "bpc=6806d7cc\n")


def run(body):
    with tempfile.NamedTemporaryFile("w", delete=False) as f:
        f.write(body)
        path = f.name
    return subprocess.run([str(TOOL), path, "--app0", "07444320", "--app1", "44656d6f"],
                          text=True, capture_output=True, timeout=120)


def assert_unmeasured(body, reason):
    r = run(body)
    assert r.returncode == 2, (body, r.stdout, r.stderr)
    assert f"reason={reason}" in r.stdout, (body, r.stdout)
    assert "verdict=UNMEASURED" in r.stdout, (body, r.stdout)
    assert not r.stderr, (body, r.stderr)


r = run(SUMMARY + REQUEST + RESULT_ZERO +
        f"[EXIT-TO-SHELL] hit=1 {APP}\n")
assert r.returncode == 0 and "DELIBERATE_EXIT_TO_SHELL" in r.stdout, r.stdout
r = run(SUMMARY + REQUEST + RESULT_ZERO +
        REQUEST.replace("seq=1", "seq=3") +
        RESULT_ZERO.replace("seq=1", "seq=3") +
        f"[EXIT-TO-SHELL] hit=1 {APP}\n")
assert r.returncode == 0 and "requests=2 results=2" in r.stdout, r.stdout
r = run(SUMMARY + REQUEST +
        f"[APP-DISPLAY-RESULT] seq=1 {APP} selector=00000001 " +
        "result=ffffffef pc=00123458\n" +
        f"[EXIT-TO-SHELL] hit=1 {APP}\n")
assert r.returncode == 0, r.stdout
assert "LATEST_DISPLAY_ERROR_PRECEDES_EXIT_TO_SHELL" in r.stdout, r.stdout
assert "exceptions=0" in r.stdout, r.stdout
r = run(SUMMARY + EXCEPTION)
assert r.returncode == 0 and "EXCEPTION" in r.stdout, r.stdout
for old_summary in (SUMMARY.replace(" vector_source=r6-format-vector-prepush", ""),
                    SUMMARY.replace("vector_source=r6-format-vector-prepush", "vector_source=r7")):
    assert_unmeasured(old_summary + f"[EXIT-TO-SHELL] hit=1 {APP}\n", "invalid-vector-summary")
r = run(SUMMARY + EXCEPTION.replace("r6=00000010", "r6=0000e010").replace("r7=00000010", "r7=00000028"))
assert r.returncode == 0 and "EXCEPTION" in r.stdout, r.stdout
for invalid_vector in (
    EXCEPTION.replace("vector_source=r6-format-vector-prepush ", ""),
    EXCEPTION.replace("vector_source=r6-format-vector-prepush", "vector_source=r7"),
    EXCEPTION.replace("r6=00000010", "r6=00000008"),
    EXCEPTION.replace("r6=00000010", "r6=00000028"),
    EXCEPTION.replace("bpc=6806d7cc", "bpc=6806d7d0"),
    EXCEPTION.replace("vector=4", "vector=1"),
    EXCEPTION.replace("vector=4", "vector=10"),
    EXCEPTION.replace("vector=4", "vector=999"),
):
    assert_unmeasured(SUMMARY + invalid_vector, "invalid-vector-records")
    assert "source_status=INVALID-VECTOR" in run(SUMMARY + invalid_vector).stdout
r = run(f"[EXIT-TO-SHELL] hit=1 {APP}\n")
assert r.returncode == 2 and "UNMEASURED" in r.stdout, r.stdout
r = run(SUMMARY + f"[APP-DISPLAY-REQUEST] {APP} selector=00000001\n")
assert r.returncode == 2 and "malformed-display-records" in r.stdout, r.stdout
r = run(SUMMARY + REQUEST +
        f"[APP-DISPLAY-RESULT] seq=1 {APP} selector=00000001 pc=00123458\n")
assert r.returncode == 2 and "malformed-display-records" in r.stdout, r.stdout
r = run(SUMMARY + REQUEST +
        f"[APP-DISPLAY-RESULT] seq=1 {APP} selector=00000001 " +
        "result=not-hex pc=00123458\n")
assert r.returncode == 2 and "malformed-display-records" in r.stdout, r.stdout
adversarial_streams = (
    RESULT_ZERO + REQUEST,
    REQUEST + RESULT_ZERO.replace("seq=1", "seq=2"),
    REQUEST + RESULT_ZERO.replace("selector=00000001", "selector=00000002"),
    REQUEST + REQUEST + RESULT_ZERO + RESULT_ZERO,
    REQUEST + RESULT_ZERO + REQUEST + RESULT_ZERO,
    REQUEST + RESULT_ZERO +
        REQUEST.replace("seq=1", "seq=0") + RESULT_ZERO.replace("seq=1", "seq=0"),
    REQUEST + REQUEST.replace("seq=1", "seq=2") +
        RESULT_ZERO + RESULT_ZERO.replace("seq=1", "seq=2"),
)
for stream in adversarial_streams:
    assert_unmeasured(SUMMARY + stream + f"[EXIT-TO-SHELL] hit=1 {APP}\n",
                      "unjoined-display-transaction")
for bad_summary in (
    SUMMARY.replace("dm_lost=0", "dm_lost=not-decimal"),
    SUMMARY.replace("exception_dropped=0", ""),
    SUMMARY.replace("dm_lost=0", "dm_lost=bad dm_lost=0"),
    SUMMARY + SUMMARY,
):
    assert_unmeasured(bad_summary + f"[EXIT-TO-SHELL] hit=1 {APP}\n",
                      "malformed-summary-records")
for bad_stream in (
    REQUEST.replace("seq=1", "seq=bad seq=1") + RESULT_ZERO,
    REQUEST + RESULT_ZERO.replace("seq=1", "seq=bad seq=1"),
    REQUEST + RESULT_ZERO.replace("result=00000000",
                                  "result=not-hex result=00000000"),
):
    assert_unmeasured(SUMMARY + bad_stream + f"[EXIT-TO-SHELL] hit=1 {APP}\n",
                      "malformed-display-records")
for bad_exit in (
    f"[EXIT-TO-SHELL] hit=not-decimal {APP}\n",
    f"[EXIT-TO-SHELL] hit=bad hit=1 {APP}\n",
    "[EXIT-TO-SHELL] hit=1 app0=07444320\n",
    "[EXIT-TO-SHELL] hit=1 app0=07444320 app1=not-hex app1=44656d6f\n",
):
    assert_unmeasured(SUMMARY + REQUEST + RESULT_ZERO + bad_exit,
                      "malformed-exit-records")
assert_unmeasured(
    SUMMARY + EXCEPTION.replace("vector=4", "vector=bad vector=4"),
    "malformed-exception-records")
for bad_exception in (
    EXCEPTION.replace("seq=1", "seq=bad"),
    EXCEPTION.replace("vector=4", "vector=bad"),
    EXCEPTION.replace("app0=07444320 ", ""),
    EXCEPTION.replace("app1=44656d6f ", ""),
    EXCEPTION.replace("fault_pc=00123456 ", ""),
    EXCEPTION.replace("a7=00130000 ", ""),
    EXCEPTION.replace("r6=00000010 ", ""),
    EXCEPTION.replace("r7=00000010 ", ""),
    EXCEPTION.replace("bpc=6806d7cc", ""),
    EXCEPTION.replace("a7=00130000", "a7=not-hex"),
    f"[APP-TERMINAL-EXCEPTION] {APP} vector=4\n",
    EXCEPTION.replace("app1=44656d6f", "app1=short"),
):
    assert_unmeasured(SUMMARY + bad_exception,
                      "malformed-exception-records")
for fragment in ("opcode == 0xaadbu", "pc == s_exit_shell_dm_resume",
                 "bpc == 0x6806d7ccu",
                 "ns_m18_is_terminal_exception_vector(r->gpr[6])",
                 "vector_offset <= 36u", "opcode != 0xa9f4u",
                 "positive_control=%s"):
    assert fragment in SOURCE, fragment
print("PASS: app terminal classifier (new R6 source, old/mismatched refusal; 7 structural capture contracts)")
