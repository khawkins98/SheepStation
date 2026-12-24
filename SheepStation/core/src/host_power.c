#include <stdint.h>

#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <IOKit/ps/IOPSKeys.h>
#include <IOKit/ps/IOPowerSources.h>
#include <pthread.h>
#include <stdlib.h>

/**
 * Returns 1 when macOS IOPS reports at least one built-in internal battery
 * (kIOPSTypeKey == kIOPSInternalBatteryType), ignoring external UPS devices.
 * Returns 0 on desktop Macs, failed queries, or non-macOS builds.
 */
int ns_host_has_internal_battery(void) {
    CFTypeRef blob = IOPSCopyPowerSourcesInfo();
    if (!blob) {
        return 0;
    }
    CFArrayRef sources = IOPSCopyPowerSourcesList(blob);
    if (!sources) {
        CFRelease(blob);
        return 0;
    }

    int found = 0;
    CFIndex count = CFArrayGetCount(sources);
    for (CFIndex i = 0; i < count; ++i) {
        CFTypeRef source = CFArrayGetValueAtIndex(sources, i);
        if (!source) {
            continue;
        }
        CFDictionaryRef desc = IOPSGetPowerSourceDescription(blob, source);
        if (!desc) {
            continue;
        }
        CFTypeRef ptype = CFDictionaryGetValue(desc, CFSTR(kIOPSTypeKey));
        if (ptype && CFGetTypeID(ptype) == CFStringGetTypeID() &&
            CFEqual(ptype, CFSTR(kIOPSInternalBatteryType))) {
            found = 1;
            break;
        }
    }

    CFRelease(sources);
    CFRelease(blob);
    return found;
}

typedef void (*ns_host_power_callback_t)(int will_sleep, void *ctx);

typedef struct {
    io_connect_t root_port;
    ns_host_power_callback_t callback;
    void *ctx;
} ns_host_power_watch_state_t;

static void ns_host_power_iokit_callback(void *refcon, io_service_t service,
                                         uint32_t message_type, void *message_arg) {
    (void)service;
    ns_host_power_watch_state_t *st = (ns_host_power_watch_state_t *)refcon;
    if (!st) {
        return;
    }
    switch (message_type) {
    case kIOMessageCanSystemSleep:
        IOAllowPowerChange(st->root_port, (long)message_arg);
        break;
    case kIOMessageSystemWillSleep:
        if (st->callback) {
            st->callback(1, st->ctx);
        }
        IOAllowPowerChange(st->root_port, (long)message_arg);
        break;
    case kIOMessageSystemHasPoweredOn:
        if (st->callback) {
            st->callback(0, st->ctx);
        }
        break;
    default:
        break;
    }
}

static void *ns_host_power_watch_thread(void *arg) {
    ns_host_power_watch_state_t *st = (ns_host_power_watch_state_t *)arg;
    IONotificationPortRef notify_port = NULL;
    io_object_t notifier = MACH_PORT_NULL;
    st->root_port = IORegisterForSystemPower(
        st, &notify_port, ns_host_power_iokit_callback, &notifier);
    if (st->root_port == MACH_PORT_NULL || !notify_port) {
        free(st);
        return NULL;
    }
    CFRunLoopAddSource(CFRunLoopGetCurrent(),
                       IONotificationPortGetRunLoopSource(notify_port),
                       kCFRunLoopDefaultMode);
    CFRunLoopRun();
    IODeregisterForSystemPower(&notifier);
    IONotificationPortDestroy(notify_port);
    IOServiceClose(st->root_port);
    free(st);
    return NULL;
}

int ns_host_power_watch_start(ns_host_power_callback_t callback, void *ctx) {
    if (!callback) {
        return -1;
    }
    ns_host_power_watch_state_t *st =
        (ns_host_power_watch_state_t *)calloc(1, sizeof(*st));
    if (!st) {
        return -1;
    }
    st->callback = callback;
    st->ctx = ctx;
    pthread_t th;
    if (pthread_create(&th, NULL, ns_host_power_watch_thread, st) != 0) {
        free(st);
        return -1;
    }
    pthread_detach(th);
    return 0;
}
#else
int ns_host_has_internal_battery(void) {
    return 0;
}

int ns_host_power_watch_start(void (*callback)(int will_sleep, void *ctx), void *ctx) {
    (void)callback;
    (void)ctx;
    return 0;
}
#endif
