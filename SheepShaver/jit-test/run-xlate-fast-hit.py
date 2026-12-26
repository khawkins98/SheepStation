#!/usr/bin/env python3
"""#3174 WP6: the translated-access fast hit path (NS_JIT_XLATE_FAST_HIT). Asset-free, no boot.

1. Source pins for what the fixture cannot drive: every writer of the JIT data-TLB mirror goes
   through ns_xlate_jit_tlb_put (tag and ftag from one (ea, msr)), the only other write is the
   whole-table clear, and the default is one constant.
2. The private NS_TEST_JIT_XLATE_FAST_HIT fixture: 52 access forms (seven of them compare/access/
   branch blocks, so CR0 and the branch outcome are checked across a hit and a miss) (every integer width, update,
   indexed, r0-as-zero, base-equals-destination, byte-reversed, FP, multiple, vector, dcbz and
   reservation forms) through hit, fill-then-hit, DR=0, aperture, both privilege flips, another
   page in the slot, a slot whose fast tag disagrees, a stale entry after each of seven flush
   routes, page straddle, misalignment, read-only store and a store onto the running block's page.
   Each case runs with the fast path and with the overlay it replaces and must give the same
   registers and memory, and the expected miss/fill/slow-exit counts in both arms.
3. Mutation controls: the fast path rebuilt without each of its checks must turn the fixture red
   (a FAIL line in the named case, or the process dying inside it: a wild host access).  The
   flag-clobbering mutant is asserted GREEN as a tripwire (no guest flags live across an access
   today), and the absolute table-address fallback must pass the whole fixture.
4. The switch: unset arms the fast path (default), NS_JIT_XLATE_FAST_HIT=0 arms the overlay.
No guest, ROM or media; says nothing about speed.
"""
import argparse, os, re, subprocess, tempfile
from pathlib import Path

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--binary', type=Path, required=True)
p.add_argument('--output', type=Path)
p.add_argument('--wp3-arena-census', action='store_true',
               help='also exercise the tripwire-only arena observer on hit and miss paths')
a = p.parse_args()
binary = a.binary.resolve()
here = Path(__file__).resolve().parent
out = a.output or Path(tempfile.mkdtemp(prefix='xlate-fast-hit-'))
out.mkdir(parents=True, exist_ok=True)
prefs = out / 'private.prefs'
prefs.write_text('nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n')
home = out / 'home'
home.mkdir(exist_ok=True)
clean = {k: v for k, v in os.environ.items() if not k.startswith('NS_')}
clean.update(HOME=str(home), NS_USE_JIT='0', NS_TEST_DUMP='1')
FIXTURE = {'NS_TEST_HEX': '60000000', 'NS_TEST_JIT': '1', 'NS_TEST_JIT_XLATE_FAST_HIT': '1'}


def strip_comments(text):
    text = re.sub(r'/\*.*?\*/', '', text, flags=re.S)
    return re.sub(r'//[^\n]*', '', text)


src = here.parent / 'src'
exe = strip_comments((src / 'kpx_cpu/src/cpu/ppc/ppc-execute.cpp').read_text())
hdr = strip_comments((src / 'include/guest_xlate.h').read_text())
jit = strip_comments('\n'.join(
    p.read_text() for p in sorted((src / 'kpx_cpu/src/cpu/jit/aarch64').glob('ppc-jit*.[ch]*'))
    if p.name != 'ppc-jit-fixtures.cpp'
))

# 1. source pins
# (a) the writer: tag and ftag written together, from the same ea and msr, into the slot ea indexes.
put = re.search(r'static inline void ns_xlate_jit_tlb_put\(unsigned table, uint32_t ea, uint32_t msr, '
                r'uint64_t base\)\s*\{(.*?)\n\}', hdr, re.S)
assert put, 'ns_xlate_jit_tlb_put missing'
body = put.group(1)
for needle in ('(ea >> 12) & (NS_XLATE_JIT_TLB_LD_ENTRIES - 1u)',
               '(ea >> 12) & (NS_XLATE_JIT_TLB_ST_ENTRIES - 1u)',
               'e->base = base;',
               'e->tag = (ea & 0xfffff000u)', 'e->ftag = ns_xlate_jit_ftag(ea, msr, base);'):
    assert needle in body, ('writer lost', needle)
ftag = re.search(r'static inline (?:\s*__attribute__\(\(always_inline\)\)\s*)?uint32_t ns_xlate_jit_ftag\(uint32_t ea, uint32_t msr, uint64_t base\)\s*\{\s*'
                 r'return \(ea & 0xfffff000u\) \| \(base \? 0xffeu : 0xdfeu\) \| \(\(msr >> 14\) & 1u\);\s*\}', hdr)
assert ftag, 'ftag encoding changed: the emitter comparator must change with it'
# (b) no other writer: every assignment to an entry field outside the helper, in any source file.
writers = []
for ext in ('*.cpp', '*.c'):
    for path in (src / 'kpx_cpu').rglob(ext):
        text = strip_comments(path.read_text(errors='replace'))
        for m in re.finditer(r'ns_xlate_jit_tlb(?:\s*\.\s*(?:ld|st)\s*\[[^\]]*\]|\s*\[[^\]]*\]\s*\[[^\]]*\])\s*\.\s*(tag|ftag|base)\s*=(?!=)', text):
            writers.append((path.name, m.group(0)))
        if 'memset(&ns_xlate_jit_tlb' in text or 'memset(ns_xlate_jit_tlb' in text:
            assert path.name in ('ppc-execute.cpp',), ('unexpected whole-table writer', path.name)
assert not writers, ('a mirror entry is written outside ns_xlate_jit_tlb_put', writers)
assert exe.count('ns_xlate_jit_tlb_put(') >= 3, 'ns_xlate_jit_miss no longer fills through the writer'
# (c) the single default and the latch
assert re.search(r'#define NS_XLATE_FAST_HIT_DEFAULT 1\b', jit), 'default constant moved or changed'
assert 'getenv("NS_JIT_XLATE_FAST_HIT")' in jit and jit.count('getenv("NS_JIT_XLATE_FAST_HIT")') == 1
# (d) both emitters share one refusal and one emission latch
m_eb = re.search(r'^void emit_shadow_base\(', jit, re.M)
assert m_eb, 'emit_shadow_base missing'
eb = jit[m_eb.start():]
eb = eb[:eb.index('\n}\n')]
assert re.search(r'const bool fast_hit = s_xl_jit_emit && !ns_xl_overlay_forced_slow\(ea_reg, width\) &&\s*'
                 r'ns_xl_fast_hit_enabled\(\);', eb), 'fast-hit admission changed'
print('xlate-fast-hit source pins: PASS (one writer, ftag encoding, single default, shared admission)')


def run(extra):
    try:
        q = subprocess.run([str(binary), '--config', str(prefs)], env={**clean, **FIXTURE, **extra},
                           capture_output=True, text=True, timeout=600)
        return q.returncode, q.stdout + q.stderr
    except subprocess.TimeoutExpired as e:
        o = (e.stdout or b'') + (e.stderr or b'')
        return 'timeout', o.decode(errors='replace') if isinstance(o, bytes) else o


def died_in(text):
    running = [l.split('case=', 1)[1] for l in text.splitlines() if 'SELFTEST] RUNNING case=' in l]
    done = {l.split('case=', 1)[1] for l in text.splitlines() if 'SELFTEST] DONE case=' in l}
    open_cases = [c for c in running if c not in done]
    return open_cases[-1] if open_cases else None


# 2. fixture, default switch value inside the fixture is set per arm; the process default is checked in 4
rc, text = run({})
(out / 'fixture.log').write_text(text)
assert died_in(text) is None, ('fixture died', died_in(text))
assert rc == 0, (rc, text[-3000:])
m = re.search(r'\[JIT-XLFH-SELFTEST\] cases=(\d+) pass=(\d+) fail=(\d+) mutant=-1', text)
assert m and m.group(1) == m.group(2) and m.group(3) == '0', (m and m.group(0), text[-3000:])
assert '[JIT-XLFH-SELFTEST] PASS\n' in text, ([l for l in text.splitlines() if 'FAIL' in l], text[-3000:])
for ro in (0, 1):
    assert f'case=segmented ro={ro} PASS' in text, (ro, out, text[-1500:])
assert "case=segmented-load-fault PASS" in text, (out, text[-1500:])
for iteration in (5, 6):
    assert f'case=segmented-poll iter={iteration} PASS' in text, (iteration, out, text[-1500:])
assert '[JIT-SIGNED-UPDATE]' not in text, (out, text[-1500:])
seg_rc, seg_text = run({'NS_JIT_SELF_LOOP_SEGMENTED': '0'})
(out / 'segmented-off.log').write_text(seg_text)
assert seg_rc == 0 and '[JIT-XLFH-SELFTEST] PASS\n' in seg_text, (out, seg_rc, [l for l in seg_text.splitlines() if 'FAIL' in l], seg_text[-3000:])
update_rc, update_text = run({'NS_JIT_SIGNED_UPDATE_DIRECT': '0'})
(out / 'signed-update-off.log').write_text(update_text)
assert '[JIT-SIGNED-UPDATE] direct=0' in update_text
for indexed in (0, 1):
    pattern = rf'case=update-fault indexed={indexed} PASS .* digest=([0-9a-f]{{16}})'
    baseline = re.findall(pattern, text)
    assert len(baseline) == 1 and baseline == re.findall(pattern, update_text), (indexed, out)
assert update_rc == 0 and '[JIT-XLFH-SELFTEST] PASS\n' in update_text, (out, update_rc, [l for l in update_text.splitlines() if 'FAIL' in l], update_text[-3000:])
if a.wp3_arena_census:
    wp3_rc, wp3_text = run({'NS_CONTRACT_TRIPWIRE': '1', 'NS_TEST_JIT_WP3_ARENA_CENSUS': '1'})
    (out / 'wp3-arena-fixture.log').write_text(wp3_text)
    wp3 = re.search(r'\[JIT-WP3-ARENA-SELFTEST\] checks=(\d+) failures=(\d+)', wp3_text)
    assert wp3_rc == 0 and wp3 and int(wp3.group(1)) >= 16 and wp3.group(2) == '0', (wp3_rc, wp3_text[-3000:])
    assert '[JIT-WP3-ARENA-BOUNDARY] checks=700 failures=0\n' in wp3_text, 'emitted boundary/flags/register controls failed'
    assert '[JIT-WP3-ARENA-DIFF] checks=16 failures=0\n' in wp3_text, 'observer on/off translated-path differential failed'
    assert '[JIT-WP3-CANONICAL] checks=14 failures=0 mutant=0\n' in wp3_text, 'canonical direct observer differential failed'
    assert '[JIT-XLFH-SELFTEST] PASS\n' in wp3_text, 'architectural fast/slow controls failed with observer armed'
    print(f'WP3 arena observer fixture: PASS ({wp3.group(1)} executed checks)')
    drop_rc, drop_text = run({'NS_CONTRACT_TRIPWIRE': '1', 'NS_TEST_JIT_WP3_ARENA_CENSUS': '1',
                              'NS_TEST_JIT_WP3_ARENA_DROP': '1'})
    (out / 'wp3-arena-drop.log').write_text(drop_text)
    drop = re.search(r'\[JIT-WP3-ARENA-BOUNDARY\] checks=700 failures=(\d+)', drop_text)
    assert drop_rc == 0 and drop and int(drop.group(1)) > 0 and '[JIT-XLFH-SELFTEST] FAIL\n' in drop_text, 'missing-observer mutant escaped or crashed'
    print('WP3 arena missing-observer negative control: PASS')
    rc, text = run({'NS_CONTRACT_TRIPWIRE': '1', 'NS_TEST_JIT_WP3_ARENA_CENSUS': '1',
                    'NS_TEST_JIT_WP3_CANONICAL_DROP': '1'})
    (out / 'wp3-canonical-drop.log').write_text(text)
    assert rc == 0 and '[JIT-WP3-CANONICAL] checks=14 failures=14 mutant=1\n' in text and \
        '[JIT-XLFH-SELFTEST] FAIL\n' in text, 'canonical missing-observer mutant escaped or crashed'
    print('WP3 canonical missing-observer negative control: PASS')
FORMS = ('lbz lhz lha lwz lwz-d lbzu lhzu lhau lwzu lwzx lwzx-rD=rA lwzx-r0 lwzux lbzx lhzx lhax lhbrx '
         'lwbrx lfs lfd lfdu lfdx lmw lvx lwarx stb sth stw stbu sthu stwu stwu-rS=rA stwx stwx-r0 stwux '
         'sthbrx stwbrx stfs stfd stfdu stfdx stmw stvx dcbz stwcx. cmp+lwz+beq-taken cmp+lwz+beq-not '
         'cmp+lbz+beq-taken cmp+lfd+beq-not cmp+stw+beq-taken cmp+stw+beq-not cmp+sth+beq-not').split()
CC_FORMS = [f for f in FORMS if f.startswith('cmp+')]
for f in FORMS:
    for c in ('hit', 'fill', 'dr0', 'aperture', 'pr-0to1', 'pr-1to0', 'other-page', 'tag-only',
              'stale-mtsr', 'stale-mtsdr1', 'stale-bat', 'stale-host-bat', 'stale-tlbie', 'stale-tlbia',
              'stale-mmio-registry', 'stale-edp-route', 'stale-edp-keep'):
        assert f'[JIT-XLFH-SELFTEST] case={f}/{c} PASS' in text, (f, c)
for f in ('lhz', 'lwz', 'lwzx', 'lwbrx', 'lfd', 'sth', 'stw', 'stwbrx', 'stfd', 'stwu'):
    for c in ('straddle', 'unaligned'):
        assert f'[JIT-XLFH-SELFTEST] case={f}/{c} PASS' in text, (f, c)
# live guest flags across the access: both branch outcomes, hit and miss-then-fill, straddle (slow exit)
for f in CC_FORMS:
    for c in ('hit', 'fill', 'dr0', 'aperture', 'straddle', 'unaligned'):
        if c in ('straddle', 'unaligned') and f.startswith('cmp+lbz'):
            continue
        assert f'[JIT-XLFH-SELFTEST] case={f}/{c} PASS' in text, (f, c)
for f in ('stb', 'stw', 'stfd', 'stmw', 'stvx', 'dcbz', 'stwcx.'):
    for c in ('readonly', 'code-page'):
        assert f'[JIT-XLFH-SELFTEST] case={f}/{c} PASS' in text, (f, c)
fh = re.search(r'\[JIT-XLFH-SELFTEST\] sites fast=(\d+) adrp=(\d+) abs_table=(\d+) '
               r'bytes_per_site=([\d.]+) overlay=(\d+) overlay_bytes_per_site=([\d.]+)', text)
assert fh and int(fh.group(1)) > 0 and int(fh.group(5)) > 0, 'site summary missing'
# every fast site reached its table through ADRP; the absolute fallback is exercised in section 3b
assert fh.group(2) == fh.group(1) and fh.group(3) == '0', ('table addressing', fh.groups())
print(f'xlate-fast-hit fixture: PASS ({m.group(1)} cases, {len(FORMS)} forms; fast sites {fh.group(1)} '
      f'adrp={fh.group(2)} abs={fh.group(3)} bytes/site {fh.group(4)} vs overlay {fh.group(6)})')

# 3. mutation controls: (mutant, a case that must be red)
MUTANTS = (('dr', 'dr0'), ('straddle', 'straddle'), ('pr', 'pr-1to0'), ('tag', 'other-page'),
           ('aperture', 'aperture'), ('table', 'readonly'))
for name, case in MUTANTS:
    rc, text = run({'NS_TEST_JIT_XLATE_FAST_HIT_MUTANT': name})
    (out / f'mutant-{name}.log').write_text(text)
    assert f'[JIT-XLFH-SELFTEST] mutant={name} ' in text, (name, text[-2000:])
    red = [l for l in text.splitlines() if l.startswith('[JIT-XLFH-SELFTEST] FAIL case=') and f'/{case} ' in l]
    dead = died_in(text)
    assert red or (dead and f'/{case} ' in dead + ' '), (name, case, rc, dead, text[-2000:])
    how = f'{len(red)} FAIL lines in */{case}' if red else f'process died in {dead}'
    print(f'xlate-fast-hit mutant {name}: RED as required ({how})')

# 3a. the flags mutant: a hit path whose tag compare is a flag-setting CMP + B.NE.  It is expected
#     GREEN today, and that is asserted as a tripwire, not a control: this JIT holds no guest flag in
#     host NZCV across a data access (lazy CR0 is disabled, ppc-jit.cpp lazy_update_cr0 is eager;
#     stwcx. converts its compare with CSET before its store), so the compare/access/branch cases
#     read CR0 from the register file whatever the hit path does to NZCV.  If this turns red, guest
#     flags have become live across accesses; the fast path then still preserves them (it writes no
#     flags), but this mutant must become a required-red control in the cmp+* cases.
rc, text = run({'NS_TEST_JIT_XLATE_FAST_HIT_MUTANT': 'flags'})
(out / 'mutant-flags.log').write_text(text)
m = re.search(r'\[JIT-XLFH-SELFTEST\] cases=(\d+) pass=(\d+) fail=(\d+) mutant=\d+', text)
assert '[JIT-XLFH-SELFTEST] mutant=flags ' in text and rc == 0 and m and m.group(3) == '0', \
    ('flags mutant went red: guest flags are now live across a data access; make it a required-red control',
     m and m.group(0), [l for l in text.splitlines() if 'SELFTEST] FAIL case=' in l][:5])
print(f'xlate-fast-hit mutant flags: GREEN as expected today ({m.group(1)} cases; no guest flags live '
      f'in NZCV across an access)')

# 3b. the absolute table-address fallback (not a mutant: the same fixture must pass with it forced)
rc, text = run({'NS_TEST_JIT_XLATE_FAST_HIT_MUTANT': 'abs'})
(out / 'force-abs.log').write_text(text)
m = re.search(r'\[JIT-XLFH-SELFTEST\] cases=(\d+) pass=(\d+) fail=(\d+) mutant=\d+', text)
assert rc == 0 and m and m.group(1) == m.group(2) and m.group(3) == '0', (rc, m and m.group(0), text[-2000:])
fa = re.search(r'\[JIT-XLFH-SELFTEST\] sites fast=(\d+) adrp=(\d+) abs_table=(\d+)', text)
assert fa and int(fa.group(3)) > 0 and int(fa.group(2)) + int(fa.group(3)) == int(fa.group(1)), fa and fa.groups()
print(f'xlate-fast-hit absolute table fallback: PASS ({m.group(1)} cases, abs_table={fa.group(3)} adrp={fa.group(2)})')

# 4. the switch as production resolves it: unset = fast path, 0 = overlay, anything else = fast path
for env, want in (({}, '1'), ({'NS_JIT_XLATE_FAST_HIT': '0'}, '0'), ({'NS_JIT_XLATE_FAST_HIT': '1'}, '1')):
    q = subprocess.run([str(binary), '--config', str(prefs)],
                       env={**clean, 'NS_TEST_HEX': '60000000', 'NS_TEST_JIT': '1',
                            'NS_TEST_JIT_XLATE_FAST_HIT': 'switch', **env},
                       capture_output=True, text=True, timeout=120)
    t = q.stdout + q.stderr
    src_word = 'env' if env else 'default'
    assert f'[XLATE] fast hit armed={want} (NS_JIT_XLATE_FAST_HIT, #3174 WP6; {src_word})' in t, (env, t[-2000:])
    assert f'[JIT-XLFH-SELFTEST] process switch={want}' in t and '[JIT-XLFH-SELFTEST] PASS' in t, (env, t[-2000:])
print('xlate-fast-hit switch: PASS (unset -> 1, NS_JIT_XLATE_FAST_HIT=0 -> overlay, =1 -> 1)')

# 5. #3174 compact DR=0 keep target (NS_JIT_DR0_KEEP_COMPACT, default on; =0 opts out)
for env, want in (({}, '1'), ({'NS_JIT_DR0_KEEP_COMPACT': '0'}, '0'), ({'NS_JIT_DR0_KEEP_COMPACT': '1'}, '1')):
    q = subprocess.run([str(binary), '--config', str(prefs)],
                       env={**clean, 'NS_TEST_HEX': '60000000', 'NS_TEST_JIT': '1',
                            'NS_TEST_JIT_XLATE_FAST_HIT': 'switch', **env},
                       capture_output=True, text=True, timeout=120)
    t = q.stdout + q.stderr
    src_word = 'env' if env else 'default'
    assert f'[DR0-KEEP-COMPACT] armed={want} (NS_JIT_DR0_KEEP_COMPACT, #3174; {src_word})' in t, (env, t[-2000:])
    assert f'dr0_keep={want}' in t and '[JIT-XLFH-SELFTEST] PASS' in t, (env, t[-2000:])
dr0_on = re.search(r'\[JIT-XLFH-SELFTEST\] dr0_keep armed=(\d+) sites=(\d+)', (out / 'fixture.log').read_text())
assert dr0_on and dr0_on.group(1) == '1' and int(dr0_on.group(2)) > 0, (dr0_on and dr0_on.groups())
rc_off, text_off = run({'NS_JIT_DR0_KEEP_COMPACT': '0'})
(out / 'dr0-keep-off.log').write_text(text_off)
m_off = re.search(r'\[JIT-XLFH-SELFTEST\] cases=(\d+) pass=(\d+) fail=(\d+) mutant=-1', text_off)
dr0_off = re.search(r'\[JIT-XLFH-SELFTEST\] dr0_keep armed=(\d+) sites=(\d+)', text_off)
assert rc_off == 0 and m_off and m_off.group(1) == m_off.group(2) and m_off.group(3) == '0', (rc_off, m_off and m_off.group(0))
assert dr0_off and dr0_off.group(1) == '0' and dr0_off.group(2) == '0', (dr0_off and dr0_off.groups())
print(f'xlate-fast-hit dr0-keep-compact: PASS (default armed=1 sites={dr0_on.group(2)}, =0 armed=0 sites=0, {m_off.group(1)} cases)')

# 6. #3174 Direction 2 Stage 1: block-level W12 MSR hoist (NS_JIT_MSR_HOIST, default on; =0 opts out)
for env, want in (({}, '1'), ({'NS_JIT_MSR_HOIST': '0'}, '0'), ({'NS_JIT_MSR_HOIST': '1'}, '1')):
    q = subprocess.run([str(binary), '--config', str(prefs)],
                       env={**clean, 'NS_TEST_HEX': '60000000', 'NS_TEST_JIT': '1',
                            'NS_TEST_JIT_XLATE_FAST_HIT': 'switch', **env},
                       capture_output=True, text=True, timeout=120)
    t = q.stdout + q.stderr
    src_word = 'env' if env else 'default'
    assert f'[XL-MSR-HOIST] armed={want} (NS_JIT_MSR_HOIST, #3174; {src_word})' in t, (env, t[-2000:])
    assert f'msr_hoist={want}' in t and '[JIT-XLFH-SELFTEST] PASS' in t, (env, t[-2000:])
fx_text = (out / 'fixture.log').read_text()
mh_on = re.search(r'\[JIT-XLFH-SELFTEST\] msr_hoist armed=(\d+) blocks=(\d+) sites=(\d+) reloads=(\d+)', fx_text)
assert mh_on and mh_on.group(1) == '1' and int(mh_on.group(2)) > 0 and int(mh_on.group(3)) >= 2 and int(mh_on.group(4)) > 0, (mh_on and mh_on.groups())
for c in ('msr-hoist/abi-poison', 'msr-hoist/chain-dr-flip', 'msr-hoist/chain-pr-flip', 'msr-hoist/mid-block-reload', 'msr-hoist/early-return-clear', 'b-imm26/range', 'emulop-bridge/r24-dirty-preserve', 'multi-fast/lmw-ra-in-range', 'multi-fast/stmw-cached-uncached'):
    assert f'[JIT-XLFH-SELFTEST] case={c} PASS' in fx_text, (c, fx_text[-2000:])
rc_mh_off, text_mh_off = run({'NS_JIT_MSR_HOIST': '0'})
(out / 'msr-hoist-off.log').write_text(text_mh_off)
m_mh_off = re.search(r'\[JIT-XLFH-SELFTEST\] cases=(\d+) pass=(\d+) fail=(\d+) mutant=-1', text_mh_off)
mh_off = re.search(r'\[JIT-XLFH-SELFTEST\] msr_hoist armed=(\d+) blocks=(\d+) sites=(\d+) reloads=(\d+)', text_mh_off)
assert rc_mh_off == 0 and m_mh_off and m_mh_off.group(1) == m_mh_off.group(2) and m_mh_off.group(3) == '0', (rc_mh_off, text_mh_off[-2000:])
assert mh_off and mh_off.group(1) == '0' and mh_off.group(2) == '0' and mh_off.group(3) == '0' and mh_off.group(4) == '0', (mh_off and mh_off.groups())
for mname, want_fail in (('msr_drop', 'msr-hoist/abi-poison'), ('msr_prechain', 'msr-hoist/chain-dr-flip')):
    rc_m, text_m = run({'NS_TEST_JIT_XLATE_FAST_HIT_MUTANT': mname})
    (out / f'mutant-{mname}.log').write_text(text_m)
    assert f'[JIT-XLFH-SELFTEST] msr_hoist_mutant={mname} ' in text_m, (mname, text_m[-2000:])
    assert f'[JIT-XLFH-SELFTEST] FAIL case={want_fail}' in text_m and '[JIT-XLFH-SELFTEST] FAIL\n' in text_m, (mname, want_fail, text_m[-2000:])
    print(f'xlate-fast-hit msr-hoist mutant {mname}: RED as required ({want_fail})')
print(f'xlate-fast-hit msr-hoist: PASS (default armed=1 blocks={mh_on.group(2)} sites={mh_on.group(3)}, =0 armed=0 blocks=0 sites=0, {m_mh_off.group(1)} cases)')

# 7. #3492 Candidate 1: single-base XLATE fast path for lmw/stmw (NS_JIT_MULTI_XLATE_FAST, default on; =0 opts out)
for env, want in (({}, '1'), ({'NS_JIT_MULTI_XLATE_FAST': '0'}, '0'), ({'NS_JIT_MULTI_XLATE_FAST': '1'}, '1')):
    q = subprocess.run([str(binary), '--config', str(prefs)],
                       env={**clean, 'NS_TEST_HEX': '60000000', 'NS_TEST_JIT': '1',
                            'NS_TEST_JIT_XLATE_FAST_HIT': 'switch', **env},
                       capture_output=True, text=True, timeout=120)
    t = q.stdout + q.stderr
    src_word = 'env' if env else 'default'
    assert f'[XL-MULTI-FAST] armed={want} (NS_JIT_MULTI_XLATE_FAST, #3492; {src_word})' in t, (env, t[-2000:])
    assert f'multi_fast={want}' in t and '[JIT-XLFH-SELFTEST] PASS' in t, (env, t[-2000:])
mf_on = re.search(r'\[JIT-XLFH-SELFTEST\] multi_fast armed=(\d+) lmw=(\d+) stmw=(\d+) words_saved=(\d+) refused=(\d+)', fx_text)
assert mf_on and mf_on.group(1) == '1' and int(mf_on.group(2)) > 0 and int(mf_on.group(3)) > 0 and int(mf_on.group(4)) > 0, (mf_on and mf_on.groups())
rc_mf_off, text_mf_off = run({'NS_JIT_MULTI_XLATE_FAST': '0'})
(out / 'multi-fast-off.log').write_text(text_mf_off)
m_mf_off = re.search(r'\[JIT-XLFH-SELFTEST\] cases=(\d+) pass=(\d+) fail=(\d+) mutant=-1', text_mf_off)
mf_off = re.search(r'\[JIT-XLFH-SELFTEST\] multi_fast armed=(\d+) lmw=(\d+) stmw=(\d+) words_saved=(\d+) refused=(\d+)', text_mf_off)
assert rc_mf_off == 0 and m_mf_off and m_mf_off.group(1) == m_mf_off.group(2) and m_mf_off.group(3) == '0', (rc_mf_off, text_mf_off[-2000:])
assert mf_off and mf_off.group(1) == '0', (mf_off and mf_off.groups())
print(f'xlate-fast-hit multi-fast: PASS (default armed=1 lmw={mf_on.group(2)} stmw={mf_on.group(3)} words_saved={mf_on.group(4)}, =0 armed=0, {m_mf_off.group(1)} cases)')

# Measure real deferred update-form tails. A successful compile alone misses
# underestimates until a later TBZ runs out of reach.
for census, tight, legacy in (('0', '0', '1'), ('1', '0', '1'), ('1', '1', '1'), ('0', '0', '0')):
    rc, t = run({'NS_TEST_JIT_XLATE_FAST_HIT': 'switch',
                 'NS_TEST_JIT_SEQ_EXT_BENCH': 'chained-4x-lwzu:1',
                 'NS_JIT_SEQ_SPAN_EXT': '1', 'NS_JIT_EXIT_CENSUS': census,
                 'NS_JIT_XLATE_OOL_LEGACY': legacy,
                 'NS_JIT_XLATE_FAST_TIGHT': tight})
    tail = re.search(rf'\[SEQ-EXT-TAIL\] emitted=(\d+) budget=(\d+) census={census} tight={tight}', t)
    assert rc == 0 and tail and 'ext_runs=1 rmw=0 upd=1' in t, t[-2000:]
    assert 0 < int(tail[1]) <= int(tail[2]), tail[0]
    print(tail[0], 'PASS')

# A single vaddfp leaves an NJ TBNZ, then the fixture pads its hot span
# to 25,600 bytes. With no older XLATE site, both inline and deferred
# sequences used to put the target beyond the signed imm14 range.
for hot_cold, loads in (('0', 32), ('1', 16)):
    rc, t = run({'NS_TEST_JIT_XLATE_FAST_HIT': 'switch',
                 'NS_TEST_JIT_SEQ_EXT_BENCH': 'nj-reach:0',
                 'NS_JIT_EXIT_CENSUS': '1', 'NS_JIT_XLATE_FAST_TIGHT': '0',
                 'NS_JIT_XLATE_HOT_COLD': hot_cold, 'NS_JIT_SEQ_SPAN_EXT': '1',
                 'NS_JIT_ALTIVEC_FP_SPEC': '0'})
    reach = re.search(r'\[SEQ-NJ-REACH\] displacement=(-?\d+)', t)
    split = re.search(rf'\[SEQ-NJ-REACH\] hot_cold={hot_cold} loads={loads} '
                      r'compiled=(\d+) complete=1 runs=0 census=1', t)
    assert rc == 0 and reach and split, t[-2000:]
    assert 6400 < int(reach[1]) < 8192 and 1 < int(split[1]) < loads + 1, (reach[0], split[0])
    print(reach[0], split[0], 'PASS')

# 8. #3493 Track 1 Step 3B: compile-time contiguous sequential-base XLATE coalescing (NS_JIT_SEQ_SPAN_COALESCE)
for env, want in (({}, '1'), ({'NS_JIT_SEQ_SPAN_COALESCE': '0'}, '0'), ({'NS_JIT_SEQ_SPAN_COALESCE': '1'}, '1')):
    q = subprocess.run([str(binary), '--config', str(prefs)],
                       env={**clean, 'NS_TEST_HEX': '60000000', 'NS_TEST_JIT': '1',
                            'NS_TEST_JIT_XLATE_FAST_HIT': 'switch', **env},
                       capture_output=True, text=True, timeout=120)
    t = q.stdout + q.stderr
    src_word = 'env' if env else 'default'
    assert f'[XL-SEQ-COALESCE] armed={want} (NS_JIT_SEQ_SPAN_COALESCE, #3493 Step 3B; {src_word})' in t, (env, t[-2000:])
    assert f'seq_coalesce={want}' in t and '[JIT-XLFH-SELFTEST] PASS' in t, (env, t[-2000:])
sq_on = re.search(r'\[JIT-XLFH-SELFTEST\] seq_coalesce armed=(\d+) runs=(\d+) ops_saved=(\d+) update_pairs=(\d+) alu_bridged=(\d+) refused=(\d+)', fx_text)
assert sq_on and sq_on.group(1) == '1' and int(sq_on.group(2)) > 0 and int(sq_on.group(3)) > 0 and int(sq_on.group(4)) > 0 and int(sq_on.group(5)) > 0, (sq_on and sq_on.groups())
for c in (
    'seq-coalesce/pattern1-and-straddle',
    'seq-coalesce/pattern2-blockmove',
    'seq-coalesce/store-after-load-ro',
    'seq-coalesce/keep-nzcv-restore',
    'seq-coalesce/keep-k1-slow',
    'seq-coalesce/mmio-site-pc',
    'seq-coalesce/observer-parity',
    'seq-coalesce/stage6-edp-straddle',
    'seq-coalesce/widened-updates-and-alu-gaps',
    'seq-coalesce/fp-loads-stores',
    'self-loop/xlate-fault-and-hoist',
):
    assert f'[JIT-XLFH-SELFTEST] case={c} PASS' in fx_text, (c, fx_text[-2000:])
rc_sq_off, text_sq_off = run({'NS_JIT_SEQ_SPAN_COALESCE': '0'})
(out / 'seq-coalesce-off.log').write_text(text_sq_off)
sq_off = re.search(r'\[JIT-XLFH-SELFTEST\] seq_coalesce armed=(\d+) runs=(\d+) ops_saved=(\d+) update_pairs=(\d+) alu_bridged=(\d+) refused=(\d+)', text_sq_off)
assert rc_sq_off == 0 and '[JIT-XLFH-SELFTEST] PASS' in text_sq_off, (rc_sq_off, text_sq_off[-2000:])
assert sq_off and sq_off.group(1) == '0', (sq_off and sq_off.groups())
for mname, want_fail in (
    ('seq_coalesce_drop_span_page', 'seq-coalesce/pattern1-and-straddle'),
    ('seq_coalesce_store_after_load', 'seq-coalesce/store-after-load-ro'),
    ('seq_coalesce_keep_nzcv_restore', 'seq-coalesce/keep-nzcv-restore'),
):
    rc_m, text_m = run({'NS_TEST_JIT_XLATE_FAST_HIT_MUTANT': mname})
    (out / f'mutant-{mname}.log').write_text(text_m)
    assert f'[JIT-XLFH-SELFTEST] seq_coalesce_mutant={mname} ' in text_m, (mname, text_m[-2000:])
    assert f'[JIT-XLFH-SELFTEST] FAIL case={want_fail}' in text_m and '[JIT-XLFH-SELFTEST] FAIL\n' in text_m, (mname, want_fail, text_m[-2000:])
    print(f'xlate-fast-hit seq-coalesce mutant {mname}: RED as required ({want_fail})')
print(f'xlate-fast-hit seq-coalesce: PASS (default armed=1 runs={sq_on.group(2)} ops_saved={sq_on.group(3)} update_pairs={sq_on.group(4)}, =0 armed=0)')

# 9. #15: out-of-line legacy base selection stub (NS_JIT_XLATE_OOL_LEGACY, default on; =0 opts out)
for env, want in (({}, '1'), ({'NS_JIT_XLATE_OOL_LEGACY': '0'}, '0'), ({'NS_JIT_XLATE_OOL_LEGACY': '1'}, '1')):
    q = subprocess.run([str(binary), '--config', str(prefs)],
                       env={**clean, 'NS_TEST_HEX': '60000000', 'NS_TEST_JIT': '1',
                            'NS_TEST_JIT_XLATE_FAST_HIT': 'switch', **env},
                       capture_output=True, text=True, timeout=120)
    t = q.stdout + q.stderr
    src_word = 'env' if env else 'default'
    assert f'[XL-OOL-LEGACY] armed={want} (NS_JIT_XLATE_OOL_LEGACY, #15; {src_word})' in t, (env, t[-2000:])
    assert f'ool_legacy={want}' in t and '[JIT-XLFH-SELFTEST] PASS' in t, (env, t[-2000:])
ool_on = re.search(r'\[JIT-XLFH-SELFTEST\] ool_legacy armed=(\d+) sites=(\d+) bl=(\d+) blr=(\d+) refused=(\d+) stub_words=(\d+)', fx_text)
assert ool_on and ool_on.group(1) == '1' and int(ool_on.group(2)) > 0 and int(ool_on.group(3)) > 0 and int(ool_on.group(4)) >= 4 and int(ool_on.group(6)) > 0, (ool_on and ool_on.groups())
for c in (
    'ool-legacy/vm-shadow-and-regs',
    'ool-legacy/edp-redirect',
    'ool-legacy/s1-lowmem-view',
    'ool-legacy/far-blr-and-e2e-edp',
):
    assert f'[JIT-XLFH-SELFTEST] case={c} PASS' in fx_text, (c, fx_text[-2000:])
rc_ool_off, text_ool_off = run({'NS_JIT_XLATE_OOL_LEGACY': '0'})
(out / 'ool-legacy-off.log').write_text(text_ool_off)
m_ool_off = re.search(r'\[JIT-XLFH-SELFTEST\] cases=(\d+) pass=(\d+) fail=(\d+) mutant=-1', text_ool_off)
ool_off = re.search(r'\[JIT-XLFH-SELFTEST\] ool_legacy armed=(\d+) sites=(\d+) bl=(\d+) blr=(\d+) refused=(\d+) stub_words=(\d+)', text_ool_off)
fh_ool_off = re.search(r'\[JIT-XLFH-SELFTEST\] sites fast=(\d+) adrp=(\d+) abs_table=(\d+) bytes_per_site=([\d.]+)', text_ool_off)
assert rc_ool_off == 0 and m_ool_off and m_ool_off.group(1) == m_ool_off.group(2) and m_ool_off.group(3) == '0', (rc_ool_off, text_ool_off[-2000:])
assert ool_off and ool_off.group(1) == '0' and ool_off.group(2) == '0', (ool_off and ool_off.groups())
assert fh_ool_off and float(fh.group(4)) < float(fh_ool_off.group(4)) - 50.0, (fh.group(4), fh_ool_off and fh_ool_off.group(4))
print(f'xlate-fast-hit ool-legacy: PASS (default armed=1 sites={ool_on.group(2)} bl={ool_on.group(3)} blr={ool_on.group(4)} '
      f'stub_words={ool_on.group(6)} bytes/site {fh.group(4)} vs inline {fh_ool_off.group(4)}, =0 armed=0)')

# 10. #15: hot/cold XLATE fast-hit split + shared miss/slow trampolines (NS_JIT_XLATE_HOT_COLD)
for env, want in (({}, '1'), ({'NS_JIT_XLATE_HOT_COLD': '0'}, '0'), ({'NS_JIT_XLATE_HOT_COLD': '1'}, '1')):
    q = subprocess.run([str(binary), '--config', str(prefs)],
                       env={**clean, 'NS_TEST_HEX': '60000000', 'NS_TEST_JIT': '1',
                            'NS_TEST_JIT_XLATE_FAST_HIT': 'switch', **env},
                       capture_output=True, text=True, timeout=120)
    t = q.stdout + q.stderr
    src_word = 'env' if env else 'default'
    assert f'[XL-HOT-COLD] armed={want} (NS_JIT_XLATE_HOT_COLD, #15; {src_word})' in t, (env, t[-2000:])
    assert f'hot_cold={want}' in t and '[JIT-XLFH-SELFTEST] PASS' in t, (env, t[-2000:])
hc_on = re.search(r'\[JIT-XLFH-SELFTEST\] hot_cold armed=(\d+) sites=(\d+) hot_bytes_per_site=([\d.]+) '
                  r'cold_bytes_per_site=([\d.]+) slow_stub=(\d+) miss_bl=(\d+) refused=(\d+)', fx_text)
assert hc_on and hc_on.group(1) == '1' and int(hc_on.group(2)) > 0 and float(hc_on.group(3)) <= 52.0 and \
    int(hc_on.group(5)) > 0 and int(hc_on.group(6)) > 0 and int(hc_on.group(7)) > 0, (hc_on and hc_on.groups())
for c in ('hot-cold/tight-multi-access', 'hot-cold/tbz-range-cap', 'hot-cold/s1-lowmem-view'):
    assert f'[JIT-XLFH-SELFTEST] case={c} PASS' in fx_text, (c, fx_text[-2000:])
rc_hc_off, text_hc_off = run({'NS_JIT_XLATE_HOT_COLD': '0'})
(out / 'hot-cold-off.log').write_text(text_hc_off)
m_hc_off = re.search(r'\[JIT-XLFH-SELFTEST\] cases=(\d+) pass=(\d+) fail=(\d+) mutant=-1', text_hc_off)
hc_off = re.search(r'\[JIT-XLFH-SELFTEST\] hot_cold armed=(\d+) sites=(\d+) hot_bytes_per_site=[\d.]+ '
                   r'cold_bytes_per_site=[\d.]+ slow_stub=(\d+) miss_bl=(\d+)', text_hc_off)
assert rc_hc_off == 0 and m_hc_off and m_hc_off.group(1) == m_hc_off.group(2) and m_hc_off.group(3) == '0', (rc_hc_off, text_hc_off[-2000:])
assert hc_off and hc_off.group(1) == '0' and hc_off.group(2) == '0' and hc_off.group(3) == '0' and hc_off.group(4) == '0', (hc_off and hc_off.groups())
print(f'xlate-fast-hit hot-cold: PASS (default armed=1 sites={hc_on.group(2)} hot={hc_on.group(3)}B '
      f'cold={hc_on.group(4)}B total={fh.group(4)}B slow_stub={hc_on.group(5)} miss_bl={hc_on.group(6)}, =0 armed=0)')

# 11. #15: XLATE fast-hit tightening (packed W12 DR/PR, X13/X14 TLB base hoist, cold EA-wrap)
for env, want in (({}, '1'), ({'NS_JIT_XLATE_FAST_TIGHT': '0'}, '0'), ({'NS_JIT_XLATE_FAST_TIGHT': '1'}, '1')):
    q = subprocess.run([str(binary), '--config', str(prefs)],
                       env={**clean, 'NS_TEST_HEX': '60000000', 'NS_TEST_JIT': '1',
                            'NS_TEST_JIT_XLATE_FAST_HIT': 'switch', **env},
                       capture_output=True, text=True, timeout=120)
    t = q.stdout + q.stderr
    src_word = 'env' if env else 'default'
    assert f'[XL-FAST-TIGHT] armed={want} (NS_JIT_XLATE_FAST_TIGHT, #15; {src_word})' in t, (env, t[-2000:])
    assert f'fast_tight={want}' in t and '[JIT-XLFH-SELFTEST] PASS' in t, (env, t[-2000:])
ft_on = re.search(r'\[JIT-XLFH-SELFTEST\] fast_tight armed=(\d+) sites=(\d+) tlb_hoisted=(\d+) wrap_absorbed=(\d+)', fx_text)
assert ft_on and ft_on.group(1) == '1' and int(ft_on.group(2)) > 0 and int(ft_on.group(3)) > 0 and int(ft_on.group(4)) > 0, (ft_on and ft_on.groups())
for c in ('fast-tight/ea-wrap-cold', 'fast-tight/tlb-hoist-poison', 'fast-tight/tlb-asym-2048-512', 'leaf-fastfill/tier1-no-simd-clobber'):
    assert f'[JIT-XLFH-SELFTEST] case={c} PASS' in fx_text, (c, fx_text[-2000:])
rc_ft_off, text_ft_off = run({'NS_JIT_XLATE_FAST_TIGHT': '0'})
(out / 'fast-tight-off.log').write_text(text_ft_off)
m_ft_off = re.search(r'\[JIT-XLFH-SELFTEST\] cases=(\d+) pass=(\d+) fail=(\d+) mutant=-1', text_ft_off)
ft_off = re.search(r'\[JIT-XLFH-SELFTEST\] fast_tight armed=(\d+) sites=(\d+) tlb_hoisted=(\d+) wrap_absorbed=(\d+)', text_ft_off)
assert rc_ft_off == 0 and m_ft_off and m_ft_off.group(1) == m_ft_off.group(2) and m_ft_off.group(3) == '0', (rc_ft_off, text_ft_off[-2000:])
assert ft_off and ft_off.group(1) == '0' and ft_off.group(2) == '0' and ft_off.group(3) == '0' and ft_off.group(4) == '0', (ft_off and ft_off.groups())
for mname, want_fail in (('ea_wrap_cold_drop', 'fast-tight/ea-wrap-cold'), ('tlb_hoist_clobber', 'fast-tight/tlb-hoist-poison')):
    rc_m, text_m = run({'NS_TEST_JIT_XLATE_FAST_HIT_MUTANT': mname})
    (out / f'mutant-{mname}.log').write_text(text_m)
    assert f'[JIT-XLFH-SELFTEST] fast_tight_mutant={mname} ' in text_m, (mname, text_m[-2000:])
    dead_m = died_in(text_m)
    failed_m = f'[JIT-XLFH-SELFTEST] FAIL case={want_fail}' in text_m and '[JIT-XLFH-SELFTEST] FAIL\n' in text_m
    assert failed_m or (dead_m == want_fail), (mname, want_fail, rc_m, dead_m, text_m[-2000:])
    how_m = want_fail if failed_m else f'process died in {dead_m}'
    print(f'xlate-fast-hit fast-tight mutant {mname}: RED as required ({how_m})')
print(f'xlate-fast-hit fast-tight: PASS (default armed=1 sites={ft_on.group(2)} tlb_hoisted={ft_on.group(3)} '
      f'wrap_absorbed={ft_on.group(4)}, =0 armed=0, {m_ft_off.group(1)} cases)')

# 12. #36: single-probe 128-bit lvx/lvxl/stvx/stvxl XLATE fast path (NS_JIT_VEC_XLATE_FAST)
for env, want in (({}, '1'), ({'NS_JIT_VEC_XLATE_FAST': '0'}, '0'), ({'NS_JIT_VEC_XLATE_FAST': '1'}, '1')):
    q = subprocess.run([str(binary), '--config', str(prefs)],
                       env={**clean, 'NS_TEST_HEX': '60000000', 'NS_TEST_JIT': '1',
                            'NS_TEST_JIT_XLATE_FAST_HIT': 'switch', **env},
                       capture_output=True, text=True, timeout=120)
    t = q.stdout + q.stderr
    src_word = 'env' if env else 'default'
    assert f'[XL-VEC-FAST] armed={want} (NS_JIT_VEC_XLATE_FAST, #36; {src_word})' in t, (env, t[-2000:])
    assert f'vec_fast={want}' in t and '[JIT-XLFH-SELFTEST] PASS' in t, (env, t[-2000:])
vf_on = re.search(r'\[JIT-XLFH-SELFTEST\] vec_fast armed=(\d+) lvx=(\d+) stvx=(\d+) probes_saved=(\d+) cold_split=(\d+) refused=(\d+)', fx_text)
assert vf_on and vf_on.group(1) == '1' and int(vf_on.group(2)) > 0 and int(vf_on.group(3)) > 0 and \
    int(vf_on.group(4)) == 3 * (int(vf_on.group(2)) + int(vf_on.group(3))) and int(vf_on.group(5)) > 0, (vf_on and vf_on.groups())
for c in ('vec-fast/lvx-stvx-ra-and-align', 'vec-fast/lve-untouched', 'vec-fast/hot-code-and-mmio-site-pc'):
    assert f'[JIT-XLFH-SELFTEST] case={c} PASS' in fx_text, (c, fx_text[-2000:])
rc_vf_off, text_vf_off = run({'NS_JIT_VEC_XLATE_FAST': '0'})
(out / 'vec-fast-off.log').write_text(text_vf_off)
m_vf_off = re.search(r'\[JIT-XLFH-SELFTEST\] cases=(\d+) pass=(\d+) fail=(\d+) mutant=-1', text_vf_off)
vf_off = re.search(r'\[JIT-XLFH-SELFTEST\] vec_fast armed=(\d+) lvx=(\d+) stvx=(\d+) probes_saved=(\d+) cold_split=(\d+) refused=(\d+)', text_vf_off)
assert rc_vf_off == 0 and m_vf_off and m_vf_off.group(1) == m_vf_off.group(2) and m_vf_off.group(3) == '0', (rc_vf_off, text_vf_off[-2000:])
assert vf_off and vf_off.group(1) == '0', (vf_off and vf_off.groups())
print(f'xlate-fast-hit vec-fast: PASS (default armed=1 lvx={vf_on.group(2)} stvx={vf_on.group(3)} '
      f'probes_saved={vf_on.group(4)} cold_split={vf_on.group(5)}, =0 armed=0, {m_vf_off.group(1)} cases)')

# 13. #36 Item #5: cold XLATE dirty-register flush + deferred update-form rA writeback (NS_JIT_XLATE_COLD_FLUSH)
for env, want in (({}, '1'), ({'NS_JIT_XLATE_COLD_FLUSH': '0'}, '0'), ({'NS_JIT_XLATE_COLD_FLUSH': '1'}, '1')):
    q = subprocess.run([str(binary), '--config', str(prefs)],
                       env={**clean, 'NS_TEST_HEX': '60000000', 'NS_TEST_JIT': '1',
                            'NS_TEST_JIT_XLATE_FAST_HIT': 'switch', **env},
                       capture_output=True, text=True, timeout=120)
    t = q.stdout + q.stderr
    src_word = 'env' if env else 'default'
    assert f'[XL-COLD-FLUSH] armed={want} (NS_JIT_XLATE_COLD_FLUSH, #36; {src_word})' in t, (env, t[-2000:])
    assert f'cold_flush={want}' in t and '[JIT-XLFH-SELFTEST] PASS' in t, (env, t[-2000:])
cf_on = re.search(r'\[JIT-XLFH-SELFTEST\] cold_flush armed=(\d+) sites=(\d+) hot_stores_saved=(\d+) cold_stores=(\d+) fallback=(\d+)', fx_text)
assert cf_on and cf_on.group(1) == '1' and int(cf_on.group(2)) > 0 and int(cf_on.group(3)) > 0 and \
    int(cf_on.group(4)) > 0 and int(cf_on.group(5)) > 0, (cf_on and cf_on.groups())
for c in ('cold-flush/dirty-gpr-fpr-vr-slow-exit', 'cold-flush/stvx-dirty-vr-keep',
          'cold-flush/seq-fp-prealloc-slow-exit', '24reg/d8-d15-abi-and-xlate-miss'):
    assert f'[JIT-XLFH-SELFTEST] case={c} PASS' in fx_text, (c, fx_text[-2000:])
rc_cf_off, text_cf_off = run({'NS_JIT_XLATE_COLD_FLUSH': '0'})
(out / 'cold-flush-off.log').write_text(text_cf_off)
m_cf_off = re.search(r'\[JIT-XLFH-SELFTEST\] cases=(\d+) pass=(\d+) fail=(\d+) mutant=-1', text_cf_off)
cf_off = re.search(r'\[JIT-XLFH-SELFTEST\] cold_flush armed=(\d+) sites=(\d+) hot_stores_saved=(\d+) cold_stores=(\d+) fallback=(\d+)', text_cf_off)
assert rc_cf_off == 0 and m_cf_off and m_cf_off.group(1) == m_cf_off.group(2) and m_cf_off.group(3) == '0', (rc_cf_off, text_cf_off[-2000:])
assert cf_off and cf_off.group(1) == '0', (cf_off and cf_off.groups())
for mname, want_fail in (
    ('cold_flush_drop_slow', 'cold-flush/dirty-gpr-fpr-vr-slow-exit'),
    ('cold_flush_update_clobber', 'cold-flush/dirty-gpr-fpr-vr-slow-exit'),
):
    rc_m, text_m = run({'NS_TEST_JIT_XLATE_FAST_HIT_MUTANT': mname})
    (out / f'mutant-{mname}.log').write_text(text_m)
    assert f'[JIT-XLFH-SELFTEST] cold_flush_mutant={mname} ' in text_m, (mname, text_m[-2000:])
    assert f'[JIT-XLFH-SELFTEST] FAIL case={want_fail}' in text_m and '[JIT-XLFH-SELFTEST] FAIL\n' in text_m, (mname, want_fail, text_m[-2000:])
    print(f'xlate-fast-hit cold-flush mutant {mname}: RED as required ({want_fail})')
print(f'xlate-fast-hit cold-flush: PASS (default armed=1 sites={cf_on.group(2)} hot_stores_saved={cf_on.group(3)} '
      f'cold_stores={cf_on.group(4)} fallback={cf_on.group(5)}, =0 armed=0, {m_cf_off.group(1)} cases)')

# 14. #36 Item 10.2b: 2-tier -mgeneral-regs-only leaf fast-fill rollback knob (NS_JIT_XLATE_LEAF_FASTFILL)
for env, want in (({}, '1'), ({'NS_JIT_XLATE_LEAF_FASTFILL': '0'}, '0'), ({'NS_JIT_XLATE_LEAF_FASTFILL': '1'}, '1')):
    q = subprocess.run([str(binary), '--config', str(prefs)],
                       env={**clean, 'NS_TEST_HEX': '60000000', 'NS_TEST_JIT': '1',
                            'NS_TEST_JIT_XLATE_FAST_HIT': 'switch', **env},
                       capture_output=True, text=True, timeout=120)
    t = q.stdout + q.stderr
    src_word = 'env' if env else 'default'
    assert f'[XL-LEAF-FASTFILL] armed={want} (NS_JIT_XLATE_LEAF_FASTFILL, #36; {src_word})' in t, (env, t[-2000:])
    assert f'leaf_fastfill={want}' in t and '[JIT-XLFH-SELFTEST] PASS' in t, (env, t[-2000:])
rc_lf_off, text_lf_off = run({'NS_JIT_XLATE_LEAF_FASTFILL': '0'})
(out / 'leaf-fastfill-off.log').write_text(text_lf_off)
m_lf_off = re.search(r'\[JIT-XLFH-SELFTEST\] cases=(\d+) pass=(\d+) fail=(\d+) mutant=-1', text_lf_off)
assert rc_lf_off == 0 and m_lf_off and m_lf_off.group(1) == m_lf_off.group(2) and m_lf_off.group(3) == '0', (rc_lf_off, text_lf_off[-2000:])
print(f'xlate-fast-hit leaf-fastfill: PASS (default armed=1, =0 armed=0, {m_lf_off.group(1)} cases)')

# 15. #36 Wave 3 W3-B1: Tier-1 contiguous-PA page-straddle rollback knob (NS_JIT_XLATE_LEAF_STRADDLE)
for env, want in (({}, '1'), ({'NS_JIT_XLATE_LEAF_STRADDLE': '0'}, '0'), ({'NS_JIT_XLATE_LEAF_STRADDLE': '1'}, '1')):
    q = subprocess.run([str(binary), '--config', str(prefs)],
                       env={**clean, 'NS_TEST_HEX': '60000000', 'NS_TEST_JIT': '1',
                            'NS_TEST_JIT_XLATE_FAST_HIT': 'switch', **env},
                       capture_output=True, text=True, timeout=120)
    t = q.stdout + q.stderr
    src_word = 'env' if env else 'default'
    assert f'[XL-LEAF-STRADDLE] armed={want} (NS_JIT_XLATE_LEAF_STRADDLE, #36; {src_word})' in t, (env, t[-2000:])
    assert f'leaf_straddle={want}' in t and '[JIT-XLFH-SELFTEST] PASS' in t, (env, t[-2000:])
rc_ls_off, text_ls_off = run({'NS_JIT_XLATE_LEAF_STRADDLE': '0'})
(out / 'leaf-straddle-off.log').write_text(text_ls_off)
m_ls_off = re.search(r'\[JIT-XLFH-SELFTEST\] cases=(\d+) pass=(\d+) fail=(\d+) mutant=-1', text_ls_off)
assert rc_ls_off == 0 and m_ls_off and m_ls_off.group(1) == m_ls_off.group(2) and m_ls_off.group(3) == '0', (rc_ls_off, text_ls_off[-2000:])
assert '[JIT-XLFH-SELFTEST] case=leaf-straddle/contiguous-pa-parity PASS' in text_ls_off, text_ls_off[-2000:]
print(f'xlate-fast-hit leaf-straddle: PASS (default armed=1, =0 armed=0, {m_ls_off.group(1)} cases)')

# 16. #36 Wave 3 W3-B2: 4-way set-associative C-TLB data tables rollback knob (NS_XLATE_CTLB_4WAY)
for env, want in (({}, '1'), ({'NS_XLATE_CTLB_4WAY': '0'}, '0'), ({'NS_XLATE_CTLB_4WAY': '1'}, '1')):
    q = subprocess.run([str(binary), '--config', str(prefs)],
                       env={**clean, 'NS_TEST_HEX': '60000000', 'NS_TEST_JIT': '1',
                            'NS_TEST_JIT_XLATE_FAST_HIT': 'switch', **env},
                       capture_output=True, text=True, timeout=120)
    t = q.stdout + q.stderr
    src_word = 'env' if env else 'default'
    assert f'[XL-CTLB-4WAY] armed={want} (NS_XLATE_CTLB_4WAY, #36; {src_word})' in t, (env, t[-2000:])
    assert f'ctlb_4way={want}' in t and '[JIT-XLFH-SELFTEST] PASS' in t, (env, t[-2000:])
print('xlate-fast-hit ctlb-4way: PASS (default armed=1, =0 armed=0, =1 armed=1)')

# 17. Regression: NS_JIT_EXIT_CENSUS=1 must run XLATE cold tails without TBZ imm14 overflow
rc_cen, text_cen = run({'NS_JIT_EXIT_CENSUS': '1'})
(out / 'exit-census-fixture.log').write_text(text_cen)
m_cen = re.search(r'\[JIT-XLFH-SELFTEST\] cases=(\d+) pass=(\d+) fail=(\d+) mutant=-1', text_cen)
assert rc_cen == 0 and m_cen and m_cen.group(1) == m_cen.group(2) and m_cen.group(3) == '0', (rc_cen, text_cen[-2000:])
assert '[JIT-EXIT-CENSUS] summary ' in text_cen, text_cen[-2000:]
# Dense block with FP/VFP + dirty GPR/FPR/VR + seq-span + 64 XLATE loads (reproduces pre-fix TBZ imm14 abort)
census_hex = [
    f'{(63 << 26) | (0 << 21) | (1 << 16) | (2 << 11) | (21 << 1):08x}',  # fadd f0,f1,f2
    f'{(4 << 26) | (0 << 21) | (1 << 16) | (2 << 11) | 10:08x}',          # vaddfp v0,v1,v2
]
census_hex += [f'{(14 << 26) | (r << 21) | (0 << 16) | (r & 0xffff):08x}' for r in range(8, 16)]
census_hex += [f'{(63 << 26) | (f << 21) | (0 << 16) | (f << 11) | (72 << 1):08x}' for f in range(1, 9)]
census_hex += [f'{(4 << 26) | (v << 21) | (1 << 16) | 908:08x}' for v in range(1, 17)]
for i in range(10):
    census_hex.append(f'{(32 << 26) | (16 << 21) | (4 << 16) | ((i * 16) & 0xffff):08x}')
    census_hex.append(f'{(32 << 26) | (17 << 21) | (4 << 16) | ((i * 16 + 4) & 0xffff):08x}')
    census_hex.append(f'{(14 << 26) | (4 << 21) | (4 << 16) | 32:08x}')
for i in range(64):
    rd = 18 + (i % 6)
    ra = 5 if (i % 2 == 0) else 6
    census_hex.append(f'{(32 << 26) | (rd << 21) | (ra << 16) | ((i * 4) & 0xffff):08x}')
census_hex.append('4e800020')
q_cen = subprocess.run(
    [str(binary), '--config', str(prefs)],
    env={**clean, 'NS_TEST_HEX': ' '.join(census_hex), 'NS_TEST_JIT': '1',
         'NS_TEST_JIT_CODEGEN_ONLY': 'xlate', 'NS_JIT_EXIT_CENSUS': '1',
         'NS_JIT_DUMP_ARM64': '0x10004000'},
    capture_output=True, text=True, timeout=120,
)
t_cen = q_cen.stdout + q_cen.stderr
(out / 'exit-census-tbz.log').write_text(t_cen)
assert q_cen.returncode == 0 and '[JIT-DUMP-ARM64]' in t_cen and '[JIT-EXIT-CENSUS] summary ' in t_cen, (q_cen.returncode, t_cen[-2000:])
print(f'xlate-fast-hit exit-census-tbz: PASS ({m_cen.group(1)} fixture cases + dense TBZ-limit xlate block)')
print(f'JIT XLATE fast hit path fixture: PASS (logs {out})')
