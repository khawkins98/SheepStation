/*
 *  dev_usb_ohci.h - OHCI USB host controller and root hub (Machine Layer).
 *
 *  WHY THIS EXISTS (#281, the 0x500047ae park -- see docs/planning/newsheep/
 *  2026-07-13-281-machine-description-producer-task0.md):
 *    The Trampoline's machine-description builder classifies every OF node and, for a
 *    node {name='usb', device_type='usb'}, sets ExtValid1 **bit 58** (PROVEN: MacOS.elf
 *    HandleSpecialNode @0x0020751c -> jump table @0x00102eb0 -> case 19 @0x00207c74
 *    `oris r3,r3,0x400`; node-match table @0x00103e60). Bit 58 is the USB-PRESENT
 *    capability. The ROM installs the ExpandMem+0x294 callback ONLY when it is set,
 *    then calls it unconditionally -- so a machine with NO USB gets a NULL callback ->
 *    CallUniversalProc(0) -> dsChkErr=5 -> the 0x500047ae park.
 *
 *    EVERY NewWorld Mac is a USB machine (iMac onward; there is no ADB-only NewWorld
 *    model), and the machine we claim to be -- Core99 / PowerMac3,1 -- has an OHCI in
 *    its KeyLargo. So our current no-USB state is the UNFAITHFUL one. This device fixes
 *    that by modelling the controller, NOT by publishing an OF node for absent hardware
 *    (that was the NS_M18_OFCI_USB_PROBE diagnostic, which this replaces).
 *
 *  SCOPE -- CONTROLLER PRESENT, ROOT HUB WITH HONEST ATTACHMENT STATE:
 *    A real Sawtooth boots to Finder with nothing plugged into its USB ports, so the
 *    ROM must already handle "controller present, zero devices attached" gracefully.
 *    That is exactly the state we model. We therefore implement the OHCI *register*
 *    surface faithfully (revision, control/status, frame counter, root-hub descriptors,
 *    per-port status). Reset begins with an empty root hub; the NewWorld default binds
 *    the modelled HID mouse and exposes it only after the ROM UIM has completed
 *    USBAddBus, avoiding a fabricated pre-controller attachment. Explicit HID opt-out
 *    keeps the root hub empty. The device path implements the architected port
 *    reset/enable/change-bit commands. A bounded transfer engine walks little-
 *    endian control, bulk and periodic ED/TD lists for explicitly bound devices,
 *    with real descriptor/control requests, NAK/STALL results and done-head writeback.
 *    HID is the shipped default; #456 adds a separately gated Mass Storage device
 *    contract without making media presence part of the controller itself.
 *
 *    FORGE LINE (hard): this device NEVER fabricates a completed transfer, a phantom
 *    device, or a descriptor for something that is not plugged in. If the guest asks
 *    for work on an empty bus, it gets the honest answer: nothing is attached. If the
 *    ROM turns out to need MORE than an empty controller, that must be discovered by
 *    measurement and modelled -- never papered over here.
 *
 *  PCI EXPOSURE + APERTURE:
 *    #480 moved the OF node to the real-Apple-shaped direct PCI function
 *    `/pci@f2000000/usb@1a` (106b:003f, class 0c0310) and added matching
 *    config space, BAR0, and PCI-INTA routing. The BAR address remains OURS:
 *    base = 0xF3030000, span 0x1000 (the OHCI operational register block is 4 KiB).
 *    It occupies the free physical gap between dev_ata and OpenPIC. The OF
 *    assigned-addresses tuple and PCI BAR both name this same mapped resource.
 *
 *  REGISTERS (OHCI 1.0 spec, 32-bit little-endian PCI registers; offsets from base):
 *    The model stores natural values. main_unix swaps at the architectural MMIO
 *    boundary; the bound ROM UIM measured this as load-bearing (without the swap,
 *    IntEnable/list pointers were reversed and HCFS remained RESET; with it the UIM
 *    reached OPERATIONAL with a valid HCCA).
 *    0x00 HcRevision        RO   = 0x10 (rev 1.0)
 *    0x04 HcControl         RW   (HCFS functional state in bits 6-7)
 *    0x08 HcCommandStatus   RW   (HCR bit0 self-clears: reset completes immediately)
 *    0x0C HcInterruptStatus RW1C
 *    0x10 HcInterruptEnable RW    (write sets bits)
 *    0x14 HcInterruptDisable RW   (write clears bits in Enable)
 *    0x18 HcHCCA            RW
 *    0x1C HcPeriodCurrentED RO(0)
 *    0x20 HcControlHeadED   RW
 *    0x24 HcControlCurrentED RW
 *    0x28 HcBulkHeadED      RW
 *    0x2C HcBulkCurrentED   RW
 *    0x30 HcDoneHead        RO   (controller-owned pending done list)
 *    0x34 HcFmInterval      RW
 *    0x38 HcFmRemaining     RO   (derived from the virtual clock)
 *    0x3C HcFmNumber        RO   (1 kHz frame counter, derived from the virtual clock --
 *                                 so a driver that waits for frames to advance sees real
 *                                 progress instead of a frozen counter)
 *    0x40 HcPeriodicStart   RW
 *    0x44 HcLSThreshold     RW
 *    0x48 HcRhDescriptorA   RO   (NDP = port count)
 *    0x4C HcRhDescriptorB   RO
 *    0x50 HcRhStatus        RW1C-ish
 *    0x54 HcRhPortStatus[1..NDP]  -- physical connect + port feature/change semantics
 *
 *  §2g: reachable from the Mach exception-handler thread under the bus region lock --
 *  no malloc, no stdio on any access path here.
 */

#ifndef DEV_USB_OHCI_H
#define DEV_USB_OHCI_H

#include <stddef.h>
#include <stdint.h>
#include "mmio_bus.h"

#define USB_OHCI_CORE99_BASE  0xF3030000u
#define USB_OHCI_REGION_SPAN  0x00001000u

/* NewWorld machine-frontier selectors: absent means enabled after live acceptance;
 * explicit `0` remains the diagnostic/product opt-out. Paravirtual profiles stay off. */
#define USB_OHCI_ENV_GATE     "NS_M18_DEV_USB"
#define USB_HID_MOUSE_ENV_GATE "NS_M18_USB_HID_MOUSE"
#define USB_HID_GAMEPAD_ENV_GATE "NS_M18_USB_HID_GAMEPAD"

/* Root-hub port count. 2 = the KeyLargo OHCI's downstream port count on this machine
 * class. Both report CCS=0 unless an input device is explicitly attached. */
#define USB_OHCI_NDP          2u

/* Register offsets (OHCI 1.0). */
enum {
	OHCI_REV            = 0x00,
	OHCI_CONTROL        = 0x04,
	OHCI_CMDSTATUS      = 0x08,
	OHCI_INTSTATUS      = 0x0C,
	OHCI_INTENABLE      = 0x10,
	OHCI_INTDISABLE     = 0x14,
	OHCI_HCCA           = 0x18,
	OHCI_PERIODCURRENTED= 0x1C,
	OHCI_CTRLHEADED     = 0x20,
	OHCI_CTRLCURRENTED  = 0x24,
	OHCI_BULKHEADED     = 0x28,
	OHCI_BULKCURRENTED  = 0x2C,
	OHCI_DONEHEAD       = 0x30,
	OHCI_FMINTERVAL     = 0x34,
	OHCI_FMREMAINING    = 0x38,
	OHCI_FMNUMBER       = 0x3C,
	OHCI_PERIODICSTART  = 0x40,
	OHCI_LSTHRESHOLD    = 0x44,
	OHCI_RHDESCRIPTORA  = 0x48,
	OHCI_RHDESCRIPTORB  = 0x4C,
	OHCI_RHSTATUS       = 0x50,
	OHCI_RHPORTSTATUS1  = 0x54    /* port N at 0x54 + (N-1)*4 */
};

/* HcControl HCFS (functional state), bits 7:6. */
#define OHCI_HCFS_MASK        0x000000C0u
#define OHCI_HCFS_RESET       0x00000000u
#define OHCI_HCFS_RESUME      0x00000040u
#define OHCI_HCFS_OPERATIONAL 0x00000080u
#define OHCI_HCFS_SUSPEND     0x000000C0u

/* HcCommandStatus bits. */
#define OHCI_CMDSTATUS_HCR    0x00000001u   /* host controller reset (self-clearing) */
#define OHCI_CMDSTATUS_CLF    0x00000002u
#define OHCI_CMDSTATUS_BLF    0x00000004u

/* HcRhPortStatus bits and write-one commands (OHCI 1.0 section 7.4.4). */
#define OHCI_PORT_CCS         0x00000001u   /* current connect status */
#define OHCI_PORT_PES         0x00000002u   /* port enable status */
#define OHCI_PORT_PSS         0x00000004u   /* port suspend status */
#define OHCI_PORT_PRS         0x00000010u   /* port reset status */
#define OHCI_PORT_PPS         0x00000100u   /* port power status */
#define OHCI_PORT_LSDA        0x00000200u   /* low-speed device attached */
#define OHCI_PORT_CSC         0x00010000u   /* connect-status change */
#define OHCI_PORT_PESC        0x00020000u   /* port-enable-status change */
#define OHCI_PORT_PSSC        0x00040000u   /* port-suspend-status change */
#define OHCI_PORT_OCIC        0x00080000u   /* over-current-indicator change */
#define OHCI_PORT_PRSC        0x00100000u   /* port-reset-status change */

/* HcInterruptStatus/HcInterruptEnable bits used by the root hub. */
#define OHCI_INT_RD           0x00000008u   /* resume detected */
#define OHCI_INT_SF           0x00000004u   /* start of frame */
#define OHCI_INT_WDH          0x00000002u   /* writeback-done-head */
#define OHCI_INT_RHSC         0x00000040u   /* root-hub status change */
#define OHCI_INT_MIE          0x80000000u   /* master interrupt enable */

typedef void (*UsbOhciIRQFn)(void *opaque, bool asserted);
typedef void (*UsbOhciWakeFn)(void *opaque);
typedef int (*UsbOhciMemoryFn)(void *opaque, uint32_t physical_addr,
                              void *buf, size_t len, int write);

class DeviceStateWriter;
class DeviceStateReader;

struct UsbOhci {
	uint32_t base;
	/* Injected monotonic nanosecond clock (same testability idiom as dev_via6522's
	 * now_ticks): drives the 1 kHz frame counter. NULL = frame counter frozen at 0,
	 * which unit tests use to get deterministic reads. */
	uint64_t (*now_ns)(void *clock_opaque);
	void *clock_opaque;
	uint64_t t0_ns;               /* now_ns at reset; frame number counts from here */

	uint32_t control;
	uint64_t suspend_started_ns; /* USB remote wake requires >=5 ms suspended */
	uint64_t resumed_ns;         /* guest last ended a suspend here; 0 = never. Not saved */
	uint32_t cmdstatus;
	uint32_t intstatus;
	uint32_t intenable;
	uint32_t hcca;
	uint32_t ctrl_head_ed, ctrl_current_ed;
	uint32_t bulk_head_ed, bulk_current_ed;
	uint32_t fminterval;
	uint32_t periodicstart;
	uint32_t lsthreshold;
	uint32_t rhstatus;
	uint32_t portstatus[USB_OHCI_NDP];
	uint32_t connected_mask;       /* physical attachment survives an HCR */
	uint8_t port_reset_frames[USB_OHCI_NDP]; /* architected 10 ms reset interval */

	UsbOhciIRQFn irq_fn;
	void *irq_opaque;
	bool irq_asserted;
	/* Optional quiet-batching wake hook (NS_USB_OHCI_QUIET; inspired by Ptolemy
	 * dadanobel/ptolemy pt_ohci_quiet by dadanobel, GPL-2.0, reimplemented to spec,
	 * and tracker #36 census #394). Invoked under the OHCI region lock whenever
	 * guest MMIO or device state requires returning immediately to 1 kHz cadence. */
	UsbOhciWakeFn wake_fn;
	void *wake_opaque;
	bool hcca_frame_synced;
	uint16_t hcca_frame_last;
	UsbOhciMemoryFn memory;
	void *memory_opaque;
	void *hid_mouse;              /* bound UsbHidMouse; opaque here to keep layering */
	unsigned hid_mouse_port;
	void *hid_gamepad;            /* bound UsbHidGamepad; opaque here to keep layering */
	unsigned hid_gamepad_port;
	void *mass_storage;           /* bound UsbMassStorage; opaque device contract */
	unsigned mass_storage_port;

	/* Bounded transfer-engine state. Control replies are materialized when the SETUP
	 * TD is ACKed and drained by following IN TDs. No allocation occurs on a tick. */
	uint32_t done_head;
	uint8_t control_reply[256];
	uint16_t control_reply_len;
	uint16_t control_reply_pos;
	uint8_t control_active;
	uint8_t control_in;
	uint8_t control_address;
	/* OHCI Done Queue interrupt-delay counter. 0 writes HccaDoneHead now;
	 * 1..6 count frames; 7 means no interrupt-requesting TD is pending. */
	uint8_t done_interrupt_delay;
	uint8_t setup_trace[32][8];   /* first requests, captured at the EP0 mechanism */
	/* Frame numbers for the two traces below. They are separate streams, and
	 * without a shared clock their INTERLEAVING is unknowable -- which matters
	 * because "reset, GET_DESCRIPTOR(8), reset, SET_ADDRESS, GET_DESCRIPTOR(18)"
	 * is the CANONICAL enumeration prefix, while the same counts with the second
	 * reset arriving last instead mean the host gave up and recovered. Those two
	 * readings imply opposite root causes, and #574 spent effort on the second
	 * one purely because the ordering had been assumed rather than measured. */
	uint32_t setup_trace_frame[32];
	uint32_t setup_trace_count;
	uint32_t port_trace_value[64]; /* first live root-port reads/writes after attach */
	uint8_t port_trace_port[64];
	uint8_t port_trace_write[64];
	uint32_t port_trace_frame[64];
	uint32_t port_trace_count;
	uint32_t control_trace[16][6]; /* head/current plus head ED at each CLF */
	uint32_t control_trace_count;
	/* Command writes are the synchronous boundary between a guest producer and the
	 * controller.  Keep the producer register/stack snapshot beside the existing
	 * schedule state so a later recovery reset cannot be mistaken for the code that
	 * queued a prompt repeat enumeration (#574).  Columns are documented at the
	 * capture site; standalone tests receive zeroes from the weak CPU hooks. */
	/* Base columns 0..23, then 16 PPC ABI frames x
	 * {SP, saved LR/return address, callsite instruction, direct callee}.
	 * Capturing the instruction and target prevents a saved return address from
	 * being mislabeled as a routine entry when locating #574's upstream caller. */
	uint32_t cmd_trace[32][88];
	uint32_t cmd_trace_count;
	uint32_t control_chain_trace[16][9]; /* address, ED words, then head TD words */
	uint32_t control_chain_trace_count;
	bool producer_trace_enabled; /* default-off synchronous guest-context snapshot */

	/* Diagnostics (capture-only under the region lock; emitted from safe threads --
	 * same §2g rule as dev_via6522's reg_reads). Tells us WHAT the ROM actually did
	 * to the controller, which is how we find out whether an empty bus is enough. */
	uint64_t reads, writes;
	uint32_t resets;              /* HCR writes */
	uint32_t last_hcfs;           /* last functional state the driver selected */
	uint64_t doorbells;           /* CLF/BLF sets: driver asked for list processing */
	uint64_t port_resets;
	uint64_t port_enables;
	uint64_t hcca_frame_writes;
	uint64_t hcca_frame_failures;
	uint64_t eds_visited;
	uint64_t tds_completed;
	uint64_t td_naks;
	uint64_t td_stalls;
	uint64_t done_writebacks;
	uint64_t done_write_deferrals;
	uint64_t dma_failures;
	uint64_t malformed_lists;
	uint64_t remote_wakeups; /* successful device resume signals; survives HCR */
	uint64_t quiet_wake_events; /* immediate wakes from quiet batching; survives HCR */
	uint64_t reg_reads[64];        /* aligned offsets 0x00..0xfc */
	uint32_t write_trace_off[64];  /* first 64 writes, enough for UIM startup */
	uint32_t write_trace_value[64];
	uint32_t write_trace_count;

	/* Re-anchorable relative elapsed offsets across VM save/restore (appended last). */
	uint64_t t0_offset_ns;
	uint64_t suspend_offset_ns;
	uint8_t  suspend_timer_active;

	bool SaveState(DeviceStateWriter &w) const;
	bool LoadState(DeviceStateReader &r, uint64_t fresh_now_ns);
	bool LoadState(DeviceStateReader &r);
};

/* Reset to power-on defaults. base = guest physical base. now_ns/clock_opaque may be
 * NULL (frozen frame counter). Clears all state; call BEFORE bus registration so no
 * fault can observe pre-reset state (the dev_openpic ordering contract). */
extern void UsbOhciReset(UsbOhci *u, uint32_t base,
                         uint64_t (*now_ns)(void *), void *clock_opaque);

/* Bind the controller's PCI INTA output, optional quiet-mode wake hook, DMA
 * memory, and a physical attachment. Port numbers are zero-based. */
extern void UsbOhciBindIRQOutput(UsbOhci *u, UsbOhciIRQFn fn, void *opaque);
extern void UsbOhciBindWakeOutput(UsbOhci *u, UsbOhciWakeFn fn, void *opaque);
extern void UsbOhciBindMemory(UsbOhci *u, UsbOhciMemoryFn memory, void *opaque);
extern void UsbOhciSetProducerTrace(UsbOhci *u, bool enabled);
/* Associate a shared/include/usb_hid_mouse.h UsbHidMouse with a root-hub port without
 * changing physical connection state. Call UsbOhciSetPortConnected separately at the
 * measured-safe hotplug time. A NULL binding detaches a currently bound device. */
extern void UsbOhciBindHidMouse(UsbOhci *u, void *hid_mouse, unsigned port);
extern void UsbOhciBindHidGamepad(UsbOhci *u, void *hid_gamepad, unsigned port);
extern void UsbOhciBindMassStorage(UsbOhci *u, void *mass_storage, unsigned port);
extern void UsbOhciAttachPortDevice(UsbOhci *u, unsigned port, bool connected);
extern void UsbOhciSetPortConnected(UsbOhci *u, unsigned port,
                                    bool connected, bool low_speed);

/* Latch the architected 1 kHz Start-of-Frame event. The machine event scheduler
 * calls this under the OHCI region lock; the UIM uses SF to advance its simulated
 * root-hub transfer queue. */
extern void UsbOhciFrameTick(UsbOhci *u);
/* Quiet-batching predicate (NS_USB_OHCI_QUIET; inspired by Ptolemy pt_ohci_quiet,
 * GPL-2.0, reimplemented to spec, and #36 census #394). True iff SF interrupts are
 * masked, async lists/port resets/done queue are idle, and bound HID/MSD devices
 * have no pending host work. */
extern bool UsbOhciIsQuiet(const UsbOhci *u);
/* Flush HccaFrameNumber (hcca + 0x80) if OPERATIONAL and the clock-derived frame
 * advanced since the last HCCA write (called before HcFmNumber/HcFmRemaining reads). */
extern void UsbOhciSyncHccaFrame(UsbOhci *u);
/* Called for actual bound mouse input, and for a host power request to a sleeping
 * guest, under the region lock. Requires guest remote-wake permission; never
 * consumes reports or forces OPERATIONAL. */
extern bool UsbOhciHidMouseWakeup(UsbOhci *u);
/* Mac OS suspends this controller while it sleeps and makes it OPERATIONAL again when it
 * wakes. True if the guest is not in such a suspend and its last one ended at least
 * settle_ns ago. A controller that was never suspended, that was reset, or whose state
 * was loaded from a snapshot counts as long awake. Reports the bus only: it does not
 * establish that the system software has finished waking. */
extern bool UsbOhciAwakeFor(const UsbOhci *u, uint64_t settle_ns);

/* MMIODevice trampolines (signatures match mmio_bus.h MMIODevice). */
extern uint64_t UsbOhciRead(void *opaque, uint32_t addr, unsigned size);
extern void     UsbOhciWrite(void *opaque, uint32_t addr, unsigned size, uint64_t value);

/* Current 1 kHz frame number (exposed for tests). */
extern uint32_t UsbOhciFrameNumber(const UsbOhci *u);

/* Return the number of observed GET_DESCRIPTOR(device, 8) prefix starts and copy
 * up to frame_cap start frames. This measures repeat enumeration itself; root-port
 * reset counts cannot substitute because a later recovery reset may queue no TDs. */
extern unsigned UsbOhciEnumerationPrefixes(const UsbOhci *u,
                                           uint32_t *frames, unsigned frame_cap);
extern bool UsbOhciHasInFlightDMA(const UsbOhci *u);

#endif /* DEV_USB_OHCI_H */
