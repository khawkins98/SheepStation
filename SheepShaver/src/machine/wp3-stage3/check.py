#!/usr/bin/env python3
"""Build and compare the pinned pre-Stage-2 exception-entry slices."""
import difflib
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
BASE = "04eb60cde848197ca58099959f9249b55765a149"
GLUE = "sheepshaver_glue.cpp"
CPU = "src/cpu/ppc/ppc-cpu.cpp"
EXEC = "src/cpu/ppc/ppc-execute.cpp"

# Inclusive line ranges at BASE. Each include is compiled in the named route's
# adapter. The only text adjustment is unsplicing the composite macro lines.
SLICES = {
    "ext_live_resolve": (GLUE, 7176, 7184),
    "ext_live_compose": (GLUE, 7291, 7297),
    "ext_live": (GLUE, 7328, 7333),
    "ext_static": (GLUE, 4860, 4868),
    "ext_live_consume": (GLUE, 7339, 7339),
    "ext_static_consume": (GLUE, 4877, 4877),
    "dec_live_resolve": (GLUE, 4925, 4938),
    "dec_compose": (GLUE, 5218, 5226),
    "dec_clear": (GLUE, 5231, 5231),
    "dec_shim": (GLUE, 5267, 5370),
    "dec_entry": (GLUE, 5375, 5378),
    "sc_save": (GLUE, 13324, 13325),
    "program_save": (GLUE, 13636, 13637),
    "sc_live": (EXEC, 12322, 12328),
    "sc_static": (EXEC, 12359, 12365),
    "program_live": (EXEC, 1370, 1376),
    "program_static": (EXEC, 1409, 1415),
    "program_probe": (EXEC, 1222, 1226),
    "dsi_scalar": (EXEC, 11446, 11455),
    "dsi_composite": (EXEC, 11079, 11084),
    "isi": (CPU, 723, 741),
    "unavailable": (CPU, 33754, 33761),
    "msr": (EXEC, 12887, 12917),
}
SOURCES = (
    "src/machine/exc_core.cpp",
    "src/machine/exc_inject.cpp",
    "src/machine/virt_clock.cpp",
    "src/include/exc_core.h",
    "src/include/exc_inject.h",
    "src/include/virt_clock.h",
    "src/include/ns_virt_tick.h",
    "src/include/vec_unavailable_nk.h",
    "src/include/ppc_encode.h",
)


def pinned(path):
    return subprocess.check_output(
        ["git", "show", f"{BASE}:SheepShaver/{path}"], cwd=ROOT, text=True, timeout=60
    )


def compile_entry(directory, defines=(), extra_sources=(), *, standard="c++11"):
    cxx = shlex.split(os.environ.get("CXX", "c++"))
    binary = directory / "entry"
    subprocess.run(
        [
            *cxx, f"-std={standard}", "-Wall", "-Wextra", "-Werror",
            *("-D" + define for define in defines),
            "-I", str(directory), "-I", str(directory / "src/include"),
            "-o", str(binary), str(HERE / "entry.cpp"),
            *(str(directory / path) for path in SOURCES if path.endswith(".cpp")),
            *extra_sources,
        ],
        check=True, timeout=120,
    )
    return binary


def build(directory, candidate=False):
    defines = ("WP3_STAGE3_CANDIDATE",) if candidate else ()
    return subprocess.check_output([str(compile_entry(directory, defines))], text=True, timeout=120)


def prepare(directory):
    sources = {
        name: pinned(f"src/kpx_cpu/{name}").splitlines(keepends=True)
        for name in (GLUE, CPU, EXEC)
    }
    for name, (source, first, last) in SLICES.items():
        fragment = "".join(sources[source][first - 1:last])
        if name == "dsi_composite":
            fragment = fragment.replace("\\\n", "\n")
        (directory / f"{name}.inc").write_text(fragment)
    for source in SOURCES:
        path = directory / source
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(pinned(source))


def main():
    expected = (HERE / "old-entry.trace").read_text()
    with tempfile.TemporaryDirectory(prefix="wp3-stage3-") as temp:
        directory = Path(temp)
        prepare(directory)
        observed = build(directory)
        if sys.argv[1:] == ["--print"]:
            print(observed, end="")
            return
        if sys.argv[1:]:
            raise SystemExit("usage: check.py [--print]")
        if observed != expected:
            sys.stderr.writelines(difflib.unified_diff(
                expected.splitlines(keepends=True), observed.splitlines(keepends=True),
                fromfile="signed-off", tofile="old-source fixture",
            ))
            raise SystemExit(1)

        # Mutate only the compiled old ISI slice as a recorder positive control.
        # Both mutations leave the final architectural register values identical.
        isi_path = directory / "isi.inc"
        original = isi_path.read_text()
        msr = "\tcpu->set_msr_architectural(plan.msr());\n"
        pc = "\tcpu->set_register(\n\t\tpowerpc_registers::PC, any_register(plan.handler_pc()));\n"
        if original.count(msr + pc) != 1:
            raise SystemExit("ISI mutation anchor missing")
        for name, replacement in (
            ("pc-before-msr", pc + msr),
            ("raw-msr", "\tcpu->regs().msr = plan.msr();\n" + pc),
        ):
            isi_path.write_text(original.replace(msr + pc, replacement))
            mutated = build(directory)
            baseline_rows = observed.splitlines()
            mutant_rows = mutated.splitlines()
            changes = [(old, new) for old, new in zip(baseline_rows, mutant_rows) if old != new]
            if len(mutant_rows) != len(baseline_rows) or len(changes) != 1:
                raise SystemExit(f"{name}: unexpected trace difference")
            old, new = changes[0]
            if old.split()[0] != "isi-fetch" or new.split()[0] != "isi-fetch":
                raise SystemExit(f"{name}: unexpected changed row")
            if new.split(" final=")[1] != old.split(" final=")[1]:
                raise SystemExit(f"{name}: final-state control changed")
            print(f"killed {name} in old ISI slice")
    print(f"matched {len(expected.splitlines())} pinned old-entry rows")


if __name__ == "__main__":
    main()
