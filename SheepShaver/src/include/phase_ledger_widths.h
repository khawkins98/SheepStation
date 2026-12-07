#ifndef NEWSHEEP_PHASE_LEDGER_WIDTHS_H
#define NEWSHEEP_PHASE_LEDGER_WIDTHS_H

/* The KCall producer exposes slots 0..15 plus one >=16 overflow bucket. The
 * resume producer has seven named enum fields. These widths are shared with the
 * platform snapshot so a producer expansion cannot silently overrun its RPC
 * destination; update the producer meaning and report schema together. */
enum { NS_PHASE_KCALL_SLOTS = 17, NS_PHASE_RESUME_COUNTERS = 7 };

#endif
