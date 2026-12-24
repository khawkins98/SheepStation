#!/usr/bin/env python3
"""ptch420 typed range normalization model suite.

`VmRangeAdapterModelTest` exercises `adapt()` -- a Python re-implementation
of the validity rule. It certifies that the rule as restated here accepts and
rejects the intended ranges. It does NOT execute, link against, or otherwise
touch the shipped C++; if the C++ diverges from this model the model still
passes.
"""

import unittest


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


if __name__ == "__main__":
    unittest.main()
