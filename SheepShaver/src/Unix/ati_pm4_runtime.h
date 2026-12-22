/*
 *  ati_pm4_runtime.h - ATI Rage128/R100 PM4/CP host runtime & VBlank reporting
 *
 *  SheepShaver (C) Christian Bauer and Marc Hellwig
 */

#ifndef ATI_PM4_RUNTIME_H
#define ATI_PM4_RUNTIME_H

#include <stdint.h>
#include "ati_pm4_host_renderer.h"
#include "cpu_emulation.h"

struct NewWorldAtiConfig;

extern uint8_t *ati_display_bar0_host_base;

static inline uint8_t *ati_display_bar0_host(void)
{
	return __builtin_expect(ati_display_bar0_host_base != NULL, 1)
		? ati_display_bar0_host_base
		: (uint8_t *)Mac2HostAddr(PCI_ATI_DISPLAY_BAR0_BASE);
}

extern bool ati_pm4_host_route_applicable;
extern AtiPM4HostBackend ati_pm4_host_backend;

#if defined(__APPLE__) && defined(__MACH__) && defined(__aarch64__)
bool ns_map_ati_framebuffer_aliases(void);
bool ns_verify_ati_framebuffer_aliases(void);
#endif

void ati_pm4_runtime_configure(NewWorldAtiConfig *config,
                               bool display_device_on,
                               bool ati_apertures_on,
                               bool ati_agp_topology_on);
void ati_pm4_runtime_log_registered(bool ok,
                                    bool ati_apertures_on,
                                    bool ati_agp_topology_on);
bool ati_pm4_runtime_vblank_timer_enabled(void);
void ati_vblank_report(void);
void ati_pm4_runtime_shutdown(void);

#endif /* ATI_PM4_RUNTIME_H */
