#!/usr/bin/env python3
"""#2985: cross-thread stop requests while exit_emul_ppc() deletes the CPU. Asset-free, no boot.

The private NS_TEST_CPU_LIFETIME fixture (sheepshaver_glue.cpp ns_test_cpu_lifetime) runs the
real exit_emul_ppc() on the harness CPU while a second thread calls every cross-thread entry
point that reaches the CPU object (stop requests, the interrupt kick, the other request seams
and the device-model accessors).  A test-only hook inside exit_emul_ppc() pins the interleaving,
so the race is reproduced by construction rather than by timing:

  window  the second thread calls at a point after the delete; no call may reach the object.
  hold    the second thread holds an NsCpuRef from before teardown starts; teardown must hide
          the CPU from new callers at once but must not delete it until the holder lets go.
  ordering  a guard paused between counting itself and reading the pointer (test-only hook,
          template parameter; product code has no hook): teardown must wait for it and it must
          read NULL.  Swapping the two steps deletes the CPU under the paused caller.
  bound   a caller that does not leave the guard: teardown's wait ends at the (test-shortened)
          bound with one [CPU-LIFETIME] REFUSED line and the object is leaked, not deleted.  The
          delete and leak branches fire distinct hook points, so the plain arm tells a leak from
          a delete; the wait must back off into sleeps rather than spin (#2985 residue).
  cycle   exit_emul_ppc -> the construction step init_emul_ppc uses -> ... twice (the
          warm-restart shape without a ROM): each new CPU must be published to other threads.
  fatal   exit_emul_ppc_fatal() called from a non-owner (crash-handling) thread while another
          thread holds an NsCpuRef (#3018 item 1): must unpublish s_cpu_shared immediately
          (ns_cpu_fault_snapshot() == NULL), return without the 5 s quiesce stall, leave the
          CPU object allocated (held NsCpuRef still accesses a live object under libgmalloc),
          and emit 0 NS_CPU_THREAD_ASSERT violations.

One more case checks the other end of the object's life, and runs only under libgmalloc:
  cold-reservation  libgmalloc fills every new block with 0xAA, so a CPU register that
          init_registers() forgets starts as 0xaaaaaaaa.  The interpreter then runs stwcx. to that
          address before any lwarx: it must fail (CR0[EQ] clear) and store nothing.  With the
          reservation left uninitialised it stores through the garbage address and the process dies.
          A normal lwarx/stwcx. pair under the same allocator is the positive control.
          Interpreter only: compiled stwcx. tests bit 0 of the flag, which 0xAA leaves clear.

Each mode runs twice: plain (the in-band witness is the calls' own return values) and under
macOS libgmalloc, where touching freed memory faults, so a void producer that calls through the
deleted object kills the process.  No guest, ROM or media; says nothing about how often a request
lands in the window during a boot.

Thread-identity check (#2985 residue, #3018 item 3): a release binary must NOT contain the
NS_CPU_THREAD_ASSERT code (marker string absent).  With --expect-thread-assert the binary must
be a -DNS_CPU_THREAD_ASSERT=1 build: every mode must exercise multiple CPU-thread-owned entry
points (not only exit_emul_ppc) and report checks > 0 and violations = 0 (including fatal).

Then the source placement check (below): see its comment for what it does and does not see.
"""
import argparse, os, re, subprocess, sys, tempfile
from pathlib import Path

GMALLOC = '/usr/lib/libgmalloc.dylib'
MODES = ('window', 'hold', 'ordering', 'bound', 'cycle', 'fatal')
THREAD_ASSERT_MARKER = b'[CPU-THREAD-ASSERT]'
EXERCISED_THREAD_ASSERT_FNS = (
    'FlushCodeCache',
    'SheepExcDeliverPending',
    'SheepExcDeliverExtInjection',
    'SheepExcDeliverDecInjection',
    'ns_chrp_transition_later_from_glue',
)

p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
p.add_argument('--binary', type=Path)
p.add_argument('--no-gmalloc', action='store_true', help='skip the libgmalloc arm')
p.add_argument('--placement-only', action='store_true', help='run only the source checks')
p.add_argument('--expect-thread-assert', action='store_true',
               help='the binary is a -DNS_CPU_THREAD_ASSERT=1 build: require its witness')
p.add_argument('--source', type=Path, help='glue source to check (default: this checkout)')
a = p.parse_args()

if not a.placement_only:
    assert a.binary, '--binary is required unless --placement-only'
    blob = a.binary.read_bytes()
    if a.expect_thread_assert:
        assert THREAD_ASSERT_MARKER in blob, 'binary was not built with -DNS_CPU_THREAD_ASSERT=1'
    else:
        # Zero product cost is a compile-time guard; this pins it: a release build that carries
        # the check (for example NS_CPU_THREAD_ASSERT defaulting to 1) fails here.
        assert THREAD_ASSERT_MARKER not in blob, \
            'release binary contains the NS_CPU_THREAD_ASSERT code; it must compile to nothing'
        print('cpu-lifetime release-binary: PASS (no NS_CPU_THREAD_ASSERT code)')
    out = Path(tempfile.mkdtemp(prefix='cpu-lifetime-'))
    prefs = out / 'private.prefs'
    prefs.write_text('nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n')
    (out / 'home').mkdir()
    base = {k: v for k, v in os.environ.items() if not k.startswith('NS_') and not k.startswith('DYLD_')}
    base.update(HOME=str(out / 'home'), NS_USE_JIT='0', NS_TEST_DUMP='1', NS_TEST_HEX='60000000')

    arms = [('plain', {})]
    if not a.no_gmalloc:
        if sys.platform != 'darwin':
            print('cpu-lifetime: skipping libgmalloc arm (--no-gmalloc default on non-Darwin; libgmalloc is Darwin-only)', flush=True)
        else:
            assert Path(GMALLOC).exists(), f'{GMALLOC} missing; rerun with --no-gmalloc and say so'
            arms.append(('gmalloc', {'DYLD_INSERT_LIBRARIES': GMALLOC}))

    for mode in MODES:
        for arm, extra in arms:
            env = dict(base, NS_TEST_CPU_LIFETIME=mode, **extra)
            q = subprocess.run([str(a.binary.resolve()), '--config', str(prefs)], env=env,
                               capture_output=True, text=True, timeout=300)
            text = q.stdout + q.stderr
            log = out / f'{mode}-{arm}.log'
            log.write_text(text)
            if arm == 'gmalloc':
                assert 'GuardMalloc[' in text, ('libgmalloc was not loaded', log)
            fails = [l for l in text.splitlines() if 'SELFTEST] case=' in l and ' FAIL ' in l]
            assert q.returncode == 0, (mode, arm, 'process died or failed', q.returncode, fails, str(log))
            assert f'[CPU-LIFETIME-SELFTEST] case={mode} PASS' in text, (mode, arm, fails or text[-2000:])
            assert '[CPU-LIFETIME-SELFTEST] PASS\n' in text, (mode, arm, str(log))
            if mode == 'bound':   # the receipt a reader of a stuck teardown relies on
                assert '[CPU-LIFETIME] REFUSED delete: 1 cross-thread caller(s) still inside NsCpuRef after 300 ms' in text, \
                    (mode, arm, 'refusal receipt missing', str(log))
                m = re.search(r'case=bound .*deleted_hook=(\d+) leaked_hook=(\d+) .*wait_sleeps=(\d+)', text)
                assert m and m.groups()[:2] == ('0', '1') and int(m.group(3)) > 0, \
                    (mode, arm, 'bound must report leaked (not deleted) and a sleeping wait', str(log))
            if mode == 'fatal':   # #3018 item 1: unpublish immediately, no quiesce stall, no delete
                assert '[CPU-LIFETIME] REFUSED delete:' not in text, \
                    (mode, arm, 'fatal teardown must not enter quiesce refusal', str(log))
                m = re.search(
                    r'case=fatal waited_ms=(\d+) snap_null=(\d+) unpublished=(\d+) '
                    r'deleted_hook=(\d+) leaked_hook=(\d+) new_caller_reached=(\d+) '
                    r'req_after=(\d+) used_after_teardown=(\d+)',
                    text,
                )
                assert m and int(m.group(1)) < 500 and m.groups()[1:] == ('1', '1', '0', '0', '0', '0', '1'), \
                    (mode, arm, 'fatal teardown receipt mismatch', m.groups() if m else None, str(log))
            note = ''
            if a.expect_thread_assert:
                s = re.findall(r'\[CPU-THREAD-ASSERT\] summary checks=(\d+) violations=(\d+)', text)
                assert s, (mode, arm, 'thread-assert build printed no summary', str(log))
                checks, viol = map(int, s[-1])
                v = [l for l in text.splitlines() if 'CPU-THREAD-ASSERT] VIOLATION' in l]
                assert checks > 0, (mode, arm, 'thread assert never ran (no witness)', str(log))
                assert '[CPU-THREAD-ASSERT] positive-control owner=1 foreign=0' in text, \
                    (mode, arm, 'thread assert cannot tell the owner from another thread', str(log))
                assert viol == 0, (mode, arm, 'CPU-thread-only function ran on another thread', v, str(log))
                seen_fns = dict(re.findall(r'\[CPU-THREAD-ASSERT\] entry fn=(\w+) checks=(\d+)', text))
                expected_fns = list(EXERCISED_THREAD_ASSERT_FNS) + ([] if mode == 'fatal' else ['exit_emul_ppc'])
                missing = [fn for fn in expected_fns if int(seen_fns.get(fn, '0')) < 1]
                assert not missing, (mode, arm, 'missing exercised thread-assert entries', missing, seen_fns, str(log))
                note = f' thread-assert checks={checks} fns={len(seen_fns)} violations=0'
            print(f'cpu-lifetime {mode}/{arm}: PASS{note}; log {log}')

    for arm, extra in arms:
        if arm != 'gmalloc':
            continue   # only this allocator makes the starting bytes known
        # stwcx. r3,0,r4 / mfcr r5, and the same behind lwarx r6,0,r4. 0x10001000 is harness RAM.
        for case, code, ea, want_eq in (
                ('cold-reservation', '7c60212d 7ca00026', 0xaaaaaaaa, 0),
                ('cold-reservation-control', '7cc02028 7c60212d 7ca00026', 0x10001000, 1)):
            gprs = [0] * 32
            gprs[3], gprs[4] = 0x11223344, ea
            env = dict(base, NS_TEST_HEX=code, NS_TEST_INIT=' '.join(f'{g:08x}' for g in gprs),
                       MALLOC_FILL_SPACE='1', **extra)
            q = subprocess.run([str(a.binary.resolve()), '--config', str(prefs)], env=env,
                               capture_output=True, text=True, timeout=300)
            text = q.stdout + q.stderr
            log = out / f'{case}-{arm}.log'
            log.write_text(text)
            assert 'GuardMalloc[' in text, ('libgmalloc was not loaded', str(log))
            assert q.returncode == 0, (case, arm, 'process died: stwcx. used an uninitialised '
                                       'reservation', q.returncode, str(log))
            m = re.search(r'REGDUMP:.* GPR5=([0-9a-f]{8})', text)
            assert m, (case, arm, 'no REGDUMP', str(log))
            got = (int(m.group(1), 16) >> 29) & 1
            assert got == want_eq, (case, arm, f'CR0[EQ]={got}, want {want_eq}', str(log))
            print(f'cpu-lifetime {case}/{arm}: PASS CR0[EQ]={got}; log {log}')


# Placement (source text), #2985 follow-up, hardened by the #2985 residue and #3018.
#
# The behavioural arms cannot see a NEW caller that skips the guard, so this reads
# sheepshaver_glue.cpp (ppc_cpu is file-static: no other file can name it) plus sibling
# production sources under SheepShaver/src and shared/ for cross-file crash-path reachability.
# It is a brace-, bracket- and lambda-aware scanner over comment-, string- and
# preprocessor-stripped text, not a full C++ compiler front-end.  It fails on:
#   (1) a use of the plain ppc_cpu in a function outside RAW_ALLOWED (class member functions are
#       named Class::member);
#   (2) any preprocessor line naming ppc_cpu (directly or via `##` token pasting), any
#       in-file `##` macro invocation whose pasted arguments form ppc_cpu, and any file-scope
#       use other than the one definition (a file-scope reference or pointer alias);
#   (3) the bare pointer escaping: only a NULL test (the CONDITION of a ternary, or an operand
#       of ! == != && ||; a ternary's value arms are not tests), a member access, a non-static
#       local copy (followed within its lexical block: storing it into a global/static, chaining
#       it into another copy, passing it to an unallowlisted callee/thread, taking an interior
#       address via unary `&` or `std::addressof`, or capturing/using it in a lambda including
#       C++14 braced capture initializers is refused by rule local-copy-escapes), an assignment
#       in ASSIGN_ALLOWED, the delete in exit_emul_ppc and a call argument to a function in
#       ESCAPE_ALLOWED are accepted; an address-of, a reference binding, a static or non-local
#       copy, a ternary arm, a cast, a return of the pointer, and any interior pointer
#       (&ppc_cpu->field, &alias->field, std::addressof(ppc_cpu->field), or
#       std::addressof(alias->field), whether assigned, returned, or passed to a call/thread)
#       are refused;
#   (4) a lambda body that names it (including lambdas with braced capture initializers), and a
#       function that names it being passed as a thread start routine (std::thread,
#       pthread_create, std::async, dispatch_async, dispatch_async_f) either directly or through
#       a transitively tainted function-pointer variable; plus any indirect/unresolved
#       function-pointer variable passed to pthread_create, std::thread, std::async, or
#       dispatch_async_f;
#   (5) sigsegv_handler naming it at all (it must use its one ns_cpu_fault_snapshot() copy, a
#       read of the published copy, and hand it to dump_registers_of/dump_log_of); the handler
#       failing to guard `cpu == NULL` (or `!cpu`) before any unguarded dereference, calling
#       QuitEmulator/QuitEmulatorFatalFault/dumps on that branch, or failing to return
#       SIGSEGV_RETURN_FAILURE unconditionally on that branch (rule handler-null-branch, #3018
#       item 2); the handler exiting fatal faults via QuitEmulator() instead of
#       QuitEmulatorFatalFault() (rule handler-fatal-teardown, #3018 item 1); main_unix.cpp's
#       QuitEmulatorFatalFault()/Quit() failing to arm s_quit_fatal_fault and route to
#       exit_emul_ppc_fatal() (rule fatal-teardown-routing, #3018 item 3); exit_emul_ppc_fatal
#       failing to unpublish via ns_cpu_unpublish_for_fault() or touching quiesce/delete/
#       NS_ASSERT_CPU_THREAD/ppc_cpu (rule fatal-teardown-shape, #3018 item 1); and the handler,
#       or any function it reaches by direct call within sheepshaver_glue.cpp OR across sibling
#       production sources under SheepShaver/src and shared/, taking NsCpuRef or calling the
#       teardown wait (rule handler-counted-guard, modulo explicit reviewed exemptions in
#       CRASH_PATH_GUARD_EXEMPT);
#   (6) the structural pins kept from #3004 (guard counts before it reads; teardown unpublishes,
#       waits with a bound and backoff, deletes only when clear; init publishes through the
#       shared step; the cross-thread entry points take NsCpuRef) and the thread-assert entry
#       points listed in CPU_THREAD_ASSERTED.
# Each rule has an in-band control: SELF_TESTS injects one bypass per rule into the real text
# and requires the check to refuse it, so a rule that stops firing fails here.
# STILL NOT SEEN (honest limits of a lexical/regex static scan without a full C++ AST):
#   - whether an allowlisted function is really only called on the CPU thread at run time
#     (NS_CPU_THREAD_ASSERT builds verify the listed entry points at run time; the rest and
#     unexercised paths are checked only by reading);
#   - a macro or token-pasting alias defined in an included header (macros are checked within
#     sheepshaver_glue.cpp only);
#   - a thread started through a custom wrapper function this scan does not know;
#   - braces unbalanced by #if branches, which can attribute a use to the wrong function (both
#     branches are scanned as one text);
#   - indirect calls (function pointers / virtual dispatch) on the crash path, or callees in
#     external/system libraries or platform TUs outside the scanned SheepShaver/src + shared set.
def strip_comments(t):
    """Blank comments, string, raw-string and character literals in ONE left-to-right pass
    (the earliest token wins).  Separate regex passes let a quote inside a char literal ('"')
    pair with the next string's quote and swallow real code between them (#3015 review,
    bypass B5b).  Newlines are kept so line numbers stay right."""
    def blank(m):
        tok = m.group(0)
        keep = '\n' * tok.count('\n')
        if tok.startswith('/'):
            return keep
        return ("''" if tok.endswith("'") else '""') + keep
    return LEXEME.sub(blank, t)


LEXEME = re.compile(r'//[^\n]*|/\*.*?\*/'
                    r'|(?<![\w])(?:u8|[uUL])?R"([^()\\ \n]{0,16})\(.*?\)\1"'
                    r'|(?<![\w])(?:u8|[uUL])?"(?:\\.|[^"\\\n])*"'
                    r"|(?<![\w])(?:u8|[uUL])?'(?:\\.|[^'\\\n])*'", re.S)
PP_LINE = re.compile(r'^[ \t]*#(?:[^\n]*\\\n)*[^\n]*', re.M)

# A new entry needs reviewer sign-off: each one asserts, from reading code, that the function
# can never run concurrently with exit_emul_ppc() on another thread.  State that reason here;
# an empty reason fails the check.
RAW_ALLOWED = {
    'ns_cpu_install': 'the one place a CPU is published',
    'init_emul_ppc': 'CPU thread, before guest execution',
    'emul_ppc': 'CPU thread',
    'exit_emul_ppc': 'CPU thread, after execute() returned; withdraws first',
    'HandleInterrupt': 'CPU thread (check_spcflags)',
    'Execute68k': 'CPU thread (runs guest code)',
    **{f'call_macos{n}': 'CPU thread (runs guest code)' for n in ('', 1, 2, 3, 4, 5, 6, 7)},
    'NksNativeOpScope::NksNativeOpScope': 'CPU thread (native-op thunk scope)',
    'SheepExcDeliverPending': 'CPU thread (exception delivery)',
    'SheepExcDeliverExtInjection': 'CPU thread (exception delivery)',
    'SheepExcDeliverDecInjection': 'CPU thread (exception delivery)',
    'SheepExcProgramShim': 'CPU thread (program shim)',
    'ns_chrp_transition_later_from_glue': 'CPU thread (glue caller)',
    'ns_pcdiag_registers': 'CPU thread (EmulOp diagnostic)',
    'ns_pcdiag_row': 'CPU thread (EmulOp diagnostic)',
    'ns_process_census_diag_begin': 'CPU thread (emul_op.cpp census)',
    'ns_process_census_diag_block': 'CPU thread (dispatch loop)',
    'ns_process_census_diag_instruction': 'CPU thread (dispatch loop)',
    'ns_m18_dispatch_trace': 'CPU thread (called from generated code)',
    'ns_m18_systask_shim': 'CPU thread (execute seam)',
    'ns_m18_emulop_fline_bridge': 'CPU thread (EmulOp)',
    'ns_m18_v0213_interrupt_attach': 'CPU thread (EmulOp)',
    'ns_m18_nrlib_pef_finalize': 'CPU thread (EmulOp)',
    'ns_cpu_clear_plain_for_test': 'opcode harness (single thread)',
    'ns_cpu_both_views_null_for_test': 'opcode harness fixture',
    'ns_cpu_is_published_for_test': 'opcode harness fixture',
    'ns_cpu_plain_is_null_for_test': 'opcode harness fixture',
}
# Corrected by the #2985 residue: dump_registers/dump_log were listed as "CPU thread", but
# sigsegv_handler calls them on whichever thread serves the fault.  They no longer name the
# pointer: the handler passes its snapshot to dump_registers_of/dump_log_of, and the monitor
# wrappers take ns_cpu_fault_snapshot().  sigsegv_handler itself is no longer allowlisted.
ASSIGN_ALLOWED = {'ns_cpu_install', 'exit_emul_ppc', 'ns_cpu_clear_plain_for_test'}
# Calls that receive the bare pointer value; each is synchronous and keeps no copy.
ESCAPE_ALLOWED = {
    's2b_publish_trampoline_launch_translation': 'synchronous, from init_emul_ppc before guest execution',
}
# Functions the crash handler reaches that may take NsCpuRef or branch to non-fatal teardown
# anyway, each with an explicit reviewer-signed reason.  A new entry needs reviewer sign-off,
# like RAW_ALLOWED; an empty reason or an unreachable stale entry fails the check.
CRASH_PATH_GUARD_EXEMPT = {
    'QuitEmulatorFatalFault': (
        'sets s_quit_fatal_fault=true before calling Quit(), which routes to '
        'exit_emul_ppc_fatal() instead of exit_emul_ppc() (pinned by fatal-teardown-routing)'
    ),
    'mmio_pc_trace_emit': (
        'opt-in NS_MMIO_PC_TRACE diagnostic print on recoverable MMIO faults '
        '(MMIOMachFaultDispatch); inactive unless armed'
    ),
    'vm_do_get_real_address_intent': (
        'recoverable ns_m18_edp_fastmem_dispatch backing-RAM lookup while CPU thread '
        'executes guest code; never runs on fatal teardown'
    ),
}
CROSS_FILE_EXCLUDE = (
    '/Windows/', '/BeOS/', '/emul_ppc/', '/Linux/', '/FreeBSD/', '/NetBSD/',
    '/Solaris/', '/IRIX/', '/EthernetDriver/', '/test', '_test.', '-test.',
    'test_', '/bench', '/jit-test/',
)
CALL_KEYWORDS = frozenset((
    'if', 'for', 'while', 'switch', 'sizeof', 'return', 'defined',
    'static_cast', 'reinterpret_cast', 'const_cast', 'dynamic_cast',
    'alignof', 'decltype', 'catch', 'throw',
))
# Functions that call NS_ASSERT_CPU_THREAD() (debug builds).  Chosen as entry points that are
# not per-instruction or per-block: the census and dispatch-trace hooks are left out.
CPU_THREAD_ASSERTED = ('emul_ppc', 'exit_emul_ppc', 'HandleInterrupt', 'Execute68k',
                       *(f'call_macos{n}' for n in ('', 1, 2, 3, 4, 5, 6, 7)), 'FlushCodeCache',
                       'SheepExcDeliverPending', 'SheepExcDeliverExtInjection',
                       'SheepExcDeliverDecInjection', 'SheepExcSyscallShim', 'SheepExcProgramShim',
                       'ns_chrp_transition_later_from_glue')
CROSS_THREAD = ('NsDisplayResizeOuterDepth', 'ns_request_jit_sfx_capsule', 'ns_request_cpu_exec_return',
                'ns_request_cpu_clock_checkpoint', 'ns_request_cpu_virt_events',
                'ns_request_jit_profile_phase', 'ns_request_cpu_state_snapshot', 'ns_m18_guest_pc_68k',
                'ns_m18_guest_pc_ppc', 'ns_m18_guest_lr_ppc', 'ns_m18_guest_msr_ppc', 'ns_detlog_cpu_here',
                'ns_m18_v0213_irq_cell', 'ns_m18_cpu_execute_depth', 'ns_m18_usb_guest_gpr',
                'SheepJitFlushRequest', 'TriggerInterrupt', 'TriggerInterruptBackstop',
                'ns_dump_registers_json',
                'ns_cpu_guest_pc_or_zero',
                'FlushCodeCache')
DEFINITION = re.compile(r'static\s+sheepshaver_cpu\s*\*\s*ppc_cpu\s*=\s*NULL\s*;')
LAMBDA_TAIL = re.compile(r'\[(?:[^\[\];]|\{[^{};]*\})*\]\s*(?:\((?:[^()]|\([^()]*\))*\))?\s*(?:mutable\b\s*)?'
                         r'(?:noexcept\b\s*)?(?:->\s*[\w:<>,\s*&]+?)?\s*$')
THREAD_START = re.compile(r'\b(?:std::thread|std::async|pthread_create|dispatch_async(?:_f)?)\b')


def fn_name(h):
    depth = 0
    for i, c in enumerate(h):
        if c == '(' and depth == 0:
            m = re.search(r'(~?[A-Za-z_][\w:]*)\s*$', h[:i])
            return m.group(1) if m else '<anonymous>'
        depth += c == '('
        depth -= c == ')'
    return '<anonymous>'


def scan(gl, bodies=None):
    """Each ppc_cpu use as (offset, function or '<file-scope>', in_lambda).  With a dict in
    `bodies`, also record each top-level function body as name -> [(start, end), ...]."""
    uses, pending, stack, hdr, bracket_depth = [], [], [], 0, 0
    opened = []
    for m in re.finditer(r'[{};\[\]]|\bppc_cpu\b', gl):
        tok, pos = m.group(0), m.start()
        if tok == 'ppc_cpu':
            pending.append(pos)
            continue
        if tok == '[':
            bracket_depth += 1
            continue
        if tok == ']':
            bracket_depth = max(0, bracket_depth - 1)
            continue
        if tok == '{':
            if bracket_depth > 0:
                stack.append(('cap-init', ''))
                continue
            h = ' '.join(gl[hdr:pos].split())
            if any(k in ('fn', 'block', 'lambda') for k, _ in stack):
                stack.append(('lambda' if LAMBDA_TAIL.search(h) else 'block', ''))
            elif stack and stack[-1][0] == 'init':
                stack.append(('init', ''))
            elif re.search(r'\bnamespace\b', h) or re.fullmatch(r'(?:.*\s)?extern\s*""', h):
                stack.append(('ns', ''))
            elif '(' in h and not re.search(r'=\s*$', h):
                cls = [n for k, n in stack if k == 'class']
                name = fn_name(h)
                stack.append(('fn', '::'.join(cls + [name]) if cls and '::' not in name else name))
                opened.append((len(stack), stack[-1][1], pos))
            elif re.search(r'\b(?:struct|class|union)\s+(\w+)[^()=]*$', h):
                stack.append(('class', re.search(r'\b(?:struct|class|union)\s+(\w+)[^()=]*$', h).group(1)))
            else:
                stack.append(('init', ''))
        elif tok == '}' and stack:
            if stack[-1][0] == 'cap-init':
                stack.pop()
                continue
            if opened and opened[-1][0] == len(stack):
                _, name, start = opened.pop()
                if bodies is not None:
                    bodies.setdefault(name, []).append((start, pos))
            stack.pop()
        for q in pending:   # a use belongs to the scope its statement or header opened into
            fns = [n for k, n in stack if k == 'fn']
            uses.append((q, fns[-1] if fns else '<file-scope>', any(k == 'lambda' for k, _ in stack)))
        pending, hdr = [], pos + 1
    return uses


def _is_unary_amp(before):
    """True when `before` ends with unary address-of `&` (possibly followed by one or more
    grouping `(` and possibly preceded by a C-style cast `(T)`), rather than binary `&`."""
    m_amp = re.search(r'(?<!&)&(?:\s*\()*\s*$', before)
    if not m_amp:
        return False
    pre = before[:m_amp.start()].rstrip()
    if not pre:
        return True
    if pre[-1] == ']':
        return False
    if re.search(r'[A-Za-z0-9_]$', pre):
        return bool(re.search(r'\b(?:return|case|throw)$', pre))
    if pre[-1] == ')':
        depth, open_idx = 0, -1
        for i in range(len(pre) - 1, -1, -1):
            if pre[i] == ')':
                depth += 1
            elif pre[i] == '(':
                depth -= 1
                if depth == 0:
                    open_idx = i
                    break
        if open_idx == -1:
            return True   # unclosed group before `&`: fail closed
        before_paren = pre[:open_idx].rstrip()
        if re.search(r'[A-Za-z0-9_]$', before_paren) and \
                not re.search(r'\b(?:return|case|throw)$', before_paren):
            return False  # call result like `foo() & ppc_cpu->msr()`
        inside = pre[open_idx + 1:-1].strip()
        if not inside or re.search(r'[+\-/%|^!?,;=]|&&|\|\||<<|>>|\b[0-9]', inside):
            return False  # parenthesized expression like `(a | b) & ppc_cpu->msr()`
        return True       # C-style cast like `(void *)&...` or `(uintptr_t)&...`
    return True


def classify(gl, pos, fn, ident_len=7, allow_local_copy=True):
    """What one bare use does with the pointer; None if it is not an accepted shape."""
    after, before = gl[pos + ident_len:pos + ident_len + 80], gl[max(0, pos - 120):pos]
    if re.match(r'\s*->', after):
        # &ppc_cpu->field or std::addressof(ppc_cpu->field) keeps an interior pointer into the
        # CPU object past teardown (#3015 review bypass B17; #3018 item 3: refuse any unary &
        # or addressof, including plain assignment, C-style casts, multi-paren grouping,
        # call/thread arguments, and returns, while allowing binary bitwise &).
        if _is_unary_amp(before) or re.search(r'\baddressof\s*\(\s*(?:\(\s*)*$', before):
            return None
        return 'member'
    # A NULL test is only the CONDITION of a ternary (`ppc_cpu ? a : b`) or an operand of
    # ! == != && ||.  A ternary's value arms are not tests (#3015 review, bypasses B8, B16,
    # B16b, B18: `g = ppc_cpu ? ppc_cpu : NULL` copied the pointer out); they fall through to
    # the escape rules below.
    if re.match(r'\s*(?:==|!=|\?|&&|\|\|)', after) or re.search(r'(?:!|&&|\|\||==|!=)\s*$', before) \
            or (re.search(r'\b(?:if|while)\s*\(\s*$', before) and re.match(r'\s*\)', after)):
        return 'test'
    if re.match(r'\s*=(?!=)', after):
        return 'assign'
    if re.search(r'\bdelete\s+$', before):
        return 'delete' if (allow_local_copy and fn == 'exit_emul_ppc') else None
    stmt = re.split(r'[;{}]', before)[-1]
    if allow_local_copy and \
            re.search(r'(?:^|[\s(])[A-Za-z_][\w:]*\s*\*\s*(?:const\s+)?\w+\s*=\s*$', stmt) and \
            re.match(r'\s*;', after) and not re.search(r'\b(?:static|extern|thread_local)\b', stmt) and fn != '<file-scope>':
        return 'local-copy'
    if re.search(r'[(,]\s*$', before) and re.match(r'\s*[,)]', after):
        depth, i = 0, len(before) - 1
        while i >= 0:
            depth += before[i] == ')'
            if before[i] == '(':
                if depth == 0:
                    break
                depth -= 1
            i -= 1
        callee = re.search(r'([A-Za-z_]\w*)\s*$', before[:max(i, 0)])
        return 'call-arg' if callee and callee.group(1) in ESCAPE_ALLOWED else None
    return None


def check_local_copy_escapes(gl, alias, decl_pos, body_end, fn, line):
    """Follow a non-static local copy (`T *alias = ppc_cpu;`) through the rest of its lexical
    block (#3018 item 3).  Refuse global/static storage, chained copies, unallowlisted calls /
    thread starts, interior-pointer addresses, and any lambda capture or lambda-body use."""
    semi = gl.find(';', decl_pos)
    if semi == -1 or semi >= body_end:
        return []
    start = semi + 1
    region = gl[start:body_end]
    fails, pending, stack, hdr, bracket_depth = [], [], [], 0, 0
    pat = re.compile(r'[{};\[\]]|\b' + re.escape(alias) + r'\b')
    for m in pat.finditer(region):
        tok, rel = m.group(0), m.start()
        if tok == alias:
            abs_pos = start + rel
            if not re.search(r'(?:\.|->)\s*$', gl[max(0, abs_pos - 16):abs_pos]):
                pending.append(abs_pos)
            continue
        if tok == '[':
            bracket_depth += 1
            continue
        if tok == ']':
            bracket_depth = max(0, bracket_depth - 1)
            continue
        if tok == '{':
            if bracket_depth > 0:
                stack.append('cap-init')
                continue
            h = ' '.join(region[hdr:rel].split())
            stack.append('lambda' if LAMBDA_TAIL.search(h) else 'block')
        elif tok == '}':
            if stack and stack[-1] == 'cap-init':
                stack.pop()
                continue
            for q in pending:
                in_lam = 'lambda' in stack
                if in_lam:
                    fails.append(('local-copy-escapes', f'{fn}:{line(q)} lambda uses {alias}'))
                elif classify(gl, q, fn, ident_len=len(alias), allow_local_copy=False) not in ('member', 'test', 'call-arg'):
                    fails.append(('local-copy-escapes', f'{fn}:{line(q)} {alias} {gl[q - 30:q + 25].strip()!r}'))
            pending, hdr = [], rel + 1
            if not stack:
                break   # enclosing lexical block of the local-copy declaration closed
            stack.pop()
            continue
        for q in pending:
            in_lam = 'lambda' in stack
            if in_lam:
                fails.append(('local-copy-escapes', f'{fn}:{line(q)} lambda captures/uses {alias}'))
            elif classify(gl, q, fn, ident_len=len(alias), allow_local_copy=False) not in ('member', 'test', 'call-arg'):
                fails.append(('local-copy-escapes', f'{fn}:{line(q)} {alias} {gl[q - 30:q + 25].strip()!r}'))
        pending, hdr = [], rel + 1
    return fails


def body(gl, name):
    m = re.search(r'^[^\n;]*\b' + re.escape(name) + r'\s*\([^;{]*\)\s*\{', gl, flags=re.M)
    assert m, ('definition not found', name)
    i, d = m.end(), 1
    while d:
        d += {'{': 1, '}': -1}.get(gl[i], 0)
        i += 1
    return gl[m.end():i - 1]


def _extract_delimited_args(text, open_idx, open_ch='(', close_ch=')'):
    """Split top-level comma-separated arguments inside balanced delimiters."""
    args, cur, depth_p, depth_b, depth_sq = [], [], 0, 0, 0
    for ch in text[open_idx + 1:]:
        if ch == close_ch and depth_p == 0 and depth_b == 0 and depth_sq == 0:
            item = ''.join(cur).strip()
            if item or args:
                args.append(item)
            return args
        if ch == '(':
            depth_p += 1
        elif ch == ')':
            depth_p = max(0, depth_p - 1)
        elif ch == '{':
            depth_b += 1
        elif ch == '}':
            depth_b = max(0, depth_b - 1)
        elif ch == '[':
            depth_sq += 1
        elif ch == ']':
            depth_sq = max(0, depth_sq - 1)
        elif ch == ',' and depth_p == 0 and depth_b == 0 and depth_sq == 0:
            args.append(''.join(cur).strip())
            cur = []
            continue
        cur.append(ch)
    return None


def _strip_start_expr(expr):
    """Unwrap C/C++ casts, outer grouping parens, and leading unary `&` on a start routine."""
    start_expr = expr.strip().lstrip('&').strip()
    while True:
        prev = start_expr
        if start_expr.startswith('('):
            d, idx = 0, 0
            for idx, ch in enumerate(start_expr):
                d += (ch == '(') - (ch == ')')
                if d == 0:
                    break
            rest = start_expr[idx + 1:].strip()
            start_expr = (rest if rest else start_expr[1:-1].strip()).lstrip('&').strip()
        start_expr = re.sub(
            r'^(?:reinterpret_cast|static_cast|const_cast)\s*<[^>]*>\s*\((.*)\)$',
            r'\1', start_expr,
        ).strip().lstrip('&').strip()
        if start_expr == prev:
            return start_expr


def extract_file_defs(gl):
    """Extract top-level function definitions from comment/PP-stripped text as
    name -> [(is_static, body_text), ...]."""
    defs = {}
    stack, hdr, bracket_depth, opened = [], 0, 0, []
    for m in re.finditer(r'[{};\[\]]', gl):
        tok, pos = m.group(0), m.start()
        if tok == '[':
            bracket_depth += 1
            continue
        if tok == ']':
            bracket_depth = max(0, bracket_depth - 1)
            continue
        if tok == '{':
            if bracket_depth > 0:
                stack.append(('cap-init', ''))
                continue
            h = ' '.join(gl[hdr:pos].split())
            if any(k in ('fn', 'block', 'lambda') for k, _ in stack):
                stack.append(('lambda' if LAMBDA_TAIL.search(h) else 'block', ''))
            elif stack and stack[-1][0] == 'init':
                stack.append(('init', ''))
            elif re.search(r'\bnamespace\b', h) or re.fullmatch(r'(?:.*\s)?extern\s*""', h):
                stack.append(('ns', ''))
            elif '(' in h and not re.search(r'=\s*$', h):
                cls = [n for k, n in stack if k == 'class']
                name = fn_name(h)
                full = '::'.join(cls + [name]) if cls and '::' not in name else name
                is_static = bool(re.search(r'\bstatic\b', h.split('(', 1)[0]))
                stack.append(('fn', full))
                opened.append((len(stack), full, is_static, pos))
            elif re.search(r'\b(?:struct|class|union)\s+(\w+)[^()=]*$', h):
                stack.append(('class', re.search(r'\b(?:struct|class|union)\s+(\w+)[^()=]*$', h).group(1)))
            else:
                stack.append(('init', ''))
        elif tok == '}' and stack:
            if stack[-1][0] == 'cap-init':
                stack.pop()
                continue
            if opened and opened[-1][0] == len(stack):
                _, name, is_static, start = opened.pop()
                if name != '<anonymous>':
                    defs.setdefault(name, []).append((is_static, gl[start:pos]))
            stack.pop()
        hdr = pos + 1
    return defs


def build_cross_file_index(source_path):
    """Pre-scan sibling production C/C++ sources under SheepShaver/src and shared/ once
    for cross-file crash-path reachability (#3018 item 3)."""
    source_resolved = source_path.resolve()
    if len(source_resolved.parents) >= 4 and (source_resolved.parents[2] / 'src').is_dir():
        ss_root = source_resolved.parents[2]
    else:
        ss_root = Path(__file__).resolve().parent.parent
    repo_root = ss_root.parent
    roots = [ss_root / 'src']
    by_file = {}
    ext_defs = {}
    main_unix_path = None
    for base in roots:
        for p in sorted(base.rglob('*')):
            if p.suffix not in ('.cpp', '.c', '.cc', '.h', '.hpp'):
                continue
            resolved = p.resolve()
            if resolved == source_resolved:
                continue
            rel = '/' + p.relative_to(repo_root).as_posix()
            if any(ex in rel for ex in CROSS_FILE_EXCLUDE):
                continue
            raw_text = p.read_text(encoding='utf-8', errors='replace')
            stripped = PP_LINE.sub(
                lambda m: '\n' * m.group(0).count('\n'),
                strip_comments(raw_text),
            )
            defs = extract_file_defs(stripped)
            key = p.relative_to(repo_root).as_posix()
            by_file[key] = defs
            if key.endswith('SheepShaver/src/Unix/unix_lifecycle.cpp'):
                main_unix_path = key
            for fn, items in defs.items():
                for is_static, body_text in items:
                    if not is_static or p.suffix in ('.h', '.hpp'):
                        ext_defs.setdefault(fn, []).append((key, body_text))
    return {'by_file': by_file, 'ext_defs': ext_defs, 'main_unix_path': main_unix_path}


def _check_fatal_teardown_routing(main_unix_defs):
    """Verify main_unix.cpp's QuitEmulatorFatalFault() sets s_quit_fatal_fault and
    Quit() routes it to exit_emul_ppc_fatal() rather than exit_emul_ppc()."""
    if not main_unix_defs:
        return [('fatal-teardown-routing', 'main_unix.cpp definitions missing from cross-file index')]
    qf_bodies = [text for _, text in main_unix_defs.get('QuitEmulatorFatalFault', ())]
    q_bodies = [text for _, text in main_unix_defs.get('Quit', ())]
    if not qf_bodies or not q_bodies:
        return [('fatal-teardown-routing', 'QuitEmulatorFatalFault or Quit missing in main_unix.cpp')]
    qf_text = '\n'.join(qf_bodies)
    q_text = '\n'.join(q_bodies)
    if not re.search(r's_quit_fatal_fault\.store\s*\(\s*true\b[^)]*\)[^;]*;\s*Quit\s*\(\s*\)', qf_text, re.S):
        return [('fatal-teardown-routing',
                 'QuitEmulatorFatalFault() must store s_quit_fatal_fault=true before calling Quit()')]
    if not re.search(
            r'if\s*\(\s*s_quit_fatal_fault\.load\s*\([^)]*\)\s*\)\s*'
            r'(?:\{\s*)?exit_emul_ppc_fatal\s*\(\s*\)\s*;(?:\s*\})?\s*else\s*'
            r'(?:\{\s*)?exit_emul_ppc\s*\(\s*\)\s*;',
            q_text, re.S):
        return [('fatal-teardown-routing',
                 'Quit() must route s_quit_fatal_fault to exit_emul_ppc_fatal() instead of exit_emul_ppc()')]
    return []


def check(raw, allowed=RAW_ALLOWED, *, cross_file_index=None, extra_sources=None,
          crash_exempt=CRASH_PATH_GUARD_EXEMPT):
    """Every placement failure for one source text, as (rule, detail) pairs."""
    fails = []
    for name, why in allowed.items():
        if not (isinstance(why, str) and why.strip()):
            fails.append(('allowlist-reason', name))
    for name, why in crash_exempt.items():
        if not (isinstance(why, str) and why.strip()):
            fails.append(('crash-exempt-reason', name))
    gl = strip_comments(raw)
    paste_macros = {}
    for m in PP_LINE.finditer(gl):
        pp_text = m.group(0)
        joined = re.sub(r'\\\n', '', pp_text)
        pasted = re.sub(r'\s*##\s*', '', joined)
        if re.search(r'\bppc_cpu\b', joined) or re.search(r'\bppc_cpu\b', pasted):
            fails.append(('preprocessor-alias', pp_text.strip()[:80]))
        m_mac = re.match(r'^[ \t]*#[ \t]*define[ \t]+([A-Za-z_]\w*)\(([^)]*)\)[ \t]+(.+)$', joined)
        if m_mac and '##' in m_mac.group(3):
            params = [p.strip() for p in m_mac.group(2).split(',') if p.strip()]
            if params and all(re.fullmatch(r'[A-Za-z_]\w*', p) for p in params):
                paste_macros[m_mac.group(1)] = (params, m_mac.group(3))
    gl = PP_LINE.sub(lambda m: '\n' * m.group(0).count('\n'), gl)
    for mac_name, (params, mac_body) in paste_macros.items():
        for m_call in re.finditer(r'\b' + re.escape(mac_name) + r'\s*\(', gl):
            args = _extract_delimited_args(gl, m_call.end() - 1)
            if args is None or len(args) != len(params):
                continue
            expanded = mac_body
            for param, arg in zip(params, args):
                expanded = re.sub(r'\b' + re.escape(param) + r'\b', lambda _, a=arg: a, expanded)
            expanded = re.sub(r'\s*##\s*', '', expanded)
            if re.search(r'\bppc_cpu\b', expanded):
                fails.append(('preprocessor-alias', f'{mac_name}({", ".join(args)}) -> ppc_cpu'))
    bodies = {}
    uses = scan(gl, bodies)
    line = lambda pos: gl.count('\n', 0, pos) + 1
    users = {}
    for pos, fn, in_lambda in uses:
        users.setdefault(fn, []).append(pos)
        if in_lambda:
            fails.append(('lambda-body', f'{fn}:{line(pos)}'))
        if fn == '<file-scope>':
            continue
        if fn not in allowed:
            fails.append(('unlisted-function', f'{fn}:{line(pos)}'))
        kind = classify(gl, pos, fn)
        if kind is None:
            fails.append(('pointer-escapes', f'{fn}:{line(pos)} {gl[pos - 40:pos + 20].strip()!r}'))
        elif kind == 'assign' and fn not in ASSIGN_ALLOWED:
            fails.append(('assignment', f'{fn}:{line(pos)}'))
        elif kind == 'local-copy':
            stmt = re.split(r'[;{}]', gl[max(0, pos - 120):pos])[-1]
            m_var = re.search(r'\*\s*(?:const\s+)?([A-Za-z_]\w*)\s*=\s*$', stmt)
            if m_var:
                for s, e in bodies.get(fn, ()):
                    if s <= pos <= e:
                        fails.extend(check_local_copy_escapes(gl, m_var.group(1), pos, e, fn, line))
                        break
    for name in sorted(set(allowed) - set(users)):   # an unused entry silently widens the list
        fails.append(('stale-allowlist', name))
    fs = users.get('<file-scope>', [])
    if len(fs) != 1 or not DEFINITION.match(gl, gl.rfind('static', 0, fs[0])):
        fails.append(('file-scope-alias', [line(q) for q in fs]))
    fn_users = set(users) - {'<file-scope>'}
    # #3018 item 3: transitively track function-pointer variables initialized or assigned
    # from any raw-ppc_cpu function (e.g. `void *(*fp)(void *) = (void *(*)(void *))HandleInterrupt;`,
    # `auto fp = &HandleInterrupt;`, chained `fp2 = fp;`, or `fn_t fp(HandleInterrupt);`).
    tainted_fns = set(fn_users)
    if tainted_fns:
        stmts = [s.strip() for s in re.split(r'[;{}]', gl) if s.strip()]
        changed = True
        while changed:
            changed = False
            taint_re = re.compile(
                r'(?<![.\w>])\b(?:' + '|'.join(re.escape(n) for n in sorted(tainted_fns)) + r')\b(?!\s*\()'
            )
            for s in stmts:
                if not taint_re.search(s):
                    continue
                m_eq = re.search(r'(?<![=!<>])=(?!=)', s)
                if m_eq:
                    lhs, rhs = s[:m_eq.start()].strip(), s[m_eq.end():].strip()
                    if taint_re.search(rhs):
                        m_fp = re.search(r'\(\s*\*\s*(?:const\s+)?([A-Za-z_]\w*)\s*\)', lhs)
                        m_id = re.search(r'([A-Za-z_]\w*)\s*$', lhs)
                        var = m_fp.group(1) if m_fp else (m_id.group(1) if m_id else None)
                        if var and var not in tainted_fns:
                            tainted_fns.add(var)
                            changed = True
                    continue
                m_init = re.search(r'\b([A-Za-z_]\w*)\s*\(([^;()]*)\)\s*$', s)
                if m_init and m_init.group(1) not in ('if', 'while', 'for', 'switch', 'return', 'sizeof') \
                        and taint_re.search(m_init.group(2)):
                    pre_var = s[:m_init.start(1)].rstrip()
                    if pre_var and re.search(r'[A-Za-z0-9_>*&]$', pre_var) \
                            and not re.search(r'\b(?:return|else|do)\s*$', pre_var):
                        var = m_init.group(1)
                        if var not in tainted_fns:
                            tainted_fns.add(var)
                            changed = True
            for m_bi in re.finditer(
                r'(?:[A-Za-z0-9_>]\s+|[*&]\s*)([A-Za-z_]\w*)\s*\{([^{};]*)\}\s*;', gl
            ):
                var, init = m_bi.group(1), m_bi.group(2)
                if var not in ('if', 'while', 'for', 'switch', 'return', 'sizeof',
                               'struct', 'class', 'enum', 'namespace', 'union') \
                        and taint_re.search(init) and var not in tainted_fns:
                    tainted_fns.add(var)
                    changed = True
    for m in THREAD_START.finditer(gl):
        api = m.group(0)
        semi = gl.find(';', m.end())
        call = gl[m.end():semi if semi != -1 else len(gl)]
        for name in set(re.findall(r'[A-Za-z_][\w:]*', call)) & tainted_fns:
            fails.append(('thread-start-routine', f'{name} at {line(m.start())}'))
        # #3018 item 3: refuse indirect/unresolved start routines across pthread_create,
        # dispatch_async_f, std::thread, and std::async (lambda literals are allowed here
        # because their bodies are independently checked by lambda-body and local-copy-escapes).
        if api in ('pthread_create', 'dispatch_async_f'):
            p0 = call.find('(')
            args = _extract_delimited_args(call, p0) if p0 != -1 else None
            if args and len(args) >= 3:
                start_expr = _strip_start_expr(args[2])
                if not re.fullmatch(r'[A-Za-z_][\w:]*', start_expr) or start_expr not in bodies:
                    fails.append(('thread-start-routine',
                                  f'indirect/unresolved {api} start routine {args[2]!r} at {line(m.start())}'))
        elif api in ('std::thread', 'std::async'):
            m_open = re.match(r'^(?:\s+[A-Za-z_]\w*)?\s*([({])', call)
            if m_open:
                open_ch = m_open.group(1)
                close_ch = ')' if open_ch == '(' else '}'
                args = _extract_delimited_args(call, m_open.start(1), open_ch, close_ch)
                if args:
                    idx = 1 if (api == 'std::async' and len(args) >= 2 and 'launch::' in args[0]) else 0
                    raw_start = args[idx].strip()
                    if raw_start and not raw_start.startswith('['):
                        start_expr = _strip_start_expr(raw_start)
                        if not re.fullmatch(r'[A-Za-z_][\w:]*', start_expr) or start_expr not in bodies:
                            fails.append(('thread-start-routine',
                                          f'indirect/unresolved {api} start routine {raw_start!r} at {line(m.start())}'))
    if 'sigsegv_handler' in users:
        fails.append(('handler-reads-global', [line(q) for q in users['sigsegv_handler']]))
    # #3015 review & #3018 item 3: the crash handler, and every function it reaches by direct
    # call within sheepshaver_glue.cpp OR across sibling production sources under SheepShaver/src
    # and shared/, must not take NsCpuRef or call the teardown wait (modulo explicit reviewed
    # exemptions in CRASH_PATH_GUARD_EXEMPT).  Indirect calls (function pointers / virtual
    # dispatch) and external/system libraries remain outside static lexical reach.
    base_by_file = cross_file_index['by_file'] if cross_file_index else {}
    base_ext_defs = cross_file_index['ext_defs'] if cross_file_index else {}
    main_unix_path = cross_file_index['main_unix_path'] if cross_file_index else None
    extra_by_file, extra_ext_defs = {}, {}
    if extra_sources:
        for fname, ftext in extra_sources.items():
            fstripped = PP_LINE.sub(
                lambda m: '\n' * m.group(0).count('\n'),
                strip_comments(ftext),
            )
            fdefs = extract_file_defs(fstripped)
            extra_by_file[fname] = fdefs
            is_header = fname.endswith(('.h', '.hpp'))
            for fn_k, items in fdefs.items():
                for is_static, body_text in items:
                    if not is_static or is_header:
                        extra_ext_defs.setdefault(fn_k, []).append((fname, body_text))
    glue_key = '<glue>'
    seen, todo = set(), [('sigsegv_handler', glue_key)]
    seen_glue_fns, cross_files_reached, exempt_hit = set(), set(), set()
    while todo:
        name, src_key = todo.pop()
        if (name, src_key) in seen:
            continue
        seen.add((name, src_key))
        if src_key == glue_key:
            if name not in bodies:
                continue
            seen_glue_fns.add(name)
            fn_texts = [gl[s:e] for s, e in bodies[name]]
        else:
            fdefs = extra_by_file.get(src_key, base_by_file.get(src_key, {}))
            if name not in fdefs:
                continue
            cross_files_reached.add(src_key)
            fn_texts = [t for _, t in fdefs[name]]
        if name in crash_exempt:
            exempt_hit.add(name)
            continue
        for text in fn_texts:
            if re.search(r'\bNsCpuRef(?:T\s*<[^>]*>)?\s+\w', text) or re.search(
                    r'\b(?:ns_cpu_unpublish_and_quiesce|ns_cpu_retire_and_delete|exit_emul_ppc)\s*\(', text):
                detail = name if src_key == glue_key else f'{name}@{src_key}'
                fails.append(('handler-counted-guard', detail))
            for m_call in re.finditer(r'(?<![.\w>])\b([A-Za-z_]\w*)\s*\(', text):
                callee = m_call.group(1)
                if callee in CALL_KEYWORDS:
                    continue
                if src_key == glue_key and callee in bodies:
                    if (callee, glue_key) not in seen:
                        todo.append((callee, glue_key))
                    continue
                if src_key != glue_key:
                    local_defs = extra_by_file.get(src_key, base_by_file.get(src_key, {}))
                    if callee in local_defs:
                        if (callee, src_key) not in seen:
                            todo.append((callee, src_key))
                        continue
                if callee in bodies and (callee, glue_key) not in seen:
                    todo.append((callee, glue_key))
                for cf, _ in extra_ext_defs.get(callee, ()):
                    if (callee, cf) not in seen:
                        todo.append((callee, cf))
                for cf, _ in base_ext_defs.get(callee, ()):
                    if cf not in extra_by_file and (callee, cf) not in seen:
                        todo.append((callee, cf))
    if 'dump_registers_of' not in seen_glue_fns or len(seen_glue_fns) < 10:   # in-band liveness of the walk
        fails.append(('handler-closure', f'walk reached {len(seen_glue_fns)} glue functions'))
    if cross_file_index is not None:
        if len(cross_files_reached) < 5:
            fails.append(('handler-closure', f'cross-file walk reached only {len(cross_files_reached)} sibling files'))
        for name in sorted(set(crash_exempt) - exempt_hit):
            fails.append(('stale-crash-exempt', name))
        main_defs = extra_by_file.get(main_unix_path, base_by_file.get(main_unix_path)) if main_unix_path else None
        fails.extend(_check_fatal_teardown_routing(main_defs))
    if 'NsCpuRef' in ''.join(gl[s:e] for s, e in bodies.get('ns_cpu_fault_snapshot', [])) or \
            's_cpu_shared.load(' not in ''.join(gl[s:e] for s, e in bodies.get('ns_cpu_fault_snapshot', [])):
        fails.append(('handler-snapshot', 'ns_cpu_fault_snapshot reads the published copy, uncounted'))
    try:
        h = body(gl, 'sigsegv_handler')
        if h.count('ns_cpu_fault_snapshot()') != 1 or 'dump_registers_of(cpu)' not in h \
                or 'dump_log_of(cpu)' not in h:
            fails.append(('handler-snapshot', 'one ns_cpu_fault_snapshot() handed to the dumps'))
        # #3018 item 1: fatal faults in sigsegv_handler must tear down through
        # QuitEmulatorFatalFault() -> exit_emul_ppc_fatal(), never QuitEmulator().
        if 'QuitEmulatorFatalFault()' not in h or re.search(r'\bQuitEmulator\s*\(', h):
            fails.append(('handler-fatal-teardown',
                          'sigsegv_handler must exit via QuitEmulatorFatalFault(), not QuitEmulator()'))
        # #3018 item 2: verify the NULL-snapshot branch exists before any unguarded deref and
        # unconditionally returns SIGSEGV_RETURN_FAILURE (never SIGSEGV_RETURN_SUCCESS, which
        # would re-execute the faulting instruction in a tight loop, nor falling through).
        m_snap = re.search(r'\b([A-Za-z_]\w*)\s*=\s*ns_cpu_fault_snapshot\s*\(\s*\)\s*;', h)
        if not m_snap:
            fails.append(('handler-null-branch', 'sigsegv_handler must bind ns_cpu_fault_snapshot()'))
        else:
            snap_var = m_snap.group(1)
            null_if_re = re.compile(
                r'\bif\s*\(\s*(?:'
                + re.escape(snap_var) + r'\s*==\s*(?:NULL|nullptr|0)\b'
                + r'|(?:NULL|nullptr|0)\s*==\s*' + re.escape(snap_var) + r'\b'
                + r'|!\s*' + re.escape(snap_var) + r'\b'
                + r')\s*\)'
            )
            # Require the NULL guard at brace depth 0 of sigsegv_handler and at a
            # top-level statement boundary (not nested inside an earlier `if (...)`
            # block or following an unbraced outer `if (...)`).
            m_null = None
            for cand in null_if_re.finditer(h, m_snap.end()):
                if h.count('{', 0, cand.start()) - h.count('}', 0, cand.start()) != 0:
                    continue
                if re.split(r'[;{}]', h[m_snap.end():cand.start()])[-1].strip():
                    continue
                m_null = cand
                break
            if not m_null:
                fails.append(('handler-null-branch', f'sigsegv_handler must guard {snap_var} == NULL at top level'))
            else:
                j = m_null.end()
                while j < len(h) and h[j].isspace():
                    j += 1
                if j < len(h) and h[j] == '{':
                    d, k = 1, j + 1
                    while k < len(h) and d:
                        d += {'{': 1, '}': -1}.get(h[k], 0)
                        k += 1
                    null_body = h[j + 1:k - 1]
                else:
                    semi = h.find(';', j)
                    null_body = h[j:semi + 1] if semi != -1 else ''
                # Replace each nested {...} block with ';' so every top-level statement
                # is semicolon-delimited; an unconditional top-level return then matches
                # `return SIGSEGV_RETURN_FAILURE` in full (rejecting unbraced `if (...)`,
                # `else`, `while (...)`, `for (...)`, or `case ...:` before `return`).
                top_chars, depth = [], 0
                for ch in null_body:
                    if ch == '{':
                        if depth == 0:
                            top_chars.append(';')
                        depth += 1
                    elif ch == '}':
                        depth = max(0, depth - 1)
                    elif depth == 0:
                        top_chars.append(ch)
                top_body = ''.join(top_chars)
                all_rets = [r.strip() for r in re.findall(r'\breturn\s+([^;]+);', null_body)]
                has_uncond_top_ret = any(
                    re.fullmatch(r'return\s+SIGSEGV_RETURN_FAILURE', s.strip())
                    for s in top_body.split(';')
                )
                if not all_rets or any(r != 'SIGSEGV_RETURN_FAILURE' for r in all_rets) \
                        or not has_uncond_top_ret:
                    fails.append(('handler-null-branch',
                                  f'{snap_var} == NULL branch must unconditionally return '
                                  f'SIGSEGV_RETURN_FAILURE (all={all_rets!r}, uncond={has_uncond_top_ret})'))
                if re.search(r'\b(?:QuitEmulator|QuitEmulatorFatalFault|dump_registers_of|dump_log_of)\s*\(', null_body) \
                        or re.search(r'\b' + re.escape(snap_var) + r'\s*->', null_body) \
                        or re.search(r'(?<![\w)])\*\s*\(?\s*' + re.escape(snap_var) + r'\b', null_body):
                    fails.append(('handler-null-branch',
                                  f'{snap_var} == NULL branch must not deref {snap_var} or call dumps/QuitEmulator*'))
                before_null = h[m_snap.end():m_null.start()]
                guarded_deref = re.compile(
                    r'(?:(?:^|[^!\w])\s*\(?\s*\b' + re.escape(snap_var)
                    + r'(?:\s*!=\s*(?:NULL|nullptr|0))?\s*\)?\s*\?\s*(?:\([^)]*\)\s*)*$'
                    r'|(?:^|[^!\w])\s*\(?\s*\b' + re.escape(snap_var)
                    + r'(?:\s*!=\s*(?:NULL|nullptr|0))?\s*\)?\s*&&\s*$)'
                )
                for dm in re.finditer(r'\b' + re.escape(snap_var) + r'\s*->', before_null):
                    ctx = before_null[max(0, dm.start() - 80):dm.start()]
                    if not guarded_deref.search(ctx):
                        fails.append(('handler-null-branch',
                                      f'unguarded {snap_var}-> before {snap_var} == NULL check'))
                        break
        for name in CPU_THREAD_ASSERTED:
            if 'NS_ASSERT_CPU_THREAD();' not in body(gl, name):
                fails.append(('thread-assert-entry', name))
        for name in CROSS_THREAD:
            if 'NsCpuRef' not in body(gl, name) or name in users:
                fails.append(('cross-thread-guard', name))
        ctor = re.search(r'NsCpuRefT\(\)\s*\{(.*?)\}', gl, flags=re.S).group(1)
        if not ctor.index('s_cpu_shared_users.fetch_add') < ctor.index('between_count_and_load') \
                < ctor.index('s_cpu_shared.load'):
            fails.append(('guard-order', 'count, then (hook), then read'))
        b = body(gl, 'exit_emul_ppc')
        if not re.search(r'if\s*\(\s*ns_cpu_unpublish_and_quiesce\(\)\s*\)\s*\{\s*delete ppc_cpu;\s*'
                         r'if\s*\(s_cpu_teardown_test_hook\)\s*s_cpu_teardown_test_hook\(NS_CPU_TEARDOWN_AFTER_DELETE\);\s*\}', b):
            fails.append(('teardown-shape', 'delete only when the wait succeeded; AFTER_DELETE only after a delete'))
        u = body(gl, 'ns_cpu_unpublish_for_fault')
        if 's_cpu_shared.store(NULL' not in u or 's_cpu_shared_users' in u:
            fails.append(('fatal-teardown-shape', 'ns_cpu_unpublish_for_fault must clear s_cpu_shared without waiting'))
        f = body(gl, 'exit_emul_ppc_fatal')
        if 'ns_cpu_unpublish_for_fault()' not in f \
                or re.search(r'\b(?:delete|ns_cpu_unpublish_and_quiesce|ns_cpu_retire_and_delete|NS_ASSERT_CPU_THREAD|ppc_cpu|NsCpuRef|s_cpu_shared_users|nanosleep)\b', f):
            fails.append(('fatal-teardown-shape',
                          'exit_emul_ppc_fatal must unpublish via ns_cpu_unpublish_for_fault() and skip quiesce/delete/thread-assert/refcount'))
        q = body(gl, 'ns_cpu_unpublish_and_quiesce')
        if not (q.index('s_cpu_shared.store(NULL') < q.index('s_cpu_shared_users.load')
                and 's_cpu_quiesce_bound_ms' in q and 'nanosleep' in q and 'REFUSED' in raw):
            fails.append(('bounded-wait', 'unpublish, then wait with a bound and a sleep backoff'))
        if 'ns_cpu_create_and_install()' not in body(gl, 'init_emul_ppc') or \
                'ns_cpu_install(cpu)' not in body(gl, 'ns_cpu_create_and_install'):
            fails.append(('publish-step', 'init_emul_ppc publishes through the shared step'))
        if not re.search(r'#if\s+NS_CPU_THREAD_ASSERT\b', raw) or \
                not re.search(r'#define\s+NS_CPU_THREAD_ASSERT\s+0\b', raw) or \
                not re.search(r'#define\s+NS_ASSERT_CPU_THREAD\(\)\s+\(\(void\)0\)', raw):
            fails.append(('thread-assert-guard', 'compile-time guard, default 0, empty expansion'))
    except (AssertionError, ValueError, AttributeError) as e:
        fails.append(('structure', repr(e)[:120]))
    return fails, users


def inject_into(raw, name, snippet):
    m = re.search(r'^(?![ \t]*(?:/\*|\*|//))[^\n;]*\b' + re.escape(name) +
                  r'\s*\((?:[^;{}()]|\([^()]*\))*\)\s*\{', raw, flags=re.M)
    assert m, name
    return raw[:m.end()] + '\n' + snippet + '\n' + raw[m.end():]


def replace_in_sigsegv_null_branch(raw, old, new):
    """Replace one unique substring inside sigsegv_handler's `if (cpu == NULL)` block."""
    anchor = '\tif (cpu == NULL) {\n'
    pos = raw.find(anchor, raw.index('sigsegv_return_t sigsegv_handler('))
    assert pos != -1, 'sigsegv_handler NULL branch anchor not found'
    end = raw.index('\tconst uint32 pc = cpu->pc();', pos)
    block = raw[pos:end]
    assert block.count(old) == 1, ('null-branch anchor not unique', old)
    return raw[:pos] + block.replace(old, new, 1) + raw[end:]


def inject_after_sigsegv_snapshot(raw, snippet):
    anchor = 'sheepshaver_cpu * const cpu = ns_cpu_fault_snapshot();'
    assert raw.count(anchor) == 1, 'sigsegv_handler snapshot anchor not unique'
    return raw.replace(anchor, anchor + '\n' + snippet, 1)


def replace_in_fn(raw, name, old, new):
    m = re.search(r'^(?![ \t]*(?:/\*|\*|//))[^\n;]*\b' + re.escape(name) +
                  r'\s*\((?:[^;{}()]|\([^()]*\))*\)\s*\{', raw, flags=re.M)
    assert m, name
    i, d = m.end(), 1
    while d:
        d += {'{': 1, '}': -1}.get(raw[i], 0)
        i += 1
    fn_body = raw[m.end():i - 1]
    assert fn_body.count(old) == 1, (name, 'anchor not unique', old)
    return raw[:m.end()] + fn_body.replace(old, new, 1) + raw[i - 1:]


# One bypass per rule, each injected into the real text; the check must refuse every one.
SELF_TESTS = (
    ('preprocessor-alias', lambda r: r + '\n#define NS_CPU_ALIAS ppc_cpu\n'),
    ('file-scope-alias', lambda r: r + '\nstatic sheepshaver_cpu *&ns_cpu_alias = ppc_cpu;\n'),
    ('pointer-escapes', lambda r: inject_into(r, 'Execute68k', '\tsheepshaver_cpu **pp = &ppc_cpu; (void)pp;')),
    ('pointer-escapes', lambda r: inject_into(r, 'Execute68k', '\tsheepshaver_cpu *&ref = ppc_cpu; (void)ref;')),
    ('pointer-escapes', lambda r: inject_into(r, 'Execute68k', '\tstatic sheepshaver_cpu *keep = ppc_cpu; (void)keep;')),
    ('lambda-body', lambda r: inject_into(r, 'init_emul_ppc', '\tstd::thread([] { ppc_cpu->pc(); }).detach();')),
    ('lambda-body', lambda r: inject_into(r, 'init_emul_ppc', '\tstd::thread([x = int{0}] { ppc_cpu->pc(); }).detach();')),
    ('thread-start-routine', lambda r: inject_into(r, 'init_emul_ppc',
                                                   '\tpthread_t t; pthread_create(&t, NULL, (void *(*)(void *))HandleInterrupt, NULL);')),
    ('thread-start-routine', lambda r: inject_into(r, 'init_emul_ppc',
                                                   '\tvoid *(*fp)(void *) = (void *(*)(void *))HandleInterrupt; pthread_t t; pthread_create(&t, NULL, fp, NULL);')),
    ('thread-start-routine', lambda r: inject_into(r, 'init_emul_ppc',
                                                   '\tauto f1 = HandleInterrupt; auto f2 = f1; std::thread(f2, (powerpc_registers *)NULL).detach();')),
    ('thread-start-routine', lambda r: r + '\nstatic void ns_spawn_fp(void *(*fp)(void *)) { pthread_t t; pthread_create(&t, NULL, fp, NULL); }\n'),
    ('unlisted-function', lambda r: r + '\nstatic uint32 ns_new_reader(void) { return ppc_cpu->pc(); }\n'),
    ('handler-reads-global', lambda r: inject_into(r, 'sigsegv_handler', '\t(void)ppc_cpu->pc();')),
    ('assignment', lambda r: inject_into(r, 'Execute68k', '\tppc_cpu = NULL;')),
    # #3015 review bypasses, each refused now:
    ('unlisted-function', lambda r: r + "\nstatic uint32 ns_evil(void) { char c = '\"'; uint32 v = ppc_cpu->pc(); "
                                        'const char *z = "x"; (void)c; (void)z; return v; }\n'),          # B5b
    ('pointer-escapes', lambda r: inject_into(r, 'Execute68k', '\tstatic sheepshaver_cpu *k2; k2 = true ? ppc_cpu : NULL;')),  # B8
    ('pointer-escapes', lambda r: inject_into(r, 'Execute68k',
                                              '\tstd::thread([](sheepshaver_cpu *c){ c->pc(); }, true ? ppc_cpu : NULL).detach();')),  # B16
    ('pointer-escapes', lambda r: inject_into(r, 'Execute68k', '\tstd::thread(ns_worker, 1 ? ppc_cpu : NULL).detach();')),  # B16b
    ('pointer-escapes', lambda r: inject_into(r, 'Execute68k', '\tstatic uint32 *k = &ppc_cpu->sprg_reg(1); (void)k;')),  # B17
    ('pointer-escapes', lambda r: inject_into(r, 'Execute68k', '\tg_k = ppc_cpu ? ppc_cpu : NULL;')),  # B18
    ('handler-counted-guard', lambda r: inject_into(r, 'sigsegv_handler', '\tNsCpuRef ns_handler_guard; (void)ns_handler_guard;')),  # M1
    ('handler-counted-guard', lambda r: inject_into(r, 'dump_registers_of', '\tNsCpuRef g2; (void)g2;')),
    ('handler-counted-guard', lambda r: inject_into(r, 'dump_log_of', '\t(void)ns_cpu_unpublish_and_quiesce();')),
    # #3018 item 1: fatal-fault teardown shape & routing controls:
    ('handler-fatal-teardown', lambda r: replace_in_fn(r, 'sigsegv_handler', 'QuitEmulatorFatalFault();', 'QuitEmulator();')),
    ('fatal-teardown-shape', lambda r: inject_into(r, 'exit_emul_ppc_fatal', '\tdelete ppc_cpu;')),
    ('fatal-teardown-shape', lambda r: inject_into(r, 'exit_emul_ppc_fatal', '\t(void)ns_cpu_unpublish_and_quiesce();')),
    ('fatal-teardown-shape', lambda r: inject_into(r, 'exit_emul_ppc_fatal', '\tNS_ASSERT_CPU_THREAD();')),
    ('fatal-teardown-shape', lambda r: inject_into(r, 'exit_emul_ppc_fatal', '\tNsCpuRef g; (void)g;')),
    ('fatal-teardown-shape', lambda r: inject_into(r, 'exit_emul_ppc_fatal', '\twhile (s_cpu_shared_users.load() != 0) {}')),
    ('fatal-teardown-shape', lambda r: inject_into(r, 'exit_emul_ppc_fatal', '\tstruct timespec ts = {0, 1000}; nanosleep(&ts, NULL);')),
    # #3018 item 2: NULL-snapshot fault branch mutant controls (returning SUCCESS would loop):
    ('handler-null-branch', lambda r: replace_in_sigsegv_null_branch(
        r, 'return SIGSEGV_RETURN_FAILURE;', 'return SIGSEGV_RETURN_SUCCESS;')),
    ('handler-null-branch', lambda r: replace_in_sigsegv_null_branch(
        r, 'return SIGSEGV_RETURN_FAILURE;', 'return SIGSEGV_RETURN_SKIP_INSTRUCTION;')),
    ('handler-null-branch', lambda r: replace_in_sigsegv_null_branch(
        r, 'return SIGSEGV_RETURN_FAILURE;', '/* fell through */')),
    ('handler-null-branch', lambda r: replace_in_sigsegv_null_branch(
        r, 'if (reported < 5) {', 'if (reported < 5) { return SIGSEGV_RETURN_FAILURE;'
    ).replace('\t\treturn SIGSEGV_RETURN_FAILURE;\n\t}\n\tconst uint32 pc = cpu->pc();',
              '\t\t/* fell through on 6th */\n\t}\n\tconst uint32 pc = cpu->pc();', 1)),
    ('handler-null-branch', lambda r: replace_in_sigsegv_null_branch(
        r, 'return SIGSEGV_RETURN_FAILURE;', 'if (reported < 5) return SIGSEGV_RETURN_FAILURE;')),
    ('handler-null-branch', lambda r: replace_in_sigsegv_null_branch(
        inject_after_sigsegv_snapshot(r, '\tif (g_nkwg_armed) { if (cpu == NULL) return SIGSEGV_RETURN_FAILURE; }'),
        'if (cpu == NULL)', 'if (false)')),
    ('handler-null-branch', lambda r: replace_in_sigsegv_null_branch(
        r, 'if (cpu == NULL)', 'if (false)')),
    ('handler-null-branch', lambda r: replace_in_sigsegv_null_branch(
        r, 'return SIGSEGV_RETURN_FAILURE;', 'QuitEmulator(); return SIGSEGV_RETURN_FAILURE;')),
    ('handler-null-branch', lambda r: replace_in_sigsegv_null_branch(
        r, 'return SIGSEGV_RETURN_FAILURE;', 'QuitEmulatorFatalFault(); return SIGSEGV_RETURN_FAILURE;')),
    ('handler-null-branch', lambda r: replace_in_sigsegv_null_branch(
        r, 'return SIGSEGV_RETURN_FAILURE;', '(void)(*cpu); return SIGSEGV_RETURN_FAILURE;')),
    ('handler-null-branch', lambda r: inject_after_sigsegv_snapshot(r, '\t(void)cpu->pc();')),
    ('handler-null-branch', lambda r: inject_after_sigsegv_snapshot(r, '\tif (!cpu && cpu->pc()) return SIGSEGV_RETURN_FAILURE;')),
    # #3018 item 3: local-copy escape, braced lambda capture & interior-pointer controls:
    ('local-copy-escapes', lambda r: inject_into(r, 'Execute68k', '\tsheepshaver_cpu *c = ppc_cpu; g_leak = c;')),
    ('local-copy-escapes', lambda r: inject_into(r, 'Execute68k', '\tsheepshaver_cpu *c = ppc_cpu; std::thread([c] { c->pc(); }).detach();')),
    ('local-copy-escapes', lambda r: inject_into(r, 'Execute68k', '\tsheepshaver_cpu *c = ppc_cpu; std::thread([&c] { c->pc(); }).detach();')),
    ('local-copy-escapes', lambda r: inject_into(r, 'Execute68k', '\tsheepshaver_cpu *c = ppc_cpu; std::thread([=] { c->pc(); }).detach();')),
    ('local-copy-escapes', lambda r: inject_into(r, 'Execute68k', '\tsheepshaver_cpu *c = ppc_cpu; std::thread([p = c] { p->pc(); }).detach();')),
    ('local-copy-escapes', lambda r: inject_into(r, 'Execute68k', '\tsheepshaver_cpu *c = ppc_cpu; std::thread([=, x = int{0}] { c->pc(); }).detach();')),
    ('local-copy-escapes', lambda r: inject_into(r, 'Execute68k', '\tsheepshaver_cpu *c = ppc_cpu; std::thread(ns_worker, c).detach();')),
    ('local-copy-escapes', lambda r: inject_into(r, 'Execute68k', '\tsheepshaver_cpu *c = ppc_cpu; std::thread(ns_worker, &c->sprg_reg(1)).detach();')),
    ('local-copy-escapes', lambda r: inject_into(r, 'Execute68k', '\tsheepshaver_cpu *c = ppc_cpu; std::thread(ns_worker, (void *)&c->sprg_reg(1)).detach();')),
    ('local-copy-escapes', lambda r: inject_into(r, 'Execute68k', '\tsheepshaver_cpu *c = ppc_cpu; sheepshaver_cpu *c2 = c; (void)c2;')),
    ('pointer-escapes', lambda r: inject_into(r, 'Execute68k', '\tg_interior = &ppc_cpu->sprg_reg(1);')),
    ('pointer-escapes', lambda r: inject_into(r, 'Execute68k', '\tg_interior = (void *)&ppc_cpu->sprg_reg(1);')),
    ('pointer-escapes', lambda r: inject_into(r, 'Execute68k', '\tg_interior = (uintptr_t)&ppc_cpu->sprg_reg(1);')),
    ('pointer-escapes', lambda r: inject_into(r, 'Execute68k', '\tg_interior = &((ppc_cpu->sprg_reg(1)));')),
    ('pointer-escapes', lambda r: inject_into(r, 'Execute68k', '\tstd::thread(ns_worker, &ppc_cpu->sprg_reg(1)).detach();')),
    ('pointer-escapes', lambda r: inject_into(r, 'Execute68k', '\tg_interior = std::addressof(ppc_cpu->sprg_reg(1));')),
    ('local-copy-escapes', lambda r: inject_into(r, 'Execute68k', '\tsheepshaver_cpu *c = ppc_cpu; g_interior = std::addressof(c->sprg_reg(1));')),
    ('thread-start-routine', lambda r: inject_into(r, 'Execute68k', '\tauto fp{HandleInterrupt}; std::thread(fp).detach();')),
    ('thread-start-routine', lambda r: r + '\nstatic void ns_spawn_thr(void (*fp)()) { std::thread(fp).detach(); }\n'),
    ('thread-start-routine', lambda r: r + '\nstatic void ns_spawn_thr_brace(void (*fp)()) { std::thread t{fp}; t.detach(); }\n'),
    ('thread-start-routine', lambda r: r + '\nstatic void ns_spawn_async(void (*fp)()) { (void)std::async(std::launch::async, fp); }\n'),
    ('thread-start-routine', lambda r: r + '\nstatic void ns_spawn_gcd(dispatch_queue_t q, void (*fp)(void *)) { dispatch_async_f(q, NULL, fp); }\n'),
    ('preprocessor-alias', lambda r: r + '\n#define NS_PASTE_CPU ppc_##cpu\n'),
    ('preprocessor-alias', lambda r: r + '\n#define NS_PASTE_CPU p##pc_##cpu\n'),
    ('preprocessor-alias', lambda r: r + '\n#define NS_CAT(a, b) a##b\nstatic void ns_p(void) { NS_CAT(ppc_, cpu)->pc(); }\n'),
)

source_path = a.source or Path(__file__).resolve().parent.parent / 'src/kpx_cpu/sheepshaver_glue.cpp'
raw = source_path.read_text()
cross_file_index = build_cross_file_index(source_path)
fails, users = check(raw, cross_file_index=cross_file_index)
assert not fails, ('cpu-lifetime placement: the glue breaks the lifetime rules (use NsCpuRef on any '
                   'thread but the CPU thread, or argue a new entry into RAW_ALLOWED)', fails)
for rule, mutate in SELF_TESTS:
    got = {r for r, _ in check(mutate(raw), cross_file_index=cross_file_index)[0]}
    assert rule in got, ('placement self-test: a bypass was not refused', rule, sorted(got))

# #3018 item 3: cross-file crash-path bypass & main_unix.cpp fatal-routing self-tests.
CROSS_FILE_SELF_TESTS = (
    ('handler-counted-guard',
     inject_into(raw, 'sigsegv_handler', '\tns_cross_bad();'),
     {'cross_bad.cpp': 'void ns_cross_bad(void) { NsCpuRef g; (void)g; }\n'}),
    ('handler-counted-guard',
     inject_into(raw, 'sigsegv_handler', '\tns_cross_call_cross_thread();'),
     {'cross_bad2.cpp': 'void ns_cross_call_cross_thread(void) { (void)ns_m18_guest_pc_ppc(); }\n'}),
    ('handler-counted-guard',
     inject_into(raw, 'sigsegv_handler', '\tns_cross_teardown();'),
     {'cross_bad3.cpp': 'void ns_cross_teardown(void) { exit_emul_ppc(); }\n'}),
    ('fatal-teardown-routing',
     raw,
     {cross_file_index['main_unix_path']:
      'void QuitEmulatorFatalFault(void) { Quit(); }\n'
      'static void Quit(void) { if (s_quit_fatal_fault.load(std::memory_order_acquire)) exit_emul_ppc_fatal(); else exit_emul_ppc(); }\n'}),
    ('fatal-teardown-routing',
     raw,
     {cross_file_index['main_unix_path']:
      'void QuitEmulatorFatalFault(void) { s_quit_fatal_fault.store(true, std::memory_order_release); Quit(); }\n'
      'static void Quit(void) { exit_emul_ppc(); }\n'}),
)
for rule, mutated_raw, extra in CROSS_FILE_SELF_TESTS:
    got = {r for r, _ in check(mutated_raw, cross_file_index=cross_file_index, extra_sources=extra)[0]}
    assert rule in got, ('cross-file placement self-test: a bypass was not refused', rule, sorted(got))

# Clean negative controls: safe cross-file helper, unrelated ## macro, and safe in-file std::thread
# callee must NOT false-positive.
CLEAN_CONTROLS = (
    (inject_into(raw, 'sigsegv_handler', '\tns_cross_log_only();'),
     {'cross_ok.cpp': 'void ns_cross_log_only(void) { fprintf(stderr, "ok\\n"); }\n'}),
    (raw + '\n#define NS_CAT_OK(a, b) a##b\nstatic int ns_cat_ok(void) { int foo_bar = 1; return NS_CAT_OK(foo_, bar); }\n',
     None),
    (raw + '\nstatic void ns_safe_worker(void) {}\nstatic void ns_spawn_ok(void) { std::thread(ns_safe_worker).detach(); }\n',
     None),
)
for clean_raw, clean_extra in CLEAN_CONTROLS:
    clean_fails = check(clean_raw, cross_file_index=cross_file_index, extra_sources=clean_extra)[0]
    assert not clean_fails, ('placement clean negative control false-positived', clean_fails)

assert ('allowlist-reason', 'x') in check(raw, dict(RAW_ALLOWED, x=' '))[0], 'empty allowlist reason accepted'
assert ('stale-allowlist', 'x') in check(raw, dict(RAW_ALLOWED, x='unused'))[0], 'stale allowlist entry accepted'
assert ('crash-exempt-reason', 'x') in check(
    raw, cross_file_index=cross_file_index, crash_exempt=dict(CRASH_PATH_GUARD_EXEMPT, x=' '))[0], \
    'empty crash-exempt reason accepted'
assert ('stale-crash-exempt', 'ns_never_reached') in check(
    raw, cross_file_index=cross_file_index, crash_exempt=dict(CRASH_PATH_GUARD_EXEMPT, ns_never_reached='unused'))[0], \
    'stale crash-exempt entry accepted'
total_bypass_tests = len(SELF_TESTS) + len(CROSS_FILE_SELF_TESTS) + 4
print(f'cpu-lifetime placement: PASS ({len(users) - 1} functions use the plain pointer, all on the '
      f'CPU-thread allowlist with reasons; no alias, escape, lambda or thread start; sigsegv_handler '
      f'uses one snapshot with guarded NULL failure return and clean cross-file crash path across '
      f'{len(cross_file_index["by_file"])} sibling files; {len(CROSS_THREAD)} cross-thread entry '
      f'points take NsCpuRef; {len(CPU_THREAD_ASSERTED)} thread-assert entry points; '
      f'{total_bypass_tests} bypass self-tests refused, {len(CLEAN_CONTROLS)} clean controls passed)')

if not a.placement_only:
    # Run the compiled C++ NULL-snapshot fault behavioural test + runtime mutant controls (#3018 item 2).
    null_test = Path(__file__).resolve().parent.parent / 'tools/tests/test_cpu_fault_null_snapshot.py'
    assert null_test.exists(), f'missing behavioural NULL-snapshot test: {null_test}'
    q = subprocess.run([sys.executable, '-m', 'unittest', '-v',
                        'test_cpu_fault_null_snapshot.CpuFaultNullSnapshotBehaviouralTest'],
                       cwd=str(null_test.parent), capture_output=True, text=True, timeout=120)
    assert q.returncode == 0, ('cpu-fault null-snapshot behavioural test failed', q.stdout, q.stderr)
    print('cpu-lifetime null-snapshot behavioural: PASS')
