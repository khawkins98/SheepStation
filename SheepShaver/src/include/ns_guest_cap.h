/*
 *  ns_guest_cap.h -- stop a run at a GUEST-time point, not a wall-clock one (#2003)
 *
 *  WHY (technical): every harness cap on this tree was wall time (ss-slot-boot.sh --timeout,
 *  ns-load-ab --timeout) or a count of NS_DETLOG records.  Under host load a slow-but-identical
 *  run reaches the same guest point later in wall time, so a wall cap CENSORS it (#1608;
 *  #1883's 229-461 s spread on one binary), and a record budget is consumed by host-timed spins
 *  (#1953: arm U2 spent 799,902 of its 800,000 records in the Trampoline DEC spin at 0x20fed4
 *  and never left the Trampoline).  A cap in guest units -- Ticks at 0x16a, or the #1950
 *  work counter -- ends every arm at the same amount of guest progress (QEMU clock=vm, MAME
 *  machine().time()).
 *  WHY (plain): a busy host should make a run slower, not shorter.
 *
 *  THE UNITS (what each cap does and does NOT measure):
 *    ticks  the guest's Ticks longword at 0x16a.  It is only as load-independent as the clock
 *           that drives it: with the default host tick thread it advances at host 60 Hz until
 *           the guest owns the writer, so a ticks cap is then close to a wall cap (SUSPECTED,
 *           not measured).  It is the unit ns-load-ab scores (ticks-at-READY), which is why it
 *           is offered: the cap and the score are commensurate.
 *    work   ns_virt_tick_state()->work, the #1950 retired-work counter (block bodies, cached
 *           blocks, ijit sessions, do_interpret instructions, plus nap warps).  It counts only
 *           under NS_VIRT_TICK=icount (#1978) or NS_GUEST_CLOCK=work (#1994).  The NS_GUEST_CAP
 *           work cap is checked at NS_VIRT_TICK deadline polls, which exist only under icount,
 *           so it requires icount; the NS_DETLOG work budget reads the counter at every record
 *           and needs only counting.  A work cap or budget without its precondition is refused,
 *           never silently disarmed, because a counter that never moves would make the cap a no-op
 *           and the run would end by the wall backstop while the caller believed otherwise.
 *    records (NS_DETLOG budgets only) CPU-thread NS_DETLOG records, the pre-#2003 unit.
 *
 *  This header is pure parsing; the env reads, the stop and the boot-log lines live in
 *  Unix/main_unix.cpp (NS_GUEST_CAP) and machine/ns_detlog.cpp (NS_DETLOG_BUDGET[_WORK]).
 *  machine/test_ns_guest_cap.cpp tests it.
 */
#ifndef NS_GUEST_CAP_H
#define NS_GUEST_CAP_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

enum ns_guest_cap_kind {
	NS_GUEST_CAP_NONE    = 0,
	NS_GUEST_CAP_TICKS   = 1,
	NS_GUEST_CAP_WORK    = 2,
	NS_GUEST_CAP_RECORDS = 3
};

/* Which kinds a caller accepts, and whether a bare number means one of them. */
#define NS_GUEST_CAP_ALLOW(k)  (1u << (k))

static inline const char *ns_guest_cap_kind_name(int k)
{
	switch (k) {
	case NS_GUEST_CAP_TICKS:   return "ticks";
	case NS_GUEST_CAP_WORK:    return "work";
	case NS_GUEST_CAP_RECORDS: return "records";
	default:                   return "none";
	}
}

/* A positive decimal (or 0x hex) u64 with nothing trailing.  0 is refused: a zero cap would
 * stop before the first unit, which is never what a caller meant. */
static inline int ns_guest_cap_parse_u64(const char *s, uint64_t *out)
{
	if (!s || !(s[0] >= '0' && s[0] <= '9'))
		return 0;
	char *end = NULL;
	errno = 0;
	const unsigned long long v = strtoull(s, &end, 0);
	if (errno != 0 || !end || *end != '\0' || v == 0)
		return 0;
	*out = (uint64_t)v;
	return 1;
}

/* Parse "<kind>:<n>" (or a bare "<n>" when bare_kind != NONE).  Returns 1 and fills
 * kind/value when valid, 0 when s is NULL or empty (unset), -1 when present but malformed or
 * of a kind outside allow_mask.  -1 is a refusal: the callers exit 2 rather than run a cap
 * the caller did not ask for. */
static inline int ns_guest_cap_parse(const char *s, unsigned allow_mask, int bare_kind,
                                     int *kind, uint64_t *value)
{
	if (!s || !*s)
		return 0;
	int k = NS_GUEST_CAP_NONE;
	const char *num = s;
	const char *colon = strchr(s, ':');
	if (colon) {
		const size_t n = (size_t)(colon - s);
		if (n == 5 && strncmp(s, "ticks", 5) == 0)        k = NS_GUEST_CAP_TICKS;
		else if (n == 4 && strncmp(s, "work", 4) == 0)    k = NS_GUEST_CAP_WORK;
		else if (n == 7 && strncmp(s, "records", 7) == 0) k = NS_GUEST_CAP_RECORDS;
		else return -1;
		num = colon + 1;
	} else {
		k = bare_kind;
	}
	if (k == NS_GUEST_CAP_NONE || !(allow_mask & NS_GUEST_CAP_ALLOW(k)))
		return -1;
	uint64_t v = 0;
	if (!ns_guest_cap_parse_u64(num, &v))
		return -1;
	*kind = k;
	*value = v;
	return 1;
}

/* The stop predicate, shared by the tick-thread and CPU-thread checks so both read one rule:
 * a cap is reached at the first observation AT OR PAST it (never before). */
static inline int ns_guest_cap_reached(uint64_t observed, uint64_t cap)
{
	return cap != 0 && observed >= cap;
}

#endif /* NS_GUEST_CAP_H */
