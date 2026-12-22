"""Production/extracted owner fixtures. No network, emulator or guest."""
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from types import SimpleNamespace

import input_phase as phase
ROOT = Path(__file__).resolve().parents[3]


def optional_sdl_vnc_flags(test, *, libs=False):
    """Optional development metadata is not integration coverage when absent."""
    pkg = shutil.which('pkg-config')
    if not pkg:
        test.skipTest('UNMEASURED: pkg-config not available for SDL3/libvncserver fixture')
    # Tool CI does not provision these optional development packages. Only
    # prerequisite lookup may skip; compilation and fixture failures still fail.
    flags = subprocess.run([pkg, '--cflags', *(['--libs'] if libs else []),
                            'sdl3', 'libvncserver'], capture_output=True, text=True, timeout=120)
    if flags.returncode:
        test.skipTest('UNMEASURED: SDL3/libvncserver development metadata not known '
                      'to pkg-config: ' + flags.stderr.strip())
    return flags.stdout.split()


def function(source, name):
    """Exact C++ function extraction, with braces inside comments/strings skipped."""
    import re
    match = re.search(r'^(?:static )?(?:inline )?[^\n;]*\b'+name+r'\([^;]*?\)\s*\{', source, re.M)
    if not match:
        raise AssertionError('missing production function '+name)
    start = match.start(); i=source.index('{', match.start()); depth=0
    while i < len(source):
        if source.startswith('//', i):
            i=source.index('\n',i); continue
        if source.startswith('/*',i):
            i=source.index('*/',i)+2; continue
        ch=source[i]
        if ch in ('"', "'"):
            quote=ch; i+=1
            while source[i]!=quote:
                if source[i]=='\\': i+=1
                i+=1
        elif ch=='{': depth+=1
        elif ch=='}':
            depth-=1
            if not depth: return source[start:i+1]
        i+=1
    raise AssertionError('unclosed '+name)


class Production(unittest.TestCase):
    def compile_run(self, text, flags=()):
        with tempfile.TemporaryDirectory(prefix='phase-fixture-') as directory:
            path=Path(directory); cpp=path/'test.cpp'; cpp.write_text(text)
            run=subprocess.run(['c++','-std=c++17','-Wall','-Wextra','-Werror',
                '-I'+str(ROOT/'SheepShaver/src/include'),*flags,str(cpp),'-o',str(path/'test')],
                capture_output=True,text=True, timeout=120)
            self.assertEqual(run.returncode,0,run.stdout+run.stderr)
            run=subprocess.run([str(path/'test')],capture_output=True,text=True, timeout=30)
            self.assertEqual(run.returncode,0,run.stdout+run.stderr)
            return run.stdout+run.stderr

    def test_production_core(self):
        self.assertIn('PASS', self.compile_run((ROOT/'SheepShaver/tools/tests/input-phase-test.cpp').read_text()))

    def test_exact_transport_transaction_history(self):
        self.compile_run(r'''
#include "ns_input_phase_transport.h"
#include <cassert>
#include <string>
using namespace ns_input_phase;
int main() {
 for (uint64_t tx : {uint64_t(1), uint64_t(31), uint64_t(32), uint64_t(100), UINT64_MAX}) {
  Transport t; NSInputPhaseSnapshot s{0,0,0,0,0,1,0,1,0,0,true,true};
  std::string digest(64,'b');
  for (unsigned prior=1;prior<=31;++prior) {
   auto *r=t.append(begin,1,prior); assert(!strcmp(t.consume_marker(r,s).status,"begun"));
   ++s.talk; ++s.ordinal; r=t.append(end,1,prior,0,false,digest.c_str());
   assert(!strcmp(t.consume_marker(r,s).status,"accounted")); ++s.ordinal;
  }
  auto *r=t.append(begin,1,tx); assert(r && r->sequence==63);
  if (tx<32) {
   assert(!strcmp(t.consume_marker(r,s).status,"duplicate-order-owner"));
   t.fail("later-failure"); assert(!strcmp(t.failure,"duplicate-order-owner"));
  } else {
   assert(!strcmp(t.consume_marker(r,s).status,"begun"));
   ++s.talk; ++s.ordinal; r=t.append(end,1,tx,0,false,digest.c_str());
   assert(r->sequence==64 && !strcmp(t.consume_marker(r,s).status,"accounted"));
   assert(t.acknowledged_tx==tx && !t.failure);
  }
 }
}
''')

    def test_real_vnc_owners(self):
        source=(ROOT/'SheepShaver/src/SDL/vnc_server.cpp').read_text()
        state=source[source.index('static std::mutex ns_phase_mutex;'):source.index('#endif',source.index('static void ns_phase_push_failed'))]
        # State includes exact real parser/source helpers, not copied replicas.
        owners='\n'.join(function(source,n) for n in
            ('vnc_keysym_to_sdl','vnc_xt_keycode_to_sdl','vnc_update_mod_state','vnc_push_key_event',
             'vnc_keyboard_callback','vnc_qemu_handle_message','vnc_frame_client_gone','vnc_frame_cut_text','VNCInputPhaseMarker','VNCInputPhaseKey','VNCInputPhaseForeign'))
        xt=source[source.index('#define VNC_XT_EXT'):source.index('static SDL_Keycode vnc_xt_keycode_to_sdl')]
        owners=xt+'\n'+owners
        pre=r'''
#include <SDL3/SDL.h>
#include <rfb/rfb.h>
#include <rfb/keysym.h>
#include "ns_input_phase_transport.h"
#include <cassert>
#include <mutex>
#include <vector>
#include <string>
#define HAVE_LIBVNCSERVER 1
#undef KMOD_NONE
#undef KMOD_SHIFT
#undef KMOD_CTRL
#undef KMOD_ALT
#undef KMOD_GUI
#define KMOD_NONE SDL_KMOD_NONE
#define KMOD_SHIFT SDL_KMOD_SHIFT
#define KMOD_CTRL SDL_KMOD_CTRL
#define KMOD_ALT SDL_KMOD_ALT
#define KMOD_GUI SDL_KMOD_GUI
#define VNC_SYNTHETIC_INPUT_ID 0x564e4300u
static bool enabled=true, push_ok=true;
static std::vector<SDL_Event> events;
static rfbQemuExtendedKeyEventMsg qemu{};
extern "C" { char rfbEndianTest=1;
int rfbReadExact(rfbClientPtr,char *bytes,int length){assert(length==sizeof(qemu)-1);memcpy(bytes,reinterpret_cast<char *>(&qemu)+1,length);return length;}
void rfbCloseClient(rfbClientPtr){}
}
static SDL_Keymod vnc_mod_state=KMOD_NONE;
static bool vnc_siliconsheep_macos_modifiers=false;
static bool vnc_frame_lifecycle_enabled=false;
static unsigned vnc_frame_cut_seen=0,vnc_frame_bad_control=0,vnc_frame_pending_overwrite=0,vnc_frame_duplicate_nonce=0,vnc_frame_cut_accepted=0;
static const char *vnc_frame_run_nonce="unused";
struct VNCFrameClientState {bool pending=false,request_active=false;char capture_nonce[17]{};};
static VNCFrameClientState frame_client;
static VNCFrameClientState *vnc_frame_client(rfbClientPtr){return &frame_client;}
static bool vnc_frame_hex_nonce(const char *n){return ns_input_phase::hex(n,16);}
static bool vnc_frame_nonce_retained(const char *){return false;}
bool NSInputPhaseEnabled(){return enabled;}
static NSInputPhaseSnapshot snapshot{0,0,0,0,0,1,0,1,0,0,true,true};
bool NSInputPhaseSnapshotRead(NSInputPhaseSnapshot *s){*s=snapshot;return s->valid;}
extern "C" bool SDL_PushEvent(SDL_Event *e){if(push_ok)events.push_back(*e);return push_ok;}
'''
        main=r'''
int main(){
 ns_phase_event=SDL_EVENT_USER;
 strcpy(ns_phase_run,"0123456789abcdef0123456789abcdef");
 auto *client=reinterpret_cast<rfbClientPtr>(uintptr_t(1));
 std::string begin="NS-INPUT-PHASE/1 "+std::string(ns_phase_run)+" begin 1 -";
 vnc_frame_cut_text(begin.data(),begin.size(),client);
 assert(events.size()==1 && VNCInputPhaseMarker(events[0]));
 vnc_keyboard_callback(TRUE,'A',client); vnc_keyboard_callback(FALSE,'A',client);
 assert(events.size()==3 && events[1].key.key=='a');
 VNCInputPhaseKey(events[1],true); VNCInputPhaseKey(events[2],true);
 snapshot.a=snapshot.e=snapshot.d=2; snapshot.talk=2; snapshot.ordinal=2;
 std::string end="NS-INPUT-PHASE/1 "+std::string(ns_phase_run)+" end 1 "+std::string(64,'b');
 vnc_frame_cut_text(end.data(),end.size(),client);
 assert(VNCInputPhaseMarker(events.back())); assert(!ns_phase_transport.failure);
 qemu.type=rfbQemuEvent; qemu.subtype=0; qemu.down=Swap16IfLE(1);
 qemu.keysym=Swap32IfLE('z'); qemu.keycode=Swap32IfLE(0x1e);
 assert(vnc_qemu_handle_message(client,nullptr,reinterpret_cast<rfbClientToServerMsg *>(&qemu)));
 assert(events.back().key.key=='a'); VNCInputPhaseKey(events.back(),true);
 qemu.down=0; vnc_qemu_handle_message(client,nullptr,reinterpret_cast<rfbClientToServerMsg *>(&qemu));
 VNCInputPhaseKey(events.back(),true);
 assert(!ns_phase_transport.failure);
 auto size=ns_phase_transport.used; enabled=false;
 vnc_keyboard_callback(TRUE,'z',client);
 assert(ns_phase_transport.used==size && events.back().key.key=='z');
 enabled=true; push_ok=false; vnc_keyboard_callback(TRUE,'x',client);
 assert(!strcmp(ns_phase_transport.failure,"input-push"));
 VNCInputPhaseForeign();
 ns_phase_transport={}; events.clear(); push_ok=false;
 ns_phase_cut(begin.data(),begin.size(),client);
 assert(!strcmp(ns_phase_transport.failure,"marker-push"));
 ns_phase_transport={}; events.clear(); push_ok=true;
 ns_phase_cut(begin.data(),begin.size(),client); VNCInputPhaseMarker(events.back());
 vnc_frame_client_gone(client); assert(!strcmp(ns_phase_transport.failure,"disconnect"));
 ns_phase_transport={}; ns_phase_clients[0]={client,1};
 ns_phase_cut(begin.data(),begin.size(),client); VNCInputPhaseMarker(events.back());
 vnc_keyboard_callback(TRUE,'x',reinterpret_cast<rfbClientPtr>(uintptr_t(2)));
 assert(!strcmp(ns_phase_transport.failure,"foreign-or-postclosure-key"));
 ns_phase_transport={}; vnc_keyboard_callback(TRUE,0x12345678,client);
 assert(!strcmp(ns_phase_transport.failure,"unknown-source-key"));
 ns_phase_transport={}; for(auto &c:ns_phase_clients)c={};
 for(unsigned i=0;i<32;i++)ns_phase_client(reinterpret_cast<rfbClientPtr>(uintptr_t(i+1)));
 assert(ns_phase_client(reinterpret_cast<rfbClientPtr>(uintptr_t(33)))==0 && !strcmp(ns_phase_transport.failure,"client-cap"));
}
'''
        flags=optional_sdl_vnc_flags(self)
        output=self.compile_run(pre+state+'\n'+owners+main,flags)
        self.assertIn('status=accounted',output)

    def test_atomic_snapshot_owner(self):
        source=(ROOT/'SheepShaver/src/adb.cpp').read_text()
        actual='\n'.join(function(source,n) for n in
                         ('NSInputPhaseEnabled','NSInputPhaseSnapshotRead','hw_key_pending','hw_key_reset_queue'))
        talk=function(source,'ADBHardwareInputTalk')
        talk=talk[:talk.index('\t/* Sample the guest')]+"\tB2_unlock_mutex(mouse_lock); return 0;\n}"
        actual += '\n'+talk
        pre=r'''
#include "ns_input_phase.h"
#include <mutex>
#include <cassert>
#include <cstring>
using uint64=uint64_t; using uint8=uint8_t;
#include <cstdio>
static void ns_m18_boot_shift_assert(const char *,int){}
static unsigned hw_key_trace(const char *,uint8,unsigned){return 0;}
static void hw_key_flush_owed_locked(){} // #2502 owed key-ups; covered by test_adb_hle_key_ring
static uint8 hw_key_buffer[16]{};
static std::mutex ns_phase_lifetime;
static bool ns_phase_enabled=false,ns_phase_live=false,hw_input_mode=true;
static uint64_t ns_phase_talk=0,ns_phase_epoch=0,ns_phase_ordinal=0;
static uint64 hw_key_attempted=0,hw_key_enqueued=0,hw_key_delivered=0,hw_key_overflow=0,hw_key_reset_discarded=0;
static uint64 hw_key_reset_discarded_up=0; // #2502 key-ups among reset discards
static uint64 hw_key_last_deliver_ordinal=0; static uint8 hw_key_last_deliver_code=0; static unsigned hw_key_last_deliver_seq=0; // #2565 tail-witness join
static unsigned hw_key_write_ptr=0,hw_key_read_ptr=0;
static unsigned char key_states[16]{};
constexpr int KEY_BUFFER_SIZE=16;
static std::mutex real_lock; static std::mutex *mouse_lock=&real_lock;
static unsigned hw_key_pending();
void B2_lock_mutex(std::mutex *m){m->lock();}
void B2_unlock_mutex(std::mutex *m){m->unlock();}
'''
        main=r'''
int main(){
 NSInputPhaseSnapshot s{};
 assert(!NSInputPhaseSnapshotRead(&s)); ns_phase_enabled=true;
 assert(!NSInputPhaseSnapshotRead(&s)); ns_phase_live=true;
 hw_key_write_ptr=3; hw_key_attempted=4; hw_key_enqueued=3; hw_key_overflow=1;
 key_states[1]=1; ns_phase_talk=7;
 assert(NSInputPhaseSnapshotRead(&s) && s.p==3 && s.held==1 && s.a==4 && s.talk==7 && s.ordinal==1);
 hw_key_buffer[1]=0x80|0x37; // one pending key-up among the three discarded (#2502)
 hw_key_reset_queue(); assert(NSInputPhaseSnapshotRead(&s) && s.epoch==1 && s.r==3 && s.p==0);
 assert(hw_key_reset_discarded_up==1); hw_key_buffer[1]=0;
 uint8 reply[3]{}; auto count=ns_phase_talk;
 assert(ADBHardwareInputTalk(false,nullptr,2,1)==0 && ns_phase_talk==count);
 assert(ADBHardwareInputTalk(false,reply,1,1)==0 && ns_phase_talk==count);
 hw_input_mode=false; assert(ADBHardwareInputTalk(false,reply,2,1)==0 && ns_phase_talk==count);
 hw_input_mode=true; assert(ADBHardwareInputTalk(false,reply,2,1)==0 && ns_phase_talk==count+1);
 hw_key_buffer[0]=42; hw_key_write_ptr=1;
 assert(ADBHardwareInputTalk(false,reply,2,1)==2 && ns_phase_talk==count+2 && hw_key_delivered==1 && reply[0]==42);
 ns_phase_live=false; assert(!NSInputPhaseSnapshotRead(&s));
 ns_phase_live=true; ns_phase_talk=UINT64_MAX; assert(!NSInputPhaseSnapshotRead(&s));
 ns_phase_talk=1; ns_phase_epoch=UINT64_MAX; assert(!NSInputPhaseSnapshotRead(&s));
 ns_phase_epoch=0; ns_phase_ordinal=UINT64_MAX-1; assert(!NSInputPhaseSnapshotRead(&s));
 // SnapshotRead saturates only observer identities, not original ADB totals.
 ns_phase_epoch=UINT64_MAX-1; ns_phase_talk=UINT64_MAX-1; ns_phase_ordinal=UINT64_MAX-2;
 hw_key_attempted=hw_key_enqueued=hw_key_delivered=UINT64_MAX;
 hw_key_overflow=hw_key_reset_discarded=UINT64_MAX;
 assert(NSInputPhaseSnapshotRead(&s) && s.valid && s.ordinal==UINT64_MAX-1);
 assert(s.a==UINT64_MAX && s.e==UINT64_MAX && s.d==UINT64_MAX && s.o==UINT64_MAX && s.r==UINT64_MAX);
 assert(s.epoch==UINT64_MAX-1 && s.talk==UINT64_MAX-1);

}
'''
        self.compile_run(pre+actual+main)


class Decoder(unittest.TestCase):
    def setUp(self):
        self.run='a'*32
        before=SimpleNamespace(nonce='before',raw={'ticks':1})
        after=SimpleNamespace(nonce='after',raw={'ticks':2})
        reading={'frame_sha256':hashlib.sha256(b'frame').hexdigest(),
                 'before_nonce':'before','after_nonce':'after','before_ticks':1,'after_ticks':2,
                 'document':'WP','metrics':{'Characters':333,'Words':43}}
        self.endpoint=phase.CountEndpoint.observed(reading,before,after,b'frame',
            dict(emu_pid='10',wrapper_pid='9',label='own',start='1',rundir='/owned'),
            self.run,1,lambda *_:None)
        self.begin=dict(run=self.run,kind=1,tx=1,client=1,source=1,client_source=1,watermark=1,keys=0,pointers=0,
            consumer=0,endpoint='-',status='begun',A=0,E=0,D=0,O=0,R=0,P=0,
            held=0,hardware=1,valid=1,talk=1,epoch=0,ordinal=1)
        self.end=dict(self.begin,kind=2,source=4,client_source=7,watermark=4,keys=2,pointers=3,consumer=2,
            endpoint=self.endpoint.digest,status='accounted',A=2,E=2,D=2,talk=2,ordinal=2)

    def validate(self):
        return phase.validate(self.begin,self.end,self.endpoint,run=self.run,transaction=1,
            expected_edges=2,expected_metrics={'Characters':440,'Words':60})

    def test_mismatch_is_retained(self):
        result=self.validate()
        self.assertEqual(result['accounting'],'ACCOUNTED')
        self.assertEqual(result['semantic'],'NUMERIC-MISMATCH')
        self.assertEqual(result['metrics'],{'Characters':333,'Words':43})

    def test_refusals(self):
        for field,value in [('run','b'*32),('tx',2),('client',2),('source',1),
                ('endpoint','b'*64),('consumer',1),('watermark',1),('client_source',1),('keys',1),('ordinal',1),
                ('epoch',1),('P',1),('held',1),('hardware',0),('valid',0),
                ('talk',1),('status','input-push'),('O',1),('R',1),('A',0)]:
            with self.subTest(field=field):
                original=self.end; self.end=dict(self.end,**{field:value})
                with self.assertRaises(phase.Refusal): self.validate()
                self.end=original

    def test_registered_identity_rejections(self):
        for run in (None, True, 1, b'a'*32, '', 'a'*31, 'a'*33, 'A'*32, 'g'*32, 'a'*32+'\n'):
            with self.subTest(run=run):
                # Keep receipt identity matching the invalid registration so
                # this tests canonical identity, rather than unequal strings.
                begin=dict(self.begin,run=run); end=dict(self.end,run=run)
                endpoint=self.endpoint
                if type(run) is not bytes:
                    packet=json.loads(endpoint.packet); packet['run']=run
                    raw=json.dumps(packet,sort_keys=True).encode()
                    endpoint=phase.CountEndpoint(raw,hashlib.sha256(raw).hexdigest(),endpoint.metrics)
                    end['endpoint']=endpoint.digest
                with self.assertRaises(phase.Refusal):
                    phase.validate(begin,end,endpoint,run=run,transaction=1,
                        expected_edges=2,expected_metrics={'Characters':440,'Words':60})
        for transaction in (True, False, None, 1.0, '1', 0, -1, 2**64, 2**64+1):
            with self.subTest(transaction=transaction):
                with self.assertRaises(phase.Refusal):
                    phase.validate(self.begin,self.end,self.endpoint,run=self.run,transaction=transaction,
                        expected_edges=2,expected_metrics={'Characters':440,'Words':60})

    def test_max_transaction_registration(self):
        transaction=2**64-1
        packet=json.loads(self.endpoint.packet); packet['transaction']=transaction
        raw=json.dumps(packet,sort_keys=True).encode()
        endpoint=phase.CountEndpoint(raw,hashlib.sha256(raw).hexdigest(),self.endpoint.metrics)
        result=phase.validate(dict(self.begin,tx=transaction),
            dict(self.end,tx=transaction,endpoint=endpoint.digest),endpoint,
            run=self.run,transaction=transaction,expected_edges=2,
            expected_metrics={'Characters':440,'Words':60})
        self.assertEqual(result['semantic'],'NUMERIC-MISMATCH')

    def registered_pair(self, transaction):
        # Change all joined identities, so negatives cannot pass by mismatch.
        packet=json.loads(self.endpoint.packet); packet['transaction']=transaction
        raw=json.dumps(packet,sort_keys=True).encode()
        endpoint=phase.CountEndpoint(raw,hashlib.sha256(raw).hexdigest(),self.endpoint.metrics)
        return dict(self.begin,tx=transaction), dict(self.end,tx=transaction,endpoint=endpoint.digest), endpoint

    def test_marker_transaction_history(self):
        for transaction in (1,31,32,100,2**64-1):
            with self.subTest(transaction=transaction):
                begin,end,endpoint=self.registered_pair(transaction)
                begin.update(source=63,watermark=63,client_source=63,ordinal=63,talk=100)
                end.update(source=66,watermark=66,client_source=69,ordinal=64,talk=101)
                args=dict(run=self.run,transaction=transaction,expected_edges=2,
                          expected_metrics={'Characters':440,'Words':60})
                if transaction<32:
                    with self.assertRaisesRegex(phase.Refusal,'marker transaction history'):
                        phase.validate(begin,end,endpoint,**args)
                else:
                    result=phase.validate(begin,end,endpoint,**args)
                    self.assertEqual(result['accounting'],'ACCOUNTED')
                    self.assertEqual(result['semantic'],'NUMERIC-MISMATCH')
                    self.assertEqual(result['metrics'],{'Characters':333,'Words':43})
        # Isolate each cut: the other receipt has a phase population <= tx.
        for side in ('begin','end'):
            with self.subTest(side=side):
                begin,end,endpoint=self.registered_pair(31)
                cut=begin if side=='begin' else end
                cut.update(source=63 if side=='begin' else 66)
                with self.assertRaisesRegex(phase.Refusal,'marker transaction history'):
                    phase.validate(begin,end,endpoint,run=self.run,transaction=31,
                        expected_edges=2,expected_metrics={'Characters':440,'Words':60})

    def test_snapshot_identity_boundaries(self):
        for side in ('begin','end'):
            for field in ('talk','epoch','ordinal'):
                with self.subTest(side=side,field=field):
                    begin,end=dict(self.begin),dict(self.end)
                    (begin if side=='begin' else end)[field]=2**64-1
                    with self.assertRaisesRegex(phase.Refusal,'snapshot identity|lane bounds'):
                        phase.validate(begin,end,self.endpoint,run=self.run,transaction=1,
                            expected_edges=2,expected_metrics={'Characters':440,'Words':60})
        self.begin.update(talk=2**64-3,epoch=2**64-2,ordinal=2**64-3)
        self.end.update(talk=2**64-2,epoch=2**64-2,ordinal=2**64-2)
        self.assertEqual(self.validate()['semantic'],'NUMERIC-MISMATCH')

    def test_uint64_fields_at_each_cut(self):
        class IntSubclass(int): pass
        for side in ('begin','end'):
            for field in ('tx','source','keys','A','E','D','O','R','talk','epoch','ordinal'):
                for value in (True,None,1.0,'1',IntSubclass(1),-1,2**64):
                    with self.subTest(side=side,field=field,value=value):
                        begin,end=dict(self.begin),dict(self.end)
                        (begin if side=='begin' else end)[field]=value
                        with self.assertRaisesRegex(phase.Refusal,'field type/bounds'):
                            phase.validate(begin,end,self.endpoint,run=self.run,transaction=1,
                                expected_edges=2,expected_metrics={'Characters':440,'Words':60})
        # Empty live phases permit original totals at MAX at BOTH cuts.
        # This checks the domain, not absolute lifetime conservation (which the
        # decoder does not claim); the exact SnapshotRead above admits it too.
        self.end.update(source=2,watermark=2,client_source=5,keys=0,consumer=0)
        for field in ('A','E','D','O','R'):
            self.begin[field]=self.end[field]=2**64-1
        result=phase.validate(self.begin,self.end,self.endpoint,run=self.run,transaction=1,
            expected_edges=0,expected_metrics={'Characters':440,'Words':60})
        self.assertEqual(result['semantic'],'NUMERIC-MISMATCH')
        self.assertEqual(result['metrics'],{'Characters':333,'Words':43})

    def test_producer_population_rejections(self):
        mutations = [
            ({'client':0}, {'client':0}),
            ({'client':33}, {'client':33}),
            ({'keys':10000,'consumer':10000}, {'keys':10002,'consumer':10002}),
            ({'keys':1,'consumer':1}, {'keys':3,'consumer':3}),
            ({'source':66,'watermark':66}, {'source':69,'watermark':69}),
            ({'source':2,'watermark':2,'client_source':2},
             {'source':5,'watermark':5,'client_source':8}),
            ({'client_source':2}, {'client_source':8}),
            ({}, {'client_source':8}),
            ({'consumer':1}, {'consumer':3}),
        ]
        for begin_changes,end_changes in mutations:
            with self.subTest(begin=begin_changes,end=end_changes):
                original_begin,original_end=self.begin,self.end
                self.begin=dict(self.begin,**begin_changes); self.end=dict(self.end,**end_changes)
                with self.assertRaises(phase.Refusal): self.validate()
                self.begin,self.end=original_begin,original_end

    def test_high_lifetime_adb_and_transport_boundaries(self):
        # Lifetime ADB counters include pre-observer/local input; transport
        # capacity must never cap them. Original mismatched metrics survive.
        for offset in (10000, 2**64-3):
            with self.subTest(offset=offset):
                for key in ('A','E','D','O','R'):
                    self.begin[key]=offset if key in ('A','E','D') else 0
                    self.end[key]=self.begin[key]+(2 if key in ('A','E','D') else 0)
                self.begin['talk']=offset; self.end['talk']=offset+1
                self.assertEqual(self.validate()['semantic'],'NUMERIC-MISMATCH')
        # Original overflow/reset-discard lifetime totals can also be high,
        # provided the real absolute conservation relationships remain valid.
        for key,value in dict(A=30000,E=20000,D=10000,O=10000,R=10000).items():
            self.begin[key]=value
            self.end[key]=value+(2 if key in ('A','E','D') else 0)
        self.assertEqual(self.validate()['semantic'],'NUMERIC-MISMATCH')
        # The final allowed client and last two immutable slots are legitimate:
        # 4032 keys plus 63/64 markers, with pointers outside the record ring.
        self.begin.update(client=32,source=4095,watermark=4095,keys=4032,consumer=4032,
                          client_source=10000,pointers=10000)
        self.end.update(client=32,source=4096,watermark=4096,keys=4032,consumer=4032,
                        client_source=10004,pointers=10003)
        for key in ('A','E','D','O','R'): self.end[key]=self.begin[key]
        # Thirty-one prior nonrefused phases require a transaction at least 32.
        transaction=32
        self.begin['tx']=self.end['tx']=transaction
        packet=json.loads(self.endpoint.packet); packet['transaction']=transaction
        raw=json.dumps(packet,sort_keys=True).encode()
        endpoint=phase.CountEndpoint(raw,hashlib.sha256(raw).hexdigest(),self.endpoint.metrics)
        self.end['endpoint']=endpoint.digest
        result=phase.validate(self.begin,self.end,endpoint,run=self.run,transaction=transaction,
            expected_edges=0,expected_metrics={'Characters':440,'Words':60})
        self.assertEqual(result['accounting'],'ACCOUNTED')
        self.assertEqual(result['metrics'],{'Characters':333,'Words':43})

    def test_decoder_exact_schema(self):
        line='[INPUT-PHASE] receipt '+' '.join(f'{k}={self.end[k]}' for k in phase.FIELDS)
        self.assertEqual(phase.decode(line),self.end)
        for suffix in (' A=2',' extra=1'):
            with self.assertRaises(phase.Refusal): phase.decode(line+suffix)
        with self.assertRaises(phase.Refusal): phase.decode(line.replace('tx=1','tx=01'))

    def test_control(self):
        self.assertEqual(phase.control(self.run,1,'begin'),
            f'NS-INPUT-PHASE/1 {self.run} begin 1 -'.encode())
        for args in [(self.run,True,'begin'),('old',1,'begin'),(self.run,1,'end','-')]:
            with self.assertRaises(phase.Refusal): phase.control(*args)

    def test_empty_requires_live_talk(self):
        self.end.update(A=0,E=0,D=0,keys=0,consumer=0,source=2,watermark=2,client_source=5)
        result=phase.validate(self.begin,self.end,self.endpoint,run=self.run,transaction=1,
            expected_edges=0,expected_metrics=self.endpoint.metrics)
        self.assertEqual(result['delta']['A'],0)
        self.end['talk']=1
        with self.assertRaises(phase.Refusal):
            phase.validate(self.begin,self.end,self.endpoint,run=self.run,transaction=1,
                expected_edges=0,expected_metrics=self.endpoint.metrics)

    def test_strict_lease_and_receipt_types(self):
        for field,value in [('A',True),('client',False),('talk',None),('source',4097)]:
            original=self.end;self.end=dict(self.end,**{field:value})
            with self.assertRaises(phase.Refusal):self.validate()
            self.end=original
        before=SimpleNamespace(nonce='b',raw={'ticks':1})
        after=SimpleNamespace(nonce='a',raw={'ticks':2})
        reading={'document':'WP','frame_sha256':hashlib.sha256(b'x').hexdigest(),
                 'before_nonce':'b','after_nonce':'a','before_ticks':1,'after_ticks':2,
                 'metrics':{'Characters':0,'Words':0}}
        for field,value in [('emu_pid',True),('wrapper_pid',None),('start','bad'),
                            ('rundir',False),('label',None)]:
            lease=dict(emu_pid=10,wrapper_pid=9,start=1,rundir='/owned',label='own')
            lease[field]=value
            with self.assertRaises(phase.Refusal):
                phase.CountEndpoint.observed(reading,before,after,b'x',lease,self.run,1,lambda *_:None)
