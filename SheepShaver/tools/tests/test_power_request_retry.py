"""Execute actual signal handlers and full Power-key FSM with bounded fake I/O.

Readiness and guest-tick dwell use the production header. Only guest memory,
the two clocks, ADB/audio sinks and observation callbacks are mocked; no FSM is
reimplemented. The wake of a sleeping guest goes through the production
newworld_wake_guest() and the production USB controller model.
This establishes host admission/key obligations, not delivery or guest shutdown.
"""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


def function(source, signature):
    start = source.index(signature + "\n{")
    opening = source.index("{", start)
    depth, end = 1, opening + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


def program(emul_op, main, wiring):
    start = emul_op.index("static int s_shutdown_phase = 0;")
    state = emul_op[start:emul_op.index("/* #2560:", start)]
    helpers = [function(emul_op, signature) for signature in (
        "static bool is_quiet_shutdown_enabled(void)",
        "static void quiet_shutdown_engage(void)",
        "static void quiet_shutdown_cleanup(void)",
    )]
    if "static void e2e_clear_shutdown_state(void)\n{" in emul_op:
        helpers.append(function(emul_op, "static void e2e_clear_shutdown_state(void)"))
    helpers.append(function(emul_op, "static void e2e_reset_shutdown_state(void)"))
    locked, wake = "static void usb_wake_guest_locked(void *opaque)", "bool newworld_wake_guest(uint64_t settle_ns)"
    helpers += [wiring[wiring.index("struct UsbWakeGuestCall"):wiring.index(locked)],
                function(wiring, locked), function(wiring, wake)]
    wait = "static bool power_request_waits_for_wake(void)"
    if wait + "\n{" in emul_op:
        helpers.append(emul_op[emul_op.index("static double s_power_wake_t"):emul_op.index(wait)])
        helpers.append(function(emul_op, wait))
    return r'''
#include "ns_shutdown_dialog_ready.h"
#include "dev_usb_ohci.h"
#include "usb_hid_mouse.h"
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
using uint8=uint8_t;using uint32=uint32_t;using int16=int16_t;using uint64=uint64_t;
#define EMULATED_PPC 0
static bool power_off_requested=false,restart_requested=false;
// A signal can land between any two reads of the request flags: signal_at=n sends Shut Down
// right after the n-th read from now.
static int signal_at=0;static void sigusr1_handler(int);
struct Flag {int v=0;operator int(){int seen=v;if(signal_at&&--signal_at==0)sigusr1_handler(0);return seen;}
 Flag &operator=(int n){v=n;return *this;}};
static Flag host_shutdown_requested,host_restart_requested;
static bool host_quiet=false,power_held=false,reads_ok=true;
static int muted=0,unmuted=0,action_downs=0;
struct Edge {bool down;int code;};static std::vector<Edge> edges;
static void audio_set_host_quiet(bool q){host_quiet=q;if(q)++muted;else ++unmuted;}
// The host's clock goes on while this process is stopped; the guest's clock does not.
static uint64_t host_ns,guest_ns;
static double power_receipt_now(){return host_ns*1e-9;}
static uint64_t vclk_guest_now_ns(void *){return guest_ns;}
static void stopped(unsigned s){host_ns+=s*1000000000ull;}
static void pass(unsigned s){stopped(s);guest_ns+=s*1000000000ull;}
// The guest's side of a sleep, as measured on 9.2.2: it suspends the USB controller, and
// answers a resume signal by making it operational. A press while it sleeps does nothing,
// and its handler discards a press in the 480 Ticks after it woke.
static UsbOhci usb;static UsbHidMouse mouse;static uint64_t woke_ns;static int heard=0;
static struct {UsbOhci &usb_ohci(){return usb;}} newworld_machine;
static bool has_usb=true;
bool MMIOBusWithRegion(uint32_t a,void (*fn)(void *),void *o){assert(a==USB_OHCI_CORE99_BASE);if(has_usb)fn(o);return has_usb;}
static uint32_t usb_state(){return usb.control&OHCI_HCFS_MASK;}
static void usb_set(uint32_t state){UsbOhciWrite(&usb,USB_OHCI_CORE99_BASE+OHCI_CONTROL,4,state);}
static void sleeps(){usb_set(OHCI_HCFS_SUSPEND);pass(1);}
static void guest_runs(){if(usb_state()==OHCI_HCFS_RESUME){usb_set(OHCI_HCFS_OPERATIONAL);woke_ns=guest_ns;}}
static bool listens(){return usb_state()==OHCI_HCFS_OPERATIONAL&&guest_ns-woke_ns>=8000000000ull;}
static void boots(){
 host_ns=5000000000000ull;guest_ns=1000000000000ull;woke_ns=0;heard=0;
 memset(&usb,0,sizeof usb);UsbOhciReset(&usb,USB_OHCI_CORE99_BASE,vclk_guest_now_ns,nullptr);
 UsbOhciBindHidMouse(&usb,&mouse,0);mouse.configured=1;mouse.remote_wakeup=true;
 UsbOhciSetPortConnected(&usb,0,true,false);usb.portstatus[0]|=OHCI_PORT_PES|OHCI_PORT_PPS;
 usb_set(OHCI_HCFS_OPERATIONAL);
}
static void ADBKeyDown(int code){
 if(code==0x7f){assert(!power_held);power_held=true;if(listens())++heard;}else{assert(code==0x0f||code==0x24);++action_downs;}
 edges.push_back({true,code});
}
static void ADBKeyUp(int code){if(code==0x7f){assert(power_held);power_held=false;}edges.push_back({false,code});}
static std::vector<uint8> mem(0x10000);
static bool guest_ptr_ok(uint32 a){return a<mem.size();}
static bool e2e_read_bytes(uint32 a,uint8 *out,uint32 n){
 if(!reads_ok||uint64_t(a)+n>mem.size())return false;memcpy(out,mem.data()+a,n);return true;
}
static bool e2e_read_word(uint32 a,unsigned n,uint32 *out){
 uint8 b[4];if(n>4||!e2e_read_bytes(a,b,n))return false;*out=ns_shutdown::be(b,n);return true;
}
static bool e2e_read_field(uint32 a,uint32 o,unsigned n,uint32 *out){return a<=UINT32_MAX-o&&e2e_read_word(a+o,n,out);}
// Observation-only collaborators are inert. All admission, key output, dialog
// classification and control dwell still execute the production function body.
static void power_release_held_modifiers(){}
static void ns_nm_queue_request(){}
static void power_receipt_begin(){}
static void power_receipt_confirmed(){}
static void power_receipt_reset(){}
static void ns_dr_r24_stream_arm_host_shutdown(){}
static void wp3_observe_shutdown_action(const ns_shutdown::Target &,unsigned){}
namespace ns_wp3_phase {enum class Event{shutdown_request};static void emit(Event){}}
namespace ns_wp3_line_witness {static void emit(const char *){}}
namespace ns_wp3_bridge {enum class Event{shutdown_request};static void emit(Event){}}
static bool s_quiet_shutdown_muted=false;
''' + state + "\n" + "\n".join(helpers) + "\n" + function(main, "static void sigusr1_handler(int)") + "\n" + function(main, "static void sighup_handler(int)") + "\n" + function(emul_op, "static void e2e_check_host_shutdown(void)") + r'''
enum {IDLE,HOLD,WAIT,SETTLE,PAUSED,VERIFY,DONE};
static void w(uint32 a,uint32 v,unsigned n){for(unsigned i=0;i<n;++i)mem[a+i]=uint8(v>>(8*(n-1-i)));}
static void title(uint32 a,const char *s){w(a,strlen(s),1);memcpy(mem.data()+a+1,s,strlen(s));}
static void owner(const char *s){title(0x910,s);}
static void ticks(uint32 t){w(0x16a,t,4);}
static void modal(const char *who,bool authentic){
 owner(who);w(0x9d6,0x3000,4);w(0x306c,2,2);w(0x306e,1,1);
 w(0x309c,0x6000,4);w(0x30a8,1,2);w(0x6000,0x7000,4);w(0x7000,1,2);
 for(unsigned i=0;i<2;++i){uint32 p=0x7002+i*14,h=0x8000+i*4,c=0x9000+i*0x200;
  w(p,h,4);w(p+8,20,2);w(p+10,100,2);w(p+12,4,1);w(h,c,4);
  w(c+4,0x3000,4);w(c+12,20,2);w(c+14,100,2);w(c+16,1,1);w(c+17,0,1);
  title(c+40,authentic?(i?"Restart":"Shut Down"):(i?"Cancel":"Quit"));
 }
}
static unsigned count(bool down,int code){unsigned n=0;for(auto e:edges)if(e.down==down&&e.code==code)++n;return n;}
static void call(unsigned n=1){while(n--){guest_runs();e2e_check_host_shutdown();}}
static void fresh(){
 s_shutdown_phase=IDLE;host_shutdown_requested=host_restart_requested=0;
 power_off_requested=restart_requested=false;e2e_reset_shutdown_state();
 reads_ok=true;power_held=false;edges.clear();muted=unmuted=action_downs=0;host_quiet=false;
 std::fill(mem.begin(),mem.end(),0);unsetenv("NS_E2E_SHUTDOWN_PAUSE_AT_MODAL");
 setenv("NS_ADB_KEY_TRACE","0",1);setenv("NS_QUIET_SHUTDOWN","1",1);
 boots();call();
}
static void start_restart(){sighup_handler(0);call();assert(s_shutdown_phase==HOLD&&power_held);}
static void release(){call(3);assert(power_held&&count(false,0x7f)==0);call();assert(!power_held&&s_shutdown_phase==WAIT);}
static void ready(){modal("Finder",true);ticks(100);call();assert(s_shutdown_phase==SETTLE);call();assert(action_downs==0);ticks(130);call();}
int main(){
 // The measured failure: a foreign candidate never satisfies Restart readiness,
 // then vanishes; another real HUP must start a fresh balanced Power sequence.
 fresh();start_restart();release();modal("Glider",false);call();call();
 assert(s_shutdown_phase==SETTLE&&s_dialog_dwell.samples==0&&action_downs==0);
 w(0x9d6,0,4);call();assert(s_shutdown_phase==WAIT);
 sighup_handler(0);call();assert(s_shutdown_phase==HOLD&&count(true,0x7f)==2);
 assert(!host_restart_requested&&!host_shutdown_requested&&s_dialog_owner[0]==0);
 assert(!s_dialog_dwell.active&&s_settle_foreign==0);call(4);
 assert(!power_held&&count(false,0x7f)==2);ready();
 assert(s_shutdown_phase==VERIFY&&action_downs==1&&count(true,0x0f)==1);
 // A stable foreign Save default never qualifies for shutdown, including
 // after explicit retry. The separately owned exact-title header is real here.
 fresh();sigusr1_handler(0);call();release();modal("Note",false);title(0x9028,"Save");
 ticks(100);call();call();ticks(200);call(40);
 assert(s_shutdown_phase==SETTLE&&action_downs==0&&s_dialog_dwell.samples==0);
 sigusr1_handler(0);call();assert(s_shutdown_phase==HOLD);call(4);
 assert(count(true,0x7f)==2&&count(false,0x7f)==2);
 ticks(300);call();call();ticks(400);call(40);
 assert(action_downs==0&&s_dialog_dwell.samples==0);
 // New requests during HOLD cannot cancel or advance its owed release, even
 // with unreadable metadata. The last one is done after it.
 fresh();start_restart();sigusr1_handler(0);sighup_handler(0);reads_ok=false;release();
 call();assert(s_shutdown_phase==HOLD&&s_action_kind==1&&count(true,0x7f)==2);
 assert(!host_restart_requested&&!host_shutdown_requested);call(4);assert(!power_held);
 // Supersession works before observer reads, and resets an otherwise ready
 // candidate's owner/dwell instead of borrowing readiness for another action.
 fresh();start_restart();release();modal("Finder",true);ticks(100);call();call();ticks(129);call();
 assert(s_dialog_dwell.active&&action_downs==0);s_settle_foreign=9;
 sigusr1_handler(0);reads_ok=false;call();assert(s_shutdown_phase==HOLD&&s_action_kind==0);
 assert(!s_dialog_dwell.active&&!s_dialog_owner[0]&&!s_settle_foreign);
 assert(host_quiet&&muted==2&&unmuted==1);call(4);reads_ok=true;
 modal("Finder",true);ticks(130);call();call();assert(action_downs==0);
 ticks(159);call();assert(action_downs==0);ticks(160);call();assert(count(true,0x24)==1);
 // VERIFY can return to WAIT after sending an action. A phase-only retry gate
 // must not mistake that state for an unconfirmed attempt.
 fresh();start_restart();release();ready();assert(s_returns_sent==1);
 sigusr1_handler(0);call();assert(count(true,0x7f)==1&&!host_shutdown_requested);
 call(29);assert(s_shutdown_phase==WAIT&&s_returns_sent==1);
 sighup_handler(0);call();assert(count(true,0x7f)==1&&!host_restart_requested&&s_returns_sent==1);
 // PH_DONE stays authoritative while guest flush/RESET proceeds; a queued host
 // request must not become an automatic operation in the next generation.
 s_shutdown_phase=VERIFY;s_shutdown_counter=0;w(0x9d6,0,4);call(30);assert(s_shutdown_phase==DONE&&!host_quiet);
 sigusr1_handler(0);sighup_handler(0);call();assert(s_shutdown_phase==DONE&&count(true,0x7f)==1);
 assert(!host_shutdown_requested&&!host_restart_requested);
 sigusr1_handler(0);e2e_reset_shutdown_state();call();assert(s_shutdown_phase==IDLE&&!host_shutdown_requested);
 // Manual pause retains guest UI authority and returns host audio.
 fresh();start_restart();release();setenv("NS_E2E_SHUTDOWN_PAUSE_AT_MODAL","1",1);ready();
 assert(s_shutdown_phase==PAUSED&&!host_quiet&&action_downs==0);
 sighup_handler(0);call();assert(s_shutdown_phase==PAUSED&&!host_restart_requested&&count(true,0x7f)==1);
 // Lifecycle acknowledgement prevents rearming even in a pre-confirm phase.
 for(int ack=0;ack<2;++ack){fresh();start_restart();
  if(ack)restart_requested=true;else power_off_requested=true;
  sighup_handler(0);sigusr1_handler(0);reads_ok=false;release();call();
  assert(count(true,0x7f)==1&&!host_restart_requested&&!host_shutdown_requested&&!host_quiet);
 }
 // An initial idle boot reset preserves queued intent; retiring an active
 // generation discards it and clears owner/dwell/audio without synthesizing input.
 fresh();sigusr1_handler(0);sighup_handler(0);e2e_reset_shutdown_state();call();
 assert(s_shutdown_phase==HOLD&&s_action_kind==1&&!host_shutdown_requested&&!host_restart_requested);
 call(4);sigusr1_handler(0);sighup_handler(0);e2e_reset_shutdown_state();
 assert(s_shutdown_phase==IDLE&&!host_shutdown_requested&&!host_restart_requested&&!host_quiet);
 call();assert(count(true,0x7f)==1);
 // Save-Cancel recovery: Finder's Shut Down dialog is confirmed (s_returns_sent==1),
 // then SimpleText raises "Save changes?" while PH_VERIFY is running. PH_VERIFY
 // must recognize Finder's dialog cleared (releasing host quiet audio) and enter
 // PH_DONE instead of bouncing to WAIT. While Save is up, retries stay discarded.
 // After the user clicks Cancel and the guest runs modal-free for 60 guest ticks
 // without OP_POWEROFF/RESET, PH_DONE never auto-retries, but a new explicit host
 // Shut Down succeeds cleanly.
 fresh();sigusr1_handler(0);call();release();ready();
 assert(s_shutdown_phase==VERIFY&&s_returns_sent==1&&host_quiet&&count(true,0x24)==1);
 modal("SimpleText",false);title(0x9028,"Save");ticks(200);call(30);
 assert(s_shutdown_phase==DONE&&!host_quiet&&!s_done_quiesced);
 ticks(400);call(5);assert(!s_done_quiesced);
 sigusr1_handler(0);call();assert(s_shutdown_phase==DONE&&count(true,0x7f)==1&&!host_shutdown_requested);
 w(0x9d6,0,4);ticks(500);call();assert(!s_done_quiesced);
 ticks(559);call();assert(!s_done_quiesced);
 ticks(560);call();assert(s_shutdown_phase==DONE&&s_done_quiesced);
 call(10);assert(count(true,0x7f)==1&&action_downs==1); // never auto-retries on its own
 sigusr1_handler(0);call();
 assert(s_shutdown_phase==HOLD&&s_action_kind==0&&count(true,0x7f)==2&&!s_done_quiesced&&s_returns_sent==0);
 call(4);assert(!power_held&&count(false,0x7f)==2&&s_shutdown_phase==WAIT);
 modal("Finder",true);ticks(600);call();call();ticks(630);call();
 assert(s_shutdown_phase==VERIFY&&s_returns_sent==1&&action_downs==2&&count(true,0x24)==2);
 // Delayed dismissal after PH_VERIFY bounced to WAIT (authentic dialog still up
 // at tick 30, then cleared): WAIT routes to PH_DONE and Save-Cancel still recovers.
 fresh();sigusr1_handler(0);call();release();ready();call(30);
 assert(s_shutdown_phase==WAIT&&s_returns_sent==1);
 w(0x9d6,0,4);call(31);assert(s_shutdown_phase==DONE&&!host_quiet&&!s_done_quiesced);
 ticks(700);call();ticks(760);call();assert(s_done_quiesced);
 // Once quiesced, an unrelated later modal does not re-wedge explicit Restart,
 // but lifecycle acknowledgement and generation reset still remain authoritative.
 modal("PageSetup",false);title(0x9028,"OK");call();assert(s_done_quiesced);
 power_off_requested=true;sighup_handler(0);call();
 assert(s_shutdown_phase==DONE&&count(true,0x7f)==1&&!host_restart_requested);
 power_off_requested=false;sighup_handler(0);call();
 assert(s_shutdown_phase==HOLD&&s_action_kind==1&&count(true,0x7f)==2);
 call(4);assert(!power_held&&count(false,0x7f)==2);
 // Quiesced PH_DONE still retires a queued signal on generation reset.
 fresh();sigusr1_handler(0);call();release();ready();w(0x9d6,0,4);call(30);
 ticks(800);call();ticks(860);call();assert(s_shutdown_phase==DONE&&s_done_quiesced);
 sigusr1_handler(0);e2e_reset_shutdown_state();call();
 assert(s_shutdown_phase==IDLE&&!host_shutdown_requested&&!s_done_quiesced);
 // A request to a sleeping guest used to press Power into its sleep, where Mac OS
 // drops it, and never again. It must wake the guest and press once, when heard.
 for(int restart=0;restart<2;++restart){fresh();sleeps();
  if(restart)sighup_handler(0);else sigusr1_handler(0);
  call();assert(s_shutdown_phase==IDLE&&count(true,0x7f)==0&&usb.remote_wakeups==1);
  assert(restart?host_restart_requested:host_shutdown_requested);
  call();pass(5);call(50);assert(count(true,0x7f)==0&&!host_quiet);
  pass(5);call();assert(s_shutdown_phase==HOLD&&s_action_kind==restart&&heard==1);
  release();ready();assert(s_shutdown_phase==VERIFY&&count(true,0x7f)==1);
 }
 // Nobody asked for anything: a sleeping guest stays asleep.
 fresh();sleeps();call(50);assert(usb_state()==OHCI_HCFS_SUSPEND&&edges.empty());
 // The user woke the Mac two seconds ago: Mac OS would take the press for the waking one.
 fresh();sleeps();assert(UsbOhciHidMouseWakeup(&usb));call();pass(2);
 sigusr1_handler(0);call(50);assert(count(true,0x7f)==0);
 pass(8);call();assert(s_shutdown_phase==HOLD&&heard==1&&usb.remote_wakeups==1);
 // A guest that cannot be woken gets the key after a bounded wait, as before.
 fresh();sleeps();mouse.remote_wakeup=false;sigusr1_handler(0);call();pass(24);call();
 assert(count(true,0x7f)==0);pass(2);call();assert(s_shutdown_phase==HOLD&&heard==0);
 // This process is stopped during the wait (a closed lid). The guest's 8 s stand still, so
 // the limit of the wait must stand still too, or the key comes too early and is lost.
 fresh();sleeps();sigusr1_handler(0);call(2);pass(3);stopped(30);call(50);
 assert(count(true,0x7f)==0);pass(7);call();assert(s_shutdown_phase==HOLD&&heard==1);
 // A machine without this USB controller never waits.
 fresh();has_usb=false;sigusr1_handler(0);call();assert(s_shutdown_phase==HOLD&&count(true,0x7f)==1);has_usb=true;
 // The signal lands while the idle pass looks at the flags of a sleeping guest.
 int landed=0;
 for(int at=1;at<=8;++at){fresh();sleeps();signal_at=at;call();
  if(signal_at){signal_at=0;break;}
  ++landed;assert(count(true,0x7f)==0);call(2);pass(10);call();assert(s_shutdown_phase==HOLD&&heard==1);
 }
 assert(landed>=2);
 // The user changes their mind during the wait: the last request wins, both ways.
 for(int restart=0;restart<2;++restart){fresh();sleeps();
  if(restart)sigusr1_handler(0);else sighup_handler(0);
  call(2);pass(4);if(restart)sighup_handler(0);else sigusr1_handler(0);
  call(50);assert(count(true,0x7f)==0);pass(6);call();assert(s_shutdown_phase==HOLD&&heard==1);
  release();ready();assert(count(true,restart?0x0f:0x24)==1&&action_downs==1);
 }
 // A request retired during the wait must not use up the wait of the next one.
 fresh();sleeps();mouse.remote_wakeup=false;sigusr1_handler(0);call();host_shutdown_requested=0;
 pass(60);call();sigusr1_handler(0);call();assert(s_shutdown_phase==IDLE&&count(true,0x7f)==0);
 // Nor must a wait that ended. The dialog is cancelled, the Mac sleeps again, and the next
 // request replaces the attempt without an idle pass in between.
 fresh();sleeps();sigusr1_handler(0);call(2);pass(10);call();release();
 pass(60);sleeps();sigusr1_handler(0);call(2);assert(count(true,0x7f)==1&&usb.remote_wakeups==2);
 pass(10);call();assert(s_shutdown_phase==HOLD&&heard==2);
 puts("production power request retry: PASS");
}
'''


class PowerRequestRetry(unittest.TestCase):
    def test_post_confirmation_receipts_keep_request_epoch(self):
        source = (ROOT / "src/emul_op.cpp").read_text()
        fixture = r"""
#include <cassert>
#include <cstdio>
static double now, s_power_request_t=-1, s_power_confirm_t=-1;
static int s_power_receipts_after, s_power_confirm_receipts, s_shutdown_phase, count;
static int host_shutdown_requested, host_restart_requested;
static bool power_off_requested, restart_requested;
static bool s_quiet_shutdown_muted, s_power_request_seen=false, s_power_exit_receipt_done=false;
static double power_receipt_now(){return now;}
static void quiet_shutdown_cleanup(){}
static void power_receipt_exit_dump(){}
static void NSExitDumpRegisterNamed(const char *,void (*)()){}
static bool power_receipt(const char *){++count;return false;}
static void power_receipt_reset(void);
static void e2e_clear_shutdown_state(void){ quiet_shutdown_cleanup(); power_receipt_reset(); s_shutdown_phase=0; }
"""
        clear_fn = function(source, "static void e2e_clear_shutdown_state(void)")
        self.assertIn("power_receipt_reset();", clear_fn)
        for fn in ("power_receipt_reset", "power_receipt_begin", "power_receipt_confirmed",
                   "power_receipt_heartbeat", "e2e_reset_shutdown_state"):
            fixture += function(source, "static void " + fn + "(void)") + "\n"
        fixture += function(source, 'extern "C" void ns_power_receipt_at_exit(const char *why)') + "\n"
        fixture += r"""
int main(){
 now=100; power_receipt_begin();
 s_shutdown_phase=3; now=102; power_receipt_heartbeat();
 s_shutdown_phase=5; now=103; power_receipt_confirmed();
 s_shutdown_phase=6;
 for(double t=104;t<=153;t++){now=t;power_receipt_heartbeat();}
 assert(count==3 && s_power_request_t==100);
 // Returning to idle clears the epoch even after waiting receipts exhausted (4).
 assert(s_power_receipts_after==4);
 s_shutdown_phase=0; now=154; power_receipt_heartbeat();
 assert(s_power_request_t==-1 && s_power_receipts_after==0 && count==3);
 // Machine reset into a new generation clears prior request/confirm epochs,
 // so heartbeat and later Quit/atexit do not emit leaked generation-1 timing.
 now=154.5; s_shutdown_phase=5; power_receipt_begin(); power_receipt_confirmed();
 assert(count==4);
 now=155; e2e_reset_shutdown_state();
 assert(s_power_request_t==-1 && s_power_confirm_t==-1);
 assert(s_power_receipts_after==0 && s_power_confirm_receipts==0);
 now=200; power_receipt_heartbeat();
 ns_power_receipt_at_exit("quit");
 assert(count==4);
 // Direct idle return in heartbeat also clears the pending request epoch.
 s_power_exit_receipt_done=false;
 now=210; power_receipt_begin();
 s_shutdown_phase=0; now=230; power_receipt_heartbeat();
 assert(s_power_request_t==-1 && s_power_receipts_after==0 && count==5);
 ns_power_receipt_at_exit("atexit");
 assert(count==5);
 // A fresh generation request after reset still records both waiting and exit receipts.
 s_power_exit_receipt_done=false;
 now=260; s_shutdown_phase=2; power_receipt_begin();
 now=280; power_receipt_heartbeat();
 assert(count==7 && s_power_request_t==260);
 ns_power_receipt_at_exit("quit");
 assert(count==8);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "clock"
            subprocess.run(["c++", "-std=c++17", "-x", "c++", "-", "-o", str(binary)],
                           input=fixture, text=True, check=True, timeout=120)
            subprocess.run([str(binary)], cwd=tmp, check=True, capture_output=True, timeout=10)

    def test_actual_handlers_and_full_fsm(self):
        compiler = shutil.which("c++")
        self.assertIsNotNone(compiler)
        emul_op = (ROOT / "src/emul_op.cpp").read_text()
        main = (ROOT / "src/Unix/main_unix.cpp").read_text()
        wiring = (ROOT / "src/Unix/newworld_bus_wiring.cpp").read_text()
        mutants = {
            "confirmed-wait": ("const bool preconfirm = s_returns_sent == 0 &&", "const bool preconfirm ="),
            "unquiesced-done": ("const bool postconfirm_quiesced = s_shutdown_phase == PH_DONE && s_done_quiesced;",
                                "const bool postconfirm_quiesced = s_shutdown_phase == PH_DONE;"),
            "short-hold": ("if (++s_shutdown_counter < 4)", "if (++s_shutdown_counter < 3)"),
            "manual-pause": ("s_shutdown_phase == PH_WAIT_DIALOG || s_shutdown_phase == PH_SETTLE_DIALOG)",
                             "s_shutdown_phase == PH_WAIT_DIALOG || s_shutdown_phase == PH_SETTLE_DIALOG || s_shutdown_phase == PH_PAUSED)"),
            "acknowledgement": ("if (power_off_requested || restart_requested)", "if (false)"),
            "drop-initial-intent": ("if (s_shutdown_phase != 0)", "if (true)"),
            "keep-retired-intent": ("if (s_shutdown_phase != 0)", "if (false)"),
            "no-wake": ("if (power_request_waits_for_wake())", "if (false)"),
            "short-settle": ("settle_ns = 10000000000ull", "settle_ns = 5000000000ull"),
            "endless-wait": ("if (!awake && now - s_power_wake_t < give_up_s)", "if (!awake)"),
            "wake-unasked": ("if (!host_restart_requested && !host_shutdown_requested)", "if (false)"),
            "stale-wait": ("s_power_wake_t = -1.0;\t// a retired request", ";\t// a retired request"),
            "keep-ended-wait": ("\ts_power_wake_t = -1.0;\n\treturn false;", "\treturn false;"),
            "host-clock-limit": ("now = vclk_guest_now_ns(NULL) * 1e-9;", "now = power_receipt_now();"),
            "wake-not-sent": ("\t\tUsbOhciHidMouseWakeup(&newworld_machine.usb_ohci()); /* no effect", "\t\t; /* no effect"),
            "wake-when-awake": ("\tif (!c->awake)\n", "\tif (c->awake)\n"),
            "wake-answer-inverted": ("return c.awake;", "return !c.awake;"),
            "late-signal": ("\t\t\treturn;\t// a signal that lands now", "\t\t\t;\t// a signal that lands now"),
            "no-usb-waits": ("UsbWakeGuestCall c = { settle_ns, true };", "UsbWakeGuestCall c = { settle_ns, false };"),
            "restart-stays": ("host_restart_requested = 0;\n\thost_shutdown_requested = 1;", "host_shutdown_requested = 1;"),
        }
        with tempfile.TemporaryDirectory(prefix="power-request-retry-") as temp:
            cpp = Path(temp) / "retry.cpp"
            compile_ = [compiler, "-std=c++17", "-I" + str(ROOT / "src/include")]
            usb = [str(ROOT / "src/machine" / name) for name in ("dev_usb_ohci.cpp", "usb_mass_storage.cpp")]
            result = subprocess.run([*compile_, "-c", *usb], cwd=temp, capture_output=True, text=True, timeout=120)
            self.assertEqual(result.returncode, 0, result.stderr)
            objects = [str(Path(temp) / (Path(name).stem + ".o")) for name in usb]
            for name, mutation in [("production", None), *mutants.items()]:
                sources = [emul_op, main, wiring]
                if mutation:
                    old, new = mutation
                    self.assertEqual(sum(source.count(old) for source in sources), 1, name)
                    sources = [source.replace(old, new) for source in sources]
                cpp.write_text(program(*sources))
                binary = Path(temp) / name
                result = subprocess.run([*compile_, str(cpp), *objects, "-o", str(binary)],
                                        capture_output=True, text=True, timeout=120)
                self.assertEqual(result.returncode, 0, name + result.stderr)
                result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=10)
                self.assertEqual(result.returncode == 0, name == "production",
                                 name + result.stdout + result.stderr)
                if name == "production":
                    self.assertIn("production power request retry: PASS", result.stdout)
                    print(result.stdout.strip())
                else:
                    self.assertIn("assert", result.stderr.lower())
                    print("mutation rejected: " + name)


if __name__ == "__main__":
    unittest.main()
