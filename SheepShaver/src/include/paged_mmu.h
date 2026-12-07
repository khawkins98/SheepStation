/*
 *  paged_mmu.h - PowerPC classic 32-bit MMU translation core (NS_M18 S1 Task A2)
 *
 *  Mechanism-agnostic, standalone translation function: BAT match first, then
 *  segment + hashed-PTE (HTAB) walk. As of S1 T2 the phys-reader is installed
 *  under the NS_M18_PAGED_MMU gate (ppc-cpu.cpp), but `paged_mmu_translate` still
 *  has NO caller in the binary until the T4 consult — it remains a pure function
 *  exercised in isolation by test_paged_mmu (and inert when its gate is off).
 *
 *  Authority: docs/archive/2026-06/superpowers/plans/2026-06-14-ss-m18-s1-impl-paged-mmu.md Task A2.
 *  High BATs (SPR 560-575) are NOT modelled here — they are dead code on the
 *  target machine (plan AD-2) and are omitted from translation by design.
 */
#ifndef PAGED_MMU_H
#define PAGED_MMU_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The HTAB walk must read guest physical memory (the PTEGs). The translate
 * signature is pinned (no memory param), so the physical-word reader is
 * installed out-of-band. `pa` is a 4-byte-aligned guest physical address; the
 * reader returns the 32-bit PTE word stored there (host-native; the synthetic
 * test stores plain uint32 words, so endianness is out of scope of the walk). */
typedef uint32_t (*paged_mmu_phys_reader)(uint32_t pa, void *opaque);
void paged_mmu_set_phys_reader(paged_mmu_phys_reader fn, void *opaque);

/*
 * Immutable architectural input for the explicit-reader data-side walker.
 * `mapping_generation` is carried with the snapshot for later transaction
 * revalidation; the pure walk never treats it as translation authority.
 */
typedef struct paged_mmu_arch_state {
	uint32_t sr[16];
	uint32_t bat[16];
	uint32_t sdr1;
	uint32_t msr;
	uint64_t mapping_generation;
} paged_mmu_arch_state_t;

/* Unlike the legacy process-global reader above, this callback is explicit and
 * can report an unavailable physical word distinctly from a word whose value is
 * zero. Values are logical 32-bit guest big-endian words, independent of host
 * byte order. */
typedef bool (*paged_mmu_read_be32_fn)(void *opaque, uint32_t pa,
	                                  uint32_t *out_value);

typedef enum paged_mmu_data_walk_status {
	PAGED_MMU_DATA_INVALID_ARGUMENT = 0,
	PAGED_MMU_DATA_RESOLVED_REAL,
	PAGED_MMU_DATA_RESOLVED_BAT,
	PAGED_MMU_DATA_RESOLVED_PTE,
	PAGED_MMU_DATA_DIRECT_STORE,
	PAGED_MMU_DATA_TRANSLATION_MISS,
	PAGED_MMU_DATA_PROTECTION,
	PAGED_MMU_DATA_BACKEND_FAILURE
} paged_mmu_data_walk_status_t;

/* Detailed result from one data-side EA lookup. Route-specific fields are valid
 * only for their corresponding RESOLVED status (and for PROTECTION when the
 * denying BAT/PTE has been identified). `bat_pair`/`pte_slot` are 0xff when no
 * such entry was selected. This is evidence, not permission to access `pa`. */
typedef struct paged_mmu_data_walk {
	paged_mmu_data_walk_status_t status;
	uint32_t ea;
	uint32_t pa;
	uint32_t relevant_sr;
	uint8_t selected_key;
	uint8_t pp;
	uint8_t bat_pair;
	uint8_t pte_slot;
	uint32_t bat_upper;
	uint32_t bat_lower;
	uint32_t pte0_address;
	uint32_t pte1_address;
	uint32_t pte0;
	uint32_t pte1;
	bool pte_secondary;
} paged_mmu_data_walk_t;

/*
 * Perform one privilege-correct 32-bit PowerPC data translation without
 * changing memory or architectural state. MSR[DR]=0 is real-mode identity.
 * With translation enabled the order is DBAT0..3, then primary and secondary
 * hashed PTEGs. `write_access` selects read-vs-write protection only; width,
 * alignment, endpoint classification, and PTE R/C mutation belong to the
 * enclosing canonical transaction.
 */
paged_mmu_data_walk_status_t paged_mmu_walk_data(
	const paged_mmu_arch_state_t *state, uint32_t ea, bool write_access,
	paged_mmu_read_be32_fn read_be32, void *reader_opaque,
	paged_mmu_data_walk_t *out_walk);

typedef enum paged_mmu_instruction_walk_status {
	PAGED_MMU_INSTRUCTION_INVALID_ARGUMENT = 0,
	PAGED_MMU_INSTRUCTION_RESOLVED_REAL,
	PAGED_MMU_INSTRUCTION_RESOLVED_BAT,
	PAGED_MMU_INSTRUCTION_RESOLVED_PTE,
	PAGED_MMU_INSTRUCTION_DIRECT_STORE,
	PAGED_MMU_INSTRUCTION_NO_EXECUTE,
	PAGED_MMU_INSTRUCTION_TRANSLATION_MISS,
	PAGED_MMU_INSTRUCTION_PROTECTION,
	PAGED_MMU_INSTRUCTION_GUARDED,
	PAGED_MMU_INSTRUCTION_BACKEND_FAILURE
} paged_mmu_instruction_walk_status_t;

/* Detailed result from one instruction-side EA lookup. The selected route is
 * immutable evidence: it does not authorize a fetch and the walker never
 * changes PTE R/C. `protection_denied` and `guarded` retain both attributes
 * when a selected BAT/PTE has more than one reason that it cannot be fetched;
 * status reports PROTECTION before GUARDED in that combined case. */
typedef struct paged_mmu_instruction_walk {
	paged_mmu_instruction_walk_status_t status;
	uint32_t ea;
	uint32_t pa;
	uint32_t relevant_sr;
	uint8_t selected_key;
	uint8_t pp;
	uint8_t bat_pair;
	uint8_t pte_slot;
	uint32_t bat_upper;
	uint32_t bat_lower;
	uint32_t pte0_address;
	uint32_t pte1_address;
	uint32_t pte0;
	uint32_t pte1;
	bool pte_secondary;
	bool protection_denied;
	bool guarded;
} paged_mmu_instruction_walk_t;

/* Perform one privilege-correct 32-bit PowerPC instruction translation without
 * changing memory or architectural state. MSR[IR]=0 is real-mode identity.
 * With translation enabled the order is IBAT0..3, then SR[T]/SR[N], then the
 * primary and secondary hashed PTEGs. Guarded storage is classified explicitly
 * and is never returned as a fetchable route. */
paged_mmu_instruction_walk_status_t paged_mmu_walk_instruction(
	const paged_mmu_arch_state_t *state, uint32_t ea,
	paged_mmu_read_be32_fn read_be32, void *reader_opaque,
	paged_mmu_instruction_walk_t *out_walk);

/*
 * Translate effective address `ea` to physical address.
 *
 *   sr[16]   - segment registers SR0..SR15 (T=0 memory segments assumed)
 *   bat[16]  - BAT registers in SPR_IBAT0U..SPR_DBAT3L order (528..543):
 *              [0..7] = IBAT0U,IBAT0L..IBAT3U,IBAT3L; [8..15] = DBAT0U..DBAT3L.
 *              Data translation here scans the 4 DBAT pairs.
 *   sdr1     - HTAB base/mask (HTABORG bits 0-15, HTABMASK bits 23-31).
 *   ea       - the 32-bit effective address.
 *   msr_dr   - data-translation enable (MSR[DR]); 0 => real mode, PA == EA.
 *   out_pa   - resolved physical address (only valid on a true return).
 *
 * Returns true on resolve (out_pa written), false on translation fault.
 */
bool paged_mmu_translate(const uint32_t sr[16], const uint32_t bat[16],
                         uint32_t sdr1, uint32_t ea, uint32_t msr_dr,
                         uint32_t *out_pa);

/* Instruction-side counterpart: uses MSR[IR] and IBAT0..3 before the shared
 * segment/HTAB walk. Keeping this separate prevents a fetch from silently
 * consulting a DBAT mapping that is valid only for data operands. */
bool paged_mmu_translate_instruction(const uint32_t sr[16], const uint32_t bat[16],
                                     uint32_t sdr1, uint32_t ea, uint32_t msr_ir,
                                     uint32_t *out_pa);

#ifdef __cplusplus
}
#endif

#endif /* PAGED_MMU_H */
