/*
 * test_pk_device_tree.cpp - Portable standalone unit tests for New Classic's
 * packed Open Firmware device-tree builder and serializer (#3736).
 */

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "pk_device_tree.h"
#include "ether_ndrv_patch.h"

static uint32_t read_be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void test_nodes_props_and_overwrite()
{
	std::vector<PkDtNode> tree;
	const size_t root = pk_dt_node(tree, 0);
	assert(root == 0);
	pk_dt_str(tree, root, "name", "device-tree", "root");
	pk_dt_cell(tree, root, "#address-cells", 0x01020304u, "cells");

	const size_t child1 = pk_dt_node(tree, root);
	const size_t child2 = pk_dt_node(tree, root);
	assert(child1 == 1 && child2 == 2);
	assert(tree[root].kids.size() == 2);
	assert(tree[root].kids[0] == child1 && tree[root].kids[1] == child2);

	pk_dt_str(tree, child1, "name", "mac-io", "c1");
	pk_dt_cell(tree, child1, "AAPL,address", 0xf3000000u, "initial");
	assert(pk_dt_prop_count(tree) == 4);

	/* Overwriting an existing property updates its value/source in place. */
	pk_dt_cell(tree, child1, "AAPL,address", 0xf4000000u, "updated");
	assert(pk_dt_prop_count(tree) == 4);

	const PkDtProp *addr = pk_dt_get(tree, child1, "AAPL,address");
	assert(addr != NULL);
	assert(addr->val.size() == 4);
	assert(read_be32(&addr->val[0]) == 0xf4000000u);
	assert(addr->src == "updated");

	const PkDtProp *name = pk_dt_get(tree, root, "name");
	assert(name != NULL);
	assert(name->val.size() == std::strlen("device-tree") + 1);
	assert(std::strcmp((const char *)&name->val[0], "device-tree") == 0);

	assert(pk_dt_get(tree, root, "missing") == NULL);
	assert(pk_dt_get(tree, 99, "name") == NULL);
}

static void test_serialization_alignment_and_determinism()
{
	std::vector<PkDtNode> tree;
	const size_t root = pk_dt_node(tree, 0);
	pk_dt_str(tree, root, "name", "dt", "src");           /* 3 bytes -> padded to 4 */
	pk_dt_cell(tree, root, "cell", 0x12345678u, "src");   /* 4 bytes -> no pad */
	const size_t c1 = pk_dt_node(tree, root);
	pk_dt_prop(tree, c1, "odd", "abcde", 5, "src");       /* 5 bytes -> padded to 8 */
	const size_t c2 = pk_dt_node(tree, root);             /* propless leaf */
	(void)c2;

	uint8_t buf1[512], buf2[512];
	std::memset(buf1, 0xaa, sizeof buf1);
	std::memset(buf2, 0x55, sizeof buf2);
	uint32_t len1 = 0, len2 = 0;

	assert(pk_dt_emit_buffer(tree, buf1, sizeof buf1, &len1));
	assert(pk_dt_emit_buffer(tree, buf2, sizeof buf2, &len2));
	assert(len1 == len2);
	assert(len1 > 0 && len1 < sizeof buf1);
	assert(std::memcmp(buf1, buf2, len1) == 0);

	/* Verify root header: peer=0, child=offset_of_c1, props=12. */
	assert(read_be32(buf1 + 0) == 0);
	const uint32_t c1_off = read_be32(buf1 + 4);
	assert(read_be32(buf1 + 8) == 12);

	/* Verify property 0 ("name" = "dt\0", 3 bytes -> recLen 44). */
	assert(read_be32(buf1 + 12) == 44);
	assert(std::strcmp((const char *)(buf1 + 16), "name") == 0);
	assert(read_be32(buf1 + 48) == 3);
	assert(buf1[52] == 'd' && buf1[53] == 't' && buf1[54] == '\0' && buf1[55] == 0);

	/* Verify property 1 ("cell" = 0x12345678, recLen 44). */
	const uint32_t p1 = 12 + 44;
	assert(read_be32(buf1 + p1) == 44);
	assert(std::strcmp((const char *)(buf1 + p1 + 4), "cell") == 0);
	assert(read_be32(buf1 + p1 + 36) == 4);
	assert(read_be32(buf1 + p1 + 40) == 0x12345678u);

	/* Property list terminator word = 0 right before c1. */
	assert(read_be32(buf1 + p1 + 44) == 0);
	assert(c1_off == p1 + 48);

	/* Verify c1 header: peer -> c2, child = 0, props = 12. */
	const uint32_t c2_rel = read_be32(buf1 + c1_off + 0);
	assert(read_be32(buf1 + c1_off + 4) == 0);
	assert(read_be32(buf1 + c1_off + 8) == 12);
	assert(read_be32(buf1 + c1_off + 12) == 48); /* 4+32+4+5 rounded up to 48 */
	assert(buf1[c1_off + 12 + 40 + 5] == 0);    /* zero-padded tail bytes */
	assert(buf1[c1_off + 12 + 40 + 6] == 0);
	assert(buf1[c1_off + 12 + 40 + 7] == 0);

	/* Verify c2 header: peer=0, child=0, props=0 (empty props). */
	const uint32_t c2_off = c1_off + c2_rel;
	assert(read_be32(buf1 + c2_off + 0) == 0);
	assert(read_be32(buf1 + c2_off + 4) == 0);
	assert(read_be32(buf1 + c2_off + 8) == 0);
	assert(c2_off + 12 == len1);

	/* Packed format prepends 12-byte magic header. */
	uint8_t packed[512];
	uint32_t packed_len = 0;
	assert(pk_dt_emit_packed(tree, packed, sizeof packed, &packed_len));
	assert(packed_len == 12 + len1);
	assert(std::memcmp(packed, "PMR&BGsTree\0", 12) == 0);
	assert(std::memcmp(packed + 12, buf1, len1) == 0);
}

static void test_capacity_refusal_no_oob()
{
	std::vector<PkDtNode> tree;
	uint8_t dummy[16];
	uint32_t written = 0xdeadbeefu;

	/* Empty tree and null buffer refuse cleanly. */
	assert(!pk_dt_emit_buffer(tree, dummy, sizeof dummy, &written));
	assert(written == 0xdeadbeefu);

	const size_t root = pk_dt_node(tree, 0);
	pk_dt_str(tree, root, "name", "device-tree", "root");
	const size_t child = pk_dt_node(tree, root);
	pk_dt_cell(tree, child, "reg", 0, "child");

	assert(!pk_dt_emit_buffer(tree, NULL, 1024, &written));
	assert(!pk_dt_emit_packed(tree, NULL, 1024, &written));

	uint8_t exact[512];
	uint32_t need = 0;
	assert(pk_dt_emit_buffer(tree, exact, sizeof exact, &need));
	assert(need > 16);

	/* Every capacity smaller than `need` must fail with zero OOB writes. */
	for (size_t cap = 0; cap < need; cap++) {
		std::vector<uint8_t> guarded(cap + 32, 0xa5u);
		uint32_t out_len = 9999u;
		assert(!pk_dt_emit_buffer(tree, &guarded[0], cap, &out_len));
		assert(out_len == 9999u);
		for (size_t j = cap; j < guarded.size(); j++)
			assert(guarded[j] == 0xa5u);
	}

	/* Exact capacity succeeds and does not touch guard bytes past `need`. */
	std::vector<uint8_t> fit(need + 16, 0x5au);
	uint32_t out_len = 0;
	assert(pk_dt_emit_buffer(tree, &fit[0], need, &out_len));
	assert(out_len == need);
	assert(std::memcmp(&fit[0], exact, need) == 0);
	for (size_t j = need; j < fit.size(); j++)
		assert(fit[j] == 0x5au);

	/* Packed refusal below 12-byte magic and below 12 + need. */
	std::vector<uint8_t> pguard(12 + need + 16, 0x3cu);
	assert(!pk_dt_emit_packed(tree, &pguard[0], 11, &out_len));
	for (size_t j = 11; j < pguard.size(); j++)
		assert(pguard[j] == 0x3cu);
	assert(!pk_dt_emit_packed(tree, &pguard[0], 12 + need - 1, &out_len));
	for (size_t j = 12 + need - 1; j < pguard.size(); j++)
		assert(pguard[j] == 0x3cu);
}

static void test_ether_ndrv_patch()
{
	/* Null and mismatched lengths refuse cleanly without touching callers. */
	uint8_t small[16];
	std::memset(small, 0x5au, sizeof(small));
	assert(!ether_ndrv_patch_pef(NULL, ETHER_NDRV_FULL_PEF_SIZE, false));
	assert(!ether_ndrv_patch_pef(small, sizeof(small), true));
	for (size_t i = 0; i < sizeof(small); i++)
		assert(small[i] == 0x5au);

	/* Valid 11780-byte buffer: test host-call selectors (guest_imports=false). */
	static uint8_t pef[] = {
#include "../../EthernetDriverFull.i"
	};
	static_assert(sizeof(pef) == ETHER_NDRV_FULL_PEF_SIZE, "expected 11780-byte PEF");
	uint8_t base[ETHER_NDRV_FULL_PEF_SIZE];
	std::memcpy(base, pef, sizeof(base));
	assert(ether_ndrv_patch_pef(base, sizeof(base), false));
	assert(read_be32(base + 0x224) == (0x18001002u | (45u << 6)));
	assert(read_be32(base + 0x234) == (0x18001002u | (45u << 6)));
	assert(read_be32(base + 0x240) == (0x18001002u | (9u << 6)));
	assert(read_be32(base + 0x3d0) == (0x18001002u | (7u << 6)));
	assert(std::memcmp(base + 0x740, pef + 0x740, 4) == 0);

	/* With guest_imports=true: installs TOC capture and init_return sequence cleanly & idempotently. */
	uint8_t gi[ETHER_NDRV_FULL_PEF_SIZE];
	std::memcpy(gi, pef, sizeof(gi));
	assert(ether_ndrv_patch_pef(gi, sizeof(gi), true));
	assert(read_be32(gi + 0x740) == 0x18001b82u);
	assert(read_be32(gi + 0x240) == 0x808200c8u);
	assert(read_be32(gi + 0x244) == 0x80a200c4u);
	assert(read_be32(gi + 0x248) == 0x7fe6fb78u);
	assert(read_be32(gi + 0x24c) == 0x18001242u);
	assert(read_be32(gi + 0x290) == (0x18001002u | (10u << 6)));

	uint8_t gi2[ETHER_NDRV_FULL_PEF_SIZE];
	std::memcpy(gi2, gi, sizeof(gi2));
	assert(ether_ndrv_patch_pef(gi2, sizeof(gi2), true));
	assert(std::memcmp(gi, gi2, sizeof(gi)) == 0);
}

int main()
{
	test_nodes_props_and_overwrite();
	test_serialization_alignment_and_determinism();
	test_capacity_refusal_no_oob();
	test_ether_ndrv_patch();

	std::vector<PkDtNode> desk, book;
	pk_dt_build_base_tree(desk, false);
	pk_dt_build_base_tree(book, true);
	const PkDtProp *dm = pk_dt_get(desk, 0, "model");
	const PkDtProp *bm = pk_dt_get(book, 0, "model");
	assert(dm && std::strcmp((const char *)&dm->val[0], "PowerMac3,1") == 0);
	assert(bm && std::strcmp((const char *)&bm->val[0], "PowerBook3,2") == 0);
	bool saw_pmu = false, saw_pmgt = false, saw_batt = false, saw_bl = false;
	for (size_t i = 0; i < book.size(); i++) {
		const PkDtProp *nm = pk_dt_get(book, i, "name");
		if (!nm) continue;
		const char *s = (const char *)&nm->val[0];
		if (std::strcmp(s, "via-pmu") == 0) saw_pmu = true;
		if (std::strcmp(s, "power-mgt") == 0) saw_pmgt = true;
		if (std::strcmp(s, "battery") == 0) saw_batt = true;
		if (std::strcmp(s, "backlight") == 0) saw_bl = true;
	}
	assert(saw_pmu && saw_pmgt && saw_batt && saw_bl);

	std::printf("test_pk_device_tree: PASS\n");
	return 0;
}
