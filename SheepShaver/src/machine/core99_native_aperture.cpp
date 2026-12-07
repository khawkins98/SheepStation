#include "core99_native_aperture.h"
#include "mmio_bus.h"
#include <sys/mman.h>
#include <unistd.h>

namespace newsheep { namespace core99 {

NativeEngineOwnership &native_engine_ownership()
{
	static NativeEngineOwnership ownership;
	return ownership;
}

static bool s_native_engine_active = false;

NativeAperture::NativeAperture()
	: host_(0), generation_(1), active_(false), busy_(false), device_(), execution_barrier_(0) {}

bool NativeAperture::configure_backing(uintptr_t host, uint32_t guest_base,
	                                 uint32_t size, uint32_t page)
{
	// Do not round a device page into unrelated WAVE1 compatibility bytes. A
	// larger/non-power-of-two host page cannot represent this declared carve.
	if (host_ || busy_ || !host || guest_base != kCompatibilityBase ||
	    size != kCompatibilitySize || page != sysconf(_SC_PAGESIZE) ||
	    !page || (page & (page - 1u)) ||
	    page > kNativeBankSize || host % page || kNativeBankBase % page ||
	    kNativeBankSize % page || host > UINTPTR_MAX - size)
		return false;
	host_ = host;
	++generation_;
	return true;
}

bool NativeAperture::set_execution_barrier(bool (*barrier)())
{
	if (active_ || busy_) return false;
	execution_barrier_ = barrier;
	return true;
}

bool NativeAperture::enable(const NativeDevice &device)
{
	if (!host_ || active_ || busy_ || !device.supports ||
	    !device.read || !device.write ||
	    MMIOBusSpanIntersects(kNativeBankBase, kNativeBankSize) ||
	    MMIOApertureSpanInRange(kNativeBankBase, kNativeBankSize))
		return false;
	// Stopped CPU: evict code compiled under the old policy before protection
	// or publication. A failed barrier cannot leave a half-published device.
	if ((this == &native_aperture() && !execution_barrier_) ||
	    (execution_barrier_ && !execution_barrier_())) return false;
	// Preserve the borrowed backing and its bytes. PROT_NONE prevents legacy
	// direct JIT access from silently reading zeros or writing flash commands to
	// compatibility RAM. It does not itself authorize a fault-handler bus call.
	if (mprotect(reinterpret_cast<void *>(host_ + 0x4000u),
	             kNativeBankSize, PROT_NONE) != 0)
		return false;
	device_ = device;
	++generation_;
	active_ = true;
	if (this == &native_aperture())
		s_native_engine_active = true;
	return true;
}

bool NativeAperture::disable()
{
	if (busy_) return false;
	if (!active_) return true;
	if ((this == &native_aperture() && !execution_barrier_) ||
	    (execution_barrier_ && !execution_barrier_())) return false;
	// Invalidate pending receipts even on a failed protection change. Failure
	// retains the live owner and protected page, so callers cannot destroy the
	// callback owner under a falsely successful disable.
	++generation_;
	if (mprotect(reinterpret_cast<void *>(host_ + 0x4000u),
	             kNativeBankSize, PROT_READ | PROT_WRITE) != 0)
		return false;
	active_ = false;
	if (this == &native_aperture())
		s_native_engine_active = false;
	device_ = NativeDevice();
	return true;
}

bool NativeAperture::reset()
{
	if (!disable()) return false;
	host_ = 0;
	++generation_;
	return true;
}

bool NativeAperture::valid_span(uint32_t pa, unsigned width) const
{
	return (width == 1 || width == 2 || width == 4 || width == 8) &&
	       (pa & (width - 1u)) == 0 && pa >= kNativeBankBase &&
	       static_cast<uint64_t>(pa) + width <=
	           static_cast<uint64_t>(kNativeBankBase) + kNativeBankSize;
}

bool NativeAperture::intersects(uint32_t pa, unsigned width) const
{
	return active_ && width && pa < static_cast<uint64_t>(kNativeBankBase) +
	       kNativeBankSize && static_cast<uint64_t>(pa) + width > kNativeBankBase;
}

bool NativeAperture::capture(uint32_t pa, unsigned width, bool write,
	                       NativeSpan *out)
{
	if (!out) return false;
	*out = NativeSpan();
	if (!active_ || busy_ || !valid_span(pa, width) ||
	    MMIOBusSpanIntersects(kNativeBankBase, kNativeBankSize) ||
	    MMIOApertureSpanInRange(kNativeBankBase, kNativeBankSize)) return false;
	const uint64_t registry = MMIOBusRegistryGeneration();
	// Even the support query cannot re-enter lifecycle mutation or dispatch.
	busy_ = true;
	const bool supported = device_.supports(device_.opaque,
	    pa - kCompatibilityBase, width, write);
	busy_ = false;
	if (!supported || registry != MMIOBusRegistryGeneration()) return false;
	out->owner_ = this;
	out->generation_ = generation_;
	out->registry_generation_ = registry;
	out->pa_ = pa;
	out->width_ = static_cast<uint8_t>(width);
	out->write_ = write;
	return true;
}

bool NativeAperture::current(const NativeSpan &span) const
{
	return active_ && !busy_ && span.owner_ == this &&
	       span.generation_ == generation_ &&
	       span.registry_generation_ == MMIOBusRegistryGeneration() &&
	       // The legacy direct-aperture registry does not advance the trapped
	       // registry epoch. Recheck actual ownership too: an unchanged number
	       // alone must not let a pending receipt outlive a new overlapping map.
	       !MMIOBusSpanIntersects(kNativeBankBase, kNativeBankSize) &&
	       !MMIOApertureSpanInRange(kNativeBankBase, kNativeBankSize) &&
	       valid_span(span.pa_, span.width_);
}

bool NativeAperture::read(const NativeSpan &span, uint64_t *out)
{
	if (!out || span.write_ || !current(span)) return false;
	busy_ = true;
	const bool ok = device_.read(device_.opaque,
	    span.pa_ - kCompatibilityBase, span.width_, out);
	busy_ = false;
	return ok;
}

bool NativeAperture::write(const NativeSpan &span, uint64_t value)
{
	if (!span.write_ || !current(span)) return false;
	busy_ = true;
	const bool ok = device_.write(device_.opaque,
	    span.pa_ - kCompatibilityBase, span.width_, value);
	busy_ = false;
	return ok;
}

FaultDisposition NativeAperture::fault_disposition(uintptr_t addr,
	                                              uintptr_t base) const
{
	if (!active_) return FaultDisposition::Outside;
	// The physical base is derived from the platform's attested reservation,
	// not a caller's alleged guest address. No logical/EMU alias is borrowed.
	if (host_ < kCompatibilityBase || base != host_ - kCompatibilityBase)
		return FaultDisposition::RefusedRealm;
	if (addr < host_ + 0x4000u || addr >= host_ + 0x8000u)
		return FaultDisposition::Outside;
	return FaultDisposition::RequiresCpuThreadRoute;
}

NativeAperture &native_aperture()
{
	static NativeAperture aperture;
	return aperture;
}

} }

extern "C" bool ns_core99_native_engine_active()
{
	return newsheep::core99::s_native_engine_active;
}
