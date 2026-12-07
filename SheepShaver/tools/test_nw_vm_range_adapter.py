#!/usr/bin/env python3
"""ptch420 typed range normalization: one MODEL suite and one SOURCE-SHAPE suite.

Two different kinds of evidence live in this file and #1307 asks that they
not be read as one:

`VmRangeAdapterModelTest` exercises `adapt()` -- a **Python
re-implementation** of the validity rule. It certifies that the rule as
*restated here* accepts and rejects the intended ranges. It does NOT
execute, link against, or otherwise touch the shipped C++; if the C++
diverges from this model the model still passes.

`SourceShapeNewWorldVmRangeAdapterContract` is a SOURCE-SHAPE guard: it
certifies only that the OP_FIX_MEMTOP seams are still present, and still
ordered, in `rsrc_patches.cpp` / `sheepshaver_glue.cpp` / `emul_op.cpp`.
It does NOT certify that the adapter ever arms (on NewWorld it measurably
does not -- `armed=0`, 3/3 runs), nor that a consumer is ever reached.

Neither suite is behavioural evidence for a pillar. See `ns_source_shape`
and `docs/DIAGNOSTICS.md`, "Source-shape (structural) tests".
"""

import unittest

from ns_source_shape import SourceShapeTestCase, load

GLUE = load("src/kpx_cpu/sheepshaver_glue.cpp")
RSRC = load("src/rsrc_patches.cpp")
EMUL = load("src/emul_op.cpp")


def adapt(count, base, end, first, last, ram_base, ram_size):
    """Python MODEL of the typed-range validity rule -- not the shipped code."""
    valid = (
        ram_base != 0 and ram_base & 0xFFF == 0 and count != 0
        and end >= base and base >= ram_base and end < ram_base + ram_size
        and first == base >> 12 and last == end >> 12
    )
    return (first - (ram_base >> 12), last - (ram_base >> 12)) if valid else None


class VmRangeAdapterModelTest(unittest.TestCase):
    """MODEL-ONLY: exercises `adapt()` above, never the shipped C++."""

    def test_relocated_main_ram_request_is_normalized(self):
        self.assertEqual(
            adapt(0x3C00, 0x1FBD0ABC, 0x1FBD46BB,
                  0x1FBD0, 0x1FBD4, 0x10000000, 0x10900000),
            (0xFBD0, 0xFBD4),
        )

    def test_canonical_zero_and_non_ram_requests_are_preserved(self):
        self.assertIsNone(adapt(0xACA810, 0, 0xACA80F,
                                0, 0xACA, 0x10000000, 0x10900000))
        self.assertIsNone(adapt(0x1000, 0x46000, 0x46FFF,
                                0x46, 0x46, 0x10000000, 0x10900000))

    def test_zero_wrap_and_cross_boundary_are_rejected(self):
        self.assertIsNone(adapt(0, 0x10000000, 0x10000000,
                                0x10000, 0x10000, 0x10000000, 0x10900000))
        self.assertIsNone(adapt(1, 0xFFFFFFF0, 0x10,
                                0xFFFFF, 0, 0x10000000, 0x10900000))
        self.assertIsNone(adapt(0x2000, 0x208FF000, 0x20900FFF,
                                0x208FF, 0x20900, 0x10000000, 0x10900000))


class SourceShapeNewWorldVmRangeAdapterContract(SourceShapeTestCase):
    SHAPE_SOURCES = (RSRC, GLUE, EMUL)

    def test_exact_shared_seam_and_tst_contract(self):
        for word in ("0x2a04", "0xe0ad", "0x2004", "0xd083", "0x5380", "0x720c",
                     "0x2c00", "0xe2ae", "0x4a83", "0x6704", "0xba86", "0x6306",
                     "0x70ce", "0x6000", "0x00c0", "0x2f04", "0x4eba", "0xfb40"):
            self.assertShape(RSRC, word, "68k signature word of the shared seam")
        self.assertShape(RSRC, "M68K_EMUL_OP_FIX_MEMTOP")
        self.assertShape(RSRC, "ns_nw_vm_range_adapter_arm")
        self.assertShape(RSRC, "range_adapters == 1")
        self.assertShape(RSRC, "range_adapters == 1 && RAMBase != 0")
        self.assertShape(RSRC, "mode=relocated opcode=fe4a armed=1")
        self.assertShape(GLUE, "vm_write_memory_4(gpr(1), lookup_base)")
        self.assertShape(GLUE, "lookup_base = base - RAMBase")
        self.assertShape(GLUE, "zero_to_relocated_shape")
        self.assertShape(GLUE, "gpr(13) = first - page_base")
        self.assertShape(GLUE, "gpr(14) = last - page_base")

    def test_physical_zero_retains_authored_push_without_arming(self):
        self.assertShape(RSRC, "else if (range_adapters == 1)")
        self.assertShape(RSRC, "mode=physical-zero-organic opcode=2f04 armed=0")
        mutation = RSRC.index("*range_adapter = htons(M68K_EMUL_OP_FIX_MEMTOP)")
        relocated_gate = RSRC.rindex("range_adapters == 1 && RAMBase != 0", mutation)
        arm = RSRC.index("ns_nw_vm_range_adapter_arm", mutation)
        organic = RSRC.index("mode=physical-zero-organic", arm)
        self.assertLess(relocated_gate, mutation)
        self.assertLess(mutation, arm)
        self.assertLess(arm, organic)

    def test_provider_page_physical_zero_skip_keeps_publish_contract(self):
        """#1947 F2: the provider-page twin of the physical-zero-organic rule.

        SOURCE-SHAPE only. The decision itself is executed offline by
        src/machine/test_nw_vm_provider_page_policy.cpp; this pins that the
        glue actually routes through it: every return of the install after
        authentication comes from `ns_nw_vm_provider_page_install_ok`, the
        guest-code write sits after the `writes_seam` check, the skip prints
        its once-only SKIPPED line, and the shadow publish still aborts when
        the install returns false.
        """
        body = GLUE.raw_between("static bool ns_nw_vm_provider_page_install(void)",
                                "\n}\n")
        self.assertShape(body, "ns_nw_vm_provider_page_verdict(")
        self.assertShape(body, "true, matches == 1, RAMBase, "
                               "ns_nw_vm_provider_page_force_seam())")
        self.assertShape(body, "return ns_nw_vm_provider_page_install_ok(verdict);",
                         "post-authentication returns must use the tested contract")
        self.assertNoShape(body, "return true;\n}",
                           "the final return must not bypass the tested contract")
        skip = body.index("if (!ns_nw_vm_provider_page_writes_seam(verdict))")
        skipped_line = body.index("[NW-VM-PROVIDER-PAGE] SKIPPED", skip)
        write = body.index("WriteMacInt16(match, M68K_EMUL_OP_FIX_MEMTOP);")
        arm = body.index("ns_nw_vm_provider_page_arm(match + 2u);")
        self.assertLess(skip, skipped_line)
        self.assertLess(skipped_line, write)
        self.assertLess(write, arm)
        self.assertShape(body, "mode=physical-zero-organic opcode=2f07 armed=0")
        # Slice the WHOLE publish branch, up to its closing brace at one tab of
        # indentation. WHY: #2877 (ed25958aa) put an XLATE early `return;` at
        # the top of this branch, so the old slice ending at the first
        # `return;` stopped before the install check and failed on a seam that
        # still exists (#2999). Plain terms: the test was reading too little of
        # the function, not catching a real bug.
        publish = GLUE.raw_between("if (emul_op == PPC_OP_NW_VM_SHADOW_PUBLISH)",
                                   "\n\t}\n",
                                   why="whole shadow-publish branch")
        install = publish.index("!ns_nw_vm_provider_page_install()) {")
        refused = publish.index("[NW-VM-SHADOW] REFUSED", install)
        abort = publish.index("abort();", refused)
        # Bind the install check and abort() to ONE condition/body pair: no
        # brace or return may sit between the condition's `{` and the abort,
        # so an unrelated abort() elsewhere in the branch cannot satisfy this.
        guarded = publish.norm[install:abort]
        self.assertNotIn("}", guarded,
                         "install failure must reach abort() in the same block")
        self.assertNotIn("return", guarded,
                         "install failure must not return before abort()")
        self.assertLess(publish.index("if (!exact || !ns_m18_vm_shadow_publish("),
                        install)
        # The branch's only early exit is the XLATE decline, and it is gated
        # on XLATE being armed and requested with RAM at physical zero. So the
        # ordinary (non-XLATE) path still falls through to the install check.
        # NOT ESTABLISHED here: which runtime configurations arm XLATE.
        self.assertShapeCount(publish, "return;", 2,
                              "XLATE decline plus the post-install return")
        xlate_gate = publish.index(
            "if (ns_xlate_armed && ns_xlate_requested && exact && RAMBase == 0) {")
        early_return = publish.index("return;")
        self.assertLess(xlate_gate, early_return)
        self.assertLess(early_return, install)
        self.assertNotIn("}", publish.norm[xlate_gate:early_return],
                         "the early return must sit inside the XLATE gate's block")

    def test_primary_node_is_not_relocated_and_restore_is_idempotent(self):
        self.assertNoShape(EMUL, "WriteMacInt32(node + 0x08, RAMBase)",
                           "ptch420's primary node must stay zero-based")
        self.assertShape(GLUE, "exact idempotent post-bracket state")
        self.assertShape(GLUE, "ns_nw_vm_range_adapter_restore_once()")
        self.assertShape(EMUL, "ns_m18_memsize_legacy_c5_restore()")

    def test_both_consumers_reject_the_unarmed_zero_continuation(self):
        """#1151 loose-ends: the two OP_FIX_MEMTOP consumers must be symmetric.

        On NewWorld the range adapter is never armed (`armed=0`, 3/3 runs -- see
        docs/newworld-boot/I1151-1EF4-WRITE-ORDERING.md section 4), so its
        continuation stays 0. Without the `!= 0` term an OP_FIX_MEMTOP arriving
        with gpr(24) == 0 would match the unarmed sentinel and enter the range
        branch. Reachability was NEVER demonstrated: this pins a defence-in-depth
        narrowing, not a fixed defect.
        """
        for consumer, sentinel in (
            ("ns_nw_vm_range_adapter_consume", "ns_nw_vm_range_adapter_continuation"),
            ("ns_nw_vm_provider_page_consume", "ns_nw_vm_provider_page_continuation"),
        ):
            body = EMUL.raw_between("bool %s(uint32 pc)" % consumer, "\n}\n")
            self.assertShape(
                body, "%s != 0" % sentinel,
                "%s must reject the unarmed zero continuation" % consumer)
            self.assertShape(body, "pc == %s" % sentinel)


if __name__ == "__main__":
    unittest.main()
