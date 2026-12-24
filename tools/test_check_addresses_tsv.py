#!/usr/bin/env python3
"""Tests for check_addresses_tsv.py's Task-3 (#1219 W2.1) coverage floor and
Ruling-6 bounds guard. Most fixtures build tiny TSV fragments directly -- never
relying on the live tree's row count, which churns. The two coverage-floor
"removal" tests are the exception: they edit a copy of the REAL addresses.tsv,
because the whole point of the floor is to catch a migration silently dropping
a real pinned row, and a synthetic fixture can't demonstrate that."""
import os
import io
from contextlib import redirect_stdout, redirect_stderr
from unittest import mock
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import check_addresses_tsv as cat  # noqa: E402

# Hang-only bound for one whole checker subprocess, not a speed budget: a
# healthy run returns as soon as the checker exits, however loaded the host.
CHECKER_HANG_SECONDS = 900


def _write(tmp, text):
    path = Path(tmp) / "addresses.tsv"
    path.write_text(text, encoding="utf-8")
    return path


def _fixture_row(address, name, *, space="arena"):
    """A minimal, individually-valid row. Owning_doc must exist for real --
    load_records() checks it against the actual repo tree, not a fixture root."""
    return "\t".join([
        address, space, name, "fixture record for a Task-3 unit test",
        "independent", "independent",
        "INDEPENDENT: emulator arena mapping/source-derived;",
        "docs/newworld-boot/ADDRESS-CODEX.md", "offline",
    ])


class PinnedCoverageFloorTests(unittest.TestCase):
    def test_current_tree_satisfies_the_floor(self):
        # Positive control: the real, already-repaired addresses.tsv must pass.
        _, rows = cat.load_records()
        cat.require_pinned_coverage(rows)  # must not raise

    def test_removing_a_pinned_exact_row_trips_the_floor(self):
        # The Task-2 regression this floor exists to catch: delete one of the
        # five restored rows and confirm the checker NAMES it, not just fails.
        lines = cat.TSV.read_text(encoding="utf-8").splitlines()
        victim = "0x68063e20"
        kept = [line for line in lines if not line.startswith(victim + "\t")]
        self.assertEqual(len(kept), len(lines) - 1,
                          "fixture setup did not find the victim row -- test is not exercising anything")
        with tempfile.TemporaryDirectory() as tmp:
            path = _write(tmp, "\n".join(kept) + "\n")
            _, rows = cat.load_records(path)
            with self.assertRaises(cat.Failure) as ctx:
                cat.require_pinned_coverage(rows)
            self.assertIn(victim, str(ctx.exception))

    def test_a_pinned_address_demoted_to_range_only_still_trips_the_floor(self):
        # The defect shape this floor specifically targets: the address survives
        # NUMERICALLY (still inside an enclosing range) but loses its own record.
        # "Resolves to something" would pass here; "resolves to a record of its
        # own" must not.
        lines = cat.TSV.read_text(encoding="utf-8").splitlines()
        victim = "0x68063e20"
        kept = [line for line in lines if not line.startswith(victim + "\t")]
        kept.append(_fixture_row("[0x68063e00,0x68063e40)", "covering range only"))
        with tempfile.TemporaryDirectory() as tmp:
            path = _write(tmp, "\n".join(kept) + "\n")
            _, rows = cat.load_records(path)
            with self.assertRaises(cat.Failure) as ctx:
                cat.require_pinned_coverage(rows)
            self.assertIn(victim, str(ctx.exception))

    def test_removing_a_pinned_range_row_trips_the_floor(self):
        lines = cat.TSV.read_text(encoding="utf-8").splitlines()
        victim = "[0x6806d7cc,0x6806d7e0]"
        kept = [line for line in lines if not line.startswith(victim + "\t")]
        self.assertEqual(len(kept), len(lines) - 1,
                          "fixture setup did not find the victim range row -- test is not exercising anything")
        with tempfile.TemporaryDirectory() as tmp:
            path = _write(tmp, "\n".join(kept) + "\n")
            _, rows = cat.load_records(path)
            with self.assertRaises(cat.Failure) as ctx:
                cat.require_pinned_coverage(rows)
            self.assertIn("0x6806d7cc", str(ctx.exception))

    def test_a_brand_new_address_does_not_trip_the_floor(self):
        # Scope note (#1219 W2.1 final review, I3): this proves only that the
        # FLOOR is a floor. It does NOT prove an addition is free end to end --
        # require_semantics()'s disposition lock is a separate door, and
        # AddingARowTests below is what actually walks through it.
        text = cat.TSV.read_text(encoding="utf-8")
        new_row = _fixture_row("0x77777777", "brand new landmark, not part of the pinned baseline")
        with tempfile.TemporaryDirectory() as tmp:
            path = _write(tmp, text.rstrip("\n") + "\n" + new_row + "\n")
            _, rows = cat.load_records(path)
            cat.require_pinned_coverage(rows)  # must not raise

    def test_a_brand_new_range_does_not_trip_the_floor(self):
        text = cat.TSV.read_text(encoding="utf-8")
        new_row = _fixture_row("[0x77770000,0x77780000)", "brand new range, not part of the pinned baseline")
        with tempfile.TemporaryDirectory() as tmp:
            path = _write(tmp, text.rstrip("\n") + "\n" + new_row + "\n")
            _, rows = cat.load_records(path)
            cat.require_pinned_coverage(rows)  # must not raise


class AddingARowTests(unittest.TestCase):
    """What actually happens when someone adds an address (#1219 W2.1 final
    review, I3). The previous suite only called require_pinned_coverage() and so
    never reached the INDEPENDENT_DISPOSITION_COUNTS lock -- it reported
    "additions are free" for a case that in fact fails the gate. These tests run
    the same sequence main() runs, so the answer they give is the real one."""

    def _full_check(self, extra_row):
        text = cat.TSV.read_text(encoding="utf-8").rstrip("\n") + "\n" + extra_row + "\n"
        with tempfile.TemporaryDirectory() as tmp:
            path = _write(tmp, text)
            _, rows = cat.load_records(path)
            cat.require_pinned_coverage(rows)
            cat.require_semantics(rows)

    def test_a_rom_qualified_addition_is_genuinely_free(self):
        # The common case: a newly measured ROM PC. It claims no
        # identity-independence, so no population lock applies and nothing in
        # Python needs editing.
        row = "\t".join([
            "0x5000ffff", "rom", "fixture ROM landmark for a unit test",
            "fixture record for an I3 unit test", "newworld", "newworld",
            "IDENTITY-PINNED ROM observation; fixture",
            "docs/newworld-boot/ADDRESS-CODEX.md", "offline",
        ])
        self._full_check(row)  # must not raise

    def test_an_independent_addition_is_locked_and_says_what_to_do(self):
        # The friction case, kept deliberately: `independent`/`independent` is the
        # strongest claim a row can make, so its population is reviewed. The
        # contract this test enforces is that the failure is ACTIONABLE -- it must
        # name the constant, the file, and the alternative.
        with self.assertRaises(cat.Failure) as ctx:
            self._full_check(_fixture_row("0x77777777", "brand new independent landmark"))
        message = str(ctx.exception)
        # Baseline tracks INDEPENDENT_DISPOSITION_COUNTS["arena"], bumped to 65 by
        # #1653 (0x68086290, LA_DispatchTable slot 0xc52). The assertion pins the
        # NEXT transition, so it moves with the constant by design.
        self.assertIn("arena 65->66", message)
        self.assertIn("INDEPENDENT_DISPOSITION_COUNTS", message)
        self.assertIn("tools/check_addresses_tsv.py", message)
        self.assertIn("newworld", message)


class PrimarySymbolTests(unittest.TestCase):
    """PRIMARY-SYMBOL designates which of several equally specific records at one
    address the address-only symbolizer names. Two claims would put the resolver
    back on row order; a claim with no collision misleads the next reader."""

    def _load(self, rows):
        text = "\n".join(["\t".join(cat.FIELDS)] + rows) + "\n"
        with tempfile.TemporaryDirectory() as tmp:
            return cat.load_records(_write(tmp, text))

    def _designated(self, address, name):
        row = _fixture_row(address, name).split("\t")
        row[6] += "; PRIMARY-SYMBOL: address-only symbolizer name for this address"
        return "\t".join(row)

    def test_one_designation_among_colliding_records_is_accepted(self):
        self._load([
            self._designated("0x00100000", "the name this address gets"),
            _fixture_row("0x00100000", "a second, complementary fact here"),
        ])  # must not raise

    def test_two_designations_at_one_address_are_rejected(self):
        with self.assertRaises(cat.Failure) as ctx:
            self._load([
                self._designated("0x00100000", "first claim"),
                self._designated("0x00100000", "second claim"),
            ])
        self.assertIn("0x00100000", str(ctx.exception))
        self.assertIn("PRIMARY-SYMBOL", str(ctx.exception))

    def test_a_designation_with_no_collision_is_rejected(self):
        with self.assertRaises(cat.Failure) as ctx:
            self._load([self._designated("0x00100000", "sole record, nothing to disambiguate")])
        self.assertIn("only record", str(ctx.exception))


class RangeInclusivityAmbiguityTests(unittest.TestCase):
    """Ruling 6 (Task 1 review, #1219 W2.1): ns_m18_address_records.h resolves
    overlapping records by narrowest match, computing width = hi - lo without
    consulting hi_inclusive -- so an inclusive [lo,hi] and a half-open [lo,hi)
    record with identical numeric bounds tie, and the winner is unspecified.
    Reject the ambiguous pair at the TSV layer instead (the C++ tie-break itself
    is intentionally left alone -- out of this PR's scope)."""

    def test_identical_bounds_different_inclusivity_is_rejected(self):
        text = "\n".join([
            "\t".join(cat.FIELDS),
            _fixture_row("[0x00100000,0x00100010)", "half-open fixture"),
            _fixture_row("[0x00100000,0x00100010]", "inclusive fixture"),
        ]) + "\n"
        with tempfile.TemporaryDirectory() as tmp:
            path = _write(tmp, text)
            with self.assertRaises(cat.Failure) as ctx:
                cat.load_records(path)
            self.assertIn("0x00100000", str(ctx.exception))

    def test_identical_bounds_same_inclusivity_is_an_ordinary_qualified_duplicate(self):
        # Two qualified records CAN legitimately share bounds+inclusivity (different
        # name/state, e.g. distinct ROM-family qualifications) -- only a DIFFERING
        # inclusivity flag on matching bounds is the Ruling-6 defect.
        text = "\n".join([
            "\t".join(cat.FIELDS),
            _fixture_row("[0x00100000,0x00100010)", "half-open fixture A"),
            _fixture_row("[0x00100000,0x00100010)", "half-open fixture B"),
        ]) + "\n"
        with tempfile.TemporaryDirectory() as tmp:
            path = _write(tmp, text)
            cat.load_records(path)  # must not raise

    def test_different_bounds_different_inclusivity_is_unaffected(self):
        # Sanity control: the guard keys on matching (lo, hi), not on inclusivity
        # alone -- two unrelated ranges must never collide.
        text = "\n".join([
            "\t".join(cat.FIELDS),
            _fixture_row("[0x00100000,0x00100010)", "half-open fixture"),
            _fixture_row("[0x00200000,0x00200010]", "unrelated inclusive fixture"),
        ]) + "\n"
        with tempfile.TemporaryDirectory() as tmp:
            path = _write(tmp, text)
            cat.load_records(path)  # must not raise


class CrossIdentityPrecedenceTests(unittest.TestCase):
    """Re-review recommendation (#1219 W2.1 final review, "closing fixes" item 2):
    pin the load-bearing guarantee the whole C1 fix rests on. In
    ns_m18_symbolize_address() (ns_m18_address_records.h), pass 1's scope-conflict
    check returns the ambiguous sentinel and RETURNS before pass 2 ever reads
    primary_symbol -- so PRIMARY-SYMBOL can settle a collision WITHIN one identity
    scope, but can never override two mutually exclusive ROM identities
    disagreeing about what an address is. This was previously proven only by a
    reviewer's ad-hoc fixture; nothing in the tree pinned it, so a future refactor
    that reordered the two passes could silently start emitting a confident label
    where two ROM identities disagree."""

    def _symbolize(self, tmp, address, tsv_path):
        compiler = shutil.which("c++") or shutil.which("clang++") or shutil.which("g++")
        if compiler is None:
            self.skipTest("no C++ compiler available for consumer-path test")
        source = Path(tmp) / "consumer.cpp"
        binary = Path(tmp) / "consumer"
        source.write_text(
            '#include "ns_m18_address_records.h"\n'
            "#include <stdio.h>\n"
            "#include <stdlib.h>\n"
            "int main(int argc, char **argv) {\n"
            "    const char *name = ns_m18_symbolize_address((uint32_t)strtoul(argv[1], 0, 0));\n"
            "    if (name) puts(name);\n"
            "    return name ? 0 : 3;\n"
            "}\n",
            encoding="utf-8",
        )
        build = subprocess.run(
            [compiler, "-std=c++11", "-I", str(cat.HEADER.parent), str(source), "-o", str(binary)],
            text=True, capture_output=True, timeout=120,
        )
        self.assertEqual(build.returncode, 0, "consumer harness did not compile:\n" + build.stderr)
        env = os.environ.copy()
        env["NS_M18_ADDRESS_TSV"] = str(tsv_path)
        result = subprocess.run([str(binary), address], env=env, text=True, capture_output=True, timeout=30)
        return result.returncode, result.stdout.strip()

    def test_primary_symbol_cannot_override_a_cross_identity_disagreement(self):
        # Two records at ONE address, in DIFFERENT, mutually exclusive identity
        # scopes (newworld/newworld vs. oldworld/oldworld), with DIFFERENT names,
        # one of them tagged PRIMARY-SYMBOL. Within a single scope this token
        # would settle the collision (see PrimarySymbolTests above); across
        # scopes it must not -- pass 1 has to refuse before pass 2 ever looks at
        # the flag.
        header = "\t".join(cat.FIELDS) + "\n"
        rows = [
            "\t".join([
                "0x00100000", "arena", "the newworld claim (PRIMARY-SYMBOL designated)",
                "fixture record for the cross-identity precedence unit test",
                "newworld", "newworld",
                "DERIVED: NewWorld-scope fixture; PRIMARY-SYMBOL: address-only "
                "symbolizer name for this address",
                "docs/newworld-boot/ADDRESS-CODEX.md", "offline",
            ]),
            "\t".join([
                "0x00100000", "arena", "the oldworld claim (no designation)",
                "fixture record for the cross-identity precedence unit test",
                "oldworld", "oldworld", "DERIVED: OldWorld-scope fixture",
                "docs/newworld-boot/ADDRESS-CODEX.md", "offline",
            ]),
        ]
        text = header + "\n".join(rows) + "\n"
        with tempfile.TemporaryDirectory() as tmp:
            tsv_path = Path(tmp) / "fixture.tsv"
            tsv_path.write_text(text, encoding="utf-8")
            returncode, stdout = self._symbolize(tmp, "0x00100000", tsv_path)
        self.assertEqual(
            (returncode, stdout), (0, "[ambiguous address record]"),
            "a PRIMARY-SYMBOL claim on one side of a cross-identity disagreement "
            "must not settle it -- the resolver must stay ambiguous",
        )


class ActiveCheckerTests(unittest.TestCase):
    def test_supported_wrapper_checks_real_generated_consumer_from_foreign_cwd(self):
        # The wait ends on the checker's own exit, which is the event under test.
        # The timeout only turns a real hang into a failure. The full checker
        # compiles a C++ consumer and runs it dozens of times: it took 53 s
        # alone at load ~50 and overran the old 60 s bound in a gate run (#2063).
        # Load changes how long this takes, never what it asserts: a failing
        # checker still exits 2 without the "verified" receipt.
        with tempfile.TemporaryDirectory() as tmp:
            result = subprocess.run(
                ["bash", str(cat.ROOT / "SheepShaver/tools/core/check-addresses-tsv.sh")],
                cwd=tmp, capture_output=True, text=True, timeout=CHECKER_HANG_SECONDS)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("C++ consumer verified", result.stdout)

    def test_generation_preserves_manual_identity_prose_and_is_idempotent(self):
        _, rows = cat.load_records()
        original = cat.MANUAL.read_text()
        # Arbitrary manual edits must survive, not just the frozen introduction.
        original = "manual prefix sentinel\n" + original + "\nmanual suffix sentinel\n"
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "manual.md"
            path.write_text(original)
            with mock.patch.object(cat, "MANUAL", path):
                cat.update_manual(rows, write=True)
                self.assertEqual(path.read_text(), original)
                cat.update_manual(rows, write=True)
                cat.update_manual(rows, write=False)
                self.assertEqual(path.read_text(), original)

    def test_generation_refuses_to_erase_unexpected_prose_or_bad_boundaries(self):
        _, rows = cat.load_records()
        original = cat.MANUAL.read_text()
        for altered in (
            original.replace(cat.END, cat.END + "\nmanual note"),
            original.replace("## Preserved refuted hypotheses", "manual note\n## Preserved refuted hypotheses"),
            original.replace(cat.BEGIN, cat.BEGIN + cat.BEGIN),
            original.replace(cat.END, "missing end"),
        ):
            with self.subTest(altered=altered[-40:]), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp) / "manual.md"
                path.write_text(altered)
                with mock.patch.object(cat, "MANUAL", path), self.assertRaises(cat.Failure):
                    cat.update_manual(rows, write=True)
                self.assertEqual(path.read_text(), altered)

    def test_stale_generated_include_fails_before_consumer(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "stale.inc"
            path.write_text("stale data")
            errors = io.StringIO()
            with mock.patch.object(cat, "INC", path), mock.patch.object(sys, "argv", ["checker"]), \
                    mock.patch.object(cat, "exercise_consumer") as consumer, redirect_stderr(errors):
                self.assertEqual(cat.main(), 2)
                consumer.assert_not_called()
            self.assertIn("ns_m18_addresses.inc is stale", errors.getvalue())

    def test_write_receipt_does_not_claim_consumer_verification(self):
        with tempfile.TemporaryDirectory() as tmp:
            manual = Path(tmp) / "manual.md"
            manual.write_text(cat.MANUAL.read_text())
            output = io.StringIO()
            with mock.patch.object(cat, "INC", Path(tmp) / "data.inc"), \
                    mock.patch.object(cat, "MANUAL", manual), \
                    mock.patch.object(sys, "argv", ["checker", "--write-generated"]), \
                    mock.patch.object(cat, "exercise_consumer") as consumer, redirect_stdout(output):
                self.assertEqual(cat.main(), 0)
                consumer.assert_not_called()
            self.assertIn("C++ consumer NOT verified", output.getvalue())

    def test_real_consumer_detects_missing_thunk_in_embedding(self):
        # Compile the actual header with a mutated generated include: row-level
        # presence alone cannot prove that the running symbolizer consumes it.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            header = root / cat.HEADER.name
            shutil.copyfile(cat.HEADER, header)
            original = cat.INC.read_text()
            altered = "\n".join(line for line in original.split("\n")
                                if not line.startswith("0x5058ffc8\t"))
            self.assertNotEqual(altered, original)
            (root / cat.INC.name).write_text(altered)
            with mock.patch.object(cat, "HEADER", header):
                with self.assertRaisesRegex(cat.Failure, "VideoDoDriverIO thunk missing"):
                    cat.exercise_consumer()

    def test_stale_generated_sample_is_rejected(self):
        _, rows = cat.load_records()
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "manual.md"
            path.write_text(cat.MANUAL.read_text().replace(
                cat.BEGIN, cat.BEGIN + "\nstale generated row"))
            with mock.patch.object(cat, "MANUAL", path):
                with self.assertRaisesRegex(cat.Failure, "generated view is stale"):
                    cat.update_manual(rows, write=False)

    def test_previous_invalid_thunk_enums_are_rejected(self):
        text, _ = cat.load_records()
        for before, after in (("0x5058ffc8\tguest_memory\t", "0x5058ffc8\tsheepmem\t"),
                              ("\tnewworld\tnewworld\tDERIVED: EMULATED_PPC", "\tn/a\tn/a\tDERIVED: EMULATED_PPC")):
            altered = text.replace(before, after)
            self.assertNotEqual(text, altered)
            with tempfile.TemporaryDirectory() as tmp:
                with self.assertRaises(cat.Failure):
                    cat.load_records(_write(tmp, altered))


if __name__ == "__main__":
    unittest.main(verbosity=1)
