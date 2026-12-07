"""Real CPU fatal dispatcher + production registry, isolated process controls.

Reports are fixture witnesses, not a claim of live RAM/WOBS or signal safety.
"""
from pathlib import Path
import os
import subprocess
import hashlib
import json
import signal
import struct
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / 'src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp'

class FatalExitDumpsTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='fatal-exit-dumps-')
        cls.addClassCleanup(cls.tmp.cleanup)
        directory = Path(cls.tmp.name)
        source = SOURCE.read_text()
        start = source.index('extern "C" void ns_vm_selector_census_fatal_dump(void);')
        end = source.index('\n/* Consume the sealed DSI outcome', start)
        fixture = r'''
#include "ns_exit_dumps.h"
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>
#include <dlfcn.h>
static void ns_fatal_exit_dumps(const char *);
static bool memory_live = true, reenter;
static void witness(const char *tag) { assert(memory_live); fprintf(stderr,"WITNESS %s\n",tag); }
extern "C" void ns_vm_selector_census_fatal_dump(void) { witness("selector"); }
static void ns_edp_redirect_report(FILE *) { witness("edp"); }
static void ns_irp_redirect_report(FILE *) {}
namespace newsheep { namespace nkdr { namespace internal {
void guest_data_mmu_live_host_aperture_report() { witness("aperture"); }
}}}
static int s_arena_past_ram_fault_armed = -1, s_dsi_band_armed, s_fho_armed, s_mrt_registered;
static void ns_arena_past_ram_fault_report() { witness("arena"); }
static void ns_dsi_band_report() { witness("dsi"); }
static void ns_fault_handoff_report() { witness("handoff"); }
static void ns_mrt_report() { witness("memretry"); }
static void ns_realm_split_report() { witness("realm"); }
static void (*ns_fptb_hook_fatal)(const char *);
static void diagnostic() {
    witness("diagnostic");
    if(reenter) {
        ns_fatal_exit_dumps("nested");
        NSExitDumpRunFatalRegistered("nested-registry");
    }
}
static void generic_cleanup() { witness("generic"); }
static void held_cleanup() { witness("held"); }
''' + source[start:end] + r'''
int main(int argc, char **argv) {
    assert(argc == 2);
    const bool normal = !strcmp(argv[1],"normal");
    const bool armed = strcmp(argv[1],"unarmed") != 0;
    const bool fixed = !strcmp(argv[1],"fixed") || !strcmp(argv[1],"both") || !strcmp(argv[1],"mismatch");
    reenter = !strcmp(argv[1],"reentry");
    atexit(generic_cleanup);
    if(!strcmp(argv[1],"alias-first")) NS_EXIT_DUMP(held_cleanup);
    NSExitDumpRegisterNoRescue("held", "thread-affine fixture", held_cleanup);
    if(!strcmp(argv[1],"alias-last")) NS_EXIT_DUMP(held_cleanup);
    // A real foreign dylib callback must also be held even if explicitly named.
    NSExitDumpRegisterNamed("foreign-abort", (void (*)(void))dlsym(RTLD_DEFAULT,"abort"));
    if(strcmp(argv[1],"early")) NSExitDumpBarrier();
    if(armed && strcmp(argv[1],"fixed")) {
        NS_EXIT_DUMP(diagnostic);
        if(!normal) NS_EXIT_DUMP(diagnostic); // duplicate registration, one fatal report
    }
    if(!strcmp(argv[1],"mismatch")) NSExitDumpRegisterNamed("ns_realm_split_report", diagnostic);
    if(fixed) {
        s_arena_past_ram_fault_armed = s_dsi_band_armed = s_fho_armed = s_mrt_registered = 1;
        if(!strcmp(argv[1],"both")) {
            NS_EXIT_DUMP(ns_arena_past_ram_fault_report);
            NS_EXIT_DUMP(ns_dsi_band_report);
            NS_EXIT_DUMP(ns_fault_handoff_report);
            NS_EXIT_DUMP(ns_mrt_report);
            NS_EXIT_DUMP(ns_realm_split_report);
        }
    }
    if(normal) return 0; // real libc forwarding, no manual rescue
    ns_fatal_exit_dumps("fixture");
    ns_fatal_exit_dumps("second");
    if(!strcmp(argv[1],"drain")) NSExitDumpRunPreBarrier("after-fatal");
    memory_live = false; // report assertions prove rescue preceded release
    fflush(nullptr);
    _exit(0);
}
'''
        # Normal exit cannot include the foreign abort callback. All other cases
        # exercise the real foreign-image classifier without mocking dladdr.
        fixture = fixture.replace('NSExitDumpRegisterNamed("foreign-abort",',
                                  'if(!normal) NSExitDumpRegisterNamed("foreign-abort",')
        cpp = directory / 'fixture.cpp'
        cpp.write_text(fixture)
        cls.fixture = fixture
        cls.directory = directory
        cls.exe = directory / 'fixture'
        subprocess.run(['c++', '-std=c++11', '-I'+str(ROOT/'src/include'), str(cpp),
                        str(ROOT/'src/machine/ns_exit_dumps.cpp'), '-o', str(cls.exe)], check=True, timeout=120)

    def run_case(self, mode, fixed=False):
        env = dict(os.environ, NS_FATAL_EXIT_DUMPS='1' if fixed else '0')
        result = subprocess.run([str(self.exe), mode], env=env, text=True, capture_output=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stderr)
        return result.stderr

    def test_registered_off_fixed_gate_and_reentry(self):
        for mode in ('late', 'early', 'reentry', 'drain', 'alias-first', 'alias-last'):
            with self.subTest(mode=mode):
                output = self.run_case(mode)
                self.assertEqual(output.count('WITNESS diagnostic\n'), 1, output)
                self.assertNotIn('WITNESS held', output)
                self.assertNotIn('WITNESS selector', output)
                if mode != 'drain': self.assertNotIn('WITNESS generic', output)
                self.assertIn('fatal rescue done: ran=1', output)

    def test_unarmed(self):
        output = self.run_case('unarmed')
        self.assertNotIn('WITNESS', output)
        self.assertNotIn('fatal rescue', output)

    def test_fixed_fallback_and_registered_no_duplicates(self):
        for mode in ('fixed', 'both', 'mismatch'):
            output = self.run_case(mode, fixed=True)
            for tag in ('selector', 'edp', 'aperture', 'arena', 'dsi', 'handoff', 'memretry', 'realm'):
                self.assertEqual(output.count('WITNESS '+tag+'\n'), 1, output)
            self.assertNotIn('WITNESS generic', output)
            self.assertNotIn('WITNESS held', output)

    def test_mutations_are_observable(self):
        registry = (ROOT/'src/machine/ns_exit_dumps.cpp').read_text()
        for name, fixture, mutated in (
            ('omit', self.fixture.replace('NSExitDumpRunFatalRegistered(site);', ''), registry),
            ('generic', self.fixture, registry.replace('!entry.explicit_dump || ', '')),
            ('held-alias', self.fixture, registry.replace('fatal_function_is_held(entry.fn, count)', 'entry.no_rescue')),
        ):
            with self.subTest(mutation=name):
                cpp = self.directory/(name+'.cpp')
                reg = self.directory/(name+'-registry.cpp')
                exe = self.directory/name
                cpp.write_text(fixture)
                reg.write_text(mutated)
                subprocess.run(['c++', '-std=c++11', '-I'+str(ROOT/'src/include'),
                                str(cpp), str(reg), '-o', str(exe)], check=True, timeout=120)
                run = subprocess.run([str(exe), 'alias-last' if name == 'held-alias' else 'late'], text=True, capture_output=True,
                                     env=dict(os.environ, NS_FATAL_EXIT_DUMPS='0'), timeout=30)
                self.assertEqual(run.returncode, 0, run.stderr)
                if name == 'omit':
                    self.assertNotIn('WITNESS diagnostic', run.stderr)
                elif name == 'generic':
                    self.assertIn('WITNESS generic', run.stderr)
                else:
                    self.assertIn('WITNESS held', run.stderr)
                # These are the same positive/exclusion predicates used above;
                # each deliberate regression must violate at least one.
                self.assertFalse(run.stderr.count('WITNESS diagnostic\n') == 1
                                 and 'WITNESS generic' not in run.stderr
                                 and 'WITNESS held' not in run.stderr)

    @unittest.skipUnless(sys.platform == "darwin",
                         "UNMEASURED: real atexit forwarding requires Darwin export; "
                         "Linux baseline dlsym(RTLD_NEXT, atexit) has no target")
    def test_normal_exit_uses_libc(self):
        output = self.run_case('normal')
        self.assertEqual(output.count('WITNESS diagnostic\n'), 1, output)
        self.assertEqual(output.count('WITNESS generic\n'), 1, output)
        self.assertEqual(output.count('WITNESS held\n'), 1, output)
        self.assertLess(output.index('WITNESS diagnostic'), output.index('WITNESS generic'))
        self.assertNotIn('fatal rescue', output)

class FatalDetlogIntegrationTest(unittest.TestCase):
    """Real recorder/registry/dispatcher, actual aborts; no guest/ROM/VM/medium.

    Unrelated fixed-list reports are witnesses. Darwin alone can exercise this
    interposer's real libc atexit forwarding; abort/rescue controls are portable.
    """
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='fatal-detlog-')
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.directory = Path(cls.tmp.name)
        retain = os.environ.get('NS_FATAL_DETLOG_TEST_ARTIFACTS')
        if retain:
            root = Path(retain).resolve()
            if root == ROOT.parent or ROOT.parent in root.parents:
                raise ValueError('detlog artifacts must be outside the checkout')
            root.mkdir(parents=True, exist_ok=True)
            # Never overwrite a previous failed control or treatment.
            cls.directory = Path(tempfile.mkdtemp(prefix='real-recorder-', dir=root))
        source = SOURCE.read_text()
        start = source.index('extern "C" void ns_vm_selector_census_fatal_dump(void);')
        end = source.index('\n/* Consume the sealed DSI outcome', start)
        cls.fixture = r'''
#include "ns_exit_dumps.h"
#include "ns_detlog.h"
#include "ns_virt_tick.h"
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <csignal>
#include <sys/resource.h>
#include <unistd.h>
#include <dlfcn.h>
static void ns_fatal_exit_dumps(const char *);
static bool reenter;
static void witness(const char *tag) { fprintf(stderr,"WITNESS %s\n",tag); }
extern "C" void ns_vm_selector_census_fatal_dump(void) { witness("selector"); }
static void ns_edp_redirect_report(FILE *) { witness("edp"); }
static void ns_irp_redirect_report(FILE *) {}
namespace newsheep { namespace nkdr { namespace internal {
void guest_data_mmu_live_host_aperture_report() { witness("aperture"); }
}}}
static int s_arena_past_ram_fault_armed=-1, s_dsi_band_armed, s_fho_armed, s_mrt_registered;
static void ns_arena_past_ram_fault_report() { witness("arena"); }
static void ns_dsi_band_report() { witness("dsi"); }
static void ns_fault_handoff_report() { witness("handoff"); }
static void ns_mrt_report() { witness("memretry"); }
static void ns_realm_split_report() { witness("realm"); }
static void (*ns_fptb_hook_fatal)(const char *);
static void diagnostic() {
    assert(NSExitDumpInFatalRescue());
    witness("diagnostic");
    if(reenter) {
        ns_fatal_exit_dumps("recursive-dispatcher");
        NSExitDumpRunFatalRegistered("recursive-registry");
        assert(NSExitDumpInFatalRescue());
    }
}
static void generic_cleanup() { witness("generic"); }
static void held_cleanup() { witness("held"); }
static void late_term() {
    assert(!NSExitDumpInFatalRescue());
    witness("late-term-exit");
    ns_detlog_flush(NS_DETLOG_END_EXIT);
}
static void stop_hook() { witness("budget-stop"); }
''' + source[start:end] + r'''
int main(int argc, char **argv) {
    assert(argc == 2);
    struct rlimit core = {0,0};
    assert(setrlimit(RLIMIT_CORE, &core) == 0);
    const char *mode = argv[1];
    const bool normal = !strcmp(mode,"normal"), term = !strcmp(mode,"term");
    const bool late = !strcmp(mode,"late-term");
    assert(!NSExitDumpInFatalRescue());
    reenter = !strcmp(mode,"reentry");
    atexit(generic_cleanup);
    if(!strcmp(mode,"alias-first")) NS_EXIT_DUMP(held_cleanup);
    NSExitDumpRegisterNoRescue("held", "thread-affine fixture", held_cleanup);
    if(!strcmp(mode,"alias-last")) NS_EXIT_DUMP(held_cleanup);
    if(!normal && !term && !late) {
        void (*foreign_abort)(void) = (void (*)(void))dlsym(RTLD_DEFAULT,"abort");
        assert(foreign_abort);
        const int before = NSExitDumpCount();
        assert(NSExitDumpRegisterNamed("foreign-abort", foreign_abort) == 0);
        assert(NSExitDumpCount() == before + 1);
        witness("foreign-registered");
    }
    // Late-term first drains only diagnostics, then arms a new real recorder.
    // Its term flush must see EXIT rather than a sticky fatal once-latch.
    if(late) {
        NS_EXIT_DUMP(diagnostic);
        ns_fatal_exit_dumps("before-recorder");
        assert(!NSExitDumpInFatalRescue());
    }
    const bool armed = ns_detlog_init_from_env();
    assert(armed == (strcmp(mode,"unarmed") != 0));
    ns_detlog_set_stop_hook(stop_hook);
    if(!strcmp(mode,"budget-work")) {
        ns_virt_tick_state()->counting = 1;
        ns_virt_tick_state()->work = 7;
        ns_detlog_require_work_counter(1);
    }
    const uint64_t ord[4] = {1,0,0,0};
    ns_detlog_cpu(NS_DETLOG_K_MFTB,0x5031aaa0,0x1234,268,0xabcd,ord);
    if(normal) return 0;
    if(!term && !late) {
        NS_EXIT_DUMP(diagnostic);
        NS_EXIT_DUMP(diagnostic); // fatal claim coalesces by callback
    }
    if(late) NS_EXIT_DUMP(late_term);
    if(strcmp(mode,"early")) NSExitDumpBarrier();
    if(term || late) {
        NSExitDumpRunPreBarrier("fixture-term");
        NSExitDumpRunPreBarrier("second-term");
        _exit(0);
    }
    if(strcmp(mode,"direct-abort")) {
        ns_fatal_exit_dumps("real-recorder");
        ns_fatal_exit_dumps("second-dispatcher");
        NSExitDumpRunFatalRegistered("second-registry");
        assert(!NSExitDumpInFatalRescue());
        // Fatal rescue must already save ABORT even if another diagnostic changes
        // the signal disposition. A subsequent EXIT flush must not overwrite it.
        ns_detlog_flush(NS_DETLOG_END_EXIT);
        if(!strcmp(mode,"signal-reset")) signal(SIGABRT, SIG_DFL);
    }
    witness("before-abort");
    abort();
}
'''
        cls.exe = cls.directory/'fixture'
        cpp = cls.directory/'fixture.cpp'
        cpp.write_text(cls.fixture)
        argv = ['c++', '-std=c++11', '-I'+str(ROOT/'src/include'), str(cpp),
                str(ROOT/'src/machine/ns_exit_dumps.cpp'),
                str(ROOT/'src/machine/ns_detlog.cpp'), '-o', str(cls.exe)]
        compiled = subprocess.run(argv, text=True, capture_output=True, timeout=120)
        (cls.directory/'compile.stdout').write_text(compiled.stdout)
        (cls.directory/'compile.stderr').write_text(compiled.stderr)
        manifest = {'compile_argv': argv, 'compile_exit': compiled.returncode,
                    'head': subprocess.check_output(['git','-C',str(ROOT),'rev-parse','HEAD'], text=True, timeout=60).strip(),
                    'sources': {str(p): hashlib.sha256(p.read_bytes()).hexdigest() for p in
                                (SOURCE, ROOT/'src/machine/ns_exit_dumps.cpp',
                                 ROOT/'src/machine/ns_detlog.cpp', ROOT/'src/include/ns_exit_dumps.h')},
                    'binary_sha256': hashlib.sha256(cls.exe.read_bytes()).hexdigest() if cls.exe.exists() else None}
        (cls.directory/'manifest.json').write_text(json.dumps(manifest, indent=2)+'\n')
        if compiled.returncode:
            raise RuntimeError(compiled.stderr)

    def run_case(self, mode, reason=3, fixed=False):
        path = self.directory/(mode+('-fixed' if fixed else '')+'.bin')
        env = {k:v for k,v in os.environ.items() if not k.startswith('NS_')}
        env.update(NS_DETLOG='0' if mode == 'unarmed' else str(path), NS_DETLOG_CAP='4',
                   NS_FATAL_EXIT_DUMPS='1' if fixed else '0')
        if mode == 'budget-records': env['NS_DETLOG_BUDGET'] = '1'
        if mode == 'budget-work': env['NS_DETLOG_BUDGET_WORK'] = '7'
        run = subprocess.run([str(self.exe), mode], env=env, text=True, capture_output=True, timeout=15)
        prefix = path.with_suffix('')
        prefix.with_suffix('.stdout').write_text(run.stdout)
        prefix.with_suffix('.stderr').write_text(run.stderr)
        data = path.read_bytes() if path.exists() else b''
        observed = struct.unpack_from('<I', data, 20)[0] if len(data) >= 24 else None
        prefix.with_suffix('.json').write_text(json.dumps({'mode': mode, 'env': {k:v for k,v in env.items() if k.startswith('NS_')},
            'returncode': run.returncode, 'bytes': len(data), 'end_reason': observed}, indent=2)+'\n')
        self.assertEqual(run.returncode, 0 if mode in ('normal','term','late-term') else -signal.SIGABRT, run.stderr)
        if mode == 'unarmed':
            self.assertFalse(path.exists())
            return run.stderr
        self.assertIn('[DETLOG] ARMED', run.stderr)
        self.assertEqual(len(data), 320, run.stderr)
        self.assertEqual(data[:8], b'NSDETLG1')
        self.assertEqual(struct.unpack_from('<III', data, 8), (1,256,64))
        self.assertEqual(observed, reason, run.stderr)
        self.assertGreater(struct.unpack_from('<I', data, 24)[0], 0)
        # Exact header counts/event prove that this real recorder was live.
        self.assertEqual(struct.unpack_from('<QQQ', data, 48), (1,1,0))
        self.assertEqual(struct.unpack_from('<I', data, 260)[0], 0x5031aaa0)
        self.assertEqual(struct.unpack_from('<Q', data, 304)[0], 0x1234)
        if mode != 'normal': self.assertNotIn('WITNESS held', run.stderr)
        return run.stderr

    @unittest.skipUnless(sys.platform == 'darwin', 'UNMEASURED: real libc atexit forwarding requires Darwin')
    def test_normal_and_term_exit(self):
        for mode in ('normal','term'):
            with self.subTest(mode=mode):
                output = self.run_case(mode, reason=2)
                self.assertNotIn('fatal rescue', output)
                self.assertEqual(output.count('[DETLOG] WROTE'), 1)
                self.assertIn('WITNESS generic', output)

    def test_context_clears_for_later_term_recorder(self):
        output = self.run_case('late-term', reason=2)
        self.assertEqual(output.count('WITNESS late-term-exit'), 1)
        self.assertEqual(output.count('WITNESS diagnostic\n'), 1)
        self.assertEqual(output.count('[DETLOG] WROTE'), 1)

    def test_actual_abort_controls_and_exclusions(self):
        for mode in ('direct-abort','controlled','early','reentry','alias-first','alias-last','signal-reset','unarmed'):
            with self.subTest(mode=mode):
                output = self.run_case(mode)
                self.assertEqual(output.count('WITNESS before-abort'), 1)
                self.assertEqual(output.count('WITNESS foreign-registered'), 1)
                self.assertNotIn('WITNESS generic', output)
                self.assertNotIn('WITNESS held', output)
                self.assertNotRegex(output, r'fatal rescue #\d+ foreign-abort')
                if mode == 'direct-abort':
                    self.assertNotIn('fatal rescue', output)
                else:
                    self.assertEqual(output.count('WITNESS diagnostic\n'), 1)
                    self.assertEqual(output.count(' exit_flush why='), 0 if mode == 'unarmed' else 1)

    def test_earlier_budgets_win_over_fatal_and_signal(self):
        for mode, reason in (('budget-records',1),('budget-work',4)):
            with self.subTest(mode=mode):
                output = self.run_case(mode, reason=reason)
                self.assertEqual(output.count('WITNESS budget-stop'), 1)
                self.assertEqual(output.count('[DETLOG] WROTE'), 1)
                self.assertEqual(output.count('WITNESS diagnostic\n'), 1)
                self.assertIn(' exit_flush why=', output)

    def test_fixed_list_does_not_change_abort_reason(self):
        output = self.run_case('controlled', fixed=True)
        self.assertEqual(output.count('WITNESS diagnostic\n'), 1)
        self.assertEqual(output.count('WITNESS selector\n'), 1)

class FatalTraceBufferIntegrationTest(unittest.TestCase):
    """Actual trace ring + registry + extracted production CPU-fatal dispatcher.

    No guest, CPU simulation, RAM capture or generic signal handler is involved.
    Fixed-list reports are inert fixture witnesses; abort status stays real.
    """
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='fatal-trace-buffer-')
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.directory = Path(cls.tmp.name)
        retain = os.environ.get('NS_FATAL_TRACE_TEST_ARTIFACTS')
        if retain:
            destination = Path(retain).resolve()
            if destination == ROOT.parent or ROOT.parent in destination.parents:
                raise ValueError('trace test artifacts must be outside checkout')
            destination.mkdir(parents=True, exist_ok=True)
            cls.directory = Path(tempfile.mkdtemp(prefix='actual-trace-', dir=destination))
        source = SOURCE.read_text()
        start = source.index('extern "C" void ns_vm_selector_census_fatal_dump(void);')
        end = source.index('\n/* Consume the sealed DSI outcome', start)
        cls.fixture = r'''
#include "ns_exit_dumps.h"
#include "ns_trace_buffer.h"
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/resource.h>
#include <unistd.h>
extern "C" void ns_vm_selector_census_fatal_dump(void) {}
static void ns_edp_redirect_report(FILE *) {}
static void ns_irp_redirect_report(FILE *) {}
namespace newsheep { namespace nkdr { namespace internal {
void guest_data_mmu_live_host_aperture_report() {}
}}}
static int s_arena_past_ram_fault_armed=-1,s_dsi_band_armed,s_fho_armed,s_mrt_registered;
static void ns_arena_past_ram_fault_report() {}
static void ns_dsi_band_report() {}
static void ns_fault_handoff_report() {}
static void ns_mrt_report() {}
static void ns_realm_split_report() {}
static void (*ns_fptb_hook_fatal)(const char *);
''' + source[start:end] + r'''
static void term_exit() { NSExitDumpRunPreBarrier("actual-trace-term"); _exit(0); }
int main(int argc,char**argv) {
    assert(argc==2);
    struct rlimit core={0,0};assert(!setrlimit(RLIMIT_CORE,&core));
    const char*mode=argv[1];
    bool early=!strcmp(mode,"fatal-early")||!strcmp(mode,"term-early");
    bool term=!strncmp(mode,"term-",5);
    bool armed=getenv("NS_OFCI_TRACE")&&strcmp(getenv("NS_OFCI_TRACE"),"0");
    if(!early) { NSExitDumpBarrier(); if(term) atexit(term_exit); }
    const int before=NSExitDumpCount();
    if(!strcmp(mode,"init-only")) ns_tracebuf_init();
    if(armed) {
        const int count=!strcmp(mode,"fatal-ring")?3000:3;
        for(int i=0;i<count;++i)
            ns_tracebuf_printf("OFCI-STRICT","copied-sentinel i=%d source=fixture",i);
        assert(ns_tracebuf_active());
    }
    assert(NSExitDumpCount()==before+(armed||!strcmp(mode,"init-only")?1:0));
    // Anything emitted before this marker was an unwanted append-path write.
    fprintf(stderr,"WITNESS append-complete\n");fflush(stderr);
    if(early) { NSExitDumpBarrier(); if(term) atexit(term_exit); }
    if(!strcmp(mode,"normal-manual")) ns_tracebuf_flush();
    if(!strncmp(mode,"normal",6)||term) return 0;
    if(strcmp(mode,"direct-abort")) {
        ns_fatal_exit_dumps("actual-trace-fixture");
        ns_fatal_exit_dumps("second-dispatcher");
        NSExitDumpRunFatalRegistered("second-registry");
    }
    abort();
}
'''
        cls.exe = cls.directory/'fixture'
        cls.cpp = cls.directory/'fixture.cpp'
        cls.cpp.write_text(cls.fixture)
        cls.compile(cls.exe)

    @classmethod
    def compile(cls, exe, registry=None):
        registry = registry or ROOT/'src/machine/ns_exit_dumps.cpp'
        argv = ['c++','-std=c++11','-O2','-I'+str(ROOT/'src/include'),str(cls.cpp),
                str(registry),str(ROOT/'src/machine/ns_trace_buffer.cpp'),'-o',str(exe)]
        run = subprocess.run(argv,text=True,capture_output=True, timeout=120)
        exe.with_suffix('.compile.stdout').write_text(run.stdout)
        exe.with_suffix('.compile.stderr').write_text(run.stderr)
        if run.returncode: raise RuntimeError(run.stderr)
        exe.with_suffix('.manifest.json').write_text(json.dumps({
            'argv':argv,'head':subprocess.check_output(['git','-C',str(ROOT),'rev-parse','HEAD'],text=True, timeout=60).strip(),
            'sha256':{str(p):hashlib.sha256(p.read_bytes()).hexdigest() for p in
                      (SOURCE,cls.cpp,registry,ROOT/'src/machine/ns_trace_buffer.cpp')},
            'binary_sha256':hashlib.sha256(exe.read_bytes()).hexdigest()},indent=2)+'\n')

    def run_case(self, mode, exe=None):
        exe = exe or self.exe
        env = {k:v for k,v in os.environ.items() if not k.startswith('NS_')}
        env.update(NS_OFCI_TRACE='0' if mode in ('unarmed','init-only') else 'buf',
                   NS_M18_TRACEBUF_LINES='1024',NS_M18_TRACEBUF_MODE='ring',NS_FATAL_EXIT_DUMPS='0')
        run = subprocess.run([str(exe),mode],env=env,text=True,capture_output=True,timeout=15)
        prefix = self.directory/(exe.name+'-'+mode)
        prefix.with_suffix('.stderr').write_text(run.stderr)
        prefix.with_suffix('.stdout').write_text(run.stdout)
        prefix.with_suffix('.json').write_text(json.dumps({'mode':mode,'returncode':run.returncode,
            'env':{k:v for k,v in env.items() if k.startswith('NS_')}},indent=2)+'\n')
        self.assertEqual(run.returncode,0 if mode.startswith(('normal','term-')) else -signal.SIGABRT,run.stderr)
        before, marker, _ = run.stderr.partition('WITNESS append-complete\n')
        self.assertTrue(marker,run.stderr)
        self.assertNotIn('[TRACEBUF]',before)
        self.assertNotIn('copied-sentinel',before)
        if sys.platform == 'darwin':
            self.assertEqual(before,'',run.stderr)
        # Linux may print the existing registry's missing-libc-atexit diagnostic;
        # its manual fatal rescue is still real. No trace bytes may precede the
        # marker on either platform. Normal forwarding remains Darwin-qualified.
        return run.stderr

    def test_controlled_fatal_actual_buffered_sentinel(self):
        for mode in ('fatal-early','fatal-late'):
            with self.subTest(mode=mode):
                out = self.run_case(mode)
                self.assertEqual(out.count('[OFCI-STRICT] copied-sentinel'),3,out)
                self.assertEqual(out.count('[TRACEBUF] flush:'),1,out)
                self.assertRegex(out,r'fatal rescue #\d+ ns_tracebuf_exit_flush')
                self.assertEqual(out.count('ns_tracebuf_exit_flush why='),1,out)
                self.assertIn('3 line(s) appended, 3 retained',out)

    def test_ring_bound_and_opt_in_controls(self):
        out = self.run_case('fatal-ring')
        self.assertEqual(out.count('[OFCI-STRICT] copied-sentinel'),1024,out)
        self.assertIn('3000 line(s) appended, 1024 retained (cap 1024), 1976 dropped',out)
        self.assertIn('i=2999 source=fixture',out)
        self.assertNotIn('i=0 source=fixture',out)
        for mode in ('unarmed','init-only','direct-abort'):
            out = self.run_case(mode)
            self.assertNotIn('[TRACEBUF]',out)
            self.assertNotIn('copied-sentinel',out)
            if mode == 'unarmed': self.assertNotIn('ns_tracebuf_exit_flush',out)

    @unittest.skipUnless(sys.platform == 'darwin','UNMEASURED: real libc atexit forwarding requires Darwin')
    def test_normal_term_and_manual_no_duplicate(self):
        for mode in ('normal','normal-manual','term-early','term-late'):
            with self.subTest(mode=mode):
                out = self.run_case(mode)
                self.assertEqual(out.count('[OFCI-STRICT] copied-sentinel'),3,out)
                self.assertEqual(out.count('[TRACEBUF] flush:'),1,out)
                self.assertNotIn('0 line(s) appended',out)
                self.assertNotIn('fatal rescue',out)

    def test_bare_registration_mutant_reproduces_loss(self):
        source = (ROOT/'src/machine/ns_exit_dumps.cpp').read_text()
        old = 'return NSExitDumpRegisterNamed("ns_tracebuf_exit_flush", fn);'
        self.assertEqual(source.count(old),1)
        registry = self.directory/'bare-registry.cpp'
        registry.write_text(source.replace(old,'return atexit(fn);'))
        exe = self.directory/'bare-registration'
        self.compile(exe,registry)
        out = self.run_case('fatal-late',exe)
        # Same real producer and fatal dispatcher, only registration eligibility
        # differs. This deliberate defect must fail the positive sentinel test.
        self.assertNotIn('copied-sentinel',out)
        self.assertNotIn('[TRACEBUF]',out)
        self.assertFalse(out.count('[OFCI-STRICT] copied-sentinel')==3)


if __name__ == '__main__':
    unittest.main()
