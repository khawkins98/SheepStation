// Host-only boundaries for the source slices. Receipts identify invocation and
// order. The real guest memory implementations run only in the emulator.
static uint32 ns_ext_origin_pc, ns_ext_origin_cr, ns_ext_gen_active;
static bool MachineEnvFlag(const char *) { return false; }
static bool disappear_ext_vector = false;
static uint64 exc_stat_delivered_ext = 0, exc_host_irq_consumed = 0;
static uint64 exc_host_irq_consumed_with_pic = 0, exc_host_irq_consumed_host_only = 0;
// The fixture plants the host edge directly with no pending PIC level.
static int SheepExcExtPending() { return 0; }
static newsheep::HostExtInputLatch exc_host_irq_input;
static const bool ns_dm_end_irq_active = false;
enum { EXCC_EXT };
static void excc_note(int, int) {}
static void VideoNativeDMEndIRQDelivered(int, int, uint32, uint32, uint32) {}
static void ns_m18_irq_trace(const char *, int, uint32)
{
	record("HOST_EDGE_CONSUME", 1);
}
#include "ext_consume_body.inc"

static void ns_m18_lowmem_alias()
{
	assert(VirtClockDECPending(&g_virt_clock));
	record("DEC_ALIAS", 1);
}
static void ns_m18_hwinfo_publish(const char *seam, uint32)
{
	record("HWINFO", std::strcmp(seam, "DEC seam") == 0 ? 1 : 2);
}
static void ns_m18_viaintvect_publish(const char *seam, uint32)
{
	record("VIA", std::strcmp(seam, "DEC seam") == 0 ? 1 : 2);
	if (disappear_ext_vector)
		words[kAlternate + NK_VECTOR_EXT_SLOT_OFFSET] = 0xdeadbeef;
}
#include "dec_publish_body.inc"

static void record_dec_clear(VirtClock *clock)
{
	assert(VirtClockDECPending(clock));
	VirtClockClearDECPending(clock);
	record("DEC_PENDING", VirtClockDECPending(clock));
}
#define VirtClockClearDECPending record_dec_clear

static const uint64 exc_stat_delivered_dec = 3;
static const uint64 EXC_EXT_STARVATION_N = 100;
static uint64 exc_dec_delivs_while_ext = 0;
static const bool ext_pending = false;

static uint32_t ns_nk_live_kdp_base(uint32) { return kKdp; }
static void ns_nk_republish_ecb_live(uint32) { record("ECB_REPUBLISH", 1); }
constexpr uint32 kForgeResume = KERNEL_DATA_BASE + 0x1184;
constexpr uint32 kLiveResume = kKdp + 0x1184;
constexpr uint32 kResumeContinuation = 0x6806e964;
static void ns_m18_heavy_resume_redirect(uint32, uint32 trap_pc)
{
	record("RESUME_REDIRECT", trap_pc);
	// Model the heavy arena continuation write with fixed, planted EDP cells.
	if (trap_pc == 0x6806e8c0)
		WriteMacInt32(kLiveResume, ReadMacInt32(kForgeResume));
}
static void ns_diag_seed_dispatch_live(uint32) {}
static void ns_m18_paged_read_dump(powerpc_registers *) {}
static void ns_m18_systask_shim(uint32) {}
static ExcTransition SheepExcProgramVectorNk(uint32 pc, uint32 msr, uint32 kdp)
{
	return ExcInjectProgram(pc, msr, kdp, nk_kdp_read32, nullptr, nullptr);
}

struct IsiOutcome {
	newsheep::nkdr::internal::GuestIsiLiveDeliveryPlan plan;
	const decltype(plan) &delivery_plan() const { return plan; }
};

#include "dsi_plan.inc"
