#!/usr/bin/env python3
"""Run the actual SerialOpen, SerialPrime, SerialControl, SerialClose and SerialInterrupt
against modeled guest memory, DTQueue (0xd92), and a 68k DT-stub interpreter.

Pins:
- SerialOpen allocates dt_store before opening the backend and frees it on failure.
- SerialClose joins workers and clears is_open before freeing dt_store, unlinks any
  still-queued Deferred Tasks from DTQueue (0xd92), and avoids freeing dt_store while
  an already-dequeued DT stub is still active outside 0xd92.
- SerialPrimeIn/Out reject reuse while a DT is queued in 0xd92 or mid-stub before
  parameter load (serdtActive != 0), preventing queue self-linking and clobbering.
- The 68k DT stub clears serdtActive after loading serdtResult/serdtDCE and before
  tail-jumping to JIODone, so reentrant SerialPrimeIn/Out and SerialClose from
  ioCompletion succeed cleanly.
- SerialControl(KillIO) unlinks queued DTs for the target port only and preserves
  Mac OS KillIO return semantics (no IOCommandIsComplete).

No serial device, guest or emulator runs.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest

SRC_DIR = Path(__file__).resolve().parents[2]
SOURCE = SRC_DIR / 'serial.cpp'
MACOS_UTIL = SRC_DIR / 'macos_util.cpp'


def function(text, signature):
    """Return one function definition by brace matching (no braces in its comments)."""
    start = text.index(signature)
    i = text.index('{', start) + 1
    depth = 1
    while depth:
        depth += (text[i] == '{') - (text[i] == '}')
        i += 1
    return text[start:i] + '\n'


PREFIX = r'''
#include <cstdint>
#include <cassert>
#include <cstdio>
using uint8=uint8_t;using uint16=uint16_t;using uint32=uint32_t;using int16=int16_t;
#define D(x)
enum {noErr=0,openErr=-23,paramErr=-50,dCtlRefNum=24,ioResult=16,qLink=0,qType=4,dtQType=7,dtAddr=8,dtParam=12,
      serdtCode=20,serdtResult=36,serdtDCE=40,serdtActive=44,SIZEOF_serdt=48,
      VMGB_ACCESS_READ=1,VMGB_ACCESS_WRITE=2,VMGB_ACCESS_READWRITE=3};
#define NS_HLE_SITE(x) 0
static bool hle_guest_fields_ok_access(int,uint32,uint32,int){return true;}
static uint32 iocic_tvect;static unsigned opened,closed,allocations,frees,writes;static bool backend_owned,allocated,alloc_fail,open_fail;
struct SERDPort{bool is_open=false,read_pending=false,write_pending=false,read_done=false,write_done=false;uint8 cum_errors=0;
 uint32 dt_store=0,input_dt=0,output_dt=0,read_dce=0,write_dce=0;int16 read_result=0,write_result=0;
 int16 open(uint16){opened++;if(open_fail)return openErr;assert(!backend_owned);backend_owned=true;return noErr;}int16 close(){closed++;backend_owned=false;return noErr;}};
static SERDPort port,*the_serd_port[2]={&port,&port};
static uint32 FindLibSymbol(const char*,const char*){return 1;}
static uint16 ReadMacInt16(uint32 a){return a==0x100u+dCtlRefNum?uint16(-6):0;}
static uint32 Mac_sysalloc(uint32 n){assert(n==SIZEOF_serdt*2);allocations++;if(alloc_fail)return 0;assert(!allocated);allocated=true;return 0x1000;}
static void Mac_sysfree(uint32 a){assert(a==0x1000 && allocated);frees++;allocated=false;}
static void WriteMacInt16(uint32,uint16){assert(allocated && backend_owned);writes++;}
static void WriteMacInt32(uint32,uint32){assert(allocated && backend_owned);writes++;}
'''

MAIN = r'''
int main(){
 const uint32 dce=0x100u;
 // Allocation refused: the backend must not be left open, including on retry.
 alloc_fail=true;assert(SerialOpen(0,dce)==openErr);assert(allocations==1 && opened==0 && !allocated && !backend_owned && !port.is_open && !writes);
 assert(SerialOpen(0,dce)==openErr);assert(allocations==2 && opened==0 && !allocated && !backend_owned);
 // Backend refused: the block allocated first is released.
 alloc_fail=false;open_fail=true;assert(SerialOpen(0,dce)==openErr);assert(opened==1 && frees==1 && !allocated && !backend_owned && !port.is_open && port.dt_store==0 && !writes);
 assert(SerialOpen(0,dce)==openErr);assert(opened==2 && frees==2 && !allocated && !backend_owned);
 // Success, then the already-open early return does nothing further.
 open_fail=false;assert(SerialOpen(0,dce)==noErr);assert(opened==3 && allocated && backend_owned && port.is_open && port.dt_store==0x1000 && writes>0);
 unsigned prev_alloc=allocations,prev_open=opened,prev_write=writes;
 assert(SerialOpen(0,dce)==noErr);assert(allocations==prev_alloc && opened==prev_open && writes==prev_write);
 puts("SerialOpen: allocation refusal, backend failure, retry, success and already-open controls pass");
}
'''

ALLOCATION = 'if ((the_port->dt_store = Mac_sysalloc(SIZEOF_serdt * 2)) == 0)\n\t\treturn openErr;'
CLEANUP = 'Mac_sysfree(the_port->dt_store);'


CLOSE_PREFIX = r'''
#include <cstdint>
#include <cassert>
#include <cstdio>
#include <cstring>
using uint8=uint8_t;using uint16=uint16_t;using uint32=uint32_t;using int16=int16_t;
#define D(x)
enum {noErr=0,closErr=-24,notOpenErr=-28,paramErr=-50,dCtlRefNum=24,ioResult=16,qLink=0,qHead=2,qTail=6,serdtActive=44,
      VMGB_ACCESS_READ=1,VMGB_ACCESS_WRITE=2,VMGB_ACCESS_READWRITE=3};
#define NS_HLE_SITE(x) 0
static bool hle_guest_fields_ok_access(int,uint32,uint32,int){return true;}
static uint8 ram[0x4000];
static unsigned closed,frees,events,close_order,free_order;
static bool allocated,backend_owned,worker_touched_freed,interrupt_saw_freed;
static int16 close_result=noErr;
struct SERDPort{
 bool is_open=false,read_pending=false,write_pending=false,read_done=false,write_done=false;
 uint8 cum_errors=0;uint32 dt_store=0,input_dt=0,output_dt=0;
 int16 close(){
  // Model an in-flight worker writing input_dt/output_dt until close() joins it.
  if(!allocated) worker_touched_freed=true;
  closed++;close_order=++events;backend_owned=false;return close_result;
 }
};
static SERDPort port,*the_serd_port[2]={&port,&port};
static uint16 ReadMacInt16(uint32 a){if(a==0x100u+dCtlRefNum)return uint16(-6);return (uint16(ram[a])<<8)|ram[a+1];}
static uint32 ReadMacInt32(uint32 a){return (uint32(ram[a])<<24)|(uint32(ram[a+1])<<16)|(uint32(ram[a+2])<<8)|ram[a+3];}
static void WriteMacInt16(uint32 a,uint16 v){ram[a]=v>>8;ram[a+1]=v&0xff;}
static void WriteMacInt32(uint32 a,uint32 v){ram[a]=v>>24;ram[a+1]=(v>>16)&0xff;ram[a+2]=(v>>8)&0xff;ram[a+3]=v&0xff;}
static void Mac_sysfree(uint32 a){
 // SerialInterrupt checks is_open; freeing while is_open would expose freed DT storage.
 if(port.is_open) interrupt_saw_freed=true;
 assert(a==0x1000 && allocated);
 frees++;free_order=++events;allocated=false;
}
'''

CLOSE_MAIN = r'''
static void reset_open(int16 res){
 memset(ram,0,sizeof(ram));
 closed=frees=events=close_order=free_order=0;
 allocated=backend_owned=true;worker_touched_freed=interrupt_saw_freed=false;
 close_result=res;
 port.is_open=true;port.dt_store=0x1000;port.input_dt=0x1000;port.output_dt=0x1030;
}
int main(){
 const uint32 dce=0x100u;
 // Already-closed port: neither close() nor Mac_sysfree() runs.
 port.is_open=false;port.dt_store=0;
 assert(SerialClose(0,dce)==noErr);assert(closed==0 && frees==0);
 // Open port: close() must finish before Mac_sysfree(dt_store), and is_open must clear before free.
 reset_open(noErr);
 assert(SerialClose(0,dce)==noErr);
 assert(closed==1 && frees==1 && !allocated && !backend_owned && !port.is_open);
 assert(!worker_touched_freed && "SerialClose freed dt_store before close() joined workers");
 assert(!interrupt_saw_freed && "SerialClose freed dt_store while is_open was still true");
 assert(close_order < free_order);
 assert(port.dt_store==0 && port.input_dt==0 && port.output_dt==0);
 // Repeated close is a no-op.
 assert(SerialClose(0,dce)==noErr);assert(closed==1 && frees==1);
 // Backend close returning an error still frees dt_store after close() and propagates the error.
 reset_open(closErr);
 assert(SerialClose(0,dce)==closErr);
 assert(closed==1 && frees==1 && !allocated && !port.is_open && !worker_touched_freed && close_order < free_order);
 assert(port.dt_store==0);
 // Open port with dt_store == 0: close() still runs, Mac_sysfree is skipped, and state clears.
 memset(ram,0,sizeof(ram));
 closed=frees=events=close_order=free_order=0;
 allocated=false;backend_owned=true;worker_touched_freed=interrupt_saw_freed=false;
 close_result=noErr;
 port.is_open=true;port.dt_store=0;port.input_dt=0x2000;port.output_dt=0x2030;
 assert(SerialClose(0,dce)==noErr);
 assert(closed==1 && frees==0 && !backend_owned && !port.is_open);
 assert(port.dt_store==0 && port.input_dt==0 && port.output_dt==0);
 puts("SerialClose: close-before-free, is_open ordering, error return, null dt_store, and idempotency pass");
}
'''


DT_LIFETIME_PREFIX = r'''
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
using uint8=uint8_t;using uint16=uint16_t;using uint32=uint32_t;using int16=int16_t;
#define D(x)
enum {
 noErr=0, controlErr=-17, readErr=-19, writErr=-20, openErr=-23, abortErr=-27, notOpenErr=-28, paramErr=-50,
 dCtlRefNum=24, ioTrap=6, ioResult=16, csCode=26, csParam=28, ioActCount=40, kSERDSetPollWrite=0x6a66,
 qLink=0, qType=4, dtQType=7, dtAddr=8, dtParam=12, qHead=2, qTail=6,
 serdtCode=20, serdtResult=36, serdtDCE=40, serdtActive=44, SIZEOF_serdt=48,
 VMGB_ACCESS_READ=1, VMGB_ACCESS_WRITE=2, VMGB_ACCESS_READWRITE=3
};
#define NS_HLE_SITE(x) 0
static uint8 ram[0x8000];
static bool hle_guest_fields_ok_access(int,uint32 a,uint32 n,int){return uint64_t(a)+n<=sizeof(ram);}
static uint16 ReadMacInt16(uint32 a){return (uint16(ram[a])<<8)|ram[a+1];}
static uint32 ReadMacInt32(uint32 a){return (uint32(ram[a])<<24)|(uint32(ram[a+1])<<16)|(uint32(ram[a+2])<<8)|ram[a+3];}
static void WriteMacInt16(uint32 a,uint16 v){ram[a]=v>>8;ram[a+1]=v&0xff;}
static void WriteMacInt32(uint32 a,uint32 v){ram[a]=v>>24;ram[a+1]=(v>>16)&0xff;ram[a+2]=(v>>8)&0xff;ram[a+3]=v&0xff;}
static uint32 FindLibSymbol(const char*,const char*){return 1;}
static uint32 iocic_tvect;
static unsigned iocic_calls;
static uint32 last_iocic_pb;
static int16 last_iocic_res;
static int16 IOCommandIsComplete(uint32 pb, int16 res){
 iocic_calls++; last_iocic_pb=pb; last_iocic_res=res; return res;
}
struct AllocSlot { uint32 addr; uint32 size; bool live; };
static AllocSlot allocs[8];
static unsigned alloc_count, free_count;
static uint32 next_alloc_addr = 0x1000;
static uint32 Mac_sysalloc(uint32 n){
 assert(alloc_count < 8);
 uint32 a = next_alloc_addr;
 next_alloc_addr += 0x100;
 allocs[alloc_count++] = {a, n, true};
 return a;
}
static bool is_live_alloc(uint32 addr){
 for(unsigned i=0;i<alloc_count;i++)
  if(allocs[i].live && addr >= allocs[i].addr && addr < allocs[i].addr + allocs[i].size)
   return true;
 return false;
}
static void Mac_sysfree(uint32 a){
 for(unsigned i=0;i<alloc_count;i++){
  if(allocs[i].addr == a){
   assert(allocs[i].live && "double free of dt_store");
   allocs[i].live = false;
   free_count++;
   return;
  }
 }
 assert(false && "Mac_sysfree called with unknown address");
}
struct SERDPort {
 std::atomic<bool> is_open{false};
 uint8 cum_errors=0;
 std::atomic<bool> read_pending{false}, read_done{false};
 uint32 input_dt=0, read_dce=0;
 int16 read_result=0;
 std::atomic<bool> write_pending{false}, write_done{false};
 uint32 output_dt=0, write_dce=0;
 int16 write_result=0;
 uint32 dt_store=0;
 unsigned prime_in_calls=0, prime_out_calls=0, kill_calls=0, close_calls=0;
 void reset(){
  is_open=false; cum_errors=0;
  read_pending=false; read_done=false; input_dt=0; read_dce=0; read_result=0;
  write_pending=false; write_done=false; output_dt=0; write_dce=0; write_result=0;
  dt_store=0; prime_in_calls=prime_out_calls=kill_calls=close_calls=0;
 }
 int16 open(uint16){return noErr;}
 int16 prime_in(uint32, uint32 dce){
  prime_in_calls++; read_done=false; read_pending=true; read_dce=dce; read_result=noErr; return 1;
 }
 int16 prime_out(uint32, uint32 dce){
  prime_out_calls++; write_done=false; write_pending=true; write_dce=dce; write_result=noErr; return 1;
 }
 int16 control(uint32, uint32, uint16 code){
  if(code == 1){
   kill_calls++;
   read_pending=false; read_done=false;
   write_pending=false; write_done=false;
   return noErr;
  }
  return controlErr;
 }
 int16 close(){
  close_calls++;
  read_pending=false; read_done=false;
  write_pending=false; write_done=false;
  return noErr;
 }
 bool take_completed_read(int16 &res, uint32 &dce){
  if(read_pending && read_done){res=read_result; dce=read_dce; read_pending=false; read_done=false; return true;}
  return false;
 }
 bool take_completed_write(int16 &res, uint32 &dce){
  if(write_pending && write_done){res=write_result; dce=write_dce; write_pending=false; write_done=false; return true;}
  return false;
 }
};
static SERDPort port0, port1, *the_serd_port[2]={&port0, &port1};
static std::function<void(int16, uint32)> jiodone_hook;
static unsigned jiodone_calls;
static int16 last_jiodone_res;
static uint32 last_jiodone_dce;

// Faithful 68k interpreter for the exact stub instructions emitted by SerialOpen.
// Asserts every instruction fetch and parameter read stays inside a live dt_store
// allocation, and invokes jiodone_hook on tail-jump to JIODone (0x08fc).
static void execute_68k_dt_stub(uint32 pc, uint32 a1){
 uint32 d0 = 0, a0 = 0;
 const uint32 jiodone_vec = ReadMacInt32(0x08fc);
 for(int steps = 0; steps < 16; steps++){
  assert(is_live_alloc(pc) && "68k DT stub executed freed dt_store memory");
  uint16 op = ReadMacInt16(pc);
  pc += 2;
  if(op == 0x2019){ // move.l (a1)+, d0
   assert(is_live_alloc(a1));
   d0 = ReadMacInt32(a1); a1 += 4;
  } else if(op == 0x2059){ // movea.l (a1)+, a0
   assert(is_live_alloc(a1));
   a0 = ReadMacInt32(a1); a1 += 4;
  } else if(op == 0x4251){ // clr.w (a1)
   assert(is_live_alloc(a1));
   WriteMacInt16(a1, 0);
  } else if(op == 0x2248){ // movea.l a0, a1
   a1 = a0;
  } else if(op == 0x2251){ // legacy movea.l (a1), a1
   assert(is_live_alloc(a1));
   a1 = ReadMacInt32(a1);
  } else if(op == 0x2078){ // movea.l xxx.w, a0
   uint16 addr = ReadMacInt16(pc); pc += 2;
   a0 = ReadMacInt32(addr);
  } else if(op == 0x4ed0){ // jmp (a0)
   assert(a0 == jiodone_vec);
   jiodone_calls++;
   last_jiodone_res = int16(d0 & 0xffff);
   last_jiodone_dce = a1;
   if(jiodone_hook) jiodone_hook(last_jiodone_res, last_jiodone_dce);
   return;
  } else {
   fprintf(stderr, "unexpected 68k opcode 0x%04x\n", op);
   assert(false);
  }
 }
 assert(false && "68k DT stub did not jump to JIODone");
}

// Model Mac OS Deferred Task Manager dequeue: remove head of 0xd92 and return its
// (dtAddr, dtParam) BEFORE calling dtAddr.
static bool dtm_dequeue(uint32 &out_addr, uint32 &out_param){
 uint32 head = ReadMacInt32(0xd92 + qHead);
 if(head == 0) return false;
 uint32 next = ReadMacInt32(head + qLink);
 WriteMacInt32(0xd92 + qHead, next);
 if(next == 0) WriteMacInt32(0xd92 + qTail, 0);
 WriteMacInt32(head + qLink, 0);
 assert(is_live_alloc(head) && "DTQueue held a dangling freed DT pointer");
 out_addr = ReadMacInt32(head + dtAddr);
 out_param = ReadMacInt32(head + dtParam);
 return true;
}
'''

DT_LIFETIME_MAIN = r'''
static void reset_env(){
 memset(ram, 0, sizeof(ram));
 alloc_count = free_count = 0; next_alloc_addr = 0x1000;
 iocic_calls = 0; jiodone_calls = 0; jiodone_hook = nullptr;
 WriteMacInt32(0x08fc, 0x50008888); // JIODone vector
 port0.reset(); port1.reset();
}

int main(){
 const uint32 dce_a_in = 0x3000, dce_a_out = 0x3040, dce_b_in = 0x3080, dce_b_out = 0x30c0;
 const uint32 pb1 = 0x3200, pb2 = 0x3240, pb_kill = 0x3280;

 // 1. Queued-DT reuse guard (prevents 0xd92 self-link) + dequeue-to-stub-read guard.
 reset_env();
 WriteMacInt16(dce_a_in + dCtlRefNum, uint16(-6));
 WriteMacInt16(dce_a_out + dCtlRefNum, uint16(-7));
 assert(SerialOpen(0, dce_a_out) == noErr);
 assert(SerialPrimeIn(pb1, dce_a_in) == 0);
 port0.read_result = noErr; port0.read_done = true;
 SerialInterrupt();
 assert(ReadMacInt32(0xd92 + qHead) == port0.input_dt);
 assert(ReadMacInt32(0xd92 + qTail) == port0.input_dt);
 assert(ReadMacInt32(port0.input_dt + qLink) == 0);
 // While input_dt is still queued in 0xd92, a second PrimeIn MUST be rejected.
 unsigned prev_primes = port0.prime_in_calls;
 assert(SerialPrimeIn(pb2, dce_a_in) == readErr);
 assert(port0.prime_in_calls == prev_primes);
 assert(iocic_calls == 1 && last_iocic_pb == pb2 && last_iocic_res == readErr);
 assert(ReadMacInt32(port0.input_dt + qLink) == 0 && "DTQueue self-linked");

 // Dequeue from 0xd92 (simulating DTM loading dtAddr/dtParam before entering stub).
 uint32 dt_code = 0, dt_param = 0;
 assert(dtm_dequeue(dt_code, dt_param));
 assert(ReadMacInt32(0xd92 + qHead) == 0 && ReadMacInt32(0xd92 + qTail) == 0);
 // Even after dequeue, BEFORE stub executes clr.w (a1), PrimeIn MUST STILL reject!
 assert(SerialPrimeIn(pb2, dce_a_in) == readErr);
 assert(port0.prime_in_calls == prev_primes);

 // 2. JIODone callback reentry: stub clears serdtActive before jmp (a0), so
 //    ioCompletion reentering SerialPrimeIn(pb2, dce_a_in) MUST succeed!
 bool reentered_ok = false;
 jiodone_hook = [&](int16 res, uint32 dce){
  assert(res == noErr && dce == dce_a_in);
  assert(SerialPrimeIn(pb2, dce_a_in) == 0);
  reentered_ok = true;
 };
 execute_68k_dt_stub(dt_code, dt_param);
 assert(jiodone_calls == 1 && reentered_ok);
 // Complete the reentered request with readErr and deliver it through the same DT slot.
 jiodone_hook = nullptr;
 port0.read_result = readErr; port0.read_done = true;
 SerialInterrupt();
 assert(dtm_dequeue(dt_code, dt_param));
 execute_68k_dt_stub(dt_code, dt_param);
 assert(jiodone_calls == 2 && last_jiodone_res == readErr && last_jiodone_dce == dce_a_in);

 // 3. Symmetric output reuse guard + JIODone reentrant SerialPrimeOut + reentrant SerialClose.
 assert(SerialPrimeOut(pb1, dce_a_out) == 0);
 port0.write_result = noErr; port0.write_done = true;
 SerialInterrupt();
 assert(SerialPrimeOut(pb2, dce_a_out) == writErr);
 assert(dtm_dequeue(dt_code, dt_param));
 assert(SerialPrimeOut(pb2, dce_a_out) == writErr);
 bool close_reentered = false;
 jiodone_hook = [&](int16 res, uint32 dce){
  assert(res == noErr && dce == dce_a_out);
  assert(SerialClose(0, dce_a_out) == noErr);
  close_reentered = true;
 };
 execute_68k_dt_stub(dt_code, dt_param);
 assert(close_reentered && !port0.is_open && free_count == 1);

 // 4. SerialClose while DT is queued in 0xd92 (middle of [otherA, port0.input_dt, otherB]):
 //    must unlink port0.input_dt cleanly, leave otherA->otherB intact, and free dt_store.
 reset_env();
 WriteMacInt16(dce_a_in + dCtlRefNum, uint16(-6));
 WriteMacInt16(dce_a_out + dCtlRefNum, uint16(-7));
 assert(SerialOpen(0, dce_a_out) == noErr);
 const uint32 other_a = 0x4000, other_b = 0x4040;
 Enqueue(other_a, 0xd92);
 assert(SerialPrimeIn(pb1, dce_a_in) == 0);
 port0.read_done = true; SerialInterrupt();
 Enqueue(other_b, 0xd92);
 assert(ReadMacInt32(0xd92 + qHead) == other_a);
 assert(ReadMacInt32(other_a + qLink) == port0.input_dt);
 assert(ReadMacInt32(port0.input_dt + qLink) == other_b);
 assert(ReadMacInt32(0xd92 + qTail) == other_b);
 assert(SerialClose(0, dce_a_out) == noErr);
 assert(free_count == 1 && !port0.is_open);
 assert(ReadMacInt32(0xd92 + qHead) == other_a);
 assert(ReadMacInt32(other_a + qLink) == other_b);
 assert(ReadMacInt32(other_b + qLink) == 0);
 assert(ReadMacInt32(0xd92 + qTail) == other_b);

 // 5. SerialClose while DT was already dequeued from 0xd92 and stub has not yet cleared
 //    serdtActive: must NOT free dt_store while stub is mid-flight (prevents UAF).
 reset_env();
 WriteMacInt16(dce_a_in + dCtlRefNum, uint16(-6));
 WriteMacInt16(dce_a_out + dCtlRefNum, uint16(-7));
 assert(SerialOpen(0, dce_a_out) == noErr);
 assert(SerialPrimeIn(pb1, dce_a_in) == 0);
 port0.read_done = true; SerialInterrupt();
 assert(dtm_dequeue(dt_code, dt_param));
 assert(SerialClose(0, dce_a_out) == noErr);
 assert(free_count == 0 && "SerialClose freed dt_store while dequeued stub was still active");
 // Live stub can still finish without UAF.
 execute_68k_dt_stub(dt_code, dt_param);
 assert(jiodone_calls == 1 && last_jiodone_res == noErr && last_jiodone_dce == dce_a_in);

 // 6. SerialControl(KillIO) is scoped by direction (.AIn vs .AOut) and port:
 //    KillIO on .AIn unlinks only Port 0's input_dt while leaving Port 0's
 //    output_dt (.AOut) and Port 1's input_dt (.BIn) queued and deliverable,
 //    does not call IOCommandIsComplete, and allows immediate PrimeIn.
 //    Conversely, KillIO on .AOut unlinks only output_dt and leaves .AIn intact.
 reset_env();
 WriteMacInt16(dce_a_in + dCtlRefNum, uint16(-6));
 WriteMacInt16(dce_a_out + dCtlRefNum, uint16(-7));
 WriteMacInt16(dce_b_in + dCtlRefNum, uint16(-8));
 WriteMacInt16(dce_b_out + dCtlRefNum, uint16(-9));
 assert(SerialOpen(0, dce_a_out) == noErr);
 assert(SerialOpen(0, dce_b_out) == noErr);
 assert(SerialPrimeIn(pb1, dce_a_in) == 0);
 assert(SerialPrimeOut(pb2, dce_a_out) == 0);
 assert(SerialPrimeIn(pb2, dce_b_in) == 0);
 port0.read_done = true; port0.write_done = true; port1.read_done = true;
 SerialInterrupt();
 assert(ReadMacInt32(0xd92 + qHead) == port0.input_dt);
 assert(ReadMacInt32(port0.input_dt + qLink) == port0.output_dt);
 assert(ReadMacInt32(port0.output_dt + qLink) == port1.input_dt);
 assert(ReadMacInt32(0xd92 + qTail) == port1.input_dt);
 WriteMacInt16(pb_kill + csCode, 1);
 unsigned prev_iocic = iocic_calls;
 assert(SerialControl(pb_kill, dce_a_in) == noErr);
 assert(iocic_calls == prev_iocic && "KillIO must not call IOCommandIsComplete");
 assert(port0.kill_calls == 1 && port1.kill_calls == 0);
 // Port 0 input_dt unlinked & inactive; Port 0 output_dt and Port 1 input_dt remain queued.
 assert(ReadMacInt32(0xd92 + qHead) == port0.output_dt);
 assert(ReadMacInt32(port0.output_dt + qLink) == port1.input_dt);
 assert(ReadMacInt32(0xd92 + qTail) == port1.input_dt);
 assert(ReadMacInt16(port0.input_dt + serdtActive) == 0);
 assert(ReadMacInt16(port0.output_dt + serdtActive) == 1);
 assert(SerialPrimeIn(pb1, dce_a_in) == 0);
 assert(dtm_dequeue(dt_code, dt_param));
 execute_68k_dt_stub(dt_code, dt_param);
 assert(jiodone_calls == 1 && last_jiodone_dce == dce_a_out);
 assert(dtm_dequeue(dt_code, dt_param));
 execute_68k_dt_stub(dt_code, dt_param);
 assert(jiodone_calls == 2 && last_jiodone_dce == dce_b_in);

 // Reverse direction: KillIO on .AOut unlinks only output_dt and leaves .AIn queued.
 port0.read_done = true;
 assert(SerialPrimeOut(pb2, dce_a_out) == 0);
 port0.write_done = true;
 SerialInterrupt();
 assert(ReadMacInt32(0xd92 + qHead) == port0.input_dt);
 assert(ReadMacInt32(port0.input_dt + qLink) == port0.output_dt);
 assert(SerialControl(pb_kill, dce_a_out) == noErr);
 assert(ReadMacInt32(0xd92 + qHead) == port0.input_dt);
 assert(ReadMacInt32(0xd92 + qTail) == port0.input_dt);
 assert(ReadMacInt16(port0.output_dt + serdtActive) == 0);
 assert(ReadMacInt16(port0.input_dt + serdtActive) == 1);
 assert(dtm_dequeue(dt_code, dt_param));
 execute_68k_dt_stub(dt_code, dt_param);
 assert(jiodone_calls == 3 && last_jiodone_dce == dce_a_in);

 puts("DT lifetime, KillIO unlink, port/direction isolation, and JIODone reentry pass");
}
'''


class SerialOpenAllocationTest(unittest.TestCase):
    def run_variant(self, prefix, body, main, td, name='open', extra=()):
        src, exe = Path(td) / (name + '.cpp'), Path(td) / name
        src.write_text(prefix + body + main)
        built = subprocess.run(['clang++', '-std=c++17', *extra, str(src), '-o', str(exe)],
                               capture_output=True, text=True, timeout=120)
        self.assertEqual(built.returncode, 0, built.stderr)
        return subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)

    def test_actual_serial_open_and_mutants(self):
        text = SOURCE.read_text()
        helper = function(text, 'static SERDPort *serd_port_for_dce(')
        actual = function(text, 'int16 SerialOpen(')
        with tempfile.TemporaryDirectory() as td:
            run = self.run_variant(PREFIX + helper, actual, MAIN, td)
            self.assertEqual(run.returncode, 0, 'actual SerialOpen failed:\n' + run.stderr)
            # Controls: each mutant must be caught, so the pass above is not vacuous.
            self.assertIn(ALLOCATION, actual)
            self.assertIn(CLEANUP, actual)
            mutants = {
                'backend opened before the refused allocation':
                    actual.replace(ALLOCATION, 'if ((the_port->dt_store = Mac_sysalloc(SIZEOF_serdt * 2)) == 0) { the_port->open(0); return openErr; }'),
                'block not freed after backend failure':
                    actual.replace(CLEANUP, '(void)0;'),
            }
            for name, body in mutants.items():
                self.assertNotEqual(body, actual, name)
                self.assertNotEqual(self.run_variant(PREFIX + helper, body, MAIN, td).returncode, 0, name)

    def test_actual_serial_close_ordering_and_mutant(self):
        text = SOURCE.read_text()
        helpers = (
            function(text, 'static bool is_dt_active(')
            + function(text, 'static bool dequeue_dt(')
            + function(text, 'static void cancel_queued_dt(')
            + function(text, 'static SERDPort *serd_port_for_dce(')
        )
        actual = function(text, 'int16 SerialClose(')
        with tempfile.TemporaryDirectory() as td:
            run = self.run_variant(CLOSE_PREFIX + helpers, actual, CLOSE_MAIN, td, 'close')
            self.assertEqual(run.returncode, 0, 'actual SerialClose failed:\n' + run.stderr)
            # Control: freeing dt_store before close() must fail the worker-liveness check.
            mutant = actual.replace(
                'int16 res = the_port->close();',
                'Mac_sysfree(the_port->dt_store); the_port->dt_store = 0; int16 res = the_port->close();',
                1,
            )
            self.assertNotEqual(mutant, actual)
            self.assertNotEqual(
                self.run_variant(CLOSE_PREFIX + helpers, mutant, CLOSE_MAIN, td, 'close_mutant').returncode,
                0,
                'free-before-close mutant was not caught',
            )

    def test_dt_queue_lifetime_killio_and_jiodone_reentry(self):
        serial_text = SOURCE.read_text()
        macos_text = MACOS_UTIL.read_text()
        body = (
            function(macos_text, 'void Enqueue(')
            + function(serial_text, 'static bool is_dt_active(')
            + function(serial_text, 'static bool dequeue_dt(')
            + function(serial_text, 'static void cancel_queued_dt(')
            + function(serial_text, 'static void enqueue_dt(')
            + function(serial_text, 'static SERDPort *serd_port_for_dce(')
            + function(serial_text, 'int16 SerialOpen(')
            + function(serial_text, 'int16 SerialPrimeIn(')
            + function(serial_text, 'int16 SerialPrimeOut(')
            + function(serial_text, 'int16 SerialControl(')
            + function(serial_text, 'int16 SerialClose(')
            + function(serial_text, 'void SerialInterrupt(')
        )
        kill_unlink = 'cancel_queued_dt(is_out ? the_port->output_dt : the_port->input_dt);'
        with tempfile.TemporaryDirectory() as td:
            run = self.run_variant(DT_LIFETIME_PREFIX, body, DT_LIFETIME_MAIN, td, 'dt_lifetime')
            self.assertEqual(run.returncode, 0, 'actual DT lifetime/KillIO/reentry failed:\n' + run.stderr)
            mutants = {
                'PrimeIn ignores serdtActive':
                    body.replace('if (the_port->read_pending || is_dt_active(the_port->input_dt))',
                                 'if (the_port->read_pending)'),
                'KillIO skips queued DT unlink':
                    body.replace(kill_unlink, '(void)0;', 1),
                'KillIO unlinks both directions instead of targeted direction':
                    body.replace(kill_unlink,
                                 '{ cancel_queued_dt(the_port->input_dt); cancel_queued_dt(the_port->output_dt); }', 1),
                'SerialClose skips queued DT unlink':
                    body.replace('cancel_queued_dt(the_port->input_dt);', '(void)0;', 1),
                '68k stub omits serdtActive clear before JIODone':
                    body.replace('0x4251', '0x4e71', 1),  # nop instead of clr.w (a1)
            }
            for name, mbody in mutants.items():
                self.assertNotEqual(mbody, body, name)
                res = self.run_variant(DT_LIFETIME_PREFIX, mbody, DT_LIFETIME_MAIN, td, 'dt_mutant')
                self.assertNotEqual(res.returncode, 0, f'mutant not caught: {name}')


if __name__ == '__main__':
    unittest.main()
