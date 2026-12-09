"""#3245: exercise the installer PSN-publish compile hook through its real source text.

The hook body is cut out of ppc-jit.cpp verbatim and compiled against small stubs, with the
real matcher header, in both the emulator and standalone-harness configurations. Mutation
controls rebuild the same fixture from a deliberately weakened copy of the hook or header and
require it to FAIL, so each guard is shown to be load-bearing rather than merely present.
No emulator, ROM, ISO or guest image is used.
"""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

JIT = Path(__file__).resolve().parents[1] / "src/kpx_cpu/src/cpu/jit/aarch64"
HEADER = "ppc-installer-psn-fix.hpp"
BEGIN = "\tstatic bool installer_psn_fix_reported[4]"
END = "\n\t/* Mac OS 9's OTModl$ddp"

# The 17 words as extracted from the pinned ISO (independent copy: the fixture must not
# read them back from the header it is testing).
WORDS = [0x7fe00734, 0x2c000000, 0x40820020, 0x80010308, 0x28000000, 0x41820014,
         0x8061035c, 0x80010360, 0x90780000, 0x90180004, 0x7fe00734, 0x2c00fda8,
         0x40820014, 0x57c0063e, 0x28000000, 0x40820008, 0x3be00000]

FIXTURE = r'''
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include "ppc-installer-psn-fix.hpp"
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "CHECK FAILED line %d: %s\n", __LINE__, #c); std::exit(1); } } while (0)
static int installer_psn_fix = -1;
static uint64_t installer_psn_fix_probes, installer_psn_fix_applied, installer_psn_fix_already,
    installer_psn_fix_refused_unfetchable, installer_psn_fix_refused_target,
    installer_psn_fix_refused_view, installer_psn_fix_page_end_prefix;
static uint32_t s_xl_fetch_page = 0x1000, base = 0x1000;
static uint8_t frame[8192], logical_home[8192];
static bool split_write_view, mmio;
static unsigned flat_writes, write_resolutions, invalidations;
static uint32_t inval_lo, inval_hi;
static bool translated_fetch() {
#if defined(PPC_JIT_STANDALONE_HARNESS)
    return false;
#else
    return s_xl_fetch_page != 0xffffffffu;
#endif
}
/* Whether this build has XLATE at all. translated_fetch() reads the CURRENT fetch page, which
 * the previous case may have left at "not translated", so it cannot gate a block of cases. */
#if defined(PPC_JIT_STANDALONE_HARNESS)
static const bool kXlateBuild = false;
#else
static const bool kXlateBuild = true;
#endif
static uint32_t jit_ram_guest_base(const uint8_t *) { return base; }
static const uint8_t *jit_fetch_ptr(uint32_t pc, const uint8_t *, size_t) {
    if (pc < base || (uint64_t)pc - base + 4 > sizeof(frame)) return nullptr;
    if (translated_fetch() && (pc & 0xfffff000u) != s_xl_fetch_page) return nullptr;
    return frame + (pc - base);
}
static void put_at(uint8_t *p, uint32_t w) { p[0] = w >> 24; p[1] = w >> 16; p[2] = w >> 8; p[3] = w; }
static uint32_t get_at(const uint8_t *p) { return ns_installer_psn_fix::word(p); }
static bool vm_is_mmio(uint32_t) { return mmio; }
static uint8_t *vm_do_get_real_address_write(uint32_t pc, uint32_t width) {
    CHECK(width == 4 && pc >= base && (uint64_t)pc - base + 4 <= sizeof(frame));
    ++write_resolutions;
    return (split_write_view ? logical_home : frame) + (pc - base);
}
static void vm_write_memory_4(uint32_t pc, uint32_t w) {
    CHECK(!mmio);
    ++flat_writes; put_at(vm_do_get_real_address_write(pc, 4), w);
}
static void ppc_jit_aarch64_invalidate_range(uint32_t lo, uint32_t hi) {
    ++invalidations; inval_lo = lo; inval_hi = hi;
}
static void probe(uint32_t pc) {
    const uint8_t *ram = frame; size_t ramsize = sizeof(frame);
    (void)ramsize;
@@HOOK@@
}
static const uint32_t W[17] = { @@WORDS@@ };
static uint32_t at = 0;      /* signature offset inside frame */
static void reset(uint32_t sig_off = 0x3c4, bool translated = true) {
    base = 0x1000; at = sig_off;
    s_xl_fetch_page = translated ? ((base + at) & 0xfffff000u) : 0xffffffffu;
    installer_psn_fix = -1; unsetenv("NS_NW_INSTALLER_PSN_FIX");
    installer_psn_fix_probes = installer_psn_fix_applied = installer_psn_fix_already = 0;
    installer_psn_fix_refused_unfetchable = installer_psn_fix_refused_target = 0;
    installer_psn_fix_refused_view = installer_psn_fix_page_end_prefix = 0;
    split_write_view = mmio = false; flat_writes = write_resolutions = invalidations = 0;
    inval_lo = inval_hi = 0;
    memset(frame, 0, sizeof(frame)); memset(logical_home, 0, sizeof(logical_home));
    for (unsigned i = 0; i < 17; ++i) put_at(frame + at + i * 4, W[i]);
}
static void untouched(const uint8_t *before) { CHECK(memcmp(before, frame, sizeof(frame)) == 0); }
static void nothing_counted_but(uint64_t *keep) {
    uint64_t *all[] = {&installer_psn_fix_applied, &installer_psn_fix_already,
                       &installer_psn_fix_refused_unfetchable, &installer_psn_fix_refused_target,
                       &installer_psn_fix_refused_view, &installer_psn_fix_page_end_prefix};
    for (uint64_t *c : all) CHECK(c == keep ? *c == 1 : *c == 0);
}
int main() {
    static uint8_t before[sizeof(frame)], logical_before[sizeof(logical_home)];
    const uint32_t sig = 0x1000 + 0x3c4;
    /* 1. exact match applies, writes exactly the two target words, and invalidates them. */
    for (bool translated : {true, false}) {
        reset(0x3c4, translated); memcpy(before, frame, sizeof(frame));
        probe(sig);
        CHECK(installer_psn_fix == 1 && installer_psn_fix_probes == 1);
        nothing_counted_but(&installer_psn_fix_applied);
        CHECK(get_at(frame + at + 8) == 0x60000000u && get_at(frame + at + 20) == 0x60000000u);
        for (unsigned i = 0; i < sizeof(frame); ++i)
            if (i < at + 8 || (i >= at + 12 && i < at + 20) || i >= at + 24) CHECK(frame[i] == before[i]);
#if defined(PPC_JIT_STANDALONE_HARNESS)
        CHECK(flat_writes == 2u);
#else
        CHECK(flat_writes == (translated ? 0u : 2u));
#endif
        CHECK(invalidations == 1 && inval_lo == sig + 8 && inval_hi == sig + 24);
        /* 2. the recompile of the patched copy is already-patched: no write, no invalidation. */
        memcpy(before, frame, sizeof(frame)); probe(sig);
        CHECK(installer_psn_fix_already == 1 && installer_psn_fix_applied == 1);
        CHECK(invalidations == 1); untouched(before);
    }
    /* 3. every single-word mutation of the 17 refuses and writes nothing. */
    for (unsigned i = 0; i < 17; ++i) {
        reset(); put_at(frame + at + i * 4, W[i] ^ 0x00010000u); memcpy(before, frame, sizeof(frame));
        probe(sig);
        untouched(before);
        CHECK(installer_psn_fix_applied == 0 && installer_psn_fix_already == 0 && invalidations == 0);
        if (i == 2 || i == 5) nothing_counted_but(&installer_psn_fix_refused_target);
        else nothing_counted_but(nullptr);
    }
    /* 4. half-applied pair (one target NOP, the other Apple's) refuses either way round. */
    for (unsigned t : {2u, 5u}) {
        reset(); put_at(frame + at + t * 4, 0x60000000u); memcpy(before, frame, sizeof(frame));
        probe(sig); untouched(before); nothing_counted_but(&installer_psn_fix_refused_target);
    }
    /* 5. a signature cut by a 4 KiB page: XLATE admits one page, so it fails closed with a
     * receipt; ordinary contiguous RAM (and the standalone harness) can read across. */
    for (bool translated : {true, false}) {
        reset(0xfe0, translated); s_xl_fetch_page = translated ? 0x1000 : 0xffffffffu;
        memcpy(before, frame, sizeof(frame)); probe(0x1000 + 0xfe0);
        if (translated_fetch()) { untouched(before); nothing_counted_but(&installer_psn_fix_refused_unfetchable); }
        else nothing_counted_but(&installer_psn_fix_applied);
    }
    /* a one- to three-word prefix at a page end is everyday code: not a refusal, only the
     * page_end_prefix count; four words (through lwz r0,0x308(r1)) are the threshold for the
     * receipt. Until #3245's receipts change this block was gated on translated_fetch() right
     * after the loop above left the page untranslated, so it never ran; kXlateBuild makes it
     * run (the test asserts the PASS line below). */
    if (kXlateBuild) {
        for (uint32_t off : {0xff4u, 0xff8u, 0xffcu}) {
            reset(off, true); s_xl_fetch_page = 0x1000; memcpy(before, frame, sizeof(frame));
            probe(0x1000 + off); untouched(before);
            nothing_counted_but(&installer_psn_fix_page_end_prefix);
            CHECK(invalidations == 0);
        }
        reset(0xff0, true); s_xl_fetch_page = 0x1000; memcpy(before, frame, sizeof(frame));
        probe(0x1000 + 0xff0); untouched(before);
        nothing_counted_but(&installer_psn_fix_refused_unfetchable);
        /* a word that mismatches BEFORE the page end is "not this code", not a cut. */
        reset(0xff4, true); s_xl_fetch_page = 0x1000; put_at(frame + 0xff8, W[1] ^ 1u);
        probe(0x1000 + 0xff4); nothing_counted_but(nullptr);
        reset(0xffc, true); s_xl_fetch_page = 0x1000; put_at(frame + 0xffc, W[0] ^ 1u);
        probe(0x1000 + 0xffc); nothing_counted_but(nullptr);
        std::puts("PASS page-end prefix threshold");
    }
    /* 6. kill switch: =0 disables before any probe; any other value stays on. */
    reset(); setenv("NS_NW_INSTALLER_PSN_FIX", "0", 1); memcpy(before, frame, sizeof(frame));
    probe(sig); CHECK(installer_psn_fix == 0 && installer_psn_fix_probes == 0);
    untouched(before); nothing_counted_but(nullptr); CHECK(invalidations == 0);
    reset(); setenv("NS_NW_INSTALLER_PSN_FIX", "1", 1); probe(sig);
    CHECK(installer_psn_fix == 1); nothing_counted_but(&installer_psn_fix_applied);
    /* 7. a Routed write view that resolves elsewhere refuses both words, even when the other
     * home holds identical opcodes; MMIO refuses before asking for a write pointer. */
    {
        for (bool same_bytes : {false, true}) {
            reset(0x3c4, false); split_write_view = true;
            if (same_bytes) memcpy(logical_home, frame, sizeof(frame));
            memcpy(before, frame, sizeof(frame)); memcpy(logical_before, logical_home, sizeof(logical_home));
            probe(sig);
            untouched(before); CHECK(memcmp(logical_before, logical_home, sizeof(logical_home)) == 0);
            nothing_counted_but(&installer_psn_fix_refused_view);
            CHECK(flat_writes == 0 && invalidations == 0 && write_resolutions >= 1);
        }
        reset(0x3c4, false); mmio = true; memcpy(before, frame, sizeof(frame)); probe(sig);
        untouched(before); nothing_counted_but(&installer_psn_fix_refused_view);
        CHECK(flat_writes == 0 && write_resolutions == 0);
    }
    /* 8. address overflow at the top of the 32-bit space fails closed. */
    reset(); memcpy(before, frame, sizeof(frame)); probe(0xffffffe0u);
    untouched(before); nothing_counted_but(nullptr);
    std::puts("PASS apply/already/17 mutations/half pair/page cut/switch/write view/MMIO/overflow");
    return 0;
}
'''

# (name, file, original text, weakened text): each must turn the fixture red.
MUTATIONS = [
    ("non-target word compare removed", HEADER,
     "} else if (w != kWords[i]) {", "} else if (false) {"),
    ("half-applied pair treated as done", HEADER,
     "both_nop ? State::patched : State::target_state;",
     "(both_nop || true) ? State::patched : State::target_state;"),
    ("page-cut fetch reported as absent", HEADER,
     "m.state = i >= kUnfetchableMinPrefix ? State::unfetchable : State::none;",
     "m.state = State::none;"),
    ("page-end prefix not counted", "hook",
     "++installer_psn_fix_page_end_prefix;", "(void)0;"),
    ("page-end prefix counted with zero words", "hook",
     [("if (entry_word_ptr && entry_word0 == ns_installer_psn_fix::kWords[0])", "if (entry_word0 || true)"),
      ("if (psn.cut && psn.matched >= 1)", "if (psn.cut)")], None),
    ("page-end prefix needs two words", "hook",
     "if (psn.cut && psn.matched >= 1)", "if (psn.cut && psn.matched >= 2)"),
    ("page-end prefix counts word mismatches", "hook",
     "if (psn.cut && psn.matched >= 1)", "if (psn.matched >= 1)"),
    ("four-word refusal threshold removed", HEADER,
     "static const unsigned kUnfetchableMinPrefix = 4;",
     "static const unsigned kUnfetchableMinPrefix = 0;"),
    ("four-word refusal threshold lowered to three", HEADER,
     "static const unsigned kUnfetchableMinPrefix = 4;",
     "static const unsigned kUnfetchableMinPrefix = 3;"),
    ("write-view check removed", "hook",
     "if (!psn_translated &&\n\t\t\t    (vm_is_mmio(bne_pc)", "if (false &&\n\t\t\t    (vm_is_mmio(bne_pc)"),
    ("stale-block invalidation removed", "hook",
     "ppc_jit_aarch64_invalidate_range(bne_pc, beq_pc + 4u);", "(void)0;"),
    ("kill switch ignored", "hook",
     "installer_psn_fix = !(psn_env && strcmp(psn_env, \"0\") == 0) ? 1 : 0;",
     "installer_psn_fix = 1;"),
]


def hook_text():
    source = (JIT / "ppc-jit.cpp").read_text()
    begin = source.index(BEGIN)
    end = source.index(END, begin)
    return source[begin:end]


def build_and_run(tmp: Path, hook: str, header: str, flags):
    inc = tmp / "inc"
    inc.mkdir(exist_ok=True)
    (inc / HEADER).write_text(header)
    words = ", ".join(f"0x{w:08x}u" for w in WORDS)
    (tmp / "test.cpp").write_text(FIXTURE.replace("@@HOOK@@", hook).replace("@@WORDS@@", words))
    exe = tmp / "test"
    subprocess.run(["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                    "-Wno-unused-parameter", *flags, "-I", str(inc), str(tmp / "test.cpp"),
                    "-o", str(exe)], check=True, timeout=120)
    return subprocess.run([str(exe)], capture_output=True, text=True,
                          env={k: v for k, v in os.environ.items() if k != "NS_NW_INSTALLER_PSN_FIX"}, timeout=30)


class InstallerPsnFix(unittest.TestCase):
    def test_header_words_are_the_iso_words(self):
        text = (JIT / HEADER).read_text()
        for w in WORDS:
            self.assertIn(f"0x{w:08x}u", text)

    def test_actual_hook_and_fail_closed_guards(self):
        hook, header = hook_text(), (JIT / HEADER).read_text()
        for flags in ([], ["-DPPC_JIT_STANDALONE_HARNESS"]):
            with tempfile.TemporaryDirectory(prefix="psn-fix-") as tmp:
                run = build_and_run(Path(tmp), hook, header, flags)
                self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
                self.assertIn("PASS apply/already/17 mutations", run.stdout)
                self.assertIn("[INSTALL-PSN-FIX] applied pc=000013c4", run.stderr)
                if not flags:
                    # The XLATE page-end threshold block ran (it was dead before #3245).
                    self.assertIn("PASS page-end prefix threshold", run.stdout)

    def test_mutation_controls_go_red(self):
        hook, header = hook_text(), (JIT / HEADER).read_text()
        for name, where, old, new in MUTATIONS:
            with self.subTest(name):
                target = header if where == HEADER else hook
                if isinstance(old, list):
                    mutated = target
                    for o, n in old:
                        self.assertEqual(mutated.count(o), 1, f"mutation anchor drifted: {name}")
                        mutated = mutated.replace(o, n)
                else:
                    self.assertEqual(target.count(old), 1, f"mutation anchor drifted: {name}")
                    mutated = target.replace(old, new)
                with tempfile.TemporaryDirectory(prefix="psn-fix-mut-") as tmp:
                    run = build_and_run(Path(tmp), mutated if where == "hook" else hook,
                                        mutated if where == HEADER else header, [])
                    self.assertNotEqual(run.returncode, 0, f"mutation survived: {name}")
                    self.assertIn("CHECK FAILED", run.stderr, name)


if __name__ == "__main__":
    unittest.main()
