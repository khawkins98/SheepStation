/*
 *  openfirmware_ci.h - Open Firmware Client-Interface (CHRP CI) callback +
 *  Core99 device-tree model (NS_M18 Stage 2a).
 *
 *  WIRING: as of NS_M18 S2b T4 this is linked into the SheepShaver binary and
 *  bound into the r5 marshalling shim by the gated newworld launch seam
 *  (sheepshaver_glue.cpp) behind NS_M18_TRAMPOLINE (default-ON for NewWorld via MachineFrontierGate; `=0` opts out;
 *  paravirtual never reaches it). It is also still exercised standalone by the machine/ unit tests
 *  (test_openfirmware_ci.cpp, test_trampoline_ofci_wiring.cpp). It models the
 *  OF-CI dispatch surface the Trampoline's MacOS.elf producer drives (handed the
 *  CI callback pointer in r5 at launch) and the Core99 device tree it queries.
 *
 *  Authority: docs/archive/2026-06/newsheep/FINDINGS-s2a-ofci-dt.md (rev-2,
 *  RESIDUE-PASS) + docs/archive/2026-06/superpowers/plans/2026-06-14-ss-m18-s2a-ofci-dt-task0.md.
 *
 *  SCOPE FENCE (binding, from the spec):
 *   - call-method backends (read-blocks/write-blocks/block-size disk -> S2b;
 *     /mmu claim/translate/map -> S1/S2b; display methods -> M5/fb) wire via
 *     INJECTED callbacks / test doubles ONLY. S2a owns the seam, not the real
 *     backends.
 *   - the interrupt-map / interrupt-map-mask tuple VALUE is NON-FINAL
 *     (Q-S2a.3 flagged-residue-to-S2b): the DT answers the query and getproplen
 *     returns a provisional length, but the tuple cell content is NEVER a
 *     pinned/asserted value here. The §5-Q8 PIC input numbers (0x24/0x25/0x19)
 *     are likewise QEMU-only and deferred.
 *   - finddevice does OF component-wise, unit-address-INSENSITIVE matching
 *     (ADV-1 binding): the short static spelling /pci/mac-io/interrupt-controller
 *     resolves against canonical /pci@f2000000/mac-io@c/interrupt-controller@40000
 *     by per-component node-name match, NOT exact-string + alias lookup.
 */
#ifndef OPENFIRMWARE_CI_H
#define OPENFIRMWARE_CI_H

#include <stdint.h>
#include "ofci_effect_authority.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>   /* FILE * for of_ci_dump_devicetree (OF-diff harness) */

#ifdef __cplusplus
extern "C" {
#endif

/* A CHRP client-interface cell. 64-bit on our arm64 host so a host pointer
 * (a service/method name, a property name, a buffer) fits in a cell. */
typedef uint64_t of_cell;

typedef uint32_t of_phandle;   /* package handle (0 == invalid) */
typedef uint32_t of_ihandle;   /* instance handle (0 == invalid) */
#define OF_INVALID_PHANDLE ((of_phandle)0)
#define OF_INVALID_IHANDLE ((of_ihandle)0)

/* OF CI convention: callback returns 0 when the named service was recognised
 * and dispatched (even if the service itself returns a -1 result cell, e.g. a
 * finddevice miss), and -1 when the service NAME was not resolvable at all. */
#define OF_CI_OK   0
#define OF_CI_FAIL (-1)

/* Maximum cells in a CHRP CI array (name,n_args,n_rets,args...,rets...). */
#define OF_CI_MAX_CELLS 32

/* Bounds for legacy OF-CI setprop / nextprop names and values (#2932).
 * IEEE-1275 limits property names to 31 chars; 255 is generous while keeping
 * nextprop output size bounded by a small constant (OF_CI_MAX_PROP_NAME + 1).
 * 1 MiB matches of_ci_nvram_stage's per-property cap. */
#define OF_CI_MAX_PROP_NAME 255u
#define OF_CI_MAX_PROP_LEN  (1024u * 1024u)

typedef struct of_ci_context of_ci_context;

/*
 * call-method INJECTED backend (the dev_cuda/adb_stub decoupling seam).
 *
 *   opaque   - the cookie registered alongside the backend
 *   method   - decoded method name (e.g. "read-blocks")
 *   ihandle  - the target instance handle (arg after the method name)
 *   in/n_in  - decoded input args (cells AFTER method-name + ihandle)
 *   out/n_out- output result cells (the catch-result is out[0] by OF convention;
 *              the backend fills out[1..] with method returns)
 *
 * Returns the OF catch-code placed in the FIRST return cell (0 == success).
 */
typedef int (*of_call_method_fn)(void *opaque, const char *method,
                                 of_ihandle ihandle,
                                 const of_cell *in, int n_in,
                                 of_cell *out, int n_out);

/* Build / tear down a context holding the Core99 device tree. */
of_ci_context *of_ci_create_core99(void);
/* Build Core99 device tree explicitly for Desktop (is_laptop=false, PowerMac3,1
 * + via-cuda) or Laptop (is_laptop=true, PowerBook3,2 + via-pmu). */
of_ci_context *of_ci_create_core99_for_form(bool is_laptop,
                                            bool firmware_nvram,
                                            bool raw_nvram);

/* Boot-latched Ethernet owner shared by OF, the backend and native opcodes. */
enum of_ethernet_driver { OF_ETHER_GMAC, OF_ETHER_BUILTIN, OF_ETHER_PCI };
enum of_ethernet_driver of_ci_ethernet_driver(void);
bool of_ci_ethernet_guest_imports(void);
void of_ci_destroy(of_ci_context *ctx);

/* Explicit, disabled-by-default firmware admission. All callbacks are borrowed;
 * the owner and executor outlive the context and are fenced before destruction.
 * execute runs job exactly once and returns only after synchronized completion,
 * without a device/context lock. It must not re-enter OF. Tickets and receipts
 * wrap the distinct firmware types, never native command completions. */
typedef struct {
    void *owner;
    int (*snapshot)(void *, uint8_t *logical8192);
    int (*prepare)(void *, uint32_t offset, const uint8_t *, size_t, void **ticket);
    void *(*persist)(void *, void *ticket);
    int (*finish)(void *, void *receipt);
    int (*acknowledge)(void *, void *ticket, bool delivered);
    void (*dispose)(void *, void *ticket, void *receipt);
    void *executor;
    void (*execute)(void *, void (*job)(void *), void *job_arg);
} of_nvram_backend;
of_ci_context *of_ci_create_core99_nvram(const of_nvram_backend *backend);
/* Explicit opt-in: legacy shipping tree, only nvram storage operations use the
 * transaction backend. No compatible/carrier publication or strict selector. */
of_ci_context *of_ci_create_core99_nvram_legacy(const of_nvram_backend *backend);
// Native-wire opt-in only: same legacy backend, authentic five-property root node.
of_ci_context *of_ci_create_core99_nvram_legacy_wire(const of_nvram_backend *backend);
bool of_ci_has_legacy_nvram(const of_ci_context *);
bool of_ci_legacy_nvram_instance(const of_ci_context *, of_ihandle);
/* Offline/default-off dependency: same firmware tree and borrowed backend,
 * but only typed NVRAM, read-only discovery and scoped lifetime effects.
 * No allocator/MMU/device delegation or production binding is supplied. */
of_ci_context *of_ci_create_core99_nvram_attachment(const of_nvram_backend *backend);
bool of_ci_has_nvram_attachment(const of_ci_context *ctx);
/* Shape check only, never an authority or reusable dispatch classification.
 * The consuming stage independently checks actual package/instance identity. */
bool of_ci_nvram_attachment_shape(const of_ci_context *, const char *, unsigned, unsigned);
bool of_ci_requires_strict_memory(const of_ci_context *ctx);
/* Engine handoff MUST check this along with its firmware owner seal. A failed
 * delivery faults this context even for a no-op with no durable ticket. */
bool of_ci_nvram_can_seal(const of_ci_context *ctx);
/* Bind once before first invocation. Borrowed authorities outlive the context.
 * Exit admission promises the engine consumes the pending request at its actual
 * EXEC_NATIVE return boundary BEFORE another guest instruction. Quiesce requires
 * a concrete firmware-device effect; it never implicitly seals native NVRAM. */
bool of_ci_nvram_bind_effects(of_ci_context *, const of_ci_effect_authority *allocator,
                             const of_ci_effect_authority *lifecycle);
bool of_ci_nvram_exit_pending(const of_ci_context *);
/* Engine calls only after stopping guest continuation; context remains terminal. */
bool of_ci_nvram_consume_exit(of_ci_context *);
/* Exact prefix of service return cells to publish; callback status is separate. */
unsigned of_ci_nvram_result_cells(const of_ci_context *);
int of_ci_nvram_callback_result(const of_ci_context *);

/* Single owner-lane transaction. stage consumes host-owned, schema-checked
 * cells/buffers and stages state only. output_bytes is actual buffer extent.
 * execute may persist, after the caller has planned/revalidated every output.
 * deliver publishes staged state only after actual guest cohort publication.
 * Every successful stage requires exactly one deliver, including failure. */
bool of_ci_nvram_begin_call(of_ci_context *ctx);
void of_ci_nvram_end_call(of_ci_context *ctx, bool delivered);
int of_ci_nvram_service_shape(const char *service, unsigned *in, unsigned *out);
int of_ci_nvram_stage(of_ci_context *ctx, of_cell *array, size_t *output_bytes);
int of_ci_nvram_execute(of_ci_context *ctx);
bool of_ci_nvram_deliver(of_ci_context *ctx, bool delivered);

/* NS_M18 D2 (#112): serialize the context's Core99 device tree into the
 * NewWorld packed "PMR&BGsTree" blob the in-ROM 68k OF->NameRegistry importer
 * walks. Writes into out[0..cap); returns the total byte length (incl. the
 * 12-byte magic) or 0 if it does not fit. DeviceTreeBase = blobBase + 0x0C.
 * The blob is position-independent (self-relative links) so it may be copied
 * verbatim to any guest address. Format: PACKED-DEVICE-TREE-FORMAT.md. */
size_t of_ci_serialize_packed(of_ci_context *ctx, uint8_t *out, size_t cap);

/* NS_M18 OF-CI early-environment fidelity (gated trampoline launch path).
 *  - of_ci_set_memory_size: write the real guest RAMSize into the /memory reg
 *    SIZE cell (default 0 preserved for the standalone unit test).
 *  - of_ci_set_claim_arena: retarget the `claim` bump-allocator arena to a
 *    guest-physical [base, limit) window (limit==0 == unbounded). Honors the
 *    NS_M18_CLAIM_BASE env override (hex). */
void of_ci_set_memory_size(of_ci_context *ctx, uint32_t ram_size);
void of_ci_set_claim_arena(of_ci_context *ctx, uint32_t base, uint32_t limit);
void of_ci_set_shim_entry(of_ci_context *ctx, uint32_t shim_entry);

/* Live Core99 ata-3 bus placement used to translate an NVRAM common
 * `boot-device` path into a StartLib-compatible `/chosen/bootpath`. */
typedef enum {
	OF_ATA_DEV_NONE  = 0,
	OF_ATA_DEV_DISK  = 1,
	OF_ATA_DEV_ATAPI = 2
} of_ata_dev_kind;

typedef struct of_ata_bus_topology {
	of_ata_dev_kind unit[2];
} of_ata_bus_topology;

/* Inspect this context's attached NVRAM backend (`common` 0x70 partition) for
 * an Open Firmware `boot-device` variable and, when it names a live Core99
 * `ata-3` unit+partition present in `topology`, rewrite `/chosen/bootpath` to
 * `/pci/mac-io/ata-3/<ata-disk|atapi-disk>@<unit>:<part>`.  Returns true iff
 * `/chosen/bootpath` was updated from NVRAM; returns false (leaving the static
 * bootpath untouched) on absent, malformed, non-ata-3, or absent-unit inputs.
 * NS_OS93_STARTUP=installer retains the launcher path for cold saved disk
 * selections, but honors them when guest_restart is true. installed refuses
 * stale kindless @1:6 after setup unit reordering. Both preserve CD @1:8.
 * Unset/unknown values retain normal behavior. Never modifies NVRAM bytes.
 * Does NOT establish that the target partition holds a valid System Folder. */
bool of_ci_apply_nvram_boot_device(of_ci_context *ctx,
                                   const of_ata_bus_topology *topology,
                                   bool guest_restart = false);

/* Optional host-side guest-RAM bounds [host_base, host_base + size) for the
 * legacy OF-CI dispatcher (#2932). When configured (non-NULL and size > 0),
 * legacy buffer readers/writers (read, getprop, setprop, nextprop,
 * package-to-path, instance-to-path, canon) require the accessed buffer span
 * to stay inside this window so a guest-supplied pointer or length cannot
 * read or write past the end of guest RAM. Passing (NULL, 0) clears the
 * window (the default for standalone host tests that pass stack buffers).
 * This bounds host buffer extents against one contiguous RAM window; it does
 * not replace paged-MMU translation or validate caller-owned C-string literals. */
void of_ci_set_guest_ram_bounds(of_ci_context *ctx, const uint8_t *host_base,
                                size_t size);

/* Reserve a stable, guest-physical buffer from the active OF claim arena.
 * `previous_next`, when non-NULL, receives the exact pre-alignment cursor for
 * a later failure-atomic publication rollback.  Returns 0 without changing the
 * arena when size/alignment is invalid or the bounded arena cannot satisfy the
 * request.  This only allocates an address; the caller remains responsible for
 * publishing bytes through an authenticated guest-memory writer. */
uint32_t of_ci_reserve_guest_buffer(of_ci_context *ctx, uint32_t size,
                                    uint32_t align, uint32_t *previous_next);

/* Undo only the most recent successful reservation.  This gives a publisher a
 * failure-atomic reserve/write transaction without permitting it to free an
 * older object around later OF allocations.  `previous_next` must be the
 * transaction token supplied by of_ci_reserve_guest_buffer(), rather than the
 * aligned allocation base: padding before an aligned buffer also belongs to
 * the reservation. */
bool of_ci_rollback_guest_buffer(of_ci_context *ctx, uint32_t previous_next,
                                 uint32_t base, uint32_t size);

/* True only when `ih` names a live instance whose canonical node-name equals
 * `name`.  Call-method backends use this to avoid granting a method belonging
 * to one OF device to an arbitrary opened instance. */
bool of_ci_ihandle_is_node(of_ci_context *ctx, of_ihandle ih,
                           const char *name);

/* Publish the staged compressed toolbox image base/size as two BE cells. Later
 * Trampolines read /rom/macos AAPL,toolbox-parcels; v02.13 reads the older
 * AAPL,toolbox-image,lzss spelling. Exactly one of those properties is exposed. */
bool of_ci_set_toolbox_payload(of_ci_context *ctx, bool lzss_property,
                               uint32_t rom_virt, uint32_t size);

/* Register a call-method backend (test double). Matched by exact method name.
 * Returns false if the backend table is full. */
bool of_ci_register_method(of_ci_context *ctx, const char *method,
                           of_call_method_fn fn, void *opaque);

/*
 * The OF-CI callback (what the Trampoline calls through r5).
 *
 *   array[0]               = service name  (host const char* cast to cell)
 *   array[1]               = n_args
 *   array[2]               = n_rets
 *   array[3 .. 3+n_args-1] = input args
 *   array[3+n_args ..]     = return cells (written here)
 *
 * Returns OF_CI_OK if the service name (and, for call-method/interpret, the
 * method name / forth literal) resolved to a handler, OF_CI_FAIL otherwise.
 * Every OF_CI_FAIL also bumps the unresolved counter.
 */
int of_ci_callback(of_ci_context *ctx, of_cell *array);

/* The anti-vacuity gate G2a.b headline: count of calls whose service/method
 * name did not resolve to a handler. MUST be 0 across the enumerated set. */
unsigned of_ci_unresolved_count(const of_ci_context *ctx);

/* ---- Direct DT introspection (for the unit test's coverage predicate) ---- */

/* Resolve a path to a phandle using component-wise unit-address-insensitive
 * matching. Returns OF_INVALID_PHANDLE on miss. */
of_phandle of_dt_finddevice(of_ci_context *ctx, const char *path);

/* getproplen-style length for (phandle,name): >= 0 if present, -1 if absent. */
int of_dt_getproplen(of_ci_context *ctx, of_phandle ph, const char *name);

/* True iff the property exists AND is flagged NON-FINAL (Q-S2a.3 provisional:
 * interrupt-map / interrupt-map-mask). The test asserts the query RESOLVES and
 * the length is NON-FINAL, and NEVER asserts the tuple cell content. */
bool of_dt_prop_is_nonfinal(of_ci_context *ctx, of_phandle ph, const char *name);

/* OF-diff harness (PR #211, issue #194): dump the live DT — every (node-path, prop,
 * big-endian value-hex) — to fp as greppable [OFCI-DT] lines, for the faithfulness
 * comparator tools/of-diff.py. Read-only / non-perturbing. Gated at the call site
 * (NS_OFCI_DT_DUMP). Spec: docs/archive/2026-07/planning/newsheep/2026-07-09-of-diff-harness-spec.md. */
void of_ci_dump_devicetree(of_ci_context *ctx, FILE *fp);

/* #2847 option (ii) follow-up: NS_II_BOOT_DISK_HLE armed on NewWorld and
 * NS_II_BOOT_DISK_STARTLIB not off.  Shared by the OF-CI tree (bootpath + .Disk node)
 * and the .Disk seam (rom_patches.cpp), so both sides give StartLib one answer. */
bool of_ci_ii_boot_disk_startlib_on(void);

#ifdef __cplusplus
}
#endif

#endif /* OPENFIRMWARE_CI_H */
