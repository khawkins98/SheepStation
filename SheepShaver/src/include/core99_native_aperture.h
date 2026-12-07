#ifndef NEWSHEEP_CORE99_NATIVE_APERTURE_H
#define NEWSHEEP_CORE99_NATIVE_APERTURE_H

#include <stdint.h>

namespace newsheep { namespace core99 {

// Declared NewSheep wiring, not evidence of a historical Sawtooth mirror.
static const uint32_t kNativeBankBase = 0xff004000u;
static const uint32_t kNativeBankSize = 0x4000u;
static const uint32_t kCompatibilityBase = 0xff000000u;
static const uint32_t kCompatibilitySize = 0x01000000u;

struct NativeDevice {
	NativeDevice() : opaque(0), supports(0), read(0), write(0) {}
	void *opaque;
	// Chip-relative offset (4000..7fff), architectural big-endian scalar.
	// supports is pure; a false read/write is a fatal endpoint failure, never
	// permission to retry an operation that may already have changed the chip.
	bool (*supports)(void *, uint32_t, unsigned, bool);
	bool (*read)(void *, uint32_t, unsigned, uint64_t *);
	bool (*write)(void *, uint32_t, unsigned, uint64_t);
};

// Private physical-endpoint receipt. It proves current aperture ownership only;
// DR/PR/BAT/PTE permission belongs to the canonical data transaction beforehand.
class NativeSpan {
public:
	NativeSpan() : owner_(0), generation_(0), registry_generation_(0),
	               pa_(0), width_(0), write_(false) {}
private:
	friend class NativeAperture;
	const void *owner_;
	uint64_t generation_;
	uint64_t registry_generation_;
	uint32_t pa_;
	uint8_t width_;
	bool write_;
};

enum class FaultDisposition { Outside, RequiresCpuThreadRoute, RefusedRealm };

class NativeAperture {
public:
	NativeAperture();
	// Platform owner only, while CPU execution is stopped: attest the actual
	// acquired WAVE1 RW reservation, never a ROM/logical alias or arbitrary RAM.
	// This records ownership without protecting or publishing anything.
	bool configure_backing(uintptr_t host, uint32_t guest_base,
	                       uint32_t size, uint32_t host_page_size);
	// All lifecycle calls are init/teardown-thread-only with CPU execution
	// stopped, like MMIO registry updates; they are not concurrent APIs.
	// No environment/default enablement. The callback owner must outlive a
	// successful disable/reset; mutation during a callback is refused.
	// Global production aperture cannot activate without a stopped-CPU engine
	// barrier. The barrier must drop both compiler caches, chains and MMIO sites.
	bool set_execution_barrier(bool (*barrier)());
	bool enable(const NativeDevice &device);
	bool disable();
	bool reset();
	bool active() const { return active_; }
	bool configured() const { return host_ != 0; }
	uint64_t generation() const { return generation_; }
	bool intersects(uint32_t pa, unsigned width) const;
	bool capture(uint32_t pa, unsigned width, bool write, NativeSpan *out);
	bool current(const NativeSpan &span) const;
	bool read(const NativeSpan &span, uint64_t *out);
	bool write(const NativeSpan &span, uint64_t value);
	// Never performs I/O or advances a faulting instruction. Only the attested
	// physical host view can identify a candidate for a later CPU-thread retry;
	// an alternate/unknown realm cannot acquire authority by numeric truncation.
	FaultDisposition fault_disposition(uintptr_t host_address,
	                                   uintptr_t live_base) const;

private:
	NativeAperture(const NativeAperture &) = delete;
	NativeAperture &operator=(const NativeAperture &) = delete;
	bool valid_span(uint32_t pa, unsigned width) const;
	uintptr_t host_;
	uint64_t generation_;
	bool active_;
	bool busy_;
	NativeDevice device_;
	bool (*execution_barrier_)();
};

// The physical endpoint is deliberately absent from MMIOBusRegister and its
// EA-first legacy classifiers. Only the translated live backend consumes it.
NativeAperture &native_aperture();

// Process-lifetime platform policy, not guest translation or a host-map oracle.
// Coarse DBAT mappings have no teardown proof (including partial attempts), so
// late activation refuses. Once active, revocation is teardown-only: resuming
// the old direct engine would require reconstructing aliases from live BATs.
// Startup 68k/EMU views are separate owners and never recorded or unmapped here.
class NativeEngineOwnership {
public:
	NativeEngineOwnership() : coarse_alias_attempted_(false), teardown_(false) {}
	void note_coarse_alias_attempt() { coarse_alias_attempted_ = true; }
	void begin_teardown() { teardown_ = true; }
	bool transition_allowed(bool currently_active) const {
		return currently_active ? teardown_ : !teardown_ && !coarse_alias_attempted_;
	}
private:
	bool coarse_alias_attempted_;
	bool teardown_;
};
NativeEngineOwnership &native_engine_ownership();

} }
#endif
