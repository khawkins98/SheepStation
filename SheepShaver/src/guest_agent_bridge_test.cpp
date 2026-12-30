/*
 * guest_agent_bridge_test.cpp — Offline C++ unit tests for #159 C2 Guest Agent bridge.
 *
 * Exercises arming, 32-hex nonce chunking, strict VM-aware buffer bounds (positive
 * and negative controls with canary bytes), allowlist/refusal rules, pre-queue rate
 * limits, depth-1 concurrency, all 5 verbs, MacRoman->UTF-8 window names, and
 * Restart / Hibernate / snapshot-restore session fences.
 */
#include "guest_agent_bridge.h"
#include "vm_guest_buffer.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr uint32_t kRamBase = 0x00000000u;
constexpr uint32_t kRamSize = 0x01000000u; /* 16 MiB */
constexpr uint32_t kRomBase = 0x50000000u;
constexpr uint32_t kRomSize = 0x00400000u;
constexpr uint32_t kSheepMemBase = 0x50500000u;
constexpr uint32_t kSheepMemSize = 0x00100000u;
constexpr uint32_t kKd1Base = 0x68ffe000u;
constexpr uint32_t kKd2Base = 0x5fffe000u;
constexpr uint32_t kKdSize = 0x00002000u;
constexpr uint32_t kMmioBase = 0x80000000u;
constexpr uint32_t kMmioSize = 0x00010000u;

const char *kNonceA = "0123456789abcdef0123456789abcdef";
const char *kNonceB = "fedcba9876543210fedcba9876543210";

struct MockGuestMem {
	uint8_t ram[0x10000]; /* 64 KiB backing for logical pages [0..0x10000) and mapped high-VA */
	bool paged_vm = false;
	bool high_va_mapped = false;
	bool high_va_writable = true;
	uint32_t high_va_addr = 0x20000000u;
	uint32_t high_va_ram_off = 0x8000u;
	int resolve_calls = 0;
};

bool mock_is_mmio(uint32_t addr, uint32_t len, void *) {
	const uint64_t a0 = addr;
	const uint64_t a1 = a0 + len;
	return a0 < (uint64_t)kMmioBase + kMmioSize && a1 > kMmioBase;
}

bool mock_is_logical_mapped(uint32_t addr, uint32_t len, void *opaque) {
	MockGuestMem *m = static_cast<MockGuestMem *>(opaque);
	if (addr >= 0x100u && (uint64_t)addr + len <= 0x10000ULL)
		return true;
	if (m->high_va_mapped &&
	    addr >= m->high_va_addr &&
	    (uint64_t)addr + len <= static_cast<uint64_t>(m->high_va_addr) + 0x1000ULL) {
		return true;
	}
	return false;
}

uint8_t *mock_resolve_span(uint32_t addr, uint32_t len, int access, void *opaque) {
	MockGuestMem *m = static_cast<MockGuestMem *>(opaque);
	++m->resolve_calls;
	if (addr >= 0x100u && (uint64_t)addr + len <= 0x10000ULL) {
		return m->ram + addr;
	}
	if (m->paged_vm && m->high_va_mapped &&
	    addr >= m->high_va_addr &&
	    (uint64_t)addr + len <= static_cast<uint64_t>(m->high_va_addr) + 0x1000ULL) {
		if ((access == VMGB_ACCESS_WRITE || access == VMGB_ACCESS_READWRITE) &&
		    !m->high_va_writable) {
			return nullptr;
		}
		return m->ram + m->high_va_ram_off + (addr - m->high_va_addr);
	}
	return nullptr;
}

GuestAgentMemOps make_ops(MockGuestMem *m) {
	GuestAgentMemOps ops{};
	ops.ram_base = kRamBase;
	ops.ram_size = kRamSize;
	ops.rom_base = kRomBase;
	ops.rom_area_size = kRomSize;
	ops.sheepmem_base = kSheepMemBase;
	ops.sheepmem_size = kSheepMemSize;
	ops.kernel_data_base = kKd1Base;
	ops.kernel_data2_base = kKd2Base;
	ops.kernel_area_size = kKdSize;
	ops.paged_vm_active = m->paged_vm;
	ops.is_mmio = mock_is_mmio;
	ops.is_logical_mapped = mock_is_logical_mapped;
	ops.resolve_span = mock_resolve_span;
	ops.opaque = m;
	return ops;
}

struct FakeClock {
	int64_t now_ms = 10000;
};

int64_t fake_now_ms(void *opaque) {
	return static_cast<FakeClock *>(opaque)->now_ms;
}

uint16_t be16(const uint8_t *p) {
	return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint32_t be32(const uint8_t *p) {
	return (static_cast<uint32_t>(p[0]) << 24) |
	       (static_cast<uint32_t>(p[1]) << 16) |
	       (static_cast<uint32_t>(p[2]) << 8) |
	       static_cast<uint32_t>(p[3]);
}

void write_be16_raw(uint8_t *p, uint16_t v) {
	p[0] = static_cast<uint8_t>(v >> 8);
	p[1] = static_cast<uint8_t>(v & 0xffu);
}

void write_be32_raw(uint8_t *p, uint32_t v) {
	p[0] = static_cast<uint8_t>(v >> 24);
	p[1] = static_cast<uint8_t>((v >> 16) & 0xffu);
	p[2] = static_cast<uint8_t>((v >> 8) & 0xffu);
	p[3] = static_cast<uint8_t>(v & 0xffu);
}

void test_unarmed_and_nonce_queries() {
	const auto busy = ns_guest_agent_rpc_busy(R"({"nonce":"r1","verb":"list_finder_windows"})");
	assert(busy.find(R"("nonce":"r1")") != std::string::npos);
	assert(busy.find(R"("outcome":"agent-busy")") != std::string::npos);
	assert(ns_guest_agent_rpc_busy(R"({"nonce":"bad!","verb":"list_finder_windows"})")
	           .find(R"("nonce":"")") != std::string::npos);
	ns_guest_agent_test_reset_all();
	MockGuestMem mem;
	const GuestAgentMemOps ops = make_ops(&mem);
	FakeClock clk;
	uint32_t regs[4] = {9, 9, 9, 9};

	/* Non-agent prefix is not consumed. */
	assert(ns_guest_agent_dispatch_0xfe67("[SHEEPSTATION-SETTINGS]status", 29,
	                                      0, 0, 0, 0, clk.now_ms, &ops, regs) == 0);

	/* Unarmed: nonce query returns 0s, poll returns UNARMED, RPC returns refused. */
	assert(ns_guest_agent_dispatch_0xfe67("[SHEEPSTATION-AGENT]nonce part=0", 32,
	                                      0, 0, 0, 0, clk.now_ms, &ops, regs) == 1);
	assert(regs[0] == 0 && regs[1] == 0 && regs[2] == 0 && regs[3] == 0);

	std::string poll_cmd = std::string("[SHEEPSTATION-AGENT]poll nonce=") + kNonceA;
	assert(ns_guest_agent_dispatch_0xfe67(poll_cmd.c_str(), poll_cmd.size(),
	                                      NS_GA_PROTO_MAGIC, 0x2000u, 2048u, 0u,
	                                      clk.now_ms, &ops, regs) == 1);
	assert(regs[0] == NS_GA_RESULT_UNARMED);
	assert(mem.resolve_calls == 0);

	std::string rpc_res = ns_guest_agent_rpc_request(
		"{\"nonce\":\"r1\",\"verb\":\"list_finder_windows\"}",
		nullptr, nullptr, fake_now_ms, &clk);
	assert(rpc_res.find("\"ok\":false") != std::string::npos);
	assert(rpc_res.find("\"trust\":\"guest-cooperative\"") != std::string::npos);
	assert(rpc_res.find("\"outcome\":\"refused\"") != std::string::npos);
	assert(rpc_res.find("agent-unarmed") != std::string::npos);

	/* Arm with valid 32-hex nonce; verify part=0,1,2 chunking and bad part rejection. */
	ns_guest_agent_configure(true, kNonceA);
	assert(ns_guest_agent_is_armed());
	assert(ns_guest_agent_dispatch_0xfe67("[SHEEPSTATION-AGENT]nonce part=0", 32,
	                                      0, 0, 0, 0, clk.now_ms, &ops, regs) == 1);
	assert(regs[0] == (NS_GA_NONCE_MAGIC | (0u << 8) | 12u));
	assert(regs[1] == 0x30313233u); /* "0123" */
	assert(regs[2] == 0x34353637u); /* "4567" */
	assert(regs[3] == 0x38396162u); /* "89ab" */

	assert(ns_guest_agent_dispatch_0xfe67("[SHEEPSTATION-AGENT]nonce part=1", 32,
	                                      0, 0, 0, 0, clk.now_ms, &ops, regs) == 1);
	assert(regs[0] == (NS_GA_NONCE_MAGIC | (1u << 8) | 12u));
	assert(regs[1] == 0x63646566u); /* "cdef" */
	assert(regs[2] == 0x30313233u); /* "0123" */
	assert(regs[3] == 0x34353637u); /* "4567" */

	assert(ns_guest_agent_dispatch_0xfe67("[SHEEPSTATION-AGENT]nonce part=2", 32,
	                                      0, 0, 0, 0, clk.now_ms, &ops, regs) == 1);
	assert(regs[0] == (NS_GA_NONCE_MAGIC | (2u << 8) | 8u));
	assert(regs[1] == 0x38396162u); /* "89ab" */
	assert(regs[2] == 0x63646566u); /* "cdef" */
	assert(regs[3] == 0u);

	assert(ns_guest_agent_dispatch_0xfe67("[SHEEPSTATION-AGENT]nonce part=3", 32,
	                                      0, 0, 0, 0, clk.now_ms, &ops, regs) == 1);
	assert(regs[0] == NS_GA_RESULT_REJECTED);

	/* Bad nonce / malformed nonce refused without touching RAM. */
	std::string bad_poll = std::string("[SHEEPSTATION-AGENT]poll nonce=") + kNonceB;
	assert(ns_guest_agent_dispatch_0xfe67(bad_poll.c_str(), bad_poll.size(),
	                                      NS_GA_PROTO_MAGIC, 0x2000u, 2048u, 0u,
	                                      clk.now_ms, &ops, regs) == 1);
	assert(regs[0] == NS_GA_RESULT_BAD_NONCE);
	assert(!ns_guest_agent_is_present());

	/* Wrong D0 magic rejected. */
	assert(ns_guest_agent_dispatch_0xfe67(poll_cmd.c_str(), poll_cmd.size(),
	                                      0x12345678u, 0x2000u, 2048u, 0u,
	                                      clk.now_ms, &ops, regs) == 1);
	assert(regs[0] == NS_GA_RESULT_REJECTED);
	assert(mem.resolve_calls == 0);
}

void test_buffer_bounds_and_vm_safety() {
	ns_guest_agent_test_reset_all();
	ns_guest_agent_configure(true, kNonceA);
	MockGuestMem mem;
	memset(mem.ram, 0xaa, sizeof(mem.ram));
	GuestAgentMemOps ops = make_ops(&mem);
	FakeClock clk;
	uint32_t regs[4] = {};

	const std::string poll_cmd = std::string("[SHEEPSTATION-AGENT]poll nonce=") + kNonceA;

	struct BadBuf { uint32_t ptr; uint32_t len; };
	const BadBuf bad_bufs[] = {
		{0x00000000u, 2048u},     /* NULL */
		{0x00000080u, 64u},       /* < 0x100 lowmem */
		{0x00002001u, 64u},       /* unaligned odd ptr */
		{0x00002000u, 63u},       /* < NS_GA_BUF_MIN_LEN */
		{0x00002000u, 2049u},     /* > NS_GA_BUF_MAX_LEN */
		{0x00002f00u, 512u},      /* crosses 4 KiB page boundary */
		{0xffffff00u, 512u},      /* 32-bit wrap */
		{kRamSize, 64u},          /* past RAM under VM-off */
		{kRomBase + 0x100u, 64u}, /* ROM overlap */
		{kSheepMemBase, 64u},     /* SheepMem overlap */
		{kKd1Base, 64u},          /* KernelData overlap */
		{kKd2Base, 64u},          /* KernelData2 overlap */
		{kMmioBase, 64u},         /* MMIO overlap */
	};
	for (const BadBuf &b : bad_bufs) {
		clk.now_ms += 20;
		assert(ns_guest_agent_dispatch_0xfe67(poll_cmd.c_str(), poll_cmd.size(),
		                                      NS_GA_PROTO_MAGIC, b.ptr, b.len, 0u,
		                                      clk.now_ms, &ops, regs) == 1);
		assert(regs[0] == NS_GA_RESULT_INVALID_BUF);
		assert(!ns_guest_agent_is_present());
	}
	assert(mem.resolve_calls == 0);

	/* VM-on: unmapped high-VA refused without writing RAM; mapped writable high-VA succeeds. */
	mem.paged_vm = true;
	mem.high_va_mapped = false;
	ops = make_ops(&mem);
	clk.now_ms += 20;
	assert(ns_guest_agent_dispatch_0xfe67(poll_cmd.c_str(), poll_cmd.size(),
	                                      NS_GA_PROTO_MAGIC, mem.high_va_addr, 2048u, 0u,
	                                      clk.now_ms, &ops, regs) == 1);
	assert(regs[0] == NS_GA_RESULT_INVALID_BUF);

	/* Mapped but read-only page under VM-on is refused for WRITE poll. */
	mem.high_va_mapped = true;
	mem.high_va_writable = false;
	ops = make_ops(&mem);
	clk.now_ms += 20;
	assert(ns_guest_agent_dispatch_0xfe67(poll_cmd.c_str(), poll_cmd.size(),
	                                      NS_GA_PROTO_MAGIC, mem.high_va_addr, 2048u, 0u,
	                                      clk.now_ms, &ops, regs) == 1);
	assert(regs[0] == NS_GA_RESULT_INVALID_BUF);

	/* Mapped writable high-VA succeeds and leaves outer canaries untouched. */
	mem.high_va_writable = true;
	ops = make_ops(&mem);
	clk.now_ms += 20;
	assert(ns_guest_agent_dispatch_0xfe67(poll_cmd.c_str(), poll_cmd.size(),
	                                      NS_GA_PROTO_MAGIC, mem.high_va_addr, 2048u, 0u,
	                                      clk.now_ms, &ops, regs) == 1);
	assert(regs[0] == NS_GA_RESULT_IDLE);
	assert(ns_guest_agent_is_present());
	for (size_t i = 0; i < sizeof(mem.ram); ++i)
		assert(mem.ram[i] == 0xaa);
}

void test_refusals_rate_limits_and_busy() {
	ns_guest_agent_test_reset_all();
	ns_guest_agent_configure(true, kNonceA);
	MockGuestMem mem;
	memset(mem.ram, 0xaa, sizeof(mem.ram));
	const GuestAgentMemOps ops = make_ops(&mem);
	FakeClock clk;
	uint32_t regs[4] = {};

	const std::string poll_cmd = std::string("[SHEEPSTATION-AGENT]poll nonce=") + kNonceA;

	/* Before any poll: agent-absent. */
	std::string absent_res = ns_guest_agent_rpc_request(
		"{\"nonce\":\"a1\",\"verb\":\"list_finder_windows\"}",
		nullptr, nullptr, fake_now_ms, &clk);
	assert(absent_res.find("\"outcome\":\"agent-absent\"") != std::string::npos);

	/* First valid poll at now_ms=10000; immediate second poll (< 10ms) rate-limited. */
	assert(ns_guest_agent_dispatch_0xfe67(poll_cmd.c_str(), poll_cmd.size(),
	                                      NS_GA_PROTO_MAGIC, 0x2000u, 2048u, 0u,
	                                      clk.now_ms, &ops, regs) == 1);
	assert(regs[0] == NS_GA_RESULT_IDLE);

	clk.now_ms += 5;
	assert(ns_guest_agent_dispatch_0xfe67(poll_cmd.c_str(), poll_cmd.size(),
	                                      NS_GA_PROTO_MAGIC, 0x2000u, 2048u, 0u,
	                                      clk.now_ms, &ops, regs) == 1);
	assert(regs[0] == NS_GA_RESULT_RATE_LIMITED);

	/* Heartbeat stale after > 5000ms. */
	clk.now_ms += 6000;
	std::string stale_hb = ns_guest_agent_rpc_request(
		"{\"nonce\":\"a2\",\"verb\":\"list_finder_windows\"}",
		nullptr, nullptr, fake_now_ms, &clk);
	assert(stale_hb.find("\"outcome\":\"agent-absent\"") != std::string::npos);

	/* Refresh poll; exhaust 4-token RPC bucket then check rate limit refill. */
	clk.now_ms += 20;
	assert(ns_guest_agent_dispatch_0xfe67(poll_cmd.c_str(), poll_cmd.size(),
	                                      NS_GA_PROTO_MAGIC, 0x2000u, 2048u, 0u,
	                                      clk.now_ms, &ops, regs) == 1);
	assert(regs[0] == NS_GA_RESULT_IDLE);

	const char *refused_cases[] = {
		"not json",
		"{\"verb\":\"do_script\",\"args\":{}}",
		"{\"verb\":\"open\",\"args\":{\"kind\":\"app\",\"name\":\"/Applications/X\"}}",
		"{\"verb\":\"open\",\"args\":{\"kind\":\"doc\",\"hfs_path\":\"/tmp/x\"}}",
		"{\"verb\":\"open\",\"args\":{\"kind\":\"doc\",\"hfs_path\":\"NoColon\"}}",
		"{\"verb\":\"quit\",\"args\":{\"creator\":\"MACS\"}}",
		"{\"verb\":\"quit\",\"args\":{\"name\":\"Finder\"}}",
		"{\"verb\":\"quit\",\"args\":{\"name\":\"finder\"}}",
		"{\"verb\":\"quit\",\"args\":{\"creator\":\"NSGA\"}}",
		"{\"verb\":\"quit\",\"args\":{\"name\":\"SheepStation Agent\"}}",
		"{\"verb\":\"quit\",\"args\":{\"name\":\"System\"}}",
		"{\"verb\":\"activate\",\"args\":{\"name\":\"SimpleText\",\"extra\":1}}",
		"{\"verb\":\"list_finder_windows\",\"extra\":1}",
	};
	for (size_t i = 0; i < sizeof(refused_cases) / sizeof(refused_cases[0]); ++i) {
		clk.now_ms += 600; /* keep rate tokens available and heartbeat fresh */
		assert(ns_guest_agent_dispatch_0xfe67(poll_cmd.c_str(), poll_cmd.size(),
		                                      NS_GA_PROTO_MAGIC, 0x2000u, 2048u, 0u,
		                                      clk.now_ms, &ops, regs) == 1);
		std::string r = ns_guest_agent_rpc_request(
			refused_cases[i], nullptr, nullptr, fake_now_ms, &clk);
		assert(r.find("\"outcome\":\"refused\"") != std::string::npos);
	}

	/* Exhaust 4-burst RPC bucket without advancing clock -> 5th returns refused rate-limited. */
	for (int i = 0; i < NS_GA_RPC_BUCKET_CAP; ++i) {
		std::string r = ns_guest_agent_rpc_request(
			"{\"verb\":\"quit\",\"args\":{\"name\":\"Finder\"}}",
			nullptr, nullptr, fake_now_ms, &clk);
		assert(r.find("\"outcome\":\"refused\"") != std::string::npos);
	}
	std::string rl = ns_guest_agent_rpc_request(
		"{\"verb\":\"list_finder_windows\"}", nullptr, nullptr, fake_now_ms, &clk);
	assert(rl.find("\"outcome\":\"refused\"") != std::string::npos);
	assert(rl.find("rate-limited") != std::string::npos);

	/* Advance 500ms -> 1 token refills; check depth-1 agent-busy concurrency. */
	clk.now_ms += 500;
	std::string busy_reply;
	std::string first_reply;
	std::thread t1([&] {
		first_reply = ns_guest_agent_rpc_request(
			"{\"nonce\":\"b1\",\"verb\":\"activate\",\"args\":{\"creator\":\"MACS\"},\"timeout_ms\":1500}",
			nullptr, nullptr, fake_now_ms, &clk);
	});
	/* Poll until Pending request is observed. */
	for (int tries = 0; tries < 200; ++tries) {
		clk.now_ms += 20;
		assert(ns_guest_agent_dispatch_0xfe67(poll_cmd.c_str(), poll_cmd.size(),
		                                      NS_GA_PROTO_MAGIC, 0x2000u, 2048u, 0u,
		                                      clk.now_ms, &ops, regs) == 1);
		if (regs[0] == NS_GA_RESULT_OK)
			break;
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
	}
	assert(regs[0] == NS_GA_RESULT_OK);
	clk.now_ms += 500;
	busy_reply = ns_guest_agent_rpc_request(
		"{\"nonce\":\"b2\",\"verb\":\"list_finder_windows\"}",
		nullptr, nullptr, fake_now_ms, &clk);
	assert(busy_reply.find("\"outcome\":\"agent-busy\"") != std::string::npos);

	/* Complete first request. */
	char reply_cmd[128];
	snprintf(reply_cmd, sizeof(reply_cmd),
	         "[SHEEPSTATION-AGENT]reply seq=%u status=ok oserr=0 nonce=%s",
	         (unsigned)regs[1], kNonceA);
	uint32_t rep_regs[4] = {};
	assert(ns_guest_agent_dispatch_0xfe67(reply_cmd, strlen(reply_cmd),
	                                      NS_GA_PROTO_MAGIC, 0u, 0u, regs[1],
	                                      clk.now_ms, &ops, rep_regs) == 1);
	assert(rep_regs[0] == NS_GA_RESULT_OK);
	t1.join();
	assert(first_reply.find("\"ok\":true") != std::string::npos);
	assert(first_reply.find("\"outcome\":\"ok\"") != std::string::npos);
}

void test_verbs_roundtrip_canaries_and_errors() {
	ns_guest_agent_test_reset_all();
	ns_guest_agent_configure(true, kNonceA);
	MockGuestMem mem;
	memset(mem.ram, 0x55, sizeof(mem.ram));
	const GuestAgentMemOps ops = make_ops(&mem);
	FakeClock clk;
	uint32_t regs[4] = {};
	const std::string poll_cmd = std::string("[SHEEPSTATION-AGENT]poll nonce=") + kNonceA;

	/* Initial heartbeat. */
	assert(ns_guest_agent_dispatch_0xfe67(poll_cmd.c_str(), poll_cmd.size(),
	                                      NS_GA_PROTO_MAGIC, 0x2000u, 2048u, 0u,
	                                      clk.now_ms, &ops, regs) == 1);

	/* 1. open doc with MacRoman roundtrip + strict canary check on [0x1ffc..0x2803]. */
	clk.now_ms += 1000;
	std::string open_res;
	std::thread t_open([&] {
		open_res = ns_guest_agent_rpc_request(
			"{\"nonce\":\"v1\",\"verb\":\"open\",\"args\":{\"kind\":\"doc\","
			"\"hfs_path\":\"Macintosh HD:Desktop Folder:Notes\",\"app_creator\":\"ttxt\"}}",
			nullptr, nullptr, fake_now_ms, &clk);
	});
	for (int tries = 0; tries < 200; ++tries) {
		clk.now_ms += 20;
		ns_guest_agent_dispatch_0xfe67(poll_cmd.c_str(), poll_cmd.size(),
		                               NS_GA_PROTO_MAGIC, 0x2000u, 2048u, 0u,
		                               clk.now_ms, &ops, regs);
		if (regs[0] == NS_GA_RESULT_OK)
			break;
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
	}
	assert(regs[0] == NS_GA_RESULT_OK);
	const uint32_t seq1 = regs[1];
	const uint32_t plen1 = regs[2];
	assert(plen1 > NS_GA_REQ_HEADER_LEN && plen1 < 2048u);
	assert(regs[3] == ((NS_GA_VERB_OPEN << 16) | NS_GA_OPEN_DOC));
	assert(be32(mem.ram + 0x2000u) == NS_GA_REQ_PACKET_MAGIC);
	assert(be16(mem.ram + 0x2004u) == NS_GA_PACKET_VERSION);
	assert(be16(mem.ram + 0x2006u) == NS_GA_VERB_OPEN);
	assert(be32(mem.ram + 0x2008u) == seq1);
	assert(be16(mem.ram + 0x200cu) == NS_GA_OPEN_DOC);
	/* Canary before, tail past plen1, and canary after must stay 0x55. */
	for (uint32_t off = 0x1f00u; off < 0x2000u; ++off)
		assert(mem.ram[off] == 0x55);
	for (uint32_t off = 0x2000u + plen1; off < 0x2900u; ++off)
		assert(mem.ram[off] == 0x55);

	/* Non-zero D1/D2 on a no-payload reply is refused. */
	char bad_rep[128];
	snprintf(bad_rep, sizeof(bad_rep),
	         "[SHEEPSTATION-AGENT]reply seq=%u status=ok oserr=0 nonce=%s",
	         (unsigned)seq1, kNonceA);
	uint32_t rep_regs[4] = {};
	assert(ns_guest_agent_dispatch_0xfe67(bad_rep, strlen(bad_rep),
	                                      NS_GA_PROTO_MAGIC, 0x2000u, 16u, seq1,
	                                      clk.now_ms, &ops, rep_regs) == 1);
	assert(rep_regs[0] == NS_GA_RESULT_INVALID_BUF);

	assert(ns_guest_agent_dispatch_0xfe67(bad_rep, strlen(bad_rep),
	                                      NS_GA_PROTO_MAGIC, 0u, 0u, seq1,
	                                      clk.now_ms, &ops, rep_regs) == 1);
	assert(rep_regs[0] == NS_GA_RESULT_OK);
	t_open.join();
	assert(open_res.find("\"ok\":true") != std::string::npos);

	/* Duplicate/stale reply seq rejected. */
	assert(ns_guest_agent_dispatch_0xfe67(bad_rep, strlen(bad_rep),
	                                      NS_GA_PROTO_MAGIC, 0u, 0u, seq1,
	                                      clk.now_ms, &ops, rep_regs) == 1);
	assert(rep_regs[0] == NS_GA_RESULT_REJECTED);

	/* 2. quit with dirty-doc modal timeout (-1712) surfaces guest-error(-1712). */
	clk.now_ms += 1000;
	std::string quit_res;
	std::thread t_quit([&] {
		quit_res = ns_guest_agent_rpc_request(
			"{\"nonce\":\"q1\",\"verb\":\"quit\",\"args\":{\"name\":\"SimpleText\"}}",
			nullptr, nullptr, fake_now_ms, &clk);
	});
	for (int tries = 0; tries < 200; ++tries) {
		clk.now_ms += 20;
		ns_guest_agent_dispatch_0xfe67(poll_cmd.c_str(), poll_cmd.size(),
		                               NS_GA_PROTO_MAGIC, 0x2000u, 2048u, 0u,
		                               clk.now_ms, &ops, regs);
		if (regs[0] == NS_GA_RESULT_OK)
			break;
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
	}
	assert(regs[0] == NS_GA_RESULT_OK);
	char err_rep[128];
	snprintf(err_rep, sizeof(err_rep),
	         "[SHEEPSTATION-AGENT]reply seq=%u status=err oserr=-1712 nonce=%s",
	         (unsigned)regs[1], kNonceA);
	assert(ns_guest_agent_dispatch_0xfe67(err_rep, strlen(err_rep),
	                                      NS_GA_PROTO_MAGIC, 0u, 0u, regs[1],
	                                      clk.now_ms, &ops, rep_regs) == 1);
	assert(rep_regs[0] == NS_GA_RESULT_OK);
	t_quit.join();
	assert(quit_res.find("\"ok\":false") != std::string::npos);
	assert(quit_res.find("\"outcome\":\"guest-error\"") != std::string::npos);
	assert(quit_res.find("\"os_err\":-1712") != std::string::npos);

	/* 3. list_finder_windows reply packet with MacRoman (0x8e = e-acute) -> UTF-8. */
	clk.now_ms += 1000;
	std::string list_res;
	std::thread t_list([&] {
		list_res = ns_guest_agent_rpc_request(
			"{\"nonce\":\"l1\",\"verb\":\"list Finder windows\"}",
			nullptr, nullptr, fake_now_ms, &clk);
	});
	for (int tries = 0; tries < 200; ++tries) {
		clk.now_ms += 20;
		ns_guest_agent_dispatch_0xfe67(poll_cmd.c_str(), poll_cmd.size(),
		                               NS_GA_PROTO_MAGIC, 0x2000u, 2048u, 0u,
		                               clk.now_ms, &ops, regs);
		if (regs[0] == NS_GA_RESULT_OK)
			break;
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
	}
	assert(regs[0] == NS_GA_RESULT_OK);

	/* Build 'GARP' reply at guest 0x3000 with 1 window: "Caf\x8e" */
	uint8_t *rp = mem.ram + 0x3000u;
	write_be32_raw(rp + 0, NS_GA_REPLY_PACKET_MAGIC);
	write_be16_raw(rp + 4, NS_GA_PACKET_VERSION);
	rp[6] = 1u; /* count */
	rp[7] = 0u; /* truncated */
	write_be16_raw(rp + 8, 1u);   /* index = 1 */
	rp[10] = 1u;                  /* visible = true */
	write_be16_raw(rp + 11, 40);  /* top */
	write_be16_raw(rp + 13, 20);  /* left */
	write_be16_raw(rp + 15, 300); /* bottom */
	write_be16_raw(rp + 17, 500); /* right */
	rp[19] = 4u;                  /* name_len */
	rp[20] = 'C'; rp[21] = 'a'; rp[22] = 'f'; rp[23] = 0x8eu;

	char list_rep[128];
	snprintf(list_rep, sizeof(list_rep),
	         "[SHEEPSTATION-AGENT]reply seq=%u status=ok oserr=0 nonce=%s",
	         (unsigned)regs[1], kNonceA);
	assert(ns_guest_agent_dispatch_0xfe67(list_rep, strlen(list_rep),
	                                      NS_GA_PROTO_MAGIC, 0x3000u, 24u, regs[1],
	                                      clk.now_ms, &ops, rep_regs) == 1);
	assert(rep_regs[0] == NS_GA_RESULT_OK);
	t_list.join();
	assert(list_res.find("\"ok\":true") != std::string::npos);
	assert(list_res.find("\"count\":1") != std::string::npos);
	assert(list_res.find("Caf\xc3\xa9") != std::string::npos);
	/* A refused or malformed reply must never look like an empty selection. */
	auto selection = [&](uint32_t len, uint32_t expected) {
		clk.now_ms += 1000;
		// Service synchronously from the wake hook, after mailbox enqueue.
		auto service = [&] {
			ns_guest_agent_dispatch_0xfe67(poll_cmd.c_str(), poll_cmd.size(),
			                               NS_GA_PROTO_MAGIC, 0x2000u, 2048u,
			                               len ? (uint32_t)NS_GA_POLL_SELECTION : 0u,
			                               clk.now_ms, &ops, regs);
			if (!len) {
				assert(regs[0] == NS_GA_RESULT_IDLE);
				return;
			}
			assert(regs[0] == NS_GA_RESULT_OK && mem.ram[0x2007] == 5);
			snprintf(list_rep, sizeof(list_rep),
			         "[SHEEPSTATION-AGENT]reply seq=%u status=ok oserr=0 nonce=%s",
			         (unsigned)regs[1], kNonceA);
			ns_guest_agent_dispatch_0xfe67(list_rep, strlen(list_rep), NS_GA_PROTO_MAGIC,
			                               0x3000u, len, regs[1], clk.now_ms, &ops, rep_regs);
			assert(rep_regs[0] == expected);
		};
		return ns_guest_agent_rpc_request(
			R"({"nonce":"sel","verb":"get_finder_selection"})",
			[](void *ctx) { (*static_cast<decltype(service) *>(ctx))(); return true; },
			&service, fake_now_ms, &clk);
	};
	assert(selection(0, NS_GA_RESULT_IDLE).find("selection-unsupported") != std::string::npos);
	rp[6] = 0;
	assert(selection(8, NS_GA_RESULT_OK).find(R"("selection":[],"count":0,"truncated":false)") != std::string::npos);
	rp[6] = 1;
	write_be16_raw(rp + 8, 0xfffe);
	write_be32_raw(rp + 10, 1234);
	rp[14] = 4;
	memcpy(rp + 15, "Caf\x8e", 4);
	assert(selection(19, NS_GA_RESULT_OK).find(R"("vRefNum":-2,"parID":1234,"name":"Café")") != std::string::npos);
	rp[7] = 1;
	assert(selection(19, NS_GA_RESULT_OK).find(R"("truncated":true)") != std::string::npos);
	rp[7] = 2;
	assert(selection(19, NS_GA_RESULT_REJECTED).find(R"("ok":false)") != std::string::npos);
	rp[7] = 0;
	assert(selection(18, NS_GA_RESULT_REJECTED).find(R"("ok":false)") != std::string::npos);
}

void test_restart_hibernate_and_snapshot_restore() {
	ns_guest_agent_test_reset_all();
	ns_guest_agent_configure(true, kNonceA);
	MockGuestMem mem;
	const GuestAgentMemOps ops = make_ops(&mem);
	FakeClock clk;
	uint32_t regs[4] = {};
	const std::string poll_a = std::string("[SHEEPSTATION-AGENT]poll nonce=") + kNonceA;

	/* Heartbeat active */
	assert(ns_guest_agent_dispatch_0xfe67(poll_a.c_str(), poll_a.size(),
	                                      NS_GA_PROTO_MAGIC, 0x2000u, 2048u, 0u,
	                                      clk.now_ms, &ops, regs) == 1);

	/* 1. Restart / Hibernate resets pending request to stale-session. */
	std::string rst_res;
	std::thread t_rst([&] {
		rst_res = ns_guest_agent_rpc_request(
			"{\"nonce\":\"s1\",\"verb\":\"list_finder_windows\"}",
			nullptr, nullptr, fake_now_ms, &clk);
	});
	for (int tries = 0; tries < 200; ++tries) {
		clk.now_ms += 20;
		ns_guest_agent_dispatch_0xfe67(poll_a.c_str(), poll_a.size(),
		                               NS_GA_PROTO_MAGIC, 0x2000u, 2048u, 0u,
		                               clk.now_ms, &ops, regs);
		if (regs[0] == NS_GA_RESULT_OK)
			break;
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
	}
	assert(regs[0] == NS_GA_RESULT_OK);
	const uint32_t pre_reset_seq = regs[1];

	ns_guest_agent_reset_guest_session();
	t_rst.join();
	assert(rst_res.find("\"outcome\":\"stale-session\"") != std::string::npos);
	assert(!ns_guest_agent_is_present());

	/* Old reply after Restart is rejected. */
	char stale_rep[128];
	snprintf(stale_rep, sizeof(stale_rep),
	         "[SHEEPSTATION-AGENT]reply seq=%u status=ok oserr=0 nonce=%s",
	         (unsigned)pre_reset_seq, kNonceA);
	uint32_t rep_regs[4] = {};
	assert(ns_guest_agent_dispatch_0xfe67(stale_rep, strlen(stale_rep),
	                                      NS_GA_PROTO_MAGIC, 0u, 0u, pre_reset_seq,
	                                      clk.now_ms, &ops, rep_regs) == 1);
	assert(rep_regs[0] == NS_GA_RESULT_REJECTED);

	/* 2. Snapshot restore with new session nonce fences stale agent until resync. */
	ns_guest_agent_configure(true, kNonceB);
	ns_guest_agent_on_snapshot_restore();
	clk.now_ms += 20;
	assert(ns_guest_agent_dispatch_0xfe67(poll_a.c_str(), poll_a.size(),
	                                      NS_GA_PROTO_MAGIC, 0x2000u, 2048u, 0u,
	                                      clk.now_ms, &ops, regs) == 1);
	assert(regs[0] == NS_GA_RESULT_BAD_NONCE);

	/* Agent re-syncs nonce part=0..2 and polls with kNonceB. */
	assert(ns_guest_agent_dispatch_0xfe67("[SHEEPSTATION-AGENT]nonce part=0", 32,
	                                      0, 0, 0, 0, clk.now_ms, &ops, regs) == 1);
	assert(regs[1] == 0x66656463u); /* "fedc" */
	const std::string poll_b = std::string("[SHEEPSTATION-AGENT]poll nonce=") + kNonceB;
	clk.now_ms += 20;
	assert(ns_guest_agent_dispatch_0xfe67(poll_b.c_str(), poll_b.size(),
	                                      NS_GA_PROTO_MAGIC, 0x2000u, 2048u, 0u,
	                                      clk.now_ms, &ops, regs) == 1);
	assert(regs[0] == NS_GA_RESULT_IDLE);
	assert(ns_guest_agent_is_present());
}

void test_reply_refreshes_heartbeat_after_long_verb() {
	ns_guest_agent_test_reset_all();
	ns_guest_agent_configure(true, kNonceA);
	MockGuestMem mem;
	const GuestAgentMemOps ops = make_ops(&mem);
	FakeClock clk;
	uint32_t regs[4] = {};
	const std::string poll_a = std::string("[SHEEPSTATION-AGENT]poll nonce=") + kNonceA;

	assert(ns_guest_agent_dispatch_0xfe67(poll_a.c_str(), poll_a.size(),
	                                      NS_GA_PROTO_MAGIC, 0x2000u, 2048u, 0u,
	                                      clk.now_ms, &ops, regs) == 1);
	std::string res1;
	std::thread t1([&] {
		res1 = ns_guest_agent_rpc_request(
			"{\"nonce\":\"hb1\",\"verb\":\"quit\",\"timeout_ms\":10000,"
			"\"args\":{\"creator\":\"ToyS\"}}",
			nullptr, nullptr, fake_now_ms, &clk);
	});
	for (int tries = 0; tries < 200; ++tries) {
		clk.now_ms += 20;
		ns_guest_agent_dispatch_0xfe67(poll_a.c_str(), poll_a.size(),
		                               NS_GA_PROTO_MAGIC, 0x2000u, 2048u, 0u,
		                               clk.now_ms, &ops, regs);
		if (regs[0] == NS_GA_RESULT_OK)
			break;
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
	}
	assert(regs[0] == NS_GA_RESULT_OK);

	/* Verb executes > NS_GA_HEARTBEAT_STALE_MS (5000 ms) before sending authenticated reply. */
	clk.now_ms += 5500;
	char rep_cmd[128];
	snprintf(rep_cmd, sizeof(rep_cmd),
	         "[SHEEPSTATION-AGENT]reply seq=%u status=err oserr=-1712 nonce=%s",
	         (unsigned)regs[1], kNonceA);
	uint32_t rep_regs[4] = {};
	assert(ns_guest_agent_dispatch_0xfe67(rep_cmd, strlen(rep_cmd),
	                                      NS_GA_PROTO_MAGIC, 0u, 0u, regs[1],
	                                      clk.now_ms, &ops, rep_regs) == 1);
	assert(rep_regs[0] == NS_GA_RESULT_OK);
	t1.join();
	assert(res1.find("\"outcome\":\"guest-error\"") != std::string::npos);

	/* Immediate follow-up RPC must NOT falsely see agent-absent before next poll. */
	std::string res2;
	std::thread t2([&] {
		res2 = ns_guest_agent_rpc_request(
			"{\"nonce\":\"hb2\",\"verb\":\"list_finder_windows\",\"timeout_ms\":2000}",
			nullptr, nullptr, fake_now_ms, &clk);
	});
	for (int tries = 0; tries < 200; ++tries) {
		clk.now_ms += 20;
		ns_guest_agent_dispatch_0xfe67(poll_a.c_str(), poll_a.size(),
		                               NS_GA_PROTO_MAGIC, 0x2000u, 2048u, 0u,
		                               clk.now_ms, &ops, regs);
		if (regs[0] == NS_GA_RESULT_OK)
			break;
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
	}
	assert(regs[0] == NS_GA_RESULT_OK);
	uint8_t list_rep[16] = {};
	list_rep[0] = 0x47; list_rep[1] = 0x41; list_rep[2] = 0x52; list_rep[3] = 0x50; /* GARP */
	list_rep[5] = 1;
	memcpy(mem.ram + 0x2000u, list_rep, 8);
	snprintf(rep_cmd, sizeof(rep_cmd),
	         "[SHEEPSTATION-AGENT]reply seq=%u status=ok oserr=0 nonce=%s",
	         (unsigned)regs[1], kNonceA);
	assert(ns_guest_agent_dispatch_0xfe67(rep_cmd, strlen(rep_cmd),
	                                      NS_GA_PROTO_MAGIC, 0x2000u, 8u, regs[1],
	                                      clk.now_ms, &ops, rep_regs) == 1);
	t2.join();
	assert(res2.find("\"outcome\":\"ok\"") != std::string::npos);
}

/* What an agent supports comes from D3 of its poll, and an agent that says nothing is one from
 * Guest Tools 14 or 15. */
void test_agent_info_and_outdated_agents() {
	ns_guest_agent_test_reset_all();
	MockGuestMem mem;
	const GuestAgentMemOps ops = make_ops(&mem);
	FakeClock clk;
	uint32_t regs[4] = {};
	const std::string poll_cmd = std::string("[SHEEPSTATION-AGENT]poll nonce=") + kNonceA;
	const uint32_t kStandard = NS_GA_POLL_CAPS | 0x1eu;

	auto poll = [&](uint32_t d3) {
		clk.now_ms += 20;
		assert(ns_guest_agent_dispatch_0xfe67(poll_cmd.c_str(), poll_cmd.size(),
		                                      NS_GA_PROTO_MAGIC, 0x2000u, 2048u, d3,
		                                      clk.now_ms, &ops, regs) == 1);
		return regs[0];
	};
	auto info = [&] {
		return ns_guest_agent_rpc_request(R"({"nonce":"i","verb":"agent_info"})",
		                                  nullptr, nullptr, fake_now_ms, &clk);
	};
	auto says = [](const std::string &reply, const char *part) {
		return reply.find(part) != std::string::npos;
	};
	const char *four = R"("verbs":["open","quit","activate","list_finder_windows"]})";

	assert(says(info(), "agent-unarmed"));
	ns_guest_agent_configure(true, kNonceA);
	assert(says(info(), R"("outcome":"agent-absent")"));

	/* Old agent: accepted as before, reported as saying nothing about itself. */
	assert(poll(0u) == NS_GA_RESULT_IDLE);
	assert(says(info(), R"("reported":false)") && says(info(), four));
	/* Current agent. A bit from a newer agent is ignored and does not break the poll. */
	for (uint32_t d3 : {kStandard, kStandard | 0x00800040u}) {
		assert(poll(d3) == NS_GA_RESULT_IDLE);
		assert(says(info(), R"("reported":true)") && says(info(), four));
	}
	assert(poll(kStandard | 0x20u) == NS_GA_RESULT_IDLE);
	assert(says(info(), R"("list_finder_windows","get_finder_selection"])"));
	/* The last poll decides, so putting the old agent back shows at once. */
	assert(poll(0u) == NS_GA_RESULT_IDLE && says(info(), R"("reported":false)"));
	/* A refused poll changes nothing. */
	assert(poll(0x44000000u) == NS_GA_RESULT_REJECTED);
	assert(says(info(), R"("reported":false)"));
	assert(says(ns_guest_agent_rpc_request(R"({"verb":"agent_info","args":{}})",
	                                       nullptr, nullptr, fake_now_ms, &clk),
	            "agent_info takes no args"));
	/* The worker-pool-busy path answers too. It uses the real clock, so the agent is stale here. */
	assert(says(ns_guest_agent_rpc_busy(R"({"nonce":"i","verb":"agent_info"})"), R"("nonce":"i")"));
	assert(!says(ns_guest_agent_rpc_busy(R"({"nonce":"i","verb":"agent_info"})"), "agent-busy"));

	/* More questions than the bucket holds, at one instant, and a real request still gets in. A
	 * verb missing from the poll that would take it is refused before the guest sees it. */
	clk.now_ms += 5000;
	poll(kStandard);
	for (int i = 0; i < 2 * NS_GA_RPC_BUCKET_CAP; ++i)
		assert(says(info(), R"("ok":true)"));
	auto quit_from = [&](uint32_t d3, bool delivered) {
		auto service = [&] {
			memset(mem.ram + 0x2000u, 0, 64);
			assert(poll(d3) == (delivered ? NS_GA_RESULT_OK : NS_GA_RESULT_IDLE));
			assert((be32(mem.ram + 0x2000u) == NS_GA_REQ_PACKET_MAGIC) == delivered);
			if (!delivered)
				return;
			/* Busy with a request, so it does not poll, but it is not absent. */
			clk.now_ms += NS_GA_HEARTBEAT_STALE_MS + 1;
			assert(says(info(), R"("ok":true)"));
			char reply[128];
			uint32_t out[4];
			snprintf(reply, sizeof(reply),
			         "[SHEEPSTATION-AGENT]reply seq=%u status=ok oserr=0 nonce=%s",
			         (unsigned)regs[1], kNonceA);
			ns_guest_agent_dispatch_0xfe67(reply, strlen(reply), NS_GA_PROTO_MAGIC,
			                               0u, 0u, regs[1], clk.now_ms, &ops, out);
			assert(out[0] == NS_GA_RESULT_OK);
		};
		return ns_guest_agent_rpc_request(
			R"({"nonce":"q","verb":"quit","args":{"creator":"ttxt"},"timeout_ms":1000})",
			[](void *ctx) { (*static_cast<decltype(service) *>(ctx))(); return true; },
			&service, fake_now_ms, &clk);
	};
	const std::string outdated = quit_from(NS_GA_POLL_CAPS | 0x1au, false);
	assert(says(outdated, R"("outcome":"refused")") && says(outdated, "agent-outdated"));
	assert(says(quit_from(kStandard, true), R"("ok":true)"));
	assert(says(quit_from(0u, true), R"("ok":true)"));

	/* A restart or a restore may bring another agent, so nothing is remembered. */
	for (auto forget : {ns_guest_agent_reset_guest_session, ns_guest_agent_on_snapshot_restore}) {
		assert(poll(kStandard) == NS_GA_RESULT_IDLE && says(info(), R"("ok":true)"));
		forget();
		assert(says(info(), "agent-absent") && !says(info(), "verbs"));
	}
}

} // namespace

int main() {
	test_unarmed_and_nonce_queries();
	test_buffer_bounds_and_vm_safety();
	test_refusals_rate_limits_and_busy();
	test_verbs_roundtrip_canaries_and_errors();
	test_restart_hibernate_and_snapshot_restore();
	test_reply_refreshes_heartbeat_after_long_verb();
	test_agent_info_and_outdated_agents();
	printf("guest_agent_bridge_test: ALL PASS\n");
	return 0;
}
