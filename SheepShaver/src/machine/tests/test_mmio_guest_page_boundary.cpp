/* Standalone machine-layer regression for Issue #205 Section 2:
 * MMIO on both sides of a 4 KiB guest page boundary inside one 16 KiB Apple Silicon
 * host page.
 *
 * Verifies:
 *   - Two distinct 4 KiB MMIO devices occupying adjacent guest pages inside a single
 *     16 KiB host page (0xF3010000..0xF3010FFF and 0xF3011000..0xF3011FFF) plus a
 *     spanning 16 KiB device (0xF3020000..0xF3023FFF) across all four 4 KiB boundaries.
 *   - Exact guest address normalization (MMIOHostFaultGuestAddress, zero doubled offset).
 *   - Exact big-endian byte order for 1/2/4-byte loads & stores (paired-REV and raw-load).
 *   - Exact single callback count per access (1 on target device, 0 on sibling device).
 *   - Boundary-straddling access across two distinct 4 KiB devices refused cleanly.
 *
 * Explicit negative controls (must exit non-zero when mutated):
 *   ./test_mmio_guest_page_boundary --mutant=double-offset
 *   ./test_mmio_guest_page_boundary --mutant=wrong-endian
 *   ./test_mmio_guest_page_boundary --mutant=dup-callback
 *   ./test_mmio_guest_page_boundary --mutant=mach-double-offset
 *   ./test_mmio_guest_page_boundary --mutant=mach-wrong-endian
 *   ./test_mmio_guest_page_boundary --mutant=mach-dup-callback
 */

#include "mmio_bus.h"
#include "a64_mmio_decode.h"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__) && defined(__MACH__)
#include <mach/mach.h>
#include <mach/thread_status.h>
#include <pthread.h>
#endif

static int n_pass = 0;
#define CHECK(cond, msg) do { \
	if (!(cond)) { \
		fprintf(stderr, "FAIL: %s (line %d: %s)\n", (msg), __LINE__, #cond); \
		return 1; \
	} \
	n_pass++; \
} while (0)

struct BoundaryDev {
	uint32_t base;
	uint32_t tag;
	unsigned reads;
	unsigned writes;
	uint32_t last_read_addr;
	unsigned last_read_size;
	uint32_t last_write_addr;
	unsigned last_write_size;
	uint64_t last_write_val;
};

static uint64_t bnd_read(void *opaque, uint32_t addr, unsigned size)
{
	BoundaryDev *d = static_cast<BoundaryDev *>(opaque);
	d->reads++;
	d->last_read_addr = addr;
	d->last_read_size = size;
	const uint32_t off = addr - d->base;
	const uint32_t val = (d->tag << 16) | (off & 0xffffu);
	if (size == 1u) return val & 0xffu;
	if (size == 2u) return val & 0xffffu;
	return val;
}

static void bnd_write(void *opaque, uint32_t addr, unsigned size, uint64_t v)
{
	BoundaryDev *d = static_cast<BoundaryDev *>(opaque);
	d->writes++;
	d->last_write_addr = addr;
	d->last_write_size = size;
	d->last_write_val = v;
}

#if defined(_STRUCT_ARM_THREAD_STATE64)
static uint32_t enc_a64_mem(uint32_t baseop, unsigned rt, unsigned rn, unsigned rm)
{
	return baseop | (rm << 16) | (rn << 5) | rt;
}
#endif

#if defined(__APPLE__) && defined(__MACH__) && defined(__aarch64__) && defined(_STRUCT_ARM_THREAD_STATE64)
extern "C" {
extern boolean_t exc_server(mach_msg_header_t *, mach_msg_header_t *);
kern_return_t catch_exception_raise(mach_port_t exception_port,
	mach_port_t thread, mach_port_t task, exception_type_t exception,
	exception_data_t code, mach_msg_type_number_t code_count);
kern_return_t catch_exception_raise_state(mach_port_t exception_port,
	exception_type_t exception, exception_data_t code, mach_msg_type_number_t code_count,
	int *flavor, thread_state_t old_state, mach_msg_type_number_t old_state_count,
	thread_state_t new_state, mach_msg_type_number_t *new_state_count);
kern_return_t catch_exception_raise_state_identity(mach_port_t exception_port,
	mach_port_t thread_port, mach_port_t task_port, exception_type_t exception,
	exception_data_t code, mach_msg_type_number_t code_count,
	int *flavor, thread_state_t old_state, mach_msg_type_number_t old_state_count,
	thread_state_t new_state, mach_msg_type_number_t *new_state_count);
}

struct LiveMachState {
	mach_port_t port;
	uintptr_t adj_live_base;
	uintptr_t span_live_base;
	uintptr_t last_far;
	uint32_t last_gaddr;
	unsigned faults_handled;
	bool mut_double_offset;
	bool mut_wrong_endian;
	bool mut_dup_callback;
};

static LiveMachState g_mach = {};

extern "C" kern_return_t catch_exception_raise(mach_port_t exception_port,
	mach_port_t thread, mach_port_t task, exception_type_t exception,
	exception_data_t code, mach_msg_type_number_t code_count)
{
	(void)exception_port;
	(void)task;
	(void)code_count;
	if (exception != EXC_BAD_ACCESS ||
	    (code[0] != KERN_PROTECTION_FAILURE && code[0] != KERN_INVALID_ADDRESS))
		return KERN_FAILURE;

	arm_exception_state64_t es = {};
	mach_msg_type_number_t es_cnt = ARM_EXCEPTION_STATE64_COUNT;
	if (thread_get_state(thread, ARM_EXCEPTION_STATE64,
	                     (thread_state_t)&es, &es_cnt) != KERN_SUCCESS)
		return KERN_FAILURE;

	arm_thread_state64_t ts = {};
	mach_msg_type_number_t ts_cnt = ARM_THREAD_STATE64_COUNT;
	if (thread_get_state(thread, ARM_THREAD_STATE64,
	                     (thread_state_t)&ts, &ts_cnt) != KERN_SUCCESS)
		return KERN_FAILURE;

	const uintptr_t live_base = (uintptr_t)ts.__x[19];
	if (live_base != g_mach.adj_live_base && live_base != g_mach.span_live_base)
		return KERN_FAILURE;

	uintptr_t far = (uintptr_t)es.__far;
	if (g_mach.mut_double_offset)
		far += (far & 0x3fffu);

	uint32_t gaddr = 0;
	if (!MMIOHostFaultGuestAddress(far, live_base, live_base, 0, 0, &gaddr))
		return KERN_FAILURE;
	if (!MMIOBusInRange(gaddr))
		return KERN_FAILURE;

	/* Inspect faulting instruction for optional wrong-endian mutant control. */
	const uintptr_t pc = (uintptr_t)arm_thread_state64_get_pc(ts);
	A64MemAccess acc = {};
	const bool decoded = pc && A64DecodeMMIOAccess(*(const uint32_t *)pc, &acc);
	if (g_mach.mut_wrong_endian && decoded && !acc.is_load && acc.size_log2 > 0u)
		ts.__x[acc.rt] = A64SwapForWidth(ts.__x[acc.rt], acc.size_log2);

	arm_thread_state64_t ts_dup = ts;
	if (!MMIOMachFaultDispatch(gaddr, &ts))
		return KERN_FAILURE;
	if (g_mach.mut_dup_callback)
		(void)MMIOMachFaultDispatch(gaddr, &ts_dup);
	if (g_mach.mut_wrong_endian && decoded && acc.is_load && acc.size_log2 > 0u)
		ts.__x[acc.rt] = A64SwapForWidth(ts.__x[acc.rt], acc.size_log2);

	g_mach.last_far = far;
	g_mach.last_gaddr = gaddr;
	g_mach.faults_handled++;

	if (thread_set_state(thread, ARM_THREAD_STATE64,
	                     (thread_state_t)&ts, ARM_THREAD_STATE64_COUNT) != KERN_SUCCESS)
		return KERN_FAILURE;
	return KERN_SUCCESS;
}

extern "C" kern_return_t catch_exception_raise_state(mach_port_t exception_port,
	exception_type_t exception, exception_data_t code, mach_msg_type_number_t code_count,
	int *flavor, thread_state_t old_state, mach_msg_type_number_t old_state_count,
	thread_state_t new_state, mach_msg_type_number_t *new_state_count)
{
	(void)exception_port; (void)exception; (void)code; (void)code_count; (void)flavor;
	memcpy(new_state, old_state, old_state_count * sizeof(old_state[0]));
	*new_state_count = old_state_count;
	return KERN_FAILURE;
}

extern "C" kern_return_t catch_exception_raise_state_identity(mach_port_t exception_port,
	mach_port_t thread_port, mach_port_t task_port, exception_type_t exception,
	exception_data_t code, mach_msg_type_number_t code_count,
	int *flavor, thread_state_t old_state, mach_msg_type_number_t old_state_count,
	thread_state_t new_state, mach_msg_type_number_t *new_state_count)
{
	(void)exception_port; (void)exception; (void)code; (void)code_count; (void)flavor;
	memcpy(new_state, old_state, old_state_count * sizeof(old_state[0]));
	*new_state_count = old_state_count;
	mach_port_deallocate(mach_task_self(), task_port);
	mach_port_deallocate(mach_task_self(), thread_port);
	return KERN_FAILURE;
}

static void *live_mach_exc_thread(void *arg)
{
	(void)arg;
	static char msgbuf[512];
	static char replybuf[512];
	mach_msg_header_t *msg = (mach_msg_header_t *)msgbuf;
	mach_msg_header_t *reply = (mach_msg_header_t *)replybuf;
	for (;;) {
		kern_return_t kr = mach_msg(msg, MACH_RCV_MSG, 0, sizeof(msgbuf),
		                            g_mach.port, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
		if (kr != KERN_SUCCESS)
			break; /* port destroyed on clean shutdown */
		if (!exc_server(msg, reply))
			break;
		kr = mach_msg(reply, MACH_SEND_MSG, reply->msgh_size, 0,
		              msg->msgh_local_port, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
		if (kr != KERN_SUCCESS)
			break;
	}
	return NULL;
}

/* Exact JIT-form AArch64 memory instructions (x19 = realm base, w0 = guest EA)
 * paired with REV/REV16 so real PROT_NONE faults exercise the full live Mach
 * exception thread + MMIOMachFaultDispatch + thread_set_state resume contract. */
__attribute__((noinline))
static uint32_t jit_form_load_u32(uintptr_t live_base, uint32_t gaddr)
{
	uint32_t out = 0;
	__asm__ volatile(
		"mov x19, %1\n\t"
		"mov w0, %w2\n\t"
		"ldr w1, [x19, w0, uxtw]\n\t"
		"rev w1, w1\n\t"
		"mov %w0, w1\n\t"
		: "=&r"(out)
		: "r"(live_base), "r"(gaddr)
		: "x0", "x1", "x19", "memory"
	);
	return out;
}

__attribute__((noinline))
static uint32_t jit_form_load_u16(uintptr_t live_base, uint32_t gaddr)
{
	uint32_t out = 0;
	__asm__ volatile(
		"mov x19, %1\n\t"
		"mov w0, %w2\n\t"
		"ldrh w1, [x19, w0, uxtw]\n\t"
		"rev16 w1, w1\n\t"
		"uxth %w0, w1\n\t"
		: "=&r"(out)
		: "r"(live_base), "r"(gaddr)
		: "x0", "x1", "x19", "memory"
	);
	return out;
}

__attribute__((noinline))
static uint32_t jit_form_load_u8(uintptr_t live_base, uint32_t gaddr)
{
	uint32_t out = 0;
	__asm__ volatile(
		"mov x19, %1\n\t"
		"mov w0, %w2\n\t"
		"ldrb w1, [x19, w0, uxtw]\n\t"
		"mov %w0, w1\n\t"
		: "=&r"(out)
		: "r"(live_base), "r"(gaddr)
		: "x0", "x1", "x19", "memory"
	);
	return out;
}

__attribute__((noinline))
static void jit_form_store_u32(uintptr_t live_base, uint32_t gaddr, uint32_t val)
{
	__asm__ volatile(
		"mov x19, %0\n\t"
		"mov w0, %w1\n\t"
		"mov w1, %w2\n\t"
		"rev w1, w1\n\t"
		"str w1, [x19, w0, uxtw]\n\t"
		:
		: "r"(live_base), "r"(gaddr), "r"(val)
		: "x0", "x1", "x19", "memory"
	);
}

__attribute__((noinline))
static void jit_form_store_u16(uintptr_t live_base, uint32_t gaddr, uint32_t val)
{
	__asm__ volatile(
		"mov x19, %0\n\t"
		"mov w0, %w1\n\t"
		"mov w1, %w2\n\t"
		"rev16 w1, w1\n\t"
		"strh w1, [x19, w0, uxtw]\n\t"
		:
		: "r"(live_base), "r"(gaddr), "r"(val)
		: "x0", "x1", "x19", "memory"
	);
}

__attribute__((noinline))
static void jit_form_store_u8(uintptr_t live_base, uint32_t gaddr, uint32_t val)
{
	__asm__ volatile(
		"mov x19, %0\n\t"
		"mov w0, %w1\n\t"
		"mov w1, %w2\n\t"
		"strb w1, [x19, w0, uxtw]\n\t"
		:
		: "r"(live_base), "r"(gaddr), "r"(val)
		: "x0", "x1", "x19", "memory"
	);
}

static int run_live_mach_prot_none_child(bool mut_double_offset,
                                         bool mut_wrong_endian,
                                         bool mut_dup_callback)
{
	const size_t host_pg = (size_t)getpagesize();
	if (host_pg != 0x4000u) {
		fprintf(stderr, "FAIL: mach-live expected 16 KiB host page, got 0x%zx\n", host_pg);
		return 1;
	}

	const uint32_t HOST_BASE = 0xF3010000u;
	const uint32_t P0_BASE   = HOST_BASE + 0x0000u;
	const uint32_t P1_BASE   = HOST_BASE + 0x1000u;
	const uint32_t SPAN_BASE = 0xF3020000u;

	void *adj_win = mmap(NULL, host_pg, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
	void *span_win = mmap(NULL, host_pg, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
	if (adj_win == MAP_FAILED || span_win == MAP_FAILED) {
		fprintf(stderr, "FAIL: mach-live mmap PROT_NONE failed\n");
		return 1;
	}
	const uintptr_t adj_addr = (uintptr_t)adj_win;
	const uintptr_t span_addr = (uintptr_t)span_win;
	if ((adj_addr & (host_pg - 1u)) != 0u || (span_addr & (host_pg - 1u)) != 0u ||
	    adj_addr <= HOST_BASE || span_addr <= SPAN_BASE) {
		fprintf(stderr, "FAIL: mach-live window alignment/address invalid (adj=%p span=%p)\n",
		        adj_win, span_win);
		return 1;
	}

	BoundaryDev st_p0   = { P0_BASE,   0xA100u, 0, 0, 0, 0, 0, 0, 0 };
	BoundaryDev st_p1   = { P1_BASE,   0xB200u, 0, 0, 0, 0, 0, 0, 0 };
	BoundaryDev st_span = { SPAN_BASE, 0xC300u, 0, 0, 0, 0, 0, 0, 0 };
	static MMIODevice dev_p0   = { "mach-bnd-p0",   NULL, bnd_read, bnd_write, NULL };
	static MMIODevice dev_p1   = { "mach-bnd-p1",   NULL, bnd_read, bnd_write, NULL };
	static MMIODevice dev_span = { "mach-bnd-span", NULL, bnd_read, bnd_write, NULL };
	dev_p0.opaque   = &st_p0;
	dev_p1.opaque   = &st_p1;
	dev_span.opaque = &st_span;

	MMIOBusReset();
	if (!MMIOBusRegister(P0_BASE,   0x1000u, MMIO_TRAPPED, &dev_p0) ||
	    !MMIOBusRegister(P1_BASE,   0x1000u, MMIO_TRAPPED, &dev_p1) ||
	    !MMIOBusRegister(SPAN_BASE, 0x4000u, MMIO_TRAPPED, &dev_span)) {
		fprintf(stderr, "FAIL: mach-live MMIOBusRegister failed\n");
		return 1;
	}
	MMIOBusActivate();

	memset(&g_mach, 0, sizeof g_mach);
	g_mach.adj_live_base = adj_addr - HOST_BASE;
	g_mach.span_live_base = span_addr - SPAN_BASE;
	g_mach.mut_double_offset = mut_double_offset;
	g_mach.mut_wrong_endian = mut_wrong_endian;
	g_mach.mut_dup_callback = mut_dup_callback;

	if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &g_mach.port) != KERN_SUCCESS ||
	    mach_port_insert_right(mach_task_self(), g_mach.port, g_mach.port, MACH_MSG_TYPE_MAKE_SEND) != KERN_SUCCESS) {
		fprintf(stderr, "FAIL: mach-live port setup failed\n");
		return 1;
	}

	const mach_port_t self = mach_thread_self();
	const kern_return_t kr = thread_set_exception_ports(
		self, EXC_MASK_BAD_ACCESS, g_mach.port, EXCEPTION_DEFAULT, ARM_THREAD_STATE64);
	mach_port_deallocate(mach_task_self(), self);
	if (kr != KERN_SUCCESS) {
		fprintf(stderr, "FAIL: mach-live thread_set_exception_ports failed (%d)\n", kr);
		return 1;
	}

	pthread_t exc_tid;
	if (pthread_create(&exc_tid, NULL, live_mach_exc_thread, NULL) != 0) {
		fprintf(stderr, "FAIL: mach-live pthread_create failed\n");
		return 1;
	}

	struct LiveCase {
		uint32_t addr;
		unsigned size;
		uint32_t write_val;
		uintptr_t live_base;
		uintptr_t win_addr;
		uint32_t win_guest_base;
		BoundaryDev *target;
		BoundaryDev *sibling;
	};
	const LiveCase cases[] = {
		/* Left side of 4 KiB boundary (guest page 0 inside 16 KiB PROT_NONE host page) */
		{ P0_BASE + 0x0ffcu, 4u, 0x11223344u, g_mach.adj_live_base,  adj_addr,  HOST_BASE, &st_p0,   &st_p1 },
		{ P0_BASE + 0x0ffeu, 2u, 0x5566u,     g_mach.adj_live_base,  adj_addr,  HOST_BASE, &st_p0,   &st_p1 },
		{ P0_BASE + 0x0fffu, 1u, 0x77u,       g_mach.adj_live_base,  adj_addr,  HOST_BASE, &st_p0,   &st_p1 },
		/* Right side of 4 KiB boundary (guest page 1 inside the SAME 16 KiB PROT_NONE host page) */
		{ P1_BASE + 0x0000u, 4u, 0x8899AABBu, g_mach.adj_live_base,  adj_addr,  HOST_BASE, &st_p1,   &st_p0 },
		{ P1_BASE + 0x0002u, 2u, 0xCCDDu,     g_mach.adj_live_base,  adj_addr,  HOST_BASE, &st_p1,   &st_p0 },
		{ P1_BASE + 0x0003u, 1u, 0xEEu,       g_mach.adj_live_base,  adj_addr,  HOST_BASE, &st_p1,   &st_p0 },
		/* All three internal 4 KiB boundaries of the spanning 16 KiB PROT_NONE host page */
		{ SPAN_BASE + 0x0ffcu, 4u, 0x10203040u, g_mach.span_live_base, span_addr, SPAN_BASE, &st_span, &st_p0 },
		{ SPAN_BASE + 0x1000u, 4u, 0x50607080u, g_mach.span_live_base, span_addr, SPAN_BASE, &st_span, &st_p0 },
		{ SPAN_BASE + 0x1ffcu, 4u, 0x90A0B0C0u, g_mach.span_live_base, span_addr, SPAN_BASE, &st_span, &st_p0 },
		{ SPAN_BASE + 0x2000u, 4u, 0xD0E0F011u, g_mach.span_live_base, span_addr, SPAN_BASE, &st_span, &st_p0 },
		{ SPAN_BASE + 0x2ffcu, 4u, 0x22334455u, g_mach.span_live_base, span_addr, SPAN_BASE, &st_span, &st_p0 },
		{ SPAN_BASE + 0x3000u, 4u, 0x66778899u, g_mach.span_live_base, span_addr, SPAN_BASE, &st_span, &st_p0 },
	};

	auto expected_read = [](const BoundaryDev &d, uint32_t addr, unsigned size) -> uint32_t {
		const uint32_t val = (d.tag << 16) | ((addr - d.base) & 0xffffu);
		if (size == 1u) return val & 0xffu;
		if (size == 2u) return val & 0xffffu;
		return val;
	};

	const unsigned n_cases = (unsigned)(sizeof(cases) / sizeof(cases[0]));
	for (unsigned i = 0; i < n_cases; ++i) {
		const LiveCase &c = cases[i];
		const uintptr_t want_far = c.win_addr + (c.addr - c.win_guest_base);
		const uint32_t want_val = expected_read(*c.target, c.addr, c.size);

		/* Live PROT_NONE load fault -> Mach thread -> MMIOMachFaultDispatch -> resumed REV */
		c.target->reads = c.sibling->reads = 0;
		const unsigned f_before_ld = g_mach.faults_handled;
		uint32_t got_val = 0;
		if (c.size == 4u)      got_val = jit_form_load_u32(c.live_base, c.addr);
		else if (c.size == 2u) got_val = jit_form_load_u16(c.live_base, c.addr);
		else                   got_val = jit_form_load_u8(c.live_base, c.addr);

		if (g_mach.faults_handled != f_before_ld + 1u) {
			fprintf(stderr, "FAIL: mach-live-load-fault-count case=%u addr=0x%08x\n", i, c.addr);
			return 1;
		}
		if (g_mach.last_far != want_far || g_mach.last_gaddr != c.addr) {
			fprintf(stderr, "FAIL: mach-live-load-exact-addr case=%u far=0x%lx want_far=0x%lx gaddr=0x%08x want=0x%08x\n",
			        i, (unsigned long)g_mach.last_far, (unsigned long)want_far, g_mach.last_gaddr, c.addr);
			return 1;
		}
		if (c.target->reads != 1u || c.sibling->reads != 0u) {
			fprintf(stderr, "FAIL: mach-live-load-single-cb case=%u addr=0x%08x target_reads=%u sibling_reads=%u\n",
			        i, c.addr, c.target->reads, c.sibling->reads);
			return 1;
		}
		if (c.target->last_read_addr != c.addr || c.target->last_read_size != c.size || got_val != want_val) {
			fprintf(stderr, "FAIL: mach-live-load-byte-order case=%u addr=0x%08x got=0x%08x want=0x%08x\n",
			        i, c.addr, got_val, want_val);
			return 1;
		}

		/* Live PROT_NONE store fault -> Mach thread -> MMIOMachFaultDispatch -> resumed post-STR */
		c.target->writes = c.sibling->writes = 0;
		const unsigned f_before_st = g_mach.faults_handled;
		if (c.size == 4u)      jit_form_store_u32(c.live_base, c.addr, c.write_val);
		else if (c.size == 2u) jit_form_store_u16(c.live_base, c.addr, c.write_val);
		else                   jit_form_store_u8(c.live_base, c.addr, c.write_val);

		if (g_mach.faults_handled != f_before_st + 1u) {
			fprintf(stderr, "FAIL: mach-live-store-fault-count case=%u addr=0x%08x\n", i, c.addr);
			return 1;
		}
		if (g_mach.last_far != want_far || g_mach.last_gaddr != c.addr) {
			fprintf(stderr, "FAIL: mach-live-store-exact-addr case=%u far=0x%lx want_far=0x%lx gaddr=0x%08x want=0x%08x\n",
			        i, (unsigned long)g_mach.last_far, (unsigned long)want_far, g_mach.last_gaddr, c.addr);
			return 1;
		}
		if (c.target->writes != 1u || c.sibling->writes != 0u) {
			fprintf(stderr, "FAIL: mach-live-store-single-cb case=%u addr=0x%08x target_writes=%u sibling_writes=%u\n",
			        i, c.addr, c.target->writes, c.sibling->writes);
			return 1;
		}
		if (c.target->last_write_addr != c.addr || c.target->last_write_size != c.size ||
		    c.target->last_write_val != c.write_val) {
			fprintf(stderr, "FAIL: mach-live-store-byte-order case=%u addr=0x%08x got=0x%llx want=0x%08x\n",
			        i, c.addr, (unsigned long long)c.target->last_write_val, c.write_val);
			return 1;
		}
	}

	if (g_mach.faults_handled != 2u * n_cases) {
		fprintf(stderr, "FAIL: mach-live-total-faults got=%u want=%u\n",
		        g_mach.faults_handled, 2u * n_cases);
		return 1;
	}

	mach_port_destruct(mach_task_self(), g_mach.port, -1, 0);
	pthread_join(exc_tid, NULL);
	munmap(adj_win, host_pg);
	munmap(span_win, host_pg);
	MMIOBusReset();
	printf("LIVE-MACH-PROT-NONE: PASS (faults=%u, host_page=0x%zx)\n",
	       g_mach.faults_handled, host_pg);
	return 0;
}
#endif

static int verify_mutant_killed(const char *exe, const char *flag, const char *expect_token)
{
	int pfd[2];
	if (pipe(pfd) != 0) {
		fprintf(stderr, "FAIL: mutant-pipe %s\n", flag);
		return 1;
	}
	fflush(stdout);
	fflush(stderr);
	const pid_t pid = fork();
	if (pid < 0) {
		close(pfd[0]);
		close(pfd[1]);
		fprintf(stderr, "FAIL: mutant-fork %s\n", flag);
		return 1;
	}
	if (pid == 0) {
		close(pfd[0]);
		dup2(pfd[1], STDERR_FILENO);
		dup2(pfd[1], STDOUT_FILENO);
		close(pfd[1]);
		char *const child_argv[] = {
			const_cast<char *>(exe),
			const_cast<char *>(flag),
			NULL
		};
		execv(exe, child_argv);
		_exit(127);
	}
	close(pfd[1]);
	char buf[4096];
	size_t used = 0;
	for (;;) {
		const ssize_t n = read(pfd[0], buf + used, sizeof(buf) - 1u - used);
		if (n <= 0)
			break;
		used += (size_t)n;
		if (used >= sizeof(buf) - 1u)
			break;
	}
	buf[used] = '\0';
	close(pfd[0]);
	int st = 0;
	if (waitpid(pid, &st, 0) != pid) {
		fprintf(stderr, "FAIL: mutant-waitpid %s\n", flag);
		return 1;
	}
	if (!WIFEXITED(st) || WEXITSTATUS(st) != 1 || strstr(buf, expect_token) == NULL) {
		fprintf(stderr, "FAIL: mutant %s not killed as expected (exited=%d code=%d want='%s')\n%s\n",
		        flag, WIFEXITED(st) ? 1 : 0, WIFEXITED(st) ? WEXITSTATUS(st) : -1,
		        expect_token, buf);
		return 1;
	}
	n_pass++;
	return 0;
}

int main(int argc, char **argv)
{
	bool mut_double_offset = false;
	bool mut_wrong_endian  = false;
	bool mut_dup_callback  = false;
	bool mut_mach_double_offset = false;
	bool mut_mach_wrong_endian  = false;
	bool mut_mach_dup_callback  = false;
	for (int i = 1; i < argc; ++i) {
		if (strcmp(argv[i], "--mutant=double-offset") == 0)
			mut_double_offset = true;
		else if (strcmp(argv[i], "--mutant=wrong-endian") == 0)
			mut_wrong_endian = true;
		else if (strcmp(argv[i], "--mutant=dup-callback") == 0)
			mut_dup_callback = true;
		else if (strcmp(argv[i], "--mutant=mach-double-offset") == 0)
			mut_mach_double_offset = true;
		else if (strcmp(argv[i], "--mutant=mach-wrong-endian") == 0)
			mut_mach_wrong_endian = true;
		else if (strcmp(argv[i], "--mutant=mach-dup-callback") == 0)
			mut_mach_dup_callback = true;
		else {
			fprintf(stderr, "FAIL: unknown argument '%s'\n", argv[i]);
			return 2;
		}
	}

	const size_t host_pg = (size_t)getpagesize();
	CHECK(host_pg >= 0x1000u && (host_pg & (host_pg - 1u)) == 0u, "host-page-power-of-two");
#if defined(__APPLE__) && defined(__aarch64__)
	CHECK(host_pg == 0x4000u, "apple-silicon-16k-host-page");
#endif

	/* Pin a real host-page-aligned PROT_NONE window to confirm the two 4 KiB
	 * guest pages genuinely share one host page on 16 KiB Apple Silicon. */
	void *host_win = mmap(NULL, host_pg, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
	CHECK(host_win != MAP_FAILED, "mmap-host-page");
	const uintptr_t host_win_addr = (uintptr_t)host_win;
	CHECK((host_win_addr & (host_pg - 1u)) == 0u, "host-window-aligned");

	const uint32_t HOST_BASE = 0xF3010000u;
	const uint32_t P0_BASE   = HOST_BASE + 0x0000u; /* guest page 0 */
	const uint32_t P1_BASE   = HOST_BASE + 0x1000u; /* guest page 1 */
	const uint32_t SPAN_BASE = 0xF3020000u;         /* 4 guest pages = 1 host page */
	const uintptr_t PHYS_BASE = 0x400000000000ull;

	if (host_pg == 0x4000u) {
		CHECK(((P0_BASE + 0x0ffcu) & ~0x3fffu) == ((P1_BASE + 0x0000u) & ~0x3fffu),
		      "guest-pages-share-16k-host-page");
		CHECK(((P0_BASE + 0x0ffcu) & ~0x0fffu) != ((P1_BASE + 0x0000u) & ~0x0fffu),
		      "guest-pages-distinct-4k");
	}

	BoundaryDev st_p0   = { P0_BASE,   0xA100u, 0, 0, 0, 0, 0, 0, 0 };
	BoundaryDev st_p1   = { P1_BASE,   0xB200u, 0, 0, 0, 0, 0, 0, 0 };
	BoundaryDev st_span = { SPAN_BASE, 0xC300u, 0, 0, 0, 0, 0, 0, 0 };
	static MMIODevice dev_p0   = { "bnd-p0",   NULL, bnd_read, bnd_write, NULL };
	static MMIODevice dev_p1   = { "bnd-p1",   NULL, bnd_read, bnd_write, NULL };
	static MMIODevice dev_span = { "bnd-span", NULL, bnd_read, bnd_write, NULL };
	dev_p0.opaque   = &st_p0;
	dev_p1.opaque   = &st_p1;
	dev_span.opaque = &st_span;

	MMIOBusReset();
	CHECK(MMIOBusRegister(P0_BASE,   0x1000u, MMIO_TRAPPED, &dev_p0),   "reg-p0");
	CHECK(MMIOBusRegister(P1_BASE,   0x1000u, MMIO_TRAPPED, &dev_p1),   "reg-p1");
	CHECK(MMIOBusRegister(SPAN_BASE, 0x4000u, MMIO_TRAPPED, &dev_span), "reg-span");
	MMIOBusActivate();

	struct ProbeCase {
		uint32_t addr;
		unsigned size;
		uint32_t write_val;
		BoundaryDev *target;
		BoundaryDev *sibling;
	};
	const ProbeCase cases[] = {
		/* Left side of 4 KiB boundary (page 0) */
		{ P0_BASE + 0x0ffcu, 4u, 0x11223344u, &st_p0, &st_p1 },
		{ P0_BASE + 0x0ffeu, 2u, 0x5566u,     &st_p0, &st_p1 },
		{ P0_BASE + 0x0fffu, 1u, 0x77u,       &st_p0, &st_p1 },
		/* Right side of 4 KiB boundary (page 1), same 16 KiB host page */
		{ P1_BASE + 0x0000u, 4u, 0x8899AABBu, &st_p1, &st_p0 },
		{ P1_BASE + 0x0002u, 2u, 0xCCDDu,     &st_p1, &st_p0 },
		{ P1_BASE + 0x0003u, 1u, 0xEEu,       &st_p1, &st_p0 },
		/* All three internal 4 KiB boundaries of the 16 KiB spanning device */
		{ SPAN_BASE + 0x0ffcu, 4u, 0x10203040u, &st_span, &st_p0 },
		{ SPAN_BASE + 0x1000u, 4u, 0x50607080u, &st_span, &st_p0 },
		{ SPAN_BASE + 0x1ffcu, 4u, 0x90A0B0C0u, &st_span, &st_p0 },
		{ SPAN_BASE + 0x2000u, 4u, 0xD0E0F011u, &st_span, &st_p0 },
		{ SPAN_BASE + 0x2ffcu, 4u, 0x22334455u, &st_span, &st_p0 },
		{ SPAN_BASE + 0x3000u, 4u, 0x66778899u, &st_span, &st_p0 },
	};

	auto expected_read = [](const BoundaryDev &d, uint32_t addr, unsigned size) -> uint64_t {
		const uint32_t val = (d.tag << 16) | ((addr - d.base) & 0xffffu);
		if (size == 1u) return val & 0xffu;
		if (size == 2u) return val & 0xffffu;
		return val;
	};

	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
		const ProbeCase &c = cases[i];
		const uintptr_t fault_host = PHYS_BASE + c.addr + (mut_double_offset ? (c.addr & 0x3fffu) : 0u);
		uint32_t norm_addr = 0;
		CHECK(MMIOHostFaultGuestAddress(fault_host, PHYS_BASE, PHYS_BASE, 0, 0, &norm_addr),
		      "host-fault-normalize");
		CHECK(norm_addr == c.addr, "no-doubled-host-page-offset");

		/* Bus direct & strict resolved span path */
		c.target->reads = c.sibling->reads = 0;
		const uint64_t bus_val = MMIOBusRead(norm_addr, c.size);
		if (mut_dup_callback)
			(void)MMIOBusRead(norm_addr, c.size);
		const uint64_t want = expected_read(*c.target, c.addr, c.size);
		CHECK(c.target->reads == 1u && c.sibling->reads == 0u, "bus-read-single-callback");
		CHECK(c.target->last_read_addr == c.addr && c.target->last_read_size == c.size,
		      "bus-read-exact-addr-size");
		CHECK(bus_val == want, "bus-read-exact-value");

		MMIOResolvedSpan span;
		CHECK(MMIOBusResolveSpan(norm_addr, c.size, &span), "resolve-span");
		c.target->reads = c.sibling->reads = 0;
		uint64_t strict_val = 0;
		CHECK(MMIOBusReadResolvedStrict(&span, &strict_val), "strict-read");
		CHECK(c.target->reads == 1u && c.sibling->reads == 0u && strict_val == want,
		      "strict-read-exact");

		c.target->writes = c.sibling->writes = 0;
		CHECK(MMIOBusWriteResolvedStrict(&span, c.write_val), "strict-write");
		CHECK(c.target->writes == 1u && c.sibling->writes == 0u &&
		      c.target->last_write_addr == c.addr && c.target->last_write_size == c.size &&
		      c.target->last_write_val == c.write_val, "strict-write-exact");

		const unsigned log2 = (c.size == 1u) ? 0u : (c.size == 2u ? 1u : 2u);
		const uint64_t want_raw = A64SwapForWidth(want, log2);
		const uint64_t portable_swapped = mut_wrong_endian ? want : want_raw;
		CHECK(A64SwapForWidth(portable_swapped, log2) == want, "portable-byte-order");

#if defined(_STRUCT_ARM_THREAD_STATE64)
		/* Cold Mach-fault JIT dispatch path: check exact address, raw BE byte order,
		 * and exact single callback count on both sides of each 4 KiB boundary. */
		const uint32_t ld_op = (c.size == 1u) ? 0x38604800u
		                     : (c.size == 2u) ? 0x78604800u : 0xB8604800u;
		const uint32_t st_op = (c.size == 1u) ? 0x38204800u
		                     : (c.size == 2u) ? 0x78204800u : 0xB8204800u;
		static uint32_t insn_ld = 0, insn_st = 0;
		insn_ld = enc_a64_mem(ld_op, 1, 19, 0);
		insn_st = enc_a64_mem(st_op, 1, 19, 0);

		arm_thread_state64_t ts = {};
		arm_thread_state64_set_pc_fptr(ts, &insn_ld);
		c.target->reads = c.sibling->reads = 0;
		CHECK(MMIOMachFaultDispatch(norm_addr, &ts), "machfault-load");
		if (mut_dup_callback)
			(void)MMIOMachFaultDispatch(norm_addr, &ts);
		const uint64_t got_reg  = mut_wrong_endian ? want : ts.__x[1];
		CHECK(c.target->reads == 1u && c.sibling->reads == 0u, "machfault-load-single-cb");
		CHECK(c.target->last_read_addr == c.addr && c.target->last_read_size == c.size,
		      "machfault-load-exact-addr");
		CHECK(got_reg == want_raw, "machfault-load-byte-order");
		CHECK((uintptr_t)arm_thread_state64_get_pc(ts) == (uintptr_t)&insn_ld + 4u,
		      "machfault-load-pc-advance");

		memset(&ts, 0, sizeof ts);
		arm_thread_state64_set_pc_fptr(ts, &insn_st);
		ts.__x[1] = mut_wrong_endian ? c.write_val : A64SwapForWidth(c.write_val, log2);
		c.target->writes = c.sibling->writes = 0;
		CHECK(MMIOMachFaultDispatch(norm_addr, &ts), "machfault-store");
		if (mut_dup_callback)
			(void)MMIOMachFaultDispatch(norm_addr, &ts);
		CHECK(c.target->writes == 1u && c.sibling->writes == 0u, "machfault-store-single-cb");
		CHECK(c.target->last_write_addr == c.addr && c.target->last_write_size == c.size &&
		      c.target->last_write_val == c.write_val, "machfault-store-exact-byte-order");
		CHECK((uintptr_t)arm_thread_state64_get_pc(ts) == (uintptr_t)&insn_st + 4u,
		      "machfault-store-pc-advance");
#endif
	}

	/* Cross-device 4 KiB boundary straddle (0xF3010FFE, width 4) must be refused
	 * with zero callbacks to either sibling device. */
	st_p0.reads = st_p1.reads = st_p0.writes = st_p1.writes = 0;
	MMIOResolvedSpan straddle_span;
	CHECK(MMIOBusClassifySpan(P0_BASE + 0x0ffeu, 4u, &straddle_span) == MMIO_SPAN_INVALID,
	      "cross-device-straddle-refused");
	CHECK(!MMIOBusResolveSpan(P0_BASE + 0x0ffeu, 4u, &straddle_span),
	      "cross-device-resolve-refused");
	CHECK(st_p0.reads == 0u && st_p1.reads == 0u && st_p0.writes == 0u && st_p1.writes == 0u,
	      "cross-device-straddle-zero-callbacks");

	munmap(host_win, host_pg);
	MMIOBusReset();

#if defined(__APPLE__) && defined(__MACH__) && defined(__aarch64__) && defined(_STRUCT_ARM_THREAD_STATE64)
	fflush(stdout);
	fflush(stderr);
	const pid_t child = fork();
	CHECK(child >= 0, "mach-live-fork");
	if (child == 0) {
		const int rc = run_live_mach_prot_none_child(
			mut_mach_double_offset, mut_mach_wrong_endian, mut_mach_dup_callback);
		fflush(stdout);
		fflush(stderr);
		_exit(rc);
	}
	int status = 0;
	CHECK(waitpid(child, &status, 0) == child, "mach-live-waitpid");
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0, "mach-live-prot-none-child-pass");
#else
	(void)mut_mach_double_offset;
	(void)mut_mach_wrong_endian;
	(void)mut_mach_dup_callback;
	printf("LIVE-MACH-PROT-NONE: SKIP (requires macOS arm64)\n");
#endif

	/* Default (non-mutant) invocation also self-checks every negative-control
	 * mutant in a clean subprocess so `make test` and `make check-portable`
	 * continuously prove doubled offsets, wrong byte order, and duplicate
	 * callbacks fail loudly on both portable and live Mach PROT_NONE paths. */
	if (argc == 1) {
		if (verify_mutant_killed(argv[0], "--mutant=double-offset",
		                         "FAIL: no-doubled-host-page-offset") != 0 ||
		    verify_mutant_killed(argv[0], "--mutant=wrong-endian",
		                         "FAIL: portable-byte-order") != 0 ||
		    verify_mutant_killed(argv[0], "--mutant=dup-callback",
		                         "FAIL: bus-read-single-callback") != 0)
			return 1;
#if defined(__APPLE__) && defined(__MACH__) && defined(__aarch64__) && defined(_STRUCT_ARM_THREAD_STATE64)
		if (verify_mutant_killed(argv[0], "--mutant=mach-double-offset",
		                         "FAIL: mach-live-load-exact-addr") != 0 ||
		    verify_mutant_killed(argv[0], "--mutant=mach-wrong-endian",
		                         "FAIL: mach-live-load-byte-order") != 0 ||
		    verify_mutant_killed(argv[0], "--mutant=mach-dup-callback",
		                         "FAIL: mach-live-load-single-cb") != 0)
			return 1;
		printf("MUTANT-CONTROLS: PASS (3 portable + 3 live-mach killed)\n");
#else
		printf("MUTANT-CONTROLS: PASS (3 portable killed; live-mach skipped on non-Darwin-arm64)\n");
#endif
	}

	printf("RESULT: ALL PASS (%d checks, host_page=0x%zx)\n", n_pass, host_pg);
	return 0;
}
