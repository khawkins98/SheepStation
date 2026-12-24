#!/usr/bin/env python3
"""#3040 offline selftest for passive Mach cycle sampler and GsR24Span tracking (no boot).

Exercises:
  1. Unit invariants (NS_TEST_JIT_GUEST_SAMPLER=1, sampler dir unset):
     - [JIT-FASTPATH] state=LIVE and NS_JIT_CONTENT_REUSE=1 effective=1 refused_by=none
     - Zero [CYCLE-SAMPLER] output when NS_GUEST_SAMPLER_DIR is unset
     - Byte-identical codegen with span capture off vs on (zero emitted ARM64 instructions)
     - Prologue, preload (x21), ra_evict, ra_load(24), cold ra_store(24) pending deferral to
       insn_code_end, mid-insn lmw eviction cancellation, 0x4E800020 blr shortcut GsWord,
       bclr/bcctr/bc diamonds, inline interp fallback, and entry spcflags poll diamond.
  2. Live Mach suspend sampler (NS_TEST_JIT_GUEST_SAMPLER=loop, NS_GUEST_SAMPLER_DIR=<tmpdir>):
     - Verifies schema=4 binary wire records (224-byte GsRow, 64-byte GsThreadRow)
     - Verifies arena samples capture live 68k r24 sentinels from x21 and [x20+96]
     - Verifies C++ host samples capture 16-frame FP stack walk and gs_regs_ptr->gpr[24]
     - Verifies zero bad_spans, non-zero spans, valid=1, and FASTPATH=LIVE + reuse=1 preserved.
"""
import argparse
import os
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROW_STRUCT = struct.Struct("<7Q16Q8IIBBH")
THREAD_STRUCT = struct.Struct("<8Q")
assert ROW_STRUCT.size == 224
assert THREAD_STRUCT.size == 64

GS_GENERATED = 1
GS_BLOCK = 2
GS_INSTRUCTION = 4
GS_READ_FAILED = 8
GS_MMIO_THUNK = 16
GS_RAM_STUB = 32
GS_SUSPENDED = 64
GS_R24_VALID = 128


def run_case(binary: Path, env: dict, out_log: Path) -> str:
    prefs = out_log.parent / "private.prefs"
    if not prefs.exists():
        prefs.write_text("nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n")
    home = out_log.parent / "home"
    home.mkdir(exist_ok=True)
    clean = {k: v for k, v in os.environ.items() if not k.startswith("NS_")}
    clean["HOME"] = str(home)
    clean.update(env)
    proc = subprocess.run([str(binary), "--config", str(prefs)], env=clean,
                          capture_output=True, text=True, timeout=120)
    text = proc.stdout + proc.stderr
    out_log.write_text(text)
    assert proc.returncode == 0, f"{out_log.name}: exit={proc.returncode}\n{text[-2000:]}"
    return text


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--binary", type=Path, required=True)
    ap.add_argument("--output", type=Path)
    args = ap.parse_args()
    if sys.platform != "darwin":
        print("METRIC guest_cycle_sampler=skipped (requires macOS Mach sampler)")
        return
    binary = args.binary.resolve()
    out = args.output or Path(tempfile.mkdtemp(prefix="guest-cycle-sampler-"))
    out.mkdir(parents=True, exist_ok=True)

    # 1. Unit invariant check with NS_GUEST_SAMPLER_DIR unset
    unit_text = run_case(binary, {
        "NS_TEST_HEX": "60000000",
        "NS_TEST_DUMP": "1",
        "NS_TEST_JIT": "1",
        "NS_TEST_JIT_GUEST_SAMPLER": "1",
    }, out / "unit.log")
    assert "[GUEST-SAMPLER-SELFTEST] PASS" in unit_text, unit_text[-2000:]
    assert "[CYCLE-SAMPLER]" not in unit_text, "sampler must stay silent when unset"
    reuse = re.search(r"\[JIT-CONTENT-REUSE\] requested=1 effective=1 refused_by=none", unit_text)
    assert reuse, ("content reuse must not be refused", unit_text[-2000:])
    assert "state=OFF" not in unit_text and "refused" not in reuse.group(0).replace("refused_by=none", ""), unit_text[-2000:]

    # 2. Live Mach sampler loop check with NS_GUEST_SAMPLER_DIR armed
    sampler_dir = out / "sampler"
    sampler_dir.mkdir(exist_ok=True)
    loop_text = run_case(binary, {
        "NS_TEST_HEX": "60000000",
        "NS_TEST_DUMP": "1",
        "NS_TEST_JIT": "1",
        "NS_TEST_JIT_GUEST_SAMPLER": "loop",
        "NS_GUEST_SAMPLER_DIR": str(sampler_dir),
    }, out / "loop.log")
    assert "[GUEST-SAMPLER-SELFTEST] PASS" in loop_text, loop_text[-2000:]
    assert "[CYCLE-SAMPLER] armed schema=4" in loop_text, loop_text[-2000:]
    assert "[CYCLE-SAMPLER] terminal schema=4" in loop_text and "valid=1" in loop_text, loop_text[-2000:]
    assert "bad_spans=0" in loop_text, loop_text[-2000:]
    assert re.search(r"\[JIT-CONTENT-REUSE\] requested=1 effective=1 refused_by=none", loop_text), loop_text[-2000:]
    assert "[JIT-FASTPATH] WARN" not in loop_text and "fastpath=OFF" not in loop_text, loop_text[-2000:]

    bins = list(sampler_dir.glob("cycle-sampler-*.bin"))
    bins = [b for b in bins if not b.name.endswith(".threads.bin")]
    assert len(bins) == 1, f"expected 1 sample bin, got {bins}"
    pid = bins[0].name.split("-")[-1].split(".")[0]
    meta_lines = (sampler_dir / f"cycle-sampler-{pid}.meta.tsv").read_text().splitlines()
    meta = dict(line.split("\t", 1) for line in meta_lines[1:] if "\t" in line)
    assert meta["schema"] == "4", meta
    assert meta["row_bytes"] == "224", meta
    assert meta["thread_row_bytes"] == "64", meta
    assert meta["bad_spans"] == "0", meta
    assert meta["failed"] == "0", meta
    assert int(meta["spans"]) > 0, meta
    assert int(meta["rows"]) >= 10, f"too few samples: {meta}"
    assert int(meta["thread_rows"]) >= 1, meta

    rows_data = bins[0].read_bytes()
    assert len(rows_data) == int(meta["rows"]) * 224
    arena_reg_r24 = 0
    arena_mem_r24 = 0
    cpp_with_stack = 0
    for off in range(0, len(rows_data), 224):
        vals = ROW_STRUCT.unpack_from(rows_data, off)
        flags = vals[25]
        block_pc = vals[26]
        frame_count = vals[29]
        r24 = vals[31]
        r24_loc = vals[32]
        r24_status = vals[33]
        assert not (flags & GS_READ_FAILED), f"read failed sample: flags={flags:#x}"
        if (flags & GS_BLOCK) and 0x68000000 <= block_pc < 0x68100000:
            assert (flags & GS_R24_VALID), f"missing valid r24 on arena sample block={block_pc:#x} status={r24_status}"
            expected_r24 = 0x68123400 if block_pc in (0x68060800, 0x68060820) else 0x68abcdef
            assert r24 == expected_r24, (hex(block_pc), hex(r24), hex(expected_r24), r24_loc, r24_status)
            if r24_status == 1:  # GsR24OkArenaReg
                assert r24_loc == (0x10 + 21), (hex(block_pc), r24_loc)
                arena_reg_r24 += 1
            elif r24_status == 2:  # GsR24OkArenaMemX20
                arena_mem_r24 += 1
        elif not (flags & GS_GENERATED) and frame_count > 0:
            cpp_with_stack += 1

    print(
        f"[JIT-GUEST-SAMPLER-TEST] rows={meta['rows']} spans={meta['spans']} "
        f"arena_reg={arena_reg_r24} arena_mem={arena_mem_r24} cpp_stack={cpp_with_stack} PASS"
    )
    assert arena_reg_r24 > 0, f"expected at least one x21 arena sample (rows={meta['rows']})"
    assert arena_mem_r24 > 0, f"expected at least one [x20+96] arena sample (rows={meta['rows']})"
    assert cpp_with_stack > 0, f"expected at least one C++ sample with stack trace"

    # 3. Verify [JIT-FASTPATH] state=LIVE and settled_mask=0 with sampler armed via access_pc selftest
    fastpath_dir = out / "fastpath-sampler"
    fastpath_dir.mkdir(exist_ok=True)
    fp_text = run_case(binary, {
        "NS_TEST_HEX": "60000000",
        "NS_TEST_JIT": "1",
        "NS_JIT_CACHE_KB": "1024",
        "NS_MMIO_THUNK_SELFTEST": "access_pc",
        "NS_MACHINE": "newworld",
        "NS_JIT_MMIO_SITE_DIRECT": "1",
        "SDL_VIDEODRIVER": "dummy",
        "NS_GUEST_SAMPLER_DIR": str(fastpath_dir),
    }, out / "fastpath.log")
    assert "ACCESS-PC-SELFTEST: jit-fastpath settled_mask=0x0000000000000000" in fp_text and "PASS" in fp_text, fp_text[-2000:]
    assert "[JIT-FASTPATH] when=exit state=LIVE" in fp_text, fp_text[-2000:]
    assert "[CYCLE-SAMPLER] terminal schema=4" in fp_text and "valid=1" in fp_text, fp_text[-2000:]


if __name__ == "__main__":
    main()
