"""No e2e runner may reference a name that is never bound.

WHY: the packaged shared-folder lane passed an undefined `boot_log` to
`quit_first_boot_assistant` from a9ec192ff until 2026-10-03. Nobody noticed, because every
run before then hung at boot (#2328) and never reached that line. The first run that got far
enough died with a NameError instead of a verdict. These runners are mostly reached only by
long live journeys, so a static undefined-name check is the cheapest gate that sees them.

What this does NOT establish: that a bound name holds the right value, or anything about
dynamic attribute access. It catches the unbound-name class only.
"""
from pathlib import Path

# A hard import, not importorskip: a skipped gate would read as a passing one. The
# Makefile venv rule reinstalls when requirements.txt changes, and CI installs it.
from pyflakes import api as pyflakes_api
from pyflakes import messages
from pyflakes.reporter import Reporter

E2E = Path(__file__).parents[1]

# Module globals declared by a bare annotation (`PREFS: Path`) and bound later via
# `global` inside a setup function. pyflakes cannot see that binding, so it reports
# them. Keep this list exact: a new entry must be a declared-then-bound global, not a
# real typo.
DECLARED_GLOBALS = {
    "run_disk_repair.py": {"PREFS", "SCRATCH", "DIRTY_KEEP"},
}


class _Collector(Reporter):
    def __init__(self):
        self.found = []

    def unexpectedError(self, filename, msg):
        self.found.append((filename, 0, f"unexpected error: {msg}"))

    def syntaxError(self, filename, msg, lineno, offset, text):
        self.found.append((filename, lineno, f"syntax error: {msg}"))

    def flake(self, message):
        if isinstance(message, messages.UndefinedName):
            name = message.message_args[0]
            if name in DECLARED_GLOBALS.get(Path(message.filename).name, set()):
                return
            self.found.append((message.filename, message.lineno, f"undefined name {name!r}"))


def _sources():
    return sorted([*E2E.glob("*.py"), *(E2E / "sse2e").glob("*.py")])


def test_runners_reference_no_undefined_names():
    collector = _Collector()
    for path in _sources():
        pyflakes_api.checkPath(str(path), collector)
    assert collector.found == []


def test_check_detects_the_original_shared_folder_bug():
    collector = _Collector()
    source = "def f(g, first_log):\n    g(first_log)\n    g(boot_log)\n"
    pyflakes_api.check(source, "run_siliconsheep_shared_folder.py", collector)
    assert [entry[2] for entry in collector.found] == ["undefined name 'boot_log'"]
