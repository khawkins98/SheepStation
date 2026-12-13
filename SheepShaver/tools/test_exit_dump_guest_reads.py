#!/usr/bin/env python3
"""#2588: every exit dump that reads guest memory is classified, and the pointer-followers are guarded.

WHY. An exit dump is a function registered with atexit()/NS_EXIT_DUMP (ns_exit_dumps.h
interposes both). PR #2585 found [HWINFO-VEC] following NKHWInfo +0x10 out of guest data
(0xaa715b4d in #2565 T-8): the load hit an unbacked host page and the SIGSEGV killed every
exit summary after it. On a normal Shut Down these handlers also run AFTER Quit() has
released guest RAM, so a raw read there faults even at a fixed address. #2588 audited all of
them and routed the dangerous ones through refusing readers.

WHAT THIS PINS. The test finds every registered handler in SheepShaver/src, follows its calls
inside the same source file (a few levels; the refusing readers are not descended into), and
looks for a raw guest-memory primitive. Each handler that reaches one must appear in
CLASSIFIED below with its class:
  F  reads guest memory at fixed or run-latched addresses, not at pointers read at exit
  P  follows a pointer read out of guest memory at exit; must say what guards it
  N  reaches a raw primitive lexically, but the exit call does not take that path
and the guarded #2588 printers must not reach the raw ns_m18_zone_rdword() at all. A new
exit dump that reads guest memory therefore fails here until someone classifies it, which is
the moment to route a P through ns_m18_diag_read32() / ns_diag_guest_readable().

WHAT IT DOES NOT ESTABLISH. It is a lexical census, not a proof: calls through function
pointers, into other source files, or deeper than MAX_DEPTH are not followed, and lambdas
are matched by their enclosing function. A handler that reaches no listed primitive is
treated as host-only. Guards are checked by name, not by behaviour; the behaviour of the
probe is pinned by src/machine/test_ns_diag_guest_span.cpp.
"""

from pathlib import Path
import re
import unittest

SRC = Path(__file__).resolve().parents[1] / "src"
MAX_DEPTH = 4

# Raw guest-memory primitives: each loads guest memory without asking whether the host page
# behind it is mapped. ReadMacInt*/vm_read_memory_* additionally dispatch device windows.
RAW = re.compile(
    r"\b(?:ns_m18_zone_rdword|ReadMacInt(?:8|16|32|64)|vm_read_memory_\d|vm_phys_read_memory_\d|"
    r"ns_m18_guest_host_addr|Mac2HostAddr)\s*\(|\bRAMBaseHost\s*[\[+]|"
    r"\b(?:NATMEM_OFFSET|ns_m18_natmem_emu_base|EMU_BASE)\s*\+")
# Refusing readers: they return a sentinel instead of faulting. Not descended into.
GUARDED_READERS = {
    "ns_m18_diag_read32", "ns_m18_bootstate_read32", "ns_diag_guest_readable",
    "ns_diag_guest_span_readable", "ns_diag_dump_hwinfo_vectors", "ns_host_span_readable",
    "ns_bombpc_rd32", "ns_vm_census_read32", "ns_vm_census_cell",
}
REG = re.compile(r"\b(?:atexit|NS_EXIT_DUMP|NSExitDumpRegisterNamed|NSExitDumpRegisterNoRescue)\s*\(")

# handler -> (class, what guards it / why it is safe). Keep in step with the PR #2588 table.
CLASSIFIED = {
    # --- P: follows a pointer read out of guest memory at exit ---
    "ns_m18_accl_identity_atexit": ("P", "accl_in_ram RAMSize bound + accl_rd gone-sentinel (#2588)"),
    "ns_r100_qd_copy_summary_atexit": ("P", "ns_r100_ram_range + guest-memory-gone refusal (#2588)"),
    "ns_m18_blue_ctx_atexit": ("P", "guest-memory-gone + RAMSize bound (pre-existing)"),
    "ns_fault_handoff_report": ("P", "guest-memory-gone refusal + RAMSize bound; forge page probed (#2588)"),
    "mmio_dump_stats_atexit": ("P", "[HWINFO-VEC] tag check + ns_diag_guest_readable (#2582/#2588); "
                                    "live-IRP and ATA queue follows RAM-bounded; Quit() runs it before release"),
    "ns_m18_cursor_lowmem_report": ("P", "ns_m18_bootstate_read32 (probed, gone-sentinel); Quit() runs it before release"),
    "ns_s1_report": ("P", "guest-memory-gone skip + RAM bound; Quit() runs it before release"),
    "ns_m18_prof_dump": ("P", "guest-memory-gone refusal + ns_m18_diag_host_ok/ns_host_span_readable bounds in ns_pt_prof_snapshot_owners (#15)"),
    # --- F: fixed or run-latched addresses only ---
    "VideoNativeDriverDumpStats": ("F", "table captured at bind; Quit() runs it before release"),
    "ns_ptch420_size_watch_atexit": ("F", "latched master; guest-memory-gone refusal (#2588)"),
    "ns_exit_ramdump": ("F", "kernel-checked copy; Quit() runs it first"),
    "jsrl_atexit": ("F", "register-latched a7 window via pml_translate; gone refusal (#2588)"),
    "fw_atexit": ("F", "register-latched a7 window, fw_addr_ok bound; gone refusal (#2588)"),
    "ns_m18_paged_read_atexit": ("F", "env-supplied EAs; fallback only when the CPU-teardown emit did not run"),
    "ns_bombpc_summary": ("F", "kernel-checked copy (mach_vm_read_overwrite)"),
    "ns_m18_emu_lowmem_read_atexit": ("F", "env-supplied offsets on the EMU page; host-probed (#2588)"),
    "ns_c5_ptch_summary": ("F", "run-latched provider/PC on the NATMEM_EMU view; unprobed, and "
                                "whether Quit() releases that view is UNMEASURED"),
    "<lambda in ns_register_late_atexit_dumps>": ("F", "[FB-DIRTY] scans the framebuffer aperture "
                                                       "behind fb_aperture_mapped, cleared before release"),
    # --- N: reaches a raw primitive lexically, but not on the exit call ---
    "ns_flatmap_census_report": ("N", "the exit drain returns before any page-list lookup"),
}
# Pointer-followers that now read guest memory ONLY through a refusing reader (they reach no
# raw primitive at all, so they are not in CLASSIFIED): handler -> the reader they must use.
GUARDED_ONLY = {
    "ns_m18_zone_dump": "ns_m18_diag_read32", "ns_m18_rd_dump": "ns_m18_diag_read32",
    "ns_m18_cfmreg_dump": "ns_m18_diag_read32", "ns_m18_cfm_census": "ns_m18_diag_read32",
    "ns_m18_cfm_progress": "ns_m18_diag_read32",
    "ns_vm_page_census_atexit": "ns_vm_census_cell",
    "ns_irq_flight_dump_atexit": "ns_m18_bootstate_read32",
    "ns_nrd_summary_atexit": "ns_m18_diag_read32",   # fixed cell [0x1da4], read after release
}


def strip(text: str) -> str:
    """Blank comments and string/char literals, keeping offsets (messages name readers too)."""
    out = []
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        if text.startswith("//", i):
            j = text.find("\n", i)
            j = n if j < 0 else j
            out.append(" " * (j - i)); i = j
        elif text.startswith("/*", i):
            j = text.find("*/", i + 2)
            j = n if j < 0 else j + 2
            out.append(re.sub(r"[^\n]", " ", text[i:j])); i = j
        elif c in "\"'":
            j = i + 1
            while j < n and text[j] != c:
                j += 2 if text[j] == "\\" else 1
            out.append(c + " " * (min(j, n) - i - 1) + (c if j < n else "")); i = j + 1
        else:
            out.append(c); i += 1
    return "".join(out)


def brace_body(text: str, open_at: int) -> str:
    depth = 0
    for j in range(open_at, len(text)):
        if text[j] == "{":
            depth += 1
        elif text[j] == "}":
            depth -= 1
            if depth == 0:
                return text[open_at:j + 1]
    return text[open_at:]


DEF = re.compile(r"^[A-Za-z_][^\n;(){}=]*?\b([A-Za-z_]\w*)\s*\([^;{}]*\)\s*(?:const\s*)?\{", re.M)
KEYWORDS = {"if", "for", "while", "switch", "return", "sizeof", "catch", "do", "else"}


def index_file(text: str) -> dict:
    defs = {}
    for m in DEF.finditer(text):
        name = m.group(1)
        if name not in KEYWORDS:
            defs.setdefault(name, brace_body(text, m.end() - 1))
    return defs


def enclosing(defs_spans, pos):
    best = None
    for name, start, end in defs_spans:
        if start <= pos < end and (best is None or start > best[1]):
            best = (name, start)
    return best[0] if best else "<file scope>"


def handlers():
    """Yield (handler name, file, body text, defs of that file)."""
    for path in sorted(SRC.rglob("*")):
        if path.suffix not in (".cpp", ".h", ".hpp", ".c") or "/obj/" in str(path) \
                or path.name.startswith("test_") or "Windows" in path.parts \
                or path.name in ("ns_exit_dumps.h", "ns_exit_dumps.cpp"):
            continue
        text = strip(path.read_text(errors="replace"))
        defs = index_file(text)
        spans = []
        for m in DEF.finditer(text):
            if m.group(1) not in KEYWORDS:
                spans.append((m.group(1), m.start(), m.end() - 1 + len(brace_body(text, m.end() - 1))))
        for m in REG.finditer(text):
            line_start = text.rfind("\n", 0, m.start()) + 1
            if re.match(r"\s*(?:int|void|static|extern)\b", text[line_start:m.start()]):
                continue          # a declaration of atexit itself, not a registration
            arg = text[m.end():m.end() + 400]
            arg = re.sub(r'^\s*"\s*"\s*,\s*', "", arg)      # blanked name string
            arg = re.sub(r'^\s*"\s*"\s*,\s*', "", arg)      # blanked reason string
            lam = re.match(r"\s*\[[^\]]*\]\s*(?:\([^)]*\))?\s*\{", arg)
            if lam:
                name = "<lambda in %s>" % enclosing(spans, m.start())
                body = brace_body(text, m.end() + lam.end() - 1)
                yield name, path, body, defs
                continue
            fn = re.match(r"\s*&?\s*([A-Za-z_]\w*)\s*\)", arg)
            if fn and fn.group(1) in defs:
                yield fn.group(1), path, defs[fn.group(1)], defs


def reach(body: str, defs: dict, depth: int = 0, seen=None, guarded=None) -> set:
    """Raw primitives reachable from body through same-file calls. Refusing readers met on
    the way are recorded in `guarded` (when given) and not descended into."""
    seen = set() if seen is None else seen
    found = {re.sub(r"[\s(\[+]+$", "", m.group(0)) for m in RAW.finditer(body)}
    calls = set(re.findall(r"\b([A-Za-z_]\w*)\s*\(", body))
    if guarded is not None:
        guarded |= calls & GUARDED_READERS
    if depth >= MAX_DEPTH:
        return found
    for callee in calls:
        if callee in GUARDED_READERS or callee in seen or callee not in defs or callee in KEYWORDS:
            continue
        seen.add(callee)
        found |= reach(defs[callee], defs, depth + 1, seen, guarded)
    return found


class ExitDumpGuestReadCensus(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.reached, cls.guarded, cls.registered = {}, {}, set()
        for name, path, body, defs in handlers():
            cls.registered.add(name)
            g = cls.guarded.setdefault(name, set())
            raw = reach(body, defs, guarded=g)
            if raw:
                cls.reached.setdefault(name, set()).update(raw)

    def test_every_guest_reading_exit_dump_is_classified(self):
        missing = sorted(set(self.reached) - set(CLASSIFIED))
        self.assertEqual(missing, [], "exit dump(s) read guest memory but are not classified in "
                         "CLASSIFIED; decide F or P, and route a P (pointer read from guest memory) "
                         "through ns_m18_diag_read32()/ns_diag_guest_readable() (#2588): "
                         + "; ".join("%s -> %s" % (n, sorted(self.reached[n])) for n in missing))

    def test_classification_is_not_stale(self):
        stale = sorted(set(CLASSIFIED) - set(self.reached))
        self.assertEqual(stale, [], "classified handler(s) no longer registered or no longer read "
                         "guest memory; update CLASSIFIED and the #2588 table")

    def test_census_is_live(self):
        # In-band control: the census must see the dumps #2582/#2588 were about.
        for name in ("mmio_dump_stats_atexit", "ns_fault_handoff_report"):
            self.assertIn(name, self.reached)
        self.assertGreater(len(self.reached), 15)
        self.assertGreater(len(self.registered), 150)

    def test_guarded_printers_read_only_through_refusing_readers(self):
        for name in GUARDED_ONLY:
            with self.subTest(handler=name):
                self.assertIn(name, self.registered, "guarded exit dump is no longer registered")
                self.assertEqual(self.reached.get(name, set()), set(),
                                 "a #2588-guarded exit dump reaches a raw guest reader again")
                self.assertIn(GUARDED_ONLY[name], self.guarded[name])

    def test_control_the_scanner_sees_a_raw_follow(self):
        # Positive control on a synthetic file: a raw follow through a helper is found,
        # and the same follow through the refusing reader is not.
        text = strip("static uint32_t h(uint32_t a) { return ns_m18_zone_rdword(a); }\n"
                     "static void d(void) { uint32_t p = h(0x2a6); h(p + 0x20); }\n"
                     "static void g(void) { ns_m18_diag_read32(0x2a6); }\n")
        defs = index_file(text)
        self.assertEqual(reach(defs["d"], defs), {"ns_m18_zone_rdword"})
        self.assertEqual(reach(defs["g"], defs), set())


if __name__ == "__main__":
    unittest.main()
