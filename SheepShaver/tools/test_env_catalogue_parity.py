"""Owning YAML/rendered index parity and source control catalogue coverage."""
import contextlib
import importlib.util
import io
import re
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location('env_inventory', ROOT / 'tools/env_inventory.py')
ei = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ei)


class CatalogueParityTest(unittest.TestCase):
    def test_committed_view(self):
        result = subprocess.run([sys.executable, str(ROOT / 'tools/env_inventory.py'),
                                 'check-generated'], cwd=ROOT, capture_output=True, text=True, timeout=120)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('rendering parity only', result.stdout)

    def test_source_controls_catalogued(self):
        result = subprocess.run([sys.executable, str(ROOT / 'tools/env_inventory.py'),
                                 'check'], cwd=ROOT, capture_output=True, text=True, timeout=120)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('records include every currently discovered in-scope source name', result.stdout)

    def test_check_refuses_uncatalogued_control(self):
        synthetic_scan = dict(ei.scan(ROOT))
        synthetic_scan['NS_SYNTHETIC_UNCATALOGUED_PROBE'] = (
            'SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp', 1
        )
        with patch.object(ei, 'scan', return_value=synthetic_scan):
            class Args:
                quiet = False
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                rc = ei.cmd_check(ROOT, Args())
            self.assertEqual(rc, 1)
            self.assertIn('MISSING NS_SYNTHETIC_UNCATALOGUED_PROBE', out.getvalue())

    def test_bracketed_marker_must_be_in_declared_printer_file(self):
        """Gate and printer may split, but the split must be explicit and real."""
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / 'src').mkdir()
            owner = root / 'src/gate.cpp'
            printer = root / 'src/printer.cpp'
            far = root / 'src/far.cpp'
            owner.write_text('// [LIVE] in a comment is not a printer\n', encoding='utf8')
            printer.write_text('fprintf(stderr, "[LIVE] reached\\n");\n', encoding='utf8')
            # A marker string far from any printer call is not a printer site.
            far.write_text('fprintf(stderr, "x");\n' + '\n' * 8 + 'const char *s = "[LIVE]";\n',
                           encoding='utf8')
            base = {
                'name': 'NS_FIXTURE',
                'source_anchor': 'src/gate.cpp',
                'output_marker': '[LIVE]',
                'output_marker_source_file': 'src/gate.cpp',
            }
            self.assertEqual(
                ei.marker_errors(root, [base]),
                ['MARKER-MISSING NS_FIXTURE [LIVE] (src/gate.cpp)'],
            )
            split = dict(base, output_marker_source_file='src/printer.cpp')
            self.assertEqual(ei.marker_errors(root, [split]), [])
            self.assertEqual(
                ei.marker_errors(root, [dict(base, output_marker_source_file='src/far.cpp')]),
                ['MARKER-MISSING NS_FIXTURE [LIVE] (src/far.cpp)'],
            )
            missing = dict(split, output_marker='[MISSING]')
            self.assertEqual(
                ei.marker_errors(root, [missing]),
                ['MARKER-MISSING NS_FIXTURE [MISSING] (src/printer.cpp)'],
            )
            escaped = dict(base, output_marker_source_file='../outside.cpp')
            self.assertEqual(
                ei.marker_errors(root, [escaped]),
                ['MARKER-SOURCE NS_FIXTURE (path escapes checkout: ../outside.cpp)'],
            )
            missing_file = dict(base, output_marker_source_file='src/missing.cpp')
            self.assertEqual(
                ei.marker_errors(root, [missing_file]),
                ['MARKER-SOURCE NS_FIXTURE (file not found: src/missing.cpp)'],
            )
            # A legacy line pin is refused, not silently read as a path.
            legacy = dict(base, output_marker_source_file='src/printer.cpp:1')
            [failure] = ei.marker_errors(root, [legacy])
            self.assertIn('legacy line pin', failure)
            self.assertIn('migrate-anchors', failure)
            self.assertEqual(
                ei.marker_errors(root, [dict(split, output_marker='[LIVE] / [OTHER]')]),
                [],
            )
            self.assertEqual(
                ei.marker_errors(root, [dict(split, output_marker='[LIVE %s]')]),
                [],
            )

    def test_source_anchor_must_exist_and_parse(self):
        """#2033: missing, ambiguous and legacy source anchors are hard failures."""
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / 'src').mkdir()
            (root / 'src/gate.cpp').write_text(
                '// getenv("NS_COMMENTED") is prose\n'
                'static bool fixture_arm() { return getenv("NS_FIXTURE") != 0; }\n',
                encoding='utf8')
            row = {'name': 'NS_FIXTURE', 'source_anchor': 'src/gate.cpp'}
            self.assertEqual(ei.source_anchor_errors(root, [row]), [])
            self.assertEqual(ei.source_sites(root, row), ('"NS_FIXTURE"', [2]))
            self.assertEqual(
                ei.source_anchor_errors(root, [dict(row, source_anchor='src/gate.cpp:fixture_arm')]),
                [])
            cases = {
                'commented name': (dict(row, name='NS_COMMENTED'), 'SOURCE-ANCHOR-MISSING'),
                'missing symbol': (dict(row, source_anchor='src/gate.cpp:nope_arm'),
                                   'SOURCE-ANCHOR-MISSING'),
                'legacy pin': (dict(row, source_anchor='src/gate.cpp:2'), 'legacy line pin'),
                'empty symbol': (dict(row, source_anchor='src/gate.cpp:'), 'ambiguous anchor'),
                'two symbols': (dict(row, source_anchor='src/gate.cpp:a:b'), 'ambiguous anchor'),
                'no file': (dict(row, source_anchor='src/none.cpp'), 'file not found'),
                'escape': (dict(row, source_anchor='../x.cpp'), 'escapes checkout'),
            }
            for label, (case, expected) in cases.items():
                with self.subTest(label):
                    [failure] = ei.source_anchor_errors(root, [case])
                    self.assertIn(expected, failure)

    def test_legacy_field_refused_by_both_checks(self):
        """A pre-#2033 record merged from an old branch must not render as a silent null."""
        row = dict.fromkeys(ei.FIELDS)
        row.update(name='NS_FIXTURE')
        del row['source_anchor']
        row['source_file:line'] = 'src/gate.cpp:1'
        [failure] = ei.field_errors([row])
        self.assertIn('UNKNOWN-FIELD NS_FIXTURE', failure)
        self.assertIn('migrate-anchors', failure)
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / ei.RECORDS).parent.mkdir(parents=True)
            (root / ei.RECORDS).write_text(
                'records:\n  - name: "NS_FIXTURE"\n    "source_file:line": "src/gate.cpp:1"\n')
            (root / ei.INDEX).write_text(ei.markdown_view([{'name': 'NS_FIXTURE'}]))
            with contextlib.redirect_stderr(io.StringIO()) as err:
                self.assertEqual(ei.cmd_check_generated(root, None), 1)
            self.assertIn('UNKNOWN-FIELD', err.getvalue())

    def test_migration_is_mechanical_and_idempotent(self):
        legacy = (
            'records:\n'
            '  - name: "NS_A"\n'
            '    "source_file:line": "src/a.cpp:12"\n'
            '    issue: 1546\n'
            '    output_marker_source_file: "src/p.cpp:7"\n'
            '  - name: "NS_B"\n'
            '    "source_file:line": "src/b.cpp:b_arm"\n'
            '    output_marker_source_file: null\n'
            '  - name: "NS_C"\n'
            '    "source_file:line": null\n'
            '    output_marker_source_file: "src/p.cpp"\n'
        )
        migrated, changed = ei.migrate_text(legacy)
        self.assertEqual(changed, 4)
        self.assertEqual(migrated, (
            'records:\n'
            '  - name: "NS_A"\n'
            '    source_anchor: "src/a.cpp"\n'
            '    issue: 1546\n'
            '    output_marker_source_file: "src/p.cpp"\n'
            '  - name: "NS_B"\n'
            '    source_anchor: "src/b.cpp:b_arm"\n'
            '    output_marker_source_file: null\n'
            '  - name: "NS_C"\n'
            '    source_anchor: null\n'
            '    output_marker_source_file: "src/p.cpp"\n'
        ))
        self.assertEqual(ei.migrate_text(migrated), (migrated, 0))

    def test_committed_records_carry_no_line_pins(self):
        """The acceptance of #2033 depends on no committed anchor carrying a line number."""
        text = (ROOT / ei.RECORDS).read_text(encoding='utf8')
        self.assertEqual(ei.migrate_text(text)[1], 0)
        self.assertNotIn('"source_file:line"', text)

    def test_two_branches_inserting_above_printers_merge_cleanly(self):
        """#2033 acceptance, synthetically: two PRs that insert lines above existing printers
        in the same big file merge in either order with no conflict in the records or the
        generated index, and check / check-generated pass on the result.  The control half
        shows the same two edits DO conflict when each branch commits resolved line numbers,
        which is what the retired pins required."""
        git = ['git', '-c', 'user.name=t', '-c', 'user.email=t@example.invalid',
               '-c', 'core.hooksPath=/dev/null', '-c', 'commit.gpgsign=false',
               '-c', 'init.defaultBranch=base']
        tool = ROOT / 'tools/env_inventory.py'

        def run(root, *argv, check=True):
            result = subprocess.run(list(argv), cwd=root, capture_output=True, text=True, timeout=120)
            if check and result.returncode:
                self.fail(f'{argv}: {result.stdout}{result.stderr}')
            return result

        def inv(root, *argv):
            return run(root, sys.executable, 'tools/env_inventory.py', *argv, check=False)

        def insert(root, before, text):
            path = root / 'SheepShaver/src/big.cpp'
            lines = path.read_text().splitlines(keepends=True)
            index = next(i for i, line in enumerate(lines) if before in line)
            path.write_text(''.join(lines[:index] + [text] + lines[index:]))

        def branch(root, name, before, text):
            run(root, *git, 'checkout', '-q', '-b', name, 'base')
            insert(root, before, text)
            # The documented regeneration sequence; both must be no-ops for anchors.
            self.assertEqual(inv(root, 'migrate-anchors').returncode, 0)
            (root / ei.INDEX).write_text(inv(root, 'emit').stdout)
            # What a line-pinned catalogue would have had to commit alongside the edit.
            (root / 'pins.txt').write_text(inv(root, 'where').stdout)
            run(root, *git, 'add', '-A')
            run(root, *git, 'commit', '-q', '-m', name)

        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / 'tools').mkdir()
            (root / 'tools/env_inventory.py').write_bytes(tool.read_bytes())
            (root / 'SheepShaver/src').mkdir(parents=True)
            (root / ei.RECORDS).parent.mkdir(parents=True)
            body = ['#include <stdio.h>\n', '#include <stdlib.h>\n']
            for n in range(3):
                body += [f'static void p{n}(void) {{\n',
                         f'    if (getenv("NS_FIX_{n}"))\n',
                         f'        fprintf(stderr,\n',
                         f'                "[FIX-{n}] reached\\n");\n',
                         '}\n', '\n']
            (root / 'SheepShaver/src/big.cpp').write_text(''.join(body))
            rows = []
            for n in range(3):
                row = dict.fromkeys(ei.FIELDS)
                row.update(name=f'NS_FIX_{n}', source_anchor='SheepShaver/src/big.cpp',
                           output_marker=f'[FIX-{n}]',
                           output_marker_source_file='SheepShaver/src/big.cpp')
                rows.append(row)
            (root / ei.RECORDS).write_text(ei.yaml_records(rows))
            (root / ei.INDEX).write_text(ei.markdown_view(rows))
            run(root, *git, 'init', '-q')
            (root / 'pins.txt').write_text(inv(root, 'where').stdout)
            run(root, *git, 'add', '-A')
            run(root, *git, 'commit', '-q', '-m', 'base')
            self.assertEqual(inv(root, 'check').returncode, 0)

            branch(root, 'pr-a', 'static void p1', '// PR A: new helper above printer 1\n' * 5)
            branch(root, 'pr-b', 'static void p0', '// PR B: new helper above printer 0\n' * 3)
            for first, second in (('pr-a', 'pr-b'), ('pr-b', 'pr-a')):
                with self.subTest(order=f'{first} then {second}'):
                    run(root, *git, 'checkout', '-q', '-B', 'main-sim', 'base')
                    run(root, *git, 'merge', '-q', '--no-edit', first)
                    # Merge only the anchored files; pins.txt is the control below.
                    merged = run(root, *git, 'merge', '--no-commit', '--no-ff', second, check=False)
                    status = run(root, *git, 'diff', '--name-only', '--diff-filter=U').stdout
                    self.assertNotIn(str(ei.RECORDS), status)
                    self.assertNotIn(str(ei.INDEX), status)
                    self.assertNotIn('big.cpp', status)
                    # CONTROL: the committed line numbers are what conflicts.
                    self.assertIn('pins.txt', status, merged.stdout + merged.stderr)
                    run(root, *git, 'checkout', '--ours', '--', 'pins.txt')
                    run(root, *git, 'add', 'pins.txt')
                    run(root, *git, 'commit', '-q', '-m', 'merge')
                    for gate in ('check', 'check-generated'):
                        result = inv(root, gate)
                        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                    # The records and view are byte-identical to base: nothing to conflict.
                    diff = run(root, *git, 'diff', 'base', '--', str(ei.RECORDS), str(ei.INDEX))
                    self.assertEqual(diff.stdout, '')
                    # `where` still yields the exact site, computed from the merged tree:
                    # 2 includes + 6 lines per printer block + 3 (B) + 5 (A) inserted lines.
                    where = inv(root, 'where', 'NS_FIX_1').stdout
                    self.assertIn('printer\t[FIX-1]\tSheepShaver/src/big.cpp:20\n', where)

    def test_off_state_metadata_vocabulary(self):
        valid = {
            'name': 'NS_FIXTURE',
            'off_state': 'printed-with-status',
            'couples_behaviour': 'true',
        }
        self.assertEqual(ei.metadata_errors([valid]), [])
        self.assertEqual(
            ei.metadata_errors([dict(valid, off_state='sometimes')]),
            ["OFF-STATE NS_FIXTURE: 'sometimes' is not one of absent-line, "
             "printed-with-status, printed-zero, receipt-only"],
        )
        self.assertEqual(
            ei.metadata_errors([dict(valid, couples_behaviour='maybe')]),
            ["COUPLES-BEHAVIOUR NS_FIXTURE: 'maybe' is not one of false, true"],
        )

    def test_htab_fault_has_the_narrow_1605_metadata_pilot(self):
        rows = {row['name']: row for row in ei.load_records(ROOT)}
        htab = rows['NS_M18_HTAB_FAULT']
        self.assertEqual(htab.get('off_state'), 'printed-with-status')
        self.assertEqual(htab.get('couples_behaviour'), 'true')
        self.assertEqual(htab.get('output_marker'), '[HTAB-FAULT]')
        self.assertEqual(ei.metadata_errors([htab]), [])

    def test_postret_history_keeps_withdrawn_caller_inference(self):
        # Generator parity alone permits a stale owner to overwrite a corrected
        # historical conclusion. Preserve the reviewed withdrawal explicitly.
        rows = {row['name']: row for row in ei.load_records(ROOT)}
        purpose = rows['NS_VM_POSTRET_TRAIL']['purpose']
        self.assertIn('shared-caller inference was subsequently withdrawn', purpose)
        self.assertIn('page contiguity does not establish caller identity', purpose)
        self.assertNotIn('both engines get ans=0 at the same structural call', purpose)

    def test_regeneration_refuses_losses_and_drift(self):
        row = dict.fromkeys(ei.FIELDS)
        row.update(name='NS_FIXTURE', purpose='Retain a | literal and unknown lane.')
        original = ei.markdown_view([row])
        cases = {
            'missing_owner': ([], original),
            'markdown_only': ([row], original + '| NS_ORPHAN | undocumented owner |\n'),
            'changed_meaning': ([row], original.replace('unknown lane', 'complete lane')),
            'missing_marker': ([row], '\n'.join(x for x in original.splitlines()
                                                if '<!-- W3:OWNER' not in x) + '\n'),
            'duplicate_owner': ([row, row], ei.markdown_view([row, row])),
        }
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / ei.RECORDS).parent.mkdir(parents=True)
            for name, (rows, rendered) in cases.items():
                with self.subTest(name=name):
                    (root / ei.RECORDS).write_text(ei.yaml_records(rows))
                    (root / ei.INDEX).write_text(rendered)
                    with contextlib.redirect_stderr(io.StringIO()):
                        self.assertEqual(ei.cmd_check_generated(root, None), 1)
            (root / ei.RECORDS).write_text(ei.yaml_records([row]))
            (root / ei.INDEX).write_text(original)
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(ei.cmd_check_generated(root, None), 0)

    @staticmethod
    def target_recipe(make, target):
        """Return one Make recipe without assuming its prerequisite list."""
        match = re.search(r'^' + re.escape(target) + r'\s*:[^\n]*$', make, re.M)
        if not match:
            raise AssertionError(f'missing Make target {target}')
        lines = []
        for line in make[match.end():].splitlines():
            if line.startswith('\t'):
                lines.append(line)
            elif line.strip():
                break
        return '\n'.join(lines)

    def assert_catalogue_parity_route(self, make, manifest):
        recipe = self.target_recipe(make, 'test-tools-ci')
        self.assertTrue(
            'test_env_catalogue_parity' in recipe
            or ('TEST_TOOLS_CI_MODULES' in recipe and 'mk/test-tools-ci.txt' in make),
            'test-tools-ci does not consume mk/test-tools-ci.txt or test_env_catalogue_parity',
        )
        modules = [
            tok
            for line in manifest.splitlines()
            for tok in line.split('#', 1)[0].split()
        ]
        self.assertIn('test_env_catalogue_parity', modules)

    def test_automatic_route_watches_all_parity_inputs(self):
        make = (ROOT / 'SheepShaver/Makefile').read_text()
        manifest = (ROOT / 'SheepShaver/mk/test-tools-ci.txt').read_text()
        self.assert_catalogue_parity_route(make, manifest)
        workflow = (ROOT / '.github/workflows/tool-tests.yml').read_text()
        self.assertIn('run: make -C SheepShaver test-tools-ci\n', workflow)
        for event in ('push:', 'pull_request:'):
            block = workflow.split('  ' + event, 1)[1].split('\n  pull_request:', 1)[0].split('\n\njobs:', 1)[0]
            for path in ('SheepShaver/mk/*.txt', 'tools/env_inventory.py', str(ei.RECORDS), str(ei.INDEX)):
                self.assertIn('"' + path + '"', block)
                if path.endswith('.md'):
                    self.assertGreater(block.index('"' + path + '"'), block.index('"!**/*.md"'))

    def test_automatic_route_refuses_missing_catalogue_recipe(self):
        make = (ROOT / 'SheepShaver/Makefile').read_text()
        manifest = (ROOT / 'SheepShaver/mk/test-tools-ci.txt').read_text()
        missing_manifest = re.sub(
            r'(?m)^(\s*)test_env_catalogue_parity\b',
            r'\1test_missing_catalogue_parity',
            manifest,
        )
        self.assertNotEqual(manifest, missing_manifest)
        with self.assertRaisesRegex(AssertionError, 'test_env_catalogue_parity'):
            self.assert_catalogue_parity_route(make, missing_manifest)


if __name__ == '__main__':
    unittest.main()
