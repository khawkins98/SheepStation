/*
 *  vm_snapshot_runtime.h - Whole-machine VM snapshot capture & CoW restore
 *                          runtime hooks for SheepShaver Unix frontend.
 *
 *  Symbol naming: strictly ss_snapshot_* (never ns_*) so files including this
 *  header (main.cpp, sheepshaver_glue.cpp) stay invisible to diagnostic audits.
 */

#ifndef VM_SNAPSHOT_RUNTIME_H
#define VM_SNAPSHOT_RUNTIME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
class NewWorldMachine;
struct Gmac;
struct PciConfigDevice;
struct AtiRage128ProbeDevice;
struct VirtClock;
struct GuestClock;
class EventScheduler;

struct SsSnapshotRuntimeHost {
	NewWorldMachine *newworld_machine;
	Gmac *gmac_state;
	const bool *gmac_on;
	PciConfigDevice *pci_config;
	const bool *pci_scan_on;
	PciConfigDevice *pci_agp_config;
	const bool *ati_agp_topology_on;
	AtiRage128ProbeDevice *ati_rage128_probe;
	const bool *ati_rage128_mmio_on;

	VirtClock *virt_clock;
	GuestClock *guest_clock;
	bool (*guest_clock_armed)(void);
	uint64_t (*guest_clock_wall_ns)(void);
	uint64_t (*guest_clock_cpu_ns)(void);
	const uint64_t *(*guest_clock_work_units)(void);
	uint64_t (*virt_clock_raw_now_ns)(void);
	uint64_t (*virt_clock_guest_now_ns)(void);
	void (*clock_freeze_set)(bool frozen);
	void (*guest_clock_unsuspend_after_restore)(void);

	EventScheduler *(*event_scheduler)(void);
	void (*scheduler_drain)(void);

	const bool *fb_aperture_mapped;
	const bool *fb_aperture_alias_views;
	const uint32_t *fb_aperture_base;
	const uint32_t *fb_aperture_size;
	const uint32_t *fb_scanout_base;
	void *(*mac_raw_host)(uint32_t guest_addr);
	bool (*emu_lowmem_is_coherent)(void);
	uint64_t (*emu_lowmem_base)(void);
	bool (*s1_low_armed)(void);
	bool (*s1_restore_alias)(void);
	uint8_t *last_xpram;
	size_t last_xpram_size;

	bool (*vm_sleep_set)(bool sleeping, const char *reason, uint32_t timeout_ms);
	bool (*start_post_restore_runtime)(void);
	void (*rpc_exit_server)(void);
	void (*sync_pci_shared_irq_levels)(bool display_asserted, bool usb_asserted);
};

extern "C" {
#endif

bool ss_snapshot_is_restoring(void);
const char *ss_snapshot_restore_dir(void);
const char *ss_snapshot_park_and_resave_dir(void);

void ss_snapshot_configure_from_cli_and_env(const char *cli_restore_dir);
void ss_snapshot_record_raw_rom_digest(const void *rom_data, size_t rom_size);
bool ss_snapshot_prepare_restore_early(void);
bool ss_snapshot_check_ram_geometry(uint64_t ram_size, uint64_t ram_offset);
bool ss_snapshot_map_ram(void *ram_base_host, size_t ram_size);
bool ss_snapshot_repair_arena_after_map(void *ram_base_host, size_t ram_size,
                                        uint32_t arena_offset, size_t arena_size);
bool ss_snapshot_verify_runtime_compat(void);
bool ss_snapshot_complete_restore_on_cpu_thread(uint32_t *entry_pc_out);
bool ss_snapshot_save_to_bundle(const char *output_dir, int clock_policy_mode,
                                char *json_out, size_t json_cap);
void ss_snapshot_get_restore_status(bool *restoring_out, bool *completed_out);
bool ss_snapshot_glue_apertures_save(uint8_t *buf, size_t cap, size_t *out_len);
bool ss_snapshot_glue_apertures_load(const uint8_t *buf, size_t len);
/* Re-establish the NanoKernel KDP identity from the glue section's published
 * live KDP before MMU/translation state is reloaded (nk_kdp_identity.h). */
void ss_snapshot_glue_seed_nk_identity(const uint8_t *buf, size_t len);
void ss_snapshot_seed_nk_identity(uint32_t live_kdp);
void ss_snapshot_reset_glue_state(void);

#ifdef __cplusplus
}

void ss_snapshot_register_host(const SsSnapshotRuntimeHost *host);
#endif

#endif /* VM_SNAPSHOT_RUNTIME_H */
