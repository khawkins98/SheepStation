#ifndef NS_DISPLAY_RESIZE_CONTROL_H
#define NS_DISPLAY_RESIZE_CONTROL_H

#include <stdint.h>
#include <mutex>

enum NSResizePhase {
 NS_RESIZE_IDLE, NS_RESIZE_PLANNING, NS_RESIZE_READY, NS_RESIZE_QUEUED,
 NS_RESIZE_SWITCHING, NS_RESIZE_DEFERRED, NS_RESIZE_COMPLETING,
 NS_RESIZE_COMPLETE, NS_RESIZE_UNCHANGED, NS_RESIZE_REFUSED, NS_RESIZE_CANCELLED
};

struct NSDisplayResizeChoice {
 int width=0, height=0;
 uint32_t mode=0, depth=0, bits=0;
 NSDisplayResizeChoice(int w=0,int h=0,uint32_t m=0,uint32_t d=0,uint32_t b=0):width(w),height(h),mode(m),depth(d),bits(b) {}
};
static const unsigned NS_RESIZE_MAX_CHOICES=32;
struct NSDisplayResizeState {
 uint32_t sequence = 0;
 NSResizePhase phase = NS_RESIZE_IDLE;
 int width = 0, height = 0, current_width = 0, current_height = 0;
 uint32_t mode = 0, depth = 0, current_mode = 0, current_depth = 0;
 int target_width = 0, target_height = 0;
 uint32_t device = 0, device_record = 0, driver_status_calls = 0;
 int refnum = 0, error = 0;
 bool native = false, explicit_choices = false;
 // A commit that named an offered size ("Choose another size") rather than accepting the
 // nearest fit. The SDL3 Console keeps its window for these; see keeps_host_window().
 bool manual_choice = false;
 uint32_t current_bits=0, target_bits=0;
 unsigned choice_count=0;
 NSDisplayResizeChoice choices[NS_RESIZE_MAX_CHOICES] = {};
 uint64_t planned_us = 0, confirmed_us = 0, begin_us = 0, begin_return_us = 0, set_return_us = 0;
 uint64_t end_enter_us = 0, finished_us = 0;
};

// RPC owns only host intent; guest catalogue queries and Begin/Set/End remain
// on the CPU's existing task-time seam. A preview is not permission to switch:
// its exact sequence must be confirmed and its driver/mode revalidated first.
class NSDisplayResizeControl {
 std::mutex mutex_;
 NSDisplayResizeState state_;
 static bool active(NSResizePhase p) {
  return p == NS_RESIZE_SWITCHING || p == NS_RESIZE_DEFERRED || p == NS_RESIZE_COMPLETING;
 }
 // Explicit field reset instead of `state_ = NSDisplayResizeState{}` (which
 // triggers a GCC-15 ICE in gimplify.cc because choices[] has a non-trivial ctor).
 void clear_state_locked() {
  state_.sequence = 0;
  state_.phase = NS_RESIZE_IDLE;
  state_.width = 0; state_.height = 0;
  state_.current_width = 0; state_.current_height = 0;
  state_.mode = 0; state_.depth = 0;
  state_.current_mode = 0; state_.current_depth = 0;
  state_.target_width = 0; state_.target_height = 0;
  state_.device = 0; state_.device_record = 0; state_.driver_status_calls = 0;
  state_.refnum = 0; state_.error = 0;
  state_.native = false; state_.explicit_choices = false; state_.manual_choice = false;
  state_.current_bits = 0; state_.target_bits = 0;
  state_.choice_count = 0;
  for (unsigned i = 0; i < NS_RESIZE_MAX_CHOICES; ++i)
   state_.choices[i] = NSDisplayResizeChoice();
  state_.planned_us = 0; state_.confirmed_us = 0;
  state_.begin_us = 0; state_.begin_return_us = 0;
  state_.set_return_us = 0; state_.end_enter_us = 0;
  state_.finished_us = 0;
 }
public:
 // True while a manual pick's transaction is queued or switching, and for 2 s after it
 // completes (the renderer resizes its texture on a later present). The managed SDL3 Console
 // fits the guest inside its current window for these, as the handbook documents ("manual
 // picks fit inside the current window"); nearest-fit commits still let the window follow.
 // Bound: only the most recent ticket counts, and only while that ticket was manual. Limits: a
 // guest-initiated change (Monitors) inside the 2 s grace is also kept in the window, a manual
 // ticket stuck in QUEUED keeps the window until a new request replaces it, and a texture follow
 // arriving more than 2 s after completion still resizes the window.
 bool keeps_host_window(uint64_t now) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!state_.manual_choice) return false;
  if (state_.phase == NS_RESIZE_QUEUED || active(state_.phase)) return true;
  return state_.phase == NS_RESIZE_COMPLETE && now >= state_.finished_us &&
         now - state_.finished_us < 2000000;
 }
 NSDisplayResizeState snapshot() {
  std::lock_guard<std::mutex> lock(mutex_);
  return state_;
 }
 NSDisplayResizeState request(int action, uint32_t sequence, int width, int height, uint64_t now) {
  std::lock_guard<std::mutex> lock(mutex_);
  if ((action == 1 || action == 4) && !active(state_.phase) && state_.phase != NS_RESIZE_QUEUED) {
   uint32_t next = state_.sequence + 1;
   clear_state_locked();
   state_.sequence = next ? next : 1;
   state_.phase = NS_RESIZE_PLANNING;
   state_.width = width; state_.height = height; state_.planned_us = now;
   state_.explicit_choices = action == 4;
  } else if (sequence == state_.sequence && sequence) {
   if (action == 2 && state_.phase == NS_RESIZE_READY) {
    if(width || height) {
     const NSDisplayResizeChoice *selected=nullptr;
     for(unsigned i=0;i<state_.choice_count;++i)
      if(state_.choices[i].width==width && state_.choices[i].height==height) selected=&state_.choices[i];
     // Selection is bound to this exact published ticket; never interpret an
     // unoffered size as permission to find and apply some other resolution.
     if(!selected) { state_.phase=NS_RESIZE_REFUSED;state_.error=-5;return state_; }
     state_.mode=selected->mode;state_.depth=selected->depth;state_.target_bits=selected->bits;
     state_.target_width=width;state_.target_height=height;
     state_.manual_choice=true;
    }
    // Choosing the advertised current entry means Keep Current: issue no guest
    // call. This does not certify that the guest has not changed independently
    // since planning. Every actual host change still requires fresh revalidation.
    if(state_.mode==state_.current_mode && state_.depth==state_.current_depth) {
     state_.phase=NS_RESIZE_UNCHANGED;state_.finished_us=now;return state_;
    }
    state_.phase = NS_RESIZE_QUEUED;
    state_.confirmed_us = now;
   } else if (action == 3 && (state_.phase == NS_RESIZE_PLANNING ||
              state_.phase == NS_RESIZE_READY || state_.phase == NS_RESIZE_QUEUED)) {
    state_.phase = NS_RESIZE_CANCELLED;
    state_.finished_us = now;
   }
  }
  return state_;
 }
 bool planned(uint32_t sequence, const NSDisplayResizeState &proposal, NSResizePhase phase) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (state_.sequence != sequence || state_.phase != NS_RESIZE_PLANNING) return false;
  const auto request = state_;
  state_ = proposal;
  state_.sequence = sequence; state_.phase = phase;
  state_.width = request.width; state_.height = request.height;
  state_.planned_us = request.planned_us;
  return true;
 }
 bool begin(uint32_t sequence, uint64_t now) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (state_.sequence != sequence || state_.phase != NS_RESIZE_QUEUED) return false;
  state_.phase = NS_RESIZE_SWITCHING; state_.begin_us = now;
  return true;
 }
 void begun(uint64_t now) {
  std::lock_guard<std::mutex> lock(mutex_);
  if(state_.phase==NS_RESIZE_SWITCHING) state_.begin_return_us=now;
 }
 void step(NSResizePhase phase, uint64_t now) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!active(state_.phase)) return;
  state_.phase = phase;
  if (phase == NS_RESIZE_DEFERRED) state_.set_return_us = now;
  if (phase == NS_RESIZE_COMPLETING) state_.end_enter_us = now;
 }
 void finish(int error, uint64_t now) {
  std::lock_guard<std::mutex> lock(mutex_);
  // An older, unrelated DM transaction may finish while this ticket is
  // merely queued. Its End cannot complete a switch we have not begun.
  if (!active(state_.phase)) return;
  state_.error = error; state_.finished_us = now;
  state_.phase = error ? NS_RESIZE_REFUSED : NS_RESIZE_COMPLETE;
 }
 void refuse(uint32_t sequence, int error, uint64_t now) {
  std::lock_guard<std::mutex> lock(mutex_);
  if(state_.sequence!=sequence || state_.phase!=NS_RESIZE_QUEUED) return;
  state_.error=error; state_.finished_us=now; state_.phase=NS_RESIZE_REFUSED;
 }
 // Same-PID Restart (#3360): drop all guest-bound device/catalogue/in-flight
 // transaction state while keeping sequence monotonic so Gen-2 RPC tickets
 // never collide with Gen-1 replies.
 void reset_for_restart() {
  std::lock_guard<std::mutex> lock(mutex_);
  const uint32_t seq = state_.sequence;
  clear_state_locked();
  state_.sequence = seq;
 }
};

#endif
