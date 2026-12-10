/*
 *  pk_device_tree.h - Pure packed Open Firmware device-tree builder/serializer
 *  for New Classic (#2851, split from pseudo_kernel.cpp in #3736).
 *
 *  See docs/newworld-boot/PACKED-DEVICE-TREE-FORMAT.md for the serialized
 *  format. Pure tree/buffer routines have zero emulator or mmap dependencies so
 *  they compile and test standalone under `-std=c++11 -Wall`.
 */

#ifndef PK_DEVICE_TREE_H
#define PK_DEVICE_TREE_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

enum { PK_DT_BASE = 0x64000000u, PK_DT_SIZE = 0x00100000u };

struct PkDtProp {
	std::string name;
	std::vector<uint8_t> val;
	std::string src;
};

struct PkDtNode {
	std::vector<PkDtProp> props;
	std::vector<size_t> kids;
};

/* Pure device-tree builders (zero emulator dependencies). */
size_t pk_dt_node(std::vector<PkDtNode> &tree, size_t parent);
void pk_dt_prop(std::vector<PkDtNode> &tree, size_t node, const char *name,
                const void *v, size_t len, const char *src);
void pk_dt_str(std::vector<PkDtNode> &tree, size_t node, const char *name,
               const char *s, const char *src);
void pk_dt_cell(std::vector<PkDtNode> &tree, size_t node, const char *name,
                uint32_t v, const char *src);
const PkDtProp *pk_dt_get(const std::vector<PkDtNode> &tree, size_t node, const char *name);
size_t pk_dt_prop_count(const std::vector<PkDtNode> &tree);
/* Pure base device-tree builder shared between Desktop (PowerMac3,1 + via-cuda)
 * and Laptop (PowerBook3,2 + via-pmu) shapes. */
void pk_dt_build_base_tree(std::vector<PkDtNode> &tree, bool is_laptop);

/* Big-endian packed device-tree serializer.
 * `pk_dt_emit_buffer` writes the node/property payload starting at offset 0
 * (without the 12-byte magic header). `pk_dt_emit_packed` writes the 12-byte
 * `PMR&BGsTree\0` magic header followed by the serialized tree.
 * Both return false on invalid input or insufficient `cap` without writing
 * past `out + cap`. */
bool pk_dt_emit_buffer(const std::vector<PkDtNode> &tree, uint8_t *out, size_t cap,
                       uint32_t *bytes_written);
bool pk_dt_emit_packed(const std::vector<PkDtNode> &tree, uint8_t *out, size_t cap,
                       uint32_t *bytes_written);

/* Emulator integration state and builder. */
typedef void (*PkDtForgeFn)(const char *field, uint32_t addr, uint32_t value,
                            const char *cls, const char *source);
extern bool pk_dt_mapped(void);
extern bool PkBuildDeviceTree(uint32_t hwinfo, PkDtForgeFn forge_fn);

#endif /* PK_DEVICE_TREE_H */
