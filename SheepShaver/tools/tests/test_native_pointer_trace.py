#!/usr/bin/env python3
"""Exercise the actual Unix absolute route/sampler and outside-lock trace drain.

No app, guest, DMA, media or raw guest-memory artifacts. OHCI's actual DMA success
and failure edges are independently covered by machine/test_dev_usb_ohci.cpp.
"""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


def function(source, name):
    match = re.search(r"^(?:static )?(?:void|bool) " + name + r"\([^;]*?\)\s*\{", source, re.M)
    if not match:
        raise ValueError(name)
    brace = source.index("{", match.start())
    depth, end = 1, brace + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[match.start():end]


PRELUDE = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include "native_pointer_trace.h"
#include "usb_hid_mouse.h"
thread_local NsNativePointerToken ns_native_pointer_token = {};
static UsbHidMouse usb_hid_mouse;
struct FakeUsbOhci {};
static FakeUsbOhci usb_ohci;
struct FakeNewWorldMachine {
 void WakeUSBFrameTimerLocked(){}
 uint32_t usb_frame_elapsed_ms() const { return 1u; }
 UsbHidMouse &usb_hid_mouse() { return ::usb_hid_mouse; }
 FakeUsbOhci &usb_ohci() { return ::usb_ohci; }
};
static FakeNewWorldMachine newworld_machine;
static uint16_t frame=100;
static uint32_t raw=(81u<<16)|42u;
static unsigned reads=0, observations=0, wakes=0, printed=0;
static bool under_lock=false;
static uint32_t ns_m18_bootstate_read32(uint32_t address){assert(address==0x82c);++reads;return raw;}
static void ns_m18_cursor_lowmem_sample(){}
static void ADBObserveGuestCursor(int,int){++observations;}
static uint32_t UsbOhciFrameNumber(FakeUsbOhci*){return frame;}
static void UsbOhciHidMouseWakeup(FakeUsbOhci*){++wakes;}
enum {USB_OHCI_CORE99_BASE=0xf0000000};
static uint32_t ns_native_pointer_lock=USB_OHCI_CORE99_BASE;
static bool MMIOBusTryPinnedRegion(uint32_t address,void(*fn)(void*),void *opaque){
 assert(address==USB_OHCI_CORE99_BASE&&!under_lock);under_lock=true;fn(opaque);under_lock=false;return true;
}
static int trace_fprintf(FILE *stream,const char *format,...){
 assert(!under_lock);++printed;va_list args;va_start(args,format);
 int n=vfprintf(stream,format,args);va_end(args);return n;
}
#define fprintf trace_fprintf
static NsPointerTrace ns_native_pointer_trace={};
static bool ns_native_pointer_trace_on=true;
static uint32_t usb_hid_claim_frames=0;
static bool usb_hid_claim_warned=false, usb_hid_gamepad_configured_logged=false;
'''

MAIN = r'''
static void target(uint64_t seq,int x,int y,bool tagged=true){
 NsNativePointerToken token={seq,seq*1000,7,9,true};
 UsbHostMouseCall call={&usb_host_mouse_route,USB_HOST_MOTION,x,y,0,false,false,false};
 if(tagged){NsNativePointerScope scope(token);usb_host_mouse_locked(&call);}
 else usb_host_mouse_locked(&call);
}
int main(){
 usb_hid_mouse_reset(&usb_hid_mouse);usb_hid_mouse.configured=1;
 usb_hid_mouse.pointer_trace=&ns_native_pointer_trace;
 usb_mouse_initial_selection=true;
 reset_usb_route_locked(nullptr);
 assert(usb_mouse_selected);
 target(1,45,88);
 assert(reads==1&&observations==1&&usb_hid_mouse.dx==1&&usb_hid_mouse.dy==3);
 assert(ns_native_pointer_trace.targets==1&&ns_native_pointer_trace.rows[1].raw_valid);
 assert(ns_native_pointer_trace.rows[1].raw_x==42&&ns_native_pointer_trace.rows[1].raw_y==81);
 UsbHidMouse staged=usb_hid_mouse;uint8_t bytes[5];
 const int length=usb_hid_mouse_report(&staged,bytes,sizeof bytes);
 assert(length==(usb_hid_mouse_wide()?5:3)&&bytes[1]==1&&bytes[length==5?3:2]==3);
 assert(ns_native_pointer_trace.commits==0); // merely generating a report cannot certify DMA
 usb_hid_mouse=staged;
 ns_pointer_trace_commit(&ns_native_pointer_trace,bytes,length,staged.reports_sent,1,3,0,0,frame);
 usb_frame_complete(NULL,true);
 unsigned before=ns_native_pointer_trace.used;
 assert(usb_host_mouse_refresh_absolute(&usb_host_mouse_route));
 assert(ns_native_pointer_trace.used==before+1);
 const NsPointerTraceRecord &post=ns_native_pointer_trace.rows[before];
 assert(post.kind==NS_PTR_SAMPLE&&post.post_commit&&post.post_motion&&post.raw_x==42&&post.raw_y==81);
 assert(reads==2&&observations==2); // diagnostic uses the already sampled RawMouse
 // No following host event: the ordinary SDL service drain still exports rows,
 // and its actual logger asserts that no print occurs under the region lock.
 NsNativePointerTraceDrain();
 assert(printed>0&&ns_native_pointer_trace.drained==ns_native_pointer_trace.used);
 target(2,45,88);assert(ns_native_pointer_trace.targets==1&&ns_native_pointer_trace.duplicates==1);
 target(0,45,88,false);assert(!ns_native_pointer_trace.active);
 assert(ns_native_pointer_trace.rows[ns_native_pointer_trace.used-1].reason==NS_PTR_UNTAGGED);
 target(3,400,200);assert(ns_native_pointer_trace.targets==2);
 raw=0xffffffffu;assert(!usb_host_mouse_refresh_absolute(&usb_host_mouse_route));
 assert(!ns_native_pointer_trace.rows[ns_native_pointer_trace.used-1].raw_valid);
 UsbHostMouseCall mode={&usb_host_mouse_route,USB_HOST_MODE,0,0,0,true,false,false};
 usb_host_mouse_locked(&mode);assert(!ns_native_pointer_trace.active);
 assert(ns_native_pointer_trace.rows[ns_native_pointer_trace.used-1].reason==NS_PTR_MODE);
 // The existing fallback path cancels attribution and keeps its normal return.
 raw=(81u<<16)|42u;usb_host_mouse_route.relative=false;
 target(4,200,100);usb_mouse_auto=true;usb_mouse_selected=true;usb_hid_mouse.configured=0;
 UsbHostMouseCall button={&usb_host_mouse_route,USB_HOST_BUTTON,0,0,0,false,true,false};
 usb_host_mouse_locked(&button);assert(button.fallback&&!ns_native_pointer_trace.active);
 assert(ns_native_pointer_trace.rows[ns_native_pointer_trace.used-1].reason==NS_PTR_FALLBACK);
 // Restart must restore the cold USB selection after auto fell back to ADB.
 assert(!usb_mouse_selected);
 usb_hid_claim_frames=60000;usb_hid_claim_warned=true;
 reset_usb_route_locked(nullptr);
 assert(usb_mouse_selected&&!usb_hid_claim_frames&&!usb_hid_claim_warned);
 // With the sink off, this same route keeps its return, queue, counters and
 // observer read count. No trace eligibility read can become an input source.
 usb_mouse_auto=false;usb_hid_mouse.configured=1;usb_hid_mouse.pointer_trace=NULL;
 UsbHostMouseRoute off_route={};UsbHostMouseCall off={&off_route,USB_HOST_MOTION,45,88,0,false,false,false};
 unsigned read_before=reads;usb_host_mouse_locked(&off);
 assert(reads==read_before+1&&usb_hid_mouse.dx==1&&usb_hid_mouse.dy==3);
 ns_native_pointer_trace_finish();assert(!under_lock);
 return 0;
}
'''


class NativePointerTrace(unittest.TestCase):
    def test_actual_route_sampler_and_deferred_logger(self):
        source = (ROOT / "src/Unix/newworld_bus_wiring.cpp").read_text()
        structs = source[source.index("struct UsbHostMouseRoute {"):
                         source.index("static unsigned usb_host_mouse_button_trace_take")]
        functions = "\n".join(function(source, name) for name in [
            "reset_usb_route_locked", "usb_host_mouse_select_fallback_locked",
            "usb_host_mouse_guest_cursor_visible",
            "usb_host_mouse_cdm_active_locked",
            "usb_host_mouse_refresh_absolute",
            "usb_host_mouse_locked", "usb_frame_complete"])
        drain = source[source.index("struct NsNativePointerDrain {"):
                       source.index("static void ns_usb_ohci_report")]
        with tempfile.TemporaryDirectory(prefix="native-pointer-") as temp:
            path = Path(temp)
            cpp = path / "fixture.cpp"
            cpp.write_text(PRELUDE + structs + functions + drain + MAIN)
            result = subprocess.run(["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                                     "-I", str(ROOT / "src/include"), str(cpp),
                                     "-o", str(path / "fixture")],
                                    capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stderr)
            for mode, payload in (("0", "00,01,03"), ("1", "00,01,00,03,00")):
                result = subprocess.run([str(path / "fixture")], capture_output=True, text=True,
                                        timeout=10, env={"NS_USB_HID_16BIT": mode})
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn("kind=commit", result.stderr)
                self.assertIn(f"bytes={payload} dx=1 dy=3", result.stderr)
                self.assertIn("post_commit=1 post_motion=1", result.stderr)


if __name__ == "__main__":
    unittest.main()
