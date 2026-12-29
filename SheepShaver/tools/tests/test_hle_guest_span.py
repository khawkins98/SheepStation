#!/usr/bin/env python3
"""#1958: offline tests for the HLE guest-pointer resolve-or-refuse sites.

Two halves, each with its own mutation check (a test that cannot fail is not a
test, so every assertion family below is shown to FAIL on a deliberately broken
copy of the code it guards):

1. BEHAVIOUR.  Compiles the production SheepShaver/src/machine/hle_guest_span.cpp
   UNCHANGED against a mock vm_guest_buffer_host_ex() whose address model has RAM,
   a contiguous translated window, a discontiguous page pair, a translation miss
   and a translated page just above the end of RAM.  It checks served and refused
   answers in both modes, the page-wise retry, the zero-length and bad-site
   contracts, the two witness budgets and the per-site REPORT.

2. SOURCE CONTRACT.  Reads shared/extfs.cpp, disk.cpp, cdrom.cpp and sony.cpp
   (the real files, not the SheepShaver/src symlinks -- `grep -r` does not follow
   symlinks, #1695) and checks that every adopted site still routes through the
   guard, that the flat shapes the guard replaced are gone, and that the
   param-block extent table in extfs_hfs_pb_extent() equals the extent re-derived
   from the handlers' own field accesses, trap by trap, for hfs on and off.

3. #1967 SITES.  Reads SheepShaver/src/emul_op.cpp, shared/audio.cpp and
   shared/sony.cpp.  Each EmulOp 68k-stack guard must precede the arm's first
   A7 access and cover exactly the bytes its own accessors touch (re-derived);
   AudioGetInfo's per-selector infoPtr extent table must equal the extent
   re-derived from its writes; every NS_HLE_SITE_* id must print the name its
   spelling predicts; the ADBOp buffer predicate must agree with ADBOp()
   on all 256 ops.  16 source mutations, plus an unnamed-site compile check.
4. ROUTE (#2017).  Compiles vm_guest_buffer_policy.h -- the routing decision the real
   vm_guest_buffer_host_ex() makes before any MMU walk -- unchanged, and checks that
   with NO paged MMU every non-MMIO span is served flat (OldWorld parity with the
   pre-#1934 path), that the ROM area and SheepMem allocation are host regions on a
   paged arm without the #1366 exec-window declaration, and that the signal-stack
   gap is not.  A source check pins the region list vm_guest_buffer.cpp feeds it.

5. EXTFS ZERO-LENGTH (#2017 c).  Compiles shared/extfs.cpp's real extfs_span()
   wrapper against this helper and checks that len 0 keeps the flat pointer.

6. VIDEO PATH (#1695).  Reads SheepShaver/src/video.cpp and the four backends'
   video_mode_change().  The per-csCode csParam extent tables must equal the
   extent re-derived from each Control/Status case arm (D(bug()) lines, which
   are compiled out, excluded; any unclassified use of `param` is an error);
   the ColorSpec[] guards must match the loop bounds and stride; the gamma,
   cursor and VPBlock guards must precede the accesses they admit.  17 source
   mutations.

WHAT THIS DOES NOT ESTABLISH: that any site is reached at runtime, or anything
about the real vm_guest_buffer_host_ex() beyond its routing step (the rest is
mocked here; its own contract is vm_guest_buffer.h).  The budget stress test shows
the bound holds under 8 racing threads on this host; it cannot prove the absence of
a race, which is why a source check also pins that no lazy initialiser exists.  The source half is a pattern check, not dataflow: a new flat
dereference written in a shape it does not know is caught only if it touches the
param block (the extent derivation refuses unclassified `pb +` accesses).
"""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]           # SheepShaver/
REPO = ROOT.parent
SHARED = ROOT / 'src'
HELPER = ROOT / 'src/machine/hle_guest_span.cpp'
INCLUDE = ROOT / 'src/include'

# --------------------------------------------------------------------------
# 1. behaviour
# --------------------------------------------------------------------------

MOCK = r'''
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <thread>
#include <vector>
#include "vm_guest_buffer.h"
#include "hle_guest_span.h"

uint32_t RAMBase = 0;
uint32_t RAMSize = 0x01000000u;           /* 16 MiB */
static unsigned helper_calls;
#define HOSTBASE ((uintptr_t)0x100000000ull)

/* EA page -> PA page for the slow path; 0xffffffff = miss (consult returns EA). */
static uint32_t xlate_page(uint32_t ea_page)
{
	switch (ea_page) {
	case 0x10000000u: return 0x00200000u;   /* contiguous pair ...      */
	case 0x10001000u: return 0x00201000u;   /* ... with the page above  */
	case 0x10002000u: return 0x00300000u;   /* discontiguous from 0x10001000 */
	case 0x01000000u: return 0x00400000u;   /* first page above RAM, translated */
	default:          return 0xffffffffu;   /* 0x10003000 and everything else: miss */
	}
}

extern "C" const char *vm_guest_buffer_reason_name(int r)
{
	static const char *n[] = {"host-region","translated","zero-len","wrap","mmio",
		"mmu-inactive","dr-off","no-translation","discontiguous","phys-unbacked",
		"flat-no-mmu","invalid-intent","rom-write"};
	return (r >= 0 && r < VMGB_REASON_COUNT) ? n[r] : "unknown";
}

extern "C" uint8_t *vm_guest_buffer_host_ex(uint32_t, uint32_t, int *, uint32_t *, int *);
extern "C" uint8_t *vm_guest_buffer_host_access_ex(uint32_t addr, uint32_t len, int,
    int *r, uint32_t *pa, int *ar) {
    return vm_guest_buffer_host_ex(addr, len, r, pa, ar);
}
extern "C" uint8_t *vm_guest_buffer_host_ex(uint32_t addr, uint32_t len, int *reason,
                                            uint32_t *pa, int *arch)
{
	helper_calls++;
	*pa = 0; *arch = -1;
	if (len == 0) { *reason = VMGB_REFUSED_ZERO_LEN; return NULL; }
	if ((uint64_t)addr + len > 0x100000000ull) { *reason = VMGB_REFUSED_WRAP; return NULL; }
	if ((uint64_t)addr + len <= (uint64_t)RAMBase + RAMSize) {
		*reason = VMGB_SERVED_HOST_REGION;
		return (uint8_t *)(HOSTBASE + addr);
	}
	/* slow path, as the real helper: an EA the consult leaves unchanged (a RAM
	 * page, or a miss) is NO_TRANSLATION */
	uint32_t p0 = xlate_page(addr & ~0xfffu);
	if ((addr & ~0xfffu) < RAMBase + RAMSize || p0 == 0xffffffffu) {
		*reason = VMGB_REFUSED_NO_TRANSLATION; *arch = 1; return NULL;
	}
	uint32_t base = p0 + (addr & 0xfffu);
	*pa = base;
	for (uint64_t off = 0x1000u - (addr & 0xfffu); off < len; off += 0x1000u) {
		uint32_t pn = xlate_page((uint32_t)((addr + off) & ~0xfffull));
		if (pn == 0xffffffffu || pn != (uint32_t)((base + off) & ~0xfffull)) {
			*reason = VMGB_REFUSED_DISCONTIGUOUS; return NULL;
		}
	}
	if ((uint64_t)base + len > (uint64_t)RAMBase + RAMSize) {
		*reason = VMGB_REFUSED_PHYS_UNBACKED; return NULL;
	}
	*reason = VMGB_SERVED_TRANSLATED;
	return (uint8_t *)(HOSTBASE + base);
}

static void out(const char *name, unsigned long long v)
{
	printf("CASE %s %llx calls=%u\n", name, v, helper_calls);
	helper_calls = 0;
	fflush(stdout);
}

int main(int argc, char **argv)
{
	if (argc > 1 && strcmp(argv[1], "idle") == 0) {
		ns_hle_guest_span_report();
		return 0;
	}
	if (argc > 1 && strcmp(argv[1], "stress") == 0) {
		/* #2017 (d): 8 threads race the FIRST use of one site, every call refused.
		 * The witness bound (4 first + 8 refusals) must hold exactly. */
		std::vector<std::thread> t;
		for (int i = 0; i < 8; i++)
			t.emplace_back([] {
				for (int k = 0; k < 500; k++)
					ns_hle_guest_span(NS_HLE_SITE_CDROM_PRIME_BUF, 0x10003000u, 16);
			});
		for (auto &th : t)
			th.join();
		ns_hle_guest_span_report();
		return 0;
	}
	if (argc > 1 && strcmp(argv[1], "count") == 0) {
		/* #2017: count-only sites add to the REPORT and print no witness. */
		for (int i = 0; i < 30; i++)
			ns_hle_guest_span_count(NS_HLE_SITE_CHECKLOAD_NATIVE, 0x1000, 1, VMGB_SERVED_HOST_REGION);
		for (int i = 0; i < 3; i++)
			ns_hle_guest_span_count(NS_HLE_SITE_CHECKLOAD_NATIVE, 0x10003000u, 0, VMGB_REFUSED_WRAP);
		ns_hle_guest_span_count(NS_HLE_SITE_COUNT, 0x1000, 0, VMGB_REFUSED_WRAP);  /* ignored */
		ns_hle_guest_span_report();
		return 0;
	}
	out("span_ram", (uintptr_t)ns_hle_guest_span(NS_HLE_SITE_DISK_PRIME_BUF, 0x1000, 512) - HOSTBASE);
	out("span_translated", (uintptr_t)ns_hle_guest_span(NS_HLE_SITE_EXTFS_IOBUF, 0x10000100u, 0x1000) - HOSTBASE);
	out("span_discontig", (uintptr_t)ns_hle_guest_span(NS_HLE_SITE_EXTFS_IOBUF, 0x10001f00u, 0x200));
	out("span_miss", (uintptr_t)ns_hle_guest_span(NS_HLE_SITE_EXTFS_IOBUF, 0x10003000u, 16));
	out("span_zero", (uintptr_t)ns_hle_guest_span(NS_HLE_SITE_EXTFS_IOBUF, 0x1000, 0));
	out("fields_ram", ns_hle_guest_fields_ok(NS_HLE_SITE_EXTFS_HFS_PB, 0x2000, 108));
	out("fields_discontig", ns_hle_guest_fields_ok(NS_HLE_SITE_EXTFS_HFS_PB, 0x10001fc0u, 108));
	out("fields_straddle_ram_end", ns_hle_guest_fields_ok(NS_HLE_SITE_EXTFS_HFS_PB, 0x00ffffc0u, 108));
	out("fields_miss_second_page", ns_hle_guest_fields_ok(NS_HLE_SITE_EXTFS_HFS_PB, 0x10002fc0u, 108));
	out("fields_miss_one_page", ns_hle_guest_fields_ok(NS_HLE_SITE_EXTFS_FCB, 0x10003010u, 94));
	out("fields_zero", ns_hle_guest_fields_ok(NS_HLE_SITE_EXTFS_FCB, 0x10003000u, 0));
	out("bad_site_span", (uintptr_t)ns_hle_guest_span(NS_HLE_SITE_COUNT, 0x1000, 4));
	out("bad_site_fields", ns_hle_guest_fields_ok(-1, 0x1000, 4));
	for (int i = 0; i < 10; i++)
		ns_hle_guest_span(NS_HLE_SITE_SONY_PRIME_BUF, 0x3000, 512);
	for (int i = 0; i < 10; i++)
		ns_hle_guest_span(NS_HLE_SITE_SONY_PRIME_BUF, 0x10003000u, 512);
	out("budget_done", 0);
	ns_hle_guest_span_report();
	return 0;
}
'''

EXPECT = {
    # name: (value hex, helper calls)
    'span_ram': ('1000', 1),
    'span_translated': ('200100', 1),
    'span_discontig': ('0', 1),
    'span_miss': ('0', 1),
    'span_zero': ('0', 1),
    'fields_ram': ('1', 1),
    'fields_discontig': ('1', 3),          # whole span refused, then 2 pages
    'fields_straddle_ram_end': ('1', 3),
    'fields_miss_second_page': ('0', 3),   # whole, page 1 ok, page 2 refused
    'fields_miss_one_page': ('0', 1),      # does not cross a page: no retry
    'fields_zero': ('1', 0),               # nothing to touch, helper not asked
    'bad_site_span': ('0', 0),
    'bad_site_fields': ('0', 0),
}


def compiler():
    cxx = shutil.which('c++') or shutil.which('g++') or shutil.which('clang++')
    if cxx is None:
        raise unittest.SkipTest('no C++ compiler on PATH')
    return cxx


def build_and_run(helper_source, workdir, mode=None):
    """Compile the (possibly mutated) helper against the mock; return (stdout, stderr)."""
    cxx = compiler()
    w = Path(workdir)
    (w / 'mock.cpp').write_text(MOCK)
    (w / 'hle_guest_span.cpp').write_text(helper_source)
    exe = w / 'hle_guest_span_test'
    subprocess.run([cxx, '-std=c++11', '-O0', '-Wall', '-pthread', '-I', str(INCLUDE),
                    str(w / 'mock.cpp'), str(w / 'hle_guest_span.cpp'), '-o', str(exe)],
                   check=True, capture_output=True, text=True, timeout=120)
    argv = [str(exe)] + ([mode] if mode else [])
    r = subprocess.run(argv, check=True, capture_output=True, text=True, timeout=60)
    return r.stdout, r.stderr


def behaviour_failures(stdout, stderr):
    """Every behavioural expectation, as a list of failure strings (empty = pass)."""
    fails = []
    got = {}
    for line in stdout.splitlines():
        m = re.match(r'CASE (\S+) ([0-9a-f]+) calls=(\d+)$', line)
        if m:
            got[m.group(1)] = (m.group(2), int(m.group(3)))
    for name, want in EXPECT.items():
        if got.get(name) != want:
            fails.append(f'{name}: want {want} got {got.get(name)}')
    if 'budget_done' not in got:
        fails.append('driver did not reach the budget case')

    wit = [l for l in stderr.splitlines() if l.startswith('[HLE-GUEST-SPAN] site=')]
    sony = [l for l in wit if 'site=sony-prime-buf ' in l]
    served = [l for l in sony if 'verdict=SERVED' in l]
    refused = [l for l in sony if 'verdict=REFUSED' in l]
    # first-4 budget spent on the 10 served calls, then the 8-refusal reserve
    if (len(served), len(refused)) != (4, 8):
        fails.append(f'sony witness budget: want 4 served + 8 refused, got {len(served)} + {len(refused)}')
    # the page-wise refusal must name the FAILING page, not the record start
    if not any('site=extfs-hfs-pb mode=fields addr=10003000 len=' in l and 'verdict=REFUSED' in l
               and 'pagewise=1' in l for l in wit):
        fails.append('page-wise refusal witness does not name the failing page 10003000')
    if not any('site=extfs-iobuf mode=span addr=10001f00' in l and 'reason=discontiguous' in l for l in wit):
        fails.append('discontiguous span refusal lacks its reason')

    rep = {}
    for l in stderr.splitlines():
        m = re.match(r'\[HLE-GUEST-SPAN\] REPORT site=(\S+) calls=(\d+) served=(\d+) translated=(\d+) '
                     r'refused=(\d+) above-ram=(\d+) above-ram-served=(\d+) pagewise=(\d+)$', l)
        if m:
            rep[m.group(1)] = tuple(int(x) for x in m.groups()[1:])
    if rep.get('sony-prime-buf') != (20, 10, 0, 10, 10, 0, 0):
        fails.append(f'sony REPORT row wrong: {rep.get("sony-prime-buf")}')
    # hfs-pb: 4 fields_ok calls (ram, discontig, straddle, miss-second).  above-ram counts
    # the discontig record (0x10001fc0) and the refused FAILING page (0x10003000); the
    # straddle record starts inside RAM, so it is not above-RAM by its start address.
    if rep.get('extfs-hfs-pb') != (4, 3, 2, 1, 2, 1, 3):
        fails.append(f'extfs-hfs-pb REPORT row wrong: {rep.get("extfs-hfs-pb")}')
    if 'cdrom-prime-buf' in rep:
        fails.append('an idle site printed a REPORT row')
    return fails


# Deliberate breakages of the helper; each must make behaviour_failures() non-empty.
HELPER_MUTATIONS = {
    'no-pagewise-retry': (
        'if (whole_reason == VMGB_REFUSED_WRAP || end > UINT64_C(0x100000000) || !crosses) {',
        'if (1) {'),
    'ignore-failing-page': (
        'if (vm_guest_buffer_host_access_ex((uint32_t)a, chunk, access, &r, &p, &ar) == NULL) {',
        'if (vm_guest_buffer_host_ex((uint32_t)a, chunk, &r, &p, &ar) == NULL && 0) {'),
    'no-refusal-reserve': (
        'print = ns_hle_take(&s->witness_refusals_spent, NS_HLE_WITNESS_REFUSALS);',
        'print = 0;'),
    'zero-len-asks-helper': (
        'return 1;\t/* nothing will be touched; see the header */',
        '(void)0;'),
    'serve-on-refusal': (
        'ns_hle_note(site, "span", addr, len, host != NULL, reason, pa, arch, 0, 1);\n\treturn host;',
        'ns_hle_note(site, "span", addr, len, host != NULL, reason, pa, arch, 0, 1);\n\treturn host ? host : (uint8_t *)1;'),
}

# #2017: mutations of the count-only path and the budget; each must fail its own test.
COUNT_MUTATIONS = {
    'count-prints-witness': (
        'ns_hle_note(site, "count", addr, 0, ok, reason, 0, -1, 0, 0);',
        'ns_hle_note(site, "count", addr, 0, ok, reason, 0, -1, 0, 1);'),
    'count-drops-refusal': (
        'ns_hle_note(site, "count", addr, 0, ok, reason, 0, -1, 0, 0);',
        'if (ok) ns_hle_note(site, "count", addr, 0, ok, reason, 0, -1, 0, 0);'),
}
BUDGET_MUTATIONS = {
    # the budget must stop AT its limit; `<=` lets one extra line through
    'budget-off-by-one': ('while (v < limit) {', 'while (v <= limit) {'),
}


def count_failures(stderr):
    fails = []
    if any(l.startswith('[HLE-GUEST-SPAN] site=checkload-native') for l in stderr.splitlines()):
        fails.append('a count-only site printed a witness line')
    if ('[HLE-GUEST-SPAN] REPORT site=checkload-native calls=33 served=30 translated=0 '
            'refused=3 ') not in stderr:
        fails.append('checkload-native REPORT row is not calls=33 served=30 refused=3')
    return fails


def stress_failures(stderr):
    fails = []
    lines = [l for l in stderr.splitlines() if l.startswith('[HLE-GUEST-SPAN] site=cdrom-prime-buf')]
    if len(lines) != 12:
        fails.append(f'raced site printed {len(lines)} witness lines, bound is 4 + 8')
    if '[HLE-GUEST-SPAN] REPORT site=cdrom-prime-buf calls=4000 served=0 translated=0 refused=4000 ' not in stderr:
        fails.append('raced site REPORT did not count all 4000 refusals')
    return fails


class HelperBehaviourTest(unittest.TestCase):
    def setUp(self):
        self.src = HELPER.read_text()

    def test_production_helper(self):
        with tempfile.TemporaryDirectory() as d:
            out, err = build_and_run(self.src, d)
        self.assertEqual(behaviour_failures(out, err), [])

    def test_idle_report_says_none(self):
        with tempfile.TemporaryDirectory() as d:
            _, err = build_and_run(self.src, d, mode='idle')
        self.assertIn('[HLE-GUEST-SPAN] REPORT NONE:', err)
        self.assertIn('NOT a count of zero', err)

    def test_mutations_are_caught(self):
        for name, (old, new) in HELPER_MUTATIONS.items():
            with self.subTest(mutation=name):
                self.assertEqual(self.src.count(old), 1, f'mutation anchor for {name} is not unique')
                with tempfile.TemporaryDirectory() as d:
                    out, err = build_and_run(self.src.replace(old, new), d)
                self.assertNotEqual(behaviour_failures(out, err), [], f'mutation {name} SURVIVED')

    def test_count_only_sites(self):
        """#2017: CheckLoad and the ExtFS icon keep their own witness lines but must
        reach the unbudgeted REPORT."""
        with tempfile.TemporaryDirectory() as d:
            _, err = build_and_run(self.src, d, mode='count')
        self.assertEqual(count_failures(err), [])
        for name, (old, new) in COUNT_MUTATIONS.items():
            with self.subTest(mutation=name):
                self.assertEqual(self.src.count(old), 1, f'mutation anchor for {name} is not unique')
                with tempfile.TemporaryDirectory() as d:
                    _, err = build_and_run(self.src.replace(old, new), d, mode='count')
                self.assertNotEqual(count_failures(err), [], f'mutation {name} SURVIVED')

    def test_budget_bound_under_racing_first_use(self):
        """#2017 (d): the witness budget is a zero-initialised SPENT counter, so a
        first use raced by 8 threads prints exactly 4 + 8 lines and counts all."""
        with tempfile.TemporaryDirectory() as d:
            _, err = build_and_run(self.src, d, mode='stress')
        self.assertEqual(stress_failures(err), [])
        for name, (old, new) in BUDGET_MUTATIONS.items():
            with self.subTest(mutation=name):
                self.assertEqual(self.src.count(old), 1, f'mutation anchor for {name} is not unique')
                with tempfile.TemporaryDirectory() as d:
                    _, err = build_and_run(self.src.replace(old, new), d, mode='stress')
                self.assertNotEqual(stress_failures(err), [], f'mutation {name} SURVIVED')

    def test_no_lazy_budget_initialiser(self):
        """#2017 (d): the race was a lazy init that could store full budgets back over
        spent ones.  A stress test cannot prove a race absent, so pin the shape: no
        init function, no initialised flag, budgets counted UP from static zero."""
        code = strip_comments(self.src)
        self.assertNotIn('ns_hle_sites_init', code)
        self.assertNotIn('g_sites_initialised', code)
        self.assertIn('int witness_first_spent;', code)
        self.assertNotRegex(code, r'witness_\w+_spent\s*=')


# --------------------------------------------------------------------------
# 2. source contract
# --------------------------------------------------------------------------

def strip_comments(text):
    """Drop /* */ and // comments, keeping line numbers; strings here hold none."""
    text = re.sub(r'/\*.*?\*/', lambda m: '\n' * m.group(0).count('\n'), text, flags=re.S)
    return re.sub(r'//[^\n]*', '', text)


def enum_values():
    vals = {}
    for p in (ROOT / 'src/include/macos_util.h', SHARED / 'include/extfs_defs.h'):
        for m in re.finditer(r'\b(\w+)\s*=\s*(0x[0-9a-fA-F]+|\d+)\b', p.read_text(encoding='latin-1')):
            vals.setdefault(m.group(1), int(m.group(2), 0))
    return vals


def evaluate(expr, vals):
    total = 0
    for tok in [t.strip() for t in expr.split('+')]:
        if re.fullmatch(r'\d+', tok):
            total += int(tok)
        elif tok in vals:
            total += vals[tok]
        else:
            raise ValueError(f'cannot evaluate {expr!r}')
    return total


def function_body(text, name):
    m = re.search(r'^(?:static\s+)?[\w ]*\b' + re.escape(name) + r'\([^)]*\)\s*\{', text, re.M)
    if m is None:
        raise AssertionError(f'function {name} not found')
    i = m.end()
    depth = 1
    while depth:
        depth += {'{': 1, '}': -1}.get(text[i], 0)
        i += 1
    return text[m.end():i - 1]


WIDTH = {'ReadMacInt8': 1, 'WriteMacInt8': 1, 'ReadMacInt16': 2, 'WriteMacInt16': 2,
         'ReadMacInt32': 4, 'WriteMacInt32': 4, 'get_finfo': 16, 'get_finfo_at': 16,
         'set_finfo': 16, 'set_finfo_at': 16, 'extfs_finfo_blocks_ok': 16}
CALLEES = ('get_current_dir', 'get_item_and_path')


def innermost_call(line, pos):
    """Name of the innermost call whose '(' is still open at `pos`, and its arg list."""
    stack = []
    for i, ch in enumerate(line[:pos]):
        if ch == '(':
            m = re.search(r'(\w+)\s*$', line[:i])
            stack.append((m.group(1) if m else '', i))
        elif ch == ')' and stack:
            stack.pop()
    return stack[-1] if stack else (None, None)


def split_args(line, open_idx):
    depth, cur, args = 0, '', []
    for ch in line[open_idx + 1:]:
        if ch == '(':
            depth += 1
        elif ch == ')':
            if depth == 0:
                args.append(cur)
                return [a.strip() for a in args]
            depth -= 1
        if ch == ',' and depth == 0:
            args.append(cur)
            cur = ''
        else:
            cur += ch
    raise ValueError('unterminated call')


def body_extents(body, vals, memo, text):
    """(extent with hfs off, extent with hfs on) of one handler body."""
    ext = [0, 0]
    hfs_depth = None
    depth = 0
    for raw in body.split('\n'):
        line = raw
        if 'D(bug(' in line:
            continue
        opens = line.count('{') - line.count('}')
        # `} else {` closing the `if (hfs) {` block: the else branch runs with hfs
        # OFF, so it is counted for both settings (conservative for hfs on).
        if hfs_depth is not None and re.match(r'\s*\}\s*else\b', line) and depth - 1 == hfs_depth:
            hfs_depth = None
        cond_block = hfs_depth is not None
        if re.search(r'\bif \(hfs\)\s*\{', line) and hfs_depth is None:
            hfs_depth = depth
            cond_block = True
        for m in re.finditer(r'\b(pb|paramBlock)\s*\+\s*(\w+)', line):
            fn, open_idx = innermost_call(line, m.start())
            conditional = cond_block or ('hfs ?' in line[:m.start()])
            if fn in WIDTH:
                w = WIDTH[fn]
            elif fn in ('extfs_span', 'extfs_zero_fields', 'extfs_fields_ok'):
                w = evaluate(split_args(line, open_idx)[2], vals)
            elif fn is None and re.search(r'\br\.a\[\d\]\s*=', line):
                continue  # an address handed to guest code, not a host access
            else:
                raise AssertionError(f'unclassified param-block access: {line.strip()!r}')
            e = vals[m.group(2)] + w
            ext[1] = max(ext[1], e)
            if not conditional:
                ext[0] = max(ext[0], e)
        if re.search(r'\bextfs_copy_pb_to_scratch\(pb\)', line):
            for k in (0, 1):
                ext[k] = max(ext[k], vals['SIZEOF_IOParam'])
        for callee in CALLEES:
            if re.search(r'\b' + callee + r'\(pb\b', line):
                c = memo_extent(callee, vals, memo, text)
                conditional = cond_block
                ext[1] = max(ext[1], c[1])
                if not conditional:
                    ext[0] = max(ext[0], c[0])
        depth += opens
        if hfs_depth is not None and depth <= hfs_depth:
            hfs_depth = None
    return tuple(ext)


def memo_extent(name, vals, memo, text):
    if name not in memo:
        memo[name] = body_extents(function_body(text, name), vals, memo, text)
    return memo[name]


def derived_trap_extents(text, vals):
    """{trap: (hfs off, hfs on)} from ExtFSHFS's own dispatch and its handlers."""
    body = function_body(text, 'ExtFSHFS')
    sw = body[body.index('switch (trapWord) {'):]
    memo = {}
    result = {}
    labels, chunk = [], []
    for line in sw.split('\n')[1:]:
        for m in re.finditer(r'case (kFSM\w+):', line):
            labels.append(m.group(1))
        if re.search(r'\bdefault:', line):
            break
        if labels:
            chunk.append(re.sub(r'case kFSM\w+:', '', line))
        if labels and re.search(r'\breturn\b', line):
            ext = list(body_extents('\n'.join(chunk), vals, memo, text))
            ret = re.search(r'return (fs_\w+)\(paramBlock\b', line)
            if ret:
                c = memo_extent(ret.group(1), vals, memo, text)
                ext = [max(ext[0], c[0]), max(ext[1], c[1])]
            for lab in labels:
                result[lab] = tuple(ext)
            labels, chunk = [], []
    return result


def table_extents(text, vals):
    body = function_body(text, 'extfs_hfs_pb_extent')
    result = {}
    labels = []
    for line in body.split('\n'):
        labels += re.findall(r'case (kFSM\w+):', line)
        m = re.search(r'return (?:hfs \? ([^:;]+) : ([^;]+)|([^;]+));', line)
        if m and labels:
            if m.group(3) is not None:
                v = evaluate(m.group(3), vals)
                pair = (v, v)
            else:
                pair = (evaluate(m.group(2), vals), evaluate(m.group(1), vals))
            for lab in labels:
                result[lab] = pair
            labels = []
    return result


EXTFS_SITES = ('COMM_PB', 'VOLMOUNT_INFO', 'HFS_PB', 'NAME_IN', 'NAME_OUT', 'IOBUF',
               'VOLPARMS', 'FCB', 'WDCB', 'VCB')
# Flat shapes the guard replaced.  (pattern, allowed count in comment-free code)
EXTFS_FORBIDDEN = (
    ('Mac2HostAddr(ReadMacInt32(pb + ioNamePtr))', 0),
    ('Mac2HostAddr(ReadMacInt32(parseRec + ppNamePtr))', 0),
    ('ReadMacInt8(ReadMacInt32(pb + ioNamePtr))', 0),
    ('Mac2HostAddr(fcb + fcbCName)', 0),
    ('Host2Mac_memcpy(vcb', 0),
    ('Mac2Mac_memcpy(', 0),
    ('Mac_memset(pb', 0),
    ('ReadMacInt32(ReadMacInt32(paramBlock + ioBuffer)', 0),
    ('ReadMacInt16(ReadMacInt32(fcb + fcbVPtr)', 0),
    ('ReadMacInt16(ReadMacInt32(wdcb + wdVCBPtr)', 0),
    # the two zero-length read/write fallbacks keep the original pointer on purpose
    ('Mac2HostAddr(ReadMacInt32(pb + ioBuffer))', 0),
)
EXTFS_REQUIRED = (
    ('extfs_fields_ok(EXTFS_SITE(IOBUF)', 2),
    ('extfs_iobuf_io(fd,', 2),
    ('extfs_fields_ok(EXTFS_SITE(HFS_PB), paramBlock, extfs_hfs_pb_extent(trapWord, hfs), VMGB_ACCESS_READWRITE)', 1),
    ('extfs_fields_ok(EXTFS_SITE(COMM_PB), paramBlock, pb_extent, VMGB_ACCESS_READWRITE)', 1),
    ('extfs_fields_ok(EXTFS_SITE(FCB), fcb, EXTFS_FCB_EXTENT,', 3),
    ('extfs_put_guest_name(ReadMacInt32(pb + ioNamePtr), fs_item->guest_name)', 2),
    ('extfs_finfo_blocks_ok(pb + ioFlFndrInfo', 4),
    ('extfs_copy_pb_to_scratch(pb)', 2),
)
PRIME = {'disk.cpp': ('DISK', 'disk_prime_impl'), 'cdrom.cpp': ('CDROM', 'CDROMPrime'),
         'sony.cpp': ('SONY', 'SonyPrime')}


def source_failures(files):
    """files: {name: text}. Every source-contract expectation, as failure strings."""
    fails = []
    ext = strip_comments(files['extfs.cpp'])
    for site in EXTFS_SITES:
        if f'EXTFS_SITE({site})' not in ext:
            fails.append(f'extfs site {site} is no longer used')
    for pat, n in EXTFS_FORBIDDEN:
        if ext.count(pat) != n:
            fails.append(f'extfs: {pat!r} appears {ext.count(pat)}x, expected {n}')
    for pat, n in EXTFS_REQUIRED:
        if ext.count(pat) != n:
            fails.append(f'extfs: {pat!r} appears {ext.count(pat)}x, expected {n}')
    hfs = function_body(ext, 'ExtFSHFS')
    g = hfs.find('EXTFS_SITE(HFS_PB)')
    if g < 0 or g > hfs.find('switch (trapWord)'):
        fails.append('ExtFSHFS param-block guard is not ahead of the dispatch')
    if 'EXTFS_SITE(FCB)' not in function_body(ext, 'find_fcb'):
        fails.append('find_fcb no longer checks the FCB it returns')
    vals = enum_values()
    try:
        derived = derived_trap_extents(ext, vals)
        table = table_extents(ext, vals)
    except (AssertionError, ValueError) as e:
        fails.append(f'extent derivation: {e}')
    else:
        if len(derived) < 30:
            fails.append(f'only {len(derived)} traps derived; the dispatch parser lost its anchor')
        for trap, pair in sorted(derived.items()):
            if table.get(trap, (0, 0)) != pair:
                fails.append(f'{trap}: table {table.get(trap, (0, 0))} != derived {pair} (hfs off, on)')
        for trap in table:
            if trap not in derived:
                fails.append(f'{trap}: in the extent table but not dispatched')
    for fname, (site, fn) in PRIME.items():
        body = function_body(strip_comments(files[fname]), fn)
        if body.count(f'hle_prime_buffer(NS_PRIME_SITE({site})') != 1:
            fails.append(f'{fname}: {fn} does not resolve ioBuffer through hle_prime_buffer')
        if 'Mac2HostAddr(ReadMacInt32(pb + ioBuffer))' in body:
            fails.append(f'{fname}: {fn} still maps ioBuffer flat')
    return fails


# Deliberate breakages of the call sites; each must make source_failures() non-empty.
SOURCE_MUTATIONS = {
    'drop-hfs-pb-guard': ('extfs.cpp',
        'if (!extfs_fields_ok(EXTFS_SITE(HFS_PB), paramBlock, extfs_hfs_pb_extent(trapWord, hfs), VMGB_ACCESS_READWRITE))\n\t\treturn paramErr;',
        ''),
    'shrink-fcbinfo-extent': ('extfs.cpp',
        'case kFSMGetFCBInfo:  return ioFCBParID + 4;', 'case kFSMGetFCBInfo:  return ioFCBParID;'),
    'new-unlisted-field': ('extfs.cpp',
        '\tif (fcb == 0)\n\t\treturn rfNumErr;\n\tconst uint32 cnid = ReadMacInt32(fcb + fcbFlNm);\n\tif (cnid == 0)\n\t\treturn fnOpnErr;\n\tconst uint32 handle = ReadMacInt32(fcb + fcbCatPos);\n\n\t// Validate handle against active table + CNID',
        '\tif (fcb == 0)\n\t\treturn rfNumErr;\n\tconst uint32 cnid = ReadMacInt32(fcb + fcbFlNm);\n\tif (cnid == 0)\n\t\treturn fnOpnErr;\n\tconst uint32 handle = ReadMacInt32(fcb + fcbCatPos);\n\tWriteMacInt32(pb + ioMisc, 0);\n\n\t// Validate handle against active table + CNID'),
    'flat-read-buffer': ('extfs.cpp',
        'if (read_count && !extfs_fields_ok(EXTFS_SITE(IOBUF), read_buf_addr, read_count, VMGB_ACCESS_WRITE))\n\t\treturn paramErr;',
        '(void)Mac2HostAddr(ReadMacInt32(pb + ioBuffer));'),
    'flat-wd-name-copy': ('extfs.cpp',
        '\tif (wd_name_dst) {\n\t\tfor (uint32 i = 0; i < 28; ++i)\n\t\t\tWriteMacInt8(wd_name_dst + i, ReadMacInt8(wd_vcb + vcbVN + i));\n\t}',
        '\tif (wd_name_dst)\n\t\tMac2Mac_memcpy(ReadMacInt32(pb + ioNamePtr), wd_vcb + vcbVN, 28);'),
    'fcb-unchecked': ('extfs.cpp',
        '\tif (!extfs_fields_ok(EXTFS_SITE(FCB), fcb, EXTFS_FCB_EXTENT, VMGB_ACCESS_READWRITE))\n\t\treturn 0;',
        ''),
    'disk-prime-flat': ('disk.cpp',
        'void *const buffer = hle_prime_buffer(NS_PRIME_SITE(DISK), buffer_addr, (uint32)length);',
        'void *const buffer = Mac2HostAddr(ReadMacInt32(pb + ioBuffer));'),
    'sony-prime-flat': ('sony.cpp',
        'void *const buffer = hle_prime_buffer(NS_PRIME_SITE(SONY), buffer_addr, (uint32)length);',
        'void *const buffer = Mac2HostAddr(buffer_addr);'),
}


class SourceContractTest(unittest.TestCase):
    def setUp(self):
        # The real files in shared/, not the SheepShaver/src symlinks.
        self.files = {n: (SHARED / n).read_text(encoding='latin-1') for n in ('extfs.cpp', 'disk.cpp', 'cdrom.cpp', 'sony.cpp')}

    def test_production_sources(self):
        self.assertEqual(source_failures(self.files), [])

    def test_extent_table_matches_handlers(self):
        ext = strip_comments(self.files['extfs.cpp'])
        vals = enum_values()
        derived = derived_trap_extents(ext, vals)
        # spot values an independent reader can check against extfs_defs.h
        self.assertEqual(derived['kFSMGetVolInfo'], (64, 122))
        self.assertEqual(derived['kFSMGetCatInfo'], (108, 108))
        # HFileParam ends at ioFlMdDat (80); 80..107 are CInfoPBRec-only.
        self.assertEqual(derived['kFSMGetFileInfo'], (80, 80))
        self.assertEqual(derived['kFSMClose'], (26, 26))
        # Non-HFS PBGetVol reads ioNamePtr and writes ioVRefNum of its IOParam.
        self.assertEqual(derived['kFSMGetVol'], (24, 24))

    def test_unix_finfo_uses_typed_scalars(self):
        unix_extfs = strip_comments((SHARED / 'Unix' / 'extfs_unix.cpp').read_text(encoding='latin-1'))
        for fn in ('get_finfo', 'set_finfo'):
            body = function_body(unix_extfs, fn)
            self.assertNotIn('Mac2HostAddr(', body, f'extfs_unix.cpp:{fn} must not borrow a bare host pointer')

    def test_mutations_are_caught(self):
        for name, (fname, old, new) in SOURCE_MUTATIONS.items():
            with self.subTest(mutation=name):
                self.assertEqual(self.files[fname].count(old), 1, f'mutation anchor for {name} is not unique')
                files = dict(self.files)
                files[fname] = files[fname].replace(old, new)
                self.assertNotEqual(source_failures(files), [], f'mutation {name} SURVIVED')


# --------------------------------------------------------------------------
# 3. #1967 sites: emul_op.cpp, shared/audio.cpp, shared/sony.cpp
# --------------------------------------------------------------------------

MAC_WIDTH = {'8': 1, '16': 2, '32': 4}


def case_body(text, label):
    """Text of one `case LABEL:` arm of a switch, up to the next case/default at
    the same indentation.  Pattern-based, not a parser: good enough for the
    fixed-format EmulOp dispatch, and a mis-cut shows up as a derivation error."""
    found = list(re.finditer(r'^([ \t]*)case ' + re.escape(label) + r':', text, re.M))
    if not found:
        raise AssertionError(f'case {label} not found')
    # the outermost arm: AudioDispatch's CanDo switch names the same labels
    # one level deeper, and those arms are one-line `return 1`s
    m = min(found, key=lambda f: len(f.group(1)))
    indent = m.group(1)
    nxt = re.compile(r'^' + re.escape(indent) + r'(?:case \w+:|default:)', re.M)
    n = nxt.search(text, m.end())
    return text[m.end():n.start() if n else len(text)]


def stack_extent(body):
    """(first offset, bytes) of every flat A7-relative access in an EmulOp arm,
    re-derived from the accessors themselves -- the number the stack guard must
    cover.  Guard calls are excluded (they name the extent, they do not touch)."""
    ends, starts = [], []
    for m in re.finditer(r'(?:Read|Write)MacInt(8|16|32)\(r->a\[7\] \+ (\d+)', body):
        off = int(m.group(2))
        starts.append(off)
        ends.append(off + MAC_WIDTH[m.group(1)])
    if not ends:
        raise AssertionError('no A7-relative access found')
    return min(starts), max(ends) - min(starts)


# (case label, site, extent the guard must pass)
# OP_GET_SCRAP left this table with #3741: it no longer reads the 68k stack at
# all (the staged-import stub passes its step in D1/D2 and the ROM GetScrap
# consumes the caller's arguments), so there is no A7 extent to guard.
EMULOP_STACK_GUARDS = (
    ('OP_PUT_SCRAP', 'EMULOP_STACK'),
    ('OP_DEBUG_STR', 'EMULOP_STACK'),
)
EMULOP_FORBIDDEN = (
    'Mac2HostAddr(ReadMacInt32(r->a[0]))',               # the old ADBOp line
    'PutScrap(ReadMacInt32(r->a[7] + 8), Mac2HostAddr(',  # the old PutScrap line
    'uint8 *pstr = Mac2HostAddr(',                        # the old DebugStr line
)


def audio_enum_values():
    vals = {}
    text = (SHARED / 'include/audio_defs.h').read_text(encoding='latin-1')
    for m in re.finditer(r'\b(scd_\w+|sil_\w+|ci_\w+|SIZEOF_scd|SIZEOF_ci)\s*=\s*(\d+)', text):
        vals[m.group(1)] = int(m.group(2))
    return vals


def audio_derived_extents(audio, vals):
    """{selector: bytes AudioGetInfo writes at infoPtr}, from its own case arms."""
    body = function_body(audio, 'AudioGetInfo')
    sw = body[body.index('switch (selector) {'):]
    result, labels, chunk = {}, [], []
    for line in sw.split('\n')[1:]:
        if re.search(r'\bdefault:', line):
            break
        labs = re.findall(r'case (si\w+):', line)
        if labs and chunk and not labels:
            chunk = []
        labels += labs
        chunk.append(line)
        if labels and re.search(r'\b(?:break|return)\b', line) and not re.search(r'return (?:memFullErr|paramErr)', line):
            ext = 0
            for m in re.finditer(r'WriteMacInt(8|16|32)\(infoPtr(?: \+ (\w+))?,', '\n'.join(chunk)):
                off = vals[m.group(2)] if m.group(2) else 0
                ext = max(ext, off + MAC_WIDTH[m.group(1)])
            if re.search(r'ReadMacInt\d+\(infoPtr', '\n'.join(chunk)):
                raise AssertionError('AudioGetInfo reads infoPtr; the extent model assumes writes only')
            for lab in labels:
                result[lab] = ext
            labels, chunk = [], []
    return result


def audio_table_extents(audio, vals):
    body = function_body(audio, 'audio_info_extent')
    result, labels = {}, []
    for line in body.split('\n'):
        labels += re.findall(r'case (si\w+):', line)
        m = re.search(r'return ([^;]+);', line)
        if m and labels:
            expr = m.group(1).strip()
            result.update({lab: evaluate(expr, vals) for lab in labels})
            labels = []
    return result


def site_name_failures(header, helper):
    """Every NS_HLE_SITE_* id has the printed name its spelling predicts, in order."""
    enum = re.search(r'enum \{(.*?)NS_HLE_SITE_COUNT', header, re.S).group(1)
    ids = re.findall(r'\bNS_HLE_SITE_(\w+)', strip_comments(enum))
    names = re.findall(r'"([a-z0-9-]+)"', re.search(r'k_site_names\[\] = \{(.*?)\};', helper, re.S).group(1))
    want = [i.lower().replace('_', '-') for i in ids]
    return [] if names == want else [f'site names {names} != enum-derived {want}']


def adb_touches(op):
    """Reference model, read from shared/adb.cpp ADBOp(): the data buffer is
    touched only by Listen (cmd 2) or Talk (cmd 3), and never by a reset
    (op & 0x0f == 0), whatever the address."""
    return (op & 0x0f) != 0 and ((op >> 2) & 3) >= 2


def adb_predicate_failures(adb):
    """Evaluate the call site's own adb_touches_buf expression for all 256 ops.
    #1967 B1: resolving the buffer for SendReset (NULL dataBuffPtr) refused it
    on the OldWorld arm, so an over-wide predicate is a behaviour change, and an
    over-narrow one leaves a touched buffer unresolved."""
    m = re.search(r'const bool adb_touches_buf = ([^;]+);', adb)
    if m is None:
        return ['OP_ADBOP: adb_touches_buf predicate not found']
    expr = m.group(1).replace('&&', ' and ').replace('||', ' or ')
    expr = re.sub(r'\btrue\b', 'True', re.sub(r'\bfalse\b', 'False', expr))
    if not re.fullmatch(r'[\w\s()&|<>=!+\-*0-9x]+', expr):
        return [f'OP_ADBOP: predicate {m.group(1)!r} is not a simple expression']
    bad = [op for op in range(256)
           if bool(eval(expr, {}, {'adb_op': op})) != adb_touches(op)]
    return [f'OP_ADBOP: predicate disagrees with ADBOp() on ops {bad[:6]}'] if bad else []


def remaining_failures(files):
    fails = []
    emul = strip_comments(files['emul_op.cpp'])
    audio = strip_comments(files['audio.cpp'])
    sony = strip_comments(files['sony.cpp'])

    # ExtFS now separates READ arguments from its WRITE result. Derive the
    # argument extent from actual accesses, then require the result guard both
    # before the service side effect and again after possible nested execution.
    for label, site, result_offset in [('OP_EXTFS_COMM','EXTFS_COMM_STACK',14), ('OP_EXTFS_HFS','EXTFS_HFS_STACK',20)]:
        body = case_body(emul, label)
        start, length = stack_extent(body)
        read_guard = f'hle_guest_fields_ok_access(NS_HLE_SITE({site}), r->a[7] + {start}, {length}, VMGB_ACCESS_READ)'
        write_guard = f'hle_guest_fields_ok_access(NS_HLE_SITE({site}), result_addr, 2, VMGB_ACCESS_WRITE)'
        call = body.index('const int16 result = ExtFS')
        first = re.search(r'ReadMacInt\d+\(r->a\[7\]',body)
        if read_guard not in body or (first and body.index(read_guard)>first.start()): fails.append(label+': READ arguments not guarded')
        if f'const uint32 result_addr = r->a[7] + {result_offset};' not in body: fails.append(label+': incorrect result address')
        if f'if (r->a[7] > UINT32_MAX - {result_offset+2}u) break;' not in body: fails.append(label+': missing overflow refusal')
        if write_guard not in body[:call] or write_guard not in body[call:]: fails.append(label+': WRITE result lacks pre/post-call admission')
        if body.rfind(write_guard)>body.index('WriteMacInt16(result_addr, result)'): fails.append(label+': result written before revalidation')

    # EmulOp 68k-stack guards: present, ahead of the first flat access, and
    # covering exactly the bytes the arm's own accessors touch.
    for label, site in EMULOP_STACK_GUARDS:
        try:
            body = case_body(emul, label)
            start, length = stack_extent(body)
        except AssertionError as e:
            fails.append(f'{label}: {e}')
            continue
        guard = f'hle_guest_fields_ok(NS_HLE_SITE({site}), r->a[7] + {start}, {length})'
        g = body.find(guard)
        first = re.search(r'(?:Read|Write)MacInt\d+\(r->a\[7\]', body)
        if g < 0:
            fails.append(f'{label}: missing stack guard {guard!r}')
        elif first and first.start() < g:
            fails.append(f'{label}: a stack access precedes the guard')
    for pat in EMULOP_FORBIDDEN:
        if pat in emul:
            fails.append(f'emul_op: flat shape {pat!r} is back')
    adb = case_body(emul, 'OP_ADBOP')
    for pat in ('hle_guest_fields_ok(NS_HLE_SITE(ADB_OP_BLOCK), adb_block, 4)',
                'hle_guest_fields_ok(NS_HLE_SITE(ADB_OP_BUF), adb_buf_addr, 9)',
                'ADBOp(r->d[0], adb_buf)'):
        if pat not in adb:
            fails.append(f'OP_ADBOP: missing {pat!r}')
    fails += adb_predicate_failures(adb)
    if 'hle_guest_fields_ok_access(NS_HLE_SITE(SCRAP_PUT_BUF)' not in case_body(emul, 'OP_PUT_SCRAP'):
        fails.append('OP_PUT_SCRAP: data block not resolved through the span layer')
    if case_body(emul, 'OP_DEBUG_STR').count('hle_guest_fields_ok_access(NS_HLE_SITE(DEBUG_STR)') != 2:
        fails.append('OP_DEBUG_STR: length byte and string are not both resolved')

    # audio: GetSource output, GetInfo record (extent re-derived per selector),
    # and the handle block; no flat write-through-a-read left.
    if re.search(r'WriteMacInt\d+\(ReadMacInt32\(', audio):
        fails.append('audio: a flat write through a guest-read pointer is back')
    gs = case_body(audio, 'kSoundComponentGetSourceSelect')
    if 'hle_guest_fields_ok(NS_HLE_SITE(AUDIO_SOURCE_OUT), source_out, 4)' not in gs:
        fails.append('audio: GetSource output is not checked')
    gi = function_body(audio, 'AudioGetInfo')
    g = gi.find('hle_guest_fields_ok(NS_HLE_SITE(AUDIO_INFO_OUT), infoPtr, audio_info_extent(selector))')
    if g < 0 or g > gi.find('switch (selector)'):
        fails.append('audio: GetInfo infoPtr is not checked ahead of the dispatch')
    if re.search(r'=\s*ReadMacInt32\(h\)', gi):
        fails.append('audio: GetInfo reads a handle master pointer without audio_info_list_block')
    if gi.count('audio_info_list_block(h, ') != 3:
        fails.append('audio: not every *Available handle goes through audio_info_list_block')
    vals = audio_enum_values()
    try:
        derived = audio_derived_extents(audio, vals)
        table = audio_table_extents(audio, vals)
    except (AssertionError, ValueError, KeyError) as e:
        fails.append(f'audio extent derivation: {e}')
    else:
        if len(derived) < 12:
            fails.append(f'only {len(derived)} GetInfo selectors derived; the parser lost its anchor')
        for sel, ext in sorted(derived.items()):
            if table.get(sel, 0) != ext:
                fails.append(f'audio {sel}: table {table.get(sel, 0)} != derived {ext}')

    # sony: both csParam+2 pointers.
    if 'hle_guest_span(NS_HLE_SITE(SONY_CONTROL_BUF), ReadMacInt32(pb + csParam + 2), 2880*512)' not in sony:
        fails.append('sony: Control SC buffer is not resolved through the span layer')
    if 'Mac2HostAddr(ReadMacInt32(pb + csParam + 2))' in sony:
        fails.append('sony: Control SC buffer is mapped flat again')
    st = function_body(sony, 'SonyStatus')
    g = st.find('hle_guest_fields_ok(NS_HLE_SITE(SONY_STATUS_BUF), adr, 8)')
    if g < 0 or g > st.find('WriteMacInt32(adr'):
        fails.append('sony: Status 6 output is not checked before it is written')

    fails += site_name_failures(files['hle_guest_span.h'], files['hle_guest_span.cpp'])
    return fails


REMAINING_MUTATIONS = {
    'drop-hfs-stack-guard': ('emul_op.cpp',
        'hle_guest_fields_ok_access(NS_HLE_SITE(EXTFS_HFS_STACK), r->a[7] + 4, 16, VMGB_ACCESS_READ)', 'true'),
    'shrink-hfs-stack-extent': ('emul_op.cpp',
        'NS_HLE_SITE(EXTFS_HFS_STACK), r->a[7] + 4, 16, VMGB_ACCESS_READ)', 'NS_HLE_SITE(EXTFS_HFS_STACK), r->a[7] + 4, 14, VMGB_ACCESS_READ)'),
    'drop-comm-stack-guard': ('emul_op.cpp',
        'hle_guest_fields_ok_access(NS_HLE_SITE(EXTFS_COMM_STACK), r->a[7] + 4, 10, VMGB_ACCESS_READ)', 'true'),
    'adb-flat-buffer': ('emul_op.cpp',
        'hle_guest_fields_ok(NS_HLE_SITE(ADB_OP_BUF), adb_buf_addr, 9)',
        'true'),
    'adb-resolve-null-reset-buffer': ('emul_op.cpp',
        'const bool adb_touches_buf = (adb_op & 0x0f) != 0 && ((adb_op >> 2) & 3) >= 2;',
        'const bool adb_touches_buf = true;'),
    'adb-skip-listen': ('emul_op.cpp',
        'const bool adb_touches_buf = (adb_op & 0x0f) != 0 && ((adb_op >> 2) & 3) >= 2;',
        'const bool adb_touches_buf = (adb_op & 0x0f) != 0 && ((adb_op >> 2) & 3) >= 3;'),
    'put-scrap-flat': ('emul_op.cpp',
        'hle_guest_fields_ok_access(NS_HLE_SITE(SCRAP_PUT_BUF), scrap_addr,',
        'true; (void)('),
    'debug-str-unresolved-string': ('emul_op.cpp',
        'hle_guest_fields_ok_access(NS_HLE_SITE(DEBUG_STR), pstr_addr, 1u + pstr_len, VMGB_ACCESS_READ)',
        'true'),
    'audio-getsource-flat': ('audio.cpp',
        '\t\t\t\tif (!hle_guest_fields_ok(NS_HLE_SITE(AUDIO_SOURCE_OUT), source_out, 4))\n\t\t\t\t\treturn paramErr;\t// #1967, see the top of this file\n',
        ''),
    'audio-getinfo-unchecked': ('audio.cpp',
        '\tif (!hle_guest_fields_ok(NS_HLE_SITE(AUDIO_INFO_OUT), infoPtr, audio_info_extent(selector)))\n\t\treturn paramErr;\n',
        ''),
    'audio-shrink-hwformat-extent': ('audio.cpp',
        '\t\t\treturn scd_reserved + 4;', '\t\t\treturn scd_reserved;'),
    'audio-new-unlisted-selector-write': ('audio.cpp',
        '\t\tcase siHardwareVolumeSteps:\n\t\t\tWriteMacInt16(infoPtr, 7);',
        '\t\tcase siHardwareVolumeSteps:\n\t\t\tWriteMacInt32(infoPtr, 7);'),
    'audio-list-block-bypass': ('audio.cpp',
        '\t\t\tuint32 lp;\n\t\t\tif (!audio_info_list_block(h, audio_sample_rates.size() * 4, &lp))\n\t\t\t\treturn paramErr;',
        '\t\t\tuint32 lp = ReadMacInt32(h);'),
    'sony-sc-flat': ('sony.cpp',
        'hle_guest_span(NS_HLE_SITE(SONY_CONTROL_BUF), ReadMacInt32(pb + csParam + 2), 2880*512)',
        'Mac2HostAddr(ReadMacInt32(pb + csParam + 2))'),
    'sony-status-unchecked': ('sony.cpp',
        'if (!hle_guest_fields_ok(NS_HLE_SITE(SONY_STATUS_BUF), adr, 8)) {', 'if (0) {'),
    'site-name-misordered': ('hle_guest_span.cpp',
        '\t"adb-op-block",\n\t"adb-op-buf",', '\t"adb-op-buf",\n\t"adb-op-block",'),
}


class RemainingSitesContractTest(unittest.TestCase):
    """#1967: the rest of #1759's Class A that the recipe arm reaches."""
    def setUp(self):
        self.files = {
            'emul_op.cpp': (ROOT / 'src/emul_op.cpp').read_text(encoding='latin-1'),
            'audio.cpp': (SHARED / 'audio.cpp').read_text(encoding='latin-1'),
            'sony.cpp': (SHARED / 'sony.cpp').read_text(encoding='latin-1'),
            'hle_guest_span.h': (INCLUDE / 'hle_guest_span.h').read_text(),
            'hle_guest_span.cpp': HELPER.read_text(),
        }

    def test_production_sources(self):
        self.assertEqual(remaining_failures(self.files), [])

    def test_derived_extents(self):
        # spot values an independent reader can check by hand
        emul = strip_comments(self.files['emul_op.cpp'])
        self.assertEqual(stack_extent(case_body(emul, 'OP_EXTFS_HFS')), (4, 16))
        self.assertEqual(stack_extent(case_body(emul, 'OP_EXTFS_COMM')), (4, 10))
        self.assertEqual(stack_extent(case_body(emul, 'OP_PUT_SCRAP')), (4, 12))
        d = audio_derived_extents(strip_comments(self.files['audio.cpp']), audio_enum_values())
        self.assertEqual(d['siHardwareFormat'], 28)
        self.assertEqual(d['siCompressionFactor'], 20)
        self.assertEqual(d['siSampleRateAvailable'], 6)
        self.assertEqual(d['siSampleSize'], 2)
        self.assertEqual(d['siHardwareVolume'], 4)

    def test_mutations_are_caught(self):
        for name, (fname, old, new) in REMAINING_MUTATIONS.items():
            with self.subTest(mutation=name):
                self.assertEqual(self.files[fname].count(old), 1, f'mutation anchor for {name} is not unique')
                files = dict(self.files)
                files[fname] = files[fname].replace(old, new)
                self.assertNotEqual(remaining_failures(files), [], f'mutation {name} SURVIVED')

    def test_unnamed_site_does_not_compile(self):
        # the static_assert in hle_guest_span.cpp is the guard against a new enum
        # value without a printed name; prove it fires
        src = HELPER.read_text().replace('\t"sony-status-buf",\n', '')
        with tempfile.TemporaryDirectory() as d:
            with self.assertRaises(subprocess.CalledProcessError):
                build_and_run(src, d)

# --------------------------------------------------------------------------
# 4. route (#2017)
# --------------------------------------------------------------------------

POLICY = INCLUDE / 'vm_guest_buffer_policy.h'
VMGB_CPP = ROOT / 'src/machine/vm_guest_buffer.cpp'

ROUTE_DRIVER = r'''
#include <stdio.h>
#include "vm_guest_buffer_policy.h"

/* The production region list (vm_guest_buffer.cpp): RAM, ROM area, SheepMem. */
static const vmgb_region_t R[3] = {
	{ 0x00000000u, 0x10000000u },   /* RAM 256 MiB                       */
	{ 0x50000000u, 0x00500000u },   /* ROMBase + ROM_AREA_SIZE           */
	{ 0x50510000u, 0x00080000u },   /* SheepMem, after the 64K sig stack */
};
/* plus one trapped page INSIDE RAM: device space wins over a declared region */
static int mmio(uint32_t a) { return (a >= 0xf3000000u && a < 0xf3080000u) || (a >> 12) == 0x0ff00u; }

#define CASE(name, paged, addr, len) \
	printf("ROUTE %s %d\n", name, vmgb_route(R, 3, paged, mmio, addr, len))

int main(void)
{
	CASE("zero", 0, 0x1000u, 0);
	CASE("wrap", 0, 0xfffffff0u, 0x20);
	CASE("mmio_start", 0, 0xf3000000u, 4);
	CASE("mmio_end", 0, 0xf2fffffeu, 4);
	CASE("mmio_in_ram", 1, 0x0ff00010u, 4);
	CASE("ram_nommu", 0, 0x1000u, 512);
	CASE("ram_paged", 1, 0x1000u, 512);
	CASE("rom_name_paged", 1, 0x50012340u, 32);        /* (a) ROM Pascal string */
	CASE("sheepmem_paged", 1, 0x50510040u, 64);        /* (a) thunk-area data   */
	CASE("rom_to_sheepmem_paged", 1, 0x504ffff0u, 0x20); /* crosses the sig stack */
	CASE("sigstack_paged", 1, 0x50500100u, 16);
	CASE("vram_nommu", 0, 0x50590000u, 0x4000);        /* (b) Prime into VRAM   */
	CASE("vram_paged", 1, 0x50590000u, 0x4000);
	CASE("aperture_nommu", 0, 0x81000000u, 0x200);
	CASE("above_ram_nommu", 0, 0x102d5e00u, 256);
	CASE("above_ram_paged", 1, 0x102d5e00u, 256);      /* the #1691 shape      */
	CASE("cross_ram_end_paged", 1, 0x0ffffff0u, 0x20);
	CASE("cross_ram_end_nommu", 0, 0x0ffffff0u, 0x20);
	return 0;
}
'''

SLOW = -1
ROUTE_EXPECT = {
    'zero': 'VMGB_REFUSED_ZERO_LEN',
    'wrap': 'VMGB_REFUSED_WRAP',
    'mmio_start': 'VMGB_REFUSED_MMIO',
    'mmio_end': 'VMGB_REFUSED_MMIO',
    'mmio_in_ram': 'VMGB_REFUSED_MMIO',
    'ram_nommu': 'VMGB_SERVED_HOST_REGION',
    'ram_paged': 'VMGB_SERVED_HOST_REGION',
    'rom_name_paged': 'VMGB_SERVED_HOST_REGION',
    'sheepmem_paged': 'VMGB_SERVED_HOST_REGION',
    'rom_to_sheepmem_paged': SLOW,
    'sigstack_paged': SLOW,
    'vram_nommu': 'VMGB_SERVED_FLAT_NO_MMU',
    'vram_paged': SLOW,
    'aperture_nommu': 'VMGB_SERVED_FLAT_NO_MMU',
    'above_ram_nommu': 'VMGB_SERVED_FLAT_NO_MMU',
    'above_ram_paged': SLOW,
    'cross_ram_end_paged': SLOW,
    'cross_ram_end_nommu': 'VMGB_SERVED_FLAT_NO_MMU',
}

ROUTE_MUTATIONS = {
    'no-flat-without-mmu': ('\tif (!paged_mmu_active)\n\t\treturn VMGB_SERVED_FLAT_NO_MMU;\n', ''),
    'regions-before-mmio': (
        '\tif (is_mmio(addr) || is_mmio(addr + len - 1))\n\t\treturn VMGB_REFUSED_MMIO;\n'
        '\tfor (unsigned i = 0; i < n_regions; i++)\n'
        '\t\tif (vmgb_span_inside(regions[i].base, regions[i].size, addr, len))\n'
        '\t\t\treturn VMGB_SERVED_HOST_REGION;\n',
        '\tfor (unsigned i = 0; i < n_regions; i++)\n'
        '\t\tif (vmgb_span_inside(regions[i].base, regions[i].size, addr, len))\n'
        '\t\t\treturn VMGB_SERVED_HOST_REGION;\n'
        '\tif (is_mmio(addr) || is_mmio(addr + len - 1))\n\t\treturn VMGB_REFUSED_MMIO;\n'),
    'start-only-bound': ('return a >= lo && a + (uint64_t)len <= hi;', 'return a >= lo && a < hi;'),
    'mmio-start-only': ('if (is_mmio(addr) || is_mmio(addr + len - 1))', 'if (is_mmio(addr))'),
}


def enum_codes():
    """VMGB_* name -> value, read from the header this build uses."""
    body = (INCLUDE / 'vm_guest_buffer.h').read_text()
    body = body[body.index('VMGB_SERVED_HOST_REGION = 0'):body.index('VMGB_REASON_COUNT')]
    names = re.findall(r'\b(VMGB_\w+)\s*[,=]', body)
    return {n: i for i, n in enumerate(names)}


def route_failures(policy_source):
    cxx = compiler()
    with tempfile.TemporaryDirectory() as d:
        w = Path(d)
        shutil.copy(INCLUDE / 'vm_guest_buffer.h', w / 'vm_guest_buffer.h')
        (w / 'vm_guest_buffer_policy.h').write_text(policy_source)
        (w / 'drv.cpp').write_text(ROUTE_DRIVER)
        subprocess.run([cxx, '-std=c++11', '-Wall', '-Werror', '-I', str(w), str(w / 'drv.cpp'),
                        '-o', str(w / 'drv')], check=True, capture_output=True, text=True, timeout=120)
        out = subprocess.run([str(w / 'drv')], check=True, capture_output=True, text=True, timeout=30).stdout
    codes = enum_codes()
    got = dict(re.findall(r'ROUTE (\S+) (-?\d+)', out))
    fails = []
    for name, want in ROUTE_EXPECT.items():
        want_v = want if isinstance(want, int) else codes[want]
        if int(got.get(name, 99)) != want_v:
            fails.append(f'{name}: want {want} ({want_v}) got {got.get(name)}')
    return fails


class RouteTest(unittest.TestCase):
    def setUp(self):
        self.src = POLICY.read_text()

    def test_production_route(self):
        self.assertEqual(route_failures(self.src), [])

    def test_route_mutations_are_caught(self):
        for name, (old, new) in ROUTE_MUTATIONS.items():
            with self.subTest(mutation=name):
                self.assertEqual(self.src.count(old), 1, f'mutation anchor for {name} is not unique')
                self.assertNotEqual(route_failures(self.src.replace(old, new)), [],
                                    f'mutation {name} SURVIVED')

    def test_resolver_feeds_the_data_side_regions(self):
        """The region list is the other half of (a): the data side must use ROMBase +
        ROM_AREA_SIZE and the SheepMem allocation, never the #1366 exec declaration
        (withheld by NS_HOST_EXEC_SEAL_THUNK=0 or a failed layout check)."""
        code = strip_comments(VMGB_CPP.read_text())
        self.assertNotIn('ns_host_thunk_base', code)
        self.assertNotIn('ns_host_rom_area_size', code)
        self.assertIn('{ ns_sheepmem_data_base, ns_sheepmem_data_size }', code)
        self.assertIn('{ (uint32_t)ROMBase, ROMBase != 0 ? (uint32_t)ROM_AREA_SIZE : 0u }', code)
        self.assertIn('vmgb_route(regions, 3, g_paged_mmu_active ? 1 : 0,', code)
        # a served route must resolve through the flat accessors' own function
        self.assertIn('if (route == VMGB_SERVED_HOST_REGION || route == VMGB_SERVED_FLAT_NO_MMU)\n'
                      '\t\t\t\thost = (uint8_t *)vm_do_get_real_address_width(addr, len);', code)
        main = strip_comments((ROOT / 'src/Unix/unix_lifecycle.cpp').read_text())
        init = main[main.index('bool SheepMem::Init(void)'):]
        init = init[:init.index('[HOST-EXEC-WINDOW]')]
        # published before, and outside, the exec-window condition
        self.assertIn('ns_sheepmem_data_base = (uint32)base;', init)
        self.assertIn('ns_sheepmem_data_size = size;', init)
        self.assertLess(init.index('ns_sheepmem_data_size = size;'), init.index('if (ROMBaseHost &&'))


# --------------------------------------------------------------------------
# 5. extfs zero-length span (#2017 c)
# --------------------------------------------------------------------------

EXTFS_DRIVER = r'''
#include <stdint.h>
#include <stdio.h>
#include "vm_guest_buffer.h"
#include "hle_guest_span.h"
typedef uint8_t uint8;
typedef uint32_t uint32;
uint32_t RAMBase = 0, RAMSize = 0x01000000u;
static unsigned helper_calls;
#define HOSTBASE ((uintptr_t)0x100000000ull)
typedef uintptr_t uintptr;
static const uintptr VMBaseDiff = HOSTBASE;
static uint8 *Mac2HostAddr(uint32 a) { return (uint8 *)(HOSTBASE + a); }
extern "C" int ns_m18_hle_guest_buffer_xlate_on(void) { return 1; }
extern "C" const char *vm_guest_buffer_reason_name(int) { return "x"; }
extern "C" uint8_t *vm_guest_buffer_host_ex(uint32_t, uint32_t, int *, uint32_t *, int *);
extern "C" uint8_t *vm_guest_buffer_host_access_ex(uint32_t addr, uint32_t len, int,
    int *r, uint32_t *pa, int *ar) {
    return vm_guest_buffer_host_ex(addr, len, r, pa, ar);
}
extern "C" uint8_t *vm_guest_buffer_host_ex(uint32_t addr, uint32_t len, int *r, uint32_t *pa, int *ar)
{
	helper_calls++;
	*pa = 0; *ar = -1;
	if (len == 0) { *r = VMGB_REFUSED_ZERO_LEN; return NULL; }
	*r = VMGB_SERVED_HOST_REGION;
	return (uint8_t *)(HOSTBASE + addr);
}
#define EXTFS_SITE(s) NS_HLE_SITE_EXTFS_##s
/* EXTFS_SPAN */
int main(void)
{
	uint8 *z = extfs_span(EXTFS_SITE(NAME_IN), 0x1234, 0, VMGB_ACCESS_READ);
	printf("ZERO %llx calls=%u\n", (unsigned long long)((uintptr_t)z - (z ? HOSTBASE : 0)), helper_calls);
	uint8 *n = extfs_span(EXTFS_SITE(NAME_IN), 0x1234, 5, VMGB_ACCESS_READ);
	printf("FIVE %llx calls=%u\n", (unsigned long long)((uintptr_t)n - (n ? HOSTBASE : 0)), helper_calls);
	return 0;
}
'''


def extfs_span_source(text):
    m = re.search(r'static inline uint8 \*extfs_span\(int site, uint32 addr, uint32 len,\s*int access\)\n\{.*?\n\}\n',
                  text, re.S)
    if m is None:
        raise AssertionError('extfs_span (SHEEPSHAVER branch) not found')
    return m.group(0)


def extfs_failures(extfs_text):
    cxx = compiler()
    with tempfile.TemporaryDirectory() as d:
        w = Path(d)
        (w / 'drv.cpp').write_text(EXTFS_DRIVER.replace('/* EXTFS_SPAN */', extfs_span_source(extfs_text)))
        (w / 'hle_guest_span.cpp').write_text(HELPER.read_text())
        subprocess.run([cxx, '-std=c++11', '-Wall', '-I', str(INCLUDE), str(w / 'drv.cpp'),
                        str(w / 'hle_guest_span.cpp'), '-o', str(w / 'drv')],
                       check=True, capture_output=True, text=True, timeout=120)
        out = subprocess.run([str(w / 'drv')], check=True, capture_output=True, text=True, timeout=30).stdout
    fails = []
    if 'ZERO 1234 calls=0' not in out:
        fails.append(f'len 0 must return the flat pointer without asking the helper: {out!r}')
    if 'FIVE 1234 calls=1' not in out:
        fails.append(f'len 5 must go through the helper: {out!r}')
    return fails


class ExtfsZeroLengthTest(unittest.TestCase):
    def setUp(self):
        self.text = (SHARED / 'extfs.cpp').read_text(encoding='latin-1')

    def test_zero_length_span_keeps_flat_pointer(self):
        self.assertEqual(extfs_failures(self.text), [])

    def test_mutation_zero_length_to_helper_is_caught(self):
        old = 'if (len == 0) return (uint8 *)(VMBaseDiff + (uintptr)addr);'
        self.assertEqual(self.text.count(old), 1)
        self.assertNotEqual(extfs_failures(self.text.replace(old, 'if (false) return (uint8 *)(VMBaseDiff + (uintptr)addr);')),
                            [], 'mutation SURVIVED')


# --------------------------------------------------------------------------
# 6. #1695 video path: SheepShaver/src/video.cpp NDRV Control/Status handlers
# --------------------------------------------------------------------------

VIDEO_BACKENDS = (SHARED / 'SDL/video_sdl3.cpp',)


def video_defs_values():
    """Record offsets and csc codes from video_defs.h (explicit `= N` only)."""
    vals = {}
    text = strip_comments((INCLUDE / 'video_defs.h').read_text(encoding='latin-1'))
    for m in re.finditer(r'\b(\w+)\s*=\s*(0x[0-9a-fA-F]+|\d+)\b', text):
        vals.setdefault(m.group(1), int(m.group(2), 0))
    return vals


def strip_debug(text):
    """Drop every D(...) statement, balanced over lines: DEBUG is 0 in video.cpp,
    so those accesses are not compiled, and their continuation lines would
    otherwise look like real accesses."""
    out, i = [], 0
    while True:
        j = text.find('D(bug(', i)
        if j < 0:
            out.append(text[i:])
            return ''.join(out)
        out.append(text[i:j])
        depth, k = 0, j + 1
        while True:
            depth += {'(': 1, ')': -1}.get(text[k], 0)
            k += 1
            if depth == 0:
                break
        out.append('\n' * text[j:k].count('\n'))
        i = k


def offset_sum(expr, vals):
    """Value of a `+ a + 4 ...` suffix after a base pointer (empty = 0)."""
    return evaluate(expr.strip().lstrip('+').strip(), vals) if expr.strip() else 0


def backend_mode_change_extent(texts, vals):
    """Bytes of VDSwitchInfoRec every backend's video_mode_change() touches."""
    ext = 0
    for text in texts:
        body = function_body(strip_comments(text), 'video_mode_change')
        found = False
        for m in re.finditer(r'(?:Read|Write)MacInt(8|16|32)\(ParamPtr((?:\s*\+\s*\w+)+)', body):
            ext = max(ext, offset_sum(m.group(2), vals) + MAC_WIDTH[m.group(1)])
            found = True
        if not found:
            raise AssertionError('a backend video_mode_change() touches no ParamPtr field')
        if re.search(r'\bParamPtr\b(?!\s*\+)', body.split('{', 1)[1]):
            raise AssertionError('a backend video_mode_change() uses ParamPtr other than +field')
    return ext


def switch_arms(fn_body):
    """{label: arm text} for the outermost `case X:` arms of the handler's switch."""
    sw = fn_body[fn_body.index('switch (code) {'):]
    labels = re.findall(r'^\t\tcase (\w+):', sw, re.M)
    return {lab: case_body(sw, lab) for lab in labels}


def param_arm_extent(arm, vals, mode_change_ext):
    """Bytes of the csParam record one case arm touches, re-derived from its own
    accessors.  Any other use of `param` is an error, so a new shape cannot slip
    past the table unmeasured."""
    ext = 0
    for line in arm.split('\n'):
        for m in re.finditer(r'\bparam\b((?:\s*\+\s*\w+)*)', line):
            fn, open_idx = innermost_call(line, m.start())
            mw = re.fullmatch(r'(?:Read|Write)MacInt(8|16|32)', fn or '')
            if mw:
                ext = max(ext, offset_sum(m.group(1), vals) + MAC_WIDTH[mw.group(1)])
            elif fn == 'video_mode_change' and not m.group(1):
                ext = max(ext, mode_change_ext)
            else:
                raise AssertionError(f'unclassified param use: {line.strip()!r}')
    return ext


def extent_table(text, fn, vals):
    body = function_body(text, fn)
    table = {}
    for m in re.finditer(r'case (\w+):\s*return ([^;]+);', body):
        table[m.group(1)] = evaluate(m.group(2).strip(), vals)
    if not re.search(r'default:\s*return 0;', body):
        raise AssertionError(f'{fn} lost its default of 0')
    return table


def before(text, a, b):
    """True when substring a occurs, and first occurs before the first b."""
    i, j = text.find(a), text.find(b)
    return i >= 0 and (j < 0 or i < j)


def video_failures(files):
    fails = []
    vals = video_defs_values()
    video = strip_debug(strip_comments(files['video.cpp']))
    try:
        mc = backend_mode_change_extent([files[k] for k in files if k.startswith('backend:')], vals)
    except (AssertionError, KeyError) as e:
        return [f'backend extent: {e}']

    # (1) csParam record, per csCode, for both handlers
    for fn, table_fn, site, err in (
            ('VideoControl', 'video_control_param_extent', 'VIDEO_CONTROL_PARAM', 'controlErr'),
            ('VideoStatus', 'video_status_param_extent', 'VIDEO_STATUS_PARAM', 'statusErr')):
        body = function_body(video, fn)
        guard = (f'if (!hle_guest_fields_ok(NS_HLE_SITE({site}), param, {table_fn}(code)))\n'
                 f'\t\treturn {err};')
        g = body.find(guard)
        first = re.search(r'MacInt\d+\(param\b', body)
        if g < 0:
            fails.append(f'{fn}: csParam guard missing')
        elif (first and first.start() < g) or g > body.find('switch (code)'):
            fails.append(f'{fn}: a param access precedes the csParam guard')
        try:
            derived = {lab: param_arm_extent(arm, vals, mc) for lab, arm in switch_arms(body).items()}
            table = extent_table(video, table_fn, vals)
        except (AssertionError, ValueError, KeyError) as e:
            fails.append(f'{fn} extent derivation: {e}')
            continue
        if len(derived) < 12:
            fails.append(f'{fn}: only {len(derived)} arms derived; the parser lost its anchor')
        for lab, ext in sorted(derived.items()):
            if table.get(lab, 0) != ext:
                fails.append(f'{fn} {lab}: table {table.get(lab, 0)} != derived {ext}')
        for lab in table:
            if lab not in derived:
                fails.append(f'{fn} {lab}: in the extent table but not dispatched')

    # (2) ColorSpec[] tables: record size, loop bounds and guard extents
    ctl = switch_arms(function_body(video, 'VideoControl'))
    sts = switch_arms(function_body(video, 'VideoStatus'))
    m = re.search(r'#define NS_VIDEO_COLORSPEC_SIZE (\d+)u', video)
    size = int(m.group(1)) if m else None
    if size != vals['csBlue'] + 2:
        fails.append(f'NS_VIDEO_COLORSPEC_SIZE {size} != csBlue + 2 ({vals["csBlue"] + 2})')
    for lab, var, site, loops, ext_expr, err in (
            ('cscSetEntries', 's_pal', 'VIDEO_SET_ENTRIES', r'for \(int i=0; i<=count; i\+\+\)',
             '(count + 1u) * NS_VIDEO_COLORSPEC_SIZE', 'controlErr'),
            ('cscGetEntries', 'd_pal', 'VIDEO_GET_ENTRIES', r'for \(uint16 i=0;i<count;i\+\+\)',
             '(uint32)count * NS_VIDEO_COLORSPEC_SIZE', 'paramErr')):
        arm = (ctl if lab == 'cscSetEntries' else sts).get(lab, '')
        if len(re.findall(loops, arm)) != 2:
            fails.append(f'{lab}: loop bounds changed; re-derive the guard extent')
        if len(re.findall(r'\b' + var + r' \+= (\d+);', arm)) != 2 or \
                any(int(s) != size for s in re.findall(r'\b' + var + r' \+= (\d+);', arm)):
            fails.append(f'{lab}: table stride is not NS_VIDEO_COLORSPEC_SIZE')
        guard = f'if (!hle_guest_fields_ok(NS_HLE_SITE({site}), {var}, {ext_expr}))\n\t\t\t\treturn {err};'
        first = re.search(r'MacInt\d+\(' + var + r' \+', arm)
        g = arm.find(guard)
        if g < 0:
            fails.append(f'{lab}: csTable guard {guard!r} missing')
        elif first and first.start() < g:
            fails.append(f'{lab}: a csTable access precedes its guard')
        if lab == 'cscSetEntries' and not before(arm, guard, 'mac_pal'):
            fails.append('cscSetEntries: mac_pal is touched before the csTable guard')

    # (3) gamma: the lookup arrays, the caller's table, and our own table
    se = ctl.get('cscSetEntries', '')
    if 'Mac2HostAddr(' in se:
        fails.append('cscSetEntries: a flat Mac2HostAddr is back')
    if not before(se, 'hle_guest_fields_ok(NS_HLE_SITE(VIDEO_GAMMA_TABLE), gamma_table, SIZEOF_GammaTbl)',
                  'ReadMacInt16(gamma_table'):
        fails.append('cscSetEntries: gamma header read before it is admitted')
    if 'red_gamma = hle_guest_span(NS_HLE_SITE(VIDEO_GAMMA_TABLE), gamma_data,' not in se or \
            '(chan_cnt == 1 ? 1u : 3u) * gamma_cnt)' not in se:
        fails.append('cscSetEntries: gamma data is not one span of chan * gDataCnt bytes')
    sg = function_body(video, 'set_gamma')
    ramp = sg[:sg.index('} else {')]
    user = sg[sg.index('} else {'):]
    if not before(ramp, 'hle_guest_fields_ok(NS_HLE_SITE(VIDEO_GAMMA_TABLE), csSave->gammaTable, SIZEOF_GammaTbl + 256)',
                  'WriteMacInt'):
        fails.append('set_gamma: the linear ramp is written before its table is admitted')
    if not before(user, 'hle_guest_fields_ok(NS_HLE_SITE(VIDEO_GAMMA_USER), gamma, SIZEOF_GammaTbl)',
                  'ReadMacInt16(gamma'):
        fails.append('set_gamma: the caller header is read before it is admitted')
    for a in ('hle_guest_span(NS_HLE_SITE(VIDEO_GAMMA_USER), gamma, size) == NULL',
              'hle_guest_span(NS_HLE_SITE(VIDEO_GAMMA_TABLE), csSave->gammaTable, size) == NULL'):
        if not before(user, a, 'Mac2Mac_memcpy('):
            fails.append(f'set_gamma: {a!r} does not precede the copy')
    if not before(user, 'hle_guest_span(NS_HLE_SITE(VIDEO_GAMMA_USER), gamma, size)', 'allocate_gamma_table('):
        fails.append('set_gamma: the caller table is checked after allocating')
    if 'Mac_sysfree' in function_body(video, 'gamma_table_unresolved'):
        fails.append('gamma_table_unresolved frees a table that may be NDRV driver data')

    # (4) hardware cursor chain: every pointer read out of guest memory is
    # admitted before it is dereferenced, and the bit data is not mapped flat
    hc = ctl.get('cscSetHardwareCursor', '')
    if 'Mac2HostAddr(' in hc:
        fails.append('cscSetHardwareCursor: a flat Mac2HostAddr is back')
    for var, ext in (('cursor', 'ciCursorBitMask + 4'), ('pmhandle', '4'), ('pixmap', '6'),
                     ('cth', '4'), ('ctab', '8'),
                     ('bmhandle', '4'), ('bitmap', '4')):
        g = hc.find(f'hle_guest_fields_ok(NS_HLE_SITE(VIDEO_CURSOR_REC), {var}, {ext})')
        use = re.search(r'ReadMacInt(?:16|32)\(' + var + r'\b', hc)
        if g < 0 or (use and use.start() < g):
            fails.append(f'cscSetHardwareCursor: {var} is read before it is admitted')
    if 'hle_guest_fields_ok(NS_HLE_SITE(VIDEO_CURSOR_REC), pixmap, 46)' not in hc:
        fails.append('cscSetHardwareCursor: color pixmap 46-byte extent guard missing')
    if 'hle_guest_fields_ok(NS_HLE_SITE(VIDEO_CURSOR_REC), bitmap, 6)' not in hc:
        fails.append('cscSetHardwareCursor: color bitmap 6-byte extent guard missing')
    if 'ctab_bytes = hle_guest_span(NS_HLE_SITE(VIDEO_CURSOR_DATA), ctab, 8u + (uint32)ct_entries * 8u)' not in hc:
        fails.append('cscSetHardwareCursor: ctab_bytes is not one ColorTable span')
    for addr_var, len_var, what in (('image_addr', 'image_bytes', 'cursor_image'),
                                    ('mask_addr', 'mask_bytes', 'cursor_mask')):
        if f'{what} = hle_guest_span(NS_HLE_SITE(VIDEO_CURSOR_DATA), {addr_var}, {len_var})' not in hc:
            fails.append(f'cscSetHardwareCursor: {what} is not one guarded span')

    # (5) VPBlock: the extent is re-derived from the arm's own writes
    vp = sts.get('cscGetVideoParameters', '')
    vext = 0
    for mm in re.finditer(r'(?:Read|Write)MacInt(8|16|32)\(vpb((?:\s*\+\s*\w+)+)', vp):
        vext = max(vext, offset_sum(mm.group(2), vals) + MAC_WIDTH[mm.group(1)])
    gm = re.search(r'hle_guest_fields_ok\(NS_HLE_SITE\(VIDEO_VPBLOCK\), vpb, ([^)]+)\)', vp)
    if gm is None:
        fails.append('cscGetVideoParameters: VPBlock guard missing')
    else:
        if evaluate(gm.group(1), vals) != vext:
            fails.append(f'cscGetVideoParameters: VPBlock guard {evaluate(gm.group(1), vals)} != derived {vext}')
        first = re.search(r'MacInt\d+\(vpb\b', vp)
        if first and first.start() < gm.start():
            fails.append('cscGetVideoParameters: a VPBlock write precedes its guard')

    fails += site_name_failures(files['hle_guest_span.h'], files['hle_guest_span.cpp'])
    return fails


VIDEO_MUTATIONS = {
    'drop-control-param-guard': ('video.cpp',
        '\tif (!hle_guest_fields_ok(NS_HLE_SITE(VIDEO_CONTROL_PARAM), param, video_control_param_extent(code)))\n\t\treturn controlErr;\n',
        ''),
    'shrink-next-resolution-extent': ('video.cpp',
        'case cscGetNextResolution:          return csMaxDepthMode + 2;',
        'case cscGetNextResolution:          return csRefreshRate + 4;'),
    'shrink-switch-mode-extent': ('video.cpp',
        'case cscSwitchMode:                 return csBaseAddr + 4;',
        'case cscSwitchMode:                 return csPage + 2;'),
    'new-unlisted-param-write': ('video.cpp',
        '\t\t\tcsSave->luminanceMapping = ReadMacInt8(param);\n',
        '\t\t\tcsSave->luminanceMapping = ReadMacInt8(param);\n\t\t\tWriteMacInt32(param + csData, 0);\n'),
    'set-entries-unguarded': ('video.cpp',
        '\t\t\tif (!hle_guest_fields_ok(NS_HLE_SITE(VIDEO_SET_ENTRIES), s_pal, (count + 1u) * NS_VIDEO_COLORSPEC_SIZE))\n\t\t\t\treturn controlErr;\n',
        ''),
    'set-entries-one-short': ('video.cpp',
        'NS_HLE_SITE(VIDEO_SET_ENTRIES), s_pal, (count + 1u) * NS_VIDEO_COLORSPEC_SIZE)',
        'NS_HLE_SITE(VIDEO_SET_ENTRIES), s_pal, count * NS_VIDEO_COLORSPEC_SIZE)'),
    'get-entries-unguarded': ('video.cpp',
        '\t\t\tif (!hle_guest_fields_ok(NS_HLE_SITE(VIDEO_GET_ENTRIES), d_pal, (uint32)count * NS_VIDEO_COLORSPEC_SIZE))\n\t\t\t\treturn paramErr;\n',
        ''),
    'colorspec-size-wrong': ('video.cpp',
        '#define NS_VIDEO_COLORSPEC_SIZE 8u', '#define NS_VIDEO_COLORSPEC_SIZE 6u'),
    'gamma-lookup-flat': ('video.cpp',
        'red_gamma = hle_guest_span(NS_HLE_SITE(VIDEO_GAMMA_TABLE), gamma_data,',
        'red_gamma = Mac2HostAddr(gamma_data); (void)('),
    'gamma-user-header-unguarded': ('video.cpp',
        '\t\tif (!hle_guest_fields_ok(NS_HLE_SITE(VIDEO_GAMMA_USER), gamma, SIZEOF_GammaTbl))\n\t\t\treturn paramErr;\n',
        ''),
    'gamma-ramp-unguarded': ('video.cpp',
        '\t\tif (!hle_guest_fields_ok(NS_HLE_SITE(VIDEO_GAMMA_TABLE), csSave->gammaTable, SIZEOF_GammaTbl + 256))\n\t\t\treturn gamma_table_unresolved(csSave);\n',
        ''),
    'gamma-unresolved-frees': ('video.cpp',
        '\tcsSave->gammaTable = 0;\n\tcsSave->maxGammaTableSize = 0;\n\treturn memFullErr;',
        '\tMac_sysfree(csSave->gammaTable);\n\tcsSave->gammaTable = 0;\n\tcsSave->maxGammaTableSize = 0;\n\treturn memFullErr;'),
    'cursor-pmhandle-unguarded': ('video.cpp',
        'if (pmhandle != 0 && !hle_guest_fields_ok(NS_HLE_SITE(VIDEO_CURSOR_REC), pmhandle, 4)) {',
        'if (0) {'),
    'cursor-ctab-unguarded': ('video.cpp',
        'ctab_bytes = hle_guest_span(NS_HLE_SITE(VIDEO_CURSOR_DATA), ctab, 8u + (uint32)ct_entries * 8u);',
        'ctab_bytes = Mac2HostAddr(ctab);'),
    'cursor-image-flat': ('video.cpp',
        'const uint8 *const cursor_image = hle_guest_span(NS_HLE_SITE(VIDEO_CURSOR_DATA), image_addr, image_bytes);',
        'const uint8 *const cursor_image = Mac2HostAddr(image_addr);'),
    'vpblock-short': ('video.cpp',
        'NS_HLE_SITE(VIDEO_VPBLOCK), vpb, vpPlaneBytes + 4)', 'NS_HLE_SITE(VIDEO_VPBLOCK), vpb, vpVRes + 4)'),
    'backend-new-field': ('backend:video_sdl3.cpp',
        '\t\t\tcsSave->savePage = ReadMacInt16(ParamPtr + csPage);\n',
        '\t\t\tcsSave->savePage = ReadMacInt16(ParamPtr + csPage);\n\t\t\tWriteMacInt32(ParamPtr + csBaseAddr + 4, 0);\n'),
    'video-site-name-misordered': ('hle_guest_span.cpp',
        '\t"video-set-entries",\n\t"video-get-entries",', '\t"video-get-entries",\n\t"video-set-entries",'),
}


class VideoSitesContractTest(unittest.TestCase):
    """#1695 video path: video.cpp's NDRV Control/Status guest pointers."""
    def setUp(self):
        self.files = {
            'video.cpp': (ROOT / 'src/video.cpp').read_text(encoding='latin-1'),
            'hle_guest_span.h': (INCLUDE / 'hle_guest_span.h').read_text(),
            'hle_guest_span.cpp': HELPER.read_text(),
        }
        for b in VIDEO_BACKENDS:
            self.files['backend:' + b.name] = b.read_text(encoding='latin-1')

    def test_production_sources(self):
        self.assertEqual(video_failures(self.files), [])

    def test_derived_extents(self):
        # spot values an independent reader can check against video_defs.h
        vals = video_defs_values()
        video = strip_debug(strip_comments(self.files['video.cpp']))
        mc = backend_mode_change_extent([v for k, v in self.files.items() if k.startswith('backend:')], vals)
        self.assertEqual(mc, 12)                    # VDSwitchInfoRec up to csBaseAddr
        ctl = switch_arms(function_body(video, 'VideoControl'))
        sts = switch_arms(function_body(video, 'VideoStatus'))
        self.assertEqual(param_arm_extent(ctl['cscSetEntries'], vals, mc), 8)
        self.assertEqual(param_arm_extent(ctl['cscSetHardwareCursor'], vals, mc), 4)
        self.assertEqual(param_arm_extent(ctl['cscReset'], vals, mc), 0)
        self.assertEqual(param_arm_extent(sts['cscGetNextResolution'], vals, mc), 22)
        self.assertEqual(param_arm_extent(sts['cscGetVideoParameters'], vals, mc), 18)
        self.assertEqual(param_arm_extent(sts['cscGetHardwareCursorDrawState'], vals, mc), 16)

    def test_debug_lines_are_not_accesses(self):
        # a D(bug(...)) continuation line must not be scored as a real access
        self.assertEqual(strip_debug('a;\nD(bug("x %d",\n  ReadMacInt16(param + csPage)));\nb;'),
                         'a;\n\n;\nb;')

    def test_mutations_are_caught(self):
        for name, (fname, old, new) in VIDEO_MUTATIONS.items():
            with self.subTest(mutation=name):
                self.assertEqual(self.files[fname].count(old), 1, f'mutation anchor for {name} is not unique')
                files = dict(self.files)
                files[fname] = files[fname].replace(old, new)
                self.assertNotEqual(video_failures(files), [], f'mutation {name} SURVIVED')


# --------------------------------------------------------------------------
# 7. #2871 Phase B: ExtFS VM-on HoldMemory guard + nested Execute68k VBR/CR2.SO
# --------------------------------------------------------------------------

EXTFS_VM_HOLD_DRIVER = r'''
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "vm_guest_buffer.h"
#include "xlowmem.h"

#define SHEEPSHAVER 1
typedef int16_t int16;
typedef int32_t int32;
typedef uint16_t uint16;
typedef uint32_t uint32;
typedef uint64_t uint64;
enum { noErr = 0, paramErr = -50, notEnoughMemoryErr = -620 };
enum { kAsyncMask = 0x0400 };

struct M68kRegisters { uint32 d[8]; uint32 a[8]; };

static bool ns_coherent_vmon_active = false;
static int s_xlate_on = 1;
static uint32 s_vm_globals = 0;
static uint32 s_xlm_68k_r25 = 0;
static int16 s_hold_err = noErr;

struct TrapCall { uint16 trap; uint32 d0; uint32 a0; uint32 a1; };
static TrapCall s_traps[16];
static unsigned s_trap_n = 0;

static void reset_traps(void) { s_trap_n = 0; }
extern "C" int ns_m18_hle_guest_buffer_xlate_on(void) { return s_xlate_on; }
static uint32 ReadMacInt32(uint32 addr)
{
	if (addr == 0x0b78u) return s_vm_globals;
	if (addr == XLM_68K_R25) return s_xlm_68k_r25;
	return 0u;
}
static void Execute68kTrap(uint16 trap, M68kRegisters *r)
{
	if (s_trap_n < 16u)
		s_traps[s_trap_n++] = TrapCall{trap, r->d[0], r->a[0], r->a[1]};
	if (trap == 0xa05cu && r->d[0] == 0u)
		r->d[0] = (uint32)(uint16)s_hold_err;
	else
		r->d[0] = 0u;
}

/* Mock page map:
 *   0x01000000..0x01001fff : resident (contiguous)
 *   0x0f6c4000             : resident
 *   0x0f6c5000..0x0f6c6fff : unfaulted (VMGB_REFUSED_NO_TRANSLATION)
 *   0x0f6c7000             : MMIO (VMGB_REFUSED_MMIO)
 */
extern "C" uint8_t *vm_guest_buffer_host_access_ex(uint32_t addr, uint32_t len, int,
                                                   int *out_reason, uint32_t *out_pa, int *out_arch)
{
	if (out_pa) *out_pa = 0;
	if (out_arch) *out_arch = -1;
	if (len == 0) { if (out_reason) *out_reason = VMGB_REFUSED_ZERO_LEN; return NULL; }
	const uint64 end = (uint64)addr + (uint64)len;
	if (end > UINT64_C(0x100000000)) { if (out_reason) *out_reason = VMGB_REFUSED_WRAP; return NULL; }
	if (addr >= 0x01000000u && end <= 0x01002000u) {
		if (out_reason) *out_reason = VMGB_SERVED_HOST_REGION;
		return (uint8_t *)(uintptr_t)0x1000u;
	}
	if ((addr & 0xfffff000u) == 0x0f6c4000u && end <= 0x0f6c5000u) {
		if (out_reason) *out_reason = VMGB_SERVED_HOST_REGION;
		return (uint8_t *)(uintptr_t)0x2000u;
	}
	if ((addr & 0xfffff000u) == 0x0f6c7000u && end <= 0x0f6c8000u) {
		if (out_reason) *out_reason = VMGB_REFUSED_MMIO;
		return NULL;
	}
	if (((uint64)(addr & 0xfffu) + (uint64)len) > 0x1000u) {
		if (out_reason) *out_reason = VMGB_REFUSED_DISCONTIGUOUS;
		return NULL;
	}
	if (out_reason) *out_reason = VMGB_REFUSED_NO_TRANSLATION;
	return NULL;
}

/* EXTFS_VM_HOLD_GUARD */

int main(void)
{
	const uint16 kSyncRead = 0xa002u;
	const uint16 kAsyncRead = 0xa402u;
	const uint16 kSyncWrite = 0xa003u;
	const uint16 kAsyncWrite = 0xa403u;

	// Upper bits of XLM_68K_R25 (e.g. supervisor bit 0x20) with IPL=0 must NOT
	// falsely trigger the nonzero-IPL guard.
	s_xlm_68k_r25 = 0x00000020u;

	// 1. VM-off (ns_coherent_vmon_active=false): zero traps even on unfaulted address
	ns_coherent_vmon_active = false;
	s_vm_globals = 0x000adb50u;
	reset_traps();
	{ ExtfsVmHoldGuard g; g.hold_if_unmapped(0x0f6c4090u, 8192u, VMGB_ACCESS_WRITE, kSyncRead, "read"); }
	if (s_trap_n != 0u) { fprintf(stderr, "FAIL vm-off traps=%u\n", s_trap_n); return 1; }

	// 2. VMGlobals <= 0 (0 or negative OSErr): zero traps
	ns_coherent_vmon_active = true;
	s_vm_globals = 0u;
	reset_traps();
	{ ExtfsVmHoldGuard g; g.hold_if_unmapped(0x0f6c4090u, 8192u, VMGB_ACCESS_WRITE, kSyncRead, "read"); }
	s_vm_globals = 0xffffffffu;
	{ ExtfsVmHoldGuard g; g.hold_if_unmapped(0x0f6c4090u, 8192u, VMGB_ACCESS_WRITE, kSyncRead, "read"); }
	if (s_trap_n != 0u) { fprintf(stderr, "FAIL vmglobals<=0 traps=%u\n", s_trap_n); return 2; }

	// 3. Fast-path resident multi-page span: zero traps (sync, async, and nonzero IPL)
	s_vm_globals = 0x000adb50u;
	reset_traps();
	{ ExtfsVmHoldGuard g; g.hold_if_unmapped(0x01000000u, 8192u, VMGB_ACCESS_WRITE, kSyncRead, "read"); }
	{ ExtfsVmHoldGuard g; g.hold_if_unmapped(0x01000000u, 8192u, VMGB_ACCESS_WRITE, kAsyncRead, "read"); }
	s_xlm_68k_r25 = 0x00000027u;
	{ ExtfsVmHoldGuard g; g.hold_if_unmapped(0x01000000u, 8192u, VMGB_ACCESS_READ, kSyncWrite, "write"); }
	{ ExtfsVmHoldGuard g; g.hold_if_unmapped(0x01000000u, 8192u, VMGB_ACCESS_READ, kAsyncWrite, "write"); }
	if (s_trap_n != 0u) { fprintf(stderr, "FAIL resident traps=%u\n", s_trap_n); return 3; }
	if (ExtfsVmHoldGuard::counts().holds != 0u ||
	    ExtfsVmHoldGuard::counts().async_ipl0_holds != 0u ||
	    ExtfsVmHoldGuard::counts().irq_skips != 0u) {
		fprintf(stderr, "FAIL resident counts\n");
		return 3;
	}
	int res_reason = VMGB_REFUSED_ZERO_LEN;
	if (vm_guest_buffer_host_access_ex(0x01000000u, 8192u, VMGB_ACCESS_WRITE, &res_reason, NULL, NULL) == NULL) {
		fprintf(stderr, "FAIL resident fast-path access reason=%d\n", res_reason);
		return 3;
	}
	s_xlm_68k_r25 = 0x00000020u;

	// 4. Span containing an unfaulted page + an MMIO page: must NOT trap HoldMemory
	reset_traps();
	{ ExtfsVmHoldGuard g; g.hold_if_unmapped(0x0f6c4090u, 0x3500u, VMGB_ACCESS_WRITE, kSyncRead, "read"); }
	if (s_trap_n != 0u) { fprintf(stderr, "FAIL mixed-mmio traps=%u\n", s_trap_n); return 4; }

	// 5. Wraparound span: zero traps
	reset_traps();
	{ ExtfsVmHoldGuard g; g.hold_if_unmapped(0xfffff800u, 0x1000u, VMGB_ACCESS_WRITE, kSyncRead, "read"); }
	if (s_trap_n != 0u) { fprintf(stderr, "FAIL wrap traps=%u\n", s_trap_n); return 5; }

	// 6. Sync + IPL=0 multi-page unfaulted span (page 0 resident, pages 1-2 unfaulted): Hold + Unhold
	s_hold_err = noErr;
	s_xlm_68k_r25 = 0x00000020u;
	reset_traps();
	{
		ExtfsVmHoldGuard g;
		g.hold_if_unmapped(0x0f6c4090u, 0x2400u, VMGB_ACCESS_WRITE, kSyncRead, "read");
		if (!g.held) { fprintf(stderr, "FAIL sync hold not armed\n"); return 6; }
	}
	if (s_trap_n != 2u ||
	    s_traps[0].trap != 0xa05cu || s_traps[0].d0 != 0u ||
	    s_traps[0].a0 != 0x0f6c4090u || s_traps[0].a1 != 0x2400u ||
	    s_traps[1].trap != 0xa05cu || s_traps[1].d0 != 1u ||
	    s_traps[1].a0 != 0x0f6c4090u || s_traps[1].a1 != 0x2400u ||
	    ExtfsVmHoldGuard::counts().holds != 1u ||
	    ExtfsVmHoldGuard::counts().async_ipl0_holds != 0u ||
	    ExtfsVmHoldGuard::counts().irq_skips != 0u) {
		fprintf(stderr, "FAIL hold/unhold n=%u\n", s_trap_n);
		return 6;
	}

	// 7. HoldMemory returns paramErr (-50): must NOT call UnholdMemory
	s_hold_err = paramErr;
	reset_traps();
	{ ExtfsVmHoldGuard g; g.hold_if_unmapped(0x0f6c5000u, 4096u, VMGB_ACCESS_READ, kSyncWrite, "write"); }
	if (s_trap_n != 1u || s_traps[0].d0 != 0u ||
	    ExtfsVmHoldGuard::counts().holds != 2u ||
	    ExtfsVmHoldGuard::counts().async_ipl0_holds != 0u) {
		fprintf(stderr, "FAIL hold-err traps=%u\n", s_trap_n);
		return 7;
	}

	// 8. #3386: Async (ioTrap & kAsyncMask) at IPL=0 unfaulted span MUST call HoldMemory + UnholdMemory
	//    and increment async_ipl0_holds (request type != interrupt context).
	s_hold_err = noErr;
	s_xlm_68k_r25 = 0x00000020u;
	reset_traps();
	{
		ExtfsVmHoldGuard g;
		g.hold_if_unmapped(0x0f6c5000u, 4096u, VMGB_ACCESS_WRITE, kAsyncRead, "read");
		if (!g.held) { fprintf(stderr, "FAIL async ipl=0 not held\n"); return 8; }
	}
	if (s_trap_n != 2u ||
	    s_traps[0].trap != 0xa05cu || s_traps[0].d0 != 0u ||
	    s_traps[0].a0 != 0x0f6c5000u || s_traps[0].a1 != 4096u ||
	    s_traps[1].trap != 0xa05cu || s_traps[1].d0 != 1u ||
	    s_traps[1].a0 != 0x0f6c5000u || s_traps[1].a1 != 4096u ||
	    ExtfsVmHoldGuard::counts().holds != 3u ||
	    ExtfsVmHoldGuard::counts().async_ipl0_holds != 1u ||
	    ExtfsVmHoldGuard::counts().irq_skips != 0u) {
		fprintf(stderr, "FAIL async ipl=0 hold/unhold n=%u\n", s_trap_n);
		return 8;
	}

	// 9. #3386: Nonzero IPL + async on multi-page unfaulted span: zero traps, stays unmapped (fail closed),
	//    increments irq_skips and does NOT increment async_ipl0_holds.
	s_xlm_68k_r25 = 0x00000024u;
	reset_traps();
	{
		ExtfsVmHoldGuard g;
		g.hold_if_unmapped(0x0f6c4090u, 0x2400u, VMGB_ACCESS_WRITE, kAsyncRead, "read");
		if (g.held) { fprintf(stderr, "FAIL async+ipl held\n"); return 9; }
		int reason = VMGB_REFUSED_ZERO_LEN;
		if (vm_guest_buffer_host_access_ex(0x0f6c5000u, 4096u, VMGB_ACCESS_WRITE, &reason, NULL, NULL) != NULL ||
		    reason != VMGB_REFUSED_NO_TRANSLATION) {
			fprintf(stderr, "FAIL async+ipl not fail-closed reason=%d\n", reason);
			return 9;
		}
	}
	if (s_trap_n != 0u ||
	    ExtfsVmHoldGuard::counts().holds != 3u ||
	    ExtfsVmHoldGuard::counts().async_ipl0_holds != 1u ||
	    ExtfsVmHoldGuard::counts().irq_skips != 1u) {
		fprintf(stderr, "FAIL async+ipl traps=%u\n", s_trap_n);
		return 9;
	}

	// 10. #3386: Nonzero 68k IPL (XLM_68K_R25 & 7 != 0) sync unfaulted span skips HoldMemory and fails closed
	for (uint32 ipl = 1u; ipl <= 7u; ++ipl) {
		s_xlm_68k_r25 = 0x00000020u | ipl;
		reset_traps();
		{
			ExtfsVmHoldGuard g;
			g.hold_if_unmapped(0x0f6c5000u, 4096u, VMGB_ACCESS_READ, kSyncWrite, "write");
			if (g.held) { fprintf(stderr, "FAIL ipl=%u held\n", ipl); return 10; }
		}
		if (s_trap_n != 0u) { fprintf(stderr, "FAIL ipl=%u traps=%u\n", ipl, s_trap_n); return 10; }
	}
	// Extra 9th nonzero-IPL skip to exercise the 8-line skip log cap
	s_xlm_68k_r25 = 0x00000027u;
	reset_traps();
	{
		ExtfsVmHoldGuard g;
		g.hold_if_unmapped(0x0f6c5000u, 4096u, VMGB_ACCESS_READ, kAsyncWrite, "write");
		if (g.held) { fprintf(stderr, "FAIL ipl=7 async held\n"); return 10; }
	}
	if (s_trap_n != 0u ||
	    ExtfsVmHoldGuard::counts().holds != 3u ||
	    ExtfsVmHoldGuard::counts().async_ipl0_holds != 1u ||
	    ExtfsVmHoldGuard::counts().irq_skips != 9u) {
		fprintf(stderr, "FAIL ipl=7 async traps=%u skips=%u\n",
		        s_trap_n, ExtfsVmHoldGuard::counts().irq_skips);
		return 10;
	}

	ExtfsVmHoldGuard::emit_summary();
	printf("EXTFS-VM-HOLD-OK\n");
	return 0;
}
'''

EXEC68K_VBR_DRIVER = r'''
#include <stdint.h>
#include <stdio.h>
typedef uint32_t uint32;
typedef uint64_t uint64;

/* EXEC68K_VBR_HELPER */

int main(void)
{
	const uint32 ram_base = 0u, ram_size = 0x10000000u; // 256 MiB
	// Admitted: NewWorld + Coherent VM-on + DR 68k + aligned in-RAM VBR
	if (!ns_execute_68k_should_preserve_vbr(true, true, true, 0x002f7bb0u, ram_base, ram_size)) return 1;
	// Exact upper bound: ram_base + ram_size - 256
	if (!ns_execute_68k_should_preserve_vbr(true, true, true, 0x0fffff00u, ram_base, ram_size)) return 2;
	// Native PPC caller (from_dr_68k=false): MUST refuse so arbitrary PPC r28 cannot leak
	if (ns_execute_68k_should_preserve_vbr(true, true, false, 0x002f7bb0u, ram_base, ram_size)) return 3;
	// VM-off (coherent_vmon=false): MUST refuse
	if (ns_execute_68k_should_preserve_vbr(true, false, true, 0x002f7bb0u, ram_base, ram_size)) return 4;
	// Non-NewWorld (OldWorld / newclassic): MUST refuse
	if (ns_execute_68k_should_preserve_vbr(false, true, true, 0x002f7bb0u, ram_base, ram_size)) return 5;
	// Pre-StartVM VBR=0: MUST refuse (keeps legacy CR2.SO=1 / VBR=0)
	if (ns_execute_68k_should_preserve_vbr(true, true, true, 0u, ram_base, ram_size)) return 6;
	// Unaligned VBR: MUST refuse
	if (ns_execute_68k_should_preserve_vbr(true, true, true, 0x002f7bb2u, ram_base, ram_size)) return 7;
	// Past RAM top (256-byte table crosses RAM end): MUST refuse
	if (ns_execute_68k_should_preserve_vbr(true, true, true, 0x0fffff04u, ram_base, ram_size)) return 8;
	// Below non-zero RAMBase: MUST refuse
	if (ns_execute_68k_should_preserve_vbr(true, true, true, 0x002f7bb0u, 0x01000000u, ram_size)) return 9;
	// uint32 wrap near top of 32-bit space: MUST refuse
	if (ns_execute_68k_should_preserve_vbr(true, true, true, 0xffffff80u, 0u, 0xffffffffu)) return 10;
	printf("EXEC68K-VBR-OK\n");
	return 0;
}
'''


def extfs_vm_hold_guard_source(text):
    m = re.search(r'struct ExtfsVmHoldGuard \{\n.*?\n\};\n', text, re.S)
    if m is None:
        raise AssertionError('struct ExtfsVmHoldGuard not found in shared/extfs.cpp')
    return m.group(0)


def exec68k_vbr_helper_source(text):
    m = re.search(r'static inline bool ns_execute_68k_should_preserve_vbr\(.*?\n\}\n', text, re.S)
    if m is None:
        raise AssertionError('ns_execute_68k_should_preserve_vbr not found in sheepshaver_glue.cpp')
    return m.group(0)


def run_cpp_driver(src):
    cxx = compiler()
    with tempfile.TemporaryDirectory() as d:
        w = Path(d)
        (w / 'drv.cpp').write_text(src)
        subprocess.run([cxx, '-std=c++11', '-Wall', '-Wextra', '-I', str(INCLUDE),
                        str(w / 'drv.cpp'), '-o', str(w / 'drv')],
                       check=True, capture_output=True, text=True, timeout=120)
        return subprocess.run([str(w / 'drv')], capture_output=True, text=True, timeout=30)


class ExtfsVmOnHoldAndVbrTest(unittest.TestCase):
    """#2871 Phase B: ExtfsVmHoldGuard and nested Execute68k live VBR/CR2.SO preservation."""
    def setUp(self):
        self.extfs = (SHARED / 'extfs.cpp').read_text(encoding='latin-1')
        self.glue = (ROOT / 'src/kpx_cpu/sheepshaver_glue.cpp').read_text(encoding='latin-1')

    def test_extfs_vm_hold_guard_behaviour(self):
        res = run_cpp_driver(EXTFS_VM_HOLD_DRIVER.replace(
            '/* EXTFS_VM_HOLD_GUARD */', extfs_vm_hold_guard_source(self.extfs)))
        self.assertEqual(res.returncode, 0, f'failed: {res.stdout} {res.stderr}')
        self.assertIn('EXTFS-VM-HOLD-OK', res.stdout)
        # Verify hold logs carry io_trap + async observability for both sync and async IPL=0 holds
        hold_lines = [ln for ln in res.stderr.splitlines()
                      if '[EXTFS-VM-HOLD] #' in ln]
        self.assertEqual(len(hold_lines), 3, f'unexpected hold log count: {res.stderr}')
        self.assertIn('io_trap=a002 async=0 async_ipl0_holds=0', hold_lines[0])
        self.assertIn('io_trap=a003 async=0 async_ipl0_holds=0', hold_lines[1])
        self.assertIn('io_trap=a402 async=1 async_ipl0_holds=1', hold_lines[2])
        # Verify skip log stays bounded (resident fast path in step 3 does not log;
        # steps 9-10 issue 9 unfaulted nonzero-IPL skips -> capped at 8 lines).
        skip_lines = [ln for ln in res.stderr.splitlines() if '[EXTFS-VM-HOLD] skip #' in ln]
        self.assertEqual(len(skip_lines), 8, f'unexpected skip log count: {res.stderr}')
        self.assertIn('reason=irq op=read io_trap=a402 async=1 ipl=4', skip_lines[0])
        self.assertIn('reason=irq op=write io_trap=a003 async=0 ipl=1', skip_lines[1])
        self.assertIn('[EXTFS-VM-HOLD] SUMMARY holds=3 async_ipl0_holds=1 irq_skips=9', res.stderr)

    def test_extfs_vm_hold_guard_source_contract(self):
        extfs_defs = (SHARED / 'include/extfs_defs.h').read_text(encoding='latin-1')
        self.assertRegex(extfs_defs, r'kAsyncMask\s*=\s*0x0400\b')
        self.assertIn('#include "xlowmem.h"', self.extfs)
        self.assertIn('extfs_vm_hold_emit_summary();', self.extfs)
        self.assertIn(
            'vm_hold.hold_if_unmapped(read_buf_addr, read_count, VMGB_ACCESS_WRITE,\n'
            '\t\t                         ReadMacInt16(pb + ioTrap), "read");',
            self.extfs,
        )
        self.assertIn(
            'vm_hold.hold_if_unmapped(write_buf_addr, write_count, VMGB_ACCESS_READ,\n'
            '\t\t                         ReadMacInt16(pb + ioTrap), "write");',
            self.extfs,
        )
        guard = extfs_vm_hold_guard_source(self.extfs)
        fast_path = guard.find('vm_guest_buffer_host_access_ex(buf_addr, len, access, &reason, NULL, NULL) != NULL')
        ipl_check = guard.find('ReadMacInt32(XLM_68K_R25) & 7u')
        ipl_branch = guard.find('if (ipl != 0u)')
        hold_trap = guard.find('Execute68kTrap(0xa05c, &r)')
        self.assertGreater(fast_path, 0)
        self.assertGreater(ipl_check, fast_path)
        self.assertGreater(ipl_branch, ipl_check)
        self.assertGreater(hold_trap, ipl_branch)
        self.assertNotIn('is_async || ipl', guard)

    def test_extfs_vm_hold_guard_mutations_caught(self):
        guard = extfs_vm_hold_guard_source(self.extfs)
        for name, old, new in (
            ('drop-vmon-gate', '!ns_coherent_vmon_active || ', ''),
            ('drop-unhold', 'r.d[0] = 1;', 'return;'),
            ('break-before-mmio-check',
             'if (page_reason == VMGB_REFUSED_NO_TRANSLATION)\n\t\t\t\t\t\tneeds_hold = true;',
             'if (page_reason == VMGB_REFUSED_NO_TRANSLATION) { needs_hold = true; break; }'),
            ('drop-ipl-guard', 'ReadMacInt32(XLM_68K_R25) & 7u', '0u'),
            ('unmasked-r25-ipl', 'ReadMacInt32(XLM_68K_R25) & 7u', 'ReadMacInt32(XLM_68K_R25)'),
            ('reintroduce-async-refusal', 'if (ipl != 0u)', 'if (is_async || ipl != 0u)'),
            ('drop-async-ipl0-counter', 'if (is_async && c.async_ipl0_holds < ~uint32(0))', 'if (false)'),
        ):
            with self.subTest(mutation=name):
                self.assertEqual(guard.count(old), 1, f'anchor not unique for {name}')
                res = run_cpp_driver(EXTFS_VM_HOLD_DRIVER.replace(
                    '/* EXTFS_VM_HOLD_GUARD */', guard.replace(old, new)))
                self.assertNotEqual(res.returncode, 0, f'mutation {name} SURVIVED')

    def test_execute_68k_vbr_preservation_helper(self):
        res = run_cpp_driver(EXEC68K_VBR_DRIVER.replace(
            '/* EXEC68K_VBR_HELPER */', exec68k_vbr_helper_source(self.glue)))
        self.assertEqual(res.returncode, 0, f'failed: {res.stdout} {res.stderr}')
        self.assertIn('EXEC68K-VBR-OK', res.stdout)

    def test_execute_68k_vbr_source_contract(self):
        self.assertIn('emul_op_from_dr_68k_ = preserve_entry_cr;', self.glue)
        self.assertIn('emul_op_68k_vbr_ = preserve_entry_cr ? gpr(28) : 0u;', self.glue)
        self.assertIn('emul_op_from_dr_68k_ = outer_from_dr_68k;', self.glue)
        self.assertIn('emul_op_68k_vbr_ = outer_68k_vbr;', self.glue)
        self.assertIn('ns_execute_68k_should_preserve_vbr(', self.glue)
        self.assertIn('gpr(28) = keep_live_vbr ? emul_op_68k_vbr_ : 0u;', self.glue)
        self.assertIn('keep_live_vbr\n\t             ? (saved_cr & CR_SO_field<2>::mask())\n\t             : CR_SO_field<2>::mask()', self.glue)


SCSI_BEHAVIOUR_DRIVER = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "vm_guest_buffer.h"
#include "hle_guest_span.h"

using uint8 = uint8_t;
using uint16 = uint16_t;
using uint32 = uint32_t;
using uint64 = uint64_t;
using int16 = int16_t;
using int32 = int32_t;

static uint8 g_ram[0x400000];
static constexpr uint32 RAM_BASE = 0;
static constexpr uint32 RAM_SIZE = sizeof(g_ram);

extern "C" int ns_m18_hle_guest_buffer_xlate_on(void) { return 1; }
extern "C" uint8_t *vm_guest_buffer_host_access_ex(uint32_t, uint32_t, int, int *, uint32_t *, int *);
extern "C" uint8_t *vm_guest_buffer_host_ex(uint32_t, uint32_t, int *, uint32_t *, int *);

static uint32 xlate_page(uint32 ea_page) {
    switch (ea_page) {
    case 0x10000000u: return 0x00200000u; // contiguous pair
    case 0x10001000u: return 0x00201000u;
    case 0x10002000u: return 0x00300000u; // discontiguous from 0x10001000
    default:          return 0xffffffffu; // 0x10003000+ unmapped
    }
}

static uint32 resolve_ea(uint32 addr, uint32 len, int access, int *reason_out) {
    if (len == 0) { *reason_out = VMGB_REFUSED_ZERO_LEN; return 0xffffffffu; }
    if ((uint64)addr + len > 0x100000000ull) { *reason_out = VMGB_REFUSED_WRAP; return 0xffffffffu; }
    if ((uint64)addr + len <= RAM_SIZE) {
        *reason_out = VMGB_SERVED_HOST_REGION;
        return addr;
    }
    uint32 p0 = xlate_page(addr & ~0xfffu);
    if (p0 == 0xffffffffu) { *reason_out = VMGB_REFUSED_NO_TRANSLATION; return 0xffffffffu; }
    uint32 base = p0 + (addr & 0xfffu);
    for (uint64 off = 0x1000u - (addr & 0xfffu); off < len; off += 0x1000u) {
        uint32 pn = xlate_page((uint32)((addr + off) & ~0xfffu));
        if (pn == 0xffffffffu || pn != (uint32)((base + off) & ~0xfffu)) {
            *reason_out = VMGB_REFUSED_DISCONTIGUOUS;
            return 0xffffffffu;
        }
    }
    if ((uint64)base + len > RAM_SIZE) { *reason_out = VMGB_REFUSED_PHYS_UNBACKED; return 0xffffffffu; }
    *reason_out = VMGB_SERVED_TRANSLATED;
    return base;
}

extern "C" uint8_t *vm_guest_buffer_host_access_ex(uint32_t addr, uint32_t len, int access,
                                                   int *reason, uint32_t *pa, int *arch) {
    int r = 0;
    uint32 phys = resolve_ea(addr, len, access, &r);
    if (reason) *reason = r;
    if (pa) *pa = (phys == 0xffffffffu) ? 0u : phys;
    if (arch) *arch = -1;
    return (phys == 0xffffffffu) ? nullptr : (g_ram + phys);
}
extern "C" uint8_t *vm_guest_buffer_host_ex(uint32_t addr, uint32_t len, int *r, uint32_t *pa, int *arch) {
    return vm_guest_buffer_host_access_ex(addr, len, VMGB_ACCESS_READWRITE, r, pa, arch);
}
extern "C" int ns_hle_guest_fields_ok_access(int, uint32_t addr, uint32_t len, int access) {
    if (len == 0) return 1;
    for (uint64 off = 0; off < len; ) {
        uint32 cur = (uint32)(addr + off);
        uint32 page_rem = 0x1000u - (cur & 0xfffu);
        uint32 chunk = (len - off < page_rem) ? (uint32)(len - off) : page_rem;
        int r = 0;
        if (resolve_ea(cur, chunk, access, &r) == 0xffffffffu) return 0;
        off += chunk;
    }
    return 1;
}
extern "C" int ns_hle_guest_fields_ok(int site, uint32_t addr, uint32_t len) {
    return ns_hle_guest_fields_ok_access(site, addr, len, VMGB_ACCESS_READWRITE);
}
static uint32 g_scsi_buf_span_calls = 0;
static uint32 g_scsi_buf_span_refusals = 0;
extern "C" uint8_t *ns_hle_guest_span_access(int site, uint32_t addr, uint32_t len, int access) {
    if (site == NS_HLE_SITE_SCSI_BUF)
        ++g_scsi_buf_span_calls;
    uint8_t *p = vm_guest_buffer_host_access_ex(addr, len, access, nullptr, nullptr, nullptr);
    if (site == NS_HLE_SITE_SCSI_BUF && !p)
        ++g_scsi_buf_span_refusals;
    return p;
}
extern "C" uint8_t *ns_hle_guest_span(int site, uint32_t addr, uint32_t len) {
    return ns_hle_guest_span_access(site, addr, len, VMGB_ACCESS_READWRITE);
}

static inline uint32 ea_to_pa(uint32 addr) {
    int r = 0;
    uint32 phys = resolve_ea(addr, 1, VMGB_ACCESS_READWRITE, &r);
    assert(phys != 0xffffffffu);
    return phys;
}
static uint8 ReadMacInt8(uint32 a) { return g_ram[ea_to_pa(a)]; }
static void WriteMacInt8(uint32 a, uint8 v) { g_ram[ea_to_pa(a)] = v; }
static uint16 ReadMacInt16(uint32 a) { return (uint16(ReadMacInt8(a)) << 8) | ReadMacInt8(a + 1); }
static uint32 ReadMacInt32(uint32 a) { return (uint32(ReadMacInt16(a)) << 16) | ReadMacInt16(a + 2); }
static void WriteMacInt16(uint32 a, uint16 v) { WriteMacInt8(a, uint8(v >> 8)); WriteMacInt8(a + 1, uint8(v)); }
static void WriteMacInt32(uint32 a, uint32 v) { WriteMacInt16(a, uint16(v >> 16)); WriteMacInt16(a + 2, uint16(v)); }
static uint8 *Mac2HostAddr(uint32 a) { assert(a < RAM_SIZE); return g_ram + a; }

#define ErrorAlert(x) ((void)(x))
#define GetString(x) ("")
#define D(x)
static inline void bug(const char *, ...) {}
static bool scsi_is_target_present(int id) { return id == 0; }
static bool scsi_set_target(int, int) { return true; }
static void scsi_set_cmd(int, uint8 *) {}
static uint32 g_last_sg_total = 0;
static int g_last_sg_count = 0;
static uint8 *g_last_sg0 = nullptr;
static bool scsi_send_cmd(uint32 total, bool, int cnt, uint8 **ptrs, uint32 *, uint16 *stat, uint32) {
    g_last_sg_total = total;
    g_last_sg_count = cnt;
    g_last_sg0 = cnt > 0 ? ptrs[0] : nullptr;
    *stat = 0;
    return true;
}

/* SCSI_CPP_HERE */

static void write_tib(uint32 addr, uint16 cmd, uint32 ptr, uint32 len) {
    WriteMacInt16(addr, cmd);
    WriteMacInt32(addr + 2, ptr);
    WriteMacInt32(addr + 6, len);
}

int main() {
    std::memset(g_ram, 0, sizeof(g_ram));
    uint8 cdb[6] = {0x08, 0, 0, 0, 1, 0};

    // 1. Unmapped TIB address -> scBadParmsErr (4), no crash.
    assert(SCSIReset() == 0 && SCSIGet() == 0 && SCSISelect(0) == 0 && SCSICmd(6, cdb) == 0);
    assert(SCSIRead(0x10003000u) == scBadParmsErr);

    // 2. Discontiguous buffer in scNoInc -> scBadParmsErr (4).
    const uint32 tib = 0x1000u;
    write_tib(tib, scNoInc, 0x10001f00u, 0x200u);
    write_tib(tib + 10, scStop, 0, 0);
    assert(SCSIReset() == 0 && SCSIGet() == 0 && SCSISelect(0) == 0 && SCSICmd(6, cdb) == 0);
    assert(SCSIRead(tib) == scBadParmsErr);

    // 3. Unmapped buffer in scInc -> scBadParmsErr (4), TIB ptr not mutated.
    write_tib(tib, scInc, 0x10003000u, 64u);
    write_tib(tib + 10, scStop, 0, 0);
    assert(SCSIReset() == 0 && SCSIGet() == 0 && SCSISelect(0) == 0 && SCSICmd(6, cdb) == 0);
    assert(SCSIRead(tib) == scBadParmsErr);
    assert(ReadMacInt32(tib + 2) == 0x10003000u);

    // 4. scAdd and scMove with invalid guest pointers -> scBadParmsErr (4).
    write_tib(tib, scAdd, 0x10003000u, 4u);
    write_tib(tib + 10, scStop, 0, 0);
    assert(SCSIReset() == 0 && SCSIGet() == 0 && SCSISelect(0) == 0 && SCSICmd(6, cdb) == 0);
    assert(SCSIRead(tib) == scBadParmsErr);

    write_tib(tib, scMove, 0x2000u, 0x10003000u);
    write_tib(tib + 10, scStop, 0, 0);
    assert(SCSIReset() == 0 && SCSIGet() == 0 && SCSISelect(0) == 0 && SCSICmd(6, cdb) == 0);
    assert(SCSIRead(tib) == scBadParmsErr);

    // 5. Infinite scLoop (len=0 underflows to 0xffffffff) -> bounded scBadParmsErr (4).
    write_tib(tib, scLoop, 0u, 0u);
    assert(SCSIReset() == 0 && SCSIGet() == 0 && SCSISelect(0) == 0 && SCSICmd(6, cdb) == 0);
    assert(SCSIRead(tib) == scBadParmsErr);

    // 6. uint32 sg_total_length overflow -> scBadParmsErr (4).
    write_tib(tib, scNoInc, 0x1000u, 0x80000000u);
    write_tib(tib + 10, scNoInc, 0x1000u, 0x80000000u);
    write_tib(tib + 20, scStop, 0, 0);
    assert(SCSIReset() == 0 && SCSIGet() == 0 && SCSISelect(0) == 0 && SCSICmd(6, cdb) == 0);
    assert(SCSIRead(tib) == scBadParmsErr);

    // A write retry without reset must submit only its own validated span.
    write_tib(tib, scNoInc, 0x10000100u, 32u);
    write_tib(tib + 10, scNoInc, 0x10003000u, 32u);
    assert(SCSIRead(tib) == scBadParmsErr);
    assert(sg_index == 0 && sg_total_length == 0);
    write_tib(tib, scNoInc, 0x10000200u, 64u);
    write_tib(tib + 10, scStop, 0, 0);
    assert(SCSIWrite(tib) == 0 && !reading);
    assert(SCSIComplete(0, 0x2000u, 0x2002u) == 0);
    assert(g_last_sg_count == 1 && g_last_sg_total == 64);

    // A command has one direction. Append same-direction spans, then
    // reject a switch before scInc can modify the guest TIB or map a span.
    for (int mode = 0; mode < 2; ++mode) {
        const bool read_first = mode != 0;
        auto transfer = read_first ? SCSIRead : SCSIWrite;
        auto opposite = read_first ? SCSIWrite : SCSIRead;
        assert(SCSIReset() == 0 && SCSIGet() == 0 && SCSISelect(0) == 0 && SCSICmd(6, cdb) == 0);
        write_tib(tib, scNoInc, 0x10000100u, 32u);
        assert(transfer(tib) == 0);
        write_tib(tib, scNoInc, 0x10000200u, 64u);
        assert(transfer(tib) == 0 && reading == read_first);
        assert(sg_index == 2 && sg_total_length == 96);
        write_tib(tib, scInc, 0x10000300u, 32u);
        const uint32 calls = g_scsi_buf_span_calls;
        assert(opposite(tib) == scBadParmsErr);
        assert(reading == read_first && g_scsi_buf_span_calls == calls);
        assert(ReadMacInt32(tib + 2) == 0x10000300u);
        assert(sg_index == 0 && sg_total_length == 0);
        assert(SCSIComplete(0, 0x2000u, 0x2002u) == 0);
        assert(g_last_sg_count == 0 && g_last_sg_total == 0);
    }

    // 7. SCSIComplete with unmapped message/stat pointers -> scBadParmsErr (4).
    write_tib(tib, scNoInc, 0x10000100u, 512u);
    write_tib(tib + 10, scStop, 0, 0);
    assert(SCSIReset() == 0 && SCSIGet() == 0 && SCSISelect(0) == 0 && SCSICmd(6, cdb) == 0);
    assert(SCSIRead(tib) == 0);
    assert(SCSIComplete(0, 0x10003000u, 0x2000u) == scBadParmsErr);
    assert(SCSIComplete(0, 0x2000u, 0x10003000u) == scBadParmsErr);

    // 8. Zero-length scInc/scNoInc must not call span helper or record a refusal.
    g_scsi_buf_span_calls = 0;
    g_scsi_buf_span_refusals = 0;
    write_tib(tib, scInc, 0x10003000u, 0u);
    write_tib(tib + 10, scNoInc, 0x10003000u, 0u);
    write_tib(tib + 20, scStop, 0, 0);
    assert(SCSIReset() == 0 && SCSIGet() == 0 && SCSISelect(0) == 0 && SCSICmd(6, cdb) == 0);
    assert(SCSIRead(tib) == 0);
    assert(g_scsi_buf_span_calls == 0 && g_scsi_buf_span_refusals == 0);
    assert(SCSIComplete(0, 0x2000u, 0x2004u) == 0);
    assert(g_last_sg_total == 0u);

    // 9. Positive control: translated contiguous span + backwards scLoop (2 iterations) succeeds.
    write_tib(tib, scInc, 0x10000100u, 256u);
    write_tib(tib + 10, scLoop, uint32(-10), 2u);
    write_tib(tib + 20, scStop, 0, 0);
    assert(SCSIReset() == 0 && SCSIGet() == 0 && SCSISelect(0) == 0 && SCSICmd(6, cdb) == 0);
    assert(SCSIRead(tib) == 0);
    assert(SCSIComplete(0, 0x2000u, 0x2004u) == 0);
    assert(g_last_sg_total == 512u && g_last_sg_count == 1);
    assert(g_last_sg0 == g_ram + 0x00200100u);
    std::printf("SCSI-SPAN-OK\n");
    return 0;
}
'''


class Wp2HleSpanHardeningTest(unittest.TestCase):
    def test_scsi_exec_tib_and_complete_guards(self):
        scsi_src = (SHARED / 'scsi.cpp').read_text(encoding='latin-1')
        # Strip standard includes already supplied by the driver header
        stripped = '\n'.join(
            ln for ln in scsi_src.splitlines()
            if not re.match(r'\s*#include\s+"(?:sysdeps|cpu_emulation|main|user_strings|scsi|debug)\.h"', ln)
        )
        cxx = compiler()
        with tempfile.TemporaryDirectory() as d:
            w = Path(d)
            (w / 'drv.cpp').write_text(SCSI_BEHAVIOUR_DRIVER.replace('/* SCSI_CPP_HERE */', stripped))
            subprocess.run([cxx, '-std=c++14', '-DSHEEPSHAVER', '-Wall', '-Wextra', '-Wno-unused-parameter',
                            '-I', str(INCLUDE), str(w / 'drv.cpp'), '-o', str(w / 'drv')],
                           check=True, capture_output=True, text=True, timeout=120)
            res = subprocess.run([str(w / 'drv')], capture_output=True, text=True, timeout=30)
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            self.assertIn('SCSI-SPAN-OK', res.stdout)

    def test_emul_op_and_audio_dispatch_span_contracts(self):
        emul = strip_comments((ROOT / 'src/emul_op.cpp').read_text(encoding='latin-1'))
        xpram = case_body(emul, 'OP_XPRAM1')
        self.assertIn('hle_guest_fields_ok_access(NS_HLE_SITE(XPRAM_BUF)', xpram)
        self.assertIn('ReadMacInt8(', xpram)
        self.assertIn('WriteMacInt8(', xpram)
        self.assertNotIn('Mac2HostAddr(', xpram)

        scsi_disp = case_body(emul, 'OP_SCSI_DISPATCH')
        self.assertIn('hle_guest_fields_ok_access(NS_HLE_SITE(SCSI_STACK)', scsi_disp)
        self.assertIn('hle_guest_span_access(NS_HLE_SITE(SCSI_CDB)', scsi_disp)
        self.assertNotIn('Mac2HostAddr(', scsi_disp)

        audio = strip_comments((SHARED / 'audio.cpp').read_text(encoding='latin-1'))
        ad = function_body(audio, 'AudioDispatch')
        guard_pos = ad.find('hle_guest_fields_ok_access(NS_HLE_SITE(AUDIO_PARAMS)')
        self.assertGreater(guard_pos, 0, 'AudioDispatch missing AUDIO_PARAMS guard')
        first_read = re.search(r'ReadMacInt\d+\(params', ad)
        self.assertIsNotNone(first_read)
        self.assertLess(guard_pos, first_read.start(), 'AudioDispatch reads params before guard')


SIFTER_TEST_DRIVER = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "rsrc_thng_patch.h"

using uint8 = uint8_t;
using int16 = int16_t;
using uint32 = uint32_t;
#define D(x) do {} while (0)
static inline void bug(const char *, ...) {}
extern bool FindSifter(uint32 type, int16 id);

/* SIFTER_BLOCK_HERE */

static void write_be16(uint8_t *p, int16_t v) {
    uint16_t u = (uint16_t)v;
    p[0] = (uint8_t)(u >> 8);
    p[1] = (uint8_t)(u & 0xff);
}

static void write_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)((v >> 16) & 0xff);
    p[2] = (uint8_t)((v >> 8) & 0xff);
    p[3] = (uint8_t)(v & 0xff);
}

int main() {
    /* 135 'sdev'/'sing' resources * 2 sifters each = 270 distinct sifters (> 256 cap). */
    for (int i = 0; i < 135; ++i) {
        uint8_t buf[rsrc_thng::kMinSize];
        std::memset(buf, 0, sizeof(buf));
        write_be32(buf + 0, 0x73646576u); /* 'sdev' */
        write_be32(buf + 4, 0x73696e67u); /* 'sing' */
        write_be32(buf + rsrc_thng::kResType, 0x73696674u); /* 'sift' */
        write_be16(buf + rsrc_thng::kResID, (int16_t)(1000 + i * 2));
        write_be32(buf + rsrc_thng::kPFCount, 1u);
        write_be32(buf + rsrc_thng::kPFResType, 0x6e696674u); /* 'nift' */
        write_be16(buf + rsrc_thng::kPFResID, (int16_t)(1001 + i * 2));
        const rsrc_thng::Result r = rsrc_thng::patch(buf, sizeof(buf));
        assert(r.patched && r.sifters == 2);
        for (unsigned k = 0; k < r.sifters; ++k) {
            AddSifter(r.sifter[k].type, r.sifter[k].id);
        }
    }
    /* Duplicate insert of first sifter must be idempotent. */
    AddSifter(0x73696674u, 1000);
    /* First 256 entries (i = 0..127) must be present; entries past 256 must be dropped cleanly. */
    assert(FindSifter(0x73696674u, 1000));
    assert(FindSifter(0x6e696674u, 1001 + 127 * 2));
    assert(!FindSifter(0x73696674u, 1000 + 134 * 2));
    assert(!FindSifter(0x99999999u, -1));
    std::printf("SIFTER-BOUNDS-OK\n");
    return 0;
}
'''

DISK_PRIME_DRIVER = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <new>
#include <pthread.h>
#include <vector>
#include "vm_guest_buffer.h"
#include "hle_guest_span.h"

using uint8 = uint8_t;
using int8 = int8_t;
using uint16 = uint16_t;
using int16 = int16_t;
using uint32 = uint32_t;
using int32 = int32_t;
using uint64 = uint64_t;
using loff_t = int64_t;

static constexpr uint32 RAM_BASE = 0;
static constexpr uint32 RAM_SIZE = 0x400000u; /* 4 MiB */
static uint8 g_ram[RAM_SIZE];
static uint8 g_disk[RAM_SIZE];
static uint64 g_sys_read_calls = 0;
static uint64 g_sys_write_calls = 0;

enum {
    noErr = 0, readErr = -19, writErr = -20, wPrErr = -44,
    paramErr = -50, nsDrvErr = -56, offLinErr = -65,
    aRdCmd = 2, aWrCmd = 3,
    ioTrap = 6, ioVRefNum = 22, ioBuffer = 32, ioReqCount = 36,
    ioActCount = 40, ioPosMode = 44, ioWPosOffset = 46,
    dsDiskInPlace = 3, dCtlPosition = 16
};

#define D(x) do {} while (0)
static inline void bug(const char *, ...) {}

extern "C" int ns_m18_hle_guest_buffer_xlate_on(void) { return 1; }
extern "C" int ns_hle_guest_fields_ok_access(int, uint32_t addr, uint32_t len, int) {
    if (len == 0) return 1;
    if ((uint64_t)addr + (uint64_t)len > UINT64_C(0x100000000)) return 0;
    if (addr < RAM_BASE || (uint64_t)addr + len > RAM_SIZE) return 0;
    return 1;
}
extern "C" int ns_hle_guest_fields_ok(int s, uint32_t a, uint32_t l) {
    return ns_hle_guest_fields_ok_access(s, a, l, VMGB_ACCESS_READWRITE);
}
extern "C" uint8_t *ns_hle_guest_span(int, uint32_t addr, uint32_t len) {
    if (!ns_hle_guest_fields_ok_access(0, addr, len, VMGB_ACCESS_READWRITE)) return nullptr;
    return g_ram + addr;
}
extern "C" uint8_t *ns_hle_guest_span_access(int s, uint32_t a, uint32_t l, int) {
    return ns_hle_guest_span(s, a, l);
}
static inline uint8 *Mac2HostAddr(uint32 addr) {
    assert(addr < RAM_SIZE);
    return g_ram + addr;
}
#include "hle_guest_guard.h"
#include "hle_prime_buffer.h"

static uint8 ReadMacInt8(uint32 a) { assert(a < RAM_SIZE); return g_ram[a]; }
static uint16 ReadMacInt16(uint32 a) { return (uint16(ReadMacInt8(a)) << 8) | ReadMacInt8(a + 1); }
static uint32 ReadMacInt32(uint32 a) { return (uint32(ReadMacInt16(a)) << 16) | ReadMacInt16(a + 2); }
static void WriteMacInt8(uint32 a, uint8 v) { assert(a < RAM_SIZE); g_ram[a] = v; }
static void WriteMacInt16(uint32 a, uint16 v) { WriteMacInt8(a, uint8(v >> 8)); WriteMacInt8(a + 1, uint8(v)); }
static void WriteMacInt32(uint32 a, uint32 v) { WriteMacInt16(a, uint16(v >> 16)); WriteMacInt16(a + 2, uint16(v)); }
static void Mac2Host_memcpy(void *dst, uint32 src, size_t len) {
    assert(ns_hle_guest_fields_ok_access(0, src, (uint32)len, VMGB_ACCESS_READ));
    std::memcpy(dst, g_ram + src, len);
}
static void Host2Mac_memcpy(uint32 dst, const void *src, size_t len) {
    assert(ns_hle_guest_fields_ok_access(0, dst, (uint32)len, VMGB_ACCESS_WRITE));
    std::memcpy(g_ram + dst, src, len);
}

struct disk_drive_info {
    int num = 1;
    void *fh = &g_disk;
    uint64 io_bytes = UINT64_C(1) << 40; // Keep oversized buffer tests independent of geometry.
    loff_t start_byte = 0;
    bool read_only = false;
    uint32 status = 0x200;
    bool host_window = false;
};
typedef std::vector<disk_drive_info> drive_vec;
static drive_vec drives(1);
static drive_vec::iterator get_drive_info(int16 vref) {
    return (vref == 1) ? drives.begin() : drives.end();
}
static pthread_mutex_t disk_block_io_mutex = PTHREAD_MUTEX_INITIALIZER;
static uint64 disk_host_window_refusals = 0;
static uint64 disk_prime_reads = 0, disk_prime_writes = 0, disk_prime_bytes = 0;
static bool disk_profile_clock_valid = true;
static bool disk_io_profile_enabled(void) { return false; }
static uint64 disk_profile_now_ns(void) { return 0; }
static void disk_profile_record(bool, loff_t, size_t, uint64) {}
static int16 disk_census_note(char, uint32, uint16, int16 res) { return res; }
static void disk_io_trace(char, uint32, uint32, uint16, int16) {}

static size_t Sys_read(void *, void *buf, loff_t off, size_t len) {
    ++g_sys_read_calls;
    if (off < 0 || (uint64_t)off + len > sizeof(g_disk)) return 0;
    std::memcpy(buf, g_disk + off, len);
    return len;
}
static size_t Sys_write(void *, void *buf, loff_t off, size_t len) {
    ++g_sys_write_calls;
    if (off < 0 || (uint64_t)off + len > sizeof(g_disk)) return 0;
    std::memcpy(g_disk + off, buf, len);
    return len;
}

/* DISK_STAGING_AND_PRIME_HERE */

static bool always_stage(uint32_t, uint32_t) { return true; }

int main() {
    std::memset(g_ram, 0, sizeof(g_ram));
    std::memset(g_disk, 0, sizeof(g_disk));
    WriteMacInt8(drives[0].status + dsDiskInPlace, 1);

    const uint32 pb = 0x100u;
    const uint32 dce = 0x300u;
    DiskSetSpanStagingHook(always_stage);

    /* 1. Malicious wrapping ioBuffer=0xdead0000, ioReqCount=0xfffffe00 must fail paramErr with 0 I/O. */
    WriteMacInt16(pb + ioVRefNum, 1);
    WriteMacInt16(pb + ioTrap, aRdCmd);
    WriteMacInt16(pb + ioPosMode, 0);
    WriteMacInt32(dce + dCtlPosition, 0);
    WriteMacInt32(pb + ioBuffer, 0xdead0000u);
    WriteMacInt32(pb + ioReqCount, 0xfffffe00u);
    assert(DiskPrime(pb, dce) == paramErr);
    assert(g_sys_read_calls == 0 && g_sys_write_calls == 0);
    assert(ReadMacInt32(pb + ioActCount) == 0);

    /* 2. Huge non-wrapping unmapped ioReqCount=0x40000000 (1 GiB) must fail paramErr BEFORE alloc/I/O. */
    WriteMacInt32(pb + ioBuffer, 0x1000u);
    WriteMacInt32(pb + ioReqCount, 0x40000000u);
    assert(DiskPrime(pb, dce) == paramErr);
    assert(g_sys_read_calls == 0 && g_sys_write_calls == 0);

    /* 3. Multi-MiB (2.5 MiB) write then read succeeds across 1 MiB chunks. */
    const uint32 xfer_len = (2u << 20) + (512u << 10);
    const uint32 src_buf = 0x10000u;
    const uint32 dst_buf = 0x10000u;
    for (uint32 i = 0; i < xfer_len; ++i)
        g_ram[src_buf + i] = (uint8)((i * 131u + 17u) & 0xffu);

    WriteMacInt16(pb + ioTrap, aWrCmd);
    WriteMacInt32(dce + dCtlPosition, 4096u);
    WriteMacInt32(pb + ioBuffer, src_buf);
    WriteMacInt32(pb + ioReqCount, xfer_len);
    assert(DiskPrime(pb, dce) == noErr);
    assert(ReadMacInt32(pb + ioActCount) == xfer_len);
    assert(ReadMacInt32(dce + dCtlPosition) == 4096u + xfer_len);
    assert(DiskPrimeSpanStaged() == 1);

    std::memset(g_ram + dst_buf, 0, xfer_len);
    WriteMacInt16(pb + ioTrap, aRdCmd);
    WriteMacInt32(dce + dCtlPosition, 4096u);
    WriteMacInt32(pb + ioBuffer, dst_buf);
    WriteMacInt32(pb + ioReqCount, xfer_len);
    assert(DiskPrime(pb, dce) == noErr);
    assert(ReadMacInt32(pb + ioActCount) == xfer_len);
    assert(ReadMacInt32(dce + dCtlPosition) == 4096u + xfer_len);
    assert(DiskPrimeSpanStaged() == 2);
    for (uint32 i = 0; i < xfer_len; ++i)
        assert(g_ram[dst_buf + i] == (uint8)((i * 131u + 17u) & 0xffu));

    // A transfer crossing the end only in the last chunk must stage nothing.
    drives[0].io_bytes = 4096u + xfer_len - 512;
    WriteMacInt32(dce + dCtlPosition, 4096u);
    WriteMacInt16(pb + ioTrap, aWrCmd);
    const auto writes = g_sys_write_calls;
    assert(DiskPrime(pb, dce) == paramErr && g_sys_write_calls == writes);
    assert(ReadMacInt32(dce + dCtlPosition) == 4096u && ReadMacInt32(pb + ioActCount) == 0);

    std::printf("DISK-PRIME-STAGING-OK\n");
    return 0;
}
'''


class Slice1EngineBoundsTest(unittest.TestCase):
    def test_add_sifter_bounds_asan(self):
        rom_patches = (ROOT / 'src/rom_patches.cpp').read_text(encoding='latin-1')
        start = rom_patches.index('struct sift_entry {')
        end = rom_patches.index('}\n\n\n/*\n *  Driver stubs', start) + 1
        sifter_block = rom_patches[start:end]
        cxx = compiler()
        with tempfile.TemporaryDirectory() as d:
            w = Path(d)
            (w / 'sifter_test.cpp').write_text(
                SIFTER_TEST_DRIVER.replace('/* SIFTER_BLOCK_HERE */', sifter_block),
                encoding='utf-8',
            )
            subprocess.run(
                [cxx, '-std=c++14', '-O1', '-g', '-fno-omit-frame-pointer',
                 '-fsanitize=address,undefined', '-Wall', '-Wextra',
                 '-I', str(INCLUDE), str(w / 'sifter_test.cpp'), '-o', str(w / 'sifter_test')],
                check=True, capture_output=True, text=True, timeout=120,
            )
            res = subprocess.run([str(w / 'sifter_test')], capture_output=True, text=True, timeout=30)
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            self.assertIn('SIFTER-BOUNDS-OK', res.stdout)

    def test_disk_prime_staging_bounds_and_chunking(self):
        disk_cpp = (SHARED / 'disk.cpp').read_text(encoding='latin-1')
        hook_start = disk_cpp.index('static bool (*disk_span_staging_hook)')
        hook_end = disk_cpp.index('void DiskSetStartLibIdentity(', hook_start)
        hook_block = disk_cpp[hook_start:hook_end]
        prime_impl_block = 'static int16 disk_prime_impl(uint32 pb, uint32 dce)\n{' + function_body(disk_cpp, 'disk_prime_impl') + '\n}'
        prime_block = 'int16 DiskPrime(uint32 pb, uint32 dce)\n{' + function_body(disk_cpp, 'DiskPrime') + '\n}'
        extracted = '\n'.join([hook_block, prime_impl_block, prime_block])
        cxx = compiler()
        with tempfile.TemporaryDirectory() as d:
            w = Path(d)
            (w / 'disk_test.cpp').write_text(
                DISK_PRIME_DRIVER.replace('/* DISK_STAGING_AND_PRIME_HERE */', extracted),
                encoding='utf-8',
            )
            cc = subprocess.run(
                [cxx, '-std=c++14', '-DSHEEPSHAVER', '-O1', '-g', '-fno-omit-frame-pointer',
                 '-fsanitize=address,undefined', '-Wall', '-Wextra', '-Wno-unused-parameter',
                 '-I', str(INCLUDE), str(w / 'disk_test.cpp'), '-o', str(w / 'disk_test')],
                capture_output=True, text=True, timeout=120,
            )
            self.assertEqual(cc.returncode, 0, cc.stdout + cc.stderr)
            res = subprocess.run([str(w / 'disk_test')], capture_output=True, text=True, timeout=30)
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            self.assertIn('DISK-PRIME-STAGING-OK', res.stdout)


# --------------------------------------------------------------------------
# 8. Engine boundary hardening PR A: ASan+UBSan extracted tests
# --------------------------------------------------------------------------

def extract_brace_fn(text, signature):
    pos = 0
    while True:
        start = text.index(signature, pos)
        semi = text.find(';', start)
        brace = text.find('{', start)
        if brace != -1 and (semi == -1 or brace < semi):
            break
        pos = start + len(signature)
    i = brace + 1
    depth = 1
    while depth:
        depth += (text[i] == '{') - (text[i] == '}')
        i += 1
    return text[start:i] + '\n'


def run_asan_cpp(src, extra_flags=()):
    cxx = compiler()
    with tempfile.TemporaryDirectory() as d:
        w = Path(d)
        (w / 'drv.cpp').write_text(src, encoding='utf-8')
        cc = subprocess.run(
            [cxx, '-std=c++17', '-O1', '-g', '-fno-omit-frame-pointer',
             '-fsanitize=address,undefined', '-Wall', '-Wextra',
             '-Wno-unused-parameter', '-Wno-unused-function',
             '-I', str(INCLUDE), *extra_flags,
             str(w / 'drv.cpp'), '-o', str(w / 'drv')],
            capture_output=True, text=True, timeout=120,
        )
        if cc.returncode != 0:
            raise AssertionError(f'ASan harness compile failed:\n{cc.stderr}')
        return subprocess.run([str(w / 'drv')], capture_output=True, text=True, timeout=30)


VIDEO_HARDENING_DRIVER = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "video_ndrv_abi.h"
#include "vm_guest_buffer.h"
#include "hle_guest_span.h"

using uint8 = uint8_t;
using uint16 = uint16_t;
using int16 = int16_t;
using uint32 = uint32_t;
using int32 = int32_t;
using uint64 = uint64_t;
using uintptr = uintptr_t;

#define MACOS_UTIL_H
#include "video_defs.h"
enum { APPLE_8_BIT = 0x83 };

static constexpr uint32 RAM_SIZE = 0x10000u;
static uint8 g_ram[RAM_SIZE];
static bool g_pal_updated = false;
static unsigned g_memcpy_calls = 0;

struct rgb_color { uint8 red, green, blue, alpha; };
static rgb_color mac_pal[256], pal_source[256], pal_applied[256];
static bool pal_known[256];
static uint8 g_pal_canary[64];
struct VideoInfo { uint32 viAppleMode; };
static VideoInfo VModes[1] = {{ APPLE_8_BIT }};
static int cur_mode = 0;
struct VidLocals { uint32 gammaTable = 0; bool luminanceMapping = false; uint32 regEntryID = 0; bool interruptsEnabled = false; };
static VidLocals *private_data = nullptr;
static bool video_private_native = false;
static bool video_closure_live = false;
static uint32 video_import_table = 0;
static uint32 vsldois_tvect = 0;
static uint32 nqdmisc_tvect = 0;
static uint32 video_nqd_probe_logged_table = 0;
static uint32 video_nqd_probe_logged_state = 0;
static uint64 video_host_nqdmisc_calls = 0;
static bool video_stats_registered = false;
static void VideoNativeDriverDumpStats(void) {}
static void video_set_palette(void) { g_pal_updated = true; }
static void VideoDisposePrivateData(void) { delete private_data; private_data = nullptr; }

enum { noErr = 0, paramErr = -50, controlErr = -17, statusErr = -18, notOpenErr = -28, abortErr = -27 };
#define D(x) do {} while (0)

extern "C" int ns_m18_hle_guest_buffer_xlate_on(void) { return 1; }
extern "C" int ns_hle_guest_fields_ok_access(int, uint32_t a, uint32_t n, int) {
    if (n == 0) return 1;
    if ((uint64_t)a + (uint64_t)n > UINT64_C(0x100000000)) return 0;
    return ((uint64_t)a + (uint64_t)n) <= RAM_SIZE ? 1 : 0;
}
extern "C" int ns_hle_guest_fields_ok(int s, uint32_t a, uint32_t n) {
    return ns_hle_guest_fields_ok_access(s, a, n, VMGB_ACCESS_READWRITE);
}
extern "C" uint8_t *ns_hle_guest_span_access(int, uint32_t a, uint32_t n, int) {
    if (n == 0 || !ns_hle_guest_fields_ok_access(0, a, n, VMGB_ACCESS_READWRITE)) return nullptr;
    return g_ram + a;
}
extern "C" uint8_t *ns_hle_guest_span(int s, uint32_t a, uint32_t n) {
    return ns_hle_guest_span_access(s, a, n, VMGB_ACCESS_READWRITE);
}
static uint8 *Mac2HostAddr(uint32 a) { assert(a < RAM_SIZE); return g_ram + a; }
#include "hle_guest_guard.h"

static uint8 ReadMacInt8(uint32 a) { assert(a < RAM_SIZE); return g_ram[a]; }
static uint16 ReadMacInt16(uint32 a) { return (uint16(ReadMacInt8(a)) << 8) | ReadMacInt8(a + 1); }
static uint32 ReadMacInt32(uint32 a) { return (uint32(ReadMacInt16(a)) << 16) | ReadMacInt16(a + 2); }
static void WriteMacInt8(uint32 a, uint8 v) { assert(a < RAM_SIZE); g_ram[a] = v; }
static void WriteMacInt16(uint32 a, uint16 v) { WriteMacInt8(a, uint8(v >> 8)); WriteMacInt8(a + 1, uint8(v)); }
static void WriteMacInt32(uint32 a, uint32 v) { WriteMacInt16(a, uint16(v >> 16)); WriteMacInt16(a + 2, uint16(v)); }
static void Mac2Mac_memcpy(uint32 dst, uint32 src, size_t n) {
    ++g_memcpy_calls;
    assert(ns_hle_guest_fields_ok_access(0, dst, (uint32)n, VMGB_ACCESS_WRITE));
    assert(ns_hle_guest_fields_ok_access(0, src, (uint32)n, VMGB_ACCESS_READ));
    std::memmove(g_ram + dst, g_ram + src, n);
}

#define NS_VIDEO_COLORSPEC_SIZE 8u

/* VIDEO_SET_DRIVER_IMPORTS */

static int16 run_set_entries(uint32 param, VidLocals *csSave) {
    switch (cscSetEntries) {
        /* VIDEO_SET_ENTRIES_CASE */
    }
    return controlErr;
}

int main() {
    std::memset(g_ram, 0, sizeof(g_ram));
    std::memset(mac_pal, 0x33, sizeof(mac_pal));
    std::memset(g_pal_canary, 0xA5, sizeof(g_pal_canary));

    // 1. VideoSetDriverImports: reject null, wrap, unmapped; accept valid 56 B table.
    assert(!VideoSetDriverImports(0));
    assert(!VideoSetDriverImports(0xffffffe0u));
    assert(!VideoSetDriverImports(RAM_SIZE - 16u));
    const uint32 tbl = 0x1000u;
    WriteMacInt32(tbl + 0, NS_VIDEO_NDRV_MAGIC);
    WriteMacInt32(tbl + 4, NS_VIDEO_NDRV_VERSION);
    WriteMacInt32(tbl + 8, NS_VIDEO_NDRV_IMPORT_COUNT);
    for (uint32 i = 0; i < NS_VIDEO_NDRV_IMPORT_COUNT; ++i)
        WriteMacInt32(tbl + 12u + i * 4u, 0x2000u + i * 4u);
    assert(VideoSetDriverImports(tbl));

    // 2. cscSetEntries: reject count==256 and sequential start+count >= 256 (host BSS overflow).
    VidLocals save = {};
    const uint32 param = 0x3000u;
    const uint32 cstab = 0x4000u;
    for (uint32 i = 0; i < 257; ++i) {
        WriteMacInt16(cstab + i * 8u + csValue, (uint16)(i & 0xff));
        WriteMacInt16(cstab + i * 8u + csRed, 0x1100);
        WriteMacInt16(cstab + i * 8u + csGreen, 0x2200);
        WriteMacInt16(cstab + i * 8u + csBlue, 0x3300);
    }
    WriteMacInt32(param + csTable, cstab);
    WriteMacInt16(param + csStart, 0xffff);
    WriteMacInt16(param + csCount, 256);
    assert(run_set_entries(param, &save) == controlErr);

    WriteMacInt16(param + csStart, 250);
    WriteMacInt16(param + csCount, 6); // 250 + 6 = 256 >= 256
    assert(run_set_entries(param, &save) == controlErr);
    for (uint8 b : g_pal_canary) assert(b == 0xA5);

    // Valid edge: sequential start=250, count=5 -> writes slots 250..255.
    WriteMacInt16(param + csStart, 250);
    WriteMacInt16(param + csCount, 5);
    assert(run_set_entries(param, &save) == noErr);
    assert(mac_pal[255].red == 0x11 && mac_pal[255].green == 0x22 && mac_pal[255].blue == 0x33);

    // 3. Gamma TOCTOU / invalid header fields.
    const uint32 gt = 0x5000u;
    save.gammaTable = gt;
    WriteMacInt16(gt + gFormulaSize, 0);
    WriteMacInt16(gt + gChanCnt, 2); // invalid chan_cnt
    WriteMacInt16(gt + gDataCnt, 256);
    WriteMacInt16(gt + gDataWidth, 8);
    assert(run_set_entries(param, &save) == controlErr);

    WriteMacInt16(gt + gChanCnt, 1);
    WriteMacInt16(gt + gDataWidth, 9); // > 8 would UB-shift
    WriteMacInt16(gt + gDataCnt, 512);
    assert(run_set_entries(param, &save) == controlErr);

    WriteMacInt16(gt + gDataWidth, 8);
    WriteMacInt16(gt + gDataCnt, 100); // mismatch != 1<<8
    assert(run_set_entries(param, &save) == controlErr);

    // Valid 3-channel 8-bit gamma table succeeds and applies mapped values.
    WriteMacInt16(gt + gChanCnt, 3);
    WriteMacInt16(gt + gDataWidth, 8);
    WriteMacInt16(gt + gDataCnt, 256);
    for (uint32 i = 0; i < 256; ++i) {
        WriteMacInt8(gt + gFormulaData + i, (uint8)(i ^ 0x01));
        WriteMacInt8(gt + gFormulaData + 256 + i, (uint8)(i ^ 0x02));
        WriteMacInt8(gt + gFormulaData + 512 + i, (uint8)(i ^ 0x04));
    }
    assert(run_set_entries(param, &save) == noErr);
    assert(mac_pal[255].red == (0x11 ^ 0x01) &&
           mac_pal[255].green == (0x22 ^ 0x02) &&
           mac_pal[255].blue == (0x33 ^ 0x04));

    // 4. Sequential and indexed forms both record each entry before and after gamma, so a
    // gamma-only fade can redo it (#314).
    WriteMacInt16(param + csStart, 0xffff);
    WriteMacInt16(param + csCount, 0);
    assert(run_set_entries(param, &save) == noErr);
    const int entries[] = {0, 255};
    for (int entry : entries) {
        assert(pal_known[entry]);
        assert(pal_source[entry].red == 0x11 && pal_source[entry].green == 0x22 &&
               pal_source[entry].blue == 0x33);
        assert(std::memcmp(&pal_applied[entry], &mac_pal[entry], sizeof(rgb_color)) == 0);
    }
    assert(!pal_known[1]);

    std::printf("VIDEO-HARDENING-OK\n");
    return 0;
}
'''

SERIAL_HARDENING_DRIVER = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include "vm_guest_buffer.h"
#include "hle_guest_span.h"

using uint8 = uint8_t;
using uint16 = uint16_t;
using int16 = int16_t;
using uint32 = uint32_t;
using uint64 = uint64_t;

static constexpr uint32 RAMBase = 0;
static constexpr uint32 RAMSize = 0x10000u;
static uint8 g_ram[RAMSize];
static int g_xlate_on = 1;

enum {
    noErr = 0, controlErr = -17, statusErr = -18, readErr = -19, writErr = -20,
    openErr = -23, notOpenErr = -28, paramErr = -50,
    ioTrap = 6, ioResult = 16, csCode = 26, csParam = 28, ioBuffer = 32,
    ioReqCount = 36, ioActCount = 40, dCtlRefNum = 24,
    qLink = 0, qType = 4, dtQType = 7, dtAddr = 8, dtParam = 12, qHead = 2, qTail = 6,
    serdtCode = 20, serdtResult = 36, serdtDCE = 40, serdtActive = 44, SIZEOF_serdt = 48,
    kSERDSetPollWrite = 0x6a66, kSERDVersion = 9
};
#define D(x) do {} while (0)

extern "C" int ns_m18_hle_guest_buffer_xlate_on(void) { return g_xlate_on; }
extern "C" int ns_hle_guest_fields_ok_access(int, uint32_t a, uint32_t n, int) {
    if (n == 0) return 1;
    if ((uint64_t)a + (uint64_t)n > UINT64_C(0x100000000)) return 0;
    return ((uint64_t)a + (uint64_t)n) <= RAMSize ? 1 : 0;
}
extern "C" int ns_hle_guest_fields_ok(int s, uint32_t a, uint32_t n) {
    return ns_hle_guest_fields_ok_access(s, a, n, VMGB_ACCESS_READWRITE);
}
extern "C" uint8_t *ns_hle_guest_span_access(int, uint32_t a, uint32_t n, int) {
    if (n == 0 || !ns_hle_guest_fields_ok_access(0, a, n, VMGB_ACCESS_READWRITE)) return nullptr;
    return g_ram + a;
}
extern "C" uint8_t *ns_hle_guest_span(int s, uint32_t a, uint32_t n) {
    return ns_hle_guest_span_access(s, a, n, VMGB_ACCESS_READWRITE);
}
static uint8 *Mac2HostAddr(uint32 a) { assert(a < RAMSize); return g_ram + a; }
#include "hle_guest_guard.h"

static uint8 ReadMacInt8(uint32 a) { assert(a < RAMSize); return g_ram[a]; }
static uint16 ReadMacInt16(uint32 a) { return (uint16(ReadMacInt8(a)) << 8) | ReadMacInt8(a + 1); }
static uint32 ReadMacInt32(uint32 a) { return (uint32(ReadMacInt16(a)) << 16) | ReadMacInt16(a + 2); }
static void WriteMacInt8(uint32 a, uint8 v) { assert(a < RAMSize); g_ram[a] = v; }
static void WriteMacInt16(uint32 a, uint16 v) { WriteMacInt8(a, uint8(v >> 8)); WriteMacInt8(a + 1, uint8(v)); }
static void WriteMacInt32(uint32 a, uint32 v) { WriteMacInt16(a, uint16(v >> 16)); WriteMacInt16(a + 2, uint16(v)); }
static uint32 FindLibSymbol(const char *, const char *) { return 1; }
static uint32 Mac_sysalloc(uint32) { return 0x2000; }
static void Mac_sysfree(uint32) {}
static uint32 iocic_tvect = 0;
static int16 IOCommandIsComplete(uint32, int16 res) { return res; }
static void Enqueue(uint32, uint32) {}

struct SERDPort {
    bool is_open = true, read_pending = false, write_pending = false, read_done = false, write_done = false;
    uint8 cum_errors = 0;
    uint32 dt_store = 0, input_dt = 0, output_dt = 0, read_dce = 0, write_dce = 0;
    int16 read_result = 0, write_result = 0;
    int16 open(uint16) { return noErr; }
    int16 prime_in(uint32, uint32) { return 1; }
    int16 prime_out(uint32, uint32) { return 1; }
    int16 control(uint32, uint32, uint16) { return noErr; }
    int16 status(uint32, uint32, uint16) { return noErr; }
    int16 close() { return noErr; }
};
static SERDPort port0, port1;
static SERDPort *the_serd_port[2] = { &port0, &port1 };

/* SERIAL_FUNCS */

int main() {
    std::memset(g_ram, 0, sizeof(g_ram));
    const uint32 pb = 0x1000u, dce = 0x1200u;

    // 1. Out-of-range dCtlRefNum values (including INT16_MIN = -32768) must never index OOB.
    const int16 bad_refs[] = { 0, 5, -5, -10, -100, (int16)-32768, 32767 };
    for (int16 ref : bad_refs) {
        WriteMacInt16(dce + dCtlRefNum, (uint16)ref);
        assert(serd_port_for_dce(dce) == nullptr);
        assert(SerialOpen(pb, dce) == openErr);
        assert(SerialClose(pb, dce) == notOpenErr);
    }
    assert(serd_port_for_dce(0) == nullptr);
    assert(serd_port_for_dce(RAMSize) == nullptr);

    // Valid refnums -6..-9 map to slots 0..3 -> port0, port0, port1, port1.
    for (int s = 0; s < 4; ++s) {
        WriteMacInt16(dce + dCtlRefNum, (uint16)(-(s + 6)));
        int out_slot = -1;
        SERDPort *p = serd_port_for_dce(dce, &out_slot);
        assert(p == the_serd_port[s >> 1] && out_slot == s);
    }

    // 2. Unmapped or null pb refused with paramErr before touching memory.
    WriteMacInt16(dce + dCtlRefNum, (uint16)(-6));
    assert(SerialPrimeIn(0, dce) == paramErr);
    assert(SerialPrimeIn(RAMSize, dce) == paramErr);
    assert(SerialPrimeOut(0, dce) == paramErr);
    assert(SerialControl(0, dce) == paramErr);
    assert(SerialStatus(0, dce) == paramErr);

    // 3. serial_resolve_guest_buf validates under both xlate=1 and xlate=0 fallback.
    for (int xl : {1, 0}) {
        g_xlate_on = xl;
        assert(serial_resolve_guest_buf(0xfffffff0u, 0x20u, VMGB_ACCESS_WRITE) == nullptr);
        assert(serial_resolve_guest_buf(RAMSize, 16u, VMGB_ACCESS_WRITE) == nullptr);
        assert(serial_resolve_guest_buf(0x4000u, 64u, VMGB_ACCESS_WRITE) == g_ram + 0x4000u);
    }
    std::printf("SERIAL-HARDENING-OK\n");
    return 0;
}
'''

ETHER_HARDENING_DRIVER = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "vm_guest_buffer.h"

using uint8 = uint8_t;
using uint16 = uint16_t;
using int16 = int16_t;
using uint32 = uint32_t;
using int32 = int32_t;
using uint64 = uint64_t;
using uintptr = uintptr_t;

static uint8 g_ram[0x20000];
uint32 RAMBase = 0;
uint32 RAMSize = sizeof(g_ram);
static int g_xlate_on = 1;

extern "C" int ns_m18_hle_guest_buffer_xlate_on(void) { return g_xlate_on; }
extern "C" uint8_t *vm_guest_buffer_host_access_ex(uint32_t a, uint32_t n, int, int *, uint32_t *, int *) {
    if (n == 0 || (uint64_t)a + (uint64_t)n > UINT64_C(0x100000000)) return nullptr;
    if ((uint64_t)a < RAMBase || (uint64_t)a + (uint64_t)n > (uint64_t)RAMBase + RAMSize) return nullptr;
    return g_ram + a;
}
static uint8 ReadMacInt8(uint32 a) { assert(a < RAMSize); return g_ram[a]; }
static uint16 ReadMacInt16(uint32 a) { return (uint16(ReadMacInt8(a)) << 8) | ReadMacInt8(a + 1); }
static uint32 ReadMacInt32(uint32 a) { return (uint32(ReadMacInt16(a)) << 16) | ReadMacInt16(a + 2); }
static void WriteMacInt8(uint32 a, uint8 v) { assert(a < RAMSize); g_ram[a] = v; }
static void WriteMacInt16(uint32 a, uint16 v) { WriteMacInt8(a, uint8(v >> 8)); WriteMacInt8(a + 1, uint8(v)); }
static void WriteMacInt32(uint32 a, uint32 v) { WriteMacInt16(a, uint16(v >> 16)); WriteMacInt16(a + 2, uint16(v)); }
static uint8 *Mac2HostAddr(uint32 a) { assert(a < RAMSize); return g_ram + a; }
static uint32 Host2MacAddr(uint8 *p) { assert(p >= g_ram && p < g_ram + RAMSize); return (uint32)(p - g_ram); }
static void Mac2Host_memcpy(void *dst, uint32 src, size_t n) {
    assert((uint64_t)src + n <= RAMSize);
    std::memcpy(dst, g_ram + src, n);
}

#include "ether.h"

// Minimal DLPI/STREAMS model for testing extracted dlpi_span_ok, DLPI_enable_multi, DLPI_disable_multi.
#define D(x) do {} while (0)
enum {
    kEnetPhysicalAddressLength = 6,
    k8022SAPLength = 1,
    k8022SNAPLength = 5,
    kMax8022SAP = 0xfe,
    kSNAPSAP = 0xaa,
    kIPXSAP = 0xff,
    DL_IDLE = 3,
    DL_ENABMULTI_REQ = 0x1d,
    DL_DISABMULTI_REQ = 0x1e,
    DL_SUBS_BIND_REQ = 0x1b,
    DL_SUBS_UNBIND_REQ = 0x15,
    DL_PEER_BIND = 1,
    DL_HIERARCHICAL_BIND = 2,
    DL_BADADDR = 1,
    DL_OUTSTATE = 3,
    DL_SYSERR = 4,
    DL_UNSUPPORTED = 7,
    DL_TOOMANY = 10,
    MAC_ENOMEM = 12,
    MAC_EINVAL = 22,
    kAcceptMulticasts = 0x02,
    kSnapStream = 0x01,
    kAcceptAll8022Packets = 0x04,
    keaMulticast = 1,
    keaUnicast = 0,
    BPRI_HI = 2
};
struct datab { uint8 db_type; uint8 db_ref; };
struct msgb {
    msgb *b_next;
    msgb *b_prev;
    msgb *b_cont;
    uint8 *b_rptr;
    uint8 *b_wptr;
    datab *b_datap;
};
struct queue { void *q_ptr; };
struct dl_enabmulti_req_t { uint32 dl_primitive; uint32 dl_addr_length; uint32 dl_addr_offset; };
using dl_disabmulti_req_t = dl_enabmulti_req_t;
struct dl_subs_bind_req_t { uint32 dl_primitive; uint32 dl_subs_sap_offset; uint32 dl_subs_sap_length; uint32 dl_subs_bind_class; };
struct dl_subs_unbind_req_t { uint32 dl_primitive; uint32 dl_subs_sap_offset; uint32 dl_subs_sap_length; };
struct dl_subs_bind_ack_t { uint32 dl_primitive; uint32 dl_subs_sap_offset; uint32 dl_subs_sap_length; };

static int32 get_address_type(const uint8 *addr) { return (addr[0] & 1) ? keaMulticast : keaUnicast; }
static void OTCopy8022SNAP(const uint8 *src, uint8 *dst) { std::memcpy(dst, src, 5); }
static bool ether_dlpi_trace_enabled(void) { return false; }

struct AllocRec { uint32 addr; uint32 size; bool live; };
static std::vector<AllocRec> g_allocs;
static uint32 g_next_alloc = 0x8000u;
static uint32 g_last_err_ack = 0, g_last_ok_ack = 0;

static uint32 Mac_sysalloc(uint32 sz) {
    uint32 a = g_next_alloc;
    g_next_alloc += (sz + 15u) & ~15u;
    g_allocs.push_back({a, sz, true});
    return a;
}
static void Mac_sysfree(uint32 a) {
    for (auto &rec : g_allocs) {
        if (rec.addr == a) {
            assert(rec.live && "double free detected");
            rec.live = false;
            return;
        }
    }
    // Interior-pointer free (the old bug at ether.cpp:1772) MUST abort here!
    assert(false && "Mac_sysfree called with interior/unknown pointer");
}

struct multicast_node {
    multicast_node *next;
    uint8 addr[kEnetPhysicalAddressLength];
};
struct DLPIStream {
    uint32 dlpi_state = DL_IDLE;
    uint32 flags = 0;
    uint16 dlsap = 0;
    uint8 snap[k8022SNAPLength] = {};
    multicast_node *multicast_list = nullptr;
    void SetGroupSAP(uint8) {}
    void ClearGroupSAP(uint8) {}
    /* ADD_REMOVE_MULTI */
};

static void DLPI_error_ack(DLPIStream *, queue_t *, mblk_t *, uint32, uint32 err, uint32) { g_last_err_ack = err; }
static void DLPI_ok_ack(DLPIStream *, queue_t *, mblk_t *, uint32 prim) { g_last_ok_ack = prim; }
void AO_enable_multicast(uint32) {}
void AO_disable_multicast(uint32) {}
mblk_t *allocb(size_t, int) { return nullptr; }
static void freemsg(mblk_t *) {}
static void qreply(queue_t *, mblk_t *) {}

/* ETHER_DLPI_FUNCS */

int main() {
    std::memset(g_ram, 0, sizeof(g_ram));

    // 1. ether_msgb_to_buffer: validate guest spans under both xlate=1 and xlate=0.
    uint8 out[1514];
    for (int xl : {1, 0}) {
        g_xlate_on = xl;
        assert(ether_msgb_to_buffer(RAMSize, out) == -1);
        assert(ether_msgb_to_buffer(0xfffffff0u, out) == -1);

        // Valid 2-block chain in RAM.
        const uint32 m1 = 0x1000u, m2 = 0x1040u, d1 = 0x2000u, d2 = 0x2100u;
        WriteMacInt32(m1 + 8, m2);
        WriteMacInt32(m1 + 12, d1);
        WriteMacInt32(m1 + 16, d1 + 10);
        WriteMacInt32(m2 + 8, 0);
        WriteMacInt32(m2 + 12, d2);
        WriteMacInt32(m2 + 16, d2 + 6);
        for (int i = 0; i < 10; ++i) g_ram[d1 + i] = uint8(0x10 + i);
        for (int i = 0; i < 6; ++i) g_ram[d2 + i] = uint8(0x80 + i);
        assert(ether_msgb_to_buffer(m1, out) == 16);
        assert(out[0] == 0x10 && out[10] == 0x80 && out[15] == 0x85);

        // Unmapped payload pointer in block 2 -> -1.
        WriteMacInt32(m2 + 12, RAMSize);
        WriteMacInt32(m2 + 16, RAMSize + 4);
        assert(ether_msgb_to_buffer(m1, out) == -1);
    }

    // 2. dlpi_span_ok rejects wrap / OOB / inverted rptr>wptr.
    uint8 *mblk_buf = g_ram + 0x4000u;
    datab db = {0, 1};
    mblk_t mp = {nullptr, nullptr, nullptr, mblk_buf, mblk_buf + sizeof(dl_enabmulti_req_t) + 6, &db};
    assert(dlpi_span_ok(&mp, sizeof(dl_enabmulti_req_t), sizeof(dl_enabmulti_req_t), 6));
    assert(!dlpi_span_ok(&mp, sizeof(dl_enabmulti_req_t), 0xfffffffcu, 8));
    assert(!dlpi_span_ok(&mp, sizeof(dl_enabmulti_req_t), sizeof(dl_enabmulti_req_t), 7));

    // 3. DLPI_enable_multi + DLPI_disable_multi: exact 1 alloc, 1 base-pointer free (no leak, no interior free).
    DLPIStream st;
    queue_t q = { &st };
    auto *req = reinterpret_cast<dl_enabmulti_req_t *>(mblk_buf);
    req->dl_primitive = DL_ENABMULTI_REQ;
    req->dl_addr_length = 6;
    req->dl_addr_offset = sizeof(dl_enabmulti_req_t);
    uint8 mcast[6] = {0x01, 0x00, 0x5e, 0x00, 0x00, 0x01};
    std::memcpy(mblk_buf + sizeof(dl_enabmulti_req_t), mcast, 6);

    // Crafted OOB offset must fail DL_BADADDR cleanly without reading OOB.
    req->dl_addr_offset = 0x1000u;
    g_last_err_ack = 0;
    DLPI_enable_multi(&st, &q, &mp);
    assert(g_last_err_ack == DL_BADADDR);

    // Valid enable + disable round-trip.
    req->dl_addr_offset = sizeof(dl_enabmulti_req_t);
    g_last_ok_ack = 0;
    DLPI_enable_multi(&st, &q, &mp);
    assert(g_last_ok_ack == DL_ENABMULTI_REQ);
    assert(g_allocs.size() == 1 && g_allocs[0].live);

    g_last_ok_ack = 0;
    req->dl_primitive = DL_DISABMULTI_REQ;
    DLPI_disable_multi(&st, &q, &mp);
    assert(g_last_ok_ack == DL_DISABMULTI_REQ);
    assert(g_allocs.size() == 1 && !g_allocs[0].live);
    assert(st.multicast_list == nullptr && (st.flags & kAcceptMulticasts) == 0);

    std::printf("ETHER-HARDENING-OK\n");
    return 0;
}
'''

RPC_VOL_LIST_DRIVER = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

/* RPC_JSON_FUNCS */

int main() {
    std::vector<RpcVolumeListEntry> entries;
    for (int i = 0; i < 40; ++i) {
        RpcVolumeListEntry e;
        e.path = "/Volumes/Shared/" + std::string(1024, 'a' + (i % 26)) + "/quote\"slash\\ctrl\n" + std::to_string(i);
        e.drive = 10 + i;
        e.read_only = (i % 2) == 0;
        e.installed = true;
        e.host_window = false;
        e.num_blocks = 2048u * (uint32_t)(i + 1);
        e.mount_state = (i % 3 == 0) ? "mounted" : "not-mounted";
        e.volume_name = "Vol\"" + std::to_string(i);
        entries.push_back(std::move(e));
    }
    const std::string json = ns_rpc_format_volume_list_json(true, -5, 7ULL, entries);
    assert(json.size() > 40000); // far larger than the old 16384-byte fixed buffer
    std::printf("%s\n", json.c_str());
    return 0;
}
'''

CDROM_HARDENING_DRIVER = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
#include "vm_guest_buffer.h"
#include "hle_guest_span.h"

using uint8 = uint8_t;
using uint16 = uint16_t;
using int16 = int16_t;
using uint32 = uint32_t;
using uint64 = uint64_t;
using loff_t = int64_t;

static constexpr uint32 RAMSize = 0x20000u;
static uint8 g_ram[RAMSize];
static uint32 g_alloc_ptr = 0x8000u;

enum {
    noErr = 0, paramErr = -50, offLinErr = -65, nsDrvErr = -56, statusErr = -18,
    ioVRefNum = 22, ioRefNum = 24, csCode = 26, csParam = 28, dsDiskInPlace = 3
};
#define FOURCC(a,b,c,d) ((uint32(a)<<24)|(uint32(b)<<16)|(uint32(c)<<8)|uint32(d))
#define D(x) do {} while (0)

extern "C" int ns_m18_hle_guest_buffer_xlate_on(void) { return 1; }
extern "C" int ns_hle_guest_fields_ok_access(int, uint32_t a, uint32_t n, int) {
    if (n == 0) return 1;
    if ((uint64_t)a + (uint64_t)n > UINT64_C(0x100000000)) return 0;
    return ((uint64_t)a + (uint64_t)n) <= RAMSize ? 1 : 0;
}
extern "C" int ns_hle_guest_fields_ok(int s, uint32_t a, uint32_t n) {
    return ns_hle_guest_fields_ok_access(s, a, n, VMGB_ACCESS_READWRITE);
}
extern "C" uint8_t *ns_hle_guest_span(int, uint32_t a, uint32_t n) {
    return ns_hle_guest_fields_ok(0, a, n) ? (g_ram + a) : nullptr;
}
extern "C" uint8_t *ns_hle_guest_span_access(int s, uint32_t a, uint32_t n, int) {
    return ns_hle_guest_span(s, a, n);
}
static uint8 *Mac2HostAddr(uint32 a) { assert(a < RAMSize); return g_ram + a; }
#include "hle_guest_guard.h"

static uint8 ReadMacInt8(uint32 a) { assert(a < RAMSize); return g_ram[a]; }
static uint16 ReadMacInt16(uint32 a) { return (uint16(ReadMacInt8(a)) << 8) | ReadMacInt8(a + 1); }
static uint32 ReadMacInt32(uint32 a) { return (uint32(ReadMacInt16(a)) << 16) | ReadMacInt16(a + 2); }
static void WriteMacInt8(uint32 a, uint8 v) { assert(a < RAMSize); g_ram[a] = v; }
static void WriteMacInt16(uint32 a, uint16 v) { WriteMacInt8(a, uint8(v >> 8)); WriteMacInt8(a + 1, uint8(v)); }
static void WriteMacInt32(uint32 a, uint32 v) { WriteMacInt16(a, uint16(v >> 16)); WriteMacInt16(a + 2, uint16(v)); }
static void Mac2Mac_memcpy(uint32 dst, uint32 src, size_t n) {
    assert(dst + n <= RAMSize && src + n <= RAMSize);
    std::memmove(g_ram + dst, g_ram + src, n);
}
static void Mac_memset(uint32 dst, int c, size_t n) {
    assert(dst + n <= RAMSize);
    std::memset(g_ram + dst, c, n);
}
struct M68kRegisters { uint32 d[8]; uint32 a[8]; };
static void Execute68kTrap(uint16 trap, M68kRegisters *r) {
    if (trap == 0xa71e) {
        r->a[0] = g_alloc_ptr;
        g_alloc_ptr += (r->d[0] + 15u) & ~15u;
    }
}

struct drive_info {
    int num = 1;
    void *fh = reinterpret_cast<void *>(1);
    uint32 status = 0x200u;
    uint16 driver_reference_number = (uint16)-50;
    uint8 toc[804] = {};
    uint8 lead_out[3] = {1, 2, 3};
    uint8 power_mode = 0;
    uint16 twok_offset = 0;
    uint16 block_size = 2048;
};
typedef std::vector<drive_info> drive_vec;
static drive_vec drives(1);
static drive_vec::iterator get_drive_info(int16 vref, int16) {
    return vref == 1 ? drives.begin() : drives.end();
}
static loff_t SysGetFileSize(void *) { return 1024 * 512; }
static uint8 bin2bcd[256] = {};
static uint8 bcd2bin[256] = {};

/* CDROM_FUNCS */

int main() {
    std::memset(g_ram, 0, sizeof(g_ram));
    // 1. InsertNewDriverUnit: unitEntryCount==0 must not underflow, and expansion writes newUnitTableAddr!
    const uint32 old_tbl = 0x1000u;
    WriteMacInt16(0x1d2, 0);
    WriteMacInt32(0x11c, old_tbl);
    const uint16 ref = InsertNewDriverUnit(0xCAFEBABEu);
    assert(ref == (uint16)~48);
    const uint32 new_tbl = ReadMacInt32(0x11c);
    assert(new_tbl != old_tbl);
    assert(ReadMacInt32(new_tbl + 4u * 48u) == 0xCAFEBABEu);
    assert(ReadMacInt32(old_tbl + 4u * 48u) == 0u);

    // 2. CDROMStatus('boot') with invalid vref (info == drives.end()) must write 0 without UB/OOB.
    const uint32 pb = 0x2000u;
    WriteMacInt16(pb + ioVRefNum, 99);
    WriteMacInt16(pb + csCode, 43);
    WriteMacInt32(pb + csParam, FOURCC('b','o','o','t'));
    WriteMacInt16(pb + csParam + 6, 0x1234);
    assert(CDROMStatus(pb, 0) == noErr);
    assert(ReadMacInt16(pb + csParam + 4) == 0 && ReadMacInt16(pb + csParam + 6) == 0);

    // 3. CDROMStatus(6) with null/unmapped adr -> paramErr.
    WriteMacInt16(pb + ioVRefNum, 1);
    WriteMacInt16(pb + csCode, 6);
    WriteMacInt16(pb + csParam, 1);
    WriteMacInt32(pb + csParam + 2, 0);
    assert(CDROMStatus(pb, 0) == paramErr);
    WriteMacInt32(pb + csParam + 2, RAMSize);
    assert(CDROMStatus(pb, 0) == paramErr);
    WriteMacInt32(pb + csParam + 2, 0x3000u);
    assert(CDROMStatus(pb, 0) == noErr);
    assert(ReadMacInt32(0x3000u) == 1024u);

    std::printf("CDROM-HARDENING-OK\n");
    return 0;
}
'''


class EngineBoundaryHardening2Test(unittest.TestCase):
    def test_video_boundary_hardening_asan(self):
        video_cpp = (ROOT / 'src/video.cpp').read_text(encoding='latin-1')
        set_imports = extract_brace_fn(video_cpp, 'bool VideoSetDriverImports(')
        vc = function_body(video_cpp, 'VideoControl')
        set_entries_case = 'case cscSetEntries:' + case_body(vc, 'cscSetEntries')
        src = (VIDEO_HARDENING_DRIVER
               .replace('/* VIDEO_SET_DRIVER_IMPORTS */', set_imports)
               .replace('/* VIDEO_SET_ENTRIES_CASE */', set_entries_case))
        res = run_asan_cpp(src, extra_flags=('-DSHEEPSHAVER',))
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn('VIDEO-HARDENING-OK', res.stdout)

        # Negative control: restoring old count > 256 must fail our test.
        mut_src = src.replace('count > 255', 'count > 256', 1)
        self.assertNotEqual(mut_src, src)
        mut_res = run_asan_cpp(mut_src, extra_flags=('-DSHEEPSHAVER',))
        self.assertNotEqual(mut_res.returncode, 0, 'count > 256 mutant SURVIVED')

        # Source checks for VideoControl/VideoStatus pb guard and VideoDoDriverIO wrap guard.
        clean = strip_comments(video_cpp)
        for fn in ('VideoControl', 'VideoStatus'):
            body = function_body(clean, fn)
            g = body.find('hle_guest_fields_ok_access(NS_HLE_SITE(VIDEO_PB), pb, csParam + 4, VMGB_ACCESS_READ)')
            first = body.find('ReadMacInt16(pb + csCode)')
            self.assertGreater(g, 0, f'{fn} missing VIDEO_PB guard')
            self.assertLess(g, first, f'{fn} reads pb+csCode before VIDEO_PB guard')
        dio = function_body(clean, 'VideoDoDriverIO')
        self.assertIn('commandContents > UINT32_MAX - 18u', dio)
        self.assertIn('hle_guest_fields_ok_access(NS_HLE_SITE(VIDEO_DRIVER_INIT)', dio)

    def test_serial_boundary_hardening_asan(self):
        serial_cpp = (ROOT / 'src/serial.cpp').read_text(encoding='latin-1')
        serial_unix = (ROOT / 'src/Unix/serial_unix.cpp').read_text(encoding='latin-1')
        funcs = ''.join([
            extract_brace_fn(serial_cpp, 'static bool is_dt_active('),
            extract_brace_fn(serial_cpp, 'static bool dequeue_dt('),
            extract_brace_fn(serial_cpp, 'static void cancel_queued_dt('),
            extract_brace_fn(serial_cpp, 'static SERDPort *serd_port_for_dce('),
            extract_brace_fn(serial_cpp, 'int16 SerialOpen('),
            extract_brace_fn(serial_cpp, 'int16 SerialPrimeIn('),
            extract_brace_fn(serial_cpp, 'int16 SerialPrimeOut('),
            extract_brace_fn(serial_cpp, 'int16 SerialControl('),
            extract_brace_fn(serial_cpp, 'int16 SerialStatus('),
            extract_brace_fn(serial_cpp, 'int16 SerialClose('),
            extract_brace_fn(serial_unix, 'static bool serial_guest_ram_span_ok('),
            extract_brace_fn(serial_unix, 'static uint8 *serial_resolve_guest_buf('),
        ])
        res = run_asan_cpp(SERIAL_HARDENING_DRIVER.replace('/* SERIAL_FUNCS */', funcs),
                           extra_flags=('-DSHEEPSHAVER',))
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn('SERIAL-HARDENING-OK', res.stdout)

        # Source checks: zero-init + ioctl < 0 checks and no off-thread Mac2HostAddr.
        clean_unix = strip_comments(serial_unix)
        self.assertIn('int num = 0;', clean_unix)
        self.assertIn('if (ioctl(fd, FIONREAD, &num) < 0)', clean_unix)
        self.assertIn('unsigned int status = 0;', clean_unix)
        self.assertIn('if (ioctl(fd, TIOCMGET, &status) < 0)', clean_unix)
        for fn in ('void *XSERDPort::input_func(', 'void *XSERDPort::output_func('):
            self.assertNotIn('Mac2HostAddr(', extract_brace_fn(clean_unix, fn))

    def test_ether_boundary_hardening_asan(self):
        ether_cpp = (ROOT / 'src/ether.cpp').read_text(encoding='latin-1')
        add_rem = (
            extract_brace_fn(ether_cpp, 'bool AddMulticast(')
            + extract_brace_fn(ether_cpp, 'void RemoveMulticast(')
            + extract_brace_fn(ether_cpp, 'uint8 *IsMulticastRegistered(')
        )
        dlpi_funcs = (
            extract_brace_fn(ether_cpp, 'static bool dlpi_span_ok(')
            + extract_brace_fn(ether_cpp, 'static void DLPI_enable_multi(')
            + extract_brace_fn(ether_cpp, 'static void DLPI_disable_multi(')
        )
        src = (ETHER_HARDENING_DRIVER
               .replace('/* ADD_REMOVE_MULTI */', add_rem)
               .replace('/* ETHER_DLPI_FUNCS */', dlpi_funcs))
        res = run_asan_cpp(src, extra_flags=('-DSHEEPSHAVER',))
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn('ETHER-HARDENING-OK', res.stdout)

        # Negative control: reintroducing interior-pointer Mac_sysfree must abort.
        mut = src.replace(
            'the_stream->RemoveMulticast(addr);',
            'the_stream->RemoveMulticast(addr);\n\tMac_sysfree(Host2MacAddr(addr));',
            1,
        )
        self.assertNotEqual(mut, src)
        mut_res = run_asan_cpp(mut, extra_flags=('-DSHEEPSHAVER',))
        self.assertNotEqual(mut_res.returncode, 0, 'interior-pointer Mac_sysfree mutant SURVIVED')

        # Source contracts: sheepshaver_glue.cpp, ether.cpp, ether_unix.cpp.
        glue = (ROOT / 'src/kpx_cpu/sheepshaver_glue.cpp').read_text(encoding='latin-1')
        for op in ('NATIVE_ETHER_OPEN', 'NATIVE_ETHER_CLOSE', 'NATIVE_ETHER_WPUT', 'NATIVE_ETHER_RSRV'):
            arm = case_body(glue, op)
            self.assertIn('#if defined(USE_ETHER_FULL_DRIVER) || SIZEOF_VOID_P != 4', arm)
            self.assertIn('gpr(3) = MAC_ENXIO;', arm)
        self.assertIn('InitStreamModule(', case_body(glue, 'NATIVE_ETHER_INIT'))
        self.assertIn('TerminateStreamModule();', case_body(glue, 'NATIVE_ETHER_TERM'))

        ioctl_fn = extract_brace_fn(strip_comments(ether_cpp), 'static void ether_ioctl(')
        self.assertIn('sizeof(struct iocblk)', ioctl_fn)
        self.assertIn('if (info_mp == NULL)', ioctl_fn)

        ether_unix = strip_comments((ROOT / 'src/Unix/ether_unix.cpp').read_text(encoding='latin-1'))
        for fn in ('void AO_get_ethernet_address(', 'void AO_enable_multicast(', 'void AO_disable_multicast('):
            body = extract_brace_fn(ether_unix, fn)
            self.assertIn('ether_guest_span(', body)
            self.assertNotIn('Mac2HostAddr(', body)

    def test_rpc_volume_list_overflow_asan(self):
        import json
        rpc_cpp = (ROOT / 'src/Unix/rpc_server.cpp').read_text(encoding='latin-1')
        escape_fn = extract_brace_fn(rpc_cpp, 'static std::string ns_json_escape_str(')
        struct_start = rpc_cpp.index('struct RpcVolumeListEntry {')
        struct_end = rpc_cpp.index('};', struct_start) + 2
        fmt_fn = extract_brace_fn(rpc_cpp, 'static std::string ns_rpc_format_volume_list_json(')
        funcs = escape_fn + '\n' + rpc_cpp[struct_start:struct_end] + '\n' + fmt_fn
        res = run_asan_cpp(RPC_VOL_LIST_DRIVER.replace('/* RPC_JSON_FUNCS */', funcs))
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        parsed = json.loads(res.stdout)
        self.assertTrue(parsed['ok'])
        self.assertEqual(parsed['count'], 40)
        self.assertEqual(len(parsed['volumes']), 40)
        self.assertIn('quote"slash\\ctrl\n39', parsed['volumes'][39]['path'])

    def test_cdrom_audio_clip_video_scrap_hardening(self):
        cdrom_cpp = (ROOT / 'src/cdrom.cpp').read_text(encoding='latin-1')
        cd_funcs = (
            extract_brace_fn(cdrom_cpp, 'uint16 InsertNewDriverUnit(')
            + extract_brace_fn(cdrom_cpp, 'int16 CDROMStatus(')
        )
        res = run_asan_cpp(CDROM_HARDENING_DRIVER.replace('/* CDROM_FUNCS */', cd_funcs),
                           extra_flags=('-DSHEEPSHAVER',))
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn('CDROM-HARDENING-OK', res.stdout)

        # CDROMControl(100) cases 3 & 4 guards
        clean_cd = strip_comments(cdrom_cpp)
        self.assertEqual(clean_cd.count('NS_HLE_SITE(CDROM_TOC_BUF)'), 2)
        self.assertIn('NS_HLE_SITE(CDROM_STATUS_BUF)', clean_cd)

        # Audio SDL3 caps
        audio_sdl = strip_comments((ROOT / 'src/SDL/audio_sdl3.cpp').read_text(encoding='latin-1'))
        for fn in ('bool audio_enqueue_native_buffer(', 'static SDL3InterruptBlock prepare_interrupt_audio_block('):
            body = extract_brace_fn(audio_sdl, fn)
            self.assertIn('kMaxAudioChannels = 8u', body)
            self.assertIn('kMaxAudioBlockBytes = 4u * 1024u * 1024u', body)
            self.assertIn('kMinAudioRateHz = 4000u', body)
            self.assertIn('kMaxAudioRateHz = 96000u', body)

        # emul_op.cpp OP_PUT_SCRAP 64 MiB cap
        emul_op = strip_comments((ROOT / 'src/emul_op.cpp').read_text(encoding='latin-1'))
        put_scrap = case_body(emul_op, 'OP_PUT_SCRAP')
        self.assertIn('kMaxScrapPutBytes = 64 * 1024 * 1024', put_scrap)
        self.assertIn('if (scrap_len > kMaxScrapPutBytes)', put_scrap)

        # video_sdl3.cpp palette/gamma zero-init + modulo indexing
        vsdl = strip_comments((ROOT / 'src/SDL/video_sdl3.cpp').read_text(encoding='latin-1'))
        self.assertIn('uint8 pal[256 * 3] = {};', vsdl)
        self.assertIn('uint8 gamma[256 * 3] = {};', vsdl)
        sp = extract_brace_fn(vsdl, 'void SDL_monitor_desc::set_palette(')
        self.assertIn('i % num_in', sp)
        self.assertNotIn('i & (num_in-1)', sp)

        # clip_macosx64.mm: no stack VLAs, DisposeUnicodeToTextRunInfo called, no unsigned - 1 underflow
        clip_mm = strip_comments((ROOT / 'src/MacOSX/clip_macosx64.mm').read_text(encoding='latin-1'))
        conv = extract_brace_fn(clip_mm, 'static NSData *ConvertToMacTextEncoding(')
        self.assertIn('std::vector<unichar> chars(length);', conv)
        self.assertIn('std::vector<uint8_t> buf(bufLen);', conv)
        self.assertIn('std::vector<ScriptCodeRun> scriptRuns(scriptRunCount);', conv)
        self.assertIn('std::vector<ByteOffset> inOffsets(inOffsetCount);', conv)
        self.assertIn('std::vector<ByteOffset> offsets(inOffsetCount);', conv)
        self.assertIn('DisposeUnicodeToTextRunInfo(&info);', conv)
        self.assertIn('if (length == 0)', conv)
        self.assertNotIn('offsetCount - 1', conv)
        self.assertNotIn('scriptRunCount - 1', conv)

        # extfs.cpp: fs_open, fs_rename, fs_cat_move do not carry FSItem* across Execute68k
        extfs_cpp = strip_comments((SHARED / 'extfs.cpp').read_text(encoding='latin-1'))
        for fn in ('static int16 fs_open(', 'static int16 fs_rename(', 'static int16 fs_cat_move('):
            body = extract_brace_fn(extfs_cpp, fn)
            self.assertIn('fs_item = NULL;', body, f'{fn} must clear fs_item before Execute68k')
            self.assertIn('find_fsitem_by_id(', body, f'{fn} must re-resolve via find_fsitem_by_id')

    def test_extfs_uaf_across_execute68k_asan(self):
        extfs_cpp = (SHARED / 'extfs.cpp').read_text(encoding='latin-1')
        funcs = ''.join([
            extract_brace_fn(extfs_cpp, 'static void cstr2pstr('),
            extract_brace_fn(extfs_cpp, 'static void strn2cstr('),
            extract_brace_fn(extfs_cpp, 'static int16 fs_open('),
            extract_brace_fn(extfs_cpp, 'static int16 fs_rename('),
            extract_brace_fn(extfs_cpp, 'static int16 fs_cat_move('),
        ])
        driver = r'''
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>

using uint8 = uint8_t;
using uint16 = uint16_t;
using int16 = int16_t;
using uint32 = uint32_t;
using int32 = int32_t;
using uint64 = uint64_t;

enum {
    MAX_PATH_LENGTH = 1024, ROOT_ID = 2, AL_BLK_SIZE = 512, CLUMP_SIZE = 4096,
    noErr = 0, ioErr = -36, bdNamErr = -37, tmfoErr = -42, fnfErr = -43,
    wPrErr = -44, fBsyErr = -47, dupFNErr = -48, paramErr = -50,
    permErr = -54, dirNFErr = -120, badMovErr = -122,
    ioVRefNum = 22, ioNamePtr = 18, ioRefNum = 24, ioPermssn = 27, ioMisc = 28,
    ioDirID = 48, ioNewName = 28, ioNewDirID = 36,
    fsCurPerm = 0, fsRdPerm = 1, fsWrPerm = 2, fsRdWrPerm = 3, fsRdWrShPerm = 4,
    fcbFlNm = 0, fcbFlags = 4, fcbEOF = 12, fcbPLen = 16, fcbCrPs = 20,
    fcbVPtr = 24, fcbClmpSize = 28, fcbFType = 50, fcbCatPos = 54,
    fcbDirID = 58, fcbCName = 62, EXTFS_FCB_EXTENT = 94,
    fcbWriteMask = 1, fcbResourceMask = 2, fcbFileLockedMask = 4, fdType = 0,
    fsAllocateFCB = 10, fsReleaseFCB = 20, fsReturn = 0x100, fsPB = 0x200,
    VMGB_ACCESS_READ = 1, VMGB_ACCESS_WRITE = 2
};
#define EXTFS_SITE(x) 0
#define D(x) do {} while (0)

static uint8 g_ram[0x10000];
static uint32 fs_data = 0x4000u;
static bool g_virtual_root_mode = false;
static uint8 ReadMacInt8(uint32 a) { return g_ram[a]; }
static uint16 ReadMacInt16(uint32 a) { return (uint16(g_ram[a]) << 8) | g_ram[a + 1]; }
static uint32 ReadMacInt32(uint32 a) { return (uint32(ReadMacInt16(a)) << 16) | ReadMacInt16(a + 2); }
static void WriteMacInt8(uint32 a, uint8 v) { g_ram[a] = v; }
static void WriteMacInt16(uint32 a, uint16 v) { g_ram[a] = uint8(v >> 8); g_ram[a + 1] = uint8(v); }
static void WriteMacInt32(uint32 a, uint32 v) { WriteMacInt16(a, uint16(v >> 16)); WriteMacInt16(a + 2, uint16(v)); }
static bool extfs_fields_ok(int, uint32 a, uint32 n, int) { return (uint64)a + n <= sizeof(g_ram); }
static bool extfs_read_bytes(int, uint32 a, uint8 *dst, uint32 n) {
    if ((uint64)a + n > sizeof(g_ram)) return false;
    std::memcpy(dst, g_ram + a, n);
    return true;
}
static bool extfs_copy_pb_to_scratch(uint32 pb) {
    std::memcpy(g_ram + fs_data + fsPB, g_ram + pb, 64);
    return true;
}

struct FSItem {
    uint32 id = 0;
    uint32 parent_id = 0;
    FSItem *parent = nullptr;
    char *name = nullptr;
    char guest_name[32] = {};
    const char *mount_root_path = nullptr;
    ~FSItem() { delete[] name; }
};

static std::string g_root_dir;
static std::unordered_map<uint32, FSItem *> g_items;
static std::unordered_map<uint32, uint32> g_open_fcb_mount;
static std::unordered_map<uint32, int32> g_mount_open_handles;
static uint32 g_kill_cnid_on_exec = 0;
static int g_get_item_calls = 0;

static FSItem *make_item(uint32 id, uint32 pid, FSItem *parent, const char *nm) {
    FSItem *it = new FSItem();
    it->id = id;
    it->parent_id = pid;
    it->parent = parent;
    it->name = new char[std::strlen(nm) + 1];
    std::strcpy(it->name, nm);
    std::snprintf(it->guest_name, sizeof(it->guest_name), "%s", nm);
    g_items[id] = it;
    return it;
}
static void retire_fsitem(FSItem *it) {
    if (!it) return;
    g_items.erase(it->id);
    delete it;
}
static FSItem *find_fsitem_by_id(uint32 id) {
    auto i = g_items.find(id);
    return i == g_items.end() ? nullptr : i->second;
}
static FSItem *find_fsitem_guest(const char *, FSItem *, bool) { return nullptr; }
static FSItem *extfs_item_mount_root(FSItem *) { return g_items.count(ROOT_ID) ? g_items[ROOT_ID] : nullptr; }
static bool extfs_item_is_read_only(FSItem *) { return false; }
static bool extfs_raw_mac_component_ok(const char *, size_t) { return true; }
static bool extfs_host_component_ok(const char *s) { return s && s[0] != 0; }
static bool extfs_guest_component_ok(const char *s) { return s && s[0] != 0; }
static const char *macroman_to_host_encoding(const char *s) { return s; }
static const char *host_encoding_to_macroman(const char *s) { return s; }
static void extfs_unique_guest_name(const char *, const char *raw, FSItem *, char out[32]) {
    std::snprintf(out, 32, "%s", raw);
}
static void extfs_index_detach_parent(FSItem *) {}
static void extfs_index_attach_parent(FSItem *) {}
static void extfs_dir_invalidate(FSItem *) {}
static int16 errno2oserr(void) { return ioErr; }
static bool extfs_size_oversized(off_t) { return false; }
static uint32 extfs_size_to_mac(off_t s) { return (uint32)s; }
static int open_rfork_at(int, const char *, int) { return -1; }
static uint32 extfs_handle_alloc(int fd, uint32, bool) { if (fd >= 0) close(fd); return 77u; }
static void get_finfo_at(int, const char *, uint32, uint32, bool) {}
static void ss_extfs_note_handle_open(void) {}
static bool extfs_rename_at(int, const char *, int, const char *) { return true; }
static void save_trace_field(const char *, int64_t, int64_t = 0) {}

static int extfs_open_strict_parent_anchored(FSItem *it, char *leaf, size_t cap) {
    std::snprintf(leaf, cap, "%s", it->name);
    return open(g_root_dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
}
static int extfs_open_dir_anchored(FSItem *) {
    return open(g_root_dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
}

struct M68kRegisters { uint32 d[8]; uint32 a[8]; };
static void Execute68k(uint32 pc, M68kRegisters *r) {
    if (g_kill_cnid_on_exec != 0) {
        FSItem *victim = find_fsitem_by_id(g_kill_cnid_on_exec);
        g_kill_cnid_on_exec = 0;
        retire_fsitem(victim); // heap-free victim mid-Execute68k!
    }
    if (pc == fs_data + fsAllocateFCB) {
        WriteMacInt16(r->a[0], 2);
        WriteMacInt32(r->a[1], 0x8000u);
        r->d[0] = 0;
    }
}

static FSItem *g_next_items[4] = {};
static int16 get_item_and_path(uint32, uint32, FSItem *&out, bool, bool) {
    int idx = g_get_item_calls++;
    if (idx == 1 && g_kill_cnid_on_exec != 0) {
        // Simulate reentrant Execute68k inside second get_item_and_path freeing src FSItem!
        M68kRegisters dummy = {};
        Execute68k(0, &dummy);
    }
    out = g_next_items[idx];
    return out ? noErr : fnfErr;
}

/* EXTFS_FUNCS */

int main(int argc, char **argv) {
    assert(argc == 2);
    g_root_dir = argv[1];
    std::string fpath = g_root_dir + "/victim.txt";
    FILE *f = std::fopen(fpath.c_str(), "wb");
    assert(f);
    std::fputs("hello", f);
    std::fclose(f);

    FSItem *root = make_item(ROOT_ID, 1, nullptr, "");
    FSItem *dst_dir = make_item(10, ROOT_ID, root, "sub");

    // 1. fs_open: victim freed during Execute68k(fsAllocateFCB) -> ZERO ASan UAF!
    {
        FSItem *v = make_item(100, ROOT_ID, root, "victim.txt");
        g_get_item_calls = 0;
        g_next_items[0] = v;
        g_kill_cnid_on_exec = 100;
        const uint32 pb = 0x1000u;
        WriteMacInt8(pb + ioPermssn, fsRdPerm);
        assert(fs_open(pb, ROOT_ID, 0x7000u, false) == noErr);
        assert(ReadMacInt32(0x8000u + fcbFlNm) == 100u);
        assert(ReadMacInt32(0x8000u + fcbDirID) == ROOT_ID);
    }

    // 2. fs_rename: victim freed during 2nd get_item_and_path Execute68k -> fnfErr, ZERO UAF!
    {
        FSItem *v = make_item(101, ROOT_ID, root, "victim.txt");
        FSItem *dst = make_item(102, ROOT_ID, root, "renamed.txt");
        g_get_item_calls = 0;
        g_next_items[0] = v;
        g_next_items[1] = dst;
        g_kill_cnid_on_exec = 101;
        const uint32 pb = 0x1000u, namep = 0x1200u;
        g_ram[namep] = 11;
        std::memcpy(g_ram + namep + 1, "renamed.txt", 11);
        WriteMacInt32(pb + ioMisc, namep);
        assert(fs_rename(pb, ROOT_ID) == fnfErr);
    }

    // 3. fs_cat_move: victim freed during 2nd get_item_and_path Execute68k -> fnfErr, ZERO UAF!
    {
        FSItem *v = make_item(103, ROOT_ID, root, "victim.txt");
        g_get_item_calls = 0;
        g_next_items[0] = v;
        g_next_items[1] = dst_dir;
        g_kill_cnid_on_exec = 103;
        const uint32 pb = 0x1000u;
        WriteMacInt32(pb + ioDirID, ROOT_ID);
        WriteMacInt32(pb + ioNewDirID, 10);
        assert(fs_cat_move(pb) == fnfErr);
    }

    retire_fsitem(dst_dir);
    retire_fsitem(root);
    std::printf("EXTFS-UAF-SAFE-OK\n");
    return 0;
}
'''
        cxx = compiler()
        with tempfile.TemporaryDirectory() as d:
            w = Path(d)
            data_dir = w / 'root'
            data_dir.mkdir()
            (w / 'drv.cpp').write_text(driver.replace('/* EXTFS_FUNCS */', funcs), encoding='utf-8')
            cc = subprocess.run(
                [cxx, '-std=c++17', '-O1', '-g', '-fno-omit-frame-pointer',
                 '-fsanitize=address,undefined', '-Wall', '-Wextra',
                 '-Wno-unused-parameter', '-Wno-unused-function',
                 str(w / 'drv.cpp'), '-o', str(w / 'drv')],
                capture_output=True, text=True, timeout=120,
            )
            self.assertEqual(cc.returncode, 0, cc.stderr)
            res = subprocess.run([str(w / 'drv'), str(data_dir)], capture_output=True, text=True, timeout=30)
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            self.assertIn('EXTFS-UAF-SAFE-OK', res.stdout)


if __name__ == '__main__':
    unittest.main()
