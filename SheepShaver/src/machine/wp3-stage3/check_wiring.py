#!/usr/bin/env python3
"""Compile current production caller slices and exercise their actual selector."""
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

from check import CPU, EXEC, GLUE, HERE, SOURCES, compile_entry
from check_candidate import SRC, applier_bodies, mutant_trace, require_equal


def between(source, first, last):
    """Keep the source from the start of the first line to before the last."""
    start = source.index(first)
    end = source.index(last, start + len(first))
    return source[source.rfind("\n", 0, start) + 1:source.rfind("\n", 0, end) + 1]


def function(source, signature):
    start = source.index(signature)
    return source[start:source.index("\n}", start) + 3]


def save_site(source, shim, site, end):
    # Start at the caller's save capture, before the glue call. The SRR witness site
    # identifies the correct writer among the shims' multiple callers.
    match = re.search(r'"' + site + r'"\);', source)
    if not match:
        raise SystemExit(f"missing caller for {site}")
    start = source.rindex("const uint32 caller_r1", 0, match.start())
    fragment = between(source[start - 1:], "const uint32 caller_r1", end)
    if f"SheepExc{shim}Shim(" not in fragment:
        raise SystemExit(f"missing {shim} shim for {site}")
    return fragment


def current_slices(glue, cpu, execute):
    dec = function(glue, "bool sheepshaver_cpu::deliver_pending_dec_exception()")
    ext = function(glue, "bool sheepshaver_cpu::deliver_ext_injection_nk()")
    sc = function(execute, "void powerpc_cpu::execute_syscall(")
    program = function(execute, "void powerpc_cpu::execute_illegal(")
    dsi = function(execute, "void powerpc_cpu::execute_loadstore(")
    unavailable = function(cpu, "void powerpc_cpu::execute_vec_gated(")
    isi_jit_fault = between(
        cpu, "GuestInstructionJitLiveEntryStatus::FaultAtEntry) {",
        "GuestInstructionJitLiveEntryStatus::EntryCompleted) {",
    )
    isi_interp_fault = between(
        cpu, "GuestIsiLiveOutcomeStatus::FaultPrepared) {", "} else {",
    )
    return {
        "msr": function(execute, "void powerpc_cpu::set_msr_architectural("),
        "ext_host_receipt": between(ext, "const newsheep::HostExtInputReceipt host_input",
                                   "const int ext_pending"),
        "ext_consume_body": function(glue, "static void exc_host_irq_consume("),
        "ext_live_resolve": between(ext, "const uint32 vec_base =", "/*\n\t * This diagnostic used"),
        "ext_live_compose": between(ext, "ExcTransition te = ExcInjectExternal(", "Apply the 2-SPR"),
        "ext_live": between(ext, "ns_ext_origin_pc = te.srr0;", "if (exc_stat_delivered_ext -"),
        "ext_live_consume": "",  # Included with the live writer above.
        "ext_static": between(dec, "const uint32 restart_pc_ext", "// Re-delivery runaway guard"),
        "ext_static_consume": "",
        "dec_live_resolve": between(dec, "const uint32 dec_vec_base", "/* #284 NS_M18_IPL_MIRROR"),
        "dec_publish_body": function(glue, "static void publish_before_dec_delivery("),
        "dec_compose": between(dec, "ExcTransition t = ExcEnter(restart_pc,", "// NS_EXC_BARE=1:"),
        "dec_commit": between(dec, "const bool dec_published =", "exc_stat_delivered_dec++;"),
        "sc_save": between(function(glue, 'extern "C" void SheepExcSyscallShim('),
                           "NS_ASSERT_CPU_THREAD()", "exc_stat_delivered_sc++;"),
        "program_save": between(function(glue, 'extern "C" void SheepExcProgramShim('),
                                "NS_ASSERT_CPU_THREAD()", "exc_stat_delivered_program++;"),
        "sc_live": save_site(sc, "Syscall", "sc_tnk", "ns_nk_copy_access::syscall_applied"),
        "sc_static": save_site(sc, "Syscall", "sc_t", "ns_nk_copy_access::syscall_applied"),
        "program_live_resolve": between(program, "ns_nk_republish_ecb_live(regs().sdr1);",
                                        "if (tnk.pc == EXC_PC_UNRESOLVED)"),
        "program_live": save_site(program, "Program", "program_tnk", "return;"),
        "program_static": save_site(program, "Program", "program_t", "return;"),
        "program_probe": save_site(program, "Program", "program_td", 'fprintf(stderr, "[NK-PROBE]'),
        "dsi_plan": function(execute, "static ExcEntryPlan dsi_exception_entry_plan("),
        "dsi_composite": between(
            execute[execute.index("#define PPC_CANONICAL_DR1_REQUIRE_COMPLETED"):],
            "apply_exception_entry(dsi_exception_entry_plan(plan),",
            "if (__builtin_expect(ns_m18_2337_history_on",
        ).replace("\\\n", "\n"),
        "dsi_scalar": between(
            dsi,
            "apply_exception_entry(dsi_exception_entry_plan(plan),",
            "if (__builtin_expect(ns_m18_2337_history_on",
        ),
        "isi": function(cpu, "static void guest_isi_apply_plan("),
        "isi_jit_dispatch": between(isi_jit_fault, "guest_isi_apply_plan(this, outcome.delivery_plan());",
                                    "/* Fault delivery is a handled IJIT dispatch"),
        "isi_interpreter_dispatch": isi_interp_fault[isi_interp_fault.rindex(
            "\n", 0, isi_interp_fault.index("guest_isi_apply_plan(this, plan);")
        ) + 1:],
        "unavailable": unavailable[unavailable.index("/* One same-thread transition"):unavailable.rindex("\n}")],
    }


TRACE_SITES = {
    "sc-live": "HOST_SC/sc_tnk",
    "sc-static": "HOST_SC/sc_t",
    "program-live": "HOST_PROGRAM/program_tnk",
    "program-live-redirect": "HOST_PROGRAM/program_tnk",
    "program-static": "HOST_PROGRAM/program_t",
    "program-probe": "HOST_PROGRAM/program_td",
    "dsi-scalar": "HOST_DSI_SCALAR/loadstore_fault",
    "dsi-composite": "HOST_DSI_COMPOSITE/canonical_fault_macro",
    "isi-jit": "HOST_ISI/guest_isi_apply_plan",
    "isi-interpreter": "HOST_ISI/guest_isi_apply_plan",
}
OUTSIDE_APPLIER = {"ext-static", "ext-unresolved", "ext-vanished", "dec-unresolved"}


def expected_trace(armed):
    historical = (HERE / "old-entry.trace").read_text()
    historical = historical.replace("isi-fetch", "isi-jit") + next(
        row.replace("isi-fetch", "isi-interpreter") + "\n"
        for row in historical.splitlines() if row.startswith("isi-fetch ")
    )
    historical += next(
        row.replace("program-live ", "program-live-redirect ").replace("5004e4f0", "6806e8c0") + "\n"
        for row in historical.splitlines() if row.startswith("program-live ")
    )
    # Two negative controls use the real resolver and real host edge latch.
    ext_final = (" final=5004e4f0,0000d032,aaaaaaaa,bbbbbbbb,1fdfe000,11111111,22222222,"
                 "1fdfe420,1f71e1c0,50066594,cccccccc,dddddddd,00000000\n")
    extended = (
        "ext-unresolved VECTOR_READ=1fdfe434 VECTOR_WORD=deadbeef HOST_EDGE_PENDING=00000001"
        + ext_final
        + "ext-vanished VECTOR_READ=1fdfe434 VECTOR_WORD=00f14880 HWINFO=00000002 VIA=00000002"
          " VECTOR_READ=1fdfe434 VECTOR_WORD=deadbeef HOST_EDGE_PENDING=00000001"
        + ext_final + historical
    )
    extended += next(
        row.replace("ext-live ", "ext-physical ") + "\n"
        for row in historical.splitlines() if row.startswith("ext-live ")
    )
    rows = []
    for row in extended.splitlines():
        route = row.split()[0]
        if route in {"ext-live", "ext-physical"}:
            row = row.replace("WORD=00f14880 VECTOR", "WORD=00f14880 HWINFO=00000002 VIA=00000002 VECTOR")
        elif route == "dec-published":
            row = row.replace(" DEC_PENDING=", " DEC_ALIAS=00000001 HWINFO=00000001 VIA=00000001 DEC_PENDING=")
        elif route == "program-live":
            row = row.replace(" VECTOR_READ=", " ECB_REPUBLISH=00000001 RESUME_REDIRECT=5004e4f0 VECTOR_READ=")
        elif route == "program-live-redirect":
            row = row.replace(" VECTOR_READ=", " ECB_REPUBLISH=00000001 RESUME_REDIRECT=6806e8c0"
                              " GUEST_ADDR=1fdff184 GUEST_WORD=6806e964 VECTOR_READ=")
        if route.startswith("program-"):
            row = row.replace(" SPRG1=", " PROGRAM_V2P=00000001 PROGRAM_VM_COORD=00000001 SPRG1=")
        if route in TRACE_SITES:
            row = re.sub(r"SRR0=(\w+) SRR1=(\w+)",
                         rf"SRR_BEFORE0=aaaaaaaa SRR_BEFORE1=bbbbbbbb SRR0=\1 SRR1=\2 "
                         rf"SRR_WRITER={TRACE_SITES[route]} SRR_AFTER0=\1 SRR_AFTER1=\2", row)
        if route == "ext-physical" and armed:
            row = row.replace(" SPRG1=1f71e1c0 SPRG2=50066594", "")
            row = row.replace(" PC=00f14880", " PC=00000500")
            row = row.replace(
                "final=00f14880,00001000,5004e4f0,0000d032,1fdfe000,1f71e1c0,50066594,",
                "final=00000500,00001000,5004e4f0,0000d032,1fdfe000,11111111,22222222,",
            )
        count = int(armed and route not in OUTSIDE_APPLIER)
        rows.append(row.replace(" final=", f" APPLIER_CALLS={count:08x} final=") + "\n")
    return "".join(rows)


def run(binary, stages, *, witness):
    env = os.environ.copy()
    env.pop("NS_WP3", None)
    env.pop("NS_WP3_LINE_WITNESS", None)
    env["NS_WP3"] = stages
    if witness:
        env["NS_WP3_LINE_WITNESS"] = "1"
    completed = subprocess.run([str(binary)], env=env, text=True, capture_output=True, timeout=30)
    if completed.returncode:
        raise SystemExit(f"entry fixture exited {completed.returncode}\n{completed.stdout}{completed.stderr}")
    require_equal("[WP3] stages=line,apply default_on=1\n", completed.stderr, "startup selector")
    control, _, trace = completed.stdout.partition("\n")
    require_equal("ee-rise-control MSR_INVALIDATE=00000001 MSR=0000d032 "
                  f"MSR_OBSERVER_PC=5004e4f0 MMU_MSR=0000d032 LINE_WITNESS={int(witness):08x}",
                  control, "Stage 2 setter EE-rise control")
    return trace


def main():
    source = [(SRC / "kpx_cpu" / path).read_text() for path in (GLUE, CPU, EXEC)]
    with tempfile.TemporaryDirectory(prefix="wp3-stage3-wiring-") as temp:
        directory = Path(temp)
        for source_path in SOURCES:
            destination = directory / source_path
            destination.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(SRC.parent / source_path, destination)
        for name, fragment in current_slices(*source).items():
            (directory / f"{name}.inc").write_text(fragment)
        for header in ("ns_wp3.h", "ns_wp3_line_witness.h", "exc_entry_plan.h", "host_ext_input.hpp",
                       "sc_sprg3_route.h", "ppc_encode.h"):
            shutil.copyfile(SRC / "include" / header, directory / "src/include" / header)
        base, *mutants = applier_bodies(source[2])
        for name, body, early_pc in (base, *mutants):
            # A fixture-only counter makes an old-tail fallback visible even
            # when its architectural trace exactly matches the new writer.
            signature, rest = body.split("\n{\n", 1)
            (directory / "candidate.inc").write_text(signature + "\n{\n\t++applier_calls;\n" + rest)
            binary = compile_entry(directory, ("WP3_STAGE3_WIRING",),
                                   (str(SRC / "machine/host_ext_input.cpp"),), standard="c++17")
            on = expected_trace(True)
            if name != "applier":
                mutated, _ = mutant_trace("".join(
                    row for row in on.splitlines(keepends=True)
                    if "APPLIER_CALLS=00000001" in row
                ), early_pc=early_pc)
                changed = dict((row.split()[0], row) for row in mutated.splitlines(keepends=True))
                on = "".join(changed.get(row.split()[0], row) for row in on.splitlines(keepends=True))
            # The two fetch sites are driven independently. Order of the rows
            # is a recorder detail, while every row's order is contractual.
            normalize = lambda trace: "".join(sorted(trace.splitlines(keepends=True)))
            for stages in ("line", "line,apply"):
                for witness in (False, True):
                    observed = run(binary, stages, witness=witness)
                    arm = f"{stages}/witness={int(witness)}"
                    require_equal(normalize(on), normalize(observed), f"{name}/{arm}")
                    print(f"{name}/{arm}: {len(observed.splitlines())} rows")
                    print(observed, end="")
            rows = len(on.splitlines())
            applies = on.count("APPLIER_CALLS=00000001")
            if name == "applier":
                print(f"matched {rows} rows per arm, with {applies} applier calls when armed")
            else:
                print(f"killed {name} in {applies} wired rows with final states unchanged")


if __name__ == "__main__":
    main()
