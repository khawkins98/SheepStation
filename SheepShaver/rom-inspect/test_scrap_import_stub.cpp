/*
 * #3741: offline model of the GetScrap staged-import replay stub
 * (src/include/scrap_import_stub_bytes.hpp).
 *
 * WHY. The stub is hand-encoded 68k that runs between the trap dispatcher and
 * the ROM's GetScrap. A wrong branch displacement or an unbalanced push would
 * corrupt the caller's Pascal frame or skip the ROM routine, and the live lane
 * would only show that as a hang or garbage. This test executes the exact
 * published bytes on a tiny model of the 68k subset they use, with the A-line
 * traps and the host EmulOp steps mocked, and checks:
 *   - SP and D0-D2/A0-A1 at the tail JMP equal their entry values;
 *   - the JMP lands on the ROM GetScrap address passed in;
 *   - the guest call sequence (ScriptUtil x2, ZeroScrap, then per item
 *     NewPtrSysClear / PutScrap(len,type,block) / DisposePtr);
 *   - an allocation failure skips PutScrap and DisposePtr(NIL);
 *   - a FILL refusal still disposes the block and skips PutScrap;
 *   - an unchanged pasteboard makes no guest call at all.
 * Then it mutates the stub (displacements, pushes, step numbers) and requires
 * every mutation to fail at least one scenario (mutation control).
 *
 * NOT ESTABLISHED: real 68k emulator semantics beyond this subset, or the
 * ROM's own trap behaviour. Live coverage is make e2e-clipboard-922.
 */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "emul_op_catalog.h"
#include "scrap_import_stub_bytes.hpp"

static int g_failures = 0;
static int g_checks = 0;
#define CHECK(c) do { ++g_checks; if (!(c)) { std::fprintf(stderr, "FAIL: %s (line %d)\n", #c, __LINE__); ++g_failures; } } while (0)

static const uint32_t kStubBase = 0x502fd000u;
static const uint32_t kRomGetScrap = 0x5001a2b4u;
static const uint16_t kEmul = (uint16_t)(M68K_EMUL_OPCODE_BASE + M68K_EMUL_SELECTOR_GET_SCRAP);

struct Item { uint32_t type; uint32_t len; };

struct Scenario {
	bool changed;
	std::vector<Item> items;
	std::vector<bool> alloc_ok;   // per item
	std::vector<bool> fill_ok;    // per item (when allocated)
};

struct Model {
	std::vector<uint8_t> code;
	uint32_t d[8], a[8];
	std::map<uint32_t, uint8_t> mem;  // sparse guest RAM (stack)
	std::vector<std::string> calls;
	const Scenario *sc;
	size_t cursor;
	uint32_t next_block;
	bool z, n;
	std::string error;
	uint32_t script_seen, region_seen;

	uint32_t rd32(uint32_t ad) {
		return ((uint32_t)mem[ad] << 24) | ((uint32_t)mem[ad + 1] << 16) |
		       ((uint32_t)mem[ad + 2] << 8) | mem[ad + 3];
	}
	void wr32(uint32_t ad, uint32_t v) {
		mem[ad] = v >> 24; mem[ad + 1] = v >> 16; mem[ad + 2] = v >> 8; mem[ad + 3] = v;
	}
	void push32(uint32_t v) { a[7] -= 4; wr32(a[7], v); }
	void push16(uint16_t v) { a[7] -= 2; mem[a[7]] = v >> 8; mem[a[7] + 1] = v; }
	uint32_t pop32() { uint32_t v = rd32(a[7]); a[7] += 4; return v; }
	uint16_t pop16() { uint16_t v = (mem[a[7]] << 8) | mem[a[7] + 1]; a[7] += 2; return v; }
	uint16_t w(uint32_t pc) {
		uint32_t off = pc - kStubBase;
		if (off + 1 >= code.size()) { error = "pc left the stub"; return 0x4afc; }
		return (code[off] << 8) | code[off + 1];
	}
	uint32_t l(uint32_t pc) { return ((uint32_t)w(pc) << 16) | w(pc + 2); }
	void flags(uint32_t v) { z = v == 0; n = (int32_t)v < 0; }
	void clobber() { d[0] = 0xdead0000; d[1] = 0xdead0001; d[2] = 0xdead0002; a[0] = 0xdead0008; a[1] = 0xdead0009; }

	void trap(uint16_t word) {
		switch (word) {
		case 0xa8b5: {  // ScriptUtil: selector.l, arg.w, result.l
			uint32_t sel = pop32(); uint16_t var = pop16();
			if (sel != 0x84020008) error = "unexpected ScriptUtil selector";
			calls.push_back(var == 18 ? "ScriptUtil(sys)" : var == 40 ? "ScriptUtil(region)" : "ScriptUtil(?)");
			clobber();
			wr32(a[7], var == 18 ? 1 : 14);  // result: smJapanese-like script 1, region 14
			break;
		}
		case 0xa9fc:  // ZeroScrap: result.l
			calls.push_back("ZeroScrap");
			clobber(); wr32(a[7], 0);
			break;
		case 0xa71e: {  // NewPtrSysClear: d0 size -> a0
			uint32_t size = d[0];
			bool ok = sc->alloc_ok[cursor];
			char b[64]; std::snprintf(b, sizeof b, "NewPtr(%u)", size);
			calls.push_back(b);
			if (ok) { a[0] = next_block; next_block += 0x10000; d[0] = 0; }
			else { a[0] = 0; d[0] = (uint32_t)-108; }
			break;
		}
		case 0xa9fe: {  // PutScrap(length, theType, source): result.l
			uint32_t src = pop32(), type = pop32(), len = pop32();
			char b[96]; std::snprintf(b, sizeof b, "PutScrap(%u,%08x,%08x)", len, type, src);
			calls.push_back(b);
			clobber(); wr32(a[7], 0);
			break;
		}
		case 0xa01f: {
			char b[64]; std::snprintf(b, sizeof b, "DisposePtr(%08x)", a[0]);
			calls.push_back(b);
			if (a[0] == 0) error = "DisposePtr(NIL)";
			d[0] = 0;
			break;
		}
		default: error = "unknown trap"; break;
		}
	}

	void emul() {
		if (d[2] != kScrapImportMagic) { error = "EmulOp without magic"; return; }
		switch (d[1]) {
		case kScrapImportStepStage: d[0] = sc->changed ? 1 : 0; break;
		case kScrapImportStepConvert:
			script_seen = d[0]; region_seen = a[0]; cursor = 0;
			d[0] = (uint32_t)sc->items.size(); break;
		case kScrapImportStepNext:
			d[0] = cursor < sc->items.size() ? sc->items[cursor].len : 0; break;
		case kScrapImportStepFill: {
			const Item &it = sc->items[cursor];
			bool ok = a[0] != 0 && sc->fill_ok[cursor];
			calls.push_back(a[0] ? (ok ? "FILL" : "FILL-refused") : "FILL-nil");
			++cursor;
			d[0] = ok ? 1 : 0;
			if (ok) { d[1] = it.len; d[2] = it.type; }
			break;
		}
		case kScrapImportStepDone: calls.push_back("DONE"); break;
		case kScrapImportStepFinish: calls.push_back("FINISH"); break;
		default: error = "bad step"; break;
		}
	}

	// Returns the JMP target, or 0 on a model error.
	uint32_t run() {
		uint32_t pc = kStubBase;
		for (int steps = 0; steps < 2000 && error.empty(); ++steps) {
			uint16_t op = w(pc);
			if (op == 0x48e7 && w(pc + 2) == 0xe0c0) {  // movem.l d0-d2/a0-a1,-(sp)
				push32(a[1]); push32(a[0]); push32(d[2]); push32(d[1]); push32(d[0]); pc += 4;
			} else if (op == 0x4cdf && w(pc + 2) == 0x0307) {
				d[0] = pop32(); d[1] = pop32(); d[2] = pop32(); a[0] = pop32(); a[1] = pop32(); pc += 4;
			} else if ((op & 0xff00) == 0x7200) { d[1] = (uint32_t)(int32_t)(int8_t)(op & 0xff); flags(d[1]); pc += 2;
			} else if (op == 0x243c) { d[2] = l(pc + 2); flags(d[2]); pc += 6;
			} else if (op == kEmul) { emul(); pc += 2;
			} else if (op == 0x4a80) { flags(d[0]); pc += 2;
			} else if (op == 0x6700) { int16_t disp = (int16_t)w(pc + 2); pc = z ? pc + 2 + disp : pc + 4;
			} else if ((op & 0xff00) == 0x6700) { int8_t disp = (int8_t)(op & 0xff); pc = z ? pc + 2 + disp : pc + 2;
			} else if ((op & 0xff00) == 0x6000) { int8_t disp = (int8_t)(op & 0xff); pc = pc + 2 + disp;
			} else if (op == 0x598f) { a[7] -= 4; pc += 2;
			} else if (op == 0x588f) { a[7] += 4; pc += 2;
			} else if (op == 0x3f3c) { push16(w(pc + 2)); pc += 4;
			} else if (op == 0x2f3c) { push32(l(pc + 2)); pc += 6;
			} else if (op == 0x205f) { a[0] = pop32(); pc += 2;
			} else if (op == 0x201f) { d[0] = pop32(); flags(d[0]); pc += 2;
			} else if (op == 0x2f08) { push32(a[0]); pc += 2;
			} else if (op == 0x2f01) { push32(d[1]); pc += 2;
			} else if (op == 0x2f02) { push32(d[2]); pc += 2;
			} else if (op == 0x2f2f) { uint32_t v = rd32(a[7] + w(pc + 2)); push32(v); pc += 4;
			} else if (op == 0x2008) { d[0] = a[0]; flags(d[0]); pc += 2;
			} else if ((op & 0xf000) == 0xa000) { trap(op); pc += 2;
			} else if (op == 0x4ef9) { return l(pc + 2);
			} else if (op == 0x4e71) { pc += 2;
			} else { error = "unmodelled opcode"; }
		}
		if (error.empty()) error = "step budget exhausted";
		return 0;
	}
};

// Runs one scenario; returns "" on success or a reason.
static std::string run_scenario(const std::vector<uint8_t> &code, const Scenario &sc,
                                const std::vector<std::string> &expect)
{
	Model m;
	m.code = code;
	m.sc = &sc; m.cursor = 0; m.next_block = 0x00100000; m.z = m.n = false;
	m.script_seen = m.region_seen = 0xffffffff;
	for (int i = 0; i < 8; ++i) { m.d[i] = 0x11110000 + i; m.a[i] = 0x22220000 + i; }
	m.a[7] = 0x0003f000;
	// The caller's Pascal frame: result slot, hDest, theType, &offset, return address.
	m.push32(0x0); m.push32(0x00aa0000); m.push32(0x54455854); m.push32(0x00bb0000); m.push32(0x00cc1234);
	const uint32_t sp0 = m.a[7];
	std::map<uint32_t, uint8_t> frame0 = m.mem;
	uint32_t d0[3] = {m.d[0], m.d[1], m.d[2]}, a0[2] = {m.a[0], m.a[1]};
	const uint32_t target = m.run();
	if (!m.error.empty()) return m.error;
	if (target != kRomGetScrap) return "tail JMP target wrong";
	if (m.a[7] != sp0) return "SP not restored";
	if (m.d[0] != d0[0] || m.d[1] != d0[1] || m.d[2] != d0[2] || m.a[0] != a0[0] || m.a[1] != a0[1])
		return "scratch registers not restored";
	for (uint32_t ad = sp0; ad < sp0 + 20; ++ad)
		if (m.mem[ad] != frame0[ad]) return "caller frame changed";
	if (sc.changed && (m.script_seen != 1 || m.region_seen != 14)) return "script/region not passed to CONVERT";
	if (m.calls != expect) {
		std::string got;
		for (size_t i = 0; i < m.calls.size(); ++i) got += m.calls[i] + " ";
		return "call sequence: " + got;
	}
	return "";
}

struct Case { const char *name; Scenario sc; std::vector<std::string> expect; };

static std::vector<Case> cases()
{
	std::vector<Case> cs;
	cs.push_back(Case{"unchanged", Scenario{false, {}, {}, {}}, {}});
	cs.push_back(Case{"changed-empty", Scenario{true, {}, {}, {}},
		{"ScriptUtil(sys)", "ScriptUtil(region)", "ZeroScrap", "FINISH"}});
	cs.push_back(Case{"two-items", Scenario{true,
		{{0x54455854, 28837}, {0x75747874, 57674}}, {true, true}, {true, true}},
		{"ScriptUtil(sys)", "ScriptUtil(region)", "ZeroScrap",
		 "NewPtr(28837)", "FILL", "PutScrap(28837,54455854,00100000)", "DONE", "DisposePtr(00100000)",
		 "NewPtr(57674)", "FILL", "PutScrap(57674,75747874,00110000)", "DONE", "DisposePtr(00110000)",
		 "FINISH"}});
	cs.push_back(Case{"alloc-fail-first", Scenario{true,
		{{0x75747874, 900000}, {0x54455854, 5}}, {false, true}, {true, true}},
		{"ScriptUtil(sys)", "ScriptUtil(region)", "ZeroScrap",
		 "NewPtr(900000)", "FILL-nil",
		 "NewPtr(5)", "FILL", "PutScrap(5,54455854,00100000)", "DONE", "DisposePtr(00100000)",
		 "FINISH"}});
	cs.push_back(Case{"fill-refused", Scenario{true,
		{{0x50494354, 4096}}, {true}, {false}},
		{"ScriptUtil(sys)", "ScriptUtil(region)", "ZeroScrap",
		 "NewPtr(4096)", "FILL-refused", "DisposePtr(00100000)", "FINISH"}});
	return cs;
}

int main()
{
	const std::vector<uint8_t> stub = ScrapImportStubBytes(kEmul, kRomGetScrap);
	CHECK(stub.size() == kScrapImportStubSize);
	CHECK(kScrapImportStubOffset == 0x2fd000u && kScrapImportStubValidation == 0x100u);
	CHECK(kScrapImportStubOffset + kScrapImportStubValidation <= 0x2fd118u);  // AddrMap
	for (int k = 0; k < 6; ++k)
		CHECK(((stub[kScrapImportEmulOpOffsets[k]] << 8) | stub[kScrapImportEmulOpOffsets[k] + 1]) == kEmul);

	const std::vector<Case> cs = cases();
	for (size_t i = 0; i < cs.size(); ++i) {
		const std::string why = run_scenario(stub, cs[i].sc, cs[i].expect);
		if (!why.empty()) std::fprintf(stderr, "scenario %s: %s\n", cs[i].name, why.c_str());
		CHECK(why.empty());
	}

	// Mutation control: each single-byte change below must break a scenario.
	struct Mut { const char *name; size_t off; uint8_t val; };
	static const Mut muts[] = {
		{"beq.w done disp (skips restore)", 0x13, 0x86},
		{"beq.w finish disp", 0x53, 0x36},
		{"beq.w dispose disp", 0x67, 0x1c},
		{"beq.s skip-dispose", 0x85, 0x00},
		{"bra.s loop disp", 0x89, 0xbc},
		{"movem save mask", 0x03, 0x80},
		{"movem restore mask", 0x97, 0x03},
		{"PutScrap source offset", 0x71, 0x08},
		{"STAGE step", 0x05, kScrapImportStepNext},
		{"FILL step", 0x59, kScrapImportStepNext},
		{"region selector", 0x27, 0x12},
		{"ZeroScrap result pop", 0x42, 0x50},
		{"magic", 0x5f, 0x51},
		{"tail target", 0x9d, 0x00},
	};
	for (size_t i = 0; i < sizeof(muts) / sizeof(muts[0]); ++i) {
		std::vector<uint8_t> mut = stub;
		CHECK(muts[i].off < mut.size() && mut[muts[i].off] != muts[i].val);
		mut[muts[i].off] = muts[i].val;
		bool caught = false;
		for (size_t j = 0; j < cs.size() && !caught; ++j)
			caught = !run_scenario(mut, cs[j].sc, cs[j].expect).empty();
		if (!caught) std::fprintf(stderr, "mutation survived: %s\n", muts[i].name);
		CHECK(caught);
	}

	if (g_failures) {
		std::fprintf(stderr, "test_scrap_import_stub: %d of %d checks FAILED\n", g_failures, g_checks);
		return 1;
	}
	std::printf("test_scrap_import_stub: %d checks passed\n", g_checks);
	return 0;
}
