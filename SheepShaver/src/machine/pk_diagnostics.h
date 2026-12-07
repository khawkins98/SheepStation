/*
 *  pk_diagnostics.h - New Classic PseudoKernel diagnostic/tracing/dump suite
 *  (#2847 / #2851, split from pseudo_kernel.cpp in #3736).
 *
 *  Owns: PkRefDump*, PkKtrace*, pk_slot_name, pk_halt, pk_kernel_stats_report,
 *  pk_dev_report, pk_heartbeat, PkReadyWork, pk_trail_*, PkCountHook,
 *  pk_68k_progress, pk_research_hook, pk_watch_*, pk_trap_hist, pk_hot_print,
 *  pk_jumps_dump, pk_68k_regs, pk_park_halt, pk_af0_watch, PkHostFaultReport,
 *  and PkBlockHook.
 *
 *  Pure helpers (pk_slot_name, PkTrailRing, pk_kernel_stats_report,
 *  pk_dev_report_snapshot) compile standalone under `-std=c++11 -Wall` with
 *  zero emulator dependencies.
 */

#ifndef PK_DIAGNOSTICS_H
#define PK_DIAGNOSTICS_H

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "pk_vec_state.h"

struct PkTaskSummary {
	uint32_t id;
	int state;
	uint64_t runs;
	uint32_t pc;
	int wait_cls;
	uint32_t wait_id;
};

struct PkDevBlockSnapshot {
	const char *name;
	uint32_t lo;
	uint32_t hi;
	uint64_t rd;
	uint64_t wr;
};

struct PkKernelStatsSnapshot {
	bool ctx_is_alt;
	uint32_t cur_task;
	uint64_t ctx_switches;
	uint64_t task_switches;
	uint64_t mp_task_runs;
	size_t objects_count;
	uint32_t next_index;
	uint64_t blue_blocking;
	uint64_t timer_fires;
	uint64_t mp_counts[256];
	uint64_t swi_posted;
	uint64_t swi_acked;
	uint64_t mcr_delivered;
	uint32_t mcr_pending;
	int vec_enabled;
	size_t vec_cb_entries;
	PkVecStats vec_stats;
	std::vector<PkTaskSummary> tasks;
	/* Heartbeat / halt / device counters owned by pseudo_kernel.cpp */
	uint32_t forges;
	uint64_t slot_counts[17];
	uint32_t slot0_resumes;
	uint64_t sc_counts[256];
	uint64_t preempts;
	uint64_t romhi_reads;
	uint64_t romhi_writes;
	uint32_t macio_base;
	std::vector<PkDevBlockSnapshot> dev_blocks;
};

enum { PK_TRAIL = 256 };

struct PkTrailEntry {
	uint32_t bpc;
	uint32_t r24;
	uint32_t r27;
	uint32_t r1;
};

struct PkTrailRing {
	PkTrailEntry entries[PK_TRAIL];
	uint64_t count;

	void reset() { count = 0; }
	void record(uint32_t bpc, uint32_t r24, uint32_t r27, uint32_t r1)
	{
		const unsigned k = (unsigned)(count++ % PK_TRAIL);
		entries[k].bpc = bpc;
		entries[k].r24 = r24;
		entries[k].r27 = r27;
		entries[k].r1 = r1;
	}
	void dump_n(const char *why, unsigned want, FILE *out) const;
};

/* Pure diagnostic helpers (available in standalone tests and emulator). */
extern double pk_now(void);
extern const char *pk_slot_name(unsigned slot);
extern void pk_kernel_stats_report(const PkKernelStatsSnapshot &snap, FILE *out);
extern void pk_dev_report_snapshot(const char *why, const PkKernelStatsSnapshot &snap, FILE *out);

#ifndef MACHINE_PROFILE_STANDALONE_TEST
struct powerpc_registers;

/* Host time of the newclassic cold dispatch (set in PkPrepareArena). */
extern double g_pk_t0;

/* Snapshot + range-check callbacks implemented in pseudo_kernel.cpp. */
extern bool pk_mapped(uint32_t addr, uint32_t len);
extern void pk_snapshot_kernel_stats(PkKernelStatsSnapshot *out);

/* Diagnostic hooks and reporters consumed by pseudo_kernel.cpp / CPU core. */
extern void pk_halt(const char *what, const powerpc_registers *r);
extern void pk_trail_atexit(void);
extern uint32_t pk_last_68k_pc(void);

/* NS_PK_TRAPHIST thin telemetry hooks for PkHandleTrap / PkHandleSyscall. */
extern bool pk_traphist_armed(void);
extern void pk_traphist_record_k1(uint32_t r24, uint32_t a7);
extern void pk_traphist_record_mixed_and_chain(uint32_t lr, uint32_t proc, uint32_t sp);
#endif /* !MACHINE_PROFILE_STANDALONE_TEST */

#endif /* PK_DIAGNOSTICS_H */
