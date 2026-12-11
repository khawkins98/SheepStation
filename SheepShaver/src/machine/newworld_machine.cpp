#include <stdio.h>
#include <string.h>

#include "newworld_machine.h"
#include "../../../shared/include/native_pointer_trace.h"
#include "event_sched.h"

static const uint32_t kSccCore99Base = 0xF3012000u;
static const uint32_t kViaCore99Base = 0xF3016000u;
static const uint32_t kMacioCore99Base = 0xF3000000u;
static const uint32_t kMacioCore99Span = 0x00080000u;
static const uint64_t kUsbActiveFrameNs = 1000000ull;        /* 1 ms (1 kHz) */
static const uint64_t kUsbQuietCapturedNs = 10000000ull;     /* 10 ms (~100 Hz) */
static const uint64_t kUsbQuietUncapturedNs = 16000000ull;   /* 16 ms (~62.5 Hz) */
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
	if (context->machine->producer_generation_.load(std::memory_order_acquire) ==
	    context->generation)
		context->machine->DisplayVBLTick();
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
	machine->USBHotplugTick();
	if (machine->usb_config_.quiet_enabled &&
	    machine->AllConfiguredUSBPortsAttached() &&
	    machine->usb_hid_timer_ != 0 &&
	    machine->producer_config_.scheduler != NULL) {
		machine->producer_config_.scheduler->cancel_event(machine->usb_hid_timer_);
		machine->usb_hid_timer_ = 0;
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
		const uint64_t cadence = 16625000ull;
		display_vbl_timer_ = scheduler->schedule_at(
			now + cadence, cadence, [this, generation]() {
				ProducerCallbackContext context = { this, generation };
				producer_config_.locked_call(NS_DISPLAY_BAR1_BASE,
					DisplayProducerLocked, &context);
			}, true);
	}
	if (usb_config_.enabled && usb_config_.hid_mouse_enabled) {
		const uint64_t cadence = 100000000ull;
		usb_hid_timer_ = scheduler->schedule_at(
			now + cadence, cadence, [this, generation]() {
				ProducerCallbackContext context = { this, generation };
				producer_config_.locked_call(USB_OHCI_CORE99_BASE,
					USBHotplugProducerLocked, &context);
			}, true);
	}
	if (usb_config_.enabled) {
		usb_frame_period_ns_ = kUsbActiveFrameNs;
		usb_quiet_hold_frames_ = kUsbQuietHoldFrames;
		usb_hid_timer_retired_ = false;
		const uint64_t cadence = kUsbActiveFrameNs;
		usb_frame_timer_ = scheduler->schedule_at(
			now + cadence, cadence, [this, generation]() {
				ProducerCallbackContext context = { this, generation };
				producer_config_.locked_call(USB_OHCI_CORE99_BASE,
					USBFrameProducerLocked, &context);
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
	/* After generation retirement, each region lock is a barrier for callbacks
	 * that passed the scheduler but not the device. Preserve display->OpenPIC
	 * lock order and prevent any old tick from following quiesce. Cancel and
	 * clear USB timer IDs under the OHCI region lock so concurrent hotplug,
	 * cadence, and host-input wake paths cannot race on usb_*_timer_. */
	if (display_configured_)
		producer_config_.locked_call(NS_DISPLAY_BAR1_BASE,
			DisplayQuiesceLocked, this);
	if (usb_config_.enabled) {
		if (!producer_config_.locked_call(USB_OHCI_CORE99_BASE,
			USBProducerStopLocked, this))
			USBProducerStopLocked(this);
	} else {
		usb_hid_timer_ = 0;
		usb_frame_timer_ = 0;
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
	/* Preserve the established frontend sequence exactly. ATI reset belongs
	 * between native display and storage; PCI/shared-wire reset follows every
	 * owned device. The callbacks make those exclusions visible rather than
	 * letting a future cleanup reorder them accidentally. */
	ResetCoreForRestart();
	ResetDisplay();
	if (runtime_config_.after_display_reset)
		runtime_config_.after_display_reset(
			runtime_config_.after_display_reset_opaque);
	ResetStorage();
	ResetUSB();
	if (runtime_config_.after_owned_reset)
		runtime_config_.after_owned_reset(
			runtime_config_.after_owned_reset_opaque);
}

void NewWorldMachine::BindRuntime()
{
	if (!runtime_configured_)
		return;
	BindCore();
	if (core_openpic_enabled_) {
		BindDisplayIRQ(runtime_config_.display_irq,
		               runtime_config_.display_irq_opaque);
		if (runtime_config_.after_display_bind)
			runtime_config_.after_display_bind(
				runtime_config_.after_display_bind_opaque);
		BindUSBIRQ(runtime_config_.usb_irq,
		           runtime_config_.usb_irq_opaque);
	}
}

bool NewWorldMachine::StartRuntime()
{
	return runtime_configured_ && StartProducers();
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
	if (usb_config_.mass_storage_enabled && usb_mass_storage_backend_open_) {
		UsbMassStorageReset(&usb_mass_storage_, &usb_mass_storage_backend_);
		UsbOhciBindMassStorage(&usb_ohci_, &usb_mass_storage_, 1);
	}
	usb_hid_ready_ticks_ = 0;
	usb_hid_mouse_connected_ = false;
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
	return changed;
}

bool NewWorldMachine::USBFrameTick()
{
	if (!usb_configured_ || !usb_config_.enabled)
		return false;
	const uint64_t reports_before = usb_hid_mouse_.reports_sent;
	UsbOhciFrameTick(&usb_ohci_);
	return usb_hid_mouse_.reports_sent != reports_before;
}

bool NewWorldMachine::AllConfiguredUSBPortsAttached() const
{
	const bool hid_done = !usb_config_.hid_mouse_enabled || usb_hid_mouse_connected_;
	const bool msd_done = !usb_config_.mass_storage_enabled ||
	                      !usb_mass_storage_backend_open_ ||
	                      usb_mass_storage_connected_;
	return hid_done && msd_done;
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

	macio_mmio_ = MMIODevice{ "macio-stub", config.macio_opaque,
	                          config.macio_read, config.macio_write, NULL };
	scc_mmio_ = MMIODevice{ "scc8530", &scc_, SCCRead, SCCWrite,
	                       SCCReadIsIdle };
	via_mmio_ = MMIODevice{ "via6522", &via_, VIARead, VIAWrite, NULL };
	gpio_mmio_ = MMIODevice{ "keylargo-gpio", &gpio_, KeyLargoGPIORead,
	                         KeyLargoGPIOWrite, NULL };
	openpic_mmio_ = MMIODevice{ "openpic", &openpic_, config.openpic_read,
	                           config.openpic_write, NULL };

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
	       (!core_config_.use_pmu ||
	        config.register_region(KEYLARGO_GPIO_BASE, KEYLARGO_GPIO_SPAN,
	                               MMIO_TRAPPED, &gpio_mmio_)) &&
	       (!core_openpic_enabled_ ||
	        config.register_region(OPENPIC_CORE99_BASE, OPENPIC_REGION_SPAN,
	                               MMIO_TRAPPED, &openpic_mmio_));
}

bool NewWorldMachine::OpenAtaBackend(const char *path)
{
	if (ata_backend_open_ || AtaBackendOpenFile(path, &ata_backend_) != 0)
		return false;
	ata_backend_open_ = true;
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
	UsbMassStorageReset(&usb_mass_storage_, &usb_mass_storage_backend_);
	UsbOhciBindMassStorage(&usb_ohci_, &usb_mass_storage_, 1);
	return true;
}

bool NewWorldMachine::OpenAtaSlaveBackend(const char *path)
{
	if (ata_slave_backend_open_ ||
	    AtaBackendOpenFile(path, &ata_slave_backend_) != 0)
		return false;
	ata_slave_backend_open_ = true;
	storage_backend_generations_[1]++;
	return true;
}

bool NewWorldMachine::OpenSharedAtapiBackend(const char *path)
{
	if (shared_atapi_backend_open_ ||
	    AtapiBackendOpenFile(path, &shared_atapi_backend_) != 0)
		return false;
	shared_atapi_backend_open_ = true;
	storage_backend_generations_[2]++;
	return true;
}

bool NewWorldMachine::OpenSharedAtapiZipBackend(const char *path, bool writable)
{
	if (shared_atapi_backend_open_ ||
	    AtapiBackendOpenZipFile(path, writable, &shared_atapi_backend_) != 0)
		return false;
	shared_atapi_backend_open_ = true;
	storage_backend_generations_[2]++;
	return true;
}

bool NewWorldMachine::OpenStandaloneAtapiBackend(const char *path)
{
	if (standalone_atapi_backend_open_ ||
	    AtapiBackendOpenFile(path, &standalone_atapi_backend_) != 0)
		return false;
	standalone_atapi_backend_open_ = true;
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

NewWorldBackendInfo NewWorldMachine::StandaloneAtapiBackendInfo() const
{
	NewWorldBackendInfo info = {
		standalone_atapi_backend_open_, standalone_atapi_backend_open_,
		standalone_atapi_backend_open_ ? standalone_atapi_backend_.total_blocks : 0,
		standalone_atapi_backend_open_ ? ATAPI_BLOCK_SIZE : 0
	};
	return info;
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
	AtapiBackend *retired, bool *occupied, uint64_t *generation)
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
		AtaSetAtapiMedia(&ata_, &shared_atapi_backend_);
	} else {
		memset(&shared_atapi_backend_, 0, sizeof(shared_atapi_backend_));
		shared_atapi_backend_open_ = false;
		AtaSetAtapiMedia(&ata_, NULL);
	}
	storage_backend_generations_[2]++;
	if (generation)
		*generation = ata_.atapi.media_generation;
	return true;
}

void NewWorldMachine::StopStorage()
{
	/* Detach consumers before freeing the host-file adapter. Shutdown currently
	 * quiesces producers first, but the machine ownership API must remain safe
	 * if a later caller resets or advances USB after storage teardown. */
	usb_ohci_.mass_storage = NULL;
	memset(&usb_mass_storage_.backend, 0, sizeof(usb_mass_storage_.backend));
	AtaFlushPendingWrites(&ata_);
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
		if (restart && c.after_openpic_reset)
			c.after_openpic_reset(c.after_openpic_reset_opaque);
	}
	SCCReset(&scc_, kSccCore99Base);
	VIAReset(&via_, kViaCore99Base,
	         c.via_now_ticks, c.via_clock_opaque);
	ADBStubReset(&adb_);
	CudaReset(&cuda_, c.cuda_now_mac, c.cuda_clock_opaque);
	PmuReset(&pmu_, c.cuda_now_mac, c.cuda_clock_opaque);
	KeyLargoGPIOReset(&gpio_, KEYLARGO_GPIO_BASE);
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
