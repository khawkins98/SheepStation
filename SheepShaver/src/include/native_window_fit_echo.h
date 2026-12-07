#ifndef NS_NATIVE_WINDOW_FIT_ECHO_H
#define NS_NATIVE_WINDOW_FIT_ECHO_H
#include <stdint.h>
#include <mutex>

// SDL's programmatic fit and resize-event consumer can run on different threads.
// A nonmatching user event must retain the pending echo: clearing it would let
// the later programmatic event overwrite the user's newer requested geometry.
class NSNativeWindowFitEcho {
 std::mutex mutex_;
 uint64_t started_ = 0;
 uint32_t extent_ = 0;
 void record_locked(int width, int height, uint64_t started) {
  extent_ = width > 0 && height > 0 && width <= 65535 && height <= 65535
    ? (uint32_t(width) << 16) | uint32_t(height) : 0;
  started_ = started;
 }
public:
 void record(int width, int height, uint64_t started) {
  std::lock_guard<std::mutex> guard(mutex_);
  record_locked(width, height, started);
 }
 template<class Fit> void record_fit(Fit fit) {
  // SDL can enqueue the resize before SetWindowSize returns. Keep the event
  // consumer out until the actual (possibly clamped) extent is published;
  // otherwise it can mistake our fit for a newer user request. The callback
  // runs only the main-thread fit/get operations and must not consume events.
  std::lock_guard<std::mutex> guard(mutex_);
  int width = 0, height = 0;
  uint64_t started = 0;
  fit(width, height, started);
  record_locked(width, height, started);
 }
 bool consume(int width, int height, uint64_t event_time) {
  std::lock_guard<std::mutex> guard(mutex_);
  if (!extent_ || event_time < started_) return false;
  // SDL timestamps and GetTicksNS share an epoch. The fit emits its echo
  // synchronously; the native mode cooldown keeps one fit outstanding. This
  // bounded match does not classify arbitrary input origins: older, unknown
  // and late events remain ordinary user requests, including equal extents.
  if (event_time - started_ > 100000000ULL) { extent_ = 0; return false; }
  if (extent_ != ((uint32_t(width) << 16) | uint32_t(height))) return false;
  extent_ = 0;
  return true;
 }
};
#endif
