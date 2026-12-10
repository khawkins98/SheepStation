#include <stdint.h>

#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/ps/IOPSKeys.h>
#include <IOKit/ps/IOPowerSources.h>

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
#else
int ns_host_has_internal_battery(void) {
    return 0;
}
#endif
