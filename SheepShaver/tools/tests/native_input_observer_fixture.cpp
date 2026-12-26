// Stub boundaries exercise actual extracted observer bodies. This does not
// establish real SDL delivery, guest reachability, rendering, or timing cost.
#include <atomic>
#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include "usb_hid_mouse.h"
#include "native_pointer_trace.h"
thread_local NsNativePointerToken ns_native_pointer_token = {};

using uint32 = uint32_t;
using uint64 = uint64_t;
static constexpr uint32 VNC_SYNTHETIC_INPUT_ID = 0x7ffffffe;
struct SDL_MouseMotionEvent { uint64 timestamp; uint32 windowID, which; float x, y, xrel, yrel; };
struct SDL_MouseButtonEvent { uint64 timestamp; uint32 windowID, which; float x, y; unsigned button; };
static bool region_locked = false, guest_valid = false;
static unsigned cursor_reads = 0;
static bool ADBGetGuestCursor(int *x, int *y, uint32 *seq) {
    assert(!region_locked);
    ++cursor_reads;
    if (!guest_valid) return false;
    *x = 301; *y = 302; *seq = 7;
    return true;
}
static int unlocked_fprintf(FILE *stream, const char *format, ...) __attribute__((format(printf, 2, 3)));
static int unlocked_fprintf(FILE *stream, const char *format, ...) {
    assert(!region_locked);
    va_list args;
    va_start(args, format);
    int result = vfprintf(stream, format, args);
    va_end(args);
    return result;
}
#define fprintf unlocked_fprintf
@SDL_OBSERVER@

enum UsbHostMouseOp { USB_HOST_MOTION, USB_HOST_BUTTON, USB_HOST_MODE };
@USB_STRUCTURES@
static UsbHostMouseRoute route{};
static UsbHidMouse usb_hid_mouse;
static bool usb_mouse_selected = true;
static int usb_ohci;
struct FakeNewWorldMachine {
    void WakeUSBFrameTimerLocked() {}
    uint32_t usb_frame_elapsed_ms() const { return 1u; }
    UsbHidMouse &usb_hid_mouse() { return ::usb_hid_mouse; }
    int &usb_ohci() { return ::usb_ohci; }
};
static FakeNewWorldMachine newworld_machine;
// These existing observer tests keep native pointer capture disabled.
static uint32_t UsbOhciFrameNumber(int *) { assert(false); return 0; }
static constexpr unsigned USB_OHCI_CORE99_BASE = 0;
static bool acquire_region = true, use_fallback = false, refreshed = true;
static unsigned refreshes = 0, enqueues = 0, wakes = 0, fallbacks = 0, adb_buttons = 0;
static bool MMIOBusWithRegion(unsigned, void (*callback)(void *), void *opaque) {
    if (!acquire_region) return false;
    region_locked = true;
    callback(opaque);
    region_locked = false;
    return true;
}
static void usb_host_mouse_select_fallback_locked(UsbHostMouseCall *c) { c->fallback = use_fallback; }
static bool usb_host_mouse_refresh_absolute(UsbHostMouseRoute *r) {
    assert(region_locked);
    ++refreshes;
    if (refreshed) {
        r->guest_x = 301; r->guest_y = 302; r->guest_valid = true;
        usb_hid_mouse.dx = 9; usb_hid_mouse.dy = 8;
    }
    return refreshed;
}
static void counted_mouse_buttons(UsbHidMouse *m, unsigned buttons) {
    ++enqueues; usb_hid_mouse_buttons(m, buttons);
}
#define usb_hid_mouse_buttons counted_mouse_buttons
static void UsbOhciHidMouseWakeup(int *) { ++wakes; }
static void forbidden_mouse_motion(UsbHidMouse *, int, int) { assert(false); }
#define usb_hid_mouse_motion forbidden_mouse_motion
static uint32_t ns_m18_bootstate_read32(uint32_t) { assert(false); return 0; }
static void ADBObserveGuestCursor(int, int) { assert(false); }
static void usb_host_mouse_finish_fallback(const UsbHostMouseCall &) { ++fallbacks; }
static void ADBMouseDown(int) { ++adb_buttons; }
static void ADBMouseUp(int) { ++adb_buttons; }
@USB_OBSERVER@

int main(int argc, char **argv) {
    assert(argc == 2);
    const char *mode = argv[1];
    const bool disabled = strcmp(mode, "disabled") == 0;
    if (!disabled) setenv("NS_HOST_INPUT_TRACE", "1", 1);
    host_input_trace = !disabled;
    route.absolute_valid = route.guest_valid = true;
    route.absolute_x = 201; route.absolute_y = 202;
    route.guest_x = 301; route.guest_y = 302;
    SDL_MouseMotionEvent motion{100, 1, 2, 101, 102, 3, 4};
    SDL_MouseButtonEvent button{200, 1, 2, 901, 902, 1};
    if (disabled || strcmp(mode, "caps") == 0) {
        // Synthetic events must consume neither native budget nor cursor reads.
        motion.which = button.which = VNC_SYNTHETIC_INPUT_ID;
        host_pointer_trace_moved(motion, 11, 12, 3, 4, false, 201, 202, true);
        host_pointer_trace_button(button, 0, true, false, true);
        motion.which = button.which = 2;
        for (int i = 0; i < 70; ++i)
            host_pointer_trace_moved(motion, 11, 12, 3, 4, false, 201, 202, true);
        for (int i = 0; i < 20; ++i) {
            host_pointer_trace_button(button, 0, i % 2 == 0, false, true);
            usb_host_mouse_button(&route, 0, i % 2 == 0);
        }
        assert(refreshes == 20 && enqueues == 20 && wakes == 20);
        assert(route.button_events == 20);
        assert(cursor_reads == (disabled ? 0u : 16u));
        assert(host_pointer_trace_motion.sequence == (disabled ? 0u : 70u));
    } else if (strcmp(mode, "button-unobserved") == 0) {
        host_pointer_trace_button(button, 0, true, false, false);
        assert(cursor_reads == 1);
    } else if (strcmp(mode, "button-mismatch") == 0) {
        guest_valid = true;
        host_pointer_trace_moved(motion, 11, 12, 3, 4, false, 201, 202, true);
        button.windowID = 99;
        host_pointer_trace_button(button, 0, true, false, true);
        assert(cursor_reads == 1);
    } else {
        if (strcmp(mode, "usb-stale") == 0) refreshed = false;
        if (strcmp(mode, "usb-lock-failed") == 0) acquire_region = false;
        if (strcmp(mode, "usb-fallback") == 0) use_fallback = true;
        usb_host_mouse_button(&route, 0, true);
        assert(cursor_reads == 0);
        assert(refreshes == (acquire_region && !use_fallback ? 1u : 0u));
        assert(enqueues == refreshes && route.button_events == refreshes);
        assert(fallbacks == (use_fallback ? 1u : 0u));
        assert(adb_buttons == fallbacks);
        assert(route.lock_failures == (acquire_region ? 0u : 1u));
    }
}
