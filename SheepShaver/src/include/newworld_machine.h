/*
 * NewWorld machine composition: owns the interrupt/input, storage, USB,
 * native display-control, ATI Rage128/R100, dual PCI config roots, PCI
 * shared-IRQ wire-OR state, and GMAC core, including storage host resources,
 * reset/binding lifecycle, and the MMIO descriptors for those devices.
 */

#ifndef NEWWORLD_MACHINE_H
#define NEWWORLD_MACHINE_H

#include <atomic>
#include <memory>

#include "adb_stub.h"
#include "dev_ati_rage128_probe.h"
#include "dev_cuda.h"
#include "dev_pmu.h"
#include "dev_keylargo_gpio.h"
#include "dev_ata.h"
#include "dev_atapi.h"
#include "dev_awacs.h"
#include "dev_dbdma.h"
#include "dev_display.h"
#include "dev_gmac.h"
#include "dev_openpic.h"
#include "dev_pci_config.h"
#include "dev_scc8530.h"
#include "dev_via6522.h"
#include "dev_usb_ohci.h"
#include "usb_mass_storage.h"
#include "mmio_bus.h"
#include "usb_hid_mouse.h"
#include "usb_hid_gamepad.h"

typedef bool (*NewWorldMMIORegisterFn)(uint32_t base, uint32_t size,
	MMIORegionKind kind, const MMIODevice *device);

struct NewWorldCoreMMIOConfig {
	NewWorldMMIORegisterFn register_region;
	void *macio_opaque;
	uint64_t (*macio_read)(void *opaque, uint32_t addr, unsigned size);
	void (*macio_write)(void *opaque, uint32_t addr, unsigned size,
	                    uint64_t value);
	uint64_t (*openpic_read)(void *opaque, uint32_t addr, unsigned size);
	void (*openpic_write)(void *opaque, uint32_t addr, unsigned size,
	                     uint64_t value);
};

struct NewWorldStorageMMIOConfig {
	NewWorldMMIORegisterFn register_region;
	uint64_t (*ata_read)(void *opaque, uint32_t addr, unsigned size);
	void (*ata_write)(void *opaque, uint32_t addr, unsigned size,
	                 uint64_t value);
	uint64_t (*dbdma_read)(void *opaque, uint32_t addr, unsigned size);
	void (*dbdma_write)(void *opaque, uint32_t addr, unsigned size,
	                   uint64_t value);
	uint64_t (*atapi_read)(void *opaque, uint32_t addr, unsigned size);
	void (*atapi_write)(void *opaque, uint32_t addr, unsigned size,
	                   uint64_t value);
};

struct NewWorldStorageProfileSnapshot {
	bool ata_primary_qualified;
	bool ata_slave_qualified;
	bool atapi_shared_qualified;
	bool atapi_standalone_qualified;
	AtaBackendProfileSnapshot ata_primary;
	AtaBackendProfileSnapshot ata_slave;
	AtapiBackendProfileSnapshot atapi_shared;
	AtapiBackendProfileSnapshot atapi_standalone;
	uint64_t generations[4];
};

struct NewWorldUSBConfig {
	bool enabled;
	bool hid_mouse_enabled;
	bool hid_gamepad_enabled;
	bool hid_gamepad_virtual_attach;
	bool mass_storage_enabled;
	bool mass_storage_writable;
	bool producer_trace_enabled;
	struct NsPointerTrace *pointer_trace; /* optional capture-only native input sink */
	bool hid_low_speed;
	/* The qualified Mac OS 9 attach point is 30 of the frontend's 100 ms
	 * ticks. Keep the unit explicit: this class owns readiness state, while the
	 * scheduler remains a frontend service and decides when a tick occurs. */
	uint32_t hid_attach_ticks;
	uint32_t mass_storage_attach_ticks;
	uint64_t (*now_ns)(void *opaque);
	void *clock_opaque;
	UsbOhciMemoryFn memory;
	void *memory_opaque;
	/* NS_USB_OHCI_QUIET (tracker #36, census #394; inspired by Ptolemy
	 * dadanobel/ptolemy pt_ohci_quiet, GPL-2.0, reimplemented to spec):
	 * batch idle 1 kHz OHCI ticks to 10 ms (captured) / 16 ms (uncaptured)
	 * and retire the 10 Hz hotplug poll once all configured ports attach. */
	bool quiet_enabled;
	bool (*quiet_captured)(void *opaque);
	void *quiet_captured_opaque;
};

struct NewWorldUSBMMIOConfig {
	NewWorldMMIORegisterFn register_region;
	uint64_t (*read)(void *opaque, uint32_t addr, unsigned size);
	void (*write)(void *opaque, uint32_t addr, unsigned size,
	              uint64_t value);
};

struct NewWorldDisplayConfig {
	bool enabled;
};

struct NewWorldAtiConfig {
	bool enabled;
	bool coherent_apertures;
	bool agp_topology_enabled;
	bool r100_identity;
	bool vblank_status_enabled;
	bool vblank_irq_enabled;
	bool ppll_ref_div_writeback;
	bool split_hostdata_execution;
	bool r100_fence_timeline;
	bool pm4_defer_enabled;
	AtiRage128ProbeCursorFn cursor_fn;
	void *cursor_opaque;
	AtiRage128ProbeIRQFn irq_fn;
	void *irq_opaque;
	void (*pm4_bind_callbacks)(AtiRage128ProbeDevice *dev, void *opaque);
	void *pm4_bind_opaque;
	void (*pm4_host_reset)(void *opaque);
	void *pm4_host_reset_opaque;
};

struct NewWorldAtiMMIOConfig {
	NewWorldMMIORegisterFn register_region;
	uint64_t (*read)(void *opaque, uint32_t addr, unsigned size);
	void (*write)(void *opaque, uint32_t addr, unsigned size, uint64_t value);
};

struct NewWorldGmacConfig {
	bool enabled;
	uint8_t mac[6];
	GmacMemoryFn memory;
	void *memory_opaque;
	GmacTxFn tx_fn;
	void *tx_opaque;
	GmacIRQFn irq_fn;
	void *irq_opaque;
	bool pci_io_abort_enabled;
	uint64_t (*pci_io_abort_read)(void *opaque, uint32_t addr, unsigned size);
	void (*pci_io_abort_write)(void *opaque, uint32_t addr, unsigned size, uint64_t value);
	void *pci_io_abort_opaque;
};

struct NewWorldGmacMMIOConfig {
	NewWorldMMIORegisterFn register_region;
	uint64_t (*read)(void *opaque, uint32_t addr, unsigned size);
	void (*write)(void *opaque, uint32_t addr, unsigned size, uint64_t value);
};

struct NewWorldPciConfig {
	bool scan_enabled;
	bool main_display_enabled;
	bool main_display_ati_identity;
	uint16_t display_ati_device_id;
	bool main_display_ati_apertures;
	bool usb_enabled;
	bool gmac_enabled;
	bool agp_topology_enabled;
	bool agp_display_ati_apertures;
};

struct NewWorldPciMMIOConfig {
	NewWorldMMIORegisterFn register_region;
};

struct NewWorldAwacsConfig {
	bool enabled;
	AwacsHostSink host_sink;
	DbdmaMemoryFn dbdma_memory;
	void *dbdma_memory_opaque;
	AwacsIRQFn codec_irq;
	void *codec_irq_opaque;
	DbdmaIRQFn tx_irq;
	void *tx_irq_opaque;
	DbdmaIRQFn rx_irq;
	void *rx_irq_opaque;
};

struct NewWorldAwacsMMIOConfig {
	NewWorldMMIORegisterFn register_region;
	uint64_t (*codec_read)(void *opaque, uint32_t addr, unsigned size);
	void (*codec_write)(void *opaque, uint32_t addr, unsigned size,
	                    uint64_t value);
	uint64_t (*tx_dbdma_read)(void *opaque, uint32_t addr, unsigned size);
	void (*tx_dbdma_write)(void *opaque, uint32_t addr, unsigned size,
	                       uint64_t value);
	uint64_t (*rx_dbdma_read)(void *opaque, uint32_t addr, unsigned size);
	void (*rx_dbdma_write)(void *opaque, uint32_t addr, unsigned size,
	                       uint64_t value);
};

struct NewWorldProducerConfig {
	EventScheduler *scheduler;
	uint64_t (*now_ns)(void *opaque);
	void *clock_opaque;
	bool (*locked_call)(uint32_t addr, void (*fn)(void *), void *opaque);
	/* Input routing and the 60-second claim watchdog remain frontend policy.
	 * Run them immediately before the authentic OHCI frame tick, under the same
	 * device lock, so moving timer ownership cannot reorder guest observation. */
	void (*before_usb_frame)(void *opaque);
	void *before_usb_frame_opaque;
	void (*after_usb_frame)(void *opaque, bool report_sent);
	void *after_usb_frame_opaque;
};

struct NewWorldRuntimeConfig {
	/* Optional IRQ callback overrides for unit-test observers. When NULL in
	 * production, BindRuntime() routes Display and USB through NewWorldMachine's
	 * owned PCI shared-IRQ wire-OR merge point into OpenPIC. */
	NSDisplayIRQOutputFn display_irq;
	void *display_irq_opaque;
	UsbOhciIRQFn usb_irq;
	void *usb_irq_opaque;
};

struct NewWorldCoreConfig {
	bool openpic_enabled;
	uint64_t (*via_now_ticks)(void *opaque);
	void *via_clock_opaque;
	uint32_t (*cuda_now_mac)(void *opaque);
	void *cuda_clock_opaque;

	EventScheduler *scheduler;
	bool (*locked_call)(uint32_t addr, void (*fn)(void *), void *opaque);

	CudaADBHandler cuda_adb;
	void *cuda_adb_opaque;
	CudaSystemControlHandler cuda_system_control;
	void *cuda_system_control_opaque;
	bool cuda_timer_delivery_enabled;
	bool cuda_timer_delivery_passive;
	CudaScheduleFn cuda_schedule;
	void *cuda_schedule_opaque;
	CudaLatchFn cuda_latch;
	void *cuda_latch_opaque;
	CudaIERReadyFn cuda_ier_ready;

	OpenPICOutputFn openpic_output;
	void *openpic_output_opaque;
	void (*scc_irq_output)(void *opaque, int channel, bool asserted);
	void *scc_irq_output_opaque;
	void (*via_irq_output)(void *opaque, bool asserted);
	void *via_irq_output_opaque;

	// Issue #10: KeyLargo via-pmu + extint-gpio1 (Appended last so aggregate
	// initializers without these fields zero-initialize use_pmu = false).
	bool use_pmu;
	const HostBatteryStore *pmu_battery_store;
	void (*gpio_irq_output)(void *opaque, bool asserted);
	void *gpio_irq_output_opaque;
	PmuBacklightFn pmu_backlight;
	void *pmu_backlight_opaque;
};

struct NewWorldBackendInfo {
	bool open;
	bool read_only;
	/* Capacity is expressed as explicit fixed-size units: ATA sectors are 512
	 * bytes and ATAPI blocks are 2048 bytes. Carrying both values prevents a
	 * diagnostic caller from silently treating unlike backend geometries alike. */
	uint64_t unit_count;
	uint32_t unit_bytes;
};

struct NewWorldStorageConfig {
	bool ata_enabled;
	bool ata_slave_removable;
	bool shared_atapi_requested;
	bool shared_atapi_slave;
	bool shared_atapi_zip;
	bool standalone_atapi_enabled;
	uint32_t standalone_atapi_base;
	bool dbdma_enabled;
	bool dbdma_bind_enabled;
	DbdmaMemoryFn dbdma_memory;
	void *dbdma_memory_opaque;
	DbdmaTransferFn dbdma_transfer;
	void *dbdma_transfer_opaque;
	bool irq_enabled;
	AtaIRQOutputFn ata_irq_output;
	void *ata_irq_output_opaque;
	AtapiIRQOutputFn atapi_irq_output;
	void *atapi_irq_output_opaque;
	// #2524 packet DMA: device-side restart of the ATA DBDMA channel, and its
	// descriptor interrupt. Both are re-bound on every ResetStorage.
	void (*ata_dma_kick)(void *opaque);
	void *ata_dma_kick_opaque;
	DbdmaIRQFn dbdma_irq;
	void *dbdma_irq_opaque;
	// Opt-in NS_ATAPI_PACING virtual-clock source (re-bound on every ResetStorage).
	AtapiClockNowNsFn atapi_pacing_clock;
	void *atapi_pacing_clock_opaque;
};

class DeviceStateWriter;
class DeviceStateReader;

class NewWorldMachine {
public:
	/* #1128: read-only VIA interrupt-state formatter handed to the Cuda stall
	 * report. Static because CudaVIAStateFn is a plain function pointer. */
	static size_t CudaVIAStateThunk(void *via_opaque, char *buf, size_t buflen);

	NewWorldMachine();
	~NewWorldMachine();

	/* ConfigureCore freezes topology and host services once and performs the
	 * required cold reset. Reset clears every injected service, so BindCore
	 * follows only after MMIO registration exists;
	 * this prevents timer callbacks from entering an unregistered region during
	 * cold construction or Restart. */
	bool ConfigureCore(const NewWorldCoreConfig &config);
	void ResetCoreCold();
	void ResetCoreForRestart();
	void BindCore();
	bool RegisterCoreMMIO(const NewWorldCoreMMIOConfig &config);
	bool ConfigureStorage(const NewWorldStorageConfig &config);
	void ResetStorage();
	bool RegisterStorageMMIO(const NewWorldStorageMMIOConfig &config);
	bool ConfigureUSB(const NewWorldUSBConfig &config);
	void ResetUSB();
	void BindUSBIRQ(UsbOhciIRQFn fn, void *opaque);
	bool RegisterUSBMMIO(const NewWorldUSBMMIOConfig &config);
	/* Called with the OHCI region locked by the frontend scheduler. Attachment
	 * waits for the real guest readiness signals; FrameTick returns whether a
	 * HID report was consumed so closed-loop input can retire its old target. */
	bool USBHotplugTick();
	bool USBFrameTick();
	/* Called under the OHCI region lock on host mouse motion/button/mode or
	 * OHCI MMIO activity: exits quiet batching immediately and kicks the pump. */
	void WakeUSBFrameTimerLocked();
	void SetUSBGamepadHostPresentLocked(bool present);
	void SetUSBGamepadStateLocked(const int8_t axes[4], const uint8_t triggers[2],
	                              uint8_t hat, uint16_t buttons);
	uint64_t usb_frame_period_ns() const { return usb_frame_period_ns_; }
	uint32_t usb_frame_elapsed_ms() const {
		return usb_frame_period_ns_ >= 1000000ull
		     ? (uint32_t)(usb_frame_period_ns_ / 1000000ull) : 1u;
	}
	uint64_t usb_quiet_entries() const { return usb_quiet_entries_; }
	uint64_t usb_quiet_ticks() const { return usb_quiet_ticks_; }
	uint64_t usb_active_ticks() const { return usb_active_ticks_; }
	bool usb_hid_timer_retired() const { return usb_hid_timer_retired_; }
	bool ConfigureDisplay(const NewWorldDisplayConfig &config);
	void ResetDisplay();
	void BindDisplayIRQ(NSDisplayIRQOutputFn fn, void *opaque);
	bool RegisterDisplayMMIO(NewWorldMMIORegisterFn register_region);
	void DisplayVBLTick();
	void QuiesceDisplay();
	// KeyLargo Screamer/AWACS + TX/RX DBDMA (optional, NS_M18_DEV_AWACS).
	bool ConfigureAwacs(const NewWorldAwacsConfig &config);
	void ResetAwacs();
	void BindAwacsIRQs();
	bool RegisterAwacsMMIO(const NewWorldAwacsMMIOConfig &config);
	void AwacsServiceTick();
	// ATI Rage128/R100 probe + PM4/VBlank lifecycle.
	bool ConfigureAti(const NewWorldAtiConfig &config);
	void ResetAti();
	void BindAti();
	bool RegisterAtiMMIO(const NewWorldAtiMMIOConfig &config);
	void AtiVBlankTick();
	void QuiesceAti();
	// Apple UniNorth GMAC Ethernet + optional PCI I/O master-abort window.
	bool ConfigureGmac(const NewWorldGmacConfig &config);
	void ResetGmac();
	void BindGmac();
	bool RegisterGmacMMIO(const NewWorldGmacMMIOConfig &config);
	// Dual UniNorth PCI / AGP config roots.
	bool ConfigurePci(const NewWorldPciConfig &config);
	void ResetPci();
	bool RegisterPciMMIO(const NewWorldPciMMIOConfig &config);
	// PCI shared-IRQ wire-OR state (source 0x1d: 00:0e.0 Display + 00:1a.0 OHCI).
	uint32_t PciSharedInta2State() const;
	bool pci_shared_display_level() const { return pci_shared_display_level_; }
	bool pci_shared_usb_level() const { return pci_shared_usb_level_; }
	void SetDisplayIRQEdge(bool asserted);
	void SetUsbIRQEdge(bool asserted);
	void SetAtiIRQEdge(bool asserted);
	void SetGmacIRQEdge(bool asserted);
	void SyncPciSharedIRQLevels(bool display_asserted, bool usb_asserted);
	void ResetPciSharedIRQs();
	/* The scheduler remains a host service, but timer identities are machine
	 * lifecycle state. Configure once after device topology, then use the same
	 * idempotent Start/Stop pair for cold boot, Restart, shutdown, and atexit. */
	bool ConfigureProducers(const NewWorldProducerConfig &config);
	bool StartProducers();
	void StopProducers();
	/* Runtime configuration freezes the remaining frontend seams once. Reset,
	 * Bind, Start, and Stop then form the one non-ATI lifecycle used by both
	 * cold construction and guest Restart. Storage resources are deliberately
	 * excluded from StopRuntime and survive until final StopStorage. */
	bool ConfigureRuntime(const NewWorldRuntimeConfig &config);
	void ResetRuntimeForRestart();
	void BindRuntime();
	bool StartRuntime();
	bool ResumeRestoredRuntime();
	void StopRuntime();

	/* *in_use (optional) is set when the open failed only because another open holds the
	 * image, so the caller can stop instead of booting with an empty drive. */
	bool OpenAtaBackend(const char *path, bool *in_use = NULL);
	bool OpenAtaSlaveBackend(const char *path, bool *in_use = NULL);
	bool OpenSharedAtapiBackend(const char *path);
	bool OpenSharedAtapiZipBackend(const char *path, bool writable);
	bool OpenStandaloneAtapiBackend(const char *path);
	bool OpenUSBMassStorageBackend(const char *path);
	/* The caller opens incoming media before taking the ATA region lock. This
	 * method adopts it under that lock and returns the retired backend for close
	 * afterward, so neither host I/O nor close occurs while the lock is held. */
	bool ExchangeSharedAtapiMedia(AtapiBackend *incoming, bool insert,
	                              bool require_empty, AtapiBackend *retired,
	                              bool *occupied, uint64_t *generation,
	                              const char *incoming_path = NULL);
	void StopStorage();

	/* These mutable device references are temporary adapter seams for frontend
	 * runtime diagnostics and input delivery (tracked by #925). Some device
	 * structs contain borrowed backend descriptors; frontend code must not retain
	 * or mutate those fields, and the source audit pins its current consumers. */
	SCC8530 &scc() { return scc_; }
	VIA6522 &via() { return via_; }
	CudaDevice &cuda() { return cuda_; }
	PmuDevice &pmu() { return pmu_; }
	KeyLargoGPIO &gpio() { return gpio_; }
	bool use_pmu() const { return core_config_.use_pmu; }
	const NewWorldCoreConfig &core_config() const { return core_config_; }
	ADBStub &adb() { return adb_; }
	// Autopoll alone can come from guest commands. Only reattach a saved
	// HLE bridge if its device-side registration and both addresses agree.
	bool HasEnumeratedAdbBridge() const {
		if (adb_.kbd_addr >= 16 || adb_.mouse_addr >= 16 || adb_.kbd_addr == adb_.mouse_addr)
			return false;
		const uint16_t mask = (1u << adb_.kbd_addr) | (1u << adb_.mouse_addr);
		return use_pmu()
		    ? pmu_.hle_adb_active && pmu_.autopoll_on && pmu_.autopoll_mask == mask
		    : cuda_.hle_adb_syncs && cuda_.autopoll_on && cuda_.device_list == mask;
	}
	OpenPICDevice &openpic() { return openpic_; }
	UsbOhci &usb_ohci() { return usb_ohci_; }
	UsbHidMouse &usb_hid_mouse() { return usb_hid_mouse_; }
	UsbHidGamepad &usb_hid_gamepad() { return usb_hid_gamepad_; }
	UsbMassStorage &usb_mass_storage() { return usb_mass_storage_; }
	NSDisplayDevice &display() { return display_; }
	AtaDevice &ata() { return ata_; }
	AtapiDevice &atapi() { return atapi_; }
	DbdmaChannel &ata_dbdma() { return ata_dbdma_; }
	AwacsDevice &awacs() { return awacs_; }
	DbdmaChannel &awacs_tx_dbdma() { return awacs_tx_dbdma_; }
	DbdmaChannel &awacs_rx_dbdma() { return awacs_rx_dbdma_; }
	AtiRage128ProbeDevice &ati_rage128_probe() { return *ati_rage128_; }
	const AtiRage128ProbeDevice &ati_rage128_probe() const { return *ati_rage128_; }
	bool ati_enabled() const { return ati_configured_ && ati_config_.enabled; }
	bool ati_agp_topology_enabled() const { return ati_configured_ && ati_config_.agp_topology_enabled; }
	Gmac &gmac() { return gmac_; }
	const Gmac &gmac() const { return gmac_; }
	bool gmac_enabled() const { return gmac_configured_ && gmac_config_.enabled; }
	PciConfigDevice &pci_config() { return pci_config_; }
	const PciConfigDevice &pci_config() const { return pci_config_; }
	PciConfigDevice &pci_agp_config() { return pci_agp_config_; }
	const PciConfigDevice &pci_agp_config() const { return pci_agp_config_; }
	bool pci_scan_enabled() const { return pci_configured_ && pci_config_spec_.scan_enabled; }
	bool agp_topology_enabled() const { return pci_configured_ && pci_config_spec_.agp_topology_enabled; }
	NewWorldBackendInfo AtaBackendInfo() const;
	NewWorldBackendInfo AtaSlaveBackendInfo() const;
	NewWorldBackendInfo SharedAtapiBackendInfo() const;
	bool InitialSharedCdPresent(const char *path) const;
	NewWorldBackendInfo StandaloneAtapiBackendInfo() const;
	NewWorldBackendInfo UsbMassStorageBackendInfo() const;
	const char *AtaBackendPath() const { return ata_backend_path_; }
	const char *AtaSlaveBackendPath() const { return ata_slave_backend_path_; }
	const char *SharedAtapiBackendPath() const { return shared_atapi_backend_path_; }
	const char *StandaloneAtapiBackendPath() const { return standalone_atapi_backend_path_; }
	const char *UsbMassStorageBackendPath() const { return usb_mass_storage_backend_path_; }
	bool FlushWritableStorage() const;
	/* Snapshot only backend-owned diagnostic counters. File handles stay private,
	 * and an unarmed/non-file source remains explicitly unqualified. */
	void CaptureStorageProfile(NewWorldStorageProfileSnapshot *out) const;
	/* buffer must provide ATA_SECTOR_SIZE bytes. Keeping the read operation on
	 * the owner avoids leaking a mutable host-file handle merely for APM probes. */
	bool ReadAtaBackendSector(uint64_t lba, void *buffer) const;

	/* Canonical whole-machine device serialization & DMA quiesce check. */
	bool SaveState(DeviceStateWriter &w) const;
	bool LoadState(DeviceStateReader &r, uint64_t fresh_now_ns);
	bool HasInFlightDMA() const;

private:
	struct ProducerCallbackContext {
		NewWorldMachine *machine;
		uint32_t generation;
	};
	NewWorldMachine(const NewWorldMachine &);
	NewWorldMachine &operator=(const NewWorldMachine &);
	void ResetConfiguredCore(bool preserve_cuda_pram, bool restart);
	static void DisplayProducerLocked(void *opaque);
	static void DisplayQuiesceLocked(void *opaque);
	static void USBHotplugProducerLocked(void *opaque);
	static void USBFrameProducerLocked(void *opaque);
	static void USBWakeOutputLocked(void *opaque);
	static void USBProducerStopLocked(void *opaque);
	static void USBPointerResetLocked(void *opaque);
	static void AwacsProducerLocked(void *opaque);
	static void AwacsProducerStopLocked(void *opaque);
	static void AtiProducerLocked(void *opaque);
	static void AtiQuiesceLocked(void *opaque);
	static void AtiProducerStopLocked(void *opaque);
	static void DisplayIRQEdgeThunk(void *opaque, bool asserted);
	static void UsbIRQEdgeThunk(void *opaque, bool asserted);
	static void AtiIRQEdgeThunk(void *opaque, bool asserted);
	static void GmacIRQEdgeThunk(void *opaque, bool asserted);
	static void PciSharedIrqUpdateLocked(void *opaque);
	static void PciSharedIrqResetLocked(void *opaque);
	static void PciSharedIrqSyncLocked(void *opaque);
	static void GmacIRQInputLocked(void *opaque);
	static void GmacResetLocked(void *opaque);
	static void GmacBindIRQLocked(void *opaque);
	void ResetUSBState(bool trace_unavailable = false);
	bool AllConfiguredUSBPortsAttached() const;
	void UpdateUSBFrameCadenceLocked(bool activity);
	void ApplyAtiStaticConfig();
	void ApplyPciConfigState();

	SCC8530 scc_;
	VIA6522 via_;
	CudaDevice cuda_;
	ADBStub adb_;
	OpenPICDevice openpic_;
	UsbOhci usb_ohci_;
	UsbHidMouse usb_hid_mouse_;
	UsbHidGamepad usb_hid_gamepad_;
	UsbMassStorage usb_mass_storage_;
	UsbMassStorageBackend usb_mass_storage_backend_;
	NSDisplayDevice display_;
	AtaDevice ata_;
	AtapiDevice atapi_;
	DbdmaChannel ata_dbdma_;
	AtaBackend ata_backend_;
	AtaBackend ata_slave_backend_;
	AtapiBackend shared_atapi_backend_;
	AtapiBackend standalone_atapi_backend_;
	bool ata_backend_open_;
	bool ata_slave_backend_open_;
	bool shared_atapi_backend_open_;
	bool standalone_atapi_backend_open_;
	bool usb_mass_storage_backend_open_;
	/* Identity epochs change whenever an owned backend slot adopts or retires a
	 * handle. Counters can repeat after replacement; epochs prevent that ABA
	 * from qualifying as one continuous phase. */
	uint64_t storage_backend_generations_[4];
	bool core_configured_;
	bool core_openpic_enabled_;
	NewWorldCoreConfig core_config_;
	bool storage_configured_;
	bool usb_configured_;
	bool usb_mmio_registration_attempted_;
	uint32_t usb_hid_ready_ticks_;
	bool usb_hid_mouse_connected_;
	uint32_t usb_hid_gamepad_ready_ticks_;
	bool usb_hid_gamepad_connected_;
	bool usb_hid_gamepad_host_present_;
	uint32_t usb_mass_storage_ready_ticks_;
	bool usb_mass_storage_connected_;
	bool display_configured_;
	bool display_configuration_set_;
	bool display_mmio_registration_attempted_;
	bool producers_configured_;
	bool producers_running_;
	std::atomic<uint32_t> producer_generation_;
	NewWorldProducerConfig producer_config_;
	bool runtime_configured_;
	NewWorldRuntimeConfig runtime_config_;
	uint32_t display_vbl_timer_;
	uint32_t usb_hid_timer_;
	uint32_t usb_frame_timer_;
	uint64_t usb_frame_period_ns_;
	uint32_t usb_quiet_hold_frames_;
	uint64_t usb_quiet_entries_;
	uint64_t usb_quiet_ticks_;
	uint64_t usb_active_ticks_;
	bool usb_hid_timer_retired_;
	bool core_mmio_registration_attempted_;
	bool storage_mmio_registration_attempted_;
	NewWorldStorageConfig storage_config_;
	NewWorldUSBConfig usb_config_;
	MMIODevice macio_mmio_;
	MMIODevice scc_mmio_;
	MMIODevice via_mmio_;
	MMIODevice openpic_mmio_;
	MMIODevice ata_mmio_;
	MMIODevice ata_dbdma_mmio_;
	MMIODevice atapi_mmio_;
	MMIODevice usb_mmio_;
	MMIODevice display_mmio_;
	/* PowerBook extensions appended last to preserve existing layout offsets. */
	PmuDevice pmu_;
	KeyLargoGPIO gpio_;
	MMIODevice gpio_mmio_;
	/* Producer next-fire deadlines in guest ns (for canonical timer delta save/restore). */
	uint64_t display_vbl_deadline_ns_;
	uint64_t usb_hid_deadline_ns_;
	uint64_t usb_frame_deadline_ns_;
	/* Host paths for open storage backends (appended last; used by VM snapshot save/restore). */
	char ata_backend_path_[1024];
	char ata_slave_backend_path_[1024];
	char shared_atapi_backend_path_[1024];
	char standalone_atapi_backend_path_[1024];
	char usb_mass_storage_backend_path_[1024];
	/* KeyLargo Screamer/AWACS audio engine + TX/RX DBDMA channels (appended last). */
	AwacsDevice awacs_;
	DbdmaChannel awacs_tx_dbdma_;
	DbdmaChannel awacs_rx_dbdma_;
	bool awacs_configured_;
	bool awacs_mmio_registration_attempted_;
	NewWorldAwacsConfig awacs_config_;
	uint32_t awacs_timer_;
	uint64_t awacs_deadline_ns_;
	MMIODevice awacs_mmio_;
	MMIODevice awacs_tx_dbdma_mmio_;
	MMIODevice awacs_rx_dbdma_mmio_;
	/* ATI Rage128/R100, GMAC, dual PCI config roots, and PCI shared-IRQ state (#925 / #98 4C). */
	std::unique_ptr<AtiRage128ProbeDevice> ati_rage128_;
	bool ati_configured_;
	bool ati_mmio_registration_attempted_;
	NewWorldAtiConfig ati_config_;
	uint32_t ati_vblank_timer_;
	uint64_t ati_vblank_deadline_ns_;
	MMIODevice ati_bar2_mmio_;
	MMIOAliasDevice ati_bar1_alias_;
	MMIODevice ati_bar1_alias_mmio_;
	Gmac gmac_;
	bool gmac_configured_;
	bool gmac_mmio_registration_attempted_;
	NewWorldGmacConfig gmac_config_;
	MMIODevice gmac_mmio_;
	MMIODevice pci_io_abort_mmio_;
	PciConfigDevice pci_config_;
	PciConfigDevice pci_agp_config_;
	bool pci_configured_;
	bool pci_mmio_registration_attempted_;
	NewWorldPciConfig pci_config_spec_;
	MMIODevice pci_iack_mmio_;
	MMIODevice pci_addr_mmio_;
	MMIODevice pci_data_mmio_;
	MMIODevice agp_addr_mmio_;
	MMIODevice agp_data_mmio_;
	bool pci_shared_display_level_;
	bool pci_shared_usb_level_;
};

#endif
