#ifndef WP4_EXT_TRIAL_H
#define WP4_EXT_TRIAL_H

#include <cstdint>

struct powerpc_registers;

// This observer is synchronous with the emulated CPU and follows one delivery at a time.
namespace wp4_ext_trial {
extern bool active;
extern bool context_open;
// Independent census quota; consuming an attempt must never close the original
// full-switch collector or alter interrupt eligibility.
extern bool path_open;
extern uint32_t path_attempts_left,path_window_left;
// Validate follow configuration before the CPU starts; valid arm receipts stay lazy.
void init_follow_from_env();
enum class Phase { boot, desktop, application, shutdown, exit };
void phase(Phase next);
void foreground_app(const char *name);
void reset_lifecycle();
bool record_sustained(bool eligible, bool physical, bool guard_failed);
bool can_start();
void refuse();
void begin(const powerpc_registers *regs, uint32_t handler, bool physical, bool sustained);
void supersede(const powerpc_registers *regs);
void context_nested();
void instruction(const powerpc_registers *regs, uint32_t pc,
                 int depth, const char *lane, uint32_t opcode = 0);
void rfi(const powerpc_registers *regs, uint32_t pc, uint32_t srr0,
         uint32_t srr1, uint32_t old_msr, int depth);
// Arena-poll trial (below): the interrupted PC of the EXT about to be recorded by
// record_sustained, and a DEC delivered at a PC.  Both do nothing unless the trial is armed.
void offer_ext_site(uint32_t interrupted_pc);
void note_dec(uint32_t interrupted_pc);
}

/* #3117 WP4 item 3 / criterion 6: bounded arena-poll trial, default off.
 * NS_WP4_ARENA_POLL=1 (requires NS_WP4_EXT_TRIAL=sustained, the physical route) makes the
 * aarch64 JIT emit its ordinary block-entry spcflags poll at the arena block starts listed
 * below, and nowhere else in the arena.  NS_WP4_ARENA_POLL=count (with either sustained
 * mode) emits nothing and only counts and samples deliveries that land at these PCs, as the
 * same-binary control arm.
 * WHY (technical): jit_pc_skips_entry_poll (T2) exempts the whole arena, so a delivery there
 * lands only at a dispatcher boundary.  The QEMU oracle (7400, TCG, same medium) took EXT at
 * these PCs mid-68k-instruction and the CR contract held at every sample (CR changed only by
 * setting bits in 0x00e00000, GPR/LR/CTR preserved, the next CR2 reader saw the hint).
 * WHY (plain): it tests whether interrupts can safely land inside the 68k emulator's handlers
 * at a few places the reference emulator shows they land, before anyone widens it.
 * THE LIST (do not widen without a new pre-registration on #3117): every arena PC that the
 * oracle interrupted in at least two same-context samples
 * (/Users/Shared/macemu/dumps/i3117-arena-cr-542870470/qemu/score.txt).  A listed PC polls
 * only if the JIT compiles a block that STARTS there; a PC inside a block gets nothing.
 * The poll returns to the dispatcher for ANY pending flag, so a DEC can also land at a listed
 * PC; DEC deliveries there are counted, not scored per delivery.  An EXT the route guard
 * sends down the stock path is counted apart.
 * NOT ESTABLISHED by a pass: any arena PC not listed, the stock route, DEC at these PCs beyond
 * the lifecycle verdict, the interpreter lanes (they already poll at every decode block),
 * VM on, or different-destination returns. */
namespace wp4_arena_poll {
enum Mode { off = 0, count = 1, poll = 2 };
static const uint32_t sites[] = {
	0x6806c4f4u, 0x6806e1a0u, 0x68067f40u, 0x680b37c0u, 0x68084158u,
	0x68067640u, 0x680a9a28u, 0x68063d70u, 0x680a73a8u, 0x68068740u,
	0x680b02f0u, 0x68060c60u, 0x68066080u,
};
static const unsigned site_count = sizeof sites / sizeof sites[0];
inline int site_index(uint32_t pc)
{
	if (pc - 0x68000000u >= 0x00100000u)
		return -1;
	for (unsigned i = 0; i < site_count; ++i)
		if (sites[i] == pc)
			return (int)i;
	return -1;
}
/* Scope of the trial (#3270 review).  The 13 PCs are addresses in the v02.28 arena; another
 * ROM (v02.27/HEAVY) or the guest VM regime may hold different code there, so the trial arms
 * only on an exact v02.28 ROM with guest VM off and no VM shadow published.  Returns nullptr
 * when it may arm, scope_pending while the ROM identity is not bound yet (nothing is emitted
 * and nothing latched until it is), and otherwise the reason it is refused. */
static const char *const scope_pending = "pending-rom-identity";
inline const char *scope_refusal(bool rom_bound, bool rom_exact_v0228,
                                 bool vm_on_requested, bool vm_shadow_active)
{
	if (vm_on_requested)
		return "guest-vm-on-requested";
	if (vm_shadow_active)
		return "vm-shadow-active";
	if (!rom_bound)
		return scope_pending;
	if (!rom_exact_v0228)
		return "rom-not-exact-v02.28";
	return nullptr;
}
// Resolved from the environment once and from scope_refusal at each call until it arms or
// is refused, with a receipt either way.  Defined in ppc-execute.cpp.
Mode mode();
}

#endif
