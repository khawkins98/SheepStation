/*
 *  unix_lifecycle.h - Emulation lifecycle, tick/NVRAM/signal threads, SheepMem
 *
 *  SheepShaver (C) Christian Bauer and Marc Hellwig
 */

#ifndef UNIX_LIFECYCLE_H
#define UNIX_LIFECYCLE_H

#include <atomic>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>

#include "sysdeps.h"
#include "xpram.h"
#include "ns_term_dump_drain.h"
#include "virt_clock.h"
#include "guest_clock.h"
#include "event_sched.h"
#include "sigsegv.h"
#include "rpc.h"
#if !EMULATED_PPC
#include "sigregs.h"
#endif

struct KernelData;
struct EmulatorData;
#ifndef USE_SDL_VIDEO
typedef struct _XDisplay Display;
#endif

#if !REAL_ADDRESSING
static constexpr uintptr RAM_BASE = 0;
static constexpr uintptr PARAVIRTUAL_RAM_BASE = 0x10000000;
#endif
static constexpr uintptr ROM_BASE = 0x50000000;
#if REAL_ADDRESSING
static constexpr uint32 ROM_ALIGNMENT = 0x100000;
#endif
static constexpr uint32 SIG_STACK_SIZE = 0x10000;

extern uint32 ROMEnd;
extern uint8 last_xpram[XPRAM_SIZE];

extern bool nvram_thread_active;
extern std::atomic<bool> nvram_thread_cancel;
extern pthread_mutex_t nvram_thread_mtx;
extern pthread_cond_t nvram_thread_cv;
extern pthread_t nvram_thread;

extern bool tick_thread_active;
extern std::atomic<bool> tick_thread_cancel;
extern pthread_mutex_t tick_thread_mtx;
extern pthread_cond_t tick_thread_cv;
extern pthread_t tick_thread;

extern pthread_t emul_thread;
extern std::atomic<bool> g_nw_irp_staged;
extern std::atomic<bool> vm_sleep_resync_time_20c;

extern bool ready_for_signals;
#if EMULATED_PPC
extern uintptr sig_stack;
#else
extern struct sigaction sigusr2_action;
extern struct sigaction sigsegv_action;
extern struct sigaction sigill_action;
extern stack_t sig_stack;
extern stack_t extra_stack;
extern bool emul_thread_fatal;
extern sigregs sigsegv_regs;
extern const char *crash_reason;
#endif

extern rpc_connection_t *gui_connection;
extern const char *gui_connection_path;

extern bool power_off_requested;
extern bool restart_requested;
extern volatile int host_shutdown_requested;
extern volatile int host_restart_requested;
extern volatile sig_atomic_t g_ns_term_draining;
extern volatile sig_atomic_t g_ns_intended_exit_code;

extern bool lm_area_mapped;
extern uint32_t guest_data_lowmem_size;
extern uintptr_t guest_data_lowmem_host_base;
extern bool rom_area_mapped;
extern bool ram_area_mapped;
extern bool dr_cache_area_mapped;
extern bool dr_emulator_area_mapped;
extern bool fb_aperture_mapped;
extern bool ns_m11_fb;
extern bool fb_aperture_alias_views;
extern uint32_t fb_aperture_base;
extern uint32_t fb_aperture_size;
extern uint32_t fb_scanout_base;
extern bool display_device_on;
extern bool ati_apertures_on;
extern bool ati_agp_topology_on;
extern bool display_control_on;
extern int zero_fd;
extern KernelData *kernel_data;
extern EmulatorData *emulator_data;

#ifndef USE_SDL_VIDEO
extern Display *x_display;
#endif

extern VirtClock g_virt_clock;
extern bool g_virt_clock_work;
extern uint32_t g_time_scale;
extern GuestClock g_gclk;
extern GuestClockHandoffState g_guest_clock_handoff;
extern bool g_gclk_idle_relax;
extern std::atomic<bool> g_battery_idle_throttle;
extern std::atomic<bool> g_snapshot_clock_frozen;
extern std::atomic<uint64_t> g_snapshot_frozen_host_ns;
extern bool g_snapshot_froze_gclk;
extern bool g_gclk_hb_started;

extern EventScheduler *g_event_sched;
extern pthread_t sched_pump_thread;
extern bool sched_pump_started;

extern std::atomic<int> g_cpu_pace_pct;
extern pthread_mutex_t g_cpu_pace_mtx;
extern pthread_once_t g_cpu_pace_cv_once;
extern std::atomic<unsigned> g_sched_callbacks_active;

extern std::atomic<bool> tick_inhibit;
extern bool g_ve_icount;
extern bool ns_cursor_lowmem_trace;

extern "C" volatile uint32_t g_ns_boot_generation;
extern "C" void NSSetFatalExitCode(int code);
extern "C" uint32 ns_host_rom_area_size;
extern "C" uint32 ns_host_thunk_base;
extern "C" uint32 ns_sheepmem_window_base;
extern "C" uint32 ns_sheepmem_window_size;
extern "C" uint32 ns_host_thunk_size;

void *emul_func(void *arg);
void Quit(void);
bool ns_nvram_clean_exit_permitted(void);
void *nvram_func(void *arg);
void *tick_func(void *arg);
void tick_health_atexit(void);

void ns_guest_cap_init_from_env(void);
void ns_virt_tick_init_from_env(void);
void ns_virt_tick_milestone(const char *name);
void ns_virt_tb_init_from_env(void);
void ns_virt_events_init_from_env(void);
void ve_sched_notify(void);
void ve_rebind_owner_to_current_thread(void);
bool ve_on_cpu(void);

#if EMULATED_PPC
sigsegv_return_t sigsegv_handler(sigsegv_info_t *sip);
#else
extern "C" void sigusr2_handler_init(int sig, siginfo_t *sip, void *scp);
extern "C" void sigusr2_handler(int sig, siginfo_t *sip, void *scp);
void sigsegv_handler(int sig, siginfo_t *sip, void *scp);
void sigill_handler(int sig, siginfo_t *sip, void *scp);
#endif

uint8 *vm_mac_acquire(uint32 size);
int vm_mac_acquire_fixed(uint32 addr, uint32 size);
uint8 *vm_mac_raw_host(uint32 addr);
int vm_mac_release(uint32 addr, uint32 size);
void report_framebuffer_dirty(void);

uint64_t mmio_via_now_ticks(void *);
uint64_t vclk_guest_now_ns(void *);
void vclk_dump_stats_atexit(void);
void ns_scheduler_drain(void);
void sched_pump_kick(void);
void sched_pump_stop(void);
void *sched_pump_main(void *);
void ns_detlog_sched_fire(uint32_t id, uint64_t interval_ns);
void cond_timedwait_rel_ns(pthread_cond_t *cv, pthread_mutex_t *mtx, uint64_t rel_ns);

uint64_t gclk_wall_ns_pub(void);
uint64_t gclk_thread_cpu_ns_pub(void);
const uint64_t *gclk_units_pub(void);
void gclk_report(const char *when);
void rtc_note_lowmem_write(uint32_t mac_time);
void vm_sleep_abort_for_shutdown(void);
void vm_sleep_reset_for_restart(void);
bool vm_sleep_set(bool sleeping, const char *reason, uint32_t timeout_ms = 0);
void ns_cpu_pace_wake_waiters(void);
void ns_cpu_pace_stop_thread(void);
void cpu_pace_init_cv_once(void);
void ns_cpu_pace_ensure_thread_started_locked(void);
void gclk_hb_request_stop(void);
void *gclk_heartbeat_main(void *);

ns_term_drain::Controller &ns_term_dump_drain_controller(void);
void ns_term_dump_emit_receipt(const ns_term_drain::Result &res);
void ns_m18_cursor_lowmem_sample(void);
void ns_m18_cursor_lowmem_report(void);

#endif /* UNIX_LIFECYCLE_H */
