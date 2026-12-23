#ifndef NEWSHEEP_NVRAM_OFCI_BRIDGE_H
#define NEWSHEEP_NVRAM_OFCI_BRIDGE_H
#include "nvram_durable_flash.h"
#include "openfirmware_ci.h"
#include <algorithm>
#include <cstdlib>
#include <new>
#include <type_traits>

namespace ns_nvram {
/* Borrowed adapter, no Store or executor ownership. The caller drains OF and
 * persistence before destroying bridge/owner; native seal requires BOTH the
 * context's can_seal and the durable owner's seal_firmware. In particular a
 * no-op delivery failure has no ticket with which to fault DurableFlash. */
class OfNvramBridge {
    DurableFlash &owner_;
    struct Write {
        DurableFlash::FirmwareTicket ticket;
        typename std::aligned_storage<sizeof(DurableFlash::FirmwareReceipt),
            alignof(DurableFlash::FirmwareReceipt)>::type storage;
        bool received=false;
        DurableFlash::FirmwareReceipt *receipt() {
            return reinterpret_cast<DurableFlash::FirmwareReceipt *>(&storage);
        }
        ~Write() { if(received) receipt()->~FirmwareReceipt(); }
    };
    static OfNvramBridge &self(void *p) { return *static_cast<OfNvramBridge *>(p); }
    static int snapshot(void *p,uint8_t *out) noexcept {
        try {
            Bytes logical;
            Error e=self(p).owner_.firmware_snapshot(logical);
            if(e==Error::ok) std::copy(logical.begin(),logical.end(),out);
            return (int)e;
        } catch (...) { return (int)Error::indeterminate; }
    }
    static int prepare(void *p,uint32_t offset,const uint8_t *bytes,size_t n,void **out) noexcept {
        // Allocate the receipt slot before any durability; publication never
        // needs an allocation after commit. Empty input may have a null pointer.
        try {
        std::unique_ptr<Write> w(new Write);
        Bytes patch; if(n) patch.assign(bytes,bytes+n);
        Error e=self(p).owner_.prepare_firmware_write(offset,patch,w->ticket);
        if(e!=Error::ok) return (int)e;
        *out=w->ticket?w.release():NULL;
        return 0;
        } catch (...) { return (int)Error::indeterminate; }
    }
    static void *persist(void *p,void *ticket) noexcept {
        Write *w=static_cast<Write *>(ticket);
        try {
            new (&w->storage) DurableFlash::FirmwareReceipt(self(p).owner_.persist_firmware(w->ticket));
            w->received=true;return w;
        } catch (...) { abort(); } // postrename uncertainty: never ordinary retry
    }
    static int finish(void *p,void *receipt) noexcept {
        Write *w=static_cast<Write *>(receipt);
        return (int)self(p).owner_.finish_firmware(*w->receipt());
    }
    static int acknowledge(void *p,void *ticket,bool delivered) noexcept {
        return (int)self(p).owner_.acknowledge_firmware(static_cast<Write *>(ticket)->ticket,delivered);
    }
    static void dispose(void *,void *ticket,void *) noexcept { delete static_cast<Write *>(ticket); }
public:
    explicit OfNvramBridge(DurableFlash &owner):owner_(owner) {}
    OfNvramBridge(const OfNvramBridge &)=delete;
    OfNvramBridge &operator=(const OfNvramBridge &)=delete;
    of_nvram_backend callbacks(void *executor,void (*execute)(void *,void (*)(void *),void *)) {
        return {this,snapshot,prepare,persist,finish,acknowledge,dispose,executor,execute};
    }
};
}
#endif
