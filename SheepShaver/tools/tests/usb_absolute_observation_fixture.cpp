// The Python driver substitutes actual production bodies at the markers below.
// Guest memory and mutex boundaries are controlled; route and HID logic are real.
#include <cassert>
#include <cstdio>
#include <cstring>
#include "usb_hid_mouse.h"
#include "native_pointer_trace.h"
// Clock boundary is unreachable with the diagnostic sink disabled in these
// parity controls. Enabled capture is covered by test_native_pointer_trace.
static int usb_ohci;
static uint32_t UsbOhciFrameNumber(int *) { assert(false); return 0; }
using uint32 = uint32_t;
static int lock_token;
static void *mouse_lock = &lock_token;
static bool locked;
static unsigned locks, reads, samples;
static uint32_t raw;
static int hw_guest_obs_x, hw_guest_obs_y;
static uint32 hw_guest_obs_seq;
static void B2_lock_mutex(void *) { assert(!locked); locked = true; ++locks; }
static void B2_unlock_mutex(void *) { assert(locked); locked = false; }
static void ns_m18_cursor_lowmem_sample() { ++samples; }
static uint32_t ns_m18_bootstate_read32(uint32_t address) {
    assert(address == 0x082cu); ++reads; return raw;
}
@ROUTE@
static UsbHidMouse usb_hid_mouse;
static bool usb_mouse_selected = true;
struct FakeNewWorldMachine {
    UsbHidMouse &usb_hid_mouse() { return ::usb_hid_mouse; }
    int &usb_ohci() { return ::usb_ohci; }
};
static FakeNewWorldMachine newworld_machine;
@CDM_HELPERS@
@OBSERVER@
@GETTER@
// Exact pre-change refresh from main d1d8badda; kept locally for shallow CI.
static bool original_refresh(UsbHostMouseRoute *r)
{
	ns_m18_cursor_lowmem_sample();
	if (r->relative || !r->absolute_valid)
		return false;
	const uint32_t raw_mouse = ns_m18_bootstate_read32(0x082cu);
	if (raw_mouse == 0xffffffffu)
		return false;
	const int guest_y = (int)(int16_t)(raw_mouse >> 16);
	const int guest_x = (int)(int16_t)(raw_mouse & 0xffffu);
	if (r->guest_valid && guest_x == r->guest_x && guest_y == r->guest_y)
		return true;
	r->guest_x = guest_x;
	r->guest_y = guest_y;
	r->guest_valid = true;
	usb_hid_mouse_replace_motion(&usb_hid_mouse,
	                             usb_hid_mouse_absolute_correction(
	                                 r->absolute_x - guest_x),
	                             usb_hid_mouse_absolute_correction(
	                                 r->absolute_y - guest_y));
	return true;
}
@CANDIDATE@
static uint32_t point(int x, int y) {
    return (uint32_t(uint16_t(y)) << 16) | uint16_t(x);
}
static void check_case(bool relative, bool target, uint32_t value,
                       bool same, bool lock_ready, int x, int y) {
    UsbHostMouseRoute initial = {};
    initial.relative = relative; initial.absolute_valid = target;
    initial.absolute_x = 713; initial.absolute_y = -257;
    initial.guest_valid = same; initial.guest_x = x; initial.guest_y = y;
    initial.buttons = 5; initial.motion_events = 17; initial.button_events = 23;
    initial.lock_failures = 11;
    UsbHidMouse hid = {};
    usb_hid_mouse_reset(&hid); usb_hid_mouse_motion(&hid, -83, 97);
    usb_hid_mouse_buttons(&hid, 5);
    raw = value; reads = samples = 0;
    UsbHostMouseRoute original = initial;
    usb_hid_mouse = hid;
    const bool old_result = original_refresh(&original);
    const unsigned old_reads = reads, old_samples = samples;
    const UsbHidMouse old_hid = usb_hid_mouse;
    uint8_t old_report[5] = {};
    const int old_len = usb_hid_mouse_report(&usb_hid_mouse, old_report, sizeof old_report);
    assert(old_len == usb_hid_mouse_report_length(&hid));
    const UsbHidMouse old_drained = usb_hid_mouse;

    UsbHostMouseRoute candidate = initial;
    usb_hid_mouse = hid; reads = samples = locks = 0;
    hw_guest_obs_x = 901; hw_guest_obs_y = -902; hw_guest_obs_seq = 0;
    mouse_lock = lock_ready ? &lock_token : nullptr;
    int gx = 81, gy = 82; uint32 seq = 83;
    assert(!ADBGetGuestCursor(&gx, &gy, &seq));
    assert(gx == 81 && gy == 82 && seq == 83);
    locks = 0;
    const bool result = usb_host_mouse_refresh_absolute(&candidate);
    assert(result == old_result);
    assert(reads == old_reads && samples == old_samples && samples == 1);
    assert(reads == ((!relative && target) ? 1u : 0u));
    assert(raw == value);
    assert(memcmp(&candidate, &original, sizeof(candidate)) == 0);
    assert(memcmp(&usb_hid_mouse, &old_hid, sizeof(old_hid)) == 0);
    uint8_t report[5] = {};
    assert(usb_hid_mouse_report(&usb_hid_mouse, report, sizeof report) == old_len);
    assert(memcmp(report, old_report, sizeof report) == 0);
    assert(memcmp(&usb_hid_mouse, &old_drained, sizeof(old_drained)) == 0);
    const bool valid = !relative && target && value != 0xffffffffu && lock_ready;
    assert(locks == (valid ? 1u : 0u));
    assert(ADBGetGuestCursor(&gx, &gy, &seq) == valid);
    if (valid) {
        assert(gx == x && gy == y && seq == 1);
        // A second identical RawMouse must publish even when correction is skipped.
        const UsbHidMouse before = usb_hid_mouse;
        const UsbHostMouseRoute route_before = candidate;
        assert(usb_host_mouse_refresh_absolute(&candidate));
        assert(memcmp(&candidate, &route_before, sizeof(candidate)) == 0);
        assert(memcmp(&usb_hid_mouse, &before, sizeof(before)) == 0);
        assert(ADBGetGuestCursor(&gx, &gy, &seq));
        assert(gx == x && gy == y && seq == 2 && reads == 2 && samples == 2);
    } else {
        assert(gx == 81 && gy == 82 && seq == 83);
        assert(hw_guest_obs_x == 901 && hw_guest_obs_y == -902 && hw_guest_obs_seq == 0);
    }
}
int main() {
    const int points[][2] = {{0,0}, {321,-123}, {-32768,32767}, {-1,0}, {0,-1}};
    unsigned cases = 0;
    for (const auto &p : points)
        for (bool same : {false,true})
            for (bool ready : {false,true}) {
                check_case(false,true,point(p[0],p[1]),same,ready,p[0],p[1]); ++cases;
            }
    for (bool same : {false,true}) {
        check_case(true,true,point(31,-72),same,true,31,-72); ++cases;
        check_case(false,false,point(31,-72),same,true,31,-72); ++cases;
        check_case(false,true,0xffffffffu,same,true,-1,-1); ++cases;
    }
    printf("PASS: %u cases; real refresh/observer/getter/HID; original route/read/report parity\n", cases);
}
