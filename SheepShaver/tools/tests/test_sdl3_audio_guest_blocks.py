#!/usr/bin/env python3
"""Execute SDL3 production producers/consumer with resolver and SDL seams.

The seam establishes CPU-thread custody and byte ownership, not live guest MMU,
PP permission, sound output, or lifecycle acceptance. Mutants exercise the
actual guard and handoff bodies rather than an independent implementation.
"""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
INC = ROOT / "SheepShaver/src/include"
SOURCE = ROOT / "SheepShaver/src/SDL/audio_sdl3.cpp"


def function(source, signature):
    start = source.index(signature)
    brace = source.index("{", start)
    end, depth = brace + 1, 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


def bodies(source):
    names = ["static bool audio_guest_extent_ok(", "static uint8 *audio_guest_span(",
             "static bool audio_guest_fields_ok(", "static bool audio_copy_guest_samples(",
             "struct SDL3InterruptBlock",
             "static void wake_interrupt_thread()",
             "void audio_enter_stream()",
             "static SDL3InterruptBlock take_interrupt_audio_block(",
             "static int native_stream_max_queue_bytes(",
             "bool audio_enqueue_native_buffer(", "static int time_to_stream_bytes(",
             "static SDL3InterruptBlock prepare_interrupt_audio_block(",
             "static int interrupt_thread_func(void *data)\n{", "void AudioInterrupt(",
             "static void stop_threads() {"]
    pieces = []
    for name in names:
        pieces.append(function(source, name) + (";" if name.startswith("struct") else ""))
        if name.startswith("struct"):
            pieces.append("static std::mutex interrupt_block_mutex;\n"
                          "static SDL3InterruptBlock pending_interrupt_block;\n"
                          "static std::mutex interrupt_wake_mutex;\n"
                          "static std::condition_variable interrupt_wake_cv;")
    return "\n".join(pieces)


PRELUDE = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <climits>
#include <vector>
#include <mutex>
#include <condition_variable>
#include <utility>
#include <atomic>
#include <thread>
#include <chrono>
#include "hle_guest_span.h"
#include "vm_guest_buffer.h"
#include "vm_guest_buffer_policy.h"
/* ACTUAL_AUDIO_LAYOUT */
using uint8=uint8_t; using uint16=uint16_t; using uint32=uint32_t; using uint64=uint64_t;
#define FOURCC(a,b,c,d) ((uint32(a)<<24)|(uint32(b)<<16)|(uint32(c)<<8)|uint32(d))
#define D(x) do {} while(0)
#define MONITOR_INTERRUPT_STREAM 0
#define INTERRUPT_STREAM_QUEUE_TARGET_MS 5
#define INTERRUPT_RETRY_MS 5
#define NATIVE_STREAM_MAX_QUEUE_MS 45
#define NATIVE_STREAM_IDLE_DRAIN_MS 100
static std::atomic<unsigned> checks{0};
#define CHECK(x) do {++checks;if(!(x)){fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#x);exit(2);}}while(0)
using SDL_AudioFormat=int;
enum {SDL_AUDIO_U8=1,SDL_AUDIO_S16BE=2,INTFLAG_AUDIO=1};
#define SDL_AUDIO_BYTESIZE(fmt) ((fmt)==SDL_AUDIO_U8?1:2)
struct SDL_AudioSpec {SDL_AudioFormat format;int channels;int freq;};
struct SDL_AudioStream {};
struct SDL_Thread {};
static SDL_Thread *startup_thread=nullptr,*interrupt_thread=nullptr;
static bool exit_startup=false;
static SDL_AudioStream stream, native_stream_obj;
static SDL_AudioStream *native_stream=&native_stream_obj,*interrupt_stream=&stream;
static void *audio_irq_done_sem=nullptr;
static SDL_AudioSpec audio_spec={SDL_AUDIO_S16BE,2,44100};
static struct {uint32 sample_rate;int sample_size,channels,num_sources;uint32 mixer;} AudioStatus={22050u<<16,16,1,1,1};
static std::atomic<bool> main_mute{false};
static bool speaker_mute=false,g_paged_mmu_active=false;
static thread_local bool cpu=true;
static uint32 RAMBase=0x1000,RAMSize=0x2000,ROMBase=0x50000000;
#define ROM_AREA_SIZE 0x100u
uint32 ns_sheepmem_data_base=0x60000000,ns_sheepmem_data_size=0x100;
static uint8 ram[0x2000],rom[0x100],sheep[0x100];
static uint8 legacy_flat[0x100];
static uint32 audio_data=0x1100,descriptor=0x1400;
static unsigned resolves,reads,refused,copies,signals,clears;
static int queued;
static uint32 denied=0xffffffffu;
static std::vector<uint8> submitted;
static std::atomic<bool> interrupt_thread_quit{false};
static std::mutex native_queue_mutex;
static std::condition_variable native_queue_cv;
static std::atomic<bool> native_stream_stopped{false};
static std::atomic<uint64> native_stream_epoch{0};
static std::atomic<uint64> native_drain_seq{0};
static std::atomic<uint64> audio_census_irq_requested{0},audio_census_irq_acked{0},audio_census_irq_serviced{0},audio_census_no_source_loops{0};
static uint64 audio_native_calls,audio_native_accepted,audio_native_reject_boundary,audio_native_reject_format,audio_native_reject_descriptor,audio_native_reject_stream_format,audio_native_reject_put,audio_native_reject_full;
static uint32 audio_native_last_sound_data,audio_native_last_format,audio_native_last_frames,audio_native_last_buffer,audio_native_last_rate;
static uint16 audio_native_last_channels;
static uint8 *storage(uint32 a,uint32 n) {
 if(!n || uint64(a)+n>0x100000000ULL || (a<=denied && uint64(a)+n>denied))return nullptr;
 if(vmgb_span_inside(RAMBase,RAMSize,a,n))return ram+a-RAMBase;
 if(vmgb_span_inside(ROMBase,ROM_AREA_SIZE,a,n))return rom+a-ROMBase;
 if(vmgb_span_inside(ns_sheepmem_data_base,ns_sheepmem_data_size,a,n))return sheep+a-ns_sheepmem_data_base;
 // Explicit translation seam; a real MMU/alias claim remains UNMEASURED.
 if(g_paged_mmu_active && a>=0x9000 && uint64(a)+n<=0x9100)return ram+0x800+a-0x9000;
 // Discontiguous page pair: [0x9ff0..0xa000) -> ram+0x900, [0xa000..0xa010) -> ram+0x200.
 if(g_paged_mmu_active && a>=0x9ff0 && uint64(a)+n<=0xa000)return ram+0x900+a-0x9ff0;
 if(g_paged_mmu_active && a>=0xa000 && uint64(a)+n<=0xa010)return ram+0x200+a-0xa000;
 return nullptr;
}
extern "C" uint8_t *vm_guest_buffer_host_access_ex(uint32 a,uint32 n,int access,int*,uint32*,int*) {
 CHECK(cpu);CHECK(access==VMGB_ACCESS_READ);
 uint8 *p=storage(a,n);
 if(!p && !g_paged_mmu_active && a>=0x9000 && uint64(a)+n<=0x9100)p=legacy_flat+a-0x9000;
 return p;
}
extern "C" uint8_t *ns_hle_guest_span_access(int,uint32 a,uint32 n,int access) {
 CHECK(cpu);++resolves;CHECK(access==VMGB_ACCESS_READ || access==VMGB_ACCESS_READWRITE);
 uint8 *p=storage(a,n);
 // The general no-MMU helper admits flat addresses outside its declarations.
 // Keep this controlled byte backing safe while proving audio rejects that route.
 if(!p && !g_paged_mmu_active && a>=0x9000 && uint64(a)+n<=0x9100)p=legacy_flat+a-0x9000;
 if(access==VMGB_ACCESS_READWRITE && a>=ROMBase)p=nullptr;
 if(!p)++refused;return p;
}
extern "C" int ns_hle_guest_fields_ok_access(int,uint32 a,uint32 n,int access) {
 CHECK(cpu);++resolves;CHECK(access==VMGB_ACCESS_READ);
 for(uint32 i=0;i<n;i++){
  uint8 *p=storage(a+i,1);
  if(!p && !g_paged_mmu_active && (a+i)>=0x9000 && (a+i)<0x9100)p=legacy_flat+(a+i)-0x9000;
  if(!p){++refused;return 0;}
 }
 return 1;
}
extern "C" void ns_hle_guest_span_count(int,uint32,int ok,int){CHECK(cpu);CHECK(!ok);++refused;}
static uint8 ReadMacInt8(uint32 a){CHECK(cpu);++reads;uint8 *p=storage(a,1);CHECK(p);return *p;}
static uint16 ReadMacInt16(uint32 a){return uint16(ReadMacInt8(a))<<8|ReadMacInt8(a+1);}
static uint32 ReadMacInt32(uint32 a){return uint32(ReadMacInt16(a))<<16|ReadMacInt16(a+2);}
static void Mac2Host_memcpy(void *d,uint32 a,int n){CHECK(cpu);uint8 *p=(uint8*)d;for(int i=0;i<n;i++)p[i]=ReadMacInt8(a+i);}
static void WriteMacInt32(uint32 a,uint32 v){CHECK(cpu);uint8 *p=storage(a,4);CHECK(p);p[0]=v>>24;p[1]=v>>16;p[2]=v>>8;p[3]=v;}
static void put16(uint32 a,uint16 v){uint8 *p=storage(a,2);CHECK(p);p[0]=v>>8;p[1]=v;}
static void desc(uint32 a,uint32 buffer,uint32 frames=4,uint32 format=FOURCC('t','w','o','s')) {
 WriteMacInt32(a+scd_format,format);put16(a+scd_numChannels,1);
 WriteMacInt32(a+scd_sampleCount,frames);WriteMacInt32(a+scd_sampleRate,22050u<<16);WriteMacInt32(a+scd_buffer,buffer);
}
static void audio_buf_region_count(uint32,uint32){CHECK(cpu);++copies;}
static uint8 SDL_GetSilenceValueForFormat(SDL_AudioFormat f){return f==SDL_AUDIO_U8?0x80:0;}
static bool SDL_ConvertAudioSamples(const SDL_AudioSpec*,const uint8 *p,int n,const SDL_AudioSpec*,uint8 **out,int *size){*out=(uint8*)malloc(n);memcpy(*out,p,n);*size=n;return true;}
static void SDL_free(void*p){free(p);}
static bool SDL_PutAudioStreamData(SDL_AudioStream*s,const void*p,int n){submitted.assign((const uint8*)p,(const uint8*)p+n);if(s!=&native_stream_obj)queued=100000;return true;}
static bool SDL_SetAudioStreamFormat(SDL_AudioStream*,const SDL_AudioSpec*,const SDL_AudioSpec*){return true;}
static int SDL_GetAudioStreamQueued(SDL_AudioStream*s){return s==&native_stream_obj?0:queued;}
static bool SDL_ClearAudioStream(SDL_AudioStream*){++clears;queued=0;return true;}
static void SDL_Delay(int){interrupt_thread_quit.store(true);}
static void SDL_SignalSemaphore(void*){CHECK(cpu);++signals;}
static void SDL_WaitThread(SDL_Thread*,int*){CHECK(cpu);}
static void SDL_DestroyAudioStream(SDL_AudioStream*){CHECK(cpu);}
static void SDL_WaitSemaphore(void*){CHECK(!cpu);memset(ram+0x600,0xee,8);}
struct M68kRegisters {uint32 a[8],d[8];};
static void Execute68k(uint32,M68kRegisters*){CHECK(cpu);WriteMacInt32(audio_data+adatStreamInfo,descriptor);}
static void SetInterruptFlag(int){CHECK(!cpu);}
void AudioInterrupt();
static void TriggerInterrupt(){CHECK(!cpu);cpu=true;AudioInterrupt();cpu=false;}
'''

MAIN = r'''
int main(){
 for(unsigned i=0;i<8;i++){ram[0x600+i]=i+1;rom[0xf8+i]=i+11;}
 desc(descriptor,0x1600);CHECK(audio_enqueue_native_buffer(descriptor));CHECK(submitted==std::vector<uint8>({1,2,3,4,5,6,7,8}));
 desc(descriptor,ROMBase+0xf8);CHECK(audio_enqueue_native_buffer(descriptor));CHECK(submitted==std::vector<uint8>({11,12,13,14,15,16,17,18}));
 unsigned before=reads;CHECK(!audio_enqueue_native_buffer(RAMBase+RAMSize-8));CHECK(reads==before);
 CHECK(!audio_enqueue_native_buffer(0xfffffff8));CHECK(reads==before);
 for(uint32 bad:{RAMBase+RAMSize-7,ROMBase+0xf9,0xfffffffcu,0x9000u}){
  desc(descriptor,bad);before=copies;CHECK(!audio_enqueue_native_buffer(descriptor));CHECK(copies==before);
 }
 desc(descriptor,0x1600,0x80000000u);before=copies;CHECK(!audio_enqueue_native_buffer(descriptor));CHECK(copies==before);
 g_paged_mmu_active=true;desc(descriptor,0x9000);memset(ram+0x800,0x31,8);CHECK(audio_enqueue_native_buffer(descriptor));CHECK(submitted==std::vector<uint8>(8,0x31));
 // Discontiguous multi-page VM-on buffer: 4 bytes at 0x9ffc (ram+0x90c) + 4 bytes at 0xa000 (ram+0x200).
 for(unsigned i=0;i<4;i++){ram[0x90c+i]=0x40+i;ram[0x200+i]=0x50+i;}
 desc(descriptor,0x9ffc);CHECK(audio_enqueue_native_buffer(descriptor));
 CHECK(submitted==std::vector<uint8>({0x40,0x41,0x42,0x43,0x50,0x51,0x52,0x53}));
 WriteMacInt32(audio_data+adatStreamInfo,descriptor);
 {auto dblock=prepare_interrupt_audio_block();CHECK(dblock.valid&&dblock.bytes==std::vector<uint8>({0x40,0x41,0x42,0x43,0x50,0x51,0x52,0x53}));}
 g_paged_mmu_active=false;
 for(uint32 buffer:{0x1600u,ROMBase+0xf8}){
  desc(descriptor,buffer);WriteMacInt32(audio_data+adatStreamInfo,descriptor);
  auto block=prepare_interrupt_audio_block();CHECK(block.valid&&block.bytes.size()==8);
  CHECK(block.bytes[0]==(buffer==0x1600?1:11));
 }
 desc(descriptor,ROMBase+0xf9);before=copies;CHECK(!prepare_interrupt_audio_block().valid);CHECK(copies==before);
 desc(descriptor,0x1600,0);auto empty=prepare_interrupt_audio_block();CHECK(!empty.valid&&!empty.clear_stream);
 desc(descriptor,0x1600,0x80000000u);auto overflow=prepare_interrupt_audio_block();CHECK(!overflow.valid&&overflow.clear_stream);
 desc(descriptor,0xfffffffcu);main_mute=true;auto muted=prepare_interrupt_audio_block();CHECK(muted.valid&&muted.bytes==std::vector<uint8>(8,0));main_mute=false;
 desc(descriptor,0xfffffffcu,4,FOURCC('b','a','d','!'));auto silence=prepare_interrupt_audio_block();CHECK(silence.valid&&silence.bytes==std::vector<uint8>(4,0x80));
 desc(descriptor,0x1600);denied=descriptor+scd_buffer;CHECK(!prepare_interrupt_audio_block().valid);denied=0xffffffffu;
 const uint32 saved_data=audio_data;audio_data=0xfffffffcu;before=reads;AudioInterrupt();CHECK(reads==before);CHECK(!take_interrupt_audio_block().valid);audio_data=saved_data;
 // The actual consumer never resolves/dereferences guest pointers. The fake
 // wait overwrites guest PCM after the CPU's acknowledgement; owned bytes win.
 desc(descriptor,0x1600);cpu=false;queued=0;interrupt_thread_quit=false;interrupt_thread_func(nullptr);cpu=true;
 CHECK(submitted==std::vector<uint8>({1,2,3,4,5,6,7,8}));CHECK(signals==2);
 CHECK(audio_census_irq_requested==1&&audio_census_irq_acked==1&&copies>0&&refused>0);
 CHECK(!take_interrupt_audio_block().valid);
 // Exercise actual CPU publication and actual take on separate host threads.
 // Coalescing may drop blocks; every consumed block must be wholly owned.
 std::atomic<bool> producer_done{false};std::atomic<unsigned> consumed{0};
 // Bounded wait (#2624): the consumer outlives the producer until it has consumed once, or 10 s.
 // Why: under host load the producer can finish before the consumer is ever scheduled.
 const auto consumer_deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
 std::thread consumer([&]{cpu=false;do{auto b=take_interrupt_audio_block();if(b.valid){CHECK(b.bytes.size()==8);for(auto v:b.bytes)CHECK(v==b.bytes[0]);++consumed;}std::this_thread::yield();}while(!(producer_done.load()&&consumed>0)&&std::chrono::steady_clock::now()<consumer_deadline);});
 std::thread producer([&]{cpu=true;desc(descriptor,0x1600);for(unsigned i=0;i<200;i++){memset(ram+0x600,i&255,8);AudioInterrupt();std::this_thread::yield();}producer_done=true;});
 producer.join();consumer.join();CHECK(consumed>0);
 AudioInterrupt();stop_threads();CHECK(!take_interrupt_audio_block().valid);
 // Idle sleep/wake contract: with num_sources == 0, interrupt_thread_func sleeps
 // on the condvar (zero 200 Hz polling), wakes immediately on audio_enter_stream(),
 // and wakes cleanly on stop_threads() without deadlock.
 {
  AudioStatus.num_sources = 0;
  audio_census_no_source_loops.store(0);
  interrupt_thread_quit.store(false);
  queued = 0;
  submitted.clear();
  desc(descriptor, 0x1600);
  for (unsigned i = 0; i < 8; i++) ram[0x600 + i] = i + 1;
  std::thread idle_t([&]{ cpu = false; interrupt_thread_func(nullptr); });
  std::this_thread::sleep_for(std::chrono::milliseconds(40));
  CHECK(audio_census_no_source_loops.load() == 1);
  // Adding a source wakes the sleeping thread immediately and delivers audio.
  __atomic_store_n(&AudioStatus.num_sources, 1, __ATOMIC_RELEASE);
  audio_enter_stream();
  idle_t.join();
  CHECK(submitted == std::vector<uint8>({1,2,3,4,5,6,7,8}));
 }
 {
  // Shutdown while idle (num_sources == 0) must wake and exit cleanly.
  AudioStatus.num_sources = 0;
  audio_census_no_source_loops.store(0);
  interrupt_thread_quit.store(false);
  std::thread quit_t([&]{ cpu = false; interrupt_thread_func(nullptr); });
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  CHECK(audio_census_no_source_loops.load() == 1);
  stop_threads();
  quit_t.join();
 }
 printf("SDL3-AUDIO checks=%u PASS resolver=SEAM guest_MMU/PP/sound/lifecycle=UNMEASURED\n",checks.load());
}
'''


def execute(source):
    with tempfile.TemporaryDirectory(prefix="sdl3-audio-blocks-") as directory:
        path = Path(directory)
        definitions = (ROOT / "SheepShaver/src/include/audio_defs.h").read_text()
        audio = (ROOT / "SheepShaver/src/include/audio.h").read_text()
        layout = function(definitions, "enum {\t// SoundComponentData struct") + ";\n"
        start = audio.rfind("enum {", 0, audio.index("adatStreamInfo"))
        layout += function(audio[start:], "enum {") + ";\n"
        (path / "test.cpp").write_text(PRELUDE.replace("/* ACTUAL_AUDIO_LAYOUT */", layout)
                                       + bodies(source) + MAIN)
        build = subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-pthread",
                                "-I", str(INC), "-I", str(ROOT / "SheepShaver/src/include"),
                                str(path / "test.cpp"), "-o", str(path / "test")],
                               capture_output=True, text=True, timeout=120)
        if build.returncode:
            raise AssertionError(build.stderr)
        return subprocess.run([str(path / "test")], capture_output=True, text=True, timeout=30)


class SDL3GuestBlocks(unittest.TestCase):
    def test_production_bodies(self):
        run = execute(SOURCE.read_text())
        self.assertEqual(run.returncode, 0, run.stderr)
        print(run.stdout.strip())

    def test_consumer_has_no_guest_accessor(self):
        source = function(SOURCE.read_text(), "static int interrupt_thread_func(void *data)\n{")
        for forbidden in ("ReadMacInt", "Mac2Host", "audio_guest_span", "audio_guest_fields_ok"):
            self.assertNotIn(forbidden, source)
        self.assertIn("take_interrupt_audio_block()", source)

    def test_claim_breaking_mutations(self):
        original = SOURCE.read_text()
        mutations = [
            ("!g_paged_mmu_active &&", "false &&"),
            ("if (!audio_guest_fields_ok(NS_HLE_SITE_AUDIO_NATIVE_DESCRIPTOR,", "if (false && !audio_guest_fields_ok(NS_HLE_SITE_AUDIO_NATIVE_DESCRIPTOR,"),
            ("pending_interrupt_block = SDL3InterruptBlock{};", ""),
            ("if (!audio_guest_fields_ok(NS_HLE_SITE_AUDIO_INTERRUPT_SAMPLES,\n\t\t                           buffer, size))\n\t\t\treturn block;",
             "if (false && !audio_guest_fields_ok(NS_HLE_SITE_AUDIO_INTERRUPT_SAMPLES,\n\t\t                           buffer, size))\n\t\t\treturn block;"),
            ("copy_samples = known_format && !main_mute.load(std::memory_order_relaxed) && !speaker_mute", "copy_samples = known_format"),
            ("if (!info || !audio_guest_fields_ok", "if (!info || false && !audio_guest_fields_ok"),
            ("block.clear_stream = false;", "block.clear_stream = true;"),
            ("(void)take_interrupt_audio_block();", ""),
        ]
        for before, after in mutations:
            with self.subTest(mutation=before):
                self.assertIn(before, original)
                run = execute(original.replace(before, after, 1))
                self.assertNotEqual(run.returncode, 0, run.stdout + run.stderr)


if __name__ == "__main__":
    unittest.main()
