#!/usr/bin/env python3
"""#2975: a host quit or Cuda POWERDOWN during a nested execute(). Asset-free, no boot.

The private NS_TEST_HOST_QUIT_DEPTH fixture (sheepshaver_glue.cpp ns_test_host_quit_depth)
runs a nested routine through the real execute_macos_code()/execute_ppc() and execute() one
level below a stand-in outer level, with the request made by the real RequestHostForceQuit()
or the real Cuda system-control path, before the nested entry or from another thread while the
routine is mid-way.  Each case must show: the nested routine completed (result written, loop
finished, r1 restored), and the outer level's next poll unwinds.  A no-request control must not
unwind.  The fixed build adds the flag-rule cases (park at depth > 1, re-raise on return to
depth 1, honour and clear at depth 1) and the JIT block-entry poll case.
No guest, ROM or media; says nothing about how often a boot is at depth > 1 when a quit
arrives (the default-off [EXEC-DEPTH] receipt counts that).
"""
import argparse, os, re, subprocess, tempfile
from pathlib import Path

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--binary', type=Path, required=True)
a = p.parse_args()
out = Path(tempfile.mkdtemp(prefix='host-quit-depth-'))
prefs = out / 'private.prefs'
prefs.write_text('nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n')
(out / 'home').mkdir()
env = {k: v for k, v in os.environ.items() if not k.startswith('NS_')}
env.update(HOME=str(out / 'home'), NS_USE_JIT='0', NS_TEST_DUMP='1', NS_TEST_HEX='60000000',
           NS_TEST_JIT='1', NS_TEST_HOST_QUIT_DEPTH='1')
q = subprocess.run([str(a.binary.resolve()), '--config', str(prefs)], env=env,
                   capture_output=True, text=True, timeout=120)
text = q.stdout + q.stderr
(out / 'fixture.log').write_text(text)
fails = [l for l in text.splitlines() if 'SELFTEST] FAIL' in l]
assert q.returncode == 0, (q.returncode, fails or text[-2000:])
assert '[HOST-QUIT-DEPTH-SELFTEST] PASS\n' in text, fails or text[-3000:]
cases = ('control-no-request', 'host-pre-macos-code', 'host-pre-ppc', 'cuda-pre-macos-code',
         'host-thread-mid-routine')
rules = ('rule-producers-set-terminal-bit', 'rule-depth1-honours-once', 'rule-deeper-parks-then-reraises',
         'rule-deeper-exec-return-still-returns', 'never-returns-two-requests',
         'never-returns-three-deep-three-requests', 'jit-entry-poll')
for c in cases + rules:
    assert f'[HOST-QUIT-DEPTH-SELFTEST] case={c} PASS' in text, c
for c in cases:
    m = re.search(r'case=' + re.escape(c) + r' result=([0-9a-f]{8}) r4=(\d+) r1_delta=(-?\d+)', text)
    assert m and m.groups() == ('00001234', '65536', '0'), ('nested routine did not complete', c, m and m.groups())
# The block-entry poll stays one AND; its immediate is {0..3, 31} (N=0 immr=1 imms=4).
m = re.search(r'entry-poll and=([0-9a-f]{8})', text)
assert m and int(m.group(1), 16) & 0xfffffc00 == 0x12011000, ('entry poll AND encoding', m and m.group(1))
and_word = m.group(1)
# Counters as the fixture's own process saw them (4 nested request cases + the rule cases).
m = re.search(r'counters parked=(\d+) reraised=(\d+) honoured=(\d+)', text)
assert m and tuple(map(int, m.groups())) == (6, 6, 7), ('terminal-unwind counters', m and m.groups())
print(f'host-quit-depth fixture: PASS ({len(cases)} nested cases, {len(rules)} rule cases, '
      f'entry-poll AND={and_word}); log {out / "fixture.log"}')


# Placement (source text): every producer that used to set SPCFLAG_CPU_EXEC_RETURN
# asynchronously now goes through ns_request_cpu_exec_return(), which sets the terminal bit.
def strip_comments(t):
    t = re.sub(r'/\*.*?\*/', '', t, flags=re.S)
    return re.sub(r'//[^\n]*', '', t)


src = Path(__file__).resolve().parent.parent / 'src'
gl = strip_comments((src / 'kpx_cpu/sheepshaver_glue_internal.h').read_text())
lc = strip_comments((src / 'Unix/unix_lifecycle.cpp').read_text())
bw = strip_comments((src / 'Unix/newworld_bus_wiring.cpp').read_text())
assert re.search(r'void request_exec_return\(\)\s*\{\s*spcflags\(\)\.set\(SPCFLAG_CPU_TERMINAL_UNWIND\);\s*\}', gl), \
    'request_exec_return must set SPCFLAG_CPU_TERMINAL_UNWIND'
i = lc.index('void RequestHostForceQuit(void)')
assert 'ns_request_cpu_exec_return();' in lc[i:lc.index('\n}\n', i)], 'RequestHostForceQuit must request the unwind'
i = bw.index('static void cuda_system_control_adapter(void *, uint8 command)')
assert 'ns_request_cpu_exec_return();' in bw[i:bw.index('\n}\n', i)], 'Cuda adapter must request the unwind'
print('host-quit-depth placement: PASS (host quit and Cuda adapter use the terminal-unwind request)')
