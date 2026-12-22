#!/usr/bin/env python3
"""#2927 C4 stage 2: taken bclr/bcctr inline lookup of ROM targets. Asset-free, no boot.

1. The private NS_TEST_JIT_INDIRECT_LOOKUP fixture (fake 4 MiB ROM at 0x50000000): which exit
   the taken arm takes -- hit (branch to the ROM target's chain entry) or today's exit -- for
   RAM- and ROM-source bclr/bcctr forms, under pending flags, an observer mask armed after
   compile, every invalidation route, index/range neighbours and odd (Mixed Mode) targets;
   each miss must advance exactly its reason counter.
2. Environments that must refuse every probe (NS_JIT_NO_CHAIN, NS_ICOUNT_EXACT=verify, a 68k
   dispatcher observer, the input-edge trace, NS_MACHINE=newclassic): the fixture checks that no
   site is emitted.
(The ft_* differential vectors are not run here: the NS_TEST_HEX path registers no ROM, so no
probe site would be emitted and they would test nothing.  test-jit-indirect-fallthrough runs them.)
3. The shipped defaults: unset arms the switch ([JIT-ILOOKUP] ENABLED), NS_JIT_JUMP_CACHE=0 disables it;
   unset arms the RAM-to-ROM lift (ram_src_lift=1), NS_JIT_JUMP_CACHE_RAM_SRC=0 disables only it.
4. NS_M18_NK_COPY_ACCESS=1 lays no RAM-target stub (ram_tgt=0 refused=nk_copy_access); unset lays it.
5. #3218 the stub's IR=0 arm: unset NS_JIT_JUMP_CACHE_RAM_IR0 lays it (ram_ir0=1, default ON), "0"
   does not, and NS_JIT_JUMP_CACHE_RAM=0 or NS_M18_NK_COPY_ACCESS=1 removes it with the stub.
No guest, ROM or media; says nothing about speed or interrupt delivery in a boot.
"""
import argparse, os, re, subprocess, tempfile
from pathlib import Path

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--binary', type=Path, required=True)
p.add_argument('--output', type=Path)
a = p.parse_args()
binary = a.binary.resolve()
here = Path(__file__).resolve().parent
out = a.output or Path(tempfile.mkdtemp(prefix='indirect-lookup-'))
out.mkdir(parents=True, exist_ok=True)
prefs = out / 'private.prefs'
prefs.write_text('nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n')
home = out / 'home'
home.mkdir(exist_ok=True)
clean = {k: v for k, v in os.environ.items() if not k.startswith('NS_')}
clean.update(HOME=str(home), NS_USE_JIT='0', NS_TEST_DUMP='1')
FIXTURE = {'NS_TEST_HEX': '60000000', 'NS_TEST_JIT': '1', 'NS_TEST_JIT_INDIRECT_LOOKUP': '1'}


def run(extra):
    try:
        q = subprocess.run([str(binary), '--config', str(prefs)], env={**clean, **extra},
                           capture_output=True, text=True, timeout=120)
    except subprocess.TimeoutExpired as e:
        out = e.stdout or b''
        out += e.stderr or b''
        return 'timeout', out.decode(errors='replace') if isinstance(out, bytes) else out
    return q.returncode, q.stdout + q.stderr


def died_in(text):
    """The case the fixture was running when its process died: the last RUNNING case with no DONE
    (the in-process incomplete-entry case; a probe that follows a NULL chain_code crashes here)."""
    running = [l.split('case=', 1)[1] for l in text.splitlines() if 'SELFTEST] RUNNING case=' in l]
    done = {l.split('case=', 1)[1] for l in text.splitlines() if 'SELFTEST] DONE case=' in l}
    open_cases = [c for c in running if c not in done]
    return open_cases[-1] if open_cases else None


# 0. source pins for what the fixture cannot drive (each names why):
src_root = here.parent / 'src'
def read(rel):
    return (src_root / rel).read_text()
def strip_comments(text):
    text = re.sub(r'/\*.*?\*/', '', text, flags=re.S)
    return re.sub(r'//[^\n]*', '', text)
# (a)/(b) the deferred-flush latches, their requests and check_spcflags' keep rule belong to
#     #2967 (make test-jit-flush-wake); this lane drives the requests against the probe.
# (c) compile-time refusals, also driven behaviourally (XLATE: the fixture's xlate case; NewClassic:
#     the NS_MACHINE=newclassic refusing environment below); the pins name the exact predicate.
jit_dir = here.parent / 'src' / 'kpx_cpu' / 'src' / 'cpu' / 'jit' / 'aarch64'
jit = strip_comments('\n'.join(
    p.read_text() for p in sorted(jit_dir.glob('ppc-jit*.[ch]*'))
    if p.name != 'ppc-jit-fixtures.cpp'
))
i = jit.index('static inline bool jit_indirect_lookup_site_ok(uint32_t pc)')
ok_body = jit[i:jit.index('\n}\n', i)]
assert 'MachineProfileIsNewClassic()' in ok_body, 'NewClassic (PkCountHook) not refused'
# The RAM-to-ROM lift (#2927 C4): a RAM source under XLATE is admitted only inside the registered
# rom-area aperture and with its switch on; the fixture drives both behaviourally (xlate arms).  The
# pins name what the fixture cannot see: the record is written by the registration itself, from the
# same two values, and the predicate reads that record (not a constant of its own).
xl = re.search(r'if \(s_xl_jit_emit && ns_xl_is_ram_pc\(pc\)\) \{(.*?)\n\t\}', ok_body, re.S)
assert xl, 'RAM-source-under-XLATE branch missing from jit_indirect_lookup_site_ok'
xl_body = xl.group(1)
for needle in ('ns_xlate_rom_area_size != 0', 'ap_lo <= 0x50000000ull', '0x50000000ull + span <= ap_end',
               'jit_indirect_lookup_ram_src_enabled()', '++s_ilk_refused_xl_ram;', 'return false;'):
    assert needle in xl_body, ('RAM-source admission lost a condition', needle)
exe = strip_comments(read('kpx_cpu/src/cpu/ppc/ppc-execute.cpp'))
assert re.search(r'const int rom_area_idx = guest_xlate_add_aperture\("rom-area", ROMBase, ROM_AREA_SIZE\);\s*'
                 r'if \(rom_area_idx >= 0\) \{\s*ns_xlate_rom_area_base = ROMBase;\s*'
                 r'ns_xlate_rom_area_size = ROM_AREA_SIZE;', exe), 'rom-area record not tied to its registration'
# (d) #2927 C4 stage 4: the RAM-target stub must not exist while NS_M18_NK_COPY_ACCESS can arm the
#     dispatcher's copy-access custody force (ppc-cpu.cpp jit_enabled = ... !ns_nk_copy_access_active),
#     which has no observer-mask bit the stub could see.  The fixture's nk-copy-access case and the
#     nk_copy mutant drive the refusal with the latch preset; section 5 drives it from the env.  These
#     pins name what neither can see: the lay and the site both consult the refusal, the refusal reads
#     the dispatcher's own latch (not a constant or a second parser), and that latch is still the only
#     arming input of the custody predicate the dispatcher tests.
def body_of(text, head):
    m = re.search(head, text, re.M)
    assert m, f'missing {head}'
    i = m.start()
    return text[i:text.index('\n}\n', i)]
stub_body = body_of(jit, r'^(?:static\s+)?void emit_ilk_ram_stub\([^)]*\)')
assert re.search(r'if \(!jit_indirect_lookup_ram_tgt_enabled\(\)[^;]*jit_ilk_ram_nk_copy_refused\(\)\)\s*\{[^{}]*?return;\s*\}',
                 stub_body), 'RAM stub lays without the NS_M18_NK_COPY_ACCESS refusal'
site_body = body_of(jit, r'^(?:static\s+)?bool jit_indirect_lookup_ram_tgt_site\(void\)')
assert 'jit_ilk_ram_nk_copy_refused()' in site_body and 'JIT_ILK_RAM_REFUSE_NK_COPY' in site_body, \
    'RAM site refusal lost the nk_copy_access reason'
nk_body = body_of(jit, r'^(?:static\s+inline\s+|static\s+)?bool jit_ilk_ram_nk_copy_refused\(void\)')
assert 's_ilk_ram_nk_copy = ns_nk_copy_access_requested_latched() ? 1 : 0;' in nk_body, \
    'NK copy refusal no longer reads the dispatcher latch'
assert re.search(r'extern "C" int ns_nk_copy_access_requested_latched\(void\) \{\s*'
                 r'return NsNkCopyAccessRequested\(\) \? 1 : 0;\s*\}', exe), 'latch export changed'
assert re.search(r'static inline bool active\(powerpc_registers \*r\) \{\s*if \(!NsNkCopyAccessRequested\(\)\)\s*'
                 r'return false;', exe), 'custody predicate gained an arming input the RAM stub refusal does not see'
assert re.search(r'jit_runtime_enabled\(\) &&\s*!ns_nk_copy_access_active\(regs_ptr\(\)\);',
                 strip_comments(read('kpx_cpu/src/cpu/ppc/ppc-cpu.cpp'))), 'dispatcher custody force moved'
# (e) #3218 the IR=0 arm: the pins name what the fixture cannot drive.  The C writer's IR=0 key
#     and the arm's AND come from one helper (ns_xl_ir0_key).  #2210 retired the research vector
#     route and #3380 retired ns_vector_route and ns_vector_custody_latched, so neither may
#     reappear; the lay-time v02.27 refusal is kept unchanged; the arm reads RAMBase/RAMSize now.
assert '*key = ns_xl_ir0_key(pc);' in exe, 'C writer no longer keys IR=0 through ns_xl_ir0_key'
assert 'const bool ram_pc = ns_xl_is_ram_pc(pc);' in exe, 'C writer no longer reads ns_xl_is_ram_pc'
assert re.search(r'emit_load_imm32\((?:jit,\s*)?RTMP1,\s*\(int32_t\)NS_XL_RAM_PC_LIMIT\);', stub_body), 'RAM stub limit drifted from NS_XL_RAM_PC_LIMIT'
cpu = strip_comments(read('kpx_cpu/src/cpu/ppc/ppc-cpu.cpp'))
assert 'ns_vector_route' not in cpu, 'retired ns_vector_route reappeared in ppc-cpu.cpp'
assert 'ns_vector_custody_latched' not in cpu, 'retired ns_vector_custody_latched reappeared in ppc-cpu.cpp'
assert 'ns_vector_custody_latched' not in jit, 'retired ns_vector_custody_latched reappeared in ppc-jit'
v27 = body_of(jit, r'(?:static\s+inline\s+|static\s+)?bool jit_ilk_ram_ir0_v0227\(void\)')
assert 'return RomCompatIsV0227() || ns_opcode_test_v0227_data_mmu_scope_active();' in v27, 'v02.27 refusal inputs'
assert re.search(r'emit_load_imm64\((?:jit,\s*)?RTMP0,\s*\(uint64_t\)\(uintptr_t\)&RAMBase\);', stub_body)
assert re.search(r'emit_load_imm64\((?:jit,\s*)?RTMP0,\s*\(uint64_t\)\(uintptr_t\)&RAMSize\);', stub_body)
assert 'NS_XL_IR0_KEY_PAGE_MASK == 0xfffff000u && NS_XL_IR0_KEY_MODE == 0u' in jit, 'IR=0 key encoding no longer pinned to the helper'
print('indirect-lookup source pins: PASS (XLATE RAM-source admission, rom-area record, NewClassic refusal, '
      'RAM stub NK copy-access refusal, IR=0 arm key/custody/v02.27/range inputs)')

# 1. fixture
rc, text = run(FIXTURE)
(out / 'fixture.log').write_text(text)
dead = died_in(text)
assert dead is None, f'fixture process died (rc={rc}) during case {dead}: a probe followed an incomplete entry?'
assert rc == 0, (rc, text[-2000:])
fails = [l for l in text.splitlines() if 'SELFTEST] FAIL' in l]
assert '[JIT-ILOOKUP-SELFTEST] PASS\n' in text, fails or text[-3000:]
forms = ('ram-bctr', 'ram-bctrl', 'ram-beqctr', 'ram-blr', 'ram-blrl', 'ram-beqlr', 'ram-bdnzlr',
         'rom-blr', 'rom-bctr')
groups = ('hit/flags/mask/kill', 'late/flush/index/range', 'disabled')
for f in forms:
    for g in groups:
        assert f'[JIT-ILOOKUP-SELFTEST] form={f} {g} PASS' in text, (f, g)
assert '[JIT-ILOOKUP-SELFTEST] source/span refusals PASS' in text
# retry-tail leaders refuse outgoing chains; the probe is one (leader: no site; control: hit)
assert '[JIT-ILOOKUP-SELFTEST] retry-tail leader refuses the probe PASS' in text
# XLATE armed (the RAM-to-ROM lift): RAM source -> site and HIT counted in ram_src_hits; pending latch,
# mask, flag, RAM target -> MISS by reason; lift off / aperture missing, short or above base -> no site,
# refused counted; retry-tail leader -> no site; ROM source and unarmed RAM source -> HIT
assert '[JIT-ILOOKUP-SELFTEST] xlate RAM-source lift PASS' in text
# #2927 C4 stage 4: taken bclr to IR=1 RAM targets through the RAM stub (XLATE-armed memo and
# block-front table): hit, every negative control by reason, remap/alias/icbi/flush/capacity,
# switch-off differential, unarmed compile, bcctr never probed.
ram_forms = ('ram-beqlr', 'ram-blr', 'ram-blrl', 'rom-blr')
for f in ram_forms:
    assert f'[JIT-ILOOKUP-SELFTEST] ram-target form={f} PASS' in text, f
ram_bcctr_forms = ('ram-bctr', 'ram-bctrl', 'ram-beqctr', 'rom-bctr')
for f in ram_bcctr_forms:
    assert f'[JIT-ILOOKUP-SELFTEST] ram-target bcctr form={f} PASS' in text, f
assert '[JIT-ILOOKUP-SELFTEST] arena-cross PASS' in text
assert '[JIT-ILOOKUP-SELFTEST] ram-target PASS' in text
# finding 1: the real C writer's entries were served (not only ns_xl_fc_record-packed ones)
for f in ram_forms:
    for c in ('real-writer-hit', 'real-writer-pr-hit', 'real-writer-pr-flip', 'nk-copy-access',
              # #3218 the IR=0 arm: hit (real writer's key), each negative control, unlaid states
              'ir0-ir1-block', 'ir0-real-writer-hit', 'ir0-hit', 'ir0-pr-hit', 'ir0-exec-return', 'ir0-flag',
              'ir0-flush', 'ir0-mask', 'ir0-unarmed-run',
              'ir0-block-at-ir1', 'ir0-icbi', 'ir0-icbi-new-body-runs', 'ir0-pc-kill', 'ir0-alias',
              'ir0-forged-incomplete', 'ir0-chain-null', 'ir0-front-empty', 'ir0-low-s1-off',
              'ir0-low-s1-armed', 'ir0-range-above', 'ir0-range-below', 'ir0-meta-flush', 'ir0-v0227',
              'ir0-switch-off', 'ir0-restored-ir1-hit',
              # #3218 review: shadow verify mode (predict, never jump; graded agree/different/unmatched/s1)
              'ir0-verify-predict', 'ir0-verify-agree', 'ir0-verify-forged-different', 'ir0-verify-unmatched',
              'ir0-verify-s1', 'ir1-verify-predict', 'ir1-verify-agree'):
        assert f'[JIT-ILOOKUP-SELFTEST] DONE case=ram-{f}-{c}' in text, (f, c)
ir0_words = re.findall(r'ram-target ir0 (ir0-\S+) stub_words on=(\d+) off=(\d+) hit_words ir1=(\d+) ir0=(\d+)', text)
assert len(ir0_words) == 2 * len(ram_forms), ir0_words
for c, on, off, h1, h0 in ir0_words[:2]:
    assert int(off) < int(on), (c, on, off)
    print(f'indirect-lookup ram-target IR=0 arm: {c} stub words on={on} off={off}; straight-line hit '
          f'path words (stub only) IR=1={h1} IR=0={h0}')
words = re.findall(r'ram-target site-words form=(\S+) on=(\d+) off=(\d+) delta=(-?\d+) stub_words=(\d+)', text)
assert len(words) == len(ram_forms), words
for name, on, off, delta, stub in words:
    print(f'indirect-lookup ram-target site cost: form={name} block words on={on} off={off} '
          f'delta={delta} (shared stub {stub} words, laid once per cache generation)')
print(f'indirect-lookup fixture: PASS ({len(forms)} forms x {len(groups)} case groups, retry-tail leader refusal, '
      f'xlate RAM-source lift, ram-target {len(ram_forms)} forms)')

# 1b. mutation controls for the RAM stub: each check is replaced by a NOP in turn
#     (NS_TEST_JIT_ILK_RAM_MUTANT, fixture-only) and the named negative control must turn red,
#     either by a failed check or by the process dying inside that case (a stub that followed a
#     NULL entry or chain pointer).  not_ram and incomplete are killed only by FORGED states (the
#     real memo stores class 2 only for RAM PCs; a real incomplete entry has a NULL chain_code), so
#     in production they are belts behind memo_class and chain respectively.
RAM_MUTANTS = {
    'not_ram': 'forged-not-ram', 'mask': 'mask', 'flags': 'flag', 'flush_split': 'flush',
    'xlate_req': 'unrequested', 'xlate_armed': 'unarmed-run',
    'ir': 'ir0-ir1-block', 'memo_tag': 'pr-flip', 'memo_epoch': 'epoch', 'memo_class': 'class1',
    'front_empty': 'pc-kill', 'front_pc': 'alias', 'front_key': 'remap',
    'incomplete': 'forged-incomplete', 'code': 'icbi', 'chain': 'chain-null',
    # Finding 1 (fixture drift): the stub's memo decode made to disagree with the C writer's
    # packing (class field one bit off).  With the lay-time check the stub must not be laid; with
    # the check also skipped, the real-writer case (memo written by ns_xlate_jit_fetch_class) must
    # catch it in generated code.
    'memo_decode': 'memo-layout', 'memo_decode_unchecked': 'real-writer',
    # NS_M18_NK_COPY_ACCESS: the lay-time and site-time refusal removed; the stub is laid and the
    # site emitted while custody is requested, so the nk-copy-access case must catch it.
    'nk_copy': 'nk-copy-access',
    # #3218 the IR=0 arm: each check removed in turn, the key formula one bit off, and the lay-time
    # v02.27 refusal removed.  ir0_low and ir0_range are killed only by FORGED front entries (the
    # fixture RAM holds no PC below LOW_END or outside RAM), and ir0_chain only by the hit counter
    # (the site's own CBZ x3 refuses a NULL chain entry), as for their stage-1 twins.
    'ir0_low': 'ir0-low-s1-off', 'ir0_range': 'ir0-range-above',
    'ir0_front_empty': 'ir0-pc-kill', 'ir0_front_pc': 'ir0-alias', 'ir0_front_key': 'ir0-ir1-block',
    'ir0_incomplete': 'ir0-forged-incomplete', 'ir0_code': 'ir0-icbi', 'ir0_chain': 'ir0-chain-null',
    # ir0_key keys page | 1, which is exactly the IR=1 key of TR's earlier block, so the first case to
    # see it is ir0-ir1-block (an IR=1 block taken at IR=0); the real-writer IR=0 hit comes later.
    'ir0_key': 'ir0-ir1-block', 'ir0_v0227': 'ir0-v0227',
}
for mutant, case in RAM_MUTANTS.items():
    rc, text = run({**FIXTURE, 'NS_TEST_JIT_ILK_RAM_MUTANT': mutant})
    (out / f'mutant.{mutant}.log').write_text(text)
    assert f'ram-target mutant={mutant} (expected to FAIL)' in text, (mutant, text[-2000:])
    assert '[JIT-ILOOKUP-SELFTEST] PASS\n' not in text and 'mutant run SURVIVED' not in text, (mutant, 'survived')
    first_fail = next((l for l in text.splitlines() if 'SELFTEST] FAIL reason=' in l), None)
    dead = died_in(text)
    tag = f'-{case}-'
    if first_fail is not None:
        killed_by = first_fail.split('reason=', 1)[1]
        assert tag in killed_by + '-', (mutant, 'killed by the wrong case', killed_by)
    else:
        assert dead is not None and (dead + '-').endswith(tag), (mutant, rc, dead, text[-2000:])
        killed_by = f'process died in {dead}'
    if mutant == 'memo_decode':
        assert '[JIT-ILOOKUP-RAM] WARN memo layout check failed' in text, (mutant, 'lay-time check did not refuse')
    print(f'indirect-lookup ram-target mutant {mutant}: KILLED by {killed_by}')

# 1c. #3187 RAM jump-cache hit path's #1951 icount charge: under NS_ICOUNT_EXACT=1, a taken bclr
#     that hits a RAM target (both IR=1 and IR=0) must charge the source block's instructions before
#     entering the target's chain entry so total and JIT-lane icount equal the miss + direct-target
#     path (3 + 2 = 5); dropping the charge (icount_hit mutant) must be killed by icount-hit.
rc, text = run({**FIXTURE, 'NS_ICOUNT_EXACT': '1'})
(out / 'fixture.icount.log').write_text(text)
dead = died_in(text)
assert dead is None, f'icount fixture died (rc={rc}) during case {dead}'
assert rc == 0, (rc, text[-2000:])
assert '[JIT-ILOOKUP-SELFTEST] PASS\n' in text, text[-3000:]
for f in ram_forms:
    assert f'[JIT-ILOOKUP-SELFTEST] ram-target icount form={f} ir1=5 ir0=5 miss=3 tgt=2 PASS' in text, f
    for c in ('icount-hit', 'icount-ir0-hit', 'icount-miss'):
        assert f'[JIT-ILOOKUP-SELFTEST] DONE case=ram-{f}-{c}' in text, (f, c)
print(f'indirect-lookup ram-target icount (#3187): PASS ({len(ram_forms)} forms, ir1=5 ir0=5 miss=3 tgt=2)')

rc, text = run({**FIXTURE, 'NS_ICOUNT_EXACT': '1', 'NS_TEST_JIT_ILK_RAM_MUTANT': 'icount_hit'})
(out / 'mutant.icount_hit.log').write_text(text)
assert 'ram-target mutant=icount_hit (expected to FAIL)' in text, text[-2000:]
assert '[JIT-ILOOKUP-SELFTEST] PASS\n' not in text and 'mutant run SURVIVED' not in text, 'icount_hit survived'
first_fail = next((l for l in text.splitlines() if 'SELFTEST] FAIL reason=' in l), None)
assert first_fail is not None, (rc, text[-2000:])
killed_by = first_fail.split('reason=', 1)[1]
assert '-icount-hit-' in killed_by + '-', ('icount_hit killed by wrong case', killed_by)
print(f'indirect-lookup ram-target mutant icount_hit: KILLED by {killed_by}')

# 2. refusing environments
for env in ({'NS_JIT_NO_CHAIN': '1'}, {'NS_ICOUNT_EXACT': 'verify'}, {'NS_DR_R24_RING': '1'},
            {'NS_PROBE_68K': '0x50000000'}, {'NS_JIT_INPUT_EDGE_TRACE': '1'},
            {'NS_MACHINE': 'newclassic'}):   # NewClassic: PkCountHook is per-dispatch, not masked
    key = next(iter(env))
    rc, text = run({**FIXTURE, **env})
    (out / f'refused.{key}.log').write_text(text)
    assert rc == 0, (key, rc, text[-2000:])
    assert '[JIT-ILOOKUP-SELFTEST] refused-by-environment PASS' in text, (key, text[-3000:])
    assert '[JIT-ILOOKUP-SELFTEST] PASS\n' in text, (key, text[-3000:])
    print(f'indirect-lookup refused under {key}: PASS (no site emitted)')

# 3. the shipped default (review finding 2): nothing above reads it, because the fixture sets the
#    latch itself.  A one-instruction JIT run of `blr` latches the switch from the environment:
#    unset must arm it (default ON, JIT_JUMP_CACHE_DEFAULT = 1) and "0" must disable it.  This says
#    nothing about any boot; it only pins the default and the rollback spelling.
DEFAULT_PROBE = {'NS_TEST_HEX': '4e800020', 'NS_TEST_JIT': '1'}
for value, want in ((None, '[JIT-ILOOKUP] ENABLED'), ('0', '[JIT-ILOOKUP] DISABLED')):
    env = dict(DEFAULT_PROBE)
    if value is not None:
        env['NS_JIT_JUMP_CACHE'] = value
    rc, text = run(env)
    label = 'unset' if value is None else value
    (out / f'default.{label}.log').write_text(text)
    armed = '1' if value is None else '0'
    assert want in text and f'[JIT-ILOOKUP] phase=exit armed={armed} ' in text, (label, text[-2000:])
    print(f'indirect-lookup default: NS_JIT_JUMP_CACHE={label} -> {want.split()[-1]} PASS')

# 4. the RAM-to-ROM lift's own default and rollback, the same way: unset arms it (default ON,
#    JIT_JUMP_CACHE_RAM_SRC_DEFAULT = 1); "0" disables only the lift, the jump cache stays armed.
for value, lift in ((None, '1'), ('0', '0')):
    env = dict(DEFAULT_PROBE)
    if value is not None:
        env['NS_JIT_JUMP_CACHE_RAM_SRC'] = value
    rc, text = run(env)
    label = 'unset' if value is None else value
    (out / f'default-ram-src.{label}.log').write_text(text)
    m = re.search(r'\[JIT-ILOOKUP\] phase=exit armed=1 .*? ram_src_hits=\d+ ram_src_lift=(\d) ', text)
    assert rc == 0 and m and m.group(1) == lift, (label, text[-2000:])
    print(f'indirect-lookup default: NS_JIT_JUMP_CACHE_RAM_SRC={label} -> ram_src_lift={lift} PASS')


# 5. NS_M18_NK_COPY_ACCESS from the environment (the fixture above presets the latch instead): set,
#    the RAM-target stub is never laid and the policy line says why; unset, it is laid.  Says
#    nothing about the copy-access chain itself.
for value in (None, '1'):
    env = dict(DEFAULT_PROBE)
    if value is not None:
        env['NS_M18_NK_COPY_ACCESS'] = value
    rc, text = run(env)
    label = 'unset' if value is None else value
    (out / f'nk-copy-access.{label}.log').write_text(text)
    policy = re.search(r'^\[JIT-ILOOKUP-RAM\] ram_tgt=(\d)((?: refused=\S+)?) \(', text, re.M)
    exit_line = re.search(r'^\[JIT-ILOOKUP-RAM\] phase=exit armed=(\d) sites_bclr=(\d+) .*?'
                          r'refused_nk_copy_access=\d+ .*?stub_words=(\d+) ', text, re.M)
    assert rc == 0 and policy and exit_line, (label, rc, text[-2000:])
    if value is None:
        ok = policy.group(1) == '1' and not policy.group(2) and exit_line.group(1) == '1' and int(exit_line.group(3)) > 0
    else:
        ok = (policy.group(1) == '0' and policy.group(2) == ' refused=nk_copy_access' and
              exit_line.group(1) == '0' and exit_line.group(2) == '0' and exit_line.group(3) == '0')
    assert ok, (label, policy.group(0), exit_line.group(0))
    print(f'indirect-lookup ram-target NS_M18_NK_COPY_ACCESS={label} -> ram_tgt={policy.group(1)}'
          f'{policy.group(2)} stub_words={exit_line.group(3)} PASS')


# 6. #3218 NS_JIT_JUMP_CACHE_RAM_IR0 from the environment: unset lays the IR=0 arm (default ON,
#    JIT_JUMP_CACHE_RAM_IR0_DEFAULT = 1), "0" does not, and NS_JIT_JUMP_CACHE_RAM=0 or
#    NS_M18_NK_COPY_ACCESS=1 removes it with the stub (refused=no_stub).  Says nothing about a boot.
for env_extra, want_ir0, want_refused in (({}, '1', ''), ({'NS_JIT_JUMP_CACHE_RAM_IR0': '0'}, '0', ''),
                                          ({'NS_JIT_JUMP_CACHE_RAM_IR0': 'verify'}, '1', ' mode=verify'),
                                          ({'NS_JIT_JUMP_CACHE_RAM': '0'}, '0', ' refused=no_stub'),
                                          ({'NS_M18_NK_COPY_ACCESS': '1'}, '0', ' refused=no_stub')):
    rc, text = run({**DEFAULT_PROBE, **env_extra})
    label = ','.join(f'{k}={v}' for k, v in env_extra.items()) or 'unset'
    (out / f'ram-ir0.{label}.log').write_text(text)
    policy = re.search(r'^\[JIT-ILOOKUP-RAM\] ram_ir0=(\d)((?: refused=\S+| mode=verify)?) \(', text, re.M)
    exit_line = re.search(r'^\[JIT-ILOOKUP-RAM\] phase=exit .*? stub_words=\d+ hits_ir0=\d+ .*?'
                          r'miss_ir0_chain=\d+ ir0=(\d) ir0_refused=(\S+) ', text, re.M)
    assert rc == 0 and policy and exit_line, (label, rc, text[-2000:])
    assert policy.group(1) == want_ir0 and policy.group(2) == want_refused, (label, policy.group(0))
    assert exit_line.group(1) == want_ir0, (label, exit_line.group(0))
    print(f'indirect-lookup ram-target IR=0 arm {label} -> ram_ir0={policy.group(1)}{policy.group(2)} '
          f'ir0_refused={exit_line.group(2)} PASS')

# 7. NS_JIT_JUMP_CACHE_RAM_BCCTR from the environment: unset arms it (default ON), "0" disables only
#    bcctr while keeping bclr armed, and NS_JIT_JUMP_CACHE_RAM=0 or NS_M18_NK_COPY_ACCESS=1 cascades off.
for env_extra, want_bcctr, want_refused in (({}, '1', ''), ({'NS_JIT_JUMP_CACHE_RAM_BCCTR': '0'}, '0', ''),
                                            ({'NS_JIT_JUMP_CACHE_RAM': '0'}, '0', ' refused=ram_off'),
                                            ({'NS_M18_NK_COPY_ACCESS': '1'}, '0', ' refused=nk_copy_access')):
    rc, text = run({**DEFAULT_PROBE, **env_extra})
    label = ','.join(f'{k}={v}' for k, v in env_extra.items()) or 'unset'
    (out / f'ram-bcctr.{label}.log').write_text(text)
    policy = re.search(r'^\[JIT-ILOOKUP-RAM\] ram_bcctr=(\d)((?: refused=\S+)?) \(', text, re.M)
    exit_line = re.search(r'^\[JIT-ILOOKUP-RAM\] phase=exit .*? ir0=\d ir0_refused=\S+ bcctr_armed=(\d) '
                          r'sites_bcctr=\d+ bcctr_refused_switch=\d+ ', text, re.M)
    assert rc == 0 and policy and exit_line, (label, rc, text[-2000:])
    assert policy.group(1) == want_bcctr and policy.group(2) == want_refused, (label, policy.group(0))
    assert exit_line.group(1) == want_bcctr, (label, exit_line.group(0))
    print(f'indirect-lookup ram-target bcctr {label} -> ram_bcctr={policy.group(1)}{policy.group(2)} '
          f'bcctr_armed={exit_line.group(1)} PASS')

# 8. #36 Item 10.1: NS_JIT_JUMP_CACHE_RAM_FLAT=0 rollback passes the full fixture and produces
#    a strictly longer straight-line IR=1 hit path than the default flat stub.
rc_leg, text_leg = run({**FIXTURE, 'NS_JIT_JUMP_CACHE_RAM_FLAT': '0'})
(out / 'fixture.ram-flat-0.log').write_text(text_leg)
assert rc_leg == 0 and '[JIT-ILOOKUP-SELFTEST] PASS\n' in text_leg, (rc_leg, text_leg[-2000:])
assert '[JIT-ILOOKUP-RAM] ram_flat=0 (NS_JIT_JUMP_CACHE_RAM_FLAT, #36; env)' in text_leg, text_leg[-2000:]
leg_words = re.findall(r'ram-target ir0 (ir0-\S+) stub_words on=(\d+) off=(\d+) hit_words ir1=(\d+) ir0=(\d+)', text_leg)
assert len(leg_words) == 2 * len(ram_forms), leg_words
flat_h1, leg_h1 = int(ir0_words[0][3]), int(leg_words[0][3])
assert flat_h1 < leg_h1 - 15, (flat_h1, leg_h1)
print(f'indirect-lookup ram-target flat=0 rollback: PASS (IR=1 straight-line hit words flat={flat_h1} vs legacy={leg_h1})')
