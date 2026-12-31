/*
 * guest_agent_bridge_test.cpp — Offline C++ unit tests for #159 C2 Guest Agent bridge.
 *
 * Exercises arming, 32-hex nonce chunking, strict VM-aware buffer bounds (positive
 * and negative controls with canary bytes), allowlist/refusal rules, pre-queue rate
 * limits, depth-1 concurrency, every verb, requests and replies in parts, cancel, MacRoman->UTF-8 window names, and
 * Restart / Hibernate / snapshot-restore session fences.
 */
#include "guest_agent_bridge.h"
#include "vm_guest_buffer.h"

#include <assert.h>
#include <atomic>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <thread>
#include <unistd.h>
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
	/* Read by the caller's thread while the test moves it on. */
	std::atomic<int64_t> now_ms{10000};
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

	/* 1. Restart resets pending request to stale-session. */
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
	for (uint32_t d3 : {kStandard, kStandard | 0x00c00000u}) {
		assert(poll(d3) == NS_GA_RESULT_IDLE);
		assert(says(info(), R"("reported":true)") && says(info(), four));
	}
	assert(poll(kStandard | 0x40u) == NS_GA_RESULT_IDLE);
	assert(says(info(), R"("list_finder_windows","read"])"));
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

bool has(const std::string &s, const char *part) {
	return s.find(part) != std::string::npos;
}

/* A guest that sends whatever a test tells it to, and one host request on its own thread. */
struct Rig {
	MockGuestMem mem;
	GuestAgentMemOps ops;
	FakeClock clk;
	std::string nonce = kNonceA;
	uint32_t caps = NS_GA_POLL_CAPS | 0x1eu | (1u << NS_GA_VERB_TEST_WORK) |
	                (1u << NS_GA_VERB_READ) | (1u << NS_GA_VERB_RUN_SCRIPT);
	uint32_t regs[4] = {};
	uint32_t seq = 0;
	std::string reply;
	std::thread caller;

	Rig() {
		ns_guest_agent_test_reset_all();
		ns_guest_agent_configure(true, kNonceA);
		ns_guest_agent_test_set_stop_grace_ms(60);
		memset(mem.ram, 0xaa, sizeof(mem.ram));
		ops = make_ops(&mem);
		assert(poll() == NS_GA_RESULT_IDLE);
	}
	~Rig() { assert(!caller.joinable()); }

	uint32_t send(const std::string &cmd, uint32_t d1, uint32_t d2, uint32_t d3) {
		const std::string full = "[SHEEPSTATION-AGENT]" + cmd;
		assert(ns_guest_agent_dispatch_0xfe67(full.c_str(), full.size(), NS_GA_PROTO_MAGIC,
		                                      d1, d2, d3, clk.now_ms, &ops, regs) == 1);
		return regs[0];
	}
	uint32_t poll() {
		clk.now_ms += 20;
		return send("poll nonce=" + nonce, 0x2000u, 2048u, caps);
	}
	uint32_t more(uint32_t off, uint32_t ptr = 0x2000u, uint32_t len = 2048u) {
		return send("more seq=" + std::to_string(seq) + " off=" + std::to_string(off) +
		            " nonce=" + nonce, ptr, len, seq);
	}
	uint32_t part(uint32_t off, const std::string &bytes) {
		memcpy(mem.ram + 0x2000u, bytes.data(), bytes.size());
		return part_at(off, 0x2000u, static_cast<uint32_t>(bytes.size()));
	}
	uint32_t part_at(uint32_t off, uint32_t ptr, uint32_t len) {
		return send("part seq=" + std::to_string(seq) + " off=" + std::to_string(off) +
		            " nonce=" + nonce, ptr, len, seq);
	}
	uint32_t check() {
		return send("check seq=" + std::to_string(seq) + " nonce=" + nonce, 0, 0, seq);
	}
	uint32_t finish(uint32_t total, int oserr = 0) {
		return send("reply seq=" + std::to_string(seq) + " status=" + (oserr ? "err" : "ok") +
		            " oserr=" + std::to_string(oserr) + " nonce=" + nonce, 0, total, seq);
	}
	std::string rpc(const std::string &json) {
		return ns_guest_agent_rpc_request(json, nullptr, nullptr, fake_now_ms, &clk);
	}
	/* Start a request and return once the guest has taken it. */
	void start(const std::string &json) {
		clk.now_ms += 500;
		assert(poll() == NS_GA_RESULT_IDLE);
		caller = std::thread([this, json] { reply = rpc(json); });
		for (int i = 0; i < 1000 && poll() != NS_GA_RESULT_OK; ++i)
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		assert(regs[0] == NS_GA_RESULT_OK);
		seq = regs[1];
	}
	void start_work(const char *args = "{}", int timeout_ms = 15000) {
		start("{\"nonce\":\"w1\",\"verb\":\"test_work\",\"timeout_ms\":" + std::to_string(timeout_ms) +
		      ",\"args\":" + args + "}");
	}
	/* The reply, once the request is over. */
	const std::string &result() {
		caller.join();
		return reply;
	}
};

std::string content_of_first_packet(const Rig &rig, uint32_t *total) {
	const uint8_t *buf = rig.mem.ram + 0x2000u;
	*total = be32(buf + 16);
	assert(be16(buf + 14) == rig.regs[2] - 16u);
	return std::string(reinterpret_cast<const char *>(buf) + 20, rig.regs[2] - 20u);
}

/* A long request: the guest pulls the rest by offset, as often as it likes, and nothing else. */
void test_long_request_in_parts() {
	Rig rig;
	const std::string text(5000, 'x');
	rig.start_work(("{\"text\":\"" + text + "END\"}").c_str());
	uint32_t total = 0;
	std::string got = content_of_first_packet(rig, &total);
	assert(total == 8u + 5003u && got.size() == 2028u);

	/* Bad offsets, buffers, numbers and nonces copy nothing and do not end the request. */
	memset(rig.mem.ram + 0x2000u, 0xaa, 4096);
	assert(rig.more(total) == NS_GA_RESULT_REJECTED);
	assert(rig.more(0xffffffffu) == NS_GA_RESULT_REJECTED);
	assert(rig.more(0, 0x2001u) == NS_GA_RESULT_INVALID_BUF);
	assert(rig.more(0, 0x2900u, 2048) == NS_GA_RESULT_INVALID_BUF); /* crosses a page */
	assert(rig.more(0, 0x2000u, 2049) == NS_GA_RESULT_INVALID_BUF);
	assert(rig.more(0, 0x2000u, 63) == NS_GA_RESULT_INVALID_BUF);
	assert(rig.more(0, kRomBase) == NS_GA_RESULT_INVALID_BUF);
	const uint32_t seq = rig.seq;
	rig.seq = seq + 1;
	assert(rig.more(0) == NS_GA_RESULT_REJECTED);
	assert(rig.part(0, "x") == NS_GA_RESULT_REJECTED);
	assert(rig.check() == NS_GA_RESULT_REJECTED);
	rig.seq = seq;
	rig.nonce = kNonceB;
	assert(rig.more(0) == NS_GA_RESULT_BAD_NONCE);
	assert(rig.part(0, "x") == NS_GA_RESULT_BAD_NONCE);
	assert(rig.check() == NS_GA_RESULT_BAD_NONCE);
	rig.nonce = kNonceA;
	const std::string tail = std::string(" nonce=") + kNonceA, num = std::to_string(seq);
	const std::string malformed[] = {
		"more seq=" + num + tail, "more seq=" + num + " off=-1" + tail,
		"more seq=" + num + " off=01" + tail, "more seq=" + num + " off=4294967296" + tail,
		"more seq=" + num + " off=" + tail, "more off=0 seq=" + num + tail,
		"more seq=" + num + " off=0", "more seq=" + num + " off=0" + tail + "0",
		"check seq=" + num + " off=0" + tail, "check " + num, "part ", "check", "more seq=",
	};
	for (const std::string &cmd : malformed)
		assert(rig.send(cmd, 0x2000u, 2048u, seq) == NS_GA_RESULT_REJECTED);
	assert(rig.send("more seq=" + num + " off=0" + tail, 0x2000u, 2048u, seq + 1) == NS_GA_RESULT_REJECTED);
	for (size_t i = 1; i < 4096; ++i)
		assert(rig.mem.ram[0x2000u + i] == 0xaa); /* byte 0 is the test's own part */

	/* Asking twice gives the same bytes. The last piece is short and writes no further. */
	for (int twice = 0; twice < 2; ++twice) {
		assert(rig.more(2028, 0x2000u, 64) == NS_GA_RESULT_OK && rig.regs[1] == 2028u && rig.regs[2] == 64u);
		assert(rig.mem.ram[0x2000u + 64] == 0xaa);
	}
	while (got.size() < total) {
		memset(rig.mem.ram + 0x2000u, 0xaa, 2048);
		assert(rig.more(static_cast<uint32_t>(got.size())) == NS_GA_RESULT_OK);
		got.append(reinterpret_cast<const char *>(rig.mem.ram) + 0x2000u, rig.regs[2]);
	}
	assert(rig.regs[2] < 2048u && rig.mem.ram[0x2000u + rig.regs[2]] == 0xaa);
	assert(got.size() == total && got.substr(8) == text + "END");
	assert(rig.finish(0) == NS_GA_RESULT_OK);
	assert(has(rig.result(), "\"ok\":true"));
	assert(has(rig.reply, "\"started\":true,\"stopped\":true"));
}

/* A long reply: whole and in order, or the caller gets nothing of it. */
void test_long_reply_in_parts() {
	for (size_t size : { 0u, 1u, 2047u, 2048u, 2049u, 65536u }) {
		Rig rig;
		rig.start_work();
		const std::string bytes(size, 'q');
		for (size_t off = 0; off < size; off += 2048)
			assert(rig.part(static_cast<uint32_t>(off), bytes.substr(off, 2048)) == NS_GA_RESULT_OK);
		assert(rig.finish(static_cast<uint32_t>(size)) == NS_GA_RESULT_OK);
		assert(has(rig.result(), ("\"text\":\"" + bytes + "\"").c_str()));
	}

	struct Bad { const char *detail; void (*act)(Rig &); };
	const Bad bad[] = {
		{ "reply-out-of-order", [](Rig &r) { r.part(1, "secret"); } },
		{ "reply-out-of-order", [](Rig &r) { r.part(0, "secret"); r.part(0, "secret"); } },
		{ "reply-out-of-order", [](Rig &r) { r.part(0, "secret"); r.part(5, "secret"); } },
		{ "reply-out-of-order", [](Rig &r) { r.part(0, "secret"); r.part(7, "secret"); } },
		{ "reply-out-of-order", [](Rig &r) { r.part(0xffffffffu, "secret"); } },
		{ "reply-length-mismatch", [](Rig &r) { r.part(0, "secret"); r.finish(5); } },
		{ "reply-length-mismatch", [](Rig &r) { r.part(0, "secret"); r.finish(0); } },
		{ "reply-length-mismatch", [](Rig &r) { r.finish(0xffffffffu); } },
		{ "reply-too-long", [](Rig &r) {
			const std::string full(2048, 's');
			uint32_t off = 0;
			while (r.part(off, full) == NS_GA_RESULT_OK)
				off += 2048;
			assert(off <= NS_GA_MAX_LONG_REPLY && off + 2048 > NS_GA_MAX_LONG_REPLY);
		} },
	};
	for (const Bad &c : bad) {
		Rig rig;
		rig.start_work();
		c.act(rig);
		assert(rig.regs[0] == NS_GA_RESULT_REJECTED);
		assert(has(rig.result(), "\"outcome\":\"refused\"") && has(rig.reply, c.detail));
		assert(has(rig.reply, "\"result\":null") && !has(rig.reply, "secret"));
	}

	/* A bad buffer or a zero length adds nothing, and an error reply drops the parts. */
	Rig rig;
	rig.start_work();
	assert(rig.part(0, "secret") == NS_GA_RESULT_OK);
	assert(rig.part_at(6, 0x2000u, 0) == NS_GA_RESULT_INVALID_BUF);
	assert(rig.part_at(6, 0x2000u, 2049) == NS_GA_RESULT_INVALID_BUF);
	assert(rig.part_at(6, 0x2f00u, 2048) == NS_GA_RESULT_INVALID_BUF);
	assert(rig.part_at(6, 0xfffffff0u, 32) == NS_GA_RESULT_INVALID_BUF);
	assert(rig.part_at(6, kKd1Base, 32) == NS_GA_RESULT_INVALID_BUF);
	assert(rig.finish(0, -43) == NS_GA_RESULT_OK);
	assert(has(rig.result(), "\"os_err\":-43,\"result\":null") && !has(rig.reply, "secret"));
	/* The next request starts with an empty reply. */
	rig.start_work();
	assert(rig.part(0, "new") == NS_GA_RESULT_OK && rig.finish(3) == NS_GA_RESULT_OK);
	assert(has(rig.result(), "\"text\":\"new\""));
}

/* The old verbs have no parts, and parts need a request that is running. */
void test_parts_need_a_long_request() {
	Rig rig;
	rig.seq = 1;
	assert(rig.more(0) == NS_GA_RESULT_REJECTED);
	assert(rig.part(0, "x") == NS_GA_RESULT_REJECTED);
	assert(rig.check() == NS_GA_RESULT_REJECTED);
	rig.start("{\"nonce\":\"l1\",\"verb\":\"activate\",\"args\":{\"creator\":\"ttxt\"}}");
	assert(rig.more(0) == NS_GA_RESULT_REJECTED);
	assert(rig.part(0, "x") == NS_GA_RESULT_REJECTED);
	assert(rig.check() == NS_GA_RESULT_REJECTED);
	assert(rig.finish(0) == NS_GA_RESULT_OK);
	assert(has(rig.result(), "\"ok\":true"));
	/* Guessing the number of a request the guest has not taken yet does not help. */
	rig.clk.now_ms += 500;
	rig.poll();
	rig.caller = std::thread([&] { rig.reply = rig.rpc("{\"nonce\":\"g1\",\"verb\":\"test_work\",\"timeout_ms\":300}"); });
	std::this_thread::sleep_for(std::chrono::milliseconds(100));
	rig.seq += 1;
	assert(rig.more(0) == NS_GA_RESULT_REJECTED);
	assert(rig.part(0, "x") == NS_GA_RESULT_REJECTED);
	assert(rig.finish(0) == NS_GA_RESULT_REJECTED);
	assert(has(rig.result(), "\"started\":false"));

	/* A test verb never reaches an agent that does not have it. */
	rig.caps = NS_GA_POLL_CAPS | 0x1eu;
	rig.clk.now_ms += 500;
	std::string refused;
	std::atomic<bool> done(false);
	std::thread t([&] { refused = rig.rpc("{\"verb\":\"test_work\"}"); done = true; });
	while (!done) {
		assert(rig.poll() == NS_GA_RESULT_IDLE);
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	t.join();
	assert(has(refused, "agent-outdated") && has(refused, "\"started\":false,\"stopped\":true"));
}

void test_check_deadline_and_heartbeat() {
	Rig rig;
	rig.start_work("{}", 9000);
	assert(rig.check() == NS_GA_RESULT_OK && rig.regs[1] > 0 && rig.regs[1] <= 9000u);
	const uint32_t left = rig.regs[1];
	rig.clk.now_ms += 5500; /* longer than a heartbeat */
	assert(rig.check() == NS_GA_RESULT_OK && rig.regs[1] == left - 5500u);
	assert(has(rig.rpc("{\"verb\":\"agent_info\"}"), "\"ok\":true"));
	assert(has(rig.rpc("{\"verb\":\"list_finder_windows\"}"), "\"outcome\":\"agent-busy\""));
	rig.clk.now_ms += left - 5500;
	assert(rig.check() == NS_GA_RESULT_STOP);
	assert(rig.more(0) == NS_GA_RESULT_STOP);
	/* part stops ONLY on cancel_requested, not on deadline, so a reply ready right at
	 * the deadline can still be sent within the stop grace window. */
	assert(rig.part(0, "x") == NS_GA_RESULT_OK);
	assert(rig.finish(0, NS_GA_ERR_STOPPED) == NS_GA_RESULT_OK);
	assert(has(rig.result(), "\"outcome\":\"timeout\"") && has(rig.reply, "\"started\":true,\"stopped\":true"));

	/* The host waits a little past the limit, so the guest's own word gets here. */
	ns_guest_agent_test_set_stop_grace_ms(5000);
	rig.start_work("{}", 100);
	std::this_thread::sleep_for(std::chrono::milliseconds(200));
	rig.clk.now_ms += 200;
	assert(rig.check() == NS_GA_RESULT_STOP);
	assert(rig.finish(0, NS_GA_ERR_STOPPED) == NS_GA_RESULT_OK);
	assert(has(rig.result(), "stopped at the time limit") && has(rig.reply, "\"stopped\":true"));
	ns_guest_agent_test_set_stop_grace_ms(60);

	/* -128 without being told to stop is only an error. */
	rig.start_work();
	assert(rig.finish(0, NS_GA_ERR_STOPPED) == NS_GA_RESULT_OK);
	assert(has(rig.result(), "\"outcome\":\"guest-error\""));

	/* Never taken: nothing ran, and the slot is free. */
	rig.clk.now_ms += 500;
	rig.poll();
	const std::string late = rig.rpc("{\"verb\":\"test_work\",\"timeout_ms\":100}");
	assert(has(late, "\"outcome\":\"timeout\"") && has(late, "\"started\":false,\"stopped\":true"));
	assert(rig.poll() == NS_GA_RESULT_IDLE);
}

void test_cancel() {
	const char *cancel = "{\"nonce\":\"c1\",\"verb\":\"cancel\",\"args\":{\"request\":\"w1\"}}";
	const char *other = "{\"nonce\":\"c1\",\"verb\":\"cancel\",\"args\":{\"request\":\"w2\"}}";
	{
		/* Before the guest took it: over at once, and the guest never sees it. */
		Rig rig;
		assert(has(rig.rpc(cancel), "\"found\":false"));
		rig.caller = std::thread([&] { rig.reply = rig.rpc("{\"nonce\":\"w1\",\"verb\":\"test_work\"}"); });
		while (!has(rig.rpc(cancel), "\"found\":true"))
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		assert(rig.poll() == NS_GA_RESULT_IDLE);
		assert(has(rig.result(), "\"outcome\":\"cancelled\"") && has(rig.reply, "\"started\":false,\"stopped\":true"));
		assert(rig.poll() == NS_GA_RESULT_IDLE);
	}
	{
		/* During the work. The cancel names its request, needs no token and works when all the
		 * engine's agent workers are taken. */
		Rig rig;
		rig.start_work();
		for (int i = 0; i < 20; ++i)
			assert(has(rig.rpc(other), "\"found\":false"));
		assert(rig.check() == NS_GA_RESULT_OK);
		assert(has(ns_guest_agent_rpc_busy(cancel), "\"found\":true"));
		assert(rig.check() == NS_GA_RESULT_STOP);
		assert(rig.finish(0, NS_GA_ERR_STOPPED) == NS_GA_RESULT_OK);
		assert(has(rig.result(), "\"outcome\":\"cancelled\"") && has(rig.reply, "\"started\":true,\"stopped\":true"));
		/* The next request is not cancelled by the last one's cancel. */
		rig.start_work();
		assert(rig.check() == NS_GA_RESULT_OK);
		assert(rig.finish(0) == NS_GA_RESULT_OK);
		assert(has(rig.result(), "\"ok\":true"));
	}
	{
		/* Finished just before: the permission may be gone, so the contents are not passed on. */
		Rig rig;
		rig.start_work();
		assert(rig.part(0, "secret") == NS_GA_RESULT_OK);
		assert(has(rig.rpc(cancel), "\"found\":true"));
		assert(rig.finish(6) == NS_GA_RESULT_OK);
		assert(has(rig.result(), "\"outcome\":\"cancelled\"") && !has(rig.reply, "secret"));
	}
	{
		/* No answer: over after the grace, not at the deadline 15 s away, and busy until the agent
		 * polls, even once it counts as absent. */
		Rig rig;
		rig.start_work();
		const auto began = std::chrono::steady_clock::now();
		assert(has(rig.rpc(cancel), "\"found\":true"));
		rig.result();
		assert(std::chrono::steady_clock::now() - began < std::chrono::seconds(5));
		assert(has(rig.reply, "\"outcome\":\"cancelled\"") && has(rig.reply, "\"started\":true,\"stopped\":false"));
		rig.clk.now_ms += 500;
		assert(has(rig.rpc("{\"verb\":\"list_finder_windows\"}"), "\"outcome\":\"agent-busy\""));
		rig.clk.now_ms += 6000;
		assert(has(rig.rpc("{\"verb\":\"list_finder_windows\"}"), "\"outcome\":\"agent-busy\""));
		assert(rig.check() == NS_GA_RESULT_REJECTED);
		assert(rig.finish(0) == NS_GA_RESULT_REJECTED);
		ns_guest_agent_reset_guest_session(); /* a restart ends it too */
		assert(has(rig.rpc("{\"verb\":\"list_finder_windows\"}"), "\"outcome\":\"agent-absent\""));
		rig.start_work();
		assert(rig.finish(0) == NS_GA_RESULT_OK);
		assert(has(rig.result(), "\"ok\":true"));
	}
	{
		/* An old verb cannot be stopped; its slot too stays taken after a timeout. */
		Rig rig;
		rig.start("{\"nonce\":\"w1\",\"verb\":\"activate\",\"timeout_ms\":100,\"args\":{\"creator\":\"ttxt\"}}");
		assert(has(rig.rpc(cancel), "\"found\":false"));
		assert(has(rig.result(), "\"outcome\":\"timeout\"") && has(rig.reply, "\"started\":true,\"stopped\":false"));
		rig.clk.now_ms += 500;
		assert(has(rig.rpc("{\"verb\":\"list_finder_windows\"}"), "\"outcome\":\"agent-busy\""));
	}
	const char *bad[] = {
		"{\"verb\":\"cancel\"}", "{\"verb\":\"cancel\",\"args\":{}}",
		"{\"verb\":\"cancel\",\"args\":{\"request\":\"\"}}",
		"{\"verb\":\"cancel\",\"args\":{\"request\":\"w1\",\"name\":\"x\"}}",
		"{\"verb\":\"activate\",\"args\":{\"name\":\"x\",\"request\":\"w1\"}}",
	};
	for (const char *json : bad) {
		Rig rig;
		assert(has(rig.rpc(json), "\"outcome\":\"refused\""));
	}
}

/* An agent that never comes back from a request, or does so late. */
void test_lost_agent() {
	const char *info = "{\"verb\":\"agent_info\"}", *list = "{\"verb\":\"list_finder_windows\"}";
	const char *lost = "stopped responding during an earlier request";
	for (const char *verb : { "test_work", "list_finder_windows" }) {
		Rig rig;
		auto agree = [&](const char *expected) {
			const std::string a = rig.rpc(info), b = rig.rpc(list);
			assert(has(b, expected) && has(b, "\"ok\":false"));
			/* Busy means there, and anything else is the same answer. */
			assert(has(a, has(b, "\"outcome\":\"agent-busy\"") ? "\"ok\":true" : expected));
		};
		rig.start(std::string("{\"nonce\":\"w1\",\"verb\":\"") + verb + "\",\"timeout_ms\":100}");
		rig.clk.now_ms += 14000; /* silent, but the request is still running */
		assert(has(rig.rpc(info), "\"ok\":true"));
		assert(has(rig.result(), "\"started\":true,\"stopped\":false"));
		agree("\"outcome\":\"agent-busy\"");
		rig.clk.now_ms += NS_GA_LOST_MS;
		agree("\"outcome\":\"agent-busy\"");
		rig.clk.now_ms += 1000;
		agree(lost);
		agree("\"outcome\":\"agent-absent\"");
		rig.clk.now_ms += 3600000;
		agree(lost);
		/* A late reply counts for nothing but shows it is there. A poll makes it free again. */
		rig.finish(0);
		assert(rig.regs[0] == NS_GA_RESULT_REJECTED);
		agree("\"outcome\":\"agent-busy\"");
		rig.clk.now_ms += NS_GA_LOST_MS + 1000;
		agree(lost);
		assert(rig.poll() == NS_GA_RESULT_IDLE);
		assert(has(rig.rpc(info), "\"ok\":true"));
		rig.start_work();
		assert(rig.finish(0) == NS_GA_RESULT_OK);
		assert(has(rig.result(), "\"ok\":true"));
	}
	{
		/* It ignores the stop but goes on asking, so it is not lost, however long it takes. */
		Rig rig;
		rig.start_work("{}", 100);
		rig.result();
		for (int i = 0; i < 10; ++i) {
			rig.clk.now_ms += 10000;
			assert(rig.check() == NS_GA_RESULT_REJECTED);
			assert(has(rig.rpc(list), "\"outcome\":\"agent-busy\"") && has(rig.rpc(info), "\"ok\":true"));
		}
	}
	{
		/* After a restore only a poll says that there is an agent, and which. */
		Rig rig;
		rig.start_work();
		ns_guest_agent_on_snapshot_restore();
		assert(has(rig.result(), "\"stopped\":false"));
		assert(rig.check() == NS_GA_RESULT_REJECTED);
		assert(has(rig.rpc(list), "\"outcome\":\"agent-absent\"") && has(rig.rpc(info), "\"outcome\":\"agent-absent\""));
	}
}

/* The host writes to the guest's page for more, and only reads it for part. */
void test_parts_ask_for_the_right_access() {
	Rig rig;
	rig.mem.paged_vm = rig.mem.high_va_mapped = true;
	rig.ops = make_ops(&rig.mem);
	const uint32_t page = rig.mem.high_va_addr;
	rig.start_work(("{\"text\":\"" + std::string(3000, 'x') + "\"}").c_str());
	rig.mem.high_va_writable = true;
	assert(rig.more(2028, page) == NS_GA_RESULT_OK);
	rig.mem.high_va_writable = false;
	assert(rig.more(2028, page) == NS_GA_RESULT_INVALID_BUF);
	memcpy(rig.mem.ram + rig.mem.high_va_ram_off, "hello", 5);
	assert(rig.part_at(0, page, 5) == NS_GA_RESULT_OK);
	assert(rig.finish(5) == NS_GA_RESULT_OK);
	assert(has(rig.result(), "\"text\":\"hello\""));
}

/* The engine log gets nothing of a request or reply, good or bad. */
void test_contents_stay_out_of_the_log() {
	FILE *log = tmpfile();
	assert(log);
	fflush(stderr);
	const int saved = dup(2);
	assert(saved >= 0 && dup2(fileno(log), 2) == 2);
	{
		Rig rig;
		rig.start_work("{\"text\":\"SeCrEt\"}");
		rig.part(0, "SeCrEt");
		rig.finish(6);
		rig.result();
		rig.start_work("{\"text\":\"SeCrEt\"}");
		rig.part(3, "SeCrEt");
		rig.result();
		rig.clk.now_ms += 500;
		rig.poll();
		rig.rpc("{\"verb\":\"test_work\",\"args\":{\"text\":\"SeCrEt\\u0000\"}}");
		rig.send("part seq=SeCrEt", 0, 0, 0);
		ns_guest_agent_rpc_busy("{\"verb\":\"test_work\",\"args\":{\"text\":\"SeCrEt\"}}");

		/* Script source, results, and AppleScript error text stay out of engine logs too. */
		rig.start("{\"nonce\":\"s_log1\",\"verb\":\"run_script\",\"args\":{\"script\":\"SeCrEt_ScRiPt\"}}");
		std::string nsgs_ok(16, '\0');
		memcpy(&nsgs_ok[0], "NSGS", 4);
		write_be32_raw(reinterpret_cast<uint8_t *>(&nsgs_ok[12]), 13u);
		nsgs_ok += "SeCrEt_ReSuLt";
		rig.part(0, nsgs_ok);
		rig.finish(static_cast<uint32_t>(nsgs_ok.size()));
		rig.result();

		rig.start("{\"nonce\":\"s_log2\",\"verb\":\"run_script\",\"args\":{\"script\":\"SeCrEt_ScRiPt\"}}");
		std::string nsgs_err(16, '\0');
		memcpy(&nsgs_err[0], "NSGS", 4);
		nsgs_err[4] = NS_GA_SCRIPT_STAGE_RUN;
		write_be32_raw(reinterpret_cast<uint8_t *>(&nsgs_err[8]), static_cast<uint32_t>(-1728));
		write_be32_raw(reinterpret_cast<uint8_t *>(&nsgs_err[12]), 12u);
		nsgs_err += "SeCrEt_ErRoR";
		rig.part(0, nsgs_err);
		rig.finish(static_cast<uint32_t>(nsgs_err.size()));
		rig.result();

		rig.start("{\"nonce\":\"s_log3\",\"verb\":\"run_script\",\"args\":{\"script\":\"SeCrEt_ScRiPt\"}}");
		rig.part(0, "BAD!SeCrEt_MaLfOrMeD");
		rig.finish(20);
		rig.result();

		rig.clk.now_ms += 600;
		rig.poll();
		rig.rpc("{\"verb\":\"run_script\",\"args\":{\"script\":\"SeCrEt_BaD\\u0000\"}}");
		rig.rpc("{\"verb\":\"run_script\",\"args\":{\"script\":\"SeCrEt_Kanji\xe6\xbc\xa2\"}}");
		ns_guest_agent_rpc_busy("{\"verb\":\"run_script\",\"args\":{\"script\":\"SeCrEt_BuSy\"}}");
	}
	fflush(stderr);
	dup2(saved, 2);
	close(saved);
	rewind(log);
	char line[4096];
	const size_t n = fread(line, 1, sizeof(line) - 1, log);
	fclose(log);
	line[n] = 0;
	assert(!strstr(line, "SeCrEt") && !strstr(line, "53654372"));
}

/* Restart, snapshot save and restore, and a restarted agent, each in the middle of a reply. */
void test_session_changes_during_parts() {
	enum { Restart, Save, Restore, AgentRestart };
	for (int what : { Restart, Save, Restore, AgentRestart }) {
		Rig rig;
		rig.start_work();
		assert(rig.part(0, "secret") == NS_GA_RESULT_OK);
		if (what == Restart) {
			ns_guest_agent_reset_guest_session();
		} else if (what == Save) {
			ns_guest_agent_prepare_snapshot_quiesce();
		} else if (what == Restore) {
			ns_guest_agent_configure(true, kNonceB);
			ns_guest_agent_on_snapshot_restore();
		} else {
			assert(rig.poll() == NS_GA_RESULT_IDLE);
		}
		/* Only a restart or a restore makes another session of the Mac. */
		assert(has(rig.result(), what == Restart || what == Restore ? "\"outcome\":\"stale-session\""
		                                                            : "\"outcome\":\"interrupted\""));
		assert(!has(rig.reply, "secret"));
		const bool over = what == Restart || what == AgentRestart;
		assert(has(rig.reply, over ? "\"started\":true,\"stopped\":true" : "\"started\":true,\"stopped\":false"));

		/* The old work goes on in the guest, and nothing it sends counts any more. */
		const uint32_t stop = what == Restore ? NS_GA_RESULT_BAD_NONCE : NS_GA_RESULT_REJECTED;
		assert(rig.check() == stop && rig.more(0) == stop && rig.part(6, "secret") == stop);
		assert(rig.finish(12) == stop);
		if (what == Save)
			assert(has(rig.rpc("{\"verb\":\"list_finder_windows\"}"), "\"outcome\":\"agent-busy\""));
		if (what == Restore)
			rig.nonce = kNonceB;
		rig.start_work();
		assert(rig.part(0, "new") == NS_GA_RESULT_OK && rig.finish(3) == NS_GA_RESULT_OK);
		assert(has(rig.result(), "\"text\":\"new\""));
	}
}

/* Line breaks and tabs only in the text field, as CR in the guest and LF outside. */
void test_line_breaks_only_in_text() {
	Rig rig;
	rig.start_work("{\"text\":\"a\\nb\\r\\nc\\rd\\te\\u000a\\n\\u00e9\"}");
	uint32_t total = 0;
	assert(content_of_first_packet(rig, &total).substr(8) == "a\rb\rc\rd\te\r\r\x8e");
	assert(rig.part(0, "a\rb\r\nc\nd\te\x8e") == NS_GA_RESULT_OK && rig.finish(11) == NS_GA_RESULT_OK);
	assert(has(rig.result(), "\"text\":\"a\\nb\\nc\\nd\\te\xc3\xa9\""));
	/* Anything else that is not text comes back as bytes. */
	rig.start_work();
	assert(rig.part(0, std::string("a\0b", 3)) == NS_GA_RESULT_OK && rig.finish(3) == NS_GA_RESULT_OK);
	assert(has(rig.result(), "\"data_base64\":\"YQBi\""));

	const char *bad[] = {
		"{\"verb\":\"test_work\",\"args\":{\"text\":\"a\\u0000\"}}",
		"{\"verb\":\"test_work\",\"args\":{\"text\":\"a\\u001b\"}}",
		"{\"verb\":\"test_work\",\"args\":{\"text\":\"a\\b\"}}",
		"{\"verb\":\"test_work\",\"args\":{\"text\":\"a\nb\"}}",
		"{\"verb\":\"test_work\",\"args\":{\"text\":\"\xe6\xbc\xa2\"}}",
		"{\"verb\":\"test_work\",\"args\":{\"name\":\"a\"}}",
		"{\"verb\":\"activate\",\"args\":{\"name\":\"a\",\"text\":\"b\"}}",
		"{\"verb\":\"activate\",\"args\":{\"name\":\"a\\nb\"}}",
		"{\"verb\":\"activate\",\"args\":{\"name\":\"a\\u000db\"}}",
		"{\"verb\":\"activate\",\"args\":{\"name\":\"a\\tb\"}}",
		"{\"verb\":\"open\",\"args\":{\"kind\":\"doc\",\"hfs_path\":\"HD:a\\nb\"}}",
	};
	for (const char *json : bad) {
		rig.clk.now_ms += 600;
		rig.poll();
		assert(has(rig.rpc(json), "\"outcome\":\"refused\""));
	}
	rig.clk.now_ms += 600;
	rig.poll();
	assert(has(rig.rpc("{\"verb\":\"test_work\",\"args\":{\"text\":\"" + std::string(65537, 'x') + "\"}}"),
	           "invalid or oversized text"));
}

std::string read_header(uint8_t kind, uint32_t size_a, uint32_t size_b, uint32_t date = 0) {
	uint8_t h[24] = { kind, 0, 0, 0, 'T', 'E', 'X', 'T', 't', 't', 'x', 't' };
	write_be32_raw(h + 12, size_a);
	write_be32_raw(h + 16, size_b);
	write_be32_raw(h + 20, date);
	return std::string(reinterpret_cast<char *>(h), sizeof(h));
}

std::string read_entry(uint8_t kind, const std::string &name) {
	uint8_t e[22] = { kind, static_cast<uint8_t>(name.size()), 'A', 'P', 'P', 'L', 0, 0, 0, 1 };
	write_be32_raw(e + 10, 5u);
	write_be32_raw(e + 14, 6u);
	return std::string(reinterpret_cast<char *>(e), sizeof(e)) + name;
}

std::string answer_read(const char *args, const std::string &bytes) {
	Rig rig;
	rig.start(std::string("{\"nonce\":\"r1\",\"verb\":\"read\",\"args\":") + args + "}");
	uint32_t off = 0;
	while (off < bytes.size()) {
		const std::string piece = bytes.substr(off, 2048);
		assert(rig.part(off, piece) == NS_GA_RESULT_OK);
		off += static_cast<uint32_t>(piece.size());
	}
	rig.finish(off);
	return rig.result();
}

void test_read_request() {
	Rig rig;
	rig.start("{\"nonce\":\"r1\",\"verb\":\"read\",\"args\":{\"path\":\"HD:Caf\xc3\xa9\",\"fork\":\"resource\","
	          "\"offset\":70000,\"limit\":65536}}");
	assert(rig.regs[3] == ((6u << 16) | 1u));
	uint32_t total = 0;
	const std::string got = content_of_first_packet(rig, &total);
	assert(total == got.size());
	assert(got == std::string("\x00\x01\x11\x70\x00\x01\x00\x00\x07HD:Caf\x8e", 16));
	assert(rig.finish(0, -43) == NS_GA_RESULT_OK);
	assert(has(rig.result(), "\"os_err\":-43"));

	const std::string long_path = "HD:" + std::string(253, 'x');
	const std::string bad[] = {
		"{}", "{\"path\":\"\"}", "{\"path\":\"NoDisk\"}", "{\"path\":\":Partial\"}", "{\"path\":\"/etc/passwd\"}",
		"{\"path\":\"/a:b\"}", "{\"path\":\"HD:a\\nb\"}", "{\"path\":\"HD:\\u0000\"}", "{\"path\":\"HD:\xe6\xbc\xa2\"}",
		"{\"path\":\"" + long_path + "\"}", "{\"path\":\"HD:\",\"fork\":\"both\"}",
		"{\"path\":\"HD:\",\"encoding\":\"text\"}", "{\"path\":\"HD:\",\"encoding\":\"base64\",\"encoding\":\"base64\"}",
		"{\"path\":\"HD:\",\"offset\":-1}", "{\"path\":\"HD:\",\"offset\":2147483648}",
		"{\"path\":\"HD:\",\"limit\":0}", "{\"path\":\"HD:\",\"limit\":65537}",
		"{\"path\":\"HD:\",\"name\":\"x\"}", "{\"path\":\"HD:\",\"text\":\"x\"}", "{\"path\":\"HD:\",\"path\":\"HD:\"}",
	};
	for (const std::string &args : bad) {
		rig.clk.now_ms += 600;
		rig.poll();
		assert(has(rig.rpc("{\"verb\":\"read\",\"args\":" + args + "}"), "\"outcome\":\"refused\""));
	}
	rig.clk.now_ms += 600;
	rig.poll();
	assert(has(rig.rpc("{\"verb\":\"activate\",\"args\":{\"name\":\"x\",\"path\":\"HD:\"}}"), "\"outcome\":\"refused\""));
}

void test_read_file_reply() {
	/* 3869987445 is 2026-08-19 12:30:45 in Mac OS time. */
	std::string r = answer_read("{\"path\":\"HD:a\"}", read_header(2, 3, 9, 3869987445u) + "a\r\x8e");
	assert(has(r, "\"result\":{\"kind\":\"file\",\"alias\":false,\"type\":\"TEXT\",\"creator\":\"ttxt\","
	              "\"data_size\":3,\"resource_size\":9,\"modified\":\"2026-08-19T12:30:45\",\"total\":3,"
	              "\"next_offset\":null,\"eof\":true,\"text\":\"a\\n\xc3\xa9\"}"));
	/* Dates at the ends of the range and on a leap day. */
	assert(has(answer_read("{\"path\":\"HD:a\"}", read_header(2, 0, 0, 0)), "\"1904-01-01T00:00:00\""));
	assert(has(answer_read("{\"path\":\"HD:a\"}", read_header(2, 0, 0, 0xffffffffu)), "\"2040-02-06T06:28:15\""));
	assert(has(answer_read("{\"path\":\"HD:a\"}", read_header(2, 0, 0, 3034627199u)), "\"2000-02-28T23:59:59\""));
	assert(has(answer_read("{\"path\":\"HD:a\"}", read_header(2, 0, 0, 3034627200u)), "\"2000-02-29T00:00:00\""));

	/* A page in the middle, a short last one, one past the end, and the resource fork as bytes. */
	r = answer_read("{\"path\":\"HD:a\",\"offset\":10,\"limit\":4}", read_header(2, 20, 0) + "wxyz");
	assert(has(r, "\"total\":20,\"next_offset\":14,\"eof\":false,\"text\":\"wxyz\""));
	r = answer_read("{\"path\":\"HD:a\",\"offset\":18,\"limit\":4}", read_header(2, 20, 0) + "yz");
	assert(has(r, "\"next_offset\":null,\"eof\":true,\"text\":\"yz\""));
	r = answer_read("{\"path\":\"HD:a\",\"offset\":30}", read_header(2, 20, 0));
	assert(has(r, "\"next_offset\":null,\"eof\":true,\"text\":\"\""));
	r = answer_read("{\"path\":\"HD:a\",\"fork\":\"resource\",\"limit\":2}", read_header(2, 20, 3) + "ab");
	assert(has(r, "\"total\":3,\"next_offset\":2,\"eof\":false,\"data_base64\":\"YWI=\""));
	assert(has(answer_read("{\"path\":\"HD:a\"}", read_header(2, 1, 0) + "\x01"), "\"data_base64\":\"AQ==\""));
	/* Text as bytes if the client asks, so that it gets the CR. The next request is on its own. */
	r = answer_read("{\"path\":\"HD:a\",\"encoding\":\"base64\"}", read_header(2, 3, 0) + "a\rb");
	assert(has(r, "\"eof\":true,\"data_base64\":\"YQ1i\"}"));
	assert(has(answer_read("{\"path\":\"HD:a\"}", read_header(2, 3, 0) + "a\rb"), "\"text\":\"a\\nb\""));
	std::string odd = read_header(2, 0, 0);
	odd[1] = 1;
	odd[4] = 0x01;
	r = answer_read("{\"path\":\"HD:a\"}", odd);
	assert(has(r, "\"alias\":true,\"type\":\"0x01455854\",\"creator\":\"ttxt\""));
	const std::string page(65536, 'p');
	/* No offset that the next request could not use. */
	r = answer_read("{\"path\":\"HD:a\",\"offset\":2147483647,\"limit\":1}", read_header(2, 0x80000010u, 0) + "x");
	assert(has(r, "\"next_offset\":null,\"eof\":false,\"truncated\":\"too-large-to-page\""));
	r = answer_read("{\"path\":\"HD:a\",\"offset\":2147483646,\"limit\":1}", read_header(2, 0x80000010u, 0) + "x");
	assert(has(r, "\"next_offset\":2147483647,\"eof\":false,\"text\""));
	assert(has(answer_read("{\"path\":\"HD:a\",\"limit\":65536}", read_header(2, 65537, 0) + page), page.c_str()));

	/* Sizes that do not add up, and headers that are not ours. */
	std::string flag = read_header(2, 1, 0) + "s", zero = flag;
	flag[1] = 2;
	zero[3] = 1;
	const std::string bad[] = {
		"", "s", read_header(2, 1, 0).substr(0, 23), read_header(0, 1, 0) + "s", read_header(3, 1, 0) + "s", flag, zero,
		read_header(2, 6, 0) + "secre", read_header(2, 5, 0) + "secret", read_header(2, 0, 6) + "secret",
		read_header(2, 0xffffffffu, 0) + "secret",
	};
	for (const std::string &bytes : bad) {
		r = answer_read("{\"path\":\"HD:a\"}", bytes);
		assert(has(r, "\"outcome\":\"refused\"") && has(r, "\"result\":null") && has(r, "invalid read reply"));
	}
	r = answer_read("{\"path\":\"HD:a\",\"limit\":4}", read_header(2, 6, 0) + "secret");
	assert(has(r, "invalid read reply"));
}

void test_read_folder_reply() {
	const std::string three = read_entry(0, "Caf\x8e") + read_entry(1, "Sub") + read_entry(2, "Icon\r");
	std::string r = answer_read("{\"path\":\"HD:\"}", read_header(1, 3, 0) + three);
	assert(has(r, "\"result\":{\"kind\":\"folder\",\"modified\":\"1904-01-01T00:00:00\",\"total\":3,"
	              "\"next_offset\":null,\"eof\":true,\"entries\":[{\"name\":\"Caf\xc3\xa9\",\"kind\":\"file\","
	              "\"type\":\"APPL\",\"creator\":\"0x00000001\",\"data_size\":5,\"resource_size\":6,"));
	assert(has(r, "{\"name\":\"Sub\",\"kind\":\"folder\",\"modified\"") && has(r, "{\"name\":\"Icon\\r\",\"kind\":\"alias\""));
	r = answer_read("{\"path\":\"HD:\",\"limit\":3}", read_header(1, 9, 0) + three);
	assert(has(r, "\"total\":9,\"next_offset\":3,\"eof\":false"));
	/* The folder shrank: the page is short, so it is the last, or a client would ask for ever. */
	r = answer_read("{\"path\":\"HD:\",\"offset\":5,\"limit\":4}", read_header(1, 9, 0) + three);
	assert(has(r, "\"next_offset\":null,\"eof\":true"));
	r = answer_read("{\"path\":\"HD:\"}", read_header(1, 9, 0));
	assert(has(r, "\"next_offset\":null,\"eof\":true,\"entries\":[]"));
	std::string many;
	for (int i = 0; i < 200; ++i)
		many += read_entry(0, std::string(31, 'n'));
	assert(has(answer_read("{\"path\":\"HD:\"}", read_header(1, 201, 0) + many), "\"next_offset\":200,\"eof\":false"));

	/* The File Manager cannot count past item 32,767. */
	struct { int offset; uint32_t total; const char *page; } far_pages[] = {
		{ 32763, 32767, "\"next_offset\":32766,\"eof\":false,\"entries\"" },
		{ 32764, 32767, "\"next_offset\":null,\"eof\":true,\"entries\"" },
		{ 32764, 32768, "\"next_offset\":null,\"eof\":false,\"truncated\":\"too-large-to-page\"" },
	};
	for (const auto &f : far_pages) {
		r = answer_read(("{\"path\":\"HD:\",\"limit\":" + std::string(f.total == 32768 ? "4" : "3") + ",\"offset\":" +
		                 std::to_string(f.offset) + "}").c_str(), read_header(1, f.total, 0) + three);
		assert(has(r, f.page));
	}
	r = answer_read("{\"path\":\"HD:\",\"offset\":40000}", read_header(1, 50000, 0));
	assert(has(r, "\"eof\":false,\"truncated\":\"too-large-to-page\""));
	r = answer_read("{\"path\":\"HD:\",\"offset\":40000}", read_header(1, 3, 0));
	assert(has(r, "\"next_offset\":null,\"eof\":true"));

	std::string long_name = read_entry(0, "x");
	long_name[1] = 64;
	const std::string bad[] = {
		three.substr(0, three.size() - 1), three + "x", read_entry(3, "x"), read_entry(0, ""),
		long_name + std::string(63, 'x'), read_entry(0, "x").substr(0, 21), many + read_entry(0, "x"),
	};
	for (const std::string &bytes : bad) {
		r = answer_read("{\"path\":\"HD:\"}", read_header(1, 300, 0) + bytes);
		assert(has(r, "invalid read reply") && has(r, "\"result\":null"));
	}
	assert(has(answer_read("{\"path\":\"HD:\"}", read_header(3, 0, 0)), "invalid read reply"));
	assert(has(answer_read("{\"path\":\"HD:\",\"limit\":2}", read_header(1, 3, 0) + three), "invalid read reply"));
}

std::string make_nsgs_reply(uint8_t stage, uint8_t flags, int32_t error_number, const std::string &body,
                            uint16_t reserved = 0u) {
	std::string out(16u, '\0');
	uint8_t *h = reinterpret_cast<uint8_t *>(&out[0]);
	h[0] = 'N'; h[1] = 'S'; h[2] = 'G'; h[3] = 'S';
	h[4] = stage;
	h[5] = flags;
	write_be16_raw(h + 6, reserved);
	write_be32_raw(h + 8, static_cast<uint32_t>(error_number));
	write_be32_raw(h + 12, static_cast<uint32_t>(body.size()));
	out += body;
	return out;
}

std::string answer_run_script(const std::string &req_json, const std::string &bytes) {
	Rig rig;
	rig.start(req_json);
	uint32_t off = 0;
	while (off < bytes.size()) {
		const std::string piece = bytes.substr(off, 2048);
		assert(rig.part(off, piece) == NS_GA_RESULT_OK);
		off += static_cast<uint32_t>(piece.size());
	}
	rig.finish(off);
	return rig.result();
}

void test_post_deadline_part_vs_cancel() {
	/* 1. Post-deadline part succeeds within stop grace and delivers full run_script reply. */
	{
		Rig rig;
		ns_guest_agent_test_set_stop_grace_ms(5000);
		rig.start("{\"nonce\":\"pd1\",\"verb\":\"run_script\",\"timeout_ms\":200,\"args\":{\"script\":\"1+1\"}}");
		std::this_thread::sleep_for(std::chrono::milliseconds(250));
		rig.clk.now_ms += 250; /* past 200ms deadline, within 5000ms grace */
		assert(rig.check() == NS_GA_RESULT_STOP);
		assert(rig.more(0) == NS_GA_RESULT_STOP);
		const std::string nsgs = make_nsgs_reply(NS_GA_SCRIPT_STAGE_OK, 0u, 0, "2");
		assert(rig.part(0, nsgs) == NS_GA_RESULT_OK);
		assert(rig.finish(static_cast<uint32_t>(nsgs.size())) == NS_GA_RESULT_OK);
		const std::string &res = rig.result();
		assert(has(res, "\"ok\":true") && has(res, "\"outcome\":\"ok\""));
		assert(has(res, "\"stage\":\"ok\"") && has(res, "\"result\":\"2\""));
		assert(has(res, "\"started\":true,\"stopped\":true"));
		ns_guest_agent_test_set_stop_grace_ms(60);
	}

	/* 2. cancel_requested stops part both before and after deadline. */
	{
		Rig rig;
		rig.start("{\"nonce\":\"pd2\",\"verb\":\"run_script\",\"timeout_ms\":10000,\"args\":{\"script\":\"1+1\"}}");
		assert(rig.part(0, "NSGS") == NS_GA_RESULT_OK);
		assert(has(rig.rpc("{\"nonce\":\"c1\",\"verb\":\"cancel\",\"args\":{\"request\":\"pd2\"}}"), "\"found\":true"));
		assert(rig.part(4, std::string(12, '\0')) == NS_GA_RESULT_STOP);
		assert(rig.finish(0, NS_GA_ERR_STOPPED) == NS_GA_RESULT_OK);
		assert(has(rig.result(), "\"outcome\":\"cancelled\"") && has(rig.reply, "\"started\":true,\"stopped\":true"));
	}
	{
		Rig rig;
		ns_guest_agent_test_set_stop_grace_ms(5000);
		rig.start("{\"nonce\":\"pd3\",\"verb\":\"run_script\",\"timeout_ms\":200,\"args\":{\"script\":\"1+1\"}}");
		rig.clk.now_ms += 250;
		assert(rig.part(0, "NSGS") == NS_GA_RESULT_OK);
		assert(has(rig.rpc("{\"nonce\":\"c2\",\"verb\":\"cancel\",\"args\":{\"request\":\"pd3\"}}"), "\"found\":true"));
		assert(rig.part(4, std::string(12, '\0')) == NS_GA_RESULT_STOP);
		assert(rig.finish(0, NS_GA_ERR_STOPPED) == NS_GA_RESULT_OK);
		assert(has(rig.result(), "\"outcome\":\"cancelled\"") && has(rig.reply, "\"started\":true,\"stopped\":true"));
		ns_guest_agent_test_set_stop_grace_ms(60);
	}
}

void test_run_script_request_reply_limits_and_timeouts() {
	/* 1. Happy path + MacRoman + CR/LF/tab translation + >2028 byte source via more(). */
	{
		Rig rig;
		const std::string filler(2500, 'a');
		rig.start("{\"nonce\":\"rs1\",\"verb\":\"run_script\",\"args\":{\"script\":\"-- " + filler +
		          "\\nline2\\r\\nline3\\rline4\\tCaf\\u00e9\"}}");
		assert(rig.regs[3] == (NS_GA_VERB_RUN_SCRIPT << 16));
		uint32_t total = 0;
		std::string got = content_of_first_packet(rig, &total);
		assert(total == 3u + 2500u + 23u);
		while (got.size() < total) {
			assert(rig.more(static_cast<uint32_t>(got.size())) == NS_GA_RESULT_OK);
			got.append(reinterpret_cast<const char *>(rig.mem.ram) + 0x2000u, rig.regs[2]);
		}
		assert(got == "-- " + filler + "\rline2\rline3\rline4\tCaf\x8e");
		const std::string nsgs = make_nsgs_reply(NS_GA_SCRIPT_STAGE_OK, 0u, 0, "ok1\rok2\r\nok3\tCaf\x8e");
		assert(rig.part(0, nsgs) == NS_GA_RESULT_OK);
		assert(rig.finish(static_cast<uint32_t>(nsgs.size())) == NS_GA_RESULT_OK);
		const std::string &res = rig.result();
		assert(has(res, "\"ok\":true") && has(res, "\"outcome\":\"ok\""));
		assert(has(res, "\"stage\":\"ok\",\"error_number\":0,\"truncated\":false,\"blocked\":false"));
		assert(has(res, "\"result\":\"ok1\\nok2\\nok3\\tok4\"") == false);
		assert(has(res, "\"result\":\"ok1\\nok2\\nok3\\tCaf\xc3\xa9\""));
	}

	/* 2. Source limit: 16384 succeeds, 16385 refused, empty/NUL/non-MacRoman/bad args refused. */
	{
		Rig rig;
		const std::string max_src(NS_GA_MAX_SCRIPT_SOURCE_BYTES, 'x');
		rig.start("{\"nonce\":\"rs_max\",\"verb\":\"run_script\",\"args\":{\"script\":\"" + max_src + "\"}}");
		uint32_t total = 0;
		std::string got = content_of_first_packet(rig, &total);
		assert(total == NS_GA_MAX_SCRIPT_SOURCE_BYTES);
		while (got.size() < total) {
			assert(rig.more(static_cast<uint32_t>(got.size())) == NS_GA_RESULT_OK);
			got.append(reinterpret_cast<const char *>(rig.mem.ram) + 0x2000u, rig.regs[2]);
		}
		assert(got == max_src);
		const std::string nsgs = make_nsgs_reply(NS_GA_SCRIPT_STAGE_OK, 0u, 0, "done");
		assert(rig.part(0, nsgs) == NS_GA_RESULT_OK);
		assert(rig.finish(static_cast<uint32_t>(nsgs.size())) == NS_GA_RESULT_OK);
		assert(has(rig.result(), "\"ok\":true"));

		const std::string bad_reqs[] = {
			"{\"verb\":\"run_script\"}",
			"{\"verb\":\"run_script\",\"args\":{}}",
			"{\"verb\":\"run_script\",\"args\":{\"script\":\"\"}}",
			"{\"verb\":\"run_script\",\"args\":{\"script\":\"a\\u0000b\"}}",
			"{\"verb\":\"run_script\",\"args\":{\"script\":\"a\nb\"}}",
			"{\"verb\":\"run_script\",\"args\":{\"script\":\"a\\u001bb\"}}",
			"{\"verb\":\"run_script\",\"args\":{\"script\":\"\xe6\xbc\xa2\"}}",
			"{\"verb\":\"run_script\",\"args\":{\"script\":\"" + std::string(NS_GA_MAX_SCRIPT_SOURCE_BYTES + 1, 'x') + "\"}}",
			"{\"verb\":\"run_script\",\"args\":{\"script\":\"1+1\",\"extra\":1}}",
			"{\"verb\":\"run_script\",\"args\":{\"script\":\"1+1\",\"name\":\"Finder\"}}",
			"{\"verb\":\"activate\",\"args\":{\"name\":\"Finder\",\"script\":\"1+1\"}}",
		};
		for (const std::string &json : bad_reqs) {
			rig.clk.now_ms += 600;
			rig.poll();
			assert(has(rig.rpc(json), "\"outcome\":\"refused\""));
		}
	}

	/* 3. "NSGS" stages, flags, and 32768-byte result limit. */
	{
		std::string r = answer_run_script(
			"{\"nonce\":\"rs_c\",\"verb\":\"run_script\",\"args\":{\"script\":\"bad\"}}",
			make_nsgs_reply(NS_GA_SCRIPT_STAGE_COMPILE, 0u, -2741, "Expected end of line\rdetail"));
		assert(has(r, "\"ok\":true") && has(r, "\"outcome\":\"ok\""));
		assert(has(r, "\"stage\":\"compile\",\"error_number\":-2741,\"truncated\":false,\"blocked\":false"));
		assert(has(r, "\"result\":\"Expected end of line\\ndetail\""));

		r = answer_run_script(
			"{\"nonce\":\"rs_r\",\"verb\":\"run_script\",\"args\":{\"script\":\"run\"}}",
			make_nsgs_reply(NS_GA_SCRIPT_STAGE_RUN, NS_GA_SCRIPT_FLAG_BLOCKED, -1708, "run script blocked"));
		assert(has(r, "\"stage\":\"run\",\"error_number\":-1708,\"truncated\":false,\"blocked\":true"));
		assert(has(r, "\"result\":\"run script blocked\""));

		r = answer_run_script(
			"{\"nonce\":\"rs_d\",\"verb\":\"run_script\",\"args\":{\"script\":\"disp\"}}",
			make_nsgs_reply(NS_GA_SCRIPT_STAGE_DISPLAY, NS_GA_SCRIPT_FLAG_TRUNCATED | NS_GA_SCRIPT_FLAG_BLOCKED,
			                -1700, "display err"));
		assert(has(r, "\"stage\":\"display\",\"error_number\":-1700,\"truncated\":true,\"blocked\":true"));

		const std::string max_res(NS_GA_MAX_SCRIPT_RESULT_BYTES, 'z');
		r = answer_run_script(
			"{\"nonce\":\"rs_32k\",\"verb\":\"run_script\",\"args\":{\"script\":\"big\"}}",
			make_nsgs_reply(NS_GA_SCRIPT_STAGE_OK, NS_GA_SCRIPT_FLAG_TRUNCATED, 0, max_res));
		assert(has(r, "\"ok\":true") && has(r, "\"truncated\":true") && has(r, max_res.c_str()));
	}

	/* 4. Malformed "NSGS" replies resolve as refused with result:null. */
	{
		std::string bad_magic = make_nsgs_reply(NS_GA_SCRIPT_STAGE_OK, 0u, 0, "hi");
		bad_magic[0] = 'X';
		std::string bad_len_mismatch = make_nsgs_reply(NS_GA_SCRIPT_STAGE_OK, 0u, 0, "hi");
		write_be32_raw(reinterpret_cast<uint8_t *>(&bad_len_mismatch[12]), 3u);
		std::string bad_oversize = make_nsgs_reply(NS_GA_SCRIPT_STAGE_OK, 0u, 0,
		                                           std::string(NS_GA_MAX_SCRIPT_RESULT_BYTES + 1, 'q'));
		const std::string bad_replies[] = {
			"",
			std::string(15, '\0'),
			bad_magic,
			make_nsgs_reply(4u, 0u, 0, "bad-stage"),
			make_nsgs_reply(NS_GA_SCRIPT_STAGE_OK, 0x04u, 0, "bad-flag"),
			make_nsgs_reply(NS_GA_SCRIPT_STAGE_OK, 0u, 0, "bad-rsv", 1u),
			bad_len_mismatch,
			bad_oversize,
		};
		for (const std::string &bytes : bad_replies) {
			const std::string r = answer_run_script(
				"{\"nonce\":\"rs_bad\",\"verb\":\"run_script\",\"args\":{\"script\":\"1+1\"}}", bytes);
			assert(has(r, "\"outcome\":\"refused\"") && has(r, "\"result\":null") &&
			       has(r, "invalid run_script reply"));
		}
	}

	/* 5. Timeouts: 10s default, 30s max (regardless of JSON key order), 100ms min, 15s cap for others. */
	{
		Rig rig;
		rig.start("{\"nonce\":\"t_def\",\"verb\":\"run_script\",\"args\":{\"script\":\"1+1\"}}");
		assert(rig.check() == NS_GA_RESULT_OK && rig.regs[1] > 5000u && rig.regs[1] <= 10000u);
		const std::string ok = make_nsgs_reply(NS_GA_SCRIPT_STAGE_OK, 0u, 0, "2");
		assert(rig.part(0, ok) == NS_GA_RESULT_OK && rig.finish(static_cast<uint32_t>(ok.size())) == NS_GA_RESULT_OK);
		assert(has(rig.result(), "\"ok\":true"));

		/* timeout_ms before verb in JSON must still get 30000ms for run_script. */
		rig.start("{\"timeout_ms\":30000,\"nonce\":\"t_30\",\"verb\":\"run_script\",\"args\":{\"script\":\"1+1\"}}");
		assert(rig.check() == NS_GA_RESULT_OK && rig.regs[1] > 15000u && rig.regs[1] <= 30000u);
		assert(rig.part(0, ok) == NS_GA_RESULT_OK && rig.finish(static_cast<uint32_t>(ok.size())) == NS_GA_RESULT_OK);
		assert(has(rig.result(), "\"ok\":true"));

		/* >30000ms clamped to 30000ms for run_script. */
		rig.start("{\"nonce\":\"t_clamp\",\"verb\":\"run_script\",\"timeout_ms\":99999,\"args\":{\"script\":\"1+1\"}}");
		assert(rig.check() == NS_GA_RESULT_OK && rig.regs[1] <= 30000u && rig.regs[1] > 15000u);
		assert(rig.part(0, ok) == NS_GA_RESULT_OK && rig.finish(static_cast<uint32_t>(ok.size())) == NS_GA_RESULT_OK);
		assert(has(rig.result(), "\"ok\":true"));

		/* 100ms min accepted; 99ms refused; non-script still clamped at 15000ms. */
		rig.start("{\"nonce\":\"t_min\",\"verb\":\"run_script\",\"timeout_ms\":100,\"args\":{\"script\":\"1+1\"}}");
		assert(rig.check() == NS_GA_RESULT_OK && rig.regs[1] <= 100u);
		assert(rig.part(0, ok) == NS_GA_RESULT_OK && rig.finish(static_cast<uint32_t>(ok.size())) == NS_GA_RESULT_OK);
		assert(has(rig.result(), "\"ok\":true"));

		rig.clk.now_ms += 600;
		rig.poll();
		assert(has(rig.rpc("{\"verb\":\"run_script\",\"timeout_ms\":99,\"args\":{\"script\":\"1+1\"}}"),
		           "\"outcome\":\"refused\""));

		rig.start("{\"timeout_ms\":30000,\"nonce\":\"t_other\",\"verb\":\"test_work\",\"args\":{}}");
		assert(rig.check() == NS_GA_RESULT_OK && rig.regs[1] <= 15000u);
		assert(rig.finish(0) == NS_GA_RESULT_OK && has(rig.result(), "\"ok\":true"));
	}

	/* 6. agent_info & agent-outdated when agent lacks NS_GA_VERB_RUN_SCRIPT capability bit. */
	{
		Rig rig;
		assert(has(rig.rpc("{\"verb\":\"agent_info\"}"), "\"read\",\"run_script\""));
		rig.caps = NS_GA_POLL_CAPS | 0x1eu | (1u << NS_GA_VERB_READ);
		rig.clk.now_ms += 600;
		assert(rig.poll() == NS_GA_RESULT_IDLE);
		const std::string info = rig.rpc("{\"verb\":\"agent_info\"}");
		assert(has(info, "\"read\"") && !has(info, "\"run_script\""));

		std::string refused;
		std::atomic<bool> done(false);
		std::thread t([&] {
			refused = rig.rpc("{\"verb\":\"run_script\",\"args\":{\"script\":\"1+1\"}}");
			done = true;
		});
		while (!done) {
			assert(rig.poll() == NS_GA_RESULT_IDLE);
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		t.join();
		assert(has(refused, "\"outcome\":\"refused\"") && has(refused, "agent-outdated"));
		assert(has(refused, "\"started\":false,\"stopped\":true"));
	}
}

void test_writable_share_reservation() {
	struct ShareMock {
		std::atomic<bool> has_writable{false};
		std::atomic<int> commit_calls{0};
		bool commit_result = true;
	};
	auto has_fn = [](void *opaque) -> bool {
		return static_cast<ShareMock *>(opaque)->has_writable.load();
	};
	auto commit_fn = [](void *opaque) -> bool {
		ShareMock *m = static_cast<ShareMock *>(opaque);
		++m->commit_calls;
		return m->commit_result;
	};
	auto try_add_writable = [&](ShareMock &mock, char *err_buf, size_t err_cap) -> bool {
		return ns_guest_agent_commit_writable_share(commit_fn, &mock, err_buf, err_cap);
	};

	/* 1. Existing writable Shared Folder refuses run_script before queueing; read-only allows it. */
	{
		Rig rig;
		ShareMock mock;
		mock.has_writable = true;
		ns_guest_agent_set_writable_share_hook(has_fn, &mock);

		const std::string ref = rig.rpc("{\"nonce\":\"ws1\",\"verb\":\"run_script\",\"args\":{\"script\":\"1+1\"}}");
		assert(has(ref, "\"outcome\":\"refused\"") && has(ref, "Writable Shared Folders"));
		assert(has(ref, "\"started\":false,\"stopped\":true"));
		assert(rig.poll() == NS_GA_RESULT_IDLE); /* guest never saw the refused script */

		/* Only read-only roots mounted -> hook returns false -> run_script allowed. */
		mock.has_writable = false;
		rig.start("{\"nonce\":\"ws2\",\"verb\":\"run_script\",\"args\":{\"script\":\"1+1\"}}");
		const std::string ok = make_nsgs_reply(NS_GA_SCRIPT_STAGE_OK, 0u, 0, "2");
		assert(rig.part(0, ok) == NS_GA_RESULT_OK && rig.finish(static_cast<uint32_t>(ok.size())) == NS_GA_RESULT_OK);
		assert(has(rig.result(), "\"ok\":true"));
	}

	/* 2. Two-way lock: writable add refused while run_script is Pending or InFlight,
	 *    allowed during non-script verbs and after clean run_script completion. */
	{
		Rig rig;
		ShareMock mock;
		ns_guest_agent_set_writable_share_hook(has_fn, &mock);
		char err_buf[256] = {};

		/* Allowed when idle. */
		assert(try_add_writable(mock, err_buf, sizeof(err_buf)) && mock.commit_calls == 1);

		/* Pending run_script refuses writable add (wait deterministically via wake_cpu). */
		rig.clk.now_ms += 500;
		assert(rig.poll() == NS_GA_RESULT_IDLE);
		std::atomic<bool> pending_entered(false);
		auto wake_cb = [](void *opaque) -> bool {
			static_cast<std::atomic<bool> *>(opaque)->store(true);
			return true;
		};
		rig.caller = std::thread([&] {
			rig.reply = ns_guest_agent_rpc_request(
				"{\"nonce\":\"ws_p\",\"verb\":\"run_script\",\"args\":{\"script\":\"1+1\"}}",
				wake_cb, &pending_entered, fake_now_ms, &rig.clk);
		});
		while (!pending_entered.load())
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		assert(!try_add_writable(mock, err_buf, sizeof(err_buf)));
		assert(strstr(err_buf, "AppleScript") != nullptr);
		assert(mock.commit_calls == 1); /* commit callback never invoked while blocked */

		/* Pick up via poll -> InFlight -> still refused. */
		for (int i = 0; i < 1000 && rig.poll() != NS_GA_RESULT_OK; ++i)
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		assert(rig.regs[0] == NS_GA_RESULT_OK);
		rig.seq = rig.regs[1];
		assert(!try_add_writable(mock, err_buf, sizeof(err_buf)));
		assert(mock.commit_calls == 1);

		/* Finish cleanly -> writable add succeeds again. */
		const std::string ok = make_nsgs_reply(NS_GA_SCRIPT_STAGE_OK, 0u, 0, "2");
		assert(rig.part(0, ok) == NS_GA_RESULT_OK && rig.finish(static_cast<uint32_t>(ok.size())) == NS_GA_RESULT_OK);
		assert(has(rig.result(), "\"ok\":true"));
		assert(try_add_writable(mock, err_buf, sizeof(err_buf)) && mock.commit_calls == 2);

		/* Non-script verb (test_work) in flight does NOT block writable add. */
		rig.start_work();
		assert(try_add_writable(mock, err_buf, sizeof(err_buf)) && mock.commit_calls == 3);
		assert(rig.finish(0) == NS_GA_RESULT_OK);
		assert(has(rig.result(), "\"ok\":true"));
	}

	/* 3. Unconfirmed stop on timeout: blocks both writable add and run_script;
	 *    rejected poll does not clear it; clean idle poll clears it. */
	{
		Rig rig;
		ShareMock mock;
		ns_guest_agent_set_writable_share_hook(has_fn, &mock);
		char err_buf[256] = {};

		rig.start("{\"nonce\":\"ws_to\",\"verb\":\"run_script\",\"timeout_ms\":100,\"args\":{\"script\":\"loop\"}}");
		assert(has(rig.result(), "\"outcome\":\"timeout\"") && has(rig.reply, "\"started\":true,\"stopped\":false"));
		assert(!try_add_writable(mock, err_buf, sizeof(err_buf)));
		assert(mock.commit_calls == 0);

		rig.clk.now_ms += 600;
		const std::string refused = rig.rpc("{\"nonce\":\"ws_next\",\"verb\":\"run_script\",\"args\":{\"script\":\"1+1\"}}");
		assert(has(refused, "\"outcome\":\"refused\"") && has(refused, "unconfirmed"));

		/* Bad-nonce poll must NOT clear script_writable_share_unconfirmed. */
		rig.nonce = kNonceB;
		assert(rig.poll() == NS_GA_RESULT_BAD_NONCE);
		rig.nonce = kNonceA;
		assert(!try_add_writable(mock, err_buf, sizeof(err_buf)));

		/* Clean idle poll clears it -> both writable add and run_script succeed. */
		assert(rig.poll() == NS_GA_RESULT_IDLE);
		assert(try_add_writable(mock, err_buf, sizeof(err_buf)) && mock.commit_calls == 1);
		rig.start("{\"nonce\":\"ws_after\",\"verb\":\"run_script\",\"args\":{\"script\":\"1+1\"}}");
		const std::string ok = make_nsgs_reply(NS_GA_SCRIPT_STAGE_OK, 0u, 0, "2");
		assert(rig.part(0, ok) == NS_GA_RESULT_OK && rig.finish(static_cast<uint32_t>(ok.size())) == NS_GA_RESULT_OK);
		assert(has(rig.result(), "\"ok\":true"));
	}

	/* 4. Unconfirmed stop on cancel: cleared by ns_guest_agent_reset_guest_session() (restart). */
	{
		Rig rig;
		ShareMock mock;
		ns_guest_agent_set_writable_share_hook(has_fn, &mock);
		char err_buf[256] = {};

		rig.start("{\"nonce\":\"ws_can\",\"verb\":\"run_script\",\"timeout_ms\":10000,\"args\":{\"script\":\"loop\"}}");
		assert(has(rig.rpc("{\"nonce\":\"c1\",\"verb\":\"cancel\",\"args\":{\"request\":\"ws_can\"}}"), "\"found\":true"));
		assert(has(rig.result(), "\"outcome\":\"cancelled\"") && has(rig.reply, "\"started\":true,\"stopped\":false"));
		assert(!try_add_writable(mock, err_buf, sizeof(err_buf)));

		ns_guest_agent_reset_guest_session();
		assert(try_add_writable(mock, err_buf, sizeof(err_buf)) && mock.commit_calls == 1);
	}

	/* 5. Snapshot quiesce preserves immediate cancel-and-save (stopped=false) and sets unconfirmed;
	 *    ns_guest_agent_on_snapshot_restore() clears unconfirmed (both post-quiesce and mid-script). */
	{
		Rig rig;
		ShareMock mock;
		ns_guest_agent_set_writable_share_hook(has_fn, &mock);
		char err_buf[256] = {};

		rig.start("{\"nonce\":\"ws_q\",\"verb\":\"run_script\",\"timeout_ms\":10000,\"args\":{\"script\":\"loop\"}}");
		const auto began = std::chrono::steady_clock::now();
		ns_guest_agent_prepare_snapshot_quiesce();
		assert(std::chrono::steady_clock::now() - began < std::chrono::milliseconds(500));
		assert(has(rig.result(), "\"outcome\":\"interrupted\"") && has(rig.reply, "\"started\":true,\"stopped\":false"));
		assert(!try_add_writable(mock, err_buf, sizeof(err_buf)));

		ns_guest_agent_configure(true, kNonceB);
		ns_guest_agent_on_snapshot_restore();
		assert(try_add_writable(mock, err_buf, sizeof(err_buf)) && mock.commit_calls == 1);
		rig.nonce = kNonceB;

		/* Snapshot restore directly mid-run_script also leaves unconfirmed cleared. */
		rig.start("{\"nonce\":\"ws_r2\",\"verb\":\"run_script\",\"timeout_ms\":10000,\"args\":{\"script\":\"loop\"}}");
		ns_guest_agent_configure(true, kNonceA);
		ns_guest_agent_on_snapshot_restore();
		assert(has(rig.result(), "\"outcome\":\"stale-session\"") && has(rig.reply, "\"started\":true,\"stopped\":false"));
		assert(try_add_writable(mock, err_buf, sizeof(err_buf)) && mock.commit_calls == 2);
		rig.nonce = kNonceA;

		/* Quiesce during non-script test_work does NOT set script_writable_share_unconfirmed. */
		rig.start_work();
		ns_guest_agent_prepare_snapshot_quiesce();
		assert(has(rig.result(), "\"outcome\":\"interrupted\"") && has(rig.reply, "\"started\":true,\"stopped\":false"));
		assert(try_add_writable(mock, err_buf, sizeof(err_buf)) && mock.commit_calls == 3);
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
	test_long_request_in_parts();
	test_long_reply_in_parts();
	test_parts_need_a_long_request();
	test_check_deadline_and_heartbeat();
	test_cancel();
	test_lost_agent();
	test_parts_ask_for_the_right_access();
	test_contents_stay_out_of_the_log();
	test_session_changes_during_parts();
	test_line_breaks_only_in_text();
	test_read_request();
	test_read_file_reply();
	test_read_folder_reply();
	test_post_deadline_part_vs_cancel();
	test_run_script_request_reply_limits_and_timeouts();
	test_writable_share_reservation();
	printf("guest_agent_bridge_test: ALL PASS\n");
	return 0;
}
