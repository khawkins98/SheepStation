#ifndef NS_NVRAM_NATIVE_BRIDGE_H
#define NS_NVRAM_NATIVE_BRIDGE_H
#include "core99_native_aperture.h"
#include "nvram_durable_flash.h"
#include <memory>
namespace ns_nvram {
// Borrowed owner must outlive callbacks AND worker. This class does not enable
// the aperture, seal firmware, install dispatcher hooks or own the Store lock.
// Every public call and device callback is serialized on the owner CPU lane;
// counts is not a concurrent observer and the callback guard is not a mutex.
class NativeFlashBridge {
public:
    enum class Pump { idle, pending, completed, device_error, fatal };
    struct Counts {
        uint64_t reads=0, writes=0, ignored_busy=0, submitted=0, durable=0, failed=0;
    };
    explicit NativeFlashBridge(DurableFlash &owner);
    ~NativeFlashBridge();
    NativeFlashBridge(const NativeFlashBridge &)=delete;
    NativeFlashBridge &operator=(const NativeFlashBridge &)=delete;
    newsheep::core99::NativeDevice device();
    // supports is geometry/capability only and admits healthy firmware preflight.
    // Only the engine's authenticated physical-access hook may seal; actual
    // read/write before native ownership refuses and faults this bridge.
    // Owning CPU lane OUTSIDE aperture callbacks/locks, at a dispatcher boundary.
    // No file I/O or executor wait. Only this lane may prepare/finish the model.
    Pump pump();
    Counts counts() const;
    // Stop CPU and detach callbacks first. Drain/join this worker before owner
    // close. False reports unresolved suspended work or ANY failed durability
    // in this session (including errors already consumed by pump), not a
    // clean stop. An unresolved suspend retains the live bridge for explicit
    // owner action; destructor refuses to silently discard it.
    bool shutdown();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
#endif
