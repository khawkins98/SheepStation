//! Native power notifications. The app supplies its own event handler.
use libc::{c_int, c_void};

extern "C" {
    fn ns_host_power_watch_start(callback: extern "C" fn(c_int, *mut c_void), ctx: *mut c_void)
        -> c_int;
}

/// Register a process-lifetime callback for sleep and wake notifications.
///
/// # Safety
/// The detached IOKit thread can invoke the callback until process exit.
/// The caller must keep its context alive and safe to use from that thread.
pub unsafe fn start_watch(callback: extern "C" fn(c_int, *mut c_void), ctx: *mut c_void) -> c_int {
    unsafe { ns_host_power_watch_start(callback, ctx) }
}
