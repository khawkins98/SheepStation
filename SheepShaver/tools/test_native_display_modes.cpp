#include "native_display_modes.h"
#include "native_window_fit_echo.h"
#include "display_resize_control.h"
#include "display_modes.h"
#include <cassert>
#include <cstdio>
#include <future>
#include <thread>
#include <atomic>
#include <chrono>
// Frozen full-validation ordering from parent 0e30f638a. Keeping this oracle
// independent of the new shared ranking detects changed ties as well as lazy
// validation mistakes; the optimized selector must pick the same actual row.
inline int ReferenceFullPick(const NSNativeDisplayMode *modes, size_t count,
                              int width, int height, uint32_t current_id)
{
 int pick = -1;
 bool fitting = false;
 for (size_t i = 0; i < count; ++i) {
  const auto &m = modes[i];
  if (!NSNativeDisplayModeUsable(m)) continue;
  const bool fits = m.width <= width && m.height <= height;
  const uint64_t area = uint64_t(m.width) * m.height;
  if (pick < 0 || (fits && !fitting)) { pick = int(i); fitting = fits; continue; }
  if (fits != fitting) continue;
  const auto &p = modes[pick];
  const uint64_t prior = uint64_t(p.width) * p.height;
  if ((fits && area > prior) || (!fits && area < prior)) { pick = int(i); continue; }
  if (area != prior) continue;
  // Preserve a current timing at the selected geometry; otherwise prefer
  // the driver's 60-Hz option, avoiding refresh-only changes on every drag.
  if (p.id == current_id) continue;
  const auto delta = [](uint32_t r) { return r > (60u << 16) ? r-(60u<<16) : (60u<<16)-r; };
  if (m.id == current_id || delta(m.refresh) < delta(p.refresh)) pick = int(i);
 }
 return pick;
}
static void test_lazy_picker_parity() {
 uint32_t seed=0x832624;
 const uint32_t widths[]={320,512,640,800,832,1024,1152,1280,1600,1920,2048};
 const uint32_t heights[]={240,384,480,600,624,768,870,960,1080,1200,1440};
 for(unsigned sample=0;sample<128;++sample) {
  NSNativeDisplayMode full[67]={};
  for(unsigned i=0;i<67;++i) {
   seed=seed*1664525u+1013904223u;
   auto &m=full[i];m.id=i+1;m.width=widths[(seed>>8)%11];m.height=heights[(seed>>16)%11];
   m.depth=128+(seed%3);m.refresh=(50+((seed>>4)%8)*10)<<16;
   m.timing_format=0x6465636c;m.flags=1;m.right=m.width;m.bottom=m.height;
   m.pixel_size=m.depth==128?8:m.depth==129?16:32;
   m.pixel_type=m.depth==128?0:16;m.components=m.depth==128?1:3;
   m.component_bits=m.depth==129?5:8;m.row_bytes=m.width*(m.pixel_size/8);
   switch((seed>>24)%16) {
    case 0:m.flags=0;break;case 1:m.flags|=16;break;case 2:m.flags|=32;break;
    case 3:m.video_error=-50;break;case 4:m.timing_error=-50;break;
    case 5:m.row_bytes=1;break;case 6:m.right--;break;case 7:m.pixel_type=7;break;
    case 8:m.refresh=0;break;case 9:m.width=4096;break;case 10:m.depth=127;break;
    default:break;
   }
  }
  for(int width: {400,640,832,1024,1440,2048}) for(int height: {300,480,624,768,1080,1440})
   for(uint32_t current: {0u,6u,23u,67u}) {
    NSNativeDisplayMode pending[67];
    for(unsigned i=0;i<67;++i) {
     pending[i]={};pending[i].id=full[i].id;pending[i].width=full[i].width;
     pending[i].height=full[i].height;pending[i].depth=full[i].depth;pending[i].refresh=full[i].refresh;
    }
    unsigned queries=0;
    int lazy=NSNativeDisplayPickLazy(pending,67,width,height,current,[&](NSNativeDisplayMode &m) {
     ++queries;m=full[m.id-1];
    });
    assert(lazy==ReferenceFullPick(full,67,width,height,current));
    assert(NSNativeDisplayPick(full,67,width,height,current)==lazy);
    assert(queries<=67);
   }
 }
 NSNativeDisplayMode full[67]={}, pending[67]={};
 for(unsigned i=0;i<67;++i) {
  full[i]={i+1,640,480,60u<<16,0x6465636c,1,1,130,2560,32,16,3,8,0,0,480,640,0,0};
  pending[i].id=i+1;pending[i].width=640;pending[i].height=480;pending[i].refresh=60u<<16;pending[i].depth=130;
 }
 unsigned queries=0;
 assert(NSNativeDisplayPickLazy(pending,67,640,480,6,[&](NSNativeDisplayMode &m) {++queries;m=full[m.id-1];})==5);
 assert(queries==1); // Positive work witness: one real detail query versus all 67.
 queries=0;full[5].flags=0;
 assert(NSNativeDisplayPickLazy(pending,67,640,480,6,[&](NSNativeDisplayMode &m) {++queries;m=full[m.id-1];})==0);
 assert(queries==2); // Failed preferred timing must try the next valid row.
 assert(NSNativeDisplayPickLazy(pending,67,640,480,6,[&](NSNativeDisplayMode &m) {
  m=full[m.id-1];m.width=832;
 })==-1); // Details cannot silently replace the enumerated proposal metadata.
}

int main() {
 test_lazy_picker_parity();
 NSDisplayResizeControl control;
 auto first=control.request(1,0,800,600,10);
 assert(first.phase==NS_RESIZE_PLANNING && !control.begin(first.sequence,11));
 NSDisplayResizeState proposal=first;
 proposal.target_width=800; proposal.target_height=600; proposal.mode=0x10; proposal.depth=130;
 assert(control.planned(first.sequence,proposal,NS_RESIZE_READY));
 assert(control.request(2,first.sequence+1,0,0,12).phase==NS_RESIZE_READY);
 assert(control.request(3,first.sequence,0,0,13).phase==NS_RESIZE_CANCELLED);
 auto second=control.request(1,0,1024,768,14);
 assert(!control.planned(first.sequence,proposal,NS_RESIZE_READY));
 assert(control.planned(second.sequence,proposal,NS_RESIZE_READY));
 assert(control.request(2,first.sequence,0,0,15).phase==NS_RESIZE_READY);
 assert(control.request(2,second.sequence,0,0,16).phase==NS_RESIZE_QUEUED);
 control.finish(0,17); // An unrelated older End must not complete this ticket.
 assert(control.snapshot().phase==NS_RESIZE_QUEUED);
 assert(!control.begin(first.sequence,18));
 assert(control.begin(second.sequence,19));
 assert(control.request(1,0,640,480,20).sequence==second.sequence);
 assert(control.request(3,second.sequence,0,0,21).phase==NS_RESIZE_SWITCHING);
 control.begun(22); control.step(NS_RESIZE_DEFERRED,30);
 assert(control.snapshot().phase==NS_RESIZE_DEFERRED);
 control.step(NS_RESIZE_COMPLETING,5030); control.finish(0,5040);
 assert(control.snapshot().phase==NS_RESIZE_COMPLETE && control.snapshot().finished_us==5040);
 auto third=control.request(1,0,640,480,5050);
 assert(control.planned(third.sequence,proposal,NS_RESIZE_READY));
 control.request(2,third.sequence,0,0,5060);
 control.refuse(second.sequence,-4,5070);
 assert(control.snapshot().phase==NS_RESIZE_QUEUED);
 control.refuse(third.sequence,-4,5080);
 assert(control.snapshot().phase==NS_RESIZE_REFUSED && control.snapshot().error==-4);
 // Explicit alternatives belong to one ticket; a same-mode choice performs no DM call.
 auto browse=control.request(4,0,900,700,5090);
 assert(browse.explicit_choices && browse.phase==NS_RESIZE_PLANNING);
 proposal=browse;proposal.current_mode=6;proposal.current_depth=130;
 proposal.mode=23;proposal.depth=130;proposal.target_width=832;proposal.target_height=624;
 proposal.choice_count=2;proposal.choices[0]={640,480,6,130,32};proposal.choices[1]={832,624,23,130,32};
 assert(control.planned(browse.sequence,proposal,NS_RESIZE_READY));
 auto kept=control.request(2,browse.sequence,640,480,5100);
 assert(kept.phase==NS_RESIZE_UNCHANGED && kept.mode==6 && !control.begin(browse.sequence,5101));
 browse=control.request(4,0,900,700,5110);
 assert(control.planned(browse.sequence,proposal,NS_RESIZE_READY));
 auto unoffered=control.request(2,browse.sequence,1920,1080,5120);
 assert(unoffered.phase==NS_RESIZE_REFUSED && unoffered.error==-5);
 browse=control.request(4,0,900,700,5130);
 assert(control.planned(browse.sequence,proposal,NS_RESIZE_READY));
 auto chosen=control.request(2,browse.sequence,832,624,5140);
 assert(chosen.phase==NS_RESIZE_QUEUED && chosen.mode==23 && chosen.target_bits==32);
 // #29 golden: a manual pick fits the guest inside the current window, so the host window must
 // not follow the new mode while that transaction (or its async redraw) is in flight.
 assert(chosen.manual_choice && control.keeps_host_window(5141));
 assert(control.begin(chosen.sequence,5150));
 control.begun(5151); control.step(NS_RESIZE_DEFERRED,5160);
 assert(control.keeps_host_window(5161));
 control.step(NS_RESIZE_COMPLETING,5170); control.finish(0,5180);
 assert(control.snapshot().phase==NS_RESIZE_COMPLETE);
 assert(control.keeps_host_window(5180+1000000));     // late redraw inside the 2 s grace
 assert(!control.keeps_host_window(5180+3000000));    // a later guest-initiated change is free
 // Nearest-fit ("Change Resolution", no explicit size) still lets the window follow.
 auto nearest=control.request(1,0,1024,768,6000000);
 proposal=nearest; proposal.current_mode=6; proposal.current_depth=130;
 proposal.mode=0x19; proposal.depth=130; proposal.target_width=1024; proposal.target_height=768;
 assert(control.planned(nearest.sequence,proposal,NS_RESIZE_READY));
 auto fit=control.request(2,nearest.sequence,0,0,6000010);
 assert(fit.phase==NS_RESIZE_QUEUED && !fit.manual_choice && !control.keeps_host_window(6000011));
 NSNativeDisplayMode v[] = {
  {6,640,480,60u<<16,0x6465636c,150,7,130,2560,32,16,3,8,0,0,480,640,0,0},
  {0x10,800,600,60u<<16,0x6465636c,182,1,130,3328,32,16,3,8,0,0,600,800,0,0},
  {0x19,1024,768,60u<<16,0x6465636c,190,1,130,4096,32,16,3,8,0,0,768,1024,0,0},
  {0x20,1024,768,120u<<16,0x6465636c,0,1,130,4096,32,16,3,8,0,0,768,1024,0,0},
  {0x7c,1280,800,0,0x6465636c,42,0x400,130,5120,32,16,3,8,0,0,800,1280,0,0},
  {0x22,1280,960,60u<<16,0x6465636c,252,1,129,2560,16,16,3,5,0,0,960,1280,0,0},
  {0x2d,1920,1200,60u<<16,0x6465636c,0,1,128,1920,8,0,1,8,0,0,1200,1920,0,0},
 };
 assert(NSNativeDisplayPick(v,6,1024,768,6)==2);
 assert(NSNativeDisplayPick(v,6,1440,900,6)==2); // Placeholder must not win.
 assert(NSNativeDisplayPick(v,6,800,600,6)==1);
 assert(NSNativeDisplayPick(v,6,100,100,6)==0); // Graceful minimum.
 assert(NSNativeDisplayPick(v,6,1024,768,0x20)==3); // No refresh churn.
 assert(NSNativeDisplayPick(v,6,1280,960,6)==5); // Real 16-bit mode.
 assert(NSNativeDisplayPick(v,7,2000,1250,6)==6); // Real indexed mode and live CLUT.
 for (unsigned fault=0;fault<12;++fault) {
  auto bad=v[2];
  switch(fault) {
   case 0:bad.flags=0;break;case 1:bad.flags|=1u<<4;break;
   case 2:bad.flags|=1u<<5;break;case 3:bad.video_error=-50;break;
   case 4:bad.timing_error=-50;break;case 5:bad.row_bytes=1;break;
   case 6:bad.bottom=767;break;case 7:bad.pixel_size=8;break;
   case 8:bad.id=0xfffffffd;break;case 9:bad.timing_format=0xa5a5a5a5;break;
   case 10:bad.components=1;break;case 11:bad.refresh=0;break;
  }
  assert(!NSNativeDisplayModeUsable(bad));
 }
 assert(NSNativeDisplayPick(v,0,1024,768,6)==-1);
 NSNativeWindowFitEcho echo;
 const uint64_t ms = 1000000;
 echo.record(800,600,100*ms);
 int requested=0;
 auto event=[&](int width,int height,uint64_t when) {
  if (!echo.consume(width,height,when)) requested=width;
 };
 event(1024,768,99*ms); // User event already queued when the fit was issued.
 event(800,600,101*ms); // Its later echo must not overwrite that request.
 assert(requested==1024);
 echo.record(800,600,200*ms);
 assert(!echo.consume(800,600,199*ms)); // Equal extent, older user generation.
 assert(echo.consume(800,600,201*ms));
 echo.record(800,600,300*ms);
 assert(!echo.consume(1024,768,301*ms)); // Newer user event also retains echo.
 assert(echo.consume(800,600,300*ms));
 echo.record(800,600,400*ms);
 assert(!echo.consume(800,600,501*ms)); // A stale tag cannot eat a later drag.
 assert(!echo.consume(800,600,402*ms)); // Expired tag stays consumed.
 // Model SetWindowSize enqueueing its event before returning the clamped size.
 // The consumer must wait for publication even when already on another thread.
 std::promise<void> enqueued, consuming, finished;
 auto ready = enqueued.get_future();
 auto attempted = consuming.get_future();
 auto completed = finished.get_future();
 std::atomic<bool> consumed{false};
 bool ignored = false;
 std::thread consumer([&] {
  ready.wait();
  consuming.set_value();
  ignored = echo.consume(832,624,601*ms);
  consumed.store(true);
  finished.set_value();
 });
 echo.record_fit([&](int &width, int &height, uint64_t &started) {
  started = 600*ms;
  enqueued.set_value();
  attempted.wait();
  assert(completed.wait_for(std::chrono::milliseconds(100)) == std::future_status::timeout);
  assert(!consumed.load()); // No event can pass the in-progress fit.
  width = 832; height = 624; // Actual clamped result of an 800x600 request.
 });
 consumer.join();
 assert(ignored && consumed.load());
 echo.record_fit([](int &, int &, uint64_t &started) { started = 700*ms; });
 assert(!echo.consume(832,624,701*ms)); // Failed fits leave no phantom echo.

 // Phase 2 (w2-mode-qual): BAR0 16 MiB aperture and 14-bit PixMap rowBytes (0x3fff) filtering.
 assert(!NSDisplayModePairValid(3840, 2160, 32)); // 15360 * 2160 = 33,177,600 > 16 MiB BAR0
 assert(NSDisplayModePairValid(3840, 2160, 16));  // 7680 * 2160 = 16,588,800 <= 16 MiB BAR0
 assert(NSDisplayModePairValid(3840, 2160, 8));   // 3840 * 2160 = 8,294,400 <= 16 MiB BAR0
 assert(NSDisplayMaxValidBitsForMode(3840, 2160) == 16);

 assert(!NSDisplayModePairValid(4096, 2160, 32)); // 16384 > 0x3fff 14-bit PixMap rowBytes
 assert(!NSDisplayModePairValid(4096, 1024, 32)); // 16384 > 0x3fff even when total <= 16 MiB
 assert(NSDisplayModePairValid(4096, 1024, 16));  // 8192 <= 0x3fff and 8 MiB <= 16 MiB
 assert(!NSDisplayModePairValid(4096, 2160, 16)); // 8192 * 2160 = 17,694,720 > 16 MiB BAR0
 assert(NSDisplayModePairValid(4096, 2160, 8));   // 4096 <= 0x3fff and 8,847,360 <= 16 MiB
 assert(NSDisplayMaxValidBitsForMode(4096, 2160) == 8);
 assert(NSDisplayMaxValidBitsForMode(4096, 1024) == 16);

 // Exact boundaries: 4095x1024x32 (rowBytes=16380 <= 0x3fff) and 2048x2048x32 (exact 16 MiB).
 assert(NSDisplayModePairValid(4095, 1024, 32));
 assert(NSDisplayModePairValid(2048, 2048, 32));
 assert(!NSDisplayModePairValid(2048, 2049, 32));
 assert(!NSDisplayModePairValid(800, 600, 32, 0x4000)); // padded stride > 0x3fff refused
 assert(NSDisplayModePairValid(2560, 1600, 32));        // 16,384,000 <= 16 MiB
 assert(NSDisplayModePairValid(1920, 1080, 32));
 assert(NSDisplayModePairValid(1440, 900, 32));
 assert(NSDisplayModePairValid(640, 480, 8));
 assert(NSDisplayMaxValidBitsForMode(65536, 480) == 0); // exceeds signed 16-bit Rect

 // Phase 2 (w2-mode-qual): stride/mode/pixel_size tracking & reopen failure refusal in NSDisplayResizeControl.
 NSDisplayResizeControl rc;
 rc.record_mode_commit(0x83, 0x85, 32, 32, 3200, 800, 600, 0x81000000u, 1);
 auto snap = rc.snapshot();
 assert(snap.applied_mode == 0x83 && snap.applied_depth == 0x85);
 assert(snap.applied_bits == 32 && snap.applied_pixel_size == 32);
 assert(snap.applied_row_bytes == 3200 && snap.stride == 3200 && snap.row_bytes == 3200);
 assert(snap.applied_width == 800 && snap.applied_height == 600);
 assert(snap.applied_base_addr == 0x81000000u && snap.mode_generation == 1);

 auto req_fail = rc.request(1, 0, 1280, 800, 7000000);
 assert(req_fail.applied_mode == 0x83 && req_fail.applied_row_bytes == 3200);
 NSDisplayResizeState prop_fail = req_fail;
 prop_fail.current_mode = 0x83; prop_fail.current_depth = 0x85;
 prop_fail.current_width = 800; prop_fail.current_height = 600;
 prop_fail.current_bits = 32; prop_fail.current_pixel_size = 32; prop_fail.current_row_bytes = 3200;
 prop_fail.mode = 0x8b; prop_fail.depth = 0x85;
 prop_fail.target_width = 1280; prop_fail.target_height = 800;
 prop_fail.target_bits = 32; prop_fail.target_pixel_size = 32; prop_fail.target_row_bytes = 5120;
 prop_fail.stride = 5120; prop_fail.row_bytes = 5120; prop_fail.pixel_size = 32;
 assert(rc.planned(req_fail.sequence, prop_fail, NS_RESIZE_READY));
 assert(rc.request(2, req_fail.sequence, 0, 0, 7000010).phase == NS_RESIZE_QUEUED);
 assert(rc.begin(req_fail.sequence, 7000020));
 rc.record_reopen_failure(-17, true, 0x83, 0x85, 32, 32, 3200, 800, 600, 0x81000000u, 1);
 rc.step(NS_RESIZE_DEFERRED, 7000030);
 rc.step(NS_RESIZE_COMPLETING, 7000040);
 rc.finish(0, 7000050); // Even if DM returned 0 after driver controlErr, ticket must refuse!
 snap = rc.snapshot();
 assert(snap.phase == NS_RESIZE_REFUSED && snap.error == -17);
 assert(snap.reopen_failed && snap.reopen_recovered);
 assert(snap.applied_mode == 0x83 && snap.stride == 3200 && snap.applied_width == 800);

 rc.reset_for_restart();
 snap = rc.snapshot();
 assert(snap.phase == NS_RESIZE_IDLE && snap.applied_mode == 0 && snap.stride == 0 && !snap.reopen_failed);

 puts("PASS native ATI mode policy: real classic/depth modes, placeholders, malformed output, refresh stability");
}
