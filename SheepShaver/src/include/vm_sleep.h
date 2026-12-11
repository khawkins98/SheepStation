/*
 *  vm_sleep.h - Host-side VM suspend/wake coordination for SheepShaver
 *
 *  Exposes header-inline atomic flags and an optional runtime ops table
 *  registered by main_unix.cpp so standalone test targets that link
 *  ppc-cpu.cpp, sheepshaver_glue.cpp, rpc_server.cpp, or video_sdl3.cpp
 *  never acquire an unresolved link dependency on main_unix.o.
 */

#ifndef VM_SLEEP_H
#define VM_SLEEP_H

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>

struct NsVmSleepOps {
	bool (*set_sleep)(bool sleeping, const char *reason, uint32_t timeout_ms);
	void (*request_wake)(const char *reason);
	void (*abort_for_shutdown)(void);
	void (*cpu_park_if_requested)(void);
	void (*wait_if_active_sched)(void);
	void (*wait_if_active_ms)(uint32_t ms);
	bool (*save_snapshot)(const char *output_dir, int clock_policy_mode,
	                      char *json_out, size_t json_cap);
	void (*snapshot_restore_status)(bool *restoring_out, bool *completed_out);
};

inline std::atomic<uint32_t> &ns_vm_sleep_requested_word(void)
{
	static std::atomic<uint32_t> word{0};
	return word;
}

inline std::atomic<uint32_t> &ns_vm_sleep_active_word(void)
{
	static std::atomic<uint32_t> word{0};
	return word;
}

inline std::atomic<const NsVmSleepOps *> &ns_vm_sleep_ops_slot(void)
{
	static std::atomic<const NsVmSleepOps *> slot{nullptr};
	return slot;
}

inline void ns_vm_sleep_register_ops(const NsVmSleepOps *ops)
{
	ns_vm_sleep_ops_slot().store(ops, std::memory_order_release);
}

inline bool ns_vm_sleep_is_requested(void)
{
	return ns_vm_sleep_requested_word().load(std::memory_order_acquire) != 0;
}

inline bool ns_vm_sleep_is_active(void)
{
	return ns_vm_sleep_active_word().load(std::memory_order_acquire) != 0;
}

inline bool ns_vm_sleep_set(bool sleeping, const char *reason = nullptr,
                            uint32_t timeout_ms = 5000)
{
	const NsVmSleepOps *ops =
	    ns_vm_sleep_ops_slot().load(std::memory_order_acquire);
	if (!ops || !ops->set_sleep)
		return false;
	return ops->set_sleep(sleeping, reason, timeout_ms);
}

inline void ns_vm_sleep_request_wake(const char *reason = nullptr)
{
	const NsVmSleepOps *ops =
	    ns_vm_sleep_ops_slot().load(std::memory_order_acquire);
	if (ops && ops->request_wake)
		ops->request_wake(reason);
}

inline void ns_vm_sleep_abort_for_shutdown(void)
{
	const NsVmSleepOps *ops =
	    ns_vm_sleep_ops_slot().load(std::memory_order_acquire);
	if (ops && ops->abort_for_shutdown)
		ops->abort_for_shutdown();
}

inline void ns_vm_sleep_cpu_park_if_requested(void)
{
	const NsVmSleepOps *ops =
	    ns_vm_sleep_ops_slot().load(std::memory_order_acquire);
	if (ops && ops->cpu_park_if_requested)
		ops->cpu_park_if_requested();
}

inline void ns_vm_sleep_wait_if_active_sched(void)
{
	const NsVmSleepOps *ops =
	    ns_vm_sleep_ops_slot().load(std::memory_order_acquire);
	if (ops && ops->wait_if_active_sched)
		ops->wait_if_active_sched();
}

inline void ns_vm_sleep_wait_if_active_ms(uint32_t ms)
{
	const NsVmSleepOps *ops =
	    ns_vm_sleep_ops_slot().load(std::memory_order_acquire);
	if (ops && ops->wait_if_active_ms)
		ops->wait_if_active_ms(ms);
}

inline bool ss_vm_snapshot_save(const char *output_dir, int clock_policy_mode,
                                char *json_out, size_t json_cap)
{
	const NsVmSleepOps *ops =
	    ns_vm_sleep_ops_slot().load(std::memory_order_acquire);
	if (!ops || !ops->save_snapshot) {
		if (json_out && json_cap > 0) {
			std::snprintf(json_out, json_cap,
			              "{\"ok\":false,\"error\":\"snapshot save unavailable\"}");
		}
		return false;
	}
	return ops->save_snapshot(output_dir, clock_policy_mode, json_out, json_cap);
}

inline void ss_vm_snapshot_restore_status(bool *restoring_out, bool *completed_out)
{
	const NsVmSleepOps *ops =
	    ns_vm_sleep_ops_slot().load(std::memory_order_acquire);
	if (ops && ops->snapshot_restore_status) {
		ops->snapshot_restore_status(restoring_out, completed_out);
		return;
	}
	if (restoring_out)
		*restoring_out = false;
	if (completed_out)
		*completed_out = false;
}

#endif /* VM_SLEEP_H */
