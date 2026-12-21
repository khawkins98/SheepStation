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
 uint32_t mode=0, depth=0, bits=0, row_bytes=0, pixel_size=0;
 NSDisplayResizeChoice(int w=0,int h=0,uint32_t m=0,uint32_t d=0,uint32_t b=0,
                       uint32_t rb=0,uint32_t ps=0)
  :width(w),height(h),mode(m),depth(d),bits(b),row_bytes(rb),pixel_size(ps?ps:b) {}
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
 uint32_t current_pixel_size=0, target_pixel_size=0;
 uint32_t current_row_bytes=0, target_row_bytes=0;
 // Active/target stride and pixel format plus confirmed driver-switch receipt.
 // Standard/SheepStation and ATI tables use distinct mode/depth IDs (0x80..0x85
 // vs 128..130 and padded CRTC pitches), so stride/row_bytes and pixel_size are
 // recorded explicitly rather than inferred from width * bits / 8.
 uint32_t stride = 0, row_bytes = 0, pixel_size = 0;
 uint32_t applied_mode = 0, applied_depth = 0, applied_bits = 0;
 uint32_t applied_pixel_size = 0, applied_row_bytes = 0, applied_base_addr = 0;
 int applied_width = 0, applied_height = 0;
 uint64_t mode_generation = 0;
 bool reopen_failed = false, reopen_recovered = false;
 int reopen_error = 0;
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
  state_.current_pixel_size = 0; state_.target_pixel_size = 0;
  state_.current_row_bytes = 0; state_.target_row_bytes = 0;
  state_.stride = 0; state_.row_bytes = 0; state_.pixel_size = 0;
  state_.applied_mode = 0; state_.applied_depth = 0; state_.applied_bits = 0;
  state_.applied_pixel_size = 0; state_.applied_row_bytes = 0;
  state_.applied_base_addr = 0;
  state_.applied_width = 0; state_.applied_height = 0;
  state_.mode_generation = 0;
  state_.reopen_failed = false; state_.reopen_recovered = false;
  state_.reopen_error = 0;
  state_.choice_count = 0;
  for (unsigned i = 0; i < NS_RESIZE_MAX_CHOICES; ++i)
   state_.choices[i] = NSDisplayResizeChoice();
  state_.planned_us = 0; state_.confirmed_us = 0;
  state_.begin_us = 0; state_.begin_return_us = 0;
  state_.set_return_us = 0; state_.end_enter_us = 0;
  state_.finished_us = 0;
 }
 void copy_applied_locked(const NSDisplayResizeState &src) {
  state_.applied_mode = src.applied_mode;
  state_.applied_depth = src.applied_depth;
  state_.applied_bits = src.applied_bits;
  state_.applied_pixel_size = src.applied_pixel_size;
  state_.applied_row_bytes = src.applied_row_bytes;
  state_.applied_base_addr = src.applied_base_addr;
  state_.applied_width = src.applied_width;
  state_.applied_height = src.applied_height;
  state_.mode_generation = src.mode_generation;
  if (!state_.row_bytes && src.applied_row_bytes) {
   state_.stride = src.applied_row_bytes;
   state_.row_bytes = src.applied_row_bytes;
   state_.pixel_size = src.applied_pixel_size;
  }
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
   const auto prior = state_;
   uint32_t next = state_.sequence + 1;
   clear_state_locked();
   copy_applied_locked(prior);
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
     state_.target_pixel_size=selected->pixel_size?selected->pixel_size:selected->bits;
     state_.target_row_bytes=selected->row_bytes;
     if(selected->row_bytes) {
      state_.stride=selected->row_bytes;
      state_.row_bytes=selected->row_bytes;
     }
     state_.pixel_size=state_.target_pixel_size;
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
  if (!state_.applied_mode && request.applied_mode)
   copy_applied_locked(request);
  state_.sequence = sequence; state_.phase = phase;
  state_.width = request.width; state_.height = request.height;
  state_.planned_us = request.planned_us;
  return true;
 }
 bool begin(uint32_t sequence, uint64_t now) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (state_.sequence != sequence || state_.phase != NS_RESIZE_QUEUED) return false;
  state_.phase = NS_RESIZE_SWITCHING; state_.begin_us = now;
  state_.reopen_failed = false; state_.reopen_recovered = false; state_.reopen_error = 0;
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
 void record_mode_commit(uint32_t mode_id, uint32_t depth_mode, uint32_t bits,
                         uint32_t pixel_sz, uint32_t row_b, int w, int h,
                         uint32_t base_addr, uint64_t gen) {
  std::lock_guard<std::mutex> lock(mutex_);
  state_.applied_mode = mode_id;
  state_.applied_depth = depth_mode;
  state_.applied_bits = bits;
  state_.applied_pixel_size = pixel_sz ? pixel_sz : bits;
  state_.applied_row_bytes = row_b;
  state_.applied_width = w;
  state_.applied_height = h;
  state_.applied_base_addr = base_addr;
  state_.mode_generation = gen;
  state_.stride = row_b;
  state_.row_bytes = row_b;
  state_.pixel_size = state_.applied_pixel_size;
  state_.reopen_failed = false;
  state_.reopen_recovered = false;
  state_.reopen_error = 0;
 }
 void record_reopen_failure(int error, bool recovered,
                            uint32_t active_mode_id, uint32_t active_depth_mode,
                            uint32_t active_bits, uint32_t active_pixel_sz,
                            uint32_t active_row_b, int active_w, int active_h,
                            uint32_t active_base_addr, uint64_t gen) {
  std::lock_guard<std::mutex> lock(mutex_);
  state_.reopen_failed = true;
  state_.reopen_recovered = recovered;
  state_.reopen_error = error ? error : -17;
  if (recovered && active_row_b) {
   state_.applied_mode = active_mode_id;
   state_.applied_depth = active_depth_mode;
   state_.applied_bits = active_bits;
   state_.applied_pixel_size = active_pixel_sz ? active_pixel_sz : active_bits;
   state_.applied_row_bytes = active_row_b;
   state_.applied_width = active_w;
   state_.applied_height = active_h;
   state_.applied_base_addr = active_base_addr;
   state_.stride = active_row_b;
   state_.row_bytes = active_row_b;
   state_.pixel_size = state_.applied_pixel_size;
  }
  if (gen)
   state_.mode_generation = gen;
  if (active(state_.phase) && !state_.error)
   state_.error = state_.reopen_error;
 }
 void finish(int error, uint64_t now) {
  std::lock_guard<std::mutex> lock(mutex_);
  // An older, unrelated DM transaction may finish while this ticket is
  // merely queued. Its End cannot complete a switch we have not begun.
  if (!active(state_.phase)) return;
  const int effective_error = error ? error :
   (state_.reopen_failed ? (state_.reopen_error ? state_.reopen_error : -17) : 0);
  state_.error = effective_error; state_.finished_us = now;
  state_.phase = effective_error ? NS_RESIZE_REFUSED : NS_RESIZE_COMPLETE;
  if (!effective_error && state_.native && state_.target_row_bytes) {
   state_.applied_mode = state_.mode;
   state_.applied_depth = state_.depth;
   state_.applied_bits = state_.target_bits;
   state_.applied_pixel_size = state_.target_pixel_size ? state_.target_pixel_size : state_.target_bits;
   state_.applied_row_bytes = state_.target_row_bytes;
   state_.applied_width = state_.target_width;
   state_.applied_height = state_.target_height;
   state_.stride = state_.target_row_bytes;
   state_.row_bytes = state_.target_row_bytes;
   state_.pixel_size = state_.applied_pixel_size;
  }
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
