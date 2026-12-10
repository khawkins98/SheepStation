/*
 *  pk_device_tree.cpp - New Classic packed Open Firmware device-tree builder
 *  and serializer (#2851, split from pseudo_kernel.cpp in #3736).
 *
 *  Deliberate limits: only parcel flags 0x8/0x4 are matched (0x2/0x1/0x200
 *  parcels attach nothing, and none of those keys exist in this tree); no
 *  `reg`, interrupts, cpus, memory or chosen subtrees beyond the minimal
 *  StartLib/CodePrepare/CodeRegister/video nodes. Node data is OF convention /
 *  product OF-CI values; parcel data is the user's own ROM bytes, decompressed.
 */

#include "pk_device_tree.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifndef MACHINE_PROFILE_STANDALONE_TEST
#include "sysdeps.h"
#include "vm_alloc.h"
#include "cpu_emulation.h"
#include "prefs.h"
#include "rom_decode.hpp"
#include "machine_profile.h"
#include "pseudo_kernel.h"
#include "ether_ndrv_patch.h"
#endif

static bool g_pk_dt_mapped = false;

bool pk_dt_mapped(void)
{
	return g_pk_dt_mapped;
}

size_t pk_dt_node(std::vector<PkDtNode> &tree, size_t parent)
{
	tree.push_back(PkDtNode());
	const size_t id = tree.size() - 1;
	if (id && parent < id)
		tree[parent].kids.push_back(id);
	return id;
}

void pk_dt_prop(std::vector<PkDtNode> &tree, size_t node, const char *name,
                const void *v, size_t len, const char *src)
{
	if (node >= tree.size() || !name)
		return;
	const char *safe_src = src ? src : "";
	for (size_t i = 0; i < tree[node].props.size(); i++) {
		if (tree[node].props[i].name == name) {
			PkDtProp &existing = tree[node].props[i];
			existing.src = safe_src;
			if (v && len > 0)
				existing.val.assign((const uint8_t *)v, (const uint8_t *)v + len);
			else
				existing.val.clear();
			return;
		}
	}
	PkDtProp p;
	p.name = name;
	p.src = safe_src;
	if (v && len > 0)
		p.val.assign((const uint8_t *)v, (const uint8_t *)v + len);
	tree[node].props.push_back(p);
}

void pk_dt_str(std::vector<PkDtNode> &tree, size_t node, const char *name,
               const char *s, const char *src)
{
	if (!s)
		s = "";
	pk_dt_prop(tree, node, name, s, std::strlen(s) + 1, src);
}

void pk_dt_cell(std::vector<PkDtNode> &tree, size_t node, const char *name,
                uint32_t v, const char *src)
{
	const uint8_t b[4] = {
		(uint8_t)(v >> 24),
		(uint8_t)(v >> 16),
		(uint8_t)(v >> 8),
		(uint8_t)v
	};
	pk_dt_prop(tree, node, name, b, 4, src);
}

const PkDtProp *pk_dt_get(const std::vector<PkDtNode> &tree, size_t node, const char *name)
{
	if (node >= tree.size() || !name)
		return NULL;
	for (size_t i = 0; i < tree[node].props.size(); i++) {
		if (tree[node].props[i].name == name)
			return &tree[node].props[i];
	}
	return NULL;
}

size_t pk_dt_prop_count(const std::vector<PkDtNode> &tree)
{
	size_t total = 0;
	for (size_t i = 0; i < tree.size(); i++)
		total += tree[i].props.size();
	return total;
}

static inline void pk_dt_write_be32(uint8_t *dst, uint32_t v)
{
	dst[0] = (uint8_t)(v >> 24);
	dst[1] = (uint8_t)(v >> 16);
	dst[2] = (uint8_t)(v >> 8);
	dst[3] = (uint8_t)v;
}

/* Serialize node n at byte offset `at` inside `out[0..limit)`; returns the
 * next free offset. Node header = {peer, child, props} self-relative; props
 * are {recLen, name[32], valLen, value} padded to 4 and ended by a 0 word. */
static uint32_t pk_dt_emit_node(const std::vector<PkDtNode> &tree, size_t n,
                                uint32_t at, uint8_t *out, uint32_t limit, bool *ok)
{
	if (n >= tree.size() || at > limit || limit - at < 12u) {
		*ok = false;
		return at;
	}
	const uint32_t node = at;
	uint32_t w = node + 12u;
	pk_dt_write_be32(out + node + 0, 0);
	pk_dt_write_be32(out + node + 4, 0);
	pk_dt_write_be32(out + node + 8, tree[n].props.empty() ? 0u : (w - node));

	for (size_t i = 0; i < tree[n].props.size(); i++) {
		const PkDtProp &p = tree[n].props[i];
		if (p.val.size() > (size_t)UINT32_MAX - 44u) {
			*ok = false;
			return w;
		}
		const uint32_t rec = (4u + 32u + 4u + (uint32_t)p.val.size() + 3u) & ~3u;
		if (w > limit || rec > limit - w || 4u > limit - w - rec) {
			*ok = false;
			return w;
		}
		std::memset(out + w, 0, rec);
		pk_dt_write_be32(out + w, rec);
		for (size_t k = 0; k < p.name.size() && k < 31u; k++)
			out[w + 4 + k] = (uint8_t)p.name[k];
		pk_dt_write_be32(out + w + 36, (uint32_t)p.val.size());
		if (!p.val.empty())
			std::memcpy(out + w + 40, &p.val[0], p.val.size());
		w += rec;
	}
	if (!tree[n].props.empty()) {
		if (w > limit || 4u > limit - w) {
			*ok = false;
			return w;
		}
		pk_dt_write_be32(out + w, 0);
		w += 4u;
	}
	uint32_t prev = 0;
	for (size_t i = 0; i < tree[n].kids.size(); i++) {
		const uint32_t child = w;
		const uint32_t next_w = pk_dt_emit_node(tree, tree[n].kids[i], child, out, limit, ok);
		if (!*ok)
			return next_w;
		if (i == 0)
			pk_dt_write_be32(out + node + 4, child - node);
		else
			pk_dt_write_be32(out + prev + 0, child - prev);
		w = next_w;
		prev = child;
	}
	return w;
}

bool pk_dt_emit_buffer(const std::vector<PkDtNode> &tree, uint8_t *out, size_t cap,
                       uint32_t *bytes_written)
{
	if (tree.empty() || !out)
		return false;
	const uint32_t limit = (cap > (size_t)UINT32_MAX) ? UINT32_MAX : (uint32_t)cap;
	bool ok = true;
	const uint32_t end = pk_dt_emit_node(tree, 0, 0, out, limit, &ok);
	if (!ok)
		return false;
	if (bytes_written)
		*bytes_written = end;
	return true;
}

bool pk_dt_emit_packed(const std::vector<PkDtNode> &tree, uint8_t *out, size_t cap,
                       uint32_t *bytes_written)
{
	static const uint8_t kMagic[12] = {
		'P', 'M', 'R', '&', 'B', 'G', 's', 'T', 'r', 'e', 'e', 0
	};
	if (!out || cap < sizeof kMagic)
		return false;
	std::memcpy(out, kMagic, sizeof kMagic);
	uint32_t inner = 0;
	if (!pk_dt_emit_buffer(tree, out + sizeof kMagic, cap - sizeof kMagic, &inner))
		return false;
	if (bytes_written)
		*bytes_written = (uint32_t)sizeof kMagic + inner;
	return true;
}

void pk_dt_build_base_tree(std::vector<PkDtNode> &tree, bool is_laptop)
{
	const size_t root = pk_dt_node(tree, 0);
	pk_dt_str(tree, root, "name", "device-tree", "OF root convention (OF-CI root)");
	if (is_laptop) {
		static const char kCompat[] = "PowerBook3,2\0MacRISC2\0MacRISC\0Power Macintosh";
		pk_dt_str(tree, root, "model", "PowerBook3,2", "product OF-CI root model");
		pk_dt_prop(tree, root, "compatible", kCompat, sizeof kCompat, "product OF-CI root compatible");
	} else {
		static const char kCompat[] = "PowerMac3,1\0MacRISC2\0MacRISC\0Power Macintosh";
		pk_dt_str(tree, root, "model", "PowerMac3,1", "product OF-CI root model");
		pk_dt_prop(tree, root, "compatible", kCompat, sizeof kCompat, "product OF-CI root compatible");
	}
	pk_dt_cell(tree, root, "#address-cells", 1, "OF convention; product OF-CI root");
	pk_dt_cell(tree, root, "#size-cells", 1, "OF convention; importer reads it before descending");

	const size_t macio = pk_dt_node(tree, root);
	pk_dt_str(tree, macio, "name", "mac-io", "product OF-CI mac-io");
	pk_dt_str(tree, macio, "device_type", "mac-io", "product OF-CI mac-io");
	pk_dt_str(tree, macio, "compatible", "Keylargo", "product OF-CI mac-io");
	pk_dt_cell(tree, macio, "AAPL,address", 0xf3000000u, "product OF-CI MACIO_ADDR (#324/#338)");

	if (is_laptop) {
		const size_t pmu = pk_dt_node(tree, macio);
		pk_dt_str(tree, pmu, "name", "via-pmu", "product OF-CI via-pmu");
		pk_dt_str(tree, pmu, "device_type", "via-pmu", "product OF-CI via-pmu");
		pk_dt_str(tree, pmu, "compatible", "pmu", "product OF-CI via-pmu compatible");

		const size_t rtc = pk_dt_node(tree, pmu);
		pk_dt_str(tree, rtc, "name", "rtc", "product OF-CI via-pmu rtc");
		pk_dt_str(tree, rtc, "device_type", "rtc", "product OF-CI via-pmu rtc");
		pk_dt_str(tree, rtc, "compatible", "rtc", "product OF-CI via-pmu rtc");

		const size_t pmgt = pk_dt_node(tree, pmu);
		pk_dt_str(tree, pmgt, "name", "power-mgt", "product OF-CI power-mgt");
		pk_dt_str(tree, pmgt, "device_type", "power-mgt", "product OF-CI power-mgt");
		pk_dt_str(tree, pmgt, "compatible", "via-pmu-99", "product OF-CI via-pmu-99");

		const size_t batt = pk_dt_node(tree, macio);
		pk_dt_str(tree, batt, "name", "battery", "product OF-CI battery");
		pk_dt_str(tree, batt, "device_type", "battery", "product OF-CI battery");

		const size_t bl = pk_dt_node(tree, macio);
		pk_dt_str(tree, bl, "name", "backlight", "product OF-CI backlight");
		pk_dt_str(tree, bl, "device_type", "backlight", "product OF-CI backlight");
		pk_dt_str(tree, bl, "backlight-control", "pmu", "product OF-CI backlight control");
	} else {
		const size_t cuda = pk_dt_node(tree, macio);
		pk_dt_str(tree, cuda, "name", "via-cuda", "product OF-CI via-cuda");
		pk_dt_str(tree, cuda, "device_type", "via-cuda", "product OF-CI via-cuda (Parcelfile key b)");
		pk_dt_str(tree, cuda, "compatible", "cuda", "product OF-CI via-cuda (Parcelfile key a)");
	}

	const size_t disk = pk_dt_node(tree, macio);
	pk_dt_str(tree, disk, "name", "disk", "product OF-CI boot-volume block node disk@1 name");
	pk_dt_str(tree, disk, "device_type", "block", "product OF-CI boot-volume block node device_type");
	pk_dt_cell(tree, disk, "reg", 0, "REASON: StartLib +0x4bb0 unit compare for bootpath @0");

	static const char *const kOfStd[] = { "chosen", "options", "aliases", "openprom" };
	for (size_t i = 0; i < sizeof kOfStd / sizeof kOfStd[0]; i++) {
		const size_t n = pk_dt_node(tree, root);
		pk_dt_str(tree, n, "name", kOfStd[i], "OF standard node (product OF-CI has it); StartLib reads it");
		if (i == 0)
			pk_dt_str(tree, n, "bootpath", "/mac-io/disk@0:0",
			          "product /chosen bootpath form (C arm log); terminal = PK-7 disk node");
	}
}

#ifndef MACHINE_PROFILE_STANDALONE_TEST

/*
 * New Classic paravirtual Ethernet (#3739): active only on newclassic when
 * an `ether` pref is configured and networking is not disabled (`nonet`).
 * NS_PK_ETHER=0 opts out. Kept false when `ether` is absent (existing
 * newclassic profiles keep their 11-node / 37-property tree).
 * Deliberate limits: no PCI bridge, no OpenPIC, no BAR/interrupt-parent cells.
 */
bool PkEthernetEnabled(void)
{
	static int cached = -1;
	if (cached < 0) {
		const char *ether = PrefsFindString("ether");
		const char *pk_eth = std::getenv("NS_PK_ETHER");
		const bool opt_out = pk_eth && std::strcmp(pk_eth, "0") == 0;
		const bool net_on = ether && *ether && !PrefsFindBool("nonet");
		cached = (MachineProfileIsNewClassic() && net_on && !opt_out) ? 1 : 0;
	}
	return cached > 0;
}

/* The ROM Parcelfile pass over the user's ROM container (the same 'prcl'
 * payload openfirmware_ci.cpp's extract_via_cuda_prop_parcel slices). Parcel
 * header layout as read from the bytes: +0 next, +4 type, +8 header size,
 * +0xc flags, +0x10 entry count, +0x14 entry size, +0x18 key a[32], +0x38 key
 * b[32], +0x58 entries {+0 type, +4 flags, +8 compression, +0xc unpacked,
 * +0x10 checksum, +0x14 packed, +0x18 container offset, +0x1c name[32]}. */
static bool pk_dt_parcel_pass(std::vector<PkDtNode> &tree, size_t root,
                              unsigned *node_parcels, unsigned *prop_matches)
{
	*node_parcels = *prop_matches = 0;
	const char *rom_path = PrefsFindString("rom");
	FILE *f = rom_path ? std::fopen(rom_path, "rb") : NULL;
	if (!f) {
		std::fprintf(stderr, "[PK-DT] REFUSED: cannot open the ROM pref '%s'\n",
		             rom_path ? rom_path : "(none)");
		return false;
	}
	std::fseek(f, 0, SEEK_END);
	const long fl = std::ftell(f);
	std::fseek(f, 0, SEEK_SET);
	std::vector<uint8_t> d(fl > 0 ? (size_t)fl : 0);
	const bool rd = fl > 0 && std::fread(&d[0], 1, d.size(), f) == d.size();
	std::fclose(f);
	uint32_t coff = 0, csiz = 0;
	char err[160] = {0};
	if (!rd || !rom_parse_compressed_prcl_range(&d[0], d.size(), &coff, &csiz, NULL, err, sizeof err)) {
		std::fprintf(stderr, "[PK-DT] REFUSED: no prcl payload in '%s' (%s)\n", rom_path, err);
		return false;
	}
	const uint8_t *C = &d[coff];
#define PKBE(o) (((uint32_t)C[(o)] << 24) | ((uint32_t)C[(o) + 1] << 16) | ((uint32_t)C[(o) + 2] << 8) | C[(o) + 3])
	for (uint32_t p = 0x14; p && p + 0x58 <= csiz;) {
		const uint32_t next = PKBE(p), flags = PKBE(p + 0xc), n = PKBE(p + 0x10), es = PKBE(p + 0x14);
		char a[33], b[33];
		std::memcpy(a, C + p + 0x18, 32); a[32] = 0;
		std::memcpy(b, C + p + 0x38, 32); b[32] = 0;
		const bool is_node = !std::memcmp(C + p + 4, "node", 4);
		const bool is_prop = !std::memcmp(C + p + 4, "prop", 4);
		std::vector<size_t> targets;
		if (is_node) {
			targets.push_back(pk_dt_node(tree, root));
			(*node_parcels)++;
		} else if (is_prop && (flags & 0x8u) && !(flags & ~0xcu)) {
			for (size_t k = 0; k < tree.size(); k++) {
				const PkDtProp *c = pk_dt_get(tree, k, "compatible");
				const PkDtProp *t = pk_dt_get(tree, k, "device_type");
				bool cm = false;
				for (size_t o = 0; c && o < c->val.size(); o += std::strlen((const char *)&c->val[o]) + 1)
					if (!std::strcmp((const char *)&c->val[o], a))
						cm = true;
				const bool tm = !(flags & 0x4u) || (t && !std::strcmp((const char *)&t->val[0], b));
				if (cm && tm)
					targets.push_back(k);
			}
		}
		for (size_t ti = 0; ti < targets.size(); ti++) {
			if (is_prop)
				(*prop_matches)++;
			for (uint32_t e = 0; e < n && es >= 0x3c; e++) {
				const uint32_t eo = p + 0x58 + e * es;
				if (eo + 0x3c > csiz)
					break;
				char name[33];
				std::memcpy(name, C + eo + 0x1c, 32);
				name[32] = 0;
				const uint32_t unp = PKBE(eo + 0xc), pk = PKBE(eo + 0x14), src = PKBE(eo + 0x18);
				if ((uint64_t)src + pk > csiz || unp > 0x100000u)
					continue;
				std::vector<uint8_t> v(unp ? unp : 1);
				if (!std::memcmp(C + eo + 8, "lzss", 4))
					decode_lzss(C + src, &v[0], (int)pk);
				else
					std::memcpy(&v[0], C + src, unp < pk ? unp : pk);
				char why[96];
				std::snprintf(why, sizeof why, "ROM parcel '%s' @prcl+0x%x entry '%.4s'",
				              a, p, (const char *)(C + eo));
				pk_dt_prop(tree, targets[ti], name, &v[0], unp, why);
			}
			std::fprintf(stderr, "[PK-DT] parcel %s '%s'/'%s' flags=%x -> node #%zu (%u entries)\n",
			             is_node ? "node" : "prop", a, b, flags, targets[ti], n);
		}
		if (next <= p)
			break;
		p = next;
	}
#undef PKBE
	return true;
}

bool PkBuildDeviceTree(uint32_t hwinfo, PkDtForgeFn forge_fn)
{
	std::vector<PkDtNode> tree;
	const bool is_laptop = (CurrentMachineFormFactor() == MACHINE_FORM_LAPTOP);
	pk_dt_build_base_tree(tree, is_laptop);
	const size_t root = 0;

	{
		static const uint8_t kSheepVideoNdrv[] = {
#include "../VideoDriverNativeStub.i"
		};
		const size_t video = pk_dt_node(tree, root);
		pk_dt_str(tree, video, "name", "video", "SheepShaver name_registry.cpp video node");
		pk_dt_str(tree, video, "AAPL,connector", "monitor", "SheepShaver name_registry.cpp video node");
		pk_dt_str(tree, video, "device_type", "display", "SheepShaver name_registry.cpp video node");
		pk_dt_prop(tree, video, "driver,AAPL,MacOS,PowerPC", kSheepVideoNdrv, sizeof kSheepVideoNdrv,
		           "SheepShaver VideoDriverNativeStub.i (the product OF-CI display ndrv)");
		pk_dt_str(tree, video, "model", "SheepShaver Video", "SheepShaver name_registry.cpp video node");
	}

	if (PkEthernetEnabled()) {
		static uint8_t kSheepEtherNdrv[] = {
#include "../EthernetDriverFull.i"
		};
		static_assert(sizeof kSheepEtherNdrv == ETHER_NDRV_FULL_PEF_SIZE,
		              "revalidate the Ethernet PEF offsets");
		if (ether_ndrv_patch_pef(kSheepEtherNdrv, sizeof kSheepEtherNdrv, true)) {
			const size_t eth = pk_dt_node(tree, root);
			pk_dt_str(tree, eth, "name", "ethernet", "SheepShaver name_registry.cpp ethernet node");
			pk_dt_str(tree, eth, "AAPL,connector", "ethernet", "SheepShaver name_registry.cpp ethernet node");
			pk_dt_str(tree, eth, "device_type", "network", "SheepShaver name_registry.cpp ethernet node");
			pk_dt_str(tree, eth, "compatible", "sheepstation,ethernet", "paravirtual OF-CI Ethernet NDRV compatible");
			pk_dt_prop(tree, eth, "driver,AAPL,MacOS,PowerPC", kSheepEtherNdrv, sizeof kSheepEtherNdrv,
			           "SheepShaver EthernetDriverFull.i patched for NS_2853_GUEST_IMPORTS TOC capture");
			std::fprintf(stderr, "[PK-DT] ethernet node published (bytes=%zu, level-1 IRQ spike #3739)\n",
			             sizeof kSheepEtherNdrv);
		}
	}

	unsigned np = 0, pm = 0;
	if (!pk_dt_parcel_pass(tree, root, &np, &pm))
		return false;

	if (vm_acquire_fixed(Mac2HostAddr(PK_DT_BASE), PK_DT_SIZE) < 0) {
		std::fprintf(stderr, "[PK-DT] FATAL: cannot map [%08x..%08x)\n",
		             PK_DT_BASE, PK_DT_BASE + PK_DT_SIZE);
		return false;
	}
	g_pk_dt_mapped = true;

	uint32_t total_bytes = 0;
	if (!pk_dt_emit_packed(tree, Mac2HostAddr(PK_DT_BASE), PK_DT_SIZE, &total_bytes)) {
		std::fprintf(stderr, "[PK-DT] FATAL: tree exceeds %#x bytes\n", PK_DT_SIZE);
		return false;
	}
	const uint32_t end = PK_DT_BASE + total_bytes;
	for (size_t n = 0; n < tree.size(); n++) {
		for (size_t i = 0; i < tree[n].props.size(); i++) {
			const PkDtProp &p = tree[n].props[i];
			std::fprintf(stderr, "[PK-DT] node #%zu prop '%s' len=%zu source=%s\n",
			             n, p.name.c_str(), p.val.size(), p.src.c_str());
		}
	}
	forge_fn("HWInfo+0x04 DeviceTreeBase", hwinfo + 0x04, PK_DT_BASE + 12, "HDR",
	         "InfoRecords.a HWInfo field; PACKED-DEVICE-TREE-FORMAT.md (base+0x0c past the magic)");
	std::fprintf(stderr, "[PK-DT] tree built at %08x..%08x (%u bytes): nodes=%zu properties=%zu "
	             "node_parcels=%u prop_matches=%u (F2 size count; KILL-F2 > 24 nodes or > 118 properties)\n",
	             PK_DT_BASE, end, end - PK_DT_BASE, tree.size(), pk_dt_prop_count(tree), np, pm);
	return true;
}

#endif /* !MACHINE_PROFILE_STANDALONE_TEST */
