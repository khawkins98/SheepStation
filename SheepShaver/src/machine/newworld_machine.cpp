#include <stdio.h>
#include <string.h>

#include "newworld_machine.h"
#include "machine_profile.h"
#include "device_state_codec.h"
#include "../include/native_pointer_trace.h"
#include "event_sched.h"

#include <stdlib.h>

static const uint32_t kSccCore99Base = 0xF3012000u;
static const uint32_t kViaCore99Base = 0xF3016000u;
static const uint32_t kMacioCore99Base = 0xF3000000u;
static const uint32_t kMacioCore99Span = 0x00080000u;
static const uint32_t kUniNorthCore99Base = 0xF8000000u;
static const uint32_t kUniNorthCore99Span = 0x00001000u;

// Clean-room Core99 UniNorth system controller register model (Big-Endian 32-bit,
// per Linux arch/powerpc/include/asm/uninorth.h and CORE99-MACHINE-DESCRIPTION.md).
// Bounded to the single-CPU Core99 contract (#329); CPU1 flags stay clear and
// no AGP GART or host memory remap side effects are implied.
static const uint32_t kUniNRegVersion     = 0x0000u;
static const uint32_t kUniNRegClockCntl   = 0x0020u;
static const uint32_t kUniNRegArbCtrl     = 0x0040u;
static const uint32_t kUniNRegCpuNumber   = 0x0050u;
static const uint32_t kUniNRegHwInitState = 0x0070u;

struct Core99UniNorthState {
	uint32_t regs[kUniNorthCore99Span / 4u];
	uint64_t reads, writes;
	uint64_t version_reads, clock_reads, clock_writes;
	uint64_t arb_reads, arb_writes, cpu_num_reads;
	uint64_t hwinit_reads, hwinit_writes, other_reads, other_writes;
};

struct Core99GpioWriteEvent {
	uint8_t off;
	uint8_t val;
};

struct Core99GpioStats {
	uint64_t reads, writes;
	uint64_t soft_reset_writes, tb_enable_writes, cpu_int_en_writes;
	uint64_t levels_reads;
	uint8_t last_soft_reset, last_tb_enable, last_cpu_int_en;
	uint32_t trace_count;
	Core99GpioWriteEvent trace[16];
};

static Core99UniNorthState s_uninorth;
static Core99GpioStats s_core99_gpio_stats;
static bool s_core99_report_registered = false;

static void Core99UniNorthReset(Core99UniNorthState *u)
{
	memset(u, 0, sizeof(*u));
	u->regs[kUniNRegVersion >> 2]     = 0x00000007u; // UNI_N_VERSION_10A
	u->regs[kUniNRegClockCntl >> 2]   = 0x00000007u; // PCI | GMAC | FW clocks enabled
	u->regs[kUniNRegHwInitState >> 2] = 0x00000002u; // UNI_N_HWINIT_STATE_RUNNING (CPU0)
	// UNI_N_CPU_NUMBER (+0x50) remains 0 (CPU 0).
}

static uint64_t Core99UniNorthRead(void *opaque, uint32_t addr, unsigned size)
{
	Core99UniNorthState *u = static_cast<Core99UniNorthState *>(opaque);
	if (!u || addr < kUniNorthCore99Base)
		return 0;
	const uint32_t off = addr - kUniNorthCore99Base;
	if (off >= kUniNorthCore99Span || (size != 1u && size != 2u && size != 4u))
		return 0xFFFFFFFFu;
	const uint32_t word_off = off & ~3u;
	const uint32_t lane = off & 3u;
	if (lane + size > 4u)
		return 0xFFFFFFFFu;

	__atomic_add_fetch(&u->reads, 1u, __ATOMIC_RELAXED);
	switch (word_off) {
	case kUniNRegVersion:     __atomic_add_fetch(&u->version_reads, 1u, __ATOMIC_RELAXED); break;
	case kUniNRegClockCntl:   __atomic_add_fetch(&u->clock_reads, 1u, __ATOMIC_RELAXED); break;
	case kUniNRegArbCtrl:     __atomic_add_fetch(&u->arb_reads, 1u, __ATOMIC_RELAXED); break;
	case kUniNRegCpuNumber:   __atomic_add_fetch(&u->cpu_num_reads, 1u, __ATOMIC_RELAXED); break;
	case kUniNRegHwInitState: __atomic_add_fetch(&u->hwinit_reads, 1u, __ATOMIC_RELAXED); break;
	default:                  __atomic_add_fetch(&u->other_reads, 1u, __ATOMIC_RELAXED); break;
	}

	const uint32_t word = __atomic_load_n(&u->regs[word_off >> 2], __ATOMIC_RELAXED);
	const unsigned shift = (4u - size - lane) * 8u;
	const uint32_t mask = (size == 4u) ? 0xFFFFFFFFu : ((1u << (size * 8u)) - 1u);
	return (word >> shift) & mask;
}

static void Core99UniNorthWrite(void *opaque, uint32_t addr, unsigned size, uint64_t value)
{
	Core99UniNorthState *u = static_cast<Core99UniNorthState *>(opaque);
	if (!u || addr < kUniNorthCore99Base)
		return;
	const uint32_t off = addr - kUniNorthCore99Base;
	if (off >= kUniNorthCore99Span || (size != 1u && size != 2u && size != 4u))
		return;
	const uint32_t word_off = off & ~3u;
	const uint32_t lane = off & 3u;
	if (lane + size > 4u)
		return;

	__atomic_add_fetch(&u->writes, 1u, __ATOMIC_RELAXED);
	switch (word_off) {
	case kUniNRegClockCntl:   __atomic_add_fetch(&u->clock_writes, 1u, __ATOMIC_RELAXED); break;
	case kUniNRegArbCtrl:     __atomic_add_fetch(&u->arb_writes, 1u, __ATOMIC_RELAXED); break;
	case kUniNRegHwInitState: __atomic_add_fetch(&u->hwinit_writes, 1u, __ATOMIC_RELAXED); break;
	default:                  __atomic_add_fetch(&u->other_writes, 1u, __ATOMIC_RELAXED); break;
	}

	// Read-only hardware identity / CPU-index registers ignore guest writes.
	if (word_off == kUniNRegVersion || word_off == kUniNRegCpuNumber)
		return;

	const unsigned shift = (4u - size - lane) * 8u;
	const uint32_t field_mask = (size == 4u) ? 0xFFFFFFFFu : ((1u << (size * 8u)) - 1u);
	uint32_t word = u->regs[word_off >> 2];
	word = (word & ~(field_mask << shift)) | (((uint32_t)value & field_mask) << shift);
	__atomic_store_n(&u->regs[word_off >> 2], word, __ATOMIC_RELAXED);
}

static MMIODevice s_uninorth_mmio = {
	"uni-north", &s_uninorth, Core99UniNorthRead, Core99UniNorthWrite, NULL
};

static uint64_t Core99GPIORead(void *opaque, uint32_t addr, unsigned size)
{
	__atomic_add_fetch(&s_core99_gpio_stats.reads, 1u, __ATOMIC_RELAXED);
	if (addr >= KEYLARGO_GPIO_BASE && addr - KEYLARGO_GPIO_BASE < 8u)
		__atomic_add_fetch(&s_core99_gpio_stats.levels_reads, 1u, __ATOMIC_RELAXED);
	return KeyLargoGPIORead(opaque, addr, size);
}

static void Core99GPIOWrite(void *opaque, uint32_t addr, unsigned size, uint64_t value)
{
	__atomic_add_fetch(&s_core99_gpio_stats.writes, 1u, __ATOMIC_RELAXED);
	for (unsigned i = 0; i < size && i < 8u; ++i) {
		const uint32_t a = addr + i;
		if (a < KEYLARGO_GPIO_BASE)
			continue;
		const uint32_t macio_off = 0x50u + (a - KEYLARGO_GPIO_BASE);
		const unsigned shift = (size > 1u) ? ((size - 1u - i) * 8u) : 0u;
		const uint8_t b = (uint8_t)((value >> shift) & 0xffu);
		if (macio_off == 0x5bu || macio_off == 0x5cu) {
			__atomic_add_fetch(&s_core99_gpio_stats.soft_reset_writes, 1u, __ATOMIC_RELAXED);
			__atomic_store_n(&s_core99_gpio_stats.last_soft_reset, b, __ATOMIC_RELAXED);
		} else if (macio_off == 0x73u) {
			__atomic_add_fetch(&s_core99_gpio_stats.tb_enable_writes, 1u, __ATOMIC_RELAXED);
			__atomic_store_n(&s_core99_gpio_stats.last_tb_enable, b, __ATOMIC_RELAXED);
		} else if (macio_off == 0x74u) {
			__atomic_add_fetch(&s_core99_gpio_stats.cpu_int_en_writes, 1u, __ATOMIC_RELAXED);
			__atomic_store_n(&s_core99_gpio_stats.last_cpu_int_en, b, __ATOMIC_RELAXED);
		}
		const uint32_t idx = __atomic_fetch_add(&s_core99_gpio_stats.trace_count, 1u, __ATOMIC_RELAXED);
		if (idx < 16u) {
			s_core99_gpio_stats.trace[idx].off = (uint8_t)macio_off;
			s_core99_gpio_stats.trace[idx].val = b;
		}
	}
	KeyLargoGPIOWrite(opaque, addr, size, value);
}

static void Core99G4AtexitReport(void)
{
	if (!MachineExperimentalCore99G4Enabled())
		return;
	fprintf(stderr,
	        "[CORE99-UNIN] reads=%llu writes=%llu version_r=%llu "
	        "clock_rw=%llu/%llu(0x%08x) arb_rw=%llu/%llu(0x%08x) "
	        "cpu_num_r=%llu hwinit_rw=%llu/%llu(0x%08x) other_rw=%llu/%llu\n",
	        (unsigned long long)__atomic_load_n(&s_uninorth.reads, __ATOMIC_RELAXED),
	        (unsigned long long)__atomic_load_n(&s_uninorth.writes, __ATOMIC_RELAXED),
	        (unsigned long long)__atomic_load_n(&s_uninorth.version_reads, __ATOMIC_RELAXED),
	        (unsigned long long)__atomic_load_n(&s_uninorth.clock_reads, __ATOMIC_RELAXED),
	        (unsigned long long)__atomic_load_n(&s_uninorth.clock_writes, __ATOMIC_RELAXED),
	        __atomic_load_n(&s_uninorth.regs[kUniNRegClockCntl >> 2], __ATOMIC_RELAXED),
	        (unsigned long long)__atomic_load_n(&s_uninorth.arb_reads, __ATOMIC_RELAXED),
	        (unsigned long long)__atomic_load_n(&s_uninorth.arb_writes, __ATOMIC_RELAXED),
	        __atomic_load_n(&s_uninorth.regs[kUniNRegArbCtrl >> 2], __ATOMIC_RELAXED),
	        (unsigned long long)__atomic_load_n(&s_uninorth.cpu_num_reads, __ATOMIC_RELAXED),
	        (unsigned long long)__atomic_load_n(&s_uninorth.hwinit_reads, __ATOMIC_RELAXED),
	        (unsigned long long)__atomic_load_n(&s_uninorth.hwinit_writes, __ATOMIC_RELAXED),
	        __atomic_load_n(&s_uninorth.regs[kUniNRegHwInitState >> 2], __ATOMIC_RELAXED),
	        (unsigned long long)__atomic_load_n(&s_uninorth.other_reads, __ATOMIC_RELAXED),
	        (unsigned long long)__atomic_load_n(&s_uninorth.other_writes, __ATOMIC_RELAXED));
	fprintf(stderr,
	        "[CORE99-GPIO] reads=%llu writes=%llu soft_reset_w=%llu(0x%02x) "
	        "tb_enable_w=%llu(0x%02x) cpu_int_en_w=%llu(0x%02x) levels_r=%llu",
	        (unsigned long long)__atomic_load_n(&s_core99_gpio_stats.reads, __ATOMIC_RELAXED),
	        (unsigned long long)__atomic_load_n(&s_core99_gpio_stats.writes, __ATOMIC_RELAXED),
	        (unsigned long long)__atomic_load_n(&s_core99_gpio_stats.soft_reset_writes, __ATOMIC_RELAXED),
	        (unsigned)__atomic_load_n(&s_core99_gpio_stats.last_soft_reset, __ATOMIC_RELAXED),
	        (unsigned long long)__atomic_load_n(&s_core99_gpio_stats.tb_enable_writes, __ATOMIC_RELAXED),
	        (unsigned)__atomic_load_n(&s_core99_gpio_stats.last_tb_enable, __ATOMIC_RELAXED),
	        (unsigned long long)__atomic_load_n(&s_core99_gpio_stats.cpu_int_en_writes, __ATOMIC_RELAXED),
	        (unsigned)__atomic_load_n(&s_core99_gpio_stats.last_cpu_int_en, __ATOMIC_RELAXED),
	        (unsigned long long)__atomic_load_n(&s_core99_gpio_stats.levels_reads, __ATOMIC_RELAXED));
	const uint32_t tc = __atomic_load_n(&s_core99_gpio_stats.trace_count, __ATOMIC_RELAXED);
	const uint32_t shown = tc < 16u ? tc : 16u;
	if (shown > 0u) {
		fprintf(stderr, " writes_trace=");
		for (uint32_t i = 0; i < shown; ++i)
			fprintf(stderr, "%s0x%02x:0x%02x", i ? "," : "",
			        (unsigned)s_core99_gpio_stats.trace[i].off,
			        (unsigned)s_core99_gpio_stats.trace[i].val);
	}
	fprintf(stderr, "\n");
	fflush(stderr);
}
static const uint64_t kDisplayVblCadenceNs = 16625000ull;
static const uint64_t kAwacsServiceCadenceNs = AWACS_SERVICE_MS * 1000000ull;
static const uint64_t kUsbHidCadenceNs = 100000000ull;
static const uint64_t kUsbFrameCadenceNs = 1000000ull;
static const uint64_t kUsbActiveFrameNs = kUsbFrameCadenceNs;  /* 1 ms (1 kHz) */
static const uint64_t kUsbQuietCapturedNs = 10000000ull;       /* 10 ms (~100 Hz) */
static const uint64_t kUsbQuietUncapturedNs = 16000000ull;     /* 16 ms (~62.5 Hz) */
/* Hold 1 kHz cadence briefly after any activity so mouse drags, double-clicks,
 * closed-loop absolute convergence, and enumeration bursts stay at full rate. */
static const uint32_t kUsbQuietHoldFrames = 20u;

NewWorldMachine::NewWorldMachine()
{
	memset(&scc_, 0, sizeof(scc_));
	memset(&via_, 0, sizeof(via_));
	memset(&cuda_, 0, sizeof(cuda_));
	memset(&pmu_, 0, sizeof(pmu_));
	memset(&gpio_, 0, sizeof(gpio_));
	memset(&adb_, 0, sizeof(adb_));
	memset(&openpic_, 0, sizeof(openpic_));
	memset(&usb_ohci_, 0, sizeof(usb_ohci_));
	memset(&usb_hid_mouse_, 0, sizeof(usb_hid_mouse_));
	memset(&usb_hid_gamepad_, 0, sizeof(usb_hid_gamepad_));
	usb_hid_gamepad_init(&usb_hid_gamepad_);
	memset(&usb_mass_storage_, 0, sizeof(usb_mass_storage_));
	memset(&usb_mass_storage_backend_, 0, sizeof(usb_mass_storage_backend_));
	memset(&display_, 0, sizeof(display_));
	memset(&ata_, 0, sizeof(ata_));
	memset(&atapi_, 0, sizeof(atapi_));
	memset(&ata_dbdma_, 0, sizeof(ata_dbdma_));
	memset(&ata_backend_, 0, sizeof(ata_backend_));
	memset(&ata_slave_backend_, 0, sizeof(ata_slave_backend_));
	memset(&shared_atapi_backend_, 0, sizeof(shared_atapi_backend_));
	memset(&standalone_atapi_backend_, 0, sizeof(standalone_atapi_backend_));
	memset(storage_backend_generations_, 0, sizeof(storage_backend_generations_));
	ata_backend_open_ = false;
	ata_slave_backend_open_ = false;
	shared_atapi_backend_open_ = false;
	standalone_atapi_backend_open_ = false;
	usb_mass_storage_backend_open_ = false;
	core_configured_ = false;
	core_openpic_enabled_ = false;
	memset(&core_config_, 0, sizeof(core_config_));
	storage_configured_ = false;
	usb_configured_ = false;
	usb_mmio_registration_attempted_ = false;
	usb_hid_ready_ticks_ = 0;
	usb_hid_mouse_connected_ = false;
	usb_hid_gamepad_ready_ticks_ = 0;
	usb_hid_gamepad_connected_ = false;
	usb_hid_gamepad_host_present_ = false;
	usb_mass_storage_ready_ticks_ = 0;
	usb_mass_storage_connected_ = false;
	display_configured_ = false;
	display_configuration_set_ = false;
	display_mmio_registration_attempted_ = false;
	producers_configured_ = false;
	producers_running_ = false;
	producer_generation_.store(0, std::memory_order_relaxed);
	memset(&producer_config_, 0, sizeof(producer_config_));
	runtime_configured_ = false;
	memset(&runtime_config_, 0, sizeof(runtime_config_));
	display_vbl_timer_ = 0;
	usb_hid_timer_ = 0;
	usb_frame_timer_ = 0;
	usb_frame_period_ns_ = kUsbActiveFrameNs;
	usb_quiet_hold_frames_ = kUsbQuietHoldFrames;
	usb_quiet_entries_ = 0;
	usb_quiet_ticks_ = 0;
	usb_active_ticks_ = 0;
	usb_hid_timer_retired_ = false;
	display_vbl_deadline_ns_ = 0;
	usb_hid_deadline_ns_ = 0;
	usb_frame_deadline_ns_ = 0;
	core_mmio_registration_attempted_ = false;
	storage_mmio_registration_attempted_ = false;
	memset(&storage_config_, 0, sizeof(storage_config_));
	memset(&usb_config_, 0, sizeof(usb_config_));
	memset(&macio_mmio_, 0, sizeof(macio_mmio_));
	memset(&scc_mmio_, 0, sizeof(scc_mmio_));
	memset(&via_mmio_, 0, sizeof(via_mmio_));
	memset(&gpio_mmio_, 0, sizeof(gpio_mmio_));
	memset(&openpic_mmio_, 0, sizeof(openpic_mmio_));
	memset(&ata_mmio_, 0, sizeof(ata_mmio_));
	memset(&ata_dbdma_mmio_, 0, sizeof(ata_dbdma_mmio_));
	memset(&atapi_mmio_, 0, sizeof(atapi_mmio_));
	memset(&usb_mmio_, 0, sizeof(usb_mmio_));
	memset(&display_mmio_, 0, sizeof(display_mmio_));
	ata_backend_path_[0] = '\0';
	ata_slave_backend_path_[0] = '\0';
	shared_atapi_backend_path_[0] = '\0';
	standalone_atapi_backend_path_[0] = '\0';
	usb_mass_storage_backend_path_[0] = '\0';
	DevAwacsReset(&awacs_, AWACS_CORE99_BASE);
	DbdmaReset(&awacs_tx_dbdma_, DBDMA_AWACS_TX_CORE99_BASE);
	DbdmaReset(&awacs_rx_dbdma_, DBDMA_AWACS_RX_CORE99_BASE);
	awacs_configured_ = false;
	awacs_mmio_registration_attempted_ = false;
	memset(&awacs_config_, 0, sizeof(awacs_config_));
	awacs_timer_ = 0;
	awacs_deadline_ns_ = 0;
	memset(&awacs_mmio_, 0, sizeof(awacs_mmio_));
	memset(&awacs_tx_dbdma_mmio_, 0, sizeof(awacs_tx_dbdma_mmio_));
	memset(&awacs_rx_dbdma_mmio_, 0, sizeof(awacs_rx_dbdma_mmio_));
	ati_rage128_.reset(new AtiRage128ProbeDevice());
	AtiRage128ProbeInit(ati_rage128_.get());
	ati_configured_ = false;
	ati_mmio_registration_attempted_ = false;
	memset(&ati_config_, 0, sizeof(ati_config_));
	ati_vblank_timer_ = 0;
	ati_vblank_deadline_ns_ = 0;
	memset(&ati_bar2_mmio_, 0, sizeof(ati_bar2_mmio_));
	memset(&ati_bar1_alias_, 0, sizeof(ati_bar1_alias_));
	memset(&ati_bar1_alias_mmio_, 0, sizeof(ati_bar1_alias_mmio_));
	memset(&gmac_, 0, sizeof(gmac_));
	gmac_configured_ = false;
	gmac_mmio_registration_attempted_ = false;
	memset(&gmac_config_, 0, sizeof(gmac_config_));
	memset(&gmac_mmio_, 0, sizeof(gmac_mmio_));
	memset(&pci_io_abort_mmio_, 0, sizeof(pci_io_abort_mmio_));
	memset(&pci_config_, 0, sizeof(pci_config_));
	memset(&pci_agp_config_, 0, sizeof(pci_agp_config_));
	pci_configured_ = false;
	pci_mmio_registration_attempted_ = false;
	memset(&pci_config_spec_, 0, sizeof(pci_config_spec_));
	memset(&pci_iack_mmio_, 0, sizeof(pci_iack_mmio_));
	memset(&pci_addr_mmio_, 0, sizeof(pci_addr_mmio_));
	memset(&pci_data_mmio_, 0, sizeof(pci_data_mmio_));
	memset(&agp_addr_mmio_, 0, sizeof(agp_addr_mmio_));
	memset(&agp_data_mmio_, 0, sizeof(agp_data_mmio_));
	pci_shared_display_level_ = false;
	pci_shared_usb_level_ = false;
}

NewWorldMachine::~NewWorldMachine() = default;

bool NewWorldMachine::ConfigureAti(const NewWorldAtiConfig &config)
{
	if (ati_configured_)
		return false;
	ati_config_ = config;
	ati_configured_ = true;
	AtiRage128ProbeInit(ati_rage128_.get());
	if (ati_config_.enabled)
		ApplyAtiStaticConfig();
	return true;
}

void NewWorldMachine::ApplyAtiStaticConfig()
{
	AtiRage128ProbeDevice *d = ati_rage128_.get();
	AtiRage128ProbeSetSplitHostdataExecution(d, ati_config_.split_hostdata_execution);
	AtiRage128ProbeSetCoherentApertures(d, ati_config_.coherent_apertures);
	AtiRage128ProbeSetR100Identity(d, ati_config_.r100_identity);
	AtiRage128ProbeSetR100FenceTimeline(d, ati_config_.r100_fence_timeline);
	AtiRage128ProbeSetPpllRefDivWriteback(d, ati_config_.ppll_ref_div_writeback);
	AtiRage128ProbeSetVBlankIRQRegisters(
	    d, ati_config_.vblank_status_enabled || ati_config_.vblank_irq_enabled);
	if (ati_config_.pm4_bind_callbacks)
		ati_config_.pm4_bind_callbacks(d, ati_config_.pm4_bind_opaque);
}

void NewWorldMachine::ResetAti()
{
	if (!ati_configured_ || !ati_config_.enabled)
		return;
	if (ati_config_.pm4_host_reset)
		ati_config_.pm4_host_reset(ati_config_.pm4_host_reset_opaque);
	AtiRage128ProbeReset(ati_rage128_.get());
}

void NewWorldMachine::BindAti()
{
	if (!ati_configured_ || !ati_config_.enabled)
		return;
	if (core_openpic_enabled_ && ati_config_.vblank_irq_enabled) {
		AtiRage128ProbeBindIRQOutput(
		    ati_rage128_.get(),
		    ati_config_.irq_fn ? ati_config_.irq_fn : AtiIRQEdgeThunk,
		    ati_config_.irq_fn ? ati_config_.irq_opaque : this);
	}
	if (ati_config_.cursor_fn)
		AtiRage128ProbeBindCursorOutput(
		    ati_rage128_.get(), ati_config_.cursor_fn, ati_config_.cursor_opaque);
}

bool NewWorldMachine::RegisterAtiMMIO(const NewWorldAtiMMIOConfig &config)
{
	if (ati_mmio_registration_attempted_ || !ati_configured_ || !config.register_region)
		return false;
	if (ati_config_.enabled && (!config.read || !config.write))
		return false;
	ati_mmio_registration_attempted_ = true;
	if (!ati_config_.enabled)
		return true;

	ati_bar2_mmio_ = MMIODevice{ "ati-rage128-bar2-census", ati_rage128_.get(),
	                             config.read, config.write, NULL };
	if (!config.register_region(ATI_RAGE128_BAR2_BASE, ATI_RAGE128_BAR2_SIZE,
	                            MMIO_TRAPPED_SPARSE, &ati_bar2_mmio_))
		return false;
	if (ati_config_.coherent_apertures) {
		const uint32_t io_parent = ati_config_.agp_topology_enabled
			? 0xF0000000u : 0xF2000000u;
		ati_bar1_alias_.alias_base = io_parent + PCI_ATI_DISPLAY_BAR1_BASE;
		ati_bar1_alias_.target_base = ATI_RAGE128_BAR2_BASE;
		ati_bar1_alias_.size = PCI_ATI_DISPLAY_BAR1_SIZE;
		ati_bar1_alias_mmio_ = MMIODevice{ "ati-rage128-bar1-io-alias",
		                                   &ati_bar1_alias_,
		                                   MMIOAliasRead, MMIOAliasWrite, NULL };
		if (!config.register_region(ati_bar1_alias_.alias_base,
		                            ati_bar1_alias_.size,
		                            MMIO_TRAPPED_SPARSE, &ati_bar1_alias_mmio_))
			return false;
	}
	return true;
}

void NewWorldMachine::AtiVBlankTick()
{
	if (ati_configured_ && ati_config_.enabled)
		AtiRage128ProbeVBlankTick(ati_rage128_.get());
}

void NewWorldMachine::QuiesceAti()
{
	if (ati_configured_ && ati_config_.enabled)
		AtiRage128ProbeQuiesce(ati_rage128_.get());
}

void NewWorldMachine::AtiProducerLocked(void *opaque)
{
	ProducerCallbackContext *context =
		static_cast<ProducerCallbackContext *>(opaque);
	NewWorldMachine *machine = context->machine;
	if (machine->producer_generation_.load(std::memory_order_acquire) ==
	    context->generation) {
		if (machine->producer_config_.now_ns) {
			const uint64_t now = machine->producer_config_.now_ns(
				machine->producer_config_.clock_opaque);
			uint64_t next = machine->ati_vblank_deadline_ns_ + kDisplayVblCadenceNs;
			if (next <= now)
				next = now + kDisplayVblCadenceNs;
			machine->ati_vblank_deadline_ns_ = next;
		}
		machine->AtiVBlankTick();
	}
}

void NewWorldMachine::AtiQuiesceLocked(void *opaque)
{
	static_cast<NewWorldMachine *>(opaque)->QuiesceAti();
}

void NewWorldMachine::AtiProducerStopLocked(void *opaque)
{
	NewWorldMachine *machine = static_cast<NewWorldMachine *>(opaque);
	EventScheduler *scheduler = machine->producer_config_.scheduler;
	if (machine->ati_vblank_timer_ && scheduler) {
		scheduler->cancel_event(machine->ati_vblank_timer_);
		machine->ati_vblank_timer_ = 0;
	}
	machine->ati_vblank_deadline_ns_ = 0;
}

bool NewWorldMachine::ConfigureGmac(const NewWorldGmacConfig &config)
{
	if (gmac_configured_)
		return false;
	gmac_config_ = config;
	gmac_configured_ = true;
	if (gmac_config_.enabled) {
		GmacReset(&gmac_, PCI_GMAC_BAR0_BASE, gmac_config_.mac);
		GmacBindMemory(&gmac_, gmac_config_.memory, gmac_config_.memory_opaque);
		GmacBindTx(&gmac_, gmac_config_.tx_fn, gmac_config_.tx_opaque);
	}
	return true;
}

void NewWorldMachine::GmacResetLocked(void *opaque)
{
	NewWorldMachine *m = static_cast<NewWorldMachine *>(opaque);
	GmacReset(&m->gmac_, PCI_GMAC_BAR0_BASE, m->gmac_config_.mac);
	GmacBindMemory(&m->gmac_, m->gmac_config_.memory, m->gmac_config_.memory_opaque);
	GmacBindTx(&m->gmac_, m->gmac_config_.tx_fn, m->gmac_config_.tx_opaque);
}

void NewWorldMachine::GmacBindIRQLocked(void *opaque)
{
	NewWorldMachine *m = static_cast<NewWorldMachine *>(opaque);
	if (m->core_openpic_enabled_) {
		GmacBindIRQOutput(&m->gmac_,
		                  m->gmac_config_.irq_fn ? m->gmac_config_.irq_fn : GmacIRQEdgeThunk,
		                  m->gmac_config_.irq_fn ? m->gmac_config_.irq_opaque : m);
	}
}

void NewWorldMachine::ResetGmac()
{
	if (!gmac_configured_ || !gmac_config_.enabled)
		return;
	if (gmac_mmio_registration_attempted_ && core_config_.locked_call) {
		if (core_config_.locked_call(PCI_GMAC_BAR0_BASE, GmacResetLocked, this))
			return;
	}
	GmacResetLocked(this);
}

void NewWorldMachine::BindGmac()
{
	if (!gmac_configured_ || !gmac_config_.enabled)
		return;
	if (gmac_mmio_registration_attempted_ && core_config_.locked_call) {
		if (core_config_.locked_call(PCI_GMAC_BAR0_BASE, GmacBindIRQLocked, this))
			return;
	}
	GmacBindIRQLocked(this);
}

bool NewWorldMachine::RegisterGmacMMIO(const NewWorldGmacMMIOConfig &config)
{
	if (gmac_mmio_registration_attempted_ || !gmac_configured_ || !config.register_region)
		return false;
	if (gmac_config_.enabled && (!config.read || !config.write))
		return false;
	if (gmac_config_.enabled && gmac_config_.pci_io_abort_enabled &&
	    (!gmac_config_.pci_io_abort_read || !gmac_config_.pci_io_abort_write))
		return false;
	gmac_mmio_registration_attempted_ = true;
	if (!gmac_config_.enabled)
		return true;

	gmac_mmio_ = MMIODevice{ "gmac", &gmac_, config.read, config.write, NULL };
	if (!config.register_region(PCI_GMAC_BAR0_BASE, PCI_GMAC_BAR0_SIZE,
	                            MMIO_TRAPPED_SPARSE, &gmac_mmio_))
		return false;
	if (gmac_config_.pci_io_abort_enabled) {
		pci_io_abort_mmio_ = MMIODevice{ "pci-io-master-abort",
		                                 gmac_config_.pci_io_abort_opaque,
		                                 gmac_config_.pci_io_abort_read,
		                                 gmac_config_.pci_io_abort_write, NULL };
		if (!config.register_region(0xF2000000u, 0x00800000u, MMIO_TRAPPED,
		                            &pci_io_abort_mmio_))
			return false;
	}
	return true;
}

bool NewWorldMachine::ConfigurePci(const NewWorldPciConfig &config)
{
	if (pci_configured_)
		return false;
	pci_config_spec_ = config;
	pci_configured_ = true;
	ApplyPciConfigState();
	return true;
}

void NewWorldMachine::ApplyPciConfigState()
{
	if (!pci_configured_ || !pci_config_spec_.scan_enabled)
		return;
	const uint16_t ati_dev_id = pci_config_spec_.display_ati_device_id
		? pci_config_spec_.display_ati_device_id : PCI_ATI_DISPLAY_DEVICE_ID;
	PciConfigReset(&pci_config_, 0xF2000000u);
	PciConfigSetDisplayEnabled(&pci_config_, pci_config_spec_.main_display_enabled);
	PciConfigSetDisplayAtiIdentity(&pci_config_,
	                               pci_config_spec_.main_display_ati_identity);
	PciConfigSetDisplayAtiDeviceId(&pci_config_, ati_dev_id);
	PciConfigSetDisplayAtiApertures(&pci_config_,
	                                pci_config_spec_.main_display_ati_apertures);
	PciConfigSetUsbEnabled(&pci_config_, pci_config_spec_.usb_enabled);
	PciConfigSetGmacEnabled(&pci_config_, pci_config_spec_.gmac_enabled);

	if (pci_config_spec_.agp_topology_enabled) {
		PciConfigReset(&pci_agp_config_, 0xF0000000u);
		PciConfigSetConfigPortOffsets(&pci_agp_config_,
		                              0x00800000u, 0x00C00000u);
		PciConfigSetUniNorthCfa0(&pci_agp_config_, true);
		PciConfigSetAgpBridgeEnabled(&pci_agp_config_, true);
		PciConfigSetDisplayBdf(&pci_agp_config_, 0, 0x10, 0);
		PciConfigSetDisplayEnabled(&pci_agp_config_, true);
		PciConfigSetDisplayAtiIdentity(&pci_agp_config_, true);
		PciConfigSetDisplayAtiDeviceId(&pci_agp_config_, ati_dev_id);
		PciConfigSetDisplayAtiApertures(&pci_agp_config_,
		                                pci_config_spec_.agp_display_ati_apertures);
	}
}

void NewWorldMachine::ResetPci()
{
	ApplyPciConfigState();
}

bool NewWorldMachine::RegisterPciMMIO(const NewWorldPciMMIOConfig &config)
{
	if (pci_mmio_registration_attempted_ || !pci_configured_ || !config.register_region)
		return false;
	pci_mmio_registration_attempted_ = true;
	if (!pci_config_spec_.scan_enabled)
		return true;

	static const uint32_t kPciConfigBusBase = 0xF2000000u;
	static const uint32_t kPciConfigIackBase = kPciConfigBusBase + 0x800000u;
	static const uint32_t kPciConfigAddrBase = kPciConfigBusBase + 0xC00000u;
	static const uint32_t kPciConfigDataBase = kPciConfigBusBase + 0xE00000u;
	static const uint32_t kPciConfigPortSpan = 0x1000u;

	pci_iack_mmio_ = MMIODevice{ "pci-config-iack", &pci_config_,
	                              PciConfigIackRead, PciConfigIackWrite, NULL };
	pci_addr_mmio_ = MMIODevice{ "pci-config-addr", &pci_config_,
	                              PciConfigAddrRead, PciConfigAddrWrite, NULL };
	pci_data_mmio_ = MMIODevice{ "pci-config-data", &pci_config_,
	                              PciConfigDataRead, PciConfigDataWrite, NULL };
	if (!config.register_region(kPciConfigIackBase, kPciConfigPortSpan,
	                            MMIO_TRAPPED, &pci_iack_mmio_) ||
	    !config.register_region(kPciConfigAddrBase, kPciConfigPortSpan,
	                            MMIO_TRAPPED, &pci_addr_mmio_) ||
	    !config.register_region(kPciConfigDataBase, kPciConfigPortSpan,
	                            MMIO_TRAPPED, &pci_data_mmio_))
		return false;

	if (pci_config_spec_.agp_topology_enabled) {
		static const uint32_t kAgpConfigAddrBase = 0xF0800000u;
		static const uint32_t kAgpConfigDataBase = 0xF0C00000u;
		agp_addr_mmio_ = MMIODevice{ "agp-config-addr", &pci_agp_config_,
		                              PciConfigAddrRead, PciConfigAddrWrite, NULL };
		agp_data_mmio_ = MMIODevice{ "agp-config-data", &pci_agp_config_,
		                              PciConfigDataRead, PciConfigDataWrite, NULL };
		if (!config.register_region(kAgpConfigAddrBase, kPciConfigPortSpan,
		                            MMIO_TRAPPED, &agp_addr_mmio_) ||
		    !config.register_region(kAgpConfigDataBase, kPciConfigPortSpan,
		                            MMIO_TRAPPED, &agp_data_mmio_))
			return false;
	}
	return true;
}

struct NewWorldPciSharedIrqUpdate {
	NewWorldMachine *machine;
	bool usb;
	bool asserted;
};

struct NewWorldPciSharedIrqSync {
	NewWorldMachine *machine;
	bool display;
	bool usb;
};

struct NewWorldPicSourceInput {
	NewWorldMachine *machine;
	unsigned source;
	bool asserted;
};

uint32_t NewWorldMachine::PciSharedInta2State() const
{
	return (pci_shared_display_level_ ? 1u : 0u) |
	       (pci_shared_usb_level_ ? 2u : 0u);
}

void NewWorldMachine::PciSharedIrqUpdateLocked(void *opaque)
{
	NewWorldPciSharedIrqUpdate *u =
		static_cast<NewWorldPciSharedIrqUpdate *>(opaque);
	NewWorldMachine *m = u->machine;
	if (u->usb)
		m->pci_shared_usb_level_ = u->asserted;
	else
		m->pci_shared_display_level_ = u->asserted;
	if (m->pci_shared_display_level_ || m->pci_shared_usb_level_)
		OpenPICRaiseInput(&m->openpic_, OPENPIC_IRQ_DISPLAY);
	else
		OpenPICLowerInput(&m->openpic_, OPENPIC_IRQ_DISPLAY);
}

void NewWorldMachine::PciSharedIrqResetLocked(void *opaque)
{
	NewWorldMachine *m = static_cast<NewWorldMachine *>(opaque);
	m->pci_shared_display_level_ = false;
	m->pci_shared_usb_level_ = false;
	OpenPICLowerInput(&m->openpic_, OPENPIC_IRQ_DISPLAY);
	OpenPICLowerInput(&m->openpic_, OPENPIC_IRQ_AGP_DISPLAY);
	OpenPICLowerInput(&m->openpic_, OPENPIC_IRQ_GMAC);
}

void NewWorldMachine::PciSharedIrqSyncLocked(void *opaque)
{
	const NewWorldPciSharedIrqSync *s =
		static_cast<const NewWorldPciSharedIrqSync *>(opaque);
	s->machine->pci_shared_display_level_ = s->display;
	s->machine->pci_shared_usb_level_ = s->usb;
}

void NewWorldMachine::GmacIRQInputLocked(void *opaque)
{
	const NewWorldPicSourceInput *in =
		static_cast<const NewWorldPicSourceInput *>(opaque);
	if (in->asserted)
		OpenPICRaiseInput(&in->machine->openpic_, in->source);
	else
		OpenPICLowerInput(&in->machine->openpic_, in->source);
}

void NewWorldMachine::SetDisplayIRQEdge(bool asserted)
{
	if (!core_configured_ || !core_openpic_enabled_)
		return;
	NewWorldPciSharedIrqUpdate u = { this, false, asserted };
	if (core_config_.locked_call &&
	    core_config_.locked_call(OPENPIC_CORE99_BASE, PciSharedIrqUpdateLocked, &u))
		return;
	PciSharedIrqUpdateLocked(&u);
}

void NewWorldMachine::SetUsbIRQEdge(bool asserted)
{
	if (!core_configured_ || !core_openpic_enabled_)
		return;
	NewWorldPciSharedIrqUpdate u = { this, true, asserted };
	if (core_config_.locked_call &&
	    core_config_.locked_call(OPENPIC_CORE99_BASE, PciSharedIrqUpdateLocked, &u))
		return;
	PciSharedIrqUpdateLocked(&u);
}

void NewWorldMachine::SetAtiIRQEdge(bool asserted)
{
	if (!core_configured_ || !core_openpic_enabled_)
		return;
	if (ati_agp_topology_enabled()) {
		NewWorldPicSourceInput in = { this, OPENPIC_IRQ_AGP_DISPLAY, asserted };
		if (core_config_.locked_call &&
		    core_config_.locked_call(OPENPIC_CORE99_BASE, GmacIRQInputLocked, &in))
			return;
		GmacIRQInputLocked(&in);
		return;
	}
	SetDisplayIRQEdge(asserted);
}

void NewWorldMachine::SetGmacIRQEdge(bool asserted)
{
	if (!core_configured_ || !core_openpic_enabled_)
		return;
	NewWorldPicSourceInput in = { this, OPENPIC_IRQ_GMAC, asserted };
	if (core_config_.locked_call &&
	    core_config_.locked_call(OPENPIC_CORE99_BASE, GmacIRQInputLocked, &in))
		return;
	GmacIRQInputLocked(&in);
}

void NewWorldMachine::SyncPciSharedIRQLevels(bool display_asserted, bool usb_asserted)
{
	NewWorldPciSharedIrqSync s = { this, display_asserted, usb_asserted };
	if (core_configured_ && core_openpic_enabled_ && core_config_.locked_call &&
	    core_config_.locked_call(OPENPIC_CORE99_BASE, PciSharedIrqSyncLocked, &s))
		return;
	PciSharedIrqSyncLocked(&s);
}

void NewWorldMachine::ResetPciSharedIRQs()
{
	if (!core_configured_ || !core_openpic_enabled_)
		return;
	if (core_config_.locked_call &&
	    core_config_.locked_call(OPENPIC_CORE99_BASE, PciSharedIrqResetLocked, this))
		return;
	PciSharedIrqResetLocked(this);
}

void NewWorldMachine::DisplayIRQEdgeThunk(void *opaque, bool asserted)
{
	static_cast<NewWorldMachine *>(opaque)->SetDisplayIRQEdge(asserted);
}

void NewWorldMachine::UsbIRQEdgeThunk(void *opaque, bool asserted)
{
	static_cast<NewWorldMachine *>(opaque)->SetUsbIRQEdge(asserted);
}

void NewWorldMachine::AtiIRQEdgeThunk(void *opaque, bool asserted)
{
	static_cast<NewWorldMachine *>(opaque)->SetAtiIRQEdge(asserted);
}

void NewWorldMachine::GmacIRQEdgeThunk(void *opaque, bool asserted)
{
	static_cast<NewWorldMachine *>(opaque)->SetGmacIRQEdge(asserted);
}

bool NewWorldMachine::ConfigureAwacs(const NewWorldAwacsConfig &config)
{
	if (awacs_configured_)
		return false;
	awacs_config_ = config;
	awacs_configured_ = true;
	ResetAwacs();
	return true;
}

void NewWorldMachine::ResetAwacs()
{
	DevAwacsReset(&awacs_, AWACS_CORE99_BASE);
	DbdmaReset(&awacs_tx_dbdma_, DBDMA_AWACS_TX_CORE99_BASE);
	DbdmaReset(&awacs_rx_dbdma_, DBDMA_AWACS_RX_CORE99_BASE);
	if (!awacs_configured_ || !awacs_config_.enabled)
		return;
	DevAwacsBindHostSink(&awacs_, &awacs_config_.host_sink);
	if (awacs_config_.host_sink.clear_stream)
		awacs_config_.host_sink.clear_stream(awacs_config_.host_sink.opaque);
	DbdmaBindMemory(&awacs_tx_dbdma_, awacs_config_.dbdma_memory,
	                awacs_config_.dbdma_memory_opaque);
	DbdmaBindTransfer(&awacs_tx_dbdma_, DevAwacsTxTransfer, &awacs_);
	DbdmaBindMemory(&awacs_rx_dbdma_, awacs_config_.dbdma_memory,
	                awacs_config_.dbdma_memory_opaque);
	DbdmaBindTransfer(&awacs_rx_dbdma_, DevAwacsRxTransfer, &awacs_);
}

void NewWorldMachine::BindAwacsIRQs()
{
	if (!awacs_configured_ || !awacs_config_.enabled)
		return;
	DevAwacsBindIRQ(&awacs_, awacs_config_.codec_irq, awacs_config_.codec_irq_opaque);
	DbdmaBindIRQ(&awacs_tx_dbdma_, awacs_config_.tx_irq, awacs_config_.tx_irq_opaque);
	DbdmaBindIRQ(&awacs_rx_dbdma_, awacs_config_.rx_irq, awacs_config_.rx_irq_opaque);
}

bool NewWorldMachine::RegisterAwacsMMIO(const NewWorldAwacsMMIOConfig &config)
{
	if (awacs_mmio_registration_attempted_ || !config.register_region)
		return false;
	if (awacs_configured_ && awacs_config_.enabled &&
	    (!config.codec_read || !config.codec_write ||
	     !config.tx_dbdma_read || !config.tx_dbdma_write ||
	     !config.rx_dbdma_read || !config.rx_dbdma_write))
		return false;
	awacs_mmio_registration_attempted_ = true;
	if (!awacs_configured_ || !awacs_config_.enabled)
		return true;

	awacs_mmio_ = MMIODevice{ "dev-awacs", &awacs_, config.codec_read,
	                         config.codec_write, NULL };
	awacs_tx_dbdma_mmio_ = MMIODevice{ "awacs-tx-dbdma", &awacs_tx_dbdma_,
	                                  config.tx_dbdma_read, config.tx_dbdma_write, NULL };
	awacs_rx_dbdma_mmio_ = MMIODevice{ "awacs-rx-dbdma", &awacs_rx_dbdma_,
	                                  config.rx_dbdma_read, config.rx_dbdma_write, NULL };

	return config.register_region(AWACS_CORE99_BASE, AWACS_REGION_SPAN,
	                              MMIO_TRAPPED, &awacs_mmio_) &&
	       config.register_region(DBDMA_AWACS_TX_CORE99_BASE, DBDMA_REGION_SPAN,
	                              MMIO_TRAPPED, &awacs_tx_dbdma_mmio_) &&
	       config.register_region(DBDMA_AWACS_RX_CORE99_BASE, DBDMA_REGION_SPAN,
	                              MMIO_TRAPPED, &awacs_rx_dbdma_mmio_);
}

void NewWorldMachine::AwacsServiceTick()
{
	if (awacs_configured_ && awacs_config_.enabled)
		DevAwacsServiceTx(&awacs_, &awacs_tx_dbdma_, &awacs_rx_dbdma_, AWACS_SERVICE_MS);
}

void NewWorldMachine::AwacsProducerLocked(void *opaque)
{
	ProducerCallbackContext *context =
		static_cast<ProducerCallbackContext *>(opaque);
	NewWorldMachine *machine = context->machine;
	if (machine->producer_generation_.load(std::memory_order_acquire) !=
	    context->generation)
		return;
	if (machine->producer_config_.now_ns) {
		const uint64_t now = machine->producer_config_.now_ns(
			machine->producer_config_.clock_opaque);
		uint64_t next = machine->awacs_deadline_ns_ + kAwacsServiceCadenceNs;
		if (next <= now)
			next = now + kAwacsServiceCadenceNs;
		machine->awacs_deadline_ns_ = next;
	}
	machine->AwacsServiceTick();
}

void NewWorldMachine::AwacsProducerStopLocked(void *opaque)
{
	NewWorldMachine *machine = static_cast<NewWorldMachine *>(opaque);
	EventScheduler *scheduler = machine->producer_config_.scheduler;
	if (machine->awacs_timer_) {
		scheduler->cancel_event(machine->awacs_timer_);
		machine->awacs_timer_ = 0;
	}
	machine->awacs_deadline_ns_ = 0;
}

bool NewWorldMachine::ConfigureDisplay(const NewWorldDisplayConfig &config)
{
	if (display_configuration_set_)
		return false;
	/* Init, unlike Reset, clears telemetry and callback identity. It belongs at
	 * cold composition only; guest Restart uses ResetDisplay so the frontend's
	 * shared-IRQ binding remains the same connection across generations. */
	display_configured_ = config.enabled;
	display_configuration_set_ = true;
	if (display_configured_)
		NSDisplayInit(&display_);
	return true;
}

void NewWorldMachine::ResetDisplay()
{
	if (display_configured_)
		NSDisplayReset(&display_);
}

void NewWorldMachine::BindDisplayIRQ(NSDisplayIRQOutputFn fn, void *opaque)
{
	if (display_configured_)
		NSDisplayBindIRQOutput(&display_, fn, opaque);
}

bool NewWorldMachine::RegisterDisplayMMIO(
	NewWorldMMIORegisterFn register_region)
{
	if (display_mmio_registration_attempted_ || !register_region)
		return false;
	display_mmio_registration_attempted_ = true;
	if (!display_configured_)
		return true;
	display_mmio_ = MMIODevice{ "newsheep-display", &display_,
	                           NSDisplayRead, NSDisplayWrite, NULL };
	return register_region(NS_DISPLAY_BAR1_BASE, NS_DISPLAY_BAR1_SIZE,
	                       MMIO_TRAPPED_SPARSE, &display_mmio_);
}

void NewWorldMachine::DisplayVBLTick()
{
	if (display_configured_)
		NSDisplayVBLTick(&display_);
}

void NewWorldMachine::QuiesceDisplay()
{
	if (display_configured_)
		NSDisplayQuiesce(&display_);
}

void NewWorldMachine::DisplayProducerLocked(void *opaque)
{
	ProducerCallbackContext *context =
		static_cast<ProducerCallbackContext *>(opaque);
	NewWorldMachine *machine = context->machine;
	if (machine->producer_generation_.load(std::memory_order_acquire) ==
	    context->generation) {
		if (machine->producer_config_.now_ns) {
			const uint64_t now = machine->producer_config_.now_ns(
				machine->producer_config_.clock_opaque);
			uint64_t next = machine->display_vbl_deadline_ns_ + kDisplayVblCadenceNs;
			if (next <= now)
				next = now + kDisplayVblCadenceNs;
			machine->display_vbl_deadline_ns_ = next;
		}
		machine->DisplayVBLTick();
	}
}

void NewWorldMachine::DisplayQuiesceLocked(void *opaque)
{
	static_cast<NewWorldMachine *>(opaque)->QuiesceDisplay();
}

void NewWorldMachine::USBHotplugProducerLocked(void *opaque)
{
	ProducerCallbackContext *context =
		static_cast<ProducerCallbackContext *>(opaque);
	NewWorldMachine *machine = context->machine;
	if (machine->producer_generation_.load(std::memory_order_acquire) !=
	    context->generation)
		return;
	if (machine->producer_config_.now_ns) {
		const uint64_t now = machine->producer_config_.now_ns(
			machine->producer_config_.clock_opaque);
		uint64_t next = machine->usb_hid_deadline_ns_ + kUsbHidCadenceNs;
		if (next <= now)
			next = now + kUsbHidCadenceNs;
		machine->usb_hid_deadline_ns_ = next;
	}
	machine->USBHotplugTick();
	if (machine->usb_config_.quiet_enabled &&
	    machine->AllConfiguredUSBPortsAttached() &&
	    machine->usb_hid_timer_ != 0 &&
	    machine->producer_config_.scheduler != NULL) {
		machine->producer_config_.scheduler->cancel_event(machine->usb_hid_timer_);
		machine->usb_hid_timer_ = 0;
		machine->usb_hid_deadline_ns_ = 0;
		machine->usb_hid_timer_retired_ = true;
	}
}

void NewWorldMachine::USBFrameProducerLocked(void *opaque)
{
	ProducerCallbackContext *context =
		static_cast<ProducerCallbackContext *>(opaque);
	NewWorldMachine *machine = context->machine;
	if (machine->producer_generation_.load(std::memory_order_acquire) !=
	    context->generation)
		return;
	const NewWorldProducerConfig &config = machine->producer_config_;
	const uint64_t tds_before = machine->usb_ohci_.tds_completed;
	const uint64_t wb_before = machine->usb_ohci_.done_writebacks;
	if (config.now_ns) {
		const uint64_t now = config.now_ns(config.clock_opaque);
		const uint64_t cadence = machine->usb_frame_period_ns_
			? machine->usb_frame_period_ns_ : kUsbFrameCadenceNs;
		uint64_t next = machine->usb_frame_deadline_ns_ + cadence;
		if (next <= now)
			next = now + cadence;
		machine->usb_frame_deadline_ns_ = next;
	}
	if (config.before_usb_frame)
		config.before_usb_frame(config.before_usb_frame_opaque);
	const bool report_sent = machine->USBFrameTick();
	if (config.after_usb_frame)
		config.after_usb_frame(config.after_usb_frame_opaque, report_sent);
	const bool activity = report_sent ||
	    machine->usb_ohci_.tds_completed != tds_before ||
	    machine->usb_ohci_.done_writebacks != wb_before;
	machine->UpdateUSBFrameCadenceLocked(activity);
}

void NewWorldMachine::USBWakeOutputLocked(void *opaque)
{
	static_cast<NewWorldMachine *>(opaque)->WakeUSBFrameTimerLocked();
}

void NewWorldMachine::USBProducerStopLocked(void *opaque)
{
	NewWorldMachine *machine = static_cast<NewWorldMachine *>(opaque);
	EventScheduler *scheduler = machine->producer_config_.scheduler;
	if (machine->usb_hid_timer_) {
		scheduler->cancel_event(machine->usb_hid_timer_);
		machine->usb_hid_timer_ = 0;
	}
	if (machine->usb_frame_timer_) {
		scheduler->cancel_event(machine->usb_frame_timer_);
		machine->usb_frame_timer_ = 0;
	}
	machine->usb_hid_deadline_ns_ = 0;
	machine->usb_frame_deadline_ns_ = 0;
}

bool NewWorldMachine::ConfigureProducers(
	const NewWorldProducerConfig &config)
{
	if (producers_configured_ || !config.scheduler || !config.now_ns ||
	    !config.locked_call || !display_configuration_set_ || !usb_configured_)
		return false;
	producer_config_ = config;
	producers_configured_ = true;
	return true;
}

bool NewWorldMachine::StartProducers()
{
	if (!producers_configured_ || display_vbl_timer_ || usb_hid_timer_ ||
	    usb_frame_timer_ || producers_running_)
		return false;
	EventScheduler *scheduler = producer_config_.scheduler;
	const uint32_t generation =
		producer_generation_.fetch_add(1, std::memory_order_acq_rel) + 1;
	const uint64_t now = producer_config_.now_ns(
		producer_config_.clock_opaque);
	/* These are the already-qualified device cadences, in guest nanoseconds:
	 * 16,625,000 is 60.15 Hz display VBL, 100,000,000 is the 10 Hz measured
	 * post-USBAddBus readiness poll, and 1,000,000 is OHCI's 1 kHz frame clock. */
	if (display_configured_) {
		display_vbl_deadline_ns_ = now + kDisplayVblCadenceNs;
		display_vbl_timer_ = scheduler->schedule_at(
			display_vbl_deadline_ns_, kDisplayVblCadenceNs, [this, generation]() {
				ProducerCallbackContext context = { this, generation };
				producer_config_.locked_call(NS_DISPLAY_BAR1_BASE,
					DisplayProducerLocked, &context);
			}, true);
	}
	if (usb_config_.enabled &&
	    (usb_config_.hid_mouse_enabled || usb_config_.hid_gamepad_enabled)) {
		usb_hid_deadline_ns_ = now + kUsbHidCadenceNs;
		usb_hid_timer_ = scheduler->schedule_at(
			usb_hid_deadline_ns_, kUsbHidCadenceNs, [this, generation]() {
				ProducerCallbackContext context = { this, generation };
				producer_config_.locked_call(USB_OHCI_CORE99_BASE,
					USBHotplugProducerLocked, &context);
			}, true);
	}
	if (usb_config_.enabled) {
		usb_frame_period_ns_ = kUsbActiveFrameNs;
		usb_quiet_hold_frames_ = kUsbQuietHoldFrames;
		usb_hid_timer_retired_ = false;
		usb_frame_deadline_ns_ = now + kUsbFrameCadenceNs;
		usb_frame_timer_ = scheduler->schedule_at(
			usb_frame_deadline_ns_, kUsbFrameCadenceNs, [this, generation]() {
				ProducerCallbackContext context = { this, generation };
				producer_config_.locked_call(USB_OHCI_CORE99_BASE,
					USBFrameProducerLocked, &context);
			}, true);
	}
	if (awacs_configured_ && awacs_config_.enabled) {
		awacs_deadline_ns_ = now + kAwacsServiceCadenceNs;
		awacs_timer_ = scheduler->schedule_at(
			awacs_deadline_ns_, kAwacsServiceCadenceNs, [this, generation]() {
				ProducerCallbackContext context = { this, generation };
				producer_config_.locked_call(AWACS_CORE99_BASE,
					AwacsProducerLocked, &context);
			}, true);
	}
	if (ati_configured_ && ati_config_.enabled &&
	    (ati_config_.vblank_status_enabled || ati_config_.vblank_irq_enabled)) {
		ati_vblank_deadline_ns_ = now + kDisplayVblCadenceNs;
		ati_vblank_timer_ = scheduler->schedule_at(
			ati_vblank_deadline_ns_, kDisplayVblCadenceNs, [this, generation]() {
				ProducerCallbackContext context = { this, generation };
				producer_config_.locked_call(ATI_RAGE128_BAR2_BASE,
					AtiProducerLocked, &context);
			}, true);
	}
	producers_running_ = true;
	return true;
}

void NewWorldMachine::StopProducers()
{
	if (!producers_configured_ || !producers_running_)
		return;
	/* EventScheduler may already have copied a due callback before cancel_event.
	 * Retire its captured generation first; the callback rechecks only after it
	 * owns the device lock, so it cannot mutate state after the barriers below. */
	producer_generation_.fetch_add(1, std::memory_order_acq_rel);
	EventScheduler *scheduler = producer_config_.scheduler;
	if (display_vbl_timer_) {
		scheduler->cancel_event(display_vbl_timer_);
		display_vbl_timer_ = 0;
	}
	display_vbl_deadline_ns_ = 0;
	/* After generation retirement, each region lock is a barrier for callbacks
	 * that passed the scheduler but not the device. Preserve display->OpenPIC
	 * lock order and prevent any old tick from following quiesce. Cancel and
	 * clear USB timer IDs under the OHCI region lock so concurrent hotplug,
	 * cadence, and host-input wake paths cannot race on usb_*_timer_. */
	if (display_configured_)
		producer_config_.locked_call(NS_DISPLAY_BAR1_BASE,
			DisplayQuiesceLocked, this);
	if (ati_configured_ && ati_config_.enabled) {
		if (ati_vblank_timer_) {
			scheduler->cancel_event(ati_vblank_timer_);
			ati_vblank_timer_ = 0;
		}
		ati_vblank_deadline_ns_ = 0;
		if (!producer_config_.locked_call(ATI_RAGE128_BAR2_BASE,
			AtiQuiesceLocked, this))
			AtiQuiesceLocked(this);
	} else {
		ati_vblank_timer_ = 0;
		ati_vblank_deadline_ns_ = 0;
	}
	if (usb_config_.enabled) {
		if (!producer_config_.locked_call(USB_OHCI_CORE99_BASE,
			USBProducerStopLocked, this))
			USBProducerStopLocked(this);
	} else {
		usb_hid_timer_ = 0;
		usb_frame_timer_ = 0;
		usb_hid_deadline_ns_ = 0;
		usb_frame_deadline_ns_ = 0;
	}
	if (awacs_configured_ && awacs_config_.enabled) {
		if (!producer_config_.locked_call(AWACS_CORE99_BASE,
			AwacsProducerStopLocked, this))
			AwacsProducerStopLocked(this);
	} else {
		awacs_timer_ = 0;
		awacs_deadline_ns_ = 0;
	}
	producers_running_ = false;
}

bool NewWorldMachine::ConfigureRuntime(const NewWorldRuntimeConfig &config)
{
	if (runtime_configured_ || !core_configured_ || !storage_configured_ ||
	    !usb_configured_ || !display_configuration_set_)
		return false;
	runtime_config_ = config;
	runtime_configured_ = true;
	return true;
}

void NewWorldMachine::ResetRuntimeForRestart()
{
	if (!runtime_configured_)
		return;
	ResetCoreForRestart();
	ResetDisplay();
	ResetAti();
	ResetStorage();
	ResetUSB();
	ResetAwacs();
	ResetGmac();
	ResetPci();
}

void NewWorldMachine::BindRuntime()
{
	if (!runtime_configured_)
		return;
	BindCore();
	if (core_openpic_enabled_) {
		BindDisplayIRQ(runtime_config_.display_irq
		                   ? runtime_config_.display_irq
		                   : DisplayIRQEdgeThunk,
		               runtime_config_.display_irq
		                   ? runtime_config_.display_irq_opaque
		                   : this);
	}
	BindAti();
	if (core_openpic_enabled_) {
		BindUSBIRQ(runtime_config_.usb_irq
		               ? runtime_config_.usb_irq
		               : UsbIRQEdgeThunk,
		           runtime_config_.usb_irq
		               ? runtime_config_.usb_irq_opaque
		               : this);
		BindAwacsIRQs();
	}
	BindGmac();
}

bool NewWorldMachine::StartRuntime()
{
	return runtime_configured_ && StartProducers();
}

bool NewWorldMachine::ResumeRestoredRuntime()
{
	if (!runtime_configured_)
		return false;
	if (producers_running_)
		return true;
	return StartProducers();
}

void NewWorldMachine::StopRuntime()
{
	StopProducers();
}

bool NewWorldMachine::ConfigureUSB(const NewWorldUSBConfig &config)
{
	if (usb_configured_)
		return false;
	usb_config_ = config;
	usb_configured_ = true;
	usb_hid_gamepad_host_present_ = config.hid_gamepad_virtual_attach;
	// Cold construction precedes HostMouseBind and SDL service. No observer or
	// host mouse producer can enter this device until publication finishes.
	ResetUSBState();
	return true;
}

void NewWorldMachine::ResetUSB()
{
	if (!usb_configured_ || !usb_config_.enabled)
		return;
	if (usb_config_.pointer_trace && producers_configured_) {
		// VideoPauseForRestart excludes SDL, but RPC HostMouseMoved uses another
		// pthread. Serialize the entire reset, including HID zero/rebind, with it.
		if (producer_config_.locked_call(USB_OHCI_CORE99_BASE, USBPointerResetLocked, this))
			return;
		// A failed locked_call executes no callback. Preserve the required reset
		// exactly once, but permanently refuse diagnostic attribution afterwards.
		// Production supplies WithRegion; refusal is not an observed reset epoch.
		if (!usb_config_.pointer_trace->unavailable)
			fprintf(stderr, "[NATIVE-POINTER] UNMEASURED warm-reset-lock-unavailable\n");
		ResetUSBState(true);
		return;
	}
	ResetUSBState();
}

void NewWorldMachine::USBPointerResetLocked(void *opaque)
{
	static_cast<NewWorldMachine *>(opaque)->ResetUSBState();
}

void NewWorldMachine::ResetUSBState(bool trace_unavailable)
{
	if (!usb_configured_ || !usb_config_.enabled)
		return;
	const uint16_t prior_frame = usb_config_.pointer_trace
		? (uint16_t)UsbOhciFrameNumber(&usb_ohci_) : 0;
	if (usb_config_.pointer_trace) {
		ns_pointer_trace_invalidate(usb_config_.pointer_trace,
			trace_unavailable ? NS_PTR_RESET_UNAVAILABLE : NS_PTR_RESET, prior_frame);
		if (trace_unavailable) usb_config_.pointer_trace->unavailable = true;
	}
	UsbOhciReset(&usb_ohci_, USB_OHCI_CORE99_BASE,
	             usb_config_.now_ns, usb_config_.clock_opaque);
	UsbOhciSetProducerTrace(&usb_ohci_, usb_config_.producer_trace_enabled);
	UsbOhciBindMemory(&usb_ohci_, usb_config_.memory,
	                  usb_config_.memory_opaque);
	if (usb_config_.quiet_enabled)
		UsbOhciBindWakeOutput(&usb_ohci_, USBWakeOutputLocked, this);
	if (usb_config_.hid_mouse_enabled) {
		UsbOhciBindHidMouse(&usb_ohci_, &usb_hid_mouse_, 0);
		usb_hid_mouse_.pointer_trace = usb_config_.pointer_trace;
	}
	if (usb_config_.hid_gamepad_enabled &&
	    !(usb_config_.mass_storage_enabled && usb_mass_storage_backend_open_)) {
		UsbOhciBindHidGamepad(&usb_ohci_, &usb_hid_gamepad_, 1);
	}
	if (usb_config_.mass_storage_enabled && usb_mass_storage_backend_open_) {
		UsbMassStorageReset(&usb_mass_storage_, &usb_mass_storage_backend_);
		UsbOhciBindMassStorage(&usb_ohci_, &usb_mass_storage_, 1);
	}
	usb_hid_ready_ticks_ = 0;
	usb_hid_mouse_connected_ = false;
	usb_hid_gamepad_ready_ticks_ = 0;
	usb_hid_gamepad_connected_ = false;
	usb_mass_storage_ready_ticks_ = 0;
	usb_mass_storage_connected_ = false;
}

void NewWorldMachine::BindUSBIRQ(UsbOhciIRQFn fn, void *opaque)
{
	if (usb_configured_ && usb_config_.enabled)
		UsbOhciBindIRQOutput(&usb_ohci_, fn, opaque);
}

bool NewWorldMachine::RegisterUSBMMIO(const NewWorldUSBMMIOConfig &config)
{
	if (usb_mmio_registration_attempted_ || !usb_configured_ ||
	    !config.register_region)
		return false;
	if (usb_config_.enabled && (!config.read || !config.write))
		return false;
	usb_mmio_registration_attempted_ = true;
	if (!usb_config_.enabled)
		return true;
	usb_mmio_ = MMIODevice{ "usb-ohci", &usb_ohci_, config.read,
	                       config.write, NULL };
	return config.register_region(USB_OHCI_CORE99_BASE, USB_OHCI_REGION_SPAN,
	                              MMIO_TRAPPED, &usb_mmio_);
}

bool NewWorldMachine::USBHotplugTick()
{
	if (!usb_configured_ || !usb_config_.enabled)
		return false;
	/* A boot-present change bit is consumed while USBAddBus is still being
	 * assembled. OPERATIONAL plus enabled MIE/RHSC is the measured guest-owned
	 * boundary; counting only after it prevents host time from masquerading as
	 * controller readiness. */
	const bool ready =
	    (usb_ohci_.control & OHCI_HCFS_MASK) == OHCI_HCFS_OPERATIONAL &&
	    (usb_ohci_.intenable & (OHCI_INT_MIE | OHCI_INT_RHSC)) ==
	        (OHCI_INT_MIE | OHCI_INT_RHSC);
	if (!ready) {
		usb_hid_ready_ticks_ = 0;
		usb_hid_gamepad_ready_ticks_ = 0;
		usb_mass_storage_ready_ticks_ = 0;
		return false;
	}
	bool changed = false;
	const uint32_t attach_ticks = usb_config_.hid_attach_ticks
	                                ? usb_config_.hid_attach_ticks : 30u;
	if (usb_config_.hid_mouse_enabled && !usb_hid_mouse_connected_ &&
	    ++usb_hid_ready_ticks_ >= attach_ticks) {
		UsbOhciSetPortConnected(&usb_ohci_, 0, true,
		                        usb_config_.hid_low_speed);
		usb_hid_mouse_connected_ = true;
		changed = true;
	}
	/* Two devices cannot both own address zero. Wait for the established HID
	 * device to leave it before announcing port 2; without HID, the storage
	 * device may enumerate directly. The delay is counted only while the real
	 * controller remains guest-owned, never from host boot time. */
	const bool address_zero_available = !usb_config_.hid_mouse_enabled ||
	                                   usb_hid_mouse_.address != 0;
	const uint32_t storage_ticks = usb_config_.mass_storage_attach_ticks
	                                 ? usb_config_.mass_storage_attach_ticks : 10u;
	if (usb_config_.mass_storage_enabled && usb_mass_storage_backend_open_ &&
	    !usb_mass_storage_connected_ && address_zero_available &&
	    ++usb_mass_storage_ready_ticks_ >= storage_ticks) {
		UsbOhciSetPortConnected(&usb_ohci_, 1, true, false);
		usb_mass_storage_connected_ = true;
		changed = true;
	}
	const bool gamepad_wanted = usb_config_.hid_gamepad_enabled &&
	    !(usb_config_.mass_storage_enabled && usb_mass_storage_backend_open_) &&
	    (usb_config_.hid_gamepad_virtual_attach || usb_hid_gamepad_host_present_);
	if (gamepad_wanted && !usb_hid_gamepad_connected_ && address_zero_available &&
	    ++usb_hid_gamepad_ready_ticks_ >= 10u) {
		UsbOhciAttachPortDevice(&usb_ohci_, 1, true);
		usb_hid_gamepad_connected_ = true;
		changed = true;
	}
	return changed;
}

void NewWorldMachine::SetUSBGamepadHostPresentLocked(bool present)
{
	usb_hid_gamepad_host_present_ = present;
	if (!usb_configured_ || !usb_config_.enabled || !usb_config_.hid_gamepad_enabled)
		return;
	if (usb_config_.mass_storage_enabled && usb_mass_storage_backend_open_)
		return;
	const bool want_connected = usb_config_.hid_gamepad_virtual_attach || present;
	if (!want_connected) {
		usb_hid_gamepad_ready_ticks_ = 0;
		if (usb_hid_gamepad_connected_) {
			UsbOhciAttachPortDevice(&usb_ohci_, 1, false);
			usb_hid_gamepad_reset(&usb_hid_gamepad_);
			usb_hid_gamepad_connected_ = false;
			WakeUSBFrameTimerLocked();
		}
		return;
	}
	const bool ready =
	    (usb_ohci_.control & OHCI_HCFS_MASK) == OHCI_HCFS_OPERATIONAL &&
	    (usb_ohci_.intenable & (OHCI_INT_MIE | OHCI_INT_RHSC)) ==
	        (OHCI_INT_MIE | OHCI_INT_RHSC);
	const bool address_zero_available = !usb_config_.hid_mouse_enabled ||
	                                   usb_hid_mouse_.address != 0;
	if (ready && address_zero_available && !usb_hid_gamepad_connected_ &&
	    (usb_hid_timer_retired_ || usb_hid_timer_ == 0)) {
		UsbOhciAttachPortDevice(&usb_ohci_, 1, true);
		usb_hid_gamepad_connected_ = true;
		WakeUSBFrameTimerLocked();
	}
}

void NewWorldMachine::SetUSBGamepadStateLocked(const int8_t axes[4],
                                               const uint8_t triggers[2],
                                               uint8_t hat, uint16_t buttons)
{
	if (!usb_configured_ || !usb_config_.enabled || !usb_config_.hid_gamepad_enabled)
		return;
	if (usb_hid_gamepad_set_state(&usb_hid_gamepad_, axes, triggers, hat, buttons))
		WakeUSBFrameTimerLocked();
}

bool NewWorldMachine::USBFrameTick()
{
	if (!usb_configured_ || !usb_config_.enabled)
		return false;
	const uint64_t reports_before = usb_hid_mouse_.reports_sent;
	const uint64_t gp_reports_before = usb_hid_gamepad_.reports_sent;
	UsbOhciFrameTick(&usb_ohci_);
	return usb_hid_mouse_.reports_sent != reports_before ||
	       usb_hid_gamepad_.reports_sent != gp_reports_before;
}

bool NewWorldMachine::AllConfiguredUSBPortsAttached() const
{
	const bool hid_done = !usb_config_.hid_mouse_enabled || usb_hid_mouse_connected_;
	const bool msd_done = !usb_config_.mass_storage_enabled ||
	                      !usb_mass_storage_backend_open_ ||
	                      usb_mass_storage_connected_;
	const bool gamepad_wanted = usb_config_.hid_gamepad_enabled &&
	    !(usb_config_.mass_storage_enabled && usb_mass_storage_backend_open_) &&
	    (usb_config_.hid_gamepad_virtual_attach || usb_hid_gamepad_host_present_);
	const bool gamepad_done = !gamepad_wanted || usb_hid_gamepad_connected_;
	return hid_done && msd_done && gamepad_done;
}

void NewWorldMachine::WakeUSBFrameTimerLocked()
{
	if (!usb_configured_ || !usb_config_.enabled || !usb_config_.quiet_enabled)
		return;
	usb_quiet_hold_frames_ = kUsbQuietHoldFrames;
	if (usb_frame_timer_ == 0 ||
	    producer_config_.scheduler == NULL || producer_config_.now_ns == NULL)
		return;
	if (usb_frame_period_ns_ != kUsbActiveFrameNs) {
		usb_frame_period_ns_ = kUsbActiveFrameNs;
		usb_ohci_.quiet_wake_events++;
		const uint64_t now = producer_config_.now_ns(producer_config_.clock_opaque);
		usb_frame_deadline_ns_ = now;
		producer_config_.scheduler->reschedule_event(
			usb_frame_timer_, now, kUsbActiveFrameNs);
	}
}

void NewWorldMachine::UpdateUSBFrameCadenceLocked(bool activity)
{
	if (!usb_configured_ || !usb_config_.enabled || !usb_config_.quiet_enabled ||
	    usb_frame_timer_ == 0 ||
	    producer_config_.scheduler == NULL || producer_config_.now_ns == NULL)
		return;
	const bool quiet_now = !activity && UsbOhciIsQuiet(&usb_ohci_);
	if (!quiet_now) {
		usb_quiet_hold_frames_ = kUsbQuietHoldFrames;
	} else if (usb_quiet_hold_frames_ > 0) {
		--usb_quiet_hold_frames_;
	}
	uint64_t desired = kUsbActiveFrameNs;
	if (quiet_now && usb_quiet_hold_frames_ == 0) {
		const bool captured = usb_config_.quiet_captured != NULL &&
		                      usb_config_.quiet_captured(usb_config_.quiet_captured_opaque);
		desired = captured ? kUsbQuietCapturedNs : kUsbQuietUncapturedNs;
	}
	if (desired > kUsbActiveFrameNs)
		usb_quiet_ticks_++;
	else
		usb_active_ticks_++;
	if (desired != usb_frame_period_ns_) {
		if (desired > kUsbActiveFrameNs && usb_frame_period_ns_ == kUsbActiveFrameNs)
			usb_quiet_entries_++;
		usb_frame_period_ns_ = desired;
		const uint64_t now = producer_config_.now_ns(producer_config_.clock_opaque);
		usb_frame_deadline_ns_ = now + desired;
		producer_config_.scheduler->reschedule_event(
			usb_frame_timer_, now + desired, desired);
	}
}

bool NewWorldMachine::RegisterCoreMMIO(const NewWorldCoreMMIOConfig &config)
{
	if (core_mmio_registration_attempted_ || !core_configured_ ||
	    !config.register_region ||
	    !config.macio_read ||
	    !config.macio_write ||
	    (core_openpic_enabled_ &&
	     (!config.openpic_read || !config.openpic_write)))
		return false;
	core_mmio_registration_attempted_ = true;

	const bool core99_g4 = MachineExperimentalCore99G4Enabled();
	macio_mmio_ = MMIODevice{ "macio-stub", config.macio_opaque,
	                          config.macio_read, config.macio_write, NULL };
	scc_mmio_ = MMIODevice{ "scc8530", &scc_, SCCRead, SCCWrite,
	                       SCCReadIsIdle };
	via_mmio_ = MMIODevice{ "via6522", &via_, VIARead, VIAWrite, NULL };
	gpio_mmio_ = MMIODevice{ "keylargo-gpio", &gpio_,
	                         core99_g4 ? Core99GPIORead : KeyLargoGPIORead,
	                         core99_g4 ? Core99GPIOWrite : KeyLargoGPIOWrite, NULL };
	openpic_mmio_ = MMIODevice{ "openpic", &openpic_, config.openpic_read,
	                           config.openpic_write, NULL };

	if (core99_g4) {
		Core99UniNorthReset(&s_uninorth);
		memset(&s_core99_gpio_stats, 0, sizeof(s_core99_gpio_stats));
		if (!s_core99_report_registered) {
			s_core99_report_registered = true;
			atexit(Core99G4AtexitReport);
		}
	}

	/* Register the broad MacIO container first. Its child regions intentionally
	 * overlap it; MMIOBus resolves the most-specific region, so reversing this
	 * order would still dispatch today but would obscure the board topology and
	 * make a future equal-sized registration ambiguity harder to spot. */
	return config.register_region(kMacioCore99Base, kMacioCore99Span,
	                              MMIO_TRAPPED, &macio_mmio_) &&
	       config.register_region(kSccCore99Base, 0x1000u,
	                              MMIO_TRAPPED, &scc_mmio_) &&
	       config.register_region(kViaCore99Base, 0x2000u,
	                              MMIO_TRAPPED, &via_mmio_) &&
	       (!(core_config_.use_pmu || core99_g4) ||
	        config.register_region(KEYLARGO_GPIO_BASE, KEYLARGO_GPIO_SPAN,
	                               MMIO_TRAPPED, &gpio_mmio_)) &&
	       (!core99_g4 ||
	        /* Sparse ceiling note: MMIO_MAX_SPARSE is 4 (mirrored in
	         * kpx_cpu/src/cpu/vm.hpp). ATI BAR2 + ATI BAR1 IO + GMAC consume 3
	         * slots, so UniNorth uses the 4th; incompatible with
	         * NS_NVRAM_NATIVE_WIRE=1 (which reserves a sparse slot at 0xff004000)
	         * until MMIO_MAX_SPARSE is raised in a dedicated kpx_cpu/ change. */
	        config.register_region(kUniNorthCore99Base, kUniNorthCore99Span,
	                               MMIO_TRAPPED_SPARSE, &s_uninorth_mmio)) &&
	       (!core_openpic_enabled_ ||
	        config.register_region(OPENPIC_CORE99_BASE, OPENPIC_REGION_SPAN,
	                               MMIO_TRAPPED, &openpic_mmio_));
}

bool NewWorldMachine::OpenAtaBackend(const char *path, bool *in_use)
{
	const int rc = ata_backend_open_ ? -1 : AtaBackendOpenFile(path, &ata_backend_);
	if (in_use) *in_use = rc == ATA_BACKEND_IN_USE;
	if (rc != 0)
		return false;
	ata_backend_open_ = true;
	snprintf(ata_backend_path_, sizeof(ata_backend_path_), "%s", path ? path : "");
	storage_backend_generations_[0]++;
	return true;
}

bool NewWorldMachine::OpenUSBMassStorageBackend(const char *path)
{
	if (!usb_configured_ || !usb_config_.mass_storage_enabled ||
	    usb_mass_storage_backend_open_ ||
	    UsbMassStorageBackendOpenFile(path, usb_config_.mass_storage_writable,
	                                  &usb_mass_storage_backend_) != 0)
		return false;
	usb_mass_storage_backend_open_ = true;
	snprintf(usb_mass_storage_backend_path_, sizeof(usb_mass_storage_backend_path_),
	         "%s", path ? path : "");
	UsbMassStorageReset(&usb_mass_storage_, &usb_mass_storage_backend_);
	UsbOhciBindMassStorage(&usb_ohci_, &usb_mass_storage_, 1);
	return true;
}

bool NewWorldMachine::OpenAtaSlaveBackend(const char *path, bool *in_use)
{
	const int rc = ata_slave_backend_open_ ? -1 : AtaBackendOpenFile(path, &ata_slave_backend_);
	if (in_use) *in_use = rc == ATA_BACKEND_IN_USE;
	if (rc != 0)
		return false;
	ata_slave_backend_open_ = true;
	snprintf(ata_slave_backend_path_, sizeof(ata_slave_backend_path_), "%s", path ? path : "");
	storage_backend_generations_[1]++;
	return true;
}

bool NewWorldMachine::OpenSharedAtapiBackend(const char *path)
{
	if (shared_atapi_backend_open_ ||
	    AtapiBackendOpenFile(path, &shared_atapi_backend_) != 0)
		return false;
	shared_atapi_backend_open_ = true;
	snprintf(shared_atapi_backend_path_, sizeof(shared_atapi_backend_path_), "%s", path ? path : "");
	storage_backend_generations_[2]++;
	return true;
}

bool NewWorldMachine::OpenSharedAtapiZipBackend(const char *path, bool writable)
{
	if (shared_atapi_backend_open_ ||
	    AtapiBackendOpenZipFile(path, writable, &shared_atapi_backend_) != 0)
		return false;
	shared_atapi_backend_open_ = true;
	snprintf(shared_atapi_backend_path_, sizeof(shared_atapi_backend_path_), "%s", path ? path : "");
	storage_backend_generations_[2]++;
	return true;
}

bool NewWorldMachine::OpenStandaloneAtapiBackend(const char *path)
{
	if (standalone_atapi_backend_open_ ||
	    AtapiBackendOpenFile(path, &standalone_atapi_backend_) != 0)
		return false;
	standalone_atapi_backend_open_ = true;
	snprintf(standalone_atapi_backend_path_, sizeof(standalone_atapi_backend_path_),
	         "%s", path ? path : "");
	storage_backend_generations_[3]++;
	return true;
}

NewWorldBackendInfo NewWorldMachine::AtaBackendInfo() const
{
	NewWorldBackendInfo info = {
		ata_backend_open_,
		ata_backend_open_ && ata_backend_.read_only != 0,
		ata_backend_open_ ? ata_backend_.total_sectors : 0,
		ata_backend_open_ ? ATA_SECTOR_SIZE : 0
	};
	return info;
}

NewWorldBackendInfo NewWorldMachine::AtaSlaveBackendInfo() const
{
	NewWorldBackendInfo info = {
		ata_slave_backend_open_,
		ata_slave_backend_open_ && ata_slave_backend_.read_only != 0,
		ata_slave_backend_open_ ? ata_slave_backend_.total_sectors : 0,
		ata_slave_backend_open_ ? ATA_SECTOR_SIZE : 0
	};
	return info;
}

NewWorldBackendInfo NewWorldMachine::SharedAtapiBackendInfo() const
{
	NewWorldBackendInfo info = {
		shared_atapi_backend_open_, shared_atapi_backend_open_ &&
			!shared_atapi_backend_.writable,
		shared_atapi_backend_open_ ? shared_atapi_backend_.total_blocks : 0,
		shared_atapi_backend_open_ ?
			(shared_atapi_backend_.block_size ? shared_atapi_backend_.block_size : ATAPI_BLOCK_SIZE) : 0
	};
	return info;
}

bool NewWorldMachine::InitialSharedCdPresent(const char *path) const
{
	// A Restart rebuilds the device's media_generation. The backend generation
	// survives it and advances even on reinsertion of the same pathname.
	return path && path[0] && shared_atapi_backend_open_ &&
	       storage_backend_generations_[2] == 1 && !shared_atapi_backend_.writable &&
	       storage_config_.shared_atapi_slave && !storage_config_.shared_atapi_zip &&
	       ata_.atapi_present && ata_.atapi.present &&
	       strcmp(path, shared_atapi_backend_path_) == 0;
}

NewWorldBackendInfo NewWorldMachine::StandaloneAtapiBackendInfo() const
{
	NewWorldBackendInfo info = {
		standalone_atapi_backend_open_, standalone_atapi_backend_open_,
		standalone_atapi_backend_open_ ? standalone_atapi_backend_.total_blocks : 0,
		standalone_atapi_backend_open_ ? ATAPI_BLOCK_SIZE : 0
	};
	return info;
}

NewWorldBackendInfo NewWorldMachine::UsbMassStorageBackendInfo() const
{
	NewWorldBackendInfo info = {
		usb_mass_storage_backend_open_,
		usb_mass_storage_backend_open_ && !usb_mass_storage_backend_.writable,
		usb_mass_storage_backend_open_ ? usb_mass_storage_backend_.total_blocks : 0,
		usb_mass_storage_backend_open_ ? USB_MSD_BLOCK_SIZE : 0
	};
	return info;
}

bool NewWorldMachine::FlushWritableStorage() const
{
	bool ok = true;
	if (ata_backend_open_ && !AtaBackendFlushFile(&ata_backend_))
		ok = false;
	if (ata_slave_backend_open_ && !AtaBackendFlushFile(&ata_slave_backend_))
		ok = false;
	if (shared_atapi_backend_open_ && !AtapiBackendFlushFile(&shared_atapi_backend_))
		ok = false;
	if (standalone_atapi_backend_open_ && !AtapiBackendFlushFile(&standalone_atapi_backend_))
		ok = false;
	if (usb_mass_storage_backend_open_ && !UsbMassStorageBackendFlushFile(&usb_mass_storage_backend_))
		ok = false;
	return ok;
}

void NewWorldMachine::CaptureStorageProfile(NewWorldStorageProfileSnapshot *out) const
{
	if (!out)
		return;
	memset(out, 0, sizeof(*out));
	out->ata_primary_qualified = ata_backend_open_ &&
		AtaBackendCaptureProfile(&ata_backend_, &out->ata_primary);
	out->ata_slave_qualified = ata_slave_backend_open_ &&
		AtaBackendCaptureProfile(&ata_slave_backend_, &out->ata_slave);
	out->atapi_shared_qualified = shared_atapi_backend_open_ &&
		AtapiBackendCaptureProfile(&shared_atapi_backend_, &out->atapi_shared);
	out->atapi_standalone_qualified = standalone_atapi_backend_open_ &&
		AtapiBackendCaptureProfile(&standalone_atapi_backend_, &out->atapi_standalone);
	memcpy(out->generations, storage_backend_generations_, sizeof(out->generations));
}

bool NewWorldMachine::ReadAtaBackendSector(uint64_t lba, void *buffer) const
{
	/* File backends deliberately zero-fill a short host read. Capacity belongs
	 * to this owner operation, so reject an out-of-range diagnostic probe before
	 * that compatibility behavior can masquerade as a real APM sector. */
	if (!ata_backend_open_ || !ata_backend_.read_sector || !buffer ||
	    lba >= ata_backend_.total_sectors)
		return false;
	return ata_backend_.read_sector(
	           ata_backend_.opaque, lba, static_cast<uint8_t *>(buffer)) == 0;
}

bool NewWorldMachine::ConfigureStorage(const NewWorldStorageConfig &config)
{
	if (storage_configured_)
		return false;
	storage_config_ = config;
	storage_configured_ = true;
	ResetStorage();
	return true;
}

void NewWorldMachine::ResetStorage()
{
	if (!storage_configured_)
		return;
	const NewWorldStorageConfig &c = storage_config_;
	if (c.ata_enabled) {
		/* #3360: a guest ATAPI START STOP UNIT eject clears ata_.atapi.present
		 * without notifying NewWorldMachine, so shared_atapi_backend_open_ stays
		 * true until ResetStorage(). Retire the ejected host backend before
		 * AtaReset() wipes ata_ so a guest-ejected disc does not silently
		 * re-insert itself on same-PID Restart. Guarding on ata_.atapi_present
		 * and guest_ejects > 0 leaves cold ConfigureStorage() untouched, and
		 * checking present == 0 preserves a disc the host later re-inserted via
		 * ExchangeSharedAtapiMedia(). */
		if (c.shared_atapi_requested && shared_atapi_backend_open_ &&
		    ata_.atapi_present && ata_.atapi.guest_ejects > 0 &&
		    ata_.atapi.present == 0) {
			AtapiBackendCloseFile(&shared_atapi_backend_);
			memset(&shared_atapi_backend_, 0, sizeof(shared_atapi_backend_));
			shared_atapi_backend_open_ = false;
			storage_backend_generations_[2]++;
		}
		AtaFlushPendingWrites(&ata_);
		/* #3360: AtaReset() zeroes per-generation ATA counters (including
		 * removable_eject_ok and slave_media_present), whereas process-exit
		 * logging in main_unix.cpp only sees the final generation. Flush the
		 * completed generation's [ATA] stats line before wiping ata_ whenever
		 * the guest actually touched the controller, so same-PID Restart
		 * preserves Gen-1 removable-eject and I/O receipts (e.g. Exchange Disk
		 * successful_removable_eject()) while cold ConfigureStorage() stays
		 * silent. Does not alter re-insertion of a configured removable slave
		 * on the next generation. */
		if (ata_.reads > 0 || ata_.writes > 0 ||
		    ata_.present_slave_commands > 0 || ata_.removable_eject_cmds > 0) {
			if (const char *ata_warn = AtaTakePendingWarning(&ata_))
				fprintf(stderr, "[ATA] warning: %s\n", ata_warn);
			char ata_stats[2048];
			if (AtaFormatStats(&ata_, ata_stats, sizeof(ata_stats)))
				fprintf(stderr, "[ATA] %s\n", ata_stats);
		}
		AtaReset(&ata_, ATA_CORE99_BASE,
		         ata_backend_open_ ? &ata_backend_ : NULL);
		if (ata_slave_backend_open_) {
			if (c.ata_slave_removable)
				AtaConfigureRemovableSlave(&ata_, &ata_slave_backend_);
			else
				AtaBindSlaveBackend(&ata_, &ata_slave_backend_);
		}
		if (c.shared_atapi_requested)
			AtaConfigureAtapi(
			    &ata_, shared_atapi_backend_open_ ? &shared_atapi_backend_ : NULL,
			    c.shared_atapi_slave);
		if (c.atapi_pacing_clock)
			AtapiBindPacingClock(&ata_.atapi, c.atapi_pacing_clock,
			                     c.atapi_pacing_clock_opaque);
		if (c.shared_atapi_requested && c.shared_atapi_zip)
			AtapiConfigureZip(&ata_.atapi);
		if (c.irq_enabled)
			AtaBindIRQOutput(&ata_, c.ata_irq_output, c.ata_irq_output_opaque);
		if (c.ata_dma_kick)
			AtaBindDmaKick(&ata_, c.ata_dma_kick, c.ata_dma_kick_opaque);
	}
	if (c.dbdma_enabled) {
		DbdmaReset(&ata_dbdma_, DBDMA_ATA_CORE99_BASE);
		if (c.dbdma_bind_enabled) {
			DbdmaBindMemory(&ata_dbdma_, c.dbdma_memory,
			                c.dbdma_memory_opaque);
			DbdmaBindTransfer(&ata_dbdma_, c.dbdma_transfer,
			                  c.dbdma_transfer_opaque);
			if (c.dbdma_irq)
				DbdmaBindIRQ(&ata_dbdma_, c.dbdma_irq, c.dbdma_irq_opaque);
		}
	}
	if (c.standalone_atapi_enabled) {
		if (standalone_atapi_backend_open_ && atapi_.guest_ejects > 0 &&
		    atapi_.present == 0) {
			AtapiBackendCloseFile(&standalone_atapi_backend_);
			memset(&standalone_atapi_backend_, 0,
			       sizeof(standalone_atapi_backend_));
			standalone_atapi_backend_open_ = false;
			storage_backend_generations_[3]++;
		}
		AtapiReset(&atapi_, c.standalone_atapi_base,
		           standalone_atapi_backend_open_
		               ? &standalone_atapi_backend_ : NULL);
		if (c.irq_enabled)
			AtapiBindIRQOutput(&atapi_, c.atapi_irq_output,
			                   c.atapi_irq_output_opaque);
		if (c.atapi_pacing_clock)
			AtapiBindPacingClock(&atapi_, c.atapi_pacing_clock,
			                     c.atapi_pacing_clock_opaque);
	}
}

bool NewWorldMachine::RegisterStorageMMIO(
	const NewWorldStorageMMIOConfig &config)
{
	if (storage_mmio_registration_attempted_ || !storage_configured_ ||
	    !config.register_region)
		return false;
	const NewWorldStorageConfig &c = storage_config_;
	if ((c.ata_enabled && (!config.ata_read || !config.ata_write)) ||
	    (c.dbdma_enabled &&
	     (!config.dbdma_read || !config.dbdma_write)) ||
	    (c.standalone_atapi_enabled &&
	     (!config.atapi_read || !config.atapi_write)))
		return false;
	storage_mmio_registration_attempted_ = true;

	ata_mmio_ = MMIODevice{ "dev-ata", &ata_, config.ata_read,
	                       config.ata_write, NULL };
	ata_dbdma_mmio_ = MMIODevice{ "ata-dbdma", &ata_dbdma_,
	                             config.dbdma_read, config.dbdma_write, NULL };
	atapi_mmio_ = MMIODevice{ "dev-atapi", &atapi_, config.atapi_read,
	                         config.atapi_write, NULL };

	/* DBDMA is a property of the shared KeyLargo controller, not of whichever
	 * task-file model answers. Keep it visible for ATA or standalone ATAPI; an
	 * ATAPI-only boot otherwise stalls during enumeration before issuing PACKET. */
	return (!c.ata_enabled ||
	        config.register_region(ATA_CORE99_BASE, ATA_REGION_SPAN,
	                               MMIO_TRAPPED, &ata_mmio_)) &&
	       (!c.dbdma_enabled ||
	        config.register_region(DBDMA_ATA_CORE99_BASE,
	                               DBDMA_ATA_REGION_SPAN,
	                               MMIO_TRAPPED, &ata_dbdma_mmio_)) &&
	       (!c.standalone_atapi_enabled ||
	        config.register_region(c.standalone_atapi_base,
	                               ATAPI_REGION_SPAN,
	                               MMIO_TRAPPED, &atapi_mmio_));
}

bool NewWorldMachine::ExchangeSharedAtapiMedia(
	AtapiBackend *incoming, bool insert, bool require_empty,
	AtapiBackend *retired, bool *occupied, uint64_t *generation,
	const char *incoming_path)
{
	if (occupied)
		*occupied = false;
	if (!storage_configured_ || !storage_config_.ata_enabled ||
	    !ata_.atapi_present)
		return false;
	/* Runtime exchange is currently the product CD tray. A direct-access Zip
	 * drive has fixed 512-byte geometry and writable-media semantics; accepting
	 * the UI's 2048-byte read-only backend here would corrupt its identity after
	 * insertion. Keep the diagnostic cold-configured until it owns a typed UI. */
	if (storage_config_.shared_atapi_zip)
		return false;
	if (require_empty && ata_.atapi.present) {
		if (occupied)
			*occupied = true;
		return false;
	}
	if (insert) {
		if (!incoming || !incoming->opaque)
			return false;
	}
	/* Never overwrite the sole owning handle unless the caller accepts the
	 * retired copy. This makes a failed swap leak-free as well as atomic. */
	if (shared_atapi_backend_open_ && !retired)
		return false;
	if (retired) {
		memset(retired, 0, sizeof(*retired));
		if (shared_atapi_backend_open_)
			*retired = shared_atapi_backend_;
	}
	if (insert) {
		shared_atapi_backend_ = *incoming;
		memset(incoming, 0, sizeof(*incoming));
		shared_atapi_backend_open_ = true;
		snprintf(shared_atapi_backend_path_, sizeof(shared_atapi_backend_path_),
		         "%s", incoming_path ? incoming_path : "");
		AtaSetAtapiMedia(&ata_, &shared_atapi_backend_);
	} else {
		memset(&shared_atapi_backend_, 0, sizeof(shared_atapi_backend_));
		shared_atapi_backend_open_ = false;
		shared_atapi_backend_path_[0] = '\0';
		AtaSetAtapiMedia(&ata_, NULL);
	}
	storage_backend_generations_[2]++;
	if (generation)
		*generation = ata_.atapi.media_generation;
	return true;
}

/*
 * Clean-room storage flush durability (StopStorage -> FlushWritableStorage,
 * F_FULLFSYNC on macOS, ATA 0xE7/0xEA FLUSH CACHE) and preflight media bounds check.
 *
 * Behavioral/contract inspiration (Tier 2, zero code copied): Ptolemy v1.0-gold
 * (dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
 * src/block.c, src/ata.c, product/InstallCore.swift, GPL-2.0-or-later):
 *   - F_FULLFSYNC on explicit flush and teardown; ATA 0xE7/0xEA failing with
 *     device error rather than silent success when durability fails;
 *   - APM / HFS+ / bare-HFS volume bitmap extent check against logical st_size.
 * Implemented independently against SheepStation's NewWorldMachine, AtaDevice,
 * AtapiDevice, UsbMassStorage, and sheeplib/preflight.py contracts.
 */
void NewWorldMachine::StopStorage()
{
	/* Detach consumers before freeing the host-file adapter. Shutdown currently
	 * quiesces producers first, but the machine ownership API must remain safe
	 * if a later caller resets or advances USB after storage teardown. */
	usb_ohci_.mass_storage = NULL;
	memset(&usb_mass_storage_.backend, 0, sizeof(usb_mass_storage_.backend));
	AtaFlushPendingWrites(&ata_);
	(void)FlushWritableStorage();
	// Snapshot validation consults these borrowed adapters even when idle.
	ata_.backend = {};
	ata_.slave_backend = {};
	if (ata_backend_open_)
		AtaBackendCloseFile(&ata_backend_);
	if (ata_slave_backend_open_)
		AtaBackendCloseFile(&ata_slave_backend_);
	if (shared_atapi_backend_open_)
		AtapiBackendCloseFile(&shared_atapi_backend_);
	if (standalone_atapi_backend_open_)
		AtapiBackendCloseFile(&standalone_atapi_backend_);
	if (usb_mass_storage_backend_open_)
		UsbMassStorageBackendCloseFile(&usb_mass_storage_backend_);
	ata_backend_open_ = false;
	ata_slave_backend_open_ = false;
	shared_atapi_backend_open_ = false;
	standalone_atapi_backend_open_ = false;
	usb_mass_storage_backend_open_ = false;
	ata_backend_path_[0] = '\0';
	ata_slave_backend_path_[0] = '\0';
	shared_atapi_backend_path_[0] = '\0';
	standalone_atapi_backend_path_[0] = '\0';
	usb_mass_storage_backend_path_[0] = '\0';
	memset(&ata_backend_, 0, sizeof(ata_backend_));
	memset(&ata_slave_backend_, 0, sizeof(ata_slave_backend_));
	memset(&shared_atapi_backend_, 0, sizeof(shared_atapi_backend_));
	memset(&standalone_atapi_backend_, 0, sizeof(standalone_atapi_backend_));
	memset(&usb_mass_storage_backend_, 0, sizeof(usb_mass_storage_backend_));
}

bool NewWorldMachine::ConfigureCore(const NewWorldCoreConfig &config)
{
	if (core_configured_)
		return false;
	core_config_ = config;
	core_configured_ = true;
	core_openpic_enabled_ = config.openpic_enabled;
	/* Configuration is the only transition into the registrable state. Perform
	 * the cold reset here so no caller can expose zero-initialized device state
	 * by forgetting a separate lifecycle call before RegisterCoreMMIO. */
	ResetConfiguredCore(false, false);
	return true;
}

void NewWorldMachine::ResetConfiguredCore(bool preserve_cuda_pram,
	                                      bool restart)
{
	const NewWorldCoreConfig &c = core_config_;
	uint8_t pram[CUDA_PRAM_SIZE];
	uint8_t pmu_pram[PMU_PRAM_SIZE];
	uint8_t pmu_nvram[PMU_NVRAM_SIZE];
	if (preserve_cuda_pram) {
		memcpy(pram, cuda_.pram, sizeof(pram));
		memcpy(pmu_pram, pmu_.pram, sizeof(pmu_pram));
		memcpy(pmu_nvram, pmu_.nvram, sizeof(pmu_nvram));
	}

	if (c.openpic_enabled) {
		OpenPICReset(&openpic_, OPENPIC_CORE99_BASE);
		if (restart)
			ResetPciSharedIRQs();
	}
	SCCReset(&scc_, kSccCore99Base);
	VIAReset(&via_, kViaCore99Base,
	         c.via_now_ticks, c.via_clock_opaque);
	ADBStubReset(&adb_);
	CudaReset(&cuda_, c.cuda_now_mac, c.cuda_clock_opaque);
	PmuReset(&pmu_, c.cuda_now_mac, c.cuda_clock_opaque);
	KeyLargoGPIOReset(&gpio_, KEYLARGO_GPIO_BASE);
	if (MachineExperimentalCore99G4Enabled())
		Core99UniNorthReset(&s_uninorth);
	if (preserve_cuda_pram) {
		memcpy(cuda_.pram, pram, sizeof(pram));
		memcpy(pmu_.pram, pmu_pram, sizeof(pmu_pram));
		memcpy(pmu_.nvram, pmu_nvram, sizeof(pmu_nvram));
	}
}

struct PmuGpioExtIntUpdate {
	KeyLargoGPIO *gpio;
	bool asserted;
};

static void pmu_gpio_extint_locked(void *opaque)
{
	PmuGpioExtIntUpdate *u = static_cast<PmuGpioExtIntUpdate *>(opaque);
	KeyLargoGPIOSetExtInt1(u->gpio, u->asserted);
}

static void pmu_extirq_dispatch(void *opaque, bool asserted)
{
	NewWorldMachine *m = static_cast<NewWorldMachine *>(opaque);
	/* Keep strict lock order: VIA -> GPIO -> OpenPIC. In standalone unit tests
	 * without a registered bus region, fall back to direct update. */
	if (m->core_config().locked_call) {
		PmuGpioExtIntUpdate u = { &m->gpio(), asserted };
		if (m->core_config().locked_call(KEYLARGO_GPIO_BASE,
		                                 pmu_gpio_extint_locked, &u))
			return;
	}
	KeyLargoGPIOSetExtInt1(&m->gpio(), asserted);
}

void NewWorldMachine::ResetCoreCold()
{
	if (core_configured_)
		ResetConfiguredCore(false, false);
}

void NewWorldMachine::ResetCoreForRestart()
{
	if (core_configured_)
		ResetConfiguredCore(true, true);
}

/* #1128: read-only VIA state for the Cuda stall report. Static so it can be a
 * plain function pointer; the opaque is the same VIA the shift-register hooks
 * already carry, so no new ownership is introduced. */
size_t NewWorldMachine::CudaVIAStateThunk(void *via_opaque, char *buf, size_t buflen)
{
	if (!via_opaque || !buf || !buflen) return 0;
	return VIAFormatState(static_cast<const VIA6522 *>(via_opaque), buf, buflen);
}

void NewWorldMachine::BindCore()
{
	if (!core_configured_)
		return;
	const NewWorldCoreConfig &bindings = core_config_;
	if (bindings.use_pmu) {
		PmuBindADB(&pmu_, bindings.cuda_adb, bindings.cuda_adb_opaque);
		PmuBindBatteryStore(&pmu_, bindings.pmu_battery_store);
		PmuBindSystemControl(&pmu_, bindings.cuda_system_control,
		                     bindings.cuda_system_control_opaque);
		PmuBindExtIrq(&pmu_, pmu_extirq_dispatch, this);
		PmuBindBacklight(&pmu_, bindings.pmu_backlight, bindings.pmu_backlight_opaque);
		VIABindPmu(&via_, &pmu_);
		VIABindScheduler(&via_, bindings.scheduler, bindings.locked_call);
		if (bindings.cuda_timer_delivery_enabled) {
			PmuBindTimerDelivery(&pmu_, bindings.cuda_schedule,
			                     bindings.cuda_schedule_opaque,
			                     bindings.cuda_latch, bindings.cuda_latch_opaque);
			PmuBindIERReady(&pmu_, bindings.cuda_ier_ready);
		}
	} else {
		CudaBindADB(&cuda_, bindings.cuda_adb, bindings.cuda_adb_opaque);
		CudaBindSystemControl(&cuda_, bindings.cuda_system_control,
		                      bindings.cuda_system_control_opaque);
		VIABindCuda(&via_, &cuda_);
		VIABindScheduler(&via_, bindings.scheduler, bindings.locked_call);
		if (bindings.cuda_timer_delivery_enabled) {
			CudaBindTimerDelivery(&cuda_, bindings.cuda_schedule,
			                      bindings.cuda_schedule_opaque,
			                      bindings.cuda_latch, bindings.cuda_latch_opaque);
			CudaBindIERReady(&cuda_, bindings.cuda_ier_ready);
			/* #1128: let the Cuda stall report read the VIA's interrupt state. This
			 * machine owns both devices, so the binding lives here rather than
			 * coupling the device headers to each other. */
			CudaBindVIAState(&cuda_, &NewWorldMachine::CudaVIAStateThunk);
			CudaSetTimerDeliveryPassive(
			    &cuda_, bindings.cuda_timer_delivery_passive ? 1 : 0);
		}
	}

	if (bindings.openpic_enabled) {
		OpenPICBindOutput(&openpic_, bindings.openpic_output,
		                  bindings.openpic_output_opaque);
		SCCBindIRQOutput(&scc_, bindings.scc_irq_output,
		                 bindings.scc_irq_output_opaque);
		VIABindIRQOutput(&via_, bindings.via_irq_output,
		                 bindings.via_irq_output_opaque);
		if (bindings.use_pmu)
			KeyLargoGPIOBindIRQOutput(&gpio_, bindings.gpio_irq_output,
			                          bindings.gpio_irq_output_opaque);
	}
}

static const uint32_t kUsbHidMouseStateTag = 0x304D4855u; /* "UHM0" */
// v1 is byte-for-byte legacy. Even in boot protocol the guest may retain
// report-mode TDs, so require the same descriptor on both sides of restore.
static uint16_t UsbHidMouseStateVersion()
{
	return usb_hid_mouse_wide() ? 2u : 1u;
}

static bool SaveUsbHidMouse(const UsbHidMouse &m, DeviceStateWriter &w)
{
	if (m.protocol > 1 || m.button_queue.read_index >= MOUSE_BUTTON_QUEUE_CAPACITY ||
	    m.button_queue.count > MOUSE_BUTTON_QUEUE_CAPACITY)
		return false;
	if (!w.BeginBlock(kUsbHidMouseStateTag, UsbHidMouseStateVersion()))
		return false;
	if (!w.WriteU8(m.address) ||
	    !w.WriteU8(m.configured) ||
	    !w.WriteU8(m.protocol) ||
	    !w.WriteU8(m.idle_rate) ||
	    !w.WriteBool(m.remote_wakeup) ||
	    !w.WriteI32(m.dx) ||
	    !w.WriteI32(m.dy) ||
	    !w.WriteU8((uint8_t)m.wheel) ||
	    !w.WriteU8(m.buttons) ||
	    !w.WriteU8(m.last_buttons) ||
	    !w.WriteBytes(m.button_queue.states, sizeof(m.button_queue.states)) ||
	    !w.WriteU8(m.button_queue.read_index) ||
	    !w.WriteU8(m.button_queue.count) ||
	    !w.WriteU8(m.button_queue.current) ||
	    !w.WriteBool(m.button_queue.needs_convergence) ||
	    !w.WriteU64(m.button_queue.transitions_in) ||
	    !w.WriteU64(m.button_queue.transitions_out) ||
	    !w.WriteU64(m.button_queue.duplicates_coalesced) ||
	    !w.WriteU64(m.button_queue.overflow_dropped) ||
	    !w.WriteU64(m.units_in) ||
	    !w.WriteU64(m.units_out) ||
	    !w.WriteU64(m.reports_sent) ||
	    !w.WriteU64(m.units_superseded) ||
	    !w.WriteU64(m.clamped_reports))
		return false;
	return w.EndBlock();
}

static bool LoadUsbHidMouse(UsbHidMouse &m, DeviceStateReader &r)
{
	DeviceStateReader sub;
	if (!r.ReadBlock(kUsbHidMouseStateTag, UsbHidMouseStateVersion(), &sub))
		return false;

	UsbHidMouse tmp;
	memset(&tmp, 0, sizeof(tmp));
	uint8_t wheel_u8 = 0;
	if (!sub.ReadU8(&tmp.address) ||
	    !sub.ReadU8(&tmp.configured) ||
	    !sub.ReadU8(&tmp.protocol) ||
	    !sub.ReadU8(&tmp.idle_rate) ||
	    !sub.ReadBool(&tmp.remote_wakeup) ||
	    !sub.ReadI32(&tmp.dx) ||
	    !sub.ReadI32(&tmp.dy) ||
	    !sub.ReadU8(&wheel_u8) ||
	    !sub.ReadU8(&tmp.buttons) ||
	    !sub.ReadU8(&tmp.last_buttons) ||
	    !sub.ReadBytes(tmp.button_queue.states, sizeof(tmp.button_queue.states)) ||
	    !sub.ReadU8(&tmp.button_queue.read_index) ||
	    !sub.ReadU8(&tmp.button_queue.count) ||
	    !sub.ReadU8(&tmp.button_queue.current) ||
	    !sub.ReadBool(&tmp.button_queue.needs_convergence) ||
	    !sub.ReadU64(&tmp.button_queue.transitions_in) ||
	    !sub.ReadU64(&tmp.button_queue.transitions_out) ||
	    !sub.ReadU64(&tmp.button_queue.duplicates_coalesced) ||
	    !sub.ReadU64(&tmp.button_queue.overflow_dropped) ||
	    !sub.ReadU64(&tmp.units_in) ||
	    !sub.ReadU64(&tmp.units_out) ||
	    !sub.ReadU64(&tmp.reports_sent) ||
	    !sub.ReadU64(&tmp.units_superseded) ||
	    !sub.ReadU64(&tmp.clamped_reports) ||
	    !sub.ExpectEOF())
		return false;

	if (tmp.protocol > 1 || tmp.button_queue.read_index >= MOUSE_BUTTON_QUEUE_CAPACITY ||
	    tmp.button_queue.count > MOUSE_BUTTON_QUEUE_CAPACITY)
		return false;

	tmp.wheel = (int8_t)wheel_u8;
	tmp.pointer_trace = m.pointer_trace;
	m = tmp;
	return true;
}

static const uint32_t kUsbHidGamepadStateTag = 0x44415047u; /* "GPAD" */
static const uint16_t kUsbHidGamepadStateVersion = 1u;

static bool SaveUsbHidGamepad(const UsbHidGamepad &g, DeviceStateWriter &w)
{
	if (g.protocol > 1u || g.hat > UHG_HAT_CENTERED)
		return false;
	if (!w.BeginBlock(kUsbHidGamepadStateTag, kUsbHidGamepadStateVersion))
		return false;
	if (!w.WriteU8(g.address) ||
	    !w.WriteU8(g.configured) ||
	    !w.WriteU8(g.protocol) ||
	    !w.WriteU8(g.idle_rate) ||
	    !w.WriteBool(g.remote_wakeup))
		return false;
	for (int i = 0; i < 4; ++i) {
		if (!w.WriteU8((uint8_t)g.axes[i]))
			return false;
	}
	if (!w.WriteU8(g.triggers[0]) ||
	    !w.WriteU8(g.triggers[1]) ||
	    !w.WriteU8(g.hat) ||
	    !w.WriteU16(g.buttons) ||
	    !w.WriteBool(g.dirty) ||
	    !w.WriteU64(g.reports_sent) ||
	    !w.WriteU64(g.state_updates))
		return false;
	return w.EndBlock();
}

static bool LoadUsbHidGamepad(UsbHidGamepad &g, DeviceStateReader &r)
{
	DeviceStateReader sub;
	if (!r.ReadBlock(kUsbHidGamepadStateTag, kUsbHidGamepadStateVersion, &sub))
		return false;

	UsbHidGamepad tmp;
	memset(&tmp, 0, sizeof(tmp));
	uint8_t axes_u8[4] = { 0, 0, 0, 0 };
	if (!sub.ReadU8(&tmp.address) ||
	    !sub.ReadU8(&tmp.configured) ||
	    !sub.ReadU8(&tmp.protocol) ||
	    !sub.ReadU8(&tmp.idle_rate) ||
	    !sub.ReadBool(&tmp.remote_wakeup))
		return false;
	for (int i = 0; i < 4; ++i) {
		if (!sub.ReadU8(&axes_u8[i]))
			return false;
		tmp.axes[i] = (int8_t)axes_u8[i];
	}
	if (!sub.ReadU8(&tmp.triggers[0]) ||
	    !sub.ReadU8(&tmp.triggers[1]) ||
	    !sub.ReadU8(&tmp.hat) ||
	    !sub.ReadU16(&tmp.buttons) ||
	    !sub.ReadBool(&tmp.dirty) ||
	    !sub.ReadU64(&tmp.reports_sent) ||
	    !sub.ReadU64(&tmp.state_updates) ||
	    !sub.ExpectEOF())
		return false;

	if (tmp.protocol > 1u || tmp.hat > UHG_HAT_CENTERED)
		return false;

	g = tmp;
	return true;
}

static const uint32_t kUsbMassStorageStateTag = 0x44534D55u; /* "UMSD" */
static const uint16_t kUsbMassStorageStateVersion = 1u;

static bool SaveUsbMassStorage(const UsbMassStorage &s, DeviceStateWriter &w)
{
	if (s.cbw_pos > sizeof(s.cbw) ||
	    s.block_pos > USB_MSD_BLOCK_SIZE ||
	    s.block_valid > USB_MSD_BLOCK_SIZE ||
	    s.csw_pos > sizeof(s.csw))
		return false;
	if (!w.BeginBlock(kUsbMassStorageStateTag, kUsbMassStorageStateVersion))
		return false;
	if (!w.WriteU8(s.address) ||
	    !w.WriteU8(s.configured) ||
	    !w.WriteU8(s.phase) ||
	    !w.WriteU8(s.sense_key) ||
	    !w.WriteU8(s.sense_asc) ||
	    !w.WriteU8(s.sense_ascq) ||
	    !w.WriteBytes(s.cbw, sizeof(s.cbw)) ||
	    !w.WriteU8(s.cbw_pos) ||
	    !w.WriteU8(s.cdb_len) ||
	    !w.WriteU8(s.command_status) ||
	    !w.WriteU32(s.tag) ||
	    !w.WriteU32(s.host_transfer_len) ||
	    !w.WriteU32(s.transferred) ||
	    !w.WriteU64(s.lba) ||
	    !w.WriteU32(s.blocks_left) ||
	    !w.WriteU16(s.block_pos) ||
	    !w.WriteU16(s.block_valid) ||
	    !w.WriteBytes(s.block, s.block_valid) ||
	    !w.WriteBytes(s.csw, sizeof(s.csw)) ||
	    !w.WriteU8(s.csw_pos) ||
	    !w.WriteU64(s.cbws) ||
	    !w.WriteU64(s.csws) ||
	    !w.WriteU64(s.blocks_read) ||
	    !w.WriteU64(s.blocks_written) ||
	    !w.WriteU64(s.malformed_cbws) ||
	    !w.WriteU64(s.command_failures) ||
	    !w.WriteU64(s.backend_errors))
		return false;
	return w.EndBlock();
}

static bool LoadUsbMassStorage(UsbMassStorage &s, DeviceStateReader &r)
{
	DeviceStateReader sub;
	if (!r.ReadBlock(kUsbMassStorageStateTag, kUsbMassStorageStateVersion, &sub))
		return false;

	UsbMassStorage tmp;
	memset(&tmp, 0, sizeof(tmp));
	if (!sub.ReadU8(&tmp.address) ||
	    !sub.ReadU8(&tmp.configured) ||
	    !sub.ReadU8(&tmp.phase) ||
	    !sub.ReadU8(&tmp.sense_key) ||
	    !sub.ReadU8(&tmp.sense_asc) ||
	    !sub.ReadU8(&tmp.sense_ascq) ||
	    !sub.ReadBytes(tmp.cbw, sizeof(tmp.cbw)) ||
	    !sub.ReadU8(&tmp.cbw_pos) ||
	    !sub.ReadU8(&tmp.cdb_len) ||
	    !sub.ReadU8(&tmp.command_status) ||
	    !sub.ReadU32(&tmp.tag) ||
	    !sub.ReadU32(&tmp.host_transfer_len) ||
	    !sub.ReadU32(&tmp.transferred) ||
	    !sub.ReadU64(&tmp.lba) ||
	    !sub.ReadU32(&tmp.blocks_left) ||
	    !sub.ReadU16(&tmp.block_pos) ||
	    !sub.ReadU16(&tmp.block_valid))
		return false;

	if (tmp.cbw_pos > sizeof(tmp.cbw) ||
	    tmp.block_valid > USB_MSD_BLOCK_SIZE ||
	    tmp.block_pos > tmp.block_valid)
		return false;
	if (tmp.block_valid > 0 && !sub.ReadBytes(tmp.block, tmp.block_valid))
		return false;

	if (!sub.ReadBytes(tmp.csw, sizeof(tmp.csw)) ||
	    !sub.ReadU8(&tmp.csw_pos) ||
	    !sub.ReadU64(&tmp.cbws) ||
	    !sub.ReadU64(&tmp.csws) ||
	    !sub.ReadU64(&tmp.blocks_read) ||
	    !sub.ReadU64(&tmp.blocks_written) ||
	    !sub.ReadU64(&tmp.malformed_cbws) ||
	    !sub.ReadU64(&tmp.command_failures) ||
	    !sub.ReadU64(&tmp.backend_errors) ||
	    !sub.ExpectEOF())
		return false;

	if (tmp.csw_pos > sizeof(tmp.csw))
		return false;

	/* Preserve wired host block backend across restore. */
	tmp.backend = s.backend;
	s = tmp;
	return true;
}

bool NewWorldMachine::HasInFlightDMA() const
{
	// Sound Manager keeps AWACS circular audio rings in DBDMA_RUN | DBDMA_ACTIVE
	// whenever audio is open, so check only transient mid-callback execution
	// rather than DbdmaHasInFlightDMA() on AWACS channels.
	return AtaHasInFlightDMA(&ata_) ||
	       AtapiHasInFlightDMA(&atapi_) ||
	       DbdmaHasInFlightDMA(&ata_dbdma_) ||
	       UsbOhciHasInFlightDMA(&usb_ohci_) ||
	       awacs_tx_dbdma_.executing ||
	       awacs_rx_dbdma_.executing ||
	       (gmac_enabled() && GmacHasInFlightDMA(&gmac_));
}

static const uint32_t kNewWorldMachineStateTag = 0x434D574Eu; /* "NWMC" */
static const uint16_t kNewWorldMachineStateVersion = 3u;

bool NewWorldMachine::SaveState(DeviceStateWriter &w) const
{
	const uint64_t now = (producers_configured_ && producer_config_.now_ns)
	    ? producer_config_.now_ns(producer_config_.clock_opaque) : 0;
	const bool display_vbl_active = producers_running_ && display_vbl_timer_ != 0;
	const bool usb_hid_active = producers_running_ && usb_hid_timer_ != 0;
	const bool usb_frame_active = producers_running_ && usb_frame_timer_ != 0;
	const bool awacs_active = producers_running_ && awacs_timer_ != 0;
	const uint64_t display_vbl_rem =
	    (display_vbl_active && display_vbl_deadline_ns_ > now)
	        ? (display_vbl_deadline_ns_ - now) : 0;
	const uint64_t usb_hid_rem =
	    (usb_hid_active && usb_hid_deadline_ns_ > now)
	        ? (usb_hid_deadline_ns_ - now) : 0;
	const uint64_t usb_frame_rem =
	    (usb_frame_active && usb_frame_deadline_ns_ > now)
	        ? (usb_frame_deadline_ns_ - now) : 0;
	const uint64_t awacs_rem =
	    (awacs_active && awacs_deadline_ns_ > now)
	        ? (awacs_deadline_ns_ - now) : 0;

	if (!w.BeginBlock(kNewWorldMachineStateTag, kNewWorldMachineStateVersion))
		return false;
	if (!w.WriteU32(usb_hid_ready_ticks_) ||
	    !w.WriteBool(usb_hid_mouse_connected_) ||
	    !w.WriteU32(usb_mass_storage_ready_ticks_) ||
	    !w.WriteBool(usb_mass_storage_connected_) ||
	    !w.WriteBool(producers_running_) ||
	    !w.WriteBool(display_vbl_active) ||
	    !w.WriteU64(display_vbl_rem) ||
	    !w.WriteBool(usb_hid_active) ||
	    !w.WriteU64(usb_hid_rem) ||
	    !w.WriteBool(usb_frame_active) ||
	    !w.WriteU64(usb_frame_rem))
		return false;

	if (!scc_.SaveState(w) ||
	    !via_.SaveState(w) ||
	    !cuda_.SaveState(w) ||
	    !pmu_.SaveState(w) ||
	    !gpio_.SaveState(w) ||
	    !adb_.SaveState(w) ||
	    !openpic_.SaveState(w) ||
	    !usb_ohci_.SaveState(w) ||
	    !SaveUsbHidMouse(usb_hid_mouse_, w) ||
	    !SaveUsbMassStorage(usb_mass_storage_, w) ||
	    !display_.SaveState(w) ||
	    !ata_.SaveState(w) ||
	    !atapi_.SaveState(w) ||
	    !ata_dbdma_.SaveState(w) ||
	    !SaveUsbHidGamepad(usb_hid_gamepad_, w) ||
	    !w.WriteU32(usb_hid_gamepad_ready_ticks_) ||
	    !awacs_.SaveState(w) ||
	    !awacs_tx_dbdma_.SaveState(w) ||
	    !awacs_rx_dbdma_.SaveState(w) ||
	    !w.WriteBool(awacs_active) ||
	    !w.WriteU64(awacs_rem))
		return false;

	return w.EndBlock();
}

bool NewWorldMachine::LoadState(DeviceStateReader &r, uint64_t fresh_now_ns)
{
	DeviceStateReader sub;
	uint32_t tag = 0;
	uint16_t version = 0;
	uint16_t flags = 0;
	if (!r.ReadAnyBlock(&tag, &version, &flags, &sub))
		return false;
	if (tag != kNewWorldMachineStateTag ||
	    (version != 1u && version != 2u && version != kNewWorldMachineStateVersion))
		return false;

	uint32_t hid_ready_ticks_v = 0, msd_ready_ticks_v = 0;
	bool hid_connected_v = false, msd_connected_v = false;
	bool producers_running_v = false;
	bool display_vbl_active = false, usb_hid_active = false, usb_frame_active = false;
	uint64_t display_vbl_rem = 0, usb_hid_rem = 0, usb_frame_rem = 0;

	if (!sub.ReadU32(&hid_ready_ticks_v) ||
	    !sub.ReadBool(&hid_connected_v) ||
	    !sub.ReadU32(&msd_ready_ticks_v) ||
	    !sub.ReadBool(&msd_connected_v) ||
	    !sub.ReadBool(&producers_running_v) ||
	    !sub.ReadBool(&display_vbl_active) ||
	    !sub.ReadU64(&display_vbl_rem) ||
	    !sub.ReadBool(&usb_hid_active) ||
	    !sub.ReadU64(&usb_hid_rem) ||
	    !sub.ReadBool(&usb_frame_active) ||
	    !sub.ReadU64(&usb_frame_rem))
		return false;

	/* Pre-validate framing of all nested sub-blocks (14 in v1, 15 +
	 * usb_hid_gamepad_ready_ticks_ in v2, +3 AWACS blocks & timer in v3)
	 * before clearing timers. */
	const int expected_blocks = (version == 1u) ? 14 : 15;
	{
		DeviceStateReader probe = sub;
		for (int i = 0; i < expected_blocks; ++i) {
			DeviceStateReader dummy;
			if (!probe.ReadAnyBlock(NULL, NULL, NULL, &dummy))
				return false;
		}
		if (version >= 2u) {
			uint32_t gp_ready_tmp = 0;
			if (!probe.ReadU32(&gp_ready_tmp))
				return false;
		}
		if (version >= 3u) {
			for (int i = 0; i < 3; ++i) {
				DeviceStateReader dummy;
				if (!probe.ReadAnyBlock(NULL, NULL, NULL, &dummy))
					return false;
			}
			bool awacs_active_tmp = false;
			uint64_t awacs_rem_tmp = 0;
			if (!probe.ReadBool(&awacs_active_tmp) ||
			    !probe.ReadU64(&awacs_rem_tmp))
				return false;
		}
		if (!probe.ExpectEOF())
			return false;
	}

	/* Clear all scheduled events on bound scheduler(s) before devices re-arm
	 * their own timers from restored state (single timer ownership). */
	producer_generation_.fetch_add(1, std::memory_order_acq_rel);
	if (producers_configured_ && producer_config_.scheduler)
		producer_config_.scheduler->cancel_all_events();
	if (core_configured_ && core_config_.scheduler &&
	    (!producers_configured_ || core_config_.scheduler != producer_config_.scheduler))
		core_config_.scheduler->cancel_all_events();
	display_vbl_timer_ = usb_hid_timer_ = usb_frame_timer_ = awacs_timer_ = ati_vblank_timer_ = 0;
	display_vbl_deadline_ns_ = usb_hid_deadline_ns_ = usb_frame_deadline_ns_ = awacs_deadline_ns_ = ati_vblank_deadline_ns_ = 0;
	producers_running_ = false;

	if (!scc_.LoadState(sub) ||
	    !via_.LoadState(sub) ||
	    !cuda_.LoadState(sub) ||
	    !pmu_.LoadState(sub) ||
	    !gpio_.LoadState(sub) ||
	    !adb_.LoadState(sub) ||
	    !openpic_.LoadState(sub) ||
	    !usb_ohci_.LoadState(sub, fresh_now_ns) ||
	    !LoadUsbHidMouse(usb_hid_mouse_, sub) ||
	    !LoadUsbMassStorage(usb_mass_storage_, sub) ||
	    !display_.LoadState(sub) ||
	    !ata_.LoadState(sub) ||
	    !atapi_.LoadState(sub) ||
	    !ata_dbdma_.LoadState(sub))
		return false;

	UsbHidGamepad restored_gamepad;
	usb_hid_gamepad_reset(&restored_gamepad);
	uint32_t gp_ready_ticks_v = 0;
	if (version >= 2u) {
		if (!LoadUsbHidGamepad(restored_gamepad, sub) ||
		    !sub.ReadU32(&gp_ready_ticks_v))
			return false;
	}
	bool awacs_active = false;
	uint64_t awacs_rem = 0;
	if (version >= 3u) {
		if (!awacs_.LoadState(sub) ||
		    !awacs_tx_dbdma_.LoadState(sub) ||
		    !awacs_rx_dbdma_.LoadState(sub) ||
		    !sub.ReadBool(&awacs_active) ||
		    !sub.ReadU64(&awacs_rem))
			return false;
	}
	if (!sub.ExpectEOF())
		return false;

	if (version < 3u) {
		ResetAwacs();
		BindAwacsIRQs();
	}

	usb_hid_ready_ticks_ = hid_ready_ticks_v;
	usb_hid_mouse_connected_ = hid_connected_v;
	usb_hid_gamepad_ = restored_gamepad;
	usb_hid_gamepad_ready_ticks_ = gp_ready_ticks_v;
	usb_hid_gamepad_connected_ =
	    usb_config_.hid_gamepad_enabled &&
	    !(usb_config_.mass_storage_enabled && usb_mass_storage_backend_open_) &&
	    ((usb_ohci_.connected_mask & 2u) != 0);
	usb_mass_storage_ready_ticks_ = msd_ready_ticks_v;
	usb_mass_storage_connected_ = msd_connected_v;

	/* Re-arm machine-owned periodic producers with their restored remaining deltas. */
	if (producers_running_v && producers_configured_ && producer_config_.scheduler) {
		EventScheduler *scheduler = producer_config_.scheduler;
		const uint32_t generation =
			producer_generation_.fetch_add(1, std::memory_order_acq_rel) + 1;
		if (display_vbl_active && display_configured_) {
			display_vbl_deadline_ns_ = fresh_now_ns + display_vbl_rem;
			display_vbl_timer_ = scheduler->schedule_at(
				display_vbl_deadline_ns_, kDisplayVblCadenceNs,
				[this, generation]() {
					ProducerCallbackContext context = { this, generation };
					producer_config_.locked_call(NS_DISPLAY_BAR1_BASE,
						DisplayProducerLocked, &context);
				}, true);
		}
		if (usb_hid_active && usb_config_.enabled &&
		    (usb_config_.hid_mouse_enabled || usb_config_.hid_gamepad_enabled)) {
			usb_hid_deadline_ns_ = fresh_now_ns + usb_hid_rem;
			usb_hid_timer_ = scheduler->schedule_at(
				usb_hid_deadline_ns_, kUsbHidCadenceNs,
				[this, generation]() {
					ProducerCallbackContext context = { this, generation };
					producer_config_.locked_call(USB_OHCI_CORE99_BASE,
						USBHotplugProducerLocked, &context);
				}, true);
		}
		if (usb_frame_active && usb_config_.enabled) {
			usb_frame_period_ns_ = kUsbActiveFrameNs;
			usb_quiet_hold_frames_ = kUsbQuietHoldFrames;
			usb_hid_timer_retired_ = (!usb_hid_active && AllConfiguredUSBPortsAttached());
			usb_frame_deadline_ns_ = fresh_now_ns + usb_frame_rem;
			usb_frame_timer_ = scheduler->schedule_at(
				usb_frame_deadline_ns_, kUsbFrameCadenceNs,
				[this, generation]() {
					ProducerCallbackContext context = { this, generation };
					producer_config_.locked_call(USB_OHCI_CORE99_BASE,
						USBFrameProducerLocked, &context);
				}, true);
		}
		if (awacs_active && awacs_configured_ && awacs_config_.enabled) {
			awacs_deadline_ns_ = fresh_now_ns + awacs_rem;
			awacs_timer_ = scheduler->schedule_at(
				awacs_deadline_ns_, kAwacsServiceCadenceNs,
				[this, generation]() {
					ProducerCallbackContext context = { this, generation };
					producer_config_.locked_call(AWACS_CORE99_BASE,
						AwacsProducerLocked, &context);
				}, true);
		}
		if (ati_configured_ && ati_config_.enabled &&
		    (ati_config_.vblank_status_enabled || ati_config_.vblank_irq_enabled)) {
			ati_vblank_deadline_ns_ = fresh_now_ns + kDisplayVblCadenceNs;
			ati_vblank_timer_ = scheduler->schedule_at(
				ati_vblank_deadline_ns_, kDisplayVblCadenceNs,
				[this, generation]() {
					ProducerCallbackContext context = { this, generation };
					producer_config_.locked_call(ATI_RAGE128_BAR2_BASE,
						AtiProducerLocked, &context);
				}, true);
		}
		producers_running_ = true;
	}
	return true;
}
