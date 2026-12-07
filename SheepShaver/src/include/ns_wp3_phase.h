/* CPU-owner observations for the WP3 stage-1 DEC/RFI experiment. */
#ifndef NS_WP3_PHASE_H
#define NS_WP3_PHASE_H

#include "ns_contract_tripwire.h"
#include <string>
#include <unistd.h>

namespace ns_wp3_phase {

struct View {
	uint32_t live, forge;
	uint64_t comparisons, changes;
};
struct State {
	View dec, rfi;
	uint64_t seq, shutdown_ordinal;
};
inline State &state() { static State s; return s; }
inline bool &on_owner() { static thread_local bool owner; return owner; }
inline void bind_cpu_owner() { if (ns_ct_on()) on_owner() = true; }

// Record the addresses of the actual reads used by the existing comparison.
// Counting changes at every comparison catches A -> B -> A between snapshots.
// Addresses identify inputs; a differing RFI read from the same stable pair is
// the in-window distinctness witness. We perform no new memory or mapping reads.
inline void compare(NsContractId row, uint32_t pc, uint32_t live, uint32_t forge,
                    uint16_t live_value, uint16_t forge_value)
{
	if (on_owner()) {
		View &view = row == NS_CT_FORGE_COPY_IPL_DEC ? state().dec : state().rfi;
		if (view.comparisons++ && (view.live != live || view.forge != forge))
			++view.changes;
		view.live = live;
		view.forge = forge;
	}
	ns_ct_cmp(row, pc, forge, live_value == forge_value, forge_value, live_value);
}

inline std::string unavailable(const char *reason)
{
	return std::string("{\"version\":1,\"status\":\"unavailable\",\"reason\":\"") + reason + "\"}";
}

inline std::string counter_json(const NsCtCounter &counter, const View &view)
{
	char identities[64] = "\"live\":null,\"forge\":null";
	if (view.comparisons)
		snprintf(identities, sizeof(identities), "\"live\":\"%08x\",\"forge\":\"%08x\"",
		         view.live, view.forge);
	return "{\"hits\":" + std::to_string(view.comparisons) +
	       ",\"equal\":" + std::to_string(counter.equal) +
	       ",\"differ\":" + std::to_string(counter.differ) + "," + identities +
	       ",\"viewChanges\":" + std::to_string(view.changes) + "}";
}

inline std::string snapshot(const char *refusal = nullptr)
{
	if (!ns_ct_on()) return unavailable("disabled");
	if (!on_owner()) return unavailable("wrong-owner");
	State &s = state();
	const NsCtCounter *c = ns_ct_state().c;
	const NsCtCounter &dec = c[NS_CT_FORGE_COPY_IPL_DEC], &rfi = c[NS_CT_FORGE_COPY_IPL_RFI];
	// Refuse if a cumulative comparison escaped the paired owner hook. Reading
	// unrelated tripwire rows would also mix in Mach fault-thread observations.
	const uint64_t seq = ++s.seq;
	if (!refusal && (dec.hits != s.dec.comparisons || rfi.hits != s.rfi.comparisons))
		return unavailable("unpaired-comparison");
	const std::string identity = ",\"pid\":" + std::to_string(getpid()) +
	                             ",\"seq\":" + std::to_string(seq) +
	                             ",\"shutdownOrdinal\":" + std::to_string(s.shutdown_ordinal);
	if (refusal) {
		// Retain the attempt's place in the run even without phase counters.
		std::string data = unavailable(refusal);
		data.pop_back();
		return data + identity + "}";
	}
	return "{\"version\":1,\"status\":\"captured\"" + identity +
	       ",\"dec\":" + counter_json(dec, s.dec) +
	       ",\"rfi\":" + counter_json(rfi, s.rfi) +
	       ",\"irqArena\":" + std::to_string(c[NS_CT_IRQ_DELIVERED_ARENA_PC].hits) +
	       ",\"irqOther\":" + std::to_string(c[NS_CT_IRQ_DELIVERED_OTHER_PC].hits) + "}";
}

inline void emit_line(const char *name, const std::string &data)
{
	fprintf(stderr, "[WP3-PHASE] %s %s\n", name, data.c_str());
	fflush(stderr);
}

enum class Event { ready, shutdown_request, exit };
inline void emit(Event event)
{
	if (!ns_ct_on() || !on_owner()) return;
	if (event == Event::shutdown_request) ++state().shutdown_ordinal;
	const char *name = event == Event::ready ? "ready" :
	                   event == Event::shutdown_request ? "shutdown-request" : "exit";
	emit_line(name, snapshot());
}

inline void emit_shutdown_action(unsigned attempt, uint32_t window, uint32_t control, bool expected_title)
{
	if (!ns_ct_on() || !on_owner()) return;
	std::string data = snapshot(expected_title ? nullptr : "unexpected-action-title");
	data.pop_back();
	char target[96];
	snprintf(target, sizeof(target), ",\"actionAttempt\":%u,\"targetWindow\":\"%08x\","
	         "\"targetControl\":\"%08x\"}", attempt, window, control);
	emit_line("shutdown-action", data + target);
}

} // namespace ns_wp3_phase
#endif
