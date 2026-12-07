/*
 * Private authority exposed by the process-isolated opcode harness.
 *
 * This is deliberately a query-only surface.  The only writer is a file-local
 * lexical scope in sheepshaver_glue.cpp, reachable from one validated
 * NS_TEST_DATA_MMU vector.  It is not ROM identity and must never be used to
 * authorize any route other than the default-off scalar data-MMU test seam.
 */
#ifndef OPCODE_TEST_AUTHORITY_H
#define OPCODE_TEST_AUTHORITY_H

#ifdef __cplusplus
extern "C" {
#endif

bool ns_opcode_test_v0227_data_mmu_scope_active(void);
/* A native-vector fixture authenticates family only; it explicitly excludes
 * the older test-only canonical activation so production admission is tested. */
bool ns_opcode_test_native_vector_scope_active(void);

/* Distinct from the data lease: one validated, process-isolated instruction
 * fixture may authenticate exact-v02.27 handler geometry without pretending
 * PatchROM admitted a real ROM. No normal boot can write this scope. */
bool ns_opcode_test_v0227_instruction_mmu_scope_active(void);
/* Narrow sub-scope for the canonical dispatch adapter fixture. Query only. */
bool ns_opcode_test_v0227_authority_dispatch_scope_active(void);

#ifdef __cplusplus
}
#endif

#endif /* OPCODE_TEST_AUTHORITY_H */
