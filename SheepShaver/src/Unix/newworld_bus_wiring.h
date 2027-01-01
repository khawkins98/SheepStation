/*
 *  newworld_bus_wiring.h - NewWorldMachine instance, MMIO bus wiring, and adapters
 *
 *  SheepShaver (C) Christian Bauer and Marc Hellwig
 */

#ifndef NEWWORLD_BUS_WIRING_H
#define NEWWORLD_BUS_WIRING_H

#include <stdint.h>
#include <atomic>
#include "sysdeps.h"
#include "host_force_quit.h"
#include "newworld_machine.h"

extern NewWorldMachine newworld_machine;

extern bool nw_pic_on;
extern bool nw_pic_force;
extern bool nw_pic_vwin_on;
extern std::atomic<uint32_t> nw_pic_vwin_epoch;
extern std::atomic<bool> nw_pic_vwin_seed_baseline;
extern bool ata_on;
extern bool awacs_on;
extern bool atapi_on;
extern bool usb_on;
extern bool usb_hid_mouse_on;
extern bool usb_hid_gamepad_on;
extern bool gmac_on;
extern bool pci_scan_on;
extern bool nw_host_irq_on;
extern bool nw_host_irq_pic_on;

extern std::atomic<uint8> cuda_system_control_request;
extern HostForceQuitLatch host_force_quit_request;

extern uint64_t g_nw_prog_gen_base_dexp;
extern uint64_t g_nw_prog_gen_base_irq;

void ns_newworld_bringup_bus(bool display_device_on,
                             bool ati_apertures_on,
                             bool ati_agp_topology_on,
                             bool display_control_on);
void ns_newworld_post_bus_setup(void);
void newworld_runtime_stop(void);

void nw_host_irq_pic_configure(void);
void nw_host_irq_raise_pic(void);
bool newworld_bus_wiring_reset_for_restart(void);
/* Wake a sleeping guest through its USB mouse, as mouse input does (#2804). True once it
 * has been awake for settle_ns, and always true without the USB controller. CPU thread. */
bool newworld_wake_guest(uint64_t settle_ns);
void nw_pic_vwin_shadow_reset(void);
void pic_vwin_sync_locked(void *opaque);
void via_tick60_pic_locked(void *opaque);

bool nw_adb_hle_bridge_enabled(void);
void nw_adb_bridge_service(bool do_sync, bool do_poll, bool restoring = false);
uint32 nw_adb_autopoll_period_us(void);

uint32 EtherTrialPCIService(uint32 cmd, uint32 arg, uint32 next, uint32 last);

void mmio_dump_stats_atexit(void);
void ns_irq_flight_poll(void);
void ns_irq_flight_dump_atexit(void);
void saturation_report_atexit(void);
void vm_sleep_pmu_resync_if_needed(void);
void ns_boot_phase_platform_mark(const char *name);
void ns_gmac_report_locked(void *);
uint16_t lmwo_read_af0(void);
uint64_t fptb_read_tb(void);
int fptb_read_guest(uint32_t pa, void *dst, uint32_t n);

#endif /* NEWWORLD_BUS_WIRING_H */
