#!/usr/bin/env python3
"""Run the actual Unix serial backend lifecycle paths against test fixtures.

Each case extracts functions from shared/Unix/serial_unix.cpp, swaps host calls
where stated for counters or bounded test doubles, and runs mutant controls to
show each assertion can fail. No serial device, guest or emulator runs (the
pty-reap case forks bounded signal-ignoring test children to exercise real
waitpid/kill cleanup).

What each case pins:
- model: a semaphore that was initialised is destroyed on failure and one that
  was not is left alone; a positive Mach kern_return_t from sem_init is a
  failure; fd 0 is a real descriptor and is closed.
- threads: with real host threads and no pthread cancellation, open cleanup and
  ~XSERDPort set quitting and wake waiting workers before joining them.
- mach (macOS only): real open and ~XSERDPort plus real input_func/output_func
  on the Mach semaphore shim, with and without HAVE_PTHREAD_CANCEL.
- wait failures: input_func and output_func treat failed/aborted sem_wait as
  no command (retrying only transient interrupts and exiting on other errors).
- close fd 0: XSERDPort::close() closes descriptor 0 once and resets fd to -1.
- parity: XSERDPort::configure() puts PARENB/PARODD in c_cflag (where termios
  reads them), not c_oflag, for odd, even and no parity (nerdistmonk
  basilisk68k f33c6a9b99).
- pty / pty reap: open_pty releases the parent's slave fd (and clears pid on
  fork failure), and a failed open after open_pty reaps a forked child without
  hanging even when it ignores SIGHUP/SIGTERM.
"""
from pathlib import Path
import os
import signal
import subprocess
import sys
import tempfile
import unittest

SRC_DIR = Path(__file__).resolve().parents[2]
SOURCE = SRC_DIR / 'Unix' / 'serial_unix.cpp'


def function(text, signature):
    """Return one function definition by brace matching (no braces in its comments)."""
    start = text.index(signature)
    i = text.index('{', start) + 1
    depth = 1
    while depth:
        depth += (text[i] == '{') - (text[i] == '}')
        i += 1
    return text[start:i] + '\n'


def replace_all(code, pairs):
    for old, new in pairs:
        code = code.replace(old, new)
    return code


OPEN = 'int16 XSERDPort::open('

# XSERDPort::open has an `#if defined(__linux__)` (and a FreeBSD/NetBSD)
# branch that fstat()s the new descriptor to tell a parallel port from a
# serial one. Linux CI compiles that branch, so the fixtures need its names:
# the real <sys/stat.h> for struct stat and S_ISCHR, and the same Linux
# headers serial_unix.cpp uses for MAJOR and LP_MAJOR. fstat itself is
# replaced (the fd is fake) by one that reports a character device whose
# major number is not LP_MAJOR (and not 16 on the BSDs), so the port stays
# `serial` and reaches tcgetattr exactly as on macOS.
STAT_FAKES = r'''
#include <sys/stat.h>
#ifdef __linux__
#include <linux/major.h>
#include <linux/kdev_t.h>
#endif
static int fake_fstat(int,struct stat*st){*st={};st->st_mode=S_IFCHR;st->st_rdev=0;return 0;}
'''
STAT_SWAP = ('fstat(fd, &st)', 'fake_fstat(fd, &st)')

MODEL_PREFIX = STAT_FAKES + r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
using uint16=uint16_t;using int16=int16_t;
enum {noErr=0,openErr=-23,O_RDWR=2,TCSAFLUSH=0,HUPCL=1,VMIN=0,VTIME=1};
struct termios{int c_cflag=0;int c_cc[2]={};};using sem_t=int;using pthread_t=int;using pthread_attr_t=int;
static int step,fail_step,fail_value=-1,created,joined,blocked_join,initialized,destroyed,closed,posted,fd_value=7;static bool fail_tc;
static int fake_open(const char*,int){return fd_value;}static int fake_close(int){closed++;return 0;}
static int tcgetattr(int,termios*){return fail_tc?-1:0;}static void cfmakeraw(termios*){}
static int tcsetattr(int,int,termios*){return 0;}
static int sem_init(sem_t*s,int,int){step++;if(step==fail_step)return fail_value;*s=++initialized;return 0;}
static int sem_destroy(sem_t*){destroyed++;return 0;}
static int sem_post(sem_t*){posted++;return 0;}
static int pthread_create(pthread_t *id,pthread_attr_t*,void*(*)(void*),void*){step++;if(step==fail_step)return -1;*id=++created;return 0;}
static int pthread_join(pthread_t,void*){joined++;if(!posted)blocked_join++;return 0;} // Model a worker already waiting.
struct XSERDPort{
 const char*device_name="fake";enum {serial,parallel,pty,midi} protocol=serial;int fd=-1,pid=0;
 enum ReqState {REQ_IDLE=0,REQ_ACTIVE=1,REQ_DONE=2};
 ReqState read_state=REQ_IDLE,write_state=REQ_IDLE;
 bool read_worker_busy=false,write_worker_busy=false,read_worker_exited=false,write_worker_exited=false;
 bool read_killed=false,write_killed=false,quitting=false,input_thread_active=false,output_thread_active=false,input_thread_cancel=false,output_thread_cancel=false;
 pthread_attr_t thread_attr=0;pthread_t input_thread=0,output_thread=0;sem_t input_signal=0,output_signal=0;termios mode;
 bool open_pty(){return false;}void reap_pty_child(){}bool open_cancel_pipes(){return true;}void close_cancel_pipes(){}
 void signal_all_cancel_pipes(){}void configure_fd_nonblock(){}bool configure(uint16){return true;}
 static void*input_func(void*){return nullptr;}static void*output_func(void*){return nullptr;}
 int16 open(uint16);
};
'''
MODEL_MAIN = r'''
static void reset(){step=created=joined=blocked_join=initialized=destroyed=closed=posted=0;fd_value=7;}
int main(){
 // Second semaphore initialization fails; the first is released.
 reset();fail_step=2;{XSERDPort p;assert(p.open(0)==openErr);assert(p.protocol==XSERDPort::serial);}assert(initialized==1 && destroyed==1 && closed==1);
 // Output thread creation fails after the input worker started; cleanup posts before joining.
 reset();fail_step=4;{XSERDPort p;assert(p.open(0)==openErr);}assert(created==1 && joined==1 && blocked_join==0 && initialized==2 && destroyed==2);
 // Input creation fails while output creation still succeeds.
 reset();fail_step=3;{XSERDPort p;assert(p.open(0)==openErr);}assert(created==1 && joined==1 && blocked_join==0 && initialized==2 && destroyed==2);
 // Descriptor zero is valid and must be closed.
 reset();fd_value=0;fail_tc=true;{XSERDPort p;assert(p.open(0)==openErr);assert(p.fd==-1);}assert(closed==1);fail_tc=false;
 // Mach semaphore_create reports KERN_RESOURCE_SHORTAGE (6), a positive value; no worker may start.
 reset();fail_step=1;fail_value=6;{XSERDPort p;assert(p.open(0)==openErr);}assert(initialized==0 && created==0 && closed==1);
 puts("modeled open failures: semaphore cleanup, worker wake, fd 0, and positive Mach error pass");
}
'''

THREAD_PREFIX = STAT_FAKES + r'''
#include <atomic>
#include <cassert>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <initializer_list> // for(int fail: {1,2}); not transitive on CI
#include <mutex>
#include <thread>
using uint16=uint16_t;using int16=int16_t;
enum {noErr=0,openErr=-23,O_RDWR=2,TCSAFLUSH=0,HUPCL=1,VMIN=0,VTIME=1};
struct termios{int c_cflag=0;int c_cc[2]={};};
struct Signal{std::mutex m;std::condition_variable cv;bool posted=false,waiting=false;};
using fake_sem_t=Signal;using fake_thread_t=std::thread*;using fake_attr_t=int;
static int create_attempt,fail_create,joined,destroyed;
static int fake_open(const char*,int){return 5;}static int fake_close(int){return 0;}
static int tcgetattr(int,termios*){return 0;}static void cfmakeraw(termios*){}static int tcsetattr(int,int,termios*){return 0;}
static int fake_sem_init(Signal*,int,int){return 0;}
static int fake_sem_destroy(Signal*){destroyed++;return 0;}
static int fake_sem_post(Signal*s){std::lock_guard<std::mutex> lock(s->m);s->posted=true;s->cv.notify_all();return 0;}
static int fake_join(fake_thread_t t,void*){t->join();delete t;joined++;return 0;}
struct XSERDPort{
 const char*device_name="fake";enum {serial,parallel,pty,midi} protocol=serial;int fd=-1,pid=0;
 enum ReqState {REQ_IDLE=0,REQ_ACTIVE=1,REQ_DONE=2};
 ReqState read_state=REQ_IDLE,write_state=REQ_IDLE;
 bool read_worker_busy=false,write_worker_busy=false,read_worker_exited=false,write_worker_exited=false;
 bool read_killed=false,write_killed=false,input_thread_active=false,output_thread_active=false;
 std::atomic<bool> quitting{false},input_thread_cancel{false},output_thread_cancel{false};
 fake_attr_t thread_attr=0;fake_thread_t input_thread=nullptr,output_thread=nullptr;Signal input_signal,output_signal;termios mode;
 bool open_pty(){return false;}void reap_pty_child(){}bool open_cancel_pipes(){return true;}void close_cancel_pipes(){}
 void signal_all_cancel_pipes(){}void configure_fd_nonblock(){}bool configure(uint16){return true;}
 static void wait_for_signal(Signal&s){std::unique_lock<std::mutex> lock(s.m);s.waiting=true;s.cv.notify_all();s.cv.wait(lock,[&]{return s.posted;});}
 static void*input_func(void*arg){auto*s=(XSERDPort*)arg;wait_for_signal(s->input_signal);assert(s->quitting);return nullptr;}
 static void*output_func(void*arg){auto*s=(XSERDPort*)arg;wait_for_signal(s->output_signal);assert(s->quitting);return nullptr;}
 int16 open(uint16);
};
// Start the worker and return only once it is blocked on its signal, so
// cleanup always meets a sleeping worker (the case that used to hang).
static int fake_create(fake_thread_t*t,fake_attr_t*,void*(*fn)(void*),void*arg){
 create_attempt++;if(create_attempt==fail_create)return 1;
 auto*s=(XSERDPort*)arg;Signal& sig=fn==XSERDPort::input_func?s->input_signal:s->output_signal;
 *t=new std::thread([=]{fn(arg);});std::unique_lock<std::mutex> lock(sig.m);sig.cv.wait(lock,[&]{return sig.waiting;});return 0;
}
'''
THREAD_MAIN = r'''
int main(){for(int fail: {1,2}){create_attempt=joined=destroyed=0;fail_create=fail;XSERDPort port;
 assert(port.open(0)==openErr);assert(joined==1 && destroyed==2 && port.fd==-1);}}
'''

# The macOS case runs the real input_func/output_func too, on the real Mach
# semaphore shim and real pthread_cancel. Only their guest-memory, I/O and
# interrupt calls are faked. ReadMacInt32 counts `stale_commands`: a worker
# that reaches it during open's cleanup has started a command whose parameter
# block no prime call set for this open. read()/write() become fake_read/
# fake_write, which keep the real calls' role as cancellation points through
# pthread_testcancel. fake_wait tells fake_create the worker is about to block
# in the real semaphore_wait, so cleanup meets a waiting worker.
MACH_PREFIX = r'''
#include <cassert>
#include <cerrno>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <poll.h>
#include <pthread.h>
#include <termios.h>
#include "semaphore.h"
using uint8=uint8_t;using uint16=uint16_t;using int16=int16_t;using int32=int32_t;using uint32=uint32_t;
enum {noErr=0,openErr=-23,O_RDWR=2,abortErr=-27,readErr=-19,writErr=-20};
enum {ioResult=16,ioBuffer=32,ioReqCount=36,ioActCount=40,serdtResult=36,INTFLAG_SERIAL=2};
#define D(x)
#define MONITOR 0
static int attempts,fail_create,joined,closed,destroyed;
static std::atomic<int> stale_commands,woke_without_quitting;
static std::mutex lock;static std::condition_variable ready;static bool waiting;
static char guest_buffer[64];
static uint32 ReadMacInt32(uint32){stale_commands++;return 0;}
static void WriteMacInt32(uint32,uint32){stale_commands++;}static void WriteMacInt16(uint32,uint16){}
static void*Mac2HostAddr(uint32){return guest_buffer;}
static void SetInterruptFlag(uint32){}static void TriggerInterrupt(){stale_commands++;}
static int32 fake_read(int,void*,uint32){stale_commands++;pthread_testcancel();return -1;}
static int32 fake_write(int,const void*,uint32){stale_commands++;pthread_testcancel();return -1;}
static int fake_open(const char*,int){return 5;}static int fake_close(int){closed++;return 0;}
static int fake_tcgetattr(int,termios*){return 0;}static int fake_tcsetattr(int,int,const termios*){return 0;}
static void fake_cfmakeraw(termios*){}
static int fake_destroy(semaphore_t*s){destroyed++;return semaphore_destroy(current_task(),*s);}
static int fake_join(pthread_t t,void**out){int res=pthread_join(t,out);if(!res)joined++;return res;}
static void signal_waiting(){std::lock_guard<std::mutex> hold(lock);waiting=true;ready.notify_all();}
struct XSERDPort;
static XSERDPort* active_mach_port=nullptr;
struct XSERDPort{
 const char*device_name="fake";enum {serial,parallel,pty,midi} protocol=serial;int fd=-1,pid=0;
 enum ReqState {REQ_IDLE=0,REQ_ACTIVE=1,REQ_DONE=2};
 std::mutex io_mutex;std::condition_variable io_cv;
 ReqState read_state=REQ_IDLE,write_state=REQ_IDLE;
 bool read_worker_busy=false,write_worker_busy=false,read_worker_exited=false,write_worker_exited=false;
 std::atomic<bool> read_killed{false},write_killed{false},quitting{false},input_thread_cancel{false},output_thread_cancel{false};
 bool input_thread_active=false,output_thread_active=false;
 std::atomic<bool> read_pending{false},read_done{false},write_pending{false},write_done{false};
 uint32 input_pb=0,output_pb=0,input_dt=0,output_dt=0;
 uint8 *input_buf=(uint8 *)guest_buffer;uint32 input_len=4;
 const uint8 *output_buf=(const uint8 *)guest_buffer;uint32 output_len=4;
 int16 read_result=0,write_result=0;
 pthread_attr_t thread_attr;pthread_t input_thread,output_thread;sem_t input_signal,output_signal;termios mode;
 XSERDPort(){pthread_attr_init(&thread_attr);}~XSERDPort(){pthread_attr_destroy(&thread_attr);}
 bool open_pty(){return false;}void reap_pty_child(){}bool open_cancel_pipes(){return true;}void close_cancel_pipes(){}
 void signal_all_cancel_pipes(){}void configure_fd_nonblock(){}int wait_fd_ready(short,bool is_out){return ((is_out?write_killed:read_killed)||quitting)?0:1;}
 bool configure(uint16){return true;}
 static void*input_func(void*arg);static void*output_func(void*arg);
 int16 open(uint16);
};
static kern_return_t fake_wait(semaphore_t*s){
 signal_waiting();
 kern_return_t r=sem_wait(s);
 if(active_mach_port && !active_mach_port->quitting) woke_without_quitting++;
 return r;
}
static int fake_create(pthread_t*t,pthread_attr_t*a,void*(*fn)(void*),void*arg){
 if(++attempts==fail_create)return 1;
 active_mach_port=(XSERDPort*)arg;
 {std::lock_guard<std::mutex> hold(lock);waiting=false;}
 int res=pthread_create(t,a,fn,arg);if(res)return res;
 std::unique_lock<std::mutex> hold(lock);ready.wait(hold,[]{return waiting;});return 0;
}
'''
MACH_MAIN = r'''
int main(){for(int i=0;i<20;i++)for(int fail: {1,2}){attempts=joined=closed=destroyed=0;stale_commands=0;woke_without_quitting=0;fail_create=fail;
 XSERDPort port;assert(port.open(0)==openErr);assert(joined==1 && closed==1 && destroyed==2 && port.fd==-1);
 assert(stale_commands==0 && woke_without_quitting==0 && "a worker started a command during open cleanup");}}
'''


PTY_PREFIX = r'''
#include <cassert>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>
static int fork_result,close_count,closed_fd;static bool allocate_ok=true;
static int pty_allocate(int*master,int*slave,char*name,int){if(!allocate_ok)return 0;*master=10;*slave=11;name[0]=0;return 1;}
static void pty_make_controlling_tty(int*,char*){}
static int fake_close(int fd){close_count++;closed_fd=fd;return 0;}
static int fake_fork(){assert(fork_result!=0);return fork_result;}
struct XSERDPort{const char*device_name="|fake";enum{serial,pty}protocol=serial;int fd=-1,pid=0;bool open_pty();};
'''
PTY_MAIN = r'''
int main(){
 {XSERDPort p;allocate_ok=false;fork_result=123;close_count=0;assert(!p.open_pty());assert(close_count==0 && p.fd==-1 && p.pid==0);}
 {XSERDPort p;allocate_ok=true;fork_result=-1;close_count=0;assert(!p.open_pty());assert(close_count==1 && closed_fd==11 && p.fd==10 && p.pid==0);}
 {XSERDPort p;fork_result=123;close_count=0;assert(p.open_pty());assert(close_count==1 && closed_fd==11 && p.fd==10 && p.pid==123);}
}
'''


CONFIGURE = 'bool XSERDPort::configure(uint16 config)'

# configure() runs against the real <termios.h> so PARENB/PARODD/INPCK carry
# their host bit values; only tcsetattr is swapped (the fd is fake).
PARITY_PREFIX = r'''
#include <termios.h>
#include <cassert>
#include <cstdint>
#include <cstdio>
#define D(x)
using uint16=uint16_t;using uint32=uint32_t;
static int set_calls;
static int fake_tcsetattr(int,int,const termios*){set_calls++;return 0;}
struct XSERDPort{enum {serial,parallel,pty,midi} protocol=serial;int fd=3;termios mode{};bool configure(uint16);};
'''
PARITY_MAIN = r'''
int main(){
 const uint16 base=stop10|data8|baud9600;
 XSERDPort p;
 assert(p.configure(base|oddParity));
 assert((p.mode.c_cflag&(PARENB|PARODD))==(PARENB|PARODD));assert(p.mode.c_iflag&INPCK);
 assert((p.mode.c_oflag&(PARENB|PARODD))==0);  // nothing leaks into output flags
 assert(p.configure(base|evenParity));
 assert((p.mode.c_cflag&PARENB)&&!(p.mode.c_cflag&PARODD));assert(p.mode.c_oflag==0);
 assert(p.configure(base|noParity));
 assert(!(p.mode.c_cflag&(PARENB|PARODD)));assert(!(p.mode.c_iflag&INPCK));assert(p.mode.c_oflag==0);
 assert(set_calls==3);
 puts("configure parity: PARENB/PARODD land in c_cflag for odd, even and none");
}
'''


class SerialUnixOpenTest(unittest.TestCase):
    def build(self, td, name, text, extra=()):
        src, exe = Path(td) / (name + '.cpp'), Path(td) / name
        src.write_text(text)
        built = subprocess.run(['clang++', '-std=c++17', *extra, str(src), '-o', str(exe)],
                               capture_output=True, text=True, timeout=120)
        self.assertEqual(built.returncode, 0, built.stderr)
        return exe

    def test_configure_sets_parity_in_control_flags(self):
        code = function(SOURCE.read_text(), CONFIGURE).replace(
            'tcsetattr(fd, TCSANOW, &mode)', 'fake_tcsetattr(fd, TCSANOW, &mode)')
        defs = (SRC_DIR / 'include' / 'serial_defs.h').read_text()
        prefix = PARITY_PREFIX + defs + '\n'
        with tempfile.TemporaryDirectory() as td:
            run = subprocess.run([str(self.build(td, 'parity', prefix + code + PARITY_MAIN))],
                                 capture_output=True, text=True, timeout=30)
            self.assertEqual(run.returncode, 0, 'actual XSERDPort::configure failed:\n' + run.stderr)
            mutants = {
                'odd parity in c_oflag': code.replace('mode.c_cflag |= PARODD;', 'mode.c_oflag |= PARODD;'),
                'parity enable dropped': code.replace('mode.c_cflag |= PARENB;', '(void)0;'),
                'no-parity leaves PARENB': code.replace('mode.c_cflag &= ~PARENB;', '(void)0;'),
            }
            for name, body in mutants.items():
                self.assertNotEqual(body, code, name)
                exe = self.build(td, 'mutant', prefix + body + PARITY_MAIN)
                self.assertNotEqual(subprocess.run([str(exe)], capture_output=True, timeout=30).returncode, 0, name)

    def test_model_open_failures(self):
        code = replace_all(function(SOURCE.read_text(), OPEN),
                           [('::open(device_name, O_RDWR)', 'fake_open(device_name, O_RDWR)'),
                            ('::close(fd)', 'fake_close(fd)'), STAT_SWAP])
        with tempfile.TemporaryDirectory() as td:
            run = subprocess.run([str(self.build(td, 'model', MODEL_PREFIX + code + MODEL_MAIN))],
                                 capture_output=True, text=True, timeout=30)
            self.assertEqual(run.returncode, 0, 'actual XSERDPort::open failed:\n' + run.stderr)
            mutants = {
                'sem_init checked with < 0': code.replace('if (sem_init(&input_signal, 0, 0) != 0)',
                                                          'if (sem_init(&input_signal, 0, 0) < 0)'),
                'input semaphore not destroyed': code.replace('sem_destroy(&input_signal);', '(void)0;'),
                'input worker not woken': code.replace('sem_post(&input_signal);', '(void)0;'),
                'output worker not woken': code.replace('sem_post(&output_signal);', '(void)0;'),
                'fd 0 treated as closed': code.replace('if (fd >= 0) {', 'if (fd > 0) {'),
            }
            for name, body in mutants.items():
                self.assertNotEqual(body, code, name)
                exe = self.build(td, 'mutant', MODEL_PREFIX + body + MODEL_MAIN)
                self.assertNotEqual(subprocess.run([str(exe)], capture_output=True, timeout=30).returncode, 0, name)

    def test_real_threads_cleanup_wakes_waiting_worker(self):
        code = replace_all(function(SOURCE.read_text(), OPEN),
                           [('::open(device_name, O_RDWR)', 'fake_open(device_name, O_RDWR)'),
                            ('::close(fd)', 'fake_close(fd)'), STAT_SWAP, ('sem_init(', 'fake_sem_init('),
                            ('sem_destroy(', 'fake_sem_destroy('), ('sem_post(', 'fake_sem_post('),
                            ('pthread_create(', 'fake_create('), ('pthread_join(', 'fake_join(')])
        with tempfile.TemporaryDirectory() as td:
            exe = self.build(td, 'threads', THREAD_PREFIX + code + THREAD_MAIN, ['-pthread'])
            try:
                run = subprocess.run([str(exe)], timeout=5, capture_output=True, text=True)
            except subprocess.TimeoutExpired:
                self.fail('actual XSERDPort::open cleanup hung joining a waiting worker')
            self.assertEqual(run.returncode, 0, run.stderr)
            # Control: without the wake the same fixture must hang, so the pass
            # above shows the wake is what lets cleanup finish.
            mutant = code.replace('fake_sem_post(&input_signal);', '(void)0;')
            self.assertNotEqual(mutant, code)
            exe = self.build(td, 'mutant', THREAD_PREFIX + mutant + THREAD_MAIN, ['-pthread'])
            with self.assertRaises(subprocess.TimeoutExpired):
                subprocess.run([str(exe)], timeout=2, capture_output=True)

    @unittest.skipUnless(sys.platform == 'darwin', 'Mach semaphore shim is macOS-only')
    def test_mach_cleanup_stops_workers_with_and_without_cancel(self):
        text = SOURCE.read_text()
        code = replace_all(function(text, OPEN),
                           [('::open(device_name, O_RDWR)', 'fake_open(device_name, O_RDWR)'),
                            ('::close(fd)', 'fake_close(fd)'), ('tcgetattr(', 'fake_tcgetattr('),
                            ('tcsetattr(', 'fake_tcsetattr('), ('cfmakeraw(', 'fake_cfmakeraw('),
                            ('sem_destroy(', 'fake_destroy('), ('pthread_create(', 'fake_create('),
                            ('pthread_join(', 'fake_join(')])
        workers = ''
        for name, sem, io in (('input_func', 'input_signal', 'read'), ('output_func', 'output_signal', 'write')):
            body = function(text, f'void *XSERDPort::{name}(')
            swapped = replace_all(body, [(f'sem_wait(&s->{sem})', f'fake_wait(&s->{sem})'),
                                         (f'{io}(s->fd,', f'fake_{io}(s->fd,')])
            self.assertEqual(swapped.count('fake_'), 2, name)
            workers += swapped

        def run(td, body, cancel, timeout=10):
            text = (MACH_PREFIX + ('#define HAVE_PTHREAD_CANCEL 1\n' if cancel else '')
                    + body + workers + MACH_MAIN)
            exe = self.build(td, 'mach', text, ['-pthread', '-I', str(SRC_DIR / 'Unix')])
            return subprocess.run([str(exe)], timeout=timeout, capture_output=True, text=True)

        with tempfile.TemporaryDirectory() as td:
            for cancel in (False, True):
                try:
                    result = run(td, code, cancel)
                except subprocess.TimeoutExpired:
                    self.fail(f'HAVE_PTHREAD_CANCEL={int(cancel)}: cleanup hung on a Mach semaphore wait')
                self.assertEqual(result.returncode, 0, f'HAVE_PTHREAD_CANCEL={int(cancel)}:\n' + result.stderr)

            # Control 1, both configurations: without `quitting = true` a woken
            # worker starts a command. With cancel this is the shipped macOS
            # defect (the aborted semaphore_wait falls through); the join
            # still returns, so only stale_commands can see it.
            no_quit = code.replace('quitting = true;', '(void)0;')
            self.assertEqual(code.count('quitting = true;'), 1)
            for cancel in (False, True):
                result = run(td, no_quit, cancel)
                self.assertNotEqual(result.returncode, 0, f'no quitting, cancel={int(cancel)}')
                self.assertIn('started a command', result.stderr)

            # Control 2, no-cancel build: without the wakes, cleanup must hang.
            no_wake = code.replace('sem_post(&input_signal);', '(void)0;').replace(
                'sem_post(&output_signal);', '(void)0;')
            self.assertEqual(code.count('sem_post('), 2)
            with self.assertRaises(subprocess.TimeoutExpired):
                run(td, no_wake, False, timeout=3)
            # Not a control: with HAVE_PTHREAD_CANCEL the same no-wake body
            # does not hang on macOS, because pthread_cancel aborts the Mach
            # wait. The wake is pinned only by the no-cancel build above.


    def test_open_pty_releases_parent_slave(self):
        actual = function(SOURCE.read_text(), 'bool XSERDPort::open_pty(').replace(
            'fork()', 'fake_fork()').replace('::close(', 'fake_close(')
        with tempfile.TemporaryDirectory() as td:
            run = subprocess.run([str(self.build(td, 'pty', PTY_PREFIX + actual + PTY_MAIN))],
                                 capture_output=True, text=True, timeout=30)
            self.assertEqual(run.returncode, 0, 'actual open_pty failed:\n' + run.stderr)
            head, tail = actual.rsplit('fake_close(slavefd);', 1)
            mutants = {
                'fork failure keeps slave': actual.replace('fake_close(slavefd);', '(void)0;', 1),
                'fork failure leaves pid -1': actual.replace('pid = 0;', '(void)0;', 1),
                'parent keeps slave': head + '(void)0;' + tail,
            }
            for name, body in mutants.items():
                self.assertNotEqual(body, actual, name)
                exe = self.build(td, 'mutant', PTY_PREFIX + body + PTY_MAIN)
                self.assertNotEqual(subprocess.run([str(exe)], capture_output=True, timeout=30).returncode, 0, name)

    def test_destructor_quits_and_wakes_workers(self):
        dtor = replace_all(function(SOURCE.read_text(), 'virtual ~XSERDPort()'),
                           [('sem_destroy(', 'fake_sem_destroy('),
                            ('sem_post(', 'fake_sem_post('),
                            ('pthread_join(', 'fake_join(')])
        prefix = r'''
#include <atomic>
#include <cassert>
#include <condition_variable>
#include <mutex>
#include <thread>
struct Signal{std::mutex m;std::condition_variable cv;bool posted=false,waiting=false;};
using fake_thread_t=std::thread*;
static int joined,destroyed;
static int fake_sem_destroy(Signal*){destroyed++;return 0;}
static int fake_sem_post(Signal*s){std::lock_guard<std::mutex> lock(s->m);s->posted=true;s->cv.notify_all();return 0;}
static int fake_join(fake_thread_t t,void*){t->join();delete t;joined++;return 0;}
struct XSERDPort{
 bool input_thread_active=false,output_thread_active=false;
 std::atomic<bool> quitting{false},input_thread_cancel{false},output_thread_cancel{false};
 fake_thread_t input_thread=nullptr,output_thread=nullptr;
 Signal input_signal,output_signal;
 void signal_all_cancel_pipes(){}
 void close_cancel_pipes(){}
 static void wait_for_signal(Signal&s){std::unique_lock<std::mutex> lock(s.m);s.waiting=true;s.cv.notify_all();s.cv.wait(lock,[&]{return s.posted;});}
 static void start_worker(fake_thread_t& t, Signal& sig, XSERDPort* self){
  t=new std::thread([self,&sig]{wait_for_signal(sig);assert(self->quitting && "destructor woke worker without setting quitting");});
  std::unique_lock<std::mutex> lock(sig.m);sig.cv.wait(lock,[&]{return sig.waiting;});
 }
'''
        main = r'''
};
int main(){
 {
  XSERDPort port;
  XSERDPort::start_worker(port.input_thread, port.input_signal, &port);
  port.input_thread_active=true;
  XSERDPort::start_worker(port.output_thread, port.output_signal, &port);
  port.output_thread_active=true;
 }
 assert(joined==2 && destroyed==2);
}
'''
        with tempfile.TemporaryDirectory() as td:
            exe = self.build(td, 'dtor', prefix + dtor + main, ['-pthread'])
            try:
                run = subprocess.run([str(exe)], timeout=5, capture_output=True, text=True)
            except subprocess.TimeoutExpired:
                self.fail('actual ~XSERDPort hung joining waiting workers')
            self.assertEqual(run.returncode, 0, 'actual ~XSERDPort failed:\n' + run.stderr)
            # Controls: removing quitting fails the worker check; removing either wake hangs.
            no_quit = dtor.replace('quitting = true;', '(void)0;')
            self.assertNotEqual(no_quit, dtor, 'missing quitting = true in ~XSERDPort')
            exe = self.build(td, 'dtor_no_quit', prefix + no_quit + main, ['-pthread'])
            res = subprocess.run([str(exe)], timeout=5, capture_output=True, text=True)
            self.assertNotEqual(res.returncode, 0, 'no-quitting mutant was not caught')
            for sig in ('input_signal', 'output_signal'):
                no_wake = dtor.replace(f'fake_sem_post(&{sig});', '(void)0;')
                self.assertNotEqual(no_wake, dtor, f'missing wake for {sig} in ~XSERDPort')
                exe = self.build(td, f'dtor_no_wake_{sig}', prefix + no_wake + main, ['-pthread'])
                with self.assertRaises(subprocess.TimeoutExpired):
                    subprocess.run([str(exe)], timeout=2, capture_output=True)

    @unittest.skipUnless(sys.platform == 'darwin', 'Mach semaphore shim is macOS-only')
    def test_mach_destructor_stops_workers_without_stale_commands(self):
        text = SOURCE.read_text()
        dtor = replace_all(function(text, 'virtual ~XSERDPort()'),
                           [('sem_destroy(', 'fake_destroy('),
                            ('pthread_join(', 'fake_join(')])
        workers = ''
        for name, sem, io in (('input_func', 'input_signal', 'read'), ('output_func', 'output_signal', 'write')):
            body = function(text, f'void *XSERDPort::{name}(')
            swapped = replace_all(body, [(f'sem_wait(&s->{sem})', f'fake_wait(&s->{sem})'),
                                         (f'{io}(s->fd,', f'fake_{io}(s->fd,')])
            workers += swapped
        prefix = r'''
#include <atomic>
#include <cassert>
#include <cerrno>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <poll.h>
#include <pthread.h>
#include "semaphore.h"
using uint8=uint8_t;using uint16=uint16_t;using int16=int16_t;using int32=int32_t;using uint32=uint32_t;
enum {noErr=0,abortErr=-27,readErr=-19,writErr=-20};
enum {ioResult=16,ioBuffer=32,ioReqCount=36,ioActCount=40,serdtResult=36,INTFLAG_SERIAL=2};
#define D(x)
#define MONITOR 0
static int joined,destroyed;
static std::atomic<int> stale_commands;
static std::mutex lock;static std::condition_variable ready;static int waiting_count;
static char guest_buffer[64];
static uint32 ReadMacInt32(uint32){stale_commands++;return 0;}
static void WriteMacInt32(uint32,uint32){stale_commands++;}static void WriteMacInt16(uint32,uint16){}
static void*Mac2HostAddr(uint32){return guest_buffer;}
static void SetInterruptFlag(uint32){}static void TriggerInterrupt(){stale_commands++;}
static int32 fake_read(int,void*,uint32){stale_commands++;pthread_testcancel();return -1;}
static int32 fake_write(int,const void*,uint32){stale_commands++;pthread_testcancel();return -1;}
static int fake_destroy(semaphore_t*s){destroyed++;return semaphore_destroy(current_task(),*s);}
static int fake_join(pthread_t t,void**out){int res=pthread_join(t,out);if(!res)joined++;return res;}
static kern_return_t fake_wait(semaphore_t*s){
 {std::lock_guard<std::mutex> hold(lock);waiting_count++;ready.notify_all();}
 return sem_wait(s);
}
struct XSERDPort{
 enum ReqState { REQ_IDLE=0, REQ_ACTIVE=1, REQ_DONE=2 };
 int fd=-1;
 std::atomic<bool> read_killed{false},write_killed{false},quitting{false},input_thread_cancel{false},output_thread_cancel{false};
 bool input_thread_active=false,output_thread_active=false;
 std::atomic<bool> read_pending{false},read_done{false},write_pending{false},write_done{false};
 std::mutex io_mutex;std::condition_variable io_cv;
 ReqState read_state=REQ_IDLE,write_state=REQ_IDLE;
 bool read_worker_busy=false,write_worker_busy=false;
 bool read_worker_exited=false,write_worker_exited=false;
 uint32 input_pb=0,output_pb=0,input_dt=0,output_dt=0;
 uint8 *input_buf=(uint8 *)guest_buffer;uint32 input_len=4;
 const uint8 *output_buf=(const uint8 *)guest_buffer;uint32 output_len=4;
 int16 read_result=0,write_result=0;
 pthread_t input_thread,output_thread;sem_t input_signal,output_signal;
 void signal_all_cancel_pipes(){}
 void close_cancel_pipes(){}
 int wait_fd_ready(short,bool is_out){return ((is_out?write_killed:read_killed)||quitting)?0:1;}
 static void*input_func(void*arg);static void*output_func(void*arg);
'''
        main = r'''
};
int main(){
 for(int i=0;i<10;i++){
  joined=destroyed=0;stale_commands=0;waiting_count=0;
  {
   XSERDPort port;
   assert(sem_init(&port.input_signal,0,0)==0);
   assert(sem_init(&port.output_signal,0,0)==0);
   assert(pthread_create(&port.input_thread,NULL,XSERDPort::input_func,&port)==0);
   port.input_thread_active=true;
   assert(pthread_create(&port.output_thread,NULL,XSERDPort::output_func,&port)==0);
   port.output_thread_active=true;
   std::unique_lock<std::mutex> hold(lock);
   ready.wait(hold,[]{return waiting_count==2;});
   {
    std::lock_guard<std::mutex> iolock(port.io_mutex);
    port.read_state = XSERDPort::REQ_ACTIVE;
    port.write_state = XSERDPort::REQ_ACTIVE;
   }
  }
  assert(joined==2 && destroyed==2);
  assert(stale_commands==0 && "a worker started a command during ~XSERDPort");
 }
}
'''
        def run_case(td, dtor_body, cancel, timeout=10):
            src = (('#define HAVE_PTHREAD_CANCEL 1\n' if cancel else '')
                   + prefix + dtor_body + main.replace('};', '};\n' + workers, 1))
            exe = self.build(td, 'mach_dtor', src, ['-pthread', '-I', str(SRC_DIR / 'Unix')])
            return subprocess.run([str(exe)], timeout=timeout, capture_output=True, text=True)

        with tempfile.TemporaryDirectory() as td:
            for cancel in (False, True):
                try:
                    res = run_case(td, dtor, cancel)
                except subprocess.TimeoutExpired:
                    self.fail(f'HAVE_PTHREAD_CANCEL={int(cancel)}: ~XSERDPort hung on Mach semaphore')
                self.assertEqual(res.returncode, 0, f'HAVE_PTHREAD_CANCEL={int(cancel)}:\n' + res.stderr)
            # Control: without quitting = true, a woken worker starts a stale command.
            no_quit = dtor.replace('quitting = true;', '(void)0;')
            self.assertNotEqual(no_quit, dtor)
            for cancel in (False, True):
                res = run_case(td, no_quit, cancel)
                self.assertNotEqual(res.returncode, 0, f'dtor no_quit cancel={int(cancel)}')
                self.assertIn('started a command', res.stderr)

    def test_worker_wait_failure_runs_no_command(self):
        text = SOURCE.read_text()
        workers = ''
        for name, sem, io in (('input_func', 'input_signal', 'read'), ('output_func', 'output_signal', 'write')):
            body = function(text, f'void *XSERDPort::{name}(')
            swapped = replace_all(body, [(f'sem_wait(&s->{sem})', f'fake_wait(&s->{sem})'),
                                         (f'{io}(s->fd,', f'fake_{io}(s->fd,')])
            workers += swapped
        prefix = r'''
#include <atomic>
#include <cassert>
#include <cerrno>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <mutex>
#include <poll.h>
#if defined(__MACH__) && defined(__APPLE__)
#include <mach/kern_return.h>
#endif
using uint8=uint8_t;using uint16=uint16_t;using int16=int16_t;using int32=int32_t;using uint32=uint32_t;
enum {noErr=0,abortErr=-27,readErr=-19,writErr=-20};
enum {ioResult=16,ioBuffer=32,ioReqCount=36,ioActCount=40,serdtResult=36,INTFLAG_SERIAL=2};
#define D(x)
#define MONITOR 0
struct FakeWaitStep { int ret; int err; bool set_quitting; };
static const FakeWaitStep* wait_plan = nullptr;
static int wait_len = 0, wait_idx = 0, wait_calls = 0;
static int mem_reads = 0, io_calls = 0, interrupts = 0;
static char guest_buffer[64];
struct XSERDPort {
 enum ReqState { REQ_IDLE=0, REQ_ACTIVE=1, REQ_DONE=2 };
 int fd=5;
 std::atomic<bool> read_killed{false},write_killed{false},quitting{false};
 std::atomic<bool> input_thread_cancel{false},output_thread_cancel{false};
 std::atomic<bool> read_pending{false},read_done{false},write_pending{false},write_done{false};
 std::mutex io_mutex;std::condition_variable io_cv;
 ReqState read_state=REQ_IDLE,write_state=REQ_IDLE;
 bool read_worker_busy=false,write_worker_busy=false;
 bool read_worker_exited=false,write_worker_exited=false;
 uint32 input_pb=0,output_pb=0,input_dt=0,output_dt=0;
 uint8 *input_buf=(uint8 *)guest_buffer;uint32 input_len=4;
 const uint8 *output_buf=(const uint8 *)guest_buffer;uint32 output_len=4;
 int16 read_result=0,write_result=0;
 int input_signal=0,output_signal=0;
 int wait_fd_ready(short,bool is_out){return ((is_out?write_killed:read_killed)||quitting)?0:1;}
 static void*input_func(void*arg);static void*output_func(void*arg);
};
static XSERDPort* active_port = nullptr;
static int fake_wait(int*){
 wait_calls++;
 assert(wait_calls <= 16 && "worker spun on permanent wait failure");
 if(wait_idx >= wait_len){ active_port->quitting = true; return 0; }
 FakeWaitStep st = wait_plan[wait_idx++];
 if(st.set_quitting) active_port->quitting = true;
 errno = st.err;
 return st.ret;
}
static uint32 ReadMacInt32(uint32){ mem_reads++; return 4; }
static void WriteMacInt32(uint32,uint32){}
static void WriteMacInt16(uint32,uint16){}
static void*Mac2HostAddr(uint32){ return guest_buffer; }
static void SetInterruptFlag(uint32){}
static void TriggerInterrupt(){ interrupts++; }
static int32 fake_read(int,void*,uint32){ io_calls++; return 4; }
static int32 fake_write(int,const void*,uint32){ io_calls++; return 4; }
'''
        main = r'''
static void run_plan(void*(*fn)(void*), const FakeWaitStep* plan, int n,
                     int exp_waits, int exp_io, int exp_irq){
 XSERDPort p; active_port = &p;
 p.read_state = XSERDPort::REQ_ACTIVE;
 p.write_state = XSERDPort::REQ_ACTIVE;
 wait_plan = plan; wait_len = n; wait_idx = wait_calls = mem_reads = io_calls = interrupts = 0;
 fn(&p);
 assert(wait_calls == exp_waits);
 assert(io_calls == exp_io);
 assert(interrupts == exp_irq);
 if(exp_io == 0) assert(mem_reads == 0 && "failed wait executed a command");
}
int main(){
#if defined(__MACH__) && defined(__APPLE__)
 const FakeWaitStep transient[] = {
  {KERN_ABORTED, 0, false},
  {KERN_ABORTED, 0, false},
  {0, 0, false},
  {0, 0, true},
 };
#else
 const FakeWaitStep transient[] = {
  {-1, EINTR, false},
  {-1, EINTR, false},
  {0, 0, false},
  {0, 0, true},
 };
#endif
 const FakeWaitStep perm_posix[] = {{-1, EINVAL, false}};
 const FakeWaitStep perm_mach[] = {{37, 0, false}};
 for(auto fn : {XSERDPort::input_func, XSERDPort::output_func}){
  run_plan(fn, transient, 4, 4, 1, 1);
  run_plan(fn, perm_posix, 1, 1, 0, 0);
  run_plan(fn, perm_mach, 1, 1, 0, 0);
 }
 puts("worker wait failures: transient retries and permanent exits run no command");
}
'''
        with tempfile.TemporaryDirectory() as td:
            exe = self.build(td, 'wait_err', prefix + workers + main, ['-pthread'])
            run = subprocess.run([str(exe)], timeout=5, capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, 'actual workers failed wait-error test:\n' + run.stderr)
            # Control: ignoring fake_wait's return value must fail.
            mutant = workers.replace('if (wait_res != 0)', 'if (false)')
            self.assertNotEqual(mutant, workers, 'expected wait_res != 0 check in workers')
            exe = self.build(td, 'wait_err_mutant', prefix + mutant + main, ['-pthread'])
            self.assertNotEqual(subprocess.run([str(exe)], timeout=5, capture_output=True).returncode, 0,
                                'ignored wait_res mutant was not caught')

    def test_close_releases_fd_zero_once(self):
        code = replace_all(function(SOURCE.read_text(), 'int16 XSERDPort::close()'),
                           [('::close(fd)', 'fake_close(fd)'),
                            ('waitpid(', 'fake_waitpid(')])
        prefix = r'''
#include <atomic>
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <mutex>
using int16=int16_t;using pid_t=int;
enum {noErr=0};
static int close_calls,last_closed_fd,wait_calls,wait_eintr_remaining;
static int fake_close(int fd){close_calls++;last_closed_fd=fd;return 0;}
static int fake_waitpid(pid_t p,int*,int){
 wait_calls++;
 if(wait_eintr_remaining > 0){wait_eintr_remaining--;errno=EINTR;return -1;}
 return p;
}
static int sem_post(int*){return 0;}
static int sem_destroy(int*){return 0;}
static int pthread_join(int,void*){return 0;}
struct XSERDPort{
 enum ReqState { REQ_IDLE=0, REQ_ACTIVE=1, REQ_DONE=2 };
 int fd=-1;pid_t pid=0;
 std::atomic<bool> read_killed{false},write_killed{false},quitting{false},input_thread_cancel{false},output_thread_cancel{false};
 std::atomic<bool> read_pending{false},read_done{false},write_pending{false},write_done{false};
 bool input_thread_active=false,output_thread_active=false;
 std::mutex io_mutex;
 ReqState read_state=REQ_IDLE,write_state=REQ_IDLE;
 bool read_worker_busy=false,write_worker_busy=false;
 bool read_worker_exited=false,write_worker_exited=false;
 uint8_t *input_buf=nullptr;uint32_t input_len=0;
 const uint8_t *output_buf=nullptr;uint32_t output_len=0;
 int input_thread=0,output_thread=0,input_signal=0,output_signal=0;
 void signal_all_cancel_pipes(){}
 void close_cancel_pipes(){}
 int16 close();
};
'''
        main = r'''
int main(){
 // fd 0 is valid and must be closed once, then reset to -1.
 {XSERDPort p;close_calls=0;last_closed_fd=-99;p.fd=0;
  assert(p.close()==noErr);assert(close_calls==1 && last_closed_fd==0 && p.fd==-1);
  assert(p.close()==noErr);assert(close_calls==1 && p.fd==-1);}
 // Already-closed (-1) must not call close.
 {XSERDPort p;close_calls=0;p.fd=-1;
  assert(p.close()==noErr);assert(close_calls==0 && p.fd==-1);}
 // Normal positive fd is closed once and reset; waitpid retries on EINTR and clears pid.
 {XSERDPort p;close_calls=0;last_closed_fd=-99;wait_calls=0;wait_eintr_remaining=2;p.fd=5;p.pid=42;
  assert(p.close()==noErr);assert(close_calls==1 && last_closed_fd==5 && p.fd==-1);
  assert(wait_calls==3 && p.pid==0);
  assert(p.close()==noErr);assert(close_calls==1 && wait_calls==3 && p.fd==-1 && p.pid==0);}
 puts("XSERDPort::close: fd 0 closed once, waitpid retries EINTR, fd/pid reset");
}
'''
        with tempfile.TemporaryDirectory() as td:
            exe = self.build(td, 'close_fd0', prefix + code + main, ['-pthread'])
            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
            self.assertEqual(run.returncode, 0, 'actual XSERDPort::close failed:\n' + run.stderr)
            mutant = code.replace('if (fd >= 0)', 'if (fd > 0)')
            self.assertNotEqual(mutant, code, 'expected fd >= 0 check in XSERDPort::close')
            exe = self.build(td, 'close_fd0_mutant', prefix + mutant + main, ['-pthread'])
            self.assertNotEqual(subprocess.run([str(exe)], capture_output=True, timeout=30).returncode, 0,
                                'fd > 0 mutant was not caught')

    def test_failed_open_reaps_pty_child_without_hanging(self):
        text = SOURCE.read_text()
        open_code = replace_all(function(text, OPEN),
                                [('::open(device_name, O_RDWR)', 'fake_open(device_name, O_RDWR)'),
                                 ('tcgetattr(', 'fake_tcgetattr('),
                                 ('tcsetattr(', 'fake_tcsetattr('),
                                 ('cfmakeraw(', 'fake_cfmakeraw('),
                                 ('sem_init(', 'fake_sem_init('),
                                 ('sem_destroy(', 'fake_sem_destroy('),
                                 ('sem_post(', 'fake_sem_post('),
                                 ('pthread_create(', 'fake_pthread_create('),
                                 ('pthread_join(', 'fake_pthread_join('),
                                 STAT_SWAP])
        reap_code = ''
        if 'void XSERDPort::reap_pty_child(' in text:
            reap_code = function(text, 'void XSERDPort::reap_pty_child(')
        else:
            reap_code = 'void XSERDPort::reap_pty_child(void){}\n'

        prefix = STAT_FAKES + r'''
#include <atomic>
#include <cassert>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <sys/wait.h>
#include <unistd.h>
using uint16=uint16_t;using int16=int16_t;
enum {noErr=0,openErr=-23,O_RDWR=2,TCSAFLUSH=0,HUPCL=1,VMIN=0,VTIME=1};
struct termios{int c_cflag=0;int c_cc[2]={};};
using fake_sem_t=int;using fake_thread_t=int;using fake_attr_t=int;
static int fail_mode = 0; // 1=tcgetattr, 2=sem_init, 3=pthread_create
static bool child_ignore_term = false;
static pid_t spawned_pid = 0;
static int fake_open(const char*,int){return -1;}
static int fake_tcgetattr(int,termios*){return fail_mode==1?-1:0;}
static void fake_cfmakeraw(termios*){}
static int fake_tcsetattr(int,int,termios*){return 0;}
static int fake_sem_init(fake_sem_t*,int,int){return fail_mode==2?-1:0;}
static int fake_sem_destroy(fake_sem_t*){return 0;}
static int fake_sem_post(fake_sem_t*){return 0;}
static int fake_pthread_create(fake_thread_t*,fake_attr_t*,void*(*)(void*),void*){return fail_mode==3?-1:0;}
static int fake_pthread_join(fake_thread_t,void*){return 0;}
struct XSERDPort{
 enum ReqState { REQ_IDLE=0, REQ_ACTIVE=1, REQ_DONE=2 };
 const char*device_name="|fake-child";
 enum {serial,parallel,pty,midi} protocol=serial;
 int fd=-1;
 pid_t pid=0;
 std::atomic<bool> read_killed{false},write_killed{false},quitting{false},input_thread_cancel{false},output_thread_cancel{false};
 bool input_thread_active=false,output_thread_active=false;
 ReqState read_state=REQ_IDLE,write_state=REQ_IDLE;
 bool read_worker_busy=false,write_worker_busy=false;
 bool read_worker_exited=false,write_worker_exited=false;
 fake_attr_t thread_attr=0;fake_thread_t input_thread=0,output_thread=0;
 fake_sem_t input_signal=0,output_signal=0;termios mode;
 bool open_pty(){
  protocol = pty;
  int sync_pipe[2], dummy_pipe[2];
  assert(pipe(sync_pipe)==0 && pipe(dummy_pipe)==0);
  pid_t c = fork();
  assert(c >= 0);
  if(c == 0){
   signal(SIGHUP, SIG_IGN);
   if(child_ignore_term) signal(SIGTERM, SIG_IGN);
   ::close(sync_pipe[0]);
   ::close(dummy_pipe[0]);
   ::close(dummy_pipe[1]);
   char ok='1';
   if(write(sync_pipe[1], &ok, 1) != 1) _exit(2);
   ::close(sync_pipe[1]);
   ::close(0); ::close(1); ::close(2);
   sleep(5);
   _exit(0);
  }
  ::close(sync_pipe[1]);
  ::close(dummy_pipe[1]);
  char ok=0;
  assert(read(sync_pipe[0], &ok, 1) == 1 && ok == '1');
  ::close(sync_pipe[0]);
  fd = dummy_pipe[0];
  pid = c;
  spawned_pid = c;
  return true;
 }
 void reap_pty_child(void);
 bool open_cancel_pipes(){return true;}
 void close_cancel_pipes(){}
 void signal_all_cancel_pipes(){}
 void configure_fd_nonblock(){}
 bool configure(uint16){return true;}
 static void*input_func(void*){return nullptr;}
 static void*output_func(void*){return nullptr;}
 int16 open(uint16);
};
'''
        main = r'''
static void check_case(int mode, bool ignore_term){
 fail_mode = mode;
 child_ignore_term = ignore_term;
 spawned_pid = 0;
 XSERDPort p;
 int16 res = p.open(0);
 pid_t c = spawned_pid;
 assert(res == openErr && p.fd == -1 && c > 0);
 // Verify child was reaped and pid cleared; always clean up before asserting failure.
 bool pid_cleared = (p.pid == 0);
 pid_t wr = waitpid(c, NULL, WNOHANG);
 int werr = errno;
 bool already_reaped = (wr == -1 && werr == ECHILD);
 int kr = kill(c, 0);
 int kerr = errno;
 bool dead = (kr == -1 && kerr == ESRCH);
 if(!already_reaped || !dead){
  kill(c, SIGKILL);
  while(waitpid(c, NULL, 0) < 0 && errno == EINTR) {}
 }
 assert(pid_cleared && "failed open left pty pid set");
 assert(already_reaped && "failed open left pty child unreaped");
 assert(dead && "failed open left pty child alive");
}
int main(){
 check_case(1, false); // tcgetattr fails, child ignores SIGHUP
 check_case(2, true);  // sem_init fails, child ignores SIGHUP and SIGTERM
 check_case(3, true);  // pthread_create fails, child ignores SIGHUP and SIGTERM
 puts("failed pty open: stubborn children reaped without hanging and pid cleared");
}
'''
        with tempfile.TemporaryDirectory() as td:
            exe = self.build(td, 'pty_reap', prefix + open_code + reap_code + main)
            try:
                run = subprocess.run([str(exe)], timeout=5, capture_output=True, text=True)
            except subprocess.TimeoutExpired:
                self.fail('actual failed-open pty reap hung on stubborn child')
            self.assertEqual(run.returncode, 0, 'actual failed-open pty reap failed:\n' + run.stderr)

            # Control 1: skipping reap_pty_child() must fail.
            no_reap = open_code.replace('reap_pty_child();', '(void)0;')
            self.assertNotEqual(no_reap, open_code, 'expected reap_pty_child() in open_error')
            exe = self.build(td, 'pty_no_reap', prefix + no_reap + reap_code + main)
            res = subprocess.run([str(exe)], timeout=5, capture_output=True, text=True)
            self.assertNotEqual(res.returncode, 0, 'no-reap mutant was not caught')

            # Control 2: naive blocking waitpid hangs on a child that ignores HUP.
            blocking_reap = 'void XSERDPort::reap_pty_child(void){ if(pid > 0){ waitpid(pid, NULL, 0); pid = 0; } }\n'
            exe = self.build(td, 'pty_blocking_reap', prefix + open_code + blocking_reap + main)
            proc = subprocess.Popen([str(exe)], start_new_session=True,
                                    stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            try:
                with self.assertRaises(subprocess.TimeoutExpired):
                    proc.wait(timeout=1.5)
            finally:
                try:
                    os.killpg(proc.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
                proc.wait()

    def test_killio_completion_ordering_blocked_workers_and_close(self):
        text = SOURCE.read_text()
        fns = [
            'static bool serial_guest_ram_span_ok(',
            'static uint8 *serial_resolve_guest_buf(',
            'bool XSERDPort::open_pipe_pair(',
            'void XSERDPort::close_pipe_pair(',
            'void XSERDPort::signal_pipe(',
            'void XSERDPort::drain_pipe(',
            'bool XSERDPort::open_cancel_pipes(',
            'void XSERDPort::close_cancel_pipes(',
            'void XSERDPort::signal_cancel_pipe(',
            'void XSERDPort::drain_cancel_pipe(',
            'void XSERDPort::signal_all_cancel_pipes(',
            'void XSERDPort::configure_fd_nonblock(',
            'int XSERDPort::wait_fd_ready(',
            'int16 XSERDPort::prime_in(',
            'int16 XSERDPort::prime_out(',
            'bool XSERDPort::take_completed_read(',
            'bool XSERDPort::take_completed_write(',
            'int16 XSERDPort::control(',
            'int16 XSERDPort::close(',
            'void *XSERDPort::input_func(',
            'void *XSERDPort::output_func(',
        ]
        extracted = '\n'.join(function(text, sig) for sig in fns)
        extracted = extracted.replace('tcflush(', 'fake_tcflush(')

        prefix = r'''
#include <atomic>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <poll.h>
#include <pthread.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <termios.h>
#include <thread>
#include <unistd.h>
#include <vector>
#if defined(__MACH__) && defined(__APPLE__)
#include "semaphore.h"
#else
#include <semaphore.h>
#endif

using uint8=uint8_t;using uint16=uint16_t;using int16=int16_t;using int32=int32_t;using uint32=uint32_t;
enum {
 VMGB_ACCESS_READ=1, VMGB_ACCESS_WRITE=2,
 noErr=0, abortErr=-27, readErr=-19, writErr=-20, controlErr=-17, paramErr=-50,
 dCtlRefNum=24, ioResult=16, csParam=28, ioBuffer=32, ioReqCount=36, ioActCount=40,
 INTFLAG_SERIAL=2,
 kSERDConfiguration=8, kSERDInputBuffer=9, kSERDSerHShake=10,
 kSERDSetBreak=12, kSERDClearBreak=11, kSERDBaudRate=13,
 kSERDHandshake=14, kSERDHandshakeRS232=22, kSERDMiscOptions=16,
 kSERDAssertDTR=17, kSERDNegateDTR=18, kSERDSetPEChar=19,
 kSERDSetPEAltChar=20, kSERDResetChannel=21, kSERDAssertRTS=23,
 kSERDNegateRTS=24, kSERD115KBaud=115, kSERD230KBaud=230,
 kSERDSetHighSpeed=25, kOptionPreserveDTR=0x80
};
#define D(x)
#define MONITOR 0

static uint8 guest_mem[0x40000];
static constexpr uint32 RAMSize = sizeof(guest_mem);
static std::mutex mem_mutex;
static std::atomic<int> irq_count{0};
static std::atomic<int> tcflush_calls{0};
static std::atomic<int> last_tcflush_queue{-1};
struct XSERDPort;
static XSERDPort* tcflush_port = nullptr;

static uint8 ReadMacInt8(uint32 a){
 std::lock_guard<std::mutex> g(mem_mutex);
 return guest_mem[a];
}
static uint16 ReadMacInt16(uint32 a){
 std::lock_guard<std::mutex> g(mem_mutex);
 return uint16((guest_mem[a]<<8) | guest_mem[a+1]);
}
static uint32 ReadMacInt32(uint32 a){
 std::lock_guard<std::mutex> g(mem_mutex);
 return (uint32(guest_mem[a])<<24) | (uint32(guest_mem[a+1])<<16)
      | (uint32(guest_mem[a+2])<<8) | uint32(guest_mem[a+3]);
}
static void WriteMacInt16(uint32 a, uint16 v){
 std::lock_guard<std::mutex> g(mem_mutex);
 guest_mem[a] = uint8(v>>8);
 guest_mem[a+1] = uint8(v);
}
static void WriteMacInt32(uint32 a, uint32 v){
 std::lock_guard<std::mutex> g(mem_mutex);
 guest_mem[a] = uint8(v>>24);
 guest_mem[a+1] = uint8(v>>16);
 guest_mem[a+2] = uint8(v>>8);
 guest_mem[a+3] = uint8(v);
}
static void* Mac2HostAddr(uint32 a){ return &guest_mem[a]; }
static void SetInterruptFlag(uint32){}
static void TriggerInterrupt(){ irq_count++; }

struct XSERDPort {
 enum ReqState { REQ_IDLE=0, REQ_ACTIVE=1, REQ_DONE=2 };
 enum {serial, parallel, pty, midi} protocol = serial;
 int fd = -1;
 pid_t pid = 0;
 std::atomic<bool> read_killed{false}, write_killed{false}, quitting{false};
 std::atomic<bool> input_thread_cancel{false}, output_thread_cancel{false};
 std::atomic<bool> read_pending{false}, read_done{false};
 std::atomic<bool> write_pending{false}, write_done{false};
 bool input_thread_active = false, output_thread_active = false;
 pthread_t input_thread{}, output_thread{};
 sem_t input_signal{}, output_signal{};
 uint32 input_pb = 0, output_pb = 0;
 uint8 *input_buf = nullptr; uint32 input_len = 0;
 const uint8 *output_buf = nullptr; uint32 output_len = 0;
 uint32 input_dt = 0, output_dt = 0;
 uint32 read_dce = 0, write_dce = 0;
 int16 read_result = 0, write_result = 0;
 std::mutex io_mutex;
 std::condition_variable io_cv;
 ReqState read_state = REQ_IDLE, write_state = REQ_IDLE;
 bool read_worker_busy = false, write_worker_busy = false;
 bool read_worker_exited = false, write_worker_exited = false;
 int input_cancel_pipe[2] = {-1, -1};
 int output_cancel_pipe[2] = {-1, -1};
 struct termios mode{};

 static bool open_pipe_pair(int fds[2]);
 static void close_pipe_pair(int fds[2]);
 static void signal_pipe(int fds[2]);
 static void drain_pipe(int fds[2]);

 bool open_cancel_pipes(void);
 void close_cancel_pipes(void);
 void signal_cancel_pipe(bool is_out);
 void drain_cancel_pipe(bool is_out);
 void signal_all_cancel_pipes(void);
 void configure_fd_nonblock(void);
 int wait_fd_ready(short events, bool is_out);
 bool configure(uint16){ return true; }
 void set_handshake(uint32, bool){}
 int16 prime_in(uint32 pb, uint32 dce);
 int16 prime_out(uint32 pb, uint32 dce);
 bool take_completed_read(int16 &result, uint32 &dce);
 bool take_completed_write(int16 &result, uint32 &dce);
 int16 control(uint32 pb, uint32 dce, uint16 code);
 int16 close(void);
 static void* input_func(void* arg);
 static void* output_func(void* arg);

 void start_workers(int test_fd){
  fd = test_fd;
  quitting = false;
  read_killed = false;
  write_killed = false;
  input_thread_cancel = false;
  output_thread_cancel = false;
  read_state = REQ_IDLE;
  write_state = REQ_IDLE;
  read_worker_busy = false;
  write_worker_busy = false;
  read_worker_exited = false;
  write_worker_exited = false;
  read_pending = read_done = false;
  write_pending = write_done = false;
  assert(open_cancel_pipes());
  configure_fd_nonblock();
  assert(sem_init(&input_signal, 0, 0) == 0);
  assert(sem_init(&output_signal, 0, 0) == 0);
  assert(pthread_create(&input_thread, NULL, input_func, this) == 0);
  input_thread_active = true;
  assert(pthread_create(&output_thread, NULL, output_func, this) == 0);
  output_thread_active = true;
 }
};

static int fake_tcflush(int, int q){
 // tcflush must only run after the targeted worker is quiescent.
 assert(tcflush_port != nullptr);
 if(q == TCIFLUSH) assert(!tcflush_port->read_worker_busy);
 else if(q == TCOFLUSH) assert(!tcflush_port->write_worker_busy);
 else assert(!tcflush_port->read_worker_busy && !tcflush_port->write_worker_busy);
 last_tcflush_queue = q;
 tcflush_calls++;
 return 0;
}
'''
        main = r'''
static void setup_pb(uint32 pb, uint32 buf, uint32 len){
 WriteMacInt16(pb + ioResult, 1);
 WriteMacInt32(pb + ioBuffer, buf);
 WriteMacInt32(pb + ioReqCount, len);
 WriteMacInt32(pb + ioActCount, 0x12345678u);
}

static void fill_nonblock_fd_to_eagain(int fd){
 uint8 filler[4096];
 memset(filler, 0x55, sizeof(filler));
 while(::write(fd, filler, sizeof(filler)) > 0) {}
 // Trailing 1-byte fill loop guarantees the kernel buffer is completely full
 // across both macOS and Linux pipe/socket buffer granularities.
 uint8 one = 0x55;
 while(::write(fd, &one, 1) > 0) {}
 assert(errno == EAGAIN || errno == EWOULDBLOCK);
}

static void wait_until_read_done(XSERDPort& p){
 std::unique_lock<std::mutex> lk(p.io_mutex);
 bool ok = p.io_cv.wait_for(lk, std::chrono::seconds(5), [&]{ return p.read_state == XSERDPort::REQ_DONE; });
 assert(ok && "timed out waiting for read REQ_DONE");
}

static void wait_until_write_done(XSERDPort& p){
 std::unique_lock<std::mutex> lk(p.io_mutex);
 bool ok = p.io_cv.wait_for(lk, std::chrono::seconds(5), [&]{ return p.write_state == XSERDPort::REQ_DONE; });
 assert(ok && "timed out waiting for write REQ_DONE");
}

static void wait_until_read_busy(XSERDPort& p){
 for(int i = 0; i < 400; i++){
  {
   std::lock_guard<std::mutex> lk(p.io_mutex);
   if(p.read_worker_busy) return;
  }
  usleep(1000);
 }
 assert(false && "timed out waiting for read_worker_busy");
}

static void wait_until_write_busy(XSERDPort& p){
 for(int i = 0; i < 400; i++){
  {
   std::lock_guard<std::mutex> lk(p.io_mutex);
   if(p.write_worker_busy) return;
  }
  usleep(1000);
 }
 assert(false && "timed out waiting for write_worker_busy");
}

int main(){
 const uint32 PB_IN = 0x100, BUF_IN = 0x200;
 const uint32 PB_OUT = 0x300, BUF_OUT = 0x400;
 const uint32 DCE_IN = 0x700, DCE_OUT = 0x740;
 WriteMacInt16(DCE_IN + dCtlRefNum, uint16(-6));   // .AIn
 WriteMacInt16(DCE_OUT + dCtlRefNum, uint16(-7));  // .AOut

 // 1. Idle KillIO + 2a. Finished-before-KillIO (read) + 3. Blocked read + subsequent read + tcflush ordering.
 {
  int rpipe[2];
  assert(pipe(rpipe) == 0);
  XSERDPort p;
  p.protocol = XSERDPort::serial;
  tcflush_port = &p;
  tcflush_calls = 0;
  p.start_workers(rpipe[0]);

  // Idle KillIO on .AIn returns immediately with noErr and flushes TCIFLUSH only.
  assert(p.control(0, DCE_IN, 1) == noErr);
  assert(!p.read_killed && !p.write_killed && tcflush_calls == 1 && last_tcflush_queue == TCIFLUSH);

  // Finished-before-KillIO (read): worker completes into REQ_DONE before KillIO runs.
  assert(::write(rpipe[1], "ABCD", 4) == 4);
  setup_pb(PB_IN, BUF_IN, 4);
  assert(p.prime_in(PB_IN, DCE_IN) == 1);
  wait_until_read_done(p);
  assert(p.control(0, DCE_IN, 1) == noErr);
  assert(int16(ReadMacInt16(PB_IN + ioResult)) == abortErr);
  assert(ReadMacInt32(PB_IN + ioActCount) == 0);
  assert(!p.read_pending && !p.read_done);
  int16 res = 0; uint32 dce = 0;
  assert(!p.take_completed_read(res, dce));

  // Blocked input_thread on empty pipe: KillIO wakes via input_cancel_pipe without mutating guest buffer.
  memset(&guest_mem[BUF_IN], 0xA5, 8);
  setup_pb(PB_IN, BUF_IN, 4);
  assert(p.prime_in(PB_IN, DCE_IN) == 1);
  wait_until_read_busy(p);
  usleep(5000); // let worker enter poll()
  assert(p.control(0, DCE_IN, 1) == noErr);
  assert(int16(ReadMacInt16(PB_IN + ioResult)) == abortErr);
  assert(ReadMacInt32(PB_IN + ioActCount) == 0);
  assert(!p.read_pending && !p.read_done);
  assert(!p.take_completed_read(res, dce));
  for(int i = 0; i < 4; i++) assert(guest_mem[BUF_IN + i] == 0xA5);

  // Subsequent read after KillIO must succeed (verifies drain_cancel_pipe & read_killed reset).
  setup_pb(PB_IN, BUF_IN, 4);
  assert(p.prime_in(PB_IN, DCE_IN) == 1);
  wait_until_read_busy(p);
  usleep(5000);
  assert(::write(rpipe[1], "OKAY", 4) == 4);
  wait_until_read_done(p);
  assert(p.take_completed_read(res, dce));
  assert(res == noErr && dce == DCE_IN && ReadMacInt32(PB_IN + ioActCount) == 4);
  assert(memcmp(&guest_mem[BUF_IN], "OKAY", 4) == 0);

  // 7. 50-iteration concurrent producer + KillIO race stress.
  for(int iter = 0; iter < 50; iter++){
   setup_pb(PB_IN, BUF_IN, 4);
   assert(p.prime_in(PB_IN, DCE_IN) == 1);
   std::thread prod([&]{
    if(iter & 1) usleep((iter % 5) * 200);
    uint8 msg[4] = {'X','Y','Z', uint8(iter)};
    ssize_t wr = ::write(rpipe[1], msg, 4);
    (void)wr;
   });
   if(!(iter & 1)) usleep((iter % 5) * 200);
   assert(p.control(0, DCE_IN, 1) == noErr);
   prod.join();
   assert(!p.read_pending && !p.read_done && !p.read_killed);
   assert(!p.take_completed_read(res, dce));
   assert(int16(ReadMacInt16(PB_IN + ioResult)) == abortErr);
   assert(ReadMacInt32(PB_IN + ioActCount) == 0);
   uint8 junk[64];
   while(::read(rpipe[0], junk, sizeof(junk)) > 0) {}
  }

  // Worker still healthy after 50 race iterations.
  setup_pb(PB_IN, BUF_IN, 4);
  assert(p.prime_in(PB_IN, DCE_IN) == 1);
  assert(::write(rpipe[1], "DONE", 4) == 4);
  wait_until_read_done(p);
  assert(p.take_completed_read(res, dce));
  assert(res == noErr && dce == DCE_IN && memcmp(&guest_mem[BUF_IN], "DONE", 4) == 0);

  // 6. KillIO immediately followed by close().
  setup_pb(PB_IN, BUF_IN, 4);
  assert(p.prime_in(PB_IN, DCE_IN) == 1);
  wait_until_read_busy(p);
  assert(p.control(0, DCE_IN, 1) == noErr);
  assert(p.close() == noErr);
  assert(!p.input_thread_active && !p.output_thread_active);
  assert(p.input_cancel_pipe[0] == -1 && p.input_cancel_pipe[1] == -1);
  assert(p.output_cancel_pipe[0] == -1 && p.output_cancel_pipe[1] == -1 && p.fd == -1);
  ::close(rpipe[1]);
 }

 // 2b. Finished-before-KillIO (write) + 4. Blocked output_thread + 8. Multi-chunk non-blocking write & mid-write KillIO.
 {
  int wpipe[2];
  assert(pipe(wpipe) == 0);
  XSERDPort p;
  p.protocol = XSERDPort::serial;
  tcflush_port = &p;
  p.start_workers(wpipe[1]);

  // Finished-before-KillIO (write).
  memcpy(&guest_mem[BUF_OUT], "WXYZ", 4);
  setup_pb(PB_OUT, BUF_OUT, 4);
  assert(p.prime_out(PB_OUT, DCE_OUT) == 1);
  wait_until_write_done(p);
  assert(p.control(0, DCE_OUT, 1) == noErr);
  assert(last_tcflush_queue == TCOFLUSH);
  assert(int16(ReadMacInt16(PB_OUT + ioResult)) == abortErr);
  assert(ReadMacInt32(PB_OUT + ioActCount) == 0);
  assert(!p.write_pending && !p.write_done);
  int16 res = 0; uint32 dce = 0;
  assert(!p.take_completed_write(res, dce));
  // Drain the 4 bytes written above so subsequent byte-stream comparison starts clean.
  uint8 small_drain[16];
  assert(::read(wpipe[0], small_drain, 4) == 4);

  // Multi-chunk write larger than pipe buffer (160 KiB > 64 KiB pipe capacity):
  // under O_NONBLOCK output_func must loop until all bytes transfer intact.
  const uint32 BIG_BUF = 0x2000;
  const uint32 BIG_LEN = 160 * 1024;
  for(uint32 i = 0; i < BIG_LEN; i++)
   guest_mem[BIG_BUF + i] = uint8((i * 131u + (i >> 8)) & 0xffu);
  setup_pb(PB_OUT, BIG_BUF, BIG_LEN);
  assert(p.prime_out(PB_OUT, DCE_OUT) == 1);
  std::vector<uint8> received;
  received.reserve(BIG_LEN);
  std::thread reader([&]{
   uint8 chunk[4096];
   while(received.size() < BIG_LEN){
    ssize_t n = ::read(wpipe[0], chunk, sizeof(chunk));
    if(n > 0){
     received.insert(received.end(), chunk, chunk + n);
     usleep(200); // backpressure to force multiple partial writes & POLLOUT waits
    } else if(n < 0 && errno == EINTR){
     continue;
    } else {
     break;
    }
   }
  });
  wait_until_write_done(p);
  reader.join();
  assert(p.take_completed_write(res, dce));
  assert(res == noErr && dce == DCE_OUT);
  assert(ReadMacInt32(PB_OUT + ioActCount) == BIG_LEN && "short write under O_NONBLOCK");
  assert(received.size() == BIG_LEN && memcmp(received.data(), &guest_mem[BIG_BUF], BIG_LEN) == 0);

  // Mid-write KillIO: start a 160 KiB write with no reader draining so the first
  // partial chunk fills the pipe and output_func blocks on POLLOUT; KillIO on .AOut
  // must cancel cleanly with abortErr and ioActCount == 0.
  setup_pb(PB_OUT, BIG_BUF, BIG_LEN);
  assert(p.prime_out(PB_OUT, DCE_OUT) == 1);
  wait_until_write_busy(p);
  usleep(5000);
  assert(p.control(0, DCE_OUT, 1) == noErr);
  assert(int16(ReadMacInt16(PB_OUT + ioResult)) == abortErr);
  assert(ReadMacInt32(PB_OUT + ioActCount) == 0);
  assert(!p.write_pending && !p.write_done);
  assert(!p.take_completed_write(res, dce));

  // Fully blocked output_thread on completely full pipe (4096-byte + 1-byte fill).
  fill_nonblock_fd_to_eagain(wpipe[1]);
  setup_pb(PB_OUT, BUF_OUT, 4);
  assert(p.prime_out(PB_OUT, DCE_OUT) == 1);
  wait_until_write_busy(p);
  usleep(5000);
  assert(p.control(0, DCE_OUT, 1) == noErr);
  assert(int16(ReadMacInt16(PB_OUT + ioResult)) == abortErr);
  assert(ReadMacInt32(PB_OUT + ioActCount) == 0);
  assert(!p.write_pending && !p.write_done);
  assert(!p.take_completed_write(res, dce));

  assert(p.close() == noErr);
  ::close(wpipe[0]);
 }

 // 9. Full-duplex KillIO direction isolation on a shared socketpair FD:
 //    KillIO on .AIn must leave active/completed .AOut intact, and
 //    KillIO on .AOut must leave active .AIn intact.
 {
  int sv[2];
  assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
  int sndbuf = 8192;
  setsockopt(sv[0], SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf));
  int peer_flags = fcntl(sv[1], F_GETFL, 0);
  if(peer_flags >= 0) fcntl(sv[1], F_SETFL, peer_flags | O_NONBLOCK);

  XSERDPort p;
  p.protocol = XSERDPort::pty;
  tcflush_port = &p;
  p.start_workers(sv[0]);
  int16 res = 0; uint32 dce = 0;

  // 9a. .AIn blocked + .AOut already REQ_DONE -> KillIO(.AIn) aborts only .AIn.
  setup_pb(PB_IN, BUF_IN, 4);
  assert(p.prime_in(PB_IN, DCE_IN) == 1);
  wait_until_read_busy(p);
  memcpy(&guest_mem[BUF_OUT], "KEEP", 4);
  setup_pb(PB_OUT, BUF_OUT, 4);
  assert(p.prime_out(PB_OUT, DCE_OUT) == 1);
  wait_until_write_done(p);

  assert(p.control(0, DCE_IN, 1) == noErr);
  assert(int16(ReadMacInt16(PB_IN + ioResult)) == abortErr);
  assert(!p.read_pending && !p.read_done && !p.take_completed_read(res, dce));
  // .AOut completion must remain completely intact!
  assert(p.write_pending && p.write_done);
  assert(p.take_completed_write(res, dce));
  assert(res == noErr && dce == DCE_OUT && ReadMacInt32(PB_OUT + ioActCount) == 4);
  uint8 peer_buf[4096];
  while(::read(sv[1], peer_buf, sizeof(peer_buf)) > 0) {}

  // 9b. Both .AIn and .AOut blocked -> KillIO(.AIn) cancels .AIn while .AOut stays active.
  fill_nonblock_fd_to_eagain(sv[0]);
  setup_pb(PB_IN, BUF_IN, 4);
  assert(p.prime_in(PB_IN, DCE_IN) == 1);
  memcpy(&guest_mem[BUF_OUT], "LIVE", 4);
  setup_pb(PB_OUT, BUF_OUT, 4);
  assert(p.prime_out(PB_OUT, DCE_OUT) == 1);
  wait_until_read_busy(p);
  wait_until_write_busy(p);
  usleep(5000);

  assert(p.control(0, DCE_IN, 1) == noErr);
  assert(int16(ReadMacInt16(PB_IN + ioResult)) == abortErr);
  assert(!p.read_pending && !p.read_done);
  // .AOut is still active and blocked waiting for buffer space!
  assert(p.write_pending && !p.write_done);
  {
   std::lock_guard<std::mutex> lk(p.io_mutex);
   assert(p.write_state == XSERDPort::REQ_ACTIVE && p.write_worker_busy);
  }
  // Draining sv[1] lets .AOut finish cleanly with noErr.
  while(::read(sv[1], peer_buf, sizeof(peer_buf)) > 0) {}
  wait_until_write_done(p);
  assert(p.take_completed_write(res, dce));
  assert(res == noErr && dce == DCE_OUT && ReadMacInt32(PB_OUT + ioActCount) == 4);
  while(::read(sv[1], peer_buf, sizeof(peer_buf)) > 0) {}

  // 9c. Both .AIn and .AOut blocked -> KillIO(.AOut) cancels .AOut while .AIn stays active.
  fill_nonblock_fd_to_eagain(sv[0]);
  setup_pb(PB_IN, BUF_IN, 4);
  assert(p.prime_in(PB_IN, DCE_IN) == 1);
  setup_pb(PB_OUT, BUF_OUT, 4);
  assert(p.prime_out(PB_OUT, DCE_OUT) == 1);
  wait_until_read_busy(p);
  wait_until_write_busy(p);
  usleep(5000);

  assert(p.control(0, DCE_OUT, 1) == noErr);
  assert(int16(ReadMacInt16(PB_OUT + ioResult)) == abortErr);
  assert(!p.write_pending && !p.write_done);
  // .AIn is still active and blocked waiting for peer data!
  assert(p.read_pending && !p.read_done);
  {
   std::lock_guard<std::mutex> lk(p.io_mutex);
   assert(p.read_state == XSERDPort::REQ_ACTIVE && p.read_worker_busy);
  }
  assert(::write(sv[1], "PING", 4) == 4);
  wait_until_read_done(p);
  assert(p.take_completed_read(res, dce));
  assert(res == noErr && dce == DCE_IN && ReadMacInt32(PB_IN + ioActCount) == 4);
  assert(memcmp(&guest_mem[BUF_IN], "PING", 4) == 0);

  assert(p.close() == noErr);
  ::close(sv[1]);
 }

 // 5. close() while input_thread is blocked on empty pipe (no prior KillIO).
 {
  int rpipe[2];
  assert(pipe(rpipe) == 0);
  XSERDPort p;
  p.protocol = XSERDPort::pty;
  tcflush_port = &p;
  p.start_workers(rpipe[0]);

  setup_pb(PB_IN, BUF_IN, 4);
  assert(p.prime_in(PB_IN, DCE_IN) == 1);
  wait_until_read_busy(p);
  usleep(5000);
  assert(p.close() == noErr);
  assert(!p.input_thread_active && !p.output_thread_active);
  assert(p.input_cancel_pipe[0] == -1 && p.input_cancel_pipe[1] == -1);
  assert(p.output_cancel_pipe[0] == -1 && p.output_cancel_pipe[1] == -1 && p.fd == -1);
  ::close(rpipe[1]);
 }

 puts("XSERDPort KillIO: full-duplex scoping, multi-chunk write, blocked workers, race stress, and close verified");
}
'''
        extra = ['-pthread']
        if sys.platform == 'darwin':
            extra += ['-I', str(SRC_DIR / 'Unix')]

        with tempfile.TemporaryDirectory() as td:
            exe = self.build(td, 'killio', prefix + extracted + main, extra)
            try:
                run = subprocess.run([str(exe)], timeout=20, capture_output=True, text=True)
            except subprocess.TimeoutExpired:
                self.fail('actual XSERDPort KillIO/close test hung')
            self.assertEqual(run.returncode, 0, 'actual XSERDPort KillIO test failed:\n' + run.stderr)

            ctrl_sig = 'int16 XSERDPort::control('
            ctrl_body = function(text, ctrl_sig).replace('tcflush(', 'fake_tcflush(')

            # Control 1: skipping REQ_DONE claim in KillIO leaves stale completion.
            no_claim = extracted.replace('if (read_state != REQ_IDLE) {', 'if (false) {', 1)
            self.assertNotEqual(no_claim, extracted, 'expected read_state != REQ_IDLE check in KillIO')
            exe = self.build(td, 'killio_no_claim', prefix + no_claim + main, extra)
            res = subprocess.run([str(exe)], timeout=10, capture_output=True, text=True)
            self.assertNotEqual(res.returncode, 0, 'no-claim mutant was not caught')

            # Control 2: skipping signal_cancel_pipe(false) in KillIO hangs on blocked input worker.
            ctrl_no_sig = ctrl_body.replace('signal_cancel_pipe(false);', '(void)0;', 1)
            self.assertNotEqual(ctrl_no_sig, ctrl_body, 'expected signal_cancel_pipe(false) in KillIO')
            no_sig = extracted.replace(ctrl_body, ctrl_no_sig, 1)
            exe = self.build(td, 'killio_no_sig', prefix + no_sig + main, extra)
            with self.assertRaises(subprocess.TimeoutExpired):
                subprocess.run([str(exe)], timeout=2, capture_output=True)

            # Control 3: skipping drain_cancel_pipe(false) in KillIO aborts the subsequent read.
            ctrl_no_drain = ctrl_body.replace('drain_cancel_pipe(false);', '(void)0;', 1)
            self.assertNotEqual(ctrl_no_drain, ctrl_body, 'expected drain_cancel_pipe(false) in KillIO')
            no_drain = extracted.replace(ctrl_body, ctrl_no_drain, 1)
            exe = self.build(td, 'killio_no_drain', prefix + no_drain + main, extra)
            res = subprocess.run([str(exe)], timeout=10, capture_output=True, text=True)
            self.assertNotEqual(res.returncode, 0, 'no-drain mutant was not caught')

            # Control 4: single-shot write mutant (no loop) must fail the multi-chunk write test.
            short_write = extracted.replace('while (total < length) {', 'if (total < length) {', 1)
            self.assertNotEqual(short_write, extracted, 'expected while (total < length) loop in output_func')
            exe = self.build(td, 'killio_short_write', prefix + short_write + main, extra)
            res = subprocess.run([str(exe)], timeout=10, capture_output=True, text=True)
            self.assertNotEqual(res.returncode, 0, 'short-write mutant was not caught')

            # Control 5: ignoring is_out direction scoping must fail full-duplex KillIO test.
            wrong_dir = extracted.replace(
                'bool is_out = ((-(int16)ReadMacInt16(dce + dCtlRefNum) - 6) & 1) != 0;',
                'bool is_out = true;',
                1,
            )
            self.assertNotEqual(wrong_dir, extracted, 'expected is_out dispatch in KillIO')
            exe = self.build(td, 'killio_wrong_dir', prefix + wrong_dir + main, extra)
            res = subprocess.run([str(exe)], timeout=10, capture_output=True, text=True)
            self.assertNotEqual(res.returncode, 0, 'wrong-direction KillIO mutant was not caught')



if __name__ == '__main__':
    unittest.main()
